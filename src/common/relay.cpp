#include "common/relay.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <random>

namespace cdmp::net::relay {

namespace {

constexpr uint8_t kMagic[3] = {'C', 'D', 'R'};

void put_u64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint64_t get_u64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return v;
}
uint64_t rotl(uint64_t x, int b) { return (x << b) | (x >> (64 - b)); }

}  // namespace

const char* status_text(Status s) {
    switch (s) {
        case Status::Ok: return "ok";
        case Status::RoomTaken: return "someone else is hosting this room";
        case Status::NoHost: return "nobody is hosting this room yet";
        case Status::RoomFull: return "the room is full";
        case Status::Busy: return "the relay is full, try again later";
        case Status::Kicked: return "the host removed you from this room";
        case Status::Banned: return "the host banned you from this room for a while";
    }
    return "unknown";
}

const char* status_advice(Status s, bool english) {
    switch (s) {
        case Status::Ok: return "";
        case Status::RoomTaken:
            return english ? "Someone else is already hosting this room code. One player hosts, the other joins as guest."
                           : "Otra persona ya aloja este codigo de sala. Uno aloja, el otro entra como invitado.";
        case Status::NoHost:
            return english ? "Nobody is hosting this room yet. The other player must start as HOST with the same room code."
                           : "Nadie aloja esta sala todavia. El otro jugador debe iniciar como HOST con el mismo codigo.";
        case Status::RoomFull:
            // 12-13 (vince, rex00, lexar): a third friend waited on "This room is full." with no
            // reason; a CDMP room is host + 1 guest.
            return english ? "This room already has its two players (CDMP co-op is host + 1 guest). A third "
                             "player needs another room code with its own host."
                           : "Esta sala ya tiene sus dos jugadores (CDMP es anfitrion + 1 invitado). Un tercer "
                             "jugador necesita otro codigo de sala con su propio anfitrion.";
        case Status::Busy:
            return english ? "The relay is full right now; it keeps trying." : "El relay esta lleno; se sigue intentando.";
        case Status::Kicked:
            return english ? "The host removed you from this room." : "El anfitrion te saco de esta sala.";
        case Status::Banned:
            return english ? "The host removed you from this room for a while." : "El anfitrion te saco de esta sala por un tiempo.";
    }
    return "";
}

const char* waiting_guests_advice(bool english) {
    return english ? "Your friend is in this room too, also as a GUEST, so nobody is hosting. One of you must start as "
                     "HOST with the same room code."
                   : "Tu amigo tambien esta en esta sala como INVITADO, asi que nadie aloja. Uno de los dos debe iniciar "
                     "como HOST con el mismo codigo.";
}

const char* alone_guest_advice(bool english) {
    return english ? "Still nobody hosting after 5 minutes. Check that your friend started as HOST with exactly this "
                     "room code - or find a partner in the CDMP Discord, channel #find-co-op-partner."
                   : "Nadie aloja todavia tras 5 minutos. Comprueba que tu amigo inicio como HOST con este mismo "
                     "codigo - o busca companero en el Discord de CDMP, canal #find-co-op-partner.";
}

std::optional<Frame> decode(std::span<const uint8_t> bytes) {
    if (bytes.size() < kHeader || bytes.size() > kHeader + kMaxPayload) return std::nullopt;
    if (std::memcmp(bytes.data(), kMagic, 3) != 0) return std::nullopt;
    if (bytes[3] != kVersion && bytes[3] != kVersionRooms) return std::nullopt;
    Frame f;
    f.version = bytes[3];
    f.type = static_cast<Type>(bytes[4]);
    std::memcpy(f.room.data(), bytes.data() + 5, f.room.size());
    f.body = bytes.subspan(kHeader);
    return f;
}

std::vector<uint8_t> encode(Type type, const RoomId& room, std::span<const uint8_t> body, uint8_t version) {
    std::vector<uint8_t> out(kHeader + body.size());
    std::memcpy(out.data(), kMagic, 3);
    out[3] = version;
    out[4] = static_cast<uint8_t>(type);
    std::memcpy(out.data() + 5, room.data(), room.size());
    if (!body.empty()) std::memcpy(out.data() + kHeader, body.data(), body.size());
    return out;
}

