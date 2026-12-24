#pragma once
// What the overlay shows: a status panel and a marker over the other player.
// The network thread publishes data with hud_update(); the render hook calls
// hud_draw() once per frame on the game's present thread.

#include <optional>
#include <string>
#include <vector>

#include "common/protocol.h"
#include "mod/game/player_reader.h"

namespace cdmp::render {

struct HudData {
    bool connected = false;
    std::string peer_name;
    float rtt_ms = 0.0f;
    std::optional<game::PlayerSnapshot> local;
    std::string local_status;
    std::optional<proto::PlayerState> remote;
    // Rooms of three: the other friend (second_friend.h), once connected.
    std::string second_name;
    std::optional<proto::PlayerState> second;
    std::string peer_problem;  // another protocol version or mod build ("" if none)
    bool we_are_newest = false;  // 0.5.134: the update server said we run the newest mod
    std::string update_ready;  // a newer CDMP downloaded here for the next start ("" if none, 0.5.100)
    int relay_status = 0;      // net::relay::Status of a relay that refused us (0 = none / joined)
    int relay_other_guests = 0;  // NoHost: other guests wait on the same code (both picked Join)
    int relay_alone_min = 0;     // NoHost and nobody else: minutes waited alone (0.5.98)
    std::string enemy_zone;    // phase 5: whose enemies the guest sees ("" = nothing to say)
    bool hide_remote_marker = false;
    float remote_stamina = -1.0f;
    bool remote_talking = false;   // their push-to-talk voice is playing  // 0..1 from their Stamina messages (-1 = unknown)  // hide and seek: the seeker does not see where they are
    std::string peer_loading;  // the other player's name while their game loads ("" = not loading)
    std::string traffic;       // one line: rates, ping, loss, playout delay (traffic_stats.h)
    std::vector<std::string> traffic_top;  // the top kinds of message of the last second
};

struct HudOptions {
    bool self_marker = false;  // dev aid: draw a cross on our own character
    bool english = true;       // the panel's texts in English (else Spanish)
    int voice_key = 0;         // push-to-talk virtual-key code (0 = voice off)
};

void hud_configure(const HudOptions& options);
void hud_update(HudData data);
void hud_draw(float width, float height);

// Things the player must know that are not network state: the game version is not
// supported yet (co-op off), or a mod update was downloaded (restart to use it). Shown in
// colour at the top of the panel, and for the first kNoticeBannerMs as a banner at the top
// of the screen even while the panel is hidden with F8. Any thread; "" clears the slot.
enum class NoticeSlot { GameBuild = 0, Update = 1, Character = 2, Duplicate = 3, Chat = 4, Mods = 5, QuitCrash = 6, Test = 7, Relay = 8 };
inline constexpr int kNoticeSlots = 9;
inline constexpr unsigned kNoticeBannerMs = 120000;
// banner_ms: how long the banner shows (Chat: a few seconds); a repeat of the same text restarts it
// only when force_banner is set (quick chat: the same message twice in a row is shown again).
void hud_notice(NoticeSlot slot, std::string text, bool warn, unsigned banner_ms = kNoticeBannerMs,
                bool force_banner = false);

}  // namespace cdmp::render
