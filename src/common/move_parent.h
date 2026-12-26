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
// 0.5.162: read with the game's own reader (4090: exe+0x27BD660, used by the Move and by the StartAction), a
// MoveData is: +0x04 position / +0x10 rotation / +0x20 scale RELATIVE to the parent, +0x44 the parent, +0x4C the
// PARENT's own world place (position, rotation, scale; (0, 0, 0) with no parent), +0x8C a transform nothing here
// needs, and only then +0xB4 the world rotation and +0xC4 the world position: those two are what goes into the
// copy's movement buffer. Until 0.5.161 "+0x8C, 0x44 bytes" was taken for one unused field and zeroed, so every
// Move of an enemy copy and every message whose parent was taken away put the copy at the map origin.
//
// put_world() writes what a MoveData with no parent carries.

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
inline constexpr size_t kPathWorldLen = 0x28;
inline constexpr size_t kSampleRot = 0xB4;  // world rotation, what the game plays
inline constexpr size_t kSamplePos = 0xC4;  // world position, what the game plays
inline constexpr size_t kEnd = kSamplePos + 12;
static_assert(kPathWorld + kPathWorldLen == kSampleRot && kSampleRot + 16 == kSamplePos);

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

inline bool real_place(const float p[3]) {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) && !near_origin(p);
}
inline bool unit_rot(const float q[4]) {
    const float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    return std::isfinite(n) && n > 0.5f && n < 1.5f;
}

// The world position of the MoveData (nullopt: too short or not finite). With a parent +0x04 is relative, so the
// played one comes first; with none +0x04 does (a sender before 0.5.162 left the played one behind in the Moves it
// made itself).
inline std::optional<std::array<float, 3>> world_pos(const std::vector<uint8_t>& v, size_t base) {
    if (base + kEnd > v.size()) return std::nullopt;
    std::array<float, 3> first, second;
    const bool parented = has_parent(v, base);
    std::memcpy(first.data(), v.data() + base + (parented ? kSamplePos : kWorldPos), 12);
    std::memcpy(second.data(), v.data() + base + (parented ? kWorldPos : kSamplePos), 12);
    if (real_place(first.data())) return first;
    if (real_place(second.data())) return second;
    if (!std::isfinite(first[0]) || !std::isfinite(first[1]) || !std::isfinite(first[2])) return std::nullopt;
    return first;
}

// At `pos` facing `rot` (nullptr: as it faces now) in the world, with no parent. False when v is too short.
inline bool put_world(std::vector<uint8_t>& v, size_t base, const float pos[3], const float* rot = nullptr) {
    if (base + kEnd > v.size()) return false;
    uint8_t* m = v.data() + base;
    float q[4];
    if (rot) {
        std::memcpy(q, rot, sizeof q);
    } else {
        const bool parented = has_parent(v, base);
        std::memcpy(q, m + (parented ? kSampleRot : kWorldRot), sizeof q);
        if (!unit_rot(q)) std::memcpy(q, m + (parented ? kWorldRot : kSampleRot), sizeof q);
    }
    float p[3];
    std::memcpy(p, pos, sizeof p);
    const float zero[3] = {0.0f, 0.0f, 0.0f}, none[4] = {0.0f, 0.0f, 0.0f, 1.0f}, one[3] = {1.0f, 1.0f, 1.0f};
    std::memcpy(m + kWorldPos, p, sizeof p);
    std::memcpy(m + kWorldRot, q, sizeof q);
    std::memset(m + kParent, 0xFF, 8);
    std::memcpy(m + kLocalPos, zero, sizeof zero);
    std::memcpy(m + kLocalRot, none, sizeof none);
    std::memcpy(m + kLocalScale, one, sizeof one);
    std::memset(m + kPathWorld, 0, kPathWorldLen);
    std::memcpy(m + kSampleRot, q, sizeof q);
    std::memcpy(m + kSamplePos, p, sizeof p);
    return true;
}

// Takes the parent away; it stays where it is in the world. A world position at the map origin (relative too)
// becomes `last_good`, the copy's last real one, when there is one.
// Returns false (and changes nothing) when v is too short.
inline bool flatten(std::vector<uint8_t>& v, size_t base, const float* last_good) {
    if (base + kEnd > v.size()) return false;
    const auto w = world_pos(v, base);
    std::array<float, 3> p{};
    if (w) p = *w;
    if ((!w || near_origin(p.data())) && last_good && !near_origin(last_good)) std::memcpy(p.data(), last_good, 12);
    return put_world(v, base, p.data());
}

// With no parent: a position at the map origin is not one (a relative read
// on the sender's side); the last real one stands in. True if it did.
inline bool fix_origin(std::vector<uint8_t>& v, size_t base, const float* last_good) {
    if (!last_good || near_origin(last_good) || base + kEnd > v.size()) return false;
    const auto p = world_pos(v, base);
    if (p && !near_origin(p->data())) return false;
    return put_world(v, base, last_good);
}

// With no parent the relative position and the played one are the same place. When they are not (a Move a sender
// before 0.5.162 made itself, one of them at the map origin) both become the real one. True if something changed.
inline constexpr float kSamePlace = 0.25f;
inline bool sync_sample(std::vector<uint8_t>& v, size_t base) {
    if (base + kEnd > v.size() || has_parent(v, base)) return false;
    const auto p = world_pos(v, base);
    if (!p || near_origin(p->data())) return false;
    float a[3], b[3];
    std::memcpy(a, v.data() + base + kWorldPos, 12);
    std::memcpy(b, v.data() + base + kSamplePos, 12);
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    if (dx * dx + dy * dy + dz * dz <= kSamePlace * kSamePlace) return false;
    return put_world(v, base, p->data());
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
