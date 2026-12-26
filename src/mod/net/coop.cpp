#include "mod/net/coop.h"
#include "mod/net/loop_timing.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <vector>

#include "common/clock.h"
#include "common/copy_retry.h"
#include "common/equip_state.h"
#include "common/quick_chat.h"
#include "mod/game/actor_lookup.h"
#include "mod/render/hud.h"
#include "mod/game/offsets.h"
#include "mod/log.h"
#include "mod/plugin_api.h"
#include "mod/save_backup_task.h"
#include "mod/net/enemy_relay.h"
#include "mod/net/loot_twin.h"
#include "mod/net/menu_pause.h"
#include "mod/net/voice_chat.h"
#include "mod/net/guest_hits.h"
#include "mod/net/local_capture.h"
#include "mod/net/native_suppress.h"
#include "mod/net/player_hits.h"
#include "mod/net/puppet_minimap.h"
#include "mod/net/boss_link.h"
#include "mod/net/quest_link.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/time_sync.h"
#include "mod/net/troc_sniffer.h"

namespace cdmp::net {
namespace {

std::atomic<bool> g_ready{false};
constexpr size_t kMaxOutbox = 4096;            // ~1 s of events; more means the link is stuck
constexpr uint32_t kRespawnAfterRemoveMs = 1500;  // let the old copy fade out first
constexpr uint32_t kInWorldGraceMs = 500;        // a missing position read shorter than this is ignored
constexpr size_t kMaxReliableBacklog = 512;      // fragments (~560 KB) before enemy messages wait
constexpr uint32_t kRemoteSilenceMs = 8000;       // other player gone or loading
// A load often captures two template sets within ~100 ms; announce only the
// one that stays.
constexpr uint32_t kAnnounceSettleMs = 600;

// Applies an OtherEquipItemAck payload (04 | key | serial | n x {item, slot})
// on top of the gear a SpawnInfo carries, so a later (re)load shows it. The
// summary keeps the removals a freshly loaded copy needs (equip_state.h).
}  // namespace

void merge_equip(proto::SpawnInfo& info, const std::vector<uint8_t>& change) {
    if (!EquipState::plausible(change.data(), change.size())) return;
    EquipState state;
    if (!info.equip.empty()) state.apply(info.equip);
    state.apply(change);
    info.equip = state.snapshot(info.player_key);
}

bool coop_ready() { return g_ready; }

namespace {

bool relay_is_reliable(const proto::GameEvent& ev) {
    if (ev.payload.size() < 2) return false;
    uint16_t op = 0;
    std::memcpy(&op, ev.payload.data(), 2);
    for (const auto& r : game::build_4090::kRelayedAcks) {
        if (r.op == op) return r.reliable;
    }
    return false;
}

}  // namespace

void coop_set_ready() { g_ready = true; }

namespace {
std::mutex g_local_mods_mu;
std::vector<mod_list::Entry> g_local_mods;
bool g_local_mods_set = false;
}  // namespace

void coop_set_local_mods(std::vector<mod_list::Entry> mods) {
    std::lock_guard lock(g_local_mods_mu);
    g_local_mods = std::move(mods);
    g_local_mods_set = true;
}

CoopLink::CoopLink(ClientSession& session, uint32_t delay_ms, float offset_m, bool map_pin)
    : session_(session),
      delay_ms_(delay_ms),
      delay_cap_(delay_ms),
      delay_(delay_ms, delay_ms),
      offset_m_(offset_m),
      map_pin_(map_pin) {
    puppet_set_offset(offset_m_);
    session_.set_game_handlers(
        [this](const proto::GameEvent& ev, uint32_t now) { on_event(ev, now); },
        [this](const ReliableChannel::Message& m, uint32_t now) { on_reliable(m, now); });
    // Full outbox (the network loop stalls a few seconds while our world
    // loads: Freelance 11-29 dropped 9529 in one burst, karna 11-28 15831):
    // movement and actions that old are worthless, but equipment and the
    // reliable relay messages must arrive, so those get room of their own.
    capture_set_sink([this](const proto::GameEvent& ev) {
        const bool must_arrive = ev.kind == proto::EventKind::Equip ||
                                 (ev.kind == proto::EventKind::Relay && relay_is_reliable(ev));
        std::lock_guard lock(outbox_mutex_);
        if (outbox_.size() >= (must_arrive ? 2 * kMaxOutbox : kMaxOutbox)) {
            ++outbox_dropped_;
            if (must_arrive) ++outbox_dropped_reliable_;
            return;
        }
        outbox_.push_back(ev);
    });
    log::info("Co-op: enabled (playout delay up to {} ms)", delay_ms_);
}

CoopLink::~CoopLink() {
    suppress_stop(/*restore=*/true);
    capture_set_sink({});
    session_.set_game_handlers({}, {});
    if (pin_owner_) puppet_map_pin(pin_owner_, std::nullopt);
    puppet_remove();
}

void CoopLink::update(const std::optional<proto::Vec3>& local_pos, const proto::Quat& local_rot,
                      uint32_t now_ms) {
    const bool connected = session_.state() == ClientSession::State::Connected;
    // Debounced: the position read fails for 50-120 ms now and then
    // (pendiente-robustez.md: 117 flickers in the logs).
    if (local_pos) local_seen_ms_ = now_ms ? now_ms : 1;
    local_in_world_ = local_pos.has_value() || (local_seen_ms_ && now_ms - local_seen_ms_ < kInWorldGraceMs);
    capture_note_in_world(local_in_world_);
    if (local_in_world_ && !held_enemy_spawns_.empty()) {
        log::info("Co-op: back in the world: loading {} held enemy copies", held_enemy_spawns_.size());
        while (!held_enemy_spawns_.empty()) {
            enemy_on_spawn(held_enemy_spawns_.front());
            held_enemy_spawns_.pop_front();
        }
    }
    // The other player's loading screens (peer_loading.h): any datagram of
    // theirs is traffic; the session timeout follows what they told us.
    if (session_.stats().received != last_received_) {
        last_received_ = session_.stats().received;
        peer_load_.on_traffic(now_ms);
    }
    if (const uint32_t timeout = peer_load_.timeout_ms(now_ms); timeout != timeout_set_) {
        session_.set_timeout_ms(timeout);
        if (timeout_set_) {
            log::info("Co-op: session timeout {} s{}", timeout / 1000,
                      timeout > timeout_set_ ? " while the other player loads" : " again");
        }
        timeout_set_ = timeout;
    }
    if (was_connected_ && !connected) {
        log::info("Co-op: link lost; removing the other player");
        forget_partner(now_ms);
        if (mods_noticed_) render::hud_notice(render::NoticeSlot::Mods, "", false);
        if (quest_told_) render::hud_notice(render::NoticeSlot::Chat, "", false);
        mods_sent_ = mods_noticed_ = false;
        // The quest steps under way stay for a while: the same player is often back in seconds.
        quest_hello_sent_ = quest_partner_ = quest_told_ = false;
        quests_out_.link_lost();
        quest_lost_ms_ = now_ms;
        reset_boss();
    }
    if (!was_connected_ && connected) {
        // Before anything of the other player's reaches our game.
        if (save_backup_) save_backup_start_once();
        loading_sent_ = false;      // a loading screen right now is announced again
        announced_generation_ = 0;  // a (new) partner needs our spawn data
        log::info("Co-op: connected to '{}'", session_.peer_name());
    }
    was_connected_ = connected;
    if (connected && (session_.peer_name() != partner_ || session_.epoch() != epoch_)) {
        // Someone else is on the other side now (joined, left, replaced, or
        // restarted their game): drop the old character and introduce
        // ourselves to the new one.
        if (!partner_.empty()) {
            log::info("Co-op: other side changed from '{}' to '{}'", partner_, session_.peer_name());
            forget_partner(now_ms);
        }
        ordered_out_ = 0;  // the new partner's channel starts from scratch
        mods_sent_ = mods_noticed_ = false;  // a new partner gets our mod list and we compare theirs
        // Nor do another partner's quest steps count for the new one, or anybody's word that they share.
        quest_hello_sent_ = quest_partner_ = quest_told_ = false;
        if (session_.peer_name() == quest_name_ && (!quest_lost_ms_ || now_ms - quest_lost_ms_ < kQuestKeepMs)) {
            quests_out_.link_lost();
        } else {
            quests_in_.clear();
            quests_out_.clear();
        }
        quest_name_ = session_.peer_name();
        quest_lost_ms_ = 0;
        reset_boss();
        partner_ = session_.peer_name();
        // Our own copy through cdmp_peer stands where we stand and keeps
        // pushing us (it has collision): walk it beside us instead.
        const bool echo = partner_.rfind("cdmp_peer", 0) == 0;
        puppet_set_offset(echo && offset_m_ == 0.0f ? kEchoOffset : offset_m_);
        epoch_ = session_.epoch();
        announced_generation_ = 0;
    }
    if (!connected) partner_.clear();
    delay_ms_ = delay_.update(now_ms);
    update_map_pin(connected, now_ms);
    update_quick_chat(connected, now_ms);
    update_revive(connected, now_ms);
    menu_pause_set_active(connected);
    update_quests(connected && g_ready, now_ms);
    update_boss(connected && g_ready, now_ms);
    if (connected && !mods_sent_) {
        std::vector<mod_list::Entry> mods;
        bool have = false;
        {
            std::lock_guard lock(g_local_mods_mu);
            mods = g_local_mods;
            have = g_local_mods_set;
        }
        if (have && session_.send_reliable(proto::RelKind::Mods, mod_list::encode(mods), now_ms)) {
            mods_sent_ = true;
            log::info("Mods: told '{}' our {} other mod(s)", partner_, mods.size());
        }
    }
    // Plugins (include/cdmp_plugin.h): their events and messages, on this thread. Their messages wait while
    // the reliable channel is half full, so enemy and game traffic always has room.
    plugin_api::tick({connected, session_.role() == ClientSession::Role::Responder, local_in_world_, partner_, epoch_},
                     now_ms, [&](std::vector<uint8_t> b) {
                         return session_.reliable_pending() < kMaxReliableBacklog / 2 &&
                                session_.send_reliable(proto::RelKind::Plugin, b, now_ms);
                     });

    // Our own events go out first: the enemy work below can take 100+ ms with
    // many copies, and everything collected before it waited that long (the
    // guest saw us ~200 ms late, lag-invitado-7oct.md); then again at the end.
    const auto send_out = [&] {
        std::vector<proto::GameEvent> out;
        {
            std::lock_guard lock(outbox_mutex_);
            out.swap(outbox_);
        }
        if (tee_ && g_ready) {
            for (const auto& ev : out) tee_(ev, now_ms);
        }
        if (!connected || !g_ready) return;  // not linked: what was collected is dropped
        for (auto& ev : out) {
            const bool equip = ev.kind == proto::EventKind::Equip;
            if (equip || (ev.kind == proto::EventKind::Relay && relay_is_reliable(ev))) {
                // Must not get lost, and must stay in order: u32 sequence first.
                std::vector<uint8_t> b(4 + ev.payload.size());
                const uint32_t seq = ordered_out_++;
                std::memcpy(b.data(), &seq, 4);
                std::memcpy(b.data() + 4, ev.payload.data(), ev.payload.size());
                session_.send_reliable(equip ? proto::RelKind::Equip : proto::RelKind::Relay, b, now_ms);
            } else {
                session_.send_event(std::move(ev), now_ms);
            }
        }
    };
    send_out();
    loop_timing::mark(loop_timing::CoopFirst);
    const auto work_from = std::chrono::steady_clock::now();
    enemy_set_linked(connected && g_ready);
    update_enemy_zone(connected && g_ready, local_pos, now_ms);
    if (!connected || !g_ready) return;
    // Our loading screens, so the other side waits longer for us (peer_loading.h).
    const bool loading = sniffer_world_loading();
    if (loading != loading_sent_ &&
        session_.send_reliable(proto::RelKind::Loading, PeerLoadWatch::encode(loading), now_ms)) {
        loading_sent_ = loading;
        log::info("Co-op: told the other player our loading screen {}", loading ? "started" : "ended");
    }
    enemy_tick();
    loot_tick();
    // Enemy messages wait in the relay while the reliable channel is backed up
    // (a slow link with many enemies), rather than being refused by it.
    while (session_.reliable_pending() < kMaxReliableBacklog) {
        auto m = enemy_take_outgoing();
        if (!m) break;
        if (!session_.send_reliable(m->first, m->second, now_ms)) {
            log::warn("Co-op: an enemy message ({} bytes) did not fit in the reliable channel", m->second.size());
        }
    }
    for (auto& ev : enemy_host_tick()) session_.send_event(std::move(ev), now_ms);
    for (auto& ev : hits_take_events()) session_.send_event(std::move(ev), now_ms);
    for (auto& ev : guest_hits_take_events()) session_.send_event(std::move(ev), now_ms);
    if (local_in_world_) {
        if (auto ev = time_sync_tick(now_ms)) {
            if (tee_) tee_(*ev, now_ms);
            session_.send_event(std::move(*ev), now_ms);
        }
    }
    send_out();  // what came in meanwhile
    loop_timing::mark(loop_timing::Enemies);
    {
        // The enemy work's share of a loop (analisis-ia2/P3 §5), every 10 s.
        static std::vector<int64_t> spent;
        static uint32_t spent_at = 0;
        spent.push_back(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                              work_from)
                            .count());
        if (now_ms - spent_at >= 10000) {
            spent_at = now_ms;
            std::sort(spent.begin(), spent.end());
            log::info("Timing: network loop's enemy/zone work, 10 s: {} loops | p50 {:.1f} p95 {:.1f} max {:.1f} ms",
                      spent.size(), spent[spent.size() / 2] / 1000.0, spent[spent.size() * 95 / 100] / 1000.0,
                      spent.back() / 1000.0);
            spent.clear();
        }
    }

