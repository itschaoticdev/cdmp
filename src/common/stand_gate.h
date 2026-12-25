#pragma once
// 0.5.156: which of the other player's actions their copy leaves out for riding, when there is no horse copy.
//
// 0x26107D3C was taken for a riding action (0.5.34: in 71 of 97 frozen reports, and "our own horse plays it"). It is
// wait_default, plain standing still (bosses-4090.md), so with no horse copy - the default - every action from, to or
// over standing still was left out on foot too: the copy kept its last pose instead. What a rider does is known by
// what it hangs on; standing still only stays out near that. Should a copy still freeze right after one went in, the
// old rule is back for the session.

#include <atomic>
#include <cstdint>

namespace cdmp::stand_gate {

inline constexpr uint32_t kWaitDefault = 0x26107D3C;
inline constexpr uint32_t kRideVehicle = 0x25DC7FB9;

// Actions are named three times: the upper layer's before and now, and the lower layer's.
inline bool names(uint32_t id, uint32_t prev, uint32_t next, uint32_t lower) {
    return prev == id || next == id || lower == id;
}

class Gate {
public:
    // A mount's first standing action can come before any Move names the mount.
    static constexpr uint64_t kMountQuietMs = 3000;
    static constexpr uint64_t kFreezeBlameMs = 10000;

    // They are on something, or about to be.
    void note_mount(uint64_t now) { mount_ms_ = now ? now : 1; }
    // May a standing action go in now? (counts as let in)
    bool let(uint64_t now) {
        const uint64_t m = mount_ms_.load();
        if (blocked_ || (m && now - m < kMountQuietMs)) return false;
        let_ms_ = now ? now : 1;
        ++let_in_;
        return true;
    }
    // The copy froze. True once: standing actions were the likely reason and stay out from now on.
    bool note_frozen(uint64_t now) {
        const uint64_t l = let_ms_.load();
        if (blocked_ || !l || now - l > kFreezeBlameMs) return false;
        blocked_ = true;
        return true;
    }
    bool blocked() const { return blocked_; }
    uint64_t let_in() const { return let_in_; }

private:
    std::atomic<uint64_t> mount_ms_{0}, let_ms_{0}, let_in_{0};
    std::atomic<bool> blocked_{false};
};

}  // namespace cdmp::stand_gate
