// Rooms (relay frame version 2): up to 3 guests, slots, kick and ban, and
// rooms that mix version-1 (0.4.x) and version-2 players. Included by tests.cpp.

void test_relay_siphash() {
    namespace r = net::relay;
    // Reference vectors of the SipHash paper: key 00..0f.
    const uint64_t k0 = 0x0706050403020100ULL, k1 = 0x0F0E0D0C0B0A0908ULL;
    CHECK(r::siphash24(k0, k1, {}) == 0x726FDB47DD0E0E31ULL);
    uint8_t msg[15];
    for (uint8_t i = 0; i < 15; ++i) msg[i] = i;
    CHECK(r::siphash24(k0, k1, msg) == 0xA129CA6149BE45E5ULL);
}

namespace rooms_test {

namespace r = net::relay;

std::optional<r::JoinAckV2> ack_of(const r::RelayCore::Out& o) {
    auto f = r::decode(o.bytes);
    if (!f || f->type != r::Type::JoinAck || f->version != r::kVersionRooms) return std::nullopt;
    return r::parse_join_ack_v2(f->body);
}

std::vector<const r::RelayCore::Out*> to(const std::vector<r::RelayCore::Out>& out, const net::Endpoint& ep) {
    std::vector<const r::RelayCore::Out*> v;
    for (const auto& o : out) {
        if (o.to == ep) v.push_back(&o);
    }
    return v;
}

// The answer to a Join is smaller than the Join (anti-amplification).
bool small_replies(const std::vector<r::RelayCore::Out>& out, const net::Endpoint& joiner) {
    for (const auto* o : to(out, joiner)) {
        if (o->bytes.size() >= r::kJoinSize) return false;
    }
    return true;
}

std::optional<r::PeerV2> peer_of(const r::RelayCore::Out& o) {
    auto f = r::decode(o.bytes);
    if (!f || f->type != r::Type::Peer || f->version != r::kVersionRooms) return std::nullopt;
    return r::parse_peer_v2(f->body);
}

}  // namespace rooms_test

