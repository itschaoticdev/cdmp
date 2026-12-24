#include "common/client_session.h"

#include <cstdio>
#include <random>

namespace cdmp {

ClientSession::ClientSession(std::string player_name, uint32_t mod_build, SendFn send,
                             EventFn on_event, Role role)
    : player_name_(std::move(player_name)),
      mod_build_(mod_build),
      role_(role),
      nonce_(std::random_device{}() | 1u),
      send_fn_(std::move(send)),
      event_fn_(std::move(on_event)),
      reliable_([this](proto::Body body) { this->send(std::move(body), now_for_reliable_); }) {}

void ClientSession::tick(uint32_t now_ms) {
    if (state_ == State::Connecting) {
        if (role_ == Role::Responder) return;  // a host waits to be greeted
        if (retry_stopped_) return;            // refused for good (reason_stops_retry)
        // Keep saying Hello until the peer answers. A single Hello can be
        // lost (peer not started yet, packet dropped), so never send it once;
        // the gap grows 1 s per attempt up to 5 s, and starts over once in.
        if (!started_ || now_ms - last_hello_ms_ >= hello_interval()) {
            started_ = true;
            last_hello_ms_ = now_ms;
            ++hello_attempts_;
            send(proto::Hello{player_name_, mod_build_, nonce_}, now_ms);
        }
        return;
    }

    const uint32_t timeout = timeout_now(now_ms);
    if (now_ms - last_recv_ms_ >= timeout) {
        event("peer timed out after " + std::to_string(timeout) + " ms; reconnecting");
        reset_to_connecting(now_ms);
        last_reason_ = proto::Reason::Timeout;
        return;
    }

    if (now_ms - last_ping_ms_ >= kPingIntervalMs) {
        last_ping_ms_ = now_ms;
        send(proto::Ping{now_ms}, now_ms);
    }
    now_for_reliable_ = now_ms;
    reliable_.tick(now_ms);
}

void ClientSession::send_event(proto::GameEvent event, uint32_t now_ms) {
    if (state_ != State::Connected) return;
    send(std::move(event), now_ms);
    ++stats_.events_sent;
}

bool ClientSession::send_reliable(proto::RelKind kind, const std::vector<uint8_t>& bytes,
                                  uint32_t now_ms) {
    if (state_ != State::Connected) return false;
    now_for_reliable_ = now_ms;
    return reliable_.send(kind, bytes, now_ms);
}

void ClientSession::send_local_state(const proto::PlayerState& state, uint32_t now_ms) {
    if (state_ == State::Connected) send(state, now_ms);
}

uint32_t ClientSession::hello_interval() const {
    const uint32_t n = hello_attempts_ ? hello_attempts_ : 1;
    return n >= kMaxHelloRetryMs / kHelloRetryMs ? kMaxHelloRetryMs : kHelloRetryMs * n;
}

void ClientSession::disconnect(uint32_t now_ms, proto::Reason reason) {
    if (state_ == State::Connected) {
        // The reason first, then a plain Bye: a peer from before reasons
        // drops the first as malformed and still hears the second; a newer
        // one acts on the first and ignores the second (it is not in any more).
        if (reason != proto::Reason::Unknown) send(proto::Bye{reason}, now_ms);
        send(proto::Bye{}, now_ms);
    }
    reset_to_connecting(now_ms);
}

void ClientSession::stop(proto::Reason reason, uint32_t now_ms) {
    if (state_ == State::Connected) reset_to_connecting(now_ms);
    note_reason(reason, now_ms);
}

void ClientSession::retry_again() {
    retry_stopped_ = false;
    hello_attempts_ = 0;
    started_ = false;
}

// What ended or refused the connection: kept for the overlay and the log; a
// guest stops saying Hello after the ones that cannot get better by trying.
void ClientSession::note_reason(proto::Reason reason, uint32_t now_ms) {
    last_reason_ = reason;
    if (role_ == Role::Initiator && proto::reason_stops_retry(reason)) {
        retry_stopped_ = true;
        peer_problem_ = std::string("cannot connect: ") + proto::reason_text(reason) + " (not retrying)";
        if (!refuse_evented_ || now_ms - last_refuse_event_ms_ >= 10000 || reason != last_evented_reason_) {
            refuse_evented_ = true;
            last_refuse_event_ms_ = now_ms;
            last_evented_reason_ = reason;
            event(peer_problem_);
        }
    }
}

// A Hello/Welcome of another protocol version: never connect (nothing else
// would decode), but say so, at most every 10 s.
bool ClientSession::other_version(const proto::Packet& packet, uint32_t now_ms) {
    if (packet.version == proto::kVersion) return false;
    const std::string* name = nullptr;
    if (auto* h = std::get_if<proto::Hello>(&packet.body)) name = &h->name;
    if (auto* w = std::get_if<proto::Welcome>(&packet.body)) name = &w->name;
    peer_problem_ = "'" + (name ? *name : std::string("?")) + "' uses protocol " + std::to_string(packet.version) +
                    ", we use " + std::to_string(proto::kVersion) + ": both need the same mod version";
    if (last_problem_event_ms_ == 0 || now_ms - last_problem_event_ms_ >= 10000) {
        last_problem_event_ms_ = now_ms;
        event("cannot connect: peer " + peer_problem_);
    }
    // A guest answered by another version: saying Hello again cannot help.
    if (role_ == Role::Initiator && state_ == State::Connecting &&
        std::holds_alternative<proto::Welcome>(packet.body)) {
        last_reason_ = proto::Reason::VersionMismatch;
        retry_stopped_ = true;
    }
    return true;
}

void ClientSession::check_build(const std::string& name, uint32_t build) {
    if (build == 0 || build == mod_build_) {  // 0: cdmp_peer
        peer_problem_.clear();
        return;
    }
    char ours[16], theirs[16];
    std::snprintf(ours, sizeof ours, "%08X", mod_build_);
    std::snprintf(theirs, sizeof theirs, "%08X", build);
    peer_problem_ = "'" + name + "' runs mod build " + theirs + ", we run " + ours + ": update both to the same";
    event("warning: peer " + peer_problem_);
}

// Responder: why this Hello may not connect (Unknown = it may).
proto::Reason ClientSession::refusal_for(const proto::Hello& hello, uint64_t peer_id) const {
    if (!refuse_.empty() && refuse_.refuses(hello.name, peer_id)) return proto::Reason::Banned;
    if (require_same_build_ && hello.mod_build != 0 && hello.mod_build != mod_build_) {
        return proto::Reason::BuildMismatch;
    }
    const bool same_peer = state_ == State::Connected && hello.nonce == peer_nonce_;
    if (identity_in_use_ && !same_peer && identity_in_use_(hello.name, peer_id)) {
        return proto::Reason::DuplicateIdentity;
    }
    return proto::Reason::Unknown;
}

// A short answer (at most one a second, never more bytes than the Hello)
// and no connection.
void ClientSession::refuse(const proto::Hello& hello, proto::Reason reason, uint32_t now_ms) {
    ++stats_.refused;
    if (!refuse_replied_ || now_ms - last_refuse_reply_ms_ >= 1000) {
        refuse_replied_ = true;
        last_refuse_reply_ms_ = now_ms;
        send(proto::Refused{reason}, now_ms);
    }
    if (!refuse_evented_ || now_ms - last_refuse_event_ms_ >= 10000) {
        refuse_evented_ = true;
        last_refuse_event_ms_ = now_ms;
        event("refused '" + hello.name + "': " + proto::reason_text(reason));
    }
    if (state_ == State::Connected && hello.nonce == peer_nonce_) reset_to_connecting(now_ms);
}

void ClientSession::on_refused(const proto::Refused& r, uint32_t now_ms) {
    ++stats_.refusals;
    note_reason(r.reason, now_ms);
    if (!retry_stopped_) {
        // Worth another try later (a full room...): say so, keep the backoff.
        peer_problem_ = std::string("the host refused us for now: ") + proto::reason_text(r.reason);
        if (!refuse_evented_ || now_ms - last_refuse_event_ms_ >= 10000) {
            refuse_evented_ = true;
            last_refuse_event_ms_ = now_ms;
            event(peer_problem_ + "; trying again");
        }
    }
}

std::vector<uint8_t> ClientSession::refusal_packet(proto::Reason reason) {
    proto::Packet p;
    p.body = proto::Refused{reason};
    return proto::encode(p);
}

void ClientSession::on_datagram(std::span<const uint8_t> bytes, uint32_t now_ms, uint64_t peer_id) {
    auto packet = proto::decode(bytes);
    if (!packet) {
        ++stats_.rejected;
        return;
    }
    ++stats_.received;
    if (other_version(*packet, now_ms)) {
        ++stats_.rejected;
        return;
    }

    if (auto* hello = std::get_if<proto::Hello>(&packet->body)) {
        if (role_ == Role::Responder) {
            if (const auto why = refusal_for(*hello, peer_id); why != proto::Reason::Unknown) {
                refuse(*hello, why, now_ms);
                return;
            }
        }
        send(proto::Welcome{player_name_, nonce_, mod_build_}, now_ms);
        if (state_ == State::Connected && hello->nonce == peer_nonce_) {
            last_recv_ms_ = now_ms;  // a duplicate of the Hello we already answered
            return;
        }
        if (state_ == State::Connected && restarted_ && now_ms - last_restart_ms_ < kMinRestartMs) {
            return;  // restarting again so soon: ignored
        }
        last_restart_ms_ = now_ms;
        restarted_ = true;
        check_build(hello->name, hello->mod_build);
        peer_nonce_ = hello->nonce;
        if (state_ == State::Connected) {
            // Only a side in Connecting says Hello: the other end restarted.
            event("peer '" + hello->name + "' reconnected");
            remote_state_.reset();
            reliable_.reset();
        } else {
            event("connected to peer '" + hello->name + "'");
        }
        peer_name_ = hello->name;
        state_ = State::Connected;
        last_ping_ms_ = now_ms;
        last_recv_ms_ = now_ms;
        ++epoch_;
        return;
    }

    if (auto* welcome = std::get_if<proto::Welcome>(&packet->body)) {
        // A host is greeted with Hello; a Welcome to it can only be forged.
        if (role_ == Role::Responder) {
            ++stats_.rejected;
            return;
        }
        if (state_ == State::Connecting) {
            check_build(welcome->name, welcome->mod_build);
            peer_name_ = welcome->name;
            peer_nonce_ = welcome->nonce;
            state_ = State::Connected;
            last_ping_ms_ = now_ms;
            hello_attempts_ = 0;
            last_reason_ = proto::Reason::Unknown;
            ++epoch_;
            event("connected to peer '" + peer_name_ + "'");
        } else if (welcome->name != peer_name_ && (!restarted_ || now_ms - last_restart_ms_ >= kMinRestartMs)) {
            last_restart_ms_ = now_ms;
            restarted_ = true;
            // A relay announces who is on the other side when that changes:
            // a new partner, so nothing of the old one's reliable state applies.
            peer_name_ = welcome->name;
            remote_state_.reset();
            reliable_.reset();
            ++epoch_;
            event("peer is now '" + peer_name_ + "'");
        }
        last_recv_ms_ = now_ms;
        return;
    }

    if (auto* refused = std::get_if<proto::Refused>(&packet->body)) {
        // Only the side that says Hello can be refused, and only before it is in.
        if (role_ == Role::Initiator && state_ == State::Connecting) {
            on_refused(*refused, now_ms);
        } else {
            ++stats_.rejected;
        }
        return;
    }

    // The plain Bye that follows a Bye with a reason, or a reason arriving
    // after the plain one (reordered): only the reason is taken.
    if (auto* bye = std::get_if<proto::Bye>(&packet->body); bye && state_ == State::Connecting) {
        if (bye_reset_ && now_ms - bye_reset_ms_ < 1000 && last_reason_ == proto::Reason::Unknown &&
            bye->reason != proto::Reason::Unknown) {
            note_reason(bye->reason, now_ms);
        }
        return;
    }

    // Everything else only counts once the handshake is done.
    if (state_ != State::Connected) {
        ++stats_.rejected;
        return;
    }
    last_recv_ms_ = now_ms;

    if (auto* pong = std::get_if<proto::Pong>(&packet->body)) {
        const float sample = static_cast<float>(now_ms - pong->origin_ms);
        stats_.rtt_ms = stats_.rtt_ms == 0.0f ? sample : stats_.rtt_ms * 0.8f + sample * 0.2f;
        if (sample >= static_cast<float>(kSlowPingMs)) {
            slow_seen_ = true;
            slow_ms_ = now_ms;
        }
    } else if (auto* state = std::get_if<proto::PlayerState>(&packet->body)) {
        remote_state_ = *state;
        ++stats_.remote_states;
    } else if (auto* ev = std::get_if<proto::GameEvent>(&packet->body)) {
        ++stats_.events_received;
        if (static_cast<uint8_t>(ev->kind) > proto::kMaxEventKind) {
            ++stats_.unknown_kinds;  // a newer peer's event
        } else if (game_event_fn_) {
            game_event_fn_(*ev, now_ms);
        }
    } else if (auto* data = std::get_if<proto::RelData>(&packet->body)) {
        now_for_reliable_ = now_ms;
        for (auto& msg : reliable_.on_data(*data)) {
            ++stats_.reliable_received;
            if (static_cast<uint8_t>(msg.kind) > proto::kMaxRelKind) {
                ++stats_.unknown_kinds;  // acknowledged by the channel, dropped here
            } else if (reliable_fn_) {
                reliable_fn_(msg, now_ms);
            }
        }
    } else if (auto* ack = std::get_if<proto::RelAck>(&packet->body)) {
        reliable_.on_ack(*ack);
    } else if (std::holds_alternative<proto::Ping>(packet->body)) {
        send(proto::Pong{std::get<proto::Ping>(packet->body).origin_ms}, now_ms);
    } else if (auto* bye = std::get_if<proto::Bye>(&packet->body)) {
        const bool stops = role_ == Role::Initiator && proto::reason_stops_retry(bye->reason);
        event(std::string("peer said goodbye (") + proto::reason_text(bye->reason) + ")" + (stops ? "" : "; reconnecting"));
        reset_to_connecting(now_ms);
        bye_reset_ = true;
        bye_reset_ms_ = now_ms;
        note_reason(bye->reason, now_ms);
    }
}

void ClientSession::send(proto::Body body, uint32_t now_ms) {
    proto::Packet packet;
    packet.seq = next_seq_++;
    packet.send_ms = now_ms;
    packet.body = std::move(body);
    send_fn_(proto::encode(packet));
    ++stats_.sent;
}

void ClientSession::event(const std::string& text) const {
    if (event_fn_) event_fn_(text);
}

void ClientSession::reset_to_connecting(uint32_t now_ms) {
    state_ = State::Connecting;
    // A new nonce: the other side sees a reconnection and resets its side too
    // (otherwise its reliable data in flight was acknowledged and lost).
    nonce_ = std::random_device{}() | 1u;
    peer_name_.clear();
    remote_state_.reset();
    reliable_.reset();
    // Retry Hello on the next tick rather than waiting a full interval.
    started_ = false;
    bye_reset_ = false;
    last_reason_ = proto::Reason::Unknown;
    last_hello_ms_ = now_ms;
}

}  // namespace cdmp
