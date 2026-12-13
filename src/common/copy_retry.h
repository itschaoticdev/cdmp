#pragma once
// 0.5.89: how long to wait before loading the other player's character again
// after it failed to appear.
//
// Live logs 12-09..12-12 (Alice 0.5.55, Player/METALList 0.5.79-0.5.80): one side's
// game could not unpack the other player's character at all ("Actor
// unpackInformation failed" for 0x9010F001A010F001, then "Actor creation failed"
// for 0xB010F001), while the other direction loaded fine. The copy never appeared
// and CDMP loaded it again every 11 s (8 s grace + 3 s missing) for the whole
// session: 147-160 loads per session, each an injected 26 KB load the game threw away.
//
// A load counts as failed when the copy is not there at the first check after the
// grace time. From the third failure in a row the next load waits 15 s, then 30,
// 60, and at most 120 s; a copy that shows up, or a new character load from the
// other player, starts the count again.

#include <cstdint>

namespace cdmp::copy_retry {

inline constexpr int kFreeTries = 2;          // failures loaded again at once
inline constexpr uint32_t kFirstWaitMs = 15000;
inline constexpr uint32_t kMaxWaitMs = 120000;
inline constexpr int kNoticeAt = 3;           // failures in a row before the player is told

// Wait before the next load after `failures` loads in a row that never appeared.
inline uint32_t wait_ms(int failures) {
    if (failures <= kFreeTries) return 0;
    const int doublings = failures - kFreeTries - 1;
    if (doublings >= 4) return kMaxWaitMs;
    const uint32_t w = kFirstWaitMs << doublings;
    return w < kMaxWaitMs ? w : kMaxWaitMs;
}

}  // namespace cdmp::copy_retry