std::vector<uint8_t> encode_join(const RoomId& room, Role role) {
    std::vector<uint8_t> body(kJoinSize - kHeader, 0);
    body[0] = static_cast<uint8_t>(role);
    return encode(Type::Join, room, body);
}

std::vector<uint8_t> encode_join_v2(const RoomId& room, Role role, uint8_t max_guests, uint64_t token) {
    std::vector<uint8_t> body(kJoinSize - kHeader, 0);
    body[0] = static_cast<uint8_t>(role);
    body[1] = role == Role::Host ? max_guests : 0;
    put_u64(body.data() + 2, token);
    return encode(Type::Join, room, body, kVersionRooms);
}

std::vector<uint8_t> encode_kick(const RoomId& room, uint8_t slot, uint16_t minutes) {
    const uint8_t body[3] = {slot, static_cast<uint8_t>(minutes), static_cast<uint8_t>(minutes >> 8)};
    return encode(Type::Kick, room, body, kVersionRooms);
}

std::optional<JoinAckV2> parse_join_ack_v2(std::span<const uint8_t> body) {
    if (body.size() < 12) return std::nullopt;
    JoinAckV2 a;
    a.status = static_cast<Status>(body[0]);
    a.slot = body[1];
    a.mask = body[2];
    a.max_guests = body[3];
    a.token = get_u64(body.data() + 4);
    if (body.size() >= 13 && a.status == Status::NoHost) a.other_guests = body[12];
    return a;
}

std::optional<PeerV2> parse_peer_v2(std::span<const uint8_t> body) {
    if (body.size() < 3 || body[0] >= kSlots) return std::nullopt;
    return PeerV2{body[0], body[1] != 0, body[2]};
}

uint64_t siphash24(uint64_t k0, uint64_t k1, std::span<const uint8_t> data) {
    uint64_t v0 = 0x736f6d6570736575ULL ^ k0;
    uint64_t v1 = 0x646f72616e646f6dULL ^ k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ k0;
    uint64_t v3 = 0x7465646279746573ULL ^ k1;
    auto round = [&] {
        v0 += v1; v1 = rotl(v1, 13); v1 ^= v0; v0 = rotl(v0, 32);
        v2 += v3; v3 = rotl(v3, 16); v3 ^= v2;
        v0 += v3; v3 = rotl(v3, 21); v3 ^= v0;
        v2 += v1; v1 = rotl(v1, 17); v1 ^= v2; v2 = rotl(v2, 32);
    };
    const size_t n = data.size();
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const uint64_t m = get_u64(data.data() + i);
        v3 ^= m;
        round();
        round();
        v0 ^= m;
    }
    uint64_t b = static_cast<uint64_t>(n) << 56;
    for (size_t j = 0; i + j < n; ++j) b |= static_cast<uint64_t>(data[i + j]) << (8 * j);
    v3 ^= b;
    round();
    round();
    v0 ^= b;
    v2 ^= 0xff;
    round();
    round();
    round();
    round();
    return v0 ^ v1 ^ v2 ^ v3;
}

RelayCore::RelayCore() {
    std::random_device rd;
    k0_ = (static_cast<uint64_t>(rd()) << 32) | rd();
    k1_ = (static_cast<uint64_t>(rd()) << 32) | rd();
}

uint8_t RelayCore::Room::mask() const {
    uint8_t m = 0;
    for (size_t i = 0; i < slots.size(); ++i) {
        if (slots[i].used) m |= static_cast<uint8_t>(1u << i);
    }
    return m;
}

uint64_t RelayCore::key_of(const RoomId& id) {
    uint64_t k;
    std::memcpy(&k, id.data(), sizeof k);
    return k;
}

uint64_t RelayCore::key_of(const Endpoint& ep) {
    return (static_cast<uint64_t>(ep.ip) << 16) | ep.port;
}

