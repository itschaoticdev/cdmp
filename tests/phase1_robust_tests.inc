// Phase 1 (robustness): playout delay, traffic stats, peer loading notice,
// save backup rotation, exit marker, session timeout setter. Included by tests.cpp.

void test_playout_delay() {
    {
        // Nothing measured: the cap. Then down towards jitter x1.15 + 8, at most 10 % of the time.
        PlayoutDelay d(120, 300);
        CHECK(d.current() == 300 && d.target() == 300);
        uint32_t t = 0;
        for (; t <= 1000; t += 20) d.add_lateness(t % 100 == 0 ? 40 : 10, t);
        CHECK(d.worst() == 40);
        CHECK(d.target() == 120);  // 40 x 1.15 + 8 = 54, below the floor
        d.update(1000);           // first update: only starts the clock
        CHECK(d.current() == 300);
        d.add_lateness(10, 1050);
        d.update(1100);  // 100 ms passed: 10 ms at most
        CHECK(d.current() == 290);
        for (t = 1100; t <= 5000; t += 20) {
            d.add_lateness(10, t);
            d.update(t);
        }
        CHECK(d.current() == 120);
        // A worse network: the target rises with it, and so does the delay (glides).
        for (; t <= 6000; t += 20) {
            d.add_lateness(t == 5500 ? 200 : 10, t);
            d.update(t);
        }
        CHECK(d.target() == 238);  // 200 x 1.15 + 8
        CHECK(d.current() > 120 && d.current() < 238);
        for (; t <= 9000; t += 20) {
            d.add_lateness(10, t);
            d.update(t);
        }
        CHECK(d.current() == 238);
    }
    {
        // Worst of the current or previous 10 s window, then forgotten.
        PlayoutDelay d(0, 300);
        d.add_lateness(100, 0);
        for (uint32_t t = 100; t < 19000; t += 100) d.add_lateness(5, t);
        CHECK(d.worst() == 100);  // previous window
        for (uint32_t t = 19000; t < 21000; t += 100) d.add_lateness(5, t);
        CHECK(d.worst() == 5);
        CHECK(d.target() == 13);  // 5 x 1.15 + 8 (integer)
    }
    {
        // floor == cap: the old fixed delay, whatever the network does.
        PlayoutDelay d(300, 300);
        for (uint32_t t = 0; t < 3000; t += 20) {
            d.add_lateness(5, t);
            CHECK(d.update(t) == 300);
        }
        PlayoutDelay high(500, 300);  // a floor above the cap is the cap
        CHECK(high.floor_ms() == 300 && high.update(0) == 300);
    }
    {
        // Snap: a teleport, or more than 300 ms off.
        PlayoutDelay d(100, 1000);
        d.update(0);
        for (uint32_t t = 0; t < 500; t += 20) d.add_lateness(10, t);
        CHECK(d.target() == 100);
        CHECK(d.update(500) == 100);  // 1000 -> 100: 900 off, snapped
        CHECK(d.snaps() == 1);
        PlayoutDelay e(100, 300);
        e.update(0);
        for (uint32_t t = 0; t < 500; t += 20) e.add_lateness(10, t);
        CHECK(!e.observe_position(0, 0, 0));
        CHECK(!e.observe_position(10, 0, 0));
        CHECK(e.update(520) == 248);  // glides: 300 - 10 % of 520
        CHECK(e.observe_position(10, 0, 20));  // 20 m: a teleport
        CHECK(e.teleports() == 1);
        CHECK(e.update(540) == 100);  // snapped
    }
    {
        // A gap > 250 ms holds the delay, and the first lateness after it is the stall, not jitter.
        PlayoutDelay d(50, 300);
        d.update(0);
        for (uint32_t t = 0; t <= 400; t += 20) {
            d.add_lateness(10, t);
            d.update(t);
        }
        const uint32_t before = d.current();
        CHECK(!d.holding(500));
        CHECK(d.holding(700));
        CHECK(d.update(700) == before);  // no events for 300 ms: held
        d.add_lateness(280, 700);         // the stalled packet
        CHECK(d.worst() == 10);
        CHECK(d.gaps() == 1);
        d.add_lateness(30, 720);  // after it: counted again
        CHECK(d.worst() == 30);
    }
    {
        // reset(): back to the cap; negative lateness counts as 0.
        PlayoutDelay d(20, 300);
        d.add_lateness(-50, 0);
        CHECK(d.worst() == 0 && d.target() == 20);
        d.reset();
        CHECK(d.current() == 300 && !d.worst());
    }
}

