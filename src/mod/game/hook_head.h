#pragma once
// A function head we hook, checked before hooking: the game's own bytes, or the game's bytes
// behind another mod's jump (shared by the sniffer and HorseDiag since 0.5.66).
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include "mod/game/safe_memory.h"

namespace cdmp::game {

// 0.5.43: feemerboy 12-06 (FlightFreedom / WyvernAndBlackstarBoost / CharacterCreator / InstantSurgery
// .asi): "function prologues don't match" - another mod hooks the same function, so the sniffer
// stayed off and with it all of co-op (the other player never appeared, 13 min). The game build is
// already proven by the PE timestamp; when the only difference is another mod's jump at the start
// (E9 rel32 or FF 25 jmp [rip], NOP/INT3 padding after it) and the rest of the head is the game's,
// our mid hook goes on top of theirs: safetyhook moves their jump into our trampoline, both run.
// Returns "" when the head is usable, else why not (with the bytes found).
inline std::string head_usable(uintptr_t addr, const uint8_t* expected, size_t n, bool* other_mod) {
    *other_mod = false;
    std::vector<uint8_t> got(n);
    if (!game::safe_read(addr, got.data(), n)) return "unreadable";
    if (std::memcmp(got.data(), expected, n) == 0) return {};
    size_t k = 0;
    if (got[0] == 0xE9) {
        k = 5;
    } else if (n >= 6 && got[0] == 0xFF && got[1] == 0x25) {
        int32_t disp;
        std::memcpy(&disp, &got[2], 4);
        k = disp == 0 ? 14 : 6;  // jmp [rip+0] with the address right after it
    }
    std::string bytes;
    for (uint8_t c : got) bytes += std::format(" {:02X}", c);
    if (k == 0) return "other bytes:" + bytes;
    while (k < n && (got[k] == 0x90 || got[k] == 0xCC) && got[k] != expected[k]) ++k;
    if (k < n && std::memcmp(&got[k], &expected[k], n - k) != 0) return "other bytes:" + bytes;
    *other_mod = true;
    return {};
}

}  // namespace cdmp::game
