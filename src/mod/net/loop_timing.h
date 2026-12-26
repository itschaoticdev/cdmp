#pragma once
// Where the network thread's time goes, every 10 s. The enemy/zone work is only 9-29 % of a pass in every
// session since 0.5.156 while passes take 20-200 ms (12-25: SnyX 51-87 passes in 10 s), so each part of a
// pass is timed, and the thread's own CPU time next to it: much less CPU than wall outside the wait for
// packets = the thread waits for a core or a lock, not our code. Network thread only.
#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <string>

namespace cdmp::net::loop_timing {

enum Part : uint8_t { Wait, Receive, Session, CoopFirst, Enemies, CoopRest, State, Report, kParts };
inline constexpr std::array<const char*, kParts> kNames{"wait for packets", "receive", "session", "co-op first part",
                                                        "enemies/zone", "co-op rest", "state and overlay", "report"};

class Meter {
public:
    using us = int64_t;
    // The time since the last mark was spent on `part`.
    void mark(Part part, us now) {
        if (last_) {
            const us d = now - last_;
            total_[part] += d;
            if (d > max_[part]) max_[part] = d;
        }
        last_ = now;
    }
    void pass() { ++passes_; }
    // cpu: the thread's CPU time so far. One line per interval, then it starts again.
    std::string take(us now, us cpu, us interval = 10'000'000) {
        if (!from_) {
            restart(now, cpu);
            return {};
        }
        if (now - from_ < interval) return {};
        const double wall = static_cast<double>(now - from_);
        std::string s = std::format("{} passes in {:.1f} s | CPU {:.0f} % of the time outside the wait",
                                    passes_, wall / 1e6,
                                    wall > total_[Wait] ? 100.0 * (cpu - cpu_from_) / (wall - total_[Wait]) : 0.0);
        for (int i = 0; i < kParts; ++i) {
            s += std::format(" | {} {:.0f} % (max {:.0f} ms)", kNames[i], 100.0 * total_[i] / wall, max_[i] / 1000.0);
        }
        restart(now, cpu);
        return s;
    }

private:
    void restart(us now, us cpu) {
        from_ = now;
        cpu_from_ = cpu;
        passes_ = 0;
        total_ = {};
        max_ = {};
    }
    std::array<us, kParts> total_{}, max_{};
    us last_ = 0, from_ = 0, cpu_from_ = 0;
    uint32_t passes_ = 0;
};

inline Meter g_meter;

inline int64_t now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
inline void mark(Part part) { g_meter.mark(part, now_us()); }

}  // namespace cdmp::net::loop_timing
