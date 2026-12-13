#pragma once

#include <chrono>
#include <cstdint>

namespace cdmp {

// Millisecond clock for networking. Uses steady_clock (QueryPerformanceCounter)
// rather than GetTickCount64, whose ~15.6 ms resolution made loopback RTT
// read as 0. Wraps every ~49 days; callers compare with unsigned subtraction.
inline uint32_t now_ms() {
    using namespace std::chrono;
    return static_cast<uint32_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// 0.5.92: a "not before" time that was never set (0) is no wait. now_ms() counts from
// Windows start (Fast Startup keeps it counting across shutdowns): from day 24.8 to 49.7
// `int32(now - 0)` is negative, and a gate still at 0 held the other player's first
// copy back until something set it - which only a loaded copy did.
inline bool deadline_reached(uint32_t now, uint32_t deadline) {
    return deadline == 0 || static_cast<int32_t>(now - deadline) >= 0;
}

}  // namespace cdmp
