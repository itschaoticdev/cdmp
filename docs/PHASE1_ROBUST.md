# Phase 1: robustness (branch `phase1-robust`)

Six small features that make a co-op session survive and explain itself
better. Ideas come from a study of another co-op project's design (their code
was never used: it has no license); the code here is our own. Everything
that can be tested without the game is pure logic in `src/common/` with unit
tests in `tests/phase1_robust_tests.inc`.

No protocol bump: the only wire change is a new reliable kind
(`RelKind::Loading = 9`). Builds before this one acknowledge it and drop it
(`kMaxRelKind` was 8; `ClientSession` counts it in `stats().unknown_kinds`),
so mixed versions still connect and play as before.

## 1. Loading notice

- **What:** when our loading screen starts or ends (`sniffer_world_loading()`,
  i.e. `GameLoadingStartReq` until 1.5 s after `LoadingCompleteAck`), co-op
  sends `RelKind::Loading` with one byte (1 = started, 0 = ended). It is sent
  again after every (re)connection if we are loading at that moment.
- **Receiver** (`PeerLoadWatch`, `src/common/peer_loading.h`): from "started"
  the session timeout is 60 s (or the base timeout if that is larger). After
  "ended" it goes back to the base timeout once the other player's traffic
  flows again (a datagram later than the notice, within the last second, at
  least 1 s after the end), or 10 s after the end at most. A start that never
  ends expires after 5 min. A link loss or a new partner resets it.
- **Shown:** F8 panel "`<name>` is loading..." (Spanish too); log lines
  `Co-op: '<name>' is loading` / `finished loading`, `Co-op: session timeout
  60 s while the other player loads` / `... 5 s again`, and `Co-op: told the
  other player our loading screen started/ended`.
- **Session API:** `ClientSession::set_timeout_ms(ms)` / `timeout_ms()` (at
  least 1 s). Nothing else in `ClientSession` changed.

## 2. Adaptive playout delay

`PlayoutDelay` (`src/common/playout_delay.h`), used by `CoopLink`:

- lateness of each of the other player's timestamped events = (our game clock
  on arrival - its timestamp) - the applied clock offset (`ClockMapper`,
  which already includes the fastest transit);
- target = worst lateness of the current or previous 10 s window x 1.15 + 8 ms,
  clamped to [`delay_floor_ms`, `delay_ms`]; the cap until anything was measured;
- the delay in use moves towards the target by at most 10 % of the time that
  passed (the replay runs at 0.9x-1.1x, so timestamps never step back and the
  client drops nothing);
- it snaps to the target when more than 300 ms off, and when the other player
  jumps more than 15 m between two positions (teleport, fast travel: the copy
  jumps anyway);
- gaps: when no event came for more than 250 ms the delay holds still, and the
  first event after such a gap is not counted as lateness (it measures the
  stall, not jitter). The puppet's own climb gap filling
  (`fill_gap_before`) is unchanged: it still needs a delay longer than the gap
  to be fully smooth, which is why the floor is configurable.
- reset (new partner / link lost): back to the cap, history cleared.

The value replaces the fixed `delay_ms` everywhere co-op used it (puppet
events, enemy copies, guest hits, ordered relays). `floor = delay_ms` is the
old fixed behaviour (cdmp found long delays make climb-ups smoother: set
`delay_floor_ms=300` with `delay_ms=300` to keep it). The 5 s log line
`co-op: ...` now shows `playout delay X ms (target, worst late, range, snaps)`;
the F8 traffic line shows the delay too.

## 3. Traffic statistics

`TrafficStats` (`src/common/traffic_stats.h`), fed in `run_network` with
every datagram sent and every datagram accepted from the peer (so resends and
acks count):

- per kind: each `EventKind` (`ev:Move`...), each `RelKind` (`rel:Spawn`...),
  `State`, `RelAck`, `Control` (hello/ping/pong/bye); packets, payload bytes
  (event payload / reliable chunk / body) and wire bytes (datagram + known
  per-datagram transport overhead: UDP 28, relay 28 + 13 header + 32 cipher;
  Steam unknown, then wire = our datagram and the log line says so);
- 1 s windows (F8) and 30 s windows (log);
- ping p50/p95 from our Ping/Pong round trips (last 30 s), loss and the
  longest loss streak from the peer's header sequence numbers (a late packet
  is given back; a jump of more than 1000 is a restarted peer, not a loss).

F8 panel: one line `Traffic: up/down KB/s | ping p50 p95 | lost (streak) |
delay`, then the top 5 kinds of the last second. Log, every 30 s (only with
traffic): `Net: Traffic 30 s: ... | top: ...`.

## 4. Save backup

