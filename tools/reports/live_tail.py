"""Reads the mods' live logs on the box (POST /api/live of cdmp_reports.py).

    py -3.12 -I live_tail.py                  # sessions, newest first
    py -3.12 -I live_tail.py 1 -f             # follow the newest one (like tail -f)
    py -3.12 -I live_tail.py 0123abcd -n 200  # a session by the first characters of its id
    py -3.12 -I live_tail.py 1 --grep "Fault|WRN|Enemy relay"

Sessions live in <dir>\\live\\<date>-<time>-<name>-<session[:8]>.log (default C:\\cdmp_reports).
"""
import argparse
import os
import re
import sys
import time


def sessions(live_dir):
    try:
        names = [n for n in os.listdir(live_dir) if n.endswith(".log")]
    except OSError:
        return []
    paths = [os.path.join(live_dir, n) for n in names]
    return sorted(paths, key=os.path.getmtime, reverse=True)


def header(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.readline().strip()
    except OSError:
        return ""


def pick(paths, which):
    if which.isdigit() and 1 <= int(which) <= len(paths) and len(which) < 4:
        return paths[int(which) - 1]
    hits = [p for p in paths if os.path.basename(p)[:-4].endswith("-" + which[:8].lower())
            or which.lower() in os.path.basename(p).lower()]
    return hits[0] if hits else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("session", nargs="?", help="number from the list, or the session's first characters")
    ap.add_argument("-f", "--follow", action="store_true")
    ap.add_argument("-n", type=int, default=60, help="last N lines first (default 60)")
    ap.add_argument("--grep", help="only lines matching this regex")
    ap.add_argument("--dir", default=r"C:\cdmp_reports")
    a = ap.parse_args()
    live_dir = os.path.join(a.dir, "live")
    paths = sessions(live_dir)
    if not a.session:
        if not paths:
            print("no live sessions in", live_dir)
            return 0
        now = time.time()
        for i, p in enumerate(paths[:30], 1):
            age = now - os.path.getmtime(p)
            state = "LIVE" if age < 30 else "{:.0f} min ago".format(age / 60) if age < 7200 else time.strftime(
                "%m-%d %H:%M", time.localtime(os.path.getmtime(p)))
            print("{:>2}. [{:>12}] {:>8.1f} KB  {}".format(i, state, os.path.getsize(p) / 1024, os.path.basename(p)))
            print("      " + header(p)[:160])
        return 0
    path = pick(paths, a.session)
    if not path:
        print("no session", a.session)
        return 1
    rx = re.compile(a.grep) if a.grep else None
    print("==>", path)
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.readlines()
        shown = [l for l in lines if not rx or rx.search(l)]
        sys.stdout.write("".join(shown[-a.n:]) if a.n > 0 else "")
        sys.stdout.flush()
        if not a.follow:
            return 0
        try:
            while True:
                line = f.readline()
                if not line:
                    time.sleep(0.5)
                    continue
                if not rx or rx.search(line):
                    sys.stdout.write(line)
                    sys.stdout.flush()
        except KeyboardInterrupt:
            return 0


if __name__ == "__main__":
    sys.exit(main())
