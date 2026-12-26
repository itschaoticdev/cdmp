// The horse copy's actions against the REAL game code, without the game: maps CrimsonDesert.exe (4090) at its own
// address, builds one actor with a list of actions, and calls the game's 0x9CFE20 (which decides whether an action
// is taken) with and without the mod's own hooks (horse_diag.cpp, compiled in here unchanged).
//   cdmp_horse_sim <CrimsonDesert.exe>     exit 0 = all passed
// It shows that each of the game's refusals is really lifted for the copy, and for the copy only. It cannot show
// which of them a player ran into, nor what the horse looks like: that needs the game.
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#include "common/move_parent.h"
#include "common/world_place.h"

static HMODULE sim_module(const wchar_t*) { return reinterpret_cast<HMODULE>(0x140000000ull); }
#undef GetModuleHandleW
#define GetModuleHandleW sim_module
#include "../../src/mod/net/horse_diag.cpp"
#undef GetModuleHandleW

namespace {
using namespace cdmp;
constexpr uintptr_t B = 0x140000000ull;
constexpr uint32_t kNotInList = 0x11111111, kCost = 0x22222222;
int g_failed = 0, g_checks = 0, g_queued = 0;
uint32_t g_got[2] = {};
#define EXPECT(c) (++g_checks, (c) ? void() : (++g_failed, void(printf("FAILED line %d: %s\n", __LINE__, #c))))

template <class T>
void put(uintptr_t a, T v) { std::memcpy(reinterpret_cast<void*>(a), &v, sizeof v); }
template <class T>
uintptr_t fn(T* f) { return reinterpret_cast<uintptr_t>(f); }
uintptr_t mem(size_t n) { return reinterpret_cast<uintptr_t>(VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)); }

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
    const auto& pd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    return RtlAddFunctionTable(reinterpret_cast<RUNTIME_FUNCTION*>(B + pd.VirtualAddress),
                               pd.Size / static_cast<DWORD>(sizeof(RUNTIME_FUNCTION)), B) != 0;
}
void replace(uintptr_t rva, uintptr_t with) {  // jmp [rip+0]
    const uint8_t j[6] = {0xFF, 0x25, 0, 0, 0, 0};
    std::memcpy(reinterpret_cast<void*>(B + rva), j, 6);
    put(B + rva + 6, with);
}

uintptr_t nothing(uintptr_t) { return 0; }
uintptr_t g_lock, g_actor;
// The actor whose clock counts (its rider's, or its own): handle {vtable, actor, ...}.
uintptr_t clock_actor(uintptr_t, uintptr_t out) {
    put(out + 8, g_actor);
    return out;
}
uintptr_t lock_read(uintptr_t out, uintptr_t) {
    put(out, g_lock);
    return out;
}
uintptr_t lock_write(uintptr_t out, uintptr_t, uint8_t) {
    put(out, g_lock);
    put<uint8_t>(out + 8, 0);
    return out;
}
uintptr_t queue(uintptr_t, uintptr_t records) {
    ++g_queued;
    for (int i = 0; i < 2; ++i) g_got[i] = *reinterpret_cast<uint32_t*>(records + i * 0x78);
    return 1;
}

struct World {
    uintptr_t cc, ai, stamps, base[2], layer[2], status;
    uint8_t records[2 * 0x78];

