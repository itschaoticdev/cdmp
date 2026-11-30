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
LIVE_IP_LIMIT = (120, 600)        # requests per seconds
LIVE_SESSION_CAP = 8 * 1024 * 1024
LIVE_DISCORD_LINES = 10           # distinct ERR / Fault lines posted per session
SESSION_RE = re.compile(r"^[0-9a-f]{32}$")
ALERT_RE = re.compile(r" ERR |Fault 0x|report this line")
_live_hits = {}       # ip -> [times]
_live = {}            # session -> {"path", "bytes", "alerts": set, "dropped"}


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
            if "/api/live" in msg and '" 200 ' in msg:
                return  # one every 3 s per player: only failures go to the pm2 log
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
            hook = cfg.get("webhook")
            if hook and new:
                threading.Thread(target=_post_text_bg, daemon=True, args=(hook, (
                    "**CDMP live session** {} - on the box: `py -3.12 -I C:\\cdmp_reports\\live_tail.py {} -f`"
                    .format(who.replace("`", "'"), batch["session"][:8])),)).start()
            if hook and alerts:
                text = "**{}**:\n".format(who.replace("`", "'")) + "\n".join(
                    "`{}`".format(a.replace("`", "'")[:300]) for a in alerts)
                threading.Thread(target=_post_text_bg, args=(hook, text), daemon=True).start()
            return self._send(200, {"ok": True})

        def do_POST(self):
            if self.path.split("?")[0] == "/api/live":
                return self.do_live()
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
            if cfg.get("webhook"):
                threading.Thread(target=_post_bg, args=(cfg["webhook"], rep, rid, root), daemon=True).start()
            print("report #{} from {} ({} files)".format(rid, ip, len(rep["files"])), flush=True)
            return self._send(200, {"ok": True, "id": rid})

        def do_GET(self):
            self._send(404, {"ok": False})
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
