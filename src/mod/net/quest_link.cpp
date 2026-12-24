#include "mod/net/quest_link.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>

#include <safetyhook.hpp>

#include "mod/game/hook_head.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::net {
namespace {
namespace off = game::build_4090;
using quest_share::Outcome;

constexpr uint64_t kAskTimeoutMs = 5000;

uintptr_t g_base = 0;
std::atomic<QuestMode> g_mode{QuestMode::Off};
SafetyHookMid g_advance_hook, g_trigger_hook;
thread_local bool t_ours = false;  // the quest server is running a step we asked for

std::mutex g_m;
std::vector<uint32_t> g_finished;
uint32_t g_ask = 0;       // under g_m; 0 = nothing asked
uint64_t g_ask_at = 0;
bool g_ask_running = false;
bool g_have_answer = false;
QuestAnswer g_answer;

// The key of the mission with this index, by the game's own lookup (the advance routine makes the same call
// right after its entry, so it is safe on that thread); 0 = none.
uint32_t key_of_index(uint16_t index) {
    using InfoFn = const uint32_t*(__fastcall*)(uintptr_t table, uint32_t index);
    __try {
        const uintptr_t table = *reinterpret_cast<const uintptr_t*>(g_base + off::kMissionTable);
        if (!table || index == 0xFFFF) return 0;
        const uint32_t* info = reinterpret_cast<InfoFn>(g_base + off::kMissionInfoOf)(table, index);
        // A whole quest ends by itself in each game when all its steps are done: only steps are shared.
        if (!info || info[off::kMissionInfo_Children / 4] != 0) return 0;
        return *info;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Quest server thread, entry of the routine that finishes a step and starts the next one:
// (manager, u32* result, world, user, u16* index, u64* time, unused, bool). Read only.
void on_advance(safetyhook::Context& ctx) {
    if (t_ours) return;
    uintptr_t p = 0;
    uint16_t index = 0xFFFF;
    if (!game::safe_read(ctx.rsp + 0x28, &p, 8) || !game::safe_read(p, &index, 2)) return;
    const uint32_t key = key_of_index(index);
    if (!key) return;
    std::lock_guard lock(g_m);
    if (g_finished.size() < 256) g_finished.push_back(key);
}

template <class T>
T at(uintptr_t p) {
    return *reinterpret_cast<const T*>(p);
}

// The game's hash maps by u32 key: u32 buckets, u32 count, +0x10 buckets of 0x100 bytes (u32 n, then {key, slot}
// from +8), +0x18 nodes by slot (+4 key, +8 value). Returns the value's address or 0. Call under __try.
uintptr_t find_in_map(uintptr_t map, uint32_t key) {
    const uint32_t buckets = at<uint32_t>(map);
    if (!buckets || !at<uint32_t>(map + 4)) return 0;
    const uintptr_t bucket = at<uintptr_t>(map + 0x10) + (uintptr_t{key % buckets} << 8);
    const uint32_t n = at<uint32_t>(bucket);
    for (uint32_t i = 0; i < n && i < 31; ++i) {
        if (at<uint32_t>(bucket + 8 + i * 8) != key) continue;
        const uintptr_t node = at<uintptr_t>(at<uintptr_t>(map + 0x18) + uintptr_t{at<uint32_t>(bucket + 12 + i * 8)} * 8);
        if (at<uint32_t>(node + 4) == key) return node + 8;
    }
    return 0;
}

// A single step of a quest, not a whole quest (whatever the partner sent). Call under __try.
bool is_single_step(uint32_t key) {
    const uintptr_t index = find_in_map(at<uintptr_t>(g_base + off::kMissionTable) + off::kMissionTable_ByKey, key);
    return index && key_of_index(at<uint16_t>(index)) == key;
}

// Mission info +0x12: a step that has to be begun before it can be completed. Call under __try.
bool must_begin_first(uint32_t key) {
    using InfoFn = const uint8_t*(__fastcall*)(uintptr_t table, uint32_t index);
    const uintptr_t table = at<uintptr_t>(g_base + off::kMissionTable);
    const uintptr_t index = find_in_map(table + off::kMissionTable_ByKey, key);
    const uint8_t* info =
        index ? reinterpret_cast<InfoFn>(g_base + off::kMissionInfoOf)(table, at<uint16_t>(index)) : nullptr;
    return !info || info[off::kMissionInfo_BeginFirst] != 0;
}

// The game's step record as far as the finish routine reads it (scalars only: a plain copy is enough).
struct Finish {
    uintptr_t user = 0;
    uint32_t key = 0;
    Outcome outcome = Outcome::Unavailable;
    uint32_t code = 0;
    bool faulted = false;
    alignas(16) uint8_t handle[0x80] = {};
    alignas(16) uint8_t record[0x100] = {};
};

// The steps of the game's own timed-step handler (exe+0x30A9960 -> 0x2D46F10): the user's world, its quest
// manager, the step's in-progress record copied under the manager's lock, then the finish routine.
// No C++ objects in here (SEH).
void finish_step(Finish* f) {
    using HandleFn = void*(__fastcall*)(uintptr_t user, void* handle);
    using ReleaseFn = void(__fastcall*)(void* handle);
    using GetManagerFn = uintptr_t(__fastcall*)(uintptr_t world);
    using GuardFn = void*(__fastcall*)(uintptr_t* guard, uintptr_t lock);
    using UnlockFn = void(__fastcall*)(uintptr_t lock, uint8_t);
    using FinishFn = uint32_t*(__fastcall*)(uintptr_t manager, uint32_t* result, uintptr_t user, void* record, uint8_t);
    using VoidFn = void(__fastcall*)(uintptr_t);
    __try {
        const auto h = reinterpret_cast<uintptr_t>(f->handle);
        reinterpret_cast<HandleFn>(g_base + off::kUserWorldHandle)(f->user, f->handle);
        if (f->handle[0x10]) {
            const uintptr_t world = at<uintptr_t>(h + 8);
            const uintptr_t manager = at<GetManagerFn>(at<uintptr_t>(world) + 0x40)(world);
            if (manager) {
                bool found = false;
                uintptr_t guard[2] = {};
                reinterpret_cast<GuardFn>(g_base + off::kSharedLockGuard)(guard, at<uintptr_t>(manager + 8));
                if (const uintptr_t record = find_in_map(manager + off::kQuestManager_UnderWay, f->key)) {
                    std::memcpy(f->record, reinterpret_cast<const void*>(record), off::kStepRecordSize);
                    found = true;
                }
                at<UnlockFn>(at<uintptr_t>(guard[0]) + 0x20)(guard[0], 1);
                if (!found) {
                    f->outcome = Outcome::NotUnderWay;
                } else if (at<uint32_t>(reinterpret_cast<uintptr_t>(f->record) + 0x28) != f->key ||
                           f->record[off::kStepRecord_State] > quest_share::kStepLocked || !is_single_step(f->key)) {
                    f->outcome = Outcome::Refused;  // not the record we think, or a whole quest
                    f->code = 0xFFFFFFFF;
                } else if (const uint8_t state = f->record[off::kStepRecord_State];
                           !quest_share::can_complete(state, must_begin_first(f->key))) {
                    f->outcome = Outcome::NotUnderWay;  // locked or not begun: later, perhaps
                    f->code = state;
                } else {
                    // What the game's own "complete" operation does to the record before it calls the finish
                    // routine (exe+0x1BB6450, operation 1). Until 0.5.150 only a record already in this state was
                    // accepted, which one in progress never is: every shared step was refused.
                    f->record[off::kStepRecord_State] = quest_share::kStepComplete;
                    uint32_t result = 0xFFFFFFFF;
                    reinterpret_cast<FinishFn>(g_base + off::kQuestFinishStep)(manager, &result, f->user, f->record, 0);
                    f->code = result;
                    f->outcome = result == 0 ? Outcome::Finished : Outcome::Refused;
                }
            }
            const uintptr_t held = at<uintptr_t>(h + 0x28);
            at<VoidFn>(at<uintptr_t>(held) + 0x148)(held);
        }
        const uintptr_t tag = g_base + off::kHandleBaseVtable;
        std::memcpy(f->handle, &tag, 8);
        reinterpret_cast<ReleaseFn>(g_base + off::kHandleRelease)(f->handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        f->faulted = true;
    }
}

// Quest server thread, entry of MissionTriggerInOutReq's handler; rdx -> the user it is about.
void on_trigger(safetyhook::Context& ctx) {
    if (g_mode.load() != QuestMode::Shared) return;
    Finish f;
    {
        std::lock_guard lock(g_m);
        if (!g_ask || g_ask_running) return;
        f.key = g_ask;
        g_ask_running = true;
    }
    if (!sniffer_world_loading() && game::safe_read(ctx.rdx, &f.user, 8) && f.user) {
        t_ours = true;
        finish_step(&f);
        t_ours = false;
    }
    if (f.faulted) {
        // Never again this session: something is not as this was written for.
        g_mode.store(QuestMode::Off);
        f.outcome = Outcome::Refused;
        log::error("Shared quests: finishing step {:08X} FAULTED (caught); switched off for this session. Do not save "
                   "over your old save; a backup is in save_cdmp_backups", f.key);
    }
    std::lock_guard lock(g_m);
    g_answer = QuestAnswer{f.key, f.outcome, f.code, f.faulted};
    g_have_answer = true;
    g_ask = 0;
    g_ask_running = false;
}

}  // namespace

bool quest_link_install(QuestMode mode) {
    if (mode == QuestMode::Off || g_advance_hook) return static_cast<bool>(g_advance_hook);
    g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (g_base != off::kImageBase) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        g_base + reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base)->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != off::kPeTimestamp) {
        log::warn("Shared quests: off, not the game version they were made for");
        return false;
    }
    struct Site {
        const char* name;
        uintptr_t rva;
        const uint8_t* head;
    };
    const Site sites[] = {
        {"advance", off::kQuestAdvance, off::kQuestAdvanceHead},
        {"trigger handler", off::kMissionTriggerHandler, off::kMissionTriggerHandlerHead},
        {"finish", off::kQuestFinishStep, off::kQuestFinishStepHead},
        {"user world", off::kUserWorldHandle, off::kUserWorldHandleHead},
        {"lock", off::kSharedLockGuard, off::kSharedLockGuardHead},
        {"mission info", off::kMissionInfoOf, off::kMissionInfoOfHead},
        {"release", off::kHandleRelease, off::kHandleReleaseHead},
    };
    for (const auto& s : sites) {
        bool other_mod = false;
        const std::string why = game::head_usable(g_base + s.rva, s.head, 16, &other_mod);
        if (!why.empty() || other_mod) {  // another mod in the quest code: not with a save at stake
            log::warn("Shared quests: off, the game's {} routine is not as expected ({})", s.name,
                      other_mod ? "another mod hooks it" : why);
            return false;
        }
    }
    g_advance_hook = safetyhook::create_mid(reinterpret_cast<void*>(g_base + off::kQuestAdvance), on_advance);
    if (g_advance_hook && mode == QuestMode::Shared) {
        g_trigger_hook = safetyhook::create_mid(reinterpret_cast<void*>(g_base + off::kMissionTriggerHandler), on_trigger);
        if (!g_trigger_hook) mode = QuestMode::WatchOnly;
    }
    const bool ok = static_cast<bool>(g_advance_hook);
    if (ok) g_mode.store(mode);
    log::info("Shared quests: {}", !ok                          ? "hook FAILED; off"
                                   : mode == QuestMode::Shared ? "ready (both players need shared_quests=1)"
                                                               : "watching only: finished steps are logged, nothing is changed");
    return ok;
}

bool quest_link_shared() { return g_mode.load() == QuestMode::Shared; }

std::vector<uint32_t> quest_link_take_finished() {
    std::lock_guard lock(g_m);
    std::vector<uint32_t> out;
    out.swap(g_finished);
    return out;
}

bool quest_link_idle() {
    std::lock_guard lock(g_m);
    return !g_ask && !g_have_answer;
}

void quest_link_ask(uint32_t key) {
    {
        std::lock_guard lock(g_m);
        g_ask = key;
        g_ask_at = GetTickCount64();
        g_have_answer = false;
    }
    // A trigger of no mission (0): the server's handler runs, does nothing itself, and we run in it.
    std::vector<uint8_t> pkt(5 + 9, 0);
    const uint16_t op = off::kOpMissionTriggerInOutReq, len = 9;
    std::memcpy(pkt.data(), &op, 2);
    std::memcpy(pkt.data() + 3, &len, 2);
    sniffer_inject_c2s(std::move(pkt));
}

bool quest_link_take_answer(QuestAnswer& out) {
    std::lock_guard lock(g_m);
    if (g_ask && !g_ask_running && GetTickCount64() - g_ask_at > kAskTimeoutMs) {
        g_answer = QuestAnswer{g_ask, Outcome::Unavailable, 0, false};
        g_ask = 0;
        g_have_answer = true;
    }
    if (!g_have_answer) return false;
    g_have_answer = false;
    out = g_answer;
    return true;
}

}  // namespace cdmp::net