void test_relay_rooms() {
    using namespace rooms_test;
    const auto room = net::derive_room_secrets("01ABCDEFGHJKMNPQ").room_id;
    const net::Endpoint h{0x0100007F, 5000}, g1{0x0200007F, 5001}, g2{0x0300007F, 5002}, g3{0x0400007F, 5003},
        g4{0x0500007F, 5004};
    const uint8_t payload[4] = {0xAA, 1, 2, 3};
    auto data_v2 = [&](uint8_t target) {
        std::vector<uint8_t> body = {target};
        body.insert(body.end(), payload, payload + 4);
        return r::encode(r::Type::Data, room, body, r::kVersionRooms);
    };
    uint32_t t = 1000;
    std::vector<r::RelayCore::Out> out;

    r::RelayCore core(1, 2);
    core.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 3, 0), t, out);
    auto a = out.size() == 1 ? ack_of(out[0]) : std::nullopt;
    CHECK(a && a->status == r::Status::Ok && a->slot == 0 && a->max_guests == 3 && a->mask == 1);
    CHECK(a && a->token == core.token_for(h, room) && a->token != 0);
    CHECK(small_replies(out, h));
    out.clear();

    // Three guests get slots 1..3; the host hears of each with the new mask.
    const net::Endpoint guests[3] = {g1, g2, g3};
    for (int i = 0; i < 3; ++i) {
        core.on_datagram(guests[i], r::encode_join_v2(room, r::Role::Guest, 0, 0), t, out);
        auto mine = to(out, guests[i]);
        auto ga = mine.size() == 1 ? ack_of(*mine[0]) : std::nullopt;
        CHECK(ga && ga->status == r::Status::Ok && ga->slot == i + 1 && (ga->mask & 1) && (ga->mask & (1 << (i + 1))));
        CHECK(small_replies(out, guests[i]));
        auto th = to(out, h);
        auto p = th.size() == 1 ? peer_of(*th[0]) : std::nullopt;
        CHECK(p && p->slot == i + 1 && p->present && p->mask == static_cast<uint8_t>((2 << (i + 1)) - 1));
        out.clear();
    }
    // A fourth is refused, nobody is replaced.
    core.on_datagram(g4, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, out);
    CHECK(out.size() == 1 && ack_of(out[0]) && ack_of(out[0])->status == r::Status::RoomFull);
    out.clear();

    // No guest has echoed its token yet: a broadcast reaches one of them only
    // (one datagram in, at most one out toward addresses not proven).
    core.on_datagram(h, data_v2(r::kAllGuests), t, out);
    CHECK(out.size() == 1);
    out.clear();
    // Each guest echoes its token (the transport does it at once): now all three.
    for (const auto& g : guests) {
        core.on_datagram(g, r::encode_join_v2(room, r::Role::Guest, 0, core.token_for(g, room)), t, out);
    }
    out.clear();
    core.on_datagram(h, data_v2(r::kAllGuests), t, out);
    CHECK(out.size() == 3);
    for (const auto& o : out) {
        auto f = r::decode(o.bytes);
        CHECK(f && f->type == r::Type::Forward && f->version == r::kVersionRooms && f->body.size() == 5 &&
              f->body[0] == 0 && f->body[1] == 0xAA);
    }
    out.clear();
    // A wrong token proves nothing.
    {
        r::RelayCore c2(1, 2);
        std::vector<r::RelayCore::Out> o2;
        c2.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 3, 0), t, o2);
        c2.on_datagram(g1, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, o2);
        c2.on_datagram(g2, r::encode_join_v2(room, r::Role::Guest, 0, c2.token_for(g2, room) ^ 1), t, o2);
        o2.clear();
        c2.on_datagram(h, data_v2(r::kAllGuests), t, o2);
        CHECK(o2.size() == 1);
    }

    // To one slot; to an impossible slot nothing.
    core.on_datagram(h, data_v2(2), t, out);
    CHECK(out.size() == 1 && out[0].to == g2);
    out.clear();
    core.on_datagram(h, data_v2(7), t, out);
    CHECK(out.empty());
    // A guest reaches the host only, named by its slot; never another guest.
    core.on_datagram(g3, data_v2(0), t, out);
    CHECK(out.size() == 1 && out[0].to == h);
    if (out.size() == 1) {
        auto f = r::decode(out[0].bytes);
        CHECK(f && f->type == r::Type::Forward && f->body[0] == 3 && f->body[1] == 0xAA);
    }
    out.clear();
    core.on_datagram(g3, data_v2(1), t, out);
    CHECK(out.empty());
    // A stranger is never forwarded.
    core.on_datagram(g4, data_v2(0), t, out);
    CHECK(out.empty());

    // Kick: only the host, only with a version-2 frame.
    core.on_datagram(g1, r::encode_kick(room, 2, 5), t, out);
    CHECK(out.empty());
    {
        const uint8_t body[3] = {2, 5, 0};
        core.on_datagram(h, r::encode(r::Type::Kick, room, body, r::kVersion), t, out);
        CHECK(out.empty());
    }
    core.on_datagram(h, r::encode_kick(room, 2, 5), t, out);
    {
        auto tv = to(out, g2);
        auto va = tv.size() == 1 ? ack_of(*tv[0]) : std::nullopt;
        CHECK(va && va->status == r::Status::Banned && va->slot == r::kNoSlot);
        // Everyone else hears slot 2 left.
        size_t left = 0;
        for (const auto& o : out) {
            auto p = peer_of(o);
            left += p && p->slot == 2 && !p->present && !(p->mask & 4);
        }
        CHECK(left == 3);  // host, g1, g3
        CHECK(core.stats().kicked == 1 && core.bans() == 1);
    }
    out.clear();
    // The banned address cannot come back, not even from another port.
    for (const net::Endpoint ep : {g2, net::Endpoint{g2.ip, 6000}}) {
        core.on_datagram(ep, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, out);
        CHECK(out.size() == 1 && ack_of(out[0]) && ack_of(out[0])->status == r::Status::Banned);
        out.clear();
    }
    CHECK(core.stats().banned_joins == 2);
    // ...nor as a 0.4.x client (told in its own format).
    core.on_datagram(g2, r::encode_join(room, r::Role::Guest), t, out);
    CHECK(out.size() == 1 && r::decode(out[0].bytes)->version == r::kVersion &&
          r::decode(out[0].bytes)->body[0] == uint8_t(r::Status::Banned));
    out.clear();
    core.on_datagram(h, data_v2(2), t, out);
    CHECK(out.empty());  // nothing goes to the old slot 2
    // Another address takes the free place.
    core.on_datagram(g4, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, out);
    {
        auto mine = to(out, g4);
        auto ga = mine.size() == 1 ? ack_of(*mine[0]) : std::nullopt;
        CHECK(ga && ga->status == r::Status::Ok && ga->slot == 2);
    }
    out.clear();
    // Kick without minutes: removed, but may come back.
    core.on_datagram(h, r::encode_kick(room, 2, 0), t, out);
    {
        auto tv = to(out, g4);
        CHECK(tv.size() == 1 && ack_of(*tv[0]) && ack_of(*tv[0])->status == r::Status::Kicked);
    }
    out.clear();
    core.on_datagram(g4, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, out);
    CHECK(!out.empty() && ack_of(out[0]) && ack_of(out[0])->status == r::Status::Ok);
    out.clear();
    // The ban ends after its minutes (everyone keeps alive meanwhile).
    for (int step = 0; step < 22; ++step) {
        t += 14000;
        for (const auto& ep : {h, g1, g3, g4}) {
            core.on_datagram(ep, r::encode_join_v2(room, ep == h ? r::Role::Host : r::Role::Guest, 3, 0), t, out);
        }
        core.expire(t, out);
        out.clear();
    }
    CHECK(core.bans() == 0);
    core.on_datagram(h, r::encode_kick(room, 2, 0), t, out);  // make a place
    out.clear();
    core.on_datagram(g2, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, out);
    CHECK(!out.empty() && ack_of(out[0]) && ack_of(out[0])->status == r::Status::Ok);
    out.clear();
    // A ban outlives the room: the host restarting does not lift it.
    {
        r::RelayCore c3(1, 2);
        std::vector<r::RelayCore::Out> o3;
        c3.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 1, 0), 10, o3);
        c3.on_datagram(g1, r::encode_join_v2(room, r::Role::Guest, 0, 0), 10, o3);
        c3.on_datagram(h, r::encode_kick(room, 1, 1), 10, o3);
        c3.on_datagram(h, r::encode(r::Type::Leave, room, {}, r::kVersionRooms), 10, o3);
        CHECK(c3.rooms() == 0 && c3.bans() == 1);
        c3.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 1, 0), 20, o3);
        o3.clear();
        c3.on_datagram(g1, r::encode_join_v2(room, r::Role::Guest, 0, 0), 30, o3);
        CHECK(o3.size() == 1 && ack_of(o3[0]) && ack_of(o3[0])->status == r::Status::Banned);
        o3.clear();
        // Ban minutes are capped at a day.
        c3.on_datagram(g2, r::encode_join_v2(room, r::Role::Guest, 0, 0), 30, o3);
        c3.on_datagram(h, r::encode_kick(room, 1, 60000), 30, o3);
        o3.clear();
        c3.expire(30 + r::kMaxBanMinutes * 60000u - 1000, o3);
        CHECK(c3.bans() == 1);
        c3.expire(30 + r::kMaxBanMinutes * 60000u + 1, o3);
        CHECK(c3.bans() == 0);
    }
    // Two guests behind one address (one home): banning one leaves the other in.
    {
        r::RelayCore c8(1, 2);
        std::vector<r::RelayCore::Out> o8;
        const net::Endpoint home1{0x0A00007F, 7001}, home2{0x0A00007F, 7002};
        c8.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 3, 0), 10, o8);
        c8.on_datagram(home1, r::encode_join_v2(room, r::Role::Guest, 0, 0), 10, o8);
        c8.on_datagram(home2, r::encode_join_v2(room, r::Role::Guest, 0, 0), 10, o8);
        c8.on_datagram(h, r::encode_kick(room, 1, 10), 20, o8);
        o8.clear();
        c8.on_datagram(home2, r::encode_join_v2(room, r::Role::Guest, 0, 0), 30, o8);  // its keep-alive
        CHECK(o8.size() == 1 && ack_of(o8[0]) && ack_of(o8[0])->status == r::Status::Ok && ack_of(o8[0])->slot == 2);
        o8.clear();
        c8.on_datagram(home1, r::encode_join_v2(room, r::Role::Guest, 0, 0), 30, o8);
        CHECK(o8.size() == 1 && ack_of(o8[0]) && ack_of(o8[0])->status == r::Status::Banned);
    }
    // A host that wants one guest gets one (the mod today).
    {
        r::RelayCore c4(1, 2);
        std::vector<r::RelayCore::Out> o4;
        c4.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 1, 0), t, o4);
        c4.on_datagram(g1, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, o4);
        o4.clear();
        c4.on_datagram(g2, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, o4);
        CHECK(o4.size() == 1 && ack_of(o4[0]) && ack_of(o4[0])->status == r::Status::RoomFull);
        // A guest that went quiet is replaced; the host hears it leave and the new one come.
        o4.clear();
        c4.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 1, 0), t + r::RelayCore::kSlotTimeoutMs, o4);
        o4.clear();
        c4.on_datagram(g2, r::encode_join_v2(room, r::Role::Guest, 0, 0), t + r::RelayCore::kSlotTimeoutMs, o4);
        auto th = to(o4, h);
        CHECK(th.size() == 2);
        if (th.size() == 2) {
            auto p0 = peer_of(*th[0]);
            auto p1 = peer_of(*th[1]);
            CHECK(p0 && p0->slot == 1 && !p0->present && p1 && p1->slot == 1 && p1->present);
        }
    }
    // One address still cannot host every room.
    {
        r::RelayCore c5;
        std::vector<r::RelayCore::Out> o5;
        int ok = 0;
        for (uint16_t i = 0; i < 20; ++i) {
            auto id = net::derive_room_secrets(net::generate_room_code()).room_id;
            c5.on_datagram(net::Endpoint{0x0900007F, static_cast<uint16_t>(6000 + i)},
                           r::encode_join_v2(id, r::Role::Host, 3, 0), t, o5);
            auto aa = ack_of(o5.back());
            ok += aa && aa->status == r::Status::Ok;
        }
        CHECK(ok == r::RelayCore::kMaxHostedPerIp);
    }
    // A short version-2 Join is ignored like a short version-1 one.
    {
        r::RelayCore c6;
        std::vector<r::RelayCore::Out> o6;
        auto j = r::encode_join_v2(room, r::Role::Host, 3, 0);
        j.resize(r::kJoinSize - 1);
        c6.on_datagram(h, j, t, o6);
        CHECK(o6.empty() && c6.rooms() == 0);
    }
    // The rate limit is per endpoint: a flooding host is cut, its guests are not.
    {
        r::RelayCore c7(1, 2);
        std::vector<r::RelayCore::Out> o7;
        c7.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 3, 0), t, o7);
        c7.on_datagram(g1, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, o7);
        o7.clear();
        size_t forwarded = 0;
        for (int i = 0; i < 2000; ++i) {
            c7.on_datagram(h, data_v2(1), t, o7);
            forwarded += o7.size();
            o7.clear();
        }
        CHECK(forwarded < 1000 && c7.stats().rate_limited > 0);
        c7.on_datagram(g1, data_v2(0), t, o7);
        CHECK(o7.size() == 1);
    }
}

