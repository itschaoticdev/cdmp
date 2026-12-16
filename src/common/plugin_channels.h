#pragma once
// 0.5.114: the pure part of the plugin API (include/cdmp_plugin.h, src/mod/plugin_api.cpp): channel names,
// the wire framing of a plugin message, the registry, and the caps that keep a plugin from flooding the
// co-op link. A plugin message travels as RelKind::Plugin (older builds acknowledge and drop it, no
// protocol bump). Tests: tests/plugin_tests.inc.
//
// Wire: u8 channel name length | channel name | payload.

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cdmp::plugin {

inline constexpr size_t kMaxChannelName = 32;
inline constexpr size_t kMaxPayload = 16 * 1024;     // one message
inline constexpr size_t kMaxChannels = 64;           // registered by all plugins together
inline constexpr uint32_t kMsgsPerSec = 30;          // per channel (burst = one second's worth)
inline constexpr uint32_t kBytesPerSec = 64 * 1024;  // all channels together
inline constexpr size_t kMaxQueued = 256;            // messages waiting to go out

// 1-32 of A-Z a-z 0-9 . _ - ; "mymod.sync" style names keep plugins apart.
inline bool valid_channel(std::string_view name) {
    if (name.empty() || name.size() > kMaxChannelName) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
               c == '_' || c == '-';
    });
}

inline std::vector<uint8_t> encode(std::string_view channel, std::span<const uint8_t> payload) {
    std::vector<uint8_t> out;
    out.reserve(1 + channel.size() + payload.size());
    out.push_back(static_cast<uint8_t>(channel.size()));
    out.insert(out.end(), channel.begin(), channel.end());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

struct Message {
    std::string channel;
    std::vector<uint8_t> payload;
};

// nullopt for a bad channel name or an oversize payload.
inline std::optional<Message> decode(std::span<const uint8_t> b) {
    if (b.empty()) return std::nullopt;
    const size_t len = b[0];
    if (1 + len > b.size()) return std::nullopt;
    Message m;
    m.channel.assign(reinterpret_cast<const char*>(b.data() + 1), len);
    if (!valid_channel(m.channel)) return std::nullopt;
    if (b.size() - 1 - len > kMaxPayload) return std::nullopt;
    m.payload.assign(b.begin() + 1 + static_cast<std::ptrdiff_t>(len), b.end());
    return m;
}

// Result codes, the same numbers as include/cdmp_plugin.h.
enum Result : int {
    kOk = 0,
    kBadName = -1,
    kTaken = -2,
    kFull = -3,
    kNotConnected = -4,
    kTooBig = -5,
    kRate = -6,
    kNotRegistered = -7,
    kBadArg = -8,
};

// Who listens on which channel. Fn is the plugin's callback type; the registry only stores it.
template <typename Fn>
class Registry {
public:
    struct Slot {
        Fn fn{};
        void* user = nullptr;
    };
    int add(std::string_view name, Fn fn, void* user) {
        if (!valid_channel(name)) return kBadName;
        if (!fn) return kBadArg;
        if (slots_.count(std::string(name))) return kTaken;
        if (slots_.size() >= kMaxChannels) return kFull;
        slots_[std::string(name)] = {fn, user};
        return kOk;
    }
    int remove(std::string_view name) { return slots_.erase(std::string(name)) ? kOk : kNotRegistered; }
    std::optional<Slot> find(std::string_view name) const {
        const auto it = slots_.find(std::string(name));
        if (it == slots_.end()) return std::nullopt;
        return it->second;
    }
    bool has(std::string_view name) const { return slots_.count(std::string(name)) != 0; }
    size_t size() const { return slots_.size(); }
    void clear() { slots_.clear(); }

private:
    std::map<std::string, Slot, std::less<>> slots_;
};

// Token buckets: kMsgsPerSec per channel, kBytesPerSec for all. Refills with time (ms).
class RateLimit {
public:
    bool allow(std::string_view channel, size_t bytes, uint32_t now_ms) {
        refill(now_ms);
        auto& b = channels_[std::string(channel)];
        if (!b.init) {
            b = {static_cast<double>(kMsgsPerSec), true};
        }
        if (b.tokens < 1.0 || bytes_ < static_cast<double>(bytes)) return false;
        b.tokens -= 1.0;
        bytes_ -= static_cast<double>(bytes);
        return true;
    }

private:
    struct Bucket {
        double tokens = 0;
        bool init = false;
    };
    void refill(uint32_t now_ms) {
        if (!have_ms_) {
            have_ms_ = true;
            last_ms_ = now_ms;
            return;
        }
        const double dt = static_cast<double>(now_ms - last_ms_) / 1000.0;
        last_ms_ = now_ms;
        if (dt <= 0) return;
        for (auto& [_, b] : channels_) b.tokens = std::min<double>(kMsgsPerSec, b.tokens + dt * kMsgsPerSec);
        bytes_ = std::min<double>(kBytesPerSec, bytes_ + dt * kBytesPerSec);
    }
    std::map<std::string, Bucket, std::less<>> channels_;
    double bytes_ = kBytesPerSec;
    uint32_t last_ms_ = 0;
    bool have_ms_ = false;
};

}  // namespace cdmp::plugin
