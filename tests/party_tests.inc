// Rooms of more than two (common/party.h): real RelayCore and ClientSessions, a virtual clock and a lossy network.

namespace party_sim {
namespace r = net::relay;

struct Player {
    std::string name;
    net::Endpoint ep;
    bool host = false;
    bool knows_party = true;  // false = an older build: plain datagrams to the host only
    uint8_t slot = r::kNoSlot;
    uint64_t token = 0;
    uint32_t next_join = 0;
    bool on = true;
    std::unique_ptr<party::Party> party;
    std::array<std::unique_ptr<ClientSession>, party::kSlots> with;
    // Per partner: what arrived.
    std::array<std::vector<uint32_t>, party::kSlots> reliable;
    std::array<uint32_t, party::kSlots> moves{}, wrong{};
    std::array<uint32_t, party::kSlots> epochs{};
    uint64_t frames = 0;
};

struct Room {
    r::RelayCore core{1, 2};
    net::RoomId id{1, 2, 3, 4, 5, 6, 7, 8};
    uint8_t max_guests = 2;
    uint32_t now = 1;
    int loss = 0;  // percent, each way
    std::string banned;
    std::mt19937 rng{7};
    std::vector<std::unique_ptr<Player>> players;
    struct Fly {
        uint32_t at;
        bool to_relay;
        net::Endpoint ep;
        std::vector<uint8_t> bytes;
    };
    std::vector<Fly> air;

    void post(bool to_relay, const net::Endpoint& ep, std::vector<uint8_t> bytes) {
        if (loss && static_cast<int>(rng() % 100) < loss) return;
        air.push_back({now + 20 + static_cast<uint32_t>(rng() % 15), to_relay, ep, std::move(bytes)});
    }
    void to_room(Player& p, uint8_t target, std::span<const uint8_t> bytes) {
        std::vector<uint8_t> body{target};
        body.insert(body.end(), bytes.begin(), bytes.end());
        ++p.frames;
        post(true, p.ep, r::encode(r::Type::Data, id, body, r::kVersionRooms));
    }

