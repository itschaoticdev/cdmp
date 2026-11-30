#include "mod/room_announce.h"

#include <windows.h>
#include <winhttp.h>

#include <atomic>

#include "common/room_list.h"
#include "mod/live_log.h"
#include "mod/log.h"

namespace cdmp::room_announce {
namespace {

constexpr DWORD kCheckEveryMs = 5000;
constexpr uint32_t kSoonAfterChangeMs = 10000;  // a player came or went: re-announce, at most this often

Settings g_settings;
std::atomic<bool> g_hosting{false};
std::atomic<int> g_players{1};
HANDLE g_stop = nullptr, g_thread = nullptr;
uint32_t g_game_pe = 0;

uint32_t game_pe_timestamp() {
    __try {
        const auto base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        return nt->FileHeader.TimeDateStamp;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// POST body to https://live_log::kServer/api/rooms; the HTTP status, or 0.
int post(const std::string& body, DWORD timeout_ms) {
    int status = 0;
    const std::wstring ua = L"cdmp/" + std::wstring(g_settings.version.begin(), g_settings.version.end());
    HINTERNET s = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return 0;
    const int t = static_cast<int>(timeout_ms);
    WinHttpSetTimeouts(s, t, t, t, t);
    const std::string host = live_log::kServer;
    const std::wstring whost(host.begin(), host.end());
    HINTERNET c = WinHttpConnect(s, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"POST", L"/api/rooms", nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                    : nullptr;
    if (r) {
        static const wchar_t kHeaders[] = L"Content-Type: application/json\r\n";
        if (WinHttpSendRequest(r, kHeaders, static_cast<DWORD>(-1L), const_cast<char*>(body.data()),
                               static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) &&
            WinHttpReceiveResponse(r, nullptr)) {
            DWORD code = 0, len = sizeof code;
            if (WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX)) {
                status = static_cast<int>(code);
            }
        }
        WinHttpCloseHandle(r);
    }
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return status;
}

rooms::Announce current(bool closing) {
    rooms::Announce a;
    a.code = g_settings.code;
    a.name = g_settings.name;
    a.players = g_players.load();
    a.max_players = g_settings.max_players;
    a.game_pe = g_game_pe;
    a.version = g_settings.version;
    a.closing = closing;
    return a;
}

DWORD WINAPI announcer(LPVOID) {
    uint32_t last_post = 0;
    bool posted = false;
    int last_players = -1;
    int failures = 0;
    while (WaitForSingleObject(g_stop, kCheckEveryMs) == WAIT_TIMEOUT) {
        if (!g_hosting.load()) continue;
        const uint32_t now = GetTickCount();
        const int players = g_players.load();
        const bool due = !posted || now - last_post >= rooms::kAnnounceEveryMs ||
                         (players != last_players && now - last_post >= kSoonAfterChangeMs);
        if (!due) continue;
        int status = 0;
        try {
            status = post(rooms::announce_body(current(false)), 5000);
        } catch (...) {
        }
        last_post = now;
        last_players = players;
        if (status == 200) {
            if (!posted) log::info("Public room: listed as '{}' ({} of {} players)", rooms::clean_name(g_settings.name),
                                   players, g_settings.max_players);
            posted = true;
            failures = 0;
        } else if (failures++ % 10 == 0) {
            // 409: another address announced this code first; 429: too many.
            log::warn("Public room: the room list answered HTTP {} (will try again)", status);
        }
    }
    if (posted) post(rooms::announce_body(current(true)), 2500);  // off the list now, not in 90 s
    return 0;
}

}  // namespace

void start(const Settings& s) {
    if (g_thread) return;
    g_settings = s;
    g_game_pe = game_pe_timestamp();
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, announcer, nullptr, 0, nullptr);
    log::info("Public room: on ([relay] public=1) - the room code, '{}' and the player count go to https://{}/api/rooms "
              "while you host; anyone who sees the list can join",
              rooms::clean_name(s.name), live_log::kServer);
}

void update(bool hosting, int players) {
    g_hosting = hosting;
    g_players = players;
}

void stop() {
    if (!g_thread) return;
    SetEvent(g_stop);
    WaitForSingleObject(g_thread, 4000);
    CloseHandle(g_thread);
    CloseHandle(g_stop);
    g_thread = g_stop = nullptr;
}

}  // namespace cdmp::room_announce
