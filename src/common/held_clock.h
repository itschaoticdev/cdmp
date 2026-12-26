#pragma once

// Clocks of something queued for the game while the game takes nothing in (a
// loading screen or a pause menu): they stand still until it is over.
//
// Bammy + capri 12-26 01:05:26 (0.5.160): six enemy copies queued during the
// guest's loading screen were removed as "never updated 10 s after loading"
// 3.4 to 4.9 s after they were queued, in the very tick the loading ended and
// before the game was given any of them; hiding then went off for 3 minutes.
// The hold added the whole time since the last tick, also to a copy queued
// inside that tick, so its start lay a few ms AHEAD of now, and now - start
// wrapped to a huge age. 45 of the 358 "not made" removals since 0.5.9 came
// earlier than 10 s, which is only possible that way.

#include <algorithm>
#include <cstdint>

namespace cdmp::held_clock {

// `started` moved on by a held tick of `step` ms, never past `now`.
inline uint64_t hold(uint64_t started, uint64_t step, uint64_t now) {
    if (started >= now) return now;
    return started + std::min(step, now - started);
}

// Time since `started`; 0 if it lies ahead.
inline uint64_t age(uint64_t started, uint64_t now) { return now > started ? now - started : 0; }

}  // namespace cdmp::held_clock