    Player& add(const char* name, bool host, bool knows_party = true) {
        auto p = std::make_unique<Player>();
        p->name = name;
        p->host = host;
        p->knows_party = knows_party;
        p->ep.ip = 0x0100007F + (static_cast<uint32_t>(players.size() + 1) << 24);
        p->ep.port = static_cast<uint16_t>(5000 + players.size());
        Player* raw = p.get();
        start(*raw);
        players.push_back(std::move(p));
        return *raw;
    }
    // A fresh process: new party id, new sessions.
    void start(Player& p) {
        for (auto& s : p.with) s.reset();
        p.slot = r::kNoSlot;
        p.token = 0;
        p.next_join = now;
        p.party.reset();
        if (p.knows_party) {
            p.party = std::make_unique<party::Party>(
                p.host, max_guests, static_cast<uint32_t>(rng() | 1u),
                [this, &p](uint8_t slot, std::span<const uint8_t> f) { to_room(p, slot, f); },
                [this, &p](uint8_t slot, std::span<const uint8_t> d) {
                    if (p.with[slot]) p.with[slot]->on_datagram(d, now);
                });
        } else {
            open(p, party::kHost);
        }
    }
    void open(Player& p, uint8_t slot) {
        const bool greets = !p.host && (slot == party::kHost || party::Party::we_greet(p.party->own_slot(), slot));
        p.with[slot] = std::make_unique<ClientSession>(
            p.name, 1,
            [this, &p, slot](const std::vector<uint8_t>& b) {
                if (p.party) {
                    p.party->send(slot, b, now);
                } else {
                    to_room(p, party::kHost, b);
                }
            },
            ClientSession::EventFn{}, greets ? ClientSession::Role::Initiator : ClientSession::Role::Responder);
        if (p.host && !banned.empty()) {
            RefuseList list;
            list = parse_refuse_list(banned);
            p.with[slot]->set_refuse_list(list);
        }
        p.with[slot]->set_game_handlers(
            [&p, slot](const proto::GameEvent& e, uint32_t) {
                // Byte 0 = the sender's initial: nothing may ever come under another player's slot.
                ++p.moves[slot];
                if (p.with[slot]->peer_name().empty() || e.payload[0] != static_cast<uint8_t>(p.with[slot]->peer_name()[0])) ++p.wrong[slot];
            },
            [&p, slot](const ReliableChannel::Message& m, uint32_t) {
                uint32_t n = 0;
                std::memcpy(&n, m.bytes.data(), 4);
                p.reliable[slot].push_back(n);
                if (m.bytes[4] != static_cast<uint8_t>(p.with[slot]->peer_name()[0])) ++p.wrong[slot];
            });
    }
    Player* at(const net::Endpoint& ep) {
        for (auto& p : players) {
            if (p->ep == ep) return p.get();
        }
        return nullptr;
    }
    void arrive(Player& p, std::span<const uint8_t> bytes) {
        const auto f = r::decode(bytes);
        if (!f || !p.on) return;
        if (f->type == r::Type::JoinAck) {
            const auto a = r::parse_join_ack_v2(f->body);
            if (!a || a->status != r::Status::Ok) return;
            p.slot = a->slot;
            if (p.token != a->token) p.next_join = now;
            p.token = a->token;
        } else if (f->type == r::Type::Peer) {
            const auto c = r::parse_peer_v2(f->body);
            if (c && !c->present && p.party && (p.host || c->slot == party::kHost)) p.party->on_left(c->slot);
        } else if (f->type == r::Type::Forward && !f->body.empty()) {
            const auto inner = f->body.subspan(1);
            if (p.party) {
                p.party->on_frame(f->body[0], inner, now);
            } else if (p.with[party::kHost]) {
                p.with[party::kHost]->on_datagram(inner, now);
            }
        }
    }
    void leave(Player& p) {
        post(true, p.ep, r::encode(r::Type::Leave, id, {}, r::kVersionRooms));
        p.on = false;
    }
    void step(uint32_t ms) {
        now += ms;
        std::vector<Fly> due;
        for (size_t i = 0; i < air.size();) {
            if (static_cast<int32_t>(now - air[i].at) >= 0) {
                due.push_back(std::move(air[i]));
                air[i] = std::move(air.back());
                air.pop_back();
            } else {
                ++i;
            }
        }
        std::vector<r::RelayCore::Out> out;
        for (auto& d : due) {
            if (d.to_relay) {
                core.on_datagram(d.ep, d.bytes, now, out);
            } else if (auto* p = at(d.ep)) {
                arrive(*p, d.bytes);
            }
        }
        core.expire(now, out);
        for (auto& o : out) post(false, o.to, std::move(o.bytes));
        for (auto& up : players) {
            Player& p = *up;
            if (!p.on) continue;
            if (static_cast<int32_t>(now - p.next_join) >= 0) {
                p.next_join = now + (p.slot == r::kNoSlot ? 500 : 5000);
                post(true, p.ep, r::encode_join_v2(id, p.host ? r::Role::Host : r::Role::Guest, max_guests, p.token));
            }
            if (p.slot == r::kNoSlot) continue;
            if (p.party) {
                for (const auto& c : p.party->take_changes()) {
                    if (c.joined) {
                        open(p, c.slot);
                    } else {
                        p.with[c.slot].reset();
                    }
                }
            }
            for (auto& s : p.with) {
                if (s) s->tick(now);
            }
            if (p.party && p.host) {
                for (uint8_t i = 1; i < party::kSlots; ++i) {
                    if (!p.with[i]) continue;
                    if (p.with[i]->stats().refused) {
                        p.party->block(i);
                    } else {
                        p.party->note_session(i, p.with[i]->state() == ClientSession::State::Connected, now);
                    }
                }
            }
            if (p.party) p.party->tick(now);
        }
    }
    void run(uint32_t ms, uint32_t each = 5) {
        for (uint32_t t = 0; t < ms; t += each) step(each);
    }
    static bool up(const Player& a, const Player& b) {
        return b.slot < party::kSlots && a.with[b.slot] && a.with[b.slot]->state() == ClientSession::State::Connected &&
               a.with[b.slot]->peer_name() == b.name;
    }
    static bool linked(const Player& a, const Player& b) { return up(a, b) && up(b, a); }

