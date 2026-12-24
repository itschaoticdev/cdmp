// Shared quests against the REAL game code, without the game: maps CrimsonDesert.exe (4090) at its own address,
// builds a small quest world in memory, installs the mod's own hooks (quest_link.cpp, compiled in here unchanged)
// and runs the game's trigger handler, finish and advance routines through them. What reaches outside the quest
// code (messages to the client, rewards, the clock) is replaced by functions that record the call.
//   cdmp_quest_sim <CrimsonDesert.exe>     exit 0 = all passed
// It cannot show what the player sees, the rewards, or the save: that needs the game.
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <vector>

static HMODULE sim_module(const wchar_t*) { return reinterpret_cast<HMODULE>(0x140000000ull); }
#undef GetModuleHandleW
#define GetModuleHandleW sim_module
#include "../../src/mod/net/quest_link.cpp"
#undef GetModuleHandleW

namespace {
bool g_loading = false;
std::vector<std::vector<uint8_t>> g_packets;
}
namespace cdmp::net {
bool sniffer_world_loading() { return g_loading; }
bool sniffer_inject_c2s(std::vector<uint8_t> p) {
    g_packets.push_back(std::move(p));
    return true;
}
}  // namespace cdmp::net

namespace {
using namespace cdmp;
namespace off = cdmp::game::build_4090;
using net::quest_link_ask;
using quest_share::Outcome;
constexpr uintptr_t B = 0x140000000ull;
int g_failed = 0, g_checks = 0;
#define EXPECT(c) (++g_checks, (c) ? void() : (++g_failed, void(printf("FAILED line %d: %s\n", __LINE__, #c))))

template <class T>
void put(uintptr_t a, T v) { std::memcpy(reinterpret_cast<void*>(a), &v, sizeof v); }
template <class T>
uintptr_t fn(T* f) { return reinterpret_cast<uintptr_t>(f); }

bool map_exe(const char* path) {
    std::ifstream f(path, std::ios::binary);
    std::vector<char> head(0x1000);
    if (!f.read(head.data(), 0x1000)) return false;
    const auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(head.data() + reinterpret_cast<IMAGE_DOS_HEADER*>(head.data())->e_lfanew);
    if (!VirtualAlloc(reinterpret_cast<void*>(B), nt->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT,
                      PAGE_EXECUTE_READWRITE)) return false;
    std::memcpy(reinterpret_cast<void*>(B), head.data(), 0x1000);
    const auto* s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s) {
        f.clear();
        f.seekg(s->PointerToRawData);
        const DWORD n = s->Misc.VirtualSize && s->Misc.VirtualSize < s->SizeOfRawData ? s->Misc.VirtualSize : s->SizeOfRawData;
        if (n && !f.read(reinterpret_cast<char*>(B + s->VirtualAddress), n)) return false;
    }
    // As the Windows loader does: without it no __except works across the game's functions.
    const auto& pd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    printf("unwind table: %lu functions\n", pd.Size / static_cast<DWORD>(sizeof(RUNTIME_FUNCTION)));
    return RtlAddFunctionTable(reinterpret_cast<RUNTIME_FUNCTION*>(B + pd.VirtualAddress),
                               pd.Size / static_cast<DWORD>(sizeof(RUNTIME_FUNCTION)), B) != 0;
}
void replace(uintptr_t rva, uintptr_t with) {  // jmp [rip+0]
    const uint8_t j[6] = {0xFF, 0x25, 0, 0, 0, 0};
    std::memcpy(reinterpret_cast<void*>(B + rva), j, 6);
    put(B + rva + 6, with);
}

