#pragma once
// Adaptive playout delay for the other player's events (co-op).
//
// The receiver plays the other player's events a delay D after the fastest
// transit seen (clock_mapper.h). D used to be fixed ([coop] delay_ms, 300
// ms). Now it follows the jitter actually measured:
//
//   lateness of an event = (our clock on arrival - its timestamp) - applied clock offset
//   target D             = worst lateness of the current or previous 10 s window x 1.15 + 8 ms,
//                          clamped to [floor, cap]   ([coop] delay_floor_ms, [coop] delay_ms)
//
// D moves towards the target by at most 10 % of the time that passed (the
// replayed timeline runs 0.9x-1.1x, so timestamps never step backwards and
// the client never drops samples), snaps when it is more than 300 ms off or
// after a teleport (> 15 m between two positions: the copy jumps anyway),
// and holds still while the stream has a gap (> 250 ms without an event):
// such a gap is the sender pausing or the network stalling, and the first
// event after it says nothing about jitter, so it is not counted either.
//
// floor == cap gives the old fixed delay. Pure logic, unit-tested.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <optional>

namespace cdmp {

class PlayoutDelay {
public:
    static constexpr uint32_t kWindowMs = 10000;
    static constexpr int64_t kMarginMs = 8;
    static constexpr int64_t kFactorPercent = 115;  // worst lateness x 1.15
    static constexpr int64_t kNudgePercent = 10;    // of the elapsed time, at most
    static constexpr int64_t kSnapMs = 300;
    static constexpr uint32_t kHoldGapMs = 250;
    static constexpr uint32_t kMaxStepMs = 1000;  // elapsed time counted per update, at most
    static constexpr float kTeleportM = 15.0f;

    PlayoutDelay(uint32_t floor_ms = 120, uint32_t cap_ms = 300) { configure(floor_ms, cap_ms); }

    // A floor above the cap is the cap (a fixed delay).
    void configure(uint32_t floor_ms, uint32_t cap_ms) {
        cap_ = cap_ms;
        floor_ = std::min(floor_ms, cap_ms);
        current_ = std::clamp<int64_t>(current_ == 0 ? cap_ : current_, floor_, cap_);
    }

    // One event's lateness (ms; negative counts as 0) as it arrives.
    void add_lateness(int64_t late_ms, uint32_t now_ms) {
        const bool after_gap = has_sample_ && now_ms - last_sample_ms_ > kHoldGapMs;
        has_sample_ = true;
        last_sample_ms_ = now_ms;
        roll(now_ms);
        if (after_gap) {
            ++gaps_;
            return;  // the stall itself, not jitter
        }
        late_ms = std::max<int64_t>(late_ms, 0);
        cur_max_ = cur_max_ ? std::max(*cur_max_, late_ms) : late_ms;
    }

    // The other player's position; true (and the next update snaps) on a teleport.
    bool observe_position(float x, float y, float z) {
        bool teleport = false;
        if (has_pos_) {
            const float dx = x - pos_[0], dy = y - pos_[1], dz = z - pos_[2];
            teleport = dx * dx + dy * dy + dz * dz > kTeleportM * kTeleportM;
        }
        pos_[0] = x;
        pos_[1] = y;
        pos_[2] = z;
        has_pos_ = true;
        if (teleport) note_teleport();
        return teleport;
    }
    void note_teleport() {
        snap_ = true;
        ++teleports_;
    }

    // Moves the delay towards the target; returns the delay to use now.
    uint32_t update(uint32_t now_ms) {
        roll(now_ms);
        const int64_t target = this->target();
        const uint32_t elapsed = has_update_ ? std::min(now_ms - last_update_ms_, kMaxStepMs) : 0;
        has_update_ = true;
        last_update_ms_ = now_ms;
        if (snap_ || std::abs(target - current_) > kSnapMs) {
            if (target != current_) ++snaps_;
            current_ = target;
            snap_ = false;
            return static_cast<uint32_t>(current_);
        }
        if (holding(now_ms)) return static_cast<uint32_t>(current_);
        const int64_t step = std::max<int64_t>(1, static_cast<int64_t>(elapsed) * kNudgePercent / 100);
        if (elapsed > 0) current_ += std::clamp(target - current_, -step, step);
        return static_cast<uint32_t>(current_);
    }

    // Worst lateness of the current and previous window, if any was seen.
    std::optional<int64_t> worst() const {
        if (cur_max_ && prev_max_) return std::max(*cur_max_, *prev_max_);
        return cur_max_ ? cur_max_ : prev_max_;
    }
    // Where the delay is heading: the cap until a lateness was measured.
    int64_t target() const {
        const auto w = worst();
        if (!w) return cap_;
        return std::clamp<int64_t>(*w * kFactorPercent / 100 + kMarginMs, floor_, cap_);
    }
    uint32_t current() const { return static_cast<uint32_t>(current_); }
    // No event for more than kHoldGapMs: the delay stays where it is.
    bool holding(uint32_t now_ms) const { return has_sample_ && now_ms - last_sample_ms_ > kHoldGapMs; }
    uint32_t floor_ms() const { return static_cast<uint32_t>(floor_); }
    uint32_t cap_ms() const { return static_cast<uint32_t>(cap_); }
    uint64_t snaps() const { return snaps_; }
    uint64_t teleports() const { return teleports_; }
    uint64_t gaps() const { return gaps_; }

    // A new partner (or the link came back): nothing measured applies; the
    // delay goes back to the cap, the safe side, and comes down from there.
    void reset() {
        cur_max_.reset();
        prev_max_.reset();
        has_window_ = false;
        has_sample_ = false;
        has_update_ = false;
        has_pos_ = false;
        snap_ = false;
        current_ = cap_;
    }

private:
    void roll(uint32_t now_ms) {
        if (!has_window_) {
            has_window_ = true;
            window_start_ms_ = now_ms;
            return;
        }
        const uint32_t since = now_ms - window_start_ms_;
        if (since < kWindowMs) return;
        // A whole window without events in between: nothing of it is kept.
        prev_max_ = since < 2 * kWindowMs ? cur_max_ : std::nullopt;
        cur_max_.reset();
        window_start_ms_ += (since / kWindowMs) * kWindowMs;
    }

    int64_t floor_ = 120, cap_ = 300;
    int64_t current_ = 0;
    std::optional<int64_t> cur_max_, prev_max_;
    bool has_window_ = false;
    uint32_t window_start_ms_ = 0;
    bool has_sample_ = false;
    uint32_t last_sample_ms_ = 0;
    bool has_update_ = false;
    uint32_t last_update_ms_ = 0;
    bool has_pos_ = false;
    float pos_[3] = {0, 0, 0};
    bool snap_ = false;
    uint64_t snaps_ = 0, teleports_ = 0, gaps_ = 0;
};

}  // namespace cdmp