    // What a player sends each friend in a busy fight: 25 states, 30 moves of 518 B, 10 small actions a second,
    // and from the host 15 Hz for three enemies. Above the busiest 30 s average seen in real logs (103 packets/s).
    void play(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 5) {
            for (auto& up : players) {
                Player& p = *up;
                if (!p.on) continue;
                auto event = [&](ClientSession& s, proto::EventKind k, size_t n) {
                    proto::GameEvent e;
                    e.kind = k;
                    e.payload.assign(n, static_cast<uint8_t>(p.name[0]));
                    s.send_event(std::move(e), now);
                };
                for (auto& s : p.with) {
                    if (!s) continue;
                    if (now % 40 < 5) s->send_local_state(proto::PlayerState{}, now);
                    if (now % 33 < 5) event(*s, proto::EventKind::Move, 518);
                    if (now % 100 < 5) event(*s, proto::EventKind::Rotate, 176);
                    if (p.host && now % 66 < 5) {
                        for (int i = 0; i < 3; ++i) event(*s, proto::EventKind::EnemyPos, 40);
                    }
                }
            }
            step(5);
        }
    }
    void say(Player& from, uint8_t to, uint32_t n, size_t size = 300) {
        std::vector<uint8_t> b(size, static_cast<uint8_t>(from.name[0]));
        std::memcpy(b.data(), &n, 4);
        CHECK(from.with[to] && from.with[to]->send_reliable(proto::RelKind::Chat, b, now));
    }
};

bool in_order(const std::vector<uint32_t>& v, uint32_t n) {
    if (v.size() != n) return false;
    for (uint32_t i = 0; i < n; ++i) {
        if (v[i] != i) return false;
    }
    return true;
}
}  // namespace party_sim

void test_party_frames() {
    std::vector<std::pair<uint8_t, std::vector<uint8_t>>> sent;
    int got = 0;
    party::Party host(true, 2, 9, [&](uint8_t s, std::span<const uint8_t> f) { sent.push_back({s, {f.begin(), f.end()}}); },
                      [&](uint8_t, std::span<const uint8_t>) { ++got; });
    // Random and cut-off frames, from every slot, do nothing bad.
    std::mt19937 rng(3);
    for (int i = 0; i < 20000; ++i) {
        std::vector<uint8_t> f = {0x43, 0x44, 0x50, 0x59, 1, static_cast<uint8_t>(rng() % 5)};
        for (size_t n = rng() % 40; n > 0; --n) f.push_back(static_cast<uint8_t>(rng() % 4));
        f.resize(rng() % (f.size() + 1));
        host.on_frame(static_cast<uint8_t>(rng() % 6), f, 1000 + i);
        host.tick(1000 + i);
    }
    CHECK(host.stats().malformed > 0);
    for (const auto& [slot, f] : sent) CHECK(slot >= 1 && slot < party::kSlots && f.size() <= party::kMaxFrame);
    party::Party guest(false, 1, 5, [](uint8_t, std::span<const uint8_t>) {}, [](uint8_t, std::span<const uint8_t>) {});
    CHECK(guest.reachable(0) && !guest.reachable(1) && guest.take_changes().size() == 1);
    // Rosters: u32 our id | u32 host id | u32 serial | u8 our slot | u8 n | n x (slot, u32 join).
    auto roster = [&](uint8_t id, uint8_t host_id, uint8_t serial, uint8_t slot, std::vector<uint8_t> rest) {
        std::vector<uint8_t> f = {0x43, 0x44, 0x50, 0x59, 1, 2, id, 0, 0, 0, host_id, 0, 0, 0, serial, 0, 0, 0, slot};
        f.insert(f.end(), rest.begin(), rest.end());
        guest.on_frame(0, f, 1);
    };
    roster(5, 9, 1, 0, {0});                                      // our slot = the host's
    roster(5, 9, 1, 2, {1, 0, 7, 0, 0, 0});                       // the host listed as a guest
    roster(5, 9, 1, 2, {2, 1, 7, 0, 0, 0, 1, 8, 0, 0, 0});        // a slot twice
    roster(5, 9, 1, 2, {2, 1, 7, 0, 0, 0});                       // cut off
    roster(5, 9, 1, 2, {1, 2, 7, 0, 0, 0});                       // ourselves
    CHECK(guest.stats().malformed == 5);
    roster(6, 9, 1, 2, {1, 1, 7, 0, 0, 0});                       // for whoever had our place before
    CHECK(guest.own_slot() == net::relay::kNoSlot && guest.take_changes().empty());
    roster(5, 9, 5, 2, {1, 1, 7, 0, 0, 0});
    CHECK(guest.own_slot() == 2 && guest.reachable(1) && guest.take_changes().size() == 1);
    roster(5, 9, 4, 2, {0});                                      // an older one, late: ignored
    CHECK(guest.reachable(1) && guest.take_changes().empty());
    roster(5, 9, 6, 2, {1, 1, 8, 0, 0, 0});                       // someone else in slot 1
    CHECK(guest.take_changes().size() == 2 && guest.reachable(1));
    guest.on_left(3);                                             // another guest left: the roster's business
    CHECK(guest.reachable(1) && guest.own_slot() == 2);
    roster(5, 4, 1, 2, {0});                                      // a new host starts its serials again
    CHECK(!guest.reachable(1));
    guest.on_left(0);
    CHECK(guest.own_slot() == net::relay::kNoSlot && guest.reachable(0));
    const std::vector<uint8_t> too_big(proto::kMaxPacketSize + 1, 1);
    CHECK(!guest.send(0, too_big, 1) && !guest.send(1, std::vector<uint8_t>{1}, 1));
}