    static uintptr_t list(std::vector<uint32_t> ids) {  // sorted, as the game's binary search needs
        const uintptr_t l = mem(0x40), v = mem(ids.size() * 24 + 24);
        for (size_t i = 0; i < ids.size(); ++i) {
            const uintptr_t a = mem(0x200);
            put(a + 0x18, ids[i]);
            put<uint8_t>(a + 0x111, 1);
            put(v + i * 24, l), put(v + i * 24 + 8, l), put(v + i * 24 + 16, a);
        }
        put(l + 0x18, v), put(l + 0x20, static_cast<uint32_t>(ids.size()));
        return l;
    }
    World(uint32_t key, std::vector<uint32_t> upper, std::vector<uint32_t> lower) {
        g_actor = mem(0x1000);
        const uintptr_t comps = mem(0x400);
        cc = mem(0x1000), ai = mem(0x1000), stamps = mem(0x100), status = mem(0x1000);
        put(g_actor, g_lock_vt), put(g_actor + 8, g_lock), put(g_actor + 0x60, key), put(g_actor + 0x68, comps);
        put(comps + 0x20, status), put(comps + 0x38, uintptr_t{0}), put(comps + 0x40, cc), put(comps + 0x58, ai);
        const uintptr_t mc = mem(0x100);
        put(mc, g_actor);
        put(cc + 8, g_actor), put(cc + 0x50, mem(0x200)), put(cc + 0x58, stamps), put(cc + 0x68, mc);
        put(cc + 0x60, mem(0x40));
        base[0] = list(upper), base[1] = list(lower);
        for (int i = 0; i < 2; ++i) {
            layer[i] = mem(0x400);
            put(cc + 0x70 + 8 * i, base[i]);
            put(cc + 0x88 + 8 * i, layer[i]);
        }
        put<uint64_t>(ai + 0x18, 5000);
    }
    // -> the game's answer (0 = no complaint).
    uint32_t start(uint32_t upper, uint32_t lower) {
        std::memset(records, 0, sizeof records);
        std::memcpy(records, &upper, 4);
        std::memcpy(records + 0x78, &lower, 4);
        uint32_t out = 0xDEAD;
        using F = uint32_t* (*)(uintptr_t, uint32_t*, uint8_t*, uint64_t);
        reinterpret_cast<F>(B + 0x9CFE20)(cc, &out, records, *reinterpret_cast<uint64_t*>(ai + 0x18));
        return out;
    }
    static inline uintptr_t g_lock_vt = 0;
};

constexpr uint32_t kOther = 0xB0100005, kIdle = 0x27FE18E9, kLow = 0xF5150415;

// One horse per case. `ours`: the mod's hooks are in and the actor is the copy.
void cases(uint32_t key, bool ours) {
    {
        World w(key, {kIdle, 0xA9D16F76}, {kLow});
        g_queued = 0;
        EXPECT(w.start(0xA9D16F76, kLow) == 0 && g_queued == 1);  // a good action goes in, untouched
        EXPECT(g_got[0] == 0xA9D16F76 && g_got[1] == kLow);
        EXPECT(w.start(kIdle, 0) == 0 && g_queued == 2 && g_got[0] == kIdle && g_got[1] == 0);
    }
    {   // its last stamp is ahead of its clock: dropped, and no error either
        World w(key, {kIdle}, {kLow});
        put<uint64_t>(w.stamps + 8, 900000);
        g_queued = 0;
        EXPECT(w.start(kIdle, 0) == 0);
        EXPECT(g_queued == (ours ? 1 : 0));
        EXPECT(w.start(kIdle, 0) == 0 && g_queued == (ours ? 2 : 0));
    }
    {   // one layer's action is not one of its own: the game refuses both
        World w(key, {kIdle, 0xA9D16F76}, {});
        g_queued = 0;
        const uint32_t r = w.start(0xA9D16F76, kLow);
        EXPECT(ours ? r == 0 && g_queued == 1 && g_got[0] == 0xA9D16F76 && g_got[1] == 0 : r == kNotInList && !g_queued);
    }
    {   // nor the upper one: an idle it does have
        World w(key, {0x100, 0x622E5BEC}, {kLow});
        g_queued = 0;
        const uint32_t r = w.start(0xA9D16F76, kLow);
        EXPECT(ours ? r == 0 && g_queued == 1 && g_got[0] == 0x622E5BEC : r == kNotInList && !g_queued);
        // but never over an action that plays
        put(w.layer[0] + 0x10, w.base[0]), put(w.layer[0] + 0x18, w.base[0]);
        g_queued = 0;
        EXPECT(w.start(0xA9D16F76, 0) == kNotInList && g_queued == 0);
    }
    {   // only in the layer's own list
        World w(key, {0x100}, {});
        put(w.layer[0] + 0x118, World::list({kIdle}));
        g_queued = 0;
        EXPECT(w.start(kIdle, 0) == 0 && g_queued == 1 && g_got[0] == kIdle);
    }
    {   // no lists at all: refused, no crash
        World w(key, {}, {});
        put(w.cc + 0x70, uintptr_t{0}), put(w.cc + 0x78, uintptr_t{0});
        g_queued = 0;
        EXPECT(w.start(kIdle, 0) == kNotInList && g_queued == 0);
    }
}
}  // namespace

