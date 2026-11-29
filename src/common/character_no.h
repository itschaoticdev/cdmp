#pragma once
// The character number inside the player's load packets (user record +0x17
// and +0x43; the body packet embeds a copy of the user record). The client
// keeps ONE equipment-list cache keyed by this number, so the copy of the
// other player must get its own number or both players' equipment gets mixed
// up (live test 1).
//
// On every save tested up to 2026-11-28 the number was 0x7FFFFFFFFFFFFFFF at
// exactly those offsets. 2026-11-29 (Nexus, rlahwl12, 1.0.0.3840) both PCs
// logged "character number not where expected" and never loaded the other
// player, while karna's session on the same build worked. So the value or its
// place depends on the save / character: accept any value that is the same at
// both places in both packets, look a little around the old offsets, and
// describe what was there when nothing fits.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace cdmp::character_no {

inline constexpr uint64_t kClassic = 0x7FFFFFFFFFFFFFFF;
inline constexpr uint64_t kPuppet = 0x7FFFFFFFFFFFF001;
inline constexpr size_t kFirstAt = 0x17;
inline constexpr size_t kGap = 0x43 - 0x17;   // second copy, same record
inline constexpr size_t kMinHeader = 0x10;     // bytes compared to find the record in the body
inline constexpr size_t kSearchEnd = 0x100;    // how far into the user record we look

inline uint64_t rd64(const std::vector<uint8_t>& v, size_t at) {
    uint64_t x;
    std::memcpy(&x, v.data() + at, 8);
    return x;
}

// Plausible character number: the old sentinel, or one close to it
// (int64 near max; a real field with two equal copies 0x2C apart).
inline bool plausible(uint64_t v) { return v != kPuppet && (v >> 48) == 0x7FFF; }

struct Found {
    bool ok = false;
    size_t user_at = 0;      // first copy in the user packet (second is +kGap)
    size_t body_base = 0;    // where the user record starts inside the body packet
    uint64_t value = 0;
};

// Where the body embeds the user record: its first `header` bytes match.
inline size_t body_copy(const std::vector<uint8_t>& user, const std::vector<uint8_t>& body, size_t header) {
    if (header > user.size()) return std::string::npos;
    for (size_t i = 1; i + header <= body.size(); ++i) {
        if (std::memcmp(body.data() + i, user.data(), header) == 0) return i;
    }
    return std::string::npos;
}

inline bool pair_at(const std::vector<uint8_t>& v, size_t at, uint64_t value) {
    return at + kGap + 8 <= v.size() && rd64(v, at) == value && rd64(v, at + kGap) == value;
}

inline Found find(const std::vector<uint8_t>& user, const std::vector<uint8_t>& body) {
    Found f;
    if (user.size() < kFirstAt + kGap + 8 || body.size() < 0x60) return f;
    // Candidates: the known offset first, then nearby ones (a field added in
    // front moves both copies together).
    std::vector<size_t> order{kFirstAt};
    for (size_t at = kMinHeader; at + kGap + 8 <= user.size() && at < kSearchEnd; ++at) {
        if (at != kFirstAt) order.push_back(at);
    }
    for (int pass = 0; pass < 2; ++pass) {   // pass 0: the classic value only; pass 1: any plausible one
        for (size_t at : order) {
            const uint64_t v = rd64(user, at);
            if (pass == 0 ? v != kClassic : !plausible(v)) continue;
            if (!pair_at(user, at, v)) continue;
            const size_t base = body_copy(user, body, at < kMinHeader ? kMinHeader : at);
            if (base == std::string::npos || !pair_at(body, base + at, v)) continue;
            f.ok = true, f.user_at = at, f.body_base = base, f.value = v;
            return f;
        }
    }
    return f;
}

// Gives the copy its own number in both packets. False = left unchanged.
inline bool patch(std::vector<uint8_t>& user, std::vector<uint8_t>& body, Found* out = nullptr) {
    const Found f = find(user, body);
    if (out) *out = f;
    if (!f.ok) return false;
    for (size_t at : {f.user_at, f.user_at + kGap}) {
        std::memcpy(user.data() + at, &kPuppet, 8);
        std::memcpy(body.data() + f.body_base + at, &kPuppet, 8);
    }
    return true;
}

// One line for the log when nothing fits: what sits at the old places, the
// first bytes of the user record and whether the body holds a copy of it.
inline std::string describe(const std::vector<uint8_t>& user, const std::vector<uint8_t>& body) {
    char buf[64];
    std::string s = "user " + std::to_string(user.size()) + " B, body " + std::to_string(body.size()) + " B";
    for (size_t at : {kFirstAt, kFirstAt + kGap}) {
        if (at + 8 <= user.size()) {
            std::snprintf(buf, sizeof buf, ", +0x%zX=%016llX", at, static_cast<unsigned long long>(rd64(user, at)));
            s += buf;
        }
    }
    const size_t base = body_copy(user, body, kFirstAt);
    s += base == std::string::npos ? ", body copy NOT found" : ", body copy at " + std::to_string(base);
    s += ", user[0..0x60]=";
    for (size_t i = 0; i < 0x60 && i < user.size(); ++i) {
        std::snprintf(buf, sizeof buf, "%02X", user[i]);
        s += buf;
    }
    return s;
}

}  // namespace cdmp::character_no