int RelayCore::slot_of(const Room& room, const Endpoint& ep) {
    for (int i = 0; i < kSlots; ++i) {
        if (room.slots[i].used && room.slots[i].ep == ep) return i;
    }
    return -1;
}

uint64_t RelayCore::token_for(const Endpoint& ep, const RoomId& room) const {
    uint8_t data[8 + 4 + 2];
    std::memcpy(data, room.data(), 8);
    std::memcpy(data + 8, &ep.ip, 4);
    std::memcpy(data + 12, &ep.port, 2);
    const uint64_t t = siphash24(k0_, k1_, data);
    return t ? t : 1;  // 0 means "no token yet"
}

size_t RelayCore::bans() const {
    size_t n = 0;
    for (const auto& kv : bans_) n += kv.second.size();
    return n;
}

bool RelayCore::allow(const Endpoint& from, uint32_t now_ms) {
    // Bounded: a flood from many spoofed sources must not grow this forever.
    if (buckets_.size() > 4 * kMaxRooms) {
        std::erase_if(buckets_, [&](const auto& kv) { return now_ms - kv.second.last_ms > 10000; });
        if (buckets_.size() > 4 * kMaxRooms) buckets_.clear();
    }
    Bucket& b = buckets_[key_of(from)];
    if (b.last_ms != 0) {
        b.tokens = std::min(kBurst, b.tokens + (now_ms - b.last_ms) * kPacketsPerSecond / 1000.0);
    }
    b.last_ms = now_ms ? now_ms : 1;
    if (b.tokens < 1) return false;
    b.tokens -= 1;
    return true;
}

bool RelayCore::banned(uint64_t room_key, uint32_t ip, uint32_t now_ms) const {
    auto it = bans_.find(room_key);
    if (it == bans_.end()) return false;
    for (const Ban& b : it->second) {
        if (b.ip == ip && static_cast<int32_t>(b.until_ms - now_ms) > 0) return true;
    }
    return false;
}

void RelayCore::add_ban(uint64_t room_key, uint32_t ip, uint32_t until_ms, uint32_t now_ms) {
    auto expired = [&](const Ban& b) { return static_cast<int32_t>(b.until_ms - now_ms) <= 0; };
    if (!bans_.contains(room_key) && bans_.size() >= kMaxRooms) {
        std::erase_if(bans_, [&](auto& kv) {
            std::erase_if(kv.second, expired);
            return kv.second.empty();
        });
        if (bans_.size() >= kMaxRooms) return;  // bounded; the kick itself still happened
    }
    auto& list = bans_[room_key];
    std::erase_if(list, expired);
    for (Ban& b : list) {
        if (b.ip == ip) {
            if (static_cast<int32_t>(until_ms - b.until_ms) > 0) b.until_ms = until_ms;
            return;
        }
    }
    if (list.size() >= kMaxBansPerRoom) {
        // The one that ends first makes way.
        auto first = std::min_element(list.begin(), list.end(), [&](const Ban& a, const Ban& b) {
            return static_cast<int32_t>(a.until_ms - b.until_ms) < 0;
        });
        *first = Ban{ip, until_ms};
        return;
    }
    list.push_back({ip, until_ms});
}

void RelayCore::on_datagram(const Endpoint& from, std::span<const uint8_t> bytes, uint32_t now_ms,
                            std::vector<Out>& out) {
    auto frame = decode(bytes);
    if (!frame) {
        ++stats_.dropped;
        return;
    }
    if (!allow(from, now_ms)) {
        ++stats_.rate_limited;
        return;
    }
    switch (frame->type) {
        case Type::Join: {
            if (bytes.size() < kJoinSize || (frame->body[0] != 1 && frame->body[0] != 2)) {
                ++stats_.dropped;
                return;
            }
            JoinReq req;
            req.role = static_cast<Role>(frame->body[0]);
            req.version = frame->version;
            if (req.version == kVersionRooms) {
                req.max_guests = std::clamp<uint8_t>(frame->body[1], 1, kMaxGuests);
                req.token = get_u64(frame->body.data() + 2);
            }
            join(from, frame->room, req, now_ms, out);
            return;
        }
        case Type::Leave:
            leave(from, out);
            return;
        case Type::Data:
            data(from, *frame, now_ms, out);
            return;
        case Type::Kick:
            if (frame->version == kVersionRooms) {
                kick(from, *frame, now_ms, out);
                return;
            }
            ++stats_.dropped;
            return;
        default:
            ++stats_.dropped;
            return;
    }
}

