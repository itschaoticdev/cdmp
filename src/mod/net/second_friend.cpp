#include "mod/net/second_friend.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

#include "common/clock.h"
#include "common/copy_retry.h"
#include "common/equip_state.h"
#include "common/keys.h"
#include "common/move_parent.h"
#include "mod/log.h"
#include "mod/net/coop.h"
#include "mod/net/local_capture.h"
#include "mod/net/puppet_minimap.h"
#include "mod/net/remote_puppet.h"
#include "mod/net/troc_sniffer.h"
#include "mod/render/hud.h"
#include "mod/save_backup_task.h"

namespace cdmp::net {
namespace {

constexpr uint32_t kInWorldGraceMs = 500;
constexpr uint32_t kSettleMs = 600;        // our character load is complete this long after its last packet
constexpr uint32_t kSilenceMs = 8000;
constexpr uint32_t kRemoveMs = 1500;       // the old copy fades out before the next load
constexpr uint32_t kAppearMs = 8000;       // a load that shows nothing by then...
constexpr uint32_t kMissingMs = 3000;      // ...or a copy gone this long is loaded again
constexpr size_t kMaxHeld = 256;

bool near_origin(const proto::Vec3& p) {
    const float v[3] = {p.x, p.y, p.z};
    return move_parent::near_origin(v);
}

float distance(const proto::Vec3& a, const proto::Vec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

}  // namespace

SecondFriend::SecondFriend(const Setup& setup, ClientSession::SendFn send)
    : setup_(setup),
      session_(setup.our_name, setup.mod_build, std::move(send),
               [](const std::string& text) { log::info("Friend 2: session: {}", text); },
               setup.greets ? ClientSession::Role::Initiator : ClientSession::Role::Responder),
      delay_(setup.delay_floor_ms, setup.delay_cap_ms),
      load_(setup.base_timeout_ms),
      delay_ms_(setup.delay_cap_ms) {
    session_.set_timeout_ms(setup.base_timeout_ms);
    if (!setup.refuse.empty()) session_.set_refuse_list(setup.refuse);
    session_.set_game_handlers([this](const proto::GameEvent& ev, uint32_t now) { on_event(ev, now); },
                               [this](const ReliableChannel::Message& m, uint32_t now) { on_reliable(m, now); });
}

SecondFriend::~SecondFriend() {
    if (pin_owner_) puppet2_map_pin(pin_owner_, std::nullopt);
    puppet2_remove();
}

bool SecondFriend::silent(uint32_t now_ms) const { return !last_heard_ms_ || now_ms - last_heard_ms_ > kSilenceMs; }

void SecondFriend::sync_link(uint32_t now_ms) {
    const bool up = connected();
    if (up == was_connected_ && (!up || session_.epoch() == epoch_)) return;
    was_connected_ = up;
    epoch_ = session_.epoch();
    if (up) {
        save_backup_start_once();
        log::info("Friend 2: connected to '{}'", session_.peer_name());
    } else {
        log::info("Friend 2: link lost; removing them");
    }
    forget(now_ms);
}

void SecondFriend::send_event(const proto::GameEvent& ev, uint32_t now_ms) {
    sync_link(now_ms);
    if (!connected()) return;
    const auto ours = [&](size_t at) {  // about our character, not our horse
        uint32_t key = 0;
        if (ev.payload.size() < at + 4) return false;
        std::memcpy(&key, ev.payload.data() + at, 4);
        return keys::is_class(key, keys::kClassPlayer);
    };
    switch (ev.kind) {
        case proto::EventKind::Move:
        case proto::EventKind::StartAction:
        case proto::EventKind::Rotate:
        case proto::EventKind::WallUp:
        case proto::EventKind::Docking:
            if (ours(0)) session_.send_event(ev, now_ms);
            return;
        case proto::EventKind::TimeSync:
            if (setup_.host) session_.send_event(ev, now_ms);
            return;
        case proto::EventKind::Equip: {
            if (!ours(1)) return;
            std::vector<uint8_t> b(4 + ev.payload.size());
            std::memcpy(b.data(), &ordered_out_, 4);
            std::memcpy(b.data() + 4, ev.payload.data(), ev.payload.size());
            ++ordered_out_;
            session_.send_reliable(proto::RelKind::Equip, b, now_ms);
            return;
        }
        default: return;
    }
}

void SecondFriend::forget(uint32_t now_ms) {
    if (puppet2_remove()) not_before_ms_ = now_ms + kRemoveMs;
    puppet2_reset();
    spawn_.reset();
    spawns_in_.clear();
    wanted_ = false;
    failures_ = 0;
    clock_.reset();
    delay_.reset();
    load_.reset();
    held_.clear();
    ordered_in_ = ordered_out_ = 0;
    announced_ = 0;
    loading_sent_ = false;
    last_heard_ms_ = now_ms ? now_ms : 1;
}

void SecondFriend::update(const std::optional<proto::Vec3>& local_pos, const proto::Quat& local_rot, uint32_t now_ms) {
    session_.tick(now_ms);
    if (local_pos) in_world_ms_ = now_ms ? now_ms : 1;
    in_world_ = local_pos.has_value() || (in_world_ms_ && now_ms - in_world_ms_ < kInWorldGraceMs);
    if (session_.stats().received != received_) {
        received_ = session_.stats().received;
        load_.on_traffic(now_ms);
    }
    session_.set_timeout_ms(load_.timeout_ms(now_ms));
    sync_link(now_ms);
    const bool up = connected();
    delay_ms_ = delay_.update(now_ms);
    update_pin(now_ms);
    if (!up || !coop_ready()) return;

    const bool loading = sniffer_world_loading();
    if (loading != loading_sent_ && session_.send_reliable(proto::RelKind::Loading, PeerLoadWatch::encode(loading), now_ms)) {
        loading_sent_ = loading;
    }
    if (session_.stats().remote_states != states_) {
        states_ = session_.stats().remote_states;
        last_heard_ms_ = now_ms ? now_ms : 1;
        if (const auto& rs = session_.remote_state()) {
            puppet2_note_position(rs->pos);
            delay_.observe_position(rs->pos.x, rs->pos.y, rs->pos.z);
        }
    }
    announce(local_pos, local_rot, now_ms);
    watch_copy(local_pos, loading, now_ms);
}

void SecondFriend::announce(const std::optional<proto::Vec3>& local_pos, const proto::Quat& local_rot, uint32_t now_ms) {
    const uint32_t gen = capture_template_generation();
    if (gen != seen_) seen_ = gen, seen_ms_ = now_ms;
    if (!local_pos || !gen || gen == announced_ || now_ms - seen_ms_ < kSettleMs) return;
    auto info = capture_spawn_info(*local_pos, local_rot);
    if (!info) return;
    info->horse.clear();  // its key stays: they tell our riding by it
    if (!session_.send_reliable(proto::RelKind::Spawn, proto::encode_spawn(*info), now_ms)) return;
    announced_ = gen;
    if (auto a = capture_own_last_action(); !a.empty()) {
        session_.send_event({proto::EventKind::StartAction, std::move(a)}, now_ms);
    }
    log::info("Friend 2: sent '{}' our character (spawn {})", session_.peer_name(), info->generation);
}

void SecondFriend::watch_copy(const std::optional<proto::Vec3>& local_pos, bool loading, uint32_t now_ms) {
    const auto& rs = session_.remote_state();
    const auto again = [&](const char* why, bool gone) {
        log::info("Friend 2: loading '{}' again: {}", session_.peer_name(), why);
        if (gone) {
            puppet2_forget();
        } else if (puppet2_remove()) {
            not_before_ms_ = now_ms + kRemoveMs;
        }
        wanted_ = true;
    };
    if (puppet2_spawned()) {
        if (loading) {  // our loads wait in the queue meanwhile
            loaded_ms_ = now_ms;
            missing_ms_ = 0;
            astray_.loaded(now_ms);
        } else if (silent(now_ms)) {
            log::info("Friend 2: nothing from '{}' for {} s; removing them", session_.peer_name(), kSilenceMs / 1000);
            if (puppet2_remove()) not_before_ms_ = now_ms + kRemoveMs;
            wanted_ = true;
        } else if (const auto at = puppet2_position()) {
            missing_ms_ = 0;
            if (!seen_here_) {
                seen_here_ = true;
                failures_ = 0;
                log::info("Friend 2: '{}' is here", session_.peer_name());
            }
            if (rs && !near_origin(rs->pos) && !puppet_local_paused() && !load_.peer_loading() && puppet2_settled() &&
                astray_.update(distance(*at, rs->pos), near_origin(*at), puppet2_riding(), now_ms)) {
                again(puppet2_riding() ? "they ride and are too far from their copy" : "their copy is not where they are", false);
            }
        } else if (local_pos && now_ms - loaded_ms_ > kAppearMs) {
            if (!missing_ms_) missing_ms_ = now_ms ? now_ms : 1;
            if (now_ms - missing_ms_ > kMissingMs) {
                failures_ = seen_here_ ? 0 : failures_ + 1;
                again(seen_here_ ? "gone from our world (loading screen?)" : "it never appeared", true);
                if (const uint32_t wait = copy_retry::wait_ms(failures_)) not_before_ms_ = now_ms + wait;
                missing_ms_ = 0;
            }
        }
        return;
    }
    if (!wanted_ || !spawn_ || !local_pos || loading || silent(now_ms) || puppet_local_paused() ||
        !deadline_reached(now_ms, not_before_ms_) || !puppet2_may_load()) {
        return;
    }
    if (rs) {
        if (near_origin(rs->pos)) return;  // never at the map origin
        spawn_->pos = rs->pos;
    }
    wanted_ = false;
    if (puppet2_spawn(*spawn_)) {
        loaded_ms_ = now_ms;
        missing_ms_ = 0;
        seen_here_ = false;
        astray_.loaded(now_ms);
    }
}

void SecondFriend::on_gear(std::vector<uint8_t> payload, uint32_t now_ms) {
    if (spawn_) merge_equip(*spawn_, payload);  // for the next load
    gear_tokens_ = std::min(kGearBurst, gear_tokens_ + (now_ms - gear_ms_) * kGearPerSecond / 1000.0);
    gear_ms_ = now_ms;
    if (gear_tokens_ < 1) return;
    gear_tokens_ -= 1;
    puppet2_event({proto::EventKind::Equip, std::move(payload)}, 0, delay_ms_);
}

void SecondFriend::on_event(const proto::GameEvent& ev, uint32_t now_ms) {
    sync_link(now_ms);
    switch (ev.kind) {
        case proto::EventKind::Move:
        case proto::EventKind::StartAction:
        case proto::EventKind::Rotate:
        case proto::EventKind::WallUp: break;
        default: ++left_out_; return;
    }
    last_heard_ms_ = now_ms ? now_ms : 1;
    puppet2_note_action(ev);
    if (!puppet2_spawned()) return;
    if (const uint64_t ts = event_timestamp(ev)) {
        const uint64_t local = capture_game_clock_ms();
        if (!local) return;  // until we have moved once
        clock_.add(local, ts, now_ms);
        if (const auto o = clock_.offset()) {
            delay_.add_lateness(static_cast<int64_t>(local) - static_cast<int64_t>(ts) - *o, now_ms);
        }
    }
    if (const auto o = clock_.offset()) puppet2_event(ev, *o + static_cast<int64_t>(delay_ms_), delay_ms_);
}

void SecondFriend::on_reliable(const ReliableChannel::Message& msg, uint32_t now_ms) {
    sync_link(now_ms);
    if (msg.kind == proto::RelKind::Spawn) {
        // Each one loads their copy again: not in a loop.
        while (!spawns_in_.empty() && now_ms - spawns_in_.front() > 10000) spawns_in_.pop_front();
        if (spawns_in_.size() >= 4) return;
        spawns_in_.push_back(now_ms);
        auto info = proto::decode_spawn(msg.bytes);
        if (!info) {
            log::warn("Friend 2: malformed character ({} bytes) ignored", msg.bytes.size());
            return;
        }
        log::info("Friend 2: received the character of '{}' ({} bytes, spawn {})", session_.peer_name(), msg.bytes.size(),
                  info->generation);
        spawn_ = std::move(*info);
        wanted_ = true;
        failures_ = 0;
        not_before_ms_ = now_ms;
        if (puppet2_remove()) not_before_ms_ = now_ms + kRemoveMs;
    } else if (msg.kind == proto::RelKind::Equip || msg.kind == proto::RelKind::Relay) {
        // One sequence for both (a full link sends both); only the gear is used.
        if (msg.bytes.size() < 4 || msg.bytes.size() > 4 + proto::kMaxEventPayload) return;
        uint32_t seq = 0;
        std::memcpy(&seq, msg.bytes.data(), 4);
        if (seq < ordered_in_ || held_.size() >= kMaxHeld) return;
        held_[seq] = {msg.kind, std::vector<uint8_t>(msg.bytes.begin() + 4, msg.bytes.end())};
        for (auto it = held_.find(ordered_in_); it != held_.end(); it = held_.find(ordered_in_)) {
            auto [kind, payload] = std::move(it->second);
            held_.erase(it);
            ++ordered_in_;
            if (kind == proto::RelKind::Equip) on_gear(std::move(payload), now_ms);
        }
    } else if (msg.kind == proto::RelKind::Loading) {
        if (const auto l = PeerLoadWatch::decode(msg.bytes)) load_.on_notice(*l, now_ms);
    } else {
        ++left_out_;
    }
}

std::optional<proto::PlayerState> SecondFriend::shown_state(uint32_t now_ms) const {
    if (!connected() || silent(now_ms) || !session_.remote_state()) return std::nullopt;
    proto::PlayerState s = *session_.remote_state();
    if (const auto at = puppet2_position()) s.pos = *at;
    return s;
}

// As CoopLink::update_map_pin: only while their copy (which has an icon of its own) is not here.
void SecondFriend::update_pin(uint32_t now_ms) {
    if (!setup_.map_pin || !coop_ready()) return;
    std::optional<proto::Vec3> where;
    if (in_world_ && !puppet_marks_hidden()) {
        if (const auto s = shown_state(now_ms); s && (!puppet2_position() || puppet_minimap_offset() <= 0)) where = s->pos;
    }
    const uint32_t owner = capture_own_player_key();
    if (pin_owner_ && (!where || pin_owner_ != owner)) {
        if (!where && now_ms - pin_ms_ < 2000) return;  // a brief gap must not make it blink
        puppet2_map_pin(pin_owner_, std::nullopt);
        pin_owner_ = 0;
    }
    if (!where || !owner) return;
    const bool moved = distance(*where, pin_pos_) > 3.0f;
    if (pin_owner_ && now_ms - pin_ms_ < (moved ? 1000u : 10000u)) return;
    puppet2_map_pin(owner, where);
    pin_owner_ = owner;
    pin_pos_ = *where;
    pin_ms_ = now_ms;
}

std::string SecondFriend::describe() const {
    const auto& st = session_.stats();
    const auto at = puppet2_position();
    const auto& rs = session_.remote_state();
    return std::format("Friend 2: '{}' {} | sent {} recv {} | rtt {:.0f} ms | delay {} ms | copy {}{} | reliable pending {} | "
                       "left out {}",
                       session_.peer_name(), connected() ? "connected" : "connecting", st.sent, st.received, st.rtt_ms,
                       delay_ms_, puppet2_spawned() ? (at ? "here" : "loading") : "not loaded",
                       at && rs ? std::format(", {:.1f} m from where they are", distance(*at, rs->pos)) : std::string(),
                       session_.reliable_pending(), left_out_);
}

}  // namespace cdmp::net
