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

Capture on request (12-15, src/common/capture_format.h, src/mod/capture_upload.cpp): <dir>\\capture_rules.json
names the players whose next session's packets we want (capture_rules.py add NAME). GET /api/capture/want?name=..
&role=..&build=..&version=.. -> {"ok": true, "record": true, "ticket": 32 hex} for a match, else "record": false.
The mod records that session and, at its next start, POSTs /api/capture?ticket=..&part=N&of=M&raw=R (one
compressed frame per part; GET /api/capture/status?ticket=.. -> {"have": [...]} to resume). When all parts are
in, they are joined into <dir>\\captures\\<when>-<name>-<ticket8>\\capture.cdz (capture_unpack.py -> the .bin).
"""
import argparse
import json
import os
import re
import sys
import threading
import time
import urllib.parse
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

class _TimedLock:
    """threading.Lock that prints a line to the pm2 log when a wait or a hold takes long
    (12-18: /api/rooms sometimes answered after 12-13 s; this says who held the lock)."""
    SLOW = 1.0

    def __init__(self):
        self._l = threading.Lock()
        self._holder = ""
        self._since = 0.0

    def __enter__(self):
        t0 = time.perf_counter()
        self._l.acquire()
        t1 = time.perf_counter()
        who = sys._getframe(1).f_code.co_name
        if t1 - t0 > self.SLOW:
            print("slow: {} waited {:.1f} s for the lock (last holder {})".format(who, t1 - t0, self._holder),
                  flush=True)
        self._holder, self._since = who, t1
        return self

    def __exit__(self, *exc):
        held = time.perf_counter() - self._since
        who = self._holder
        self._l.release()
        if held > self.SLOW:
            print("slow: {} held the lock {:.1f} s".format(who, held), flush=True)
        return False


_lock = _TimedLock()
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

# Capture on request (/api/capture*).
CAPTURE_TICKET_TTL = 7 * 24 * 3600   # the mod sends at the next start; a week covers a weekend break
CAPTURE_PART_MAX = 9 * 1024 * 1024   # capture_format.h kMaxPartBody
CAPTURE_BLOCK = 8 * 1024 * 1024      # capture_format.h kBlockBytes (raw bytes per part)
CAPTURE_MAX_PARTS = 80               # capture_format.h kMaxParts
CAPTURE_DISK_CAP = 4 * 1024 ** 3     # all of captures\ together
CAPTURE_WANT_LIMIT = (20, 600)       # asks per address per window (s): one per game start
CAPTURE_PART_LIMIT = (400, 600)      # parts (and status checks) per address per window (s)
TICKET_RE = re.compile(r"^[0-9a-f]{32}$")
_capture_lock = threading.Lock()     # rules + tickets files
_capture_hits = {}    # (kind, ip) -> [times]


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
    if "auto crash upload" in str(rep.get("note") or ""):
        payload["flags"] = SILENT   # 12-06 Kody: automatic posts don't notify (Claude watches the logs)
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
                st = {"path": path, "bytes": os.path.getsize(path), "alerts": set(), "dropped": 0,
                      "lock": threading.Lock()}
            else:
                name = "{}-{}-{}.log".format(time.strftime("%Y%m%d-%H%M%S", time.localtime(now)),
                                             safe_name(batch["name"]), sid[:8])
                path = os.path.join(live_dir, name)
                header = "# CDMP live log | session {} | {} | {} | version {} | ip {} | started {}\n".format(
                    sid, batch["name"] or "?", batch["role"], batch["version"] or "?", ip,
                    time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(now)))
                with open(path, "w", encoding="utf-8") as f:
                    f.write(header)
                st = {"path": path, "bytes": len(header), "alerts": set(), "dropped": 0,
                      "lock": threading.Lock()}
                new = True
            _live[sid] = st
    # The append itself only holds this session's lock: a slow disk write (antivirus scan of
    # the growing file) no longer stalls /api/rooms and every other session.
    with st["lock"]:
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


SILENT = 4096   # Discord SUPPRESS_NOTIFICATIONS (@silent): posted, but no ping / sound


def post_discord_text(webhook, content):
    # 12-06 Kody: "silent the notifications on discord" - live-log lines are posted silently
    data = json.dumps({"content": content[:1990], "allowed_mentions": {"parse": []}, "flags": SILENT}).encode()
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


def capture_rate_ok(kind, ip, now=None):
    now = now or time.time()
    limit, window = CAPTURE_WANT_LIMIT if kind == "want" else CAPTURE_PART_LIMIT
    with _lock:
        if len(_capture_hits) > 50000:
            _capture_hits.clear()
        t = [x for x in _capture_hits.get((kind, ip), []) if now - x < window]
        ok = len(t) < limit
        if ok:
            t.append(now)
        _capture_hits[(kind, ip)] = t
        return ok


def _load_json(path, default):
    try:
        with open(path, encoding="utf-8") as f:
            v = json.load(f)
        return v if isinstance(v, type(default)) else default
    except (OSError, ValueError):
        return default


def _save_json(path, obj):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(obj, f, indent=1)
    os.replace(tmp, path)


def load_rules(root):
    """capture_rules.json: {"rules": [{"name", "role": any|host|guest, "until": epoch, "left": n, "note"}]}"""
    rules = _load_json(os.path.join(root, "capture_rules.json"), {}).get("rules")
    return rules if isinstance(rules, list) else []


def save_rules(root, rules):
    _save_json(os.path.join(root, "capture_rules.json"), {"rules": rules})


def rule_match(rules, name, role, now):
    """Index of the first live rule for this player, or None. A name matches case-insensitively; "*" = anyone."""
    n = (name or "").strip().casefold()
    for i, ru in enumerate(rules):
        if not isinstance(ru, dict):
            continue
        if int(ru.get("left") or 0) <= 0 or float(ru.get("until") or 0) < now:
            continue
        want = str(ru.get("name") or "").strip().casefold()
        if want != "*" and (not n or want != n):
            continue
        if ru.get("role", "any") not in ("any", role):
            continue
        return i
    return None


def _query(path):
    out = {}
    for part in path.partition("?")[2].split("&"):
        k, _, v = part.partition("=")
        if k:
            out[k] = urllib.parse.unquote(v)[:100]
    return out


def capture_want(root, q, ip, now=None):
    """-> the answer to /api/capture/want. A match spends one of the rule's captures and makes a ticket."""
    now = now or time.time()
    name = clean_text(q.get("name") or "", 32).strip()
    role = q.get("role") if q.get("role") in ("host", "guest") else "?"
    with _capture_lock:
        rules = load_rules(root)
        i = rule_match(rules, name, role, now)
        if i is None:
            return {"ok": True, "record": False}
        rules[i]["left"] = int(rules[i].get("left") or 0) - 1
        save_rules(root, rules)
        tpath = os.path.join(root, "capture_tickets.json")
        tickets = {t: v for t, v in _load_json(tpath, {}).items()
                   if isinstance(v, dict) and float(v.get("expires") or 0) > now}
        ticket = uuid.uuid4().hex
        tickets[ticket] = {
            "name": name, "role": role, "ip": ip, "created": int(now), "expires": int(now + CAPTURE_TICKET_TTL),
            "build": q.get("build", "")[:8], "version": clean_text(q.get("version") or "", 60),
            "note": str(rules[i].get("note") or "")[:200],
            "dir": "{}-{}-{}".format(time.strftime("%Y%m%d-%H%M%S", time.localtime(now)), safe_name(name), ticket[:8]),
        }
        _save_json(tpath, tickets)
    print("capture: asked {} ({}, {}) for a capture, ticket {}".format(name, role, ip, ticket[:8]), flush=True)
    return {"ok": True, "record": True, "ticket": ticket}