// 0.4.x players (frame version 1) and new ones (version 2) in one room.
void test_relay_mixed_versions() {
    using namespace rooms_test;
    const auto room = net::derive_room_secrets("01ABCDEFGHJKMNPQ").room_id;
    const net::Endpoint h{0x0100007F, 5000}, g1{0x0200007F, 5001}, g2{0x0300007F, 5002}, g3{0x0400007F, 5003};
    std::vector<r::RelayCore::Out> out;
    const uint32_t t = 1000;
    const uint8_t sealed[3] = {7, 8, 9};

    // New host (3 places), old guest.
    {
        r::RelayCore core;
        core.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 3, 0), t, out);
        out.clear();
        core.on_datagram(g1, r::encode_join(room, r::Role::Guest), t, out);
        CHECK(out.size() == 2);
        if (out.size() == 2) {
            auto f = r::decode(out[0].bytes);  // the old guest's answer, as 0.4.x reads it
            CHECK(out[0].to == g1 && f && f->version == r::kVersion && f->type == r::Type::JoinAck &&
                  f->body.size() == 2 && f->body[0] == 0 && f->body[1] == 1);
            auto p = peer_of(out[1]);
            CHECK(out[1].to == h && p && p->slot == 1 && p->present);
        }
        out.clear();
        // Its data reaches the host with its slot.
        core.on_datagram(g1, r::encode(r::Type::Data, room, sealed), t, out);
        CHECK(out.size() == 1 && out[0].to == h);
        if (out.size() == 1) {
            auto f = r::decode(out[0].bytes);
            CHECK(f && f->version == r::kVersionRooms && f->body.size() == 4 && f->body[0] == 1 && f->body[1] == 7);
        }
        out.clear();
        // A second old guest does not fit; a new one does.
        core.on_datagram(g2, r::encode_join(room, r::Role::Guest), t, out);
        CHECK(out.size() == 1 && r::decode(out[0].bytes)->body[0] == uint8_t(r::Status::RoomFull));
        out.clear();
        core.on_datagram(g3, r::encode_join_v2(room, r::Role::Guest, 0, core.token_for(g3, room)), t, out);
        out.clear();
        // A broadcast: the verified new guest and the one old guest; the old
        // one gets the version-1 Forward (just the sealed bytes).
        std::vector<uint8_t> body = {r::kAllGuests, 7, 8, 9};
        core.on_datagram(h, r::encode(r::Type::Data, room, body, r::kVersionRooms), t, out);
        CHECK(out.size() == 2);
        for (const auto& o : out) {
            auto f = r::decode(o.bytes);
            if (o.to == g1) {
                CHECK(f && f->version == r::kVersion && f->body.size() == 3 && f->body[0] == 7);
            } else {
                CHECK(o.to == g3 && f && f->version == r::kVersionRooms && f->body.size() == 4 && f->body[0] == 0);
            }
        }
        out.clear();
        // The old guest hears only of the host: a new guest coming does not
        // reach it, the host leaving does.
        core.on_datagram(h, r::encode(r::Type::Leave, room, {}, r::kVersionRooms), t, out);
        bool told = false;
        for (const auto& o : out) {
            auto f = r::decode(o.bytes);
            if (o.to == g1) told = f && f->version == r::kVersion && f->type == r::Type::Peer && f->body[0] == 0;
        }
        CHECK(told);
        out.clear();
    }
    // Old host, new guest: the room holds one guest; frames are translated both ways.
    {
        r::RelayCore core;
        core.on_datagram(h, r::encode_join(room, r::Role::Host), t, out);
        out.clear();
        core.on_datagram(g1, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, out);
        CHECK(out.size() == 2);
        if (out.size() == 2) {
            auto aa = ack_of(out[0]);
            CHECK(aa && aa->status == r::Status::Ok && aa->slot == 1 && aa->max_guests == 1);
            auto p = r::decode(out[1].bytes);
            CHECK(out[1].to == h && p && p->version == r::kVersion && p->body.size() == 1 && p->body[0] == 1);
        }
        out.clear();
        core.on_datagram(g2, r::encode_join_v2(room, r::Role::Guest, 0, 0), t, out);
        CHECK(out.size() == 1 && ack_of(out[0]) && ack_of(out[0])->status == r::Status::RoomFull);
        out.clear();
        core.on_datagram(h, r::encode(r::Type::Data, room, sealed), t, out);
        CHECK(out.size() == 1 && out[0].to == g1);
        if (out.size() == 1) {
            auto f = r::decode(out[0].bytes);
            CHECK(f && f->version == r::kVersionRooms && f->body.size() == 4 && f->body[0] == 0);
        }
        out.clear();
        std::vector<uint8_t> body = {0, 7, 8, 9};
        core.on_datagram(g1, r::encode(r::Type::Data, room, body, r::kVersionRooms), t, out);
        CHECK(out.size() == 1 && out[0].to == h);
        if (out.size() == 1) {
            auto f = r::decode(out[0].bytes);
            CHECK(f && f->version == r::kVersion && f->body.size() == 3 && f->body[0] == 7);
        }
        out.clear();
        // An old host cannot kick (no such frame in version 1).
        const uint8_t kb[3] = {1, 5, 0};
        core.on_datagram(h, r::encode(r::Type::Kick, room, kb, r::kVersion), t, out);
        CHECK(out.empty() && core.stats().kicked == 0);
    }
    // Other versions are still dropped.
    {
        r::RelayCore core;
        auto j = r::encode_join(room, r::Role::Host);
        j[3] = 3;
        core.on_datagram(h, j, t, out);
        CHECK(out.empty() && core.rooms() == 0);
    }
}