    // Silence from the other player: hide their character until they're back.
    if (session_.stats().remote_states != last_remote_states_) {
        last_remote_states_ = session_.stats().remote_states;
        last_remote_ms_ = now_ms;
        if (const auto& rs = session_.remote_state()) puppet_note_remote_position(rs->pos);
        if (const auto& rs = session_.remote_state();
            rs && delay_.observe_position(rs->pos.x, rs->pos.y, rs->pos.z) && delay_.teleports() <= 50) {
            log::info("Co-op: the other player teleported; playout delay snaps to {} ms", delay_.target());
        }
    }
    if (puppet_spawned() && now_ms - last_remote_ms_ > kRemoteSilenceMs) {
        log::info("Co-op: nothing from the other player for {} s; removing their character",
                  kRemoteSilenceMs / 1000);
        remove_puppet(now_ms);
        remote_generation_ = 0;
        remote_silent_ = true;
    }
    if (remote_silent_ && now_ms - last_remote_ms_ < 1000 && last_spawn_ && !remote_spawn_) {
        remote_silent_ = false;
        remote_spawn_ = last_spawn_;
        if (const auto& rs = session_.remote_state()) remote_spawn_->pos = rs->pos;
        log::info("Co-op: the other player is back; reloading their character");
    }

    // Their moves come but their character never did: some saves send no character load in
    // the world, so their game has nothing to send us (live logs 12-12..12-13: BLYAT got 7000
    // of Electro's moves in 14 min and never saw them; Gaming, vince, Azero273 the same). Only
    // they can fix it (a save loaded again from the menu sends one): say so on this side too.
    if (last_spawn_) {
        moves_no_spawn_since_ms_ = 0;
        if (no_spawn_notice_) {
            no_spawn_notice_ = false;
            if (!copy_notice_) render::hud_notice(render::NoticeSlot::Character, "", false);
            log::info("Co-op: the other player's character came");
        }
    } else if (last_remote_states_ && now_ms - last_remote_ms_ < 2000) {
        constexpr uint32_t kNoSpawnNoticeMs = 30000;
        if (!moves_no_spawn_since_ms_) {
            moves_no_spawn_since_ms_ = now_ms;
        } else if (!no_spawn_notice_ && now_ms - moves_no_spawn_since_ms_ >= kNoSpawnNoticeMs) {
            no_spawn_notice_ = true;
            log::warn("Co-op: the other player's moves have come for {} s but their character never did "
                      "(their game sent no character load); told them on screen to load their save again",
                      kNoSpawnNoticeMs / 1000);
            render::hud_notice(render::NoticeSlot::Character,
                               "the other player's game hasn't sent their character, so you can't see them - ask "
                               "them to load their save again (menu > Load)",
                               true);
        }
    }

    // The sender dismounted: the copy would stay stuck; reload it where they are.
    puppet_horse_give_up();   // 0.5.112
    // 0.5.158: a request that comes while the copy still loads waits (copy_gate.h), and then goes to where they are.
    if ((!puppet_spawned() || puppet_settled()) && puppet_take_reload_request() && puppet_spawned() && last_spawn_ &&
        !remote_spawn_) {
        // Never at the map origin (0.5.34 did it from a relative Move: Ash 12-05 22:00:04,
        // their game ended 20 s later): the jump target, else their state position, else
        // no reload at all.
        auto at_origin = [](const proto::Vec3& p) { return std::fabs(p.x) < 100.0f && std::fabs(p.z) < 100.0f; };
        std::optional<proto::Vec3> to = puppet_take_reload_at();
        if (!to || at_origin(*to)) {
            to.reset();
            if (const auto& rs = session_.remote_state(); rs && !at_origin(rs->pos)) to = rs->pos;
        }
        if (to) {
            remove_puppet(now_ms);
            remote_spawn_ = last_spawn_;
            remote_spawn_->pos = *to;
        } else {
            log::info("Co-op: reload skipped: their position reads as the map origin");
        }
    }

    // Vanished copy (loading screen, area change): load it again.
    constexpr uint32_t kSpawnGraceMs = 8000, kMissingMs = 3000;
    // While the world loads our injections wait: the copy is not missing, its
    // load is held (a second load of the same keys would follow it).
    if (loading && puppet_spawned()) {
        spawned_at_ms_ = now_ms;
        missing_since_ms_ = 0;
    }
    if (!loading && puppet_spawned() && local_pos && now_ms - spawned_at_ms_ > kSpawnGraceMs) {
        if (puppet_position()) {
            missing_since_ms_ = 0;
            if (!copy_seen_) {
                copy_seen_ = true;
                if (copy_failures_ >= copy_retry::kNoticeAt) {
                    log::info("Co-op: the other player's character loaded after {} failed loads", copy_failures_);
                }
                if (copy_notice_) {
                    render::hud_notice(render::NoticeSlot::Character, "", false);
                    copy_notice_ = false;
                }
                copy_failures_ = 0;
            }
        } else if (!missing_since_ms_) {
            missing_since_ms_ = now_ms;
        } else if (now_ms - missing_since_ms_ > kMissingMs && last_spawn_ && !remote_spawn_) {
            log::info("Co-op: the other player's character is gone from our world (loading screen?); "
                      "loading it again");
            puppet_forget();
            remote_spawn_ = last_spawn_;
            if (const auto& rs = session_.remote_state()) remote_spawn_->pos = rs->pos;
            missing_since_ms_ = 0;
            // Never seen since this load: the game threw the load away (live logs 12-09..12-12:
            // "Actor unpackInformation failed", every 11 s for a whole session). Wait longer.
            copy_failures_ = copy_seen_ ? 0 : copy_failures_ + 1;
            if (const uint32_t wait = copy_retry::wait_ms(copy_failures_)) {
                copy_wait_until_ms_ = now_ms + wait;
                log::info("Co-op: their character never appeared in {} loads in a row (the game did not "
                          "accept it); next load in {} s",
                          copy_failures_, wait / 1000);
            }
            if (copy_failures_ == copy_retry::kNoticeAt && !copy_diag_done_ && last_spawn_) {
                copy_diag_done_ = true;
                puppet_log_key_context(*last_spawn_);
            }
            if (copy_failures_ == copy_retry::kNoticeAt && !copy_notice_) {
                copy_notice_ = true;
                render::hud_notice(render::NoticeSlot::Character,
                                   "the other player's character doesn't load in your game (often gear or DLC "
                                   "content your game doesn't have) - their marker still shows where they are; "
                                   "CDMP keeps trying",
                                   true);
            }
        }
    }

    // Announce ourselves (again after every new load: equipment may differ).
    const uint32_t gen = capture_template_generation();
    if (gen != seen_generation_) {
        seen_generation_ = gen;
        seen_generation_ms_ = now_ms;
    }
    // Our horse came after that (called later, live test 6 Oct: the other
    // player saw us ride on nothing): announce again, with it.
    const uint32_t horse = capture_horse_present();
    const bool horse_new = horse && horse != announced_horse_ && gen == announced_generation_;
    if (local_pos && gen != 0 && (gen != announced_generation_ || horse_new) &&
        now_ms - seen_generation_ms_ >= kAnnounceSettleMs) {
        if (auto info = capture_spawn_info(*local_pos, local_rot)) {
            const auto bytes = proto::encode_spawn(*info);
            if (session_.send_reliable(proto::RelKind::Spawn, bytes, now_ms)) {
                if (horse_new) log::info("Co-op: our horse 0x{:08X} is here now; sending our character again", horse);
                announced_generation_ = gen;
                // Never again for this horse, even if it was not in the world by now.
                announced_horse_ = horse_new ? horse : info->horse_key;
                last_spawn_sent_ = info->generation;
                log::info("Co-op: sent our character ({} bytes, spawn {})", bytes.size(),
                          info->generation);
                // 0.5.52: and our current action right behind it, so the copy never stands with none
                if (tee_) {  // a room of three: not to the other friend, who would see it played again
                    if (auto a = capture_own_last_action(); !a.empty()) {
                        session_.send_event({proto::EventKind::StartAction, std::move(a)}, now_ms);
                    }
                } else if (capture_resend_last_action()) {
                    log::info("Co-op: sent our current action with it");
                }
            }
        }
    }

