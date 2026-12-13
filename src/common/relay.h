#pragma once
// Relay for players who are not Steam friends. Every player sends to the
// relay and it forwards inside a room, so nobody sees another player's IP.
// The relay only knows a room id (a hash of the room code); what it forwards
// is sealed with RoomCipher and opaque to it.
//
// Every datagram: 'C' 'D' 'R' version | type | room id (8) | body.
//
// Two frame versions live side by side (docs/PHASE1_ROOMS.md):
//   1 (kVersion)      - the original two-player rooms (cdmp 0.4.x): one host,
//                       one guest. Unchanged on the wire.
//   2 (kVersionRooms) - rooms of one host and up to kMaxGuests guests. Each
//                       guest has a slot (1..3); Data names its target slot,
//                       Forward names its sender slot; the host can Kick.
// A room may mix them: the relay writes each frame in the version of the
// player it goes to, so an old guest can join a new host and the other way
// round (with at most one version-1 guest per room).
//
// RelayCore is the socket-free logic of the server (tools/relay), so the
// tests can drive it directly.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/room_code.h"
#include "common/udp.h"

namespace cdmp::net::relay {

inline constexpr uint8_t kVersion = 1;       // two players (0.4.x clients)
inline constexpr uint8_t kVersionRooms = 2;  // host + up to kMaxGuests guests
inline constexpr size_t kHeader = 4 + 1 + 8;
// A Join is padded to this size and the relay answers with less, so the
// relay cannot be used to amplify traffic toward a spoofed address.
inline constexpr size_t kJoinSize = 64;
inline constexpr size_t kMaxPayload = 1400;

inline constexpr uint8_t kMaxGuests = 3;
inline constexpr uint8_t kSlots = 1 + kMaxGuests;
inline constexpr uint8_t kHostSlot = 0;
inline constexpr uint8_t kNoSlot = 0xFF;
inline constexpr uint8_t kAllGuests = 0xFF;  // Data target (version 2, host only)
inline constexpr uint16_t kMaxBanMinutes = 24 * 60;

enum class Type : uint8_t {
    // v1 body: role (1 = host, 2 = guest), then padding.
    // v2 body: role | max guests (host: 1..3) | token u64 (0 = none yet), then padding.
    Join = 1,
    // v1 body: sealed bytes, to the other player.
    // v2 body: target slot (guest: 0 = host; host: 1..3 or kAllGuests) | sealed bytes.
    Data = 2,
    Leave = 3,
    Kick = 4,  // v2 only, host only: slot (1..3) | minutes u16 (0 = remove, no ban)
    // v1 body: status | peer present (0/1).
    // v2 body: status | our slot (kNoSlot if none) | present mask | max guests | token u64.
    JoinAck = 0x81,
    // v1 body: peer present (0/1).
    // v2 body: slot that changed | present (0/1) | present mask.
    Peer = 0x82,
    // v1 body: sealed bytes from the other player.
    // v2 body: sender slot | sealed bytes.
    Forward = 0x83,
};

enum class Role : uint8_t { Host = 1, Guest = 2 };

enum class Status : uint8_t {
    Ok = 0,
    RoomTaken = 1,  // another host holds this room
    NoHost = 2,     // nobody is hosting this room (yet)
    RoomFull = 3,   // every guest place is taken
    Busy = 4,       // the relay has no room left
    Kicked = 5,     // the host removed us (sent once, to the removed player)
    Banned = 6,     // the host removed us and our address may not come back yet
};
const char* status_text(Status s);
// What the player should do about a refusal, for the on-screen panel (English or
// Spanish); "" for Ok. 0.5.44: guests sat on "looking for the other player" for an
// hour in a room nobody hosted, with the reason only in the log.
const char* status_advice(Status s, bool english);
// 12-12 (LA_Luka, machiats): two friends both picked Join and each sat alone in a
// room nobody hosted. NoHost while other guests wait on the same code: say so.
const char* waiting_guests_advice(bool english);
// 0.5.98: a guest alone in a room nobody hosts for kAloneAdviceMin minutes (LA_Luka: 20 sessions, never a host).
constexpr uint32_t kAloneAdviceMin = 5;
const char* alone_guest_advice(bool english);

struct Frame {
    uint8_t version = kVersion;
    Type type{};
    RoomId room{};
    std::span<const uint8_t> body;
};

std::optional<Frame> decode(std::span<const uint8_t> bytes);
std::vector<uint8_t> encode(Type type, const RoomId& room, std::span<const uint8_t> body = {},
                            uint8_t version = kVersion);
std::vector<uint8_t> encode_join(const RoomId& room, Role role);
std::vector<uint8_t> encode_join_v2(const RoomId& room, Role role, uint8_t max_guests, uint64_t token);
std::vector<uint8_t> encode_kick(const RoomId& room, uint8_t slot, uint16_t minutes);

// Version-2 control bodies, parsed. nullopt if too short.
struct JoinAckV2 {
    Status status = Status::Ok;
    uint8_t slot = kNoSlot;
    uint8_t mask = 0;  // bit i = slot i present
    uint8_t max_guests = 0;
    uint64_t token = 0;
    // NoHost only: how many other guests asked for this room lately (0.5.93
    // relays send it as a 13th byte; older ones do not, which reads as 0).
    uint8_t other_guests = 0;
};
std::optional<JoinAckV2> parse_join_ack_v2(std::span<const uint8_t> body);
struct PeerV2 {
    uint8_t slot = 0;
    bool present = false;
    uint8_t mask = 0;
};
std::optional<PeerV2> parse_peer_v2(std::span<const uint8_t> body);

// SipHash-2-4: the relay's return-routability token (keyed, so a spoofer who
// never sees the JoinAck cannot guess it).
uint64_t siphash24(uint64_t k0, uint64_t k1, std::span<const uint8_t> data);

class RelayCore {
public:
    struct Out {
        Endpoint to;
        std::vector<uint8_t> bytes;
    };
    struct Stats {
        uint64_t forwarded = 0;
        uint64_t dropped = 0;
        uint64_t rate_limited = 0;
        uint64_t kicked = 0;
        uint64_t banned_joins = 0;  // Joins refused because of a ban
    };

