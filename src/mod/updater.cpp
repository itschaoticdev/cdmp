#include "mod/updater.h"

#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "common/update_key.h"
#include "common/update_manifest.h"
#include "mod/log.h"
#include "mod/render/hud.h"

namespace cdmp::updater {
namespace {

constexpr DWORD kStartDelayMs = 20000;
// While the game runs, look again this often: a fix published mid-session (a game patch
// day) used to wait for the player's next start, and nobody knew it was there.
constexpr DWORD kRecheckMs = 30 * 60 * 1000;
constexpr size_t kMaxManifestBytes = 64 * 1024;

Settings g_settings;

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// GET https://kUpdateHost<path>; the body if HTTP 200 and at most `cap` bytes.
bool http_get(const std::string& path, size_t cap, std::string& body, int& status) {
    status = 0;
    body.clear();
    const std::wstring ua = L"cdmp-updater/" + std::wstring(g_settings.version.begin(), g_settings.version.end());
    HINTERNET s = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, 10000, 10000, 15000, 30000);
    const std::string host = update::kUpdateHost;
    const std::wstring whost(host.begin(), host.end());
    const std::wstring wpath(path.begin(), path.end());
    bool ok = false;
    HINTERNET c = WinHttpConnect(s, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", wpath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                    : nullptr;
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
        DWORD code = 0, len = sizeof code;
        if (WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &code, &len, WINHTTP_NO_HEADER_INDEX)) {
            status = static_cast<int>(code);
        }
        ok = status == 200;
        while (ok) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(r, &avail)) {
                ok = false;
                break;
            }
            if (avail == 0) break;
            if (body.size() + avail > cap) {
                ok = false;
                break;
            }
            const size_t at = body.size();
            body.resize(at + avail);
            DWORD got = 0;
            if (!WinHttpReadData(r, body.data() + at, avail, &got)) {
                ok = false;
                break;
            }
            body.resize(at + got);
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}

std::string path_of(const std::string& url) {
    const std::string prefix = std::string("https://") + update::kUpdateHost;
    return url.substr(prefix.size());
}