std::vector<uint8_t> RelayCore::join_ack(const Room* room, const Endpoint& to, const RoomId& id, uint8_t version,
                                         Role role, Status st, uint8_t slot, uint8_t others) const {
    if (version == kVersion) {
        // Exactly what a 0.4.x client expects: is "the other player" there?
        bool peer = false;
        if (room) peer = role == Role::Host ? room->any_guest() : room->slots[kHostSlot].used;
        const uint8_t body[2] = {static_cast<uint8_t>(st), static_cast<uint8_t>(peer)};
        return encode(Type::JoinAck, id, body);
    }
    uint8_t body[13];
    body[0] = static_cast<uint8_t>(st);
    body[1] = slot;
    body[2] = room ? room->mask() : 0;
    body[3] = room ? room->max_guests : 0;
    put_u64(body + 4, token_for(to, id));
    body[12] = others;
    // Older clients read the first 12 bytes only.
    return encode(Type::JoinAck, id, std::span<const uint8_t>(body, st == Status::NoHost ? 13 : 12), kVersionRooms);
}

void RelayCore::notify(const Room& room, int slot, bool present, std::vector<Out>& out, bool v2_only) {
    const uint8_t bit = static_cast<uint8_t>(1u << slot);
    const uint8_t mask = present ? (room.mask() | bit) : (room.mask() & ~bit);
    for (int i = 0; i < kSlots; ++i) {
        const Slot& s = room.slots[i];
        if (i == slot || !s.used) continue;
        if (s.version == kVersionRooms) {
            const uint8_t body[3] = {static_cast<uint8_t>(slot), static_cast<uint8_t>(present), mask};
            out.push_back({s.ep, encode(Type::Peer, room.id, body, kVersionRooms)});
        } else if (!v2_only) {
            // A version-1 host only knows "a guest"; a version-1 guest only the host.
            uint8_t v;
            if (i == kHostSlot) v = (mask & 0xFE) != 0;
            else if (slot == kHostSlot) v = present;
            else continue;
            out.push_back({s.ep, encode(Type::Peer, room.id, {&v, 1})});
        }
    }
}

void RelayCore::set_slot(Room& room, int slot, const Endpoint& ep, const JoinReq& req, uint32_t now_ms) {
    Slot& s = room.slots[slot];
    if (s.used) {
        room_of_.erase(key_of(s.ep));
        if (slot == kHostSlot && --hosted_per_ip_[s.ep.ip] <= 0) hosted_per_ip_.erase(s.ep.ip);
    }
    s.ep = ep;
    s.used = true;
    s.last_ms = now_ms;
    s.version = req.version;
    s.verified = req.version == kVersionRooms && req.token == token_for(ep, room.id);
    room_of_[key_of(ep)] = key_of(room.id);
    if (slot == kHostSlot) ++hosted_per_ip_[ep.ip];
}

