#pragma once
// Revive your partner (0.5.70, [coop] partner_revive, on by default since 0.5.71):
// stand by the other player while they are down and hold E for 3 s. Their
// own game then sends its server the game's own ReviveReq (the "Instant
// Revive" pattern, ReviveReq{player, 0, 1, 0, 0}), so they stand up where
// they fell. Only while they are still on the death screen: never once they
// started their own checkpoint revive (two revives at once left a player
// with no HUD) or while loading.
//
// Wire (RelKind::Revive, reliable): u8 type | u32 death number.
//   Down   (dead side -> other): "I died", with my death number
//   Revive (reviver -> dead side): "get up", for that death number
//   Up     (dead side -> other): "I'm up" (any way)
// Older builds acknowledge and drop the kind.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace cdmp::revive {

enum class Type : uint8_t { Down = 0, Revive = 1, Up = 2 };
struct Msg {
    Type type = Type::Down;
    uint32_t seq = 0;
};
inline constexpr size_t kSize = 5;

inline std::vector<uint8_t> encode(const Msg& m) {
    std::vector<uint8_t> b(kSize);
    b[0] = static_cast<uint8_t>(m.type);
    std::memcpy(b.data() + 1, &m.seq, 4);
    return b;
}
inline std::optional<Msg> decode(const std::vector<uint8_t>& b) {
    if (b.size() != kSize || b[0] > static_cast<uint8_t>(Type::Up)) return std::nullopt;
    Msg m;
    m.type = static_cast<Type>(b[0]);
    std::memcpy(&m.seq, b.data() + 1, 4);
    if (m.seq == 0) return std::nullopt;
    return m;
}

inline constexpr uint32_t kHoldMs = 3000;      // hold E this long
inline constexpr float kRangeM = 3.5f;         // from their copy
inline constexpr uint32_t kSettleMs = 1500;    // let the death screen open first
inline constexpr uint32_t kResendMs = 5000;    // a reviver may try again after this

// The side that died.
struct DeadSide {
    bool dead = false;
    uint32_t seq = 0;          // our deaths this session
    uint32_t dead_ms = 0;
    bool self_reviving = false;  // we started our own checkpoint revive
    bool revive_sent = false;    // we sent the ReviveReq for this death

    uint32_t on_dead(uint32_t now_ms) {
        dead = true;
        ++seq;
        dead_ms = now_ms;
        self_reviving = revive_sent = false;
        return seq;
    }
    void on_up() { dead = false; }
    void on_self_revive() {
        if (dead) self_reviving = true;
    }
    // A Revive from the other player: true = send the ReviveReq now (once).
    bool accept(uint32_t for_seq, uint32_t now_ms, bool loading) {
        if (!dead || self_reviving || revive_sent || loading || for_seq != seq) return false;
        if (now_ms - dead_ms < kSettleMs) return false;
        revive_sent = true;
        return true;
    }
};

// The side that revives: hold progress while in range with the key down.
struct Reviver {
    bool partner_down = false;
    uint32_t partner_seq = 0;
    uint32_t held_ms = 0;
    uint32_t last_ms = 0;
    uint32_t sent_ms = 0;
    bool sent = false;

    void on_down(uint32_t seq) {
        partner_down = true;
        partner_seq = seq;
        held_ms = 0;
        sent = false;
    }
    void on_up() {
        partner_down = false;
        held_ms = 0;
    }
    enum class Step { None, OutOfRange, Prompt, Holding, Send };
    Step step(float distance_m, bool key_down, uint32_t now_ms) {
        const uint32_t dt = last_ms ? now_ms - last_ms : 0;
        last_ms = now_ms;
        if (!partner_down) return Step::None;
        if (sent && now_ms - sent_ms < kResendMs) return Step::None;
        if (!(distance_m >= 0.0f) || distance_m > kRangeM) {
            held_ms = 0;
            return Step::OutOfRange;
        }
        if (!key_down) {
            held_ms = 0;
            return Step::Prompt;
        }
        held_ms += dt > 200 ? 200 : dt;  // a hitch does not count as holding
        if (held_ms < kHoldMs) return Step::Holding;
        held_ms = 0;
        sent = true;
        sent_ms = now_ms;
        return Step::Send;
    }
    float progress() const { return held_ms >= kHoldMs ? 1.0f : static_cast<float>(held_ms) / kHoldMs; }
};

}  // namespace cdmp::revive
