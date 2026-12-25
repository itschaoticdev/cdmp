#pragma once
// 0.5.158: when a copy of a friend may be taken out, and when it may be loaded again.
//
// EqUiNoX watching Error2210 (report 0136, 12-25 14:45): their friend got on and off things four times in 10 s, each
// "off" a remove + load. The game was slow and took a load, its remove and the next load at the same moment
// (14:45:18.802); the next remove followed 0.72 s after that load, and the game died 22 ms later (exe+0x4D2F9DA).
// The waits counted from when WE queued a packet, not from when the game got it. Here both count from the game:
//   - a copy is not taken out until kSettleMs after its load went in;
//   - it is not loaded again until kFadeMs after its remove went in (never both at one moment);
//   - a load the game never got is taken out of our queue instead (remote_puppet.cpp), with no remove for it.
// A packet that never goes in (dropped from a full queue) must not block for good: kGiveUpMs.
// Pure logic; the caller holds the lock of the injection queue.

#include <cstdint>

namespace cdmp {

class CopyGate {
public:
    static constexpr uint64_t kSettleMs = 3000;
    static constexpr uint64_t kFadeMs = 1500;
    static constexpr uint64_t kGiveUpMs = 30000;

    void load_queued(uint64_t now) {
        load_queued_ms_ = now;
        load_waiting_ = true;
        load_in_ms_ = 0;
    }
    // Any part of it (user, body, the horse under them): the last one counts.
    void load_in(uint64_t now) {
        load_waiting_ = false;
        load_in_ms_ = now;
    }
    void remove_queued(uint64_t now, int packets) {
        remove_queued_ms_ = now;
        removes_left_ = packets;
        load_waiting_ = false;
    }
    void remove_in(uint64_t now) {
        if (removes_left_ > 0) --removes_left_;
        remove_in_ms_ = now;
    }
    // The game no longer has the copy, or its load never went in: nothing to wait for.
    void clear() { *this = CopyGate{}; }

    // Is the copy in the game, and long enough? (A reload waits for this.)
    bool settled(uint64_t now) const {
        if (load_waiting_) return now >= load_queued_ms_ + kGiveUpMs;
        return !load_in_ms_ || now >= load_in_ms_ + kSettleMs;
    }
    // A remove that cannot wait for settled() (they left, went silent) goes in at this time.
    uint64_t remove_due(uint64_t now) const {
        const uint64_t at = load_in_ms_ ? load_in_ms_ + kSettleMs : 0;
        return at > now ? at : now;
    }
    bool may_load(uint64_t now) const {
        if (removes_left_ > 0) return now >= remove_queued_ms_ + kGiveUpMs;
        return !remove_in_ms_ || now >= remove_in_ms_ + kFadeMs;
    }

private:
    uint64_t load_queued_ms_ = 0, load_in_ms_ = 0, remove_queued_ms_ = 0, remove_in_ms_ = 0;
    int removes_left_ = 0;
    bool load_waiting_ = false;
};

}  // namespace cdmp
