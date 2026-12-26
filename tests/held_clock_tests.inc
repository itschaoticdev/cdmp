// held_clock.h: a copy queued during a loading screen keeps its full time to appear (0.5.161).
// Included from tests.cpp inside its anonymous namespace.

void test_held_clock() {
    namespace hc = cdmp::held_clock;
    CHECK(hc::hold(1000, 50, 2000) == 1050);
    CHECK(hc::hold(1990, 50, 2000) == 2000);  // queued inside this tick: not ahead of now
    CHECK(hc::hold(2000, 50, 2000) == 2000);
    CHECK(hc::hold(2010, 50, 2000) == 2000);
    CHECK(hc::age(1990, 2000) == 10);
    CHECK(hc::age(2010, 2000) == 0);  // was a huge number: "10 s are over"

    // Bammy's six copies: queued at these times after the loading began, held until 8178 ms, ticks of 15 ms.
    constexpr uint64_t kNeverUpdatedMs = 10000;
    for (const uint64_t queued : {3299u, 3336u, 3389u, 3869u, 4377u, 4765u}) {
        uint64_t start = queued, broken = queued, last = 0, now = 0;
        for (now = 15; now < 8178; now += 15) {
            if (now >= queued) {
                start = hc::hold(start, now - last, now);
                broken += now - last;
            }
            CHECK(start <= now || now < queued);
            last = now;
        }
        CHECK(hc::age(start, last) < 15);         // the clock stood still
        CHECK(last - broken >= kNeverUpdatedMs || queued % 15 == 0);  // the old way: removed at once
        CHECK(hc::age(start, last + 9000) < kNeverUpdatedMs);
        CHECK(hc::age(start, last + 10015) >= kNeverUpdatedMs);  // a copy that really never comes still goes
    }
}
