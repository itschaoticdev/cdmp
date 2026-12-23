// shared campaign progress (common/quest_share.h)

void test_quest_share_wire() {
    using namespace cdmp::quest_share;
    const auto hello = decode(encode({}));
    CHECK(hello && hello->type == Type::Hello);
    const auto step = encode({Type::StepDone, 0xFFFFF4D6});
    const auto back = decode(step);
    CHECK(back && back->type == Type::StepDone && back->key == 0xFFFFF4D6);
    auto bad = step;
    bad.pop_back();
    CHECK(!decode(bad));
    bad = step;
    bad.push_back(0);
    CHECK(!decode(bad));
    bad = step;
    bad[0] = 2;  // another format
    CHECK(!decode(bad));
    bad = step;
    bad[1] = 9;  // another type
    CHECK(!decode(bad));
    CHECK(!decode(encode({Type::StepDone, 0})));
    CHECK(!decode(encode({Type::StepDone, 0xFFFFFFFF})));
    CHECK(!decode({}));
}

void test_quest_share_inbox() {
    using namespace cdmp::quest_share;
    Inbox in;
    CHECK(in.add(7, 1000) && !in.add(7, 1001) && in.add(8, 1002));
    CHECK(in.next(1010) == 7u);
    CHECK(!in.next(1011));  // one at a time
    CHECK(in.answer(7, Outcome::Finished, 1100) && in.size() == 1);
    CHECK(in.next(1101) == 8u);
    // Not started here yet: asked again later, never forced, dropped after the wait.
    CHECK(!in.answer(8, Outcome::NotUnderWay, 1200));
    CHECK(!in.next(1201));
    CHECK(in.next(1200 + Inbox::kRetryMs) == 8u);
    CHECK(in.answer(8, Outcome::NotUnderWay, 1002 + Inbox::kWaitMs) && in.size() == 0);
    // A refusal is final at once; an answer to nothing is ignored.
    CHECK(in.add(9, 5000) && in.next(5000) == 9u && in.answer(9, Outcome::Refused, 5001));
    CHECK(!in.answer(9, Outcome::Finished, 5002));
    // Across the 32-bit clock's wrap.
    const uint32_t late = 0xFFFFFF00u;
    CHECK(in.add(5, late) && in.next(late) == 5u && !in.answer(5, Outcome::Unavailable, late + 0x80));
    CHECK(!in.next(late + 0x90) && in.next(late + 0x80 + Inbox::kRetryMs) == 5u);
    in.clear();
    for (uint32_t k = 1; k <= Inbox::kMaxPending; ++k) CHECK(in.add(k, 0));
    CHECK(!in.add(1000, 0));
}

void test_quest_share_outbox() {
    using namespace cdmp::quest_share;
    Outbox out;
    CHECK(!out.front() && !out.add(0, 100));
    CHECK(out.add(7, 100) && !out.add(7, 200) && out.add(8, 300));
    CHECK(out.front() == 7u && out.front() == 7u);  // stays until it was really sent
    out.sent();
    CHECK(out.front() == 8u);
    out.sent();
    CHECK(!out.front());
    CHECK(!out.add(7, 100 + Outbox::kRepeatMs - 1));
    CHECK(out.add(7, 100 + Outbox::kRepeatMs));  // a repeatable quest, done again
    out.note_loading(true, 50000);
    CHECK(!out.settled() && !out.add(9, 50000));
    out.note_loading(false, 50000 + Outbox::kSettleMs - 1);
    CHECK(!out.add(9, 50000 + Outbox::kSettleMs - 1));  // a save that just loaded is not progress
    out.note_loading(false, 50000 + Outbox::kSettleMs);
    CHECK(out.add(9, 50000 + Outbox::kSettleMs));
    out.clear();
    CHECK(!out.front() && out.add(9, 60001));  // a new partner
    out.clear();
    for (uint32_t k = 1; k <= Outbox::kMaxWaiting; ++k) CHECK(out.add(k, 70000));
    CHECK(!out.add(1000, 70000));
}
