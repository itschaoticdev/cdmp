#pragma once
// The other processes on this PC running the same exe as ours (single_game.h).

#include <windows.h>
#include <tlhelp32.h>

#include <string>
#include <vector>

#include "common/single_game.h"

namespace cdmp {

inline std::vector<single_game::OtherGame> other_games() {
    std::vector<single_game::OtherGame> out;
    wchar_t path[MAX_PATH * 4] = {};
    GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    const std::wstring full = path;
    const std::wstring exe = full.substr(full.find_last_of(L"\\/") + 1);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        out.push_back({});  // cannot look: as if one runs
        return out;
    }
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
        if (e.th32ProcessID == GetCurrentProcessId() || _wcsicmp(e.szExeFile, exe.c_str()) != 0) continue;
        single_game::OtherGame g;
        g.pid = e.th32ProcessID;
        if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, g.pid)) {
            FILETIME made{}, a{}, b{}, c{}, now{};
            if (GetProcessTimes(p, &made, &a, &b, &c)) {
                GetSystemTimeAsFileTime(&now);
                const auto t = [](const FILETIME& f) {
                    return static_cast<uint64_t>(f.dwHighDateTime) << 32 | f.dwLowDateTime;
                };
                g.age_s = t(now) > t(made) ? static_cast<uint32_t>((t(now) - t(made)) / 10'000'000) : 0;
            }
            CloseHandle(p);
        }
        out.push_back(g);
    }
    CloseHandle(snap);
    EnumWindows(
        [](HWND w, LPARAM lp) -> BOOL {
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (IsWindowVisible(w)) {
                for (auto& g : *reinterpret_cast<std::vector<single_game::OtherGame>*>(lp)) {
                    if (g.pid == pid) g.window = true;
                }
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&out));
    return out;
}

}  // namespace cdmp
