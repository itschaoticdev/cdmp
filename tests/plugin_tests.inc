// plugin API, pure part (common/plugin_channels.h, 0.5.114)

void test_plugin_channels() {
    using namespace cdmp::plugin;
    CHECK(valid_channel("mymod.sync") && valid_channel("a") && valid_channel("A-b_c.9"));
    CHECK(!valid_channel("") && !valid_channel("has space") && !valid_channel("slash/x") &&
          !valid_channel(std::string(kMaxChannelName + 1, 'a')) && valid_channel(std::string(kMaxChannelName, 'a')));
    const uint8_t data[] = {1, 2, 3};
    const auto bytes = encode("mymod.sync", data);
    const auto m = decode(bytes);
    CHECK(m && m->channel == "mymod.sync" && m->payload == std::vector<uint8_t>({1, 2, 3}));
    CHECK(decode(encode("empty.ok", {})) && decode(encode("empty.ok", {}))->payload.empty());
    CHECK(!decode({}));
    std::vector<uint8_t> cut = {20, 'a', 'b'};  // name longer than the message
    CHECK(!decode(cut));
    std::vector<uint8_t> bad = {3, 'a', ' ', 'b'};  // a space in the name
    CHECK(!decode(bad));
    std::vector<uint8_t> big(kMaxPayload + 1, 0);
    CHECK(!decode(encode("x", big)));
    std::vector<uint8_t> max(kMaxPayload, 0);
    CHECK(decode(encode("x", max)));
}

namespace plugin_test {
int g_calls = 0;
void fn_a(const char*, const unsigned char*, unsigned int, void*) { ++g_calls; }
void fn_b(const char*, const unsigned char*, unsigned int, void*) {}
}  // namespace plugin_test

void test_plugin_registry() {
    using namespace cdmp::plugin;
    using Fn = void (*)(const char*, const unsigned char*, unsigned int, void*);
    Registry<Fn> r;
    int user = 7;
    CHECK(r.add("mymod.sync", plugin_test::fn_a, &user) == kOk);
    CHECK(r.add("mymod.sync", plugin_test::fn_b, nullptr) == kTaken);
    CHECK(r.add("bad name", plugin_test::fn_b, nullptr) == kBadName);
    CHECK(r.add("other.ch", nullptr, nullptr) == kBadArg);
    const auto slot = r.find("mymod.sync");
    CHECK(slot && slot->fn == plugin_test::fn_a && slot->user == &user);
    // Unknown channel: no slot, the message is dropped by the caller.
    CHECK(!r.find("nobody.listens"));
    CHECK(r.remove("mymod.sync") == kOk && r.remove("mymod.sync") == kNotRegistered && r.size() == 0);
    for (size_t i = 0; i < kMaxChannels; ++i) CHECK(r.add("c" + std::to_string(i), plugin_test::fn_b, nullptr) == kOk);
    CHECK(r.add("one.more", plugin_test::fn_b, nullptr) == kFull);
}

void test_plugin_rate() {
    using namespace cdmp::plugin;
    RateLimit rl;
    uint32_t now = 1000;
    int ok = 0;
    for (int i = 0; i < 100; ++i) ok += rl.allow("a", 10, now) ? 1 : 0;
    CHECK(ok == static_cast<int>(kMsgsPerSec));  // a one-second burst, then refused
    CHECK(rl.allow("b", 10, now));               // per channel
    now += 1000;                                  // a second later: full again
    ok = 0;
    for (int i = 0; i < 100; ++i) ok += rl.allow("a", 10, now) ? 1 : 0;
    CHECK(ok == static_cast<int>(kMsgsPerSec));
    // Bytes for all channels together.
    RateLimit bytes;
    CHECK(bytes.allow("x", kBytesPerSec - 100, 5000));
    CHECK(!bytes.allow("y", 200, 5000));
    CHECK(bytes.allow("y", 200, 5500));  // half a second refills half the budget
}
