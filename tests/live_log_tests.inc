// Live log (common/live_log_format.h): what leaves the PC. Included by tests.cpp.

void test_live_scrub() {
    using live::scrub_room_codes;
    std::string s = "Network: relay 66.51.99.113:37020 room Y3XQ-0790-YAN4-NHJ6 (reaching the relay) as guest";
    scrub_room_codes(s);
    CHECK(s == "Network: relay 66.51.99.113:37020 room <room code> (reaching the relay) as guest");
    // Undashed with a letter past F: removed; 16 hex digits (an address) stay.
    s = "code Y3XQ0790YAN4NHJ6 addr 7FFF0A7AB6E0ABCD end";
    scrub_room_codes(s);
    CHECK(s == "code <room code> addr 7FFF0A7AB6E0ABCD end");
    // Word boundaries: inside a longer word, nothing happens.
    s = "xY3XQ-0790-YAN4-NHJ6 Y3XQ-0790-YAN4-NHJ6x Y3XQ0790YAN4NHJ6Z";
    const std::string before = s;
    scrub_room_codes(s);
    CHECK(s == before);
    // I L O U are not in the alphabet.
    s = "ABCD-EFGH-JKMN-PQRU";
    scrub_room_codes(s);
    CHECK(s == "ABCD-EFGH-JKMN-PQRU");
    s = "a ABCD-EFGH-JKMN-PQRS, then 0123-4567-89AB-CDEF.";
    scrub_room_codes(s);
    CHECK(s == "a <room code>, then <room code>.");  // dashed: any characters of the alphabet
    s = "";
    scrub_room_codes(s);
    CHECK(s.empty());
}

void test_live_clean_and_json() {
    using live::clean_line;
    CHECK(clean_line("plain\ttext") == "plain\ttext");
    CHECK(clean_line("a\x01" "b\nc\rd") == "abcd");
    CHECK(clean_line("bad \xFF\xFE byte") == "bad ?? byte");
    // Korean (3-byte UTF-8) stays; never cut inside a character.
    const std::string ko = "\xEC\x8B\xA4\xED\x8C\xA8";  // 2 characters
    CHECK(clean_line(ko) == ko);
    CHECK(clean_line(ko, 5) == "\xEC\x8B\xA4");
    CHECK(clean_line("\xC0\x80") == "??");  // overlong
    CHECK(clean_line(std::string(5000, 'x')).size() == live::kMaxLineBytes);

    std::string j;
    live::json_escape_append(j, "q\"b\\n\n\x02");
    CHECK(j == "q\\\"b\\\\n\\n\\u0002");

    live::Header h{"0123456789abcdef0123456789abcdef", "0.4.4 (build C341A18F)", "guest", "ka\"rna"};
    const std::string body = live::live_body(h, {"line 1", "line \"2\""}, 3);
    CHECK(body ==
          "{\"session\":\"0123456789abcdef0123456789abcdef\",\"version\":\"0.4.4 (build C341A18F)\","
          "\"role\":\"guest\",\"name\":\"ka\\\"rna\",\"dropped\":3,\"lines\":[\"line 1\",\"line \\\"2\\\"\"]}");
    CHECK(live::live_body(h, {}, 0).find("\"lines\":[]}") != std::string::npos);
}

void test_live_queue() {
    live::LineQueue q(100);
    for (int i = 0; i < 10; ++i) q.push(std::string(20, static_cast<char>('a' + i)));
    // 200 bytes pushed into 100: the 5 oldest went.
    CHECK(q.lines() == 5 && q.bytes() == 100 && q.dropped() == 5);
    auto b = q.take(2, 1000);
    CHECK(b.size() == 2 && b[0][0] == 'f' && b[1][0] == 'g' && q.lines() == 3 && q.bytes() == 60);
    q.put_back(std::move(b));
    CHECK(q.lines() == 5 && q.bytes() == 100);
    b = q.take(100, 50);  // 24 B each with overhead: 2 fit in 50
    CHECK(b.size() == 2 && b[0][0] == 'f');
    b = q.take(100, 1);  // always at least one
    CHECK(b.size() == 1 && b[0][0] == 'h');
    q.set_cap(10);
    CHECK(q.lines() == 0 && q.bytes() == 0);
    q.push("x");
    q.clear();
    CHECK(q.lines() == 0 && q.take().empty());
    CHECK(live::next_backoff_ms(0) == 3000 && live::next_backoff_ms(3000) == 6000 &&
          live::next_backoff_ms(48000) == 60000 && live::next_backoff_ms(60000) == 60000);
}

