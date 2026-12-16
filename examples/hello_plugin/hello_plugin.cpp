// Example CDMP plugin (docs/PLUGINS.md): put cdmp_hello_plugin.asi next to cdmp.asi on BOTH players' PCs.
// When the two connect, each says hello on the "example.hello" channel and writes what it hears to
// cdmp_hello_plugin.log in the game's folder. Not shipped with CDMP; a starting point for mod authors.
#include <windows.h>

#include <cstdio>
#include <cstring>

#include "cdmp_plugin.h"

namespace {

cdmp_api g_cdmp{};
wchar_t g_log_path[MAX_PATH] = {};

void log_line(const char* text) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_log_path, L"a") == 0 && f) {
        std::fprintf(f, "%s\n", text);
        std::fclose(f);
    }
}

// CDMP's network thread: keep it short.
void on_message(const char* channel, const unsigned char* data, unsigned int len, void*) {
    char line[600];
    std::snprintf(line, sizeof line, "[%s] the other player says: %.*s", channel, static_cast<int>(len < 500 ? len : 500),
                  reinterpret_cast<const char*>(data));
    log_line(line);
}

void on_event(int event, void*) {
    if (event == CDMP_EVENT_CONNECTED || event == CDMP_EVENT_PEER_CHANGED) {
        char peer[64] = {};
        g_cdmp.peer_name(peer, sizeof peer);
        char line[200];
        std::snprintf(line, sizeof line, "connected to %s (we are the %s)", peer, g_cdmp.is_host() ? "host" : "guest");
        log_line(line);
        const char* hello = "hello from the example plugin";
        g_cdmp.send("example.hello", hello, static_cast<unsigned int>(std::strlen(hello)));
    } else if (event == CDMP_EVENT_DISCONNECTED) {
        log_line("disconnected");
    }
}

DWORD WINAPI start(void*) {
    // cdmp.asi may load after us (ASI loaders go in name order): look for it for a minute.
    for (int i = 0; i < 120 && !cdmp_load(&g_cdmp); ++i) Sleep(500);
    if (!g_cdmp.api_version || g_cdmp.api_version() < 1) {
        log_line("CDMP not found (or older than plugin API 1): doing nothing");
        return 0;
    }
    char line[200];
    std::snprintf(line, sizeof line, "found CDMP %s, plugin API %d", g_cdmp.mod_version(), g_cdmp.api_version());
    log_line(line);
    g_cdmp.register_channel("example.hello", on_message, nullptr);
    g_cdmp.add_event_listener(on_event, nullptr);
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        GetModuleFileNameW(nullptr, g_log_path, MAX_PATH);
        if (wchar_t* slash = wcsrchr(g_log_path, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - g_log_path), L"cdmp_hello_plugin.log");
        if (HANDLE t = CreateThread(nullptr, 0, start, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
