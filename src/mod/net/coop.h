#pragma once
// Co-op glue between the network session and the game: sends the local
// player's game events (local_capture.h) and spawn data to the other player,
// and drives the other player's character (remote_puppet.h) from theirs.
// Lives on the network thread (run_network in mod.cpp).

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/client_session.h"
#include "common/clock_mapper.h"
#include "common/peer_loading.h"
#include "common/playout_delay.h"
#include "common/protocol.h"
#include "common/quick_chat.h"
#include "common/revive.h"
#include "common/minigames.h"
#include "common/mod_list.h"
#include "common/boss_share.h"
#include "common/quest_share.h"

namespace cdmp::net {

// Called once the sniffer (injection) is installed and the puppet is set up.
void coop_set_ready();
bool coop_ready();
// A gear change into the character it belongs to, for its next load.
void merge_equip(proto::SpawnInfo& info, const std::vector<uint8_t>& change);
// 0.5.114: our other mods (mod.cpp log_other_mods), sent to each partner as RelKind::Mods.
void coop_set_local_mods(std::vector<mod_list::Entry> mods);

class CoopLink {
public:
    // offset_m: sideways offset of the other player's copy. Alone on
    // cdmp_peer (your own copy comes back) and with offset 0, kEchoOffset is
    // used instead so the copy does not keep pushing you.
    static constexpr float kEchoOffset = 2.5f;
    CoopLink(ClientSession& session, uint32_t delay_ms, float offset_m, bool map_pin);
    ~CoopLink();
    CoopLink(const CoopLink&) = delete;
    CoopLink& operator=(const CoopLink&) = delete;

    // Every network loop. `local_pos` is set while the local player is in
    // the world (nothing is spawned or announced otherwise).
    void update(const std::optional<proto::Vec3>& local_pos, const proto::Quat& local_rot,
                uint32_t now_ms);

    std::string describe() const;

    // With a real other player (Steam), each side only accepts what the other
    // role sends: the host never takes enemy copies or hits on itself from its
    // guest, the guest never takes hits on its own enemies. Off on cdmp_peer
    // (this PC talking to itself, where one game plays both roles).
    void set_strict_roles(bool strict) { strict_roles_ = strict; }

    // Phase 1 (docs/PHASE1_ROBUST.md). The playout delay adapts between
    // floor_ms and the constructor's delay_ms (playout_delay.h).
    void set_delay_floor(uint32_t floor_ms) { delay_.configure(floor_ms, delay_cap_); }
    // Rooms of three (second_friend.h): our own events, for the other friend too.
    void set_tee(std::function<void(const proto::GameEvent&, uint32_t now_ms)> tee) { tee_ = std::move(tee); }
    void set_quick_chat(bool on) { quick_chat_ = on; }
    void set_partner_revive(bool on) { revive_on_ = on; }
    void set_voice(class VoiceChat* v) { voice_ = v; }
    // The session's normal timeout; raised while the other player loads (peer_loading.h).
    void set_base_timeout(uint32_t ms) { peer_load_.set_base_timeout(ms); }
    // [coop] save_backup: copy the save folder at the first connection of this game session.
    void set_save_backup(bool on) { save_backup_ = on; }
    // The other player's name while their game loads ("" otherwise), for the overlay.
    std::string peer_loading_name() const { return peer_load_.peer_loading() ? partner_ : std::string(); }
    uint32_t playout_delay_ms() const { return delay_ms_; }
    // Stamina (minigames.h Type::Stamina): ours from the HUD loop (0..1), theirs for the name tag (-1 = unknown).
    void note_own_stamina(float fraction) {
        own_stamina_pct_ = fraction >= 0.0f ? static_cast<int>(std::lround(std::min(fraction, 1.0f) * 100.0f)) : -1;
    }
    float partner_stamina() const {
        const int p = partner_stamina_pct_.load();
        return p < 0 ? -1.0f : p / 100.0f;
    }

private:
    bool accepts(proto::EventKind kind) const;
    bool accepts(proto::RelKind kind) const;
    bool strict_roles_ = false;
    uint64_t refused_by_role_ = 0;
    std::deque<uint32_t> spawns_in_;  // when the other player's character came lately
    void on_event(const proto::GameEvent& ev, uint32_t now_ms);
    void on_reliable(const ReliableChannel::Message& msg, uint32_t now_ms);
    void deliver_ordered(proto::RelKind kind, std::vector<uint8_t> payload);
    void remove_puppet(uint32_t now_ms);
    void forget_partner(uint32_t now_ms);
    void update_map_pin(bool connected, uint32_t now_ms);
    void update_enemy_zone(bool linked, const std::optional<proto::Vec3>& local_pos, uint32_t now_ms);
    void on_enemy_zone(const std::vector<uint8_t>& bytes, uint32_t now_ms);
    // 0.5.114: mod lists (mod_list.h): ours sent once per partner, theirs compared once.
    void on_mods(const std::vector<uint8_t>& bytes);
    // Shared campaign progress (quest_share.h, [coop] shared_quests).
    void update_quests(bool linked, uint32_t now_ms);
    void on_quest(const std::vector<uint8_t>& bytes, uint32_t now_ms);
    // Linked boss fights, with the same switch (boss_share.h).
    void update_boss(bool linked, uint32_t now_ms);
    void on_boss(const boss_share::Message& m, uint32_t now_ms);
    bool send_boss(const boss_share::Message& m, uint32_t now_ms);
    void reset_boss();
    boss_share::Bank boss_bank_;
    boss_share::CatchUp boss_catch_up_;
    uint32_t boss_ours_ = 0;   // the boss we fought at the last tick
    bool boss_late_ = false;   // the partner was at it before us
    bool boss_hello_sent_ = false, boss_partner_ = false;
    uint32_t boss_told_partner_ = 0;   // the variant of our fight they know of
    uint32_t boss_theirs_ = 0;         // the variant of their fight
    uint32_t boss_linked_ = 0;         // both: that variant
    bool cutscene_told_partner_ = false;
    uint32_t cutscene_notice_ms_ = 0;  // 0 = none shown yet
    quest_share::Inbox quests_in_;
    quest_share::Outbox quests_out_;
    bool quest_hello_sent_ = false;
    bool quest_partner_ = false;
    uint32_t quest_wait_ms_ = 0;  // when we told the partner that we share
    static constexpr uint32_t kQuestKeepMs = 600000;
    static constexpr uint32_t kQuestAfterStageMs = 10000;
    uint32_t quest_busy_ms_ = 0;  // our cutscene or boss fight was still on (0 = long ago)
    std::string quest_name_;      // whose steps quests_in_ / quests_out_ hold...
    uint32_t quest_lost_ms_ = 0;  // ...since when they are gone (0 = here)
    bool quest_told_ = false;     // the player was told whether sharing works with this partner
    bool quest_ask_ = false;      // they share and we have it off: say how to join in, once per game
    bool quest_asked_ = false, quest_faulted_ = false;
    bool mods_sent_ = false;
    bool mods_noticed_ = false;
    std::deque<uint32_t> zone_msgs_in_;  // when the other side's EnemyZone messages came lately
    uint64_t zone_refused_ = 0;