    // Load the other player once we are in the world ourselves.
    if (remote_spawn_ && local_pos && !loading && deadline_reached(now_ms, spawn_not_before_ms_) &&
        deadline_reached(now_ms, copy_wait_until_ms_) && (puppet_spawned() ? puppet_settled() : puppet_may_load())) {
        if (puppet_spawned()) {
            remove_puppet(now_ms);
            return;
        }
        if (puppet_spawn(*remote_spawn_)) {
            spawned_at_ms_ = now_ms;
            missing_since_ms_ = 0;
            copy_seen_ = false;
            remote_generation_ = remote_spawn_->generation;
            log::info("Co-op: the other player is in our world (spawn {})", remote_generation_);
        }
        remote_spawn_.reset();
    }
}

namespace {
bool game_window_in_front() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}
constexpr uint32_t kPingShowMs = 60000;
}  // namespace

void CoopLink::update_quick_chat(bool connected, uint32_t now_ms) {
    if (ping_owner_ && (now_ms - ping_ms_ > kPingShowMs || !connected)) {
        puppet_ping_pin(ping_owner_, std::nullopt);
        ping_owner_ = 0;
    }
    if (!connected && race_.on) race_.on = false;
    if (!quick_chat_) return;
    update_race(now_ms);
    update_minigames(connected, now_ms);
    // Ctrl+1..4 = kMessages, Ctrl+5 = ping our spot, Ctrl+6 = race to the last ping, Ctrl+7/8/9/0 =
    // minigames.h. Edges only; only while the game is in front (GetAsyncKeyState sees keys pressed in
    // any window).
    uint32_t down = 0;
    if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) && game_window_in_front()) {
        for (int i = 0; i < 9; ++i) {
            if (GetAsyncKeyState('1' + i) & 0x8000) down |= 1u << i;
        }
        if (GetAsyncKeyState('0') & 0x8000) down |= 1u << 9;
        if (GetAsyncKeyState(VK_OEM_MINUS) & 0x8000) down |= 1u << 10;  // Ctrl+- duel
        if (GetAsyncKeyState(VK_OEM_PLUS) & 0x8000) down |= 1u << 11;   // Ctrl+= fishing contest
    }
    const uint32_t pressed = down & ~chat_keys_down_;
    chat_keys_down_ = down;
    if (!pressed || !connected || now_ms - chat_sent_ms_ < 750) return;
    if (minigame_keys(pressed, now_ms)) {
        chat_sent_ms_ = now_ms;
        return;
    }
    quick_chat::Msg m;
    std::string mine;
    const std::string their = partner_.empty() ? std::string("their") : partner_ + "'s";
    if (pressed & 0x20) {
        if (!last_ping_ms_ || now_ms - last_ping_ms_ > 10 * 60 * 1000) {
            render::hud_notice(render::NoticeSlot::Chat, "Race: ping a spot first (Ctrl+5), then Ctrl+6", true, 5000, true);
            return;
        }
        const uint32_t own = capture_own_player_key();
        const auto at = own ? game::actor_world_position(own) : std::nullopt;
        const auto& rs = session_.remote_state();
        const bool we_close = at && quick_chat::race_pin_too_close(last_ping_, *at);
        const bool they_close = rs && quick_chat::race_pin_too_close(last_ping_, rs->pos);
        if (we_close || they_close) {
            const std::string who = we_close && they_close ? std::string("you are both")
                                    : we_close             ? std::string("you are")
                                    : partner_.empty()     ? std::string("the other player is")
                                                           : partner_ + " is";
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Race: {} at the pin. Both move at least {:.0f} m away from it, then Ctrl+6",
                                           who, quick_chat::kRaceMinStartM),
                               true, 6000, true);
            log::info("Co-op: race not started: {} within {:.0f} m of the pin", who, quick_chat::kRaceMinStartM);
            return;
        }
        m.kind = quick_chat::Kind::RaceStart;
        m.pos = last_ping_;
        mine = "You started a race to the pin";
    } else if (pressed & 0x10) {
        const uint32_t own = capture_own_player_key();
        const auto at = own ? game::actor_world_position(own) : std::nullopt;
        if (!at) return;
        m.kind = quick_chat::Kind::Ping;
        m.pos = *at;
        mine = "You pinged your spot on " + their + " map";
    } else {
        for (uint8_t i = 0; i < quick_chat::kMessageCount; ++i) {
            if (pressed & (1u << i)) { m.id = i; break; }
        }
        mine = std::string("You: ") + quick_chat::kMessages[m.id];
    }
    if (!session_.send_reliable(proto::RelKind::Chat, quick_chat::encode(m), now_ms)) return;
    chat_sent_ms_ = now_ms;
    if (m.kind == quick_chat::Kind::Ping) {
        last_ping_ = m.pos;
        last_ping_ms_ = now_ms;
    }
    if (m.kind == quick_chat::Kind::RaceStart) {
        race_.start(m.pos, now_ms);
        race_count_shown_ = -1;
    } else {
        render::hud_notice(render::NoticeSlot::Chat, mine, false, 6000, true);
    }
    log::info("Co-op: quick chat sent: {}", mine);
}

// ---- Minigames (minigames.h) ----------------------------------------------------------------

bool CoopLink::send_game(const minigames::Msg& m, uint32_t now_ms) {
    return session_.send_reliable(proto::RelKind::Game, minigames::encode(m), now_ms);
}

std::string CoopLink::partner_or(const char* fallback) const {
    return partner_.empty() ? std::string(fallback) : partner_;
}

