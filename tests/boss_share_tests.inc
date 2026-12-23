// linked boss fights (common/boss_share.h)

void test_boss_share_wire() {
    using namespace cdmp::boss_share;
    for (const Message m : {Message{Type::Hello}, Message{Type::Fight, 60010}, Message{Type::Fight, 0},
                            Message{Type::Damage, 60010, 1234}, Message{Type::Cutscene, 1}, Message{Type::Cutscene, 0}}) {
        auto v = encode(m);
        const auto back = decode(v);
        CHECK(back && back->type == m.type && back->a == m.a && back->b == m.b);
        CHECK(!cdmp::quest_share::decode(v));  // never taken for a quest step
        v.push_back(0);
        CHECK(!decode(v));
        v.resize(v.size() - 2);
        CHECK(!decode(v));
    }
    CHECK(!decode(encode({Type::Damage, 0, 5})) && !decode(encode({Type::Damage, 5, 0})));
    CHECK(!decode(encode({Type::Cutscene, 2})) && !decode({}));
    CHECK(!is_boss_message(cdmp::quest_share::encode({})));
    CHECK(!is_boss_message(cdmp::quest_share::encode({cdmp::quest_share::Type::StepDone, 7})));
    CHECK(to_ppm(50000, 10000000) == 5000 && to_ppm(0, 100) == 0 && to_ppm(5, 0) == 0 && to_ppm(-5, 100) == 0);
    CHECK(to_ppm(9000, 10000) == kMaxBlowPpm && to_ppm(20000, 10000) == kMaxBlowPpm);
}

void test_boss_share_bank() {
    using namespace cdmp::boss_share;
    Bank b;
    const int64_t max = 5000 * 1000;  // 5000 HP
    CHECK(b.take(1, max, max, 0) == 0);
    b.add(1, 10000);  // 1 % = 50 HP
    CHECK(b.take(2, max, max, 0) == 0);  // another boss
    CHECK(b.take(1, max, max, 0) == 50 && b.waiting() == 0);
    // Small blows add up to a whole HP and none is lost.
    int32_t sum = 0;
    for (uint32_t i = 0; i < 100; ++i) {
        b.add(1, 100);  // 0.5 HP each
        sum += b.take(1, max, max, 1000 + i * kStepMs);
    }
    CHECK(sum >= 49 && sum <= 50);
    // At most 2 % a step, 25 % waiting, and one step every kStepMs.
    b.clear();
    for (int i = 0; i < 10; ++i) b.add(1, kMaxBlowPpm * 2);
    CHECK(b.waiting() == kMaxBankPpm);
    CHECK(b.take(1, max, max, 50000) == 100 && b.take(1, max, max, 50000 + kStepMs - 1) == 0);
    CHECK(b.take(1, max, max, 50000 + kStepMs) == 100);
    // Never into the last 1 %.
    CHECK(b.take(1, 60 * 1000, max, 60000) == 10);
    CHECK(b.take(1, 50 * 1000, max, 61000) == 0 && b.waiting() == 0);
    int64_t hp = max;
    uint32_t t = 70000;
    for (int i = 0; i < 1000; ++i, t += kStepMs) {
        b.add(1, kMaxBlowPpm);
        hp -= int64_t{b.take(1, hp, max, t)} * 1000;
    }
    CHECK(hp >= 50 * 1000 && hp < 51 * 1000);
    // A new boss (or phase with another actor) starts from nothing; junk HP does nothing.
    b.add(1, 5000);
    b.add(2, 1000);
    CHECK(b.waiting() == 1000 && b.take(2, 0, max, t) == 0 && b.take(2, max, 0, t) == 0 && b.take(2, -1, max, t) == 0);
    // Too small a boss for any step.
    b.clear();
    b.add(3, kMaxBlowPpm);
    CHECK(b.take(3, 20000, 20000, t + 5000) == 0 && b.waiting() == 0);
    // Across the 32-bit clock's wrap.
    b.clear();
    b.add(1, kMaxBlowPpm);
    CHECK(b.take(1, max, max, 0xFFFFFFF0u) == 100 && b.take(1, max, max, 0x10) == 0);
    CHECK(b.take(1, max, max, 0xFFFFFFF0u + kStepMs) == 100);
}

void test_boss_share_echo() {
    using namespace cdmp::boss_share;
    EchoGuard g;
    g.injected(7, 50000, 100);
    CHECK(!g.is_echo(7, 49000, 110) && !g.is_echo(8, 50000, 110));
    CHECK(g.is_echo(7, 50000, 120) && !g.is_echo(7, 50000, 130));  // once
    g.injected(7, 50000, 200);
    CHECK(!g.is_echo(7, 50000, 200 + EchoGuard::kWindowMs));  // long ago: a blow of ours
}
