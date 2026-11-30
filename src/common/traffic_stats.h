#pragma once
// Traffic statistics of the co-op link: packets and bytes per kind of
// message (each GameEvent kind, each reliable kind, states, acks, control),
// sent and received, in 1 s windows; ping percentiles and packet loss.
//
// Fed with every datagram the session sends or accepts (mod.cpp), so it sees
// resends and acks too. "payload" is the useful bytes (an event's payload, a
// reliable fragment's chunk, a body otherwise); "wire" is the whole datagram
// plus the transport's known per-datagram overhead (IP/UDP, relay header and
// cipher). Over Steam that overhead is not known: wire = our datagram.
//
// Loss is seen in the other side's packet numbers (header seq, +1 per
// datagram): a gap is that many lost, a late one that arrives after all is
// given back. A jump of more than kRestartGap either way is a restarted peer.
//
// Pure logic, unit-tested; the network thread owns it (no locking).

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/protocol.h"

namespace cdmp {

class TrafficStats {
public:
    static constexpr uint32_t kWindowMs = 1000;
    static constexpr uint32_t kLongWindowMs = 30000;  // the log line and the ping percentiles
    static constexpr uint32_t kRestartGap = 1000;
    static constexpr size_t kMaxPings = 256;

    // Kind of message: group << 8 | kind (the event or reliable kind, else 0).
    enum Group : uint16_t { kControl = 0, kState = 1, kEvent = 2, kReliable = 3, kAck = 4, kOther = 5 };
    static constexpr size_t kKeys = 6 * 256;
    static constexpr uint16_t make_key(Group g, uint8_t kind = 0) { return static_cast<uint16_t>(g << 8 | kind); }

    struct Counts {
        uint64_t packets = 0, payload = 0, wire = 0;
        void add(uint64_t p, uint64_t w) {
            ++packets;
            payload += p;
            wire += w;
        }
        Counts& operator+=(const Counts& o) {
            packets += o.packets;
            payload += o.payload;
            wire += o.wire;
            return *this;
        }
    };
    struct Row {
        uint16_t key = 0;
        Counts sent, received;
        uint64_t wire() const { return sent.wire + received.wire; }
    };
    struct Window {
        uint32_t ms = 0;  // how long it covered
        std::vector<Row> rows;  // kinds with traffic, most wire bytes first
        Counts sent, received;
        uint64_t lost = 0;
        uint32_t max_loss_streak = 0;
    };

    // What one datagram is (header only; the session validates the rest).
    struct Classified {
        uint16_t key = make_key(kOther);
        size_t payload = 0;
        uint32_t seq = 0;
        std::optional<uint32_t> pong_origin;
    };
    static std::optional<Classified> classify(std::span<const uint8_t> d) {
        if (d.size() < proto::kHeaderSize) return std::nullopt;
        uint32_t magic = 0;
        std::memcpy(&magic, d.data(), 4);
        if (magic != proto::kMagic) return std::nullopt;
        Classified c;
        std::memcpy(&c.seq, d.data() + 8, 4);
        const size_t body = d.size() - proto::kHeaderSize;
        c.payload = body;
        const auto at16 = [&](size_t off, size_t n, void* out) {
            if (proto::kHeaderSize + off + n > d.size()) return false;
            std::memcpy(out, d.data() + proto::kHeaderSize + off, n);
            return true;
        };
        switch (static_cast<proto::Type>(d[6])) {
            case proto::Type::Hello:
            case proto::Type::Welcome:
            case proto::Type::Bye:
            case proto::Type::Ping:
                c.key = make_key(kControl);
                break;
            case proto::Type::Pong: {
                c.key = make_key(kControl);
                uint32_t origin = 0;
                if (at16(0, 4, &origin)) c.pong_origin = origin;
                break;
            }
            case proto::Type::PlayerState:
                c.key = make_key(kState);
                break;
            case proto::Type::GameEvent: {
                uint8_t kind = 0;
                uint16_t len = 0;
                at16(0, 1, &kind);
                if (at16(1, 2, &len)) c.payload = len;
                c.key = make_key(kEvent, kind);
                break;
            }
            case proto::Type::RelData: {
                uint8_t kind = 0;
                uint16_t len = 0;
                at16(12, 1, &kind);
                if (at16(13, 2, &len)) c.payload = len;
                c.key = make_key(kReliable, kind);
                break;
            }
            case proto::Type::RelAck:
                c.key = make_key(kAck);
                c.payload = 0;  // all overhead
                break;
            default:
                break;
        }
        c.payload = std::min(c.payload, body);
        return c;
    }

