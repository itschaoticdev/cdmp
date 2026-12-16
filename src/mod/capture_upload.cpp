#include "mod/capture_upload.h"

#include <windows.h>
#include <compressapi.h>

#include <algorithm>
#include <string>
#include <vector>

#include "common/capture_format.h"
#include "mod/http_client.h"
#include "mod/log.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::capture_upload {
namespace {

constexpr DWORD kAskTimeoutMs = 8000;
constexpr DWORD kPartTimeoutMs = 120000;      // one part on a slow link

Settings g_s;
HANDLE g_stop = nullptr, g_thread = nullptr;

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }  // ASCII only (queries)

bool stopping() { return WaitForSingleObject(g_stop, 0) == WAIT_OBJECT_0; }

bool read_small(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[512];
    DWORD got = 0;
    const bool ok = ReadFile(h, buf, sizeof buf, &got, nullptr) != 0;
    CloseHandle(h);
    out.assign(buf, ok ? got : 0);
    return ok;
}

void ask() {
    const std::string q = "/api/capture/want?name=" + capture::url_encode(g_s.name) + "&role=" +
                          capture::url_encode(g_s.role) + "&build=" + capture::url_encode(g_s.build) +
                          "&version=" + capture::url_encode(g_s.version);
    const http::Response r = http::request(L"GET", widen(q), nullptr, {}, g_s.version, kAskTimeoutMs);
    if (r.status != 200) return;  // quiet: most players are never asked
    const capture::Want w = capture::parse_want(r.body);
    if (!w.record) return;
    log::info("Capture: the CDMP developer asked for this session's packet capture (ticket {}) - recording",
              w.ticket.substr(0, 8));
    net::sniffer_record_request(w.ticket);
}

// LZMS, one block; "" on failure.
std::string compress_block(COMPRESSOR_HANDLE c, const std::string& raw) {
    SIZE_T need = 0;
    if (!Compress(c, raw.data(), raw.size(), nullptr, 0, &need) && GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return {};
    std::string out(need, '\0');
    SIZE_T got = 0;
    if (!Compress(c, raw.data(), raw.size(), out.data(), out.size(), &got)) return {};
    out.resize(got);
    return out;
}

void remove_files(const std::wstring& stem, bool with_data) {
    DeleteFileW((stem + L".ticket").c_str());
    if (with_data) {
        DeleteFileW((stem + L".bin").c_str());
        DeleteFileW((stem + L".log").c_str());
    }
}

enum class Result { Sent, GiveUp, Later };

Result send_one(const std::wstring& stem, const capture::TicketFile& tf) {
    HANDLE h = CreateFileW((stem + L".bin").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return Result::GiveUp;  // nothing to send
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    const uint64_t bytes = static_cast<uint64_t>(size.QuadPart);
    if (bytes == 0 || bytes > capture::kMaxCaptureBytes) {
        CloseHandle(h);
        log::info("Capture: {} is {} MB - not sent (limit {} MB)", narrow(stem), bytes >> 20,
                  capture::kMaxCaptureBytes >> 20);
        return Result::GiveUp;
    }
    const uint32_t count = capture::part_count(bytes);
    const http::Response st =
        http::request(L"GET", widen("/api/capture/status?ticket=" + tf.ticket), nullptr, {}, g_s.version, kAskTimeoutMs);
    if (st.status == 403 || st.status == 404) {
        CloseHandle(h);
        return Result::GiveUp;  // ticket expired or unknown
    }
    if (st.status != 200) {
        CloseHandle(h);
        return Result::Later;
    }
    const uint64_t have = capture::parse_have(st.body);
    COMPRESSOR_HANDLE comp = nullptr;
    if (!CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &comp)) {
        CloseHandle(h);
        log::warn("Capture: no compressor on this PC (error {}); the capture stays here", GetLastError());
        return Result::Later;
    }
    uint64_t sent_comp = 0;
    Result res = Result::Sent;
    std::string raw;
    for (uint32_t i = 0; i < count && res == Result::Sent; ++i) {
        if (stopping()) {
            res = Result::Later;
            break;
        }
        if (i < 64 && (have >> i & 1)) continue;
        const uint64_t at = uint64_t{i} * capture::kBlockBytes;
        const size_t n = static_cast<size_t>(std::min<uint64_t>(capture::kBlockBytes, bytes - at));
        raw.resize(n);
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(at);
        DWORD got = 0;
        if (!SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) || !ReadFile(h, raw.data(), static_cast<DWORD>(n), &got, nullptr) ||
            got != n) {
            res = Result::GiveUp;
            break;
        }
        const std::string c = compress_block(comp, raw);
        if (c.empty() || c.size() + capture::kFrameHeader > capture::kMaxPartBody) {
            res = Result::GiveUp;
            break;
        }
        const std::string body = capture::frame_header(i, count, static_cast<uint32_t>(n), static_cast<uint32_t>(c.size())) + c;
        const std::string q = "/api/capture?ticket=" + tf.ticket + "&part=" + std::to_string(i) +
                              "&of=" + std::to_string(count) + "&raw=" + std::to_string(n);
        const http::Response r =
            http::request(L"POST", widen(q), L"application/octet-stream", body, g_s.version, kPartTimeoutMs);
        if (r.status == 403 || r.status == 404) res = Result::GiveUp;
        else if (r.status != 200) res = Result::Later;
        else sent_comp += body.size();
    }
    CloseCompressor(comp);
    CloseHandle(h);
    if (res == Result::Sent) {
        log::info("Capture: sent {} ({} MB, {} MB compressed, {} parts) to the CDMP developer - thank you", narrow(stem),
                  bytes >> 20, sent_comp >> 20, count);
    } else if (res == Result::Later) {
        log::info("Capture: {} not fully sent yet; the rest goes at the next start", narrow(stem));
    }
    return res;
}

