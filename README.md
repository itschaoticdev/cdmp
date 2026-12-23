# Crimson Desert Multiplayer (CDMP)

Unofficial two-player co-op mod for **Crimson Desert** (PC, Steam). It loads into the game as
`cdmp.asi` through Ultimate ASI Loader; a small Windows launcher installs it, keeps it up to date
and starts the game.

This repository is a **maintained fork** of
[ByJunter's Crimson Desert Multiplayer](https://github.com/ByJunter/CrimsonDesertMultiplayer)
(GPL-3.0), which its author published as unmaintained in October 2026. The fork started from
ByJunter's 0.2.0 (commit `2fd5610`, 2026-10-24) and has been changed since; see
[CREDITS.md](CREDITS.md) for who made what (shared quest steps: the method of Asher Sheets and his Discord
playtester team, Seamless Co-op+) and [Changes from the original](#changes-from-the-original).

- **Download:** [cdmp.breakneckhosting.com](https://cdmp.breakneckhosting.com) (launcher),
  [Nexus Mods 3814](https://www.nexusmods.com/crimsondesert/mods/3814) or the
  [releases on this page](https://github.com/itschaoticdev/cdmp/releases) (manual install).
- **Community and support:** [Discord](https://discord.gg/wv3TCdW7b4).
- **Game build:** 1.0.0.3850 (PE timestamp `0x6B0D18E9`). Addresses and message ids are specific
  to one game build; on any other build the mod switches itself off and the game runs normally.
- **Status:** alpha test builds. Expect bugs and keep a backup of your saves.

## What it does

- Each player plays in **their own save** and sees the other as a character in their world:
  movement, climbing, gliding, combat actions, gear and the other player on the map.
- Time of day follows the host. The other player's buffs, death and revive are shown.
- **Shared enemies (experimental):** near the host, the guest sees copies of the host's enemies.
- **Connecting:** by **room code** through the CDMP relay (no Steam friendship or port forwarding;
  traffic is encrypted with a key derived from the room code), or directly between Steam friends.
  A host can list a room publicly so anyone can join; rooms are private by default.

Known gaps: without quest sharing (a tick box, beta) the guest gets no quest progress; the guest gets no
experience; shared boss fights (same tick box, each player fights their own copy of the boss and damage from both
counts) have not been played by two people yet; cutscenes play in each game on their own; while the
other player rides a horse their character on your screen can freeze and reload. See the
release notes (`TESTING.txt` in each release) for the current state.

## Changes from the original

Original (ByJunter, GPL-3.0): the in-process message sniffer and injector, the remote
character ("puppet"), shared time, the shared-enemy zone, the reliable channel and Steam
transport, the research notes in `docs/research/`.

Added or changed in this fork (2026-10-24 onward), among others:
relay transport with room codes and encryption (`src/common/relay*`, `tools/relay`), rooms and
the public room list, the launcher (`launcher/`), signed automatic updates (`tools/update`,
`launcher/Updater.cs`), ports to game builds 1.0.0.3460, 3732, 3840 and 3850 (`tools/port`),
crash and live logs (`src/mod/live_log*`, `tools/reports`), save backups, and many fixes.
The full history is in `git log`.

## Privacy

The mod and launcher talk to the other player and to servers run by BreakNeck LLC, which owns CDMP
(relay, update list, public room list and log reports). The live log is **on by default** and
can be switched off. What is sent, where, and how to turn it off: [PRIVACY.md](PRIVACY.md).

## Layout

| Folder | Contents |
|---|---|
| `src/common/` | Protocol, reliable channel, session, relay and transports, clock (unit-tested) |
| `src/mod/` | The mod: startup, config, overlay, memory reading, network and co-op |
| `launcher/` | The Windows launcher (C#, .NET); `launcher.tests/` its tests |
| `tools/relay/` | `cdmp_relay.exe`: the room-code relay server |
| `tools/reports/` | The log report server (`cdmp_reports.py`) |
| `tools/update/` | Signs and publishes the update list |
| `tools/port/` | Helpers to port addresses and message ids to a new game build |
| `tools/peer_sim/`, `tools/host/`, `tools/probe/` | Test tools (local peer, loader without the game, read-only probe) |
| `tests/` | Unit tests |
| `scripts/` | Build, install and packaging (PowerShell) |
| `kit/` | Config files and texts of the packages |
| `docs/` | Roadmap and design notes (English); upstream research notes (Spanish, English index) |
| `third_party/` | Ultimate ASI Loader v9.7.4 (x64, MIT) |

## Building

Requirements: Windows 10/11 x64, **Visual Studio 2022 or its Build Tools** with the
"Desktop development with C++" workload (use the CMake that comes with it), and the .NET SDK
for the launcher. Dear ImGui and SafetyHook (with Zydis) are downloaded by CMake on the first
configure.

```powershell
.\scripts\build.ps1               # configure, build (RelWithDebInfo) and run the unit tests
.\scripts\deploy.ps1              # copy the mod into the game's bin64 (fails if the game is running)
.\scripts\deploy.ps1 -Remove      # uninstall
.\scripts\package_release.ps1     # release zip with licence, notices and a link to this source
dotnet run --project launcher.tests  # launcher tests (set CDMP_UNSIGNED=1 when the embedded mod is unsigned)
```

Before contributing, read [CONTRIBUTING.md](CONTRIBUTING.md): it has the engineering rules that
keep the mod from crashing the game.

## Made with AI

The original mod was developed by ByJunter with the help of Claude, an AI by Anthropic. This
fork is also developed with the help of Claude. The research notes in `docs/research/` are the
upstream working notes.

## Licence

Crimson Desert Multiplayer, original work: Copyright (C) 2026 ByJunter.
Modifications in this fork: Copyright (C) 2026 BreakNeck LLC.

This program is free software: you can redistribute it and/or modify it under the terms of the
**GNU General Public License version 3** ([LICENSE](LICENSE)). It comes with **no warranty**.
Anyone who publishes a modified version must publish its source code under the same licence.

CDMP and its logo are names of BreakNeck LLC; forks must use a different name. BreakNeck LLC
enforces its copyright and licence, including DMCA takedowns and legal action.

Third-party components keep their own licences
([THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt)): Ultimate ASI Loader (MIT), Dear ImGui (MIT),
SafetyHook (BSL-1.0), Zydis and Zycore (MIT), and the .NET runtime in the launcher (MIT).

*Crimson Desert and Pearl Abyss are trademarks of Pearl Abyss Corp. This project is made by BreakNeck LLC and is not
affiliated with or endorsed by Pearl Abyss and contains no game files or game content. Steam is
a trademark of Valve Corporation.*
