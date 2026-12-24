#pragma once
// Two roads to the same player: the relay with the room code (always there) and Steam's network ([net]
// steam_route=1). The relay carries the introduction: each side tells the other its SteamID64 inside the
// room's encryption, so nobody has to be Steam friends, pick a friend or type a number, and only somebody with
// the room code can ever be reached over Steam. Then both roads are timed with small pings and everything goes
// over the faster one. If Steam goes quiet the next datagram goes over the relay again.
//
// The session above never notices: datagrams always come "from" the relay address of that player. Datagrams may
// change order or be lost at a change of road, as on any road. A build without this drops our frames (the magic
// is neither proto::kMagic nor party::kMagic). Rooms of two only.
//
// Frames (little-endian): u32 kMagic | u8 version | u8 kind | body
//   Id   (relay only): u64 SteamID64
//   Ping (both roads): u32 token       Pong: the token back, on the road the ping came by

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "common/transport.h"

namespace cdmp::net {

class DualPath final : public Transport {
public:
    static constexpr uint32_t kMagic = 0x54524443;  // bytes "CDRT"
    static constexpr uint8_t kVersion = 1;
    static constexpr uint32_t kIdFastMs = 1000;    // until we know theirs, and a little after
    static constexpr uint32_t kIdSlowMs = 10000;
    static constexpr uint32_t kPingMs = 1000;
    static constexpr int kSamples = 8;             // the newest pings of a road that count
    static constexpr int kMinAnswers = 6;          // of those, answered, before Steam may carry the game
    static constexpr int kBetterMs = 10;           // Steam must win by this much; the relay too, to get it back
    static constexpr uint32_t kSilentMs = 1500;    // Steam said nothing for this long: back to the relay
    static constexpr uint32_t kHoldMs = 10000;     // no change of road for speed alone sooner than this
    static constexpr uint32_t kRestMs = 30000;     // after Steam went quiet: this long on the relay, then doubled
    static constexpr uint32_t kRestMaxMs = 300000;

    struct Steam {
        std::unique_ptr<Transport> link;
        std::function<uint64_t()> own_id;          // 0 until Steam is ready
        std::function<void(uint64_t)> set_peer;    // whom we talk to; 0 = nobody
    };
    struct Change {
        bool steam = false;
        bool lost = false;  // Steam went quiet (not: the relay became faster)
        int steam_ms = -1, relay_ms = -1;
    };

    DualPath(std::unique_ptr<Transport> relay, Steam steam, std::function<uint32_t()> clock);

    bool send(const PeerAddr& to, std::span<const uint8_t> data) override;
    std::optional<size_t> recv(PeerAddr& from, std::span<uint8_t> buf, int timeout_ms) override;
    void poll(uint32_t now_ms) override;
    bool ready() const override { return relay_->ready() || on_steam_; }
    std::string status() const override;

    // The player we had is gone (left, refused, removed): nothing over Steam until the next one introduces
    // themselves through the room.
    void forget_peer();
    bool on_steam() const { return on_steam_; }
    bool introduced() const { return their_id_ != 0; }  // they have it on too
    std::optional<Change> take_change();

private:
    enum class Kind : uint8_t { Id = 1, Ping = 2, Pong = 3 };
    struct Road {
        std::array<uint32_t, kSamples> sent{};     // token (= send time) of the newest pings, 0 = none
        std::array<int, kSamples> rtt{};           // -1 = no answer (yet)
        int next = 0;
        uint32_t heard_ms = 0;
        void reset() { *this = {}; }
        int answers() const;
        int median() const;  // -1 = nothing yet
    };

    // Ours (consumed) or not.
    bool on_frame(std::span<const uint8_t> data, bool steam, const PeerAddr& from);
    void send_frame(Kind kind, uint64_t body, bool steam, const PeerAddr& to);
    void ping(Road& road, bool steam);
    void change(bool steam, bool lost);

    std::unique_ptr<Transport> relay_;
    Steam steam_;
    std::function<uint32_t()> clock_;
    uint64_t their_id_ = 0;
    PeerAddr their_addr_;  // their relay address
    Road by_steam_, by_relay_;
    bool on_steam_ = false;
    uint32_t changed_ms_ = 0;
    uint32_t rest_until_ms_ = 0, rest_ms_ = kRestMs;
    bool resting_ = false;
    uint32_t last_id_ms_ = 0, last_ping_ms_ = 0;
    int fast_ids_ = 0;  // Ids still to send at the fast pace once we know theirs
    std::optional<Change> pending_;
};

}  // namespace cdmp::net
