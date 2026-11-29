# Send logs receiver (NOT deployed yet)

1. Pick the Discord channel (staff only). Channel settings > Integrations > Webhooks > New webhook,
   copy its URL into `C:\cdmp_reports\config.json`: `{"webhook": "https://discord.com/api/webhooks/..."}`.
   Without it reports are still saved in `C:\cdmp_reports\<id>\`.
2. `pm2 start "C:\Program Files\Python312\python.exe" --name cdmp-reports -- -I C:\cdmp\tools\reports\cdmp_reports.py`
   then `pm2 save`.
3. Paste `reports_nginx_location.conf` into `C:\BtSoft\nginx\conf\vhost\cdmp.conf` (inside server { }),
   `nginx -t`, reload as SYSTEM (scheduled task, see box notes).
4. Check: `curl -s -X POST https://cdmp.breakneckhosting.com/api/report -H "Content-Type: application/json" -d "{\"note\":\"deploy test\"}"`
   -> `{"ok": true, "id": 1}`.
5. Ship the launcher with the Send logs button (needs eSigner, resets 12-01).

Tests: `python -I tools\reports\test_cdmp_reports.py`, `dotnet run -c Release` in launcher.tests.
