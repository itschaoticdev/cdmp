#pragma once
// 0.5.154: the horse sent to the other player is the one actually ridden.
//
// Only our own horses came as "user record + mount record" loads, and only the last of those was kept. zezer
// 12-24 rode 0xB010374A, a horse of the world: "there is no horse copy", the rider's copy was reloaded behind
// them every 4 s. Mounts of the world load as ONE record; this turns it into the shape of an owned one, which
// every version of the mod already accepts (caballo-coop.md 8.2):
//   world: u16 len | u8 5 | u32 key | u32 owner 0      | u8 slot 0xFF | u64 | data: u32 owning user, ...
//   owned: u16 9 | u8 0 | u32 user | u32 0 | u16 len | u8 5 | u32 key | u32 user | u8 slot | u64 | data ...
// The owning user in the data is what makes the copy follow our messages instead of its own AI.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace cdmp::world_mount {

inline constexpr uint8_t kMountType = 5;
inline constexpr size_t kUserRecord = 11;   // bytes put in front
inline constexpr size_t kMinLoad = 0x100;   // a real one is 7 kB and more
inline constexpr size_t kMaxLoad = 0x8000;
inline constexpr uint8_t kSlots = 100;      // the game's container of a user's actors

inline bool is_world_mount(const uint8_t* p, size_t n) {
    if (n < kMinLoad || n > kMaxLoad) return false;
    uint16_t len = 0;
    std::memcpy(&len, p, 2);
    return size_t{len} + 2 == n && p[2] == kMountType;
}

// A slot for the mount that is not the character's own.
inline uint8_t free_slot(uint8_t character_slot) { return character_slot == 7 ? 6 : 7; }

inline std::optional<std::vector<uint8_t>> as_owned(const std::vector<uint8_t>& load, uint32_t user, uint8_t slot) {
    if (!user || slot >= kSlots || !is_world_mount(load.data(), load.size())) return std::nullopt;
    std::vector<uint8_t> out(kUserRecord, 0);
    out[0] = 9;
    std::memcpy(out.data() + 3, &user, 4);
    out.insert(out.end(), load.begin(), load.end());
    std::memcpy(out.data() + 0x12, &user, 4);
    out[0x16] = slot;
    std::memcpy(out.data() + 0x1F, &user, 4);
    return out;
}

}  // namespace cdmp::world_mount