void test_party_room_of_three() {
    using namespace party_sim;
    for (int loss : {0, 5, 15}) {
        Room room;
        room.loss = loss;
        Player& h = room.add("Host", true);
        Player& a = room.add("Anna", false);
        room.run(6000);
        CHECK(Room::linked(h, a));
        Player& b = room.add("Ben", false);
        room.run(12000);
        CHECK(Room::linked(h, a) && Room::linked(h, b) && Room::linked(a, b));
        const uint32_t epoch_ha = h.with[a.slot]->epoch();

        // Every pair, both ways, reliable: complete and in order, also with a big one between.
        const auto everyone = {&h, &a, &b};
        for (uint32_t n = 0; n < 30; ++n) {
            for (Player* p : everyone) {
                for (Player* q : everyone) {
                    if (p != q) room.say(*p, q->slot, n, n == 10 ? 60000 : 300);
                }
            }
            room.run(50);
        }
        // A busy fight on top.
        const uint64_t f0 = h.frames, fa = a.frames;
        room.play(30000);
        const double host_rate = (h.frames - f0) / 30.0, guest_rate = (a.frames - fa) / 30.0;
        std::printf("party of three, %d%% loss: host %.0f frames/s, guest %.0f (relay allows 400)\n", loss, host_rate, guest_rate);
        std::fflush(stdout);
        CHECK(host_rate < 200 && guest_rate < 200);
        CHECK(room.core.stats().rate_limited == 0 && h.party->stats().forward_limited == 0);
        room.run(5000);
        for (Player* p : everyone) {
            for (Player* q : everyone) {
                if (p == q) continue;
                CHECK(in_order(p->reliable[q->slot], 30));
                CHECK(p->wrong[q->slot] == 0);
                // Unreliable: lost per hop; two hops with the host, four between guests (through the host).
                const double arrive = std::pow(1 - loss / 100.0, p == &h || q == &h ? 2 : 4);
                CHECK(p->moves[q->slot] > 30 * 40 * arrive * 0.93);
            }
        }

        // Ben leaves: Anna and the host never notice more than that.
        const uint8_t old_slot = b.slot;
        room.leave(b);
        room.run(20000);
        CHECK(!h.with[old_slot] && !a.with[old_slot]);
        CHECK(Room::linked(h, a) && h.with[a.slot]->epoch() == epoch_ha);
        // Someone else in his place.
        Player& c = room.add("Cleo", false);
        room.run(12000);
        CHECK(Room::linked(h, c) && Room::linked(a, c) && c.slot == old_slot);
        // Cleo's game crashes and starts again on the same address, with no goodbye.
        room.start(c);
        room.run(25000);
        CHECK(Room::linked(h, c) && Room::linked(a, c) && Room::linked(h, a) && h.with[a.slot]->epoch() == epoch_ha);
        for (Player* p : {&h, &a, &c}) p->reliable = {};
        room.say(a, c.slot, 0);
        room.say(c, a.slot, 0);
        room.run(3000);
        CHECK(in_order(c.reliable[a.slot], 1) && in_order(a.reliable[c.slot], 1));
        CHECK(a.wrong[c.slot] == 0 && c.wrong[a.slot] == 0);
        // The host restarts: everyone is back without doing anything.
        room.start(h);
        room.run(30000);
        CHECK(Room::linked(h, a) && Room::linked(h, c) && Room::linked(a, c));
    }
}

