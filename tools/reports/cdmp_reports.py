"""Receives the launcher's "Send logs" reports (POST /api/report) and posts them to a staff
Discord channel, like S4OM's #player-reports.

    python -I cdmp_reports.py [--port 37021] [--dir C:\\cdmp_reports]

Runs on 127.0.0.1 behind nginx (location /api/report on cdmp.breakneckhosting.com). Every report
is saved to <dir>\\<id>\\ first (meta.json + the files), then sent to the webhook in
<dir>\\config.json {"webhook": "https://discord.com/api/webhooks/..."} if one is set, so nothing is
lost while no channel is configured or Discord is down.

Body (JSON, at most 2 MB): {"version", "name", "contact", "note", "game", "files": {name: text}}.
Answer: {"ok": true, "id": N}.

POST /api/live: the mod's live log (opt-in, [report] live_log=1; src/mod/live_log.cpp), a batch every
~3 s: {"session": 32 hex, "version", "role", "name", "dropped", "lines": [...]}. Appended to
<dir>\\live\\<date>-<time>-<name>-<session[:8]>.log; read with live_tail.py. Discord gets one line when
a session starts and each distinct ERR / Fault line (at most 10 per session).

Public room list (opt-in by the host, [relay] public=1; src/mod/room_announce.cpp), in memory only:
POST /api/rooms {"code": room code, "name", "players", "max", "build": game PE hex (8), "version": mod version
[, "closing": true]} every 60 s while hosting; a room not announced again for 90 s is gone. Only the address
that first announced a code may update it until it expires. GET /api/rooms[?build=XXXXXXXX] ->
{"ok": true, "rooms": [{"code", "name", "players", "max", "build", "version", "age"}], "ttl": 90}: never an IP.
"""
import argparse
import json
import os
import re
import threading
import time
import urllib.request
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MAX_BODY = 2 * 1024 * 1024
MAX_FILE = 900 * 1024
ALLOWED_FILES = ("cdmp.log", "cdmp_report.txt", "cdmp.ini")
PER_IP_HOUR = 6
UA = "cdmp-reports (+https://cdmp.breakneckhosting.com)"

# launcher Session.cs RoomCode: 16 of 0-9 A-Z without I L O U, shown as XXXX-XXXX-XXXX-XXXX
_RC = "[0-9A-HJKMNP-TV-Z]{4}"
# Undashed form only with a letter past F: 16-digit hex (addresses, 0x7FFFFFFFFFFFFFFF) stays.
ROOM_CODE = re.compile(r"\b{0}-{0}-{0}-{0}\b|\b(?=[0-9A-F]*[G-Z])[0-9A-HJKMNP-TV-Z]{{16}}\b".format(_RC))

_lock = threading.Lock()
_hits = {}            # ip -> [times]

# POST /api/live: the mod's live log ([report] live_log=1, src/mod/live_log.cpp).
LIVE_MAX_BODY = 1024 * 1024
LIVE_MAX_LINES = 2000
LIVE_MAX_LINE = 2000
LIVE_IP_LIMIT = (600, 600)        # requests per seconds: the mod sends every 3 s plus bursts of 8 after loading (120 left busy sessions minutes behind, 2716 refusals by 12-05)
LIVE_SESSION_CAP = 8 * 1024 * 1024
LIVE_DISCORD_LINES = 10           # distinct ERR / Fault lines posted per session
SESSION_RE = re.compile(r"^[0-9a-f]{32}$")
ALERT_RE = re.compile(r" ERR |Fault 0x|report this line")
_live_hits = {}       # ip -> [times]
_live = {}            # session -> {"path", "bytes", "alerts": set, "dropped"}

