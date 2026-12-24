#include "common/party.h"

#include <algorithm>
#include <cstring>
#include <variant>

#include "common/client_session.h"
#include "common/room_code.h"

namespace cdmp::party {
namespace {

void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
uint32_t get32(std::span<const uint8_t> b, size_t at) {
    return b[at] | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}
std::vector<uint8_t> frame(Kind kind) {
    std::vector<uint8_t> v;
    put32(v, kMagic);
    v.push_back(kVersion);
    v.push_back(static_cast<uint8_t>(kind));
    return v;
}
bool is_party(std::span<const uint8_t> b) { return b.size() >= kHeader && get32(b, 0) == kMagic; }

// Calls fn(slot, join, datagram) for each item; false (nothing called) if the bundle is malformed.
template <class Fn>
bool each_item(std::span<const uint8_t> body, Fn&& fn) {
    for (size_t at = 0; at != body.size();) {
        if (body.size() - at < kItemHeader) return false;
        const size_t len = body[at + 2] | (size_t{body[at + 3]} << 8);
        if (body[at] >= kSlots || len == 0 || len > proto::kMaxPacketSize || body.size() - at - kItemHeader < len) return false;
        at += kItemHeader + len;
    }
    for (size_t at = 0; at != body.size();) {
        const size_t len = body[at + 2] | (size_t{body[at + 3]} << 8);
        fn(body[at], body[at + 1], body.subspan(at + kItemHeader, len));
        at += kItemHeader + len;
    }
    return true;
}

// Time since `then`; 0 if the clock reads a little earlier than that (never a huge number).
uint32_t since(uint32_t now_ms, uint32_t then_ms) {
    const auto d = static_cast<int32_t>(now_ms - then_ms);
    return d > 0 ? static_cast<uint32_t>(d) : 0;
}

static_assert(kMaxFrame + 1 + net::RoomCipher::kOverhead <= net::relay::kMaxPayload);

}  // namespace

bool Party::Bucket::take(double per_second, double burst, uint32_t now_ms) {
    if (!started) {
        started = true;
        tokens = burst;
        at_ms = now_ms;
    }
    tokens = std::min(burst, tokens + since(now_ms, at_ms) * per_second / 1000.0);
    if (static_cast<int32_t>(now_ms - at_ms) > 0) at_ms = now_ms;
    if (tokens < 1) return false;
    tokens -= 1;
    return true;
}

Party::Party(bool host, uint8_t max_guests, uint32_t id, SendFn send, DeliverFn deliver)
    : host_(host),
      max_guests_(std::clamp<uint8_t>(max_guests, 1, kSlots - 1)),
      id_(id ? id : 1),
      send_(std::move(send)),
      deliver_(std::move(deliver)) {
    if (host_) {
        own_slot_ = kHost;
    } else {
        peers_[kHost].in = true;  // as in a room of two: greet the host, whatever its build
        changes_.push_back({kHost, true});
    }
}

bool Party::reachable(uint8_t slot) const { return slot < kSlots && peers_[slot].in; }

std::vector<Party::Change> Party::take_changes() {
    std::vector<Change> out;
    out.swap(changes_);
    return out;
}

uint8_t Party::guests_in() const {
    uint8_t n = 0;
    for (uint8_t s = 1; s < kSlots; ++s) n += peers_[s].in ? 1 : 0;
    return n;
}

void Party::drop(uint8_t slot) {
    const bool was_in = peers_[slot].in;
    peers_[slot] = Peer{};
    if (was_in) changes_.push_back({slot, false});
}

// Who said it, unless the caller has yet to hear that this slot changed hands: its session is still the old one.
// Whatever is lost here is sent again (a Hello every second, reliable data until acknowledged).
void Party::deliver(uint8_t slot, std::span<const uint8_t> datagram) {
    for (const Change& c : changes_) {
        if (c.slot == slot) return;
    }
    deliver_(slot, datagram);
}

// Host: may this guest have a session? id 0 = an older build: only as the one guest of a room of two.
bool Party::admit(uint8_t slot, uint32_t id, uint32_t now_ms) {
    Peer& p = peers_[slot];
    Limits& l = limits_[slot];
    if (l.blocked || (l.held_off && since(now_ms, l.held_off_ms) < kHoldOffMs)) return false;
    if (p.in && p.id == id) return true;
    if (p.in) {
        // The same guest whose Hello came after its first greeting, or its game started again. Our session tells a
        // restart by itself, as in a room of two; the other guests get a new join number.
        if (p.id != 0 && l.joined && since(now_ms, l.join_ms) < kRejoinMs) return false;
        p.id = id;
        p.speaks = true;
        p.join = next_join_++;
        l.joined = true;
        l.join_ms = now_ms;
        want_rosters();
        return true;
    }
    const uint8_t others = guests_in();
    if (others >= max_guests_) return false;
    if (others) {
        if (id == 0) return false;
        for (uint8_t s = 1; s < kSlots; ++s) {
            if (peers_[s].in && !peers_[s].speaks) return false;  // an older build is in: a room of two
        }
    }
    p.in = true;
    p.id = id;
    p.speaks = id != 0;
    p.join = next_join_++;
    p.no_session_ms = now_ms;
    l.joined = true;
    l.join_ms = now_ms;
    changes_.push_back({slot, true});
    want_rosters();
    return true;
}

void Party::on_left(uint8_t slot) {
    if (host_) {
        if (slot == kHost || slot >= kSlots) return;
        limits_[slot].blocked = false;
        limits_[slot].seen = false;
        limits_[slot].held_off = false;
        if (!peers_[slot].in) return;
        drop(slot);
        want_rosters();
        return;
    }
    if (slot != kHost && slot != own_slot_ && slot != net::relay::kNoSlot) return;
    for (uint8_t s = 1; s < kSlots; ++s) drop(s);
    peers_[kHost].speaks = false;
    peers_[kHost].out.clear();
    own_slot_ = net::relay::kNoSlot;
    host_id_ = 0;
    hello_sent_ = false;
    hello_tries_ = 0;
}

void Party::note_session(uint8_t slot, bool connected, uint32_t now_ms) {
    if (!host_ || slot == kHost || slot >= kSlots || !peers_[slot].in) return;
    Peer& p = peers_[slot];
    if (p.session != connected) {
        p.session = connected;
        p.no_session_ms = now_ms;
        want_rosters();
    }
}

void Party::block(uint8_t slot) {
    if (!host_ || slot == kHost || slot >= kSlots) return;
    limits_[slot].blocked = true;
    if (!peers_[slot].in) return;
    flush(slot);  // the session's answer, saying why
    drop(slot);
    want_rosters();
}

void Party::on_frame(uint8_t from, std::span<const uint8_t> bytes, uint32_t now_ms) {
    if (from >= kSlots || (host_ ? from == kHost : from != kHost)) return;
    if (!is_party(bytes)) {
        if (host_) {
            plain_to_host(from, bytes, now_ms);
        } else {
            deliver(kHost, bytes);
        }
        return;
    }
    if (bytes[4] != kVersion) return;  // a later version of these frames
    const auto kind = static_cast<Kind>(bytes[5]);
    if (host_) {
        host_frame(from, kind, bytes.subspan(kHeader), now_ms);
    } else {
        guest_frame(kind, bytes.subspan(kHeader));
    }
}

// Host: a proto datagram outside our frames: a room of two, an older build, or a new one before our roster.
void Party::plain_to_host(uint8_t from, std::span<const uint8_t> bytes, uint32_t now_ms) {
    Limits& l = limits_[from];
    if (!l.to_host.take(kToHostPerSecond, kToHostBurst, now_ms)) {
        ++stats_.host_limited;
        return;
    }
    if (!peers_[from].in) {
        // Only a Hello of our protocol: another version would never connect and would keep the place.
        const auto packet = proto::decode(bytes);
        if (!packet || packet->version != proto::kVersion || !std::holds_alternative<proto::Hello>(packet->body)) return;
        if (l.blocked) return;  // its session already told it why
        if (!l.seen) {
            l.seen = true;
            l.first_seen_ms = now_ms;
        }
        if (!admit(from, 0, now_ms)) {
            // No place, or an older build in a room that has others. A new build's own Hello may still be on its
            // way: say nothing at first, then why, at most once a second.
            const bool wait = guests_in() < max_guests_ && since(now_ms, l.first_seen_ms) < kOldGuestMs;
            if (!wait && (!l.refuse_sent || since(now_ms, l.refuse_ms) >= 1000)) {
                l.refuse_sent = true;
                l.refuse_ms = now_ms;
                transmit(from, ClientSession::refusal_packet(proto::Reason::RoomFull), 1);
            }
            return;
        }
    }
    deliver(from, bytes);
}

void Party::host_frame(uint8_t from, Kind kind, std::span<const uint8_t> body, uint32_t now_ms) {
    if (kind == Kind::Hello) {
        if (body.size() < 4 || get32(body, 0) == 0) {
            ++stats_.malformed;
            return;
        }
        if (!admit(from, get32(body, 0), now_ms)) return;
        limits_[from].roster_wanted = true;  // it may have missed the last one
        return;
    }
    if (kind != Kind::Bundle || !peers_[from].in || !peers_[from].speaks) return;
    const bool ok = each_item(body, [&](uint8_t to, uint8_t join, std::span<const uint8_t> datagram) {
        if (to == kHost) {
            if (limits_[from].to_host.take(kToHostPerSecond, kToHostBurst, now_ms)) {
                deliver(from, datagram);
            } else {
                ++stats_.host_limited;
            }
            return;
        }
        const Peer& q = peers_[to];
        if (to == from || !q.in || !q.speaks || !q.session || !peers_[from].session) return;
        if (static_cast<uint8_t>(q.join) != join) return;  // meant for whoever was there before
        if (!limits_[from].to_guest[to].take(kForwardPerSecond, kForwardBurst, now_ms)) {
            ++stats_.forward_limited;
            return;
        }
        ++stats_.forwarded;
        queue_between_guests(to, from, static_cast<uint8_t>(peers_[from].join), from, datagram, now_ms);
    });
    if (!ok) ++stats_.malformed;
}

void Party::guest_frame(Kind kind, std::span<const uint8_t> body) {
    if (kind == Kind::Roster) {
        on_roster(body);
    } else if (kind == Kind::Bundle) {
        const bool ok = each_item(body, [&](uint8_t who, uint8_t join, std::span<const uint8_t> datagram) {
            if (reachable(who) && (who == kHost || static_cast<uint8_t>(peers_[who].join) == join)) deliver(who, datagram);
        });
        if (!ok) ++stats_.malformed;
    }
}

void Party::on_roster(std::span<const uint8_t> body) {
    constexpr size_t kFixed = 14;
    const auto bad = [&] { ++stats_.malformed; };
    if (body.size() < kFixed || body[13] >= kSlots || body.size() != kFixed + size_t{body[13]} * 5) return bad();
    const uint8_t ours = body[12];
    std::array<uint32_t, kSlots> joins{};
    if (ours == kHost || ours >= kSlots || get32(body, 4) == 0) return bad();
    for (size_t i = 0; i < body[13]; ++i) {
        const uint8_t slot = body[kFixed + i * 5];
        const uint32_t join = get32(body, kFixed + 1 + i * 5);
        if (slot == kHost || slot >= kSlots || slot == ours || join == 0 || joins[slot]) return bad();
        joins[slot] = join;
    }
    if (get32(body, 0) != id_) return;  // for whoever had our place before
    const uint32_t host_id = get32(body, 4), serial = get32(body, 8);
    if (host_id == host_id_ && static_cast<int32_t>(serial - serial_) <= 0) return;  // overtaken by a newer one
    host_id_ = host_id;
    serial_ = serial;
    own_slot_ = ours;
    peers_[kHost].speaks = true;
    for (uint8_t s = 1; s < kSlots; ++s) {
        if (peers_[s].join == joins[s]) continue;
        drop(s);
        if (!joins[s]) continue;
        peers_[s].in = true;
        peers_[s].speaks = true;
        peers_[s].join = joins[s];
        changes_.push_back({s, true});
    }
}

bool Party::send(uint8_t to, std::span<const uint8_t> datagram, uint32_t now_ms) {
    if (!reachable(to) || to == own_slot_ || datagram.empty() || datagram.size() > proto::kMaxPacketSize) return false;
    if (host_) {
        if (guests_in() < 2 || !peers_[to].speaks) {
            transmit(to, datagram, 1);  // a room of two: byte for byte what it always was
        } else {
            queue(to, kHost, 0, datagram, now_ms);
        }
        return true;
    }
    bool others = false;
    for (uint8_t s = 1; s < kSlots; ++s) others = others || peers_[s].in;
    if (!others) {
        transmit(kHost, datagram, 1);
    } else if (to == kHost) {
        queue(kHost, kHost, 0, datagram, now_ms);
    } else {
        queue_between_guests(kHost, to, static_cast<uint8_t>(peers_[to].join), own_slot_, datagram, now_ms);
    }
    return true;
}

// Adds a datagram to the bundle for `via`; tag and join: for whom (guest) or from whom (host).
void Party::queue(uint8_t via, uint8_t tag, uint8_t join, std::span<const uint8_t> datagram, uint32_t now_ms) {
    Peer& p = peers_[via];
    if (!p.out.empty() && p.out.size() + kItemHeader + datagram.size() > kMaxFrame) flush(via);
    if (p.out.empty()) {
        p.out = frame(Kind::Bundle);
        p.out_since_ms = now_ms;
    }
    p.out.push_back(tag);
    p.out.push_back(join);
    p.out.push_back(static_cast<uint8_t>(datagram.size() & 0xFF));
    p.out.push_back(static_cast<uint8_t>(datagram.size() >> 8));
    p.out.insert(p.out.end(), datagram.begin(), datagram.end());
    ++stats_.datagrams_out;
}

void Party::queue_between_guests(uint8_t via, uint8_t tag, uint8_t join, uint8_t who, std::span<const uint8_t> datagram,
                                 uint32_t now_ms) {
    constexpr size_t kTypeAt = 6;  // proto header: magic u32 | version u16 | type u8
    const bool greeting = datagram.size() > kTypeAt && (datagram[kTypeAt] == static_cast<uint8_t>(proto::Type::Hello) ||
                                                        datagram[kTypeAt] == static_cast<uint8_t>(proto::Type::Welcome));
    if (greeting && who < kSlots && limits_[who].greetings.take(kGreetingsPerSecond, kGreetingsBurst, now_ms)) {
        flush(via);
        queue(via, tag, join, datagram, now_ms);
        flush(via);
    }
    queue(via, tag, join, datagram, now_ms);
}

void Party::flush(uint8_t via) {
    Peer& p = peers_[via];
    if (p.out.empty()) return;
    std::vector<uint8_t> f;
    f.swap(p.out);
    transmit(via, f, 0);
}

void Party::transmit(uint8_t to, std::span<const uint8_t> f, size_t datagrams) {
    ++stats_.frames_out;
    stats_.datagrams_out += datagrams;
    send_(to, f);
}

void Party::want_rosters() {
    for (Limits& l : limits_) l.roster_wanted = true;
}

void Party::send_roster(uint8_t to) {
    auto f = frame(Kind::Roster);
    put32(f, peers_[to].id);
    put32(f, id_);
    put32(f, ++serial_);
    f.push_back(to);
    const size_t count = f.size();
    f.push_back(0);
    for (uint8_t s = 1; s < kSlots; ++s) {
        // Only guests whose session with the host is up: one it refused or never heard again is not passed on.
        if (s == to || !peers_[s].in || !peers_[s].speaks || !peers_[s].session || !peers_[to].session) continue;
        ++f[count];
        f.push_back(s);
        put32(f, peers_[s].join);
    }
    transmit(to, f, 0);
}

void Party::drop_without_session(uint8_t slot, uint32_t now_ms) {
    drop(slot);
    limits_[slot].held_off = true;
    limits_[slot].held_off_ms = now_ms;
    want_rosters();
}

void Party::tick(uint32_t now_ms) {
    if (host_) {
        for (uint8_t s = 1; s < kSlots; ++s) {
            Peer& p = peers_[s];
            if (!p.in) continue;
            if (!p.session && since(now_ms, p.no_session_ms) >= kNoSessionMs) {
                drop_without_session(s, now_ms);
                continue;
            }
            Limits& l = limits_[s];
            if (p.speaks && l.roster_wanted && (!l.roster_sent || since(now_ms, l.roster_ms) >= kRosterMs)) {
                l.roster_wanted = false;
                l.roster_sent = true;
                l.roster_ms = now_ms;
                send_roster(s);
            }
        }
    } else if (!hello_sent_ || since(now_ms, hello_ms_) >= (own_slot_ == net::relay::kNoSlot && hello_tries_ < kHelloFastTries
                                                                ? kHelloFastMs
                                                                : kHelloMs)) {
        hello_sent_ = true;
        hello_ms_ = now_ms;
        ++hello_tries_;
        auto f = frame(Kind::Hello);
        put32(f, id_);
        transmit(kHost, f, 0);
    }
    for (uint8_t s = 0; s < kSlots; ++s) {
        if (!peers_[s].out.empty() && since(now_ms, peers_[s].out_since_ms) >= kFlushMs) flush(s);
    }
}

}  // namespace cdmp::party