    ClientSession& session_;
    std::function<void(const proto::GameEvent&, uint32_t)> tee_;
    uint32_t delay_ms_;  // the playout delay in use now (adaptive)
    uint32_t delay_cap_;
    PlayoutDelay delay_;
    PeerLoadWatch peer_load_;
    bool loading_sent_ = false;   // what we last told the other player about our loading screen
    uint64_t last_received_ = 0;  // session datagrams seen (their traffic, for peer_load_)
    uint32_t timeout_set_ = 0;    // the session timeout we last set
    bool save_backup_ = false;
    float offset_m_;
    bool was_connected_ = false;
    bool local_in_world_ = false;     // debounced: a missing read for <500 ms does not count
    uint32_t local_seen_ms_ = 0;       // last update with our position
    std::deque<std::vector<uint8_t>> held_enemy_spawns_;  // EnemySpawns that came while we were out of the world
    std::string partner_;  // who the relay says is on the other side
    uint32_t epoch_ = 0;   // session epoch the partner state belongs to

    std::mutex outbox_mutex_;  // filled on the sniffer's writer thread
    std::vector<proto::GameEvent> outbox_;
    uint64_t outbox_dropped_ = 0;
    uint64_t outbox_dropped_reliable_ = 0;  // equipment / reliable relay among them

    uint32_t announced_generation_ = 0;  // template generation we sent as Spawn
    uint32_t seen_generation_ = 0;       // latest template generation and since when
    uint32_t seen_generation_ms_ = 0;
    uint32_t last_spawn_sent_ = 0;       // its SpawnInfo.generation
    uint32_t announced_horse_ = 0;       // the horse that Spawn carried (0 = none)

    std::optional<proto::SpawnInfo> remote_spawn_;  // waiting to be loaded
    std::optional<proto::SpawnInfo> last_spawn_;    // latest received, to reload after a pause
    uint32_t remote_generation_ = 0;                // loaded one
    uint32_t spawn_not_before_ms_ = 0;
    // The relay keeps answering pings when the other player is gone, so their
    // absence shows as silence: no events and no states.
    uint32_t last_remote_ms_ = 0;
    uint64_t last_remote_states_ = 0;
    bool remote_silent_ = false;
    // The game drops remote characters on its own loading screens: watch that
    // the copy still exists and reload it when it vanished.
    uint32_t spawned_at_ms_ = 0;
    uint32_t missing_since_ms_ = 0;
    // 0.5.89 (common/copy_retry.h): loads in a row that never appeared, whether the
    // current load was seen, the earliest next load after those, and our notice.
    int copy_failures_ = 0;
    bool copy_seen_ = false;
    uint32_t copy_wait_until_ms_ = 0;
    bool copy_notice_ = false;
    bool copy_diag_done_ = false;      // 0.5.91: key-context diagnostic logged this session
    // 0.5.108: their moves arrive but their character never came (their game sent no
    // character load in the world); since when, and whether we said so on screen.
    uint32_t moves_no_spawn_since_ms_ = 0;
    bool no_spawn_notice_ = false;

