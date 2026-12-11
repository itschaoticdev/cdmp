// quick_chat.h: ready-made messages and pings (0.5.69).
// Included from tests.cpp inside its anonymous namespace.

void test_quick_chat() {
    namespace qc = cdmp::quick_chat;
    {
        qc::Msg m;
        m.kind = qc::Kind::Message;
        m.id = 2;
        const auto b = qc::encode(m);
        CHECK(b.size() == qc::kSize);
        const auto d = qc::decode(b);
        CHECK(d && d->kind == qc::Kind::Message && d->id == 2);
        CHECK(std::string(qc::kMessages[d->id]) == "Help!");
    }
    {
        qc::Msg m;
        m.kind = qc::Kind::Ping;
        m.pos = {-7844.9f, 661.3f, -825.8f};
        const auto d = qc::decode(qc::encode(m));
        CHECK(d && d->kind == qc::Kind::Ping && d->pos.x == m.pos.x && d->pos.z == m.pos.z);
    }
    {   // bad: unknown message, unknown kind, short, NaN / map-origin / out-of-world ping
        qc::Msg m;
        m.id = qc::kMessageCount;
        CHECK(!qc::decode(qc::encode(m)));
        auto b = qc::encode(qc::Msg{});
        b[0] = 7;
        CHECK(!qc::decode(b));
        CHECK(!qc::decode(std::vector<uint8_t>(3, 0)));
        qc::Msg p;
        p.kind = qc::Kind::Ping;
        p.pos = {std::nanf(""), 0.0f, 5.0f};
        CHECK(!qc::decode(qc::encode(p)));
        p.pos = {0.2f, 10.0f, 0.3f};
        CHECK(!qc::decode(qc::encode(p)));
        p.pos = {2.0e6f, 10.0f, 5.0f};
        CHECK(!qc::decode(qc::encode(p)));
    }
}
