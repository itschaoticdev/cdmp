// cdmp.asi since 12-17: the small loader that is Authenticode-signed ONCE. The mod itself is
// cdmp-core.dll next to it, which ends in our own signature (update key, common/update_manifest.h
// kCoreMagic). The loader reads the core, checks that signature, and only then loads it - so a mod
// update (every game patch) needs no new code-signing signature, and nothing unsigned by us runs.
//
// Keep this file small and stable: any change here means a new signed loader. Everything that can
// change (game addresses, features, the updater) lives in the core.

#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <string>
#include <string_view>

#define CDMP_PLUGIN_NO_LOADER
#include "../../include/cdmp_plugin.h"
#include "common/update_key.h"
#include "common/update_manifest.h"

namespace {

// Bumped only when the loader changes in a way the core or launcher must know (they read it via the
// cdmp_loader_version export).
constexpr int kLoaderApi = 1;
constexpr DWORD kMaxCoreBytes = 64u << 20;

HMODULE g_core = nullptr;
wchar_t g_status[512] = L"";

// Same rule as the core (src/mod/dllmain.cpp): the ASI loader is a winmm.dll proxy, so every process
// in bin64 that imports winmm loads us, the game's crash handler included. Only the game, or a test
// host that opts in.
bool is_allowed_host() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n == MAX_PATH) return false;
    const wchar_t* name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    if (_wcsicmp(name, L"CrimsonDesert.exe") == 0) return true;
    return GetEnvironmentVariableW(L"CDMP_TEST_HOST", nullptr, 0) > 0;
}

std::wstring own_dir(HMODULE self) {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    if (n == 0 || n == MAX_PATH) return {};
    std::wstring p(path, n);
    return p.substr(0, p.find_last_of(L"\\/") + 1);
}

// cdmp_loader.txt next to us: the last start's result, one line (the core copies it into cdmp.log).
void write_status(const std::wstring& dir) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, (dir + L"cdmp_loader.txt").c_str(), L"w, ccs=UTF-8") != 0 || !f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fwprintf(f, L"%04u-%02u-%02u %02u:%02u:%02u loader %d: %ls\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                  t.wSecond, kLoaderApi, g_status);
    std::fclose(f);
}

