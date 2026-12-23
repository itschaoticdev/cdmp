// where DoFrameEventReq names its attack (common/frame_event.h)

void test_frame_event() {
    using namespace cdmp::frame_event;
    std::vector<uint8_t> p(1242, 0);  // the size of a one-target blow in the players' logs (4014, 4090)
    CHECK(p.size() == kFirstEntry + 720);
    const auto put = [&](size_t at, auto v) { std::memcpy(p.data() + at, &v, sizeof v); };
    put(0x1F3, uint64_t{0});
    put(0x1FB, uint8_t{0}), put(0x1FC, uint8_t{3}), put(0x1FD, uint32_t{0xE3D7CB5A}), put(0x201, uint16_t{9}), put(0x203, uint32_t{31});
    auto a = attack_of(p.data());
    CHECK(a.hash == 0xE3D7CB5A && a.frame == 31 && !a.projectile);
    // The player's usual arrow. Read 4 bytes early this was "01010000/...", as in every log.
    put(0x1FB, uint8_t{1}), put(0x1FC, uint32_t{0xA0100001}), put(0x200, uint32_t{37}), put(0x204, uint32_t{0xF653A168});
    put(0x208, uint8_t{0}), put(0x209, uint32_t{3}), put(0x20D, uint8_t{1});
    a = attack_of(p.data());
    CHECK(a.hash == 0xF653A168 && a.frame == (3u << 8 | 1u) && a.projectile);
    uint32_t old;
    std::memcpy(&old, p.data() + 0x1F9, 4);
    CHECK(old == 0x01010000);
}