// 0.5.162: what the game reads out of the MoveData of a Move / StartAction (its own reader, exe+0x27BD660), after
// each way move_parent.h writes one: the place and the facing that go into the movement buffer must be ours.
struct MsgStream {
    uintptr_t vt;
    const uint8_t* at;
    size_t left;
};
bool msg_read(MsgStream* s, void* dst, uint32_t n) {
    if (n > s->left) return false;
    std::memcpy(dst, s->at, n);
    s->at += n, s->left -= n;
    return true;
}
uintptr_t g_msg_scope = 0;
uintptr_t* msg_scope(uintptr_t* out, void*, void*) { return *out = g_msg_scope, out; }

void move_data() {
    namespace mp = cdmp::move_parent;
    g_msg_scope = mem(0x1000);
    replace(0x16FB930, fn(msg_scope));
    const uintptr_t vt = mem(0x1000), out = mem(0x1000);
    for (int i = 0; i < 64; ++i) put(vt + 8 * i, fn(msg_read));
    const auto game = [&](const std::vector<uint8_t>& v, size_t base, float pos[3], float rot[4], uint64_t& ts) {
        // The key (Move) or the action records (StartAction) come before: the MoveData itself starts at +0x04.
        MsgStream s{vt, v.data() + base + mp::kWorldPos, v.size() - base - mp::kWorldPos};
        if (!reinterpret_cast<bool (*)(MsgStream*, uintptr_t)>(B + 0x27BD660)(&s, out)) return false;
        std::memcpy(rot, reinterpret_cast<void*>(out + 0xB0), 16);
        std::memcpy(pos, reinterpret_cast<void*>(out + 0xC0), 12);
        std::memcpy(&ts, reinterpret_cast<void*>(out + 0xD0), 8);
        return true;
    };
    const float at[3] = {-9944.9f, 618.7f, -2898.3f}, seat[3] = {-0.56f, 4.19f, -0.38f}, zero[3] = {};
    const float turn[4] = {0.0f, 0.6f, 0.0f, 0.8f}, other[4] = {0.0f, 1.0f, 0.0f, 0.0f};
    for (const size_t base : {size_t{0}, size_t{0x8B}}) {
        for (int k = 0; k < 6; ++k) {
            std::vector<uint8_t> v(base + 0xF0, 0x11);
            const uint64_t ts = 432607;
            std::memcpy(v.data() + base + 0xD4, &ts, 8);
            const auto set = [&](size_t o, const float* p, size_t n) { std::memcpy(v.data() + base + o, p, n * 4); };
            const bool parented = k == 2 || k == 3;
            std::memset(v.data() + base + mp::kParent, parented ? 0x12 : 0xFF, 8);
            set(mp::kWorldPos, parented ? seat : k == 4 ? zero : at, 3), set(mp::kWorldRot, parented ? other : turn, 4);
            set(mp::kSamplePos, k == 3 || k == 4 || k == 5 ? zero : at, 3), set(mp::kSampleRot, turn, 4);
            switch (k) {
                case 0: break;                                                       // as the game sends it
                case 1: EXPECT(mp::put_world(v, base, at, turn)); break;             // an enemy copy's Move
                case 2: EXPECT(mp::flatten(v, base, nullptr)); break;                // the parent taken away
                case 3: EXPECT(mp::flatten(v, base, at)); break;                     // and no real place in it
                case 4: EXPECT(mp::fix_origin(v, base, at)); break;                  // at the map origin
                case 5: EXPECT(mp::sync_sample(v, base)); break;                     // only the relative place is right
            }
            float p[3] = {}, q[4] = {};
            uint64_t t = 0;
            EXPECT(game(v, base, p, q, t) && t == ts);
            EXPECT(std::memcmp(p, at, 12) == 0 && std::memcmp(q, turn, 16) == 0);
        }
    }
    printf("move data: the game reads our place out of every message shape\n");
}

