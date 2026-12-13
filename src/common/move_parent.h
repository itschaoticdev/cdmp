#pragma once
// A Move's (and StartAction's) MoveData with its parent taken away.
//
// Build 3850 moved the parent key to MoveData+0x44, just before Path.local
// (+0x4C), which holds the position RELATIVE to that parent: a rider's on
// the horse, an enemy's on the player it fights. The copy drops parents it
// cannot use (the sender's horse that did not load here, a player of the
// sender's world), and the relative position then read as a world one: the
// copy stood at, or glided to and from, the map origin (live 0.5.5 logs:
// enemy copies at (0,0,0) in combat, the other player's copy "stuck 19 km
// from where its moves put it" after a fast travel on horseback).
//
// flatten() writes what a MoveData with no parent carries (our own enemy
// moves, which place copies correctly): Path.local = the world transform,
// scale 1, Path.world zero.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace cdmp::move_parent {

// Offsets from the start of the MoveData: 0 in a Move, Req 0x8A in a
// StartAction (Ack 0x8B, after the Ack's extra byte).
inline constexpr size_t kWorldPos = 0x04;
inline constexpr size_t kWorldRot = 0x10;
inline constexpr size_t kParent = 0x44;
inline constexpr size_t kLocalPos = 0x4C;
inline constexpr size_t kLocalRot = 0x58;
inline constexpr size_t kLocalScale = 0x68;
inline constexpr size_t kPathWorld = 0x8C;
inline constexpr size_t kPathWorldLen = 0x44;
inline constexpr size_t kEnd = kPathWorld + kPathWorldLen;

// No one plays this close to the map origin: there a position is a relative
// one (or none at all).
inline constexpr float kNearOrigin = 100.0f;

inline bool near_origin(const float p[3]) {
    return std::fabs(p[0]) < kNearOrigin && std::fabs(p[2]) < kNearOrigin;
}

inline bool has_parent(const std::vector<uint8_t>& v, size_t base) {
    if (base + kParent + 8 > v.size()) return false;
    for (size_t i = 0; i < 8; ++i) {
        if (v[base + kParent + i] != 0xFF) return true;
    }
    return false;
}

// The world position of the MoveData (nullopt: too short or not finite).
inline std::optional<std::array<float, 3>> world_pos(const std::vector<uint8_t>& v, size_t base) {
    if (base + kWorldPos + 12 > v.size()) return std::nullopt;
    std::array<float, 3> p;
    std::memcpy(p.data(), v.data() + base + kWorldPos, 12);
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return std::nullopt;
    return p;
}

// Takes the parent away. A world position at the map origin (relative too)
// becomes `last_good`, the copy's last real one, when there is one.
// Returns false (and changes nothing) when v is too short.
inline bool flatten(std::vector<uint8_t>& v, size_t base, const float* last_good) {
    if (base + kEnd > v.size()) return false;
    uint8_t* m = v.data() + base;
    float p[3];
    std::memcpy(p, m + kWorldPos, sizeof p);
    if (last_good && (!std::isfinite(p[0]) || near_origin(p)) && !near_origin(last_good)) {
        std::memcpy(m + kWorldPos, last_good, sizeof p);
    }
    std::memset(m + kParent, 0xFF, 8);
    std::memcpy(m + kLocalPos, m + kWorldPos, 12);
    std::memcpy(m + kLocalRot, m + kWorldRot, 16);
    const float one[3] = {1.0f, 1.0f, 1.0f};
    std::memcpy(m + kLocalScale, one, sizeof one);
    std::memset(m + kPathWorld, 0, kPathWorldLen);
    return true;
}

// With no parent: a position at the map origin is not one (a relative read
// on the sender's side); the last real one stands in. True if it did.
inline bool fix_origin(std::vector<uint8_t>& v, size_t base, const float* last_good) {
    if (!last_good || near_origin(last_good) || base + kLocalPos + 12 > v.size()) return false;
    const auto p = world_pos(v, base);
    if (p && !near_origin(p->data())) return false;
    std::memcpy(v.data() + base + kWorldPos, last_good, 12);
    std::memcpy(v.data() + base + kLocalPos, last_good, 12);
    return true;
}

// Backport of 4014 0.5.94: the gap before the next ride-follow reload, doubling after reloads that keep
// ending at the map origin (2 in a row -> 8 s ... capped at max_ms).
inline uint64_t follow_reload_gap_ms(uint32_t origin_streak, uint64_t base_ms = 4000, uint64_t max_ms = 60000) {
    if (origin_streak < 2) return base_ms;
    const uint32_t shift = origin_streak - 1 > 5 ? 5 : origin_streak - 1;
    const uint64_t g = base_ms << shift;
    return g > max_ms ? max_ms : g;
}

// Backport of 4014 0.5.95: a "behind" reload (the copy still stands, seen, where they got on) only while
// reloads in this game have not failed more than they worked (93 of 99 mid-ride reloads ended at the map
// origin since 0.5.52).
inline bool follow_behind_reload_ok(uint32_t worked, uint32_t failed) {
    return failed == 0 || worked > failed;
}

}  // namespace cdmp::move_parent