void RelayCore::join(const Endpoint& from, const RoomId& id, const JoinReq& req, uint32_t now_ms,
                     std::vector<Out>& out) {
    const uint64_t key = key_of(id);
    const bool want_host = req.role == Role::Host;
    auto reply = [&](Status st, int slot, const Room* room, uint8_t others = 0) {
        out.push_back({from, join_ack(room, from, id, req.version, req.role, st,
                                      slot < 0 ? kNoSlot : static_cast<uint8_t>(slot), others)});
    };

    // One place per endpoint: joining another room, or the other role in
    // this one, leaves the old place first.
    if (auto r = room_of_.find(key_of(from)); r != room_of_.end()) {
        const bool holds_host = slot_of(rooms_.at(r->second), from) == kHostSlot;
        if (r->second != key || holds_host != want_host) leave(from, out);
    }

    auto it = rooms_.find(key);
    if (it == rooms_.end()) {
        if (!want_host) {
            reply(Status::NoHost, -1, nullptr, note_waiting(key, from, now_ms));
            return;
        }
        auto hosted = hosted_per_ip_.find(from.ip);
        if (rooms_.size() >= kMaxRooms || (hosted != hosted_per_ip_.end() && hosted->second >= kMaxHostedPerIp)) {
            reply(Status::Busy, -1, nullptr);
            return;
        }
        Room fresh;
        fresh.id = id;
        it = rooms_.emplace(key, fresh).first;
    }
    Room& room = it->second;

    if (!want_host) {
        if (!room.slots[kHostSlot].used) {
            reply(Status::NoHost, -1, &room, note_waiting(key, from, now_ms));
            return;
        }
        // A ban stops new places only: other players already in the room
        // from the same address (one home, one NAT) keep theirs.
        if (slot_of(room, from) < 0 && banned(key, from.ip, now_ms)) {
            ++stats_.banned_joins;
            reply(Status::Banned, -1, &room);
            return;
        }
    }

    if (const int self = slot_of(room, from); self >= 0) {  // keep-alive
        Slot& s = room.slots[self];
        s.last_ms = now_ms;
        if (s.version != req.version) {
            s.version = req.version;
            s.verified = false;
        }
        if (req.version == kVersionRooms && req.token == token_for(from, id)) s.verified = true;
        if (self == kHostSlot) room.max_guests = req.version == kVersionRooms ? req.max_guests : 1;
        reply(Status::Ok, self, &room);
        return;
    }

    if (want_host) {
        Slot& h = room.slots[kHostSlot];
        const bool rebind = h.used && h.ep.ip == from.ip && now_ms - h.last_ms >= kRebindMs;
        if (h.used && now_ms - h.last_ms < kSlotTimeoutMs && !rebind) {
            uint32_t& logged = taken_logged_ms_[key];
            if (logged == 0 || now_ms - logged >= 60000) {
                logged = now_ms ? now_ms : 1;
                event(std::format("room {}: host place refused to {} - held by {} (v{}, heard {} ms ago){}", tag_of(key),
                                  from.str(), h.ep.str(), h.version, now_ms - h.last_ms,
                                  h.ep.ip == from.ip ? " - SAME ADDRESS: a second copy of the mod on that PC?" : ""));
            }
            reply(Status::RoomTaken, -1, &room);
            return;
        }
        if (!h.used) {
            auto hosted = hosted_per_ip_.find(from.ip);
            if (hosted != hosted_per_ip_.end() && hosted->second >= kMaxHostedPerIp) {
                reply(Status::Busy, -1, &room);
                return;
            }
        } else {
            notify(room, kHostSlot, false, out, /*v2_only=*/true);  // the old host is gone
            event(std::format("room {}: host {} went quiet, replaced{}", tag_of(key), h.ep.str(),
                              rebind ? " (same address: its network changed the port)" : ""));
        }
        event(std::format("room {}: hosted by {} (v{})", tag_of(key), from.str(), req.version));
        waiting_.erase(key);
        waiting_logged_ms_.erase(key);
        room.max_guests = req.version == kVersionRooms ? req.max_guests : 1;
        set_slot(room, kHostSlot, from, req, now_ms);
        reply(Status::Ok, kHostSlot, &room);
        notify(room, kHostSlot, true, out);
        return;
    }

    // A guest: the first free place, else the first one that went quiet.
    int pick = -1, stale = -1;
    for (int i = 1; i <= room.max_guests; ++i) {
        const Slot& s = room.slots[i];
        if (!s.used) {
            pick = i;
            break;
        }
        if (stale < 0 && (now_ms - s.last_ms >= kSlotTimeoutMs || (s.ep.ip == from.ip && now_ms - s.last_ms >= kRebindMs)))
            stale = i;
    }
    if (pick < 0) pick = stale;
    if (pick >= 0 && req.version == kVersion) {
        // At most one version-1 guest: it cannot prove its address, so it
        // is the one unverified receiver a broadcast may have.
        for (int i = 1; i < kSlots; ++i) {
            const Slot& s = room.slots[i];
            if (i != pick && s.used && s.version == kVersion && now_ms - s.last_ms < kSlotTimeoutMs) pick = -1;
        }
    }
    if (pick < 0) {
        reply(Status::RoomFull, -1, &room);
        return;
    }
    if (room.slots[pick].used) notify(room, pick, false, out, /*v2_only=*/true);
    event(std::format("room {}: guest {} (v{}) in place {}, host {}", tag_of(key), from.str(), req.version, pick,
                      room.slots[kHostSlot].ep.str()));
    set_slot(room, pick, from, req, now_ms);
    reply(Status::Ok, pick, &room);
    notify(room, pick, true, out);
}

