#pragma once
// Rooms of more than two (docs: stage 1 of 3 players). Pure logic: no sockets, no clocks, no game.
//
// Every PAIR of players has its own ordinary ClientSession, so nothing above it changes. Guests can only reach
// the host (the relay and the room's cipher work that way), so what one guest says to another goes through the
// host, which passes it on unread and writes the sender's slot itself: a guest cannot speak for someone else.
//
// Frames (little-endian): u32 kMagic | u8 version | u8 kind | body. The magic is not proto::kMagic, so a build
// without this drops them as malformed. Host and guest otherwise talk in plain proto datagrams, as in a room of
// two; they bundle only once both have shown that they know these frames.
//   Hello  (guest -> host): u32 id, random per guest process
//   Roster (host -> guest): u32 the guest's own id back | u32 host id | u32 serial | u8 its slot | u8 n |
//           n x (u8 slot, u32 join): the OTHER guests it can reach. join = a number the host gives each arrival;
//           ids are never told to others, so nobody can pose as someone else.
//   Bundle: n x (u8 slot, u8 low byte of that player's join, u16 length, a proto datagram). To the host: for whom
//           (0 = the host itself). From the host: who said it. A datagram for or from whoever had the slot
//           before does not match, and is dropped.
//
// Guests may be strangers: whatever one sends, it must not disturb the others. Hence the limits below, all kept
// by slot and not reset when a guest comes back.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "common/protocol.h"
#include "common/relay.h"

namespace cdmp::party {

inline constexpr uint32_t kMagic = 0x59504443;  // bytes "CDPY"
inline constexpr uint8_t kVersion = 1;
inline constexpr size_t kHeader = 6;
inline constexpr size_t kItemHeader = 4;
inline constexpr uint8_t kHost = 0;
inline constexpr uint8_t kSlots = net::relay::kSlots;
// The biggest proto datagram plus our headers still fits one relay frame.
inline constexpr size_t kMaxFrame = proto::kMaxPacketSize + kHeader + kItemHeader;  // = the receive buffer to use

enum class Kind : uint8_t { Hello = 1, Roster = 2, Bundle = 3 };

class Party {
public:
    static constexpr uint32_t kFlushMs = 8;           // small datagrams wait this long for company
    static constexpr uint32_t kHelloFastMs = 500;     // until the host's roster lists us...
    static constexpr uint32_t kHelloFastTries = 10;   // ...then slower: the host may be an older build
    static constexpr uint32_t kHelloMs = 3000;        // after that: also asks for the roster again
    static constexpr uint32_t kOldGuestMs = 3000;     // a greeting guest that never says our Hello by then is old
    static constexpr uint32_t kRosterMs = 200;        // at most one roster per guest in this time
    static constexpr uint32_t kRejoinMs = 2000;       // a new id in a slot counts at most this often
    static constexpr uint32_t kNoSessionMs = 12000;   // a guest whose session with the host is not up gives up its place
    static constexpr uint32_t kHoldOffMs = 3000;      // ...and may only ask again after this, so others get a turn
    // What the host passes on from one guest to one other: a flood must not use up the host's line to the relay.
    static constexpr double kForwardPerSecond = 200;
    static constexpr double kForwardBurst = 400;
    // What one guest may say to the host itself (each Ping costs an answer). Above what the relay lets through in
    // a room of two, so nothing changes there; only bundles can reach it.
    static constexpr double kToHostPerSecond = 500;
    static constexpr double kToHostBurst = 1000;
    // Between guests a greeting and its answer cross four lines, and a lost one costs seconds (the session waits
    // longer each time): each is sent in two frames. At most this many a second for one guest.
    static constexpr double kGreetingsPerSecond = 2;
    static constexpr double kGreetingsBurst = 8;

    struct Stats {
        uint64_t frames_out = 0;      // everything handed to the transport
        uint64_t datagrams_out = 0;   // proto datagrams inside them, passed-on ones included
        uint64_t forwarded = 0;       // host: datagrams passed on
        uint64_t forward_limited = 0; // host: not passed on, over kForwardPerSecond
        uint64_t host_limited = 0;    // host: not taken in, over kToHostPerSecond
        uint64_t malformed = 0;
    };
    struct Change {
        uint8_t slot = 0;
        bool joined = false;
    };
    // slot = the relay slot to send to (a guest only ever sends to kHost).
    using SendFn = std::function<void(uint8_t slot, std::span<const uint8_t> frame)>;
    // slot = the player who said it.
    using DeliverFn = std::function<void(uint8_t slot, std::span<const uint8_t> datagram)>;

    // Host: max_guests places. id: random per process, never 0.
    Party(bool host, uint8_t max_guests, uint32_t id, SendFn send, DeliverFn deliver);