// How long until a newcomer sees both others on a bad line (15 % lost each way): 12-23, one greeting per try took
// 41 s for the slowest tenth and over a minute at worst.
void test_party_join_time() {
    using namespace party_sim;
    std::vector<uint32_t> t;
    for (uint32_t seed = 1; seed <= 20; ++seed) {
        Room room;
        room.loss = 15;
        room.rng.seed(seed);
        Player& h = room.add("Host", true);
        Player& a = room.add("Anna", false);
        room.run(15000);
        Player& c = room.add("Cleo", false);
        uint32_t ms = 0;
        for (; ms < 90000 && !(Room::linked(h, c) && Room::linked(a, c)); ms += 100) room.run(100);
        t.push_back(ms);
    }
    std::sort(t.begin(), t.end());
    CHECK(t[10] < 8000 && t[17] < 25000 && t[19] < 45000);
}

void test_party_versions() {
    using namespace party_sim;
    {   // Two new builds alone: only plain proto datagrams for the game's data, as today.
        Room room;
        Player& h = room.add("Host", true);
        Player& a = room.add("Anna", false);
        room.run(5000);
        CHECK(Room::linked(h, a));
        const auto before = h.party->stats();
        room.play(5000);
        const auto after = h.party->stats();
        CHECK(after.frames_out - before.frames_out <= after.datagrams_out - before.datagrams_out + 3);  // + rosters
        CHECK(after.frames_out - before.frames_out >= after.datagrams_out - before.datagrams_out);      // no bundles
    }
    {   // An old guest first: a room of two; a third is told it is full and the two play on.
        Room room;
        Player& h = room.add("Host", true);
        Player& old = room.add("Old", false, false);
        room.run(5000);
        CHECK(Room::up(h, old) && old.with[0]->state() == ClientSession::State::Connected);
        const uint32_t epoch = h.with[old.slot]->epoch();
        Player& b = room.add("Ben", false);
        room.run(10000);
        CHECK(!h.with[b.slot] && b.with[0]->state() == ClientSession::State::Connecting);
        CHECK(b.with[0]->peer_problem().find("refused us for now") != std::string::npos);
        CHECK(h.with[old.slot]->epoch() == epoch && Room::up(h, old));
        // The old one goes: Ben gets in by himself.
        room.leave(old);
        room.run(15000);
        CHECK(Room::linked(h, b));
    }
    {   // An old guest into a room that has a new one: refused, nobody else disturbed.
        Room room;
        Player& h = room.add("Host", true);
        Player& a = room.add("Anna", false);
        room.run(5000);
        Player& old = room.add("Old", false, false);
        room.run(10000);
        CHECK(Room::linked(h, a) && old.with[0]->state() == ClientSession::State::Connecting && old.with[0]->stats().refusals > 0);
    }
    {   // A new guest at an old host, and a room set to one guest.
        Room room;
        room.max_guests = 1;
        Player& h = room.add("Host", true, false);
        h.with[0].reset();
        room.run(1000);
        Player& a = room.add("Anna", false);
        room.run(300);
        // The old host's session: a responder on the first guest's slot.
        h.with[0] = std::make_unique<ClientSession>(
            "Host", 1, [&](const std::vector<uint8_t>& b) { room.to_room(h, 1, b); }, ClientSession::EventFn{},
            ClientSession::Role::Responder);
        room.run(8000);
        CHECK(a.with[0]->state() == ClientSession::State::Connected && h.with[0]->state() == ClientSession::State::Connected);
        CHECK(a.party->own_slot() == net::relay::kNoSlot && h.with[0]->stats().rejected < 20);
    }
}