# /api/rooms: the public room list (in memory; a restart empties it for at most one announce interval).
ROOMS_TTL = 90                    # seconds without an announce before a room is gone
ROOMS_MAX = 1000                  # rooms listed at once
ROOMS_PER_IP = 4                  # rooms one address may list
ROOMS_MAX_BODY = 2048
ROOMS_POST_LIMIT = (30, 600)      # announces per address per window (s): ~1 per 60 s per room
ROOMS_GET_LIMIT = (60, 60)        # list fetches per address per window (s)
ROOMS_MAX_NAME = 32
ROOM_ALPHABET = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
BUILD_RE = re.compile(r"^[0-9A-F]{8}$")
VERSION_RE = re.compile(r"^[0-9]{1,3}(\.[0-9]{1,4}){1,3}$")
_rooms = {}           # code -> {"name", "players", "max", "build", "version", "ip", "first", "at"}
_rooms_hits = {}      # (kind, ip) -> [times]


def clean_text(s, limit):
    s = "" if s is None else str(s)
    s = s.replace("\r\n", "\n")
    s = "".join(c for c in s if c == "\n" or c == "\t" or ord(c) >= 32)
    return s[:limit]


def strip_secrets(name, text):
    """The room code works like a password for the session: never keep it."""
    if name == "cdmp.ini":
        text = re.sub(r"(?im)^(\s*(room|code|room_code|key)\s*=).*$", r"\1 <removed>", text)
    return ROOM_CODE.sub("<room code>", text)


def parse_report(raw):
    """-> (report dict, None) or (None, error). Pure, for tests."""
    if len(raw) > MAX_BODY:
        return None, "too large"
    try:
        body = json.loads(raw.decode("utf-8"))
    except (ValueError, UnicodeDecodeError):
        return None, "not json"
    if not isinstance(body, dict):
        return None, "not an object"
    files = body.get("files") if isinstance(body.get("files"), dict) else {}
    out_files = {}
    for name, text in files.items():
        if name in ALLOWED_FILES and isinstance(text, str):
            out_files[name] = strip_secrets(name, clean_text(text, MAX_FILE))
    rep = {
        "version": clean_text(body.get("version"), 32),
        "name": clean_text(body.get("name"), 40),
        "contact": clean_text(body.get("contact"), 80),
        "note": clean_text(body.get("note"), 1500),
        "game": clean_text(body.get("game"), 40),
        "files": out_files,
    }
    if not rep["files"] and not rep["note"]:
        return None, "empty"
    return rep, None


def summary(rep, rid):
    log = rep["files"].get("cdmp.log", "")
    head = next((l for l in log.splitlines() if "Crimson Desert Multiplayer" in l), "")
    warns = [l for l in log.splitlines() if " WRN " in l or " ERR " in l or "Fault " in l or "report this line" in l]
    seen, uniq = set(), []
    for w in warns:
        k = re.sub(r"^\S+\s+\S+\s+", "", w)[:160]
        if k not in seen:
            seen.add(k)
            uniq.append(k)
    lines = ["**CDMP report #{}** from {}".format(rid, rep["name"] or "?"),
             "Launcher {} | game {} | contact: {}".format(rep["version"] or "?", rep["game"] or "?", rep["contact"] or "(none)")]
    if head:
        lines.append("`{}`".format(head.strip()[:180]))
    lines.append("> " + (rep["note"] or "(no message)").replace("\n", "\n> ")[:900])
    if uniq:
        lines.append("Warnings ({} kinds):".format(len(uniq)))
        lines += ["- `{}`".format(u.replace("`", "'")) for u in uniq[:10]]
    text = "\n".join(lines)
    return text[:1990]


def next_id(root):
    path = os.path.join(root, "counter.txt")
    try:
        n = int(open(path, encoding="ascii").read().strip() or 0) + 1
    except (OSError, ValueError):
        n = 1
    with open(path, "w", encoding="ascii") as f:
        f.write(str(n))
    return n


def save(root, rep, ip):
    with _lock:
        rid = next_id(root)
    d = os.path.join(root, "{:04d}".format(rid))
    os.makedirs(d, exist_ok=True)
    meta = {k: v for k, v in rep.items() if k != "files"}
    meta.update(id=rid, at=int(time.time()), ip=ip, files=sorted(rep["files"]))
    with open(os.path.join(d, "meta.json"), "w", encoding="utf-8") as f:
        json.dump(meta, f, indent=1)
    for name, text in rep["files"].items():
        with open(os.path.join(d, name), "w", encoding="utf-8") as f:
            f.write(text)
    return rid


