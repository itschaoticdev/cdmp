#pragma once
// One far-off Move is not trusted on its own (0.5.66).
//
// A Move of the other player that lands more than kGapMaxJump from their last one,
// faster than anything moves, used to reload their copy at that Move's place at once.
// Most such Moves are real (fast travel, the first walking Move after a ride), but some
// are strays: Markain 12-06 14:43:20, riding a horse no Move had named yet, sent one
// Move 10.2 km off while their state position stayed put; the copy was reloaded there
// ("Actor creation failed") and again 10 s later. Idea from CrimsonDesertTogether
// (samuelcardillo, GPL-3.0, vehicle_follow_logic.h Track::push): a far sample waits
// for the next one to land in the same place.
//
// Here a jump is taken at once when their state position (fresh) agrees with it, or
// when the Move held before it landed there too. Otherwise it is held. The next Move
// that is no jump from their last place drops the held one (a stray).
#include <cmath>
#include <cstdint>

namespace cdmp::jump_confirm {

constexpr float kAgreeDist = 60.0f;   // metres, flat: state / second Move "in the same place"
constexpr uint64_t kHeldMs = 4000;    // a held Move older than this confirms nothing

enum class Verdict {
    Take,      // reload the copy at this Move's place
    Hold,      // keep it back; wait for a second Move or their state
    Stray,     // not a jump: a held Move before it was a stray, now dropped
    Normal,    // not a jump, nothing held
};

inline float flat_dist(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dz * dz);
}

struct Tracker {
    bool held = false;
    float held_pos[3]{};
    uint64_t held_ms = 0;
    const char* why = "";  // for the log, after Take

    // is_jump: the caller's test (far + impossibly fast) against their last applied Move.
    // state: their fresh state position, or nullptr when there is none.
    Verdict push(bool is_jump, const float pos[3], const float* state, uint64_t now) {
        if (!is_jump) {
            const bool had = held;
            held = false;
            return had ? Verdict::Stray : Verdict::Normal;
        }
        if (state && flat_dist(pos, state) <= kAgreeDist) {
            held = false;
            why = "their state position agrees";
            return Verdict::Take;
        }
        if (held && now - held_ms <= kHeldMs && flat_dist(pos, held_pos) <= kAgreeDist) {
            held = false;
            why = "a second Move landed there too";
            return Verdict::Take;
        }
        held = true;
        held_pos[0] = pos[0]; held_pos[1] = pos[1]; held_pos[2] = pos[2];
        held_ms = now;
        return Verdict::Hold;
    }

    void reset() { held = false; }
};

}  // namespace cdmp::jump_confirm
