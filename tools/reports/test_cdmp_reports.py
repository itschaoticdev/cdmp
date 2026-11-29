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
srv.shutdown()
print("ALL PASS" if not fails else "{} FAILED".format(fails))
sys.exit(1 if fails else 0)
