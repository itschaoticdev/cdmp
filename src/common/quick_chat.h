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

enum class Kind : uint8_t { Message = 0, Ping = 1 };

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
    if (b[0] > static_cast<uint8_t>(Kind::Ping)) return std::nullopt;
    m.kind = static_cast<Kind>(b[0]);
    m.id = b[1];
    float p[3];
    std::memcpy(p, b.data() + 2, sizeof p);
    m.pos = {p[0], p[1], p[2]};
    if (m.kind == Kind::Message && m.id >= kMessageCount) return std::nullopt;
    if (m.kind == Kind::Ping) {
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

}  // namespace cdmp::quick_chat