std::vector<uint8_t> datagram(proto::Body body, uint32_t seq) {
    proto::Packet p;
    p.seq = seq;
    p.body = std::move(body);
    return proto::encode(p);
}

void test_traffic_stats() {
    using T = TrafficStats;
    {
        const auto ev = datagram(proto::GameEvent{proto::EventKind::Move, std::vector<uint8_t>(100, 1)}, 1);
        auto c = T::classify(ev);
        CHECK(c && c->key == T::make_key(T::kEvent, 1) && c->payload == 100 && c->seq == 1);
        proto::RelData rd;
        rd.kind = proto::RelKind::Loading;
        rd.chunk = {1};
        c = T::classify(datagram(rd, 2));
        CHECK(c && c->key == T::make_key(T::kReliable, 9) && c->payload == 1);
        c = T::classify(datagram(proto::Pong{1234}, 3));
        CHECK(c && c->key == T::make_key(T::kControl) && c->pong_origin == 1234u);
        c = T::classify(datagram(proto::RelAck{5, 0}, 4));
        CHECK(c && c->key == T::make_key(T::kAck) && c->payload == 0);
        CHECK(!T::classify(std::vector<uint8_t>{1, 2, 3}));
        CHECK(T::key_name(T::make_key(T::kEvent, 1)) == "ev:Move");
        CHECK(T::key_name(T::make_key(T::kReliable, 9)) == "rel:Loading");
        CHECK(T::key_name(T::make_key(T::kEvent, 200)) == "ev:200");
    }
    {
        auto s = std::make_unique<T>();
        s->set_link_overhead(28, true);
        const auto move = datagram(proto::GameEvent{proto::EventKind::Move, std::vector<uint8_t>(500, 0)}, 0);
        const auto rot = datagram(proto::GameEvent{proto::EventKind::Rotate, std::vector<uint8_t>(100, 0)}, 0);
        s->tick(0);
        for (int i = 0; i < 40; ++i) s->add(true, move, 10 + i * 20);
        for (int i = 0; i < 5; ++i) s->add(true, rot, 10 + i * 20);
        // Received: seq 1..20 with 5, 6, 7 missing (a streak of 3), 12 late.
        uint32_t t = 100;
        for (uint32_t seq : {1u, 2u, 3u, 4u, 8u, 9u, 10u, 11u, 13u, 12u, 14u}) {
            s->add(false, datagram(proto::PlayerState{}, seq), t += 10);
        }
        s->add(false, datagram(proto::Pong{900}, 15), 940);  // 40 ms
        s->tick(1000);
        const auto& w = s->last_second();
        CHECK(w.rows.size() == 4);  // Move, Rotate sent; State, Control (pong) received
        CHECK(w.rows[0].key == T::make_key(T::kEvent, 1));  // most bytes first
        CHECK(w.rows[0].sent.packets == 40 && w.rows[0].sent.payload == 40 * 500);
        CHECK(w.rows[0].sent.wire == 40 * (move.size() + 28));
        CHECK(w.sent.packets == 45);
        CHECK(w.received.packets == 12);
        CHECK(w.lost == 3);  // 5, 6, 7 (12 was late, given back)
        CHECK(w.max_loss_streak == 3);
        CHECK(s->ping_percentile(50, 1000) == 40u);
        const auto top = T::describe_top(w, 5);
        CHECK(top.find("ev:Move") == 0);
        // A restarted peer (seq far away) is not a loss.
        s->add(false, datagram(proto::PlayerState{}, 900000), 1100);
        s->add(false, datagram(proto::PlayerState{}, 900001), 1120);
        s->tick(2000);
        CHECK(s->last_second().lost == 0);
        // The 30 s window and its log line.
        CHECK(!s->take_long_ready());
        s->tick(30000);
        CHECK(s->take_long_ready() && !s->take_long_ready());
        CHECK(s->last_long().lost == 3 && s->last_long().sent.packets == 45);
        const auto line = s->log_line(30000);
        CHECK(line.find("Traffic 30 s") == 0 && line.find("top: ev:Move") != std::string::npos);
        CHECK(line.find("lost 3") != std::string::npos);
    }
    {
        // Percentiles: nearest rank over the last 30 s.
        auto s = std::make_unique<T>();
        for (uint32_t i = 1; i <= 20; ++i) s->add(false, datagram(proto::Pong{i * 1000 - i}, i), i * 1000);
        CHECK(s->ping_percentile(50, 20000) == 10u);
        CHECK(s->ping_percentile(95, 20000) == 19u);
        CHECK(s->ping_percentile(100, 20000) == 20u);
        CHECK(!s->ping_percentile(50, 100000));  // all older than 30 s
    }
}

