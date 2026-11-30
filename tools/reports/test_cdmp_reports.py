"""python -I test_cdmp_reports.py - the report receiver, end to end on a free port (no Discord)."""
import json
import os
import sys
import tempfile
import threading
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cdmp_reports as r  # noqa: E402

fails = 0


def check(name, ok):
    global fails
    print(("ok   " if ok else "FAIL ") + name)
    fails += 0 if ok else 1


LOG = ("2026-11-29 01:00:00.000 INF Crimson Desert Multiplayer 0.4.3 (build C5733627, protocol 10)\n"
       "2026-11-29 01:00:01.000 INF Network: your room code is 7K3M-QX9P-2HTV-ZZ01 - give it to your friend\n"
       "2026-11-29 01:00:05.000 WRN Puppet: character number not where expected; not loaded\n"
       "2026-11-29 01:00:06.000 WRN Puppet: character number not where expected; not loaded\n")

rep, err = r.parse_report(json.dumps({"version": "0.6.4", "name": "rl", "note": "can't see him",
                                      "files": {"cdmp.log": LOG, "cdmp.ini": "[relay]\nroom=7K3M-QX9P-2HTV-ZZ01\n",
                                                "../../evil.txt": "x"}}).encode())
check("valid report parses", err is None)
check("room code removed from the log (all 4 groups)", "7K3M" not in rep["files"]["cdmp.log"] and "ZZ01" not in rep["files"]["cdmp.log"]
      and "is <room code> - give" in rep["files"]["cdmp.log"])
check("undashed code removed too", r.strip_secrets("cdmp.log", "code 7K3MQX9P2HTVZZ01 x") == "code <room code> x")
check("hex numbers kept", r.strip_secrets("cdmp.log", "+0x17=0x7FFFFFFFFFFFFFFF at 0000000140A021E0")
      == "+0x17=0x7FFFFFFFFFFFFFFF at 0000000140A021E0")
check("ordinary words kept", r.strip_secrets("cdmp.log", "Capture: user template") == "Capture: user template")
check("room code removed from cdmp.ini", "7K3M" not in rep["files"]["cdmp.ini"])
check("only known file names kept (no path tricks)", sorted(rep["files"]) == ["cdmp.ini", "cdmp.log"])
check("empty report refused", r.parse_report(b'{"files": {}}')[1] == "empty")
check("garbage refused", r.parse_report(b"\xff\x00")[1] == "not json")
check("too large refused", r.parse_report(b" " * (r.MAX_BODY + 1))[1] == "too large")
s = r.summary(rep, 7)
check("summary: id, header line, note", "#7" in s and "0.4.3" in s and "can't see him" in s)
check("summary: repeated warning listed once", s.count("character number not where expected") == 1)
check("summary fits Discord", len(r.summary(dict(rep, note="x" * 5000), 1)) <= 2000)
check("no @everyone pings possible", '"parse": []' in json.dumps({"parse": []}))

root = tempfile.mkdtemp()
srv = ThreadingHTTPServer(("127.0.0.1", 0), r.make_handler(root))
threading.Thread(target=srv.serve_forever, daemon=True).start()
url = "http://127.0.0.1:{}/api/report".format(srv.server_address[1])