// Memory for the fake world; everything zero.
uintptr_t mem(size_t n) { return reinterpret_cast<uintptr_t>(VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)); }
uintptr_t nothing(uintptr_t) { return 0; }
uintptr_t vtable() {
    const uintptr_t v = mem(0x1000);
    for (int i = 0; i < 128; ++i) put(v + i * 8, fn(&nothing));
    return v;
}
struct Map {  // the game's hash map by u32 key
    uintptr_t at;
    uint32_t slots = 0;
    void init(uintptr_t a) {
        at = a;
        put<uint32_t>(at, 7);
        put(at + 0x10, mem(7 * 0x100));
        put(at + 0x18, mem(0x10000));
    }
    uintptr_t add(uint32_t key, size_t size) {
        const uintptr_t b = *reinterpret_cast<uintptr_t*>(at + 0x10) + key % 7 * 0x100;
        auto& n = *reinterpret_cast<uint32_t*>(b);
        const uintptr_t node = mem(size + 8);
        put(node + 4, key);
        put(b + 8 + n * 8, key);
        put(b + 12 + n * 8, slots);
        put(*reinterpret_cast<uintptr_t*>(at + 0x18) + slots * 8, node);
        ++n, ++slots;
        ++*reinterpret_cast<uint32_t*>(at + 4);
        return node + 8;
    }
    void erase(uint32_t key) {
        const uintptr_t b = *reinterpret_cast<uintptr_t*>(at + 0x10) + key % 7 * 0x100;
        auto& n = *reinterpret_cast<uint32_t*>(b);
        for (uint32_t i = 0; i < n; ++i) {
            if (*reinterpret_cast<uint32_t*>(b + 8 + i * 8) != key) continue;
            std::memmove(reinterpret_cast<void*>(b + 8 + i * 8), reinterpret_cast<void*>(b + 16 + i * 8), (n - i - 1) * 8);
            --n;
            --*reinterpret_cast<uint32_t*>(at + 4);
            return;
        }
    }
};

uintptr_t g_user, g_world, g_manager, g_held, g_lock, g_table, g_quest_info;
Map g_under_way, g_by_key;
int g_locked = 0, g_most_locked = 0, g_handles = 0, g_world_released = 0, g_told_client = 0, g_quest_done = 0;
bool g_world_there = true, g_fault = false;
std::set<uint16_t> g_done;
std::vector<std::pair<uint16_t, int>> g_states;  // step index, state (5 = finished) as the game sets them
uint32_t g_clock[4] = {1, 2, 3, 4};

uintptr_t lock_take(uintptr_t) { g_most_locked = ++g_locked > g_most_locked ? g_locked : g_most_locked; return 0; }
uintptr_t lock_free(uintptr_t) { --g_locked; return 0; }
uintptr_t handle_of(uintptr_t, uintptr_t h) {
    put(h + 8, g_world);
    put<uint8_t>(h + 0x10, g_world_there ? 1 : 0);
    put<uint8_t>(h + 0x11, 0);
    put(h + 0x28, g_held);
    if (g_world_there) ++g_handles;
    return h;
}
uintptr_t held_free(uintptr_t) { --g_handles; return 0; }
uintptr_t world_free(uintptr_t) { ++g_world_released; return 0; }
uintptr_t manager_of(uintptr_t world) { EXPECT(world == g_world); return g_manager; }
uint8_t is_done(uintptr_t m, uint16_t i) { EXPECT(m == g_manager); return g_done.contains(i); }
uintptr_t erase(uintptr_t map, uint32_t* key) {
    if (g_fault) *reinterpret_cast<volatile int*>(8) = 1;  // the game's routine crashes half way
    EXPECT(map == g_under_way.at);
    g_under_way.erase(*key);
    return 0;
}
uintptr_t tell_client(uintptr_t user) { EXPECT(user == g_user); ++g_told_client; return 0; }
uint32_t* clock_now(uintptr_t world) { EXPECT(world == g_world); return g_clock; }
uint32_t* next_quest(uintptr_t, uint32_t* out) { *out = 0xFFFFFFFF; return out; }
uintptr_t set_step(uintptr_t m, uint16_t* index, uint64_t* time, uint8_t state) {
    EXPECT(m == g_manager);
    EXPECT(*time == ((1ull * 24 + 2) * 60 + 3) * 60 + 4);
    g_states.emplace_back(*index, state);
    if (state == 5) g_done.insert(*index);
    return 0;
}
uintptr_t set_quest(uintptr_t, uint32_t* key, uint64_t*, uint8_t state) { if (*key == 900 && state == 5) ++g_quest_done; return 0; }
uintptr_t quest_info(uintptr_t, uint32_t) { return g_quest_info; }

