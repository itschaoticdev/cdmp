#include "common/relay_transport.h"

#include <algorithm>
#include <bit>

#include "common/clock.h"

namespace cdmp::net {

namespace {

constexpr uint32_t kJoinEveryMs = 2000;      // keeps the slot and the NAT mapping alive
constexpr uint32_t kJoinRetryMs = 500;       // until the relay answers at all
constexpr uint32_t kRefusedStepMs = 1000;    // refused (full, no host...): 1 s x refusals...
constexpr uint32_t kRefusedMaxMs = 5000;     // ...up to 5 s; kicked or banned: no more Joins
constexpr uint32_t kRelaySilentMs = 10000;   // no answer for this long = not joined any more
constexpr uint32_t kFirstJoinsV2 = 3;        // version-2 Joins before trying version 1 too

}  // namespace

bool RelayTransport::open(const Endpoint& relay, const std::string& code, bool host, const Options& opt) {
    if (!sock_.open(0, /*loopback_only=*/relay.is_loopback())) return false;
    relay_ = relay;
    code_ = code;
    host_ = host;
    opt_ = opt;
    max_guests_ = std::clamp<uint8_t>(opt.max_guests, 1, relay::kMaxGuests);
    opt_.max_guests = max_guests_;
    version_ = 0;
    secrets_ = derive_room_secrets(code);
    if (!cipher_.init(secrets_, host ? RoomCipher::Direction::HostToGuest : RoomCipher::Direction::GuestToHost)) {
        return false;
    }
    if (host) {
        for (uint8_t i = 1; i < relay::kSlots; ++i) {
            if (!open_[i].init(secrets_, RoomCipher::Direction::HostToGuest)) return false;
        }
    }
    scratch_.reserve(relay::kHeader + relay::kMaxPayload);
    return true;
}

bool RelayTransport::peer_present() const {
    return host_ ? (mask_ & 0x0E) != 0 : (mask_ & 0x01) != 0;
}

uint8_t RelayTransport::guests() const { return static_cast<uint8_t>(std::popcount(static_cast<unsigned>(mask_ & 0x0E))); }

bool RelayTransport::send(const PeerAddr& to, std::span<const uint8_t> data) {
    if (to.kind != PeerAddr::Kind::Relay || !joined_) return false;
    uint8_t target = relay::kHostSlot;
    if (host_) {
        if (to.value == 0) {
            target = relay::kAllGuests;
            if (!peer_present()) return false;
        } else {
            if (to.value >= relay::kSlots || !(mask_ & (1u << to.value))) return false;
            target = static_cast<uint8_t>(to.value);
            if (version_ == relay::kVersion && target != 1) return false;  // an old relay knows one guest
        }
    } else if (to.value != 0 || !peer_present()) {
        return false;  // a guest only talks to the host
    }
    const bool v2 = version_ == relay::kVersionRooms;
    if (data.size() + RoomCipher::kOverhead + (v2 ? 1 : 0) > relay::kMaxPayload) return false;
    scratch_.clear();
    if (v2) scratch_.push_back(target);
    if (!cipher_.seal(data, scratch_)) return false;
    return sock_.send_to(relay_, relay::encode(relay::Type::Data, secrets_.room_id, scratch_, version_));
}

void RelayTransport::set_mask(uint8_t mask) {
    mask &= (1u << relay::kSlots) - 1;
    const uint8_t changed = mask_ ^ mask;
    for (uint8_t i = 0; i < relay::kSlots; ++i) {
        if (!(changed & (1u << i)) || i == slot_) continue;
        const bool joined = (mask & (1u << i)) != 0;
        events_.push_back({i, joined});
        // A new guest in a slot has a new cipher session: start its window afresh.
        if (host_ && i != relay::kHostSlot) open_[i].init(secrets_, RoomCipher::Direction::HostToGuest);
    }
    mask_ = mask;
}

std::vector<RelayTransport::SlotEvent> RelayTransport::take_slot_events() {
    std::vector<SlotEvent> out;
    out.swap(events_);
    return out;
}

bool RelayTransport::handle(std::span<const uint8_t> bytes, std::span<uint8_t> buf, size_t& n, uint8_t& from_slot) {
    auto frame = relay::decode(bytes);
    if (!frame || frame->room != secrets_.room_id) return false;
    // Locked on one version: a late answer to a Join of the other is ignored.
    if (version_ != 0 && frame->version != version_) return false;
    if (opt_.version != 0 && frame->version != opt_.version) return false;
    last_heard_ms_ = now_ms_;
    const bool v2 = frame->version == relay::kVersionRooms;
    const uint8_t mine = host_ ? 0x01 : 0x02;     // version 1: host = slot 0, guest = slot 1
    const uint8_t theirs = host_ ? 0x02 : 0x01;
    switch (frame->type) {
        case relay::Type::JoinAck: {
            if (!v2) {
                if (frame->body.size() < 2) return false;
                version_ = relay::kVersion;
                other_guests_ = 0;
                note_status(static_cast<relay::Status>(frame->body[0]));
                joined_ = last_status_ == relay::Status::Ok;
                slot_ = joined_ ? (host_ ? relay::kHostSlot : 1) : relay::kNoSlot;
                max_guests_ = 1;
                set_mask(joined_ ? static_cast<uint8_t>(mine | (frame->body[1] ? theirs : 0)) : 0);
                return false;
            }
            auto a = relay::parse_join_ack_v2(frame->body);
            if (!a) return false;
            version_ = relay::kVersionRooms;
            other_guests_ = a->other_guests;
            note_status(a->status);
            joined_ = a->status == relay::Status::Ok && a->slot < relay::kSlots;
            slot_ = joined_ ? a->slot : relay::kNoSlot;
            if (joined_ && a->max_guests) max_guests_ = a->max_guests;
            if (a->token != token_) {
                token_ = a->token;
                join_now_ = joined_;  // echo it once in: the relay then sends us broadcasts too
            }
            set_mask(joined_ ? a->mask : 0);
            return false;
        }
        case relay::Type::Peer: {
            if (!joined_) return false;
            if (!v2) {
                if (frame->body.empty()) return false;
                set_mask(static_cast<uint8_t>(mine | (frame->body[0] ? theirs : 0)));
                return false;
            }
            if (auto p = relay::parse_peer_v2(frame->body)) set_mask(static_cast<uint8_t>(p->mask | (1u << slot_)));
            return false;
        }
        case relay::Type::Forward: {
            std::span<const uint8_t> sealed = frame->body;
            from_slot = host_ ? 1 : relay::kHostSlot;
            if (v2) {
                if (frame->body.empty()) return false;
                from_slot = frame->body[0];
                sealed = frame->body.subspan(1);
            }
            std::optional<size_t> len;
            if (!host_ && from_slot == relay::kHostSlot) {
                len = cipher_.open(sealed, buf);
            } else if (host_ && from_slot >= 1 && from_slot < relay::kSlots) {
                len = open_[from_slot].open(sealed, buf);
            }
            if (!len) return false;  // not from a player of this room, or replayed
            n = *len;
            return true;
        }
        default:
            return false;
    }
}

std::optional<size_t> RelayTransport::recv(PeerAddr& from, std::span<uint8_t> buf, int timeout_ms) {
    uint8_t raw[relay::kHeader + relay::kMaxPayload];
    // Control frames (acks, peer events) are handled here and never returned,
    // so keep reading until data arrives or the time is up.
    const uint32_t deadline = cdmp::now_ms() + static_cast<uint32_t>(timeout_ms);
    for (;;) {
        const int32_t left = static_cast<int32_t>(deadline - cdmp::now_ms());
        Endpoint ep;
        auto got = sock_.recv_from(ep, raw, left > 0 ? left : 0);
        if (!got) return std::nullopt;
        size_t n = 0;
        uint8_t slot = 0;
        if (ep == relay_ && handle({raw, *got}, buf, n, slot)) {
            from = host_ ? PeerAddr::relay_slot(slot) : PeerAddr::relay();
            return n;
        }
    }
}

void RelayTransport::send_join() {
    uint8_t v = opt_.version ? opt_.version : version_;
    if (v == 0) {
        // Not answered yet: a few version-2 Joins, then both in turn, so an
        // old relay (version 1 only) still lets us in.
        v = (join_attempts_ < kFirstJoinsV2 || join_attempts_ % 2 == 0) ? relay::kVersionRooms : relay::kVersion;
        ++join_attempts_;
    }
    const auto role = host_ ? relay::Role::Host : relay::Role::Guest;
    sock_.send_to(relay_, v == relay::kVersionRooms
                              ? relay::encode_join_v2(secrets_.room_id, role, opt_.max_guests, token_)
                              : relay::encode_join(secrets_.room_id, role));
}

void RelayTransport::note_status(relay::Status st) {
    last_status_ = st;
    if (st == relay::Status::Ok) {
        refusals_ = 0;
        return;
    }
    ++refusals_;
    // Removed by the host: asking again cannot help (and a kick without a
    // ban would let us straight back in). Until retry_again().
    if (st == relay::Status::Kicked || st == relay::Status::Banned) stopped_ = true;
}

void RelayTransport::retry_again() {
    stopped_ = false;
    refusals_ = 0;
    last_join_ms_ = 0;
}

void RelayTransport::fall_back() {
    const Endpoint to = *opt_.fallback;
    opt_.fallback.reset();  // once, whether it works or not
    // The socket for a relay on this PC cannot reach any other.
    if (!sock_.open(0, /*loopback_only=*/to.is_loopback())) {
        sock_.open(0, /*loopback_only=*/true);
        return;
    }
    relay_ = to;
    fell_back_ = true;
    version_ = 0;
    join_attempts_ = 0;
    last_join_ms_ = 0;
    first_poll_ms_ = now_ms_;  // the new one gets its own time to answer
}

void RelayTransport::poll(uint32_t now_ms) {
    now_ms_ = now_ms;
    if (!polled_) {
        polled_ = true;
        first_poll_ms_ = now_ms;
    }
    if (joined_ && last_heard_ms_ && now_ms - last_heard_ms_ > kRelaySilentMs) {
        joined_ = false;
        set_mask(0);
    }
    // Never answered: a relay on this PC that did answer once may be restarting, and the friend waits there.
    if (opt_.fallback && last_heard_ms_ == 0 && local_relay_silent()) fall_back();
    if (peer_present()) someone_came_ = true;
    if (!host_ || !joined_ || someone_came_ || !relay_.is_loopback()) {
        alone_running_ = local_alone_ = false;
    } else if (!alone_running_) {
        alone_running_ = true;
        alone_from_ms_ = now_ms;
    } else if (now_ms - alone_from_ms_ >= kLocalAloneMs) {
        local_alone_ = true;
    }
    if (stopped_) return;
    const uint32_t every = joined_ ? kJoinEveryMs
                           : refusals_ ? std::min(kRefusedStepMs * refusals_, kRefusedMaxMs)
                                       : kJoinRetryMs;
    if (join_now_ || last_join_ms_ == 0 || now_ms - last_join_ms_ >= every) {
        join_now_ = false;
        last_join_ms_ = now_ms ? now_ms : 1;
        send_join();
    }
}

bool RelayTransport::kick(uint8_t slot, uint16_t minutes) {
    if (!host_ || !joined_ || version_ != relay::kVersionRooms || slot < 1 || slot >= relay::kSlots) return false;
    return sock_.send_to(relay_, relay::encode_kick(secrets_.room_id, slot,
                                                    std::min<uint16_t>(minutes, relay::kMaxBanMinutes)));
}

void RelayTransport::leave() {
    if (joined_) sock_.send_to(relay_, relay::encode(relay::Type::Leave, secrets_.room_id, {}, version_));
    joined_ = false;
    mask_ = 0;
}

std::string RelayTransport::status() const {
    std::string s = "relay " + relay_.str() + " room " + format_room_code(code_);
    if (!joined_) {
        s += last_status_ == relay::Status::Ok ? " (reaching the relay)"
                                               : std::string(" (") + relay::status_text(last_status_) + ")";
        if (last_status_ == relay::Status::NoHost && other_guests_) {
            s += " [" + std::to_string(other_guests_) + " other guest(s) wait on this code too: nobody picked Host]";
        }
    } else if (host_ && guests() > 1) {
        s += " (" + std::to_string(guests()) + " other players in the room)";
    } else {
        s += peer_present() ? " (other player in the room)" : " (waiting for the other player)";
    }
    if (version_ == relay::kVersion) s += " [relay protocol 1]";
    return s;
}

}  // namespace cdmp::net