def _ticket(root, ticket, now):
    if not TICKET_RE.match(ticket or ""):
        return None
    t = _load_json(os.path.join(root, "capture_tickets.json"), {}).get(ticket)
    if not isinstance(t, dict) or float(t.get("expires") or 0) < now:
        return None
    return t


def _parts_dir(root, t):
    return os.path.join(root, "captures", t["dir"])


def capture_have(root, ticket, now=None):
    """-> sorted part numbers already here, or None for an unknown/expired ticket."""
    now = now or time.time()
    with _capture_lock:
        t = _ticket(root, ticket, now)
    if t is None:
        return None
    d = _parts_dir(root, t)
    if t.get("done"):
        return list(range(int(t.get("of") or 0)))
    try:
        return sorted(int(n[5:9]) for n in os.listdir(d) if re.match(r"^part_\d{4}\.cdz$", n))
    except OSError:
        return []


def _dir_bytes(path):
    total = 0
    for base, _, files in os.walk(path):
        for n in files:
            try:
                total += os.path.getsize(os.path.join(base, n))
            except OSError:
                pass
    return total


def parse_frame(body):
    """capture_format.h frame header -> (index, count, raw_len, comp_len) or None."""
    if len(body) < 20 or body[:4] != b"CDZ1":
        return None
    index, count, raw_len, comp_len = (int.from_bytes(body[i:i + 4], "little") for i in (4, 8, 12, 16))
    if count == 0 or index >= count or raw_len > CAPTURE_BLOCK or comp_len != len(body) - 20:
        return None
    return index, count, raw_len, comp_len