// Ctrl+7..0, and Ctrl+1..3 while a rock-paper-scissors round waits for our pick. True = handled.
bool CoopLink::minigame_keys(uint32_t pressed, uint32_t now_ms) {
    using minigames::Type;
    const uint32_t seq = now_ms | 1u;
    const std::string who = partner_or("the other player");
    if (rps_.open && !rps_.mine && (pressed & 0x7)) {
        const uint8_t p = (pressed & 1) ? 1 : (pressed & 2) ? 2 : 3;
        rps_.pick(p);
        send_game({Type::RpsPick, p, rps_.seq, 0, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("You picked {}. Waiting for {}...", minigames::rps_name(p), who), false, 4000,
                           true);
        return true;
    }
    if (pressed & 0x40) {  // Ctrl+7
        rps_.start(seq, now_ms);
        send_game({Type::RpsStart, 0, seq, 0, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat, "Rock-paper-scissors! Ctrl+1 Rock, Ctrl+2 Paper, Ctrl+3 Scissors",
                           false, 6000, true);
        log::info("Co-op: game: we started rock-paper-scissors");
        return true;
    }
    if (pressed & 0x80) {  // Ctrl+8
        if (hunt_.on) {
            render::hud_notice(render::NoticeSlot::Chat, "A hunting contest is already on (Ctrl+0 calls it off)", true,
                               4000, true);
            return true;
        }
        hunt_.start(seq, now_ms, minigames::kHuntSeconds, capture_kills().ours);
        hunt_credit_ = 0;
        hunt_shown_ms_ = now_ms;
        send_game({Type::HuntStart, 0, seq, minigames::kHuntSeconds, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("Hunting contest: most kills in {} minutes wins. GO!", minigames::kHuntSeconds / 60),
                           false, 6000, true);
        log::info("Co-op: game: we started a hunting contest");
        return true;
    }
    if (pressed & 0x100) {  // Ctrl+9: we seek
        hide_.start(seq, true, now_ms);
        hide_shown_ms_ = 0;
        send_game({Type::HideStart, 0, seq, 0, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("Hide and seek: you seek. {} hides for 30 s: close your eyes!", who), false,
                           6000, true);
        log::info("Co-op: game: we started hide and seek (we seek)");
        return true;
    }
    if (pressed & 0x400) {  // Ctrl+-: duel
        if (duel_.on()) {
            render::hud_notice(render::NoticeSlot::Chat, "A duel is already on (Ctrl+0 calls it off)", true, 4000, true);
            return true;
        }
        duel_.start(seq, now_ms);
        duel_begin();
        send_game({Type::DuelStart, 0, seq, 0, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("Duel with {}! Best of 3, nobody dies. Round 1 in 3...", who), false, 4000, true);
        log::info("Co-op: game: we started a duel");
        return true;
    }
    if (pressed & 0x800) {  // Ctrl+=: fishing contest
        if (fish_.on) {
            render::hud_notice(render::NoticeSlot::Chat, "A fishing contest is already on (Ctrl+0 calls it off)", true,
                               4000, true);
            return true;
        }
        fish_.start(seq, now_ms, minigames::kFishSeconds, capture_fish().points);
        fish_shown_ms_ = now_ms;
        send_game({Type::FishStart, 0, seq, minigames::kFishSeconds, 0.0f}, now_ms);
        render::hud_notice(render::NoticeSlot::Chat,
                           "Fishing contest: 6 minutes, keep your fish! River 1, sea 2, legendary 5 points. GO!", false,
                           6000, true);
        log::info("Co-op: game: we started a fishing contest");
        return true;
    }
    if (pressed & 0x200) {  // Ctrl+0
        if (duel_.on()) {
            send_game({Type::Cancel, 0, duel_.seq, 0, 0.0f}, now_ms);
            end_minigame(duel_.seq, "You called the duel off");
            return true;
        }
        const uint32_t s = hide_.on ? hide_.seq : hunt_.on ? hunt_.seq : fish_.on ? fish_.seq : 0;
        if (!s) return true;
        send_game({Type::Cancel, 0, s, 0, 0.0f}, now_ms);
        end_minigame(s, "You called the game off");
        return true;
    }
    return false;
}

void CoopLink::duel_begin() {
    hits_set_duel(true);
    guest_hits_set_duel(false);  // blows count from "Fight!"
}

void CoopLink::duel_heal() {
    // Back to the round's starting HP (the generic stat path; never past max).
    if (duel_start_hp_ > 0) {
        const int64_t now_hp = std::min(duel_shadow_hp_, hits_own_hp() > 0 ? hits_own_hp() : duel_shadow_hp_);
        if (duel_start_hp_ > now_hp) hits_vary_own_hp(duel_start_hp_ - now_hp);
    }
    duel_shadow_hp_ = duel_start_hp_;
}

void CoopLink::duel_finish() {
    if (duel_.phase == minigames::Duel::Phase::Fight) duel_heal();
    duel_.phase = minigames::Duel::Phase::Off;
    guest_hits_set_duel(false);
    hits_set_duel(false);
    duel_start_hp_ = 0;
}

void CoopLink::end_minigame(uint32_t seq, const std::string& line) {
    bool ended = false;
    if (hide_.on && hide_.seq == seq) hide_.on = false, ended = true;
    if (hunt_.on && hunt_.seq == seq) hunt_.on = false, ended = true;
    if (fish_.on && fish_.seq == seq) fish_.on = false, ended = true;
    if (duel_.on() && duel_.seq == seq) duel_finish(), ended = true;
    if (!ended) return;
    puppet_marks_set_hidden(false);
    render::hud_notice(render::NoticeSlot::Chat, line, false, 6000, true);
    log::info("Co-op: game: {}", line);
}

void CoopLink::update_minigames(bool connected, uint32_t now_ms) {
    using minigames::Type;
    if (!connected) {
        rps_.open = false;
        hunt_.on = false;
        hide_.on = false;
        fish_.on = false;
        if (duel_.on()) duel_finish();
        puppet_marks_set_hidden(false);
        partner_stamina_pct_ = -1;
        their_reported_ = 0;
        stamina_sent_ = -1;
        return;
    }
    const std::string who = partner_or("The other player");
    // Stamina for their name tag.
    if (const int pct = own_stamina_pct_.load();
        pct >= 0 && minigames::stamina_worth_sending(stamina_sent_, pct, now_ms - stamina_sent_ms_)) {
        if (send_game({Type::Stamina, static_cast<uint8_t>(pct), 1, 0, 0.0f}, now_ms)) {
            stamina_sent_ = pct;
            stamina_sent_ms_ = now_ms;
        }
    }
    if (rps_.timed_out(now_ms)) {
        render::hud_notice(render::NoticeSlot::Chat, "Rock-paper-scissors: time's up, no result", true, 4000, true);
    }
    if (const auto r = rps_.result()) {
        const std::string line =
            std::format("{} vs {}: {}  (score {}-{}{})", minigames::rps_name(rps_.mine), minigames::rps_name(rps_.theirs),
                        *r > 0 ? "YOU WIN!" : *r < 0 ? who + " wins" : "a tie", rps_.wins, rps_.losses,
                        rps_.ties ? std::format(", {} ties", rps_.ties) : std::string());
        render::hud_notice(render::NoticeSlot::Chat, line, false, 8000, true);
        log::info("Co-op: game: rock-paper-scissors: {}", line);
    }
    // Hunting contest: our kills (theirs on our enemies are sent to them as theirs).
    const auto kills = capture_kills();
    // Kill feed: ours go to them (their total); theirs made in our world we see here.
    if (!kills_seeded_) {
        kills_seeded_ = true;
        kills_ours_seen_ = kills.ours;
        kills_theirs_seen_ = kills.theirs_here;
    }
    if (kills.ours != kills_ours_seen_) {
        kills_ours_seen_ = kills.ours;
        send_game({Type::Kill, 0, 1, kills.ours, 0.0f}, now_ms);
    }
    if (const uint32_t n = feed_.take(now_ms); n && !hunt_.on) {
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("{} got {} ({} this session)", who, n == 1 ? std::string("a kill") : std::format("{} kills", n),
                                       feed_.total),
                           false, 3000, false);
    }
    if (kills.theirs_here != kills_theirs_seen_) {
        const uint32_t credit = kills.theirs_here - kills_theirs_seen_;
        kills_theirs_seen_ = kills.theirs_here;
        feed_.add(credit);
        if (hunt_.on && hunt_.seconds_left(now_ms) > 0) {
            send_game({Type::HuntScore, 1, hunt_.seq, credit, 0.0f}, now_ms);  // a = 1: credit for them
        }
    }
    if (hunt_.on) {
        const uint32_t ours = kills.ours + hunt_credit_;
        if (hunt_.on_kills(ours, now_ms)) {
            send_game({Type::HuntScore, 0, hunt_.seq, hunt_.mine, 0.0f}, now_ms);
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Kill! You {} - {} {}  ({} s left)", hunt_.mine, hunt_.theirs, who,
                                           hunt_.seconds_left(now_ms)),
                               false, 4000, true);
        } else if (hunt_.seconds_left(now_ms) > 0 && now_ms - hunt_shown_ms_ >= 30000) {
            hunt_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Hunt: you {} - {} {}  ({} s left)", hunt_.mine, hunt_.theirs, who,
                                           hunt_.seconds_left(now_ms)),
                               false, 4000, true);
        }
        if (const auto r = hunt_.result(now_ms)) {
            const std::string line = std::format("Hunting contest over: you {} - {} {}. {}", hunt_.mine, hunt_.theirs,
                                                 who, *r > 0 ? "YOU WIN!" : *r < 0 ? who + " wins" : "A tie");
            render::hud_notice(render::NoticeSlot::Chat, line, false, 10000, true);
            log::info("Co-op: game: {}", line);
            hunt_credit_ = 0;
        }
    }
    update_duel(now_ms);
    // Fishing contest (a Hunt over fish points).
    if (fish_.on) {
        if (fish_.on_kills(capture_fish().points, now_ms)) {
            send_game({Type::FishScore, 0, fish_.seq, fish_.mine, 0.0f}, now_ms);
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Fish! You {} - {} {}  ({} s left)", fish_.mine, fish_.theirs, who,
                                           fish_.seconds_left(now_ms)),
                               false, 4000, true);
        } else if (fish_.seconds_left(now_ms) > 0 && now_ms - fish_shown_ms_ >= 60000) {
            fish_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Fishing: you {} - {} {} points  ({} s left)", fish_.mine, fish_.theirs,
                                           who, fish_.seconds_left(now_ms)),
                               false, 4000, true);
        }
        if (const auto r = fish_.result(now_ms)) {
            const std::string line = std::format("Fishing contest over: you {} - {} {} points. {}", fish_.mine,
                                                 fish_.theirs, who,
                                                 *r > 0 ? "YOU WIN!" : *r < 0 ? who + " wins" : "A tie");
            render::hud_notice(render::NoticeSlot::Chat, line, false, 10000, true);
            log::info("Co-op: game: {}", line);
        }
    }
    // Hide and seek.
    puppet_marks_set_hidden(hide_.hide_marks(now_ms));
    if (!hide_.on) return;
    const uint32_t own = capture_own_player_key();
    const auto at = own ? game::actor_world_position(own) : std::nullopt;
    float distance = -1.0f;
    if (const auto& rs = session_.remote_state(); rs && at) {
        const float dx = at->x - rs->pos.x, dy = at->y - rs->pos.y, dz = at->z - rs->pos.z;
        distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    const auto phase = hide_.phase(now_ms);
    const uint32_t since = now_ms - hide_.start_ms;
    if (phase == minigames::HideSeek::Phase::Hiding) {
        const uint32_t left = (minigames::kHideMs - since + 999) / 1000;
        if (now_ms - hide_shown_ms_ >= 5000) {
            hide_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               hide_.seeker ? std::format("{} is hiding... {} s", who, left)
                                            : std::format("HIDE! {} comes looking in {} s", who, left),
                               false, 3000, true);
        }
        return;
    }
    if (!hide_.seeking_announced) {
        hide_.seeking_announced = true;
        hide_shown_ms_ = now_ms;
        render::hud_notice(render::NoticeSlot::Chat,
                           hide_.seeker ? std::format("Go find {}! 3 minutes", who)
                                        : std::format("{} is looking for you now. Stay hidden for 3 minutes!", who),
                           false, 5000, true);
    }
    if (hide_.found(distance, now_ms)) {
        const float t = hide_.seek_seconds(now_ms);
        send_game({Type::HideFound, 0, hide_.seq, 0, t}, now_ms);
        end_minigame(hide_.seq, std::format("Found {} in {:.0f} s! YOU WIN!", who, t));
        return;
    }
    if (hide_.timed_out(now_ms)) {
        end_minigame(hide_.seq, hide_.seeker ? std::format("Time's up: {} stayed hidden and wins", who)
                                             : std::string("Time's up: you stayed hidden. YOU WIN!"));
        return;
    }
    if (hide_.seeker && distance >= 0.0f && now_ms - hide_shown_ms_ >= 20000) {
        hide_shown_ms_ = now_ms;
        const char* h = hide_.hint(distance);
        const uint32_t left = (minigames::kHideMs + minigames::kSeekMs - since) / 1000;
        render::hud_notice(render::NoticeSlot::Chat,
                           *h ? std::format("{}! ({} s left)", h, left)
                              : std::format("{:.0f} m away ({} s left)", distance, left),
                           false, 4000, true);
    }
}

void CoopLink::update_duel(uint32_t now_ms) {
    using minigames::Type;
    if (!duel_.on()) return;
    const std::string who = partner_or("The other player");
    const auto step = duel_.tick(now_ms);
    if (step == minigames::Duel::Step::Go) {
        duel_start_hp_ = hits_own_hp();
        duel_shadow_hp_ = duel_start_hp_;
        duel_seen_hp_ = duel_start_hp_;
        guest_hits_set_duel(true);
        render::hud_notice(render::NoticeSlot::Chat, std::format("Round {}: FIGHT!", duel_.round), false, 2500, true);
    } else if (step == minigames::Duel::Step::NextRound) {
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("Round {} in 3...  (you {} - {} {})", duel_.round, duel_.mine, duel_.theirs, who),
                           false, 3000, true);
    } else if (step == minigames::Duel::Step::Over) {
        const bool won = duel_.mine > duel_.theirs;
        const std::string line = std::format("Duel over: you {} - {} {}. {}", duel_.mine, duel_.theirs, who,
                                             won ? "YOU WIN!" : who + " wins");
        duel_finish();
        render::hud_notice(render::NoticeSlot::Chat, line, false, 10000, true);
        log::info("Co-op: game: {}", line);
        return;
    }
    if (duel_.phase != minigames::Duel::Phase::Fight) return;
    // The server's HP when it changes (enemies, regen, our applied blows): the shadow follows it.
    if (const int64_t hp = hits_own_hp(); hp > 0 && hp != duel_seen_hp_) {
        duel_seen_hp_ = hp;
        duel_shadow_hp_ = hp;
    }
    for (const int32_t base : guest_hits_take_duel_blows()) {
        send_game({Type::DuelHit, duel_.round, duel_.seq, static_cast<uint32_t>(base), 0.0f}, now_ms);
    }
}

