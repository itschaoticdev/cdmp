// quick_chat.h: ready-made messages and pings (0.5.69).
// Included from tests.cpp inside its anonymous namespace.

void test_quick_chat() {
    namespace qc = cdmp::quick_chat;
    {
        qc::Msg m;
        m.kind = qc::Kind::Message;
        m.id = 2;
        const auto b = qc::encode(m);
        CHECK(b.size() == qc::kSize);
        const auto d = qc::decode(b);
        CHECK(d && d->kind == qc::Kind::Message && d->id == 2);
        CHECK(std::string(qc::kMessages[d->id]) == "Help!");
    }
    {
        qc::Msg m;
        m.kind = qc::Kind::Ping;
        m.pos = {-7844.9f, 661.3f, -825.8f};
        const auto d = qc::decode(qc::encode(m));
        CHECK(d && d->kind == qc::Kind::Ping && d->pos.x == m.pos.x && d->pos.z == m.pos.z);
    }
    {   // bad: unknown message, unknown kind, short, NaN / map-origin / out-of-world ping
        qc::Msg m;
        m.id = qc::kMessageCount;
        CHECK(!qc::decode(qc::encode(m)));
        auto b = qc::encode(qc::Msg{});
        b[0] = 7;
        CHECK(!qc::decode(b));
        CHECK(!qc::decode(std::vector<uint8_t>(3, 0)));
        qc::Msg p;
        p.kind = qc::Kind::Ping;
        p.pos = {std::nanf(""), 0.0f, 5.0f};
        CHECK(!qc::decode(qc::encode(p)));
        p.pos = {0.2f, 10.0f, 0.3f};
        CHECK(!qc::decode(qc::encode(p)));
        p.pos = {2.0e6f, 10.0f, 5.0f};
        CHECK(!qc::decode(qc::encode(p)));
    }
    {   // race messages round-trip; bad race times rejected
        qc::Msg r;
        r.kind = qc::Kind::RaceStart;
        r.pos = {-7844.9f, 661.3f, -825.8f};
        auto d = qc::decode(qc::encode(r));
        CHECK(d && d->kind == qc::Kind::RaceStart && d->pos.z == r.pos.z);
        qc::Msg t;
        t.kind = qc::Kind::RaceDone;
        t.pos = {42.5f, 0.0f, 0.0f};
        d = qc::decode(qc::encode(t));
        CHECK(d && d->kind == qc::Kind::RaceDone && d->pos.x == 42.5f);
        t.pos.x = -1.0f;
        CHECK(!qc::decode(qc::encode(t)));
        t.pos.x = std::nanf("");
        CHECK(!qc::decode(qc::encode(t)));
        t.pos.x = 99999.0f;
        CHECK(!qc::decode(qc::encode(t)));
    }
    {   // race: countdown, finish radius, result once both done
        qc::Race race;
        race.start({100.0f, 0.0f, 100.0f}, 1000);
        CHECK(race.on && race.go_ms == 1000 + qc::kRaceCountdownMs);
        CHECK(!race.step({100.0f, 0.0f, 100.0f}, 2000));          // still counting down
        CHECK(!race.step({200.0f, 0.0f, 200.0f}, 5000));          // far away
        CHECK(std::string(race.result()).empty());
        const auto t = race.step({105.0f, 0.0f, 103.0f}, 14000);  // inside 12 m
        CHECK(t && *t > 9.9f && *t < 10.1f);
        CHECK(!race.step({105.0f, 0.0f, 103.0f}, 15000));         // only once
        CHECK(std::string(race.result()).empty());                // partner not done yet
        race.theirs = 12.0f;
        CHECK(std::string(race.result()) == "won");
        CHECK(std::string(race.result()).empty());                // announced once
        qc::Race b;
        b.start({0.0f, 0.0f, 0.0f}, 0);
        b.mine = 20.0f;
        b.theirs = 15.0f;
        CHECK(std::string(b.result()) == "lost");
    }
    {   // 0.5.127 Manu/felix 12-17: both at the pin when it starts -> no 0.0 s finish
        CHECK(qc::race_pin_too_close({0.0f, 0.0f, 0.0f}, {0.0f, 50.0f, 0.0f}));     // height does not count
        CHECK(qc::race_pin_too_close({0.0f, 0.0f, 0.0f}, {20.0f, 0.0f, 20.0f}));    // 28 m
        CHECK(!qc::race_pin_too_close({0.0f, 0.0f, 0.0f}, {30.0f, 0.0f, 10.0f}));   // 31.6 m
        qc::Race r;
        r.start({0.0f, 0.0f, 0.0f}, 0);
        CHECK(!r.step({1.0f, 0.0f, 1.0f}, qc::kRaceCountdownMs + 100));   // at the pin at GO: not a finish
        CHECK(!r.step({2.0f, 0.0f, 0.0f}, qc::kRaceCountdownMs + 5000));  // still never left
        CHECK(!r.step({40.0f, 0.0f, 0.0f}, qc::kRaceCountdownMs + 6000)); // left the finish
        const auto t = r.step({3.0f, 0.0f, 0.0f}, qc::kRaceCountdownMs + 9000);
        CHECK(t && *t > 8.9f && *t < 9.1f);
    }
}
