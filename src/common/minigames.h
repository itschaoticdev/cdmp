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
};
inline constexpr uint8_t kLastType = static_cast<uint8_t>(Type::Cancel);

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
        default:
            break;
    }
    return m;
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

}  // namespace cdmp::minigames