    static std::string key_name(uint16_t k) {
        const auto kind = static_cast<uint8_t>(k & 0xFF);
        static const char* const kEvents[] = {"?",        "Move",     "Action",   "Rotate",    "WallUp",
                                              "Equip",    "Docking",  "Relay",    "Damage",    "EnemyAct",
                                              "EnemyPos", "PlayerHit", "GuestHit", "TimeSync"};
        static const char* const kRel[] = {"?",           "Spawn",       "Despawn",    "Equip",  "Relay",
                                           "EnemySpawn",  "EnemyRemove", "EnemyState", "EnemyZone",
                                           "Loading"};
        switch (k >> 8) {
            case kControl: return "Control";
            case kState: return "State";
            case kAck: return "RelAck";
            case kEvent:
                return kind < std::size(kEvents) ? std::string("ev:") + kEvents[kind] : "ev:" + std::to_string(kind);
            case kReliable:
                return kind < std::size(kRel) ? std::string("rel:") + kRel[kind] : "rel:" + std::to_string(kind);
            default: return "Other";
        }
    }

    // Per-datagram bytes the transport adds that we know of (0 = unknown).
    void set_link_overhead(uint32_t bytes, bool known) {
        overhead_ = bytes;
        overhead_known_ = known;
    }
    bool wire_known() const { return overhead_known_; }

    // A datagram we sent (sent=true) or one from the other player we accepted.
    void add(bool sent, std::span<const uint8_t> d, uint32_t now_ms) {
        roll(now_ms);
        const auto c = classify(d);
        const uint16_t k = c ? c->key : make_key(kOther);
        const uint64_t payload = c ? c->payload : d.size();
        const uint64_t wire = d.size() + overhead_;
        auto& slot = cur_[k];
        (sent ? slot.sent : slot.received).add(payload, wire);
        if (sent || !c) return;
        if (c->pong_origin) add_ping(now_ms - *c->pong_origin, now_ms);
        note_seq(c->seq);
    }

    // Closes the 1 s and 30 s windows when due. Call every loop.
    void tick(uint32_t now_ms) { roll(now_ms); }

    // The last complete 1 s window, and the last complete 30 s one.
    const Window& last_second() const { return last_; }
    const Window& last_long() const { return last_long_; }
    // True once per completed 30 s window (for the log line).
    bool take_long_ready() {
        const bool r = long_ready_;
        long_ready_ = false;
        return r;
    }

    // Round trip percentile (0-100) over the last 30 s of pongs.
    std::optional<uint32_t> ping_percentile(uint32_t pct, uint32_t now_ms) const {
        std::vector<uint32_t> v;
        for (const auto& [at, rtt] : pings_) {
            if (now_ms - at <= kLongWindowMs) v.push_back(rtt);
        }
        if (v.empty()) return std::nullopt;
        std::sort(v.begin(), v.end());
        const size_t i = std::min(v.size() - 1, (v.size() * std::min<uint32_t>(pct, 100) + 99) / 100 - (pct ? 1 : 0));
        return v[i];
    }
    uint64_t lost_total() const { return lost_total_; }
    uint64_t received_total() const { return received_total_; }
    uint32_t loss_streak() const { return streak_; }  // missing right now (since the last arrival)

    // "ev:Move up 12.3 KB/s 40 pkt/s, down 9.8 KB/s 38 pkt/s" for one kind over `secs`.
    static std::string describe_row(const Row& r, double secs) {
        char line[160];
        std::snprintf(line, sizeof line, "%s up %.1f KB/s %.0f pkt/s, down %.1f KB/s %.0f pkt/s",
                      key_name(r.key).c_str(), r.sent.wire / 1024.0 / secs, r.sent.packets / secs,
                      r.received.wire / 1024.0 / secs, r.received.packets / secs);
        return line;
    }
    // The top n kinds of a window by wire bytes, one line each.
    static std::vector<std::string> top_lines(const Window& w, size_t n) {
        std::vector<std::string> out;
        const double secs = w.ms ? w.ms / 1000.0 : 1.0;
        for (size_t i = 0; i < w.rows.size() && i < n; ++i) out.push_back(describe_row(w.rows[i], secs));
        return out;
    }
    static std::string describe_top(const Window& w, size_t n) {
        std::string out;
        for (const auto& l : top_lines(w, n)) out += (out.empty() ? "" : " | ") + l;
        return out.empty() ? "no traffic" : out;
    }

    // The once-per-30 s log line.
    std::string log_line(uint32_t now_ms) const {
        const Window& w = last_long_;
        const double secs = w.ms ? w.ms / 1000.0 : 1.0;
        const auto p50 = ping_percentile(50, now_ms), p95 = ping_percentile(95, now_ms);
        char head[400];
        std::snprintf(head, sizeof head,
                      "Traffic %.0f s: up %.1f KB/s (payload %.1f) %.0f pkt/s, down %.1f KB/s (payload %.1f) %.0f "
                      "pkt/s%s | ping p50 %s p95 %s ms | lost %llu (%.1f %%), longest streak %u | top: ",
                      secs, w.sent.wire / 1024.0 / secs, w.sent.payload / 1024.0 / secs, w.sent.packets / secs,
                      w.received.wire / 1024.0 / secs, w.received.payload / 1024.0 / secs, w.received.packets / secs,
                      overhead_known_ ? "" : " (wire = datagrams; transport overhead unknown)",
                      p50 ? std::to_string(*p50).c_str() : "-", p95 ? std::to_string(*p95).c_str() : "-",
                      static_cast<unsigned long long>(w.lost),
                      w.received.packets + w.lost ? 100.0 * w.lost / (w.received.packets + w.lost) : 0.0,
                      w.max_loss_streak);
        return head + describe_top(w, 5);
    }

