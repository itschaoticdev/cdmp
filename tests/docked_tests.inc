// enemy_load.h find_docked / find_docked_leftover: the objects an enemy holds (0.5.159).
// Included from tests.cpp inside its anonymous namespace.

// ... 01 | 23 zeros | 03 04 FF FF FF FF | n | n x (key + extra) | 24 zeros | FF FF ...
std::vector<uint8_t> docked_load(std::vector<uint32_t> keys, size_t extra, uint8_t fill = 0) {
    std::vector<uint8_t> b(300, 0x55);
    auto put = [&](uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); };
    b.push_back(1), b.insert(b.end(), 23, 0);
    b.insert(b.end(), {0x03, 0x04, 0xFF, 0xFF, 0xFF, 0xFF});
    put(static_cast<uint32_t>(keys.size()));
    for (const uint32_t k : keys) put(k), b.insert(b.end(), extra, fill);
    b.insert(b.end(), 24, 0), b.insert(b.end(), {0xFF, 0xFF, 0, 0, 0, 0});
    b.insert(b.end(), 200, 0x55);
    return b;
}

void test_docked() {
    namespace el = cdmp::enemy_load;
    const auto empty = docked_load({}, 0);
    CHECK(!el::find_docked(empty).at && !el::find_docked_leftover(empty));
    for (const size_t extra : {size_t{16}, size_t{0}}) {      // 4090's entries, and 2976's
        for (const uint8_t fill : {uint8_t{0}, uint8_t{0x7C}}) {
            for (size_t n = 1; n <= 8; ++n) {
                std::vector<uint32_t> keys;
                for (size_t i = 0; i < n; ++i) keys.push_back(0xB0101400u + static_cast<uint32_t>(i));
                auto b = docked_load(keys, extra, fill);
                const auto d = el::find_docked(b);
                CHECK(d.at == 330 && d.entry == 4 + extra && d.keys == keys);
                if (!d.at) continue;
                el::erase_docked(b, d);
                CHECK(b == empty);
            }
        }
    }
    {   // Not a list we can read whole: too many, cut short, another size of entry. Left alone.
        CHECK(!el::find_docked(docked_load(std::vector<uint32_t>(9, 0xB0101400u), 16)).at);
        CHECK(!el::find_docked(docked_load({0xB0101400u}, 9, 0x7C)).at);
        auto b = docked_load({0xB0101400u}, 16);
        b.resize(350);
        CHECK(!el::find_docked(b).at && !el::find_docked({}).at && !el::find_docked_leftover({}));
    }
    {   // What a host before 0.5.159 sends: the key gone, its 16 bytes still there.
        auto b = empty;
        b.insert(b.begin() + 334, 16, 0);
        const size_t at = el::find_docked_leftover(b);
        CHECK(at == 334 && !el::find_docked(b).at);
        b.erase(b.begin() + static_cast<ptrdiff_t>(at), b.begin() + static_cast<ptrdiff_t>(at + el::kDockedLeftover));
        CHECK(b == empty);
    }
    {   // Real loads (CDMP_LOADS_DIR, not in the repository): the ones the game refused have leftovers, the others none.
        char dir[260] = {};
        if (GetEnvironmentVariableA("CDMP_LOADS_DIR", dir, sizeof dir)) {
            int refused = 0, fixed = 0, held = 0;
            for (const auto& f : std::filesystem::directory_iterator(dir)) {
                std::ifstream in(f.path(), std::ios::binary);
                std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), {});
                const bool bad = f.path().filename().string().find("could_not_unpack") != std::string::npos;
                const size_t at = el::find_docked_leftover(b);
                CHECK((at != 0) == bad);
                refused += bad;
                if (at) {
                    b.erase(b.begin() + static_cast<ptrdiff_t>(at),
                            b.begin() + static_cast<ptrdiff_t>(at + el::kDockedLeftover));
                    CHECK(!el::find_docked_leftover(b));
                    ++fixed;
                }
                if (const auto d = el::find_docked(b); d.at) {
                    CHECK(d.entry == 20 && d.keys.size() == 1);
                    el::erase_docked(b, d);
                    CHECK(!el::find_docked(b).at && !el::find_docked_leftover(b));
                    ++held;
                }
                CHECK(el::parse_tail(b).has_value() && el::last_transform(b).has_value());
            }
            std::printf("real loads refused: %d, put right: %d, with an object still in: %d\n", refused, fixed, held);
        }
    }
}
