#pragma once
// Minigames between the two players (0.5.72), RelKind::Game (older builds acknowledge and drop it).
// Pure logic here (unit-tested); keys, HUD lines and positions in coop.cpp.
//   Ctrl+7  rock-paper-scissors: a round opens on both screens for 15 s; Ctrl+1 rock, Ctrl+2 paper,
//           Ctrl+3 scissors (instead of quick chat while the round is open). Score kept per session.
//   Ctrl+8  hunting contest: 3 minutes, most kills wins; each kill shows on both screens.
//   Ctrl+9  hide and seek, you seek: the other player hides for 30 s (their map pin, name tag and
//           minimap icon are hidden from you), then you have 3 minutes to get within 6 m of them.
//   Ctrl+0  calls off a hunt or hide and seek.
// Each game is named by a sequence number (the starter's clock): messages of another round are ignored.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace cdmp::minigames {

enum class Type : uint8_t {
    RpsStart = 0,   // seq
    RpsPick = 1,    // seq, a = 1 rock | 2 paper | 3 scissors
    HuntStart = 2,  // seq, n = seconds
    HuntScore = 3,  // seq, n = kills so far
    HideStart = 4,  // seq (the sender seeks)
    HideFound = 5,  // seq, f = seconds of seeking
    Cancel = 6,     // seq (a hunt or hide and seek)
    Kill = 7,       // seq = 1, n = the sender's kills this session (kill feed, 0.5.73)
    Stamina = 8,    // seq = 1, a = the sender's stamina in percent 0..100 (0.5.73)
    DuelStart = 9,  // seq (0.5.73)
    DuelHit = 10,   // seq, a = round, n = the blow's base HP x1000 (the hit player applies it)
    DuelLost = 11,  // seq, a = round: the sender lost that round
    FishStart = 12, // seq, n = seconds (fishing contest, 0.5.73)
    FishScore = 13, // seq, n = the sender's points
};
inline constexpr uint8_t kLastType = static_cast<uint8_t>(Type::FishScore);

struct Msg {
    Type type = Type::RpsStart;
    uint8_t a = 0;
    uint32_t seq = 0;
    uint32_t n = 0;
    float f = 0.0f;
};
inline constexpr size_t kSize = 14;

inline std::vector<uint8_t> encode(const Msg& m) {
    std::vector<uint8_t> b(kSize, 0);
    b[0] = static_cast<uint8_t>(m.type);
    b[1] = m.a;
    std::memcpy(b.data() + 2, &m.seq, 4);
    std::memcpy(b.data() + 6, &m.n, 4);
    std::memcpy(b.data() + 10, &m.f, 4);
    return b;
}

inline std::optional<Msg> decode(const std::vector<uint8_t>& b) {
    if (b.size() != kSize || b[0] > kLastType) return std::nullopt;
    Msg m;
    m.type = static_cast<Type>(b[0]);
    m.a = b[1];
    std::memcpy(&m.seq, b.data() + 2, 4);
    std::memcpy(&m.n, b.data() + 6, 4);
    std::memcpy(&m.f, b.data() + 10, 4);
    if (m.seq == 0) return std::nullopt;
    switch (m.type) {
        case Type::RpsPick:
            if (m.a < 1 || m.a > 3) return std::nullopt;
            break;
        case Type::HuntStart:
            if (m.n < 30 || m.n > 30 * 60) return std::nullopt;
            break;
        case Type::HuntScore:
            if (m.n > 10000) return std::nullopt;
            break;
        case Type::HideFound:
            if (!std::isfinite(m.f) || m.f < 0.0f || m.f > 3600.0f) return std::nullopt;
            break;
        case Type::Kill:
            if (m.n > 1000000) return std::nullopt;
            break;
        case Type::Stamina:
            if (m.a > 100) return std::nullopt;
            break;
        case Type::DuelHit:
            if (m.a < 1 || m.a > 5 || m.n == 0 || m.n > 200000) return std::nullopt;
            break;
        case Type::DuelLost:
            if (m.a < 1 || m.a > 5) return std::nullopt;
            break;
        case Type::FishStart:
            if (m.n < 60 || m.n > 30 * 60) return std::nullopt;
            break;
        case Type::FishScore:
            if (m.n > 100000) return std::nullopt;
            break;
        default:
            break;
    }
    return m;
}

// ---- Kill feed ---------------------------------------------------------------------------------
// The other player's kills, shown at most every kKillFeedMs as one line ("got 3 kills").
inline constexpr uint32_t kKillFeedMs = 3000;
struct KillFeed {
    uint32_t total = 0;    // their kills this session (as far as we know)
    uint32_t pending = 0;  // not shown yet
    uint32_t shown_ms = 0;
    void add(uint32_t n) {
        total += n;
        pending += n;
    }
    void set_total(uint32_t t) {
        if (t > total) add(t - total);
    }
    // The count to show now (0 = nothing yet).
    uint32_t take(uint32_t now_ms) {
        if (!pending || (shown_ms && now_ms - shown_ms < kKillFeedMs)) return 0;
        const uint32_t n = pending;
        pending = 0;
        shown_ms = now_ms;
        return n;
    }
};

