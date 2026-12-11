#include "mod/freeze_watch.h"

#include <cstdint>
#include <cstring>
#include <format>
#include <string>

#include "mod/log.h"
#include "mod/net/troc_sniffer.h"
#include "mod/render/dx12_hook.h"

namespace cdmp {
namespace {

constexpr DWORD kPollMs = 250;
constexpr uint64_t kStallMs = 2000;        // no frame for this long = a freeze worth a look
constexpr uint64_t kSecondLookMs = 8000;   // still frozen: one more sample (a hang, not a hitch)
constexpr int kMaxFreezes = 8;             // per session
constexpr size_t kStackCopy = 16 * 1024;
constexpr int kMaxFrames = 16;

// Everything the copy needs is allocated before the thread is suspended: while it is, this thread
// takes no lock and allocates nothing (the suspended thread may hold the heap or loader lock).
struct Sample {
    alignas(16) CONTEXT ctx;
    uint8_t stack[kStackCopy];
    size_t stack_len;
    uintptr_t stack_at;
    bool ok;
};

// SEH only: no C++ objects here.
size_t copy_stack(uintptr_t from, uint8_t* out, size_t cap) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(from), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return 0;
    const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    size_t n = end > from ? static_cast<size_t>(end - from) : 0;
    if (n > cap) n = cap;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(from), n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return n;
}

void take(DWORD tid, Sample& s) {
    s.ok = false;
    s.stack_len = 0;
    HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!t) return;
    if (SuspendThread(t) != static_cast<DWORD>(-1)) {
        s.ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(t, &s.ctx)) {
            s.stack_at = static_cast<uintptr_t>(s.ctx.Rsp);
            s.stack_len = copy_stack(s.stack_at, s.stack, sizeof s.stack);
            s.ok = true;
        }
        ResumeThread(t);
    }
    CloseHandle(t);
}

bool readable_code(uintptr_t a) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi)) return false;
    constexpr DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return mbi.State == MEM_COMMIT && mbi.Type == MEM_IMAGE && (mbi.Protect & exec) != 0;
}

// A return address: right after a call (E8 rel32, or FF /2 with a 2..7 byte encoding).
bool after_call(uintptr_t a) {
    if (!readable_code(a - 8)) return false;
    uint8_t b[8];
    std::memcpy(b, reinterpret_cast<const void*>(a - 8), sizeof b);
    if (b[3] == 0xE8) return true;  // a - 5
    for (int k : {2, 3, 6, 7}) {
        const uint8_t op = b[8 - k], modrm = b[8 - k + 1];
        if (op == 0xFF && ((modrm >> 3) & 7) == 2) return true;
    }
    return false;
}

std::string where(uintptr_t a) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(a), &m) || !m) {
        return std::format("0x{:X}", a);
    }
    if (m == GetModuleHandleW(nullptr)) return std::format("exe+0x{:X}", a - reinterpret_cast<uintptr_t>(m));
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(m, path, MAX_PATH);
    std::wstring w = path;
    w = w.substr(w.find_last_of(L"\\/") + 1);
    std::string name;
    for (wchar_t c : w) name += c < 128 ? static_cast<char>(c) : '?';
    return std::format("{}+0x{:X}", name, a - reinterpret_cast<uintptr_t>(m));
}

std::string describe(const Sample& s) {
    if (!s.ok) return "could not read the present thread";
    std::string out = "rip " + where(static_cast<uintptr_t>(s.ctx.Rip)) + " | calls:";
    int n = 0;
    for (size_t i = 0; i + 8 <= s.stack_len && n < kMaxFrames; i += 8) {
        uintptr_t v;
        std::memcpy(&v, s.stack + i, 8);
        if (v < 0x10000 || !readable_code(v) || !after_call(v)) continue;
        out += " " + where(v);
        ++n;
    }
    if (n == 0) out += " none found";
    return out;
}

bool game_in_front() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId() && !IsIconic(fg);
}

struct Watch {
    HANDLE stop;
};

DWORD WINAPI run(LPVOID arg) {
    const HANDLE stop = static_cast<Watch*>(arg)->stop;
    delete static_cast<Watch*>(arg);
    auto* s = new Sample();
    uint64_t last_count = 0, last_change = GetTickCount64(), stall_from = 0;
    int freezes = 0, looks = 0;
    bool told_on = false;
    while (WaitForSingleObject(stop, kPollMs) != WAIT_OBJECT_0) {
        const uint64_t now = GetTickCount64();
        const uint64_t count = render::presents();
        if (count != last_count) {
            if (stall_from && looks) {
                log::info("Freeze: frames again after {:.1f} s", (now - stall_from) / 1000.0);
            }
            last_count = count;
            last_change = now;
            stall_from = 0;
            looks = 0;
            continue;
        }
        if (count < 300 || freezes >= kMaxFreezes) continue;  // not drawing yet / enough for one session
        if (!told_on) {
            told_on = true;
            log::info("Freeze watch: on (a stop of {} s or more in frames while the game is in front is logged "
                      "with where the game was)", kStallMs / 1000);
        }
        if (!game_in_front()) {
            last_change = now;  // in the background the game may stop drawing on purpose
            continue;
        }
        const uint64_t stalled = now - last_change;
        const bool first = looks == 0 && stalled >= kStallMs;
        const bool second = looks == 1 && stalled >= kSecondLookMs;
        if (!first && !second) continue;
        const DWORD tid = render::present_thread();
        if (!tid) continue;
        if (first) {
            stall_from = last_change;
            ++freezes;
        }
        ++looks;
        take(tid, *s);
        const bool loading = net::sniffer_world_loading();
        log::warn("Freeze{}: no frame for {:.1f} s (frame {}{}), present thread {}: {}", second ? " (still)" : "",
                  stalled / 1000.0, count, loading ? ", world loading" : "", tid, describe(*s));
    }
    delete s;
    return 0;
}

}  // namespace

void freeze_watch_start(HANDLE stop) {
    auto* w = new Watch{stop};
    if (HANDLE t = CreateThread(nullptr, 0, run, w, 0, nullptr)) {
        CloseHandle(t);
    } else {
        delete w;
    }
}

}  // namespace cdmp
