#include "common/dual_path.h"

#include <algorithm>
#include <cstring>

#include "common/protocol.h"

namespace cdmp::net {
namespace {
constexpr size_t kHead = 6;
constexpr int kFastIdsAfter = 3;
}  // namespace

int DualPath::Road::answers() const {
    return static_cast<int>(std::count_if(rtt.begin(), rtt.end(), [&](const int& r) {
        return sent[static_cast<size_t>(&r - rtt.data())] != 0 && r >= 0;
    }));
}

int DualPath::Road::median() const {
    std::array<int, kSamples> v{};
    size_t n = 0;
    for (size_t i = 0; i < rtt.size(); ++i) {
        if (sent[i] && rtt[i] >= 0) v[n++] = rtt[i];
    }
    if (!n) return -1;
    std::sort(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(n));
    return v[n / 2];
}

DualPath::DualPath(std::unique_ptr<Transport> relay, Steam steam, std::function<uint32_t()> clock)
    : relay_(std::move(relay)), steam_(std::move(steam)), clock_(std::move(clock)) {}

void DualPath::send_frame(Kind kind, uint64_t body, bool steam, const PeerAddr& to) {
    std::array<uint8_t, kHead + 8> f{};
    const uint32_t magic = kMagic;
    std::memcpy(f.data(), &magic, 4);
    f[4] = kVersion;
    f[5] = static_cast<uint8_t>(kind);
    std::memcpy(f.data() + kHead, &body, 8);
    const std::span<const uint8_t> data(f.data(), kHead + (kind == Kind::Id ? 8u : 4u));
    if (steam) {
        steam_.link->send(PeerAddr::steam(their_id_), data);
    } else {
        relay_->send(to, data);
    }
}

void DualPath::ping(Road& road, bool steam) {
    const uint32_t token = clock_() | 1u;  // 0 marks an empty place
    const auto i = static_cast<size_t>(road.next);
    road.sent[i] = token;
    road.rtt[i] = -1;
    road.next = (road.next + 1) % kSamples;
    send_frame(Kind::Ping, token, steam, their_addr_);
}

bool DualPath::on_frame(std::span<const uint8_t> data, bool steam, const PeerAddr& from) {
    uint32_t magic = 0;
    if (data.size() < kHead) return false;
    std::memcpy(&magic, data.data(), 4);
    if (magic != kMagic) return false;
    if (data[4] != kVersion) return true;
    const auto kind = static_cast<Kind>(data[5]);
    const auto body = data.subspan(kHead);
    if (kind == Kind::Id) {
        uint64_t id = 0;
        if (steam || body.size() != 8) return true;  // only the room introduces somebody
        std::memcpy(&id, body.data(), 8);
        if (!id || id == steam_.own_id()) return true;
        if (id != their_id_ || !(from == their_addr_)) {
            forget_peer();
            their_id_ = id;
            their_addr_ = from;
            fast_ids_ = kFastIdsAfter;
            steam_.set_peer(id);
        }
        return true;
    }
    if (body.size() != 4 || !their_id_ || !(from == their_addr_)) return true;
    uint32_t token = 0;
    std::memcpy(&token, body.data(), 4);
    if (kind == Kind::Ping) {
        send_frame(Kind::Pong, token, steam, from);
    } else if (kind == Kind::Pong && token) {
        Road& road = steam ? by_steam_ : by_relay_;
        for (size_t i = 0; i < road.sent.size(); ++i) {
            if (road.sent[i] == token && road.rtt[i] < 0) {
                road.rtt[i] = static_cast<int>(std::min<uint32_t>(clock_() + 1 - token, 60000));
            }
        }
    }
    return true;
}

void DualPath::change(bool steam, bool lost) {
    if (on_steam_ == steam) return;
    on_steam_ = steam;
    changed_ms_ = clock_();
    pending_ = Change{steam, lost, by_steam_.median(), by_relay_.median()};
    if (lost) {
        resting_ = true;
        rest_until_ms_ = changed_ms_ + rest_ms_;
        rest_ms_ = std::min(rest_ms_ * 2, kRestMaxMs);
        by_steam_.reset();
    }
}

void DualPath::forget_peer() {
    if (their_id_) steam_.set_peer(0);
    their_id_ = 0;
    their_addr_ = {};
    by_steam_.reset();
    by_relay_.reset();
    on_steam_ = false;
    pending_.reset();
    resting_ = false;
    rest_ms_ = kRestMs;
    last_id_ms_ = 0;
}

std::optional<DualPath::Change> DualPath::take_change() {
    auto c = pending_;
    pending_.reset();
    return c;
}

void DualPath::poll(uint32_t now_ms) {
    relay_->poll(now_ms);
    steam_.link->poll(now_ms);
    const uint32_t now = clock_();
    const uint64_t own = steam_.own_id();
    if (!own || !steam_.link->ready()) {
        if (on_steam_) change(false, true);
        return;
    }
    const uint32_t every = !their_id_ || fast_ids_ > 0 ? kIdFastMs : kIdSlowMs;
    if (!last_id_ms_ || now - last_id_ms_ >= every) {
        last_id_ms_ = now | 1u;
        if (their_id_ && fast_ids_ > 0) --fast_ids_;
        // Before we know their place a host says it to whoever is in the room (there is only one).
        send_frame(Kind::Id, own, false, their_id_ ? their_addr_ : PeerAddr::relay());
    }
    if (!their_id_) return;
    if (resting_ && static_cast<int32_t>(now - rest_until_ms_) >= 0) resting_ = false;
    if (now - last_ping_ms_ >= kPingMs) {
        last_ping_ms_ = now;
        ping(by_relay_, false);
        if (!resting_) ping(by_steam_, true);
    }
    if (on_steam_ && now - by_steam_.heard_ms > kSilentMs) return change(false, true);
    if (on_steam_ && rest_ms_ > kRestMs && now - changed_ms_ > kRestMaxMs) rest_ms_ = kRestMs;  // proven again
    if (resting_ || (changed_ms_ && now - changed_ms_ < kHoldMs)) return;
    const int s = by_steam_.median(), r = by_relay_.median();
    const bool steam_ok = by_steam_.answers() >= kMinAnswers;
    if (!on_steam_) {
        // The relay may answer nothing at all (its port is blocked mid-game): Steam wins then too.
        const bool relay_dead = by_relay_.answers() == 0 && by_relay_.sent[kSamples - 1] != 0;
        if (steam_ok && now - by_steam_.heard_ms <= kSilentMs && ((r >= 0 && s + kBetterMs <= r) || relay_dead)) change(true, false);
    } else if (by_relay_.answers() >= kMinAnswers && r + kBetterMs <= s) {
        change(false, false);
    }
}

bool DualPath::send(const PeerAddr& to, std::span<const uint8_t> data) {
    if (on_steam_ && to.kind == PeerAddr::Kind::Relay && (to == their_addr_ || to.value == 0)) {
        if (steam_.link->send(PeerAddr::steam(their_id_), data)) return true;
        change(false, true);
    }
    return relay_->send(to, data);
}

std::optional<size_t> DualPath::recv(PeerAddr& from, std::span<uint8_t> buf, int timeout_ms) {
    const uint32_t deadline = clock_() + static_cast<uint32_t>(std::max(timeout_ms, 0));
    for (;;) {
        PeerAddr a;
        // Steam first: it has no socket to wait on.
        if (their_id_) {
            while (const auto n = steam_.link->recv(a, buf, 0)) {
                if (!(a == PeerAddr::steam(their_id_))) continue;
                by_steam_.heard_ms = clock_();
                if (on_frame(buf.first(*n), true, their_addr_)) continue;
                from = their_addr_;
                return n;
            }
        }
        const int32_t left = std::max(static_cast<int32_t>(deadline - clock_()), 0);
        const auto n = relay_->recv(a, buf, their_id_ ? std::min(left, 1) : left);
        if (n) {
            if (on_frame(buf.first(*n), false, a)) continue;
            from = a;
            return n;
        }
        if (static_cast<int32_t>(clock_() - deadline) >= 0) return std::nullopt;
    }
}

std::string DualPath::status() const {
    std::string s = relay_->status();
    if (!their_id_) return s + " | Steam route: " + (steam_.own_id() ? "the other player has not offered it" : "Steam is not ready");
    const auto ms = [](int v) { return v < 0 ? std::string("-") : std::to_string(v) + " ms"; };
    s += on_steam_ ? " | over Steam" : " | over the relay";
    s += " (Steam " + ms(by_steam_.median()) + ", relay " + ms(by_relay_.median()) + ")";
    return s;
}

}  // namespace cdmp::net
