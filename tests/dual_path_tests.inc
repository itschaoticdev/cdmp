// the relay and Steam side by side (common/dual_path.h)

namespace dual_path_test {
using namespace cdmp::net;

struct Net {  // two players, two roads, one clock
    struct Msg { uint32_t at; PeerAddr from; std::vector<uint8_t> b; };
    uint32_t now = 1000;
    int relay_ms = 200, steam_ms = 40;     // there and back
    bool steam_up = true, relay_up = true;
    std::deque<Msg> relay[2], steam[2];    // waiting for player i
    int steam_sent = 0, relay_sent = 0;
};

struct Relay final : Transport {
    Net& n; int me;
    Relay(Net& net, int i) : n(net), me(i) {}
    bool send(const PeerAddr& to, std::span<const uint8_t> d) override {
        CHECK(to.kind == PeerAddr::Kind::Relay);
        ++n.relay_sent;
        if (n.relay_up) n.relay[1 - me].push_back({n.now + static_cast<uint32_t>(n.relay_ms / 2),
                                                   me == 0 ? PeerAddr::relay() : PeerAddr::relay_slot(1), {d.begin(), d.end()}});
        return true;
    }
    static std::optional<size_t> take(Net& n, std::deque<Net::Msg>& q, PeerAddr& from, std::span<uint8_t> buf) {
        if (q.empty() || static_cast<int32_t>(n.now - q.front().at) < 0) return std::nullopt;
        const auto m = q.front();
        q.pop_front();
        std::copy(m.b.begin(), m.b.end(), buf.begin());
        from = m.from;
        return m.b.size();
    }
    std::optional<size_t> recv(PeerAddr& from, std::span<uint8_t> buf, int) override { return take(n, n.relay[me], from, buf); }
    std::string status() const override { return "relay"; }
};

struct SteamLink final : Transport {
    Net& n; int me;
    SteamLink(Net& net, int i) : n(net), me(i) {}
    bool send(const PeerAddr& to, std::span<const uint8_t> d) override {
        CHECK(to == PeerAddr::steam(static_cast<uint64_t>(101 - me)));
        ++n.steam_sent;
        if (n.steam_up) n.steam[1 - me].push_back({n.now + static_cast<uint32_t>(n.steam_ms / 2),
                                                   PeerAddr::steam(static_cast<uint64_t>(100 + me)), {d.begin(), d.end()}});
        return true;
    }
    std::optional<size_t> recv(PeerAddr& from, std::span<uint8_t> buf, int) override { return Relay::take(n, n.steam[me], from, buf); }
    std::string status() const override { return "steam"; }
};

struct Pair {
    Net n;
    uint64_t peer[2] = {0, 0};
    std::unique_ptr<DualPath> p[2];
    std::vector<uint8_t> got[2];
    PeerAddr from[2];
    explicit Pair(bool second_has_it = true) {
        for (int i = 0; i < 2; ++i) {
            DualPath::Steam s{std::make_unique<SteamLink>(n, i),
                              [i, second_has_it] { return i == 1 && !second_has_it ? uint64_t{0} : static_cast<uint64_t>(100 + i); },
                              [this, i](uint64_t id) { peer[i] = id; }};
            p[i] = std::make_unique<DualPath>(std::make_unique<Relay>(n, i), std::move(s), [this] { return n.now; });
        }
    }
    void run(uint32_t ms) {
        std::vector<uint8_t> buf(1200);
        for (const uint32_t end = n.now + ms; n.now < end; n.now += 5) {
            for (int i = 0; i < 2; ++i) {
                p[i]->poll(n.now);
                PeerAddr a;
                while (const auto k = p[i]->recv(a, buf, 0)) {
                    got[i].assign(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(*k));
                    from[i] = a;
                }
            }
        }
    }
};
const std::vector<uint8_t> kData = {1, 2, 3, 4, 5, 6, 7, 8};
}  // namespace dual_path_test