    void reset() { *this = TrafficStats{}; }

private:
    void add_ping(uint32_t rtt, uint32_t now_ms) {
        if (rtt > 60000) return;  // not one of ours (clock wrapped, forged)
        pings_.emplace_back(now_ms, rtt);
        while (pings_.size() > kMaxPings || (!pings_.empty() && now_ms - pings_.front().first > kLongWindowMs)) {
            pings_.pop_front();
        }
    }

    void note_seq(uint32_t seq) {
        ++received_total_;
        if (!has_seq_) {
            has_seq_ = true;
            next_seq_ = seq + 1;
            return;
        }
        const int32_t d = static_cast<int32_t>(seq - next_seq_);
        if (d == 0) {
            streak_ = 0;
            next_seq_ = seq + 1;
        } else if (d > 0 && static_cast<uint32_t>(d) <= kRestartGap) {
            lost_ += static_cast<uint32_t>(d);
            lost_total_ += static_cast<uint32_t>(d);
            streak_ = static_cast<uint32_t>(d);
            max_streak_ = std::max(max_streak_, streak_);
            next_seq_ = seq + 1;
        } else if (d < 0 && static_cast<uint32_t>(-d) <= kRestartGap) {
            // Late (reordered): it was counted as lost.
            if (lost_ > 0) --lost_;
            if (lost_total_ > 0) --lost_total_;
        } else {
            next_seq_ = seq + 1;  // the other side restarted
            streak_ = 0;
        }
    }

    Window close(const std::array<Row, kKeys>& rows, uint32_t ms, uint64_t lost, uint32_t streak) const {
        Window w;
        w.ms = ms;
        w.lost = lost;
        w.max_loss_streak = streak;
        for (size_t k = 0; k < kKeys; ++k) {
            const Row& r = rows[k];
            if (!r.sent.packets && !r.received.packets) continue;
            Row out = r;
            out.key = static_cast<uint16_t>(k);
            w.sent += r.sent;
            w.received += r.received;
            w.rows.push_back(out);
        }
        std::stable_sort(w.rows.begin(), w.rows.end(), [](const Row& a, const Row& b) { return a.wire() > b.wire(); });
        return w;
    }

    void roll(uint32_t now_ms) {
        if (!started_) {
            started_ = true;
            start_ms_ = long_start_ms_ = now_ms;
            return;
        }
        if (now_ms - start_ms_ >= kWindowMs) {
            const uint32_t covered = std::min<uint32_t>(now_ms - start_ms_, kWindowMs * 2);
            last_ = close(cur_, covered, lost_, max_streak_);
            for (size_t k = 0; k < kKeys; ++k) {
                long_[k].sent += cur_[k].sent;
                long_[k].received += cur_[k].received;
                cur_[k] = Row{};
            }
            long_lost_ += lost_;
            long_streak_ = std::max(long_streak_, max_streak_);
            lost_ = 0;
            max_streak_ = 0;
            // A gap without any call (a hitch) is not spread over windows: it starts anew.
            start_ms_ = now_ms - start_ms_ < 2 * kWindowMs ? start_ms_ + kWindowMs : now_ms;
        }
        if (now_ms - long_start_ms_ >= kLongWindowMs) {
            last_long_ = close(long_, now_ms - long_start_ms_, long_lost_, long_streak_);
            long_.fill(Row{});
            long_lost_ = 0;
            long_streak_ = 0;
            long_start_ms_ = now_ms;
            long_ready_ = true;
        }
    }

    uint32_t overhead_ = 0;
    bool overhead_known_ = false;
    bool started_ = false;
    uint32_t start_ms_ = 0, long_start_ms_ = 0;
    std::array<Row, kKeys> cur_{}, long_{};
    Window last_, last_long_;
    bool long_ready_ = false;
    std::deque<std::pair<uint32_t, uint32_t>> pings_;  // (arrival, rtt)
    bool has_seq_ = false;
    uint32_t next_seq_ = 0;
    uint64_t lost_ = 0, long_lost_ = 0, lost_total_ = 0, received_total_ = 0;
    uint32_t streak_ = 0, max_streak_ = 0, long_streak_ = 0;
};

}  // namespace cdmp