void CoopLink::on_duel_hit(uint8_t round, uint32_t base, uint32_t now_ms) {
    using minigames::Type;
    if (duel_.phase != minigames::Duel::Phase::Fight || round != duel_.round) return;
    const int64_t max = hits_own_hp_max();
    const int64_t dmg = minigames::duel_damage(base, max, duel_shadow_hp_);
    if (dmg > 0 && hits_vary_own_hp(-dmg)) duel_shadow_hp_ -= dmg;
    if (minigames::duel_down(max, duel_shadow_hp_)) {
        const std::string who = partner_or("The other player");
        send_game({Type::DuelLost, duel_.round, duel_.seq, 0, 0.0f}, now_ms);
        duel_heal();
        duel_.lost(duel_.round, now_ms);
        guest_hits_set_duel(false);
        render::hud_notice(render::NoticeSlot::Chat,
                           std::format("{} wins round {}  (you {} - {} {})", who, duel_.round, duel_.mine,
                                       duel_.theirs, who),
                           true, 4000, true);
        log::info("Co-op: game: duel round {} lost", duel_.round);
    }
}

void CoopLink::on_game(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    using minigames::Type;
    const auto m = minigames::decode(bytes);
    if (!m) return;
    const std::string who = partner_or("The other player");
    switch (m->type) {
        case Type::RpsStart:
            if (rps_.start(m->seq, now_ms)) {
                render::hud_notice(render::NoticeSlot::Chat,
                                   who + ": rock-paper-scissors! Ctrl+1 Rock, Ctrl+2 Paper, Ctrl+3 Scissors", false,
                                   6000, true);
            }
            return;
        case Type::RpsPick:
            rps_.their_pick(m->seq, m->a);
            if (rps_.open && rps_.seq == m->seq && !rps_.mine) {
                render::hud_notice(render::NoticeSlot::Chat, who + " has picked. Your turn: Ctrl+1/2/3", false, 4000, true);
            }
            return;
        case Type::HuntStart:
            if (hunt_.on && hunt_.seq >= m->seq) return;
            hunt_.start(m->seq, now_ms, m->n, capture_kills().ours);
            hunt_credit_ = 0;
            hunt_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("{} started a hunting contest: most kills in {} minutes. GO!", who, m->n / 60),
                               false, 6000, true);
            log::info("Co-op: game: '{}' started a hunting contest", who);
            return;
        case Type::HuntScore:
            if (!hunt_.on || hunt_.seq != m->seq) return;
            if (m->a == 1) {  // our blow killed one of their enemies: our kill
                hunt_credit_ += m->n;
                return;
            }
            if (m->n > hunt_.theirs) {
                hunt_.their_score(m->seq, m->n);
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("{} got a kill! You {} - {} {}", who, hunt_.mine, hunt_.theirs, who),
                                   false, 4000, true);
            }
            return;
        case Type::HideStart:
            hide_.start(m->seq, false, now_ms);
            hide_shown_ms_ = 0;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("Hide and seek: {} seeks. HIDE! You have 30 s", who), false, 6000, true);
            log::info("Co-op: game: '{}' started hide and seek (we hide)", who);
            return;
        case Type::HideFound:
            if (hide_.on && hide_.seq == m->seq && !hide_.seeker) {
                end_minigame(m->seq, std::format("{} found you in {:.0f} s", who, m->f));
            }
            return;
        case Type::Cancel:
            end_minigame(m->seq, who + " called the game off");
            return;
        case Type::Kill:
            if (m->n > their_reported_) feed_.add(m->n - their_reported_);
            their_reported_ = m->n;
            return;
        case Type::Stamina:
            partner_stamina_pct_ = m->a;
            return;
        case Type::DuelStart:
            if (duel_.on() && duel_.seq >= m->seq) return;
            if (duel_.on()) duel_finish();
            duel_.start(m->seq, now_ms);
            duel_begin();
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("{} challenges you to a duel! Best of 3, nobody dies. Round 1 in 3...", who),
                               false, 4000, true);
            log::info("Co-op: game: '{}' started a duel", who);
            return;
        case Type::DuelHit:
            if (duel_.on() && duel_.seq == m->seq) on_duel_hit(m->a, m->n, now_ms);
            return;
        case Type::DuelLost:
            if (duel_.on() && duel_.seq == m->seq && duel_.they_lost(m->a, now_ms)) {
                duel_heal();
                guest_hits_set_duel(false);
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("You win round {}!  (you {} - {} {})", m->a, duel_.mine, duel_.theirs, who),
                                   false, 4000, true);
            }
            return;
        case Type::FishStart:
            if (fish_.on && fish_.seq >= m->seq) return;
            fish_.start(m->seq, now_ms, m->n, capture_fish().points);
            fish_shown_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat,
                               std::format("{} started a fishing contest: {} minutes, keep your fish! River 1, sea 2, "
                                           "legendary 5 points. GO!",
                                           who, m->n / 60),
                               false, 6000, true);
            return;
        case Type::FishScore:
            if (fish_.on && fish_.seq == m->seq && m->n > fish_.theirs) {
                fish_.their_score(m->seq, m->n);
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("{} caught a fish! You {} - {} {}", who, fish_.mine, fish_.theirs, who),
                                   false, 4000, true);
            }
            return;
    }
}

void CoopLink::update_race(uint32_t now_ms) {
    if (!race_.on) return;
    const std::string who = partner_.empty() ? std::string("The other player") : partner_;
    const int32_t to_go = static_cast<int32_t>(race_.go_ms - now_ms);
    if (to_go > 0) {
        const int n = (to_go + 999) / 1000;
        if (n != race_count_shown_) {
            race_count_shown_ = n;
            render::hud_notice(render::NoticeSlot::Chat, std::format("Race to the pin: {}", n), false, 1500, true);
        }
        return;
    }
    if (race_count_shown_ != 0) {
        race_count_shown_ = 0;
        render::hud_notice(render::NoticeSlot::Chat, "GO! Race to the pin on your map", false, 3000, true);
        log::info("Co-op: race to the pin started ({:.0f}, {:.0f})", race_.target.x, race_.target.z);
    }
    if (now_ms - race_.go_ms > quick_chat::kRaceMaxMs) {
        race_.on = false;
        render::hud_notice(render::NoticeSlot::Chat, "Race over: time's up", true, 6000, true);
        return;
    }
    if (race_.mine < 0.0f && now_ms - race_pos_ms_ >= 100) {
        race_pos_ms_ = now_ms;
        const uint32_t own = capture_own_player_key();
        if (const auto at = own ? game::actor_world_position(own) : std::nullopt) {
            if (const auto t = race_.step(*at, now_ms)) {
                quick_chat::Msg d;
                d.kind = quick_chat::Kind::RaceDone;
                d.pos = {*t, 0.0f, 0.0f};
                session_.send_reliable(proto::RelKind::Chat, quick_chat::encode(d), now_ms);
                render::hud_notice(render::NoticeSlot::Chat,
                                   race_.theirs >= 0.0f ? std::format("You reached the pin in {:.1f} s", *t)
                                                        : std::format("You reached the pin first: {:.1f} s!", *t),
                                   false, 6000, true);
                log::info("Co-op: race: we reached the pin in {:.1f} s", *t);
            } else if (now_ms - race_shown_ms_ >= 5000) {
                race_shown_ms_ = now_ms;
                const float dx = at->x - race_.target.x, dz = at->z - race_.target.z;
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("Race: {:.0f} m to the pin", std::sqrt(dx * dx + dz * dz)), false, 4000,
                                   true);
            }
        }
    }
    const std::string r = race_.result();
    if (!r.empty()) {
        const std::string line = r == "won"    ? std::format("You win the race! {:.1f} s vs {:.1f} s", race_.mine, race_.theirs)
                                 : r == "lost" ? std::format("{} wins the race: {:.1f} s vs your {:.1f} s", who, race_.theirs, race_.mine)
                                               : std::format("Race: a tie at {:.1f} s", race_.mine);
        render::hud_notice(render::NoticeSlot::Chat, line, false, 10000, true);
        log::info("Co-op: race result: {}", line);
        race_.on = false;
    }
}

void CoopLink::update_revive(bool connected, uint32_t now_ms) {
    // Our own deaths and revives, counted by local_capture whether or not this is on.
    const auto life = capture_own_life();
    if (!life_seeded_) {
        life_seeded_ = true;
        life_deaths_ = life.deaths, life_revives_ = life.revives, life_self_ = life.self_revives;
    }
    const bool died = life.deaths != life_deaths_, revived = life.revives != life_revives_;
    if (life.self_revives != life_self_) revive_dead_.on_self_revive();
    life_deaths_ = life.deaths, life_revives_ = life.revives, life_self_ = life.self_revives;
    if (died) {
        const uint32_t seq = revive_dead_.on_dead(now_ms);
        if (revive_on_ && connected) {
            session_.send_reliable(proto::RelKind::Revive, revive::encode({revive::Type::Down, seq}), now_ms);
        }
    }
    if (revived && revive_dead_.dead) {
        revive_dead_.on_up();
        if (revive_on_ && connected) {
            session_.send_reliable(proto::RelKind::Revive, revive::encode({revive::Type::Up, revive_dead_.seq}),
                                   now_ms);
        }
    }
    if (!connected) {
        reviver_.on_up();
        return;
    }
    if (!revive_on_ || revive_dead_.dead) return;
    // The other player is down: stand by their copy and hold E.
    float distance = -1.0f;
    const uint32_t own = capture_own_player_key();
    const auto at = own ? game::actor_world_position(own) : std::nullopt;
    if (const auto& rs = session_.remote_state(); rs && at) {
        const float dx = at->x - rs->pos.x, dy = at->y - rs->pos.y, dz = at->z - rs->pos.z;
        distance = std::sqrt(dx * dx + dy * dy + dz * dz) - std::fabs(puppet_offset_m());
        if (distance < 0.0f) distance = 0.0f;
    }
    const bool key = (GetAsyncKeyState('E') & 0x8000) && game_window_in_front();
    const std::string who = partner_.empty() ? std::string("the other player") : partner_;
    using Step = revive::Reviver::Step;
    switch (reviver_.step(distance, key, now_ms)) {
        case Step::None: break;
        case Step::OutOfRange:
            if (now_ms - revive_hint_ms_ >= 8000) {
                revive_hint_ms_ = now_ms;
                render::hud_notice(render::NoticeSlot::Chat, who + " is down: go to them and hold E to revive", true,
                                   5000, true);
            }
            break;
        case Step::Prompt:
            if (now_ms - revive_hint_ms_ >= 2000) {
                revive_hint_ms_ = now_ms;
                render::hud_notice(render::NoticeSlot::Chat, "Hold E to revive " + who, false, 2500, true);
            }
            break;
        case Step::Holding:
            if (now_ms - revive_hint_ms_ >= 250) {
                revive_hint_ms_ = now_ms;
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("Reviving {}... {:.0f}%", who, reviver_.progress() * 100.0f), false, 800,
                                   true);
            }
            break;
        case Step::Send:
            session_.send_reliable(proto::RelKind::Revive,
                                   revive::encode({revive::Type::Revive, reviver_.partner_seq}), now_ms);
            render::hud_notice(render::NoticeSlot::Chat, "Revive sent to " + who, false, 4000, true);
            log::info("Co-op: revive: we revived '{}' (death {})", who, reviver_.partner_seq);
            break;
    }
}

