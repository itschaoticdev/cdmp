# Reports receiver: Send logs + live log (DEPLOYED 2026-11-29)

One Python service, `tools/reports/cdmp_reports.py`, behind nginx on cdmp.breakneckhosting.com:

- `POST /api/report`: the launcher's **Send logs** button, and the mod's automatic crash upload
  (the previous session's log, once, when it shows a `Fault 0x` / `[Crash]` line and live logging is on).
  Saved to `C:\cdmp_reports\<id>\`.
- `POST /api/live`: the mod's **live log** (opt-in: `[report] live_log=1` in cdmp.ini, the launcher's
  "Share my log live" checkbox). A batch every ~3 s (at once on an ERR / Fault line), room codes removed
  on both sides. Appended to `C:\cdmp_reports\live\<date>-<time>-<name>-<session8>.log`.
  Limits: 1 MB / 2000 lines per request, 120 requests / 10 min per IP, 8 MB per session
  (the mod stops itself at 5 MB).

Discord (staff channel 🐞・cdmp-reports, webhook in `C:\cdmp_reports\config.json`): every report, one line per
new live session, and each distinct ERR / Fault line of a live session (at most 10 per session).

## Read live logs on the box

    py -3.12 -I C:\cdmp_reports\live_tail.py            # sessions, newest first (LIVE = written in the last 30 s)
    py -3.12 -I C:\cdmp_reports\live_tail.py 1 -f       # follow the newest
    py -3.12 -I C:\cdmp_reports\live_tail.py 287132b7 --grep "Fault|WRN|Enemy relay"

## How it runs (box)

- The service runs a COPY, not the dev tree: `C:\cdmp_reports\srv\cdmp_reports.py`
  (`C:\cdmp_reports` is Administrators + SYSTEM only). pm2 `cdmp-reports`:
  `pm2 start "C:\Program Files\Python312\python.exe" --name cdmp-reports -- -I C:\cdmp_reports\srv\cdmp_reports.py`
  then `pm2 save` (from Git Bash: PowerShell swallows the `--`).
- Update: copy the new `cdmp_reports.py` there (keep a `.bak-<date>`), copy `live_tail.py` to `C:\cdmp_reports\`,
  `pm2 restart cdmp-reports`.
- nginx: both `location = /api/report` and `location = /api/live` are in
  `C:\BtSoft\nginx\conf\vhost\cdmp.conf` (repo copy: `deploy/cdmp.conf`, snippet: `reports_nginx_location.conf`).
  `nginx -t`, then reload as SYSTEM (one-shot scheduled task; check new worker start times).
- Check:
  `curl -s -X POST https://cdmp.breakneckhosting.com/api/live -H "Content-Type: application/json" -d "{\"session\":\"<32 hex>\",\"lines\":[\"test\"]}"`
  -> `{"ok": true}`; then recycle the test file in `C:\cdmp_reports\live\`.

## Still to ship

The mod's live log (cdmp 0.4.5+) and launcher 0.6.4 (checkbox + Send logs) reach players only with the next
release (eSigner resets 12-01). Until then nothing arrives at /api/live from players.

Tests: `py -3.12 -I tools\reports\test_cdmp_reports.py`, `dotnet run -c Release` in launcher.tests,
`scripts\build.ps1` (unit tests `test_live_*`).
