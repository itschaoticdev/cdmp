// jump_confirm.h: one far-off Move is not trusted on its own (0.5.66).
// Included from tests.cpp inside its anonymous namespace.

void test_jump_confirm() {
    namespace jc = cdmp::jump_confirm;
    const float home[3] = {-9844.0f, 616.0f, -2828.0f};
    const float stray[3] = {-20071.2f, 1230.5f, -3377.7f};  // Markain 12-06 14:43:20
    {   // Their state agrees with the far Move (fast travel seen by both): taken at once.
        jc::Tracker t;
        CHECK(t.push(true, stray, stray, 1000) == jc::Verdict::Take);
        CHECK(!t.held);
    }
    {   // State still at home: held; the next Move is back near home -> the held one was a stray.
        jc::Tracker t;
        CHECK(t.push(true, stray, home, 1000) == jc::Verdict::Hold);
        CHECK(t.held);
        CHECK(t.push(false, home, home, 1100) == jc::Verdict::Stray);
        CHECK(!t.held);
        CHECK(t.push(false, home, home, 1200) == jc::Verdict::Normal);
    }
    {   // No state (stale): a second Move in the same place confirms it.
        jc::Tracker t;
        const float near[3] = {stray[0] + 5.0f, stray[1], stray[2] - 3.0f};
        CHECK(t.push(true, stray, nullptr, 1000) == jc::Verdict::Hold);
        CHECK(t.push(true, near, nullptr, 1100) == jc::Verdict::Take);
        CHECK(!t.held);
    }
    {   // A second far Move elsewhere does not confirm the first; it is held instead.
        jc::Tracker t;
        const float other[3] = {stray[0] + 500.0f, stray[1], stray[2]};
        CHECK(t.push(true, stray, home, 1000) == jc::Verdict::Hold);
        CHECK(t.push(true, other, home, 1100) == jc::Verdict::Hold);
        CHECK(t.held_pos[0] == other[0]);
    }
    {   // A held Move too old confirms nothing.
        jc::Tracker t;
        CHECK(t.push(true, stray, nullptr, 1000) == jc::Verdict::Hold);
        CHECK(t.push(true, stray, nullptr, 1000 + jc::kHeldMs + 1) == jc::Verdict::Hold);
    }
    CHECK(std::fabs(jc::flat_dist(home, stray) - 10241.8f) < 1.0f);
}