`[coop] save_backup=1` (default): at the first co-op connection of a game
session (before the other player's character or data reach our game),
`save_backup_start_once()` (`src/mod/save_backup_task.cpp`) starts a
below-normal-priority worker thread that copies
`%LOCALAPPDATA%\Pearl Abyss\CD\save` to
`%LOCALAPPDATA%\Pearl Abyss\CD\save_cdmp_backups\<yyyymmdd-hhmmss>\` and keeps
the newest 5. The logic (`src/common/save_backup.h`) is tested on a real
temporary folder:

- the copy goes to `<name>.partial` and is renamed when complete; leftovers
  of a cut copy are removed next time; only folders named like ours are ever
  deleted, and the backup just made is never deleted (even if the clock went
  back); a second backup in the same second gets `-2`;
- skipped (and logged) if the save folder is missing or bigger than 4 GB;
- the thread holds a reference to the mod (`FreeLibraryAndExitThread`), so a
  host that unloads the mod cannot pull the code from under it.

## 5. `[net] debug_no_timeout`

`debug_no_timeout=1` sets the session timeout to 1 h instead of 5 s (for a
game or peer stopped in a debugger); the log warns about it. Default 0. The
loading notice never lowers it (60 s is the minimum while the peer loads).

## 6. Exit marker

`cdmp_last_exit.txt` next to `cdmp.log` (`src/mod/last_exit.cpp`, format and
parsing in `src/common/exit_marker.h`): `clean=0` with uptime, number of
`Fault` lines `crash_log` wrote, start time, version and the last co-op state
(`connected to 'Bob' as guest, other player loaded, in world`), rewritten
when the state changes or every 30 s; every write is a temporary file renamed
over the marker. A clean exit writes `clean=1`:

- test host: `cdmp::stop()`;
- game: `DllMain(DLL_PROCESS_DETACH)` with `reserved != nullptr` (process
  exit). This is the one exception to "no work in DllMain": preformatted
  buffers, no allocation, `TryAcquireSRWLockExclusive` only (a thread killed
  while holding the lock would otherwise hang the exit), kernel32 file calls.

At the next start, a marker with `clean=0` gives the log line
`Last exit: previous run did not exit cleanly (uptime ..., last state ...,
N fault line(s) logged, started ..., version)`. That line goes out with the
live log, and when the previous session's log is uploaded as a crash report
(`live_log.cpp`, unchanged trigger) the same note is put on top of it.

## ini keys (all new)

| Section | Key | Default | Meaning |
|---|---|---|---|
| `[coop]` | `delay_ms` | 300 | now the **largest** playout delay (was: the fixed one) |
| `[coop]` | `delay_floor_ms` | 200 | smallest playout delay (200 = the old fixed kit value, so it only grows on bad links); = `delay_ms` for a fixed delay |
| `[coop]` | `save_backup` | 1 | copy the save folder before co-op (newest 5 kept) |
| `[net]` | `debug_no_timeout` | 0 | 1 = session timeout 1 h instead of 5 s |

The default `cdmp.ini` (written by `config.cpp`) and the kit templates
(`kit/coop/*`, `kit/public/*`) have the new keys; the kits go from a fixed
`delay_ms=200` to the adaptive 120-300 ms. `kit/public/README.txt` and
`LEEME.txt` mention the automatic backup (a manual copy is still advised).

## Files

- New, pure + tested: `src/common/playout_delay.h`, `traffic_stats.h`,
  `peer_loading.h`, `save_backup.h`, `exit_marker.h`;
  `tests/phase1_robust_tests.inc`.
- New, mod: `src/mod/last_exit.{h,cpp}`, `src/mod/save_backup_task.{h,cpp}`.
- Changed: `src/common/protocol.h` (RelKind::Loading), `client_session.{h,cpp}`
  (timeout setter), `src/mod/net/coop.{h,cpp}`, `src/mod/mod.{h,cpp}`,
  `dllmain.cpp`, `config.{h,cpp}`, `crash_log.{h,cpp}` (fault count),
  `live_log.{h,cpp}`, `render/hud.{h,cpp}`, `CMakeLists.txt` (two mod
  sources), `tests/tests.cpp`, kit templates and readmes.

## Tests

`cdmp_tests` (ctest `unit`): 7 new test functions, 131 new checks
(playout delay maths, windows, snap, teleport, hold; traffic classification,
windows, loss/reorder/restart, percentiles, log line; loading watch timings;
session timeout setter; Loading kind delivered and a newer kind still dropped;
save backup naming, rotation and a real copy in a temporary folder; exit
marker format/parse/note). Mutation check: 15 hand-made mutants of the new
logic (nudge rate, factor, hold, gap skip, window roll, teleport, reorder
give-back, restart gap, loading restore conditions, rotation keep, name
check, marker validation, session timeout) - all are caught.

Smoke test without the game (`cdmp_host` + `cdmp_peer --mode relay --loss 5
--jitter 20`): the 30 s traffic line shows ~4.5 % loss and the ping
percentiles; a clean stop writes `clean=1`; killing `cdmp_host` leaves
`clean=0` and the next start logs the note; `debug_no_timeout=1` keeps the
session 15 s after the peer stopped; the default `cdmp.ini` has the new keys.

## Only verifiable in the game

- That `sniffer_world_loading()` edges match real loading screens (fast
  travel, death, save load) and that the peer's timeout really is raised and
  restored (watch the `Co-op: session timeout` lines on both PCs).
- How the adaptive delay feels: climb-ups with the delay near the floor
  (gap filling needs a delay longer than the climb gap; if they look worse,
  raise `delay_floor_ms`), and the snap on fast travel.
- That the game exits through `ExitProcess` (so `DLL_PROCESS_DETACH` runs and
  normal quits are marked clean). If every normal quit is reported as unclean,
  the game ends itself with `TerminateProcess` and the marker needs another
  exit hook.
- The save backup on a real save folder (size, time, the copy while the game
  may be writing; it runs at connection time, normally not during a save).
- The F8 panel layout with the extra traffic lines.
- Steam wire overhead is not known: Steam traffic shows datagram bytes only.
