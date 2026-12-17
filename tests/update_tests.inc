// Auto-update manifest (common/update_manifest.h). Included by tests.cpp.

void test_update_version() {
    using namespace cdmp::update;
    auto v = parse_version("0.4.6");
    CHECK(v && v->major == 0 && v->minor == 4 && v->patch == 6);
    v = parse_version("1.12.300 (build ABC)");
    CHECK(v && v->major == 1 && v->minor == 12 && v->patch == 300);
    CHECK(!parse_version("0.4"));
    CHECK(!parse_version("0.4.x"));
    CHECK(!parse_version("a.b.c"));
    CHECK(!parse_version("0.4.5x"));
    CHECK(*parse_version("0.4.5") < *parse_version("0.4.6"));
    CHECK(*parse_version("0.4.9") < *parse_version("0.4.10"));
    CHECK(*parse_version("0.9.9") < *parse_version("1.0.0"));
    CHECK(!(*parse_version("0.4.6") < *parse_version("0.4.6")));
    CHECK(to_string(*parse_version("2.3.4")) == "2.3.4");
}

void test_update_manifest() {
    using namespace cdmp::update;
    const std::string sha(64, 'a');
    const std::string good = "https://cdmp.breakneckhosting.com/update/files/cdmp-0.4.6-6B07E5E9.asi";
    const std::string text = "cdmp-update 1\n"
                             "mod 0.4.6 6B07E5E9 " + sha + " 4446208 " + good + "\n"
                             "mod 0.4.7 6B07E5E9 " + sha + " 4446208 " + good + "\n"
                             "mod 0.5.0 6AE58024 " + sha + " 100 " + good + "\n"
                             "launcher 0.6.4 " + sha + " 100 https://cdmp.breakneckhosting.com/update/files/L.exe\n"
                             "future kind of line\n"
                             // refused: other host, http, bad sha, too big, zero size, bad pe, extra field
                             "mod 0.9.0 6B07E5E9 " + sha + " 100 https://evil.example.com/x.asi\n"
                             "mod 0.9.0 6B07E5E9 " + sha + " 100 http://cdmp.breakneckhosting.com/x.asi\n"
                             "mod 0.9.0 6B07E5E9 " + std::string(63, 'a') + " 100 " + good + "\n"
                             "mod 0.9.0 6B07E5E9 " + sha + " 99999999999 " + good + "\n"
                             "mod 0.9.0 6B07E5E9 " + sha + " 0 " + good + "\n"
                             "mod 0.9.0 6B07E5E " + sha + " 100 " + good + "\n"
                             "mod 0.9.0 6B07E5E9 " + sha + " 100 " + good + " extra\n";
    const auto m = parse_manifest(text);
    CHECK(m && m->mods.size() == 3);
    // The newest for this build, only if newer than ours.
    auto e = newer_mod(*m, 0x6B07E5E9, *parse_version("0.4.5"));
    CHECK(e && to_string(e->version) == "0.4.7" && e->size == 4446208 && e->url == good && e->sha256 == sha);
    CHECK(!newer_mod(*m, 0x6B07E5E9, *parse_version("0.4.7")));
    CHECK(!newer_mod(*m, 0x6B07E5E9, *parse_version("0.5.0")));
    CHECK(!newer_mod(*m, 0x12345678, *parse_version("0.0.1")));  // other game build: nothing
    e = newer_mod(*m, 0x6AE58024, *parse_version("0.4.5"));
    CHECK(e && to_string(e->version) == "0.5.0");
    CHECK(!m->loader);
    // 12-17: the signed loader's line; a bad one is skipped, the last good one counts.
    const std::string lurl = "https://cdmp.breakneckhosting.com/update/files/cdmp-loader-1.0.0.asi";
    const auto ml = parse_manifest("cdmp-update 1\nloader 1.0.0 " + sha + " 200000 " + lurl +
                                   "\nloader 2.0.0 " + sha + " 200000 https://evil.example.com/l.asi"
                                   "\nloader 1.0.1 " + std::string(63, 'a') + " 200000 " + lurl +
                                   "\nloader 1.0.2 " + sha + " 0 " + lurl + "\n");
    CHECK(ml && ml->loader && to_string(ml->loader->version) == "1.0.0" && ml->loader->size == 200000 &&
          ml->loader->url == lurl && ml->mods.empty());
    // Header must be first and exact; CRLF tolerated.
    CHECK(!parse_manifest("cdmp-update 2\n"));
    CHECK(!parse_manifest(""));
    CHECK(!parse_manifest("mod 0.4.6\ncdmp-update 1\n"));
    const auto crlf = parse_manifest("cdmp-update 1\r\nmod 0.4.6 6B07E5E9 " + sha + " 10 " + good + "\r\n");
    CHECK(crlf && crlf->mods.size() == 1);
    const auto upper = parse_manifest("cdmp-update 1\nmod 0.4.6 6b07e5e9 " + std::string(64, 'B') + " 10 " + good);
    CHECK(upper && upper->mods.size() == 1 && upper->mods[0].sha256 == std::string(64, 'b') &&
          upper->mods[0].game_pe == 0x6B07E5E9);
}