// 0.5.160: world_place.h against the game's own "where is it" (exe+0x623A80), for made-up actors and parents.
void places() {
    unsigned seed = 7;
    const auto rnd = [&](float lo, float hi) {
        seed = seed * 1103515245u + 12345u;
        return lo + (hi - lo) * static_cast<float>((seed >> 16) & 0x7FFF) / 32767.0f;
    };
    const auto quat = [&](float* q) {
        float n = 0;
        for (int i = 0; i < 4; ++i) q[i] = rnd(-1, 1), n += q[i] * q[i];
        for (int i = 0; i < 4; ++i) q[i] /= std::sqrt(n);
    };
    const uintptr_t ts = mem(0x1000);
    int parents = 0;
    for (int k = 0; k < 2000; ++k) {
        world_place::Raw r{};
        quat(r.rot);
        for (float& s : r.parent_scale) s = 1.0f;
        r.parent_rot[3] = 1.0f;
        if (k % 4 == 0) {  // attached to nothing
            r.pos[0] = rnd(-999, 999), r.pos[1] = rnd(-50, 1500), r.pos[2] = rnd(-999, 999);
            r.sector[0] = static_cast<int16_t>(rnd(-14, 14)), r.sector[1] = static_cast<int16_t>(rnd(-14, 14));
        } else {
            ++parents;
            for (float& p : r.pos) p = rnd(-6, 6);
            if (k % 4 == 3) for (float& s : r.parent_scale) s = rnd(0.5f, 2);
            quat(r.parent_rot);
            r.parent_pos[0] = rnd(-999, 999), r.parent_pos[1] = rnd(-50, 1500), r.parent_pos[2] = rnd(-999, 999);
            r.parent_sector[0] = static_cast<int16_t>(rnd(-14, 14)), r.parent_sector[1] = static_cast<int16_t>(rnd(-14, 14));
        }
        std::memcpy(reinterpret_cast<void*>(ts + world_place::kFrom), &r, sizeof r);
        struct Out { float p[3]; int16_t s[2]; } o{};
        reinterpret_cast<Out* (*)(uintptr_t, Out*)>(B + 0x623A80)(ts, &o);
        proto::Vec3 ours{};
        const bool ok = world_place::position(r, ours);
        const float d = std::fabs(ours.x - (o.p[0] + o.s[0] * 1000.0f)) + std::fabs(ours.y - o.p[1]) +
                        std::fabs(ours.z - (o.p[2] + o.s[1] * 1000.0f));
        if (!ok || !(d < 0.02f)) { EXPECT(!"position differs from the game's"); return; }
        proto::Quat q{};
        float g[4];
        reinterpret_cast<float* (*)(const float*, float*, const float*)>(B + 0x3F6AD0)(r.rot, g, r.parent_rot);
        if (!world_place::rotation(r, q) || std::fabs(q.x - g[0]) + std::fabs(q.y - g[1]) + std::fabs(q.z - g[2]) +
                                                    std::fabs(q.w - g[3]) > 1e-4f) {
            EXPECT(!"facing differs from the game's");
            return;
        }
    }
    EXPECT(parents == 1500);
}