// Real sockets: a host with three guests, kick, and the fall-back to an old relay.
void test_relay_transport_rooms() {
    namespace r = net::relay;
    if (!net::startup()) {
        CHECK(false);
        return;
    }
    net::UdpSocket relay_sock;
    CHECK(relay_sock.open(0, true));
    const auto relay_ep = net::Endpoint::loopback(relay_sock.local_port());
    std::vector<uint8_t> rbuf(r::kHeader + r::kMaxPayload + 1);
    std::vector<uint8_t> buf(proto::kMaxPacketSize);
    net::PeerAddr from;

    struct Fixture {
        r::RelayCore core;
        std::vector<r::RelayCore::Out> out;
        bool old_relay = false;  // only version-1 frames get through, like a 0.4.x relay
    };
    // The relay's side: everything waiting in its socket, answered.
    auto serve = [&](Fixture& fx, uint32_t now) {
        for (int i = 0; i < 256; ++i) {
            net::Endpoint ep;
            auto n = relay_sock.recv_from(ep, rbuf, 1);
            if (!n) break;
            if (fx.old_relay && *n > 3 && rbuf[3] != r::kVersion) continue;
            fx.core.on_datagram(ep, {rbuf.data(), *n}, now, fx.out);
        }
        for (const auto& o : fx.out) relay_sock.send_to(o.to, o.bytes);
        fx.out.clear();
    };
    // Polls, serves, and lets each transport handle what came back (data dropped).
    auto pump = [&](Fixture& fx, std::initializer_list<net::RelayTransport*> all, uint32_t now) {
        for (auto* tr : all) tr->poll(now);
        serve(fx, now);
        for (auto* tr : all) {
            while (tr->recv(from, buf, 1)) {
            }
        }
    };
    // Serves until `who` receives a datagram.
    auto wait_data = [&](Fixture& fx, net::RelayTransport& who, uint32_t now) {
        std::optional<size_t> got;
        for (int step = 0; step < 20 && !got; ++step) {
            serve(fx, now);
            got = who.recv(from, buf, 2);
        }
        return got;
    };

    // Host with three places, three guests.
    {
        Fixture fx;
        const std::string code = net::generate_room_code();
        net::RelayTransport host, a, b, c;
        net::RelayTransport::Options hopt;
        hopt.max_guests = 3;
        CHECK(host.open(relay_ep, code, true, hopt));
        CHECK(a.open(relay_ep, code, false) && b.open(relay_ep, code, false) && c.open(relay_ep, code, false));
        uint32_t now = 1;
        for (int step = 0; step < 40 && host.guests() < 3; ++step) pump(fx, {&host, &a, &b, &c}, now += 600);
        pump(fx, {&host, &a, &b, &c}, now += 10);  // tokens echoed
        pump(fx, {&host, &a, &b, &c}, now += 10);
        CHECK(host.ready() && host.guests() == 3 && host.max_guests() == 3 && host.relay_version() == r::kVersionRooms);
        CHECK(a.slot() != b.slot() && b.slot() != c.slot() && a.slot() != c.slot());
        CHECK(a.slot() >= 1 && a.slot() <= 3 && b.slot() >= 1 && b.slot() <= 3 && c.slot() >= 1 && c.slot() <= 3);
        CHECK(a.peer_present() && b.peer_present() && c.peer_present());
        CHECK(host.status().find("3 other players in the room") != std::string::npos);
        auto events = host.take_slot_events();
        CHECK(events.size() == 3);

        // A broadcast reaches all three.
        const std::vector<uint8_t> msg = {'a', 'l', 'l'};
        CHECK(host.send(net::PeerAddr::relay(), msg));
        int got = 0;
        for (int step = 0; step < 20 && got < 3; ++step) {
            serve(fx, now);
            for (auto* g : {&a, &b, &c}) {
                if (auto n = g->recv(from, buf, 2); n && *n == 3 && buf[0] == 'a' && from == net::PeerAddr::relay()) ++got;
            }
        }
        CHECK(got == 3);
        // To one guest only.
        const std::vector<uint8_t> one = {'1'};
        CHECK(host.send(net::PeerAddr::relay_slot(c.slot()), one));
        auto got_c = wait_data(fx, c, now);
        CHECK(got_c && *got_c == 1 && buf[0] == '1');
        CHECK(!a.recv(from, buf, 5) && !b.recv(from, buf, 5));

        // One guest to the host: the host sees which slot.
        const std::vector<uint8_t> hi = {'b'};
        CHECK(b.send(net::PeerAddr::relay(), hi));
        CHECK(!b.send(net::PeerAddr::relay_slot(1), hi));  // a guest only talks to the host
        auto h_got = wait_data(fx, host, now);
        CHECK(h_got && *h_got == 1 && buf[0] == 'b' && from == net::PeerAddr::relay_slot(b.slot()));
        // All three in turn, twice: each guest has its own cipher session, and
        // the host keeps one window per slot (one shared window would refuse
        // the sessions it moved away from).
        int from_each[4] = {};
        for (int round = 0; round < 2; ++round) {
            for (auto* g : {&a, &b, &c}) {
                const std::vector<uint8_t> m = {static_cast<uint8_t>('0' + g->slot())};
                CHECK(g->send(net::PeerAddr::relay(), m));
                auto n = wait_data(fx, host, now);
                if (n && *n == 1 && buf[0] == '0' + g->slot() && from == net::PeerAddr::relay_slot(g->slot())) {
                    ++from_each[g->slot()];
                }
            }
        }
        CHECK(from_each[1] == 2 && from_each[2] == 2 && from_each[3] == 2);

        // Kick a's slot for a minute: a is out and says why; the host hears it.
        CHECK(host.kick(a.slot(), 1));
        CHECK(!a.kick(b.slot(), 1));  // guests cannot kick
        for (int step = 0; step < 3; ++step) pump(fx, {&host, &a, &b, &c}, now += 50);
        CHECK(!a.ready() && a.last_status() == r::Status::Banned);
        CHECK(a.status().find("banned you") != std::string::npos);
        CHECK(host.guests() == 2 && b.ready() && c.ready());
        events = host.take_slot_events();
        CHECK(events.size() == 1 && !events.empty() && !events[0].joined);
        // It stops asking (kicked and banned are final until the player acts).
        CHECK(a.stopped() && !b.stopped());
        const uint64_t joins_before = fx.core.stats().banned_joins;
        for (int step = 0; step < 12; ++step) pump(fx, {&host, &a, &b, &c}, now += 1000);
        // (All three share 127.0.0.1: the ban on a's address leaves b and c, already in, alone.)
        CHECK(!a.ready() && host.guests() == 2 && fx.core.stats().banned_joins == joins_before);
        CHECK(b.ready() && c.ready() && b.last_status() == r::Status::Ok && c.last_status() == r::Status::Ok);
        // Asked to try again, it is told it is still banned, and stops again.
        a.retry_again();
        for (int step = 0; step < 3; ++step) pump(fx, {&host, &a, &b, &c}, now += 1000);
        CHECK(fx.core.stats().banned_joins == joins_before + 1 && a.stopped() && !a.ready());
        // A kick without minutes stops it too, though the relay would let it back.
        CHECK(host.kick(b.slot(), 0));
        for (int step = 0; step < 3; ++step) pump(fx, {&host, &a, &b, &c}, now += 50);
        CHECK(!b.ready() && b.stopped() && b.last_status() == r::Status::Kicked && host.guests() == 1);
        for (int step = 0; step < 6; ++step) pump(fx, {&host, &a, &b, &c}, now += 1000);
        CHECK(!b.ready() && host.guests() == 1);
        // b shares a's address, banned for a minute: let that minute pass first.
        for (int step = 0; step < 50; ++step) pump(fx, {&host, &a, &b, &c}, now += 1000);
        fx.core.expire(now, fx.out);
        fx.out.clear();
        CHECK(fx.core.bans() == 0 && host.guests() == 1);
        b.retry_again();
        for (int step = 0; step < 3; ++step) pump(fx, {&host, &a, &b, &c}, now += 1000);
        CHECK(b.ready() && host.guests() == 2);
    }
    // A refused guest (nobody hosts yet) asks again 1 s, 2 s, 3 s... up to 5 s apart.
    {
        Fixture fx;
        for (net::Endpoint ep; relay_sock.recv_from(ep, rbuf, 5);) {
        }  // the Leaves of the transports above
        net::RelayTransport guest;
        CHECK(guest.open(relay_ep, net::generate_room_code(), false));
        std::vector<uint32_t> joins;
        for (uint32_t now = 1; now < 30000; now += 100) {
            guest.poll(now);
            for (int i = 0; i < 8; ++i) {
                net::Endpoint ep;
                auto n = relay_sock.recv_from(ep, rbuf, 0);
                if (!n) break;
                joins.push_back(now);
                fx.core.on_datagram(ep, {rbuf.data(), *n}, now, fx.out);
            }
            for (const auto& o : fx.out) relay_sock.send_to(o.to, o.bytes);
            fx.out.clear();
            while (guest.recv(from, buf, 1)) {
            }
        }
        CHECK(guest.last_status() == r::Status::NoHost && !guest.stopped());
        CHECK(joins.size() == 8);  // 1, 1001, 3001, 6001, 10001, 15001, 20001, 25001
        if (joins.size() >= 7) {
            CHECK(joins[1] - joins[0] == 1000 && joins[2] - joins[1] == 2000 && joins[3] - joins[2] == 3000);
            CHECK(joins[4] - joins[3] == 4000 && joins[5] - joins[4] == 5000 && joins[6] - joins[5] == 5000);
        }
        // Admitted once, the count starts over: refused again later, it asks after 1 s.
        const std::string code = net::generate_room_code();
        net::RelayTransport h2, g2;
        CHECK(h2.open(relay_ep, code, true) && g2.open(relay_ep, code, false));
        std::vector<uint32_t> guest_joins;
        auto run = [&](uint32_t from_ms, uint32_t to_ms, bool with_host) {
            for (uint32_t now = from_ms; now < to_ms; now += 100) {
                if (with_host) h2.poll(now);
                g2.poll(now);
                for (int i = 0; i < 8; ++i) {
                    net::Endpoint ep;
                    auto n = relay_sock.recv_from(ep, rbuf, 0);
                    if (!n) break;
                    auto f = r::decode({rbuf.data(), *n});
                    if (f && f->type == r::Type::Join && f->body[0] == 2) guest_joins.push_back(now);
                    fx.core.on_datagram(ep, {rbuf.data(), *n}, now, fx.out);
                }
                for (const auto& o : fx.out) relay_sock.send_to(o.to, o.bytes);
                fx.out.clear();
                for (auto* t : {&h2, &g2}) {
                    while (t->recv(from, buf, 1)) {
                    }
                }
            }
        };
        run(30000, 50000, false);  // refused for 20 s: 5 s apart by now
        run(50000, 56000, true);   // the host comes: in
        CHECK(g2.ready());
        h2.leave();                // the host goes: the next keep-alive is refused
        guest_joins.clear();
        run(56000, 62000, false);
        CHECK(!g2.ready() && guest_joins.size() >= 3);
        if (guest_joins.size() >= 3) CHECK(guest_joins[1] - guest_joins[0] == 1000 && guest_joins[2] - guest_joins[1] == 2000);
    }
    // An old relay (version 1 only): the transport falls back and still works.
    {
        Fixture fx;
        fx.old_relay = true;
        const std::string code = net::generate_room_code();
        net::RelayTransport host, guest;
        CHECK(host.open(relay_ep, code, true) && guest.open(relay_ep, code, false));
        uint32_t now = 1;
        for (int step = 0; step < 40 && !(host.peer_present() && guest.peer_present()); ++step) {
            pump(fx, {&host, &guest}, now += 600);
        }
        CHECK(host.relay_version() == r::kVersion && guest.relay_version() == r::kVersion);
        CHECK(host.peer_present() && guest.peer_present() && host.status().find("[relay protocol 1]") != std::string::npos);
        CHECK(!host.kick(1, 1));
        const std::vector<uint8_t> msg = {'o', 'l', 'd'};
        CHECK(guest.send(net::PeerAddr::relay(), msg));
        auto got = wait_data(fx, host, now);
        CHECK(got && *got == 3 && from == net::PeerAddr::relay_slot(1));
        CHECK(host.send(from, msg));  // answering the guest that wrote works on version 1 too
        auto back = wait_data(fx, guest, now);
        CHECK(back && *back == 3 && buf[0] == 'o');
    }
    // A 0.4.x host (version 1 only) and a new guest through a new relay.
    {
        Fixture fx;
        const std::string code = net::generate_room_code();
        net::RelayTransport host, guest;
        net::RelayTransport::Options old;
        old.version = r::kVersion;
        CHECK(host.open(relay_ep, code, true, old) && guest.open(relay_ep, code, false));
        uint32_t now = 1;
        for (int step = 0; step < 40 && !(host.peer_present() && guest.peer_present()); ++step) {
            pump(fx, {&host, &guest}, now += 600);
        }
        CHECK(host.relay_version() == r::kVersion && guest.relay_version() == r::kVersionRooms && guest.slot() == 1);
        const std::vector<uint8_t> msg = {'m', 'i', 'x'};
        CHECK(host.send(net::PeerAddr::relay(), msg));
        auto got = wait_data(fx, guest, now);
        CHECK(got && *got == 3 && buf[0] == 'm');
        CHECK(guest.send(net::PeerAddr::relay(), msg));
        auto back = wait_data(fx, host, now);
        CHECK(back && *back == 3 && buf[0] == 'm');
    }
    net::cleanup();
}

