void test_horse_action_fill() {
    namespace hf = cdmp::horse_fill;
    using F = hf::Fill;
    std::vector<uint8_t> rec(hf::kRecordsLen, 0);
    const uint32_t up = 0xA9D16F76, lo = 0xF5150415;
    std::memcpy(rec.data() + hf::kUpperNew, &up, 4);
    CHECK(!hf::is_pair(rec.data(), rec.size()));  // upper only (0x27FE18E9 kind)
    std::memcpy(rec.data() + hf::kLowerNew, &lo, 4);
    CHECK(hf::is_pair(rec.data(), rec.size()));
    CHECK(!hf::is_pair(rec.data(), hf::kRecordsLen - 1));

    // args: is_pair, has_lower, first, upper_playing, lower_playing, have_pair, have_lower
    // A whole action passes as it is.
    CHECK(hf::choose(true, true, true, false, false, true, true) == F::None);
    // Axl 12-17: one-layer first action, a pair known -> the pair.
    CHECK(hf::choose(false, false, true, false, false, true, true) == F::Pair);
    // Layer 0 plays nothing later on -> the pair again.
    CHECK(hf::choose(false, false, false, false, false, true, true) == F::Pair);
    // Friend 12-17: layer 0 plays, layer 1 empty, a lower known -> lower only.
    CHECK(hf::choose(false, false, false, true, false, true, true) == F::Lower);
    // Both layers play: their action goes in untouched.
    CHECK(hf::choose(false, false, false, true, true, true, true) == F::None);
    // Nothing known: untouched (the 10 s give-up stays the last resort).
    CHECK(hf::choose(false, false, true, false, false, false, false) == F::None);
    // No pair but a lower: the first action still gets the lower (0.4.8 behaviour).
    CHECK(hf::choose(false, false, true, false, false, false, true) == F::Lower);
    // Their action has its own lower: never overwritten by the lower alone.
    CHECK(hf::choose(false, true, false, true, false, false, true) == F::None);

    // 0.5.128: the built-in pair is a pair; applying one keeps the action's own key (+0x00).
    CHECK(hf::is_pair(hf::kDefaultPair, sizeof hf::kDefaultPair));
    // 0.5.131: the common idle start (prev 0 on both layers), not felix's rare 0xE851DFDF.
    CHECK(hf::u32_at(hf::kDefaultPair, hf::kUpperNew) == 0xA9D16F76);
    CHECK(hf::u32_at(hf::kDefaultPair, hf::kLowerNew) == 0xF5150415);
    CHECK(hf::u32_at(hf::kDefaultPair, 0x04) == 0 && hf::u32_at(hf::kDefaultPair, hf::kLowerNew - 4) == 0);

    // 0.5.131 picker: first source in order, a refused one given up after kMaxRefused tries.
    {
        hf::PairPicker p;
        CHECK(p.pick() == -1);
        p.set(hf::kBuiltIn, true);
        p.set(hf::kFromOurHorse, true);
        CHECK(p.pick() == hf::kBuiltIn);
        p.set(hf::kSaved, true);
        CHECK(p.pick() == hf::kSaved);
        // Tenshi 12-18: delivered, nothing queued -> refused; twice -> the next source.
        p.tried(hf::kSaved, 1000, 7);
        CHECK(p.settle(2000, 7) == -1);  // still waiting
        p.tried(hf::kSaved, 2500, 7);    // ignored while the first is judged
        CHECK(p.settle(4000, 7) == -1);  // refused once
        CHECK(p.pick() == hf::kSaved);
        p.tried(hf::kSaved, 5000, 7);
        CHECK(p.settle(8000, 7) == hf::kSaved);  // refused twice: given up
        CHECK(p.given_up(hf::kSaved));
        CHECK(p.pick() == hf::kBuiltIn);
        // Taken (queued count moved) -> it stays; a later silence is not held against it.
        p.tried(hf::kBuiltIn, 9000, 7);
        CHECK(p.settle(9100, 8) == -1);
        p.tried(hf::kBuiltIn, 20000, 8);
        CHECK(p.settle(30000, 8) == -1);
        p.tried(hf::kBuiltIn, 31000, 8);
        CHECK(p.settle(40000, 8) == -1);
        CHECK(p.pick() == hf::kBuiltIn);
        // A pair from the copy's own horse comes first once learnt.
        p.set(hf::kFromTheirHorse, true);
        CHECK(p.pick() == hf::kFromTheirHorse);
        // Every source refused -> none.
        hf::PairPicker q;
        q.set(hf::kBuiltIn, true);
        for (uint64_t t = 0; t < 2; ++t) {
            q.tried(hf::kBuiltIn, t * 10000, 0);
            q.settle(t * 10000 + 5000, 0);
        }
        CHECK(q.pick() == -1);

        // 0.5.137 (nmmta 12-22): the game refused them because the copy was still loading: the pair is not
        // given up, however long the load takes; once the copy is loaded a refusal counts again.
        hf::PairPicker r;
        r.set(hf::kBuiltIn, true);
        uint64_t refused = 0;
        for (uint64_t t = 0; t < 6; ++t) {
            r.tried(hf::kBuiltIn, t * 4000, 0, refused);
            ++refused;
            CHECK(r.settle(t * 4000 + 3500, 0, refused) == -1);
            CHECK(r.pick() == hf::kBuiltIn);
        }
        r.tried(hf::kBuiltIn, 30000, 0, refused);
        CHECK(r.settle(33500, 0, refused) == -1);
        r.tried(hf::kBuiltIn, 34000, 0, refused);
        CHECK(r.settle(37500, 0, refused) == hf::kBuiltIn);
        CHECK(r.pick() == -1);
    }
    {
        std::vector<uint8_t> req(729, 0xAB);
        const uint32_t copy_key = 0xB010F002;
        std::memcpy(req.data(), &copy_key, 4);
        std::vector<uint8_t> own(rec);
        const uint32_t our_horse = 0xB0100003;
        std::memcpy(own.data(), &our_horse, 4);  // learnt from our own horse
        hf::apply_pair(req.data(), own.data());
        CHECK(hf::u32_at(req.data(), 0) == copy_key);
        CHECK(hf::u32_at(req.data(), hf::kUpperNew) == up && hf::u32_at(req.data(), hf::kLowerNew) == lo);
        CHECK(req[hf::kRecordsLen] == 0xAB);  // nothing after the records
    }

    // Save file round trip, wrong build, damage.
    const auto f = hf::to_file(0x6B2386B5, rec.data());
    CHECK(f.size() == hf::kFileLen);
    auto back = hf::from_file(f, 0x6B2386B5);
    CHECK(back && *back == rec);
    CHECK(!hf::from_file(f, 0x6B2386B6));
    auto cut = f;
    cut.pop_back();
    CHECK(!hf::from_file(cut, 0x6B2386B5));
    auto bad = f;
    std::memset(bad.data() + 12 + hf::kLowerNew, 0, 4);  // no longer a pair
    CHECK(!hf::from_file(bad, 0x6B2386B5));
    bad = f;
    bad[0] ^= 1;
    CHECK(!hf::from_file(bad, 0x6B2386B5));
}
