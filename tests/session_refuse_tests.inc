// The host's refuse list (ban list), disconnect / refusal reasons with the
// guest's retry rule, and the session after a silent drop. Included by tests.cpp.

void test_refuse_list_parse() {
    size_t skipped = 99;
    const auto list = parse_refuse_list(
        "\xEF\xBB\xBF# griefers\r\n"
        "76561198000000001\r\n"
        "  Griefer  \r\n"
        "\r\n"
        "   # indented comment\n"
        "12345\n"                                     // not 17 digits: a name
        "765611980000000012\n"                        // 18 digits: a name too
        "Name\twith tab\n"
        "this line is far too long to be a player name at all\n"
        "last-without-newline",
        &skipped);
    CHECK(list.steam_ids.size() == 1 && list.steam_ids[0] == 76561198000000001ULL);
    CHECK(list.names.size() == 5 && skipped == 1);
    CHECK(list.refuses("GRIEFER", 0) && list.refuses("griefer ", 0) && list.refuses("Last-Without-Newline", 0));
    CHECK(list.refuses("12345", 0) && list.refuses("name?with tab", 0));  // a tab arrives as '?'
    CHECK(!list.refuses("Grief", 0) && !list.refuses("", 0) && !list.refuses("Friend", 76561198000000002ULL));
    CHECK(list.refuses("Anyone", 76561198000000001ULL));
    CHECK(!list.refuses("Anyone", 0));
    CHECK(parse_refuse_list("").empty() && parse_refuse_list("# only comments\n\n").empty());
    // Bounded.
    std::string many;
    for (int i = 0; i < 1100; ++i) many += "p" + std::to_string(i) + "\n";
    size_t over = 0;
    CHECK(parse_refuse_list(many, &over).size() == kMaxRefuseEntries && over == 100);
}

// A host (Responder) and a guest (Initiator) wired back to back. `drop`
// loses everything in both directions (a cable pulled, no Bye).
struct SessionPair {
    std::vector<std::vector<uint8_t>> to_host, to_guest;
    std::vector<std::string> host_events, guest_events;
    bool drop = false;
    uint64_t guest_steam_id = 0;
    ClientSession host{"Host", 1, [this](const std::vector<uint8_t>& b) { if (!drop) to_guest.push_back(b); },
                       [this](const std::string& e) { host_events.push_back(e); }, ClientSession::Role::Responder};
    ClientSession guest;

    explicit SessionPair(std::string guest_name, uint32_t guest_build = 1)
        : guest(std::move(guest_name), guest_build,
                [this](const std::vector<uint8_t>& b) { if (!drop) to_host.push_back(b); },
                [this](const std::string& e) { guest_events.push_back(e); }) {}

    void step(uint32_t now) {
        host.tick(now);
        guest.tick(now);
        for (int i = 0; i < 4; ++i) {
            auto a = std::move(to_host);
            to_host.clear();
            for (auto& b : a) host.on_datagram(b, now, guest_steam_id);
            auto c = std::move(to_guest);
            to_guest.clear();
            for (auto& b : c) guest.on_datagram(b, now);
        }
    }
    void run(uint32_t& now, uint32_t until, uint32_t every = 50) {
        while (now < until) step(now += every);
    }
    static bool has(const std::vector<std::string>& ev, const std::string& what) {
        for (const auto& e : ev) {
            if (e.find(what) != std::string::npos) return true;
        }
        return false;
    }
    static size_t count(const std::vector<std::string>& ev, const std::string& what) {
        size_t n = 0;
        for (const auto& e : ev) n += e.find(what) != std::string::npos;
        return n;
    }
};

// A guest alone, fed by hand: how many Hellos it says in a time span.
struct LoneGuest {
    std::vector<proto::Packet> sent;
    std::vector<std::string> events;
    ClientSession s{"Guest", 1,
                    [this](const std::vector<uint8_t>& b) {
                        if (auto p = proto::decode(b)) sent.push_back(*p);
                    },
                    [this](const std::string& e) { events.push_back(e); }};
    size_t hellos() const {
        size_t n = 0;
        for (const auto& p : sent) n += std::holds_alternative<proto::Hello>(p.body);
        return n;
    }
    size_t hellos_between(uint32_t from, uint32_t to) {
        const size_t before = hellos();
        for (uint32_t t = from; t <= to; t += 10) s.tick(t);
        return hellos() - before;
    }
    void deliver(proto::Body body, uint32_t now) { s.on_datagram(proto::encode(make(std::move(body))), now); }
};

