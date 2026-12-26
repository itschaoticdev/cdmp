#pragma once
// The two-friends test (docs/PLAN-3-PLAYERS.md, stage 0): a SECOND copy of the other player. Everything the mod
// sends the game about the first copy goes in once more under keys and a character number of its own, a few
// metres to the side. Pure: bytes in, bytes out; the opcodes and offsets of the build come from the caller.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/character_no.h"

namespace cdmp::twin_copy {

using Bytes = std::vector<uint8_t>;

// The first copy's (remote_puppet.cpp) and the second one's.
inline constexpr uint32_t kUser1 = 0x9010F001, kPlayer1 = 0xA010F001, kBody1 = 0xB010F001;
inline constexpr uint32_t kUser2 = 0x9010F011, kPlayer2 = 0xA010F011, kBody2 = 0xB010F011;
// The client keeps one equipment list per character number.
inline constexpr uint64_t kCharacterNo2 = 0x7FFFFFFFFFFFF002;
inline constexpr size_t kHeader = 5;  // u16 opcode | i8 slot | u16 length
inline constexpr float kNear = 30.0f;

constexpr bool is_twin_key(uint32_t k) { return k == kUser2 || k == kPlayer2 || k == kBody2; }

struct Layout {
    uint16_t move, start_action, rotate, wall_up, remove, equip, load;
    uint16_t skip[2];  // the rope on trees: one per game in the mod
};

inline uint32_t rd32(const Bytes& v, size_t at) {
    uint32_t x = 0;
    if (at + 4 <= v.size()) std::memcpy(&x, v.data() + at, 4);
    return x;
}

inline void rename(Bytes& v, size_t from) {
    static constexpr std::pair<uint32_t, uint32_t> kMap[] = {{kUser1, kUser2}, {kPlayer1, kPlayer2}, {kBody1, kBody2}};
    for (size_t i = from; i + 4 <= v.size(); ++i) {
        const uint32_t k = rd32(v, i);
        for (const auto& [a, b] : kMap) {
            if (k != a) continue;
            std::memcpy(v.data() + i, &b, 4);
            i += 3;
            break;
        }
    }
}

inline void shift_x(Bytes& v, size_t at, float dx) {
    if (at + 4 > v.size()) return;
    float x;
    std::memcpy(&x, v.data() + at, 4);
    if (!std::isfinite(x)) return;
    x += dx;
    std::memcpy(v.data() + at, &x, 4);
}

inline bool is_near(const Bytes& v, size_t at, const float ref[3]) {
    if (at + 12 > v.size() || !std::isfinite(ref[0])) return false;
    float p[3], d = 0;
    std::memcpy(p, v.data() + at, sizeof p);
    for (int i = 0; i < 3; ++i) d += (p[i] - ref[i]) * (p[i] - ref[i]);
    return d < kNear * kNear;
}

// The second copy's version of a packet for the first one; nullopt if the packet is not about it (the horse,
// enemy copies, pins...) or must not be repeated (loads go through `load`, the rope). `ref`: where the first
// copy was last told to be (fields that only sometimes hold a position are moved when near it).
inline std::optional<Bytes> packet(const Bytes& p, const Layout& l, float dx, const float ref[3]) {
    if (p.size() < kHeader + 4) return std::nullopt;
    uint16_t op;
    std::memcpy(&op, p.data(), 2);
    if (op == l.load || op == l.skip[0] || op == l.skip[1]) return std::nullopt;
    const uint32_t subject = rd32(p, kHeader + (op == l.remove ? 6 : op == l.equip ? 1 : 0));  // gear: after a fragment byte
    if (subject != kPlayer1 && subject != kBody1) return std::nullopt;
    Bytes out = p;
    rename(out, kHeader);
    const auto always = [&](std::initializer_list<size_t> ats) {
        for (size_t at : ats) shift_x(out, kHeader + at, dx);
    };
    const auto if_near = [&](std::initializer_list<size_t> ats) {
        for (size_t at : ats) {
            if (is_near(p, kHeader + at, ref)) shift_x(out, kHeader + at, dx);
        }
    };
    if (op == l.move) always({0x04, 0xC4});  // relative (no parent: world) and played place (move_parent.h)
    else if (op == l.start_action) if_near({0x8F, 0xD7, 0x14F});
    else if (op == l.rotate) if_near({0x14, 0x5C});
    else if (op == l.wall_up) always({0x09, 0x15, 0x21, 0x2D, 0x39, 0x45, 0x5C});
    return out;
}

// The second copy's load payload from the first one's finished one (`pos`: where that one stands). `numbers`
// counts the character numbers changed: the user packet must have its two, or the gear of both would mix.
inline Bytes load(Bytes v, const float pos[3], float dx, int* numbers = nullptr) {
    rename(v, 0);
    int n = 0;
    for (size_t i = 0; i + 8 <= v.size(); ++i) {
        if (character_no::rd64(v, i) != character_no::kPuppet) continue;
        std::memcpy(v.data() + i, &kCharacterNo2, 8);
        ++n;
        i += 7;
    }
    if (numbers) *numbers = n;
    for (size_t i = 0; i + 12 <= v.size(); ++i) {
        if (std::memcmp(v.data() + i, pos, 12) != 0) continue;
        shift_x(v, i, dx);
        i += 11;
    }
    return v;
}

// ---------------------------------------------------------------- the verdict
// Fed about ten times a second with what the game shows. Only time in the world with both copies standing near
// where they should counts.
struct Sample {
    bool in_world = false;      // our player is placed (no loading screen)
    bool excused = false;       // riding or in a menu: copies are not judged
    bool first = false, second = false;          // the copy exists in the game
    bool first_near = false, second_near = false;  // and stands where it was told to
};

struct Verdict {
    static constexpr uint64_t kNeedMs = 10 * 60 * 1000;
    static constexpr uint64_t kLostMs = 5000;    // the second gone or astray, the first fine, this long: a loss
    static constexpr int kMaxLoads = 4;          // loads in a row that never showed the second copy
    enum class State { Running, Passed, Failed };

