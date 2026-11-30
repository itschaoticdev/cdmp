#pragma once
// Public room list (opt-in, [relay] public=1): what a host announces to
// https://cdmp.breakneckhosting.com/api/rooms (tools/reports/cdmp_reports.py)
// so players can find its room in the launcher's "Servers" list. Pure: the
// JSON body only; the sending is mod/room_announce.cpp.
//
// A public room's code is public: anyone who reads the list can join, and
// the host's tools against that are the ban list and the relay's kick.

#include <cstdint>
#include <string>
#include <string_view>

namespace cdmp::rooms {

inline constexpr uint32_t kAnnounceEveryMs = 60000;  // the server forgets a room after 90 s
inline constexpr size_t kMaxNameChars = 32;

struct Announce {
    std::string code;     // canonical room code (16 characters)
    std::string name;     // shown in the list
    int players = 1;      // in the room now, the host included
    int max_players = 2;  // 1 + guest places
    uint32_t game_pe = 0;  // the game build (PE timestamp): only players with the same build can play together
    std::string version;  // mod version, "0.4.7"
    bool closing = false;  // the host stops hosting: take it off now
};

// Printable ASCII, trimmed, at most kMaxNameChars; "" stays "" (the server
// then shows the code's owner as "CDMP room").
std::string clean_name(std::string_view name);

// {"code":"XXXX-XXXX-XXXX-XXXX","name":..,"players":N,"max":N,"build":"6AB28F00","version":..[,"closing":true]}
std::string announce_body(const Announce& a);

}  // namespace cdmp::rooms
