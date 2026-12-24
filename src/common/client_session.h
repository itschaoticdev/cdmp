#pragma once
// Client-side connection state machine. Pure logic: no sockets, no clocks.
// The caller feeds it received datagrams and the current time, and it emits
// datagrams through the send callback. This keeps it unit-testable on a
// single PC without the game or a real network.

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/protocol.h"
#include "common/refuse_list.h"
#include "common/reliable.h"

namespace cdmp {

class ClientSession {
public:
    enum class State { Connecting, Connected };
    // Initiator says Hello until Welcomed (a guest, or anyone talking to
    // cdmp_peer). Responder waits for a Hello and Welcomes it (a host). Both
    // answer a Hello, so two initiators that know each other also connect.
    enum class Role { Initiator, Responder };

    struct Stats {
        uint64_t sent = 0;
        uint64_t received = 0;
        uint64_t rejected = 0;  // malformed or unexpected datagrams
        uint64_t remote_states = 0;
        float rtt_ms = 0.0f;  // smoothed; 0 until the first Pong
        uint64_t events_sent = 0;
        uint64_t events_received = 0;
        uint64_t reliable_received = 0;
        uint64_t unknown_kinds = 0;  // events / reliable messages of a newer version, dropped
        uint64_t refused = 0;        // responder: Hellos refused (refuse list)
        uint64_t refusals = 0;       // initiator: Refused answers from the host
    };

    static constexpr uint32_t kHelloRetryMs = 1000;     // Hello n waits n x this...
    static constexpr uint32_t kMaxHelloRetryMs = 5000;  // ...up to this
    static constexpr uint32_t kPingIntervalMs = 1000;
    static constexpr uint32_t kTimeoutMs = 5000;
    // 0.5.149 (0bly3 + CogepanCake 12-24): on a line with pings of 1-12 s the 5 s cut-off dropped the
    // player 16 times in 16 minutes, and every reconnect sent everything again. After a ping this slow
    // the silence allowed is kSlowTimeoutMs, until kSlowHoldMs went by without another one.
    static constexpr uint32_t kSlowPingMs = 1000;
    static constexpr uint32_t kSlowTimeoutMs = 15000;
    static constexpr uint32_t kSlowHoldMs = 60000;

    using SendFn = std::function<void(const std::vector<uint8_t>&)>;
    using EventFn = std::function<void(const std::string&)>;
    using GameEventFn = std::function<void(const proto::GameEvent&, uint32_t now_ms)>;
    using ReliableFn = std::function<void(const ReliableChannel::Message&, uint32_t now_ms)>;

    ClientSession(std::string player_name, uint32_t mod_build, SendFn send, EventFn on_event = {},
                  Role role = Role::Initiator);

    // Drives retries, pings and timeouts. Call regularly (every few ms).
    void tick(uint32_t now_ms);

    // Sends the local player's state if connected. Rate limiting is the
    // caller's job.
    void send_local_state(const proto::PlayerState& state, uint32_t now_ms);

    // Co-op game data (only while connected; dropped otherwise).
    void send_event(proto::GameEvent event, uint32_t now_ms);
    bool send_reliable(proto::RelKind kind, const std::vector<uint8_t>& bytes, uint32_t now_ms);
    void set_game_handlers(GameEventFn on_event, ReliableFn on_reliable) {
        game_event_fn_ = std::move(on_event);
        reliable_fn_ = std::move(on_reliable);
    }
    size_t reliable_pending() const { return reliable_.unacked_fragments(); }

    // Sends Bye (best effort, with the reason) and resets to Connecting.
    // Kicked / Banned / ... make the other side stop retrying.
    void disconnect(uint32_t now_ms, proto::Reason reason = proto::Reason::PeerQuit);
    // Initiator: stop for a reason learnt elsewhere (the relay said we were
    // kicked); with a reason that stops retries, no more Hellos.
    void stop(proto::Reason reason, uint32_t now_ms);
    // Says Hello again after a stop (a person changed something).
    void retry_again();
    bool retry_stopped() const { return retry_stopped_; }
    // The last reason a connection ended or was refused (Unknown: none / not told).
    proto::Reason last_reason() const { return last_reason_; }

    // peer_id: the sender's SteamID64 when the transport knows it (0 otherwise),
    // for the refuse list.
    void on_datagram(std::span<const uint8_t> bytes, uint32_t now_ms, uint64_t peer_id = 0);

