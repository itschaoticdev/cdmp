// Linked boss fights end to end: src/mod/net/boss_link.cpp (the real packet reader and writer) and
// common/boss_share.h against a made-up game server for OUR side; the partner is a script. No game needed, so it
// proves the bookkeeping and the bounds, not how the real game reacts.
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

#include <windows.h>

#include "common/boss_share.h"
#include "common/enemy_load.h"
#include "mod/log.h"
#include "mod/net/boss_link.h"

namespace {
constexpr uint32_t kOwn = 0xA0100001, kBoss = 0xB0100223, kVariant = 60010;
int64_t g_hp = 0, g_max = 0;
int g_injected = 0, g_checks = 0, g_failed = 0;
bool g_receipts = false;  // a build whose cheat damage does make a receipt
void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) ++g_failed, std::printf("FAILED: %s\n", what);
}
template <class T>
void put(std::vector<uint8_t>& v, size_t at, T x) {
    std::memcpy(v.data() + 5 + at, &x, sizeof x);
}
std::vector<uint8_t> msg(uint16_t op, size_t n) {
    std::vector<uint8_t> v(5 + n, 0);
    const uint16_t len = static_cast<uint16_t>(n);
    std::memcpy(v.data(), &op, 2);
    std::memcpy(v.data() + 3, &len, 2);
    return v;
}
void s2c(const std::vector<uint8_t>& v) { cdmp::net::boss_link_observe_s2c(v.data(), v.size()); }
void send_hp() {
    auto v = msg(2352, 92);
    put(v, 0, kBoss), put(v, 4, uint32_t{0x000F4240}), put(v, 8, g_hp), put(v, 0x18, g_max);
    s2c(v);
}
void send_load(uint32_t key, uint32_t variant, uint8_t type, uint32_t owner = 0) {
    auto v = msg(2005, 0x60);
    put(v, 0, uint16_t{0x5E}), put(v, 2, type), put(v, 3, key), put(v, 7, owner), put(v, 0x18, variant);
    s2c(v);
}
void send_target(uint32_t target, uint32_t attacker) {
    auto v = msg(2692, 0x30);
    put(v, 0, target), put(v, 4, attacker);
    s2c(v);
}
void send_receipt(uint32_t hp_x1000) {
    auto v = msg(2517, 53);
    put(v, 0, kBoss), put(v, 4, kOwn), put(v, 0x0C, hp_x1000);
    s2c(v);
}
void own_blow(int hp) {
    send_target(kBoss, kOwn);
    g_hp = std::max<int64_t>(0, g_hp - int64_t{hp} * 1000);
    send_receipt(static_cast<uint32_t>(hp * 1000));
    send_hp();
}
void cutscene(uint64_t stage, bool on, uint8_t first = 4) {
    auto v = msg(2648, 18);
    put(v, 0, first), put(v, 1, kOwn), put(v, 5, stage), put(v, 13, static_cast<uint8_t>(on));
    s2c(v);
}
}  // namespace

namespace cdmp::net {
uint32_t capture_own_player_key() { return kOwn; }
bool sniffer_inject_c2s(std::vector<uint8_t> v) {
    uint16_t op;
    uint32_t key, stat;
    int32_t delta;
    std::memcpy(&op, v.data(), 2);
    std::memcpy(&key, v.data() + 5, 4);
    std::memcpy(&stat, v.data() + 9, 4);
    std::memcpy(&delta, v.data() + 14, 4);
    check(v.size() == 20 && op == 2657 && key == kBoss && stat == 0x000F4240 && v[13] == 0 && delta < 0, "the damage message");
    ++g_injected;
    g_hp += int64_t{delta} * 1000;
    check(g_hp >= g_max / 100, "never into the last 1 %");
    if (g_receipts) send_receipt(static_cast<uint32_t>(-delta * 1000));
    send_hp();
    return true;
}
}  // namespace cdmp::net
namespace cdmp::log {
void write(Level, std::string_view) {}
}  // namespace cdmp::log

