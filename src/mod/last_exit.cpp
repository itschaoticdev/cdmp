#include "mod/last_exit.h"

#include <windows.h>

#include <cstdio>
#include <cwchar>

#include "common/exit_marker.h"
#include "mod/crash_log.h"

namespace cdmp::last_exit {
namespace {

constexpr ULONGLONG kRewriteMs = 30000;

SRWLOCK g_lock = SRWLOCK_INIT;
bool g_active = false;  // begin() ran and no clean exit was written yet
// Fixed buffers: on_process_exit uses them without allocating.
wchar_t g_path[MAX_PATH * 2] = {};
wchar_t g_tmp[MAX_PATH * 2] = {};
char g_text[2048];
exit_marker::Marker g_marker;
ULONGLONG g_start_ms = 0;
ULONGLONG g_written_ms = 0;

// Temporary file + rename: a crash in the middle never leaves half a marker.
bool write_file(const char* data, size_t n) {
    HANDLE h = CreateFileW(g_tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    const bool ok = WriteFile(h, data, static_cast<DWORD>(n), &w, nullptr) && w == n;
    CloseHandle(h);
    return ok && MoveFileExW(g_tmp, g_path, MOVEFILE_REPLACE_EXISTING);
}

// Under g_lock.
void write_locked(bool clean) {
    g_marker.clean = clean;
    g_marker.uptime_s = (GetTickCount64() - g_start_ms) / 1000;
    g_marker.faults = static_cast<uint32_t>(crash_log_faults());
    const size_t n = exit_marker::format_to(g_marker, g_text, sizeof g_text);
    if (n) write_file(g_text, n);
    g_written_ms = GetTickCount64();
}

std::string read_previous() {
    HANDLE h = CreateFileW(g_path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string s(4096, '\0');
    DWORD got = 0;
    if (!ReadFile(h, s.data(), static_cast<DWORD>(s.size()), &got, nullptr)) got = 0;
    CloseHandle(h);
    s.resize(got);
    return s;
}

}  // namespace

std::string begin(const std::wstring& dir, const std::string& version) {
    if (dir.size() + 32 >= MAX_PATH * 2) return {};
    AcquireSRWLockExclusive(&g_lock);
    std::swprintf(g_path, MAX_PATH * 2, L"%scdmp_last_exit.txt", dir.c_str());
    std::swprintf(g_tmp, MAX_PATH * 2, L"%scdmp_last_exit.tmp", dir.c_str());
    const std::string note = exit_marker::unclean_note(exit_marker::parse(read_previous()));
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char started[32];
    std::snprintf(started, sizeof started, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond);
    g_marker = {};
    g_marker.started = started;
    g_marker.version = exit_marker::one_line(version);
    g_marker.state = "starting";
    g_start_ms = GetTickCount64();
    g_active = true;
    write_locked(false);
    ReleaseSRWLockExclusive(&g_lock);
    return note;
}

void update(const std::string& state) {
    const std::string s = exit_marker::one_line(state);
    AcquireSRWLockExclusive(&g_lock);
    if (g_active && (s != g_marker.state || GetTickCount64() - g_written_ms >= kRewriteMs)) {
        g_marker.state = s;
        g_marker.last_fault = crash_log_last_site();  // here, not at exit (no allocation there)
        write_locked(false);
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void mark_clean() {
    AcquireSRWLockExclusive(&g_lock);
    if (g_active) {
        write_locked(true);
        g_active = false;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void on_process_exit() {
    // Never wait: the thread holding the lock may have been killed already.
    if (!TryAcquireSRWLockExclusive(&g_lock)) return;
    if (g_active) {
        write_locked(true);
        g_active = false;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace cdmp::last_exit
