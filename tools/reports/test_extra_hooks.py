import json, os, tempfile, threading, time, urllib.request
from http.server import ThreadingHTTPServer
import cdmp_reports as r
sent = []
r.post_discord = lambda hook, rep, rid: sent.append(("report", hook))
r.post_discord_text = lambda hook, content: sent.append(("text", hook))
root = tempfile.mkdtemp()
json.dump({"webhook": "https://dev", "extra_report_webhooks": ["https://cdmp-crash"], "extra_live_webhooks": ["https://cdmp-live"]},
          open(os.path.join(root, "config.json"), "w"))
srv = ThreadingHTTPServer(("127.0.0.1", 0), r.make_handler(root))
threading.Thread(target=srv.serve_forever, daemon=True).start()
base = "http://127.0.0.1:{}".format(srv.server_address[1])
def post(path, body, ip):
    req = urllib.request.Request(base + path, data=json.dumps(body).encode(), method="POST",
                                 headers={"Content-Type": "application/json", "CF-Connecting-IP": ip})
    try: return urllib.request.urlopen(req, timeout=10).status
    except urllib.error.HTTPError as e: return e.code
print("report", post("/api/report", {"version": "0.6.4", "name": "x", "files": {"cdmp.log": "[00:00:00.000] INF hi\n"}}, "203.0.113.50"))
print("live", post("/api/live", {"session": "0123456789abcdef0123456789abcdef", "name": "x", "role": "host", "version": "0.5.38", "seq": 0,
                                 "lines": ["[00:00:00.000] INF hi"]}, "203.0.113.51"))
time.sleep(1)
print(sorted(sent))
ok = ("report", "https://dev") in sent and ("report", "https://cdmp-crash") in sent and ("text", "https://cdmp-live") in sent and ("text", "https://dev") in sent
# old config (webhook only) still works and sends nothing extra
sent.clear(); json.dump({"webhook": "https://dev"}, open(os.path.join(root, "config.json"), "w"))
post("/api/report", {"version": "0.6.4", "name": "y", "files": {"cdmp.log": "[00:00:00.000] INF hi\n"}}, "203.0.113.52"); time.sleep(1)
print(sent); ok = ok and sent == [("report", "https://dev")]
print("PASS" if ok else "FAIL")
