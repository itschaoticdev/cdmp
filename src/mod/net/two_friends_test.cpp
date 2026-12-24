#include "mod/net/two_friends_test.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <optional>
#include <string>

#include "common/twin_copy.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/player_reader.h"
#include "mod/log.h"
#include "mod/net/horse_diag.h"
#include "mod/net/local_capture.h"
#include "mod/net/puppet_minimap.h"
#include "mod/net/remote_puppet.h"
#include "mod/render/dx12_hook.h"
#include "mod/render/hud.h"
#include "mod/save_backup_task.h"

namespace cdmp::net {
namespace {

using twin_copy::Verdict;

constexpr float kSide = 2.5f;             // the first copy on one side of us, the second on the other
constexpr uint64_t kDelayMs = 300;        // the copies play what we did this much later, as over a network
constexpr uint64_t kSettleMs = 15000;     // in the world this long before the copies load (frame rate baseline)
constexpr uint64_t kResettleMs = 5000;    // the same after a loading screen
constexpr uint64_t kAppearMs = 15000;     // a load that shows nothing by then is tried again
constexpr float kNearM = 15.0f;
constexpr float kJumpM = 100.0f;          // our own place moved this far between two looks: a fast travel
constexpr uint64_t kGearAfterMs = 30000;  // both seen this long before the gear check

std::atomic<float> g_x{NAN}, g_y{0.0f}, g_z{0.0f};
// The copies are loaded and get our events. Off while they load, so that only one thread at a time drives them.
std::atomic<bool> g_feed{false};

float distance(const proto::Vec3& a, const proto::Vec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

void say(const std::string& text, bool warn, unsigned ms = 4000) {
    render::hud_notice(render::NoticeSlot::Test, text, warn, ms);
}

std::string clock_text(uint64_t ms) { return std::format("{}:{:02}", ms / 60000, ms / 1000 % 60); }

std::string slots_text(const std::vector<uint16_t>& v) {
    std::string s;
    for (uint16_t x : v) s += std::format(" {}", x);
    return s;
}

// Our own events, as another player's: what co-op does, minus the network. Sniffer's writer thread.
void sink(const proto::GameEvent& ev) {
    if (ev.kind == proto::EventKind::Damage) return;  // same world: it would double every hit
    puppet_note_pre_action(ev);
    if (!g_feed.load()) return;
    if (const float x = g_x.load(); std::isfinite(x)) puppet_note_remote_position({x, g_y.load(), g_z.load()});
    puppet_event(ev, static_cast<int64_t>(kDelayMs), kDelayMs);
}

// Frames per second over a stretch of time.
struct Fps {
    uint64_t t0 = 0, n0 = 0;
    void start() { t0 = GetTickCount64(), n0 = render::presents(); }
    double value() const {
        const uint64_t dt = GetTickCount64() - t0;
        return t0 && dt ? 1000.0 * static_cast<double>(render::presents() - n0) / static_cast<double>(dt) : 0.0;
    }
};

// The equipment lists of the two copies must be separate: one item comes off the second copy only, and the
// first one (and we) must keep theirs.
struct GearCheck {
    int step = 0;
    uint64_t at = 0;
    uint16_t slot = 0;
    GearRead first;
    std::optional<GearRead> own;  // extra: not every game may show it

    int run(uint64_t now) {
        if (step == 0) {
            const auto a = puppet_read_gear(twin_copy::kPlayer1), b = puppet_read_gear(twin_copy::kPlayer2);
            const auto o = puppet_read_gear(capture_own_player_key());
            if (!a || !b || b->slots.empty()) {
                if (!at) at = now;
                if (now - at > 60000) {
                    log::warn("Two-friends test: gear not readable (first {}, second {}, ours {})", a.has_value(),
                              b.has_value(), o.has_value());
                    at = now;
                }
                return 0;
            }
            first = *a, own = o, slot = b->slots.front();
            log::info("Two-friends test: gear check: first copy{} | second{} | ours{}; slot {} comes off the second",
                      slots_text(a->slots), slots_text(b->slots), o ? slots_text(o->slots) : " ?", slot);
            puppet_twin_unequip(slot, b->serial);
            step = 1, at = now;
            return 0;
        }
        if (now - at < 3000) return 0;
        const auto a = puppet_read_gear(twin_copy::kPlayer1), b = puppet_read_gear(twin_copy::kPlayer2);
        const auto o = puppet_read_gear(capture_own_player_key());
        if (!a || !b) {  // a loading screen in between: again
            step = 0, at = 0;
            return 0;
        }
        const auto has = [&](const GearRead& g) { return std::find(g.slots.begin(), g.slots.end(), slot) != g.slots.end(); };
        const bool gone = !has(*b);
        // Only the slot we took: the player may have changed something else of their own meanwhile.
        const bool mixed = (has(first) && !has(*a)) ||
                           (own && o && has(*own) && !has(*o));
        log::info("Two-friends test: gear after: first copy{} | second{} | ours{} -> {}", slots_text(a->slots),
                  slots_text(b->slots), o ? slots_text(o->slots) : " ?",
                  mixed ? "MIXED" : gone ? "separate" : "the item did not come off; again in a minute");
        if (mixed) return -1;
        if (gone) return 1;
        step = 0, at = 0;
        return 0;
    }
};

}  // namespace

void two_friends_test_loop(void* stop, bool sniffer_ok, int minimap_icon) {
    const auto sleep = [stop](DWORD ms) { return WaitForSingleObject(stop, ms) == WAIT_OBJECT_0; };
    const auto refuse = [&](const char* why) {
        log::warn("Two-friends test: not started: {}", why);
        say(std::format("3-player test could not start: {}. Please send your log.", why), true, 120000);
    };
    if (!sniffer_ok) return refuse("the game's messages could not be read");
    // The same guards as in co-op: without them no copy goes in.
    puppet_set_horse_enabled(false);
    puppet_set_equip_enabled(true);
    capture_set_damage_enabled(false);
    puppet_install_climb_fix();
    if (!horse_diag_install(/*contain=*/true) || !puppet_install_layer_guards()) {
        return refuse("the crash guards could not be installed");
    }
    capture_install_equip_hook();
    puppet_minimap_install(minimap_icon);
    puppet_set_offset(kSide);
    puppet_set_twin(true, -2 * kSide);
    save_backup_start_once();
    capture_set_sink(sink);
    log::info("Two-friends test: ready; the copies load {} s after you are in the world (F10 ends the test)",
              kSettleMs / 1000);
    say("3-player test is on. Load your save.", false, 20000);

    game::PlayerReader reader;
    reader.init();
    Verdict v;
    GearCheck gear;
    Fps before, during;
    double fps_before = 0;
    std::optional<proto::Vec3> last_pos;
    uint64_t world_since = 0, seen_ms = 0, loaded_at = 0, next_load = 0, last_line = 0;
    bool travelled = false, ever_loaded = false, f10_was = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    Verdict::State told = Verdict::State::Running;
    const char* ended = nullptr;

    while (!ended) {
        if (sleep(100)) break;
        const uint64_t now = GetTickCount64();
        const auto me = reader.read();
        if (me) {
            if (last_pos && distance(*last_pos, me->position) > kJumpM) travelled = true;
            last_pos = me->position;
            g_x = me->position.x, g_y = me->position.y, g_z = me->position.z;
            seen_ms = now;
            if (!world_since) {
                world_since = now;
                if (!ever_loaded) before.start();
            }
        } else if (now - seen_ms > 500) {
            world_since = 0;
            g_x = NAN;
        }
        capture_note_in_world(world_since != 0);
        const uint64_t in_world_ms = world_since ? now - world_since : 0;

        const bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        if (f10 && !f10_was) ended = "ended with F10";
        f10_was = f10;

        // A loading screen (or a fast travel without one): the game drops the copies; they load again after it.
        if (loaded_at && (travelled || !world_since)) {
            log::info("Two-friends test: loading screen or fast travel; the copies load again after it");
            v.on_loading_screen();
            g_feed = false;
            if (world_since) puppet_remove();  // still here (a short hop): take them out properly
            else puppet_forget();
            loaded_at = 0;
            world_since = world_since ? now : 0;
            next_load = now + 2000;
        }
        travelled = false;

        const bool paused = puppet_local_paused();
        if (!loaded_at && world_since && !paused && now >= next_load && now - world_since >= (ever_loaded ? kResettleMs : kSettleMs)) {
            if (!save_backup_done() && now - world_since < 120000) {
                next_load = now + 1000;  // the save's copy first
            } else if (auto info = me ? capture_spawn_info(me->position, me->rotation) : std::nullopt) {
                if (!ever_loaded) fps_before = before.value();
                capture_resend_last_action();
                if (puppet_spawn(*info)) {
                    g_feed = true;
                    v.on_load();
                    loaded_at = now;
                    if (!ever_loaded) during.start();
                    ever_loaded = true;
                }
                next_load = now + 5000;
            } else {
                next_load = now + 2000;
            }
        }

        twin_copy::Sample s;
        std::optional<proto::Vec3> p1, p2;
        if (loaded_at && me) {
            p1 = game::actor_world_position(twin_copy::kPlayer1);
            p2 = game::actor_world_position(twin_copy::kPlayer2);
            s.in_world = true;
            s.excused = paused;
            s.first = p1.has_value(), s.second = p2.has_value();
            s.first_near = p1 && distance(*p1, me->position) < kNearM;
            s.second_near = p2 && distance(*p2, me->position) < kNearM;
        }
        const bool lost = v.add(s, now);
        // Loaded and never shown, lost, or a reload the first copy asked for (a dismount, a jump of place).
        const bool wanted = puppet_take_reload_request();
        const bool no_show = loaded_at && !v.seen_both && !paused && now - loaded_at > kAppearMs;
        if (loaded_at && (lost || wanted || no_show)) {
            log::warn("Two-friends test: loading both again: {} (first copy {}, second {})",
                      lost ? "the second copy was lost" : no_show ? "not both appeared" : "the first copy asked for it",
                      p1 ? std::format("{:.1f} m away", distance(*p1, *last_pos)) : std::string("missing"),
                      p2 ? std::format("{:.1f} m away", distance(*p2, *last_pos)) : std::string("missing"));
            g_feed = false;
            puppet_remove();
            loaded_at = 0;
            next_load = now + 2000;
        }
        if (!v.gear && v.seen_both && loaded_at && s.first && s.second && v.good_ms >= kGearAfterMs) v.gear = gear.run(now);

        const auto state = v.state();
        if (now - last_line >= 1000) {
            const std::string line =
                !ever_loaded ? std::format("3-player test: {}", world_since ? std::format("the copies appear in {} s",
                                                                        in_world_ms < kSettleMs ? (kSettleMs - in_world_ms) / 1000 + 1 : 1)
                                                                    : std::string("load your save"))
                : state == Verdict::State::Running
                    ? std::format("3-player test: both seen {} of {} | fast travel {} | gear {} | {} - play normally",
                                  clock_text(std::min(v.good_ms, Verdict::kNeedMs)), clock_text(Verdict::kNeedMs),
                                  v.travels ? "OK" : "needed once", v.gear > 0 ? "OK" : "checking",
                                  s.first && s.second ? "2 copies here" : s.first || s.second ? "1 COPY MISSING" : "loading copies")
                : state == Verdict::State::Passed ? std::string("3-player test PASSED. You can quit the game now. Thank you!")
                                                  : std::format("3-player test FAILED: {}. You can quit the game now. Thank you!", v.why());
            say(line, state == Verdict::State::Failed || (loaded_at && !(s.first && s.second)));
            static uint64_t last_log = 0;
            if (now - last_log >= 10000 && ever_loaded) {
                last_log = now;
                log::info("Two-friends test: both seen {} | loading screens {} | lost {} | gear {} | first {} | second {} | "
                          "{:.0f} fps ({:.0f} before the copies)",
                          clock_text(v.good_ms), v.travels, v.losses, v.gear,
                          p1 && last_pos ? std::format("{:.1f} m", distance(*p1, *last_pos)) : std::string("missing"),
                          p2 && last_pos ? std::format("{:.1f} m", distance(*p2, *last_pos)) : std::string("missing"),
                          during.value(), fps_before);
                during.start();
            }
            last_line = now;
        }
        if (state != told) {
            told = state;
            log::warn("Two-friends test: *** {} *** {}(both seen {}, loading screens {}, lost {}, gear {}, {:.0f} fps before)",
                      state == Verdict::State::Passed ? "PASSED" : "FAILED", v.why().empty() ? "" : v.why() + " ",
                      clock_text(v.good_ms), v.travels, v.losses, v.gear, fps_before);
            if (state == Verdict::State::Failed) ended = "failed";
        }
    }
    g_feed = false;
    capture_set_sink({});
    if (loaded_at) puppet_remove();
    puppet_set_twin(false, 0.0f);
    if (ended) {
        log::info("Two-friends test: over ({}); both seen {}, loading screens {}, lost {}, gear {}", ended,
                  clock_text(v.good_ms), v.travels, v.losses, v.gear);
        say(v.state() == Verdict::State::Passed   ? std::string("3-player test PASSED. Thank you!")
            : v.state() == Verdict::State::Failed ? std::format("3-player test FAILED: {}. Thank you! You can quit the game.", v.why())
                                                  : std::string("3-player test stopped before the end."),
            v.state() != Verdict::State::Passed, 120000);
    }
}

}  // namespace cdmp::net
