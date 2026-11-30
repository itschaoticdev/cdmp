#include "common/room_list.h"

#include <cstdio>

#include "common/live_log_format.h"
#include "common/room_code.h"

namespace cdmp::rooms {

std::string clean_name(std::string_view name) {
    std::string out;
    for (char c : name) {
        if (c >= 0x20 && c <= 0x7E) out += c;
    }
    const size_t first = out.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    out = out.substr(first, out.find_last_not_of(' ') - first + 1);
    if (out.size() > kMaxNameChars) out.resize(kMaxNameChars);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string announce_body(const Announce& a) {
    char build[16];
    std::snprintf(build, sizeof build, "%08X", a.game_pe);
    std::string s = "{\"code\":\"";
    live::json_escape_append(s, net::format_room_code(a.code));
    s += "\",\"name\":\"";
    live::json_escape_append(s, clean_name(a.name));
    s += "\",\"players\":" + std::to_string(a.players) + ",\"max\":" + std::to_string(a.max_players) +
         ",\"build\":\"" + build + "\",\"version\":\"";
    live::json_escape_append(s, a.version);
    s += "\"";
    if (a.closing) s += ",\"closing\":true";
    s += "}";
    return s;
}

}  // namespace cdmp::rooms