    uint64_t good_ms = 0, bad_since = 0, last = 0;
    int travels = 0;         // loading screens after which both came back
    int losses = 0;          // the second copy lost while the first was fine
    int failed_loads = 0;    // in a row
    bool seen_both = false;  // since the last load
    bool loaded = false, first_ever = false;
    bool pending_travel = false;
    int gear = 0;            // 0 not checked, 1 separate, -1 mixed

    void on_load() {
        if (loaded && !seen_both) ++failed_loads;
        loaded = true;
        seen_both = false;
        bad_since = 0;
    }
    void on_loading_screen() {
        // The copies go with the old area: that is not a failed load.
        if (seen_both) pending_travel = true;
        seen_both = true;
        failed_loads = 0;
        bad_since = 0;
    }
    // True when the second copy just counted as lost (reload both).
    bool add(const Sample& s, uint64_t now) {
        const uint64_t dt = last && now > last && now - last < 1000 ? now - last : 0;
        last = now;
        if (!s.in_world || s.excused) {
            bad_since = 0;
            return false;
        }
        if (s.first) first_ever = true;
        const bool ok1 = s.first && s.first_near, ok2 = s.second && s.second_near;
        if (ok1 && ok2) {
            good_ms += dt;
            seen_both = true;
            failed_loads = 0;
            bad_since = 0;
            if (pending_travel) {
                pending_travel = false;
                ++travels;
            }
            return false;
        }
        if (!ok1 || !seen_both) {  // the first one's own troubles are not the second's
            bad_since = 0;
            return false;
        }
        if (!bad_since) bad_since = now;
        if (now - bad_since < kLostMs) return false;
        ++losses;
        bad_since = 0;
        return true;
    }
    State state() const {
        if (gear < 0 || losses >= 3 || failed_loads >= kMaxLoads) return State::Failed;
        if (good_ms < kNeedMs || travels < 1 || gear <= 0) return State::Running;
        return losses ? State::Failed : State::Passed;
    }
    std::string why() const {
        if (gear < 0) return "the two copies' gear got mixed";
        if (failed_loads >= kMaxLoads && !first_ever) return "neither copy ever appeared";
        if (failed_loads >= kMaxLoads) return "the second copy never appeared in " + std::to_string(failed_loads) + " loads";
        if (losses) return "the second copy got lost " + std::to_string(losses) + (losses == 1 ? " time" : " times");
        return {};
    }
};

}  // namespace cdmp::twin_copy
