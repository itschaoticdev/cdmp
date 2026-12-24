// Relay transport: room codes, the room cipher, the relay rules and a
// loopback run through a real socket. Included by tests.cpp.

void test_room_code() {
    const auto a = net::generate_room_code();
    const auto b = net::generate_room_code();
    CHECK(a.size() == net::kRoomCodeChars && a != b);
    const auto shown = net::format_room_code(a);
    CHECK(shown.size() == 19 && shown[4] == '-' && shown[9] == '-' && shown[14] == '-');
    CHECK(net::normalize_room_code(shown) == a);
    // What people type: lower case, spaces, O for 0, I/L for 1.
    CHECK(net::normalize_room_code("o1ab cdef-ghjk mnpq") == std::optional<std::string>("01ABCDEFGHJKMNPQ"));
    CHECK(net::normalize_room_code("0IAB-CDEF-GHJK-MNPL") == std::optional<std::string>("01ABCDEFGHJKMNP1"));
    CHECK(!net::normalize_room_code("ABCD-EFGH-JKMN"));        // too short
    CHECK(!net::normalize_room_code("ABCD-EFGH-JKMN-PQRST"));  // too long
    CHECK(!net::normalize_room_code("ABCD-EFGH-JKMN-PQRU"));   // 'U' is not a digit
    CHECK(!net::normalize_room_code("ABCD-EFGH-JKMN-PQR!"));
    // Deterministic, and different codes give different rooms and keys.
    const auto sa = net::derive_room_secrets(a);
    const auto sa2 = net::derive_room_secrets(a);
    const auto sb = net::derive_room_secrets(b);
    CHECK(sa.room_id == sa2.room_id && sa.key == sa2.key);
    CHECK(sa.room_id != sb.room_id && sa.key != sb.key);
}

void test_room_cipher() {
    using D = net::RoomCipher::Direction;
    const auto secrets = net::derive_room_secrets("01ABCDEFGHJKMNPQ");
    net::RoomCipher host, guest;
    CHECK(host.init(secrets, D::HostToGuest) && guest.init(secrets, D::GuestToHost));

    const std::vector<uint8_t> msg = {1, 2, 3, 4, 5, 250};
    std::vector<uint8_t> sealed;
    CHECK(host.seal(msg, sealed) && sealed.size() == msg.size() + net::RoomCipher::kOverhead);
    std::vector<uint8_t> plain(64);
    auto n = guest.open(sealed, plain);
    CHECK(n && *n == msg.size() && std::equal(msg.begin(), msg.end(), plain.begin()));
    CHECK(!guest.open(sealed, plain));  // replay
    CHECK(!host.open(sealed, plain));   // our own datagram reflected back

    // Tampering anywhere (counter, ciphertext, tag) is rejected.
    for (size_t i = 0; i < sealed.size(); ++i) {
        std::vector<uint8_t> s2;
        host.seal(msg, s2);
        s2[i] ^= 0x40;
        CHECK(!guest.open(s2, plain));
    }
    // Another room's key cannot open it.
    net::RoomCipher stranger;
    stranger.init(net::derive_room_secrets("ZZZZZZZZZZZZZZZZ"), D::GuestToHost);
    std::vector<uint8_t> s3;
    host.seal(msg, s3);
    CHECK(!stranger.open(s3, plain));
    CHECK(guest.open(s3, plain));

    // Out of order inside the window is fine, once; older than the window is not.
    std::vector<std::vector<uint8_t>> batch(70);
    for (auto& b : batch) host.seal(msg, b);
    CHECK(guest.open(batch[69], plain));
    CHECK(guest.open(batch[10], plain));   // 59 behind
    CHECK(!guest.open(batch[10], plain));
    CHECK(!guest.open(batch[2], plain));   // 67 behind: too old
    // The other side restarts with the same code: a new session, so no nonce
    // is ever repeated under one key; we follow it, and refuse the old one.
    CHECK(host.session() != guest.session());
    std::vector<uint8_t> old_session;
    guest.seal(msg, old_session);
    CHECK(host.open(old_session, plain));
    net::RoomCipher guest2;
    CHECK(guest2.init(secrets, D::GuestToHost) && guest2.session() != guest.session());
    std::vector<uint8_t> fresh1, fresh2, stale;
    guest2.seal(msg, fresh1);  // counter 1 again, but another session
    CHECK(host.open(fresh1, plain));
    guest.seal(msg, stale);    // the old session, new counter
    CHECK(!host.open(stale, plain));
    guest2.seal(msg, fresh2);
    CHECK(host.open(fresh2, plain));
    // A forged datagram with a made-up session does not move us off the real one.
    std::vector<uint8_t> forged = fresh2;
    forged[0] ^= 1;
    CHECK(!host.open(forged, plain));
    std::vector<uint8_t> fresh3;
    guest2.seal(msg, fresh3);
    CHECK(host.open(fresh3, plain));

    // Too big for the output buffer, or truncated.
    std::vector<uint8_t> tiny(2);
    std::vector<uint8_t> s4;
    host.seal(msg, s4);
    CHECK(!guest.open(s4, tiny));
    CHECK(!guest.open(std::span<const uint8_t>(s4.data(), 10), plain));
}

