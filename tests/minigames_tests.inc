void test_minigames() {
    namespace mg = cdmp::minigames;
    {   // wire
        mg::Msg m;
        m.type = mg::Type::RpsPick;
        m.seq = 77;
        m.a = 2;
        auto d = mg::decode(mg::encode(m));
        CHECK(d && d->type == mg::Type::RpsPick && d->seq == 77 && d->a == 2);
        m.a = 4;
        CHECK(!mg::decode(mg::encode(m)));
        m.a = 1;
        m.seq = 0;
        CHECK(!mg::decode(mg::encode(m)));
        auto b = mg::encode({mg::Type::Cancel, 0, 5, 0, 0.0f});
        b[0] = mg::kLastType + 1;
        CHECK(!mg::decode(b));
        CHECK(!mg::decode(std::vector<uint8_t>(13, 0)));
        CHECK(!mg::decode(mg::encode({mg::Type::HuntStart, 0, 5, 10, 0.0f})));   // too short a hunt
        CHECK(mg::decode(mg::encode({mg::Type::HuntStart, 0, 5, 180, 0.0f})));
        CHECK(!mg::decode(mg::encode({mg::Type::HideFound, 0, 5, 0, std::nanf("")})));
    }
    {   // rps rules
        CHECK(mg::rps_outcome(1, 3) == 1 && mg::rps_outcome(3, 1) == -1);
        CHECK(mg::rps_outcome(2, 1) == 1 && mg::rps_outcome(3, 2) == 1 && mg::rps_outcome(2, 2) == 0);
    }
    {   // rps round: both pick, score; simultaneous starts; timeout
        mg::Rps r;
        CHECK(r.start(100, 0));
        CHECK(!r.result());
        CHECK(r.pick(1));
        CHECK(!r.pick(2));                 // one pick per round
        r.their_pick(99, 3);               // another round's pick
        CHECK(!r.result());
        r.their_pick(100, 3);
        const auto o = r.result();
        CHECK(o && *o == 1 && r.wins == 1 && !r.open);
        CHECK(r.start(200, 1000));
        CHECK(!r.start(150, 1001));        // the lower number loses a simultaneous start
        CHECK(r.start(250, 1002) && r.seq == 250);
        CHECK(!r.timed_out(1002 + mg::kRpsWindowMs - 1));
        CHECK(r.timed_out(1002 + mg::kRpsWindowMs));
        CHECK(!r.open);
    }
    {   // hunt
        mg::Hunt h;
        h.start(9, 1000, 180, 40);         // our kill counter was 40
        CHECK(!h.on_kills(40, 2000));
        CHECK(h.on_kills(42, 3000) && h.mine == 2);
        h.their_score(9, 3);
        h.their_score(8, 50);              // another contest
        CHECK(h.theirs == 3);
        CHECK(h.seconds_left(1000) == 180);
        CHECK(!h.on_kills(45, 1000 + 180000));   // after the time
        CHECK(!h.result(1000 + 180000));         // grace
        const auto o = h.result(1000 + 180000 + mg::kHuntGraceMs);
        CHECK(o && *o == -1 && !h.on);
    }
    {   // hide and seek
        mg::HideSeek s;
        s.start(5, true, 0);
        CHECK(s.phase(1000) == mg::HideSeek::Phase::Hiding);
        CHECK(s.hide_marks(1000));
        CHECK(!s.found(1.0f, 1000));                       // no finding while they hide
        CHECK(s.phase(mg::kHideMs) == mg::HideSeek::Phase::Seeking);
        CHECK(s.found(5.0f, mg::kHideMs + 10000));
        CHECK(!s.found(9.0f, mg::kHideMs + 10000));
        CHECK(std::fabs(s.seek_seconds(mg::kHideMs + 10000) - 10.0f) < 0.01f);
        CHECK(std::string(s.hint(100.0f)).empty());
        CHECK(std::string(s.hint(60.0f)) == "Warmer");
        CHECK(std::string(s.hint(62.0f)).empty());
        CHECK(std::string(s.hint(90.0f)) == "Colder");
        CHECK(s.timed_out(mg::kHideMs + mg::kSeekMs));
        mg::HideSeek h;
        h.start(5, false, 0);
        CHECK(!h.hide_marks(1000) && !h.found(1.0f, mg::kHideMs + 1));
    }
}