void CoopLink::on_revive(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    const auto m = revive::decode(bytes);
    if (!m) return;
    const std::string who = partner_.empty() ? std::string("The other player") : partner_;
    switch (m->type) {
        case revive::Type::Down:
            reviver_.on_down(m->seq);
            log::info("Co-op: revive: '{}' is down (death {})", who, m->seq);
            return;
        case revive::Type::Up:
            if (reviver_.partner_down) render::hud_notice(render::NoticeSlot::Chat, who + " is back up", false, 4000, true);
            reviver_.on_up();
            return;
        case revive::Type::Revive: {
            if (!revive_on_) return;
            const bool loading = sniffer_world_loading();
            if (!revive_dead_.accept(m->seq, now_ms, loading)) {
                log::info("Co-op: revive from '{}' for death {} ignored (dead {}, death {}, own revive {}, loading {})",
                          who, m->seq, revive_dead_.dead, revive_dead_.seq, revive_dead_.self_reviving, loading);
                return;
            }
            const uint32_t own = capture_own_player_key();
            if (!own) return;
            // ReviveReq{player, type 0, 1, 0, 0}: the game's own "Instant Revive".
            std::vector<uint8_t> p(5 + 8, 0);
            const uint16_t op = game::build_4090::kOpReviveReq, len = 8;
            std::memcpy(p.data(), &op, 2);
            std::memcpy(p.data() + 3, &len, 2);
            std::memcpy(p.data() + 5, &own, 4);
            p[10] = 1;
            const bool ok = sniffer_inject_c2s(std::move(p));
            render::hud_notice(render::NoticeSlot::Chat, who + " revived you!", false, 5000, true);
            log::info("Co-op: revive: '{}' revived us (death {}): ReviveReq {}", who, m->seq, ok ? "sent" : "NOT sent");
            return;
        }
    }
}

void CoopLink::on_chat(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    const auto m = quick_chat::decode(bytes);
    if (!m) return;
    const std::string who = partner_.empty() ? std::string("Other player") : partner_;
    switch (m->kind) {
        case quick_chat::Kind::Ping: {
            const uint32_t own = capture_own_player_key();
            if (own) {
                if (ping_owner_ && ping_owner_ != own) puppet_ping_pin(ping_owner_, std::nullopt);
                puppet_ping_pin(own, m->pos);
                ping_owner_ = own;
                ping_ms_ = now_ms;
            }
            last_ping_ = m->pos;
            last_ping_ms_ = now_ms;
            render::hud_notice(render::NoticeSlot::Chat, who + " pinged a spot: look at your map", false, 8000, true);
            log::info("Co-op: '{}' pinged ({:.0f}, {:.0f})", who, m->pos.x, m->pos.z);
            return;
        }
        case quick_chat::Kind::RaceStart:
            race_.start(m->pos, now_ms);
            race_count_shown_ = -1;
            log::info("Co-op: '{}' started a race to ({:.0f}, {:.0f})", who, m->pos.x, m->pos.z);
            return;
        case quick_chat::Kind::RaceDone:
            if (!race_.on) return;
            race_.theirs = m->pos.x;
            if (race_.mine < 0.0f) {
                render::hud_notice(render::NoticeSlot::Chat,
                                   std::format("{} reached the pin first: {:.1f} s", who, race_.theirs), true, 6000, true);
            }
            log::info("Co-op: race: '{}' reached the pin in {:.1f} s", who, race_.theirs);
            return;
        case quick_chat::Kind::Message:
            break;
    }
    const std::string line = who + ": " + quick_chat::kMessages[m->id];
    render::hud_notice(render::NoticeSlot::Chat, line, false, 8000, true);
    log::info("Co-op: quick chat from '{}': {}", who, quick_chat::kMessages[m->id]);
}

void CoopLink::update_map_pin(bool connected, uint32_t now_ms) {
    if (!map_pin_ || !g_ready) return;
    // While their copy is loaded here it carries its own minimap/world-map
    // icon (puppet_minimap), and a pin on top would be a second marker. The
    // pin is for when it is not: far away, or after a loading screen, from
    // the position they report.
    std::optional<proto::Vec3> where;
    if (connected && local_in_world_ && last_remote_ms_ && now_ms - last_remote_ms_ < kRemoteSilenceMs) {
        const bool icon = puppet_minimap_offset() > 0;
        if (const auto drawn = puppet_position()) {
            if (!icon) where = drawn;
        } else if (const auto& rs = session_.remote_state()) {
            where = rs->pos;
        }
    }
    if (puppet_marks_hidden()) where.reset(), pin_wanted_ms_ = 0;  // hide and seek: no pin for the seeker
    if (where) pin_wanted_ms_ = now_ms;
    if (!where) {
        // Brief gaps (a missed position read) must not make it blink.
        if (pin_owner_ && now_ms - pin_wanted_ms_ > 2000) {
            puppet_map_pin(pin_owner_, std::nullopt);
            pin_owner_ = 0;
            log::info("Co-op: map pin of the other player removed");
        }
        return;
    }
    const uint32_t owner = capture_own_player_key();
    if (!owner) return;
    if (pin_owner_ && pin_owner_ != owner) {  // another save was loaded
        puppet_map_pin(pin_owner_, std::nullopt);
        pin_owner_ = 0;
    }
    const float dx = where->x - pin_pos_.x, dz = where->z - pin_pos_.z;
    const bool moved = dx * dx + dz * dz > 3.0f * 3.0f;
    // Move it once a second at most (each move is a Remove + Create for the
    // map UI), and repeat it now and then in case a loading screen dropped it.
    if (pin_owner_ == owner && (now_ms - pin_ms_ < 1000 || (!moved && now_ms - pin_ms_ < 10000))) return;
    if (!pin_owner_) {
        log::info("Co-op: map pin of the other player at ({:.0f}, {:.0f})", where->x, where->z);
    }
    puppet_map_pin(owner, where, /*replace=*/pin_owner_ == owner);
    pin_owner_ = owner;
    pin_pos_ = *where;
    pin_ms_ = now_ms;
}

// Phase 5 (native_suppress.h). Guest: its zone around the host, ticked even
// while unlinked (that turns it off and gives its enemies back). Host: the
// answer again when it changed.
void CoopLink::update_enemy_zone(bool linked, const std::optional<proto::Vec3>& local_pos, uint32_t now_ms) {
    ZoneInput in;
    in.linked = linked;
    in.in_world = local_in_world_;
    in.echo = partner_.rfind("cdmp_peer", 0) == 0;
    in.me = local_pos;
    // Where the host really is: its copy here, without the sideways offset
    // it is drawn with (through cdmp_peer: this very spot).
    if (auto p = puppet_position()) {
        p->x -= puppet_offset_m();
        in.host = p;
    }
    if (const auto& rs = session_.remote_state()) in.host_dead = rs->health_max > 0 && rs->health <= 0.0f;
    if (auto request = suppress_tick(in); request && linked) {
        session_.send_reliable(proto::RelKind::EnemyZone, proto::encode_enemy_zone(*request), now_ms);
    }
    if (!linked) return;
    if (auto answer = enemy_zone_update()) {
        session_.send_reliable(proto::RelKind::EnemyZone, proto::encode_enemy_zone(*answer), now_ms);
    }
}

// The other side's EnemyZone: the guest's request (host) or the host's
// answer (guest). Through cdmp_peer both come back here, each to its half.
void CoopLink::on_enemy_zone(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    // A real guest asks a few times a minute at most.
    while (!zone_msgs_in_.empty() && now_ms - zone_msgs_in_.front() > 10000) zone_msgs_in_.pop_front();
    if (zone_msgs_in_.size() >= 20) {
        if (zone_refused_++ % 100 == 0) log::warn("Co-op: too many enemy zone messages; ignored ({} so far)", zone_refused_);
        return;
    }
    zone_msgs_in_.push_back(now_ms);
    const auto msg = proto::decode_enemy_zone(bytes);
    if (!msg) {
        if (zone_refused_++ % 100 == 0) log::warn("Co-op: malformed enemy zone message ({} bytes) ignored", bytes.size());
        return;
    }
    const bool host = session_.role() == ClientSession::Role::Responder;
    if (strict_roles_ && msg->answer() == host) {
        // Only a guest asks and only a host answers.
        if (zone_refused_++ % 100 == 0) log::warn("Co-op: an enemy zone message for the other role; ignored");
        return;
    }
    if (msg->answer()) {
        suppress_on_answer(*msg);
    } else {
        session_.send_reliable(proto::RelKind::EnemyZone, proto::encode_enemy_zone(enemy_on_zone_request(*msg)),
                               now_ms);
    }
}

void CoopLink::remove_puppet(uint32_t now_ms) {
    if (puppet_remove()) spawn_not_before_ms_ = now_ms + kRespawnAfterRemoveMs;
}

void CoopLink::forget_partner(uint32_t now_ms) {
    remove_puppet(now_ms);
    remote_spawn_.reset();
    last_spawn_.reset();
    remote_generation_ = 0;
    remote_silent_ = false;
    // A new partner (or the same one after a reconnection) starts its silence
    // count now, not from before the link was lost: otherwise their fresh
    // character was removed and loaded again at once (live test, 21:03:53).
    last_remote_ms_ = now_ms;
    clock_.reset();
    delay_.reset();
    peer_load_.reset();
    loading_sent_ = false;
    ordered_in_ = 0;
    ordered_held_.clear();
    held_enemy_spawns_.clear();
    zone_msgs_in_.clear();
    // Our enemies come back (phase 5); a new partner is asked anew.
    suppress_stop(/*restore=*/true);
    enemy_reset_partner();
}

void CoopLink::deliver_ordered(proto::RelKind kind, std::vector<uint8_t> payload) {
    if (kind == proto::RelKind::Equip) {
        // Keep the latest gear with the spawn data too, for (re)loads.
        if (last_spawn_) merge_equip(*last_spawn_, payload);
        if (remote_spawn_) merge_equip(*remote_spawn_, payload);
        if (puppet_spawned()) {
            puppet_event(proto::GameEvent{proto::EventKind::Equip, std::move(payload)}, 0, delay_ms_);
        }
    } else if (puppet_spawned()) {
        puppet_event(proto::GameEvent{proto::EventKind::Relay, std::move(payload)}, 0, delay_ms_);
    }
}