def capture_part(root, q, body, now=None):
    """Stores one part. -> (http status, answer, finished ticket info or None)."""
    now = now or time.time()
    ticket = q.get("ticket", "")
    try:
        part, of, raw = int(q.get("part", "")), int(q.get("of", "")), int(q.get("raw", ""))
    except ValueError:
        return 400, {"ok": False, "error": "bad part"}, None
    if not (0 <= part < of <= CAPTURE_MAX_PARTS) or not (0 < raw <= CAPTURE_BLOCK):
        return 400, {"ok": False, "error": "bad part"}, None
    f = parse_frame(body)
    if f is None or f[0] != part or f[1] != of or f[2] != raw:
        return 400, {"ok": False, "error": "bad frame"}, None
    with _capture_lock:
        tpath = os.path.join(root, "capture_tickets.json")
        tickets = _load_json(tpath, {})
        t = _ticket(root, ticket, now)
        if t is None:
            return 404, {"ok": False, "error": "unknown or expired ticket"}, None
        if t.get("done"):
            return 200, {"ok": True, "done": True}, None
        if t.get("of") not in (None, of):
            return 400, {"ok": False, "error": "part count changed"}, None
        cap = os.path.join(root, "captures")
        if _dir_bytes(cap) + len(body) > CAPTURE_DISK_CAP:
            return 507, {"ok": False, "error": "no room"}, None
        d = _parts_dir(root, t)
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, "part_{:04d}.cdz".format(part)), "wb") as fh:
            fh.write(body)
        have = [n for n in os.listdir(d) if re.match(r"^part_\d{4}\.cdz$", n)]
        t["of"] = of
        finished = None
        if len(have) == of:
            out = os.path.join(d, "capture.cdz")
            with open(out, "wb") as fo:
                for i in range(of):
                    pp = os.path.join(d, "part_{:04d}.cdz".format(i))
                    with open(pp, "rb") as fi:
                        fo.write(fi.read())
            for i in range(of):
                os.remove(os.path.join(d, "part_{:04d}.cdz".format(i)))
            t["done"] = int(now)
            t["bytes"] = os.path.getsize(out)
            meta = {k: v for k, v in t.items() if k != "ip"}
            _save_json(os.path.join(d, "meta.json"), dict(meta, ticket=ticket))
            finished = dict(t, ticket=ticket)
        tickets[ticket] = t
        _save_json(tpath, tickets)
    if finished:
        print("capture: {} complete ({} parts, {} MB) -> {}".format(
            ticket[:8], of, finished["bytes"] >> 20, _parts_dir(root, finished)), flush=True)
    return 200, {"ok": True, "done": bool(finished)}, finished


def make_handler(root):
    class H(BaseHTTPRequestHandler):
        server_version = "cdmp-reports"

        def handle_one_request(self):
            t0 = time.perf_counter()
            try:
                super().handle_one_request()
            finally:
                took = time.perf_counter() - t0
                if took > 2.0:
                    print("slow: {} {} took {:.1f} s".format(getattr(self, "command", "?"),
                                                             getattr(self, "path", "?")[:60], took), flush=True)

        def _send(self, code, obj):
            data = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, fmt, *args):
            msg = fmt % args
            if ("/api/live" in msg or "/api/rooms" in msg or "/api/capture" in msg) and '" 200 ' in msg:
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

        def do_capture(self):
            n = int(self.headers.get("Content-Length") or 0)
            if n <= 0 or n > CAPTURE_PART_MAX:
                return self._send(413, {"ok": False, "error": "too large"})
            ip = self.client_ip()
            if not capture_rate_ok("part", ip):
                return self._send(429, {"ok": False, "error": "slow down"})
            status, answer, done = capture_part(root, _query(self.path), self.rfile.read(n))
            if done:
                try:
                    cfg = json.load(open(os.path.join(root, "config.json"), encoding="utf-8"))
                except (OSError, ValueError):
                    cfg = {}
                text = ("**CDMP capture** from {} ({}, {}): {} MB compressed{} - on the box: "
                        "`py -3.12 -I C:\\cdmp_reports\\srv\\capture_unpack.py {}`").format(
                    (done["name"] or "?").replace("`", "'"), done["role"], done["version"].replace("`", "'") or "?",
                    max(1, done["bytes"] >> 20), " ({})".format(done["note"].replace("`", "'")) if done["note"] else "",
                    done["dir"])
                for hook in [h for h in [cfg.get("webhook")] if h]:
                    threading.Thread(target=_post_text_bg, args=(hook, text), daemon=True).start()
            return self._send(status, answer)

        def do_POST(self):
            if self.path.split("?")[0] == "/api/capture":
                return self.do_capture()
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
            if path == "/api/capture/want":
                if not capture_rate_ok("want", self.client_ip()):
                    return self._send(429, {"ok": False, "error": "slow down"})
                return self._send(200, capture_want(root, _query(self.path), self.client_ip()))
            if path == "/api/capture/status":
                if not capture_rate_ok("part", self.client_ip()):
                    return self._send(429, {"ok": False, "error": "slow down"})
                have = capture_have(root, _query(self.path).get("ticket", ""))
                if have is None:
                    return self._send(404, {"ok": False, "error": "unknown or expired ticket"})
                return self._send(200, {"ok": True, "have": have})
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
    class Server(ThreadingHTTPServer):
        request_queue_size = 128   # socketserver's 5 refuses connections in a burst (nginx + mods)
    srv = Server(("127.0.0.1", a.port), make_handler(a.dir))
    print("cdmp-reports on 127.0.0.1:{} -> {}".format(a.port, a.dir), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
