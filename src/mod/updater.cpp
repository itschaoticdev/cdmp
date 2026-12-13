#include "mod/updater.h"

#include <windows.h>
#include <winhttp.h>

#include <chrono>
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

// FileVersion a.b.c of a PE file's version resource (cmake/cdmp_version.rc.in).
std::optional<update::Version> file_version(const std::wstring& path) {
    DWORD ignored = 0;
    const DWORD n = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (!n) return std::nullopt;
    std::vector<uint8_t> data(n);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, n, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info || len < sizeof *info) {
        return std::nullopt;
    }
    update::Version v;
    v.major = HIWORD(info->dwFileVersionMS);
    v.minor = LOWORD(info->dwFileVersionMS);
    v.patch = HIWORD(info->dwFileVersionLS);
    return v;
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

// true when checking again could not change anything this game session.
bool run(bool first) {
    const std::wstring asi = g_settings.asi_path, old_asi = asi + L".old", new_asi = asi + L".new";
    // Last start's swap: the old file is no longer loaded by anyone.
    if (first && GetFileAttributesW(old_asi.c_str()) != INVALID_FILE_ATTRIBUTES && DeleteFileW(old_asi.c_str())) {
        log::info("Update: the previous version's file (cdmp.asi.old) removed");
    }
    DeleteFileW(new_asi.c_str());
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
    const auto e = update::newer_mod(*m, pe, *current);
    if (!e) {
        if (first) log::info("Update: {} is the newest version for game build {:08X}", g_settings.version, pe);
        return false;
    }
    log::info("Update: version {} is out for this game build; downloading ({} KB)", update::to_string(e->version),
              e->size / 1024);
    std::string file;
    if (!http_get(path_of(e->url), static_cast<size_t>(e->size), file, status) || file.size() != e->size) {
        log::warn("Update: download of {} failed (HTTP {}, {} of {} bytes); trying again next start",
                  update::to_string(e->version), status, file.size(), e->size);
        return false;
    }
    if (update::sha256_hex(file.data(), file.size()) != e->sha256) {
        log::warn("Update: the downloaded file does not match the update list (SHA-256); not installed");
        return false;
    }
    if (!write_file(new_asi, file)) {
        log::warn("Update: could not write {} (error {}); not installed", narrow(new_asi), GetLastError());
        return false;
    }
    // The file must say it is the version the list promised: a mislabelled
    // one would be downloaded again at every start (as the launcher checks).
    if (const auto fv = file_version(new_asi); !fv || !(*fv == e->version)) {
        log::warn("Update: the downloaded file is version {}, not {} as listed; not installed",
                  fv ? update::to_string(*fv) : std::string("unknown"), update::to_string(e->version));
        DeleteFileW(new_asi.c_str());
        return false;
    }
    if (g_installed) {
        // cdmp.asi is our earlier download, not loaded: replace it in place.
        if (!MoveFileExW(new_asi.c_str(), asi.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            log::warn("Update: could not replace the downloaded {} (error {}); it runs next start",
                      update::to_string(*g_installed), GetLastError());
            DeleteFileW(new_asi.c_str());
            return false;
        }
    } else if (!MoveFileExW(asi.c_str(), old_asi.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        log::warn("Update: could not move the current cdmp.asi aside (error {}); not installed", GetLastError());
        DeleteFileW(new_asi.c_str());
        return false;
    }
    if (!g_installed && !MoveFileExW(new_asi.c_str(), asi.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const DWORD err = GetLastError();
        MoveFileExW(old_asi.c_str(), asi.c_str(), MOVEFILE_REPLACE_EXISTING);  // put ours back
        DeleteFileW(new_asi.c_str());
        log::warn("Update: could not put the new cdmp.asi in place (error {}); kept {}", err, g_settings.version);
        return false;
    }
    log::info("Update: version {} installed; it runs the next time you start the game "
              "([update] auto=0 in cdmp.ini turns updates off)",
              update::to_string(e->version));
    render::hud_notice(render::NoticeSlot::Update,
                       "CDMP " + update::to_string(e->version) + " is downloaded. Restart the game to use it.", false);
    g_installed = e->version;
    {
        std::lock_guard lock(g_installed_text_mutex);
        g_installed_text = update::to_string(e->version);
    }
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
