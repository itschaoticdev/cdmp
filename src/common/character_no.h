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
//
// 2026-12-04 (nasooor141 + 67uli, 0.5.14): the second copy is NOT at a fixed
// distance. It follows the character name: u32 length at +0x2B, UTF-16 name
// at +0x2F, then 0x0A bytes, so it sits at 0x2F + 2n + 0x0A (+0x43 only for a
// 5-letter name; +0x41 for 4, +0x3F for 3). We now look for the second copy
// after the first instead of assuming +0x2C.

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
inline constexpr size_t kGap = 0x43 - 0x17;   // second copy for a 5-letter name (old fixed guess)
inline constexpr size_t kSecondMin = 8;        // second copy starts at least this far after the first
inline constexpr size_t kSecondMax = 0x200;    // and at most this far (long names)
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
    size_t user_at = 0;      // first copy in the user packet
    size_t second_at = 0;    // second copy in the user packet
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

// The second copy of `value` after a first one at `at`: the place the name
// length says (u32 at at+0x14, then 2n bytes of name and 0x0A more), else the
// next place `value` occurs. npos if none.
inline size_t second_copy(const std::vector<uint8_t>& v, size_t at, uint64_t value) {
    if (at + 0x18 <= v.size()) {
        uint32_t n;
        std::memcpy(&n, v.data() + at + 0x14, 4);
        if (n <= 0x80) {
            const size_t s = at + 0x22 + 2 * static_cast<size_t>(n);
            if (s + 8 <= v.size() && rd64(v, s) == value) return s;
        }
    }
    for (size_t s = at + kSecondMin; s + 8 <= v.size() && s <= at + kSecondMax; ++s) {
        if (rd64(v, s) == value) return s;
    }
    return std::string::npos;
}

inline Found find(const std::vector<uint8_t>& user, const std::vector<uint8_t>& body) {
    Found f;
    if (user.size() < kFirstAt + kSecondMin + 8 || body.size() < 0x60) return f;
    // Candidates: the known offset first, then nearby ones (a field added in
    // front moves both copies together).
    std::vector<size_t> order{kFirstAt};
    for (size_t at = kMinHeader; at + kSecondMin + 8 <= user.size() && at < kSearchEnd; ++at) {
        if (at != kFirstAt) order.push_back(at);
    }
    for (int pass = 0; pass < 2; ++pass) {   // pass 0: the classic value only; pass 1: any plausible one
        for (size_t at : order) {
            const uint64_t v = rd64(user, at);
            if (pass == 0 ? v != kClassic : !plausible(v)) continue;
            const size_t second = second_copy(user, at, v);
            if (second == std::string::npos) continue;
            const size_t base = body_copy(user, body, at < kMinHeader ? kMinHeader : at);
            if (base == std::string::npos || base + second + 8 > body.size() || rd64(body, base + at) != v ||
                rd64(body, base + second) != v) {
                continue;
            }
            f.ok = true, f.user_at = at, f.second_at = second, f.body_base = base, f.value = v;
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
    for (size_t at : {f.user_at, f.second_at}) {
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
    if (kFirstAt + 0x18 <= user.size()) {
        uint32_t n;
        std::memcpy(&n, user.data() + kFirstAt + 0x14, 4);
        const size_t second = second_copy(user, kFirstAt, rd64(user, kFirstAt));
        std::snprintf(buf, sizeof buf, ", name length %u, second copy %s", n, second == std::string::npos ? "none" : "");
        s += buf;
        if (second != std::string::npos) {
            std::snprintf(buf, sizeof buf, "at +0x%zX", second);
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