    // Responder: Hellos from these players are answered with Refused and never
    // connect (empty = everyone may connect, the default).
    void set_refuse_list(RefuseList list) { refuse_ = std::move(list); }
    const RefuseList& refuse_list() const { return refuse_; }
    // Responder: refuse guests of another mod build (BuildMismatch). Off by
    // default: today a different build only gives a warning.
    void set_require_same_build(bool on) { require_same_build_ = on; }
    // Responder: is this name / SteamID64 already in the session (another
    // connection)? Yes = refused with DuplicateIdentity. For a host with
    // several guests (phase 2); unset = never.
    void set_identity_in_use(std::function<bool(const std::string& name, uint64_t steam_id)> fn) {
        identity_in_use_ = std::move(fn);
    }
    // A Refused datagram, for a transport to answer a Hello the session
    // never sees (the host already has its player: RoomFull).
    static std::vector<uint8_t> refusal_packet(proto::Reason reason);

    State state() const { return state_; }
    const Stats& stats() const { return stats_; }
    const std::string& peer_name() const { return peer_name_; }
    // Changes every time a (new) connection starts, including when the other
    // side restarted without us noticing a timeout: co-op re-sends its data.
    uint32_t epoch() const { return epoch_; }
    Role role() const { return role_; }
    // Silence after which the peer counts as gone (kTimeoutMs by default):
    // raised while the peer loads (peer_loading.h) or for debugger sessions
    // ([net] debug_no_timeout). At least 1 s.
    void set_timeout_ms(uint32_t ms) { timeout_ms_ = ms < 1000 ? 1000 : ms; }
    uint32_t timeout_ms() const { return timeout_ms_; }
    // The one in force at now_ms: longer on a slow line (kSlowPingMs).
    uint32_t timeout_now(uint32_t now_ms) const {
        const bool slow = slow_seen_ && now_ms - slow_ms_ < kSlowHoldMs;
        return slow && timeout_ms_ < kSlowTimeoutMs ? kSlowTimeoutMs : timeout_ms_;
    }
    const std::optional<proto::PlayerState>& remote_state() const { return remote_state_; }
    // Why we cannot connect or what is wrong with the peer's build ("" if
    // nothing): another protocol version, or another mod build.
    const std::string& peer_problem() const { return peer_problem_; }
    size_t reliable_refused() const { return reliable_.refused(); }

private:
    void send(proto::Body body, uint32_t now_ms);
    void event(const std::string& text) const;
    void reset_to_connecting(uint32_t now_ms);
    bool other_version(const proto::Packet& packet, uint32_t now_ms);
    void check_build(const std::string& name, uint32_t build);
    proto::Reason refusal_for(const proto::Hello& hello, uint64_t peer_id) const;
    void refuse(const proto::Hello& hello, proto::Reason reason, uint32_t now_ms);
    void on_refused(const proto::Refused& r, uint32_t now_ms);
    void note_reason(proto::Reason reason, uint32_t now_ms);
    uint32_t hello_interval() const;

    std::string player_name_;
    uint32_t mod_build_;
    Role role_;
    uint32_t epoch_ = 0;
    uint32_t nonce_;           // ours, random per session object
    uint32_t peer_nonce_ = 0;  // the other side's, once known
    SendFn send_fn_;
    EventFn event_fn_;
    GameEventFn game_event_fn_;
    ReliableFn reliable_fn_;
    ReliableChannel reliable_;
    uint32_t now_for_reliable_ = 0;

    State state_ = State::Connecting;
    Stats stats_;
    std::string peer_name_;
    std::string peer_problem_;
    uint32_t last_problem_event_ms_ = 0;
    // When the peer last restarted the session (a new nonce, a new name): at
    // most one every kMinRestartMs, so a peer cannot make us reload its
    // character in a loop (security review M1).
    uint32_t last_restart_ms_ = 0;
    bool restarted_ = false;  // last_restart_ms_ is set
    static constexpr uint32_t kMinRestartMs = 3000;
    std::optional<proto::PlayerState> remote_state_;
    RefuseList refuse_;
    bool require_same_build_ = false;
    std::function<bool(const std::string&, uint64_t)> identity_in_use_;
    proto::Reason last_reason_ = proto::Reason::Unknown;
    proto::Reason last_evented_reason_ = proto::Reason::Unknown;
    bool retry_stopped_ = false;
    uint32_t hello_attempts_ = 0;  // since the last connection
    bool bye_reset_ = false;       // the last reset came from a Bye...
    uint32_t bye_reset_ms_ = 0;    // ...at this time
    uint32_t last_refuse_reply_ms_ = 0;
    bool refuse_replied_ = false;
    uint32_t last_refuse_event_ms_ = 0;
    bool refuse_evented_ = false;

    uint32_t next_seq_ = 1;
    bool started_ = false;
    uint32_t last_hello_ms_ = 0;
    uint32_t last_ping_ms_ = 0;
    uint32_t last_recv_ms_ = 0;
    uint32_t timeout_ms_ = kTimeoutMs;
    bool slow_seen_ = false;  // a ping of kSlowPingMs or more came back...
    uint32_t slow_ms_ = 0;    // ...last at this time
};

}  // namespace cdmp
