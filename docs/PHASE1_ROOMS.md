# Phase 1: relay rooms, kick and ban, reasons, public room list

Branch `phase1-rooms` (from `port-3840` at `f307ecd`). This phase adds what the network
side needs before the mod can show more than one other player (phase 2). The mod itself
still shows **one** other player: a host opens its relay room with one guest place.

Our own design and code. Other projects (ReadyM's OB:MP / WukongMP) were looked at for
ideas only; none of their code is used.

## What changed

1. **Relay rooms of up to 4 players** (one host, up to 3 guests), a new relay frame
   version 2. Version 1 (0.4.x clients) is unchanged and still served, also inside the
   same room as version-2 players.
2. **Kick and ban.** At the relay: the host sends `Kick(slot, minutes)`; the relay drops
   that player and refuses its address in that room for up to a day. In the session: a
   host can refuse players by name or SteamID64 from a ban list file.
3. **Reason codes and a retry rule.** `Bye` and the new `Refused` carry a reason; a guest
   keeps trying after some reasons (with a growing pause) and stops after others.
4. **Public room list.** A host may list its room (`[relay] public=1`); the reports server
   keeps the list; the launcher shows it as "Servers".
5. **Test tool.** `cdmp_peer --drop-after S [--drop-for S]` goes silent without a Bye.

## Wire formats

### Relay frames (`src/common/relay.h`)

Every datagram: `'C' 'D' 'R' version | type | room id (8) | body`. Room id = first 8
bytes of SHA-256("cdmp-room-v1" + code), as before. Everything players send each other is
sealed with `RoomCipher` (AES-256-GCM); the relay never sees inside.

| Type | Version 1 body (unchanged) | Version 2 body |
|---|---|---|
| Join (1) | role (1 host, 2 guest), zero padding to 64 bytes | role, max guests (host: 1..3), token u64 LE (0 = none yet), zero padding to 64 bytes |
| Data (2) | sealed bytes, to "the other player" | target slot (guest: 0 = host; host: 1..3 or 0xFF = all guests), sealed bytes |
| Leave (3) | - | - |
| Kick (4) | (does not exist: dropped) | slot (1..3), minutes u16 LE (0 = remove without ban; capped at 1440) |
| JoinAck (0x81) | status, peer present (0/1) | status, our slot (0xFF = none), present mask (bit i = slot i), max guests, token u64 LE |
| Peer (0x82) | peer present (0/1) | slot that changed, present (0/1), present mask |
| Forward (0x83) | sealed bytes | sender slot, sealed bytes |

Statuses: 0 ok, 1 room taken, 2 no host, 3 room full, 4 relay busy, **5 kicked**,
**6 banned** (5 and 6 are new; a 0.4.x client shows them as "unknown").

Rules kept from version 1:

- **Anti-amplification.** A Join is padded to 64 bytes and every answer is smaller (a
  version-2 JoinAck is 25 bytes, a Peer 16). A broadcast (`Data` to 0xFF) sends at most
  **one** copy toward an address that has not proven it receives from the relay: each
  JoinAck carries a token (SipHash-2-4 of room id + address under a random relay key); a
  guest that echoes it in its next Join is "verified" and gets every broadcast. The
  transport echoes it at once, so a real guest is verified within one round trip.
- **Per-IP hosting cap** (8 rooms per address) and the **per-endpoint rate limit**
  (400 packets/s, burst 800) are unchanged. Guests can only send to the host; the host
  to one slot or all.
- Slots time out after 15 s without a Join or Data.

Mixed rooms: the relay writes each frame in the version of the player it goes to.

- New host, old guest: the old guest gets version-1 frames, the host sees it as slot 1.
  At most one version-1 guest per room (it cannot be verified, so it is the one
  unverified broadcast receiver).
- Old host, new guest: the room has one guest place; the host's version-1 Data goes to
  that guest, the guest's Data reaches the host as a version-1 Forward. An old host cannot
  kick.

Bans are kept per room (16 addresses at most, 4096 rooms), outlive the room (a host
restarting does not lift them) and only stop **new** places: other players already in the
room from the same address (one home, one NAT) keep theirs.

### Relay transport (`src/common/relay_transport.h`)

- Speaks version 2; if the relay never answers it (an old relay), it alternates with
  version 1 after three tries and locks on whichever answers first.
- The single-peer API is unchanged for the mod: a guest sends to and receives from the
  host (`PeerAddr::relay()`); a host receives from `PeerAddr::relay_slot(n)` and sends to
  that slot, or to all guests with `PeerAddr::relay()`.
- New: `slot()`, `present_mask()`, `guests()`, `take_slot_events()`, `kick(slot, minutes)`,
  `stopped()`, `retry_again()`, `Options{max_guests, version}`.
- One replay window per guest slot on the host (each guest has its own cipher session).
- Retry: refused Joins (full, no host, taken, busy) are retried 1 s x refusals apart, at
  most 5 s, starting over once admitted. After **Kicked** or **Banned** it sends no more
  Joins until `retry_again()`.

### Session (`src/common/protocol.h`, `client_session.h`)

`proto::kVersion` stays **10**: no existing message changed its layout.

- `Bye` may carry one byte, the reason. A Bye without it (every older peer) reads as
  Unknown. A Bye with a reason is always followed by a plain Bye: an older peer drops the
  first as malformed (its decoder wants an empty Bye) and acts on the second; a newer one
  acts on the first and ignores the second, and also takes a reason that arrives just
  after the plain Bye (reordered).
- New type `Refused = 6`: one byte, the reason. An older peer drops it as malformed and
  keeps saying Hello, which is what it did before (it just does not learn why).
- Reasons (`proto::Reason`): Unknown 0, Timeout 1 (local), PeerQuit 2, VersionMismatch 3
  (local, from a Welcome of another protocol), BuildMismatch 4, RoomFull 5, Kicked 6,
  Banned 7, DuplicateIdentity 8. Unknown values read as Unknown.
- Retry rule (guest): keeps saying Hello after Unknown, Timeout, PeerQuit and RoomFull,
  1 s x attempt apart, at most 5 s, reset by a successful connection; **stops** after
  VersionMismatch, BuildMismatch, Kicked, Banned and DuplicateIdentity, with the reason in
  `peer_problem()` / `last_reason()` (the overlay and the log show `peer_problem()`), until
  `retry_again()`.
- Host side: `set_refuse_list` (Banned), `set_require_same_build` (BuildMismatch; off by
  default, so a different build is still only a warning as today), `set_identity_in_use`
  (DuplicateIdentity; a hook for phase 2's player list), `disconnect(now, reason)`.
  Refusals are answered at most once a second and are never larger than the Hello.
- The mod: a host that already has its player answers other Hellos with `Refused(RoomFull)`;
  a guest the relay reports kicked or banned stops its session too.

### Ban list file (`src/common/refuse_list.h`, `src/mod/config.cpp`)

`[net] ban_list=cdmp_bans.txt` (empty = off, the default): a file next to `cdmp.ini`, only a
file name (no paths). One entry per line, `#` starts a comment line, blank lines ignored.
17 digits = SteamID64 (only known on the Steam transport), anything else = a player name
(case-insensitive; names are chosen by players, so a name entry is weak). At most 1000
entries, 256 KB. A refused player on the relay is also kicked there for 10 minutes so it
does not hold the room's guest place.

### Public room list (`tools/reports/cdmp_reports.py`)

In memory, opt-in by the host.

- `POST /api/rooms` `{"code", "name", "players", "max", "build", "version"}` (or
  `{"code", "closing": true}`): code normalized like the mod; name printable ASCII, 32
  characters ("CDMP room" if empty); players 1..max, max 2..4; build = game PE timestamp,
  8 hex; version `0.4.7`-style. Body at most 2 KB. A room is gone 90 s after its last
  announce. Only the address that first listed a code may refresh or close it (409
  otherwise). At most 4 rooms per address (429) and 1000 in all (503). 30 announces per
  10 minutes per address.
- `GET /api/rooms[?build=XXXXXXXX]` -> `{"ok": true, "rooms": [{"code", "name", "players",
  "max", "build", "version", "age"}], "ttl": 90}`. No IPs. 60 fetches per minute per address.
- The mod (`src/mod/room_announce.cpp`, its own thread, WinHTTP like `live_log.cpp`)
  announces every 60 s while it holds the room on the relay, 10 s after the player count
  changes, and sends `closing` when the game exits. Only for `transport=relay`,
  `role=host`, `[relay] public=1`; `public_name` (empty = player name).
- No relay address is announced: listed rooms are on the default relay, so a listing
  cannot send players to someone else's relay.
- A public room's code is public: anyone can join. Kick/ban and the ban list are the
  host's tools.

The launcher: Join mode shows "Servers (public games)" with Refresh and Join selected
(fills the room code); other game builds and full rooms are greyed and sorted last. Host
mode has "List my game publicly" and a name (written to `[relay] public` /
`public_name`, never for a guest).

## Files

| Area | Files |
|---|---|
| Relay | `src/common/relay.h/.cpp`, `tools/relay/main.cpp` |
| Transport | `src/common/relay_transport.h/.cpp`, `src/common/transport.h` (`PeerAddr::relay_slot`) |
| Session | `src/common/protocol.h/.cpp`, `src/common/client_session.h/.cpp`, `src/common/refuse_list.h/.cpp` |
| Mod | `src/mod/config.h/.cpp`, `src/mod/mod.cpp`, `src/mod/room_announce.h/.cpp`, `src/common/room_list.h/.cpp` |
| Reports server | `tools/reports/cdmp_reports.py`, `tools/reports/test_cdmp_reports.py` |
| Launcher | `launcher/Rooms.cs` (new), `launcher/MainForm.cs`, `launcher/Session.cs`, `launcher.tests/Program.cs` |
| Test tool | `tools/peer_sim/main.cpp` |
| Tests | `tests/relay_rooms_tests.inc`, `tests/session_refuse_tests.inc`, `tests/room_list_tests.inc` (new), `tests/tests.cpp`; `tests/relay_tests.inc` unchanged (the version-1 rules) |

## Deploying later (not done in this phase)

Order matters: **relay first**, then the reports server, then mod and launcher.

1. **Relay.** Build `cdmp_relay.exe` from this branch and replace the running one (same port
   37020). Rooms and bans are in memory, so a restart drops current rooms; players'
   transports rejoin within seconds. 0.4.x clients keep working (version 1). New clients
   also work with the old relay (they fall back to version 1, without slots or kick), so
   the order is safer than required, but kick and the relay's Kicked/Banned only exist on
   the new relay.
2. **Reports server.** Replace `cdmp_reports.py` (the live copy runs on 127.0.0.1:37021
   behind nginx). nginx must also pass `location /api/rooms` (GET and POST) to it, like
   `/api/report` and `/api/live`; the real client IP still comes from `CF-Connecting-IP` /
   `X-Real-IP`. Restart its pm2 process. The room list lives in memory: after a restart it
   fills again within one announce interval (60 s).
3. **Mod and launcher.** Version bumps, signing and packaging as usual (not part of this
   phase). The mod's default config keeps `public=0` and `ban_list=` empty.

## Compatibility

- 0.4.x client with the new relay: unchanged behaviour (tested: the original relay tests
  run untouched, plus mixed-version rooms in both directions).
- New client with a 0.4.x relay: falls back to frame version 1 (tested with a relay that
  drops version-2 frames).
- New session with a 0.4.x peer (same protocol 10): connects as before. The 0.4.x peer
  ignores `Refused` and reason Byes but still gets the plain Bye that follows. A 0.4.x
  guest refused by a new host keeps saying Hello (as before) without learning why.
- Hello retries now back off (1 s, 2 s ... 5 s) instead of every second, so a guest that
  started long before the host may need up to 5 s more to connect.

## Tested here (no game)

- C++ unit tests (`ctest`): relay core version 2 (slots, broadcast/unicast, token
  verification, kick/ban/expiry/cap, same-address keep-alive, per-IP cap, rate limit),
  mixed versions both ways, real-socket transport runs (3 guests, kick, backoff timing,
  old-relay fall-back, old host + new guest), SipHash vectors, ban list parsing, every
  reason in Refused and Bye against the stop/continue table, backoff timing, Bye
  compatibility in both orders, the silent-drop reconnection, the announce body.
- Launcher checks (`dotnet run` in `launcher.tests`, with `CDMP_UNSIGNED=1` for a dev
  build): ini options, room list parsing, HTTP errors.
- Python (`py -3.12 -I tools/reports/test_cdmp_reports.py`): every /api/rooms rule over a
  real HTTP server on a free port.
- Mutation checks on the key rules (relay, transport, session, server, launcher parser):
  each broken rule made a test fail.
- End to end without the game: `cdmp_host` + `cdmp.asi` (UDP) against
  `cdmp_peer --drop-after 6 --drop-for 9`: the mod timed out 5 s into the drop and
  reconnected 2 s after the link came back.

## Not tested (needs the game, two PCs, or the live servers)

- Anything in the game: the mod's relay path was only run through unit tests and
  `cdmp_host`; no real relay session, kick or ban between two games.
- The mod's ban list against a real guest (name and Steam paths), and the relay kick it
  triggers.
- `room_announce` against the real server (it posts to cdmp.breakneckhosting.com, which
  does not have `/api/rooms` yet); the launcher's Servers list against it; the new launcher
  layout was built but not looked at on screen.
- The Steam transport's RoomFull answer to a second friend.
- Deploying the relay and the reports server.