def post_discord(webhook, rep, rid):
    boundary = uuid.uuid4().hex
    parts = []

    def part(headers, data):
        parts.append(("--" + boundary + "\r\n" + headers + "\r\n\r\n").encode() + data + b"\r\n")
    payload = {"content": summary(rep, rid), "allowed_mentions": {"parse": []}}
    part('Content-Disposition: form-data; name="payload_json"\r\nContent-Type: application/json',
         json.dumps(payload).encode())
    for i, (name, text) in enumerate(sorted(rep["files"].items())):
        part('Content-Disposition: form-data; name="files[{}]"; filename="{}"\r\nContent-Type: text/plain'.format(i, name),
             text.encode("utf-8"))
    body = b"".join(parts) + ("--" + boundary + "--\r\n").encode()
    req = urllib.request.Request(webhook, data=body, method="POST", headers={
        "Content-Type": "multipart/form-data; boundary=" + boundary, "User-Agent": UA})
    with urllib.request.urlopen(req, timeout=30) as r:
        return r.status


def rate_ok(ip, now=None):
    now = now or time.time()
    with _lock:
        t = [x for x in _hits.get(ip, []) if now - x < 3600]
        if len(t) >= PER_IP_HOUR:
            _hits[ip] = t
            return False
        t.append(now)
        _hits[ip] = t
        return True


def parse_live(raw):
    """-> (batch dict, None) or (None, error). Pure, for tests."""
    if len(raw) > LIVE_MAX_BODY:
        return None, "too large"
    try:
        body = json.loads(raw.decode("utf-8"))
    except (ValueError, UnicodeDecodeError):
        return None, "not json"
    if not isinstance(body, dict):
        return None, "not an object"
    session = body.get("session")
    if not isinstance(session, str) or not SESSION_RE.match(session):
        return None, "bad session"
    lines = body.get("lines")
    if not isinstance(lines, list) or len(lines) > LIVE_MAX_LINES or not all(isinstance(l, str) for l in lines):
        return None, "bad lines"
    role = clean_text(body.get("role"), 8)
    dropped = body.get("dropped")
    return {
        "session": session,
        "version": clean_text(body.get("version"), 40),
        "role": role if role in ("host", "guest") else "?",
        "name": clean_text(body.get("name"), 40),
        "dropped": dropped if isinstance(dropped, int) and dropped >= 0 else 0,
        "lines": [strip_secrets("", clean_text(l, LIVE_MAX_LINE).replace("\n", " ")) for l in lines],
    }, None


def safe_name(name):
    s = re.sub(r"[^A-Za-z0-9_-]+", "_", name or "")[:24].strip("_")
    return s or "player"


def alert_key(line):
    """A log line without its time and thread, for de-duplication."""
    return re.sub(r"^\[[^\]]*\]\s+\S+\s+\[T\d+\]\s+", "", line)[:200]