void test_update_notice_status() {
    using namespace cdmp::update;
    const std::string sha(64, 'a');
    const std::string good = "https://cdmp.breakneckhosting.com/update/files/cdmp-0.4.6-6B07E5E9.asi";
    const std::string old_style = "cdmp-update 1\n"
                                  "mod 0.4.6 6B07E5E9 " + sha + " 4446208 " + good + "\n"
                                  "launcher 0.6.4 " + sha + " 100 https://cdmp.breakneckhosting.com/update/files/L.exe\n";
    const std::string with_new = "cdmp-update 1\n"
                                 "notice warn Game patch out: co-op is off until the mod catches up.\n"
                                 "mod 0.4.6 6B07E5E9 " + sha + " 4446208 " + good + "\n"
                                 "status 6B07E5E9 off Broken since the patch;  fix\n"
                                 "status 6AE58024 ok\n"
                                 "launcher 0.6.4 " + sha + " 100 https://cdmp.breakneckhosting.com/update/files/L.exe\n";
    const auto mo = parse_manifest(old_style);
    const auto mn = parse_manifest(with_new);
    // What an older mod reads (it skips unknown kinds) is unchanged by the new lines.
    CHECK(mo && mn && mn->mods.size() == 1 && mo->mods.size() == 1);
    CHECK(mn->mods[0].version == mo->mods[0].version && mn->mods[0].sha256 == mo->mods[0].sha256 &&
          mn->mods[0].size == mo->mods[0].size && mn->mods[0].url == mo->mods[0].url &&
          mn->mods[0].game_pe == mo->mods[0].game_pe);
    CHECK(newer_mod(*mn, 0x6B07E5E9, *parse_version("0.4.5")));
    CHECK(!mo->notice && mo->statuses.empty());
    CHECK(mn->notice && mn->notice->warn && mn->notice->text == "Game patch out: co-op is off until the mod catches up.");
    const BuildStatus* st = status_for(*mn, 0x6B07E5E9);
    CHECK(st && st->off && st->text == "Broken since the patch;  fix");
    st = status_for(*mn, 0x6AE58024);
    CHECK(st && !st->off && st->text.empty());
    CHECK(!status_for(*mn, 0x12345678));
    // Last line for a build wins; CRLF trimmed.
    const auto twice = parse_manifest("cdmp-update 1\r\nstatus 6B07E5E9 off a\r\nstatus 6B07E5E9 ok b\r\nnotice info Hi\r\n");
    CHECK(twice && twice->statuses.size() == 1 && !twice->statuses[0].off && twice->statuses[0].text == "b");
    CHECK(twice->notice && !twice->notice->warn && twice->notice->text == "Hi");
    // Bad ones are skipped, never the whole list.
    const std::vector<std::string> bads = {"notice loud Hello", "notice warn", "notice  warn x", "notice warn tab\there",
                                  "notice warn " + std::string(301, 'x'), "notice warn caf\xC3\xA9",
                                  "status 6B07E5E9 broken x", "status 6B07E5 off x", "status 6B07E5E9 off bell\a",
                                  "status 6B07E5E9  off x"};
    for (const std::string& bad : bads) {
        const auto p = parse_manifest(old_style + bad + "\n");
        CHECK(p && p->mods.size() == 1 && !p->notice && p->statuses.empty());
    }
    const auto longest = parse_manifest(old_style + "notice info " + std::string(300, 'x') + "\n");
    CHECK(longest && longest->notice && longest->notice->text.size() == 300);
}