void test_peer_loading() {
    PeerLoadWatch w(5000);
    CHECK(w.timeout_ms(0) == 5000);
    CHECK(!w.on_notice(false, 10));  // an end without a start: nothing
    CHECK(w.on_notice(true, 100));
    CHECK(w.peer_loading() && w.timeout_ms(200) == 60000);
    CHECK(!w.on_notice(true, 150));  // repeated
    CHECK(w.timeout_ms(30000) == 60000);
    CHECK(w.on_notice(false, 40000));
    w.on_traffic(40000);  // the notice's own datagram is not "traffic again"
    CHECK(!w.peer_loading() && w.timeout_ms(40500) == 60000);
    CHECK(w.timeout_ms(41000) == 60000);  // nothing after the end yet
    w.on_traffic(41200);
    CHECK(w.timeout_ms(41300) == 5000);  // flowing again for 1 s: restored
    CHECK(w.state() == PeerLoadWatch::State::Idle);
    // No traffic after the end: 10 s grace at most.
    w.on_notice(true, 50000);
    w.on_notice(false, 60000);
    CHECK(w.timeout_ms(69000) == 60000);
    CHECK(w.timeout_ms(70000) == 5000);
    // Traffic, but stale (silence > 1 s): still raised.
    w.on_notice(true, 80000);
    w.on_notice(false, 81000);
    w.on_traffic(81100);
    CHECK(w.timeout_ms(83000) == 60000);
    // Traffic right after the end, but not yet a second since: still raised.
    w.on_notice(true, 90000);
    w.on_notice(false, 91000);
    w.on_traffic(91100);
    CHECK(w.timeout_ms(91200) == 60000);
    w.on_traffic(92000);
    CHECK(w.timeout_ms(92050) == 5000);
    // A start that never ends: raised for 5 min at most.
    PeerLoadWatch x(5000);
    x.on_notice(true, 0);
    CHECK(x.timeout_ms(PeerLoadWatch::kMaxLoadingMs - 1) == 60000);
    CHECK(x.timeout_ms(PeerLoadWatch::kMaxLoadingMs) == 5000 && x.expired() == 1);
    // A debugger session's base above 60 s stays.
    PeerLoadWatch dbg(3600000);
    dbg.on_notice(true, 0);
    CHECK(dbg.timeout_ms(10) == 3600000);
    // reset(); wire format.
    x.on_notice(true, 10);
    x.reset();
    CHECK(!x.peer_loading() && x.timeout_ms(20) == 5000);
    CHECK(PeerLoadWatch::decode(PeerLoadWatch::encode(true)) == true);
    CHECK(PeerLoadWatch::decode(PeerLoadWatch::encode(false)) == false);
    CHECK(!PeerLoadWatch::decode(std::vector<uint8_t>{2}));
    CHECK(!PeerLoadWatch::decode(std::vector<uint8_t>{1, 0}));
    CHECK(!PeerLoadWatch::decode(std::vector<uint8_t>{}));
}

