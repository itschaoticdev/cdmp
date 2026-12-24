// One game at a time on a PC (common/single_game.h), with the real Windows mutex the mod uses.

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

    // Still taken after the wait: is it really another game?
    using G = sg::OtherGame;
    const auto real = [](std::vector<G> v) { return sg::really_running(v); };
    CHECK(!real({}));                      // no such process: something else kept the name
    CHECK(!real({{1, 21600, false}}));     // froze while closing, hours ago
    CHECK(real({{1, 21600, true}}));       // a game with its window
    CHECK(real({{1, 1, false}}));          // just started (LA Luka: two within a second)
    CHECK(real({{1, sg::kWindowByS - 1, false}}) && !real({{1, sg::kWindowByS, false}}));
    CHECK(real({{1, std::nullopt, false}}));  // may not ask: assume it runs
    CHECK(real({{1, 21600, false}, {2, 21600, true}}));

    // The real process list: a second copy of this exe, without a window, and gone when it ends.
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(self) + L"\" --sleep";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(self, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
    if (pi.hProcess) {
        const auto find = [&]() -> std::optional<G> {
            for (const auto& g : other_games()) {
                if (g.pid == pi.dwProcessId) return g;
            }
            return std::nullopt;
        };
        const auto g = find();
        CHECK(g && g->age_s && *g->age_s < 30 && !g->window);
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CHECK(!find());
    }
    for (const auto& g : other_games()) CHECK(g.pid != GetCurrentProcessId());
}
