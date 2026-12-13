// key_context.h: where a key sits in a load packet (0.5.91 diagnostic).
// Included from tests.cpp inside its anonymous namespace.

void test_key_context() {
    namespace kc = cdmp::key_context;
    const uint32_t key = 0xA0100001;
    std::vector<uint8_t> v = {0x10, 0x11, 0x12, 0x01, 0x00, 0x10, 0xA0, 0x20, 0x21,   // key at 3
                              0x01, 0x00, 0x10, 0xA0};                               // key at 9, at the end
    const auto hits = kc::find(v, key, 2, 2);
    CHECK(hits.size() == 2);
    CHECK(hits[0].offset == 3 && hits[0].around == "1112|2021");
    CHECK(hits[1].offset == 9 && hits[1].around == "2021|");           // nothing after it
    std::vector<uint8_t> start = {0x01, 0x00, 0x10, 0xA0, 0xFF};
    CHECK(kc::find(start, key, 8, 4).at(0).around == "|FF");            // nothing before it
    CHECK(kc::find(std::vector<uint8_t>{1, 2, 3}, key).empty());
    // Same walk as replace_u32: overlapping matches are not counted twice.
    std::vector<uint8_t> rep = {0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01};
    CHECK(kc::find(rep, 0x01010101u, 0, 0).size() == 1);
    // Lines of at most per_line entries.
    std::vector<kc::Hit> many;
    for (size_t i = 0; i < 25; ++i) many.push_back({i * 16, "AA|BB"});
    const auto ls = kc::lines(many, 12);
    CHECK(ls.size() == 3);
    CHECK(ls[0].rfind("+0x0 AA|BB, +0x10 AA|BB", 0) == 0);
    CHECK(ls[2] == "+0x180 AA|BB");
    CHECK(kc::find(std::vector<uint8_t>(4000, 0), 0u, 8, 4, 50).size() == 50);   // capped
}
