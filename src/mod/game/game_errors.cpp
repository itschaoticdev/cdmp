#include "mod/game/game_errors.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>

#include <safetyhook.hpp>

#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/last_exit.h"
#include "mod/log.h"
#include "mod/render/dx12_hook.h"

namespace cdmp::game {
namespace {
namespace off = build_4090;

// Entry of the logger: arguments 10-13 on the stack ([rsp] = return address).
// Seen at a call site (0x35AED1..0x35AF10): arg10 dword = code, arg11 dword =
// severity, arg12 = const char* message (printf format), arg13 = first value.
constexpr uintptr_t kErrorLogger = 0x3BCDA0;  // 2976 0x35D8D0; 3732 by caller votes (8/9)
constexpr uint8_t kErrorLoggerHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08};  // a plain prologue on 3732 (2976: jmp into .xtls)
constexpr uint32_t kArgCode = 0x50, kArgSeverity = 0x58, kArgText = 0x60, kArgValue = 0x68;
constexpr int kExtraValues = 3;  // arguments 14-16 (more format values, if any)

struct Entry {
    uintptr_t caller;
    uint32_t code;
    uint32_t severity;
    uint64_t value;
    uint64_t extra[kExtraValues];
    char text[160];
};
SafetyHookMid g_hook;
safetyhook::Allocation g_stub;  // our own copy of the logger's leading jmp, hooked instead
SRWLOCK g_lock = SRWLOCK_INIT;
Entry g_ring[32];
uint32_t g_count = 0;
uint64_t g_lost = 0;
uintptr_t g_base = 0;

bool copy_entry(uint64_t rsp, Entry& e) {
    __try {
        e.caller = *reinterpret_cast<const uintptr_t*>(rsp);
        e.code = *reinterpret_cast<const uint32_t*>(rsp + kArgCode);
        e.severity = *reinterpret_cast<const uint32_t*>(rsp + kArgSeverity);
        e.value = *reinterpret_cast<const uint64_t*>(rsp + kArgValue);
        for (int k = 0; k < kExtraValues; ++k) {
            e.extra[k] = *reinterpret_cast<const uint64_t*>(rsp + kArgValue + 8 + 8 * k);
        }
        const char* text = *reinterpret_cast<const char* const*>(rsp + kArgText);
        size_t i = 0;
        if (text) {
            for (; i + 1 < sizeof e.text && text[i]; ++i) e.text[i] = text[i];
        }
        e.text[i] = '\0';
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// "Terminate 시작." / "종료 이벤트 발생" (quit event): the game is quitting. Marked here,
// on the game's own thread, not in game_errors_drain: the game often ended its
// process before the drain ran (11 clean marks vs 86 "did not exit cleanly" in the
// live logs by 12-05; nasooor141 quit from the menu 3 times, all read as crashes).
constexpr char kQuitEvent[] = "\xEC\xA2\x85\xEB\xA3\x8C \xEC\x9D\xB4\xEB\xB2\xA4\xED\x8A\xB8 \xEB\xB0\x9C\xEC\x83\x9D";
bool is_quit_text(const char* text) {
    return std::strncmp(text, "Terminate", 9) == 0 || std::strncmp(text, kQuitEvent, sizeof kQuitEvent - 1) == 0;
}

void on_error(safetyhook::Context& ctx) {
    Entry e;
    if (!copy_entry(ctx.rsp, e)) return;
    static std::atomic<bool> quit_seen{false};
    if (is_quit_text(e.text) && !quit_seen.exchange(true)) last_exit::on_process_exit();  // never waits
    if (!TryAcquireSRWLockExclusive(&g_lock)) {
        ++g_lost;
        return;
    }
    if (g_count < 32) g_ring[g_count++] = e;
    else ++g_lost;
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace

bool game_errors_install() {
    if (g_hook) return true;
    g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uint8_t head[sizeof kErrorLoggerHead];
    if (g_base != off::kImageBase || !safe_read(g_base + kErrorLogger, head, sizeof head) ||
        std::memcmp(head, kErrorLoggerHead, sizeof head) != 0) {
        log::warn("Game errors: logger not recognised; not hooked");
        return false;
    }
    auto* target = reinterpret_cast<uint8_t*>(g_base + kErrorLogger);
    auto direct = safetyhook::MidHook::create(target, on_error);
    if (direct) {
        g_hook = std::move(*direct);
        log::info("Game errors: hook installed (the game's internal errors go to this log)");
        return true;
    }
    log::info("Game errors: direct hook not possible (safetyhook error {}, inline {}); using a stub",
              static_cast<int>(direct.error().type),
              direct.error().type == safetyhook::MidHook::Error::BAD_INLINE_HOOK
                  ? static_cast<int>(direct.error().inline_hook_error.type)
                  : -1);

    // The logger is a lone `jmp rel32` into Denuvo's .xtls. Copy that jmp into
    // memory of ours near it, hook the copy (clean bytes), then point the
    // original jmp at the copy. Only 4 bytes of the game change.
    int32_t rel = 0;
    std::memcpy(&rel, target + 1, 4);
    uint8_t* const dest = target + 5 + rel;
    auto alloc = safetyhook::Allocator::global()->allocate_near({target}, 32);
    if (!alloc) {
        log::warn("Game errors: no memory near the logger; not hooked");
        return false;
    }
    g_stub = std::move(*alloc);
    uint8_t* stub = g_stub.data();
    const int64_t to_dest = dest - (stub + 5);
    const int64_t to_stub = stub - (target + 5);
    if (to_dest != static_cast<int32_t>(to_dest) || to_stub != static_cast<int32_t>(to_stub)) {
        log::warn("Game errors: stub out of jmp range; not hooked");
        return false;
    }
    std::memset(stub, 0xCC, 32);
    stub[0] = 0xE9;
    const int32_t r1 = static_cast<int32_t>(to_dest);
    std::memcpy(stub + 1, &r1, 4);
    auto hooked = safetyhook::MidHook::create(stub, on_error);
    if (!hooked) {
        log::warn("Game errors: could not hook the stub either; not hooked");
        return false;
    }
    g_hook = std::move(*hooked);
    DWORD old = 0;
    if (!VirtualProtect(target + 1, 4, PAGE_EXECUTE_READWRITE, &old)) {
        log::warn("Game errors: cannot write the logger's jmp; not hooked");
        return false;
    }
    const int32_t r2 = static_cast<int32_t>(to_stub);
    std::memcpy(target + 1, &r2, 4);
    VirtualProtect(target + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, 5);
    log::info("Game errors: hook installed through a stub (the game's internal errors go to this log)");
    return true;
}

namespace {
std::atomic<GameErrorSink> g_sink{nullptr};
}  // namespace

void game_errors_set_sink(GameErrorSink sink) { g_sink.store(sink, std::memory_order_release); }

void game_errors_drain() {
    if (!g_hook) return;
    Entry local[32];
    uint32_t n = 0;
    uint64_t lost = 0;
    AcquireSRWLockExclusive(&g_lock);
    n = g_count;
    std::memcpy(local, g_ring, sizeof(Entry) * n);
    g_count = 0;
    lost = g_lost;
    ReleaseSRWLockExclusive(&g_lock);

    static std::map<std::string, int> seen;
    static uint64_t logged = 0, reported_lost = 0;
    const GameErrorSink sink = g_sink.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; ++i) {
        const Entry& e = local[i];
        if (sink) {
            const unsigned long long values[4] = {e.value, e.extra[0], e.extra[1], e.extra[2]};
            sink(e.text, values);
        }
        // "Terminate 시작." = the game is quitting: it then ends its process
        // without DLL_PROCESS_DETACH, so the clean exit was never written and
        // every normal quit read as a crash at the next start (56 of 69 of 12-04).
        // "종료 이벤트 발생" (quit event) is the other way out, e.g. quitting from
        // the title screen: in all 19 logs that have it the game ended within
        // 13 s, and only 2 of them also had "Terminate" (Azero273 12-04).
        // on_error already marked it; this only logs it (if the drain gets to run).
        static bool quit_logged = false;
        if (!quit_logged && is_quit_text(e.text)) {
            quit_logged = true;
            last_exit::mark_clean();
            log::info("Exit: the game is quitting; marked as a clean exit");
        }
        const uintptr_t rva = e.caller >= g_base ? e.caller - g_base : e.caller;
        const std::string id = std::to_string(rva) + "|" + e.text;
        if (logged >= 400 || ++seen[id] > 10) continue;  // each distinct error up to 10 times
        ++logged;
        static bool crash_device_logged = false;
        if (!crash_device_logged && std::strncmp(e.text, "[Crash]", 7) == 0) {
            crash_device_logged = true;
            const long r = render::device_removed_reason();
            log::info("Game error: [Crash] - overlay's GPU device: {}",
                      r == 0 ? std::string("fine (not a GPU removal)")
                      : r == 1 ? std::string("no overlay device")
                      : r == 2 ? std::string("busy (drawing)")
                      : r == 3 ? std::string("could not be asked")
                               : std::format("REMOVED 0x{:08X} (0x887A0005 removed, 6 hung, 7 reset, 20 driver error)",
                                             static_cast<unsigned long>(r)));
        }
        log::info("Game error: \"{}\" (values 0x{:X} 0x{:X} 0x{:X} 0x{:X}, code {}, severity {}, from exe+0x{:X})",
                  e.text, e.value, e.extra[0], e.extra[1], e.extra[2], e.code, e.severity, rva);
    }
    if (lost != reported_lost) {
        log::info("Game errors: {} not copied (busy)", lost);
        reported_lost = lost;
    }
}

}  // namespace cdmp::game