// Host: its guest sends its character, its gear, its hits on our enemies.
// Guest: its host also sends its enemies and their hits on us, and the time.
bool CoopLink::accepts(proto::EventKind kind) const {
    if (!strict_roles_) return true;
    const bool host = session_.role() == ClientSession::Role::Responder;
    switch (kind) {
        case proto::EventKind::EnemyAct:
        case proto::EventKind::EnemyPos:
        case proto::EventKind::PlayerHit:
        case proto::EventKind::TimeSync:
            return !host;
        case proto::EventKind::GuestHit:
            return host;
        default:
            return true;
    }
}

void CoopLink::update_quests(bool linked, uint32_t now_ms) {
    quests_out_.note_loading(sniffer_world_loading(), local_in_world_, now_ms);
    const bool back_soon = quest_lost_ms_ && now_ms - quest_lost_ms_ < kQuestKeepMs;
    for (const uint32_t key : quest_link_take_finished()) {
        const bool settled = quests_out_.settled();
        log::info("Shared quests: our step {:08X} finished{}", key, settled ? "" : " (while a save loads: not shared)");
        if (!settled) continue;
        if ((linked || back_soon) && quest_link_shared()) quests_out_.add(key, now_ms);
        quests_in_.finished_here(key, now_ms);
    }
    QuestAnswer a;
    if (quest_link_take_answer(a)) {
        const bool settled = quests_in_.answer(a.key, a.outcome, now_ms);
        if (a.faulted) {
            quest_faulted_ = true;
            render::hud_notice(render::NoticeSlot::Chat, "Shared quests hit an error and are off now. Your save backup "
                               "is in save_cdmp_backups", true, 20000, true);
        } else if (a.outcome == quest_share::Outcome::Finished) {
            log::info("Shared quests: step {:08X} finished here too (with '{}')", a.key, partner_);
            render::hud_notice(render::NoticeSlot::Chat, "Quest step finished together with " + partner_, false, 6000, true);
        } else if (settled) {
            log::info("Shared quests: '{}' finished step {:08X}; not here ({}, code 0x{:X})", partner_, a.key,
                      a.outcome == quest_share::Outcome::NotUnderWay ? "it is not in progress in our story"
                      : a.outcome == quest_share::Outcome::Refused   ? "the game refused"
                                                                     : "the quest server did not answer",
                      a.code);
        }
    }
    if (quest_ask_ && local_in_world_) {
        quest_ask_ = false;
        quest_asked_ = true;
        render::hud_notice(render::NoticeSlot::Chat, partner_ + " shares quests and boss fights. To join in, tick \"Share quests "
                           "and boss fights\" in the CDMP launcher and start the game again", false, 20000, true);
    }
    // Nothing goes in or out before this session's save backup is complete.
    if (!linked || !quest_link_shared() || !save_backup_done()) return;
    if (!session_.reliable_pending()) quests_out_.confirmed();
    if (!quest_hello_sent_ && session_.send_reliable(proto::RelKind::Quest, quest_share::encode({}), now_ms)) {
        quest_hello_sent_ = true;
        quest_wait_ms_ = now_ms;
    }
    // Said once per partner. Theirs comes when their own save backup is done; a partner without it says nothing.
    if (!quest_told_ && quest_hello_sent_ && local_in_world_) {
        if (quest_partner_) {
            quest_told_ = true;
            render::hud_notice(render::NoticeSlot::Chat, "Quest sharing is ON with " + partner_, false, 8000, true);
        } else if (now_ms - quest_wait_ms_ >= 60000) {
            quest_told_ = true;
            log::info("Shared quests: nothing from '{}' after 60 s: they do not have it on", partner_);
            render::hud_notice(render::NoticeSlot::Chat, partner_ + " has not turned on quest sharing. Ask them to tick "
                               "\"Share quests and boss fights\" in the CDMP launcher", true, 15000, true);
        }
    }
    while (quest_partner_) {
        const auto key = quests_out_.front();
        if (!key || !session_.send_reliable(proto::RelKind::Quest,
                                            quest_share::encode({quest_share::Type::StepDone, *key}), now_ms)) {
            break;  // a full channel: again next time
        }
        quests_out_.sent();
    }
    if (!local_in_world_ || quests_out_.loading() || !quests_out_.settled() || !quest_link_idle()) return;
    // Not in the middle of our own cutscene or boss fight: the stage under way ends its step itself. What still
    // is in progress afterwards is finished then.
    if (boss_link_cutscene() || boss_link_fight()) {
        quest_busy_ms_ = now_ms ? now_ms : 1;
        return;
    }
    // The game ends the step (and moves the player on) a few seconds after the cutscene, not with it (2.1 s in the
    // logs): not in between, or its own ending finds the step already done.
    if (quest_busy_ms_ && now_ms - quest_busy_ms_ < kQuestAfterStageMs) return;
    quest_busy_ms_ = 0;
    if (const auto key = quests_in_.next(now_ms)) quest_link_ask(*key);
}

void CoopLink::reset_boss() {
    boss_bank_.clear();
    boss_catch_up_.clear();
    boss_ours_ = 0;
    boss_late_ = false;
    boss_hello_sent_ = boss_partner_ = cutscene_told_partner_ = false;
    boss_told_partner_ = boss_theirs_ = boss_linked_ = cutscene_notice_ms_ = 0;
    enemy_hold_variant(0);
}

bool CoopLink::send_boss(const boss_share::Message& m, uint32_t now_ms) {
    return session_.send_reliable(proto::RelKind::Quest, boss_share::encode(m), now_ms);
}

// Both fight the same boss, each their own: our blows count on theirs and theirs on ours (boss_share.h).
void CoopLink::update_boss(bool linked, uint32_t now_ms) {
    const auto damage = boss_link_take_damage();
    if (!linked || !quest_link_shared() || !save_backup_done()) {
        // Not now, or the feature switched itself off: our enemies are copied as usual meanwhile. What the partner
        // told us (they link, their fight) stays: they say it once.
        if (boss_linked_) {
            boss_linked_ = 0;
            boss_bank_.clear();
            boss_catch_up_.end();
            enemy_hold_variant(0);
        }
        return;
    }
    if (!boss_hello_sent_ && quest_partner_) boss_hello_sent_ = send_boss({boss_share::Type::Hello}, now_ms);
    if (!boss_partner_ || !boss_hello_sent_) return;
    const bool cutscene = boss_link_cutscene();
    if (cutscene != cutscene_told_partner_ && send_boss({boss_share::Type::Cutscene, cutscene ? 1u : 0u}, now_ms)) {
        cutscene_told_partner_ = cutscene;
    }
    const auto fight = boss_link_fight();
    const uint32_t ours = fight ? fight->variant : 0;
    if (ours != boss_told_partner_ && send_boss({boss_share::Type::Fight, ours}, now_ms)) boss_told_partner_ = ours;
    if (ours != boss_ours_) {
        boss_ours_ = ours;
        boss_late_ = ours && ours == boss_theirs_;
    }
    const uint32_t both = ours && ours == boss_theirs_ ? ours : 0;
    if (both != boss_linked_) {
        log::info("Boss link: {} (ours: type {}, '{}': type {})", both ? "ON, we fight the same boss" : "off", ours,
                  partner_, boss_theirs_);
        if (both) {
            render::hud_notice(render::NoticeSlot::Chat, "Boss fight with " + partner_ + ": damage from both of you counts",
                               false, 8000, true);
            boss_catch_up_.begin(fight->key, boss_late_);
            const uint32_t left = static_cast<uint32_t>(
                std::clamp<int64_t>(fight->hp * 1000000 / fight->hp_max, 1, 1000000));
            send_boss({boss_share::Type::Health, both, left}, now_ms);
        } else {
            boss_bank_.clear();
            boss_catch_up_.end();
        }
        boss_linked_ = both;
        enemy_hold_variant(both);
    }
    if (!both) return;
    for (const auto& [variant, ppm] : damage) {
        if (variant == both) send_boss({boss_share::Type::Damage, variant, ppm}, now_ms);
    }
    // Theirs waits while our boss cannot take it by the rules: our cutscene, a loading screen, our game paused.
    if (cutscene || sniffer_world_loading() || puppet_local_paused()) return;
    if (!boss_bank_.waiting()) {
        if (const uint32_t ppm = boss_catch_up_.step(both, fight->hp, fight->hp_max)) boss_bank_.add(both, ppm);
    }
    if (const int32_t hp = boss_bank_.take(both, fight->hp, fight->hp_max, now_ms)) {
        const bool ok = boss_link_apply(fight->key, hp);
        log::info("Boss link: '{}' took {} hp off our boss 0x{:08X} ({:.0f} of {:.0f} hp before){}", partner_, hp,
                  fight->key, fight->hp / 1000.0, fight->hp_max / 1000.0, ok ? "" : " (NOT sent)");
    }
}

void CoopLink::on_boss(const boss_share::Message& m, uint32_t now_ms) {
    if (m.type == boss_share::Type::Hello) {
        if (!boss_partner_) log::info("Boss link: '{}' links boss fights too", partner_);
        boss_partner_ = true;
        return;
    }
    if (!quest_link_shared()) return;
    switch (m.type) {
        case boss_share::Type::Fight: boss_theirs_ = m.a; break;
        case boss_share::Type::Damage:
            if (m.a == boss_linked_) boss_bank_.add(m.a, m.b);
            break;
        case boss_share::Type::Health:
            log::info("Boss link: the boss of '{}' (type {}) has {:.1f} % left", partner_, m.a, m.b / 10000.0);
            boss_catch_up_.theirs(m.a, m.b);
            break;
        case boss_share::Type::Cutscene:
            log::info("Boss link: '{}' {} a cutscene", partner_, m.a ? "is in" : "is out of");
            // Not when we are in one ourselves, and at most once a minute.
            if (m.a && !boss_link_cutscene() && (!cutscene_notice_ms_ || now_ms - cutscene_notice_ms_ >= 60000)) {
                cutscene_notice_ms_ = now_ms ? now_ms : 1;
                render::hud_notice(render::NoticeSlot::Chat, partner_ + " is watching a cutscene", false, 6000, true);
            }
            break;
        default: break;
    }
}

