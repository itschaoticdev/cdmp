"""Whose next CDMP session we want a packet capture of (capture on request, cdmp_reports.py /api/capture).

  py -3.12 -I capture_rules.py add NAME [--role guest|host|any] [--count 1] [--days 7] [--note "enemies at origin"]
  py -3.12 -I capture_rules.py list         rules + tickets (asked, parts in, done)
  py -3.12 -I capture_rules.py remove NAME

NAME is the player name in their launcher (it's in the live-log file name), any case; "*" = anyone.
Each game start of a matching player spends one of --count and records that session; the capture
arrives at their next start. [--dir C:\\cdmp_reports]
"""
import argparse
import json
import os
import sys
import time

sys.stdout.reconfigure(encoding="utf-8", errors="replace")


def load(path, default):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def save(path, obj):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(obj, f, indent=1)
    os.replace(tmp, path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=("add", "list", "remove"))
    ap.add_argument("name", nargs="?")
    ap.add_argument("--role", default="any", choices=("any", "host", "guest"))
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--days", type=float, default=7)
    ap.add_argument("--note", default="")
    ap.add_argument("--dir", default=r"C:\cdmp_reports")
    a = ap.parse_args()
    rpath = os.path.join(a.dir, "capture_rules.json")
    rules = load(rpath, {}).get("rules") or []
    now = time.time()
    if a.cmd in ("add", "remove") and not a.name:
        ap.error("NAME is needed")
    if a.cmd == "add":
        rules = [r for r in rules if str(r.get("name", "")).casefold() != a.name.casefold()]
        rules.append({"name": a.name, "role": a.role, "left": a.count, "until": int(now + a.days * 86400),
                      "note": a.note, "added": int(now)})
        save(rpath, {"rules": rules})
        print("added: {} ({}), {} capture(s), until {}".format(a.name, a.role, a.count,
                                                              time.strftime("%m-%d %H:%M", time.localtime(now + a.days * 86400))))
    elif a.cmd == "remove":
        keep = [r for r in rules if str(r.get("name", "")).casefold() != a.name.casefold()]
        save(rpath, {"rules": keep})
        print("removed {} rule(s)".format(len(rules) - len(keep)))
    else:
        print("rules:")
        for r in rules:
            live = r.get("left", 0) > 0 and r.get("until", 0) > now
            print("  {:20} {:5} left {}  until {}  {}  {}".format(
                r.get("name"), r.get("role"), r.get("left"), time.strftime("%m-%d %H:%M", time.localtime(r.get("until", 0))),
                "ACTIVE" if live else "done/expired", r.get("note", "")))
        tickets = load(os.path.join(a.dir, "capture_tickets.json"), {})
        print("tickets:")
        for t, v in sorted(tickets.items(), key=lambda kv: kv[1].get("created", 0)):
            d = os.path.join(a.dir, "captures", v.get("dir", ""))
            parts = len([n for n in os.listdir(d) if n.startswith("part_")]) if os.path.isdir(d) else 0
            state = "DONE {} MB -> {}".format(v.get("bytes", 0) >> 20, d) if v.get("done") else \
                "{} of {} parts in".format(parts, v.get("of", "?")) if v.get("of") else "recording / not sent yet"
            print("  {} {} {:16} {:5} {}".format(t[:8], time.strftime("%m-%d %H:%M", time.localtime(v.get("created", 0))),
                                                v.get("name"), v.get("role"), state))
    return 0


if __name__ == "__main__":
    sys.exit(main())