namespace party_sim {
// A guest that writes its own frames.
std::vector<uint8_t> hello_as(uint32_t id) {
    std::vector<uint8_t> f = {0x43, 0x44, 0x50, 0x59, 1, 1};
    for (int i = 0; i < 4; ++i) f.push_back(static_cast<uint8_t>(id >> (8 * i)));
    return f;
}
std::vector<uint8_t> pings_for(uint8_t slot, uint8_t join) {
    const auto d = proto::encode(proto::Packet{proto::kVersion, 1, 1, proto::Ping{1}});
    std::vector<uint8_t> f = {0x43, 0x44, 0x50, 0x59, 1, 3};
    while (f.size() + party::kItemHeader + d.size() <= party::kMaxFrame) {
        f.insert(f.end(), {slot, join, static_cast<uint8_t>(d.size()), 0});
        f.insert(f.end(), d.begin(), d.end());
    }
    return f;
}
}  // namespace party_sim

void test_party_flood() {
    using namespace party_sim;
    // Anna attacks in three ways at the relay's full speed; Ben and the host must not notice.
    for (int how = 0; how < 3; ++how) {
        Room room;
        Player& h = room.add("Host", true);
        Player& a = room.add("Anna", false);
        Player& b = room.add("Ben", false);
        room.run(15000);
        CHECK(Room::linked(h, a) && Room::linked(h, b) && Room::linked(a, b));
        const uint32_t epoch = h.with[b.slot]->epoch();
        const uint64_t f0 = h.frames;
        for (int i = 0; i < 4000; ++i) {
            for (int k = 0; k < 2; ++k) {
                if (how == 0) room.to_room(a, 0, hello_as(static_cast<uint32_t>(room.rng() | 1u)));  // a new id each time
                if (how == 1) room.to_room(a, 0, pings_for(0, 0));                                   // to the host
                if (how == 2) {
                    for (uint8_t j = 1; j < 8; ++j) room.to_room(a, 0, pings_for(b.slot, j));        // to Ben, any join
                }
            }
            if (i % 200 == 0) room.say(h, b.slot, static_cast<uint32_t>(i / 200));
            room.step(5);
        }
        const double rate = (h.frames - f0) / 20.0;
        std::printf("party flood %d: host %.0f frames/s\n", how, rate);
        std::fflush(stdout);
        CHECK(rate < 300);
        CHECK(Room::linked(h, b) && h.with[b.slot]->epoch() == epoch);
        CHECK(b.reliable[0].size() == 20);
        if (how == 1) CHECK(h.party->stats().host_limited > 1000);
        if (how == 2) CHECK(h.party->stats().forward_limited > 1000);
    }
}

