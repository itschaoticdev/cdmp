#include "mod/live_log.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

#include "common/live_log_format.h"
#include "mod/log.h"

namespace cdmp::live_log {
namespace {

constexpr size_t kEarlyBytes = 256 * 1024;
constexpr uint32_t kIntervalMs = 3000;
constexpr int kGiveUpAfter = 20;  // failed sends in a row (~15 min at 60 s)
constexpr size_t kCrashReadBytes = 2 * 1024 * 1024;

SRWLOCK g_lock = SRWLOCK_INIT;
live::LineQueue g_queue{kEarlyBytes};  // under g_lock
std::atomic<bool> g_accepting{false};
HANDLE g_wake = nullptr, g_stop = nullptr, g_thread = nullptr;
live::Header g_header;
Settings g_settings;
thread_local bool t_in_tap = false;

void tap(log::Level level, std::string_view line) {
    if (t_in_tap || !g_accepting.load(std::memory_order_relaxed)) return;
    t_in_tap = true;
    try {
        std::string copy(line);
        AcquireSRWLockExclusive(&g_lock);
        g_queue.push(std::move(copy));
        ReleaseSRWLockExclusive(&g_lock);
        if (g_wake && (level == log::Level::Error || line.find("Fault 0x") != std::string_view::npos)) {
            SetEvent(g_wake);
        }
    } catch (...) {
    }
    t_in_tap = false;
}

std::string new_session_id() {
    uint8_t r[16] = {};
    if (BCryptGenRandom(nullptr, r, sizeof r, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        const uint64_t t = GetTickCount64() ^ (static_cast<uint64_t>(GetCurrentProcessId()) << 32);
        for (int i = 0; i < 16; ++i) r[i] = static_cast<uint8_t>(t >> (8 * (i % 8)) ^ (i * 37));
    }
    std::string out;
    char b[3];
    for (const uint8_t v : r) {
        std::snprintf(b, sizeof b, "%02x", v);
        out += b;
    }
    return out;
}

// POST body to https://kServer/path; the HTTP status, or 0 if it never got there.
int post(const wchar_t* path, const std::string& body) {
    int status = 0;
    const std::wstring ua = L"cdmp/" + std::wstring(g_header.version.begin(), g_header.version.end());
    HINTERNET s = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return 0;
    WinHttpSetTimeouts(s, 5000, 5000, 5000, 5000);
    const std::string host = kServer;
    const std::wstring whost(host.begin(), host.end());
    HINTERNET c = WinHttpConnect(s, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"POST", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_SECURE)
                    : nullptr;
    if (r) {
        static const wchar_t kHeaders[] = L"Content-Type: application/json\r\n";
        if (WinHttpSendRequest(r, kHeaders, static_cast<DWORD>(-1L), const_cast<char*>(body.data()),
                               static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) &&
            WinHttpReceiveResponse(r, nullptr)) {
            DWORD code = 0, len = sizeof code;
            if (WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                    &code, &len, WINHTTP_NO_HEADER_INDEX)) {
                status = static_cast<int>(code);
            }
        }
        WinHttpCloseHandle(r);
    }
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return status;
}

bool read_file(const std::wstring& path, std::string& head, std::string& tail) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) != 0;
    auto read_at = [&](uint64_t at, size_t n, std::string& out) {
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(at);
        out.resize(n);
        DWORD got = 0;
        ok = ok && SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) &&
             ReadFile(h, out.data(), static_cast<DWORD>(n), &got, nullptr);
        out.resize(ok ? got : 0);
    };
    if (ok) {
        const uint64_t n = static_cast<uint64_t>(size.QuadPart);
        read_at(0, static_cast<size_t>(n < 8192 ? n : 8192), head);
        const size_t tn = static_cast<size_t>(n < kCrashReadBytes ? n : kCrashReadBytes);
        read_at(n - tn, tn, tail);
    }
    CloseHandle(h);
    return ok;
}

// The previous session's log (cdmp.1.log), once, if it ended in a crash.
void upload_previous_crash() {
    std::string head, tail;
    if (!read_file(g_settings.dir + L"cdmp.1.log", head, tail) || !live::log_shows_crash(tail)) return;
    const uint64_t id = live::fnv1a(tail);
    char idhex[20];
    std::snprintf(idhex, sizeof idhex, "%016llx", static_cast<unsigned long long>(id));
    const std::wstring marker = g_settings.dir + L"cdmp_uploaded.txt";
    std::string sent, ignored;
    read_file(marker, ignored, sent);
    if (sent.find(idhex) != std::string::npos) return;
    std::string game = live::game_version_in_log(head);
    if (game.empty()) game = live::game_version_in_log(tail);
    // The exit marker's note goes on top (the id above stays the log's own).
    const std::string sent_tail =
        g_settings.previous_exit.empty() ? tail : "[cdmp] Last exit: " + g_settings.previous_exit + "\n" + tail;
    const int status = post(L"/api/report", live::crash_report_body(g_header.version, g_header.name, game, sent_tail));
    log::info("Live log: the last session ended in a crash; its log {} (HTTP {})",
              status == 200 ? "was sent to the CDMP developer" : "could not be sent", status);
    if (status != 200 && status != 400 && status != 413) return;  // try again next start
    // Keep the last 20 ids.
    std::vector<std::string> ids;
    for (size_t at = 0; at < sent.size();) {
        size_t nl = sent.find('\n', at);
        if (nl == std::string::npos) nl = sent.size();
        if (nl > at) ids.push_back(sent.substr(at, nl - at));
        at = nl + 1;
    }
    std::string keep;
    for (size_t i = ids.size() > 19 ? ids.size() - 19 : 0; i < ids.size(); ++i) keep += ids[i] + "\n";
    keep += std::string(idhex) + "\n";
    HANDLE h = CreateFileW(marker.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, keep.data(), static_cast<DWORD>(keep.size()), &w, nullptr);
        CloseHandle(h);
    }
}

