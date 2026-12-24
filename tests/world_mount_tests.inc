// common/world_mount.h: a mount of the world sent as the rider's own.
void test_world_mount() {
    namespace wm = cdmp::world_mount;
    std::vector<uint8_t> load(0x1B00, 0x5A);
    const uint16_t len = static_cast<uint16_t>(load.size() - 2);
    const uint32_t key = 0xB010374A, none = 0, user = 0x90100000;
    std::memcpy(load.data(), &len, 2);
    load[2] = 5;
    std::memcpy(load.data() + 3, &key, 4);
    std::memcpy(load.data() + 7, &none, 4);
    load[11] = 0xFF;
    std::memcpy(load.data() + 0x14, &none, 4);
    CHECK(wm::is_world_mount(load.data(), load.size()));
    const auto out = wm::as_owned(load, user, 7);
    CHECK(out && out->size() == load.size() + 11);
    if (!out) return;
    auto u32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, out->data() + at, 4);
        return v;
    };
    // The shape spawn_horse checks: a user record, then a type-5 record of that user in a slot.
    CHECK((*out)[0] == 9 && (*out)[1] == 0 && (*out)[2] == 0 && u32(3) == user && u32(7) == 0);
    CHECK((*out)[0x0B] == (len & 0xFF) && (*out)[0x0C] == (len >> 8) && (*out)[0x0D] == 5);
    CHECK(u32(0x0E) == key && u32(0x12) == user && (*out)[0x16] == 7 && u32(0x1F) == user);
    CHECK(std::equal(out->begin() + 0x23, out->end(), load.begin() + 0x18));
    CHECK(wm::free_slot(0) == 7 && wm::free_slot(7) == 6);
    // Not mounts: an NPC, a cut or longer packet, our own horse's two records.
    auto npc = load;
    npc[2] = 3;
    CHECK(!wm::is_world_mount(npc.data(), npc.size()));
    CHECK(!wm::is_world_mount(load.data(), load.size() - 1));
    CHECK(!wm::is_world_mount(load.data(), 8));
    CHECK(!wm::is_world_mount(out->data(), out->size()));
    CHECK(!wm::as_owned(load, 0, 7) && !wm::as_owned(load, user, 100) && !wm::as_owned(npc, user, 7));
}
