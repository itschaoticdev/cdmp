// The public room list's announce body (common/room_list.h); the server side
// is tested by tools/reports/test_cdmp_reports.py. Included by tests.cpp.

void test_room_list_body() {
    CHECK(rooms::clean_name("  Kody's \x01room\t ") == "Kody's room");
    CHECK(rooms::clean_name(std::string(50, 'x')).size() == rooms::kMaxNameChars);
    CHECK(rooms::clean_name("   ").empty());
    CHECK(rooms::clean_name("\xC3\xA9t\xC3\xA9") == "t");  // ASCII only

    rooms::Announce a;
    a.code = "01ABCDEFGHJKMNPQ";
    a.name = "Say \"hi\" \\ there";
    a.players = 2;
    a.max_players = 4;
    a.game_pe = 0x6AB28F00;
    a.version = "0.4.7";
    const std::string body = rooms::announce_body(a);
    CHECK(body == "{\"code\":\"01AB-CDEF-GHJK-MNPQ\",\"name\":\"Say \\\"hi\\\" \\\\ there\",\"players\":2,"
                  "\"max\":4,\"build\":\"6AB28F00\",\"version\":\"0.4.7\"}");
    a.closing = true;
    CHECK(rooms::announce_body(a).ends_with(",\"closing\":true}"));
}
