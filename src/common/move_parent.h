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

// 0.5.78: the rider is off the horse at `off`; the copy stands at `copy` (nullptr = not in the world).
// Keep it (no reload) when it is in the world, not at the map origin and within keep_dist metres
// on the ground. Returns the distance kept at, or -1 for "load it again at their place".
inline float follow_exit_keep(const float* copy, const float off[3], float keep_dist) {
    if (!copy || near_origin(copy) || near_origin(off)) return -1.0f;
    const float dx = copy[0] - off[0], dz = copy[2] - off[2];
    const float d = std::sqrt(dx * dx + dz * dz);
    return d <= keep_dist ? d : -1.0f;
}

// 0.5.94: the wait before the next ride-follow reload. A reload of a rider's copy (no horse copy here)
// mostly ends back at the map origin within seconds (0.5.52-0.5.80: 9 of 10 follow reloads in most
// logs; Hunter watching DirtyDan 12-12 22:11, 0.5.76: one every 4 s, 48 in 10 min - the partner blinked
// in for 2 s each time; METALList 0.5.80 past 50). After 2 such reloads in a row the wait doubles
// (8, 16, 32 s) up to max_ms; a reload that sticks, or getting off the horse, starts it over.
inline uint64_t follow_reload_gap_ms(uint32_t origin_streak, uint64_t base_ms = 4000, uint64_t max_ms = 60000) {
    if (origin_streak < 2) return base_ms;
    const uint32_t shift = origin_streak - 1 > 5 ? 5 : origin_streak - 1;
    const uint64_t g = base_ms << shift;
    return g > max_ms ? max_ms : g;
}

// 0.5.95: may a ride-follow reload go ahead when the copy is only behind (still standing, visible, where they
// got on)? Since 0.5.52 a copy loaded while its player rides ended at the map origin after 93 of 99 such reloads
// (all builds 0.5.52-0.5.94; 21 of 21 stuck before 0.5.52): the reload turned a visible copy into a lost one.
// Judged per game from what the reloads did: yes until one failed, then only while more worked than failed.
inline bool follow_behind_reload_ok(uint32_t worked, uint32_t failed) {
    return failed == 0 || worked > failed;
}

// 0.5.157: the partner's own copy no longer gets that free first try, which made nearly every session lose it once:
// on 0.5.130-0.5.156 reloads while riding lost the copy 99 of 100 times, the first one of a session 23 of 24 (live
// logs to 12-25). Friend 2 (friend2_rules.h) keeps the rule above: no logs of it yet.
inline bool follow_behind_reload_proven(uint32_t worked, uint32_t failed) {
    return worked > failed;
}

}  // namespace cdmp::move_parent