// Sends one batch; false = try again later (lines put back).
enum class Sent { Ok, Retry, Dropped, Empty };
Sent send_batch(size_t& bytes) {
    AcquireSRWLockExclusive(&g_lock);
    std::vector<std::string> lines = g_queue.take();
    const uint64_t dropped = g_queue.dropped();
    ReleaseSRWLockExclusive(&g_lock);
    if (lines.empty()) return Sent::Empty;
    for (auto& l : lines) {
        l = live::clean_line(l);
        live::scrub_room_codes(l);
    }
    const std::string body = live::live_body(g_header, lines, dropped);
    const int status = post(L"/api/live", body);
    bytes = body.size();
    if (status == 200) return Sent::Ok;
    if (status == 400 || status == 413) return Sent::Dropped;  // the server will never take it
    AcquireSRWLockExclusive(&g_lock);
    g_queue.put_back(std::move(lines));
    ReleaseSRWLockExclusive(&g_lock);
    return Sent::Retry;
}

DWORD WINAPI sender(LPVOID) {
    try {
        upload_previous_crash();
    } catch (...) {
    }
    uint32_t wait = kIntervalMs;
    int failures = 0;
    size_t sent_bytes = 0;
    bool stopping = false;
    while (!stopping) {
        const HANDLE handles[2] = {g_stop, g_wake};
        const DWORD r = WaitForMultipleObjects(2, handles, FALSE, wait);
        stopping = r == WAIT_OBJECT_0;
        // Several batches in a row while lines are waiting (a burst, or the
        // first send of the session), one request at a time.
        for (int round = 0; round < (stopping ? 1 : 8); ++round) {
            size_t bytes = 0;
            Sent s;
            try {
                s = send_batch(bytes);
            } catch (...) {
                s = Sent::Retry;
            }
            if (s == Sent::Empty) break;
            if (s == Sent::Retry) {
                wait = live::next_backoff_ms(wait);
                if (++failures >= kGiveUpAfter) {
                    g_accepting = false;
                    log::info("Live log: the server could not be reached {} times; not sending any more this "
                              "session (cdmp.log has everything)",
                              failures);
                    return 0;
                }
                break;
            }
            failures = 0;
            wait = kIntervalMs;
            sent_bytes += bytes;
            if (sent_bytes >= live::kSessionBytes) {
                g_accepting = false;
                log::info("Live log: {} MB sent this session, the limit; the rest stays in cdmp.log",
                          live::kSessionBytes / (1024 * 1024));
                return 0;
            }
        }
    }
    return 0;
}

}  // namespace

void begin() {
    g_accepting = true;
    log::set_tap(tap);
}

void start(const Settings& s) {
    if (!s.enabled) {
        log::set_tap(nullptr);
        g_accepting = false;
        AcquireSRWLockExclusive(&g_lock);
        g_queue.clear();
        ReleaseSRWLockExclusive(&g_lock);
        log::info("Live log: off ([report] live_log=1 in cdmp.ini sends this log live to the CDMP developer)");
        return;
    }
    if (g_thread) return;
    g_settings = s;
    g_header.session = new_session_id();
    g_header.version = s.version;
    g_header.role = s.host ? "host" : "guest";
    g_header.name = s.name;
    AcquireSRWLockExclusive(&g_lock);
    g_queue.set_cap(live::kQueueBytes);
    ReleaseSRWLockExclusive(&g_lock);
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    log::set_tap(tap);
    g_accepting = true;
    log::info("Live log: ON - this session's log goes to https://{}/api/live (session {}; room codes removed; "
              "[report] live_log=0 in cdmp.ini turns it off)",
              kServer, g_header.session.substr(0, 8));
    g_thread = CreateThread(nullptr, 0, sender, nullptr, 0, nullptr);
}

void stop() {
    if (!g_thread) {
        log::set_tap(nullptr);
        return;
    }
    SetEvent(g_stop);
    WaitForSingleObject(g_thread, 3000);
    log::set_tap(nullptr);
    g_accepting = false;
    CloseHandle(g_thread);
    g_thread = nullptr;
}

}  // namespace cdmp::live_log
