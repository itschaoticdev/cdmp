#pragma once
// DoFrameEventReq (an attack's hit frame): where the attack is named. Read from the game's own parser
// (tools/port/troc_layout.py 4090): u8 type and its fields at +0x1FB, then u8, u16 count, the target entries.
// It was 4 bytes earlier up to 1.0.0.3732. Until 0.5.140 the mod kept reading there, so every attack got a number
// that never came again (01010000/1184, /6816...: 1245 of 1245 learnt on 4090 in the players' logs).

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace cdmp::frame_event {

inline constexpr size_t kAccessor = 0x1FB;
inline constexpr size_t kFirstEntry = 0x20A;  // the shortest head (type 0)

struct Attack {
    uint32_t hash = 0;   // the action; a projectile: its ProjectileInfo key
    uint32_t frame = 0;  // the hit frame; a projectile: a << 8 | b, which decide its damage
    bool projectile = false;
};
// p: the payload, at least kFirstEntry bytes plus one target entry.
inline Attack attack_of(const uint8_t* p) {
    const auto u32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, p + kAccessor + at, 4);
        return v;
    };
    // Type 1: u8 1 | u32 owner | u32 index | u32 ProjectileInfo | u8 | u32 a | u8 b | u32 shooter | u8.
    if (p[kAccessor] == 1) return {u32(9), u32(14) << 8 | p[kAccessor + 18], true};
    return {u32(2), u32(8), false};  // u8 type | u8 slot | u32 hash | u16 id | u32 frame
}

}  // namespace cdmp::frame_event
