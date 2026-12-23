# Shared campaign progress on game 1.0.0.4090 (`[coop] shared_quests`)

State 2026-12-23: written from static work on the exe (PE 0x6B2386B5), unit-tested, and run against the real game code
in `cdmp_quest_sim` (tools/quest_sim: the exe mapped in a test program with a made-up quest world; what sends to the
client, gives rewards or saves is replaced). **Never run in the game.**
Off by default; both players must set it.

The method is Seamless Co-op+'s (Asher Sheets and his Discord playtester team, `docs/NOTICE-coopplus.md`): when one
player finishes a quest step, the other's own quest server finishes the same step with the game's own routine, only if
it is in progress there. Their call cannot be used on 4090: the advance routine takes other arguments (5 before, 8 now).

## Addresses (RVA; heads in `src/mod/game/offsets.h`)

| What | RVA |
|---|---|
| advance: `(manager, u32* result, world, user, u16* index, u64* time, ?, u8 start)`; every finished step | 0x2D58090 |
| finish: `(manager, u32* result, user, record*, u8 0)`; gets world and time, calls advance | 0x2D577C0 |
| MissionTriggerInOutReq (3042) handler; rdx -> user | 0x30C1390 |
| world handle of a user / its release | 0x1A65720 / 0x17117F0 |
| shared lock guard | 0x3F7200 |
| mission info by index (loaded on demand, dropped after 30 s: never read the table directly) | 0x54C250 |
| model we follow: the timed-step handler, and finish-by-key (timed steps only) | 0x30A9960, 0x2D46F10 |

Steps in progress: hash at quest manager +0x140 (u32 buckets, u32 count, +0x10 buckets of 0x100 bytes, +0x18 nodes);
node +4 key, +8 record (0xD8 bytes). Record +0x28 key, +0xCD != 0 = a kind the game ends through 0x2D57650: refused.

## What it does not do

No shared bosses, cutscenes or places; no step is started or skipped; a step the other player does not have in progress
within 60 s is dropped. Players at different points of the story get nothing from each other.

## Test, in this order (back up saves first)

1. `shared_quests=2`, one player: finish steps; each must log `Shared quests: our step XXXXXXXX finished` once, none
   while a save loads.
2. `shared_quests=1` on both, throwaway saves at the same quest: one finishes a go-to, a defeat and a talk step. The
   other must log `finished here too`, get the reward and the next step, then save, reload and still have it.
3. Then different points of the story: nothing may change, the log says `it is not in progress in our story`.

## Whole quests

The advance routine ends the parent quest (info +0x1A) only when every required step of it (info +0x30 list, +0x38
count) is done in that player's own game (0x2D58530). Keys with steps of their own are neither sent nor accepted.

## Audit 2026-12-23: known limits

- Go-to steps reached within 10 s after a loading screen (fast travel) are not shared; the log says so. If test 1 shows
  that loading a save finishes no steps, the 10 s can go.
- A partner more than 60 s behind misses the step and has to do it themselves.
- Not known until tested: finishing a step while the other player is in a dialogue or cutscene of that same step.
- An error inside the game's routine is caught and switches the feature off. In the simulation the game's own cleanup
  released its lock; the world handle we asked for stays held until the game closes: restart, and use the backup if the
  save is wrong. Only the newest 5 backups are kept.
