// One game at a time on a PC (common/single_game.h), with the real Windows mutex the mod uses.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static void test_single_game() {
    namespace sg = single_game;
    const std::wstring name = L"Local\\CDMP-test-single-game-" + std::to_wstring(GetCurrentProcessId());
    HANDLE ours = nullptr;
    const auto take = [&] {
        HANDLE h = CreateMutexW(nullptr, FALSE, name.c_str());
        if (h && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(h);
            return false;
        }
        ours = h;
        return true;
    };
    // Free: at once, no wait.
    auto t = sg::wait_for_turn(take, [](uint32_t) { CHECK(false); });
    CHECK(t.ours && t.waited_ms == 0 && ours);
    // The old game goes after 11 s (hmg5): the new one gets its turn then.
    HANDLE old_game = ours;
    ours = nullptr;
    uint32_t clock = 0;
    t = sg::wait_for_turn(take, [&](uint32_t ms) {
        if ((clock += ms) == 11000) CloseHandle(old_game);
    });
    CHECK(t.ours && t.waited_ms == 11000 && ours);
    // Really two games: offline after the whole wait, and the first one's place is still its own.
    HANDLE first = ours;
    ours = nullptr;
    clock = 0;
    t = sg::wait_for_turn(take, [&](uint32_t ms) { clock += ms; });
    CHECK(!t.ours && t.waited_ms == sg::kWaitMs && clock == sg::kWaitMs && !ours);
    CHECK(!take());
    CloseHandle(first);
    CHECK(take());
    CloseHandle(ours);
}