void test_session_refuse() {
    // The wire: Refused round-trips; an unknown reason reads as Unknown.
    {
        auto p = proto::decode(proto::encode(make(proto::Refused{proto::Reason::Kicked})));
        auto* r = p ? std::get_if<proto::Refused>(&p->body) : nullptr;
        CHECK(r && r->reason == proto::Reason::Kicked);
        auto odd = proto::encode(make(proto::Refused{}));
        odd.back() = 200;
        p = proto::decode(odd);
        r = p ? std::get_if<proto::Refused>(&p->body) : nullptr;
        CHECK(r && r->reason == proto::Reason::Unknown);
    }
    // Default: no list, everyone connects.
    {
        SessionPair s("Griefer");
        uint32_t now = 0;
        s.run(now, 500);
        CHECK(s.host.state() == ClientSession::State::Connected && s.guest.state() == ClientSession::State::Connected);
    }
    // A listed name: refused, told why, never connected, and stops asking.
    {
        SessionPair s("griefer");
        s.host.set_refuse_list(parse_refuse_list("Griefer\n"));
        uint32_t now = 0;
        s.run(now, 10000);
        CHECK(s.host.state() == ClientSession::State::Connecting && s.host.epoch() == 0);
        CHECK(s.guest.state() == ClientSession::State::Connecting && s.guest.epoch() == 0);
        CHECK(s.host.stats().refused == 1 && s.guest.stats().refusals == 1);
        CHECK(s.guest.retry_stopped() && s.guest.last_reason() == proto::Reason::Banned);
        CHECK(s.guest.peer_problem().find("banned by host") != std::string::npos);
        CHECK(SessionPair::count(s.guest_events, "banned by host") == 1);
        CHECK(SessionPair::has(s.host_events, "refused 'griefer'"));
        CHECK(!SessionPair::has(s.host_events, "connected to peer"));
        // Once the host takes them off the list and the player asks again, they get in.
        s.host.set_refuse_list({});
        s.guest.retry_again();
        s.run(now, now + 300);
        CHECK(s.guest.state() == ClientSession::State::Connected && !s.guest.retry_stopped());
    }
    // Answers are rate-limited: a burst of Hellos gets one Refused, no bigger than a Hello.
    {
        std::vector<proto::Packet> sent;
        ClientSession host("Host", 1, [&](const std::vector<uint8_t>& b) { if (auto p = proto::decode(b)) sent.push_back(*p); },
                           {}, ClientSession::Role::Responder);
        host.set_refuse_list(parse_refuse_list("Griefer"));
        for (uint32_t i = 0; i < 10; ++i) host.on_datagram(proto::encode(make(proto::Hello{"Griefer", 1, 100 + i})), 1000 + i);
        CHECK(sent.size() == 1 && std::holds_alternative<proto::Refused>(sent[0].body));
        CHECK(proto::encode(sent[0]).size() <= proto::encode(make(proto::Hello{"Griefer", 1, 1})).size());
        CHECK(host.stats().refused == 10);
    }
    // By SteamID: the same name gets in from another account.
    {
        SessionPair s("Friend");
        s.host.set_refuse_list(parse_refuse_list("76561198000000001"));
        s.guest_steam_id = 76561198000000001ULL;
        uint32_t now = 0;
        s.run(now, 2000);
        CHECK(s.host.state() == ClientSession::State::Connecting && s.guest.stats().refusals == 1);
        s.guest_steam_id = 76561198000000002ULL;
        s.guest.retry_again();
        s.run(now, 3000);
        CHECK(s.host.state() == ClientSession::State::Connected && s.guest.state() == ClientSession::State::Connected);
        CHECK(s.guest.peer_problem().empty());  // the Welcome cleared it
    }
    // Others still connect while one name is listed.
    {
        SessionPair s("Friend");
        s.host.set_refuse_list(parse_refuse_list("Griefer\n76561198000000001"));
        uint32_t now = 0;
        s.run(now, 500);
        CHECK(s.host.state() == ClientSession::State::Connected && s.host.peer_name() == "Friend");
    }
    // Another mod build: only a warning by default; refused when the host requires the same build.
    {
        SessionPair s("Friend", 2);
        uint32_t now = 0;
        s.run(now, 500);
        CHECK(s.host.state() == ClientSession::State::Connected);
        SessionPair t("Friend", 2);
        t.host.set_require_same_build(true);
        now = 0;
        t.run(now, 8000);
        CHECK(t.host.state() == ClientSession::State::Connecting && t.guest.retry_stopped() &&
              t.guest.last_reason() == proto::Reason::BuildMismatch && t.guest.stats().refusals == 1);
        SessionPair peer_tool("Friend", 0);  // build 0 = cdmp_peer: never a mismatch
        peer_tool.host.set_require_same_build(true);
        now = 0;
        peer_tool.run(now, 500);
        CHECK(peer_tool.host.state() == ClientSession::State::Connected);
    }
    // Duplicate identity, as the host's player list says (phase 2 hook).
    {
        SessionPair s("Twin");
        s.host.set_identity_in_use([](const std::string& name, uint64_t) { return name == "Twin"; });
        uint32_t now = 0;
        s.run(now, 3000);
        CHECK(s.host.state() == ClientSession::State::Connecting && s.guest.retry_stopped() &&
              s.guest.last_reason() == proto::Reason::DuplicateIdentity);
        CHECK(s.guest.peer_problem().find("same name or Steam account") != std::string::npos);
    }
    // A Refused is only taken by a guest that is still connecting; a host ignores it.
    {
        std::vector<std::string> ev;
        ClientSession host("Host", 1, [](const std::vector<uint8_t>&) {}, [&](const std::string& e) { ev.push_back(e); },
                           ClientSession::Role::Responder);
        host.on_datagram(proto::encode(make(proto::Refused{})), 10);
        CHECK(host.stats().rejected == 1 && host.stats().refusals == 0 && host.peer_problem().empty());
        LoneGuest g;
        g.s.tick(0);
        g.deliver(proto::Welcome{"Host"}, 10);
        g.deliver(proto::Refused{proto::Reason::Banned}, 20);
        CHECK(g.s.state() == ClientSession::State::Connected && !g.s.retry_stopped());
    }
    // A transport answers for the session (the host already has its player).
    {
        auto p = proto::decode(ClientSession::refusal_packet(proto::Reason::RoomFull));
        CHECK(p && std::get_if<proto::Refused>(&p->body) &&
              std::get<proto::Refused>(p->body).reason == proto::Reason::RoomFull);
    }
}

