// twin_copy.h: the second copy of the two-friends test. Included from tests.cpp inside its anonymous namespace.

void test_twin_copy() {
    namespace tw = cdmp::twin_copy;
    using B = std::vector<uint8_t>;
    const tw::Layout l = {2116, 3011, 2786, 2659, 2514, 2852, 2005, {2388, 2464}};
    const float ref[3] = {-4000.0f, 300.0f, 1500.0f};
    const auto make = [](uint16_t op, size_t n) {
        B p(5 + n, 0);
        std::memcpy(p.data(), &op, 2);
        const auto len = static_cast<uint16_t>(n);
        std::memcpy(p.data() + 3, &len, 2);
        return p;
    };
    const auto put = [](B& p, size_t at, auto v) { std::memcpy(p.data() + at, &v, sizeof v); };
    const auto f32 = [](const B& p, size_t at) { float f; std::memcpy(&f, p.data() + at, 4); return f; };
    static_assert(tw::is_twin_key(tw::kPlayer2) && !tw::is_twin_key(tw::kPlayer1));
    static_assert(cdmp::net::keys::is_mod_key(tw::kPlayer2) && cdmp::net::keys::is_mod_key(tw::kUser2) &&
                  cdmp::net::keys::is_mod_key(tw::kBody2));
    // The capture's "the game uses our keys" alarm must not take it for the game's.
    static_assert((tw::kUser2 & 0x0FFFF000u) == 0x0010F000u && (tw::kBody2 & 0x0FFFF000u) == 0x0010F000u);

    // A Move: new key, both positions moved, nothing else touched, the original as it was.
    B move = make(2116, 239);
    put(move, 5, tw::kPlayer1);
    for (size_t at : {0x04, 0xC4}) put(move, 5 + at, ref[0]), put(move, 5 + at + 4, ref[1]), put(move, 5 + at + 8, ref[2]);
    const B move_before = move;
    auto m = tw::packet(move, l, -5.0f, ref);
    CHECK(m && m->size() == move.size() && move == move_before);
    CHECK(m && tw::rd32(*m, 5) == tw::kPlayer2 && f32(*m, 5 + 0x04) == -4005.0f && f32(*m, 5 + 0xC4) == -4005.0f);
    CHECK(m && f32(*m, 5 + 0x08) == 300.0f && f32(*m, 5 + 0x0C) == 1500.0f);
    int changed = 0;
    for (size_t i = 0; m && i < move.size(); ++i) changed += move[i] != (*m)[i];
    CHECK(changed > 0 && changed <= 9);

    // An action: only a field near the copy is a position.
    B act = make(3011, 725);
    put(act, 5, tw::kPlayer1);
    put(act, 5 + 0x8F, ref[0]), put(act, 5 + 0x93, ref[1]), put(act, 5 + 0x97, ref[2]);
    put(act, 5 + 0xD7, 1.0f);
    auto a = tw::packet(act, l, -5.0f, ref);
    CHECK(a && f32(*a, 5 + 0x8F) == -4005.0f && f32(*a, 5 + 0xD7) == 1.0f);
    const float unknown[3] = {NAN, NAN, NAN};
    a = tw::packet(act, l, -5.0f, unknown);
    CHECK(a && f32(*a, 5 + 0x8F) == ref[0]);

    // A removal names the actor at +6.
    B rem = make(2514, 10);
    put(rem, 5 + 6, tw::kBody1);
    auto r = tw::packet(rem, l, -5.0f, ref);
    CHECK(r && tw::rd32(*r, 5 + 6) == tw::kBody2);
    // Gear put on: the key comes after a fragment byte.
    B gear = make(2852, 60);
    put(gear, 5 + 1, tw::kPlayer1);
    auto g = tw::packet(gear, l, -5.0f, ref);
    CHECK(g && tw::rd32(*g, 5 + 1) == tw::kPlayer2);
    // Any other message about the copy (gear, buffs): the key wherever it is named.
    B buff = make(2872, 77);
    put(buff, 5, tw::kPlayer1), put(buff, 5 + 0x1C, tw::kPlayer1);
    auto b = tw::packet(buff, l, -5.0f, ref);
    CHECK(b && tw::rd32(*b, 5) == tw::kPlayer2 && tw::rd32(*b, 5 + 0x1C) == tw::kPlayer2);

    // Never repeated: loads, the rope, enemy copies (their load names the first copy's user), the horse, short ones.
    for (uint16_t op : {uint16_t{2005}, uint16_t{2388}, uint16_t{2464}}) {
        B p = make(op, 97);
        put(p, 5, tw::kPlayer1);
        CHECK(!tw::packet(p, l, -5.0f, ref));
    }
    for (uint32_t key : {0xB01F0001u, 0xB010F002u, 0xA0100001u}) {
        B p = make(2116, 239);
        put(p, 5, key), put(p, 5 + 0x14, tw::kUser1);
        CHECK(!tw::packet(p, l, -5.0f, ref));
    }
    CHECK(!tw::packet(make(2116, 0), l, -5.0f, ref) && !tw::packet({}, l, -5.0f, ref));

    // The load: keys, both character numbers, the position.
    B user(300, 0);
    put(user, 3, tw::kUser1), put(user, 0x0E, tw::kPlayer1);
    put(user, 0x17, cdmp::character_no::kPuppet), put(user, 0x43, cdmp::character_no::kPuppet);
    put(user, 143, ref[0]), put(user, 147, ref[1]), put(user, 151, ref[2]);
    int numbers = 0;
    const B u2 = tw::load(user, ref, -5.0f, &numbers);
    CHECK(numbers == 2 && u2.size() == user.size() && tw::rd32(u2, 3) == tw::kUser2 && tw::rd32(u2, 0x0E) == tw::kPlayer2);
    CHECK(cdmp::character_no::rd64(u2, 0x17) == tw::kCharacterNo2 && cdmp::character_no::rd64(u2, 0x43) == tw::kCharacterNo2);
    CHECK(f32(u2, 143) == -4005.0f && f32(u2, 147) == 300.0f && f32(u2, 151) == 1500.0f);

    // The verdict.
    using V = tw::Verdict;
    const tw::Sample both{true, false, true, true, true, true}, no_second{true, false, true, false, true, false},
        none{true, false, false, false, false, false}, menu{true, true, true, false, true, false}, away{};
    const auto run = [](V& v, const tw::Sample& s, uint64_t& t, uint64_t ms) {
        int lost = 0;
        for (uint64_t end = t + ms; t < end; t += 100) lost += v.add(s, t);
        return lost;
    };
    {
        V v;
        uint64_t t = 1000;
        v.on_load();
        run(v, both, t, 11 * 60000);
        CHECK(v.state() == V::State::Running);  // no loading screen, no gear check yet
        v.gear = 1;
        CHECK(v.state() == V::State::Running);
        v.on_loading_screen();
        run(v, away, t, 20000);
        CHECK(v.travels == 0);
        v.on_load();
        run(v, none, t, 2000);
        run(v, both, t, 500);
        CHECK(v.travels == 1 && v.losses == 0 && v.failed_loads == 0 && v.state() == V::State::Passed);
    }
    {   // the second copy vanishes while the first stays: a loss; in a menu it is not
        V v;
        uint64_t t = 1000;
        v.on_load();
        run(v, both, t, 1000);
        CHECK(run(v, menu, t, 60000) == 0);
        CHECK(run(v, no_second, t, 4000) == 0);
        run(v, both, t, 1000);
        CHECK(run(v, none, t, 60000) == 0);  // both gone: not the second's fault
        CHECK(run(v, no_second, t, 6000) == 1 && v.losses == 1);
        v.gear = 1, v.travels = 1, v.good_ms = V::kNeedMs;
        CHECK(v.state() == V::State::Failed && v.why() == "the second copy got lost 1 time");
    }
    {   // never appears
        V v;
        uint64_t t = 1000;
        for (int i = 0; i < V::kMaxLoads; ++i) {
            v.on_load();
            CHECK(v.state() == V::State::Running);
            CHECK(run(v, no_second, t, 15000) == 0);
        }
        v.on_load();
        CHECK(v.state() == V::State::Failed && v.why() == "the second copy never appeared in 4 loads");
    }
    {   // a hole between two looks (the game froze) does not count as time seen
        V v;
        v.add(both, 1000);
        v.add(both, 61000);
        CHECK(v.good_ms == 0);
        v.gear = -1;
        CHECK(v.state() == V::State::Failed);
    }
}
