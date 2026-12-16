// capture on request (common/capture_format.h)

void test_capture_want() {
    using namespace cdmp::capture;
    const std::string t = "0123456789abcdef0123456789abcdef";
    Want w = parse_want(R"({"ok": true, "record": true, "ticket": ")" + t + R"("})");
    CHECK(w.record && w.ticket == t);
    w = parse_want(R"({"ok":true,"record":true,"ticket":")" + t + R"("})");
    CHECK(w.record && w.ticket == t);
    CHECK(!parse_want(R"({"ok": true, "record": false})").record);
    CHECK(!parse_want(R"({"ok": true, "record": true})").record);                       // no ticket
    CHECK(!parse_want(R"({"ok": true, "record": true, "ticket": "0123ABCD"})").record);  // bad ticket
    CHECK(!parse_want(R"({"record": true, "ticket": "0123456789ABCDEF0123456789ABCDEF"})").record);  // upper case
    CHECK(!parse_want("").record);
    CHECK(!parse_want("<html>502 Bad Gateway</html>").record);
    CHECK(valid_ticket(t) && !valid_ticket(t + "0") && !valid_ticket("../../etc/passwd0123456789abcdef01"));
}

void test_capture_frames() {
    using namespace cdmp::capture;
    CHECK(url_encode("A K A") == "A%20K%20A");
    CHECK(url_encode("HAMTARO-1_x.~") == "HAMTARO-1_x.~");
    CHECK(url_encode("a&b=c") == "a%26b%3Dc");
    CHECK(url_encode("\xC3\xA9") == "%C3%A9");
    CHECK(part_count(0) == 0);
    CHECK(part_count(1) == 1);
    CHECK(part_count(kBlockBytes) == 1);
    CHECK(part_count(kBlockBytes + 1) == 2);
    CHECK(part_count(kMaxCaptureBytes) <= kMaxParts);
    const std::string h = frame_header(3, 12, 8388608, 700000);
    CHECK(h.size() == kFrameHeader);
    auto f = parse_frame_header(h);
    CHECK(f && f->index == 3 && f->count == 12 && f->raw_len == 8388608 && f->comp_len == 700000);
    CHECK(!parse_frame_header(h.substr(0, 19)));
    CHECK(!parse_frame_header(frame_header(12, 12, 1, 1)));        // index past the count
    CHECK(!parse_frame_header(frame_header(0, 1, kBlockBytes + 1, 1)));
    std::string bad = h;
    bad[0] = 'X';
    CHECK(!parse_frame_header(bad));
}

void test_capture_have() {
    using namespace cdmp::capture;
    CHECK(parse_have(R"({"ok": true, "have": [0, 1, 3]})") == 0b1011);
    CHECK(parse_have(R"({"ok":true,"have":[]})") == 0);
    CHECK(parse_have(R"({"ok":true,"have":[63,64,70]})") == (uint64_t{1} << 63));
    CHECK(parse_have(R"({"ok":true})") == 0);
    CHECK(parse_have(R"({"ok":true,"have":[2)") == 0);   // cut off: nothing trusted
}

void test_capture_ticket_file() {
    using namespace cdmp::capture;
    const std::string t = "fedcba9876543210fedcba9876543210";
    auto a = parse_ticket_file(ticket_file_text(t, true));
    CHECK(a && a->ticket == t && a->asked);
    auto o = parse_ticket_file(ticket_file_text(t, false));
    CHECK(o && o->ticket == t && !o->asked);
    auto crlf = parse_ticket_file(t + "\r\nown\r\n");
    CHECK(crlf && !crlf->asked);
    CHECK(parse_ticket_file(t)->asked);   // an old/odd file: treated as asked (ours to clean up)
    CHECK(!parse_ticket_file("nonsense\nasked\n"));
    CHECK(!parse_ticket_file(""));
}
