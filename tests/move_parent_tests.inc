// move_parent.h: a MoveData whose parent the copy cannot use.
// Included from tests.cpp inside its anonymous namespace.

std::vector<uint8_t> make_movedata(size_t base, const float world[3], const float local[3], bool parent) {
    namespace mp = cdmp::move_parent;
    std::vector<uint8_t> v(base + mp::kEnd + 16, 0x33);
    const float q[4] = {0.0f, 0.7071068f, 0.0f, 0.7071068f};
    std::memcpy(v.data() + base + mp::kWorldPos, world, 12);
    std::memcpy(v.data() + base + mp::kWorldRot, q, 16);
    std::memcpy(v.data() + base + mp::kLocalPos, local, 12);
    std::memset(v.data() + base + mp::kParent, parent ? 0x12 : 0xFF, 8);
    return v;
}

void test_move_parent() {
    namespace mp = cdmp::move_parent;
    const float world[3] = {-12414.2f, 350.4f, -14488.5f};
    const float on_horse[3] = {0.0f, 1.6f, -0.2f};
    {   // Rider on a horse that is not here: Path.local = world, no parent, Path.world zero.
        auto v = make_movedata(0x8B, world, on_horse, true);
        CHECK(mp::has_parent(v, 0x8B));
        CHECK(mp::flatten(v, 0x8B, nullptr));
        CHECK(!mp::has_parent(v, 0x8B));
        float l[3], s[3];
        std::memcpy(l, v.data() + 0x8B + mp::kLocalPos, 12);
        std::memcpy(s, v.data() + 0x8B + mp::kLocalScale, 12);
        CHECK(l[0] == world[0] && l[1] == world[1] && l[2] == world[2]);
        CHECK(s[0] == 1.0f && s[2] == 1.0f);
        CHECK(std::memcmp(v.data() + 0x8B + mp::kLocalRot, v.data() + 0x8B + mp::kWorldRot, 16) == 0);
        CHECK(v[0x8B + mp::kPathWorld] == 0 && v[0x8B + mp::kEnd - 1] == 0 && v[0x8B + mp::kEnd] == 0x33);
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
        std::memcpy(l, v.data() + mp::kLocalPos, 12);
        CHECK(l[0] == world[0]);
        auto w = make_movedata(0, world, world, false);
        CHECK(!mp::fix_origin(w, 0, world));  // a real position stays
    }
    {   // Too short: untouched.
        std::vector<uint8_t> v(0x40, 0xFF);
        CHECK(!mp::flatten(v, 0, nullptr));
        CHECK(!mp::has_parent(v, 0));
    }
    CHECK(mp::follow_reload_gap_ms(0) == 4000 && mp::follow_reload_gap_ms(1) == 4000);
    CHECK(mp::follow_reload_gap_ms(2) == 8000 && mp::follow_reload_gap_ms(5) == 60000);
    CHECK(mp::follow_reload_gap_ms(1000) == 60000);
    CHECK(mp::follow_behind_reload_ok(0, 0) && !mp::follow_behind_reload_ok(0, 1));
    CHECK(!mp::follow_behind_reload_ok(1, 1) && mp::follow_behind_reload_ok(2, 1));
    {   // Backport of 4014 0.5.96: mounted enemy copies wait for an action on foot.
        namespace el = cdmp::enemy_load;
        std::vector<bool> keep;
        CHECK(el::ride_filter({false, true}, keep) == el::RideFilter::Wait);
        CHECK(el::ride_filter({true, false}, keep) == el::RideFilter::Load && !keep[0] && keep[1]);
    }
}
