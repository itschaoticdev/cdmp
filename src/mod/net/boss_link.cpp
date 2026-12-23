#include "mod/net/boss_link.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

#include "common/boss_share.h"
#include "common/enemy_load.h"
#include "common/keys.h"
#include "mod/log.h"
#include "mod/net/local_capture.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::net {
namespace {

constexpr uint16_t kOpActorLoadDataAck = 2005;      // records: u16 len | u8 type | u32 key | u32 owner | ...
constexpr uint16_t kOpRemoveActorAck = 2514;        // 04 | u32 | u8 reason | keys
constexpr uint16_t kOpCurrentTargetChangeReq = 3142;  // u32 actor | u32 target
constexpr uint16_t kOpVaryHPAck = 2352;             // +0 key | +4 stat | +8 i64 hp x1000 | +0x18 i64 max x1000
constexpr uint16_t kOpAttackTargetAck = 2692;       // +0 target | +4 attacker
constexpr uint16_t kOpOnPostBuffDamagedAck = 2517;  // +0 target | +4 attacker | +0x0C u32 damage x1000
constexpr uint16_t kOpNotifyHandleDeadAck = 2664;   // +0 dead
constexpr uint16_t kOpSetAvoidByCutSceneAck = 2648;  // u8 4 | u32 user | u64 stage | u8 1 starts, 0 ends | keys
constexpr uint16_t kOpVaryStatCheatReq = 2657;      // u32 key | u32 stat | u8 mode | i32 delta | u8 | u8
constexpr uint32_t kStatHP = 0x000F4240;
constexpr uint64_t kFightMs = 30000;       // no blow either way for this long: not fighting it any more
constexpr uint64_t kCutsceneMaxMs = 300000;  // an end we never saw

struct Special {
    uint32_t variant = 0;
    int64_t hp = -1, hp_max = 0;
    uint64_t fought_ms = 0;  // last blow either way
    bool at_us = false;      // it struck at us itself: a real opponent, not somebody we hit by accident
    bool dead = false;
};
std::mutex g_m;
std::map<uint32_t, Special> g_specials;  // our world's actor key
std::map<uint64_t, uint64_t> g_cutscenes;  // stage -> since
std::vector<std::pair<uint32_t, uint32_t>> g_damage;
boss_share::EchoGuard g_echo;
uint32_t g_logged = 0;

uint32_t u32_at(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// u16 len | u8 type | u32 key | u32 owner | ... | +0x18 variant; one or more records.
void on_load(const uint8_t* p, size_t n) {
    for (size_t at = 0; at + 0x20 <= n;) {
        uint16_t len;
        std::memcpy(&len, p + at, 2);
        if (len < 0x1E || at + 2 + len > n) break;
        const uint8_t type = p[at + 2];
        const uint32_t key = u32_at(p + at + 3), owner = u32_at(p + at + 7), variant = u32_at(p + at + 0x18);
        at += 2 + static_cast<size_t>(len);
        // Persons and named characters only (never vehicles, animals or objects).
        if ((type != 3 && type != 4) || owner != 0 || !keys::is_game_world_key(key) ||
            !enemy_load::is_excluded_variant(variant)) {
            continue;
        }
        std::lock_guard lock(g_m);
        if (g_specials.size() > 512) g_specials.clear();
        g_specials[key] = Special{variant};
    }
}

}  // namespace

void boss_link_observe_s2c(const uint8_t* packet, size_t size) {
    if (size < 5 + 4) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    const uint8_t* p = packet + 5;
    const size_t n = size - 5;
    if (op == kOpActorLoadDataAck) return on_load(p, n);
    const uint64_t now = GetTickCount64();
    switch (op) {
        case kOpRemoveActorAck: {
            std::lock_guard lock(g_m);
            for (size_t i = 6; i + 4 <= n; i += 4) g_specials.erase(u32_at(p + i));
            return;
        }
        case kOpVaryHPAck: {
            if (n < 0x20 || u32_at(p + 4) != kStatHP) return;
            std::lock_guard lock(g_m);
            const auto it = g_specials.find(u32_at(p));
            if (it == g_specials.end()) return;
            std::memcpy(&it->second.hp, p + 8, 8);
            std::memcpy(&it->second.hp_max, p + 0x18, 8);
            it->second.dead = it->second.hp <= 0;
            return;
        }
        case kOpNotifyHandleDeadAck: {
            std::lock_guard lock(g_m);
            if (const auto it = g_specials.find(u32_at(p)); it != g_specials.end()) it->second.dead = true;
            return;
        }
        case kOpAttackTargetAck: {
            if (n < 8) return;
            const uint32_t target = u32_at(p), attacker = u32_at(p + 4), own = capture_own_player_key();
            if (!own || (target != own && attacker != own)) return;
            std::lock_guard lock(g_m);
            if (const auto it = g_specials.find(target == own ? attacker : target); it != g_specials.end()) {
                it->second.fought_ms = now;
                if (target == own) it->second.at_us = true;
            }
            return;
        }
        case kOpOnPostBuffDamagedAck: {
            const uint32_t own = capture_own_player_key();
            if (n < 0x10 || !own || u32_at(p + 4) != own) return;
            const uint32_t key = u32_at(p);
            const int64_t damage = u32_at(p + 0x0C);
            std::lock_guard lock(g_m);
            const auto it = g_specials.find(key);
            if (it == g_specials.end() || g_echo.is_echo(key, damage, static_cast<uint32_t>(now))) return;
            it->second.fought_ms = now;
            const uint32_t ppm = boss_share::to_ppm(damage, it->second.hp_max);
            if (ppm && g_damage.size() < 64) g_damage.emplace_back(it->second.variant, ppm);
            return;
        }
        case kOpSetAvoidByCutSceneAck: {
            if (n < 14 || p[0] != 4 || p[13] > 1) return;
            uint64_t stage;
            std::memcpy(&stage, p + 5, 8);
            std::lock_guard lock(g_m);
            if (p[13]) {
                if (g_cutscenes.size() < 32) g_cutscenes[stage] = now;
            } else if (const auto c = g_cutscenes.find(stage); c != g_cutscenes.end()) {
                // Nobody strikes during it: the fight it interrupted goes on.
                for (auto& [key, s] : g_specials) {
                    if (s.fought_ms && s.fought_ms + kFightMs >= c->second) s.fought_ms = now;
                }
                g_cutscenes.erase(c);
            }
            if (g_logged++ < 60) log::info("Boss link: cutscene {:X} {}", stage, p[13] ? "starts" : "ends");
            return;
        }
        default: return;
    }
}

void boss_link_observe_c2s(const uint8_t* packet, size_t size) {
    if (size < 5 + 8) return;
    uint16_t op;
    std::memcpy(&op, packet, 2);
    if (op != kOpCurrentTargetChangeReq) return;
    const uint32_t own = capture_own_player_key();
    if (!own || u32_at(packet + 9) != own) return;
    std::lock_guard lock(g_m);
    if (const auto it = g_specials.find(u32_at(packet + 5)); it != g_specials.end()) {
        it->second.at_us = true;
        it->second.fought_ms = GetTickCount64();
    }
}

std::optional<BossFight> boss_link_fight() {
    const uint64_t now = GetTickCount64();
    std::lock_guard lock(g_m);
    uint64_t since = now;  // the first cutscene playing: a fight it interrupted is still on
    for (const auto& [stage, at] : g_cutscenes) since = std::min(since, at);
    const std::pair<const uint32_t, Special>* best = nullptr;
    for (const auto& s : g_specials) {
        const Special& v = s.second;
        if (v.dead || !v.at_us || v.hp <= 0 || v.hp_max <= 0 || !v.fought_ms || v.fought_ms + kFightMs <= since) continue;
        if (!best || v.fought_ms > best->second.fought_ms) best = &s;
    }
    if (!best) return std::nullopt;
    return BossFight{best->first, best->second.variant, best->second.hp, best->second.hp_max};
}

bool boss_link_cutscene() {
    const uint64_t now = GetTickCount64();
    std::lock_guard lock(g_m);
    std::erase_if(g_cutscenes, [&](const auto& c) { return now - c.second >= kCutsceneMaxMs; });
    return !g_cutscenes.empty();
}

std::vector<std::pair<uint32_t, uint32_t>> boss_link_take_damage() {
    std::lock_guard lock(g_m);
    return std::exchange(g_damage, {});
}

bool boss_link_apply(uint32_t key, int32_t hp) {
    if (hp <= 0) return false;
    {
        std::lock_guard lock(g_m);
        const auto it = g_specials.find(key);
        if (it == g_specials.end() || it->second.dead || it->second.hp <= int64_t{hp} * 1000) return false;
        it->second.hp -= int64_t{hp} * 1000;  // until the game says so itself, so two steps never add up past the floor
        g_echo.injected(key, int64_t{hp} * 1000, static_cast<uint32_t>(GetTickCount64()));
    }
    std::vector<uint8_t> pkt(5 + 15, 0);
    const uint16_t len = 15;
    const int32_t delta = -hp;
    std::memcpy(pkt.data(), &kOpVaryStatCheatReq, 2);
    std::memcpy(pkt.data() + 3, &len, 2);
    std::memcpy(pkt.data() + 5, &key, 4);
    std::memcpy(pkt.data() + 9, &kStatHP, 4);
    std::memcpy(pkt.data() + 14, &delta, 4);
    return sniffer_inject_c2s(std::move(pkt));
}

}  // namespace cdmp::net