void test_live_crash_upload() {
    const std::string log =
        "[21:31:59.572] INF [T1] === Crimson Desert Multiplayer 0.4.3 ===\r\n"
        "[21:31:59.572] INF [T1] Host version: 1.0.0.3840  image base: 0x140000000\r\n"
        "[21:31:59.603] INF [T1] Network: relay 1.2.3.4:37020 room Y3XQ-0790-YAN4-NHJ6 as guest\r\n"
        "[21:40:30.799] ERR [T65916] Fault 0xC0000005 at exe+0x85F1D6 reading 0x116\r\n";
    CHECK(live::log_shows_crash(log));
    CHECK(!live::log_shows_crash("[x] INF [T1] all fine\r\n[x] INF [T1] Worker exiting\r\n"));
    CHECK(live::log_shows_crash("INF [T1] Game error: \"[Crash] dump\" (values"));
    CHECK(!live::log_shows_crash("[x] WRN [T1] Fault 0xC0000005 at x.asi+0x10 [x] INF [T1] Exit: the game is quitting; marked as a clean exit"));
    CHECK(live::log_shows_crash("[x] INF [T1] Exit: the game is quitting; marked as a clean exit [x] WRN [T1] Fault 0xC0000005 at exe+0x10"));
    // 0.5.135: another mod faulting after the game started quitting (DARKL 12-20) is no CDMP crash.
    const std::string quit_crash =
        "[22:17:43.240] INF [T5] Exit: the game is quitting; marked as a clean exit\r\n"
        "[22:17:47.373] ERR [T484] Fault 0xC0000005 at InstantSurgery.asi+0x1936D reading 0xFFFFFFFFFFFFFFFF "
        "(thread 484; in another mod, not CDMP - if the game crashed, tell that mod's author) | stack: -\r\n"
        "[22:17:47.600] INF [T5] Game error: \"Terminate x\" (values\r\n";
    CHECK(live::quit_crash_mod(quit_crash) == "InstantSurgery.asi");
    CHECK(!live::log_shows_crash(quit_crash));
    CHECK(live::quit_crash_mod("[x] INF [T1] Exit: the game is quitting; marked as a clean exit [x] WRN [T1] Fault 0xC0000005 at exe+0x10").empty());
    CHECK(live::quit_crash_mod("[x] ERR [T1] Fault 0xC0000005 at a.asi+0x10 (in another mod, not CDMP)\r\n"
                               "[x] INF [T1] Exit: the game is quitting; marked as a clean exit\r\n").empty());
    CHECK(live::quit_crash_mod("no faults").empty());
    // 0.5.145: the log just stops after another mod's fault.
    const std::string stop = "[23:59:58.100] ERR [T4] Fault 0xC0000005 at a b.asi+0x10 reading 0x0 (thread 4; in another mod, not CDMP)\r\n";
    CHECK(live::stop_crash_mod(stop) == "a b.asi");
    CHECK(live::stop_crash_mod(stop + "[00:00:02.000] INF [T1] x\r\n[00:0") == "a b.asi");  // past midnight, cut-off line
    CHECK(live::stop_crash_mod(stop + "[00:00:09.000] INF [T1] x\r\n").empty());            // it played on
    CHECK(live::stop_crash_mod(stop + "[23:59:59.000] INF [T1] marked as a clean exit\r\n").empty());
    CHECK(live::stop_crash_mod(stop + "[23:59:59.000] ERR [T1] Fault 0xC0000005 at exe+0x1 reading\r\n").empty());
    CHECK(live::stop_crash_mod("").empty() && live::stop_crash_mod(" Fault 0x").empty());
    CHECK(live::game_version_in_log(log) == "1.0.0.3840");
    CHECK(live::game_version_in_log("nothing").empty());

    const std::string body = live::crash_report_body("0.4.4 (build X)", "karna", "1.0.0.3840", log);
    CHECK(body.find("\"name\":\"karna\"") != std::string::npos);
    CHECK(body.find("\"game\":\"1.0.0.3840\"") != std::string::npos);
    CHECK(body.find("\"files\":{\"cdmp.log\":\"") != std::string::npos);
    CHECK(body.find("Y3XQ-0790") == std::string::npos && body.find("<room code>") != std::string::npos);
    CHECK(body.find("Fault 0xC0000005") != std::string::npos);
    // Too long: the tail, from a line start, with a note.
    std::string big;
    for (int i = 0; i < 5000; ++i) big += "[00:00:00.000] INF [T1] filler line number " + std::to_string(i) + "\r\n";
    big += "[00:00:01.000] ERR [T2] Fault 0xC0000005 at exe+0x1\r\n";
    const std::string cut = live::crash_report_body("v", "n", "g", big, 4096);
    CHECK(cut.size() < 4096 + 600);
    CHECK(cut.find("[earlier lines cut") != std::string::npos);
    CHECK(cut.find("Fault 0xC0000005 at exe+0x1") != std::string::npos);
    CHECK(cut.find("filler line number 0\\r") == std::string::npos);
    const size_t at = cut.find("too long]\\r\\n");
    CHECK(at != std::string::npos && cut.compare(at + 13, 3, "[00") == 0);  // starts at a line
    CHECK(live::fnv1a("a") != live::fnv1a("b") && live::fnv1a("") == 1469598103934665603ull);
}
