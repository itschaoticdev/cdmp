#include "mod/crash_log.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "mod/log.h"
#include "mod/net/horse_diag.h"

namespace cdmp {
namespace {

struct Range {
    uintptr_t lo = 0, hi = 0;
    bool has(uintptr_t a) const { return a >= lo && a < hi; }
};
Range g_exe, g_self;
// 0.5.136: the game's folder (bin64\, lower case), filled at install. A module in a folder BELOW it other than
// d3d12\ is another mod's (Player 12-21: CrimsonTrainer\native.dll); the game ships nothing in subfolders but D3D12.
wchar_t g_game_dir[MAX_PATH] = L"";
size_t g_game_dir_len = 0;

wchar_t lower_w(wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c; }

bool in_mod_subfolder(uintptr_t a) {
    if (!g_game_dir_len) return false;
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(a), &m) || !m) {
        return false;
    }
    wchar_t path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(m, path, MAX_PATH);
    if (!n || n <= g_game_dir_len) return false;
    for (size_t i = 0; i < g_game_dir_len; ++i) {
        if (lower_w(path[i]) != g_game_dir[i]) return false;
    }
    const wchar_t* rest = path + g_game_dir_len;
    const wchar_t* slash = rest;
    while (*slash && *slash != L'\\' && *slash != L'/') ++slash;
    if (!*slash) return false;  // straight in bin64: the game's own DLLs live there too
    static constexpr wchar_t kD3d12[] = L"d3d12";
    if (slash - rest == 5) {
        bool d3d = true;
        for (int i = 0; i < 5; ++i) d3d = d3d && lower_w(rest[i]) == kD3d12[i];
        if (d3d) return false;
    }
    return true;
}
PVOID g_handler = nullptr;

// Faults are rare but a game that handles some of its own would repeat them:
// each address once, and at most kMaxLines in all.
constexpr int kMaxLines = 12;
constexpr int kSeenSlots = 16;
std::atomic<int> g_lines{0};
std::atomic<FaultHook> g_fault_hook{nullptr};  // 0.5.102
char g_last_site[96] = "";  // 0.5.99, written by the handler (no allocation there)
std::atomic<unsigned long long> g_last_ms{0};  // 0.5.107: when (GetTickCount64)
std::atomic<uintptr_t> g_seen[kSeenSlots];
thread_local bool t_inside = false;

Range module_range(HMODULE m) {
    Range r;
    if (!m) return r;
    __try {
        const auto base = reinterpret_cast<uintptr_t>(m);
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        r = {base, base + nt->OptionalHeader.SizeOfImage};
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        r = {};
    }
    return r;
}

bool is_fault(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        case EXCEPTION_IN_PAGE_ERROR:
        case 0xC0000374:  // heap corruption
        // Not EXCEPTION_STACK_OVERFLOW: no stack left to format a line on.
            return true;
        default:
            return false;
    }
}

// True the first time this address is seen.
bool first_time(uintptr_t at) {
    for (auto& s : g_seen) {
        uintptr_t v = s.load(std::memory_order_relaxed);
        if (v == at) return false;
        if (v == 0 && s.compare_exchange_strong(v, at)) return true;
        if (v == at) return false;
    }
    return true;  // table full: still log (capped by kMaxLines)
}

// "exe+0x123", "cdmp+0x45" or "ntdll.dll+0x67"; the module name is looked up
// only for addresses outside the exe and the mod.
void where(uintptr_t a, char* out, size_t n) {
    if (g_exe.has(a)) {
        std::snprintf(out, n, "exe+0x%llX", static_cast<unsigned long long>(a - g_exe.lo));
        return;
    }
    if (g_self.has(a)) {
        std::snprintf(out, n, "cdmp+0x%llX", static_cast<unsigned long long>(a - g_self.lo));
        return;
    }
    HMODULE m = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(a), &m) &&
        m) {
        char path[MAX_PATH] = {};
        GetModuleFileNameA(m, path, MAX_PATH);
        const char* name = path;
        for (const char* p = path; *p; ++p) {
            if (*p == '\\' || *p == '/') name = p + 1;
        }
        std::snprintf(out, n, "%s+0x%llX", name, static_cast<unsigned long long>(a - reinterpret_cast<uintptr_t>(m)));
        return;
    }
    std::snprintf(out, n, "0x%llX", static_cast<unsigned long long>(a));
}