void RelayCore::data(const Endpoint& from, const Frame& f, uint32_t now_ms, std::vector<Out>& out) {
    auto r = room_of_.find(key_of(from));
    if (r == room_of_.end() || r->second != key_of(f.room)) {
        ++stats_.dropped;  // not in this room: never answered, never forwarded
        return;
    }
    Room& room = rooms_.at(r->second);
    const int self = slot_of(room, from);
    if (self < 0) {
        ++stats_.dropped;
        return;
    }
    room.slots[self].last_ms = now_ms;

    std::span<const uint8_t> sealed = f.body;
    uint8_t target = 0;
    if (f.version == kVersionRooms) {
        if (f.body.empty()) {
            ++stats_.dropped;
            return;
        }
        target = f.body[0];
        sealed = f.body.subspan(1);
    }

    int to[kSlots];
    int n = 0;
    if (self == kHostSlot) {
        if (f.version == kVersion) {
            // A version-1 host talks to "the guest": the first one.
            for (int i = 1; i < kSlots && n == 0; ++i) {
                if (room.slots[i].used) to[n++] = i;
            }
        } else if (target >= 1 && target < kSlots) {
            if (room.slots[target].used) to[n++] = target;
        } else if (target == kAllGuests) {
            // Never more than one copy toward an address that has not shown
            // it receives from us: no amplification toward a spoofed one.
            bool unverified = false;
            for (int i = 1; i < kSlots; ++i) {
                const Slot& s = room.slots[i];
                if (!s.used) continue;
                if (s.verified) {
                    to[n++] = i;
                } else if (!unverified) {
                    unverified = true;
                    to[n++] = i;
                }
            }
        }
    } else if (target == kHostSlot && room.slots[kHostSlot].used) {
        to[n++] = kHostSlot;  // guests only talk to the host
    }
    if (n == 0) {
        ++stats_.dropped;
        return;
    }
    for (int k = 0; k < n; ++k) {
        const Slot& s = room.slots[to[k]];
        if (s.version == kVersionRooms) {
            if (sealed.size() + 1 > kMaxPayload) {
                ++stats_.dropped;
                continue;
            }
            std::vector<uint8_t> body(sealed.size() + 1);
            body[0] = static_cast<uint8_t>(self);
            std::memcpy(body.data() + 1, sealed.data(), sealed.size());
            out.push_back({s.ep, encode(Type::Forward, room.id, body, kVersionRooms)});
        } else {
            out.push_back({s.ep, encode(Type::Forward, room.id, sealed)});
        }
        ++stats_.forwarded;
    }
}

void RelayCore::kick(const Endpoint& from, const Frame& f, uint32_t now_ms, std::vector<Out>& out) {
    auto r = room_of_.find(key_of(from));
    if (f.body.size() < 3 || r == room_of_.end() || r->second != key_of(f.room)) {
        ++stats_.dropped;
        return;
    }
    Room& room = rooms_.at(r->second);
    const uint8_t slot = f.body[0];
    const uint16_t minutes =
        std::min<uint16_t>(static_cast<uint16_t>(f.body[1] | (f.body[2] << 8)), kMaxBanMinutes);
    if (slot_of(room, from) != kHostSlot || slot < 1 || slot >= kSlots || !room.slots[slot].used) {
        ++stats_.dropped;
        return;
    }
    room.slots[kHostSlot].last_ms = now_ms;
    const Slot victim = room.slots[slot];
    free_slot(room, slot, out);
    // Told once, in its own version, so it stops and says why.
    out.push_back({victim.ep, join_ack(&room, victim.ep, room.id, victim.version, Role::Guest,
                                       minutes ? Status::Banned : Status::Kicked, kNoSlot)});
    if (minutes) add_ban(key_of(room.id), victim.ep.ip, now_ms + minutes * 60000u, now_ms);
    ++stats_.kicked;
}

