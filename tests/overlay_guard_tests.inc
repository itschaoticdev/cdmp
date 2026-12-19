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

void test_overlay_off_version_retry() {
    using cdmp::overlay_guard::off_file_version;
    using cdmp::overlay_guard::retry_off_for_new_version;
    const char* old_text = "The previous run ended while the overlay was being set up. Delete this file to try it again.\n";
    const char* new_text = "The previous run ended while the overlay was being set up.\nmod 0.5.133\n";
    CHECK(off_file_version(old_text).empty());
    CHECK(off_file_version(new_text) == "0.5.133");
    CHECK(off_file_version("x\r\nmod 0.5.140\r\n") == "0.5.140");
    CHECK(retry_off_for_new_version(old_text, "0.5.133", 0));      // machiats: written by 0.5.108
    CHECK(!retry_off_for_new_version(new_text, "0.5.133", 0));     // written by this version: stays off
    CHECK(retry_off_for_new_version(new_text, "0.5.134", 2));      // a newer version: one more try
    CHECK(!retry_off_for_new_version(new_text, "0.5.134", 3));     // tried 3 versions already: stays off
}