    // Equipment and state relays go reliably but the channel does not keep
    // order (a resent ApplyBuff could land after its Unapply), so they carry
    // a u32 sequence number and are delivered in order.
    uint32_t ordered_out_ = 0;
    uint32_t ordered_in_ = 0;
    std::map<uint32_t, std::pair<proto::RelKind, std::vector<uint8_t>>> ordered_held_;

    // Quick chat and pings (quick_chat.h, 0.5.69).
    void update_quick_chat(bool connected, uint32_t now_ms);
    void on_chat(const std::vector<uint8_t>& bytes, uint32_t now_ms);
    bool quick_chat_ = true;
    uint32_t chat_keys_down_ = 0;   // bit per hotkey, for edges
    uint32_t chat_sent_ms_ = 0;     // last send (no flood: 1 per 750 ms)
    uint32_t ping_owner_ = 0;       // our player key the ping pin hangs on (0 = none shown)
    uint32_t ping_ms_ = 0;
    // Race to the pin (0.5.70): the finish is the last ping from either side.
    proto::Vec3 last_ping_{};
    uint32_t last_ping_ms_ = 0;
    quick_chat::Race race_;
    uint32_t race_shown_ms_ = 0;
    int race_count_shown_ = -1;
    uint32_t race_pos_ms_ = 0;
    void update_race(uint32_t now_ms);
    // Revive your partner (revive.h, [coop] partner_revive).
    class VoiceChat* voice_ = nullptr;  // push-to-talk (voice_chat.h); owned by mod.cpp
    bool revive_on_ = true;
    revive::DeadSide revive_dead_;
    revive::Reviver reviver_;
    uint32_t life_deaths_ = 0, life_revives_ = 0, life_self_ = 0;
    bool life_seeded_ = false;
    uint32_t revive_hint_ms_ = 0;
    void update_revive(bool connected, uint32_t now_ms);
    void on_revive(const std::vector<uint8_t>& bytes, uint32_t now_ms);
    // Minigames (minigames.h): Ctrl+7 rock-paper-scissors, Ctrl+8 hunting contest, Ctrl+9 hide and seek.
    minigames::Rps rps_;
    minigames::Hunt hunt_;
    minigames::HideSeek hide_;
    uint32_t hunt_credit_ = 0;        // kills of ours made on their enemies (they tell us)
    uint32_t kills_theirs_seen_ = 0;  // capture_kills().theirs_here already credited
    uint32_t hunt_shown_ms_ = 0, hide_shown_ms_ = 0;
    // Kill feed and stamina (0.5.73).
    minigames::KillFeed feed_;
    uint32_t kills_ours_seen_ = 0;
    bool kills_seeded_ = false;
    uint32_t their_reported_ = 0;
    std::atomic<int> own_stamina_pct_{-1};
    std::atomic<int> partner_stamina_pct_{-1};
    int stamina_sent_ = -1;
    // Duel and fishing contest (0.5.73).
    minigames::Duel duel_;
    minigames::Hunt fish_;
    uint32_t fish_shown_ms_ = 0;
    int64_t duel_start_hp_ = 0, duel_shadow_hp_ = 0, duel_seen_hp_ = 0;  // x1000
    void duel_begin();
    void duel_heal();
    void duel_finish();
    void update_duel(uint32_t now_ms);
    void on_duel_hit(uint8_t round, uint32_t base, uint32_t now_ms);
    uint32_t stamina_sent_ms_ = 0;
    bool send_game(const minigames::Msg& m, uint32_t now_ms);
    std::string partner_or(const char* fallback) const;
    bool minigame_keys(uint32_t pressed, uint32_t now_ms);
    void end_minigame(uint32_t seq, const std::string& line);
    void update_minigames(bool connected, uint32_t now_ms);
    void on_game(const std::vector<uint8_t>& bytes, uint32_t now_ms);

    // The other player as a pin on our map (puppet_map_pin).
    bool map_pin_;
    uint32_t pin_owner_ = 0;  // 0 = no pin shown
    proto::Vec3 pin_pos_{};
    uint32_t pin_ms_ = 0;
    uint32_t pin_wanted_ms_ = 0;  // last time a pin was wanted

    ClockMapper clock_;
    uint64_t events_in_ = 0, events_waiting_clock_ = 0;
};

}  // namespace cdmp::net