void test_party_refused() {
    using namespace party_sim;
    {   // On the ban list: told so, gives up its place, never shown to the others; the next one gets in.
        Room room;
        room.banned = "Bad";
        Player& h = room.add("Host", true);
        Player& a = room.add("Anna", false);
        room.run(5000);
        Player& bad = room.add("Bad", false);
        room.run(8000);
        CHECK(bad.with[0]->state() == ClientSession::State::Connecting && bad.with[0]->retry_stopped());
        CHECK(!h.with[bad.slot] && !a.with[bad.slot] && Room::linked(h, a));
        const uint8_t slot = bad.slot;
        room.leave(bad);
        room.run(1000);
        Player& b = room.add("Ben", false);
        room.run(10000);
        CHECK(b.slot == slot && Room::linked(h, b) && Room::linked(a, b));
    }
    {   // A Hello of another protocol version takes no place; one greeting and then silence holds it only for a while.
        Room room;
        room.max_guests = 3;  // so the relay itself lets the third one in
        Player& h = room.add("Host", true);
        h.party = std::make_unique<party::Party>(
            true, uint8_t{1}, 77u, [&](uint8_t s, std::span<const uint8_t> f) { room.to_room(h, s, f); },
            [&](uint8_t s, std::span<const uint8_t> d) {
                if (h.with[s]) h.with[s]->on_datagram(d, room.now);
            });
        Player& odd = room.add("Odd", false, false);
        odd.with[0].reset();  // says only what we write here
        room.run(2000);
        auto hello = proto::encode(proto::Packet{proto::kVersion, 1, 1, proto::Hello{"Odd", 1, 5}});
        hello[4] = static_cast<uint8_t>(proto::kVersion - 1);
        room.to_room(odd, 0, hello);
        room.run(500);
        CHECK(!h.party->reachable(odd.slot));
        room.to_room(odd, 0, hello_as(6));
        room.run(500);
        CHECK(h.party->reachable(odd.slot));
        Player& b = room.add("Ben", false);
        room.run(5000);
        CHECK(!h.with[b.slot]);
        for (int i = 0; i < 50; ++i) {  // it keeps asking, so it would never go by itself
            room.to_room(odd, 0, hello_as(6));
            room.run(400);
        }
        CHECK(Room::linked(h, b) && !h.party->reachable(odd.slot));
    }
    {   // Four players, across the moment the millisecond clock starts over.
        Room room;
        room.now = 0xFFFFFFFFu - 25000;
        room.max_guests = 3;
        Player* all[4] = {&room.add("Host", true), &room.add("Anna", false), &room.add("Ben", false), &room.add("Cleo", false)};
        room.run(15000);
        const uint64_t f0 = all[0]->frames;
        room.play(20000);
        std::printf("party of four: host %.0f frames/s\n", (all[0]->frames - f0) / 20.0);
        CHECK(room.now < 100000 && room.core.stats().rate_limited == 0);
        for (auto* p : all) {
            for (auto* q : all) {
                if (p != q) CHECK(Room::linked(*p, *q) && p->wrong[q->slot] == 0 && p->with[q->slot]->epoch() == 1);
            }
        }
        Player& dan = room.add("Dan", false);
        room.run(3000);
        CHECK(dan.slot == net::relay::kNoSlot);  // full
    }
}

