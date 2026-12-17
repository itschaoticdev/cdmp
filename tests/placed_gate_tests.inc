void test_placed_gate() {
    using cdmp::PlacedGate;
    using R = PlacedGate::Read;
    {
        // A reader that never works holds nothing.
        PlacedGate g;
        g.note(R::Unplaced, 1000);
        g.note(R::Unknown, 2000);
        CHECK(!g.hold(1000) && !g.hold(500000));
    }
    {
        // Placed from the start: nothing held, unknown reads change nothing.
        PlacedGate g;
        g.note(R::Placed, 1000);
        g.note(R::Unknown, 1100);
        CHECK(!g.hold(1200));
    }
    {
        // YeaZy 12-17: placed, respawn (no actor 27 s), placed 2 s, parked, placed for good.
        PlacedGate g;
        CHECK(!g.note(R::Placed, 0));
        CHECK(g.note(R::Unplaced, 100000));
        CHECK(g.hold(100001) && g.hold(127000));
        CHECK(!g.note(R::Unplaced, 110000));  // still unplaced: no new state
        CHECK(g.note(R::Placed, 127000));
        CHECK(g.hold(128000));  // settling: the game may not be done
        CHECK(g.note(R::Unplaced, 129200));
        CHECK(g.hold(131000) && g.hold(136000));  // the horse load (136.2 s) waits
        CHECK(g.note(R::Placed, 140000));
        CHECK(g.hold(142999));
        CHECK(!g.hold(143000) && !g.hold(200000));
    }
    {
        // A reader stuck on "unplaced" releases after kMaxHoldMs.
        PlacedGate g;
        g.note(R::Placed, 0);
        g.note(R::Unplaced, 1000);
        CHECK(g.hold(1000 + PlacedGate::kMaxHoldMs - 1));
        CHECK(!g.hold(1000 + PlacedGate::kMaxHoldMs));
    }
}