// Quest 100 (index 1) = steps 101, 102 (indexes 2, 3).
void build_world() {
    const uintptr_t v_lock = vtable(), v_world = vtable(), v_held = vtable();
    put(v_lock + 0x18, fn(&lock_take));
    put(v_lock + 0x20, fn(&lock_free));
    put(v_world + 0x08, fn(&world_free));
    put(v_world + 0x40, fn(&manager_of));
    put(v_held + 0x148, fn(&held_free));
    g_lock = mem(0x100), g_world = mem(0x100), g_held = mem(0x100), g_user = mem(0x400), g_manager = mem(0x400);
    put(g_lock, v_lock), put(g_world, v_world), put(g_held, v_held);
    put(g_user, vtable()), put(g_manager, vtable());
    // user -> +0x68 -> +0x1A0 -> object whose +0x140 fills the handle: the real routine walks this.
    const uintptr_t a = mem(0x400), o = mem(0x100), v_o = vtable();
    put(v_o + 0x140, fn(&handle_of));
    put(o, v_o), put(a + 0x1A0, o), put(g_user + 0x68, a);
    put(g_manager + 8, g_lock), put(g_manager + 0x10, g_user);
    put<uint16_t>(g_manager + 0x188, 0xFFFF);
    g_under_way.init(g_manager + off::kQuestManager_UnderWay);

    g_table = mem(0x100);
    const uintptr_t loader = mem(0x100), entries = mem(0x1000), steps = mem(0x100);
    put<uint8_t>(loader + 0x19, 1);
    put(g_table + 8, loader), put(g_table + 0x18, entries), put<uint32_t>(g_table + 0x20, 4);
    g_by_key.init(g_table + off::kMissionTable_ByKey);
    put<uint16_t>(steps, 2), put<uint16_t>(steps + 2, 3);
    for (uint16_t i = 1; i <= 3; ++i) {
        const uintptr_t info = mem(0x200);
        const uint32_t key = 99u + i;
        put(info, key);
        put<uint16_t>(info + 0x1A, i == 1 ? 0xFFFF : 1);
        put<uint32_t>(info + 0x24, 900);
        if (i == 1) put(info + 0x30, steps), put<uint32_t>(info + 0x38, 2);
        put(entries + i * 0x30 + 0x20, info);
        put(g_by_key.add(key, 0x10), i);
    }
    put(B + off::kMissionTable, g_table);
    // The one import these routines need: the C++ runtime's handler that runs their cleanup after a crash.
    const HMODULE rt = LoadLibraryW(L"VCRUNTIME140_1.dll");
    put(B + 0x57F9A68, reinterpret_cast<uintptr_t>(rt ? GetProcAddress(rt, "__CxxFrameHandler4") : nullptr));
    put<uint32_t>(B + 0x7034900, 0x1234);  // "already done": the game fills its error codes in at start
    g_quest_info = mem(0x200);
    put(B + 0x70AAAC8, mem(0x100));  // the trigger handler's own lookup (of mission 0: finds nothing)

    replace(0x1D51B60, fn(&is_done));
    replace(0x1D5FE10, fn(&erase));
    replace(0x2E9D630, fn(&nothing));
    replace(0x2E9DAA0, fn(&nothing));
    put(*reinterpret_cast<uintptr_t*>(g_user) + 0xE8, fn(&tell_client));
    replace(0x240A620, fn(&clock_now));
    replace(0x1D52C30, fn(&next_quest));
    replace(0x1D5B1B0, fn(&set_step));
    replace(0x1D5A0E0, fn(&set_quest));
    replace(0x6FA9E0, fn(&quest_info));
    for (uintptr_t r : {0x1D5F320, 0x1D5D110, 0x2D4FEC0, 0x2D53560, 0x1D60B20, 0x1D601B0, 0x1D60A90}) replace(r, fn(&nothing));
}
// As in the game: a step in progress is in state 1 (never 0, which means complete).
void start_step(uint32_t key, uint8_t kind = 1) {
    const uintptr_t r = g_under_way.add(key, 0xD8);
    put(r + 0x28, key);
    put(r + 0xCD, kind);
}
// The game's handler for the packet we sent, called as its dispatcher does.
void run_trigger() {
    using Handler = void(__fastcall*)(uintptr_t, uintptr_t*, uint32_t*, uint32_t*, uint8_t*);
    uintptr_t msg[8] = {g_user};
    uint32_t a = 0, mission = 0;
    uint8_t in = 0;
    reinterpret_cast<Handler>(B + off::kMissionTriggerHandler)(0, msg, &a, &mission, &in);
}
net::QuestAnswer ask(uint32_t key) {
    g_packets.clear();
    quest_link_ask(key);
    EXPECT(g_packets.size() == 1 && g_packets[0].size() == 14 && g_packets[0][0] == 0xE2 && g_packets[0][1] == 0x0B &&
           g_packets[0][3] == 9);
    run_trigger();
    net::QuestAnswer a;
    EXPECT(net::quest_link_take_answer(a) && a.key == key && net::quest_link_idle());
    return a;
}
bool balanced() { return g_locked == 0 && g_handles == 0; }
}  // namespace

