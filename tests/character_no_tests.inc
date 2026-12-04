// character_no.h: giving the other player's copy its own character number.
// Included from tests.cpp inside its anonymous namespace.

// A user record whose number sits at `at` and after a name of `name_len`
// letters (length u32 at at+0x14, second copy at at+0x22+2n), and a body that
// embeds it at 300. name_len 5 = the old fixed +0x2C.
std::pair<std::vector<uint8_t>, std::vector<uint8_t>> make_char_packets(size_t at, uint64_t no, uint32_t name_len = 5) {
    std::vector<uint8_t> user(600), body(9000, 0x33);
    for (size_t i = 0; i < user.size(); ++i) user[i] = static_cast<uint8_t>(i * 7 + 1);
    std::memcpy(user.data() + at, &no, 8);
    std::memcpy(user.data() + at + 0x14, &name_len, 4);
    std::memcpy(user.data() + at + 0x22 + 2 * name_len, &no, 8);
    std::memcpy(body.data() + 300, user.data(), user.size());
    return {user, body};
}

std::vector<uint8_t> from_hex(const char* h) {
    std::vector<uint8_t> v;
    for (size_t i = 0; h[i] && h[i + 1]; i += 2) {
        auto nib = [](char c) { return static_cast<uint8_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10); };
        v.push_back(static_cast<uint8_t>(nib(h[i]) << 4 | nib(h[i + 1])));
    }
    return v;
}

uint64_t at64(const std::vector<uint8_t>& v, size_t at) {
    uint64_t x;
    std::memcpy(&x, v.data() + at, 8);
    return x;
}

void test_character_no() {
    namespace cn = cdmp::character_no;
    {   // 2976..3840 saves so far: the sentinel at +0x17/+0x43.
        auto [u, b] = make_char_packets(0x17, cn::kClassic);
        cn::Found f;
        CHECK(cn::patch(u, b, &f));
        CHECK(f.user_at == 0x17 && f.body_base == 300 && f.value == cn::kClassic);
        CHECK(at64(u, 0x17) == cn::kPuppet && at64(u, 0x43) == cn::kPuppet);
        CHECK(at64(b, 300 + 0x17) == cn::kPuppet && at64(b, 300 + 0x43) == cn::kPuppet);
    }
    {   // Another value at the same place (another save / character).
        auto [u, b] = make_char_packets(0x17, 0x7FFFFFFFFFFFFFFE);
        cn::Found f;
        CHECK(cn::patch(u, b, &f) && f.user_at == 0x17 && f.value == 0x7FFFFFFFFFFFFFFE);
        CHECK(at64(u, 0x43) == cn::kPuppet && at64(b, 300 + 0x43) == cn::kPuppet);
    }
    {   // A field added in front: both copies moved by 4.
        auto [u, b] = make_char_packets(0x1B, cn::kClassic);
        cn::Found f;
        CHECK(cn::patch(u, b, &f) && f.user_at == 0x1B && f.body_base == 300);
        CHECK(at64(u, 0x1B) == cn::kPuppet && at64(b, 300 + 0x1B + 0x2C) == cn::kPuppet);
    }
    {   // Not there at all: untouched, and the description says what was found.
        auto [u, b] = make_char_packets(0x17, 0x1122334455667788);
        const auto before_u = u, before_b = b;
        CHECK(!cn::patch(u, b));
        CHECK(u == before_u && b == before_b);
        const std::string d = cn::describe(u, b);
        CHECK(d.find("+0x17=1122334455667788") != std::string::npos);
        CHECK(d.find("body copy at 300") != std::string::npos);
    }
    {   // The body lost its copy: refused (patching only one packet mixes equipment).
        auto [u, b] = make_char_packets(0x17, cn::kClassic);
        std::fill(b.begin(), b.end(), uint8_t{0x33});
        CHECK(!cn::patch(u, b));
        CHECK(cn::describe(u, b).find("body copy NOT found") != std::string::npos);
    }
    {   // Only one of the two copies holds the number: refused.
        auto [u, b] = make_char_packets(0x17, cn::kClassic);
        const uint64_t other = 5;
        std::memcpy(u.data() + 0x43, &other, 8);
        std::memcpy(b.data() + 300 + 0x43, &other, 8);
        CHECK(!cn::patch(u, b));
    }
    {   // Already a copy's number (our own puppet echoed back): refused.
        auto [u, b] = make_char_packets(0x17, cn::kPuppet);
        CHECK(!cn::patch(u, b));
    }
    for (uint32_t n : {1u, 3u, 4u, 5u, 12u, 30u}) {   // the second copy follows the name (12-04)
        auto [u, b] = make_char_packets(0x17, cn::kClassic, n);
        cn::Found f;
        const size_t second = 0x17 + 0x22 + 2 * n;
        CHECK(cn::patch(u, b, &f) && f.user_at == 0x17 && f.second_at == second && f.body_base == 300);
        CHECK(at64(u, 0x17) == cn::kPuppet && at64(u, second) == cn::kPuppet);
        CHECK(at64(b, 300 + 0x17) == cn::kPuppet && at64(b, 300 + second) == cn::kPuppet);
    }
    {   // The real user record that failed on 0.5.14 (4-letter Arabic name, nasooor141 + 67uli),
        // with a body that embeds it after other data.
        std::vector<uint8_t> u = from_hex(
            "09000001F0109000000000042B0101F010A001F0109000FFFFFFFFFFFFFF7F01F010900100000040420F00"
            "04000000430644064A06410600000000000000000013FFFFFFFFFFFFFF7F01");
        u.resize(200, 0x5A);
        std::vector<uint8_t> b(4000, 0x11);
        std::memcpy(b.data() + 777, u.data(), u.size());
        const std::string d = cn::describe(u, b);
        CHECK(d.find("name length 4, second copy at +0x41") != std::string::npos);
        cn::Found f;
        CHECK(cn::patch(u, b, &f) && f.user_at == 0x17 && f.second_at == 0x41 && f.body_base == 777);
        CHECK(at64(u, 0x41) == cn::kPuppet && at64(b, 777 + 0x41) == cn::kPuppet);
        CHECK(at64(u, 0x43) != cn::kPuppet);   // the old fixed place is name/padding here: untouched
    }
    {   // A wrong name length: falls back to the next place the number occurs.
        auto [u, b] = make_char_packets(0x17, cn::kClassic, 4);
        const uint32_t bogus = 0x1000;
        std::memcpy(u.data() + 0x17 + 0x14, &bogus, 4);
        std::memcpy(b.data() + 300 + 0x17 + 0x14, &bogus, 4);
        cn::Found f;
        CHECK(cn::patch(u, b, &f) && f.second_at == 0x41);
    }
}