void test_update_crypto() {
    using namespace cdmp::update;
    // SHA-256 test vector.
    CHECK(sha256_hex("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    auto b = base64_decode("aGVsbG8gd29ybGQ=");
    CHECK(b && std::string(b->begin(), b->end()) == "hello world");
    b = base64_decode(" aGVs\nbG8= ");
    CHECK(b && std::string(b->begin(), b->end()) == "hello");
    CHECK(!base64_decode("aGVs*G8="));
    CHECK(!base64_decode("aGVsbG8=x"));

    // Sign with a throwaway key, verify with its public half.
    const std::string manifest = "cdmp-update 1\nmod 0.4.6 6B07E5E9 " + std::string(64, 'a') + " 10 x\n";
    uint8_t pub[64] = {};
    std::vector<uint8_t> sig;
    CHECK(sign_with_throwaway_key(manifest, pub, sig) && sig.size() == 64);
    CHECK(verify_signature(pub, manifest, sig));
    std::string tampered = manifest;
    tampered[20] ^= 1;
    CHECK(!verify_signature(pub, tampered, sig));
    auto bad = sig;
    bad[5] ^= 0x40;
    CHECK(!verify_signature(pub, manifest, bad));
    CHECK(!verify_signature(pub, manifest, std::vector<uint8_t>(sig.begin(), sig.begin() + 63)));
    uint8_t other[64];
    std::memcpy(other, pub, 64);
    other[10] ^= 1;  // not on the curve / another key
    CHECK(!verify_signature(other, manifest, sig));

    // tools/update/test_vector.txt: signed by publish_update.py (Python
    // cryptography) with a TEST key; the mod must accept exactly that.
    const char* kPubHex = "78a8aeee2738bf07f0ae32f09f2f77f1b413e8079b3d72b46bde436dbe4b3066"
                          "2496be2be44ba9d6e93e9dade6ed58a1e607a290acff55dbf48ca1888d20af46";
    uint8_t vpub[64];
    for (int i = 0; i < 64; ++i) {
        auto nib = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        vpub[i] = static_cast<uint8_t>(nib(kPubHex[2 * i]) << 4 | nib(kPubHex[2 * i + 1]));
    }
    const std::string vbody =
        "cdmp-update 1\n"
        "mod 0.4.6 6B07E5E9 abababababababababababababababababababababababababababababababab 4446208 "
        "https://cdmp.breakneckhosting.com/update/files/cdmp-0.4.6-6B07E5E9.asi\n"
        "launcher 0.6.4 cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd 55000000 "
        "https://cdmp.breakneckhosting.com/update/files/CDMP-Launcher-0.6.4.exe\n";
    const auto vsig = base64_decode("Dh3CV6nPeZ1v9hke5hW595dGNfEqmdvbzfvBSWhdap3QIcTrz/BXI2YRKIT+dz0yEfu+WduTsbperS5E5F3XgA==");
    CHECK(vsig && verify_signature(vpub, vbody, *vsig));
    const auto vm = parse_manifest(vbody);
    CHECK(vm && vm->mods.size() == 1 && newer_mod(*vm, 0x6B07E5E9, *parse_version("0.4.5")));

    // Signed core files (12-17): body + sig(64) + "CDMPSIG1"; the loader checks exactly this.
    const std::string body = "MZ pretend core dll body " + std::string(5000, '\x5a');
    std::vector<uint8_t> csig;
    uint8_t cpub[64] = {};
    CHECK(sign_with_throwaway_key(body, cpub, csig) && csig.size() == 64);
    std::string core = body + std::string(csig.begin(), csig.end()) + std::string(kCoreMagic, sizeof kCoreMagic);
    CHECK(has_core_trailer(core) && verify_core(cpub, core));
    CHECK(!has_core_trailer(body) && !verify_core(cpub, body));
    CHECK(!verify_core(vpub, core));  // another key
    std::string flipped = core;
    flipped[100] ^= 1;  // the code changed after signing
    CHECK(has_core_trailer(flipped) && !verify_core(cpub, flipped));
    std::string extra = core + "x";  // bytes after the trailer: no trailer at the end any more
    CHECK(!has_core_trailer(extra) && !verify_core(cpub, extra));
    CHECK(!verify_core(cpub, std::string(kCoreMagic, sizeof kCoreMagic)));  // magic alone, too short
    // tools/update/test_core_vector.bin: made by publish_update.py sign_core() with the TEST key above.
    if (FILE* f = std::fopen(CDMP_SOURCE_DIR "/tools/update/test_core_vector.bin", "rb")) {
        std::string v(1 << 16, '\0');
        v.resize(std::fread(v.data(), 1, v.size(), f));
        std::fclose(f);
        const char* kCoreHex = "0e5aba1e8d09266e21eca37196ed3b04e3ddcb412ddb6ffbdff46ad89d3fab35"
                               "71b42780f0d3bbdfc17608905b69183da6376669bf028c6829f6472bad7553cf";
        uint8_t kpub[64];
        for (int i = 0; i < 64; ++i) {
            auto nib = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
            kpub[i] = static_cast<uint8_t>(nib(kCoreHex[2 * i]) << 4 | nib(kCoreHex[2 * i + 1]));
        }
        CHECK(verify_core(kpub, v) && !verify_core(vpub, v));
    } else {
        CHECK(!"tools/update/test_core_vector.bin missing");
    }
}