// 12-12 (LA_Luka, machiats): two friends both picked Join. Each refusal says how
// many other guests wait on the same code; a host coming in, or waiting long
// enough apart, clears it. Older clients still read the first 12 bytes.
void test_relay_waiting_guests() {
    using namespace rooms_test;
    const auto room = net::derive_room_secrets("01ABCDEFGHJKMNPQ").room_id;
    const auto other_room = net::derive_room_secrets("01ZZZZZZZZZZZZZZ").room_id;
    const net::Endpoint h{0x0100007F, 5000}, g1{0x0200007F, 5001}, g2{0x0300007F, 5002}, g3{0x0400007F, 5003};
    std::vector<r::RelayCore::Out> out;
    std::vector<std::string> events;
    r::RelayCore core(1, 2);
    core.on_event = [&](const std::string& e) { events.push_back(e); };
    auto ask = [&](const net::Endpoint& ep, const net::RoomId& id, uint32_t t) -> std::optional<r::JoinAckV2> {
        out.clear();
        core.on_datagram(ep, r::encode_join_v2(id, r::Role::Guest, 0, 0), t, out);
        auto mine = to(out, ep);
        return mine.size() == 1 ? ack_of(*mine[0]) : std::nullopt;
    };
    uint32_t t = 1000;
    auto a = ask(g1, room, t);
    CHECK(a && a->status == r::Status::NoHost && a->other_guests == 0);
    CHECK(small_replies(out, g1) && out.size() == 1 && out[0].bytes.size() == r::kHeader + 13);
    a = ask(g1, room, t += 1000);  // asking again is not someone else
    CHECK(a && a->other_guests == 0 && events.empty());
    a = ask(g2, room, t += 500);
    CHECK(a && a->status == r::Status::NoHost && a->other_guests == 1);
    CHECK(events.size() == 1 && events[0].find("2 guests wait and nobody hosts") != std::string::npos);
    CHECK(events.size() == 1 && events[0].find("ABCDEFGH") == std::string::npos);  // never the code
    a = ask(g1, room, t += 500);
    CHECK(a && a->other_guests == 1 && events.size() == 1);  // logged once a minute
    // Another code is another count.
    a = ask(g3, other_room, t);
    CHECK(a && a->other_guests == 0);
    // g2 stops asking: after kWaitMs it no longer counts.
    a = ask(g1, room, t += 13000);
    CHECK(a && a->other_guests == 0);
    // A guest wakes the count again, then a host takes the room: all forgotten.
    a = ask(g2, room, t += 100);
    CHECK(a && a->other_guests == 1);
    out.clear();
    core.on_datagram(h, r::encode_join_v2(room, r::Role::Host, 3, 0), t, out);
    a = ask(g1, room, t += 100);
    CHECK(a && a->status == r::Status::Ok && a->other_guests == 0);
    CHECK(out.size() >= 1 && to(out, g1).size() == 1 && to(out, g1)[0]->bytes.size() == r::kHeader + 12);
    // Old clients: a 12-byte NoHost ack still parses (other_guests 0).
    std::vector<uint8_t> old_body(12, 0);
    old_body[0] = static_cast<uint8_t>(r::Status::NoHost);
    auto old = r::parse_join_ack_v2(old_body);
    CHECK(old && old->status == r::Status::NoHost && old->other_guests == 0);
    // expire() forgets quiet waiters, bounded.
    CHECK(core.waiting_rooms() >= 1);
    out.clear();
    core.expire(t + 60000, out);
    CHECK(core.waiting_rooms() == 0);
    CHECK(std::string(r::waiting_guests_advice(true)).find("HOST") != std::string::npos);
    CHECK(std::string(r::waiting_guests_advice(false)).find("HOST") != std::string::npos);
}

void test_relay_alone_advice() {
    namespace r = net::relay;
    CHECK(std::string(r::alone_guest_advice(true)).find("#find-co-op-partner") != std::string::npos);
    CHECK(std::string(r::alone_guest_advice(false)).find("HOST") != std::string::npos);
    CHECK(r::kAloneAdviceMin == 5);
}