def live_append(root, batch, ip, now=None):
    """Appends a batch to its session's file. -> (state, new session?, alert lines) or (None, error)."""
    now = now or time.time()
    sid = batch["session"]
    live_dir = os.path.join(root, "live")
    with _lock:
        st = _live.get(sid)
        new = False
        if st is None:
            os.makedirs(live_dir, exist_ok=True)
            existing = [f for f in os.listdir(live_dir) if f.endswith("-{}.log".format(sid[:8]))]
            if existing:  # the server restarted mid-session
                path = os.path.join(live_dir, sorted(existing)[-1])
                st = {"path": path, "bytes": os.path.getsize(path), "alerts": set(), "dropped": 0}
            else:
                name = "{}-{}-{}.log".format(time.strftime("%Y%m%d-%H%M%S", time.localtime(now)),
                                             safe_name(batch["name"]), sid[:8])
                path = os.path.join(live_dir, name)
                header = "# CDMP live log | session {} | {} | {} | version {} | ip {} | started {}\n".format(
                    sid, batch["name"] or "?", batch["role"], batch["version"] or "?", ip,
                    time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(now)))
                with open(path, "w", encoding="utf-8") as f:
                    f.write(header)
                st = {"path": path, "bytes": len(header), "alerts": set(), "dropped": 0}
                new = True
            _live[sid] = st
        if st["bytes"] >= LIVE_SESSION_CAP:
            return None, "session limit"
        text = ""
        if batch["dropped"] > st["dropped"]:
            text += "# {} lines dropped on the player's PC so far (its queue was full)\n".format(batch["dropped"])
            st["dropped"] = batch["dropped"]
        text += "".join(l + "\n" for l in batch["lines"])
        with open(st["path"], "a", encoding="utf-8") as f:
            f.write(text)
        st["bytes"] += len(text.encode("utf-8"))
        alerts = []
        for l in batch["lines"]:
            if not ALERT_RE.search(l):
                continue
            k = alert_key(l)
            if k in st["alerts"] or len(st["alerts"]) >= LIVE_DISCORD_LINES:
                continue
            st["alerts"].add(k)
            alerts.append(l)
        return (st, new, alerts), None


def post_discord_text(webhook, content):
    data = json.dumps({"content": content[:1990], "allowed_mentions": {"parse": []}}).encode()
    req = urllib.request.Request(webhook, data=data, method="POST",
                                 headers={"Content-Type": "application/json", "User-Agent": UA})
    with urllib.request.urlopen(req, timeout=30) as r:
        return r.status


def _post_text_bg(webhook, content):
    try:
        post_discord_text(webhook, content)
    except Exception as e:
        print("live: Discord post failed: {}".format(e), flush=True)


def live_rate_ok(ip, now=None):
    now = now or time.time()
    limit, window = LIVE_IP_LIMIT
    with _lock:
        t = [x for x in _live_hits.get(ip, []) if now - x < window]
        ok = len(t) < limit
        if ok:
            t.append(now)
        _live_hits[ip] = t
        return ok


def normalize_code(text):
    """The canonical room code, like the mod and the launcher (O = 0, I/L = 1), or None."""
    if not isinstance(text, str) or len(text) > 40:
        return None
    out = []
    for ch in text:
        if ch in "- \t":
            continue
        c = ch.upper()
        c = {"O": "0", "I": "1", "L": "1"}.get(c, c)
        if c not in ROOM_ALPHABET:
            return None
        out.append(c)
    return "".join(out) if len(out) == 16 else None


def format_code(code):
    return "-".join(code[i:i + 4] for i in range(0, 16, 4))


def clean_room_name(s):
    """Printable ASCII only (the launcher and the mod show it), trimmed, 32 characters."""
    s = "".join(c for c in (s if isinstance(s, str) else "") if " " <= c <= "~")
    return s.strip()[:ROOMS_MAX_NAME].strip()


def _int(v):
    return v if isinstance(v, int) and not isinstance(v, bool) else None


def parse_announce(raw):
    """-> (announce dict, None) or (None, error). Pure, for tests."""
    if len(raw) > ROOMS_MAX_BODY:
        return None, "too large"
    try:
        body = json.loads(raw.decode("utf-8"))
    except (ValueError, UnicodeDecodeError):
        return None, "not json"
    if not isinstance(body, dict):
        return None, "not an object"
    code = normalize_code(body.get("code"))
    if not code:
        return None, "bad code"
    if body.get("closing") is True:
        return {"code": code, "closing": True}, None
    players, mx = _int(body.get("players")), _int(body.get("max"))
    if mx is None or not 2 <= mx <= 4 or players is None or not 1 <= players <= mx:
        return None, "bad players"
    build = body.get("build")
    if not isinstance(build, str) or not BUILD_RE.match(build.upper()):
        return None, "bad build"
    version = body.get("version")
    if not isinstance(version, str) or not VERSION_RE.match(version):
        return None, "bad version"
    return {"code": code, "closing": False, "name": clean_room_name(body.get("name")) or "CDMP room",
            "players": players, "max": mx, "build": build.upper(), "version": version}, None


