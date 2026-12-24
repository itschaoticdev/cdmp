#pragma once
// Rooms of three: when the second friend's copy follows their Moves and when it is loaded again instead
// (remote_puppet.cpp puppet2_*, second_friend.cpp). What the first copy learnt the hard way, kept small: a Move or
// action tied to a horse, a relative position read as a world one, or a jump faster than anything moves freezes a
// copy, so none of those go in, and a copy that is not where they are is loaded again there. Pure logic.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>

#include "common/move_parent.h"

namespace cdmp::friend2 {

constexpr float kMaxJump = 15.0f;     // metres, flat
constexpr float kMaxSpeed = 40.0f;    // m/s
constexpr int kFreeMoves = 5;         // this many Moves in a row without a horse: they are off it

class MoveFilter {
public:
    // Does this Move go to the copy? attached: it is relative to something (a horse, whatever carries them).
    bool take(bool attached, const float p[3], uint64_t ts) {
        if (attached) {
            riding_ = true;
            free_ = 0;
            have_ = false;
            return false;
        }
        if (move_parent::near_origin(p)) return false;
        if (riding_) {
            if (++free_ < kFreeMoves) return false;
            riding_ = false;
        }
        if (have_) {
            const float dx = p[0] - last_[0], dz = p[2] - last_[2];
            const float dist = std::sqrt(dx * dx + dz * dz);
            const uint64_t dt = ts > ts_ ? ts - ts_ : 0;
            // Not remembered: were it real, the ones after it are jumps too, until the copy is loaded there.
            if (dist > kMaxJump && (dt == 0 || dist * 1000.0f / static_cast<float>(dt) > kMaxSpeed)) return false;
        }
        have_ = true;
        std::memcpy(last_, p, sizeof last_);
        ts_ = ts;
        return true;
    }
    bool riding() const { return riding_; }
    // An action's place: too far from where their Moves put the copy (a jump whose Moves are held back)?
    bool too_far(const float p[3]) const {
        const float dx = p[0] - last_[0], dz = p[2] - last_[2];
        return have_ && !move_parent::near_origin(p) && std::sqrt(dx * dx + dz * dz) > kMaxJump;
    }
    void set_riding() { riding_ = true; }

private:
    bool riding_ = false, have_ = false;
    int free_ = 0;
    float last_[3]{};
    uint64_t ts_ = 0;
};

// Is the copy to be loaded again? Asked every loop while it exists and nothing excuses it (a menu, a loading screen).
// A rider's copy stands still on purpose and mostly ends at the map origin when loaded on the way, so there the first
// copy's rules hold (move_parent.h): only behind = left alone once that has failed; at the origin = ever less often.
class AstrayWatch {
public:
    static constexpr float kRidingM = 12.0f;
    static constexpr float kFootM = 14.0f;       // on foot it should be with them
    static constexpr uint32_t kFootMs = 2500;    // for this long
    static constexpr uint32_t kEveryMs = 4000;   // at most one load in this time...
    static constexpr uint32_t kMaxEveryMs = 30000;  // ...longer when loading it again does not help
    static constexpr uint32_t kJudgeMs = 3000;   // where a rider's copy is this long after a load tells if it worked

    void loaded(uint32_t now_ms) {
        loaded_ms_ = now_ms;
        away_ = false;
    }
    bool update(float distance_m, bool at_origin, bool riding, uint32_t now_ms) {
        if (riding != riding_) {
            riding_ = riding;
            every_ = kEveryMs;
            streak_ = 0;
            away_ = judge_ = false;
        }
        const uint32_t since = now_ms - loaded_ms_;
        if (riding) {
            if (judge_ && since >= kJudgeMs) {
                judge_ = false;
                if (at_origin) {
                    ++failed_, ++streak_;
                } else {
                    ++worked_, streak_ = 0;
                }
            }
            if (!at_origin && distance_m <= kRidingM) return false;
            if (since < move_parent::follow_reload_gap_ms(streak_, kEveryMs)) return false;
            if (!at_origin && !move_parent::follow_behind_reload_ok(worked_, failed_)) return false;
            return judge_ = true;
        }
        if (!at_origin && distance_m <= kFootM) {
            away_ = false;
            if (since > kEveryMs) every_ = kEveryMs;  // it follows them
            return false;
        }
        if (!away_) away_ = true, away_ms_ = now_ms;
        if (since < every_ || now_ms - away_ms_ < kFootMs) return false;
        every_ = every_ * 2 < kMaxEveryMs ? every_ * 2 : kMaxEveryMs;
        return true;
    }

private:
    uint32_t loaded_ms_ = 0, away_ms_ = 0, every_ = kEveryMs;
    uint32_t worked_ = 0, failed_ = 0, streak_ = 0;
    bool away_ = false, riding_ = false, judge_ = false;
};

// Who gets the full link (enemies, quests, voice...; coop.h) and who the light one (second_friend.h) in a room of
// three. A guest: the host gets the full one. A host: the guest who was there first; when that one leaves, the
// other takes the place, with a fresh session (`promoted`: end the old one, it says Hello again).
class Pairing {
public:
    static constexpr uint8_t kNone = 0xFF;
    explicit Pairing(bool host) : host_(host), full_(host ? kNone : 0) {}

    struct Result {
        bool full_opened = false, full_closed = false, light_opened = false, light_closed = false, promoted = false;
    };
    Result on_change(uint8_t slot, bool joined) {
        Result r;
        if (joined) {
            if (slot == full_ || slot == light_) return r;
            if (host_ ? full_ == kNone : slot == 0) {
                full_ = slot;
                r.full_opened = true;
            } else if (light_ == kNone) {
                light_ = slot;
                r.light_opened = true;
            }
            return r;
        }
        if (slot == light_) {
            light_ = kNone;
            r.light_closed = true;
        } else if (host_ && slot == full_) {
            r.full_closed = true;
            full_ = light_;
            if (light_ != kNone) r.light_closed = r.full_opened = r.promoted = true;
            light_ = kNone;
        }
        return r;
    }
    uint8_t full() const { return full_; }
    uint8_t light() const { return light_; }

private:
    bool host_;
    uint8_t full_, light_ = kNone;
};

}  // namespace cdmp::friend2