// Every reason, as a Refused while connecting and as a Bye while connected:
// does the guest keep saying Hello (with its backoff) or stop?
void test_session_reasons() {
    using R = proto::Reason;
    struct Row {
        R reason;
        bool stops;
    };
    const Row table[] = {{R::Unknown, false},        {R::Timeout, false}, {R::PeerQuit, false},
                         {R::VersionMismatch, true}, {R::BuildMismatch, true}, {R::RoomFull, false},
                         {R::Kicked, true},          {R::Banned, true},   {R::DuplicateIdentity, true}};
    static_assert(sizeof table / sizeof table[0] == proto::kMaxReason + 1, "one row per reason");
    for (const Row& row : table) {
        CHECK(proto::reason_stops_retry(row.reason) == row.stops);
        CHECK(std::string(proto::reason_text(row.reason)) != "");
        // The wire keeps the reason, in Bye and in Refused.
        auto b = proto::decode(proto::encode(make(proto::Bye{row.reason})));
        CHECK(b && std::get_if<proto::Bye>(&b->body) && std::get<proto::Bye>(b->body).reason == row.reason);

        // Refused while connecting.
        LoneGuest g;
        g.s.tick(0);
        g.deliver(proto::Refused{row.reason}, 100);
        CHECK(g.s.last_reason() == row.reason && g.s.retry_stopped() == row.stops);
        const size_t later = g.hellos_between(200, 20000);
        CHECK(row.stops ? later == 0 : later >= 4);
        CHECK(!row.stops || g.s.peer_problem().find(proto::reason_text(row.reason)) != std::string::npos);

        // Bye while connected.
        LoneGuest c;
        c.s.tick(0);
        c.deliver(proto::Welcome{"Host"}, 10);
        c.deliver(proto::Bye{row.reason}, 100);
        CHECK(c.s.state() == ClientSession::State::Connecting && c.s.retry_stopped() == row.stops);
        const size_t after_bye = c.hellos_between(100, 20000);
        CHECK(row.stops ? after_bye == 0 : after_bye >= 4);
        if (row.stops) CHECK(c.s.last_reason() == row.reason);
    }
    // VersionMismatch is learnt from the host's Welcome of another protocol.
    {
        LoneGuest g;
        g.s.tick(0);
        proto::Packet w;
        w.body = proto::Welcome{"OldHost"};
        auto bytes = proto::encode(w);
        bytes[4] = static_cast<uint8_t>(proto::kVersion - 1);
        g.s.on_datagram(bytes, 50);
        CHECK(g.s.retry_stopped() && g.s.last_reason() == proto::Reason::VersionMismatch);
        CHECK(g.hellos_between(100, 20000) == 0);
    }
    // A stop learnt from the relay (kicked there): no more Hellos.
    {
        LoneGuest g;
        g.s.tick(0);
        g.deliver(proto::Welcome{"Host"}, 10);
        g.s.stop(proto::Reason::Kicked, 50);
        CHECK(g.s.state() == ClientSession::State::Connecting && g.s.retry_stopped());
        CHECK(g.hellos_between(100, 20000) == 0);
        g.s.retry_again();
        CHECK(g.hellos_between(20010, 20020) == 1);
    }
    // Backoff: 1 s, 2 s, ... up to 5 s between Hellos; reset by a success.
    {
        LoneGuest g;
        std::vector<uint32_t> at;
        for (uint32_t t = 0; t <= 30000; t += 10) {
            const size_t n = g.hellos();
            g.s.tick(t);
            if (g.hellos() != n) at.push_back(t);
        }
        CHECK(at.size() >= 8);
        if (at.size() >= 8) {
            CHECK(at[1] - at[0] == 1000 && at[2] - at[1] == 2000 && at[3] - at[2] == 3000 && at[4] - at[3] == 4000);
            CHECK(at[5] - at[4] == 5000 && at[6] - at[5] == 5000 && at[7] - at[6] == 5000);
        }
        g.deliver(proto::Welcome{"Host"}, 30005);
        g.deliver(proto::Bye{proto::Reason::PeerQuit}, 30010);
        std::vector<uint32_t> again;
        for (uint32_t t = 30020; t <= 34000; t += 10) {
            const size_t n = g.hellos();
            g.s.tick(t);
            if (g.hellos() != n) again.push_back(t);
        }
        CHECK(again.size() >= 3 && again[1] - again[0] == 1000 && again[2] - again[1] == 2000);
    }
    // Compatibility: a Bye with a reason is followed by a plain one. An old
    // peer drops the first (it reads Bye as empty) and acts on the second; a
    // new one acts on the first and ignores the second. Reordered, the reason
    // still lands.
    {
        std::vector<std::vector<uint8_t>> wire;
        ClientSession host("Host", 1, [&](const std::vector<uint8_t>& b) { wire.push_back(b); }, {},
                           ClientSession::Role::Responder);
        host.on_datagram(proto::encode(make(proto::Hello{"Guest", 1, 7})), 0);
        wire.clear();
        host.disconnect(100, proto::Reason::Kicked);
        CHECK(wire.size() == 2);
        if (wire.size() == 2) {
            CHECK(wire[0].size() == proto::kHeaderSize + 1 && wire[1].size() == proto::kHeaderSize);
            auto plain = proto::decode(wire[1]);
            CHECK(plain && std::get<proto::Bye>(plain->body).reason == proto::Reason::Unknown);
            for (int order = 0; order < 2; ++order) {
                LoneGuest g;
                g.s.tick(0);
                g.deliver(proto::Welcome{"Host"}, 10);
                g.s.on_datagram(wire[order], 200);
                g.s.on_datagram(wire[1 - order], 201);
                CHECK(g.s.retry_stopped() && g.s.last_reason() == proto::Reason::Kicked);
            }
            // A plain Bye on its own: Unknown, keep trying.
            LoneGuest g;
            g.s.tick(0);
            g.deliver(proto::Welcome{"Host"}, 10);
            g.s.on_datagram(wire[1], 200);
            CHECK(!g.s.retry_stopped() && g.s.last_reason() == proto::Reason::Unknown);
        }
        // The default reason of disconnect() is PeerQuit, which does not stop the other side.
        ClientSession h2("Host", 1, [&](const std::vector<uint8_t>& b) { wire.push_back(b); }, {},
                         ClientSession::Role::Responder);
        h2.on_datagram(proto::encode(make(proto::Hello{"Guest", 1, 7})), 0);
        wire.clear();
        h2.disconnect(100);
        auto first = wire.empty() ? std::nullopt : proto::decode(wire[0]);
        CHECK(first && std::get<proto::Bye>(first->body).reason == proto::Reason::PeerQuit);
    }
}