int main(int argc, char** argv) {
    if (argc < 2 || !map_exe(argv[1])) {
        printf("usage: cdmp_horse_sim <CrimsonDesert.exe 4090>\n");
        return 2;
    }
    const uintptr_t vt = mem(0x1000);
    for (int i = 0; i < 256; ++i) put(vt + i * 8, fn(&nothing));
    g_lock = mem(0x100);
    put(g_lock, vt);
    World::g_lock_vt = vt;
    put(B + net::kErrNotInList, kNotInList), put(B + net::kErrCost, kCost);
    put(B + 0x7033924, kNotInList);
    replace(0x1A59260, fn(&clock_actor));
    replace(0x3F7200, fn(&lock_read));
    replace(0x3F6A40, fn(&lock_write));
    replace(0x17117F0, fn(&nothing));
    replace(0x2691A90, fn(&queue));

    places();
    move_data();
    cases(net::kCopyHorse, false);  // the bare game: every refusal is real
    const int bare = g_checks;
    EXPECT(net::horse_diag_install(true));
    EXPECT(net::g_start_hook && net::g_start_done_hook);
    cases(net::kCopyHorse, true);
    cases(kOther, false);  // any other horse: the game's own answer
    {
        World w(net::kCopyHorse, {kIdle}, {kLow});
        const uintptr_t f = *reinterpret_cast<uintptr_t*>(w.cc + 0x60);
        put<uint8_t>(f + 0x10, 5);
        EXPECT(net::open_copy_network(g_actor) && *reinterpret_cast<uint8_t*>(f + 0x10) == 4);
        EXPECT(!net::open_copy_network(g_actor));
        EXPECT(!net::open_copy_network(0));
    }
    {   // 0.5.157: a mount with no lower actions moves with its upper layer alone; nothing else gets through
        World w(net::kCopyHorse, {kIdle}, {});
        const auto playing = [&](int i, bool on) {
            put(w.layer[i] + 0x10, on ? w.base[0] : uintptr_t{0}), put(w.layer[i] + 0x18, on ? w.base[0] : uintptr_t{0});
        };
        for (int i = 0; i < 2; ++i) put(w.layer[i] + 0x110, w.base[0]);
        // -> true if the mod lets the game's update of this actor run.
        const auto runs = [&](void (*hook)(safetyhook::Context&)) {
            safetyhook::Context c{};
            c.rcx = w.cc, c.rip = 1;
            hook(c);
            return c.rip == 1;
        };
        const auto both = [&] {
            const bool a = runs(&net::on_cc_update), b = runs(&net::on_cc_post);
            EXPECT(a == b);
            return a;
        };
        net::g_contain = true;
        EXPECT(!both());  // nothing plays yet
        playing(0, true);
        EXPECT(both() && net::horse_diag_horse_lower_playing(2000));  // so no lower action is added either
        put(w.layer[1] + 0x10, w.base[0]);
        EXPECT(!both());  // half a lower action
        playing(1, false), playing(0, false);
        EXPECT(!both());
        playing(0, true);
        put(w.cc + 0x78, World::list({kLow}));
        EXPECT(!both() && !net::horse_diag_horse_lower_playing(2000));  // it has one: still waiting for it
        put(w.cc + 0x78, uintptr_t{0});
        EXPECT(both());
        put(w.layer[1] + 0x118, World::list({kLow}));
        EXPECT(!both());
        put(w.layer[1] + 0x118, uintptr_t{0});
        put(g_actor + 0x60, uint32_t{0xB01F0001});
        EXPECT(!both());  // an enemy copy: guarded as before
    }
    printf("cdmp_horse_sim: %d checks (%d on the bare game), %d failed\n", g_checks, bare, g_failed);
    return g_failed ? 1 : 0;
}
