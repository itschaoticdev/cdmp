# CDMP vs "Seamless Co-op+" (12-06) - what we're missing and what to do about it

Seamless Co-op+ (0.1.0-alpha+2f9dfe01, game 1.0.0.3850, GPL-3.0) appeared in December. It is built on
ByJunter's *NativeServer* (the guest logs in to the host's internal game server), with a large layer of
co-op features on top. This list comes only from its public README, CHANGELOG, OTHER-MODS and BUG-REPORT
text: what players get, not how it is done. **None of its code is used in CDMP** (clean room; see the end).

## Where CDMP is ahead (keep and advertise)

| | CDMP | Co-op+ |
|---|---|---|
| Players | 2 in game today; the relay rooms already take host + 3 guests (more copies in game = phase 2) | 2 |
| Connecting | relay with room codes: no Steam friendship, no VPN | Steam friends, or Radmin VPN / LAN |
| Launcher | one exe: finds the game, installs, updates itself | .cmd installer scripts |
| Updates | signed update list (ECDSA), mod + launcher update themselves | download a new zip, both players reinstall |
| Public games | public room list in the launcher + Discord #find-co-op-partner | none |
| Bug data | live log + "Send logs" to the developer | manual zip |
| Patch day | signed "co-op off on this build" notice, Discord #patch-status | switches itself off |

## Built in this branch (launcher / packaging, no game code)

- **Diagnose** button: one zip on the Desktop with the logs (cdmp.log + the 5 previous), cdmp.ini,
  cdmp.user.ini, the probe report, launcher settings (contact removed), versions and other mods found, plus a
  BUG-REPORT form pointing at #bug-reports. Player names, Steam ids, Windows user and PC name, IP addresses and
  room codes are replaced with numbered stand-ins (player1, steamid1, ip1...), the same number in every file.
- **Turn off / Turn on** (vanilla mode): cdmp.asi becomes cdmp.asi.off; the loader, settings and logs stay.
  Start offers to turn it back on.
- **Other mods** line under the mod status: other ASI loaders, .asi mods, dxgi/d3d hooks, ReShade. Never blocks.
- **Your settings survive a Start**: the ban list, overlay on/off, overlay language and save_backup are kept from
  the old cdmp.ini; anything in **cdmp.user.ini** goes on top (except name/role/relay/room, which the window decides).
  Before, every Start rewrote cdmp.ini from the template and a host's [net] ban_list was lost.
- **Languages**: English, Spanish, Korean (most testers are KR/ES), picked under the buttons; English is the
  fallback for any line without a translation. `CDMP_LANG=ko` overrides for one run.
- **Patch day wording**: the build warning starts with "Game updated: co-op is off until CDMP catches up. The game
  itself runs normally (solo)."
- **Mod-manager zip** from `scripts\package_release.ps1`: a `bin64/` folder for Vortex / MO2 / copying onto the game
  folder, readme and licence prefixed `CDMP-` so they can't clash with another mod's files.

## The big gaps (not built: each needs in-game testing with two PCs)

Ranked by what players would notice most, against effort and risk for CDMP's design (each player keeps their
own world; the other player is a copy).

| # | Gap | What players get there | Effort | Risk | Notes |
|---|---|---|---|---|---|
| 1 | **One shared world** | same NPCs, enemies, loot, quests; no copies to freeze | very large (new architecture) | very high | The approach ByJunter's NativeServer takes. Would retire the puppet and its ride freeze, but it is a rewrite, needs the host's server to accept a 2nd client, and our 3-guest rooms would have to be redone on it. Do it as a separate experimental mode, not a replacement, and only with testers lined up. |
| 2 | **Riding works** | see each other ride | large | high | Our open ride freeze. Real fix = a horse copy for the rider (see crimson_desert_coop_eval notes); behind [coop] horse_3850. |
| 3 | **Revive each other** | friend picks you up, no checkpoint trip | medium | medium | Needs a "downed" state on the copy and a revive message; the game's own death screen does the rest. |
| 4 | **In-game co-op menu / Steam invite** | invite from the game, no launcher | medium-large | medium | Our launcher + room codes cover it; a Steam "Join game" (rich presence connect string = room code) would be a cheap half-step. |
| 5 | **Chat + quick pings** | type to the friend, "danger here" map pins | medium | low | We already have the reliable channel and map pins; text chat in the overlay is mostly UI. |
| 6 | **Co-op saves** | each friend has a co-op save; own save never written | large | high | Only meaningful with a shared world (#1). Our save backups cover the safety part today. |
| 7 | **Give / trade items** | hand items to the friend | medium | medium | Needs an inventory add on the receiver; loot_twin is the starting point. |
| 8 | **Enemy health scales with a guest** | fights stay hard | small | low | Host-side multiplier on shared enemies; easy once shared enemies are solid. |
| 9 | **Name + health over the friend** | see them in a crowd | done | - | Our overlay already does it ([overlay] enabled). |
| 10 | **Mini-games against each other** | duels, races, hunting contests | medium each | low | Fun, not core. After 1-3. |

**Suggested order:** finish the ride fix (#2) and revive (#3) inside the current design; add chat/pings (#5) and enemy
scaling (#8) as cheap wins; prototype the shared world (#1) as an opt-in experiment with two testers before
committing to it.

## Clean room

- Read: only the competitor's README.txt, OTHER-MODS.md, BUG-REPORT.txt and CHANGELOG.md (feature descriptions).
- Not read or used: its source zips, its install/diagnose/uninstall scripts.
- Everything in this branch is written for CDMP from scratch, in CDMP's own code and style.
- Even where its licence (GPL-3.0, like ours) would allow reuse, Kody's rule is ideas only.
