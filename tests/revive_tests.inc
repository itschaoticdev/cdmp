void test_revive() {
    namespace rv = cdmp::revive;
    {   // wire
        const auto d = rv::decode(rv::encode({rv::Type::Revive, 3}));
        CHECK(d && d->type == rv::Type::Revive && d->seq == 3);
        auto b = rv::encode({rv::Type::Up, 1});
        b[0] = 9;
        CHECK(!rv::decode(b));
        CHECK(!rv::decode(rv::encode({rv::Type::Down, 0})));
        CHECK(!rv::decode(std::vector<uint8_t>(4, 0)));
    }
    {   // dead side: settle, match, once, not after own checkpoint revive
        rv::DeadSide d;
        CHECK(!d.accept(1, 100, false));                 // not dead
        const uint32_t s = d.on_dead(1000);
        CHECK(s == 1);
        CHECK(!d.accept(1, 1500, false));                // death screen still opening
        CHECK(!d.accept(2, 5000, false));                // stale / wrong death
        CHECK(!d.accept(1, 5000, true));                 // loading
        CHECK(d.accept(1, 5000, false));
        CHECK(!d.accept(1, 6000, false));                // once
        d.on_up();
        d.on_dead(10000);
        d.on_self_revive();
        CHECK(!d.accept(2, 15000, false));               // own checkpoint revive started
    }
    {   // reviver: range, hold 3 s, hitch cap, resend gap
        rv::Reviver r;
        CHECK(r.step(1.0f, true, 100) == rv::Reviver::Step::None);
        r.on_down(4);
        CHECK(r.step(10.0f, true, 200) == rv::Reviver::Step::OutOfRange);
        CHECK(r.step(2.0f, false, 300) == rv::Reviver::Step::Prompt);
        uint32_t t = 300;
        auto st = rv::Reviver::Step::None;
        for (int i = 0; i < 40 && st != rv::Reviver::Step::Send; ++i) st = r.step(2.0f, true, t += 100);
        CHECK(st == rv::Reviver::Step::Send);
        CHECK(t >= 300 + rv::kHoldMs);
        CHECK(r.step(2.0f, true, t + 100) == rv::Reviver::Step::None);   // just sent
        r.on_down(5);
        CHECK(r.step(2.0f, true, t + 200) == rv::Reviver::Step::Holding);
        CHECK(r.step(2.0f, true, t + 5000) == rv::Reviver::Step::Holding);  // a 4.8 s hitch counts 200 ms
        CHECK(r.progress() < 0.2f);
        r.on_up();
        CHECK(r.step(2.0f, true, t + 5100) == rv::Reviver::Step::None);
    }
}