// Rooms of three, stage 2 (common/friend2_rules.h).
void test_friend2_rules() {
    using friend2::Pairing;
    {   // Host: the first guest gets the full link, the next the light one; the light one moves up.
        Pairing p(true);
        CHECK(p.full() == Pairing::kNone && p.on_change(2, true).full_opened && p.full() == 2);
        const auto b = p.on_change(1, true);
        CHECK(b.light_opened && !b.full_opened && p.light() == 1);
        CHECK(!p.on_change(1, true).light_opened);  // said twice
        const auto l = p.on_change(2, false);
        CHECK(l.full_closed && l.light_closed && l.full_opened && l.promoted && p.full() == 1 && p.light() == Pairing::kNone);
        CHECK(p.on_change(2, true).light_opened && p.on_change(2, false).light_closed && p.full() == 1);
        const auto last = p.on_change(1, false);
        CHECK(last.full_closed && !last.promoted && !last.full_opened && p.full() == Pairing::kNone);
        CHECK(!p.on_change(3, false).full_closed);
    }
    {   // Guest: always the host for the full link, also while the host is away.
        Pairing p(false);
        CHECK(p.full() == 0 && p.on_change(2, true).light_opened && p.light() == 2);
        CHECK(!p.on_change(0, false).full_closed && p.full() == 0 && p.light() == 2);
        CHECK(p.on_change(2, false).light_closed && p.light() == Pairing::kNone);
    }
    {   // Moves: walking goes in; riding, the map origin and jumps do not.
        friend2::MoveFilter f;
        const float a[3] = {1000, 50, 2000}, near_a[3] = {1001, 50, 2000}, there[3] = {1300, 50, 2000}, zero[3] = {1, 2, 1};
        CHECK(f.take(false, a, 1000) && f.take(false, near_a, 1025));
        CHECK(!f.take(false, zero, 1050) && !f.take(false, there, 1075));
        CHECK(f.take(false, near_a, 1100));       // a stray one changed nothing
        CHECK(!f.take(false, there, 1125) && !f.take(false, there, 1150));  // a real one: until loaded again
        CHECK(f.take(false, there, 1100 + 10000));  // 300 m in 10 s is no jump
        CHECK(!f.take(true, a, 12000) && f.riding());
        for (int i = 0; i < friend2::kFreeMoves - 1; ++i) CHECK(!f.take(false, a, 12100 + i));
        CHECK(f.take(false, a, 12200) && !f.riding());
        friend2::MoveFilter loaded;  // loaded again while they ride
        loaded.set_riding();
        CHECK(!loaded.take(false, a, 1) && loaded.riding());
    }
    {   // A copy that is not where they are: after a while on foot, at once behind a rider, and ever less often when
        // loading it again does not help.
        friend2::AstrayWatch w;
        uint32_t t = 0xFFFFF000u;  // the clock starts over on the way
        w.loaded(t);
        CHECK(!w.update(3, false, false, t += 5000) && !w.update(50, false, false, t += 100) && !w.update(50, false, false, t += 2000));
        CHECK(!w.update(3, false, false, t += 100) && !w.update(50, false, false, t += 100));  // it was only a moment
        CHECK(w.update(50, false, false, t += 2600));
        int loads = 0;
        w.loaded(t);
        for (int i = 0; i < 1200; ++i) {  // two minutes, 10 looks a second
            if (w.update(50, false, false, t += 100)) ++loads, w.loaded(t);
        }
        CHECK(loads >= 4 && loads <= 8);
        for (bool sticks : {true, false}) {  // a minute on a horse, far ahead; the loads work, or end at the map origin
            friend2::AstrayWatch r;
            r.loaded(t);
            loads = 0;
            bool origin = false;
            for (int i = 0; i < 600; ++i) {
                if (r.update(20, origin, true, t += 100)) ++loads, r.loaded(t), origin = !sticks;
            }
            CHECK(sticks ? loads >= 13 && loads <= 15 : loads >= 4 && loads <= 6);
            CHECK(!r.update(2, false, true, t += 100));
            if (!sticks) {
                CHECK(!r.update(50, false, true, t += 60000));  // only behind: left alone, loading did not help
                CHECK(!r.update(50, false, false, t += 100) && r.update(50, false, false, t += 2600));  // off the horse
            }
        }
        friend2::MoveFilter f;
        const float here[3] = {1000, 0, 1000}, far_off[3] = {1100, 0, 1000}, zero[3] = {0, 0, 0};
        CHECK(!f.too_far(far_off) && f.take(false, here, 1) && f.too_far(far_off) && !f.too_far(here) && !f.too_far(zero));
    }
}

// The first guest leaves: the host ends its light session with the other, which must be back within seconds on a
// fresh one, on a bad line too.
void test_party_promotion() {
    using party_sim::Player;
    using party_sim::Room;
    for (int loss : {0, 15}) {
        int slow = 0;
        for (unsigned seed = 1; seed <= 20; ++seed) {
            Room room;
            room.rng.seed(seed);
            Player& h = room.add("Host", true);
            Player& a = room.add("Anna", false);
            room.run(3000);
            Player& b = room.add("Ben", false);
            room.run(20000);
            room.loss = loss;
            room.leave(a);
            room.run(500);
            h.with[b.slot]->disconnect(room.now);
            room.open(h, b.slot);
            const uint32_t from = room.now;
            while (!Room::linked(h, b) && room.now - from < 60000) room.run(100);
            CHECK(Room::linked(h, b));
            if (room.now - from > 12000) ++slow;
            const auto refused = h.party->reachable(b.slot);
            CHECK(refused);
        }
        CHECK(slow <= (loss ? 3 : 0));
    }
}