// Stamina: send when it moved by kStaminaStep percent, at most every kStaminaMs.
inline constexpr uint32_t kStaminaMs = 1000;
inline constexpr int kStaminaStep = 3;
inline bool stamina_worth_sending(int last_sent, int now_pct, uint32_t since_ms) {
    if (since_ms < kStaminaMs) return false;
    return last_sent < 0 || now_pct - last_sent >= kStaminaStep || last_sent - now_pct >= kStaminaStep ||
           (now_pct != last_sent && (now_pct == 0 || now_pct == 100));
}

// ---- Rock-paper-scissors ----------------------------------------------------------------------
inline constexpr uint32_t kRpsWindowMs = 15000;
inline const char* rps_name(uint8_t p) { return p == 1 ? "Rock" : p == 2 ? "Paper" : p == 3 ? "Scissors" : "?"; }
// 1 = a beats b, -1 = b beats a, 0 = tie.
inline int rps_outcome(uint8_t a, uint8_t b) {
    if (a == b) return 0;
    return (a == 1 && b == 3) || (a == 2 && b == 1) || (a == 3 && b == 2) ? 1 : -1;
}

struct Rps {
    bool open = false;
    uint32_t seq = 0;
    uint32_t start_ms = 0;
    uint8_t mine = 0, theirs = 0;
    int wins = 0, losses = 0, ties = 0;  // this session

    // A round starts (ours or theirs). When both start one at once, the higher number wins.
    bool start(uint32_t s, uint32_t now_ms) {
        if (open && s < seq) return false;
        if (open && s == seq) return false;
        open = true;
        seq = s;
        start_ms = now_ms;
        mine = theirs = 0;
        return true;
    }
    bool pick(uint8_t p) {
        if (!open || mine || p < 1 || p > 3) return false;
        mine = p;
        return true;
    }
    void their_pick(uint32_t s, uint8_t p) {
        if (open && s == seq && !theirs) theirs = p;
    }
    // Once both picked: the outcome for us (and the round closes, score counted).
    std::optional<int> result() {
        if (!open || !mine || !theirs) return std::nullopt;
        open = false;
        const int r = rps_outcome(mine, theirs);
        (r > 0 ? wins : r < 0 ? losses : ties)++;
        return r;
    }
    bool timed_out(uint32_t now_ms) {
        if (!open || now_ms - start_ms < kRpsWindowMs) return false;
        open = false;
        return true;
    }
};

// ---- Hunting contest ---------------------------------------------------------------------------
inline constexpr uint32_t kHuntSeconds = 180;
inline constexpr uint32_t kHuntGraceMs = 3000;  // for the last score to arrive

struct Hunt {
    bool on = false;
    uint32_t seq = 0;
    uint32_t end_ms = 0;
    uint32_t base = 0;  // our kill counter when it started
    uint32_t mine = 0, theirs = 0;

    void start(uint32_t s, uint32_t now_ms, uint32_t seconds, uint32_t kills_now) {
        *this = Hunt{};
        on = true;
        seq = s;
        end_ms = now_ms + seconds * 1000;
        base = kills_now;
    }
    // Our kill counter now; true when our score went up (still inside the time).
    bool on_kills(uint32_t kills_now, uint32_t now_ms) {
        if (!on || static_cast<int32_t>(now_ms - end_ms) >= 0) return false;
        const uint32_t m = kills_now - base;
        if (m == mine) return false;
        mine = m;
        return true;
    }
    void their_score(uint32_t s, uint32_t n) {
        if (on && s == seq && n > theirs) theirs = n;
    }
    uint32_t seconds_left(uint32_t now_ms) const {
        const int32_t left = static_cast<int32_t>(end_ms - now_ms);
        return left > 0 ? static_cast<uint32_t>((left + 999) / 1000) : 0;
    }
    // After the time and the grace: the outcome for us, once (and it ends).
    std::optional<int> result(uint32_t now_ms) {
        if (!on || static_cast<int32_t>(now_ms - (end_ms + kHuntGraceMs)) < 0) return std::nullopt;
        on = false;
        return mine > theirs ? 1 : mine < theirs ? -1 : 0;
    }
};

// ---- Hide and seek -----------------------------------------------------------------------------
inline constexpr uint32_t kHideMs = 30000;
inline constexpr uint32_t kSeekMs = 180000;
inline constexpr float kFoundM = 6.0f;

struct HideSeek {
    enum class Phase { Off, Hiding, Seeking };
    bool on = false;
    bool seeker = false;
    uint32_t seq = 0;
    uint32_t start_ms = 0;
    float last_hint_m = -1.0f;
    bool seeking_announced = false;

