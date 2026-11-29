// character_no.h: giving the other player's copy its own character number.
// Included from tests.cpp inside its anonymous namespace.

// A user record whose number sits at `at` and at+0x2C, and a body that embeds it at 300.
std::pair<std::vector<uint8_t>, std::vector<uint8_t>> make_char_packets(size_t at, uint64_t no) {
    std::vector<uint8_t> user(600), body(9000, 0x33);
    for (size_t i = 0; i < user.size(); ++i) user[i] = static_cast<uint8_t>(i * 7 + 1);
    std::memcpy(user.data() + at, &no, 8);
    std::memcpy(user.data() + at + 0x2C, &no, 8);
    std::memcpy(body.data() + 300, user.data(), user.size());
    return {user, body};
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
}