int main() {
    using namespace cdmp;
    using namespace cdmp::net;
    check(enemy_load::is_excluded_variant(kVariant), "the test boss is in the game's list");
    g_max = g_hp = 5000 * 1000;
    // Not a boss, a vehicle, somebody's pet, a copy of ours: never a fight.
    send_load(kBoss, 1, 3), send_target(kOwn, kBoss), send_hp();
    check(!boss_link_fight(), "an ordinary enemy");
    send_load(kBoss, kVariant, 5), send_target(kOwn, kBoss), send_hp();
    check(!boss_link_fight(), "a vehicle");
    send_load(kBoss, kVariant, 3, 77), send_target(kOwn, kBoss), send_hp();
    check(!boss_link_fight(), "one with an owner");
    send_load(0xB01F0004, kVariant, 3), send_target(kOwn, 0xB01F0004);
    check(!boss_link_fight(), "a copy of the partner's");
    send_load(kBoss, kVariant, 4);
    send_hp();
    check(!boss_link_fight(), "near, not fighting");
    own_blow(10);
    check(!boss_link_fight(), "we hit a character that does not fight us");
    boss_link_take_damage();
    send_target(kOwn, kBoss);
    auto f = boss_link_fight();
    check(f && f->key == kBoss && f->variant == kVariant && f->hp == g_hp && f->hp_max == g_max, "the fight");

    own_blow(50);
    auto d = boss_link_take_damage();
    check(d.size() == 1 && d[0].first == kVariant && d[0].second == 10000, "our blow of 1 %");
    check(boss_link_take_damage().empty(), "sent once");

    // The partner hits as fast as the channel allows until nothing more is taken; with and without receipts.
    for (const bool receipts : {false, true}) {
        g_receipts = receipts;
        g_hp = g_max;
        send_hp();
        boss_share::Bank bank;
        uint32_t t = 1000;
        for (int i = 0; i < 800; ++i, t += boss_share::kStepMs) {
            bank.add(kVariant, boss_share::kMaxBlowPpm);
            f = boss_link_fight();
            check(f && f->hp == g_hp, "the HP we act on is the server's");
            if (!f) break;
            if (const int32_t hp = bank.take(kVariant, f->hp, f->hp_max, t)) check(boss_link_apply(f->key, hp), "applied");
        }
        check(g_hp >= g_max / 100 && g_hp < g_max / 100 + 1000, "it stops at the last 1 %");
        check(boss_link_take_damage().empty(), "the partner's damage never goes back as ours");
        check(!boss_link_apply(kBoss, 100000), "more than it has is refused");
        g_receipts = false;
    }
    check(g_injected > 80, "it did take damage");
    own_blow(60);  // the last blow is always our own
    check(!boss_link_fight() && !boss_link_apply(kBoss, 1), "dead: over, and nothing more is sent");

    // The next phase: the same actor with HP again, then a cutscene, then gone.
    g_hp = g_max;
    send_hp();
    check(boss_link_fight().has_value(), "a second phase");
    check(!boss_link_cutscene(), "no cutscene yet");
    cutscene(1, true), cutscene(2, true), cutscene(3, true, 5);
    check(boss_link_cutscene(), "a cutscene");
    cutscene(1, false), cutscene(1, false);
    check(boss_link_cutscene(), "one of two ended");
    cutscene(2, false);
    check(!boss_link_cutscene(), "both ended (the malformed one was never taken)");
    auto gone = msg(2514, 10);
    put(gone, 0, uint8_t{4}), put(gone, 6, kBoss);
    s2c(gone);
    check(!boss_link_fight() && !boss_link_apply(kBoss, 1), "gone");

    // Cut and random messages of every kind it reads: no crash, nothing sent.
    const int before = g_injected;
    uint32_t r = 12345;
    for (int i = 0; i < 200000; ++i) {
        auto rnd = [&] { return r = r * 1664525u + 1013904223u, r >> 8; };
        constexpr uint16_t ops[] = {2005, 2514, 2352, 2692, 2517, 2664, 2648};
        auto v = msg(ops[rnd() % 7], rnd() % 100);
        for (size_t k = 5; k < v.size(); ++k) v[k] = static_cast<uint8_t>(rnd());
        v.shrink_to_fit();
        s2c(v);
        boss_link_observe_c2s(v.data(), v.size());
    }
    check(g_injected == before, "junk sends nothing");
    std::printf("boss_sim: %d checks, %d failed, %d damage messages\n", g_checks, g_failed, g_injected);
    return g_failed ? 1 : 0;
}