def _rooms_prune(now):
    for code in [c for c, r in _rooms.items() if now - r["at"] >= ROOMS_TTL]:
        del _rooms[code]


def rooms_announce(ann, ip, now=None):
    """Lists, refreshes or removes a room. -> (http status, error or None)."""
    now = now or time.time()
    with _lock:
        _rooms_prune(now)
        code = ann["code"]
        cur = _rooms.get(code)
        if cur is not None and cur["ip"] != ip:
            return 409, "another address lists this room"
        if ann["closing"]:
            _rooms.pop(code, None)
            return 200, None
        if cur is None:
            if sum(1 for r in _rooms.values() if r["ip"] == ip) >= ROOMS_PER_IP:
                return 429, "too many rooms from this address"
            if len(_rooms) >= ROOMS_MAX:
                return 503, "the list is full"
        entry = {k: ann[k] for k in ("name", "players", "max", "build", "version")}
        entry.update(ip=ip, first=cur["first"] if cur else now, at=now)
        _rooms[code] = entry
        return 200, None


def rooms_list(now=None, build=None):
    """The public list, newest first. No IPs."""
    now = now or time.time()
    with _lock:
        _rooms_prune(now)
        rows = [{"code": format_code(code), "name": r["name"], "players": r["players"], "max": r["max"],
                 "build": r["build"], "version": r["version"], "age": int(now - r["first"])}
                for code, r in _rooms.items() if build is None or r["build"] == build]
    rows.sort(key=lambda r: (r["players"] >= r["max"], r["age"]))
    return rows


def rooms_rate_ok(kind, ip, now=None):
    now = now or time.time()
    limit, window = ROOMS_POST_LIMIT if kind == "post" else ROOMS_GET_LIMIT
    with _lock:
        if len(_rooms_hits) > 50000:  # bounded, whatever the traffic
            _rooms_hits.clear()
        t = [x for x in _rooms_hits.get((kind, ip), []) if now - x < window]
        ok = len(t) < limit
        if ok:
            t.append(now)
        _rooms_hits[(kind, ip)] = t
        return ok