void test_minigames_feed() {
    namespace mg = cdmp::minigames;
    mg::KillFeed f;
    CHECK(f.take(0) == 0);
    f.add(1);
    CHECK(f.take(100) == 1);
    f.add(1);
    f.add(1);
    CHECK(f.take(100 + mg::kKillFeedMs - 1) == 0);   // coalesced
    CHECK(f.take(100 + mg::kKillFeedMs) == 2);
    f.set_total(5);                                   // their own count says 5
    CHECK(f.total == 5 && f.take(100 + 2 * mg::kKillFeedMs) == 2);
    f.set_total(4);                                   // never backwards
    CHECK(f.total == 5);
    CHECK(mg::stamina_worth_sending(-1, 50, 1000));
    CHECK(!mg::stamina_worth_sending(50, 51, 5000));
    CHECK(mg::stamina_worth_sending(50, 47, 1000));
    CHECK(!mg::stamina_worth_sending(50, 40, 999));
    CHECK(mg::stamina_worth_sending(99, 100, 1000));  // full again
    CHECK(mg::decode(mg::encode({mg::Type::Stamina, 80, 1, 0, 0.0f})));
    CHECK(!mg::decode(mg::encode({mg::Type::Stamina, 101, 1, 0, 0.0f})));
}

void test_minigames_duel() {
    namespace mg = cdmp::minigames;
    const int64_t max = 1650000;  // 1650 HP
    // a 28-hp blow: 4 % + 28/40*6 % = 8.2 % of max
    CHECK(mg::duel_damage(28000, max, max) == static_cast<int64_t>(max * (0.04 + 28.0 / 40.0 * 0.06)));
    CHECK(mg::duel_damage(1000, max, max) == static_cast<int64_t>(max * (0.04 + 1.0 / 40.0 * 0.06)));  // weakest blow ~4 %
    CHECK(mg::duel_damage(200000, max, max) == max / 4);           // cap 25 %
    CHECK(mg::duel_damage(28000, max, max / 10 + 5000) == 5000);   // never below 10 %
    CHECK(mg::duel_damage(28000, max, max / 10) == 0);
    CHECK(mg::duel_down(max, max / 10 + 400) && !mg::duel_down(max, max / 2));
    CHECK(mg::duel_damage(28000, 0, max) == 0);
    mg::Duel d;
    d.start(7, 0);
    CHECK(d.on() && d.phase == mg::Duel::Phase::Countdown);
    CHECK(!d.lost(1, 100));                                         // not fighting yet
    CHECK(d.tick(mg::kDuelCountdownMs) == mg::Duel::Step::Go);
    CHECK(d.lost(1, 5000) && d.theirs == 1);
    CHECK(!d.they_lost(1, 5001));                                   // the round ended already
    CHECK(d.tick(5000 + mg::kDuelBetweenMs) == mg::Duel::Step::NextRound && d.round == 2);
    d.tick(5000 + mg::kDuelBetweenMs + mg::kDuelCountdownMs);
    CHECK(d.they_lost(2, 20000) && d.mine == 1);
    d.tick(20000 + mg::kDuelBetweenMs);
    d.tick(20000 + mg::kDuelBetweenMs + mg::kDuelCountdownMs);
    CHECK(d.round == 3 && d.they_lost(3, 40000) && d.over());
    CHECK(d.tick(40000 + mg::kDuelBetweenMs) == mg::Duel::Step::Over && !d.on());
    CHECK(mg::decode(mg::encode({mg::Type::DuelHit, 2, 7, 28000, 0.0f})));
    CHECK(!mg::decode(mg::encode({mg::Type::DuelHit, 0, 7, 28000, 0.0f})));
    CHECK(mg::decode(mg::encode({mg::Type::FishStart, 0, 7, mg::kFishSeconds, 0.0f})));
}
