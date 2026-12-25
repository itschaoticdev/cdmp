#include "mod/net/horse_diag.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstring>

#include <safetyhook.hpp>

#include "common/horse_gate.h"
#include "mod/game/hook_head.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/enemy_relay.h"

namespace cdmp::net {
namespace {
namespace off = game::build_4090;

constexpr uint32_t kCopyHorse = 0xB010F002;
constexpr uint32_t kCopyPlayer = 0xA010F001;  // the other player's copy

struct Site {
    uintptr_t rva;
    uint8_t head[16];
    const char* name;
};
constexpr Site kCcUpdate = {0x9CBF90, {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55,
                                       0x41, 0x56, 0x41, 0x57}, "CC update"};
constexpr Site kCcPost = {0x9CD1C0, {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x57,
                                     0x41, 0x56, 0x48, 0x83}, "CC post-update"};
constexpr Site kRestore = {0x9D0E80, {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x48, 0x89, 0x50, 0x10, 0x55,
                                      0x56, 0x57, 0x41, 0x54}, "restore actions"};
constexpr Site kPending = {0x2691D90, {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89,
                                       0x74, 0x24, 0x20, 0x57}, "pending actions"};

// 0.5.124: inside the layer update 0x9CEC00 (rsi = the CC), the block that plays layer 0: it reads that layer's
// current action at exe+0xBFD965 (0xBFD920, [r8+0x10]+0x115) and its playing one at 0x9CF0B8 ([r14]+0x28), both
// unchecked. A copy loaded with no action crashed there (MoustiKas x4 horse copy, Friend 12-17 16:59:54 enemy
// copy 0xB01F0001: RESTORE with no action, then PENDING -> exe+0xBFD965 reading 0x115). For our copies with an
// empty layer 0 the block is skipped: on to 0x9CF253, the function's own ending (the game ignores its result).
constexpr Site kLayerBlock = {0x9CF08C, {0x4C, 0x8B, 0xAE, 0x88, 0x00, 0x00, 0x00, 0x4D, 0x8D, 0x75, 0x18, 0x4C,
                                         0x89, 0x74, 0x24, 0x20}, "layer 0 block"};
constexpr uintptr_t kLayerBlockEnd = 0x9CF253;
constexpr uint8_t kLayerBlockEndHead[9] = {0x44, 0x0F, 0xB6, 0x45, 0x6F, 0x41, 0x0F, 0xB6, 0xD7};

// 0.5.130: 0x8784F0 (called twice from 0x9CD540, the caller of 0x9CEC00; void, rcx = X, [X] = the CC) reads the
// current action of the CC's selected layer [CC + 0x88 + 8 * [[CC+0x30]+0x1B]] at 0x878820 and its +0x116 with no
// check (its layer loop above checks every pointer). felix 12-17 22:11:46 (report 0082): Fault exe+0x878824 reading
// 0x116 on the thread that had just run PENDING for enemy copy 0xB01F0009 (loaded, both layers empty). For our
// copies with that layer's action null: on to 0x878930, the function's own ending.
constexpr Site kSelLayerRead = {0x87880D, {0x4C, 0x8B, 0x03, 0x49, 0x8B, 0x40, 0x30, 0x0F, 0xB6, 0x48, 0x1B, 0x49,
                                           0x8B, 0x94, 0xC8, 0x88}, "selected layer read"};
constexpr uintptr_t kSelLayerEnd = 0x878930;
constexpr uint8_t kSelLayerEndHead[12] = {0x4C, 0x8D, 0x9C, 0x24, 0xC0, 0x00, 0x00, 0x00, 0x49, 0x8B, 0x5B, 0x30};

// 0.5.143: 0xC1C0B0 (called once, from 0x9CD540, the step after 0x9CEC00) ends its layer loop reading a flag of the
// selected layer's current action: rcx = [layer+0x10], then byte [rcx+0xD] & 1, unchecked. igorg 12-23 23:03:54 and
// 23:12:44 (reports 0118, 0119): Fault exe+0xC1C3D9 reading 0xD, right after PENDING of enemy copies 0xB01F0006 and
// 0xB01F0009, just loaded with both layers empty. A missing action reads as a blank one: flag 0. The function holds a
// lock there, so it is not skipped. Only a null is replaced, which could do nothing but crash.
constexpr Site kSelFlagRead = {0xC1C3D9, {0x44, 0x0F, 0xB6, 0x61, 0x0D, 0x41, 0x80, 0xE4, 0x01, 0x44, 0x88, 0x64,
                                          0x24, 0x20, 0x48, 0x8B}, "selected layer flag read"};
alignas(16) const uint8_t g_blank_action[0x40] = {};

// 0.5.144: the rest of 0x9CD540. grass 12-23 20:44:36 (0.5.143): the flag read guard above worked, then Fault
// exe+0x866462 reading 0xA, the same missing action one step later (0x866310, called at 0x9CE300). Enemy copy
// 0xB01F000D had an action on layer 1 only. 0x9CD540 first calls 0x268F1B0, which applies the pending actions and
// fills its 5th argument with the two new layers {.., .., action} (0x18 each); all after that tells the actor's other
// parts and takes layer 0's action for granted. So for an enemy copy whose new layer 0 has no action it goes from
// there to the function's own ending. The actions are applied by then, and layer 0's first action runs it in full.
// Never skip from the function's start: the copy would get no action at all.
constexpr Site kApplied = {0x9CD5F6, {0x48, 0x8B, 0x8E, 0xC8, 0x00, 0x00, 0x00, 0xE8, 0xEE, 0x1D, 0x04, 0x00,
                                      0x44, 0x0F, 0xB6, 0xE0}, "after applying actions"};
constexpr uintptr_t kAppliedEnd = 0x9CE779;
constexpr uint8_t kAppliedEndHead[16] = {0xC5, 0xF8, 0x28, 0xB4, 0x24, 0xC0, 0x01, 0x00,
                                         0x00, 0x48, 0x81, 0xC4, 0xD8, 0x01, 0x00, 0x00};
// The read itself, for any other actor (the horse and player copies keep the full step): a null action takes the
// branch its flag 0 would take, to 0x866468.
constexpr Site kActionBit = {0x86645B, {0x49, 0x8B, 0x06, 0x48, 0x8B, 0x48, 0x10, 0xF6, 0x41, 0x0A, 0x08, 0x74,
                                        0x18, 0x48, 0x8B, 0xCF}, "new action flag read"};
constexpr uintptr_t kActionBitEnd = 0x866468;
constexpr uint8_t kActionBitEndHead[8] = {0x48, 0x8B, 0xCF, 0x48, 0x8B, 0x5C, 0x24, 0x68};

// 0.5.152: 0xBFCB00 (called twice from 0x9CEC00, ahead of the layer 0 block; its result is ignored) blends one layer:
// rcx = X, [X+0x88] = the CC, dl = the layer. It hands what that layer plays (+0x18) to 0xBFC8E0, which reads its +4
// at 0xBFC914 unchecked. LA Luka 12-09 (3850, exe+0xBDC6F4 reading 0x4) crashed there on an enemy copy with an empty
// layer; until 0.5.151 that was taken for a riding action. For our copies with nothing playing there, it is skipped.
constexpr Site kLayerBlend = {0xBFCB00, {0x48, 0x8B, 0xC4, 0x44, 0x88, 0x48, 0x20, 0x44, 0x88, 0x40, 0x18, 0x55,
                                         0x53, 0x56, 0x57, 0x41}, "layer blend"};
SafetyHookMid g_blend_hook;

// 0.5.152: 0xC1CB10 (void, called once, from 0xC1C0B0) compares the selected layer's action before and after new ones
// are applied: rcx = the old one, [r15+0x10] = the new one, both read at +0x118 unchecked. Isai Gignac 12-24 13:58:53
// (0.5.151, report 0130): Fault exe+0xC1CC0F reading 0x118 on enemy copy 0xB01F001B, which had an action on layer 1
// only (its standing one had been left out as "riding") and then got its first on layer 0. With either missing there
// is nothing to compare: on to 0xC1CF77, the function's own ending, as its other early outs do.
constexpr Site kActionCompare = {0xC1CC0F, {0xF6, 0x81, 0x18, 0x01, 0x00, 0x00, 0x01, 0x75, 0x0E, 0x48, 0x8B, 0x46,
                                            0x10, 0x80, 0x78, 0x09}, "old action compare"};
constexpr uintptr_t kActionCompareEnd = 0xC1CF77;
constexpr uint8_t kActionCompareEndHead[16] = {0x48, 0x8B, 0x9C, 0x24, 0xB0, 0x00, 0x00, 0x00,
                                               0x48, 0x83, 0xC4, 0x70, 0x41, 0x5F, 0x41, 0x5E};
SafetyHookMid g_compare_hook;
uintptr_t g_compare_end = 0;
std::atomic<uint64_t> g_skipped_compare{0};
std::atomic<uint64_t> g_skipped_blend{0};

// 0.5.151: "are you still waiting for your scene?" (component comps+0xB0, vtable 0x5BAA818 slot 17): the game's actor
// pass 0xA2AAC0 asks it on its own thread, with the actor list held, until the answer is no; only then the actor comes
// into the world (+0xCF). For an enemy a scene brought in it is byte +0x3E0, cleared by 0x9729C70 when that scene
// runs, which for a copy is never. So for our enemy copies it is cleared here.
constexpr Site kSceneWait = {0xB943B0, {0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x5B, 0x10, 0x49, 0x89, 0x6B, 0x18, 0x49,
                                        0x89, 0x73, 0x20, 0x57}, "scene wait"};
std::atomic<uint64_t> g_scene_waits_off{0};

SafetyHookMid g_scene_hook;
SafetyHookMid g_cc_hook, g_post_hook, g_restore_hook, g_pending_hook, g_block_hook, g_sel_hook, g_flag_hook, g_applied_hook,
    g_bit_hook;
uintptr_t g_block_end = 0, g_sel_end = 0, g_applied_end = 0, g_bit_end = 0;
std::atomic<uint64_t> g_skipped_block{0}, g_skipped_sel{0}, g_blank_flags{0}, g_skipped_applied{0}, g_skipped_bit{0};
uint8_t* g_ret = nullptr;
bool g_contain = false;
std::atomic<uint32_t> g_watch_real{0};
std::atomic<int> g_lines{0};
constexpr int kMaxLines = 400;
std::atomic<uint64_t> g_skipped{0}, g_skipped_post{0}, g_restores_off{0};
uint64_t g_t0 = 0;

uint64_t now_ms() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

struct Layer {
    uintptr_t a0, a8, a10, a18, chart;
};
struct State {
    uint32_t key = 0;
    Layer layer[2]{};
    uint8_t pending = 0;     // CC+0xA8
    uintptr_t pending_list = 0;  // CC+0x80
    uint8_t restore = 0xFF;  // [[CC+0x40]+0x30]
};

bool read_key(uintptr_t cc, uint32_t& key) {
    __try {
        const auto actor = *reinterpret_cast<const uintptr_t*>(cc + 0x08);
        if (!actor) return false;
        key = *reinterpret_cast<const uint32_t*>(actor + off::kActor_Key);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_state(uintptr_t cc, State& s) {
    __try {
        for (int i = 0; i < 2; ++i) {
            const auto l = *reinterpret_cast<const uintptr_t*>(cc + 0x88 + 8 * i);
            if (!l) continue;
            s.layer[i] = {*reinterpret_cast<const uintptr_t*>(l + 0x00), *reinterpret_cast<const uintptr_t*>(l + 0x08),
                          *reinterpret_cast<const uintptr_t*>(l + 0x10), *reinterpret_cast<const uintptr_t*>(l + 0x18),
                          *reinterpret_cast<const uintptr_t*>(l + 0x110)};
        }
        s.pending = *reinterpret_cast<const uint8_t*>(cc + 0xA8);
        s.pending_list = *reinterpret_cast<const uintptr_t*>(cc + 0x80);
        const auto st = *reinterpret_cast<const uintptr_t*>(cc + 0x40);
        s.restore = st ? *reinterpret_cast<const uint8_t*>(st + 0x30) : 0xFE;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void read_restore_data(uintptr_t cc, uint8_t (&raw)[0x10], uint64_t& f8) {
    __try {
        const auto st = *reinterpret_cast<const uintptr_t*>(cc + 0x40);
        if (st) {
            std::memcpy(raw, reinterpret_cast<const void*>(st + 0x30), sizeof raw);
            f8 = *reinterpret_cast<const uint64_t*>(st + 0xF8);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool is_copy(uint32_t key) { return key == kCopyHorse || is_enemy_copy_key(key); }

bool watched(uint32_t key) {
    return is_copy(key) || (key && key == g_watch_real.load(std::memory_order_relaxed));
}

const char* who(uint32_t key) {
    return key == kCopyHorse ? "COPY" : is_enemy_copy_key(key) ? "ENEMY COPY" : "real";
}

// Same "shape" = same nullness of every field (pointers themselves change).
uint32_t shape(const State& s) {
    uint32_t v = 0;
    for (int i = 0; i < 2; ++i) {
        const Layer& l = s.layer[i];
        v = v << 5 | (l.a0 != 0) | (l.a8 != 0) << 1 | (l.a10 != 0) << 2 | (l.a18 != 0) << 3 | (l.chart != 0) << 4;
    }
    return v << 10 | (s.pending != 0) << 9 | (s.pending_list != 0) << 8 | s.restore;
}

bool take_line() { return g_lines.fetch_add(1, std::memory_order_relaxed) < kMaxLines; }

void log_state(const char* where, const State& s) {
    if (!take_line()) return;
    log::info("HorseDiag +{} ms {} {} 0x{:08X}: L0 a0={} a8={} cur(+10)={} play(+18)={} chart={} | "
              "L1 cur={} play={} chart={} | pending(+A8)={} list(+80)={} restoreByte={}",
              now_ms() - g_t0, where, who(s.key), s.key, s.layer[0].a0 != 0, s.layer[0].a8 != 0,
              s.layer[0].a10 != 0, s.layer[0].a18 != 0, s.layer[0].chart != 0, s.layer[1].a10 != 0,
              s.layer[1].a18 != 0, s.layer[1].chart != 0, s.pending, s.pending_list != 0, s.restore);
}

// A layer with its own chart but nothing playing: the update crashes on it.
// Both layers: an enemy copy ("Wolf Tracker") got its layer-0 action and
// crashed on layer 1 (live test 2026-10-04).
bool layer_without_action(const State& s) {
    for (const Layer& l : s.layer) {
        if (l.chart && (!l.a10 || !l.a18)) return true;
    }
    return false;
}

// 0.5.157: a mount with no lower actions at all is not waiting for one (horse_gate::upper_only).
bool upper_only_mount(uintptr_t cc, uint32_t key) {
    if (key != kCopyHorse) return false;
    __try {
        return horse_gate::upper_only(cc);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Last shape seen per watched actor (2 slots: copy, real).
std::atomic<uint32_t> g_last_shape[3] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};

thread_local uint32_t t_last_copy = 0;
thread_local uint64_t t_last_copy_at = 0;

// Each enemy copy's action state as its CC update last saw it, for the
// network thread (horse_diag_copy_state). Slot = net id % kSlots; the key
// tells a slot's owner (at most 64 copies at once, net ids handed out in turn).
constexpr size_t kSlots = 256;
struct CopySlot {
    std::atomic<uint32_t> key{0};
    std::atomic<uint8_t> flags{0};  // bit 0 no action, bit 1 pending
    std::atomic<uint64_t> at{0};
};
CopySlot g_copy_slots[kSlots];
// The horse copy apart: its net id would share a slot with an enemy copy.
std::atomic<uint8_t> g_horse_lower_ok{0};  // 1 = playing (or no chart), 0 = chart but nothing
std::atomic<uint8_t> g_horse_upper_ok{0};  // the same for layer 0
std::atomic<uint64_t> g_horse_lower_at{0};
std::atomic<uint64_t> g_copy_queued{0};   // actions the game queued for the horse copy

void note_copy_state(uint32_t key, const State& s) {
    CopySlot& slot = g_copy_slots[(key & 0xFFFFu) % kSlots];
    const uint8_t flags = static_cast<uint8_t>((layer_without_action(s) ? 1 : 0) | (s.pending ? 2 : 0));
    slot.flags.store(flags, std::memory_order_relaxed);
    slot.at.store(GetTickCount64(), std::memory_order_relaxed);
    slot.key.store(key, std::memory_order_release);
}

void on_cc_update(safetyhook::Context& ctx) {
    uint32_t key = 0;
    if (!read_key(ctx.rcx, key) || !watched(key)) return;
    if (is_copy(key)) {
        t_last_copy = key;
        t_last_copy_at = GetTickCount64();
    }
    State s;
    s.key = key;
    if (!read_state(ctx.rcx, s)) return;
    if (is_enemy_copy_key(key)) note_copy_state(key, s);
    const bool upper_only = upper_only_mount(ctx.rcx, key);
    if (upper_only) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true, std::memory_order_relaxed)) {
            log::info("HorseDiag: their mount has no lower-layer actions; the copy moves with its upper layer alone");
        }
    }
    if (key == kCopyHorse) {
        const Layer& lower = s.layer[1];
        const Layer& upper = s.layer[0];
        g_horse_lower_ok.store(upper_only || !lower.chart || (lower.a10 && lower.a18) ? 1 : 0, std::memory_order_relaxed);
        g_horse_upper_ok.store(!upper.chart || (upper.a10 && upper.a18) ? 1 : 0, std::memory_order_relaxed);
        g_horse_lower_at.store(GetTickCount64(), std::memory_order_release);
    }
    const uint32_t sh = shape(s);
    auto& last = g_last_shape[key == kCopyHorse ? 0 : is_enemy_copy_key(key) ? 2 : 1];
    if (last.exchange(sh, std::memory_order_relaxed) != sh) log_state("update", s);
    // Containment: a copy whose main layer has a chart but no current action
    // crashed three different functions of this update (INFORME §5).
    if (g_contain && is_copy(key) && layer_without_action(s) && !upper_only) {
        g_skipped.fetch_add(1, std::memory_order_relaxed);
        ctx.rip = reinterpret_cast<uintptr_t>(g_ret);
    }
}

void on_cc_post(safetyhook::Context& ctx) {
    if (!g_contain) return;
    uint32_t key = 0;
    if (!read_key(ctx.rcx, key) || !is_copy(key)) return;
    State s;
    if (!read_state(ctx.rcx, s)) return;
    if (layer_without_action(s) && !upper_only_mount(ctx.rcx, key)) {
        g_skipped_post.fetch_add(1, std::memory_order_relaxed);
        ctx.rip = reinterpret_cast<uintptr_t>(g_ret);
    }
}

// 0.5.148: an enemy whose load says "restart my saved action" (flag [[CC+0x40]+0x30] = 1: every Ludvig and Myurdin,
// most black bears, some guards) never appeared as a copy. With the flag set, 0x9D0E80 restarts the action
// (0x9D0170), which fails for a copy with error 0x349EFD61; the caller (0x6297C0, loginCharacter) then drops the
// actor. In 1100 sessions: 219 of 219 copies with the flag never came, nearly all of the 619 without it did, and
// one enemy sent several times always gave the same result. With 0 the function returns "no error" at once
// (0x9D0EF3), as for every copy that works; its actions follow the load as StartActionAcks anyway.
// Enemy copies only: the horse copy never had it, and the game's own actors need theirs.
bool clear_restore_flag(uintptr_t cc) {
    __try {
        const auto st = *reinterpret_cast<const uintptr_t*>(cc + 0x40);
        if (!st || *reinterpret_cast<const uint8_t*>(st + 0x30) != 1) return false;
        *reinterpret_cast<uint8_t*>(st + 0x30) = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool clear_scene_wait(uintptr_t component) {
    __try {
        auto* wait = reinterpret_cast<uint8_t*>(component + 0x3E0);
        if (!*wait) return false;
        *wait = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void on_scene_wait(safetyhook::Context& ctx) {
    uint32_t key = 0;
    if (!read_key(ctx.rcx, key) || !is_enemy_copy_key(key) || !clear_scene_wait(ctx.rcx)) return;
    const uint64_t n = g_scene_waits_off.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 20) log::info("HorseDiag: enemy copy 0x{:08X} was waiting for its scene: it comes in now (#{})", key, n);
}

void on_restore(safetyhook::Context& ctx) {
    uint32_t key = 0;
    if (!read_key(ctx.rcx, key) || !watched(key)) return;
    State s;
    s.key = key;
    if (!read_state(ctx.rcx, s)) return;
    log_state("RESTORE(0x9D0E80)", s);
    // The restore data: bytes +0x30..+0x40 and the u64 at +0xF8 of [CC+0x40].
    uint8_t raw[0x10] = {};
    uint64_t f8 = 0;
    read_restore_data(ctx.rcx, raw, f8);
    if (take_line()) {
        log::info("HorseDiag   restore data [CC+0x40]+0x30: {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} "
                  "{:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} | +0xF8 0x{:X}",
                  raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6], raw[7], raw[8], raw[9], raw[10],
                  raw[11], raw[12], raw[13], raw[14], raw[15], f8);
    }
    if (g_contain && is_enemy_copy_key(key) && s.restore == 1 && clear_restore_flag(ctx.rcx)) {
        const uint64_t n = g_restores_off.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 20) {
            log::info("HorseDiag: enemy copy 0x{:08X} does not restart its saved action, which would fail and drop "
                      "it (#{})", key, n);
        }
    }
}

void on_pending(safetyhook::Context& ctx) {
    uint32_t key = 0;
    if (!read_key(ctx.rcx, key) || !watched(key)) return;
    State s;
    s.key = key;
    if (!read_state(ctx.rcx, s)) return;
    if (s.pending && key == kCopyHorse) g_copy_queued.fetch_add(1, std::memory_order_relaxed);
    if (s.pending) log_state("PENDING(0x2691D90)", s);
}

// 0.5.132 (diagnostic only, nothing skipped): where the game's StartActionAck handler (TrocTrStartActionAck vf2,
// exe+0xD12B00) leaves an action for the horse copy. Tenshi 12-18 (0.5.130 + 0.5.131): 70 actions delivered to
// the copy, whole or their own one-layer ones, and the game queued none (no PENDING), while the same actions
// took on other PCs. The handler: deserialises (key at [rbp+0x378]), then for keys of this kind asks 0xA28E20
// "is it still loading" (an entry of 0xA27140 with state +0x5E != 0x10, or +0xCF == 0: refused), then finds
// the actor (0xA1A110) and hands the records to its action component by actor type [[actor+0x88]+1].
constexpr Site kAckKey = {0xD12CAB, {0x8B, 0x95, 0x78, 0x03, 0x00, 0x00, 0x85, 0xD2, 0x74, 0x2F, 0x8B, 0xC2, 0x25,
                                     0x00, 0x00, 0x00}, "StartActionAck key"};
constexpr Site kLoadCheck = {0xA28E20, {0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x44, 0x8B, 0xC2, 0x48, 0x8D, 0x54, 0x24,
                                        0x20, 0xE8, 0x0D}, "loading check"};
constexpr Site kLoadVerdict = {0xA28E5A, {0x48, 0x8D, 0x05, 0x27, 0x9E, 0x13, 0x05, 0x48, 0x89, 0x44, 0x24, 0x20,
                                          0x48, 0x8D, 0x05, 0x33}, "loading check result"};
constexpr Site kAckActor = {0xD12DE6, {0x48, 0x8B, 0x16, 0x48, 0x85, 0xD2, 0x74, 0x65, 0x48, 0x8B, 0x82, 0x88, 0x00,
                                       0x00, 0x00, 0x44}, "StartActionAck actor"};
SafetyHookMid g_ack_key_hook, g_load_check_hook, g_load_verdict_hook, g_ack_actor_hook;
// 0.5.154: where the action is taken or dropped (common/horse_gate.h).
constexpr Site kStart = {0x9CFE20, {0x48, 0x89, 0x5C, 0x24, 0x10, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x4C, 0x24, 0x08, 0x55}, "start action"};
constexpr Site kStartDone = {0x9D014B, {0x49, 0x8B, 0xC7, 0x48, 0x8B, 0x9C, 0x24, 0xB8, 0x00, 0x00, 0x00, 0x48, 0x83, 0xC4, 0x70, 0x41}, "start action result"};
// The game's "no" of this function, set when it starts: the action is not in the lists / its cost is too high.
constexpr uintptr_t kErrNotInList = 0x703391C, kErrCost = 0x7034A58;
SafetyHookMid g_start_hook, g_start_done_hook;
std::atomic<uint64_t> g_start_taken{0}, g_start_refused{0}, g_net_opened{0};
std::atomic<uint64_t> g_ack_seen{0}, g_ack_load_refused{0}, g_ack_load_passed{0}, g_ack_actor{0}, g_ack_no_actor{0};
thread_local uint32_t t_load_key = 0;

uint32_t ack_key(const safetyhook::Context& ctx) {
    uint32_t key = 0;
    __try {
        key = *reinterpret_cast<const uint32_t*>(ctx.rbp + 0x378);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        key = 0;
    }
    return key;
}

void on_ack_key(safetyhook::Context& ctx) {
    if (ack_key(ctx) != kCopyHorse) return;
    const uint64_t n = g_ack_seen.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 3) log::info("HorseDiag: an action for the copy reached the game's StartActionAck handler (#{})", n);
}

void on_load_check(safetyhook::Context& ctx) { t_load_key = static_cast<uint32_t>(ctx.rdx); }

void on_load_verdict(safetyhook::Context& ctx) {
    if (t_load_key != kCopyHorse) return;
    t_load_key = 0;
    const bool refused = (ctx.rbx & 0xFF) != 0;
    uint8_t found = 0, flag = 0;
    uint16_t state = 0;
    __try {
        found = *reinterpret_cast<const uint8_t*>(ctx.rsp + 0x30);
        if (found) {
            const uintptr_t entry = *reinterpret_cast<const uintptr_t*>(ctx.rsp + 0x28);
            state = *reinterpret_cast<const uint16_t*>(entry + 0x5E);
            flag = *reinterpret_cast<const uint8_t*>(entry + 0xCF);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    const uint64_t n = (refused ? g_ack_load_refused : g_ack_load_passed).fetch_add(1, std::memory_order_relaxed) + 1;
    // 0.5.137: also each change of the answer (loading -> loaded -> gone), so a log shows how long a load took.
    static std::atomic<int> last_answer{-1}, changes{0};
    const int answer = refused ? 0 : found ? 1 : 2;
    const bool changed = last_answer.exchange(answer, std::memory_order_relaxed) != answer &&
                         changes.fetch_add(1, std::memory_order_relaxed) < 40;
    if (n <= 3 || changed) {
        log::info("HorseDiag: the game's loading check for the copy: {} (entry {}, state 0x{:X}, +0xCF {}; #{})",
                  refused ? "STILL LOADING, its action is refused" : "loaded", found ? "found" : "none", state,
                  flag, n);
    }
}

bool open_copy_network(uintptr_t actor) {
    __try {
        return horse_gate::open_network(*reinterpret_cast<const uintptr_t*>(*reinterpret_cast<const uintptr_t*>(actor + 0x68) + 0x40));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void on_ack_actor(safetyhook::Context& ctx) {
    if (ack_key(ctx) != kCopyHorse) return;
    uintptr_t actor = 0;
    int type = -1;
    __try {
        actor = *reinterpret_cast<const uintptr_t*>(ctx.rsi);
        if (actor) type = *reinterpret_cast<const uint8_t*>(*reinterpret_cast<const uintptr_t*>(actor + 0x88) + 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    const uint64_t n = (actor ? g_ack_actor : g_ack_no_actor).fetch_add(1, std::memory_order_relaxed) + 1;
    if (g_contain && actor && open_copy_network(actor)) {
        const uint64_t m = g_net_opened.fetch_add(1, std::memory_order_relaxed) + 1;
        if (m <= 5 || m % 200 == 0) log::info("HorseDiag: the copy was not driven by the network; it is now (#{})", m);
    }
    if (n <= 3) {
        log::info("HorseDiag: StartActionAck for the copy: actor {} (type {}; #{}){}", actor ? "found" : "NOT found",
                  type, n, actor && (type == 1 || (type >= 3 && type <= 9)) ? "" : ": the action is not applied");
    }
}

bool open_gate(uintptr_t cc, uintptr_t records, uint64_t& stamp, horse_gate::Result& out) {
    __try {
        out = horse_gate::open(cc, records, stamp);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// rcx = the CC, r8 = the two layer records, r9 = the stamp.
void on_start(safetyhook::Context& ctx) {
    uint32_t key = 0;
    if (!read_key(ctx.rcx, key) || key != kCopyHorse) return;
    horse_gate::Result r;
    uint64_t stamp = ctx.r9;
    if (!open_gate(ctx.rcx, ctx.r8, stamp, r)) return;
    ctx.r9 = stamp;
    static std::atomic<int> lines{0};
    static std::atomic<bool> was_changed{false};
    const bool turn = was_changed.exchange(r.changed(), std::memory_order_relaxed) != r.changed();
    if (const int n = lines.load(std::memory_order_relaxed); n < 5 || (turn && n < 40)) {
        ++lines;
        log::info("HorseDiag: action for the copy: upper 0x{:08X} lower 0x{:08X}{} | stamp {} (last taken {}){} | actions its "
                  "horse has: upper {} + {}, lower {} + {}",
                  r.asked[0], r.asked[1],
                  r.asked[0] != r.given[0] || r.asked[1] != r.given[1]
                      ? std::format(" - not all its horse has: 0x{:08X} / 0x{:08X} instead", r.given[0], r.given[1])
                      : std::string(),
                  r.stamp, r.last, r.old_stamp ? " - too old for the game, raised" : "", r.lists[0][0], r.lists[0][1],
                  r.lists[1][0], r.lists[1][1]);
    }
}

// [rbp+0x40] = the CC (the function's own home for rcx), r15 = where its answer went.
void on_start_done(safetyhook::Context& ctx) {
    uint32_t key = 0, answer = 0;
    __try {
        if (!read_key(*reinterpret_cast<const uintptr_t*>(ctx.rbp + 0x40), key) || key != kCopyHorse) return;
        answer = *reinterpret_cast<const uint32_t*>(ctx.r15);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    const uint64_t n = (answer ? g_start_refused : g_start_taken).fetch_add(1, std::memory_order_relaxed) + 1;
    static std::atomic<uint32_t> last{1};
    static std::atomic<int> lines{0};
    if (last.exchange(answer, std::memory_order_relaxed) == answer || lines.fetch_add(1, std::memory_order_relaxed) >= 40) return;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uint32_t missing = 0, cost = 0;
    game::safe_read(base + kErrNotInList, &missing, sizeof missing);
    game::safe_read(base + kErrCost, &cost, sizeof cost);
    log::info("HorseDiag: the game's answer to the copy's action: {} (0x{:08X}; #{})",
              !answer            ? "taken"
              : answer == missing ? "REFUSED, not one of its horse's actions"
              : answer == cost    ? "REFUSED, it costs more than the copy has"
                                  : "REFUSED",
              answer, n);
}

// At kLayerBlock: rsi = the CC. Our copy whose layer 0 has no current or no playing action skips the block.
void on_layer_block(safetyhook::Context& ctx) {
    uint32_t key = 0;
    if (!read_key(ctx.rsi, key) || !is_copy(key)) return;
    bool empty = false;
    __try {
        const auto l0 = *reinterpret_cast<const uintptr_t*>(ctx.rsi + 0x88);
        empty = !l0 || !*reinterpret_cast<const uintptr_t*>(l0 + 0x10) || !*reinterpret_cast<const uintptr_t*>(l0 + 0x18);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!empty) return;
    g_skipped_block.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = g_block_end;
}

void on_layer_blend(safetyhook::Context& ctx) {
    bool empty = false;
    uint32_t key = 0;
    const uint8_t index = static_cast<uint8_t>(ctx.rdx);
    __try {
        const auto cc = *reinterpret_cast<const uintptr_t*>(ctx.rcx + 0x88);
        if (!cc || index > 1 || !read_key(cc, key) || !is_copy(key)) return;
        const auto layer = *reinterpret_cast<const uintptr_t*>(cc + 0x88 + 8 * index);
        empty = !layer || !*reinterpret_cast<const uintptr_t*>(layer + 0x18);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!empty) return;
    const uint64_t n = g_skipped_blend.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 5) log::info("HorseDiag: copy 0x{:08X} plays nothing on layer {}: its blend is skipped (#{})", key, index, n);
    ctx.rip = reinterpret_cast<uintptr_t>(g_ret);
}

// At kActionCompare. Only a missing action is caught, which could do nothing but crash.
void on_action_compare(safetyhook::Context& ctx) {
    bool missing = !ctx.rcx;
    __try {
        missing = missing || !*reinterpret_cast<const uintptr_t*>(ctx.r15 + 0x10);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!missing) return;
    const uint64_t n = g_skipped_compare.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 5) log::info("HorseDiag: an action changes from or to none: the compare is skipped (#{})", n);
    ctx.rip = g_compare_end;
}

// At kSelLayerRead: rbx = X, [X] = the CC. Our copy whose selected layer has no current action skips the rest.
void on_sel_layer_read(safetyhook::Context& ctx) {
    bool empty = false;
    __try {
        const auto cc = *reinterpret_cast<const uintptr_t*>(ctx.rbx);
        uint32_t key = 0;
        if (!cc || !read_key(cc, key) || !(is_copy(key) || key == kCopyPlayer)) return;
        const auto st = *reinterpret_cast<const uintptr_t*>(cc + 0x30);
        if (!st) return;  // the game would fault one read earlier: not this guard's case
        const uint8_t sel = *reinterpret_cast<const uint8_t*>(st + 0x1B);
        if (sel > 1) return;
        const auto layer = *reinterpret_cast<const uintptr_t*>(cc + 0x88 + 8 * sel);
        empty = !layer || !*reinterpret_cast<const uintptr_t*>(layer + 0x10);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!empty) return;
    g_skipped_sel.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = g_sel_end;
}

// At kSelFlagRead: rcx = the selected layer's current action.
void on_sel_flag_read(safetyhook::Context& ctx) {
    if (ctx.rcx) return;
    ctx.rcx = reinterpret_cast<uintptr_t>(g_blank_action);
    g_blank_flags.fetch_add(1, std::memory_order_relaxed);
}

// layers = {array, count}: does the new layer 0 have no action?
bool new_layer0_empty(uintptr_t layers) {
    const auto array = *reinterpret_cast<const uintptr_t*>(layers);
    return array && !*reinterpret_cast<const uintptr_t*>(array + 0x10);
}

// At kApplied: rsi = the CC, [rbp+0x140] = the new layers.
void on_applied(safetyhook::Context& ctx) {
    bool empty = false;
    __try {
        uint32_t key = 0;
        if (!read_key(ctx.rsi, key) || !is_copy(key) || key == kCopyHorse) return;
        const auto layers = *reinterpret_cast<const uintptr_t*>(ctx.rbp + 0x140);
        empty = layers && new_layer0_empty(layers);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!empty) return;
    g_skipped_applied.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = g_applied_end;
}

// At kActionBit: r14 = the new layers.
void on_action_bit(safetyhook::Context& ctx) {
    bool empty = false;
    __try {
        empty = new_layer0_empty(ctx.r14);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!empty) return;
    g_skipped_bit.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = g_bit_end;
}

// Installs a mid hook at site whose skip target end must start with end_head.
bool hook_with_end(const Site& site, uintptr_t end_rva, const uint8_t* end_head, size_t end_len, uintptr_t& end_out,
                   SafetyHookMid& out, safetyhook::MidHookFn fn);

bool hook(const Site& site, SafetyHookMid& out, safetyhook::MidHookFn fn) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    // 0.5.66: another mod's jump at the head no longer turns horse and enemy copies off (Alice 12-09, ASCC
    // .asi on 3850: "CC update (exe+0x9B0460) not recognised" -> "Horse and enemy copies disabled"). As in
    // the sniffer (0.5.43), our mid hook goes on top of theirs when the rest of the head is the game's.
    bool other_mod = false;
    const std::string why = game::head_usable(base + site.rva, site.head, sizeof site.head, &other_mod);
    if (!why.empty()) {
        log::warn("HorseDiag: {} (exe+0x{:X}) not recognised: {}", site.name, site.rva, why);
        return false;
    }
    if (other_mod) {
        log::info("HorseDiag: {} (exe+0x{:X}) is already hooked by another mod (a jump at its start, the rest is "
                  "the game's): our hook goes on top of theirs", site.name, site.rva);
    }
    auto h = safetyhook::MidHook::create(reinterpret_cast<void*>(base + site.rva), fn);
    if (!h) {
        log::warn("HorseDiag: {} hook failed", site.name);
        return false;
    }
    out = std::move(*h);
    return true;
}

bool hook_with_end(const Site& site, uintptr_t end_rva, const uint8_t* end_head, size_t end_len, uintptr_t& end_out,
                   SafetyHookMid& out, safetyhook::MidHookFn fn) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uint8_t end[16] = {};
    if (end_len > sizeof end || !game::safe_read(base + end_rva, end, end_len) ||
        std::memcmp(end, end_head, end_len) != 0) {
        log::warn("HorseDiag: {} end (exe+0x{:X}) not recognised", site.name, end_rva);
        return false;
    }
    end_out = base + end_rva;
    return hook(site, out, fn);
}

}  // namespace

bool horse_diag_install(bool contain) {
    if (g_cc_hook) return true;
    g_t0 = now_ms();
    g_ret = static_cast<uint8_t*>(VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_ret) return false;
    g_ret[0] = 0xC3;
    DWORD old = 0;
    VirtualProtect(g_ret, 16, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), g_ret, 16);
    const bool ok = hook(kCcUpdate, g_cc_hook, on_cc_update) && hook(kRestore, g_restore_hook, on_restore) &&
                    hook(kPending, g_pending_hook, on_pending);
    if (!ok) {
        g_cc_hook = {};
        g_restore_hook = {};
        g_pending_hook = {};
        return false;
    }
    g_contain = contain && hook(kCcPost, g_post_hook, on_cc_post);
    bool block = false;
    if (g_contain) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        uint8_t end[sizeof kLayerBlockEndHead] = {};
        if (game::safe_read(base + kLayerBlockEnd, end, sizeof end) &&
            std::memcmp(end, kLayerBlockEndHead, sizeof end) == 0) {
            g_block_end = base + kLayerBlockEnd;
            block = hook(kLayerBlock, g_block_hook, on_layer_block);
        } else {
            log::warn("HorseDiag: layer 0 block end (exe+0x{:X}) not recognised", kLayerBlockEnd);
        }
    }
    const bool sel = g_contain && hook_with_end(kSelLayerRead, kSelLayerEnd, kSelLayerEndHead, sizeof kSelLayerEndHead,
                                                g_sel_end, g_sel_hook, on_sel_layer_read);
    const bool flag = g_contain && hook(kSelFlagRead, g_flag_hook, on_sel_flag_read);
    const bool applied = g_contain && hook_with_end(kApplied, kAppliedEnd, kAppliedEndHead, sizeof kAppliedEndHead,
                                                    g_applied_end, g_applied_hook, on_applied);
    const bool bit = g_contain && hook_with_end(kActionBit, kActionBitEnd, kActionBitEndHead, sizeof kActionBitEndHead,
                                                g_bit_end, g_bit_hook, on_action_bit);
    const bool blend = g_contain && hook(kLayerBlend, g_blend_hook, on_layer_blend);
    const bool compare = g_contain && hook_with_end(kActionCompare, kActionCompareEnd, kActionCompareEndHead,
                                                    sizeof kActionCompareEndHead, g_compare_end, g_compare_hook,
                                                    on_action_compare);
    const bool scene = g_contain && hook(kSceneWait, g_scene_hook, on_scene_wait);
    // Diagnostic only (0.5.132): each one alone may fail without effect on the rest.
    const bool ack_diag = hook(kAckKey, g_ack_key_hook, on_ack_key) && hook(kAckActor, g_ack_actor_hook, on_ack_actor) &&
                          hook(kLoadVerdict, g_load_verdict_hook, on_load_verdict) &&
                          hook(kLoadCheck, g_load_check_hook, on_load_check);
    // 0.5.154. The answer first: without it a changed action would leave no trace.
    const bool gate = g_contain && hook(kStartDone, g_start_done_hook, on_start_done) && hook(kStart, g_start_hook, on_start);
    log::info("HorseDiag: installed (containment {}, layer 0 block guard {}, selected layer guard {}, flag read guard {}, "
              "after-apply guard {}, new action guard {}, layer blend guard {}, action compare guard {}, scene wait {}, action diag {}, horse action gate {})",
              g_contain ? "on" : "off", block ? "on" : "off", sel ? "on" : "off", flag ? "on" : "off",
              applied ? "on" : "off", bit ? "on" : "off", blend ? "on" : "off", compare ? "on" : "off", scene ? "on" : "off", ack_diag ? "on" : "off", gate ? "on" : "off");
    return true;
}

bool horse_diag_copy_state(uint32_t key, CopyActionState& out) {
    const CopySlot& slot = g_copy_slots[(key & 0xFFFFu) % kSlots];
    if (slot.key.load(std::memory_order_acquire) != key) return false;
    const uint8_t flags = slot.flags.load(std::memory_order_relaxed);
    out.no_action = (flags & 1) != 0;
    out.pending = (flags & 2) != 0;
    out.seen_at_ms = slot.at.load(std::memory_order_relaxed);
    return slot.key.load(std::memory_order_relaxed) == key;
}

bool horse_diag_horse_lower_playing(uint64_t max_age_ms) {
    const uint64_t at = g_horse_lower_at.load(std::memory_order_acquire);
    if (!at || GetTickCount64() - at > max_age_ms) return false;
    return g_horse_lower_ok.load(std::memory_order_relaxed) != 0;
}

uint64_t horse_diag_copy_queued() { return g_copy_queued.load(std::memory_order_relaxed); }
uint64_t horse_diag_copy_load_refused() { return g_ack_load_refused.load(std::memory_order_relaxed); }

bool horse_diag_horse_upper_playing(uint64_t max_age_ms) {
    const uint64_t at = g_horse_lower_at.load(std::memory_order_acquire);
    if (!at || GetTickCount64() - at > max_age_ms) return false;
    return g_horse_upper_ok.load(std::memory_order_relaxed) != 0;
}

void horse_diag_forget_copy(uint32_t key) {
    CopySlot& slot = g_copy_slots[(key & 0xFFFFu) % kSlots];
    uint32_t k = key;
    slot.key.compare_exchange_strong(k, 0, std::memory_order_acq_rel);
}

uint32_t horse_diag_last_copy_here(uint64_t& at_ms) {
    at_ms = t_last_copy_at;
    return t_last_copy;
}

void horse_diag_watch(uint32_t key) {
    g_watch_real = key;
    // A new horse copy: what the last one's layers did says nothing about it.
    g_horse_lower_at.store(0, std::memory_order_release);
    log::info("HorseDiag: watching the copy 0x{:08X} and the real horse 0x{:08X}", kCopyHorse, key);
}

void horse_diag_tick() {
    static uint64_t logged = 0, logged_post = 0, logged_block = 0, logged_sel = 0, logged_flag = 0, logged_applied = 0,
                    logged_bit = 0, last = 0;
    const uint64_t a = g_skipped.load(std::memory_order_relaxed), b = g_skipped_post.load(std::memory_order_relaxed);
    const uint64_t c = g_skipped_block.load(std::memory_order_relaxed);
    const uint64_t d = g_skipped_sel.load(std::memory_order_relaxed);
    const uint64_t e = g_blank_flags.load(std::memory_order_relaxed);
    const uint64_t f = g_skipped_applied.load(std::memory_order_relaxed);
    const uint64_t g = g_skipped_bit.load(std::memory_order_relaxed);
    const uint64_t t = now_ms();
    if ((f != logged_applied || g != logged_bit || e != logged_flag || a != logged || b != logged_post || c != logged_block || d != logged_sel) && t - last >= 2000) {
        log::info("HorseDiag: copy's update skipped {} times (post-update {}, layer 0 block {}, selected layer {}, flag read {}, "
                  "after apply {}, new action flag {}) "
                  "while it has no action | its actions: {} reached the handler, loading check {} passed / {} refused, "
                  "actor {} found / {} not, {} queued, {} taken / {} refused",
                  a, b, c, d, e, f, g, g_ack_seen.load(std::memory_order_relaxed), g_ack_load_passed.load(std::memory_order_relaxed),
                  g_ack_load_refused.load(std::memory_order_relaxed), g_ack_actor.load(std::memory_order_relaxed),
                  g_ack_no_actor.load(std::memory_order_relaxed), g_copy_queued.load(std::memory_order_relaxed),
                  g_start_taken.load(std::memory_order_relaxed), g_start_refused.load(std::memory_order_relaxed));
        logged = a;
        logged_post = b;
        logged_block = c;
        logged_sel = d;
        logged_flag = e;
        logged_applied = f;
        logged_bit = g;
        last = t;
    }
}

}  // namespace cdmp::net
