#pragma once
// Stage 0 of the 3-player plan (docs/PLAN-3-PLAYERS.md): can the game show TWO other players at once? One person
// alone: two copies of their own character, one on each side, load and move through the same code as a real
// friend's. It says on screen and in the log ("Two-friends test:") how it goes and whether it passed.
// Started by an empty file cdmp_test_two_friends.txt next to the mod, for one start of the game. Co-op is off then.

namespace cdmp::net {

// Own thread; `stop` is a HANDLE. Returns when the mod stops or the player ends the test (F10).
void two_friends_test_loop(void* stop, bool sniffer_ok, int minimap_icon);

}  // namespace cdmp::net
