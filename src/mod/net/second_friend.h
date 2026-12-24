#pragma once
// Rooms of three ([relay] players=3): the link with the OTHER friend (coop.h has the full one). Between the two
// guests, and between the host and its second guest. It shows them: character, movement, gear, name and map pin.
// Enemies, quests, bosses, voice, chat and games stay with the full link. Network thread.
//
// The other end may be a full link (the second guest's, to the host) or another of these: what it says beyond this
// is left out, and everything sent from here is something a full link takes.

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/client_session.h"
#include "common/clock_mapper.h"
#include "common/friend2_rules.h"
#include "common/peer_loading.h"
#include "common/playout_delay.h"
#include "common/protocol.h"

namespace cdmp::net {

class SecondFriend {
public:
    struct Setup {
        std::string our_name;
        uint32_t mod_build = 0;
        bool host = false;   // we are the room's host: we also send the time of day
        bool greets = false; // we say Hello (party::Party::we_greet)
        uint32_t delay_cap_ms = 300, delay_floor_ms = 200;
        uint32_t base_timeout_ms = ClientSession::kTimeoutMs;
        bool map_pin = true;
        RefuseList refuse;   // host: the ban list
    };
    SecondFriend(const Setup& setup, ClientSession::SendFn send);
    ~SecondFriend();
    SecondFriend(const SecondFriend&) = delete;
    SecondFriend& operator=(const SecondFriend&) = delete;

    void on_datagram(std::span<const uint8_t> bytes, uint32_t now_ms) { session_.on_datagram(bytes, now_ms); }
    // One of our own game events, as the full link collects them.
    void send_event(const proto::GameEvent& ev, uint32_t now_ms);
    void send_state(const proto::PlayerState& state, uint32_t now_ms) { session_.send_local_state(state, now_ms); }
    void update(const std::optional<proto::Vec3>& local_pos, const proto::Quat& local_rot, uint32_t now_ms);
    void leave(uint32_t now_ms) { session_.disconnect(now_ms); }

    bool connected() const { return session_.state() == ClientSession::State::Connected; }
    bool refused() const { return session_.stats().refused != 0; }
    const std::string& name() const { return session_.peer_name(); }
    // Where they are drawn, else where they say they are; nothing while they are silent.
    std::optional<proto::PlayerState> shown_state(uint32_t now_ms) const;
    std::string describe() const;

private:
    void on_event(const proto::GameEvent& ev, uint32_t now_ms);
    void on_reliable(const ReliableChannel::Message& msg, uint32_t now_ms);
    void on_gear(std::vector<uint8_t> payload, uint32_t now_ms);
    void forget(uint32_t now_ms);
    // The link came up, went, or is a new one: what we knew goes, before anything of the new one is taken or sent.
    void sync_link(uint32_t now_ms);
    void announce(const std::optional<proto::Vec3>& local_pos, const proto::Quat& local_rot, uint32_t now_ms);
    void watch_copy(const std::optional<proto::Vec3>& local_pos, bool loading, uint32_t now_ms);
    void update_pin(uint32_t now_ms);
    bool silent(uint32_t now_ms) const;

    Setup setup_;
    ClientSession session_;
    ClockMapper clock_;
    PlayoutDelay delay_;
    PeerLoadWatch load_;
    uint32_t delay_ms_;
    bool was_connected_ = false;
    uint32_t epoch_ = 0;
    uint64_t received_ = 0, states_ = 0;
    uint32_t last_heard_ms_ = 0;
    bool loading_sent_ = false;

    uint32_t announced_ = 0, seen_ = 0, seen_ms_ = 0;  // our character's generation
    uint32_t ordered_out_ = 0, ordered_in_ = 0;
    std::map<uint32_t, std::pair<proto::RelKind, std::vector<uint8_t>>> held_;

    std::optional<proto::SpawnInfo> spawn_;  // their latest character
    std::deque<uint32_t> spawns_in_;
    bool wanted_ = false;             // load it when we can
    uint32_t not_before_ms_ = 0, loaded_ms_ = 0, missing_ms_ = 0;
    bool seen_here_ = false;          // since the last load
    int failures_ = 0;
    friend2::AstrayWatch astray_;
    uint32_t in_world_ms_ = 0;
    bool in_world_ = false;

    uint32_t pin_owner_ = 0, pin_ms_ = 0;
    proto::Vec3 pin_pos_{};
    uint64_t left_out_ = 0;
    double gear_tokens_ = kGearBurst;   // gear waits in the game's queue for good, so a flood must not get in
    uint32_t gear_ms_ = 0;
    static constexpr double kGearBurst = 40, kGearPerSecond = 10;
};

}  // namespace cdmp::net