// A crash nobody catches: where, as an address in the exe when it is one.
LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    if (g_fault || e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    printf("CRASH %08lX at %llX, address %llX; stack:", e->ExceptionRecord->ExceptionCode,
           static_cast<unsigned long long>(e->ContextRecord->Rip),
           static_cast<unsigned long long>(e->ExceptionRecord->ExceptionInformation[1]));
    const auto* sp = reinterpret_cast<const uintptr_t*>(e->ContextRecord->Rsp);
    for (int i = 0; i < 120; ++i) {
        if (sp[i] > B + 0x1000 && sp[i] < B + 0x5000000) printf(" exe+%llX", static_cast<unsigned long long>(sp[i] - B));
    }
    printf("\n");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_EXECUTE_HANDLER;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    AddVectoredExceptionHandler(1, crashed);
    if (argc < 2 || !map_exe(argv[1])) return printf("could not map the exe\n"), 2;
    log::open(L"quest_sim.log");
    if (!net::quest_link_install(net::QuestMode::Shared) || !net::quest_link_shared()) return printf("hooks refused\n"), 2;
    build_world();

    // 1. Nothing asked: the game's own trigger runs through our hook unharmed.
    run_trigger();
    EXPECT(balanced() && g_states.empty() && net::quest_link_take_finished().empty());

    // 2. Not in progress here: nothing changes.
    auto a = ask(101);
    EXPECT(a.outcome == Outcome::NotUnderWay && g_states.empty() && balanced());

    // 3. In progress: finished by the game's routine; the quest itself stays open (step 102 is missing); no echo.
    start_step(101);
    start_step(102);
    a = ask(101);
    EXPECT(a.outcome == Outcome::Finished && a.code == 0);
    EXPECT(g_states == (std::vector<std::pair<uint16_t, int>>{{uint16_t{2}, 5}}));
    EXPECT(g_quest_done == 0 && g_told_client == 2 && balanced() && g_most_locked == 1);
    EXPECT(net::quest_link_take_finished().empty());

    // 4. Again: gone from the steps in progress.
    a = ask(101);
    EXPECT(a.outcome == Outcome::NotUnderWay && g_states.size() == 1);

    // 5. A step the player finishes: seen once, with its key. As it is the last one, the game ends the quest too.
    {
        using FinishFn = uint32_t*(__fastcall*)(uintptr_t, uint32_t*, uintptr_t, void*, uint8_t);
        alignas(16) uint8_t record[0x100] = {};
        put<uint32_t>(reinterpret_cast<uintptr_t>(record) + 0x28, 102);
        uint32_t r = 77;
        reinterpret_cast<FinishFn>(B + off::kQuestFinishStep)(g_manager, &r, g_user, record, 0);
        EXPECT(r == 0 && net::quest_link_take_finished() == std::vector<uint32_t>{102});
        EXPECT(g_quest_done == 1 && balanced());
    }

    // 6. Refused, untouched: a whole quest. Waits: a step that is locked, or has to be begun first.
    const size_t states = g_states.size();
    g_done.clear();
    start_step(100);
    EXPECT(ask(100).outcome == Outcome::Refused);
    g_under_way.erase(102);
    start_step(102, 3);
    a = ask(102);
    EXPECT(a.outcome == Outcome::NotUnderWay && a.code == 3 && g_states.size() == states && balanced());
    g_under_way.erase(102);
    start_step(102, 9);
    EXPECT(ask(102).outcome == Outcome::Refused && g_states.size() == states && balanced());
    g_under_way.erase(102);
    start_step(102, 2);
    const uintptr_t info102 = *reinterpret_cast<uintptr_t*>(*reinterpret_cast<uintptr_t*>(g_table + 0x18) + 3 * 0x30 + 0x20);
    put<uint8_t>(info102 + off::kMissionInfo_BeginFirst, 1);
    a = ask(102);
    EXPECT(a.outcome == Outcome::NotUnderWay && a.code == 2 && g_states.size() == states && balanced());
    // Our rule and result against the game's own "complete" operation, for every state.
    for (int begin_first = 0; begin_first < 2; ++begin_first) {
        put<uint8_t>(info102 + off::kMissionInfo_BeginFirst, static_cast<uint8_t>(begin_first));
        for (uint8_t state = 1; state <= 3; ++state) {
            using ApplyFn = bool(__fastcall*)(void* record, const uint8_t* op, uint16_t index, uint32_t n, const float* pos, uint64_t now);
            alignas(16) uint8_t r[0x100] = {}, was[0x100];
            r[0xCD] = state, r[0xCE] = 1;
            put<uint32_t>(reinterpret_cast<uintptr_t>(r) + 0x7C, 5);
            std::memcpy(was, r, sizeof r);
            const uint8_t complete = 1;
            const float pos[3] = {};
            reinterpret_cast<ApplyFn>(B + 0x1BB6450)(r, &complete, 3, 0, pos, 0);
            EXPECT((r[0xCD] == 0) == quest_share::can_complete(state, begin_first != 0));
            if (r[0xCD] == 0) {
                was[0xCD] = 0;  // all we change is all the game changes
                EXPECT(std::memcmp(r, was, sizeof r) == 0);
            }
        }
    }
    put<uint8_t>(info102 + off::kMissionInfo_BeginFirst, 0);

    // 7. The game says it is already done: its refusal comes back.
    start_step(101);
    g_done.insert(2);
    a = ask(101);
    EXPECT(a.outcome == Outcome::Refused && a.code == 0x1234 && g_states.size() == states && balanced());
    g_done.clear();

    // 8. At a loading screen, or with no world: not now.
    g_loading = true;
    EXPECT(ask(101).outcome == Outcome::Unavailable);
    g_loading = false;
    g_world_there = false;
    EXPECT(ask(101).outcome == Outcome::Unavailable && g_states.size() == states && balanced());
    g_world_there = true;

    // 9. Many in a row: nothing leaks.
    for (int i = 0; i < 2000; ++i) {
        g_done.clear();
        g_under_way.erase(101);
        start_step(101);
        if (ask(101).outcome != Outcome::Finished) { EXPECT(false); break; }
    }
    EXPECT(balanced() && net::quest_link_take_finished().empty());

    // 10. A crash inside the game's routine: caught, said so, and off for good.
    g_done.clear();
    start_step(101);
    g_fault = true;
    a = ask(101);
    EXPECT(a.faulted && a.outcome == Outcome::Refused && !net::quest_link_shared());
    printf("after the caught crash: %d locks and %d handles still held\n", g_locked, g_handles);

    log::close();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), g_failed ? 1 : 0);
}
