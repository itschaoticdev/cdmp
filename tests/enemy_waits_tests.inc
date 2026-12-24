// enemy_load.h find_waits: what keeps an enemy copy "still loading" (0.5.151).
// Included from tests.cpp inside its anonymous namespace; put_load_transform is in load_transform_tests.inc.

// A load with the scene record at 1000 (its Transform there) and the tie key 46 bytes before the last Transform.
std::vector<uint8_t> waits_load(uint8_t wait, uint32_t tie, uint32_t instance = 0x20000005u, uint32_t player = 0xA010F001u) {
    std::vector<uint8_t> b(4000, 0x55);
    auto put = [&](size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); };
    put_load_transform(b, 1000, 0.0f, 0.0f, 0.0f, false);
    put(1000 - 36, 0xB87C29AEu), put(1000 - 32, instance), put(1000 - 28, 0x233), put(1000 - 24, 0), put(1000 - 20, 0);
    put(1000 - 16, 0), put(1000 - 12, 0), put(1000 - 8, player), put(1000 - 4, wait);
    put_load_transform(b, 3800 - 42, 1.0f, 2.0f, 3.0f, false);
    put_load_transform(b, 3800, -10644.7f, 618.3f, -3825.0f);
    put(3800 - 46, tie);
    return b;
}

void test_enemy_waits() {
    namespace el = cdmp::enemy_load;
    {
        const auto w = el::find_waits(waits_load(1, 0));
        CHECK(w.scene_at == 996 && w.scene && w.tie_at == 3754 && w.tie == 0);
    }
    {
        const auto w = el::find_waits(waits_load(0, 0xB0100223u, 0xFFFFFFFFu, 0));
        CHECK(w.scene_at == 996 && !w.scene && w.tie == 0xB0100223u);
    }
    {   // Not named by a scene instance: another record that only looks like it.
        CHECK(!el::find_waits(waits_load(0, 0, 0x12345678u)).scene_at);
        CHECK(!el::find_waits(waits_load(1, 0, 0x20000005u, 0x12345678u)).scene_at);
    }
    {   // Its identity already taken out: found by the mark alone.
        auto b = waits_load(1, 0, 0);
        std::memset(b.data() + 964, 0, 16);
        CHECK(el::find_waits(b).scene_at == 996 && el::find_waits(b).scene);
    }
    {   // Two places fit: neither is touched.
        auto b = waits_load(1, 0);
        std::copy(b.begin() + 960, b.begin() + 1048, b.begin() + 1960);
        const auto w = el::find_waits(b);
        CHECK(!w.scene_at && !w.scene);
    }
    {   // No Transform where the tie's should be, short and empty loads.
        auto b = waits_load(1, 0xB0100223u);
        b[3800 - 42 + 30] ^= 0xFF;
        CHECK(!el::find_waits(b).tie_at);
        CHECK(!el::find_waits({}).scene_at);
        CHECK(!el::find_waits(std::vector<uint8_t>(80, 0)).tie_at);
    }
    {   // 0.5.152: standing still (wait_default) is not riding, on any layer; the vehicle's lower action is.
        CHECK(!el::enemy_action_rides(0, 0x26107D3Cu, 0) && !el::enemy_action_rides(0x26107D3Cu, 0x0182884Eu, 0));
        CHECK(!el::enemy_action_rides(0, 0x40094A9Cu, 0x26107D3Cu));  // a bandit loaded sitting (18:46:34.738)
        CHECK(el::enemy_action_rides(0, 0x26107D3Cu, 0x25DC7FB9u));
    }
    {   // Real loads, when given (CDMP_LOADS_DIR, not in the repository): the record is in every one.
        char dir[260] = {};
        if (GetEnvironmentVariableA("CDMP_LOADS_DIR", dir, sizeof dir)) {
            int n = 0, scenes = 0;
            for (const auto& f : std::filesystem::directory_iterator(dir)) {
                std::ifstream in(f.path(), std::ios::binary);
                const std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), {});
                const auto w = el::find_waits(b);
                CHECK(w.scene_at && w.tie_at && !w.tie);
                ++n, scenes += w.scene;
            }
            std::printf("real loads: %d, waiting for a scene: %d\n", n, scenes);
        }
    }
}