def make_handler(root):
    class H(BaseHTTPRequestHandler):
        server_version = "cdmp-reports"

        def _send(self, code, obj):
            data = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, fmt, *args):
            msg = fmt % args
            if ("/api/live" in msg or "/api/rooms" in msg) and '" 200 ' in msg:
                return  # frequent: only failures go to the pm2 log
            print("%s %s" % (self.client_ip(), msg), flush=True)

        def client_ip(self):
            if self.client_address[0] in ("127.0.0.1", "::1"):
                return (self.headers.get("CF-Connecting-IP") or self.headers.get("X-Real-IP")
                        or self.client_address[0]).strip()[:64]
            return self.client_address[0]

        def do_live(self):
            n = int(self.headers.get("Content-Length") or 0)
            if n <= 0 or n > LIVE_MAX_BODY:
                return self._send(413, {"ok": False, "error": "too large"})
            ip = self.client_ip()
            if not live_rate_ok(ip):
                return self._send(429, {"ok": False, "error": "slow down"})
            batch, err = parse_live(self.rfile.read(n))
            if err:
                return self._send(400, {"ok": False, "error": err})
            res, err = live_append(root, batch, ip)
            if err:
                return self._send(413, {"ok": False, "error": err})
            st, new, alerts = res
            try:
                cfg = json.load(open(os.path.join(root, "config.json"), encoding="utf-8"))
            except (OSError, ValueError):
                cfg = {}
            who = "{} ({}, {})".format(batch["name"] or "?", batch["role"], batch["version"] or "?")
            if new:
                print("live session {} from {}: {}".format(batch["session"][:8], ip, who), flush=True)
            # the developer's webhook + the CDMP Discord's #live-logs (extra_live_webhooks)
            for hook in [h for h in [cfg.get("webhook")] + list(cfg.get("extra_live_webhooks") or []) if h]:
                if new:
                    threading.Thread(target=_post_text_bg, daemon=True, args=(hook, (
                        "**CDMP live session** {} - on the box: `py -3.12 -I C:\\cdmp_reports\\live_tail.py {} -f`"
                        .format(who.replace("`", "'"), batch["session"][:8])),)).start()
                if alerts:
                    text = "**{}**:\n".format(who.replace("`", "'")) + "\n".join(
                        "`{}`".format(a.replace("`", "'")[:300]) for a in alerts)
                    threading.Thread(target=_post_text_bg, args=(hook, text), daemon=True).start()
            return self._send(200, {"ok": True})

        def do_rooms_post(self):
            n = int(self.headers.get("Content-Length") or 0)
            if n <= 0 or n > ROOMS_MAX_BODY:
                return self._send(413, {"ok": False, "error": "too large"})
            ip = self.client_ip()
            if not rooms_rate_ok("post", ip):
                return self._send(429, {"ok": False, "error": "slow down"})
            ann, err = parse_announce(self.rfile.read(n))
            if err:
                return self._send(400, {"ok": False, "error": err})
            status, err = rooms_announce(ann, ip)
            if err:
                return self._send(status, {"ok": False, "error": err})
            return self._send(200, {"ok": True, "ttl": ROOMS_TTL})

        def do_POST(self):
            if self.path.split("?")[0] == "/api/live":
                return self.do_live()
            if self.path.split("?")[0] == "/api/rooms":
                return self.do_rooms_post()
            if self.path.split("?")[0] != "/api/report":
                return self._send(404, {"ok": False, "error": "not found"})
            n = int(self.headers.get("Content-Length") or 0)
            if n <= 0 or n > MAX_BODY:
                return self._send(413, {"ok": False, "error": "too large"})
            ip = self.client_ip()
            if not rate_ok(ip):
                return self._send(429, {"ok": False, "error": "too many reports, try again in an hour"})
            rep, err = parse_report(self.rfile.read(n))
            if err:
                return self._send(400, {"ok": False, "error": err})
            rid = save(root, rep, ip)
            try:
                cfg = json.load(open(os.path.join(root, "config.json"), encoding="utf-8"))
            except (OSError, ValueError):
                cfg = {}
            # the developer's webhook + the CDMP Discord's #crash-reports (extra_report_webhooks)
            for hook in [h for h in [cfg.get("webhook")] + list(cfg.get("extra_report_webhooks") or []) if h]:
                threading.Thread(target=_post_bg, args=(hook, rep, rid, root), daemon=True).start()
            print("report #{} from {} ({} files)".format(rid, ip, len(rep["files"])), flush=True)
            return self._send(200, {"ok": True, "id": rid})

        def do_GET(self):
            path, _, query = self.path.partition("?")
            if path != "/api/rooms":
                return self._send(404, {"ok": False})
            if not rooms_rate_ok("get", self.client_ip()):
                return self._send(429, {"ok": False, "error": "slow down"})
            build = None
            for part in query.split("&"):
                k, _, v = part.partition("=")
                if k == "build":
                    build = v.upper() if BUILD_RE.match(v.upper()) else ""
            return self._send(200, {"ok": True, "rooms": rooms_list(build=build), "ttl": ROOMS_TTL})
    return H


def _post_bg(webhook, rep, rid, root):
    try:
        post_discord(webhook, rep, rid)
    except Exception as e:      # the report is on disk either way
        print("report #{}: Discord post failed: {}".format(rid, e), flush=True)
        with open(os.path.join(root, "{:04d}".format(rid), "discord_failed.txt"), "w", encoding="utf-8") as f:
            f.write(str(e))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=37021)
    ap.add_argument("--dir", default=r"C:\cdmp_reports")
    a = ap.parse_args()
    os.makedirs(a.dir, exist_ok=True)
    srv = ThreadingHTTPServer(("127.0.0.1", a.port), make_handler(a.dir))
    print("cdmp-reports on 127.0.0.1:{} -> {}".format(a.port, a.dir), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
