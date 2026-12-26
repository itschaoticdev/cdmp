// move_parent.h: a MoveData whose parent the copy cannot use.
// Included from tests.cpp inside its anonymous namespace.

std::vector<uint8_t> make_movedata(size_t base, const float world[3], const float local[3], bool parent) {
    namespace mp = cdmp::move_parent;
    std::vector<uint8_t> v(base + mp::kEnd + 16, 0x33);
    const float q[4] = {0.0f, 0.7071068f, 0.0f, 0.7071068f};
    std::memcpy(v.data() + base + mp::kWorldPos, world, 12);
    std::memcpy(v.data() + base + mp::kWorldRot, q, 16);
    std::memcpy(v.data() + base + mp::kLocalPos, local, 12);
    std::memcpy(v.data() + base + mp::kSampleRot, q, 16);
    std::memcpy(v.data() + base + mp::kSamplePos, world, 12);
    std::memset(v.data() + base + mp::kParent, parent ? 0x12 : 0xFF, 8);
    return v;
}

void test_move_parent() {
    namespace mp = cdmp::move_parent;
    {   // 0.5.78 ride follow exit: no reload when the copy already stands where they got off
        const float off[3] = {-10215.4f, 1820.2f, -4066.6f};
        const float near_[3] = {-10217.0f, 1819.9f, -4069.0f};      // 2.9 m
        const float far_[3] = {-10230.0f, 1820.0f, -4066.6f};       // 14.6 m
        const float origin[3] = {0.5f, 2.0f, -0.3f};
        const float k = mp::follow_exit_keep(near_, off, 4.0f);
        CHECK(k > 2.8f && k < 3.0f);
        CHECK(mp::follow_exit_keep(far_, off, 4.0f) < 0.0f);
        CHECK(mp::follow_exit_keep(origin, off, 4.0f) < 0.0f);     // copy frozen at the origin: reload
        CHECK(mp::follow_exit_keep(nullptr, off, 4.0f) < 0.0f);    // copy not in the world: reload
        CHECK(mp::follow_exit_keep(near_, origin, 4.0f) < 0.0f);   // their place unknown: not kept
        const float high[3] = {-10215.4f, 1850.0f, -4066.6f};      // height ignored (ground distance)
        CHECK(mp::follow_exit_keep(high, off, 4.0f) == 0.0f);
    }
    const float world[3] = {-12414.2f, 350.4f, -14488.5f};
    const float on_horse[3] = {0.0f, 1.6f, -0.2f};
    const auto at3 = [](const std::vector<uint8_t>& v, size_t at) {
        std::array<float, 3> p;
        std::memcpy(p.data(), v.data() + at, 12);
        return p;
    };
    const std::array<float, 3> w3{world[0], world[1], world[2]}, zero3{};
    {   // Rider on a horse that is not here: they stay where the game plays them, with no parent.
        const float horse[3] = {-12414.2f, 348.8f, -14488.3f};
        auto v = make_movedata(0x8B, on_horse, horse, true);
        std::memcpy(v.data() + 0x8B + mp::kSamplePos, world, 12);
        CHECK(*mp::world_pos(v, 0x8B) == w3);
        CHECK(mp::has_parent(v, 0x8B));
        CHECK(mp::flatten(v, 0x8B, nullptr));
        CHECK(!mp::has_parent(v, 0x8B));
        float l[3], s[3];
        std::memcpy(l, v.data() + 0x8B + mp::kLocalPos, 12);
        std::memcpy(s, v.data() + 0x8B + mp::kLocalScale, 12);
        CHECK(l[0] == 0.0f && l[1] == 0.0f && l[2] == 0.0f);  // no parent: its place is (0, 0, 0)
        CHECK(s[0] == 1.0f && s[2] == 1.0f);
        CHECK(at3(v, 0x8B + mp::kWorldPos) == w3 && at3(v, 0x8B + mp::kSamplePos) == w3);
        CHECK(std::memcmp(v.data() + 0x8B + mp::kSampleRot, v.data() + 0x8B + mp::kWorldRot, 16) == 0);
        CHECK(v[0x8B + mp::kPathWorld] == 0 && v[0x8B + mp::kSampleRot - 1] == 0 && v[0x8B + mp::kEnd] == 0x33);
    }
    {   // Enemy grabbed by the player: its world position is relative too; the last real one stands in.
        const float rel[3] = {0.0f, -0.1f, -0.9f};
        auto v = make_movedata(0, rel, rel, true);
        CHECK(mp::flatten(v, 0, world));
        const auto p = mp::world_pos(v, 0);
        CHECK(p && (*p)[0] == world[0] && (*p)[2] == world[2]);
    }
    {   // No parent, at the origin: fixed only with a real last position.
        const float zero[3] = {0.0f, 0.0f, 0.0f};
        auto v = make_movedata(0, zero, zero, false);
        CHECK(!mp::fix_origin(v, 0, nullptr));
        CHECK(!mp::fix_origin(v, 0, zero));
        CHECK(mp::fix_origin(v, 0, world));
        float l[3];
        std::memcpy(l, v.data() + mp::kSamplePos, 12);
        CHECK(l[0] == world[0] && at3(v, mp::kWorldPos) == w3);
        auto w = make_movedata(0, world, world, false);
        CHECK(!mp::fix_origin(w, 0, world));  // a real position stays
        const auto same = w;
        CHECK(!mp::sync_sample(w, 0) && w == same);  // and a message that is right is not touched
    }
    {   // 0.5.162: the played place left behind (a Move a sender before 0.5.162 made itself) or at the origin.
        for (const std::array<float, 3> old : {std::array<float, 3>{world[0] - 40.0f, world[1], world[2]}, zero3}) {
            auto v = make_movedata(0, world, world, false);
            std::memcpy(v.data() + mp::kSamplePos, old.data(), 12);
            CHECK(mp::sync_sample(v, 0) && at3(v, mp::kSamplePos) == w3 && at3(v, mp::kWorldPos) == w3);
        }
        auto h = make_movedata(0, zero3.data(), zero3.data(), false);  // only the played place is real
        std::memcpy(h.data() + mp::kSamplePos, world, 12);
        CHECK(!mp::fix_origin(h, 0, on_horse) && *mp::world_pos(h, 0) == w3);
        CHECK(mp::sync_sample(h, 0) && at3(h, mp::kWorldPos) == w3);
        auto p = make_movedata(0, on_horse, world, true);  // a parent we keep: left alone
        CHECK(!mp::sync_sample(p, 0));
    }
    {   // Too short: untouched.
        std::vector<uint8_t> v(0x40, 0xFF);
        CHECK(!mp::flatten(v, 0, nullptr));
        CHECK(!mp::has_parent(v, 0));
    }
    // 0.5.94: ride-follow reload backoff after reloads that end at the map origin.
    CHECK(mp::follow_reload_gap_ms(0) == 4000 && mp::follow_reload_gap_ms(1) == 4000);
    CHECK(mp::follow_reload_gap_ms(2) == 8000 && mp::follow_reload_gap_ms(3) == 16000);
    CHECK(mp::follow_reload_gap_ms(4) == 32000 && mp::follow_reload_gap_ms(5) == 60000);
    CHECK(mp::follow_reload_gap_ms(6) == 60000 && mp::follow_reload_gap_ms(1000) == 60000);
    CHECK(mp::follow_reload_gap_ms(3, 1000, 5000) == 4000 && mp::follow_reload_gap_ms(9, 1000, 5000) == 5000);
    // 0.5.95: "behind" reloads stop once reloads in this game fail more than they work.
    CHECK(mp::follow_behind_reload_ok(0, 0) && mp::follow_behind_reload_ok(5, 0));
    CHECK(!mp::follow_behind_reload_ok(0, 1) && !mp::follow_behind_reload_ok(1, 1));
    CHECK(mp::follow_behind_reload_ok(2, 1) && !mp::follow_behind_reload_ok(3, 7));
    // 0.5.157: the partner's copy: no try until reloads have worked here.
    CHECK(!mp::follow_behind_reload_proven(0, 0) && !mp::follow_behind_reload_proven(0, 1) && !mp::follow_behind_reload_proven(1, 1));
    CHECK(mp::follow_behind_reload_proven(1, 0) && mp::follow_behind_reload_proven(2, 1));
}
