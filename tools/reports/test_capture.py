"""python -I test_capture.py - capture on request (/api/capture*), end to end on a free port (no Discord).
Windows only: frames are compressed with the real LZMS (cabinet.dll), like the mod."""
import json
import os
import random
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cdmp_reports as r  # noqa: E402
import capture_unpack as cu  # noqa: E402

fails = 0


def check(name, ok):
    global fails
    print(("ok   " if ok else "FAIL ") + name)
    fails += 0 if ok else 1


root = tempfile.mkdtemp()
srv = ThreadingHTTPServer(("127.0.0.1", 0), r.make_handler(root))
threading.Thread(target=srv.serve_forever, daemon=True).start()
base = "http://127.0.0.1:{}".format(srv.server_address[1])


def call(method, path, body=None, ip="203.0.113.9"):
    req = urllib.request.Request(base + path, data=body, method=method,
                                 headers={"X-Real-IP": ip, "Content-Type": "application/octet-stream"})
    try:
        with urllib.request.urlopen(req, timeout=20) as resp:
            return resp.status, json.loads(resp.read())
    except urllib.error.HTTPError as e:
        try:
            return e.code, json.loads(e.read())
        except ValueError:
            return e.code, {}
    except ConnectionError:
        return 0, {}   # refused before the body was read (the 413 never reached us)


def want(name, role="guest", ip="203.0.113.9"):
    return call("GET", "/api/capture/want?name={}&role={}&build=6B1B65C1&version=0.5.113".format(
        urllib.request.quote(name), role), ip=ip)


# --- rules
now = time.time()
r.save_rules(root, [{"name": "HAMTARO", "role": "guest", "left": 1, "until": now + 3600, "note": "enemies at origin"},
                    {"name": "A K A", "role": "host", "left": 2, "until": now + 3600},
                    {"name": "old", "role": "any", "left": 1, "until": now - 1}])
st, a = want("someone")
check("a player nobody asked about: record false", st == 200 and a == {"ok": True, "record": False})
st, a = want("A K A", role="guest")
check("role filter: a host rule doesn't match a guest", a["record"] is False)
st, a = want("old")
check("an expired rule doesn't match", a["record"] is False)
st, a = want("hamtaro")
ticket = a.get("ticket", "")
check("named player (any case) gets a ticket", st == 200 and a["record"] is True and r.TICKET_RE.match(ticket))
st, a = want("HAMTARO")
check("the rule's one capture is spent: next start not asked", a["record"] is False)
st, a = want("A K A", role="host")
check("names with spaces match", a["record"] is True)

# --- a fake 20 MB capture, 3 parts
rnd = random.Random(7)
raw = b"CDPK" + (2).to_bytes(4, "little") + (0x6B1B65C1).to_bytes(4, "little") + bytes(
    rnd.choice(b"\x00\x01\x02\xA5\xFF") for _ in range(20 * 1024 * 1024 - 12))
B = r.CAPTURE_BLOCK
blocks = [raw[i:i + B] for i in range(0, len(raw), B)]
of = len(blocks)


def frame(i):
    c = cu.lzms_compress(blocks[i])
    return (b"CDZ1" + i.to_bytes(4, "little") + of.to_bytes(4, "little") + len(blocks[i]).to_bytes(4, "little")
            + len(c).to_bytes(4, "little") + c)


def send(i, t=None, body=None, raw_len=None):
    return call("POST", "/api/capture?ticket={}&part={}&of={}&raw={}".format(
        t or ticket, i, of, raw_len if raw_len is not None else len(blocks[i])), body if body is not None else frame(i))


check("3 parts for 20 MB", of == 3)
st, a = call("GET", "/api/capture/status?ticket=" + ticket)
check("status before anything: no parts", st == 200 and a["have"] == [])
st, a = send(2)
check("last part first is fine", st == 200 and a == {"ok": True, "done": False})
st, a = send(0)
check("part 0", st == 200 and a["done"] is False)
st, a = call("GET", "/api/capture/status?ticket=" + ticket)
check("status lists what is in (resume)", a["have"] == [0, 2])
st, a = send(1, body=frame(0))
check("a frame for another part is refused", st == 400)
bad = bytearray(frame(1))
bad[0:4] = b"XXXX"
st, a = send(1, body=bytes(bad))
check("a frame without the magic is refused", st == 400)
st, a = send(1, raw_len=5)
check("raw length must match the frame", st == 400)
st, a = send(1, t="0" * 32)
check("unknown ticket: 404 (the mod gives up)", st == 404)
st, a = call("POST", "/api/capture?ticket=../../x&part=0&of=1&raw=1", b"CDZ1")
check("garbage ticket refused", st in (400, 404))
st, a = send(1)
check("all parts in: done", st == 200 and a["done"] is True)
tickets = json.load(open(os.path.join(root, "capture_tickets.json"), encoding="utf-8"))
d = os.path.join(root, "captures", tickets[ticket]["dir"])
check("joined into capture.cdz, parts gone", os.path.isfile(os.path.join(d, "capture.cdz"))
      and not [n for n in os.listdir(d) if n.startswith("part_")])
meta = json.load(open(os.path.join(d, "meta.json"), encoding="utf-8"))
check("meta keeps name/note, never the IP", meta["name"] == "hamtaro" and meta["note"] == "enemies at origin"
      and "ip" not in meta)
with open(os.path.join(d, "capture.cdz"), "rb") as f:
    back = cu.unpack(f.read())
check("unpacks to the exact capture", back == raw)
comp = os.path.getsize(os.path.join(d, "capture.cdz"))
print("     ({} MB -> {} KB)".format(len(raw) >> 20, comp >> 10))
st, a = send(1)
check("a part sent again after done: ok, nothing changes", st == 200 and a["done"] is True)
st, a = call("GET", "/api/capture/status?ticket=" + ticket)
check("status after done: all parts", a["have"] == [0, 1, 2])
st, a = call("POST", "/api/capture?ticket={}&part=0&of=1&raw=1".format(ticket), b"x" * (r.CAPTURE_PART_MAX + 1))
check("too large body: refused (413)", st in (413, 0))

# expiry
tickets = json.load(open(os.path.join(root, "capture_tickets.json"), encoding="utf-8"))
t2 = [t for t, v in tickets.items() if v["name"] == "A K A"][0]
tickets[t2]["expires"] = int(time.time()) - 5
json.dump(tickets, open(os.path.join(root, "capture_tickets.json"), "w", encoding="utf-8"))
st, a = call("GET", "/api/capture/status?ticket=" + t2)
check("expired ticket: 404", st == 404)

# rate limit on asks
r._capture_hits.clear()
codes = [want("nobody", ip="198.51.100.77")[0] for _ in range(r.CAPTURE_WANT_LIMIT[0] + 2)]
check("asks are rate limited per address", codes.count(429) == 2)

print("CAPTURE {} ({} failed)".format("PASS" if not fails else "FAIL", fails))
sys.exit(1 if fails else 0)