void CoopLink::on_quest(const std::vector<uint8_t>& bytes, uint32_t now_ms) {
    if (const auto b = boss_share::decode(bytes)) return on_boss(*b, now_ms);
    const auto m = quest_share::decode(bytes);
    if (!m) {
        log::warn("Shared quests: a malformed message ({} bytes) ignored", bytes.size());
        return;
    }
    if (m->type == quest_share::Type::Hello) {
        if (!quest_partner_) {
            log::info("Shared quests: '{}' shares quest steps; {}", partner_,
                      quest_link_shared() ? "so do we" : "we do not ([coop] shared_quests)");
            if (!quest_link_shared() && !quest_asked_ && !quest_faulted_) quest_ask_ = true;
        }
        if (!quest_partner_ && quest_told_) quest_told_ = false;  // later than we waited: now it is on after all
        quest_partner_ = true;
    } else if (quest_link_shared() && !quests_in_.add(m->key, now_ms)) {
        log::info("Shared quests: '{}' finished step {:08X}: just finished here, already waiting, or too many", partner_, m->key);
    }
}

bool CoopLink::accepts(proto::RelKind kind) const {
    if (!strict_roles_) return true;
    const bool host = session_.role() == ClientSession::Role::Responder;
    switch (kind) {
        case proto::RelKind::EnemySpawn:
        case proto::RelKind::EnemyRemove:
        case proto::RelKind::EnemyState:
            return !host;
        default:
            return true;
    }
}

void CoopLink::on_event(const proto::GameEvent& ev, uint32_t now_ms) {
    if (ev.kind == proto::EventKind::Voice) {  // both roles talk
        if (voice_) voice_->on_packet(ev.payload, now_ms);
        return;
    }
    if (!accepts(ev.kind)) {
        if (refused_by_role_++ % 500 == 0) {
            log::warn("Co-op: the other player sent something only the other role sends (kind {}); ignored "
                      "({} so far)",
                      static_cast<int>(ev.kind), refused_by_role_);
        }
        return;
    }
    ++events_in_;
    last_remote_ms_ = now_ms;
    if (ev.kind == proto::EventKind::Damage) {  // about our world, not the copy
        // Never while our natives are hidden: the host's copies stand in for them.
        if (local_in_world_ && !suppress_zone_on()) apply_remote_damage(ev.payload);
        return;
    }
    if (ev.kind == proto::EventKind::PlayerHit) {  // about us, not the copy
        if (local_in_world_) hits_on_event(ev);
        return;
    }
    if (ev.kind == proto::EventKind::TimeSync) {  // about our world
        if (local_in_world_) time_sync_on_event(ev);
        return;
    }
    if (ev.kind == proto::EventKind::GuestHit) {  // about our enemies
        if (local_in_world_) guest_hits_on_event(ev, delay_ms_);
        return;
    }
    if (ev.kind == proto::EventKind::EnemyAct || ev.kind == proto::EventKind::EnemyPos) {
        // The other player's enemies: their timestamps are on the same clock
        // as the other player's own events, but sampled by the mod rather than
        // stamped ahead by the game: with the same shift they reached the copy
        // only 50-100 ms before it drew them (the other player's 230-300 ms) and
        // 12-38% came too late, a snap instead of a glide (karna 12-03 23:51).
        constexpr int64_t kEnemyLeadMs = 200;  // p5 was -197..-255 ms late; the player copy runs ~250 ahead
        if (const auto offset = clock_.offset()) {
            enemy_on_event(ev, *offset + static_cast<int64_t>(delay_ms_) + kEnemyLeadMs, delay_ms_);
        }
        return;
    }
    // 0.5.53 (machiats + laurence 12-09, 0.5.52): the action sent with the character came before the copy
    // existed and was dropped here, so the first load still had none. Keep it first.
    puppet_note_pre_action(ev);
    if (!puppet_spawned()) return;
    if (const uint64_t ts = event_timestamp(ev)) {
        const uint64_t local = capture_game_clock_ms();
        if (local == 0) {
            // Our own clock is learnt from our own player's messages; it
            // appears as soon as we move or turn.
            if (events_waiting_clock_++ % 400 == 0) {
                log::info("Co-op: waiting for our own game clock (move once)");
            }
            return;
        }
        clock_.add(local, ts, now_ms);
        // How late it came compared with the fastest transit (the applied
        // offset): what the playout delay has to cover.
        if (const auto off = clock_.offset()) {
            delay_.add_lateness(static_cast<int64_t>(local) - static_cast<int64_t>(ts) - *off, now_ms);
        }
    }
    const auto offset = clock_.offset();
    if (!offset) return;
    puppet_event(ev, *offset + static_cast<int64_t>(delay_ms_), delay_ms_);
}

void CoopLink::on_reliable(const ReliableChannel::Message& msg, uint32_t now_ms) {
    if (!accepts(msg.kind)) {
        if (refused_by_role_++ % 500 == 0) {
            log::warn("Co-op: the other player sent a message only the other role sends (kind {}); ignored "
                      "({} so far)",
                      static_cast<int>(msg.kind), refused_by_role_);
        }
        return;
    }
    if (msg.kind == proto::RelKind::Spawn) {
        // A real player sends its character when it loads (twice, 1.5 s
        // apart, at a save load), not in a loop: each one reloads the copy.
        while (!spawns_in_.empty() && now_ms - spawns_in_.front() > 10000) spawns_in_.pop_front();
        if (spawns_in_.size() >= 4) {
            log::warn("Co-op: the other player's character came {} times in 10 s; ignored", spawns_in_.size() + 1);
            return;
        }
        spawns_in_.push_back(now_ms);
        auto info = proto::decode_spawn(msg.bytes);
        if (!info) {
            log::warn("Co-op: malformed spawn data ({} bytes) ignored", msg.bytes.size());
            return;
        }
        log::info("Co-op: received the other player's character ({} bytes, player 0x{:08X}, "
                  "spawn {})",
                  msg.bytes.size(), info->player_key, info->generation);
        last_spawn_ = *info;
        remote_spawn_ = std::move(*info);
        remote_silent_ = false;
        // A new load from them (other gear, another save): try it at once.
        copy_failures_ = 0;
        copy_wait_until_ms_ = now_ms;
    } else if (msg.kind == proto::RelKind::Equip || msg.kind == proto::RelKind::Relay) {
        if (msg.bytes.size() < 4 || msg.bytes.size() > 4 + proto::kMaxEventPayload) return;
        uint32_t seq = 0;
        std::memcpy(&seq, msg.bytes.data(), 4);
        if (seq < ordered_in_) return;  // stale
        if (ordered_held_.size() < 256) {
            ordered_held_[seq] = {msg.kind, std::vector<uint8_t>(msg.bytes.begin() + 4, msg.bytes.end())};
        }
        for (auto it = ordered_held_.find(ordered_in_); it != ordered_held_.end();
             it = ordered_held_.find(ordered_in_)) {
            auto [kind, payload] = std::move(it->second);
            ordered_held_.erase(it);
            ++ordered_in_;
            deliver_ordered(kind, std::move(payload));
        }
    } else if (msg.kind == proto::RelKind::EnemySpawn) {
        if (local_in_world_) {
            enemy_on_spawn(msg.bytes);
        } else if (held_enemy_spawns_.size() < 64) {
            held_enemy_spawns_.push_back(msg.bytes);  // loaded when we are back (it was acknowledged)
        }
    } else if (msg.kind == proto::RelKind::EnemyRemove) {
        // A removal of a copy still held: drop it from the hold too.
        for (size_t i = 0; i + 4 <= msg.bytes.size(); i += 4) {
            std::erase_if(held_enemy_spawns_, [&](const std::vector<uint8_t>& s) {
                return s.size() >= 4 && std::memcmp(s.data(), msg.bytes.data() + i, 4) == 0;
            });
        }
        enemy_on_remove(msg.bytes);
    } else if (msg.kind == proto::RelKind::EnemyState) {
        enemy_on_state(msg.bytes, delay_ms_);
    } else if (msg.kind == proto::RelKind::EnemyZone) {
        on_enemy_zone(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Chat) {
        on_chat(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Revive) {
        on_revive(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Game) {
        on_game(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Mods) {
        on_mods(msg.bytes);
    } else if (msg.kind == proto::RelKind::Quest) {
        on_quest(msg.bytes, now_ms);
    } else if (msg.kind == proto::RelKind::Plugin) {
        plugin_api::on_message(msg.bytes);
    } else if (msg.kind == proto::RelKind::Loading) {
        const auto loading = PeerLoadWatch::decode(msg.bytes);
        if (!loading) return;
        if (peer_load_.on_notice(*loading, now_ms)) {
            log::info("Co-op: '{}' {}", partner_, *loading ? "is loading" : "finished loading");
        }
    } else if (msg.kind == proto::RelKind::Despawn && msg.bytes.size() >= 4) {
        uint32_t gen = 0;
        std::memcpy(&gen, msg.bytes.data(), 4);
        if (gen == remote_generation_) {
            log::info("Co-op: the other player left (spawn {})", gen);
            puppet_remove();
            remote_generation_ = 0;
        }
    }
}

void CoopLink::on_mods(const std::vector<uint8_t>& bytes) {
    const auto theirs = mod_list::decode(bytes);
    if (!theirs) {
        log::warn("Mods: the other player's mod list was malformed ({} bytes); ignored", bytes.size());
        return;
    }
    std::vector<mod_list::Entry> ours;
    {
        std::lock_guard lock(g_local_mods_mu);
        ours = g_local_mods;
    }
    const auto d = mod_list::diff(ours, *theirs);
    log::info("Mods: compared with '{}': {}", partner_, mod_list::log_line(d, theirs->size()));
    if (std::string text = mod_list::notice(d, partner_); !text.empty() && !mods_noticed_) {
        mods_noticed_ = true;
        render::hud_notice(render::NoticeSlot::Mods, std::move(text), false);
    }
}

std::string CoopLink::describe() const {
    const auto off = clock_.offset();
    const auto target = clock_.target();
    const auto worst = delay_.worst();
    return std::format("co-op: other player {}{} | events in {} | clock offset {} (target {}) | "
                       "playout delay {} ms (target {}, worst late {}, range {}-{}, snaps {}) | "
                       "reliable pending {} | outbox dropped {} (must-arrive {})",
                       puppet_spawned() ? "loaded" : "not loaded", peer_load_.peer_loading() ? ", loading" : "",
                       events_in_, off ? std::format("{} ms", *off) : std::string("unknown"),
                       target ? std::format("{} ms", *target) : std::string("-"), delay_ms_, delay_.target(),
                       worst ? std::format("{} ms", *worst) : std::string("-"), delay_.floor_ms(), delay_.cap_ms(),
                       delay_.snaps(), session_.reliable_pending(), outbox_dropped_, outbox_dropped_reliable_) +
           " | " + plugin_api::describe();
}

}  // namespace cdmp::net
