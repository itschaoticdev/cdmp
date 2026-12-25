// 0.5.158: a copy is not taken out while it loads (common/copy_gate.h). Included by tests.cpp.
void test_copy_gate() {
    using G = CopyGate;
    {
        G g;
        CHECK(g.settled(5) && g.may_load(5) && g.remove_due(5) == 5);  // nothing yet: nothing to wait for
        g.load_queued(1000);
        CHECK(!g.settled(1000 + G::kSettleMs));  // queued is not loaded
        CHECK(g.settled(1000 + G::kGiveUpMs));   // it never went in: not stuck for good
        g.load_in(5000);
        g.load_in(5010);
        CHECK(!g.settled(5010 + G::kSettleMs - 1) && g.settled(5010 + G::kSettleMs));
        CHECK(g.remove_due(6000) == 5010 + G::kSettleMs && g.remove_due(20000) == 20000);
        g.remove_queued(20000, 2);
        CHECK(!g.may_load(20000 + G::kFadeMs));  // queued is not gone
        g.remove_in(23000);
        CHECK(!g.may_load(23000 + G::kFadeMs));  // one of two
        g.remove_in(23000);
        CHECK(!g.may_load(23000 + G::kFadeMs - 1) && g.may_load(23000 + G::kFadeMs));
        g.remove_queued(30000, 2);
        CHECK(!g.may_load(30000 + G::kGiveUpMs - 1) && g.may_load(30000 + G::kGiveUpMs));
        g.clear();
        CHECK(g.settled(30001) && g.may_load(30001));
    }
    // Report 0136 played again, then 400 random sessions: a friend on and off things all the time, partners who
    // leave, and a game that takes packets only now and then. `gate` false = the rules up to 0.5.157.
    struct Seen { int bad_remove = 0, bad_load = 0, loads = 0, removes = 0; };
    const auto play = [](bool gate, uint32_t seed, const std::vector<uint64_t>& off, const std::vector<uint64_t>& drains,
                         uint64_t end, bool leaves) {
        struct P { uint64_t due; bool load; };
        G g;
        std::vector<P> q;
        Seen s;
        uint64_t in = 0, out_ms = 0, not_before = 0;
        bool spawned = false, want = true, asked = false;
        uint32_t r = seed;
        for (uint64_t t = 1000; t < end; t += 20) {
            if (std::find(off.begin(), off.end(), t) != off.end()) asked = true;
            const auto remove = [&] {
                spawned = false;
                want = true;
                not_before = t + 1500;
                if (gate) {
                    const size_t n = std::erase_if(q, [](const P& p) { return p.load; });
                    if (n == 2) { g.clear(); return; }
                    const uint64_t due = g.remove_due(t);
                    for (int i = 0; i < 2; ++i) q.push_back({due, false});
                    g.remove_queued(due, 2);
                } else {
                    for (int i = 0; i < 2; ++i) q.push_back({t, false});
                }
            };
            r = r * 1664525u + 1013904223u;
            if (asked && spawned && (!gate || g.settled(t))) asked = false, remove();
            else if (leaves && spawned && (r >> 16) % 400 == 0) remove();  // cannot wait
            if (want && !spawned && t >= not_before && (!gate || g.may_load(t))) {
                want = false;
                spawned = true;
                for (int i = 0; i < 2; ++i) q.push_back({t, true});
                if (gate) g.load_queued(t);
            }
            if (std::find(drains.begin(), drains.end(), t) == drains.end()) continue;
            for (auto it = q.begin(); it != q.end();) {
                if (it->due > t) { ++it; continue; }
                if (it->load) {
                    ++s.loads;
                    if (out_ms && t < out_ms + 1500) ++s.bad_load;
                    in = t;
                    if (gate) g.load_in(t);
                } else {
                    ++s.removes;
                    if (in && t < in + 3000) ++s.bad_remove;
                    out_ms = t;
                    if (gate) g.remove_in(t);
                }
                it = q.erase(it);
            }
        }
        return s;
    };
    {   // ms after 14:45:00: the four "off the horse", and when the game took packets
        const std::vector<uint64_t> off = {11680, 14140, 16580, 19020};
        std::vector<uint64_t> drains = {1100, 11800, 13800, 14540, 18800, 19520};
        for (uint64_t t = 20000; t < 40000; t += 100) drains.push_back(t);
        const Seen was = play(false, 1, off, drains, 40000, false), is = play(true, 1, off, drains, 40000, false);
        CHECK(was.bad_remove > 0 && was.bad_load > 0);  // the old rules do what the log shows
        CHECK(is.bad_remove == 0 && is.bad_load == 0 && is.removes >= 2 && is.loads == is.removes + 2);  // and it is back
    }
    int bad = 0, was_bad = 0, loads = 0;
    for (uint32_t seed = 1; seed <= 400; ++seed) {
        uint32_t r = seed * 7919u;
        const auto next = [&r](uint32_t n) { return (r = r * 1664525u + 1013904223u, (r >> 8) % n); };
        std::vector<uint64_t> off, drains;
        for (uint64_t t = 1000; t < 60000; t += 20 + 20 * next(200)) off.push_back(t);
        for (uint64_t t = 1000; t < 60000; t += next(10) ? 20 + 20 * next(5) : 20 * next(250) + 20) drains.push_back(t);
        const Seen s = play(true, seed, off, drains, 60000, true);
        bad += s.bad_remove + s.bad_load;
        loads += s.loads;
        was_bad += play(false, seed, off, drains, 60000, true).bad_remove;
    }
    CHECK(bad == 0 && was_bad > 100 && loads > 2000);
}