void send_waiting() {
    const std::wstring current = net::sniffer_current_stem();
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((g_s.dir + L"cdmp_packets_*.ticket").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    std::vector<std::wstring> stems;
    do {
        std::wstring n = fd.cFileName;
        if (n.size() > 7) stems.push_back(g_s.dir + n.substr(0, n.size() - 7));
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    std::sort(stems.begin(), stems.end());
    for (const auto& stem : stems) {
        if (stopping()) return;
        if (stem == current) continue;  // this session's, still being written
        std::string text;
        if (!read_small(stem + L".ticket", text)) continue;
        const auto tf = capture::parse_ticket_file(text);
        if (!tf) {
            DeleteFileW((stem + L".ticket").c_str());
            continue;
        }
        const Result r = send_one(stem, *tf);
        if (r == Result::Sent) {
            remove_files(stem, tf->asked);
        } else if (r == Result::GiveUp) {
            log::info("Capture: {} can't be sent any more (ticket expired or file unreadable); {}", narrow(stem),
                      tf->asked ? "deleted" : "kept ([sniffer] record=1)");
            remove_files(stem, tf->asked);
        } else {
            return;  // server unreachable: everything waits for the next start
        }
    }
}

DWORD WINAPI worker(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    try {
        if (g_s.ask) ask();
        if (WaitForSingleObject(g_stop, g_s.upload_delay_ms) == WAIT_OBJECT_0) return 0;
        send_waiting();
    } catch (...) {
    }
    return 0;
}

}  // namespace

void start(const Settings& s) {
    if (g_thread) return;
    g_s = s;
    if (!g_s.dir.empty() && g_s.dir.back() != L'\\' && g_s.dir.back() != L'/') g_s.dir += L'\\';
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) return;
    g_thread = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
}

void stop() {
    if (!g_thread) return;
    SetEvent(g_stop);
    WaitForSingleObject(g_thread, 1000);  // a part in flight is simply sent again next start
    CloseHandle(g_thread);
    g_thread = nullptr;
}

}  // namespace cdmp::capture_upload
