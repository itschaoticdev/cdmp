#pragma once
// Co-op enemy toughness (0.5.70, [coop] enemy_hp_scale): an enemy that both
// players are fighting takes damage / k from either player, which works like
// k times its HP. No game message can raise an enemy's max HP (the stat code
// caps a raise at max), so the owner of the enemy:
// - divides the other player's blows (guest_hits apply_hit) by k, and
// - gives back part of its own native blows with a positive VaryStatCheatReq
//   (never past max HP).
// 1.0 = off; 1.5 by default since 0.5.71.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace cdmp::coop_scaling {

inline constexpr float kMinScale = 1.0f;
inline constexpr float kMaxScale = 4.0f;
inline constexpr uint32_t kFightWindowMs = 30000;  // an enemy the other player hit this recently counts

inline float clamp_scale(float k) {
    if (!std::isfinite(k)) return 1.0f;
    return std::clamp(k, kMinScale, kMaxScale);
}
inline bool active(float k) { return clamp_scale(k) > 1.001f; }

// The other player's blow of `damage` HP, scaled: never below 1 (a blow always hurts), 0 stays 0.
inline int32_t guest_damage(int32_t damage, float k) {
    if (damage <= 0 || !active(k)) return damage;
    return std::max<int32_t>(1, static_cast<int32_t>(std::lround(damage / clamp_scale(k))));
}

// HP to give back after our own native blow of `damage` HP: damage - damage / k (at least 1 kept).
inline int32_t give_back(double damage, float k) {
    if (!(damage >= 1.0) || !active(k)) return 0;
    const int32_t d = static_cast<int32_t>(std::lround(damage));
    const int32_t keep = std::max<int32_t>(1, static_cast<int32_t>(std::lround(d / clamp_scale(k))));
    return std::max<int32_t>(0, d - keep);
}

}  // namespace cdmp::coop_scaling