// Up to 8 return addresses into the exe or the mod among the top 96 stack slots.
int stack_trace(uintptr_t rsp, char* out, size_t n) {
    int found = 0;
    size_t used = 0;
    out[0] = 0;
    __try {
        for (int i = 0; i < 96 && found < 8; ++i) {
            const uintptr_t v = reinterpret_cast<const uintptr_t*>(rsp)[i];
            if (!g_exe.has(v) && !g_self.has(v)) continue;
            char one[48];
            where(v, one, sizeof one);
            const int w = std::snprintf(out + used, n - used, "%s%s", found ? " " : "", one);
            if (w <= 0 || static_cast<size_t>(w) >= n - used) break;
            used += static_cast<size_t>(w);
            ++found;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return found;
}

LONG CALLBACK on_exception(PEXCEPTION_POINTERS ep) {
    if (t_inside || !ep || !ep->ExceptionRecord || !ep->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD& er = *ep->ExceptionRecord;
    if (!is_fault(er.ExceptionCode)) return EXCEPTION_CONTINUE_SEARCH;
    const auto at = reinterpret_cast<uintptr_t>(er.ExceptionAddress);
    // Our own guarded reads (__try around game memory) fault on purpose.
    if (g_self.has(at)) return EXCEPTION_CONTINUE_SEARCH;
    // 12-13 (Codfish, "running 0x13FFF000A" 1 ms after a puppet hook went in; the game ran on): while
    // safetyhook writes a hook it makes the target and trampoline pages PAGE_READWRITE, and its own handler
    // holds any thread that runs into them until the page is executable again. Not a fault: not logged.
    if (er.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er.NumberParameters >= 2 &&
        er.ExceptionInformation[0] == 8 && er.ExceptionInformation[1] == at) {
        // Dem 12-13 21:03:00 (D3D12Core.dll+0x3CF8, 2 ms after the overlay hooked ExecuteCommandLists at +0x3370,
        // same page): the same for a DLL. Skipped only for an executable section of a loaded module, or a private
        // page within 2 GB of the exe or in the system DLL range (where safetyhook puts trampolines), so a jump
        // into heap or data is still logged.
        // cmill 12-13 22:10:51 (0.5.108, D3D12Core.dll+0x3870 in the hook's page): the write had finished and the
        // page was executable again by the time this ran, so it is RW or back to any execute protection.
        // MoustiKas 12-17 (3x, exe+0x3BB018, the sniffer hooking 0x3BB980 on the same page): PAGE_READWRITE asked
        // for an image page reads back as PAGE_WRITECOPY until the first write, which this list missed. In an
        // executable section of a module the protection no longer matters (an execute fault there means someone
        // changed it); it is checked only for private memory.
        MEMORY_BASIC_INFORMATION mbi{};
        const DWORD prot = VirtualQuery(er.ExceptionAddress, &mbi, sizeof mbi) ? (mbi.Protect & 0xFF) : 0;
        const bool prot_ok = prot == PAGE_READWRITE || prot == PAGE_WRITECOPY || prot == PAGE_EXECUTE ||
                             prot == PAGE_EXECUTE_READ || prot == PAGE_EXECUTE_READWRITE ||
                             prot == PAGE_EXECUTE_WRITECOPY;
        if (mbi.State == MEM_COMMIT && (prot_ok || mbi.Type == MEM_IMAGE)) {
            bool trap = false;
            if (mbi.Type == MEM_IMAGE) {
                __try {
                    const auto mod = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
                    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
                    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(mod + dos->e_lfanew);
                    const auto* sec = IMAGE_FIRST_SECTION(nt);
                    const uintptr_t rva = at - mod;
                    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
                        if (rva >= sec->VirtualAddress && rva < sec->VirtualAddress + sec->Misc.VirtualSize) {
                            trap = (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
                            break;
                        }
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    trap = false;
                }
            } else if (mbi.Type == MEM_PRIVATE && prot_ok) {
                const uintptr_t d = at > g_exe.lo ? at - g_exe.lo : g_exe.lo - at;
                trap = d < 0x80000000ull || at >= 0x7FF000000000ull;
            }
            if (trap) return EXCEPTION_CONTINUE_SEARCH;
        }
    }
    if (g_lines.load(std::memory_order_relaxed) >= kMaxLines || !first_time(at)) return EXCEPTION_CONTINUE_SEARCH;
    g_lines.fetch_add(1, std::memory_order_relaxed);
    t_inside = true;
    const CONTEXT& c = *ep->ContextRecord;
    char site[64], stack[512], access[64] = "";
    where(at, site, sizeof site);
    if ((er.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || er.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        er.NumberParameters >= 2) {
        const char* kind = er.ExceptionInformation[0] == 0 ? "reading" : er.ExceptionInformation[0] == 1 ? "writing"
                                                                                                       : "running";
        std::snprintf(access, sizeof access, " %s 0x%llX", kind,
                      static_cast<unsigned long long>(er.ExceptionInformation[1]));
    }
    stack_trace(c.Rsp, stack, sizeof stack);
    uint64_t copy_at = 0;
    const uint32_t copy = net::horse_diag_last_copy_here(copy_at);
    char copy_note[96] = "none";
    if (copy) {
        std::snprintf(copy_note, sizeof copy_note, "0x%08X %llu ms before", copy,
                      static_cast<unsigned long long>(GetTickCount64() - copy_at));
    }
    // 12-12 (LA Luka: CharacterCreator.asi, InstantSurgery.asi): a fault inside another .asi mod with none of
    // our code on the stack is that mod's - said so, so reports (and players) don't blame CDMP for it.
    const bool other_mod = (std::strstr(site, ".asi+") != nullptr || in_mod_subfolder(at)) &&
                           std::strstr(stack, "cdmp+") == nullptr;
    char line[1400];
    std::snprintf(line, sizeof line,
                  "Fault 0x%08lX at %s%s (thread %lu; %s) | copy this thread last updated: %s | stack: %s | "
                  "rax %llX rbx %llX rcx %llX rdx %llX rsi %llX rdi %llX rbp %llX rsp %llX r8 %llX r9 %llX r10 %llX "
                  "r11 %llX r12 %llX r13 %llX r14 %llX r15 %llX",
                  er.ExceptionCode, site, access, GetCurrentThreadId(),
                  other_mod ? "in another mod, not CDMP - if the game crashed, tell that mod's author"
                            : "if the game crashed, the last Fault line before its [Crash] line is the cause - please "
                              "report it",
                  copy_note, stack[0] ? stack : "-",
                  static_cast<unsigned long long>(c.Rax), static_cast<unsigned long long>(c.Rbx),
                  static_cast<unsigned long long>(c.Rcx), static_cast<unsigned long long>(c.Rdx),
                  static_cast<unsigned long long>(c.Rsi), static_cast<unsigned long long>(c.Rdi),
                  static_cast<unsigned long long>(c.Rbp), static_cast<unsigned long long>(c.Rsp),
                  static_cast<unsigned long long>(c.R8), static_cast<unsigned long long>(c.R9),
                  static_cast<unsigned long long>(c.R10), static_cast<unsigned long long>(c.R11),
                  static_cast<unsigned long long>(c.R12), static_cast<unsigned long long>(c.R13),
                  static_cast<unsigned long long>(c.R14), static_cast<unsigned long long>(c.R15));
    log::write(log::Level::Error, line);
    std::snprintf(g_last_site, sizeof g_last_site, "%s%s", site, other_mod ? " (another mod)" : "");
    g_last_ms.store(GetTickCount64(), std::memory_order_release);
    if (const FaultHook hook = g_fault_hook.load(std::memory_order_acquire)) hook(site);
    t_inside = false;
    return EXCEPTION_CONTINUE_SEARCH;  // the game handles it as before
}

}  // namespace

int crash_log_faults() { return g_lines.load(std::memory_order_relaxed); }

std::string crash_log_last_site() { return std::string(g_last_site); }
unsigned long long crash_log_last_ms() { return g_last_ms.load(std::memory_order_acquire); }

void crash_log_on_fault(FaultHook hook) { g_fault_hook.store(hook, std::memory_order_release); }

bool crash_log_install() {
    if (g_handler) return true;
    g_exe = module_range(GetModuleHandleW(nullptr));
    {
        wchar_t exe[MAX_PATH] = {};
        const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        size_t cut = 0;
        for (DWORD i = 0; i < n; ++i) {
            if (exe[i] == L'\\' || exe[i] == L'/') cut = i + 1;
        }
        for (size_t i = 0; i < cut; ++i) g_game_dir[i] = lower_w(exe[i]);
        g_game_dir[cut] = 0;
        g_game_dir_len = cut;
    }
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&crash_log_install), &self);
    g_self = module_range(self);
    g_handler = AddVectoredExceptionHandler(/*first=*/1, on_exception);
    log::info("Crash log: {} (faults in the game are written here before its own crash handler runs)",
              g_handler ? "installed" : "could not be installed");
    return g_handler != nullptr;
}

}  // namespace cdmp
