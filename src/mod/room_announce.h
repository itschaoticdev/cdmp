#pragma once
// [relay] public=1: while hosting a relay room, its code, name and player
// count are sent to https://cdmp.breakneckhosting.com/api/rooms every 60 s
// (common/room_list.h), so the launcher's "Servers" list shows it. On its
// own thread: the network loop only sets the numbers. Off by default.

#include <cstdint>
#include <string>

namespace cdmp::room_announce {

struct Settings {
    std::string code;     // canonical room code
    std::string name;     // [relay] public_name, or the player name
    std::string version;  // CDMP_VERSION
    int max_players = 2;
};
void start(const Settings& s);

// From the network loop: are we in the room on the relay, and how many
// players (host included) are there.
void update(bool hosting, int players);

// Takes the room off the list (best effort, ~3 s at most) and stops the thread.
void stop();

}  // namespace cdmp::room_announce