// cdmp_peer --drop-after: the other side goes silent (no Bye). Both sides
// time out, keep trying, and connect again with a new epoch once the link
// is back; a short drop does not disconnect at all.
void test_session_silent_drop() {
    SessionPair s("Guest");
    uint32_t now = 0;
    s.run(now, 1000);
    CHECK(s.host.state() == ClientSession::State::Connected && s.guest.state() == ClientSession::State::Connected);
    const uint32_t epoch_h = s.host.epoch(), epoch_g = s.guest.epoch();

    // Shorter than the timeout (pings flow every second): still connected, same epoch.
    s.run(now, now + 1500);
    s.drop = true;
    s.run(now, now + ClientSession::kTimeoutMs - 2000);
    s.drop = false;
    s.run(now, now + 1500);
    CHECK(s.host.state() == ClientSession::State::Connected && s.guest.state() == ClientSession::State::Connected);
    CHECK(s.host.epoch() == epoch_h && s.guest.epoch() == epoch_g);

    // Longer: both notice, the guest keeps saying Hello into the void...
    s.drop = true;
    s.run(now, now + ClientSession::kTimeoutMs + 2000);
    CHECK(s.host.state() == ClientSession::State::Connecting && s.guest.state() == ClientSession::State::Connecting);
    CHECK(SessionPair::has(s.guest_events, "timed out"));
    CHECK(s.guest.last_reason() == proto::Reason::Timeout && !s.guest.retry_stopped());
    const uint64_t hellos_sent = s.guest.stats().sent;
    s.run(now, now + 6000);
    CHECK(s.guest.stats().sent >= hellos_sent + 2);  // retries go on while dropped
    // ...and is back in within one backoff step (at most 5 s) of the link returning.
    s.drop = false;
    s.run(now, now + ClientSession::kMaxHelloRetryMs + 200);
    CHECK(s.host.state() == ClientSession::State::Connected && s.guest.state() == ClientSession::State::Connected);
    CHECK(s.host.epoch() == epoch_h + 1 && s.guest.epoch() == epoch_g + 1);
    CHECK(s.guest.last_reason() == proto::Reason::Unknown);  // reset by the success
    // The reliable channel works again after the reconnection.
    std::vector<uint8_t> got;
    s.host.set_game_handlers({}, [&](const ReliableChannel::Message& m, uint32_t) { got = m.bytes; });
    CHECK(s.guest.send_reliable(proto::RelKind::Despawn, {1, 2, 3, 4}, now));
    s.run(now, now + 200);
    CHECK(got == std::vector<uint8_t>({1, 2, 3, 4}));
}