void test_relay_core() {
    namespace r = net::relay;
    r::RelayCore core;
    std::vector<std::string> events;
    core.on_event = [&](const std::string& e) { events.push_back(e); };
    std::vector<r::RelayCore::Out> out;
    const auto room = net::derive_room_secrets("01ABCDEFGHJKMNPQ").room_id;
    const net::Endpoint h{0x0100007F, 5000}, g{0x0100007F, 5001}, x{0x0100007F, 5002};
    auto status_of = [&](const r::RelayCore::Out& o) {
        auto f = r::decode(o.bytes);
        return f && f->type == r::Type::JoinAck ? static_cast<int>(f->body[0]) : -1;
    };
    auto type_of = [&](const r::RelayCore::Out& o) {
        auto f = r::decode(o.bytes);
        return f ? f->type : r::Type{};
    };
    uint32_t t = 1000;

    // A guest before any host: no room.
    core.on_datagram(g, r::encode_join(room, r::Role::Guest), t, out);
    CHECK(out.size() == 1 && out[0].to == g && status_of(out[0]) == int(r::Status::NoHost));
    out.clear();
    // A short Join (amplification guard) is ignored.
    auto short_join = r::encode_join(room, r::Role::Host);
    short_join.resize(r::kHeader + 1);
    core.on_datagram(h, short_join, t, out);
    CHECK(out.empty() && core.rooms() == 0);

    core.on_datagram(h, r::encode_join(room, r::Role::Host), t, out);
    CHECK(out.size() == 1 && status_of(out[0]) == int(r::Status::Ok) && core.rooms() == 1);
    out.clear();
    core.on_datagram(g, r::encode_join(room, r::Role::Guest), t, out);
    CHECK(out.size() == 2 && status_of(out[0]) == int(r::Status::Ok));
    CHECK(out.size() == 2 && out[1].to == h && type_of(out[1]) == r::Type::Peer);
    out.clear();
    // Both places taken: another host or guest is refused, nobody is replaced.
    core.on_datagram(x, r::encode_join(room, r::Role::Host), t, out);
    CHECK(out.size() == 1 && status_of(out[0]) == int(r::Status::RoomTaken));
    out.clear();
    {
        // 12-09: the relay says who holds a room's host place, never the room code.
        auto has = [&](const char* what) {
            return std::any_of(events.begin(), events.end(), [&](const std::string& e) { return e.find(what) != std::string::npos; });
        };
        CHECK(has("hosted by 127.0.0.1:5000"));
        CHECK(has("guest 127.0.0.1:5001"));
        CHECK(has("host place refused to 127.0.0.1:5002 - held by 127.0.0.1:5000"));
        CHECK(has("SAME ADDRESS"));
        CHECK(!has("01ABCDEFGHJKMNPQ"));
        const size_t n = events.size();
        core.on_datagram(x, r::encode_join(room, r::Role::Host), t + 1000, out);
        out.clear();
        CHECK(events.size() == n);  // once a minute per room
    }
    {
        // 12-09 (Alice): the same address after 3 s quiet is the same player (restart / mobile port change):
        // it takes the place at once; another address still waits for the full timeout.
        r::RelayCore c2;
        std::vector<r::RelayCore::Out> o2;
        const auto room2 = net::derive_room_secrets("02ABCDEFGHJKMNPQ").room_id;
        const net::Endpoint h1{0x0A00000A, 5000}, h2{0x0A00000A, 6000}, other{0x0B00000B, 5000};
        c2.on_datagram(h1, r::encode_join(room2, r::Role::Host), 1000, o2);
        o2.clear();
        c2.on_datagram(h2, r::encode_join(room2, r::Role::Host), 1000 + 1000, o2);
        CHECK(!o2.empty() && status_of(o2[0]) == int(r::Status::RoomTaken));  // still sending: a second copy
        o2.clear();
        c2.on_datagram(other, r::encode_join(room2, r::Role::Host), 1000 + r::RelayCore::kRebindMs + 500, o2);
        CHECK(!o2.empty() && status_of(o2[0]) == int(r::Status::RoomTaken));  // another address: not yet
        o2.clear();
        c2.on_datagram(h2, r::encode_join(room2, r::Role::Host), 1000 + r::RelayCore::kRebindMs + 500, o2);
        CHECK(!o2.empty() && status_of(o2[0]) == int(r::Status::Ok));  // same address, quiet: takes it
    }
    core.on_datagram(x, r::encode_join(room, r::Role::Guest), t, out);
    CHECK(out.size() == 1 && status_of(out[0]) == int(r::Status::RoomFull));
    out.clear();

    // Data goes to the other player only, unchanged; strangers are never answered.
    const uint8_t payload[3] = {9, 8, 7};
    core.on_datagram(h, r::encode(r::Type::Data, room, payload), t, out);
    CHECK(out.size() == 1 && out[0].to == g && type_of(out[0]) == r::Type::Forward);
    if (out.size() == 1) {
        auto f = r::decode(out[0].bytes);
        CHECK(f && f->body.size() == 3 && f->body[0] == 9);
    }
    out.clear();
    core.on_datagram(x, r::encode(r::Type::Data, room, payload), t, out);
    CHECK(out.empty());

    // Rate limit: a flood is cut after the burst.
    size_t forwarded = 0;
    for (int i = 0; i < 2000; ++i) {
        core.on_datagram(h, r::encode(r::Type::Data, room, payload), t, out);
        forwarded += out.size();
        out.clear();
    }
    CHECK(forwarded < 1000 && core.stats().rate_limited > 0);

    // The guest goes quiet: freed after the timeout, the host is told, then a new guest fits.
    t += r::RelayCore::kSlotTimeoutMs - 1000;
    core.on_datagram(h, r::encode_join(room, r::Role::Host), t, out);  // the host keeps alive
    out.clear();
    t += 2000;
    core.expire(t, out);
    CHECK(out.size() == 1 && out[0].to == h && type_of(out[0]) == r::Type::Peer);
    out.clear();
    core.on_datagram(x, r::encode_join(room, r::Role::Guest), t, out);
    CHECK(!out.empty() && status_of(out[0]) == int(r::Status::Ok));
    out.clear();
    // The host asking for the guest place in its own room leaves the host place
    // (one place per endpoint), so the room empties instead of holding it twice.
    {
        r::RelayCore c2;
        std::vector<r::RelayCore::Out> o2;
        c2.on_datagram(h, r::encode_join(room, r::Role::Host), t, o2);
        o2.clear();
        c2.on_datagram(h, r::encode_join(room, r::Role::Guest), t, o2);
        CHECK(c2.rooms() == 0 && o2.size() == 1 && status_of(o2[0]) == int(r::Status::NoHost));
    }
    // One address cannot host every room.
    {
        r::RelayCore c3;
        std::vector<r::RelayCore::Out> o3;
        int ok = 0;
        for (uint16_t i = 0; i < 20; ++i) {
            auto id = net::derive_room_secrets(net::generate_room_code()).room_id;
            c3.on_datagram(net::Endpoint{0x0200007F, static_cast<uint16_t>(6000 + i)},
                           r::encode_join(id, r::Role::Host), t, o3);
            ok += status_of(o3.back()) == int(r::Status::Ok);
        }
        CHECK(ok == r::RelayCore::kMaxHostedPerIp && c3.rooms() == size_t(ok));
        // Another address still gets one.
        c3.on_datagram(net::Endpoint{0x0300007F, 7000}, r::encode_join(room, r::Role::Host), t, o3);
        CHECK(status_of(o3.back()) == int(r::Status::Ok));
    }
    // Leaving empties the room.
    core.on_datagram(x, r::encode(r::Type::Leave, room), t, out);
    core.on_datagram(h, r::encode(r::Type::Leave, room), t, out);
    CHECK(core.rooms() == 0);
    // Garbage and other versions are dropped.
    const uint8_t junk[20] = {'C', 'D', 'R', 9};
    out.clear();
    core.on_datagram(h, junk, t, out);
    CHECK(out.empty());
}

