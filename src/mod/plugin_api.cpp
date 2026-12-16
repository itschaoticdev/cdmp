// 0.5.114: plugin API for other .asi mods (Kody 12-16: "make both mods capable to use mods on it, full plugin").
// Public header: include/cdmp_plugin.h; docs: docs/PLUGINS.md. Pure parts: common/plugin_channels.h.
#include "mod/plugin_api.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <deque>
#include <algorithm>
#include <mutex>
#include <optional>
#include <set>
#include <utility>

#define CDMP_PLUGIN_NO_LOADER  // cdmp_load is for plugins
#include "../../include/cdmp_plugin.h"
#include "common/plugin_channels.h"
#include "mod/log.h"

namespace cdmp::plugin_api {
namespace {

constexpr size_t kMaxListeners = 64;
constexpr size_t kOutPerTick = 16;  // messages handed to the link per network loop

struct Listener {
    cdmp_event_fn fn = nullptr;
    void* user = nullptr;
};

std::mutex g_mu;
plugin::Registry<cdmp_message_fn> g_channels;
std::vector<Listener> g_listeners;
std::deque<std::vector<uint8_t>> g_out;
plugin::RateLimit g_rate;
std::string g_partner;
std::set<std::string> g_unknown_logged;
std::atomic<bool> g_connected{false}, g_host{false}, g_in_world{false};
std::atomic<uint64_t> g_in{0}, g_sent{0}, g_dropped{0}, g_faults{0};
// What the network thread saw last loop (events are edges of these).
LinkState g_prev;
bool g_have_prev = false;

// No C++ objects in these two: __try needs a function without unwinding.
DWORD call_message(cdmp_message_fn fn, const char* channel, const unsigned char* data, unsigned int len, void* user) {
    __try {
        fn(channel, data, len, user);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
    return 0;
}

DWORD call_event(cdmp_event_fn fn, int event, void* user) {
    __try {
        fn(event, user);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
    return 0;
}

const char* event_name(int e) {
    switch (e) {
        case CDMP_EVENT_CONNECTED: return "connected";
        case CDMP_EVENT_DISCONNECTED: return "disconnected";
        case CDMP_EVENT_PEER_CHANGED: return "peer changed";
        case CDMP_EVENT_WORLD_ENTERED: return "world entered";
        case CDMP_EVENT_WORLD_LEFT: return "world left";
        default: return "?";
    }
}

void fire(int event) {
    std::vector<Listener> ls;
    {
        std::lock_guard lock(g_mu);
        ls = g_listeners;
    }
    for (const auto& l : ls) {
        if (const DWORD code = call_event(l.fn, event, l.user)) {
            ++g_faults;
            log::warn("Plugins: an event listener crashed (0x{:08X}) on '{}'; it is switched off",
                      static_cast<uint32_t>(code), event_name(event));
            std::lock_guard lock(g_mu);
            std::erase_if(g_listeners, [&](const Listener& x) { return x.fn == l.fn && x.user == l.user; });
        }
    }
}

}  // namespace

void tick(const LinkState& s, uint32_t now_ms, const std::function<bool(std::vector<uint8_t>)>& send) {
    (void)now_ms;
    {
        std::lock_guard lock(g_mu);
        g_partner = s.connected ? s.partner : std::string();
        if (!s.connected) g_out.clear();  // nothing waits for a link that is gone
    }
    g_connected = s.connected;
    g_host = s.connected && s.host;
    g_in_world = s.in_world;
    if (!g_have_prev) {
        g_have_prev = true;
        g_prev = LinkState{};
    }
    // Events, in a fixed order: link first, then the world.
    if (s.connected && !g_prev.connected) {
        fire(CDMP_EVENT_CONNECTED);
    } else if (!s.connected && g_prev.connected) {
        fire(CDMP_EVENT_DISCONNECTED);
    } else if (s.connected && (s.partner != g_prev.partner || s.epoch != g_prev.epoch)) {
        fire(CDMP_EVENT_PEER_CHANGED);
    }
    if (s.in_world != g_prev.in_world) fire(s.in_world ? CDMP_EVENT_WORLD_ENTERED : CDMP_EVENT_WORLD_LEFT);
    g_prev = s;
    if (!s.connected) return;
    for (size_t i = 0; i < kOutPerTick; ++i) {
        std::vector<uint8_t> msg;
        {
            std::lock_guard lock(g_mu);
            if (g_out.empty()) break;
            msg = g_out.front();
        }
        if (!send(msg)) break;  // the link is busy: it stays first in line
        std::lock_guard lock(g_mu);
        if (!g_out.empty()) g_out.pop_front();
        ++g_sent;
    }
}

void on_message(std::span<const uint8_t> bytes) {
    const auto m = plugin::decode(bytes);
    if (!m) {
        ++g_dropped;
        return;
    }
    std::optional<plugin::Registry<cdmp_message_fn>::Slot> slot;
    {
        std::lock_guard lock(g_mu);
        slot = g_channels.find(m->channel);
        if (!slot) {
            ++g_dropped;
            // Quietly: one log line per channel name (the other player runs a plugin we don't).
            if (g_unknown_logged.size() < 32 && g_unknown_logged.insert(m->channel).second) {
                log::info("Plugins: the other player's plugin sent on '{}', which no plugin here listens to; "
                          "dropped",
                          m->channel);
            }
            return;
        }
    }
    ++g_in;
    const unsigned char* data = m->payload.empty() ? reinterpret_cast<const unsigned char*>("") : m->payload.data();
    if (const DWORD code = call_message(slot->fn, m->channel.c_str(), data,
                                        static_cast<unsigned int>(m->payload.size()), slot->user)) {
        ++g_faults;
        log::warn("Plugins: the plugin on channel '{}' crashed (0x{:08X}) handling a message; the channel is "
                  "switched off",
                  m->channel, static_cast<uint32_t>(code));
        std::lock_guard lock(g_mu);
        g_channels.remove(m->channel);
    }
}

std::string describe() {
    std::lock_guard lock(g_mu);
    return "plugins: " + std::to_string(g_channels.size()) + " channel(s), " + std::to_string(g_listeners.size()) +
           " listener(s), in " + std::to_string(g_in.load()) + " / out " + std::to_string(g_sent.load()) +
           " / dropped " + std::to_string(g_dropped.load()) + " / crashed " + std::to_string(g_faults.load());
}

}  // namespace cdmp::plugin_api

using namespace cdmp;

extern "C" {

__declspec(dllexport) int cdmp_api_version() { return CDMP_PLUGIN_API_VERSION; }

__declspec(dllexport) const char* cdmp_mod_version() { return CDMP_VERSION; }

__declspec(dllexport) int cdmp_is_connected() { return plugin_api::g_connected ? 1 : 0; }

__declspec(dllexport) int cdmp_is_host() { return plugin_api::g_host ? 1 : 0; }

__declspec(dllexport) int cdmp_in_world() { return plugin_api::g_in_world ? 1 : 0; }

__declspec(dllexport) int cdmp_peer_name(char* buf, int size) {
    std::lock_guard lock(plugin_api::g_mu);
    const std::string& p = plugin_api::g_partner;
    if (buf && size > 0) {
        const size_t n = std::min(p.size(), static_cast<size_t>(size - 1));
        std::memcpy(buf, p.data(), n);
        buf[n] = 0;
    }
    return static_cast<int>(p.size());
}

__declspec(dllexport) int cdmp_register_channel(const char* name, cdmp_message_fn fn, void* user) {
    if (!name) return CDMP_ERR_BAD_NAME;
    std::lock_guard lock(plugin_api::g_mu);
    const int r = plugin_api::g_channels.add(name, fn, user);
    if (r == plugin::kOk) log::info("Plugins: channel '{}' registered", name);
    return r;
}

__declspec(dllexport) int cdmp_unregister_channel(const char* name) {
    if (!name) return CDMP_ERR_BAD_NAME;
    std::lock_guard lock(plugin_api::g_mu);
    return plugin_api::g_channels.remove(name);
}

__declspec(dllexport) int cdmp_send(const char* channel, const void* data, unsigned int len) {
    if (!channel || !plugin::valid_channel(channel)) return CDMP_ERR_BAD_NAME;
    if (!data && len) return CDMP_ERR_BAD_ARG;
    if (len > plugin::kMaxPayload) return CDMP_ERR_TOO_BIG;
    if (!plugin_api::g_connected) return CDMP_ERR_NOT_CONNECTED;
    std::lock_guard lock(plugin_api::g_mu);
    if (!plugin_api::g_channels.has(channel)) return CDMP_ERR_NOT_REGISTERED;
    if (plugin_api::g_out.size() >= plugin::kMaxQueued) return CDMP_ERR_FULL;
    if (!plugin_api::g_rate.allow(channel, len, GetTickCount())) return CDMP_ERR_RATE;
    plugin_api::g_out.push_back(
        plugin::encode(channel, std::span<const uint8_t>(static_cast<const uint8_t*>(data), len)));
    return CDMP_OK;
}

__declspec(dllexport) int cdmp_add_event_listener(cdmp_event_fn fn, void* user) {
    if (!fn) return CDMP_ERR_BAD_ARG;
    std::lock_guard lock(plugin_api::g_mu);
    if (plugin_api::g_listeners.size() >= plugin_api::kMaxListeners) return CDMP_ERR_FULL;
    plugin_api::g_listeners.push_back({fn, user});
    return CDMP_OK;
}

__declspec(dllexport) int cdmp_remove_event_listener(cdmp_event_fn fn, void* user) {
    std::lock_guard lock(plugin_api::g_mu);
    const auto before = plugin_api::g_listeners.size();
    std::erase_if(plugin_api::g_listeners,
                  [&](const plugin_api::Listener& l) { return l.fn == fn && l.user == user; });
    return plugin_api::g_listeners.size() < before ? CDMP_OK : CDMP_ERR_NOT_REGISTERED;
}

}  // extern "C"
