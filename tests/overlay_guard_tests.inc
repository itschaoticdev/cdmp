void test_overlay_fault_suspect() {
    using cdmp::overlay_guard::fault_suspect;
    CHECK(fault_suspect("D3D12Core.dll+0x49C1", 3));             // clcg4, bruno
    CHECK(fault_suspect("dxgi.dll+0x1234", 14000));
    CHECK(fault_suspect("sl.interposer.dll+0x10", 0));
    CHECK(!fault_suspect("D3D12Core.dll+0x49C1", 16000));        // long after the overlay went in
    CHECK(!fault_suspect("exe+0x7087C20", 3));                   // the game's own code
    CHECK(!fault_suspect("CharacterCreator.asi+0x10 (another mod)", 3));
    CHECK(!fault_suspect(nullptr, 3));
    CHECK(!fault_suspect("", 3));
}