void test_session_timeout_setter() {
    Harness h;
    h.session.tick(0);
    h.deliver(proto::Welcome{"peer"}, 10);
    CHECK(h.session.timeout_ms() == ClientSession::kTimeoutMs);
    h.session.set_timeout_ms(60000);
    h.session.tick(10 + ClientSession::kTimeoutMs + 100);
    CHECK(h.session.state() == ClientSession::State::Connected);  // raised: still there
    h.session.tick(10 + 59000);
    CHECK(h.session.state() == ClientSession::State::Connected);
    h.session.set_timeout_ms(ClientSession::kTimeoutMs);
    h.session.tick(10 + 59001);
    CHECK(h.session.state() == ClientSession::State::Connecting);  // back to 5 s: long silent
    h.session.set_timeout_ms(0);  // nonsense: clamped
    CHECK(h.session.timeout_ms() >= 1000);
}

void test_session_loading_kind_is_new() {
    // Loading is a known kind now; an older build (kMaxRelKind 8) acknowledges
    // and drops it, which is what made a protocol bump unnecessary.
    // 0.5.69: Chat (10) came after it the same way.
    // 0.5.114: Mods (13) and Plugin (14) the same way; Game (12) was the newest an older build knows.
    static_assert(static_cast<uint8_t>(proto::RelKind::Plugin) == proto::kMaxRelKind);
    static_assert(static_cast<uint8_t>(proto::RelKind::Game) == 12);
    static_assert(static_cast<uint8_t>(proto::RelKind::Loading) < proto::kMaxRelKind);
    static_assert(static_cast<uint8_t>(proto::RelKind::Loading) > 8);
    Harness h;
    h.session.tick(0);
    h.deliver(proto::Welcome{"peer"}, 10);
    int got = 0;
    h.session.set_game_handlers({}, [&](const ReliableChannel::Message& m, uint32_t) {
        got += m.kind == proto::RelKind::Loading;
    });
    proto::RelData rd;
    rd.stream = 1;
    rd.msg_id = 1;
    rd.kind = proto::RelKind::Loading;
    rd.chunk = PeerLoadWatch::encode(true);
    h.deliver(rd, 20);
    CHECK(got == 1 && h.session.stats().unknown_kinds == 0);
    rd.msg_id = 2;
    rd.kind = static_cast<proto::RelKind>(proto::kMaxRelKind + 1);  // a newer one still drops
    h.deliver(rd, 30);
    CHECK(got == 1 && h.session.stats().unknown_kinds == 1);
}

