#pragma once
// 0.5.114: the plugin API other .asi mods call (include/cdmp_plugin.h; the exports are in plugin_api.cpp).
// CoopLink drives it from the network thread: tick() every loop (state, events, outgoing messages) and
// on_message() for each RelKind::Plugin message from the other player.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace cdmp::plugin_api {

struct LinkState {
    bool connected = false;
    bool host = false;
    bool in_world = false;
    std::string partner;
    uint32_t epoch = 0;
};

// send(bytes) queues one RelKind::Plugin message on the co-op link; false = not now (backlog).
void tick(const LinkState& state, uint32_t now_ms, const std::function<bool(std::vector<uint8_t>)>& send);
void on_message(std::span<const uint8_t> bytes);
// For the status line: "plugins: 2 channel(s), 1 listener(s), in 14 / out 9 / dropped 0".
std::string describe();

}  // namespace cdmp::plugin_api