void RelayCore::free_slot(Room& room, int slot, std::vector<Out>& out) {
    Slot& s = room.slots[slot];
    room_of_.erase(key_of(s.ep));
    if (slot == kHostSlot && --hosted_per_ip_[s.ep.ip] <= 0) hosted_per_ip_.erase(s.ep.ip);
    s = Slot{};
    notify(room, slot, false, out);
}

void RelayCore::leave(const Endpoint& from, std::vector<Out>& out) {
    auto r = room_of_.find(key_of(from));
    if (r == room_of_.end()) return;
    const uint64_t key = r->second;
    Room& room = rooms_.at(key);
    const int slot = slot_of(room, from);
    if (slot >= 0) free_slot(room, slot, out);
    if (room.mask() == 0) rooms_.erase(key);
}

std::string RelayCore::tag_of(uint64_t room_key) const {
    return std::format("#{:04x}", static_cast<unsigned>((room_key ^ k0_ ^ (k1_ >> 7)) & 0xFFFF));
}

uint8_t RelayCore::note_waiting(uint64_t room_key, const Endpoint& from, uint32_t now_ms) {
    auto it = waiting_.find(room_key);
    if (it == waiting_.end()) {
        if (waiting_.size() >= kMaxRooms) return 0;  // bounded; expire() makes room
        it = waiting_.emplace(room_key, std::vector<Waiter>{}).first;
    }
    auto& list = it->second;
    std::erase_if(list, [&](const Waiter& w) { return now_ms - w.last_ms >= kWaitMs; });
    const uint64_t me = key_of(from);
    uint8_t others = 0;
    bool found = false;
    for (auto& w : list) {
        if (w.ep == me) {
            w.last_ms = now_ms;
            found = true;
        } else {
            ++others;
        }
    }
    if (!found && list.size() < kMaxWaiters) list.push_back({me, now_ms, from});
    if (others) {
        uint32_t& logged = waiting_logged_ms_[room_key];
        if (logged == 0 || now_ms - logged >= 60000) {
            logged = now_ms ? now_ms : 1;
            std::string who;
            for (const auto& w : list) who += (who.empty() ? "" : ", ") + w.addr.str();
            event(std::format("room {}: {} guests wait and nobody hosts (both picked Join?) - told them ({})",
                              tag_of(room_key), others + 1, who));
        }
    }
    return others;
}

void RelayCore::expire(uint32_t now_ms, std::vector<Out>& out) {
    for (auto it = rooms_.begin(); it != rooms_.end();) {
        Room& room = it->second;
        for (int i = 0; i < kSlots; ++i) {
            if (room.slots[i].used && now_ms - room.slots[i].last_ms >= kSlotTimeoutMs) free_slot(room, i, out);
        }
        if (room.mask() == 0) {
            taken_logged_ms_.erase(it->first);
            it = rooms_.erase(it);
        } else {
            ++it;
        }
    }
    std::erase_if(waiting_, [&](auto& kv) {
        std::erase_if(kv.second, [&](const Waiter& w) { return now_ms - w.last_ms >= kWaitMs; });
        if (!kv.second.empty()) return false;
        waiting_logged_ms_.erase(kv.first);
        return true;
    });
    std::erase_if(bans_, [&](auto& kv) {
        std::erase_if(kv.second, [&](const Ban& b) { return static_cast<int32_t>(b.until_ms - now_ms) <= 0; });
        return kv.second.empty();
    });
}

}  // namespace cdmp::net::relay