bool write_file(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
                    written == data.size() && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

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

// A version installed earlier this session: cdmp.asi is then that file, not
// the one loaded (that one is cdmp.asi.old), so a newer one can replace it
// in place. Checking stopped after the first install, and a player on through
// several releases (three on 12-04 within 40 minutes) got the newest one only
// a restart later.
std::optional<update::Version> g_installed;
// g_installed as text for other threads (the HUD and the session check).
std::mutex g_installed_text_mutex;
std::string g_installed_text;
std::atomic<bool> g_newest{false};

std::wstring dir_of_path(const std::wstring& p) { return p.substr(0, p.find_last_of(L"\\/") + 1); }

std::wstring name_of_path(const std::wstring& p) { return p.substr(p.find_last_of(L"\\/") + 1); }

// 12-17: we are cdmp-core.dll, loaded by the signed loader (cdmp.asi). Otherwise cdmp.asi is this mod itself
// (installs from before 0.5.116), and the updater switches it to the loader layout.
bool core_mode() { return _wcsicmp(name_of_path(g_settings.asi_path).c_str(), update::kCoreName) == 0; }

bool read_file(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart <= static_cast<LONGLONG>(update::kMaxModBytes);
    if (ok) {
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size();
    }
    CloseHandle(h);
    if (!ok) out.clear();
    return ok;
}

// The FileVersion in a file's bytes (VS_FIXEDFILEINFO, as the launcher reads it). Not GetFileVersionInfo: for
// "cdmp.asi" that can answer with the module of that name already loaded (the old mod), not the file on disk.
std::optional<update::Version> version_in(const std::string& data) {
    static const char kSig[4] = {'\xBD', '\x04', '\xEF', '\xFE'};
    const size_t at = data.rfind(std::string_view(kSig, 4));
    if (at == std::string::npos || at + 16 > data.size()) return std::nullopt;
    uint32_t ms = 0, ls = 0;
    std::memcpy(&ms, data.data() + at + 8, 4);
    std::memcpy(&ls, data.data() + at + 12, 4);
    update::Version v;
    v.major = ms >> 16;
    v.minor = ms & 0xFFFF;
    v.patch = ls >> 16;
    return v;
}

std::optional<update::Version> version_of_file(const std::wstring& path) {
    std::string data;
    return read_file(path, data) ? version_in(data) : std::nullopt;
}

// Downloads a listed file and checks its size and SHA-256 against the signed list.
bool download(const std::string& url, uint64_t size, const std::string& sha, const std::string& what, std::string& file) {
    int status = 0;
    if (!http_get(path_of(url), static_cast<size_t>(size), file, status) || file.size() != size) {
        log::warn("Update: download of {} failed (HTTP {}, {} of {} bytes); trying again later", what, status,
                  file.size(), size);
        return false;
    }
    if (update::sha256_hex(file.data(), file.size()) != sha) {
        log::warn("Update: the downloaded {} does not match the update list (SHA-256); not installed", what);
        return false;
    }
    return true;
}

// Puts `data` at `path`, which may be a loaded DLL (it is renamed to .old first; Windows allows that) or a
// file downloaded earlier this session (`loaded` false: replaced in place).
bool put_file(const std::wstring& path, const std::string& data, bool loaded, const std::string& what) {
    const std::wstring tmp = path + L".new", old = path + L".old";
    if (!write_file(tmp, data)) {
        log::warn("Update: could not write {} (error {}); not installed", narrow(tmp), GetLastError());
        return false;
    }
    if (loaded && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES &&
        !MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        log::warn("Update: could not move the current {} aside (error {}); not installed", what, GetLastError());
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const DWORD err = GetLastError();
        if (loaded) MoveFileExW(old.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);  // put ours back
        DeleteFileW(tmp.c_str());
        log::warn("Update: could not put the new {} in place (error {}); not installed", what, err);
        return false;
    }
    return true;
}

// The mod update for this game build. Returns nothing: the caller keeps looking either way.
void update_mod(const update::Manifest& m, uint32_t pe, const update::Version& current, bool first) {
    const auto e = update::newer_mod(m, pe, current);
    if (!e) {
        if (first) log::info("Update: {} is the newest version for game build {:08X}", g_settings.version, pe);
        g_newest.store(true, std::memory_order_relaxed);
        return;
    }
    g_newest.store(false, std::memory_order_relaxed);
    log::info("Update: version {} is out for this game build; downloading ({} KB)", update::to_string(e->version),
              e->size / 1024);
    std::string file;
    if (!download(e->url, e->size, e->sha256, "mod " + update::to_string(e->version), file)) return;
    // Under the signed loader only a file carrying our signature can run: never install one that would not.
    if (core_mode() && !update::verify_core(update::kPublicKey, file)) {
        log::warn("Update: {} carries no valid CDMP signature, so the loader would refuse it; not installed",
                  update::to_string(e->version));
        return;
    }
    const std::wstring asi = g_settings.asi_path;
    // The file must say it is the version the list promised: a mislabelled
    // one would be downloaded again at every start (as the launcher checks).
    const auto fv = version_in(file);
    if (!fv || !(*fv == e->version)) {
        log::warn("Update: the downloaded file is version {}, not {} as listed; not installed",
                  fv ? update::to_string(*fv) : std::string("unknown"), update::to_string(e->version));
        return;
    }
    // Loaded = our own running file; after an install this session it is our (unloaded) download.
    if (!put_file(asi, file, !g_installed, narrow(name_of_path(asi)))) return;
    log::info("Update: version {} installed; it runs the next time you start the game "
              "([update] auto=0 in cdmp.ini turns updates off)",
              update::to_string(e->version));
    render::hud_notice(render::NoticeSlot::Update,
                       "CDMP " + update::to_string(e->version) + " is downloaded. Restart the game to use it.", false);
    g_installed = e->version;
    std::lock_guard lock(g_installed_text_mutex);
    g_installed_text = update::to_string(e->version);
}

bool g_switch_refused_logged = false;
bool g_loader_done = false;

// 12-17, old layout (cdmp.asi is the mod): once the list has a signed loader, the mod moves to cdmp-core.dll
// and the loader becomes cdmp.asi, from the next start. Only a mod file carrying our signature moves (the
// loader would refuse anything else): builds published before 0.5.116 wait for their next update.
void switch_to_loader(const update::Manifest& m) {
    if (core_mode() || !m.loader) return;
    const std::wstring asi = g_settings.asi_path, dir = dir_of_path(asi), core = dir + update::kCoreName;
    std::string mod;
    if (!read_file(asi, mod) || !update::verify_core(update::kPublicKey, mod)) {
        if (!g_switch_refused_logged) {
            log::info("Update: the signed loader is out, but this cdmp.asi carries no CDMP signature yet; it switches "
                      "with the next mod update");
        }
        g_switch_refused_logged = true;
        return;
    }
    const std::string what = "signed loader " + update::to_string(m.loader->version);
    std::string loader;
    if (!download(m.loader->url, m.loader->size, m.loader->sha256, what, loader)) return;
    const auto mod_version = version_in(mod);
    // The mod first (nothing loads cdmp-core.dll yet), then the loader over cdmp.asi.
    if (!put_file(core, mod, false, "cdmp-core.dll")) return;
    if (!put_file(asi, loader, !g_installed, "cdmp.asi")) {
        DeleteFileW(core.c_str());  // stay on the old layout, whole
        return;
    }
    log::info("Update: switched to the signed loader: from the next start cdmp.asi is the {} (code-signed) and "
              "the mod is cdmp-core.dll ({}), which the loader checks before it runs",
              what, mod_version ? update::to_string(*mod_version) : std::string("?"));
    // From here on, updates go to cdmp-core.dll, which nothing has loaded: replaced in place. The loader just
    // came from the list: no loader update this session (cdmp.asi.old is the loaded mod, it cannot move aside).
    g_settings.asi_path = core;
    g_loader_done = true;
    if (mod_version) g_installed = mod_version;
}

// New layout: a newer signed loader on the list replaces cdmp.asi (loaded: renamed aside), from the next start.
void update_loader(const update::Manifest& m) {
    if (!core_mode() || !m.loader || g_loader_done) return;
    const std::wstring loader_path = dir_of_path(g_settings.asi_path) + L"cdmp.asi";
    const auto have = version_of_file(loader_path);
    if (have && !(*have < m.loader->version)) return;
    const std::string what = "signed loader " + update::to_string(m.loader->version);
    std::string loader;
    if (!download(m.loader->url, m.loader->size, m.loader->sha256, what, loader)) return;
    if (!put_file(loader_path, loader, true, "cdmp.asi")) return;
    g_loader_done = true;
    log::info("Update: {} installed as cdmp.asi; it runs the next time you start the game", what);
}

// true when checking again could not change anything this game session.
bool run(bool first) {
    const std::wstring asi = g_settings.asi_path;
    // Last start's swaps: the old files are no longer loaded by anyone.
    if (first) {
        const std::wstring dir = dir_of_path(asi);
        for (const std::wstring& old : {asi + L".old", dir + L"cdmp.asi.old", dir + update::kCoreName + L".old"}) {
            if (GetFileAttributesW(old.c_str()) != INVALID_FILE_ATTRIBUTES && DeleteFileW(old.c_str())) {
                log::info("Update: the previous version's file ({}) removed", narrow(name_of_path(old)));
            }
        }
    }
    DeleteFileW((asi + L".new").c_str());
    const auto current = g_installed ? g_installed : update::parse_version(g_settings.version);
    const uint32_t pe = game_pe_timestamp();
    if (!current || !pe) {
        log::warn("Update: own version or game build unknown; not checking");
        return true;  // nothing a later look would change
    }
    const std::string bust = "?t=" + std::to_string(static_cast<long long>(std::time(nullptr)));
    std::string manifest, sig_text;
    int status = 0;
    if (!http_get("/update/manifest.txt" + bust, kMaxManifestBytes, manifest, status) ||
        !http_get("/update/manifest.txt.sig" + bust, 4096, sig_text, status)) {
        log::info("Update: could not check for a new version (HTTP {}); trying again in 30 minutes", status);
        return false;
    }
    const auto sig = update::base64_decode(sig_text);
    if (!sig || !update::verify_signature(update::kPublicKey, manifest, *sig)) {
        log::warn("Update: the update list's signature is not valid; ignored");
        return false;
    }
    const auto m = update::parse_manifest(manifest);
    if (!m) {
        log::warn("Update: the update list could not be read; ignored");
        return false;
    }
    // The developer's notice and this build's status go to the log only: the
    // launcher shows them in its window, and a bug report then carries them.
    if (m->notice) {
        if (m->notice->warn) log::warn("Update: notice from the CDMP developer: {}", m->notice->text);
        else log::info("Update: notice from the CDMP developer: {}", m->notice->text);
    }
    if (const auto* st = update::status_for(*m, pe); st && st->off) {
        log::warn("Update: co-op is known not to work on this game build ({:08X}) yet{}{}", pe,
                  st->text.empty() ? "" : ": ", st->text);
        render::hud_notice(render::NoticeSlot::GameBuild,
                           "co-op is known not to work on this game version yet" +
                               (st->text.empty() ? std::string(".") : ": " + st->text),
                           true);
    }
    update_mod(*m, pe, *current, first);
    switch_to_loader(*m);
    update_loader(*m);
    return false;  // keep looking: a newer one can still replace it this session
}

DWORD WINAPI thread_main(LPVOID) {
    Sleep(kStartDelayMs);
    for (bool first = true;; first = false) {
        try {
            if (run(first)) break;
        } catch (...) {
            log::warn("Update: check failed unexpectedly; trying again in 30 minutes");
        }
        Sleep(kRecheckMs);
    }
    return 0;
}

}  // namespace

bool newest() { return g_newest.load(std::memory_order_relaxed); }

std::string installed_version() {
    std::lock_guard lock(g_installed_text_mutex);
    return g_installed_text;
}

void start(const Settings& s) {
    if (!s.enabled) {
        log::info("Update: automatic updates off ([update] auto=0)");
        return;
    }
    if (s.asi_path.empty()) return;
    g_settings = s;
    if (HANDLE t = CreateThread(nullptr, 0, thread_main, nullptr, 0, nullptr)) CloseHandle(t);
}

}  // namespace cdmp::updater