void test_relay_transport_loopback() {
    // Two transports through a real relay socket on this PC, plus a stranger
    // with another code.
    if (!net::startup()) {
        CHECK(false);
        return;
    }
    net::UdpSocket relay_sock;
    CHECK(relay_sock.open(0, true));
    const auto relay_ep = net::Endpoint::loopback(relay_sock.local_port());
    net::relay::RelayCore core;
    std::vector<net::relay::RelayCore::Out> out;
    std::vector<uint8_t> rbuf(net::relay::kHeader + net::relay::kMaxPayload + 1);

    const std::string code = net::generate_room_code();
    net::RelayTransport host, guest, intruder;
    CHECK(host.open(relay_ep, code, true));
    CHECK(guest.open(relay_ep, code, false));
    CHECK(intruder.open(relay_ep, net::generate_room_code(), false));

    std::vector<uint8_t> buf(proto::kMaxPacketSize);
    auto pump = [&](uint32_t now) {
        host.poll(now);
        guest.poll(now);
        intruder.poll(now);
        for (int i = 0; i < 64; ++i) {
            net::Endpoint from;
            auto n = relay_sock.recv_from(from, rbuf, 1);
            if (!n) break;
            core.on_datagram(from, {rbuf.data(), *n}, now, out);
        }
        for (const auto& o : out) relay_sock.send_to(o.to, o.bytes);
        out.clear();
    };
    {
        // 0.5.145: server=127.0.0.1 with nothing answering there.
        net::UdpSocket dead;
        CHECK(dead.open(0, true));
        net::RelayTransport lone;
        CHECK(lone.open(net::Endpoint::loopback(dead.local_port()), code, true));
        CHECK(!lone.local_relay_silent());
        lone.poll(5000);
        CHECK(!lone.local_relay_silent());
        lone.poll(5000 + net::RelayTransport::kLocalSilentMs - 1);
        CHECK(!lone.local_relay_silent());
        lone.poll(5000 + net::RelayTransport::kLocalSilentMs);
        CHECK(lone.local_relay_silent());
        CHECK(!lone.fell_back());  // no fallback given: stays
    }
    {
        // 0.5.155: the same with a fallback: host and guest both end up on the relay that answers, and meet.
        net::UdpSocket dead;
        CHECK(dead.open(0, true));
        const auto dead_ep = net::Endpoint::loopback(dead.local_port());
        net::RelayTransport::Options o;
        o.fallback = relay_ep;
        const std::string code2 = net::generate_room_code();
        net::RelayTransport h, g;
        CHECK(h.open(dead_ep, code2, true, o) && g.open(dead_ep, code2, false, o));
        std::vector<uint8_t> b(proto::kMaxPacketSize);
        net::PeerAddr who;
        const uint32_t t0 = 100000;
        h.poll(t0);
        g.poll(t0);
        h.poll(t0 + net::RelayTransport::kLocalSilentMs - 1);
        CHECK(!h.fell_back() && !h.ready());
        uint32_t t = t0 + net::RelayTransport::kLocalSilentMs;
        for (int step = 0; step < 50 && !(h.peer_present() && g.peer_present()); ++step, t += 600) {
            h.poll(t);
            g.poll(t);
            for (int i = 0; i < 64; ++i) {
                net::Endpoint f;
                auto n = relay_sock.recv_from(f, rbuf, 1);
                if (!n) break;
                core.on_datagram(f, {rbuf.data(), *n}, 1, out);
            }
            for (const auto& x : out) relay_sock.send_to(x.to, x.bytes);
            out.clear();
            h.recv(who, b, 1);
            g.recv(who, b, 1);
        }
        CHECK(h.fell_back() && g.fell_back() && h.ready() && g.ready() && h.peer_present() && g.peer_present());
        CHECK(!h.local_relay_silent());
        // A relay here that answered once is kept, even when it goes quiet for longer than that.
        net::RelayTransport kept;
        o.fallback = dead_ep;
        CHECK(kept.open(relay_ep, net::generate_room_code(), true, o));
        uint32_t k = 1000;
        for (int step = 0; step < 50 && !kept.ready(); ++step) {
            kept.poll(k += 600);
            net::Endpoint f;
            while (auto n = relay_sock.recv_from(f, rbuf, 1)) core.on_datagram(f, {rbuf.data(), *n}, 1, out);
            for (const auto& x : out) relay_sock.send_to(x.to, x.bytes);
            out.clear();
            kept.recv(who, b, 1);
        }
        CHECK(kept.ready());
        kept.poll(k += 2 * net::RelayTransport::kLocalSilentMs);
        kept.poll(k += 600);
        CHECK(!kept.ready() && !kept.fell_back() && kept.local_relay_silent());
    }
    net::PeerAddr from;
    uint32_t now = 1;
    for (int step = 0; step < 50 && !(host.peer_present() && guest.peer_present()); ++step) {
        pump(now += 600);
        host.recv(from, buf, 1);
        guest.recv(from, buf, 1);
        intruder.recv(from, buf, 1);
    }
    CHECK(host.ready() && guest.ready() && host.peer_present() && guest.peer_present());
    CHECK(!intruder.ready());  // another code: nobody hosts that room
    CHECK(!host.local_relay_silent() && !intruder.local_relay_silent());  // joined; refused is an answer too
    {
        // 0.5.149: hosting on this PC's own relay with nobody coming.
        net::RelayTransport alone;
        CHECK(alone.open(net::Endpoint::loopback(relay_sock.local_port()), "TEST-ALON-E234", true));
        uint32_t t = now;
        for (int step = 0; step < 50 && !alone.ready(); ++step) {
            alone.poll(t += 600);
            pump(now += 600);
            alone.recv(from, buf, 1);
        }
        CHECK(alone.ready());
        alone.poll(t += 1);
        CHECK(!alone.local_relay_alone());
        const uint32_t start = t;
        while (t - start < net::RelayTransport::kLocalAloneMs + 600 && !alone.local_relay_alone()) {
            alone.poll(t += 600);
            pump(now += 600);
            alone.recv(from, buf, 1);
            host.recv(from, buf, 1);
            guest.recv(from, buf, 1);
        }
        CHECK(alone.local_relay_alone() && t - start >= net::RelayTransport::kLocalAloneMs - 601);
        CHECK(!host.local_relay_alone() && !guest.local_relay_alone());  // together the whole time
    }

    const std::vector<uint8_t> hello = {'h', 'i', 0, 1, 2};
    CHECK(guest.send(net::PeerAddr::relay(), hello));
    std::optional<size_t> got_host;
    for (int step = 0; step < 20 && !got_host; ++step) {
        pump(now += 10);
        got_host = host.recv(from, buf, 5);
    }
    CHECK(got_host && *got_host == hello.size() && from.kind == net::PeerAddr::Kind::Relay &&
          std::equal(hello.begin(), hello.end(), buf.begin()));

    // The biggest packet the session sends still fits after sealing.
    const std::vector<uint8_t> big(proto::kMaxPacketSize, 0xAB);
    CHECK(host.send(net::PeerAddr::relay(), big));
    std::optional<size_t> got_guest;
    for (int step = 0; step < 20 && !got_guest; ++step) {
        pump(now += 10);
        got_guest = guest.recv(from, buf, 5);
    }
    CHECK(got_guest && *got_guest == big.size() && buf[0] == 0xAB && buf[big.size() - 1] == 0xAB);
    CHECK(host.status().find("other player in the room") != std::string::npos);
    net::cleanup();
}

// 0.5.44: every refusal the relay can send has advice for the panel, in both languages; Ok has none.
void test_status_advice() {
    using S = net::relay::Status;
    CHECK(std::string(net::relay::status_advice(S::Ok, true)).empty());
    CHECK(std::string(net::relay::status_advice(S::Ok, false)).empty());
    for (auto s : {S::RoomTaken, S::NoHost, S::RoomFull, S::Busy, S::Kicked, S::Banned}) {
        const std::string en = net::relay::status_advice(s, true), es = net::relay::status_advice(s, false);
        CHECK(!en.empty() && !es.empty() && en != es);
    }
    CHECK(std::string(net::relay::status_advice(S::NoHost, true)).find("HOST") != std::string::npos);
    CHECK(std::string(net::relay::status_advice(S::RoomFull, true)).find("two players") != std::string::npos);
    CHECK(std::string(net::relay::status_advice(S::RoomFull, false)).find("dos jugadores") != std::string::npos);
}