    static constexpr uint32_t kSlotTimeoutMs = 15000;
    // 12-09 (Alice, T-Mobile): a mobile network moved the player to another port; the old place from the
    // same address stayed theirs for 15 s ("someone else is hosting"). Quiet this long + same address =
    // the same player: the new port takes the place at once. A second live copy keeps sending, so it is
    // still refused.
    static constexpr uint32_t kRebindMs = 3000;
    static constexpr size_t kMaxRooms = 4096;
    static constexpr int kMaxHostedPerIp = 8;  // one address cannot take every room
    static constexpr double kPacketsPerSecond = 400;  // ~20 Hz state + reliable bursts
    static constexpr double kBurst = 800;             // a Spawn is up to ~220 fragments at once
    static constexpr size_t kMaxBansPerRoom = 16;

    RelayCore();  // a random token key
    RelayCore(uint64_t k0, uint64_t k1) : k0_(k0), k1_(k1) {}

    void on_datagram(const Endpoint& from, std::span<const uint8_t> bytes, uint32_t now_ms,
                     std::vector<Out>& out);
    // Frees slots that went quiet and tells the others; forgets ended bans.
    void expire(uint32_t now_ms, std::vector<Out>& out);

    size_t rooms() const { return rooms_.size(); }
    size_t bans() const;
    size_t waiting_rooms() const { return waiting_.size(); }
    const Stats& stats() const { return stats_; }
    // 12-09 (machiats: an old second copy of the mod held the room as host and nobody could tell from here):
    // who takes and loses a room's host place, and who is refused because someone holds it. Rooms show as a
    // short tag (the code itself is never written). Unset: nothing is logged.
    std::function<void(const std::string&)> on_event;
    // The token a version-2 JoinAck gives this endpoint for this room.
    uint64_t token_for(const Endpoint& ep, const RoomId& room) const;

private:
    struct Slot {
        Endpoint ep;
        uint32_t last_ms = 0;
        bool used = false;
        uint8_t version = kVersion;
        // The endpoint echoed its token: it receives what the relay sends
        // it, so it may get more than one copy per datagram (a broadcast).
        bool verified = false;
    };
    struct Room {
        RoomId id{};
        std::array<Slot, kSlots> slots{};
        uint8_t max_guests = 1;
        uint8_t mask() const;
        bool any_guest() const { return (mask() & 0xFE) != 0; }
    };
    struct Bucket {
        double tokens = kBurst;
        uint32_t last_ms = 0;
    };
    struct Ban {
        uint32_t ip = 0;
        uint32_t until_ms = 0;
    };
    struct JoinReq {
        Role role = Role::Host;
        uint8_t version = kVersion;
        uint8_t max_guests = 1;
        uint64_t token = 0;
    };