    void start(uint32_t s, bool we_seek, uint32_t now_ms) {
        *this = HideSeek{};
        on = true;
        seq = s;
        seeker = we_seek;
        start_ms = now_ms;
    }
    Phase phase(uint32_t now_ms) const {
        if (!on) return Phase::Off;
        return now_ms - start_ms < kHideMs ? Phase::Hiding : Phase::Seeking;
    }
    bool timed_out(uint32_t now_ms) const { return on && now_ms - start_ms >= kHideMs + kSeekMs; }
    float seek_seconds(uint32_t now_ms) const {
        return now_ms - start_ms <= kHideMs ? 0.0f : static_cast<float>(now_ms - start_ms - kHideMs) / 1000.0f;
    }
    // Seeker, while seeking: found them at this distance?
    bool found(float distance_m, uint32_t now_ms) const {
        return on && seeker && phase(now_ms) == Phase::Seeking && distance_m >= 0.0f && distance_m <= kFoundM;
    }
    // Seeker: hide the other player's map pin, name tag and minimap icon.
    bool hide_marks(uint32_t now_ms) const { return on && seeker && phase(now_ms) != Phase::Off; }
    // Seeker hint: "Warmer" / "Colder" / "" against the last hint's distance.
    const char* hint(float distance_m) {
        const float last = last_hint_m;
        last_hint_m = distance_m;
        if (last < 0.0f || std::fabs(distance_m - last) < 5.0f) return "";
        return distance_m < last ? "Warmer" : "Colder";
    }
};

// ---- Fishing contest: a Hunt counting fish points --------------------------------------------
inline constexpr uint32_t kFishSeconds = 360;

// ---- Duel (no deaths) --------------------------------------------------------------------------
// Ctrl+- : best of 3. Each round: a 3 s countdown, then a fight until one player is down to 10 % HP
// (the hit player's mod applies the blows to its own HP, clamped there: nobody dies), then 5 s and
// both are healed to their HP at the round's start. Idea and damage scale: Co-op+ (coop_duel).
inline constexpr uint32_t kDuelCountdownMs = 3000;
inline constexpr uint32_t kDuelBetweenMs = 5000;
inline constexpr int kDuelWinsNeeded = 2;

// Damage (x1000) of a blow with this base on a player with this max HP, never below the 10 % floor
// from `hp_now` (shadow HP x1000). 0 = nothing (already at the floor).
inline int64_t duel_floor(int64_t hp_max) { return hp_max / 10; }
inline int64_t duel_damage(int64_t base_x1000, int64_t hp_max, int64_t hp_now) {
    if (hp_max <= 0 || base_x1000 <= 0) return 0;
    const double base = base_x1000 / 1000.0;
    double d = hp_max * (0.04 + base / 40.0 * 0.06);
    d = std::clamp(d, hp_max / 50.0, hp_max / 4.0);
    const int64_t room = hp_now - duel_floor(hp_max);
    if (room <= 0) return 0;
    return std::min<int64_t>(static_cast<int64_t>(d), room);
}
inline bool duel_down(int64_t hp_max, int64_t hp_now) { return hp_max > 0 && hp_now <= duel_floor(hp_max) + 500; }

struct Duel {
    enum class Phase { Off, Countdown, Fight, Between };
    enum class Step { None, Go, NextRound, Over };
    Phase phase = Phase::Off;
    uint32_t seq = 0;
    uint8_t round = 1;
    int mine = 0, theirs = 0;  // rounds won
    uint32_t phase_ms = 0;

    bool on() const { return phase != Phase::Off; }
    void start(uint32_t s, uint32_t now_ms) {
        *this = Duel{};
        phase = Phase::Countdown;
        seq = s;
        phase_ms = now_ms;
    }
    bool over() const { return mine >= kDuelWinsNeeded || theirs >= kDuelWinsNeeded; }
    Step tick(uint32_t now_ms) {
        if (phase == Phase::Countdown && now_ms - phase_ms >= kDuelCountdownMs) {
            phase = Phase::Fight;
            phase_ms = now_ms;
            return Step::Go;
        }
        if (phase == Phase::Between && now_ms - phase_ms >= kDuelBetweenMs) {
            if (over()) {
                phase = Phase::Off;
                return Step::Over;
            }
            ++round;
            phase = Phase::Countdown;
            phase_ms = now_ms;
            return Step::NextRound;
        }
        return Step::None;
    }
    // A round ends (once): we lost it / they lost it.
    bool lost(uint8_t r, uint32_t now_ms) { return end_round(r, now_ms, theirs); }
    bool they_lost(uint8_t r, uint32_t now_ms) { return end_round(r, now_ms, mine); }

private:
    bool end_round(uint8_t r, uint32_t now_ms, int& winner) {
        if (phase != Phase::Fight || r != round) return false;
        ++winner;
        phase = Phase::Between;
        phase_ms = now_ms;
        return true;
    }
};

}  // namespace cdmp::minigames