def post(body, headers=None):
    req = urllib.request.Request(url, data=body, method="POST", headers=dict({"Content-Type": "application/json"}, **(headers or {})))
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            return resp.status, json.loads(resp.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


body = json.dumps({"version": "0.6.4", "name": "rl", "files": {"cdmp.log": LOG}}).encode()
code, res = post(body, {"CF-Connecting-IP": "203.0.113.5"})
check("POST -> 200 with an id", code == 200 and res.get("id") == 1)
saved = os.path.join(root, "0001")
check("saved to disk", os.path.isfile(os.path.join(saved, "cdmp.log")) and os.path.isfile(os.path.join(saved, "meta.json")))
check("real IP from Cloudflare header kept", json.load(open(os.path.join(saved, "meta.json")))["ip"] == "203.0.113.5")
code, res = post(body, {"CF-Connecting-IP": "203.0.113.5"})
check("ids count up", res.get("id") == 2)
for _ in range(10):
    code, res = post(body, {"CF-Connecting-IP": "203.0.113.9"})
check("rate limit per IP", code == 429)
code, res = post(b"{}", {"CF-Connecting-IP": "203.0.113.10"})
check("bad body -> 400", code == 400)

# ---- /api/live
live_url = url.replace("/api/report", "/api/live")
SID = "0123456789abcdef0123456789abcdef"


def live_post(obj, ip="198.51.100.1", raw=None):
    data = raw if raw is not None else json.dumps(obj).encode()
    req = urllib.request.Request(live_url, data=data, method="POST",
                                 headers={"Content-Type": "application/json", "CF-Connecting-IP": ip})
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            return resp.status, json.loads(resp.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


batch = {"session": SID, "version": "0.4.4 (build C341A18F)", "role": "guest", "name": "ka/rna..\\x", "dropped": 0,
         "lines": ["[21:31:59.603] INF [T1] Network: relay 1.2.3.4:37020 room Y3XQ-0790-YAN4-NHJ6 as guest",
                   "[21:40:30.799] ERR [T65916] Fault 0xC0000005 at exe+0x85F1D6 reading 0x116",
                   "multi\nline"]}
b, err = r.parse_live(json.dumps(batch).encode())
check("live: parsed", err is None and b["role"] == "guest" and len(b["lines"]) == 3)
check("live: room code stripped", "Y3XQ" not in b["lines"][0] and "<room code>" in b["lines"][0])
check("live: one line stays one line", b["lines"][2] == "multi line")
check("live: bad session refused", r.parse_live(json.dumps(dict(batch, session="../x")).encode())[1] == "bad session")
check("live: upper-case session refused", r.parse_live(json.dumps(dict(batch, session=SID.upper())).encode())[1] == "bad session")
check("live: lines must be strings", r.parse_live(json.dumps(dict(batch, lines=[1])).encode())[1] == "bad lines")
check("live: too many lines", r.parse_live(json.dumps(dict(batch, lines=["x"] * 2001)).encode())[1] == "bad lines")
check("live: long line cut", len(r.parse_live(json.dumps(dict(batch, lines=["y" * 9000])).encode())[0]["lines"][0]) == 2000)
check("live: odd role", r.parse_live(json.dumps(dict(batch, role="admin")).encode())[0]["role"] == "?")
check("live: file name safe", r.safe_name("ka/rna..\\x") == "ka_rna_x" and r.safe_name("") == "player")
check("live: alert key drops time+thread", r.alert_key(batch["lines"][1]).startswith("Fault 0xC0000005"))

code, res = live_post(batch)
check("live POST -> 200", code == 200 and res.get("ok"))
files = os.listdir(os.path.join(root, "live"))
check("live: one file per session", len(files) == 1 and files[0].endswith("-ka_rna_x-01234567.log"))
text = open(os.path.join(root, "live", files[0]), encoding="utf-8").read()
check("live: header", text.startswith("# CDMP live log | session " + SID) and "198.51.100.1" in text.splitlines()[0])
check("live: lines written, no room code", "Fault 0xC0000005" in text and "Y3XQ" not in text)
code, _ = live_post(dict(batch, dropped=7, lines=["second batch"]))
text = open(os.path.join(root, "live", files[0]), encoding="utf-8").read()
check("live: appended to the same file", code == 200 and text.rstrip().endswith("second batch") and len(os.listdir(os.path.join(root, "live"))) == 1)
check("live: dropped lines noted", "7 lines dropped" in text)
st, new, alerts = r.live_append(root, dict(b, lines=[batch["lines"][1].replace("21:40:30", "22:00:00")]), "x")[0]
check("live: repeated fault not alerted twice", not new and alerts == [])
code, _ = live_post(None, raw=b"not json")
check("live: garbage -> 400", code == 400)
r._live.clear()  # a server restart: the session's file is found again
code, _ = live_post(dict(batch, lines=["after restart"]))
check("live: restart keeps the file", code == 200 and len(os.listdir(os.path.join(root, "live"))) == 1)
r._live[SID]["bytes"] = r.LIVE_SESSION_CAP
code, res = live_post(dict(batch, lines=["over"]))
check("live: session cap -> 413", code == 413)
ok = [live_post(dict(batch, session="f" * 32, lines=["x"]), ip="198.51.100.77")[0] for _ in range(r.LIVE_IP_LIMIT[0] + 1)]
check("live: per-IP rate limit", ok[-1] == 429 and ok[0] == 200)

# ---- /api/rooms (public room list)
rooms_url = url.replace("/api/report", "/api/rooms")
ROOM = {"code": "01ab-cdef-ghjk-mnpq", "name": "Kody's\x07 room", "players": 1, "max": 2, "build": "6ab28f00",
        "version": "0.4.7"}


def rooms_post(obj, ip="192.0.2.1", raw=None):
    data = raw if raw is not None else json.dumps(obj).encode()
    req = urllib.request.Request(rooms_url, data=data, method="POST",
                                 headers={"Content-Type": "application/json", "CF-Connecting-IP": ip})
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            return resp.status, json.loads(resp.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


def rooms_get(query="", ip="192.0.2.50"):
    req = urllib.request.Request(rooms_url + query, headers={"CF-Connecting-IP": ip})
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            return resp.status, json.loads(resp.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


a, err = r.parse_announce(json.dumps(ROOM).encode())
check("rooms: announce parses", err is None and a["code"] == "01ABCDEFGHJKMNPQ" and a["build"] == "6AB28F00")
check("rooms: name cleaned", a["name"] == "Kody's room")
check("rooms: O/I/L typed like the mod", r.normalize_code("o1AB CDEF GHJK MNPL") == "01ABCDEFGHJKMNP1")
check("rooms: empty name gets a default", r.parse_announce(json.dumps(dict(ROOM, name=" ")).encode())[0]["name"] == "CDMP room")
check("rooms: long name cut", len(r.parse_announce(json.dumps(dict(ROOM, name="n" * 99)).encode())[0]["name"]) == 32)
for bad, why in [(dict(ROOM, code="ABCD-EFGH"), "bad code"), (dict(ROOM, code="ABCD-EFGH-JKMN-PQRU"), "bad code"),
                 (dict(ROOM, code=5), "bad code"), (dict(ROOM, players=0), "bad players"),
                 (dict(ROOM, players=3, max=2), "bad players"), (dict(ROOM, max=5), "bad players"),
                 (dict(ROOM, players=True), "bad players"), (dict(ROOM, build="6AB28F0"), "bad build"),
                 (dict(ROOM, build="zzzzzzzz"), "bad build"), (dict(ROOM, version="0.4.7<script>"), "bad version"),
                 (dict(ROOM, version=47), "bad version")]:
    check("rooms: refused " + why + " " + json.dumps(bad)[:40], r.parse_announce(json.dumps(bad).encode())[1] == why)
check("rooms: not json", r.parse_announce(b"\xff")[1] == "not json")
check("rooms: too large", r.parse_announce(b" " * (r.ROOMS_MAX_BODY + 1))[1] == "too large")

code, res = rooms_post(ROOM)
check("rooms POST -> 200", code == 200 and res.get("ok") and res.get("ttl") == 90)
code, res = rooms_get()
check("rooms GET lists it", code == 200 and len(res["rooms"]) == 1 and res["rooms"][0]["code"] == "01AB-CDEF-GHJK-MNPQ"
      and res["rooms"][0]["name"] == "Kody's room" and res["rooms"][0]["players"] == 1)
check("rooms GET has no IPs", "192.0.2.1" not in json.dumps(res) and "ip" not in res["rooms"][0])
code, res = rooms_post(dict(ROOM, name="Hijack", players=2), ip="192.0.2.99")
check("rooms: another address cannot take a listed code", code == 409)
code, _ = rooms_post(dict(ROOM, players=2))
check("rooms: the owner refreshes it", code == 200 and rooms_get()[1]["rooms"][0]["players"] == 2)
code, res = rooms_get("?build=6AB28F00")
code2, res2 = rooms_get("?build=00000000")
check("rooms: build filter", len(res["rooms"]) == 1 and len(res2["rooms"]) == 0)
code, _ = rooms_post({"code": ROOM["code"], "closing": True}, ip="192.0.2.99")
check("rooms: another address cannot close it", code == 409 and len(rooms_get()[1]["rooms"]) == 1)
code, _ = rooms_post({"code": ROOM["code"], "closing": True})
check("rooms: the owner closes it", code == 200 and len(rooms_get()[1]["rooms"]) == 0)
code, _ = rooms_post(None, raw=b'{"code": 1}')
check("rooms: bad body -> 400", code == 400)
code, _ = rooms_post(None, raw=b" " * 4000)
check("rooms: big body -> 413", code == 413)
# Expiry, per-address limit and the list cap (pure, with a clock).
r._rooms.clear()
t0 = 1_000_000.0
codes = [r.normalize_code(c * 16) for c in "23456789"]
for c in codes[:4]:
    check("rooms: listed " + c[:4], r.rooms_announce(dict(a, code=c), "198.18.0.1", now=t0) == (200, None))
check("rooms: per-address limit", r.rooms_announce(dict(a, code=codes[4]), "198.18.0.1", now=t0)[0] == 429)
check("rooms: other addresses still list", r.rooms_announce(dict(a, code=codes[4]), "198.18.0.2", now=t0)[0] == 200)
check("rooms: alive before 90 s", len(r.rooms_list(now=t0 + 89)) == 5)
r.rooms_announce(dict(a, code=codes[0]), "198.18.0.1", now=t0 + 60)
left = r.rooms_list(now=t0 + 91)
check("rooms: gone 90 s after the last announce", len(left) == 1 and left[0]["code"] == r.format_code(codes[0]))
check("rooms: a gone code is free for another address", r.rooms_announce(dict(a, code=codes[1]), "198.18.0.9", now=t0 + 91)[0] == 200)
saved = r.ROOMS_MAX
r.ROOMS_MAX = 2
check("rooms: list cap", r.rooms_announce(dict(a, code=codes[5]), "198.18.0.3", now=t0 + 91)[0] == 503)
r.ROOMS_MAX = saved
r._rooms.clear()
oks = [rooms_post(ROOM, ip="198.51.100.200")[0] for _ in range(r.ROOMS_POST_LIMIT[0] + 1)]
check("rooms: announce rate limit per address", oks[:-1] == [200] * r.ROOMS_POST_LIMIT[0] and oks[-1] == 429)
gets = [rooms_get(ip="198.51.100.201")[0] for _ in range(r.ROOMS_GET_LIMIT[0] + 1)]
check("rooms: list rate limit per address", gets[0] == 200 and gets[-1] == 429)
srv.shutdown()
print("ALL PASS" if not fails else "{} FAILED".format(fails))
sys.exit(1 if fails else 0)
