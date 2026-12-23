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
- No log shows a cutscene message or two players at one boss: those parts stay unproven.

## Known limits

- The two bosses move on their own: the partner may seem to strike at the air.
- Joining a fight late: the HP already lost is not made up.
- Record type 4 (named characters) is linked but never copied; vehicles (5: dragons, tanks) are neither.
- The variant list is from build 2976: bosses added since are treated as ordinary enemies.

## Test

1. One player, `shared_quests=1`, any boss: the log shows `Boss link: cutscene ... starts` / `ends` around each cutscene.
2. Both at the same boss, throwaway saves: `Boss link: ON` in both logs, HP falls on both screens, the phase cutscene
   plays in both, each strikes the last blow, both get the reward; save, reload.
3. Host only at a boss, the guest helps: the host's quest goes on after it dies.
