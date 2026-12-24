# Boss fights and cutscenes with a friend, game 1.0.0.4090 (mod 0.5.140)

State 2026-12-23: unit-tested, and the packet code run against a made-up server (`cdmp_boss_sim`). **Never run in the
game.** Background, build 2976: `pendiente-jefes.md`.

A boss fight is a stage of each player's own game: phases, barrier, cutscenes, reward and quest belong to that player.
One boss cannot be shared without breaking one player's stage, so there are two cases.

## 1. Both fight the same boss, each their own (`shared_quests=1` on both)

- Same boss = same character variant (load +0x18, in the game's Boss / MiddleBoss / Unique list), it struck at or aimed
  at our player, and a blow either way in the last 30 s (a cutscene does not count).
- Each side sends what its own blows took off, in parts per million of max HP (`OnPostBuffDamagedAck`, attacker = us).
  The other side takes that off its own boss with `VaryStatCheatReq`: at most 2 % every 0.2 s, never the last 1 %.
- So the last blow, every phase change and every cutscene are the game's own, in both games, and both get the reward.
- While our cutscene plays, the partner's damage waits (at most 25 % of the boss) and goes in afterwards.
- The copy of the partner's boss is taken away: one boss on each screen, not two.
- A partner's finished quest step waits while we are in a cutscene or boss fight.

## 2. Only the host fights it (always on)

The guest sees and hits a copy. New in 0.5.140, for every special variant: no `KillCheatReq` or `DieByRunOutFatalReq`,
no injected stagger, no turning it to the guest, no damage during the host's cutscene, HP never taken to 0. Before,
a guest's killing blow could kill a story boss outside its stage, which may leave the host's quest stuck.

## Cutscenes

Each player sees their own game's. The partner gets "X is watching a cutscene". Playing one player's cutscene in the
other's game is not done: a stage writes that player's story and save.
Signal: `SetAvoidByCutSceneAck` 2648, `u8 4 | u32 user | u64 stage | u8 1 starts, 0 ends | ...`; the layout was read from
the 4090 parser (`troc_layout.py`), its meaning comes from captures of an older build.

## What the players' logs say (1100 sessions, checked 12-23)

- Seven hosts sent copies of real bosses (Ludvig, awakened Ludvig, Myurdin, the Forgotten General, Kliff's Clone): bosses load as record type 3.
- DARKL, 0.5.135, game 4090: our blows on `Boss_ReedDevil_DualSword` (55504) gave damage receipts, which the link needs.
- 12-23, 0.5.142/0.5.143: the cutscene message is real (many `cutscene ... starts` / `ends`, igorg + AncchieTa see each
  other's). No log shows two players at one boss yet (`Boss link: ON`): that part stays unproven.

## Boss copies that never appeared (NOT fixed: 0.5.148 only got past the first obstacle)

Every copy of Ludvig and Myurdin, most black bears and some guards never came on the guest's screen: 219 of 219 whose
load carries the "restart my saved action" flag (`[[CC+0x40]+0x30]` = 1), always with the game error "loginCharacter"
code 0x349EFD61. `0x9D0E80` restarts that action (`0x9D0170`), the restart fails for a copy, and `0x6297C0` drops the
actor. With 0 it returns "no error" at once (`0x9D0EF3`). So the mod sets it to 0 on enemy copies, in the hook at the
function's start. Five such copies also ended the hiding of the guest's own enemies for the whole session; now it
pauses 3 minutes and is tried again, twice. **Read from the game's code, not yet seen in the game**: look for
`does not restart its saved action` followed by `has its action` for the same copy, and no `loginCharacter` error.

**12-24, first real try (0.5.148): it does not work.** 10 of 10 copies (Reed Devil minions, flag cleared) got past
the restart with no `loginCharacter` error, but stayed at `state +5E 0x10 login +CF 0`, were never updated and were
removed after 10 s. Four black bears without the flag (12-23, 0.5.142) stopped at the same place, so something after
the restart holds them too. Not known what. 0.5.149 logs `login steps ... +90:` for such copies and for five that came.

## Known limits

- The two bosses move on their own: the partner may seem to strike at the air.
- Joining a fight late (0.5.148): the second player's boss comes down to what the first one's had left, 2 % every 0.2 s,
  once per boss, both on 0.5.148.
- A boss near the host shows on the guest's screen once it fights, not before: hiding the guest's own boss for it could
  break the guest's quest.
- Record type 4 (named characters) is linked but never copied; vehicles (5: dragons, tanks) are neither.
- The variant list is from build 2976: bosses added since are treated as ordinary enemies.

## Test

1. One player, `shared_quests=1`, any boss: the log shows `Boss link: cutscene ... starts` / `ends` around each cutscene.
2. Both at the same boss, throwaway saves: `Boss link: ON` in both logs, HP falls on both screens, the phase cutscene
   plays in both, each strikes the last blow, both get the reward; save, reload.
3. Host only at a boss, the guest helps: the host's quest goes on after it dies.
