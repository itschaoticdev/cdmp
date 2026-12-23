#pragma once
// The game half of linked boss fights (common/boss_share.h, docs/research/bosses-4090.md): which boss (or other
// unique character) of our own world we are fighting, what our blows take off it, whether a cutscene plays, and
// the partner's damage put on it. "Special" = its variant is in the game's Boss / MiddleBoss / Unique list.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace cdmp::net {

// Sniffer writer thread.
void boss_link_observe_s2c(const uint8_t* packet, size_t size);
void boss_link_observe_c2s(const uint8_t* packet, size_t size);

struct BossFight {
    uint32_t key = 0, variant = 0;
    int64_t hp = 0, hp_max = 0;  // x1000
};
// Any thread. The special enemy that fights us now (the latest one), if we know its HP.
std::optional<BossFight> boss_link_fight();
// A cutscene of our own story is playing.
bool boss_link_cutscene();
// What our own blows took off special enemies since the last call: variant, parts per million of max HP.
std::vector<std::pair<uint32_t, uint32_t>> boss_link_take_damage();
// Network thread: take `hp` whole HP off our boss, as the partner's share.
bool boss_link_apply(uint32_t key, int32_t hp);

}  // namespace cdmp::net
