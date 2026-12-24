#pragma once
// Boss fights with shared quests on ([coop] shared_quests=1, both players): each player's own game runs its own
// boss stage (its phases, cutscenes, rewards and quest are that player's), so when both fight the same boss we
// link the two: what one player's blows take off their boss is also taken off the other's. Never the last
// part: every boss dies, and every phase ends, by the game's own rules. docs/research/bosses-4090.md.
//
// This header is the pure half. Wire (RelKind::Quest, like quest_share.h): u8 format (1) | u8 type | body.
// 0.5.138 and 0.5.139 do not know these types: only BossHello goes to a partner that has not sent one.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace cdmp::boss_share {

inline constexpr uint8_t kFormat = 1;
enum class Type : uint8_t {
    Hello = 3,     // the sender links boss fights
    Fight = 4,     // u32 variant (characterinfo key) of the boss the sender is fighting, 0 = none
    Damage = 5,    // u32 variant | u32 parts per million of its max HP the sender's blows took off
    Cutscene = 6,  // u32 1 = the sender's cutscene started, 0 = it ended
    Health = 7,    // u32 variant | u32 parts per million its boss has left, once as the link goes on (0.5.148;
                   // older ones ignore it with a line in the log)
};
struct Message {
    Type type = Type::Hello;
    uint32_t a = 0, b = 0;
};

inline size_t body_size(Type t) { return t == Type::Hello ? 0 : t == Type::Damage || t == Type::Health ? 8 : 4; }
// Is it one of ours (else quest_share.h decodes it)?
inline bool is_boss_message(std::span<const uint8_t> b) {
    return b.size() >= 2 && b[0] == kFormat && b[1] >= static_cast<uint8_t>(Type::Hello) &&
           b[1] <= static_cast<uint8_t>(Type::Health);
}
inline std::vector<uint8_t> encode(const Message& m) {
    std::vector<uint8_t> v(2 + body_size(m.type));
    v[0] = kFormat;
    v[1] = static_cast<uint8_t>(m.type);
    if (v.size() >= 6) std::memcpy(v.data() + 2, &m.a, 4);
    if (v.size() >= 10) std::memcpy(v.data() + 6, &m.b, 4);
    return v;
}
inline std::optional<Message> decode(std::span<const uint8_t> b) {
    if (!is_boss_message(b)) return std::nullopt;
    Message m;
    m.type = static_cast<Type>(b[1]);
    if (b.size() != 2 + body_size(m.type)) return std::nullopt;
    if (b.size() >= 6) std::memcpy(&m.a, b.data() + 2, 4);
    if (b.size() >= 10) std::memcpy(&m.b, b.data() + 6, 4);
    if (m.type == Type::Cutscene && m.a > 1) return std::nullopt;
    if (m.type == Type::Damage && (m.a == 0 || m.b == 0)) return std::nullopt;
    if (m.type == Type::Health && (m.a == 0 || m.b == 0 || m.b > 1000000)) return std::nullopt;
    return m;
}

inline constexpr uint32_t kMaxBlowPpm = 100000;  // one message: at most 10 % of the boss
inline constexpr uint32_t kMaxBankPpm = 250000;  // waiting (our cutscene, a loading screen): at most 25 %
inline constexpr uint32_t kMaxStepPpm = 20000;   // one step on our boss: at most 2 %, so no phase is jumped over
inline constexpr uint32_t kStepMs = 200;
inline constexpr int64_t kFloorDivisor = 100;    // the last 1 % (at least 1 HP) is for the player's own blows

// Damage (x1000) as parts per million of max (x1000); 0 = nothing to send.
inline uint32_t to_ppm(int64_t damage, int64_t max) {
    if (damage <= 0 || max <= 0) return 0;
    if (damage >= max) return kMaxBlowPpm;
    return static_cast<uint32_t>(std::min<int64_t>(damage * 1000000 / max, kMaxBlowPpm));
}