void test_save_backup() {
    namespace fs = std::filesystem;
    namespace sb = save_backup;
    CHECK(sb::stamp(2026, 11, 30, 9, 5, 7) == "20261130-090507");
    CHECK(sb::is_backup_name("20261130-090507"));
    CHECK(sb::is_backup_name("20261130-090507-2"));
    CHECK(!sb::is_backup_name("20261130-090507.partial"));
    CHECK(!sb::is_backup_name("20261130_090507"));
    CHECK(!sb::is_backup_name("my saves"));
    CHECK(!sb::is_backup_name("20261130-090507-"));
    CHECK(!sb::is_backup_name("20261130-090507-2x"));
    {
        const auto r = sb::to_remove({"20261101-000000", "20261103-000000", "notes", "20261102-000000",
                                      "20261103-000000-2", "20261104-000000", "20261105-000000"},
                                     5);
        CHECK(r.size() == 1 && r[0] == "20261101-000000");
        const auto r2 = sb::to_remove({"20261103-000000", "20261103-000000-2", "20261103-000000-10"}, 1);
        CHECK(r2.size() == 2 && r2[0] == "20261103-000000-2" && r2[1] == "20261103-000000");
        CHECK(sb::to_remove({"a", "b"}, 0).empty());
    }
    // On a real temporary folder.
    std::error_code ec;
    const fs::path base = fs::temp_directory_path() / ("cdmp_save_backup_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::remove_all(base, ec);
    const fs::path save = base / "save", root = base / "save_cdmp_backups";
    CHECK(sb::run(save, root, "20261130-100000").status == sb::Result::Status::NoSave);
    CHECK(!fs::exists(root));
    fs::create_directories(save / "slot1");
    {
        std::ofstream f(save / "slot1" / "save.bin", std::ios::binary);
        f << "hello save";
        CHECK(f.good());
    }
    fs::create_directories(root / "keep me");               // not ours: never touched
    fs::create_directories(root / "20261101-000000.partial");  // a copy cut short: removed
    for (int i = 1; i <= 5; ++i) fs::create_directories(root / sb::stamp(2026, 11, i + 10, 0, 0, 0));
    auto r = sb::run(save, root, "20261130-100000");
    CHECK(r.status == sb::Result::Status::Done && r.name == "20261130-100000");
    CHECK(r.files == 1 && r.bytes == 10);
    CHECK(fs::exists(root / "20261130-100000" / "slot1" / "save.bin"));
    CHECK(fs::exists(root / "keep me"));
    CHECK(!fs::exists(root / "20261101-000000.partial"));
    CHECK(r.removed.size() == 1 && r.removed[0] == "20261111-000000");
    CHECK(!fs::exists(root / "20261111-000000") && fs::exists(root / "20261112-000000"));
    // Same second again: "-2", and the oldest goes.
    r = sb::run(save, root, "20261130-100000");
    CHECK(r.status == sb::Result::Status::Done && r.name == "20261130-100000-2");
    CHECK(fs::exists(root / "20261130-100000") && fs::exists(root / "20261130-100000-2"));
    CHECK(r.removed.size() == 1 && r.removed[0] == "20261112-000000");
    // An older stamp than all the rest (clock went back): it still stays.
    r = sb::run(save, root, "20200101-000000");
    CHECK(r.status == sb::Result::Status::Done && fs::exists(root / "20200101-000000"));
    size_t ours = 0;
    for (const auto& e : fs::directory_iterator(root)) ours += sb::is_backup_name(e.path().filename().string());
    CHECK(ours == 5);
    // Too big: nothing copied.
    CHECK(sb::run(save, root, "20261130-110000", 5, 5).status == sb::Result::Status::TooBig);
    CHECK(!fs::exists(root / "20261130-110000"));
    fs::remove_all(base, ec);
}

void test_exit_marker() {
    namespace em = exit_marker;
    em::Marker m;
    m.clean = false;
    m.uptime_s = 3725;
    m.state = "connected to 'Bob'\nas guest";  // a line break never splits the file
    m.version = "0.4.7 (build 1234ABCD)";
    m.started = "2026-11-30 15:00:00";
    m.faults = 2;
    const auto text = em::format(m);
    const auto back = em::parse(text);
    CHECK(back && !back->clean && back->uptime_s == 3725 && back->faults == 2);
    CHECK(back && back->state == "connected to 'Bob' as guest" && back->version == m.version);
    CHECK(em::unclean_note(back) ==
          "previous run did not exit cleanly (ran at least 1 h 02 m, last state connected to 'Bob' as guest, 2 fault "
          "line(s) logged, started 2026-11-30 15:00:00, 0.4.7 (build 1234ABCD))");
    m.clean = true;
    CHECK(em::unclean_note(em::parse(em::format(m))).empty());
    CHECK(em::unclean_note(std::nullopt).empty());
    CHECK(!em::parse("garbage"));
    CHECK(!em::parse("cdmp-exit 1\nuptime_s=5\n"));  // no clean line: not trusted
    const auto crlf = em::parse("cdmp-exit 1\r\nclean=0\r\nuptime_s=42\r\nstate=\r\nfuture=x\r\n");
    CHECK(crlf && !crlf->clean && crlf->uptime_s == 42);
    CHECK(em::unclean_note(crlf) == "previous run did not exit cleanly (ran at least 42 s, last state unknown)");
    CHECK(em::duration(125) == "2 m 05 s");
    // 0.5.99: where the last fault was.
    em::Marker f;
    f.faults = 1;
    f.last_fault = "CharacterCreator.asi+0x604F0 (another mod)";
    const auto fb = em::parse(em::format(f));
    CHECK(fb && fb->last_fault == f.last_fault);
    CHECK(em::unclean_note(fb).find("1 fault line(s) logged, the last in CharacterCreator.asi+0x604F0 (another mod)") !=
          std::string::npos);
    CHECK(em::parse(em::format(m)) && em::parse(em::format(m))->last_fault.empty());
}
