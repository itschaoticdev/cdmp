// co-op mod list comparison (common/mod_list.h, 0.5.114)

void test_mod_list_wire() {
    using namespace cdmp::mod_list;
    const std::vector<Entry> mods = {{"reshade.asi", 1234, 0xAABBCCDD}, {"dxgi.dll", 99, 7}};
    const auto bytes = encode(mods);
    const auto back = decode(bytes);
    CHECK(back && *back == mods);
    CHECK(decode(encode({})) && decode(encode({}))->empty());
    auto bad = bytes;
    bad[0] = 2;  // another format
    CHECK(!decode(bad));
    bad = bytes;
    bad.push_back(0);  // a byte too many
    CHECK(!decode(bad));
    bad = bytes;
    bad.pop_back();  // a byte too few
    CHECK(!decode(bad));
    std::vector<uint8_t> zero_name = {kFormat, 1, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0};
    CHECK(!decode(zero_name));
    std::vector<uint8_t> too_many = {kFormat, 0xFF, 0xFF};
    CHECK(!decode(too_many));
    // Names are cleaned on both ends: lower case, printable, capped.
    CHECK(clean_name("ReShade.ASI") == "reshade.asi");
    CHECK(clean_name("a\x01" "b") == "a?b");
    CHECK(clean_name(std::string(200, 'x')).size() == kMaxName);
    std::vector<Entry> many(kMaxEntries + 10, Entry{"m.asi", 1, 1});
    CHECK(decode(encode(many))->size() == kMaxEntries);
    CHECK(is_proxy_dll("dxgi.dll") && is_proxy_dll("dinput8.dll") && !is_proxy_dll("crimsondesert.dll"));
    const uint8_t abc[] = {'a', 'b', 'c'};
    CHECK(fnv1a(abc) == 0x1A47E90Bu);
}

void test_mod_list_diff() {
    using namespace cdmp::mod_list;
    const std::vector<Entry> ours = {{"reshade.asi", 10, 1}, {"fov.asi", 5, 2}, {"same.asi", 3, 3}};
    const std::vector<Entry> theirs = {{"fov.asi", 5, 9}, {"same.asi", 3, 3}, {"loot.asi", 7, 4}};
    const Diff d = diff(ours, theirs);
    CHECK(d.only_ours == std::vector<std::string>{"reshade.asi"});
    CHECK(d.only_theirs == std::vector<std::string>{"loot.asi"});
    CHECK(d.differ == std::vector<std::string>{"fov.asi"});
    const std::string n = notice(d, "HAMTARO");
    CHECK(n.find("Mods differ from HAMTARO") == 0);
    CHECK(n.find("you have reshade.asi") != std::string::npos);
    CHECK(n.find("they have loot.asi") != std::string::npos);
    CHECK(n.find("other version: fov.asi") != std::string::npos);
    CHECK(diff(ours, ours).empty() && notice(diff(ours, ours), "x").empty());
    CHECK(log_line(diff(ours, ours), 3).find("same 3") != std::string::npos);
    // 0.5.146: only a mod loader differs: nothing to say on screen, still in the log.
    const Diff loader = diff({{"version.dll", 1, 1}}, {{"winmm.dll", 1, 1}, {"version.dll", 2, 2}});
    CHECK(!loader.empty() && notice(loader, "x").empty() && log_line(loader, 2).find("winmm.dll") != std::string::npos);
    CHECK(notice(diff({}, {{"dxgi.dll", 1, 1}, {"winmm.dll", 1, 1}}), "x").find("they have dxgi.dll (you don't)") != std::string::npos);
    // Long lists are capped on screen, complete in the log.
    std::vector<Entry> lots;
    for (int i = 0; i < 6; ++i) lots.push_back({"m" + std::to_string(i) + ".asi", 1, 1});
    const Diff big = diff(lots, {});
    CHECK(notice(big, "").find("+3 more") != std::string::npos);
    CHECK(notice(big, "").find("the other player") != std::string::npos);
    CHECK(log_line(big, 0).find("m5.asi") != std::string::npos);
}