// The partner's damage waiting for our own boss.
class Bank {
public:
    void add(uint32_t variant, uint32_t ppm) {
        if (variant != variant_) ppm_ = 0, variant_ = variant;
        ppm_ = std::min(kMaxBankPpm, ppm_ + std::min(ppm, kMaxBlowPpm));
    }
    // Whole HP to take off our boss now (its hp and max are x1000); what is less than 1 HP waits.
    int32_t take(uint32_t variant, int64_t hp, int64_t max, uint32_t now_ms) {
        if (!ppm_ || variant != variant_ || max <= 0 || hp <= 0) return 0;
        if (stepped_ && now_ms - step_ms_ < kStepMs) return 0;
        const int64_t floor = std::max<int64_t>(1000, max / kFloorDivisor);
        if (hp - floor < 1000) {
            ppm_ = 0;  // as low as we take it
            return 0;
        }
        const int64_t step = std::min(ppm_, kMaxStepPpm);
        const int64_t units = std::min(max * step / 1000000 / 1000, (hp - floor) / 1000);
        if (units < 1) {
            // A boss so small that a whole step is under 1 HP never gets one: do not wait for ever.
            if (ppm_ >= kMaxStepPpm) ppm_ = 0;
            return 0;
        }
        const int64_t used = std::max<int64_t>(1, units * 1000 * 1000000 / max);
        ppm_ -= static_cast<uint32_t>(std::min<int64_t>(used, ppm_));
        step_ms_ = now_ms;
        stepped_ = true;
        return static_cast<int32_t>(units);
    }
    uint32_t waiting() const { return ppm_; }
    void clear() { ppm_ = 0, variant_ = 0, stepped_ = false; }

private:
    uint32_t variant_ = 0, ppm_ = 0, step_ms_ = 0;
    bool stepped_ = false;
};

// Joining a fight late: our boss comes down to what the partner's had left, through the Bank, so by the same small
// steps, never into the last 1 %, and waiting during our cutscenes. Only for the one who came second (the first
// one's boss may be in an earlier phase), and once for each boss actor.
class CatchUp {
public:
    static constexpr uint32_t kMinGapPpm = 30000;  // less than 3 % apart: leave it
    void theirs(uint32_t variant, uint32_t left_ppm) { variant_ = variant, left_ = left_ppm; }
    void begin(uint32_t key, bool late) {
        active_ = late && key != done_key_;
        measured_ = false;
        owed_ = 0;
        if (active_) done_key_ = key;
    }
    // What to put in the Bank now; call it only while the Bank is empty.
    uint32_t step(uint32_t variant, int64_t hp, int64_t max) {
        if (!active_ || !variant || variant != variant_ || hp <= 0 || max <= 0) return 0;
        if (!measured_) {
            measured_ = true;
            const int64_t ours = std::min<int64_t>(hp * 1000000 / max, 1000000);
            owed_ = ours > int64_t{left_} + kMinGapPpm ? static_cast<uint32_t>(ours - left_) : 0;
        }
        const uint32_t now = std::min(owed_, kMaxStepPpm);
        owed_ -= now;
        if (!owed_) active_ = false;
        return now;
    }
    void end() { active_ = false, variant_ = 0, left_ = 0, owed_ = 0; }
    void clear() { end(), done_key_ = 0; }

private:
    uint32_t variant_ = 0, left_ = 0, done_key_ = 0, owed_ = 0;
    bool active_ = false, measured_ = false;
};

// The blows of the partner we put in must never come back to them as ours. The game makes no damage receipt for
// them (pieza4-capturas.md); if a build ever does, a receipt of exactly that size just after one is dropped.
class EchoGuard {
public:
    static constexpr uint32_t kWindowMs = 1000;
    void injected(uint32_t key, int64_t damage, uint32_t now_ms) {
        prune(now_ms);
        if (list_.size() < 64) list_.push_back({key, damage, now_ms});
    }
    bool is_echo(uint32_t key, int64_t damage, uint32_t now_ms) {
        prune(now_ms);
        const auto it = std::find_if(list_.begin(), list_.end(),
                                     [&](const Item& i) { return i.key == key && i.damage == damage; });
        if (it == list_.end()) return false;
        list_.erase(it);
        return true;
    }

private:
    struct Item {
        uint32_t key;
        int64_t damage;
        uint32_t ms;
    };
    void prune(uint32_t now_ms) {
        std::erase_if(list_, [&](const Item& i) { return now_ms - i.ms >= kWindowMs; });
    }
    std::vector<Item> list_;
};

}  // namespace cdmp::boss_share
