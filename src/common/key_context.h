#pragma once
// 0.5.91: where a key sits in a load packet, with the bytes around it.
//
// Some pairs never see the other player's copy: the game fails "Actor
// unpackInformation" on every load (0.5.89 notes). We rewrite the sender's keys
// by byte pattern anywhere in the packet (replace_u32); if a run of bytes that
// is not a key happens to equal one, the rewrite breaks the data. Failing loads
// had 86-172 player-key matches, working ones 55-139: no clean line. A list of
// every match with its neighbours, logged once when a copy keeps failing, shows
// which ones are not real key references.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace cdmp::key_context {

struct Hit {
    size_t offset;
    std::string around;  // "<before hex>|<after hex>" (the key itself left out)
};

inline std::string hex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789ABCDEF";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

// Every occurrence of `key` (little-endian u32, unaligned, not overlapping - the
// same walk as replace_u32), with up to `before` / `after` bytes around it.
inline std::vector<Hit> find(const std::vector<uint8_t>& v, uint32_t key, size_t before = 8, size_t after = 4,
                             size_t max_hits = 400) {
    std::vector<Hit> out;
    for (size_t i = 0; i + 4 <= v.size() && out.size() < max_hits; ++i) {
        if (std::memcmp(v.data() + i, &key, 4) != 0) continue;
        const size_t b = i < before ? i : before;
        const size_t a = (v.size() - (i + 4)) < after ? v.size() - (i + 4) : after;
        out.push_back({i, hex(v.data() + i - b, b) + "|" + hex(v.data() + i + 4, a)});
        i += 3;
    }
    return out;
}

// Hits as log lines of at most `per_line` entries: "+0x1A4 0011223344556677|8899AABB, ...".
inline std::vector<std::string> lines(const std::vector<Hit>& hits, size_t per_line = 12) {
    std::vector<std::string> out;
    std::string cur;
    size_t n = 0;
    for (const auto& h : hits) {
        char off[24];
        std::snprintf(off, sizeof off, "+0x%zX ", h.offset);
        if (n) cur += ", ";
        cur += off + h.around;
        if (++n == per_line) {
            out.push_back(std::move(cur));
            cur.clear();
            n = 0;
        }
    }
    if (n) out.push_back(std::move(cur));
    return out;
}

}  // namespace cdmp::key_context