    std::string tag_of(uint64_t room_key) const;
    void event(const std::string& text) const {
        if (on_event) on_event(text);
    }
    std::unordered_map<uint64_t, uint32_t> taken_logged_ms_;  // RoomTaken lines: once a minute per room
    // Guests refused with NoHost, per room: who asked lately, so each can be
    // told that someone else waits on the same code (both picked Join).
    struct Waiter {
        uint64_t ep = 0;
        uint32_t last_ms = 0;
        Endpoint addr;
    };
    static constexpr uint32_t kWaitMs = 12000;  // a refused guest asks again at least every 5 s
    static constexpr size_t kMaxWaiters = 4;
    std::unordered_map<uint64_t, std::vector<Waiter>> waiting_;
    std::unordered_map<uint64_t, uint32_t> waiting_logged_ms_;  // once a minute per room
    // Notes `from` as waiting in `room_key`; returns how many others wait there.
    uint8_t note_waiting(uint64_t room_key, const Endpoint& from, uint32_t now_ms);
    static uint64_t key_of(const RoomId& id);
    static uint64_t key_of(const Endpoint& ep);
    static int slot_of(const Room& room, const Endpoint& ep);
    bool allow(const Endpoint& from, uint32_t now_ms);
    bool banned(uint64_t room_key, uint32_t ip, uint32_t now_ms) const;
    void add_ban(uint64_t room_key, uint32_t ip, uint32_t until_ms, uint32_t now_ms);
    void join(const Endpoint& from, const RoomId& id, const JoinReq& req, uint32_t now_ms, std::vector<Out>& out);
    void data(const Endpoint& from, const Frame& f, uint32_t now_ms, std::vector<Out>& out);
    void kick(const Endpoint& from, const Frame& f, uint32_t now_ms, std::vector<Out>& out);
    void leave(const Endpoint& from, std::vector<Out>& out);
    void free_slot(Room& room, int slot, std::vector<Out>& out);
    void set_slot(Room& room, int slot, const Endpoint& ep, const JoinReq& req, uint32_t now_ms);
    // Tells everyone else in the room that `slot` came or went, each in its version.
    void notify(const Room& room, int slot, bool present, std::vector<Out>& out, bool v2_only = false);
    std::vector<uint8_t> join_ack(const Room* room, const Endpoint& to, const RoomId& id, uint8_t version, Role role,
                                  Status st, uint8_t slot, uint8_t others = 0) const;

    uint64_t k0_ = 0, k1_ = 0;
    std::unordered_map<uint64_t, Room> rooms_;
    std::unordered_map<uint64_t, uint64_t> room_of_;  // endpoint -> room
    std::unordered_map<uint64_t, Bucket> buckets_;
    std::unordered_map<uint32_t, int> hosted_per_ip_;
    std::unordered_map<uint64_t, std::vector<Ban>> bans_;  // room -> banned addresses
    Stats stats_;
};

}  // namespace cdmp::net::relay
