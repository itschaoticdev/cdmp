#pragma once
// One game with the mod on a PC at a time (12-10, LA Luka: two at once joined the same room as the same player).
//
// 0.5.149: a game that is started again while the last one is still closing waits for it. The check used to be made
// once, and the new game then stayed offline for its whole session (12-24, 0.5.148: started again within 11 s, an
// hour offline, while the host waited alone in the room).

#include <cstdint>
#include <optional>
#include <span>

namespace cdmp::single_game {

inline constexpr uint32_t kWaitMs = 30000;  // the old game's process can take this long to go
inline constexpr uint32_t kStepMs = 500;

struct Turn {
    bool ours = false;       // false: still another game after the whole wait
    uint32_t waited_ms = 0;  // 0 = free at once
};

// `take` tries to take the place: true = it is ours now (and stays ours), false = another game has it and nothing of
// ours is left behind. `pause` waits that many ms.
template <class Take, class Pause>
Turn wait_for_turn(Take&& take, Pause&& pause, uint32_t wait_ms = kWaitMs, uint32_t step_ms = kStepMs) {
    Turn t;
    while (!(t.ours = take())) {
        if (t.waited_ms >= wait_ms) break;
        pause(step_ms);
        t.waited_ms += step_ms;
    }
    return t;
}

// Another CrimsonDesert.exe on this PC, once the wait is over and the place is still taken.
struct OtherGame {
    uint32_t pid = 0;
    std::optional<uint32_t> age_s;  // how long it has been running; unknown = we may not ask
    bool window = false;            // it has a visible window
};

inline constexpr uint32_t kWindowByS = 120;  // a game that really runs shows its window long before this

// A game that froze while closing keeps its process, without a window, for hours (12-24, hmg5: offline again six
// hours later). That one is not a second player. Anything that may be a real game still counts.
inline bool really_running(std::span<const OtherGame> others) {
    for (const auto& o : others) {
        if (o.window || !o.age_s || *o.age_s < kWindowByS) return true;
    }
    return false;
}

}  // namespace cdmp::single_game
