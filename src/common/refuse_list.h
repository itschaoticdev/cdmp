#pragma once
// A host's refuse list (ban list): players whose Hello it answers with
// Refused instead of Welcome (client_session.h). Loaded from a text file next
// to cdmp.ini ([net] ban_list=, src/mod/config.cpp):
//
//   # comment lines start with '#'; blank lines are ignored
//   76561198000000001      <- 17 digits: a SteamID64 (only known on Steam)
//   Griefer                <- anything else: a player name, any case
//
// Names are what the other player typed in cdmp.ini: anyone can pick any
// name, so a name entry only stops someone who keeps theirs. SteamIDs come
// from Steam itself and cannot be chosen.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cdmp {

struct RefuseList {
    std::vector<std::string> names;  // as compared: printable ASCII, lower case, at most 32 chars
    std::vector<uint64_t> steam_ids;

    bool empty() const { return names.empty() && steam_ids.empty(); }
    size_t size() const { return names.size() + steam_ids.size(); }
    // steam_id 0 = not known (UDP, relay).
    bool refuses(std::string_view name, uint64_t steam_id) const;
};

inline constexpr size_t kMaxRefuseEntries = 1000;

// Never fails: lines it cannot use are skipped (and counted in *skipped).
RefuseList parse_refuse_list(std::string_view text, size_t* skipped = nullptr);

// How a name is compared: like the wire (non-printable -> '?', 32 chars), trimmed, lower case.
std::string refuse_key(std::string_view name);

}  // namespace cdmp