void test_dual_path_picks_the_faster() {
    using namespace dual_path_test;
    Pair w;
    w.run(500);
    CHECK(!w.p[0]->on_steam());  // the relay carries the game while Steam is being timed
    w.run(12000);
    CHECK(w.p[0]->on_steam() && w.p[1]->on_steam());
    CHECK(w.peer[0] == 101 && w.peer[1] == 100);
    const auto c = w.p[0]->take_change();
    CHECK(c && c->steam && !c->lost && c->steam_ms < 60 && c->relay_ms > 190);
    CHECK(!w.p[0]->take_change());
    // Game data goes over Steam and arrives as if from the relay, both ways; ours never reaches the session.
    const int relayed = w.n.relay_sent;
    CHECK(w.got[0].empty() && w.got[1].empty());
    CHECK(w.p[0]->send(PeerAddr::relay_slot(1), kData) && w.p[1]->send(PeerAddr::relay(), kData));
    CHECK(w.n.relay_sent == relayed);
    w.run(100);
    CHECK(w.got[0] == kData && w.from[0] == PeerAddr::relay_slot(1));
    CHECK(w.got[1] == kData && w.from[1] == PeerAddr::relay());

    Pair slow;  // the relay is the better road: stays there
    slow.n.relay_ms = 40;
    slow.n.steam_ms = 45;
    slow.run(30000);
    CHECK(!slow.p[0]->on_steam() && !slow.p[1]->on_steam() && slow.p[0]->introduced());
    slow.n.steam_ms = 35;  // a hair faster is not worth a change
    slow.run(30000);
    CHECK(!slow.p[0]->on_steam());
}

void test_dual_path_falls_back() {
    using namespace dual_path_test;
    Pair w;
    w.run(12000);
    CHECK(w.p[0]->on_steam());
    w.p[0]->take_change();
    w.n.steam_up = false;
    w.run(2500);
    CHECK(!w.p[0]->on_steam() && !w.p[1]->on_steam());
    const auto c = w.p[0]->take_change();
    CHECK(c && !c->steam && c->lost);
    w.p[0]->send(PeerAddr::relay_slot(1), kData);
    w.run(200);
    CHECK(w.got[1] == kData);
    w.n.steam_up = true;  // back after the rest, not at once
    w.run(20000);
    CHECK(!w.p[0]->on_steam());
    w.run(30000);
    CHECK(w.p[0]->on_steam());
    w.n.relay_up = false;  // the relay dies while on Steam: the game goes on
    w.run(20000);
    CHECK(w.p[0]->on_steam() && w.p[0]->ready());

    Pair r;  // Steam becomes the slower one
    r.run(12000);
    CHECK(r.p[0]->on_steam());
    r.n.steam_ms = 400;
    r.run(25000);
    CHECK(!r.p[0]->on_steam());
}

void test_dual_path_only_the_room_introduces() {
    using namespace dual_path_test;
    Pair w(/*second_has_it=*/false);  // they have not ticked it: the relay as always, nothing over Steam
    w.run(20000);
    CHECK(!w.p[0]->introduced() && !w.p[0]->on_steam() && w.n.steam_sent == 0);
    w.p[0]->send(PeerAddr::relay_slot(1), kData);
    w.run(200);
    CHECK(w.got[1] == kData);

    Pair f;
    f.run(12000);
    CHECK(f.p[0]->on_steam());
    f.p[0]->forget_peer();  // removed: what they still send over Steam goes nowhere
    CHECK(f.peer[0] == 0 && !f.p[0]->on_steam());
    f.n.relay_up = false;
    f.n.relay[0].clear();
    f.got[0].clear();
    f.p[1]->send(PeerAddr::relay(), kData);
    f.run(200);
    CHECK(f.got[0].empty() && !f.p[0]->introduced());

    // Our frames are not anybody else's, and theirs are not ours.
    const uint32_t m = DualPath::kMagic;
    CHECK(m != cdmp::proto::kMagic && m != cdmp::party::kMagic);
}
