#include "common/refuse_list.h"

#include <algorithm>

#include "common/protocol.h"

namespace cdmp {

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

}  // namespace

std::string refuse_key(std::string_view name) {
    name = trim(name);
    std::string k(name.substr(0, proto::kMaxNameLen));
    for (char& c : k) {
        if (c < 0x20 || c > 0x7E) c = '?';  // what the other side's name looks like after decoding
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return std::string(trim(k));
}

bool RefuseList::refuses(std::string_view name, uint64_t steam_id) const {
    if (steam_id != 0 && std::find(steam_ids.begin(), steam_ids.end(), steam_id) != steam_ids.end()) return true;
    if (names.empty()) return false;
    const std::string k = refuse_key(name);
    return !k.empty() && std::find(names.begin(), names.end(), k) != names.end();
}

RefuseList parse_refuse_list(std::string_view text, size_t* skipped) {
    RefuseList list;
    size_t bad = 0;
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);  // UTF-8 BOM (Notepad)
    while (!text.empty()) {
        const size_t nl = text.find('\n');
        std::string_view line = trim(text.substr(0, nl));
        text.remove_prefix(nl == std::string_view::npos ? text.size() : nl + 1);
        if (line.empty() || line.front() == '#') continue;
        if (list.size() >= kMaxRefuseEntries) {
            ++bad;
            continue;
        }
        const bool digits = std::all_of(line.begin(), line.end(), [](char c) { return c >= '0' && c <= '9'; });
        if (digits && line.size() == 17) {
            uint64_t id = 0;
            for (char c : line) id = id * 10 + static_cast<uint64_t>(c - '0');
            list.steam_ids.push_back(id);
            continue;
        }
        std::string k = refuse_key(line);
        if (k.empty() || line.size() > proto::kMaxNameLen) {
            ++bad;  // longer than any name on the wire: a typo, not a player
            continue;
        }
        list.names.push_back(std::move(k));
    }
    if (skipped) *skipped = bad;
    return list;
}

}  // namespace cdmp