    // A frame from the transport. Host: from = the guest's slot. Guest: from = kHost.
    void on_frame(uint8_t from, std::span<const uint8_t> bytes, uint32_t now_ms);
    // A proto datagram for one player. False if they cannot be reached.
    bool send(uint8_t to, std::span<const uint8_t> datagram, uint32_t now_ms);
    void tick(uint32_t now_ms);
    // Host: the relay says this slot emptied. Guest: slot kHost = the host left; own_slot() or kNoSlot = we lost
    // our place. Other slots mean nothing to a guest: the roster says who is there.
    void on_left(uint8_t slot);
    // Host, every loop: is the session with this guest Connected? Only then do the others hear of it.
    void note_session(uint8_t slot, bool connected, uint32_t now_ms);
    // Host: the session refused this guest (ban list, build, same name): out, until the relay says it left.
    void block(uint8_t slot);

    // Players with whom a session makes sense. Host: every guest it lets in. Guest: the host and the roster.
    bool reachable(uint8_t slot) const;
    // Changes of reachable() since the last call, in order; a slot taken over by someone else leaves, then joins.
    // Until they are taken, nothing is delivered for those slots.
    std::vector<Change> take_changes();
    // Who says Hello for a pair (the other one waits): the higher slot, so a guest always greets the host.
    static bool we_greet(uint8_t ours, uint8_t theirs) { return ours > theirs; }
    uint8_t own_slot() const { return own_slot_; }  // guest: known once the roster listed us; host: 0
    bool speaks_party(uint8_t slot) const { return slot < kSlots && peers_[slot].speaks; }
    const Stats& stats() const { return stats_; }

private:
    struct Peer {
        bool in = false;           // reachable()
        uint32_t id = 0;           // host: what it calls itself; 0 = never said our Hello (an older build)
        uint32_t join = 0;         // the host's number for this arrival
        bool speaks = false;       // knows our frames
        bool session = false;      // host: note_session
        uint32_t no_session_ms = 0;
        std::vector<uint8_t> out;  // the bundle being filled
        uint32_t out_since_ms = 0;
    };
    struct Bucket {
        double tokens = 0;
        uint32_t at_ms = 0;
        bool started = false;
        bool take(double per_second, double burst, uint32_t now_ms);
    };
    // By slot, and not forgotten when the guest leaves (blocked and first_seen are, once the relay says so).
    struct Limits {
        Bucket to_host;
        Bucket greetings;
        std::array<Bucket, kSlots> to_guest;
        bool roster_wanted = false, roster_sent = false;
        uint32_t roster_ms = 0;
        bool joined = false;
        uint32_t join_ms = 0;
        bool held_off = false;
        uint32_t held_off_ms = 0;
        bool refuse_sent = false;
        uint32_t refuse_ms = 0;
        bool blocked = false;
        bool seen = false;
        uint32_t first_seen_ms = 0;
    };
    void host_frame(uint8_t from, Kind kind, std::span<const uint8_t> body, uint32_t now_ms);
    void guest_frame(Kind kind, std::span<const uint8_t> body);
    void on_roster(std::span<const uint8_t> body);
    void plain_to_host(uint8_t from, std::span<const uint8_t> bytes, uint32_t now_ms);
    void deliver(uint8_t slot, std::span<const uint8_t> datagram);
    bool admit(uint8_t slot, uint32_t id, uint32_t now_ms);
    void drop(uint8_t slot);
    void drop_without_session(uint8_t slot, uint32_t now_ms);
    void want_rosters();
    void send_roster(uint8_t to);
    void queue(uint8_t via, uint8_t tag, uint8_t join, std::span<const uint8_t> datagram, uint32_t now_ms);
    // The same, in two frames of their own if it is a Hello or Welcome of `who` to another guest.
    void queue_between_guests(uint8_t via, uint8_t tag, uint8_t join, uint8_t who, std::span<const uint8_t> datagram,
                              uint32_t now_ms);
    void flush(uint8_t via);
    void transmit(uint8_t to, std::span<const uint8_t> frame, size_t datagrams);
    uint8_t guests_in() const;

    bool host_;
    uint8_t max_guests_;
    uint32_t id_;
    SendFn send_;
    DeliverFn deliver_;
    std::array<Peer, kSlots> peers_{};
    std::array<Limits, kSlots> limits_{};
    uint32_t next_join_ = 1;
    uint32_t serial_ = 0;       // host: of the last roster; guest: of the last one taken
    uint32_t host_id_ = 0;      // guest: whose serial that is
    uint8_t own_slot_ = net::relay::kNoSlot;
    bool hello_sent_ = false;
    uint32_t hello_ms_ = 0;
    uint32_t hello_tries_ = 0;
    std::vector<Change> changes_;
    Stats stats_;
};

}  // namespace cdmp::party