void tell_player(const wchar_t* why) {
    // Not under the loader lock: a thread of its own shows it once the game runs.
    auto* text = new std::wstring(
        std::wstring(L"The co-op mod file cdmp-core.dll ") + why +
        L"\n\nCo-op is off for this start; the game runs normally.\n\nOpen the CDMP launcher and press Start to "
        L"repair it, or reinstall the mod from cdmp.breakneckhosting.com.");
    if (HANDLE h = CreateThread(
            nullptr, 0,
            [](LPVOID p) -> DWORD {
                std::wstring* t = static_cast<std::wstring*>(p);
                MessageBoxW(nullptr, t->c_str(), L"Crimson Desert co-op (CDMP)",
                            MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
                delete t;
                return 0;
            },
            text, 0, nullptr)) {
        CloseHandle(h);
    } else {
        delete text;
    }
}

void load_core(HMODULE self) {
    const std::wstring dir = own_dir(self);
    if (dir.empty()) return;
    const std::wstring core = dir + cdmp::update::kCoreName;
    // No write or delete sharing while we check it: the bytes we verify are the bytes that load.
    HANDLE f = CreateFileW(core.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        swprintf(g_status, 512, L"cdmp-core.dll could not be opened (error %lu); co-op off", err);
        write_status(dir);
        if (err == ERROR_FILE_NOT_FOUND) tell_player(L"is missing from the game folder.");
        else tell_player(L"could not be opened.");
        return;
    }
    LARGE_INTEGER size{};
    std::string data;
    bool read_ok = GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart <= kMaxCoreBytes;
    if (read_ok) {
        data.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        read_ok = ReadFile(f, data.data(), static_cast<DWORD>(data.size()), &got, nullptr) && got == data.size();
    }
    if (!read_ok || !cdmp::update::verify_core(cdmp::update::kPublicKey, data)) {
        CloseHandle(f);
        swprintf(g_status, 512, L"cdmp-core.dll (%lld bytes) is not signed by CDMP%ls; not loaded, co-op off",
                 static_cast<long long>(size.QuadPart),
                 cdmp::update::has_core_trailer(data) ? L" (changed after signing)" : L" (no CDMP signature)");
        write_status(dir);
        tell_player(L"is not signed by the CDMP developer (damaged, or replaced by another file).");
        return;
    }
    g_core = LoadLibraryExW(core.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    const DWORD err = GetLastError();
    CloseHandle(f);
    if (!g_core) {
        swprintf(g_status, 512, L"cdmp-core.dll is signed but did not load (error %lu); co-op off", err);
        write_status(dir);
        tell_player(L"is signed but Windows could not load it.");
        return;
    }
    swprintf(g_status, 512, L"cdmp-core.dll signature OK (%lld bytes), loaded", static_cast<long long>(size.QuadPart));
    write_status(dir);
}

template <class F>
F core_fn(const char* name) {
    return g_core ? reinterpret_cast<F>(GetProcAddress(g_core, name)) : nullptr;
}

}  // namespace

// For the core and the launcher: which loader this is.
extern "C" __declspec(dllexport) int cdmp_loader_version() { return kLoaderApi; }
// The core loaded (1) or not (0), and why, for the core's own log.
extern "C" __declspec(dllexport) const wchar_t* cdmp_loader_status() { return g_status; }

// The plugin API (include/cdmp_plugin.h) as cdmp.asi exported it before 12-17: plugins built against
// the older header look up GetModuleHandle("cdmp.asi"). Each call goes to the core; with no core they
// answer "not connected" / 0. Newer headers find cdmp-core.dll directly.
extern "C" {
__declspec(dllexport) int cdmp_api_version() {
    const auto f = core_fn<cdmp_api_version_fn>("cdmp_api_version");
    return f ? f() : 0;
}
__declspec(dllexport) const char* cdmp_mod_version() {
    const auto f = core_fn<cdmp_mod_version_fn>("cdmp_mod_version");
    return f ? f() : "";
}
__declspec(dllexport) int cdmp_is_connected() {
    const auto f = core_fn<cdmp_flag_fn>("cdmp_is_connected");
    return f ? f() : 0;
}
__declspec(dllexport) int cdmp_is_host() {
    const auto f = core_fn<cdmp_flag_fn>("cdmp_is_host");
    return f ? f() : 0;
}
__declspec(dllexport) int cdmp_in_world() {
    const auto f = core_fn<cdmp_flag_fn>("cdmp_in_world");
    return f ? f() : 0;
}
__declspec(dllexport) int cdmp_peer_name(char* buf, int size) {
    const auto f = core_fn<cdmp_peer_name_fn>("cdmp_peer_name");
    if (f) return f(buf, size);
    if (buf && size > 0) buf[0] = 0;
    return 0;
}
__declspec(dllexport) int cdmp_register_channel(const char* name, cdmp_message_fn fn, void* user) {
    const auto f = core_fn<cdmp_register_channel_fn>("cdmp_register_channel");
    return f ? f(name, fn, user) : 0;
}
__declspec(dllexport) int cdmp_unregister_channel(const char* name) {
    const auto f = core_fn<cdmp_unregister_channel_fn>("cdmp_unregister_channel");
    return f ? f(name) : 0;
}
__declspec(dllexport) int cdmp_send(const char* channel, const void* data, unsigned int len) {
    const auto f = core_fn<cdmp_send_fn>("cdmp_send");
    return f ? f(channel, data, len) : 0;
}
__declspec(dllexport) int cdmp_add_event_listener(cdmp_event_fn fn, void* user) {
    const auto f = core_fn<cdmp_listener_fn>("cdmp_add_event_listener");
    return f ? f(fn, user) : 0;
}
__declspec(dllexport) int cdmp_remove_event_listener(cdmp_event_fn fn, void* user) {
    const auto f = core_fn<cdmp_listener_fn>("cdmp_remove_event_listener");
    return f ? f(fn, user) : 0;
}
// tools/host: stops the core before the host unloads us.
__declspec(dllexport) void cdmp_shutdown() {
    if (const auto f = core_fn<void (*)()>("cdmp_shutdown")) f();
}
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        if (is_allowed_host()) load_core(module);
    }
    // A test host unloading us (not process exit): let the core go too.
    if (reason == DLL_PROCESS_DETACH && reserved == nullptr && g_core) {
        FreeLibrary(g_core);
        g_core = nullptr;
    }
    return TRUE;
}
