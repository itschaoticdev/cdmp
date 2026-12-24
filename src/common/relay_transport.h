#pragma once
// Transport through tools/relay with a room code: no Steam friendship, no
// port forwarding, and nobody sees another player's IP. Everything the
// session sends is sealed with the room key before it leaves the PC.
//
// Rooms (relay frame version 2): one host and up to 3 guests, each guest in a
// slot 1..3. The single-peer Transport API keeps working as before:
//   - a guest sends to and receives from the host (PeerAddr::relay());
//   - a host receives from any guest (from = PeerAddr::relay_slot(n)) and
//     sends to one guest (that address) or to all of them (PeerAddr::relay()).
// With max_guests = 1 (the default) a room holds two players, like 0.4.x.
// If the relay is an old one that only speaks version 1, the transport falls
// back to it (no slots, no kick).

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "common/relay.h"
#include "common/room_code.h"
#include "common/transport.h"

namespace cdmp::net {

class RelayTransport final : public Transport {
public:
    struct Options {
        uint8_t max_guests = 1;  // host: guest places in the room (1..3)
        // Frame version to speak: 0 = version 2 with a fall-back to 1 if the
        // relay never answers it; 1 or 2 = only that one (tests).
        uint8_t version = 0;
        // 0.5.155: the relay to use instead when ours is on this PC and has never answered (kLocalSilentMs).
        std::optional<Endpoint> fallback;
    };
    struct SlotEvent {
        uint8_t slot = 0;
        bool joined = false;
    };

    RelayTransport() = default;
    ~RelayTransport() override { leave(); }  // frees our place now, not after the relay's timeout
    RelayTransport(const RelayTransport&) = delete;
    RelayTransport& operator=(const RelayTransport&) = delete;

    // code: canonical room code (normalize_room_code). host: we hold the room.
    bool open(const Endpoint& relay, const std::string& code, bool host) { return open(relay, code, host, Options{}); }
    bool open(const Endpoint& relay, const std::string& code, bool host, const Options& opt);

    bool send(const PeerAddr& to, std::span<const uint8_t> data) override;
    std::optional<size_t> recv(PeerAddr& from, std::span<uint8_t> buf, int timeout_ms) override;
    void poll(uint32_t now_ms) override;
    bool ready() const override { return joined_; }
    std::string status() const override;

    // Host: any guest is in the room. Guest: the host is.
    bool peer_present() const;
    void leave();

    // Rooms.
    uint8_t slot() const { return slot_; }            // ours: 0 host, 1..3 guest, kNoSlot before joining
    uint8_t present_mask() const { return mask_; }    // bit i = slot i is in the room
    uint8_t guests() const;                           // guests in the room now
    uint8_t max_guests() const { return max_guests_; }
    uint8_t relay_version() const { return version_; }  // 0 until the relay answered
    bool host() const { return host_; }
    // Host, relay version 2: remove a guest; minutes > 0 also refuses its
    // address in this room for that long (at most relay::kMaxBanMinutes).
    bool kick(uint8_t slot, uint16_t minutes);
    // Guests who came or went since the last call (host and guests see every slot).
    std::vector<SlotEvent> take_slot_events();
    relay::Status last_status() const { return last_status_; }
    uint8_t other_guests_waiting() const { return other_guests_; }
    // Kicked or banned by the host: no more Joins until retry_again().
    bool stopped() const { return stopped_; }
    void retry_again();
    // How long the relay has said nothing (refusals count as answers); from the first poll if it never did.
    uint32_t silent_ms() const { return polled_ ? now_ms_ - (last_heard_ms_ ? last_heard_ms_ : first_poll_ms_) : 0; }
    // 0.5.145 (scorpion04, Hachiben 12-21..23: dozens of sessions as host with server=127.0.0.1 and no relay
    // running there): the relay is this PC and nothing answers, so nobody can ever join.
    static constexpr uint32_t kLocalSilentMs = 15000;
    bool local_relay_silent() const { return !joined_ && relay_.is_loopback() && silent_ms() >= kLocalSilentMs; }
    // 0.5.155: we gave up on the relay on this PC and use Options::fallback now (for the rest of the session).
    bool fell_back() const { return fell_back_; }
    // 0.5.149 (scorpion04 12-24: then started a relay on their own PC): it answers, but a friend on the normal
    // relay never sees this room. True while we host there and nobody has come for this long; never again
    // once somebody came, as their setup works then.
    static constexpr uint32_t kLocalAloneMs = 60000;
    bool local_relay_alone() const { return local_alone_; }

private:
    // A frame from the relay; true (and n, slot) when it carried another player's data.
    bool handle(std::span<const uint8_t> bytes, std::span<uint8_t> buf, size_t& n, uint8_t& from_slot);
    void set_mask(uint8_t mask);
    void note_status(relay::Status st);
    void send_join();
    void fall_back();

    UdpSocket sock_;
    Endpoint relay_;
    std::string code_;
    RoomSecrets secrets_;
    RoomCipher cipher_;                     // seals ours; a guest also opens the host's with it
    std::array<RoomCipher, relay::kSlots> open_;  // host: opens each guest's
    Options opt_;
    bool host_ = false;
    bool joined_ = false;
    uint8_t version_ = 0;  // the relay's frame version, once it answered
    uint8_t slot_ = relay::kNoSlot;
    uint8_t mask_ = 0;
    uint8_t max_guests_ = 1;
    uint64_t token_ = 0;
    bool join_now_ = false;  // a new token: echo it at the next poll
    uint32_t join_attempts_ = 0;
    std::vector<SlotEvent> events_;
    relay::Status last_status_ = relay::Status::Ok;
    uint32_t refusals_ = 0;  // refused Joins in a row (backoff)
    uint8_t other_guests_ = 0;  // NoHost: other guests the relay saw waiting on this code
    bool stopped_ = false;
    uint32_t last_join_ms_ = 0;
    uint32_t last_heard_ms_ = 0;
    uint32_t now_ms_ = 0;
    uint32_t first_poll_ms_ = 0;
    bool polled_ = false;
    bool fell_back_ = false;
    uint32_t alone_from_ms_ = 0;  // local_relay_alone
    bool alone_running_ = false, someone_came_ = false, local_alone_ = false;
    std::vector<uint8_t> scratch_;
};

}  // namespace cdmp::net
