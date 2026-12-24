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
    // Just finished here: the same step again (sent twice over a broken connection) is not wanted.
    CHECK(!in.add(7, 1102) && in.add(7, 1100 + Inbox::kDoneMs));
    in.finished_here(7, 1100 + Inbox::kDoneMs);
    CHECK(in.size() == 1);
    // Not started here yet: asked again later, never forced, dropped after the wait.
    CHECK(!in.answer(8, Outcome::NotUnderWay, 1200));
    CHECK(!in.next(1201));
    CHECK(in.next(1200 + Inbox::kRetryMs) == 8u);
    {
        // Often at first, then slowly, about ten minutes; not being able to ask uses nothing up.
        uint32_t now = 1200 + Inbox::kRetryMs, asked = 1;
        CHECK(!in.answer(8, Outcome::Unavailable, now));
        while (true) {
            now += Inbox::kSlowRetryMs;
            CHECK(in.next(now) == 8u);
            ++asked;
            if (in.answer(8, Outcome::NotUnderWay, now)) break;
            CHECK(asked < 100);
            if (asked >= 100) break;
            CHECK(in.next(now + (asked < Inbox::kQuickTries ? Inbox::kRetryMs : Inbox::kSlowRetryMs) - 1) == std::nullopt);
        }
        CHECK(asked == Inbox::kMaxTries && in.size() == 0);
    }
    // Our own next step done: what waited slowly is asked about within a second.
    in.clear();
    CHECK(in.add(20, 0) && in.next(0) == 20u && !in.answer(20, Outcome::NotUnderWay, 0));
    in.finished_here(19, 100);
    CHECK(!in.next(1099) && in.next(1100) == 20u);
    // Done by ourselves while it waited: gone, so a repeatable step is not finished by it the next time.
    in.finished_here(20, 1200);
    CHECK(in.size() == 0 && !in.answer(20, Outcome::NotUnderWay, 1201));
    // Never asked for half an hour: dropped.
    CHECK(in.add(21, 0) && in.next(0) == 21u && in.answer(21, Outcome::Unavailable, Inbox::kMaxAgeMs));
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

// The game's own "complete" operation, exe+0x1BB6450 (quest_sim runs the real one against this).
void test_quest_share_state() {
    using namespace cdmp::quest_share;
    CHECK(can_complete(kStepRunning, false) && can_complete(kStepRunning, true) && can_complete(kStepComplete, true));
    CHECK(can_complete(kStepNotBegun, false) && !can_complete(kStepNotBegun, true));
    CHECK(!can_complete(kStepLocked, false) && !can_complete(4, false) && !can_complete(0xFF, false));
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
    // The title screen, or a save loaded from the menu: our character is not in the world as it starts.
    out.note_loading(true, false, 50000);
    CHECK(!out.settled() && out.loading() && !out.add(9, 50000));
    out.note_loading(true, true, 52000);  // it is placed before the loading screen is over (igorg 12-24)
    CHECK(!out.settled() && !out.add(9, 52000));
    out.note_loading(true, true, 50000);
    out.note_loading(false, true, 50000 + Outbox::kSettleMs - 1);
    CHECK(!out.add(9, 50000 + Outbox::kSettleMs - 1));  // a save that just loaded is not progress
    out.note_loading(false, true, 50000 + Outbox::kSettleMs);
    CHECK(out.settled() && out.add(9, 50000 + Outbox::kSettleMs));
    // The story's own loading screen (CogepanCake 12-24, step FFFFF4CE): the step it ends is real.
    out.note_loading(false, true, 60100);
    out.note_loading(true, true, 60110);
    CHECK(out.settled() && out.loading() && out.add(10, 60110));
    out.note_loading(true, false, 62000);
    CHECK(out.add(11, 62000));
    out.note_loading(false, false, 65000);
    CHECK(out.settled() && !out.loading());
    for (const uint32_t k : {7u, 9u}) {  // from before
        CHECK(out.front() == k);
        out.sent();
    }
    // The connection breaks: what was sent but not confirmed goes again, first and in order.
    out.confirmed();
    out.sent();
    CHECK(out.front() == 11u);
    out.link_lost();
    CHECK(out.front() == 10u);
    out.sent();
    CHECK(out.front() == 11u);
    out.clear();
    CHECK(!out.front() && out.add(9, 60001));  // a new partner
    out.clear();
    for (uint32_t k = 1; k <= Outbox::kMaxWaiting; ++k) CHECK(out.add(k, 70000));
    CHECK(!out.add(1000, 70000));
}
