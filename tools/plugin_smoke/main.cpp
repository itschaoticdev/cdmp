// Plugin API smoke test (0.5.114): links src/mod/plugin_api.cpp and drives it the way CoopLink does, with
// plugin callbacks that behave and ones that crash. Exit 0 = every check passed.
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define CDMP_PLUGIN_NO_LOADER
#include "../../include/cdmp_plugin.h"
#include "common/plugin_channels.h"
#include "mod/plugin_api.h"

extern "C" {
int cdmp_api_version();
const char* cdmp_mod_version();
int cdmp_is_connected();
int cdmp_is_host();
int cdmp_in_world();
int cdmp_peer_name(char* buf, int size);
int cdmp_register_channel(const char* name, cdmp_message_fn fn, void* user);
int cdmp_unregister_channel(const char* name);
int cdmp_send(const char* channel, const void* data, unsigned int len);
int cdmp_add_event_listener(cdmp_event_fn fn, void* user);
int cdmp_remove_event_listener(cdmp_event_fn fn, void* user);
}

namespace {
int g_fail = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

std::vector<int> g_events;
std::string g_got;
int g_crash_calls = 0;

void on_event(int e, void*) { g_events.push_back(e); }
void on_event_crash(int, void*) {
    volatile int* p = nullptr;
    *p = 1;  // access violation inside a plugin
}
void on_msg(const char* ch, const unsigned char* d, unsigned int n, void* user) {
    g_got = std::string(ch) + ":" + std::string(reinterpret_cast<const char*>(d), n);
    if (user) ++*static_cast<int*>(user);
}
void on_msg_crash(const char*, const unsigned char*, unsigned int, void*) {
    ++g_crash_calls;
    throw 42;  // a C++ exception out of a plugin
}
}  // namespace

