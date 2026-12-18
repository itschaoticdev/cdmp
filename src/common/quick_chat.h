#pragma once
// Quick chat and pings (0.5.69): Ctrl+1..4 send a ready-made message to the other player, Ctrl+5
// puts a pin on their map where we stand. Sent as RelKind::Chat (older builds acknowledge and drop
// it). No typing: the keys are read with GetAsyncKeyState, so the game's own input is untouched.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include "common/protocol.h"

namespace cdmp::quick_chat {

// RaceStart (pos = the finish: the last ping) / RaceDone (pos.x = our time in seconds): race to the pin (0.5.70).
enum class Kind : uint8_t { Message = 0, Ping = 1, RaceStart = 2, RaceDone = 3 };

inline constexpr const char* kMessages[] = {"Follow me!", "Wait for me!", "Help!", "On my way!"};
inline constexpr uint8_t kMessageCount = 4;
inline constexpr size_t kSize = 2 + 12;

struct Msg {
    Kind kind = Kind::Message;
    uint8_t id = 0;        // index into kMessages (Message)
    proto::Vec3 pos{};     // where (Ping)
};

inline std::vector<uint8_t> encode(const Msg& m) {
    std::vector<uint8_t> b(kSize, 0);
    b[0] = static_cast<uint8_t>(m.kind);
    b[1] = m.id;
    const float p[3] = {m.pos.x, m.pos.y, m.pos.z};
    std::memcpy(b.data() + 2, p, sizeof p);
    return b;
}

inline std::optional<Msg> decode(const std::vector<uint8_t>& b) {
    if (b.size() < kSize) return std::nullopt;
    Msg m;
    if (b[0] > static_cast<uint8_t>(Kind::RaceDone)) return std::nullopt;
    m.kind = static_cast<Kind>(b[0]);
    m.id = b[1];
    float p[3];
    std::memcpy(p, b.data() + 2, sizeof p);
    m.pos = {p[0], p[1], p[2]};
    if (m.kind == Kind::Message && m.id >= kMessageCount) return std::nullopt;
    if (m.kind == Kind::RaceDone) {
        if (!std::isfinite(p[0]) || p[0] < 0.0f || p[0] > 3600.0f) return std::nullopt;
        return m;
    }
    if (m.kind == Kind::Ping || m.kind == Kind::RaceStart) {
        for (float v : p) {
            if (!std::isfinite(v)) return std::nullopt;
        }
        if (std::fabs(p[0]) > proto::kMaxWorldCoord || std::fabs(p[2]) > proto::kMaxWorldCoord ||
            std::fabs(p[1]) > proto::kMaxWorldHeight || (std::fabs(p[0]) < 1.0f && std::fabs(p[2]) < 1.0f)) {
            return std::nullopt;
        }
    }
    return m;
}

// Race to the pin: a 3 s countdown from the start message, finished within kRaceFinishM (flat) of the pin.
inline constexpr uint32_t kRaceCountdownMs = 3000;
inline constexpr float kRaceFinishM = 12.0f;
inline constexpr uint32_t kRaceMaxMs = 10 * 60 * 1000;
// 0.5.127: no race to a pin either player stands at (Manu/felix 12-17: Ctrl+5 pinged Manu's own spot, Ctrl+6
// raced to it, both stood there: "0.0 s vs 0.0 s"). Refused when either is closer than this (flat).
inline constexpr float kRaceMinStartM = 30.0f;

inline float flat_dist2(const proto::Vec3& a, const proto::Vec3& b) {
    const float dx = a.x - b.x, dz = a.z - b.z;
    return dx * dx + dz * dz;
}
inline bool race_pin_too_close(const proto::Vec3& pin, const proto::Vec3& at) {
    return flat_dist2(pin, at) < kRaceMinStartM * kRaceMinStartM;
}

struct Race {
    bool on = false;
    proto::Vec3 target{};
    uint32_t go_ms = 0;           // our clock: start + countdown
    float mine = -1.0f;           // our time (s), -1 = not finished
    float theirs = -1.0f;         // the other player's (s)
    bool announced = false;       // the result line was shown
    bool left = false;            // we were outside the finish after GO (a start at the pin must leave first)

    void start(const proto::Vec3& t, uint32_t now_ms) {
        *this = Race{};
        on = true;
        target = t;
        go_ms = now_ms + kRaceCountdownMs;
    }
    // Our position this tick; returns our time when we just crossed the finish.
    std::optional<float> step(const proto::Vec3& at, uint32_t now_ms) {
        if (!on || mine >= 0.0f || static_cast<int32_t>(now_ms - go_ms) < 0) return std::nullopt;
        if (flat_dist2(at, target) > kRaceFinishM * kRaceFinishM) {
            left = true;
            return std::nullopt;
        }
        // Standing at the pin when it starts (a race from an older build): leave the finish first.
        if (!left) return std::nullopt;
        mine = static_cast<float>(now_ms - go_ms) / 1000.0f;
        return mine;
    }
    // "" while undecided; else the line to show (once).
    const char* result() {
        if (!on || announced || mine < 0.0f || theirs < 0.0f) return "";
        announced = true;
        return mine < theirs ? "won" : mine > theirs ? "lost" : "tie";
    }
};

}  // namespace cdmp::quick_chat
