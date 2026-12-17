#pragma once
// 0.5.121: hold what we put into the game while our own character is not placed.
//
// YeaZy 12-17 18:26 (0.5.119, host): revived after a second death, the game respawned him with no
// controlled actor for 27 s, then "in world" for 2 s, then parked at (0, 1000, 0); no loading-screen
// packet came, so sniffer_world_loading() stayed false. The other player's character load went in
// while he was parked, his horse load 5 s later, and the game died 17 ms after it (exe+0xB2E6EB4
// reading 0x0, no CDMP frame). The player reader saw it all: "no controlled actor" / "actor parked".
//
// note(): from the player reader's every read. placed = in world; unplaced = one of those two states;
// unknown = any other failed read (changes nothing). hold(): true while unplaced (at most kMaxHoldMs,
// a reader that never comes back must not stop co-op for good) and for kSettleMs after it is placed
// again (in world 2 s, then parked: the game had not finished placing him). Never holds before the
// first placed read: a reader that never works must not hold anything.

#include <cstdint>

namespace cdmp {

class PlacedGate {
public:
    static constexpr uint64_t kSettleMs = 3000;
    static constexpr uint64_t kMaxHoldMs = 120000;

    enum class Read { Placed, Unplaced, Unknown };

    // Returns true when this read changed the state (for a log line).
    bool note(Read r, uint64_t now) {
        if (r == Read::Unknown) return false;
        if (r == Read::Placed) {
            const bool changed = !seen_placed_ || unplaced_;
            if (unplaced_) placed_at_ = now;
            seen_placed_ = true;
            unplaced_ = false;
            return changed && unplaced_since_ != 0;
        }
        if (!seen_placed_ || unplaced_) return false;
        unplaced_ = true;
        unplaced_since_ = now;
        return true;
    }

    bool hold(uint64_t now) const {
        if (!seen_placed_ || unplaced_since_ == 0) return false;
        if (unplaced_) return now - unplaced_since_ < kMaxHoldMs;
        return now >= placed_at_ && now - placed_at_ < kSettleMs;
    }

    bool unplaced() const { return unplaced_; }

private:
    bool seen_placed_ = false;
    bool unplaced_ = false;
    uint64_t unplaced_since_ = 0;
    uint64_t placed_at_ = 0;
};

}  // namespace cdmp