int main() {
    using cdmp::plugin_api::LinkState;
    std::vector<std::vector<uint8_t>> wire;
    bool link_busy = false;
    auto send = [&](std::vector<uint8_t> b) {
        if (link_busy) return false;
        wire.push_back(std::move(b));
        return true;
    };
    check(cdmp_api_version() == 1, "api version 1");
    check(std::strcmp(cdmp_mod_version(), CDMP_VERSION) == 0, "mod version");
    check(cdmp_add_event_listener(on_event, nullptr) == CDMP_OK, "listener added");
    check(cdmp_add_event_listener(on_event_crash, nullptr) == CDMP_OK, "crashing listener added");
    int user_count = 0;
    check(cdmp_register_channel("smoke.chat", on_msg, &user_count) == CDMP_OK, "channel registered");
    check(cdmp_register_channel("smoke.chat", on_msg, nullptr) == CDMP_ERR_TAKEN, "channel taken");
    check(cdmp_register_channel("bad name", on_msg, nullptr) == CDMP_ERR_BAD_NAME, "bad channel name");
    check(cdmp_send("smoke.chat", "x", 1) == CDMP_ERR_NOT_CONNECTED, "no send while not connected");

    // Not connected, in the world.
    cdmp::plugin_api::tick(LinkState{false, false, true, "", 0}, 100, send);
    check(g_events.size() == 1 && g_events[0] == CDMP_EVENT_WORLD_ENTERED, "world entered event");
    // Connected as host to HAMTARO: the crashing listener faults and is switched off, the good one still hears it.
    cdmp::plugin_api::tick(LinkState{true, true, true, "HAMTARO", 1}, 200, send);
    check(g_events.size() == 2 && g_events[1] == CDMP_EVENT_CONNECTED, "connected event survives a crashing listener");
    char name[64] = {};
    check(cdmp_is_connected() == 1 && cdmp_is_host() == 1 && cdmp_in_world() == 1, "state flags");
    check(cdmp_peer_name(name, sizeof name) == 7 && std::strcmp(name, "HAMTARO") == 0, "peer name");
    char tiny[4] = {};
    check(cdmp_peer_name(tiny, sizeof tiny) == 7 && std::strcmp(tiny, "HAM") == 0, "peer name truncated safely");

    // Sending: queued, then handed to the link by tick.
    check(cdmp_send("smoke.chat", "hello", 5) == CDMP_OK, "send queued");
    check(cdmp_send("not.mine", "x", 1) == CDMP_ERR_NOT_REGISTERED, "send on an unregistered channel refused");
    std::vector<char> big(cdmp::plugin::kMaxPayload + 1, 'a');
    check(cdmp_send("smoke.chat", big.data(), static_cast<unsigned>(big.size())) == CDMP_ERR_TOO_BIG, "too big refused");
    check(cdmp_send("smoke.chat", nullptr, 3) == CDMP_ERR_BAD_ARG, "NULL data refused");
    link_busy = true;
    cdmp::plugin_api::tick(LinkState{true, true, true, "HAMTARO", 1}, 300, send);
    check(wire.empty(), "busy link: message waits");
    link_busy = false;
    cdmp::plugin_api::tick(LinkState{true, true, true, "HAMTARO", 1}, 400, send);
    const auto m = wire.empty() ? std::nullopt : cdmp::plugin::decode(wire[0]);
    check(wire.size() == 1 && m && m->channel == "smoke.chat" &&
              std::string(m->payload.begin(), m->payload.end()) == "hello",
          "message on the wire");
    int rate_refused = 0;
    for (int i = 0; i < 100; ++i) rate_refused += cdmp_send("smoke.chat", "y", 1) == CDMP_ERR_RATE ? 1 : 0;
    check(rate_refused > 0, "rate limit");

    // Receiving: the message reaches the callback with its user pointer.
    cdmp::plugin_api::on_message(wire[0]);
    check(g_got == "smoke.chat:hello" && user_count == 1, "message delivered");
    // A channel nobody listens to: dropped quietly.
    g_got.clear();
    const uint8_t z[] = {1};
    cdmp::plugin_api::on_message(cdmp::plugin::encode("nobody.here", z));
    check(g_got.empty(), "unknown channel dropped");
    cdmp::plugin_api::on_message(std::vector<uint8_t>{9, 'x'});
    check(g_got.empty(), "malformed dropped");
    // A plugin that throws: caught, its channel switched off, later messages no longer call it.
    check(cdmp_register_channel("smoke.boom", on_msg_crash, nullptr) == CDMP_OK, "crashing channel registered");
    cdmp::plugin_api::on_message(cdmp::plugin::encode("smoke.boom", z));
    cdmp::plugin_api::on_message(cdmp::plugin::encode("smoke.boom", z));
    check(g_crash_calls == 1, "crashing channel switched off after one crash");
    check(cdmp_register_channel("smoke.boom", on_msg, nullptr) == CDMP_OK, "its name is free again");

    // Peer changed, then the link is lost: events, and the queue is dropped.
    cdmp::plugin_api::tick(LinkState{true, true, true, "A K A", 2}, 500, send);
    check(g_events.back() == CDMP_EVENT_PEER_CHANGED, "peer changed event");
    cdmp::plugin_api::tick(LinkState{false, false, false, "", 2}, 600, send);
    check(g_events.size() >= 5 && g_events[g_events.size() - 2] == CDMP_EVENT_DISCONNECTED &&
              g_events.back() == CDMP_EVENT_WORLD_LEFT,
          "disconnected + world left events");
    check(cdmp_is_connected() == 0 && cdmp_peer_name(name, sizeof name) == 0, "state cleared");
    check(cdmp_remove_event_listener(on_event, nullptr) == CDMP_OK &&
              cdmp_remove_event_listener(on_event_crash, nullptr) == CDMP_ERR_NOT_REGISTERED,
          "listeners removed (the crashing one was already off)");
    check(cdmp_unregister_channel("smoke.chat") == CDMP_OK, "unregistered");
    std::printf("%s\n", cdmp::plugin_api::describe().c_str());
    std::printf(g_fail ? "PLUGIN SMOKE FAIL (%d)\n" : "PLUGIN SMOKE OK\n", g_fail);
    return g_fail ? 1 : 0;
}
