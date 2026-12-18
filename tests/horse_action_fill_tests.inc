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
    CHECK(hf::u32_at(hf::kDefaultPair, hf::kUpperNew) == 0xE851DFDF);
    CHECK(hf::u32_at(hf::kDefaultPair, hf::kLowerNew) == 0xF5150415);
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
