#include "mod/net/remote_puppet.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <map>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>

#include <safetyhook.hpp>

#include "common/friend2_rules.h"
#include "common/twin_copy.h"
#include "common/character_no.h"
#include "common/copy_gate.h"
#include "common/equip_state.h"
#include "common/horse_action_fill.h"
#include "common/horse_gate.h"
#include "common/inject_clock.h"
#include "common/key_context.h"
#include "common/jump_confirm.h"
#include "common/load_transform.h"
#include "common/move_parent.h"
#include "common/ride_math.h"
#include "common/stand_gate.h"
#include "mod/game/actor_lookup.h"
#include "mod/game/game_clock.h"
#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"
#include "mod/log.h"
#include "mod/net/enemy_relay.h"
#include "mod/render/hud.h"
#include "mod/net/horse_diag.h"
#include "common/keys.h"
#include "mod/net/local_capture.h"

namespace cdmp::net {
namespace {
namespace off = game::build_4090;
using Bytes = std::vector<uint8_t>;

// Fresh keys for the puppet. Real serials seen so far are below 0x1000, so
// 0xF001 will not collide with anything the server allocates in a session.
constexpr uint32_t kPuppetUser = 0x9010F001;
constexpr uint32_t kPuppetPlayer = 0xA010F001;
constexpr uint32_t kPuppetBody = 0xB010F001;
// The sender's horse (caballo-coop.md §2.3) and the extra member of the
// sender's party list inside the horse packet.
constexpr uint32_t kPuppetHorse = 0xB010F002;
constexpr uint32_t kPuppetHorseParty = 0xB010F003;
// Slots of a user's child container that hold its mounts (2 = horse, 3 = other mounts).
// 2976 captures had the horse in 2-3; on 3840 the host's horse came in slot 1
// (karna 11-29, "not a plain mount load (slot 1)").
// 0.5.154: a slot is only where the game had room when the actor loaded (exe+0xA23050 -> the factory 0x57B710
// takes any slot of the user's container, and the character's own load goes the same way), so it says nothing
// about WHO somebody plays. The character was taken for "not Kliff" and refused in every slot but 0: another
// character (BlackBull 12-12, zezer 12-24), but also Kliff after a second load with other actors around.
// Now both may be in any slot, only not in the same one.
constexpr uint8_t kSlots = 100;  // the container's size (caballo-coop.md 8.4)

// The character number in the player's load packets (user +0x17/+0x43, body
// +0x1839/+0x1865). The client keeps ONE equipment-list cache keyed by it and
// applies cached lists to the first actor with that number: a copy sharing the
// local player's number mixed up both players' equipment (live test 1,
// apariencia-estado-coop.md §5). Give the copy its own.
// Values, offsets and the search: common/character_no.h.

// ---------------------------------------------------------------- checks on the other player's data
// Its load templates go into our game as if our own server had sent them, so
// they must look like a player load and name only the copy's keys (security
// review H1, docs/research/seguridad/). Record: u16 len | u8 type | u32 key
// | u32 owner | u8 index in the owner's child container | ...
uint32_t rd32(const Bytes& v, size_t off) {
    uint32_t x = 0;
    std::memcpy(&x, v.data() + off, sizeof x);
    return x;
}

struct RecordHead {
    uint8_t type;
    uint32_t key, owner;
    uint8_t index;
};

std::optional<std::vector<RecordHead>> record_chain(const Bytes& v) {
    std::vector<RecordHead> out;
    size_t at = 0;
    while (at + 2 <= v.size()) {
        uint16_t len;
        std::memcpy(&len, v.data() + at, 2);
        at += 2;
        if (len < 5 || at + len > v.size() || out.size() >= 8) return std::nullopt;
        RecordHead h{v[at], rd32(v, at + 1), 0, 0xFF};
        if (len >= 10) {
            h.owner = rd32(v, at + 5);
            h.index = v[at + 9];
        }
        out.push_back(h);
        at += len;
    }
    if (at != v.size()) return std::nullopt;
    return out;
}

bool head_is(const RecordHead& h, uint8_t type, uint32_t key, uint32_t owner, uint8_t index) {
    return h.type == type && h.key == key && h.owner == owner && h.index == index;
}

// None of OUR own user's or player's keys may be left in a template.
bool names_our_player(const Bytes& v) {
    const uint32_t ours[] = {capture_own_user_key(), capture_own_player_key()};
    for (size_t i = 0; i + 4 <= v.size(); ++i) {
        const uint32_t k = rd32(v, i);
        for (uint32_t o : ours) {
            if (o && k == o) return true;
        }
    }
    return false;
}

bool set_character_no(Bytes& user, Bytes& body) {
    character_no::Found f;
    if (!character_no::patch(user, body, &f)) {
        static std::atomic<int> told{0};
        if (told++ < 2) {
            log::warn("Puppet: character number check: {}. Please report this line.",
                      character_no::describe(user, body));
        }
        return false;
    }
    if (f.user_at != character_no::kFirstAt || f.value != character_no::kClassic) {
        log::warn("Puppet: character number 0x{:016X} at user +0x{:X} and +0x{:X} (was 0x7FFFFFFFFFFFFFFF at +0x17). "
                  "Please report this line.", f.value, f.user_at, f.second_at);
    } else {
        static std::atomic<int> told{0};
        if (told++ < 1) log::info("Puppet: character number at user +0x{:X} and +0x{:X}", f.user_at, f.second_at);
    }
    return true;
}

bool is_actor_key(uint32_t v) { return keys::is_actor_key(v); }
bool is_puppet_key(uint32_t v) {
    return v == kPuppetUser || v == kPuppetPlayer || v == kPuppetBody || v == kPuppetHorse ||
           v == kPuppetHorseParty || twin_copy::is_twin_key(v);
}
// True if a key of some other actor (of the sender's world) is left anywhere.
bool has_foreign_key(const Bytes& v) {
    for (size_t i = 0; i + 4 <= v.size(); ++i) {
        uint32_t x;
        std::memcpy(&x, v.data() + i, 4);
        if (is_actor_key(x) && !is_puppet_key(x)) return true;
    }
    return false;
}

// Sideways offset (world X, metres) of the puppet relative to the sender.
// 0 = the puppet walks exactly the sender's path; then climbing etc. lines up
// with the real geometry.
std::atomic<float> g_offset_x{0.0f};

uint64_t steady_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

// Replaces every (unaligned) occurrence; packets are packed, keys can sit anywhere.
int replace_u32(Bytes& v, uint32_t from, uint32_t to) {
    int n = 0;
    for (size_t i = 0; i + 4 <= v.size(); ++i) {
        if (std::memcmp(v.data() + i, &from, 4) == 0) {
            std::memcpy(v.data() + i, &to, 4);
            ++n;
            i += 3;
        }
    }
    return n;
}

uint32_t u32_at(const Bytes& v, size_t off) {
    uint32_t x = 0;
    std::memcpy(&x, v.data() + off, sizeof x);
    return x;
}

Bytes make_packet(uint16_t op, const Bytes& payload) {
    Bytes p(5 + payload.size());
    const uint16_t len = static_cast<uint16_t>(payload.size());
    std::memcpy(p.data(), &op, 2);
    p[2] = 0xFF;  // slot -1, as in every captured load/remove packet
    std::memcpy(p.data() + 3, &len, 2);
    std::memcpy(p.data() + 5, payload.data(), payload.size());
    return p;
}

// ---------------------------------------------------------------- spawn state
std::mutex g_mutex;  // spawn state (never taken on game threads)
bool g_spawned = false;
std::atomic<uint32_t> g_src_player_key{0};  // the sender's own player key
std::atomic<uint32_t> g_src_horse_key{0};   // the sender's horse key (0 = no horse)
std::atomic<uint32_t> g_src_user_key{0};    // the sender's user key
uint64_t g_ride_actions_dropped = 0;  // session thread only
// What the other player's Moves are attached to right now (their parent, after
// key rewriting; 0xFFFFFFFF none) and when that was last seen. Session thread.
uint32_t g_move_parent = 0xFFFFFFFFu;
uint64_t g_move_parent_ms = 0;
constexpr uint64_t kMoveParentFreshMs = 3000;
// The other player's last StartActions as they went to our copy (for the
// "copy is stuck" line: which action froze it). Session thread writes,
// puppet_tick reads.
std::mutex g_recent_actions_mutex;
std::deque<std::string> g_recent_actions;
// The other player's last events other than Move/StartAction (Rotate, Relay,
// Docking, Equip, WallUp) as they went to the copy: printed with "copy is stuck".
std::deque<std::string> g_recent_events;  // under g_recent_actions_mutex
constexpr size_t kRecentActions = 8;
std::atomic<uint32_t> g_sender_horse{0};    // the sender's horse key, even when not loaded here
bool g_horse_spawned = false;   // a horse copy belongs to this puppet (pending or loaded)
// The horse's load waits for the sender horse's first StartAction: a copy
// with no action running crashed the game (caballo-coop.md §9.2). Both are
// then queued together, the action right behind the load.
Bytes g_horse_pending;           // its load packet, until then (under g_mutex)
// Dismount: the copy has no real rider<->horse link, so RideOff::Enter fails
// and the rider freezes mid-animation (live test 2026-10-03). Only the rider
// is reloaded; the horse copy stays in the world (under g_mutex).
bool g_keep_horse = false;       // the next removal keeps the horse
bool g_horse_kept = false;       // a horse copy is in the world without its rider
uint64_t g_horse_not_before = 0; // and not before this (player packets first)
std::atomic<bool> g_horse_enabled{false};
std::atomic<bool> g_horse_give_up{false};  // 0.5.112: watch_horse_without_action -> puppet_horse_give_up
std::atomic<bool> g_equip_enabled{true};
// Serial of the equipment messages we inject. The client applies an
// OtherEquipItemAck only if its serial is above the copy's last one
// (comp+0x18), and a reloaded copy may carry the serial of an earlier
// injection through the equipment cache, so ours only grow, and never stay
// below the sender's (ropa-al-desmontar.md section 5.3).
std::mutex g_equip_mutex;
uint32_t g_equip_serial_out = 0;               // under g_equip_mutex
uint32_t g_equip_serial_out2 = 0;              // the second friend's copy; the same
thread_local bool t_friend2 = false;           // a second friend's event is being handled (see enqueue_at)
std::atomic<uint64_t> g_equip_check_at{0};    // when to log the copy's gear (diagnostic)

uint32_t next_equip_serial(uint32_t sender_serial) {
    std::lock_guard lock(g_equip_mutex);
    uint32_t& out = t_friend2 ? g_equip_serial_out2 : g_equip_serial_out;
    // A serial no game counts up to would wrap ours to 0, and the copy would take no gear any more.
    if (sender_serial > 0x7FFFFFFFu) sender_serial = 0;
    out = std::max(out + 1, sender_serial);
    return out;
}

// OtherUnequipItemAck: u32 key | u16 slot | u32 serial (no fragment byte).
Bytes unequip_payload(uint32_t key, uint16_t slot, uint32_t serial) {
    Bytes un(10);
    std::memcpy(un.data(), &key, 4);
    std::memcpy(un.data() + 4, &slot, 2);
    std::memcpy(un.data() + 6, &serial, 4);
    return un;
}

// ---------------------------------------------------------------- injection queue
struct Pending {
    uint64_t due_ms;  // not delivered before this time
    bool movement;    // purged when the puppet goes away
    Bytes packet;
    uint8_t tag = 0;  // kTag*: a group purged together
};
// 0.5.122: the horse copy's load and its first action wait in the queue (3 s after the rider's load).
// When the rider goes before they are delivered they must go too: MoustiKas 12-17 18:29:57, a ride-follow
// reload removed the rider and the horse, and the load queued for the old rider went in 0.5 s later
// (RESTORE with no action on any layer, then the game died at exe+0xBFD965).
constexpr uint8_t kTagHorseLoad = 1;
// 0.5.158: a copy's own load and remove, so copy_gate.h knows when the game got them. [0] the friend, [1] the second.
constexpr uint8_t kTagCopyLoad[2] = {2, 3}, kTagCopyRemove[2] = {4, 5};
CopyGate g_copy_gate[2];  // under g_queue_lock

SRWLOCK g_queue_lock = SRWLOCK_INIT;  // the NetworkThread only ever try-acquires
std::deque<Pending> g_queue;          // ordered by due time
constexpr uint64_t kStaleMovementMs = 2000;
uint64_t g_stale_dropped = 0;  // under g_queue_lock
// Movement timing at delivery (analisis-ia2/P3 §7), per class: how late a
// sample went in after it was due (queue wait), and its margin to the
// client's render clock (stamp - (game clock - 200 ms); < 0: late, drawn
// past). Under g_queue_lock; written out every 10 s by puppet_tick.
struct Timing {
    std::vector<int64_t> wait, margin;
};
Timing g_timing[2];  // 0 the other player (and horse), 1 enemy copies
// The last position we told the copy to be at (a delivered MoveActorAck) and
// when, under g_queue_lock: puppet_tick reloads a copy that stopped following
// them (live test, 4 Oct 22:08: after dying twice through D1/D2 and five
// minutes dead, the copy played its actions in place and ignored its moves).
float g_told_pos[3] = {};
std::atomic<float> g_told_x{NAN}, g_told_z{NAN};  // the same, for the tree bend on actor-update threads
uint64_t g_told_ms = 0;
std::atomic<uint64_t> g_told_ts{0};  // timestamp of that Move as it went in
// Movement timestamps checked against the client's clock at delivery, and
// whether this game is paused in a menu (then no movement goes in: it would
// sit in the copy's buffer and spoil it; pausa-copia-congelada.md F1).
// Under g_queue_lock.
InjectClock g_inject_clock;
PauseDetector g_local_pause;
std::atomic<bool> g_paused_now{false};
bool g_paused_logged = false;  // puppet_tick only
std::atomic<uint64_t> g_restamped{0};
std::atomic<uint64_t> g_dropped_repeats{0};
uint64_t g_restamped_logged = 0;  // puppet_tick only

// Inserts keeping the queue sorted by due time (gap-fill samples are created
// after later packets were already queued). Stable for equal due times.
// A flood from the other player must not grow the queue without limit (each
// entry goes into the game): beyond this, new packets are dropped.
constexpr size_t kMaxQueued = 8192;
std::atomic<uint64_t> g_queue_full_drops{0};

// The two-friends test (common/twin_copy.h): off in normal play.
std::atomic<bool> g_twin{false};
SRWLOCK g_twin_lock = SRWLOCK_INIT;
float g_twin_dx = 0.0f;                       // under g_twin_lock, like the next one
float g_twin_ref[3] = {NAN, NAN, NAN};        // where the first copy was last told to be
constexpr twin_copy::Layout kTwinLayout = {off::kOpMoveActorAck, off::kOpStartActionAck, off::kOpRotateActorAck,
                                           off::kOpUpdateWallUpDataAck, off::kOpRemoveActorAck,
                                           off::kOpOtherEquipItemAck, off::kOpActorLoadDataAck,
                                           {off::kOpRemoteCatchResultAck, 2464 /* its release */}};

void enqueue_one(Bytes packet, uint64_t due_ms, bool movement, uint8_t tag);

// Rooms of three: the SECOND friend (puppet2_*, below). Their packets are built by the same recipes, for the first
// copy's keys, and get the second copy's keys here, on their way to the queue. Set (Friend2Scope) on the session
// thread only, for as long as one of their events is being handled.
// (t_friend2, above.)

void enqueue_at(Bytes packet, uint64_t due_ms, bool movement, uint8_t tag = 0) {
    if (t_friend2) {
        twin_copy::rename(packet, twin_copy::kHeader);
        enqueue_one(std::move(packet), due_ms, movement, tag);
        return;
    }
    std::optional<Bytes> second;
    if (g_twin.load(std::memory_order_relaxed) && !tag) {
        AcquireSRWLockExclusive(&g_twin_lock);
        second = twin_copy::packet(packet, kTwinLayout, g_twin_dx, g_twin_ref);
        if (second && packet[0] == (off::kOpMoveActorAck & 0xFF) && packet[1] == (off::kOpMoveActorAck >> 8)) {
            std::memcpy(g_twin_ref, packet.data() + 5 + 0x04, sizeof g_twin_ref);
        }
        ReleaseSRWLockExclusive(&g_twin_lock);
    }
    enqueue_one(std::move(packet), due_ms, movement, tag);
    if (second) enqueue_one(std::move(*second), due_ms, movement, tag);
}

void enqueue_one(Bytes packet, uint64_t due_ms, bool movement, uint8_t tag) {
    if (packet.size() > 5 + 0x7FC1) return;  // more than the game's own packets can hold
    AcquireSRWLockExclusive(&g_queue_lock);
    if (g_queue.size() >= kMaxQueued) {
        // Full: the oldest movement makes room for anything else; movement waits its turn.
        auto old = movement ? g_queue.end()
                            : std::find_if(g_queue.begin(), g_queue.end(), [](const Pending& p) { return p.movement; });
        if (old == g_queue.end()) {
            ReleaseSRWLockExclusive(&g_queue_lock);
            g_queue_full_drops.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        g_queue.erase(old);
        g_queue_full_drops.fetch_add(1, std::memory_order_relaxed);
    }
    auto it = std::upper_bound(g_queue.begin(), g_queue.end(), due_ms,
                               [](uint64_t due, const Pending& p) { return due < p.due_ms; });
    g_queue.insert(it, {due_ms, movement, std::move(packet), tag});
    ReleaseSRWLockExclusive(&g_queue_lock);
}

// Drops every queued packet of the group; how many.
size_t purge_tagged(uint8_t tag) {
    AcquireSRWLockExclusive(&g_queue_lock);
    const size_t n = std::erase_if(g_queue, [tag](const Pending& p) { return p.tag == tag; });
    ReleaseSRWLockExclusive(&g_queue_lock);
    return n;
}

// 0.5.158. Takes a copy's load out of the queue if the game got none of it; true = it never knew the copy.
bool drop_waiting_load(int who) {
    AcquireSRWLockExclusive(&g_queue_lock);
    const auto mine = [&](const Pending& p) { return p.tag == kTagCopyLoad[who]; };
    const bool whole = std::count_if(g_queue.begin(), g_queue.end(), mine) >= 2;
    std::erase_if(g_queue, mine);
    if (whole) g_copy_gate[who].clear();
    ReleaseSRWLockExclusive(&g_queue_lock);
    return whole;
}

void gate_load_queued(int who, uint64_t now) {
    AcquireSRWLockExclusive(&g_queue_lock);
    g_copy_gate[who].load_queued(now);
    ReleaseSRWLockExclusive(&g_queue_lock);
}

// When the remove about to be queued may go in.
uint64_t gate_remove_queued(int who, int packets) {
    AcquireSRWLockExclusive(&g_queue_lock);
    const uint64_t due = g_copy_gate[who].remove_due(steady_ms());
    g_copy_gate[who].remove_queued(due, packets);
    ReleaseSRWLockExclusive(&g_queue_lock);
    return due;
}

bool gate_settled(int who) {
    AcquireSRWLockShared(&g_queue_lock);
    const bool yes = g_copy_gate[who].settled(steady_ms());
    ReleaseSRWLockShared(&g_queue_lock);
    return yes;
}

bool gate_may_load(int who) {
    AcquireSRWLockShared(&g_queue_lock);
    const bool yes = g_copy_gate[who].may_load(steady_ms());
    ReleaseSRWLockShared(&g_queue_lock);
    return yes;
}

// The other player's copy (and horse) movement only: enemy copies' is theirs, and so is the second friend's.
// In the two-friends test both copies are one player's, and go together.
void purge_movement(bool friend2 = false) {
    const bool both = g_twin.load(std::memory_order_relaxed);
    AcquireSRWLockExclusive(&g_queue_lock);
    std::erase_if(g_queue, [&](const Pending& p) {
        if (!p.movement) return false;
        uint32_t key = 0;
        if (p.packet.size() >= 9) std::memcpy(&key, p.packet.data() + 5, 4);
        if (twin_copy::is_twin_key(key)) return friend2 || both;
        return !friend2 && (key & 0xFFFF0000u) != 0xB01F0000u;
    });
    ReleaseSRWLockExclusive(&g_queue_lock);
}

// ---------------------------------------------------------------- Req -> Ack recipes
// From docs/research/mirror-ack-formats.md (disassembly of both handlers; both
// sides share the struct deserializers, only the outer wrapper differs). The
// Ack handler drops a packet silently unless it consumes exactly payload_len
// bytes, so sizes must be exact.

// StartActionReq offsets >= 0x8E are one byte later in the Ack (start_action_ack).
constexpr size_t kAck = 1;
// StartActionReq's MoveData (move_parent.h): world position at Req 0x8E.
constexpr size_t kActionMoveData = 0x8E - move_parent::kWorldPos;
static_assert(kActionMoveData + move_parent::kParent == off::kActionParent, "StartAction parent in its MoveData");
static_assert(kActionMoveData + kAck + move_parent::kEnd <= off::kActionTs + kAck, "MoveData before the action ts");
static_assert(move_parent::kParent == off::kMoveParent && move_parent::kPathWorld == off::kMoveWorld &&
                  move_parent::kPathWorldLen == off::kMoveWorldLen,
              "Move layout = move_parent.h");

Bytes slice(const Bytes& v, size_t from, size_t to) {
    return Bytes(v.begin() + static_cast<ptrdiff_t>(from), v.begin() + static_cast<ptrdiff_t>(to));
}
void append(Bytes& out, const Bytes& part) { out.insert(out.end(), part.begin(), part.end()); }

// Parent/mount key: when the sender rides, it points at the sender's horse,
// which the puppet must not try to mount. All-FF = no parent.
// Riding the sender's horse is kept: its key was translated to our copy of
// the horse, which exists here.
// The horse copy really is in the game (not just asked for: its load can
// fail, "loginCharacter failed" on elija 12-03). Looked up at most every 250 ms.
bool horse_copy_present() {
    static uint64_t checked_ms = 0;
    static bool present = false;
    const uint64_t now = GetTickCount64();
    if (now - checked_ms >= 250) {
        checked_ms = now;
        present = g_horse_spawned && game::find_actor(kPuppetHorse).has_value();
    }
    return present;
}

bool keep_parent(const Bytes& ack, size_t off) {
    if (off + 8 > ack.size()) return true;
    uint32_t parent = 0;
    std::memcpy(&parent, ack.data() + off, 4);
    return parent == kPuppetHorse && g_horse_enabled && horse_copy_present();
}

void clear_parent(Bytes& ack, size_t off) {
    if (off + 8 > ack.size() || keep_parent(ack, off)) return;
    std::memset(ack.data() + off, 0xFF, 8);
}

// Each copy's last world position that was a real one (unshifted), for
// move_parent::flatten / fix_origin. Session thread only.
std::map<uint32_t, std::array<float, 3>> g_last_world;
// The other player's own latest world position (their state messages, ~20 Hz).
std::array<float, 3> g_remote_world{};
uint64_t g_remote_world_ms = 0;
constexpr uint64_t kRemoteWorldFreshMs = 1500;
// The second friend's (session thread only).
std::array<float, 3> g_remote_world2{};
uint64_t g_remote_world2_ms = 0;
std::atomic<uint64_t> g_parents_flattened{0};
std::atomic<uint64_t> g_origin_fixed{0};
uint64_t g_parents_flattened_logged = 0, g_origin_fixed_logged = 0;  // puppet_tick only
// 0.5.119: whose positions those were (MoustiKas/YeaZy 12-17: 1438 in 40 s both ways, cause unknown):
// the other player's Moves, their actions, the horse copy, enemy copies, anything else.
enum OriginKind : int { kOriginPlayerMove, kOriginPlayerAction, kOriginHorse, kOriginEnemy, kOriginOther, kOriginKinds };
std::atomic<uint64_t> g_origin_by_kind[kOriginKinds]{};
std::atomic<bool> g_origin_sampled[kOriginKinds]{};

int origin_kind(uint32_t key, bool move) {
    if (key == kPuppetPlayer || key == kPuppetBody) return move ? kOriginPlayerMove : kOriginPlayerAction;
    if (key == kPuppetHorse) return kOriginHorse;
    if (is_enemy_copy_key(key)) return kOriginEnemy;
    return kOriginOther;
}

// The first one of each kind, as it came (before the fix): which fields were at the origin.
void log_origin_sample(const Bytes& ack, size_t base, uint32_t key, int kind) {
    if (g_origin_sampled[kind].exchange(true)) return;
    static constexpr const char* kNames[kOriginKinds] = {"the other player's Move", "the other player's action",
                                                         "the horse copy", "an enemy copy", "another actor"};
    float w[3], l[3], pw[3];
    std::memcpy(w, ack.data() + base + move_parent::kWorldPos, 12);
    std::memcpy(l, ack.data() + base + move_parent::kLocalPos, 12);
    std::memcpy(pw, ack.data() + base + move_parent::kPathWorld, 12);
    log::info("Puppet: map-origin position from {} 0x{:08X} (first of its kind): +04 ({:.2f}, {:.2f}, {:.2f}) | "
              "Path.local ({:.2f}, {:.2f}, {:.2f}) | Path.world ({:.2f}, {:.2f}, {:.2f}) | they are at ({:.1f}, "
              "{:.1f}, {:.1f})",
              kNames[kind], key, w[0], w[1], w[2], l[0], l[1], l[2], pw[0], pw[1], pw[2], g_remote_world[0],
              g_remote_world[1], g_remote_world[2]);
}

// A MoveData (move_parent.h) at `base` of an Ack whose key is at 0: its parent
// goes unless it is our horse copy that exists, and with it the relative
// position; a position at the map origin becomes the copy's last real one.
void settle_parent(Bytes& ack, size_t base) {
    if (ack.size() < 4 || base + move_parent::kEnd > ack.size()) return;
    uint32_t key;
    std::memcpy(&key, ack.data(), 4);
    auto last = g_last_world.find(key);
    const float* last_good = last != g_last_world.end() ? last->second.data() : nullptr;
    // The other player's copy: where they really are beats where they last were
    // (riding, their Moves' position is relative to the horse the whole ride).
    const uint64_t world_ms = t_friend2 ? g_remote_world2_ms : g_remote_world_ms;
    if ((key == kPuppetPlayer || key == kPuppetBody) && world_ms &&
        GetTickCount64() - world_ms < kRemoteWorldFreshMs) {
        last_good = t_friend2 ? g_remote_world2.data() : g_remote_world.data();
    }
    if (move_parent::has_parent(ack, base)) {
        if (keep_parent(ack, base + move_parent::kParent)) return;
        move_parent::flatten(ack, base, last_good);
        g_parents_flattened.fetch_add(1, std::memory_order_relaxed);
    } else {
        const auto p = move_parent::world_pos(ack, base);
        const bool at_origin = !p || move_parent::near_origin(p->data());
        const Bytes before = at_origin && !g_origin_sampled[origin_kind(key, base == 0)].load() ? ack : Bytes{};
        if (at_origin && move_parent::fix_origin(ack, base, last_good)) {
            const int kind = origin_kind(key, base == 0);
            if (!before.empty()) log_origin_sample(before, base, key, kind);
            g_origin_by_kind[kind].fetch_add(1, std::memory_order_relaxed);
            g_origin_fixed.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (const auto p = move_parent::world_pos(ack, base); p && !move_parent::near_origin(p->data())) {
        if (g_last_world.size() > 4096) g_last_world.clear();
        g_last_world[key] = *p;
    }
}

void log_parented_move(const Bytes& req) {
    static uint64_t last = 0;
    const uint64_t now = GetTickCount64();
    if (req.size() < move_parent::kEnd || !move_parent::has_parent(req, 0) || now - last < 30000) return;
    last = now;
    float w[3], l[3], pw[3];
    std::memcpy(w, req.data() + move_parent::kWorldPos, 12);
    std::memcpy(l, req.data() + move_parent::kLocalPos, 12);
    std::memcpy(pw, req.data() + move_parent::kPathWorld, 12);
    log::info("Puppet: a parented Move (layout check): parent 0x{:08X} | +04 ({:.2f}, {:.2f}, {:.2f}) | Path.local "
              "({:.2f}, {:.2f}, {:.2f}) | Path.world ({:.2f}, {:.2f}, {:.2f}) | they are at ({:.1f}, {:.1f}, {:.1f})",
              u32_at(req, move_parent::kParent), w[0], w[1], w[2], l[0], l[1], l[2], pw[0], pw[1], pw[2],
              g_remote_world[0], g_remote_world[1], g_remote_world[2]);
}

// A field that may name another actor (mirror-ack-formats.md): an actor of the
// sender's world, unknown or different here, never one of ours (security
// review H6).
void scrub_key(Bytes& ack, size_t off) {
    if (off + 4 > ack.size()) return;
    uint32_t v;
    std::memcpy(&v, ack.data() + off, 4);
    if (is_actor_key(v) && !is_puppet_key(v)) std::memset(ack.data() + off, 0, 4);
}

// Floats that reach the game's physics and animation: finite, inside the
// world, and a rotation that is one (security review H3).
bool sane_pos(const Bytes& v, size_t off) {
    if (off + 12 > v.size()) return false;
    float p[3];
    std::memcpy(p, v.data() + off, sizeof p);
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) &&
           std::fabs(p[0]) <= proto::kMaxWorldCoord && std::fabs(p[2]) <= proto::kMaxWorldCoord &&
           std::fabs(p[1]) <= proto::kMaxWorldHeight;
}
bool sane_quat(const Bytes& v, size_t off) {
    if (off + 16 > v.size()) return false;
    float q[4];
    std::memcpy(q, v.data() + off, sizeof q);
    const float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    return std::isfinite(n) && n > 0.5f && n < 1.5f;
}
bool finite_at(const Bytes& v, size_t off, int count) {
    if (off + 4 * static_cast<size_t>(count) > v.size()) return false;
    for (int i = 0; i < count; ++i) {
        float f;
        std::memcpy(&f, v.data() + off + 4 * i, 4);
        if (!std::isfinite(f) || std::fabs(f) > 1e7f) return false;
    }
    return true;
}

void shift_x(Bytes& ack, size_t off) {
    if (off + 4 > ack.size()) return;
    float x;
    std::memcpy(&x, ack.data() + off, 4);
    if (std::isfinite(x)) {
        x += g_offset_x;
        std::memcpy(ack.data() + off, &x, 4);
    }
}

// Sender's latest (unshifted) world position, from its Moves. Used to
// recognise which optional vec3 fields in other messages are positions near
// the sender (and therefore must be shifted too).
float g_ref_pos[3] = {NAN, NAN, NAN};

// Shifts X of the vec3 at `off` only if it lies within 30 m of the sender:
// those fields are not always positions (RotateActor 0x14/0x5C held one in
// only 6-15% of captured packets).
void shift_x_if_near_sender(Bytes& ack, size_t off) {
    if (off + 12 > ack.size() || !std::isfinite(g_ref_pos[0])) return;
    float v[3];
    std::memcpy(v, ack.data() + off, sizeof v);
    const float dx = v[0] - g_ref_pos[0], dy = v[1] - g_ref_pos[1], dz = v[2] - g_ref_pos[2];
    if (dx * dx + dy * dy + dz * dz < 30.0f * 30.0f) shift_x(ack, off);
}

// The sender's clock (ms) drives the receiver's interpolation. Events reach
// us late (network, playout delay) and on another game's clock, so move every
// timestamp onto our clock plus the delay; otherwise the client sees stale
// samples and snaps ("lag teleports").
int64_t g_ts_shift = 0;  // for the event being processed (event thread only)

void rebase_timestamp(Bytes& ack, size_t off) {
    if (off + 8 > ack.size()) return;
    uint64_t ts;
    std::memcpy(&ts, ack.data() + off, 8);
    // Saturated: an action recorded before this game started would wrap to
    // ~1.8e19 ms, "never" for the client (a copy left at the origin, 7 Oct).
    const int64_t shifted = static_cast<int64_t>(ts) + g_ts_shift;
    ts = shifted < 1 ? 1 : static_cast<uint64_t>(shifted);
    std::memcpy(ack.data() + off, &ts, 8);
}

// MoveActor: kMoveReqSize -> kMoveAckSize. Ack = req[0:split] + u8 0 ("also
// send to controller", read and ignored by the client) + req[split:head]; the
// Req's trailing 10 x 28-byte history array is not part of the Ack.
// Layout of this build: game/offsets.h.
std::optional<Bytes> move_ack(const Bytes& req) {
    if (req.size() != off::kMoveReqSize) return std::nullopt;
    if (!sane_pos(req, 0x04) || !sane_quat(req, 0x10) || !sane_pos(req, 0x4C) || !finite_at(req, 0x58, 4) ||
        !finite_at(req, off::kMoveWorld, 7)) {
        return std::nullopt;
    }
    std::memcpy(g_ref_pos, req.data() + 0x04, sizeof g_ref_pos);
    Bytes ack = slice(req, 0, off::kMoveAckSplit);
    ack.push_back(0);
    append(ack, slice(req, off::kMoveAckSplit, off::kMoveHead));
    log_parented_move(ack);
    settle_parent(ack, 0);  // before the shift: g_last_world is unshifted
    shift_x(ack, 0x04);
    shift_x(ack, 0x4C);
    rebase_timestamp(ack, off::kMoveTs);  // advances 25 ms per packet in captura-2
    return ack;
}

// StartAction: same size both ways, but the Req's last u8 (a "force" flag)
// moves to 0x8E, before the big block: every Req offset >= 0x8E is one byte
// later in the Ack (kAck). Layout of this build: game/offsets.h.
std::optional<Bytes> start_action_ack(const Bytes& req) {
    if (req.size() != off::kActionSize || !finite_at(req, 0x8E, 7) || !finite_at(req, 0xD6, 3)) return std::nullopt;
    Bytes ack = slice(req, 0, 0x8E);
    ack.push_back(req[off::kActionForce]);
    append(ack, slice(req, 0x8E, off::kActionForce));
    settle_parent(ack, kActionMoveData + kAck);
    scrub_key(ack, off::kActionKey + kAck);
    // Action target: 0 almost always; when it names another actor (an enemy,
    // a grabbed animal) it is one of the SENDER's world, which here may be a
    // different actor (interacciones-mundo.md R3).
    if (constexpr size_t t = off::kActionTarget + kAck; ack.size() >= t + 4) {
        uint32_t target;
        std::memcpy(&target, ack.data() + t, 4);
        if (is_actor_key(target) && !is_puppet_key(target)) std::memset(ack.data() + t, 0, 4);
    }
    // World positions found in captura-2 at Req 0x8E (393/400 packets) and
    // 0xD6 (247/400); they sit one byte later in the Ack. Unshifted, they
    // snapped the puppet onto the sender every ~0.5 s.
    shift_x_if_near_sender(ack, 0x8F);
    shift_x_if_near_sender(ack, 0xD7);
    // StartAction feeds the same position buffer as MoveActor; its u64
    // timestamp needs the same rebase (movimiento-remoto-cliente.md).
    rebase_timestamp(ack, off::kActionTs + kAck);
    return ack;
}

// RotateActor: 176 -> 177. Ack = req[0:0xA4] + u8 0 + req[0xA4:0xB0].
std::optional<Bytes> rotate_ack(const Bytes& req) {
    if (req.size() != 176 || !sane_quat(req, 0x04) || !finite_at(req, 0x14, 7)) return std::nullopt;
    Bytes ack = slice(req, 0, 0xA4);
    ack.push_back(0);
    append(ack, slice(req, 0xA4, 0xB0));
    clear_parent(ack, 0x54);
    rebase_timestamp(ack, 0x9C);
    shift_x_if_near_sender(ack, 0x14);
    shift_x_if_near_sender(ack, 0x5C);
    return ack;
}

// UpdateWallUpData: Ack = Req (132 bytes, no extra byte). Points (not
// directions) follow the puppet's sideways offset.
std::optional<Bytes> wallup_ack(const Bytes& req) {
    if (req.size() != 132) return std::nullopt;
    for (size_t at : {size_t{0x09}, size_t{0x15}, size_t{0x21}, size_t{0x2D}, size_t{0x39}, size_t{0x45},
                      size_t{0x5C}}) {
        if (!finite_at(req, at, 3)) return std::nullopt;
    }
    Bytes ack = req;
    for (size_t at : {size_t{0x09}, size_t{0x15}, size_t{0x21}, size_t{0x2D}, size_t{0x39},
                      size_t{0x45}, size_t{0x5C}}) {
        shift_x(ack, at);
    }
    return ack;
}

// ---------------------------------------------------------------- event-thread state
std::atomic<uint64_t> g_events{0};
// Riding state of the sender, from the parent (off::kMoveParent) of its Moves.
bool g_sender_riding = false;
int g_unmounted_moves = 0;
std::atomic<bool> g_reload_request{false};
uint64_t g_relays_dropped = 0;

// Scene objects (trees) that are gimmicks in OUR world now, by scene id
// (UpdateOnDemandGimmickAck, sniffer thread). The other player's tree hook
// goes in only on a tree loaded here: the same tree has the same scene id on
// every PC (Shadow test, 6 Oct), but each PC loads it only near its player.
using SceneId = std::array<uint8_t, 16>;
std::mutex g_gimmick_mutex;
std::set<SceneId> g_scene_gimmicks;
// The piece (physics body) id of each tree in OUR world, from our own hooks:
// the hook's +0x1E piece id is made by the client that throws the rope and
// exists only there, so the sender's one fails here (0x5A5370 finds no such
// body; arbol-cuerda-fallo.md). Forgotten whenever the tree loads or unloads
// (ids change with every load).
std::map<SceneId, uint64_t> g_own_pieces;
constexpr size_t kRemoteCatchPiece = 0x1E;       // u64; -1 = locate by the scene id
constexpr size_t kRemoteCatchPoint = 0x26;       // vec3, local to the piece (or the scene object)
uint64_t g_hooks_shown = 0, g_hooks_not_here = 0, g_hooks_released = 0, g_hooks_world = 0;
// 12-12: hooks on a tree that never sent us a tree load message. They go in
// anyway with piece -1: the game then finds the tree by its 16-byte scene id
// (SyncSceneObjectData, arbol-cuerda-fallo.md 7.1). The load message only
// answers our OWN client's spawn request near our own player, so it was the
// wrong signal: 89 of 89 live hooks were dropped by it, the same tree id on
// both PCs. A tree that really is not here fails in the game's reader
// (harmless; the slot is released before the next hook).
uint64_t g_hooks_by_scene = 0;
// 12-12: in every live log (0.5.37..0.5.80, 89 hooks) the other player's tree
// was "not loaded here", even when both players hooked that same tree. These
// count the tree load messages seen (any shape), to see what this build gets.
std::atomic<uint64_t> g_gimmick_acks{0}, g_gimmick_acks_odd{0};
// The copy's rope is on a tree (network thread). The server never sends the
// catcher its own ReleaseRemoteCatchResultAck (only the others got it in the
// MMO), so the copy is released here when the sender lets go: without it the
// copy stays hooked (the blue mark stays on the tree) and every later hook
// fails ("RemoteCatchResultAck processing failed", live test 6 Oct).
std::atomic<bool> g_copy_hooked{false};
uint8_t g_hook_slot = 0;
uint64_t g_rope_seen_ms = 0;  // the sender's last rope action (network thread)
// The rope ends at the sender's first main-layer StartAction (+8, the new
// action, not 0) outside this set: letting go with the launch (1F4EF471),
// without it (D20295AD), being hit, falling... (12 of 12 hooks in the
// captures, arbol-cuerda-2.md). The copy's own release frame events never
// run, so the mod releases it.
constexpr uint32_t kRopeActions[] = {0x9A368460, 0x2821F20A, 0xA747BF2F, 0x7CC69D61,
                                     0xD9C333C4, 0x76D8C2D8, 0x6B4EE3CA, 0x563271FE};
bool is_rope_action(uint32_t a) { return std::find(std::begin(kRopeActions), std::end(kRopeActions), a) != std::end(kRopeActions); }
// While holding, 7CC69D61 / 563271FE repeat every ~1.4 s: none for this long
// and the sender is no longer on the rope.
constexpr uint64_t kRopeWatchdogMs = 5000;

// Read-only look at the copy's rope slot 0 (and ours) after a hook, to see
// how far its rope got (arbol-cuerda-2.md fix 3). comp = [[actor+0x68]+0x78].
std::atomic<uint64_t> g_rope_probe_at{0};
std::atomic<int> g_rope_probes{0};
// [dev] rope_piece_lookup: the tree's piece id on this PC, from its scene id,
// the way the game finds it (0x5947C7): without a piece the rope has no body
// to pull and the tree cannot bend.
std::atomic<bool> g_rope_lookup{false};
uint64_t g_rope_lookups = 0, g_rope_lookup_found = 0;
// The tree bends for the one pulling only: each frame the game calls
// TreeComponent::SetBend for the LOCAL player (0x1190FD0, input-driven), never
// for the copy (gate 0x86A557), and no message carries it (arbol-cuerda-3.md).
// [dev] rope_bend: a mid-hook in the same actor update (0x86A576) calls it for
// the copy while the sender pulls (its pull actions), visual only.
std::atomic<bool> g_rope_bend{false};
std::atomic<bool> g_copy_pulling{false};      // the sender's last main action is a pull one (network thread)
std::atomic<uintptr_t> g_copy_actor{0}, g_own_actor{0};  // refreshed by puppet_tick
std::atomic<float> g_pull_seconds{0.0f};
std::atomic<uint64_t> g_bends{0};
constexpr uint32_t kRopePullActions[] = {0xD9C333C4, 0x76D8C2D8, 0x6B4EE3CA, 0x563271FE};
constexpr float kBendPerSecond = 0.15f, kBendMax = 0.8f;
SafetyHookMid g_bend_hook;
// The rope's effect state (arbol-cuerda-4-cuerda-visible.md R1): only the
// frame event ClientFrameEventRemoteCatchEffectState (0x595FE0) turns on
// u8 comp+0xAC0 / f32 comp+0xABC per slot (stride 0x1A0), and it never runs
// on the copy: its rope's shader ratio stays 0 and only part of it shows.
// The same actor-update hook sets them while the copy is on a tree (phase
// 2-3), visual only (read by 0x11930A0 alone). Off for good at a fault.
std::atomic<bool> g_rope_effect{true};
uintptr_t g_effect_actor = 0;  // the copy whose effect is on (actor-update thread)
// R2: the pull's flex on the copy's rope (+0x4E0 force, +0x4E4 speed,
// +0x4E8 dir, u8 +0x4F4 on), as the local player's pull writes it.
std::atomic<uintptr_t> g_flex_comp{0}, g_flex_actor{0};  // set on the copy's own update thread
// The rope's far end (arbol-cuerda-5.md R5): the drawn rope is [node A, ...,
// node B] (0x5AEAA0, every frame); A and B hang from bones of the rope tool,
// which only the local player has and moves onto the hooked point
// (0x17A6210, local only). The copy has no tool: its B stayed by its body
// and the rope came out short, pointing elsewhere. A mid-hook in the
// per-slot tick, right before 0x5AEAA0 (0x59D89A), puts B on the hook point
// each frame, as 0x5AEAA0 places the tip. Also measures |B - target| for
// the copy and for us (the probe).
SafetyHookMid g_rope_end_hook;
std::atomic<bool> g_rope_end{false};
std::atomic<uint64_t> g_rope_end_sets{0};
std::atomic<float> g_end_gap_copy{-1.0f}, g_end_gap_ours{-1.0f};  // |B - target| before our write, metres
// Set while the game's lookup runs; still set after it = it faulted.
bool g_rope_lookup_faulted = false;
// ReleaseRemoteCatchResultAck: u32 catcher | u8 slot | u8 reason (reader
// 0xB5BD60 -> 0x5A7A10; the game's own releases use reason 2).
constexpr uint16_t kOpReleaseRemoteCatchResultAck = 2464;
constexpr uint8_t kReleaseReason = 2;

std::string scene_text(const SceneId& id) {
    std::string s;
    for (size_t i = 0; i < 8; ++i) s += std::format("{:02X}", id[7 - i]);
    return s;
}

// All 16 bytes as they are in the message (12-12: the low 8 matched trees both
// players hooked, the rest was never logged).
std::string scene_bytes(const SceneId& id) {
    std::string s;
    for (uint8_t b : id) s += std::format("{:02X}", b);
    return s;
}

Bytes rope_release() {
    g_copy_pulling = false;
    Bytes b(6);
    std::memcpy(b.data(), &kPuppetPlayer, 4);
    b[4] = g_hook_slot;
    b[5] = kReleaseReason;
    return make_packet(kOpReleaseRemoteCatchResultAck, b);
}

// Network thread: the other player's RemoteCatchResultAck on a tree, made
// to name the tree as our client knows it.
bool hook_tree_here(Bytes& body) {
    if (body.size() < kRemoteCatchPoint + 12) return false;
    SceneId id;
    std::memcpy(id.data(), body.data() + off::kRemoteCatchSceneId, id.size());
    bool here = false;
    uint64_t piece = ~0ull;  // -1: the tree by its scene id, the point relative to it
    {
        std::lock_guard lock(g_gimmick_mutex);
        here = g_scene_gimmicks.count(id) != 0;
        if (auto p = g_own_pieces.find(id); p != g_own_pieces.end()) piece = p->second;
    }
    float point[3];
    std::memcpy(point, body.data() + kRemoteCatchPoint, sizeof point);
    if (!std::isfinite(point[0]) || !std::isfinite(point[1]) || !std::isfinite(point[2])) return false;
    std::memcpy(body.data() + kRemoteCatchPiece, &piece, 8);
    // A point in world coordinates (a static body): no scene object to add.
    // With scene 0 and piece -1 the client takes the point as it is
    // (arbol-cuerda-fallo.md 7.1), so it needs nothing loaded here.
    if (std::fabs(point[0]) > 1000.0f || std::fabs(point[2]) > 1000.0f) {
        std::memset(body.data() + off::kRemoteCatchSceneId, 0, 16);
        if (!here && g_hooks_world++ < 10) {
            log::info("Puppet: the other player hooked {} with the rope at a world point ({:.1f}, {:.1f}, {:.1f}); "
                      "shown there (nothing to load)",
                      scene_text(id), point[0], point[1], point[2]);
        }
        here = true;
    }
    if (!here) {
        ++g_hooks_not_here;
        if (g_hooks_by_scene++ < 20) {
            size_t known = 0;
            {
                std::lock_guard lock(g_gimmick_mutex);
                known = g_scene_gimmicks.size();
            }
            log::info("Puppet: the other player hooked tree {} [{}] with the rope (point {:.1f}, {:.1f}, {:.1f} on it); "
                      "no tree load message for it here ({} trees, {} messages); left out (0.5.96)",
                      scene_text(id), scene_bytes(id), point[0], point[1], point[2], known, g_gimmick_acks.load());
        }
        // 0.5.96: sent anyway, by its scene id, the game refused it: "RemoteCatch failed on the client, the server
        // actor's info must be reset" + "RemoteCatchResultAck failed" (DirtyDan 12-12 23:56, the only such
        // hook in the logs). Left out: the copy plays the rope moves without the hook, as it did then.
        return false;
    }
    if (g_hooks_shown++ < 50) {
        log::info("Puppet: the other player hooked tree {} with the rope ({})", scene_text(id),
                  piece == ~0ull ? std::string("located by its scene id")
                                 : std::format("our piece 0x{:016X} of it", piece));
    }
    return true;
}

Bytes g_last_move;              // last Move (Req format, puppet key)
uint64_t g_last_move_ms = 0;    // steady_ms when it was processed
uint64_t g_last_move_ts = 0;    // its timestamp (sender clock)
float g_last_move_pos[3] = {NAN, NAN, NAN};
Bytes g_last_free_move;         // last Move with no parent (walking): the template for riding ones
uint64_t g_ride_template_own = 0;  // riding Moves rebuilt on our own walking Move (logged once)
uint64_t g_ride_moves_rebuilt = 0;    // riding Moves sent as walking ones (no horse copy here)
uint64_t g_ride_rotates_dropped = 0;  // their RotateActors while riding with no horse copy
bool g_enemy_placing_move = false;    // puppet_spawn_enemy's placing Move (sent enemies to the origin)
constexpr uint64_t kMoveSilenceMs = 150;  // real MoveActorReqs come every ~25 ms

// When things go in. Timestamps are moved by the playout delay D (coop
// delay_ms) and the client plays positions from its buffer 200 ms behind its
// clock, but it starts an action (StartAction, a turn, a weapon change) the
// moment it receives it.
// - Moves are held only kHoldMs after arriving: early samples wait in the
//   client's buffer, so late network packets still make it (margin
//   D + 200 - hold instead of ~200 - lateness; saltos-copia-anfitrion.md P1).
// - Actions go in when the buffer reaches their timestamp, so the copy
//   starts climbing at the foot of the obstacle and not metres before it
//   (live test 6 Oct: with every action 400 ms early the copy climbed early
//   and then popped onto the ledge). They also stay queued while the sender
//   is frozen, so the Move that resumes can still re-path them
//   (fill_gap_before).
// Each kind goes in in arrival order: a due time never goes below the previous one.
constexpr uint64_t kHoldMs = 100;
constexpr int64_t kClientRenderDelayMs = 200;  // exe+0x6CB9548 (build 2976)
uint64_t g_last_due = 0, g_last_action_due = 0;
uint64_t g_action_hold = 0;  // the latest action's hold: for WallUp and weapon changes
// The copy was reloaded: the Move before it is no reference for gap filling.
std::atomic<bool> g_gap_ref_stale{false};

uint64_t movement_due(uint64_t due) {
    if (due < g_last_due) due = g_last_due;
    g_last_due = due;
    return due;
}
uint64_t action_due(uint64_t due) {
    if (due < g_last_action_due) due = g_last_action_due;
    g_last_action_due = due;
    return due;
}
uint64_t move_hold_for(uint64_t delay_ms) { return std::min(delay_ms, kHoldMs); }
// Until the client's buffer reaches the action's (shifted) timestamp at ack+ts_at.
uint64_t action_hold_for(const Bytes& ack, size_t ts_at, uint64_t delay_ms) {
    if (!capture_game_clock_trusted() || ack.size() < ts_at + 8) return delay_ms;
    const uint64_t game_now = capture_game_clock_ms();
    uint64_t ts;
    std::memcpy(&ts, ack.data() + ts_at, 8);
    const int64_t wait = static_cast<int64_t>(ts) + kClientRenderDelayMs - static_cast<int64_t>(game_now);
    return static_cast<uint64_t>(std::clamp<int64_t>(wait, 0, static_cast<int64_t>(delay_ms) + kClientRenderDelayMs));
}

// Gap filling. During a ledge climb-up / vault the sender sends no Move for
// 0.3-1.5 s and even its physics position is frozen; the first Move after the
// gap jumps 1-3 m. The puppet's buffer resets after 1 s without useful samples
// and then covers the jump in ~200 ms (a visible pop). Because events are
// delayed, we can still insert the missing samples behind the jump before
// they are due: a path that goes up first and then forward (forward then
// down when dropping). Fully smooth only if the delay exceeds the gap.
constexpr uint64_t kGapMinMs = 150;
constexpr uint64_t kGapMaxMs = 3000;
constexpr float kGapMinJump = 0.5f;   // metres
constexpr float kGapMaxJump = 15.0f;  // beyond this it's a real teleport (fast travel)
constexpr float kImpossibleSpeed = 40.0f;  // m/s: faster than any mount; a Move beyond it is a teleport
uint64_t g_jump_reloads = 0;
// 0.5.66: a far Move waits for their state position or a second Move (common/jump_confirm.h).
// Network thread only (puppet_event and puppet_note_remote_position both run on coop's loop).
jump_confirm::Tracker g_jump_track;
uint64_t g_jump_held = 0, g_jump_strays = 0;
constexpr uint64_t kGapStepMs = 50;
uint64_t g_gap_fills = 0;

struct RecentGap {
    bool valid;
    uint64_t detected_ms;  // steady_ms when the resuming Move was seen
    float start[3];        // frozen position
    float end[3];          // position after the climb-up
};
RecentGap g_recent_gap{};

// The other player's latest Move (< kMoveParentFreshMs old) hangs on a parent
// we show no copy of (a horse with no horse copy, a carrier...).
// What the sender's Moves have hung on (their mounts, carriers), with when:
// a later mount of the same one is then left out from its first action,
// before any parented Move says they ride (chey_ 12-04: Rvine's mount action
// targeted 0xB0100006, not the announced horse, and froze the copy).
// The last Moves that went to the copy, for the stuck report: 4 freezes on
// 0.5.22-0.5.26 came with only rebuilt riding Moves going in (chey_/Rvine
// 12-04), once at the first one, once 18 s later.
struct MoveNote { uint64_t at; uint64_t ts; float p[3]; bool rebuilt; };
std::deque<MoveNote> g_recent_moves;  // under g_recent_actions_mutex

struct SeenMount { uint32_t key; uint64_t ms; };
std::vector<SeenMount> g_sender_mounts;
constexpr uint64_t kSeenMountMs = 30 * 60 * 1000;

void note_sender_mount(uint32_t key, uint64_t now) {
    if (key == 0 || key == 0xFFFFFFFFu || key == kPuppetHorse) return;
    for (auto& m : g_sender_mounts) {
        if (m.key == key) { m.ms = now; return; }
    }
    if (g_sender_mounts.size() >= 32) g_sender_mounts.erase(g_sender_mounts.begin());
    g_sender_mounts.push_back({key, now});
}

bool is_sender_mount(uint32_t key, uint64_t now) {
    if (key == 0 || key == 0xFFFFFFFFu) return false;
    for (const auto& m : g_sender_mounts) {
        if (m.key == key) return now - m.ms < kSeenMountMs;
    }
    return false;
}

// Riding action ids (StartAction upper/lower): mounted states seen right before
// the copy froze, and in our own horse's actions.
constexpr uint32_t kRideActions[] = {0x26107D3Cu, 0x25DC7FB9u};
bool is_ride_action(uint32_t id) {
    return std::find(std::begin(kRideActions), std::end(kRideActions), id) != std::end(kRideActions);
}
uint32_t g_ride_id_drops = 0;
stand_gate::Gate g_stand;  // 0.5.156: standing still (wait_default) on foot goes in
bool names_id(const Bytes& a, uint32_t id) {
    return stand_gate::names(id, u32_at(a, 0x04), u32_at(a, 0x08), u32_at(a, off::kActionLowerNew));
}
uint32_t g_origin_moves_dropped = 0;

// Where the last "their Move jumps" reload should put the copy: their new place
// from that Move. Their state position can still be the old place for a while
// after a fast travel (Kronic -> Anthony 12-05 12:01:34: reloaded 5.6 km back at
// the old spot, frozen on the next Move, reloaded again 9 s later).
SRWLOCK g_reload_at_lock = SRWLOCK_INIT;
proto::Vec3 g_reload_at{};
uint64_t g_reload_at_ms = 0;

// Ride follow (0.5.39). Every fix since 0.5.12 took one more thing out of what reaches
// the copy of a rider we have no horse copy for, and the game still froze it (TS+0x3DC 1)
// at the map origin within seconds of every mount and every reload (franc + Markain
// 12-06: 32 reloads in 10 min; DARKL, Rafa1 + visao the same day). Copies that get no
// Moves at all stay where they were loaded (enemy copies: 13 of 13; the frozen flag is
// 0 on all 1709 healthy copies in the logs). So while they ride unshown their copy gets
// no Moves; it is loaded again at their real place when it is more than kFollowDist
// behind or at the map origin, at most every kFollowEveryMs, and once more where they dismount.
constexpr float kFollowDist = 12.0f;
constexpr uint64_t kFollowEveryMs = 4000;
std::atomic<bool> g_ride_follow{true};
std::atomic<bool> g_ride_following{false};
SRWLOCK g_follow_lock = SRWLOCK_INIT;
float g_follow_pos[3]{};
uint64_t g_follow_ms = 0;  // steady ms of their last riding position
uint64_t g_follow_held = 0, g_follow_reloads = 0;
// Off the horse = this many walking Moves in a row (Rafa1 12-06 19:05:02, 0.5.39: ONE walking Move
// 1.5 s into visao's ride ended the follow, and that reload hit a spawn 18 ms old). The exit reload
// goes through watch_ride_follow, at least kFollowGapMs after the last one; Moves stay held till then.
constexpr uint32_t kFollowExitMoves = 5;
constexpr uint64_t kFollowGapMs = 2000;
constexpr float kFollowExitKeepDist = 4.0f;  // off the horse this close to the copy: no reload (0.5.78)
uint64_t g_follow_exit_kept = 0;
uint32_t g_follow_free_moves = 0;
uint32_t g_follow_origin_streak = 0;  // follow reloads in a row that found the copy at the map origin (0.5.94)
// 0.5.95: what ride-follow reloads did this game (judged at the next check: at the map origin = failed).
bool g_follow_judge = false;
uint32_t g_follow_worked = 0, g_follow_failed = 0;
bool g_follow_stay_told = false;  // this ride
uint32_t g_follow_stays = 0;
std::atomic<bool> g_follow_exit{false};
float g_follow_exit_pos[3]{};  // g_follow_lock

void note_follow_pos(const float p[3], uint64_t now) {
    AcquireSRWLockExclusive(&g_follow_lock);
    std::memcpy(g_follow_pos, p, sizeof g_follow_pos);
    g_follow_ms = now;
    ReleaseSRWLockExclusive(&g_follow_lock);
}

void request_reload_at(const float p[3]) {
    AcquireSRWLockExclusive(&g_reload_at_lock);
    g_reload_at = {p[0], p[1], p[2]};
    g_reload_at_ms = GetTickCount64();
    ReleaseSRWLockExclusive(&g_reload_at_lock);
    g_reload_request = true;
}

bool sender_rides_unshown(uint64_t now) {
    const uint32_t p = g_move_parent;
    if (p == 0xFFFFFFFFu || p == 0 || now - g_move_parent_ms >= kMoveParentFreshMs) return false;
    return !(p == kPuppetHorse && g_horse_enabled && horse_copy_present());
}

// A riding (parented) Move of the other player becomes their last walking Move
// placed where they are: position and facing from Path.local (the world
// transform in a parented 3850 Move, layout check 12-04), else their state
// position; key and timestamp from the riding Move. Unchanged (flattened later
// by settle_parent) when there is no walking Move yet or no usable position.
void rebuild_riding_move(Bytes& riding) {
    if (riding.size() != off::kMoveReqSize) return;
    const Bytes* base = &g_last_free_move;
    Bytes own;
    if (g_last_free_move.size() != off::kMoveReqSize) {
        // They have ridden since their copy came (no walking Move of theirs yet): the
        // riding Move went in as it was and froze the copy at the map origin 5 s after
        // every load (Katastrofi 12-05 03:06, Freelance 01:14:37). Our own walking Move
        // has the same layout; with our keys taken out it serves until theirs comes.
        own = capture_own_walking_move();
        if (own.size() != off::kMoveReqSize) return;
        if (const uint32_t k = capture_own_player_key()) replace_u32(own, k, kPuppetPlayer);
        if (const uint32_t u = capture_own_user_key()) replace_u32(own, u, kPuppetUser);
        base = &own;
        if (g_ride_template_own++ == 0) {
            log::info("Puppet: the other player has ridden since their copy came (no walking Move of theirs yet): "
                      "our own walking Move is the template for their riding Moves until one comes");
        }
    }
    float pos[3];
    std::memcpy(pos, riding.data() + 0x4C, 12);
    if (!sane_pos(riding, 0x4C) || move_parent::near_origin(pos)) {
        if (!g_remote_world_ms || GetTickCount64() - g_remote_world_ms >= kRemoteWorldFreshMs ||
            move_parent::near_origin(g_remote_world.data())) {
            return;
        }
        std::memcpy(pos, g_remote_world.data(), 12);
    }
    Bytes m = *base;
    std::memcpy(m.data(), riding.data(), 4);  // key
    std::memcpy(m.data() + 0x04, pos, 12);
    std::memcpy(m.data() + 0x4C, pos, 12);
    for (size_t at : {size_t{0x58}, size_t{0x10}}) {
        if (sane_quat(riding, at)) {
            std::memcpy(m.data() + 0x10, riding.data() + at, 16);
            std::memcpy(m.data() + 0x58, riding.data() + at, 16);
            break;
        }
    }
    const float one[3] = {1.0f, 1.0f, 1.0f};
    std::memcpy(m.data() + 0x68, one, sizeof one);
    std::memset(m.data() + off::kMoveParent, 0xFF, 8);
    std::memset(m.data() + off::kMoveWorld, 0, off::kMoveWorldLen);
    std::memcpy(m.data() + off::kMoveTs, riding.data() + off::kMoveTs, 8);
    if (g_ride_moves_rebuilt++ == 0) {
        log::info("Puppet: the other player rides 0x{:08X} and there is no horse copy: their Moves go to the copy "
                  "as their last walking Move at their real position ({:.1f}, {:.1f}, {:.1f})",
                  u32_at(riding, off::kMoveParent), pos[0], pos[1], pos[2]);
    }
    riding = std::move(m);
}

void fill_gap_before(const Bytes& next, uint64_t delay) {
    if (g_gap_ref_stale.exchange(false)) return;  // reloaded since that Move (5 Oct: 1-7 m jumps)
    if (g_last_move.empty()) return;
    uint64_t ts_next = 0;
    std::memcpy(&ts_next, next.data() + off::kMoveTs, 8);
    if (ts_next <= g_last_move_ts) return;
    const uint64_t gap = ts_next - g_last_move_ts;
    if (gap < kGapMinMs || gap > kGapMaxMs) return;
    float a[3], b[3];
    std::memcpy(a, g_last_move.data() + 0x04, sizeof a);
    std::memcpy(b, next.data() + 0x04, sizeof b);
    const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dist < kGapMinJump || dist > kGapMaxJump) return;

    const bool rising = dy >= 0;
    // Point of the climb path at fraction f (0 = before the gap, 1 = after).
    // Rising: vertical in the first 60 %, then horizontal. Falling: the reverse.
    auto path_at = [&](float f, float out[3]) {
        const float split = 0.6f;
        float fv, fh;
        if (rising) {
            fv = std::min(f / split, 1.0f);
            fh = f <= split ? 0.0f : (f - split) / (1.0f - split);
        } else {
            fh = std::min(f / split, 1.0f);
            fv = f <= split ? 0.0f : (f - split) / (1.0f - split);
        }
        out[0] = a[0] + dx * fh;
        out[1] = a[1] + dy * fv;
        out[2] = a[2] + dz * fh;
    };

    // StartActions sent during (and right at the end of) the freeze carry the
    // frozen START position and feed the same position buffer as Moves, so they
    // dragged the puppet back to the foot of the ledge after our samples lifted
    // it (captura 134008). They are still in the delay queue: move their
    // positions onto the path at their own timestamp.
    const int64_t shift = g_ts_shift;
    const uint64_t win_lo = static_cast<uint64_t>(static_cast<int64_t>(g_last_move_ts) + shift);
    // Up to 300 ms past the gap: StartActions right after the resuming Move
    // can still carry the frozen start position; those go to the top.
    const uint64_t win_hi = static_cast<uint64_t>(static_cast<int64_t>(ts_next) + shift) + 300;
    int patched = 0;
    AcquireSRWLockExclusive(&g_queue_lock);
    for (Pending& item : g_queue) {
        Bytes& pk = item.packet;
        if (!item.movement || pk.size() != 5 + off::kActionSize) continue;
        uint16_t op;
        std::memcpy(&op, pk.data(), 2);
        if (op != off::kOpStartActionAck) continue;
        uint64_t ts;
        std::memcpy(&ts, pk.data() + 5 + off::kActionTs + kAck, 8);
        if (ts < win_lo || ts > win_hi) continue;
        float p[3];
        path_at(std::min(1.0f, static_cast<float>(ts - win_lo) / static_cast<float>(gap)), p);
        p[0] += g_offset_x;
        for (size_t at : {size_t{0x8F}, size_t{0xD7}}) {
            float v[3];
            std::memcpy(v, pk.data() + 5 + at, sizeof v);
            const float ex = v[0] - (a[0] + g_offset_x), ey = v[1] - a[1], ez = v[2] - a[2];
            if (ex * ex + ey * ey + ez * ez < 4.0f) {  // only the frozen start position
                std::memcpy(pk.data() + 5 + at, p, sizeof p);
                ++patched;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_queue_lock);

    // StartActions arriving shortly AFTER the resuming Move (not queued yet)
    // get fixed on arrival, see puppet_event.
    g_recent_gap = {true, steady_ms(), {a[0], a[1], a[2]}, {b[0], b[1], b[2]}};

    const uint64_t steps = gap / kGapStepMs;
    for (uint64_t k = 1; k < steps; ++k) {
        const float f = static_cast<float>(k) / static_cast<float>(steps);
        float p[3];
        path_at(f, p);
        Bytes req = g_last_move;
        std::memcpy(req.data() + 0x04, p, sizeof p);
        std::memcpy(req.data() + 0x4C, p, sizeof p);
        const uint64_t ts = g_last_move_ts + k * kGapStepMs;
        std::memcpy(req.data() + off::kMoveTs, &ts, 8);
        auto ack = move_ack(req);
        if (!ack) return;
        // Due when the original sample would have been: received at the time
        // matching its timestamp, plus the hold. Overdue ones go in at once;
        // the client plays them by timestamp.
        const uint64_t due = g_last_move_ms + k * kGapStepMs + delay;
        enqueue_at(make_packet(off::kOpMoveActorAck, *ack), movement_due(due), /*movement=*/true);
    }
    if (g_gap_fills++ < 200) {  // rare events: log them all
        log::info("Puppet: filled a {} ms gap ({:.2f} m, {}) with {} samples, re-pathed {} "
                  "queued StartAction positions [{} gaps so far]",
                  gap, dist, rising ? "up" : "down", steps - 1, patched, g_gap_fills);
    }
}

// ---------------------------------------------------------------- free wall climb
// Free wall climb (movement method 18, PointClimb). Each StartAction stores
// the method's Enter() result at method+0x44, and while it is 0 the per-frame
// code skips both the network interpolation and the SetPosition call. Enter
// needs a climb point that only the local character's sensor computes, so on
// the puppet it always failed: the puppet hung at the grab point for the
// whole climb (measured live: its network buffer and TS+0x534 kept rising,
// its transform and physics stayed frozen) and popped ~10 m at the top. For
// the puppet only, report success: in control mode 2 the flag just enables
// the interpolation, exactly as for walking (docs/research/pointclimb-remoto.md).
SafetyHookInline g_climb_enter_hook;
std::atomic<uint64_t> g_climb_forced{0};
std::atomic<uint64_t> g_climb_other_fails{0};
std::atomic<uint32_t> g_climb_last_owner{0};
uint64_t g_climb_forced_logged = 0;
uint64_t g_climb_other_logged = 0;

uint32_t owner_of_method(void* method) {
    __try {
        const auto actor = *reinterpret_cast<const uintptr_t*>(reinterpret_cast<uintptr_t>(method) +
                                                               off::kMethod_Actor);
        return actor ? *reinterpret_cast<const uint32_t*>(actor + off::kActor_OwnerUser) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Mounting and dismounting (RideOn/RideOff, methods 6/7): same pattern, their
// Enter needs the rider<->horse link that a remote copy never gets.
SafetyHookMid g_layer_guard_hook;
uint8_t* g_ret_stub = nullptr;  // a lone `ret`: resume there to return at once
std::atomic<uint64_t> g_layer_guard_fired{0};
std::atomic<uintptr_t> g_layer_guard_caller{0};
uint64_t g_layer_guard_logged = 0;

bool layer_has_no_playback(uintptr_t slot) {
    __try {
        return *reinterpret_cast<const uintptr_t*>(slot) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void zero_float_out(uintptr_t rsp) {
    __try {
        if (auto* out = *reinterpret_cast<float**>(rsp + 0x28)) *out = 0.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void action_layer_advance(safetyhook::Context& ctx) {
    if (!layer_has_no_playback(ctx.rcx)) return;
    // Nothing is playing on this layer: advance nothing, like the caller
    // does for a rate <= 0. rsp still points at the return address.
    zero_float_out(ctx.rsp);
    std::memset(&ctx.xmm0, 0, sizeof ctx.xmm0);
    __try {
        g_layer_guard_caller.store(*reinterpret_cast<const uintptr_t*>(ctx.rsp), std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_layer_guard_fired.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = reinterpret_cast<uintptr_t>(g_ret_stub);
}

// One level up: skip the whole layer update of one of OUR copies while a
// layer has a chart but nothing playing (until its first action applies).
SafetyHookMid g_layers_skip_hook;
std::atomic<uint64_t> g_layers_skipped{0};
std::atomic<uint32_t> g_layers_skipped_key{0};
uint64_t g_layers_skipped_logged = 0;

// 0 = fine; otherwise the actor key of a copy whose layer has no action.
uint32_t puppet_layer_without_action(uintptr_t control) {
    __try {
        const auto actor = *reinterpret_cast<const uintptr_t*>(control + 0x08);
        if (!actor) return 0;
        const uint32_t key = *reinterpret_cast<const uint32_t*>(actor + off::kActor_Key);
        if (!is_puppet_key(key) && !is_enemy_copy_key(key)) return 0;
        for (uint32_t i = 0; i < 2; ++i) {
            const auto layer = *reinterpret_cast<const uintptr_t*>(control + off::kControl_Layer0 + 8 * i);
            if (!layer) continue;
            // Either pointer null with a chart: both were null on the copies
            // that crashed (horse 10-03, enemies 11-28 / 11-29).
            if (*reinterpret_cast<const uintptr_t*>(layer + off::kLayer_Chart) != 0 &&
                (*reinterpret_cast<const uintptr_t*>(layer + off::kLayer_Playback) == 0 ||
                 *reinterpret_cast<const uintptr_t*>(layer + off::kLayer_Current) == 0)) {
                if (i == 1 && key == kPuppetHorse && horse_gate::upper_only(control)) continue;  // 0.5.157
                return key;
            }
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void action_layers_advance(safetyhook::Context& ctx) {
    const uint32_t key = puppet_layer_without_action(ctx.rcx);
    if (!key) return;
    g_layers_skipped_key.store(key, std::memory_order_relaxed);
    g_layers_skipped.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = reinterpret_cast<uintptr_t>(g_ret_stub);  // return at once
}

// The movement step (off::kCopyMotionStep): rcx = X, [X] = the CC.
SafetyHookMid g_motion_skip_hook;
std::atomic<uint64_t> g_motion_skipped{0};
std::atomic<uint32_t> g_motion_skipped_key{0};
uint64_t g_motion_skipped_logged = 0;

uintptr_t control_of(uintptr_t x) {
    __try {
        return x ? *reinterpret_cast<const uintptr_t*>(x) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void copy_motion_step(safetyhook::Context& ctx) {
    const uintptr_t control = control_of(ctx.rcx);
    if (!control) return;
    const uint32_t key = puppet_layer_without_action(control);
    if (!key) return;
    g_motion_skipped_key.store(key, std::memory_order_relaxed);
    g_motion_skipped.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = reinterpret_cast<uintptr_t>(g_ret_stub);  // return at once (value unused)
}

// off::kLayerActionRead: rcx = X, actor = [[X+0x60]+8]; it reads the current action of
// the layer [[CC+0x30]+0x1B] with no null check.
SafetyHookMid g_layer_read_hook;
std::atomic<uint64_t> g_layer_read_skipped{0};
std::atomic<uint32_t> g_layer_read_skipped_key{0};
uint64_t g_layer_read_skipped_logged = 0;
bool g_layer_read_fixed = false;  // the blank stand-in is in (install_layer_read_fix)

// 0 = leave it to the game; otherwise the key of one of OUR copies the function would
// fault on (any link of its chain missing, or that layer with no current action).
// chain_only: only a missing link BEFORE the layer (the blank stand-in covers a
// missing layer or current action, install_layer_read_fix).
uint32_t copy_layer_read_would_fault(uintptr_t x, bool chain_only = false) {
    __try {
        const auto holder = x ? *reinterpret_cast<const uintptr_t*>(x + 0x60) : 0;
        const auto actor = holder ? *reinterpret_cast<const uintptr_t*>(holder + 0x08) : 0;
        if (!actor) return 0;
        const uint32_t key = *reinterpret_cast<const uint32_t*>(actor + off::kActor_Key);
        if (!is_puppet_key(key) && !is_enemy_copy_key(key)) return 0;
        const auto comps = *reinterpret_cast<const uintptr_t*>(actor + off::kActor_ComponentTable);
        const auto cc = comps ? *reinterpret_cast<const uintptr_t*>(comps + 0x40) : 0;
        const auto info = cc ? *reinterpret_cast<const uintptr_t*>(cc + 0x30) : 0;
        if (!info) return key;
        if (chain_only) return 0;
        const uint8_t layer_index = *reinterpret_cast<const uint8_t*>(info + 0x1B);
        const auto layer = *reinterpret_cast<const uintptr_t*>(cc + off::kControl_Layer0 + 8 * layer_index);
        if (!layer || *reinterpret_cast<const uintptr_t*>(layer + off::kLayer_Current) == 0) return key;
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// off::kLayerRecordSite: skip the unchecked read of a null action record (any actor:
// the game would fault there anyway).
SafetyHookMid g_layer_record_hook;
std::atomic<uint64_t> g_layer_record_skipped{0};
uint64_t g_layer_record_skipped_logged = 0;
uintptr_t g_layer_record_resume = 0;

void layer_record_read(safetyhook::Context& ctx) {
    __try {
        if (*reinterpret_cast<const uintptr_t*>(ctx.rsp + 0x48) != 0) return;
        *reinterpret_cast<uint16_t*>(ctx.r14 + 0x38) = 0;  // what the skipped code would have stored
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    g_layer_record_skipped.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = g_layer_record_resume;
}

// off::kLayerPlaySite: the current layer's playing action read with no check (any
// actor: the game would fault there anyway).
SafetyHookMid g_layer_play_hook;
std::atomic<uint64_t> g_layer_play_skipped{0};
uint64_t g_layer_play_skipped_logged = 0;
uintptr_t g_layer_play_resume = 0;

void layer_play_read(safetyhook::Context& ctx) {
    __try {
        if (ctx.rcx != 0 && *reinterpret_cast<const uintptr_t*>(ctx.rcx + 0x28) != 0) return;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // unreadable: skip it as well
    }
    ctx.rdi = 0;  // movzx edi: the flag reads "no"
    g_layer_play_skipped.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = g_layer_play_resume;
}

// off::kLayerPlaySite2: the same read one function later (action in rdx; the flag is ebp).
SafetyHookMid g_layer_play2_hook;
uintptr_t g_layer_play2_resume = 0;

void layer_play2_read(safetyhook::Context& ctx) {
    __try {
        if (ctx.rdx != 0 && *reinterpret_cast<const uintptr_t*>(ctx.rdx + 0x28) != 0) return;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // unreadable: skip it as well
    }
    ctx.rbp = 0;  // movzx ebp: the flag reads "no"
    g_layer_play_skipped.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = g_layer_play2_resume;
}

// off::kLayerBlendCallSite (0.5.117): the blend call whose callee reads [[rbx]+0x10]+0x11D unchecked.
SafetyHookMid g_layer_blend_hook;
std::atomic<uint64_t> g_layer_blend_skipped{0};
uint64_t g_layer_blend_skipped_logged = 0;
uintptr_t g_layer_blend_resume = 0;

void layer_blend_call(safetyhook::Context& ctx) {
    __try {
        if (ctx.rbx != 0) {
            const uintptr_t first = *reinterpret_cast<const uintptr_t*>(ctx.rbx);
            if (first != 0 && *reinterpret_cast<const uintptr_t*>(first + 0x10) != 0) return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // unreadable: skip it as well
    }
    g_layer_blend_skipped.fetch_add(1, std::memory_order_relaxed);
    ctx.rip = g_layer_blend_resume;
}

// Guard fallback (0.5.42). Another mod can already sit on a guard site: Arnaldo 12-06 22:43,
// 0.5.41: "layer record read (exe+0x266F61D) not recognised: ... E9 5C 0D 98 FD" - a jump at
// the very instruction our mid hook takes, so that guard stayed off and the crash it stops
// (karna 12-03 "Fault exe+0x266F622 reading 0x28") was open again. Kody: "fix it so ppl can
// use mods". When a mid hook cannot go in, a vectored handler catches the fault at the read
// itself (still in place: another mod's 5-byte jump sits before it) and does what the hook
// would: same register, same resume address. Only access violations at those exact
// instructions reading near address 0 (a null record + small offset); anything else goes on
// to the game as before.
uintptr_t g_fb_record = 0, g_fb_play = 0, g_fb_play2 = 0;  // site bases armed for the fallback
// 0.5.43: Memphis 12-06 22:51 - another mod's hook covers the faulting read too
// ("E9 DE 09 8D FD 90 90 90 90" at +9: jump + 4 NOPs over mov rcx,[rax+0x28]), so that read runs
// in the other mod's trampoline. Armed when only the bytes from +0x12 on are still the game's.
uintptr_t g_fb_record_reloc = 0;
// 0.5.45: off::kEntryLookupSite - always armed when the bytes match (nothing is patched there).
uintptr_t g_fb_lookup = 0, g_fb_lookup_resume = 0;
// 0.5.48: off::kEmptyActionReads - armed per site when its 4 bytes match; g_zero_page stands in for the data.
uintptr_t g_empty_sites[std::size(off::kEmptyActionReads)] = {};
uintptr_t g_flag_sites[std::size(off::kFlagChainReads)] = {};   // 0.5.51
uintptr_t g_flag_loop = 0;
std::atomic<uint64_t> g_flag_chain_skips{0};
uint64_t g_flag_chain_skips_logged = 0;
const uint8_t* g_zero_page = nullptr;
std::atomic<uint64_t> g_empty_action_steps{0};
uint64_t g_empty_action_steps_logged = 0;
// 0.5.106: off::kActionDataArgSite - 0x2686C90 given a pointer to a null action: its own r8 == 0 path.
uintptr_t g_fb_actarg = 0, g_fb_actarg_resume = 0;
std::atomic<uint64_t> g_actarg_skips{0};
uint64_t g_actarg_skips_logged = 0;
// 0.5.47: off::kSkillUseSite (skill built from incoming data) - armed when both byte runs match.
uintptr_t g_fb_skilluse = 0, g_fb_skilluse_exit = 0, g_fb_skilluse_err = 0;
std::atomic<uint64_t> g_skilluse_skipped{0}, g_skilluse_ids{0};
uint64_t g_skilluse_skipped_logged = 0;
std::atomic<uint64_t> g_lookup_skipped{0};
uint64_t g_lookup_skipped_logged = 0;
// 0.5.46: the skill entry it met (ClientSkillActorComponent, slot 18 loop): ids at +0xE8/+0xEA,
// level fields +0x134/+0x144, and the entry address (0 = unreadable)
std::atomic<uint64_t> g_lookup_ids{0}, g_lookup_levels{0}, g_lookup_entry{0};
PVOID g_fb_handler = nullptr;

// 0.5.46: skills this game has no data for (off::kSkillLookup) taken out of a skill list.
using SkillLookupFn = uintptr_t(__fastcall*)(uintptr_t entry);
SkillLookupFn g_skill_lookup = nullptr;
SafetyHookMid g_skill_loop_a, g_skill_loop_b;
std::atomic<uint64_t> g_skills_removed{0}, g_skill_removed_ids{0}, g_skill_removed_levels{0};
uint64_t g_skills_removed_logged = 0;
thread_local uintptr_t t_skill_seen[64][3];  // (component, list, count) already found fine

bool skill_has_data(uintptr_t entry) {
    __try {
        return g_skill_lookup(entry) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void sanitize_skill_list(uintptr_t comp) {
    __try {
        const uintptr_t list = *reinterpret_cast<const uintptr_t*>(comp + off::kSkillList);
        uint32_t* count = reinterpret_cast<uint32_t*>(comp + off::kSkillCount);
        const uint32_t n = *count;
        if (!list || n == 0 || n > 4096) return;
        uintptr_t* seen = t_skill_seen[(comp >> 4) & 63];
        if (seen[0] == comp && seen[1] == list && seen[2] == n) return;
        uint32_t end = n;
        uint8_t tmp[off::kSkillEntrySize];
        for (uint32_t i = n; i-- > 0;) {
            auto* e = reinterpret_cast<uint8_t*>(list + uintptr_t{i} * off::kSkillEntrySize);
            if (skill_has_data(reinterpret_cast<uintptr_t>(e))) continue;
            g_skill_removed_ids.store((uint64_t{*reinterpret_cast<uint16_t*>(e + 0xE8)} << 16) |
                                          *reinterpret_cast<uint16_t*>(e + 0xEA),
                                      std::memory_order_relaxed);
            g_skill_removed_levels.store((uint64_t{*reinterpret_cast<uint32_t*>(e + 0x134)} << 32) |
                                             *reinterpret_cast<uint32_t*>(e + 0x144),
                                         std::memory_order_relaxed);
            // keep the order of the others; the entry goes just past the new count (still owned by the list)
            std::memcpy(tmp, e, sizeof tmp);
            std::memmove(e, e + off::kSkillEntrySize, uintptr_t{end - 1 - i} * off::kSkillEntrySize);
            std::memcpy(reinterpret_cast<uint8_t*>(list + uintptr_t{end - 1} * off::kSkillEntrySize), tmp, sizeof tmp);
            --end;
            g_skills_removed.fetch_add(1, std::memory_order_relaxed);
        }
        if (end != n) *count = end;
        seen[0] = comp;
        seen[1] = list;
        seen[2] = end;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void skill_loop_enter(safetyhook::Context& ctx) { sanitize_skill_list(ctx.rcx); }
std::atomic<uint64_t> g_fb_caught{0};

// True when rip is a copy of the record read (mov rcx,[rax+0x28]) whose next instruction jumps
// straight back to `back` (site+0x12) - the relocated original in another mod's trampoline.
bool relocated_record_read(uintptr_t rip, uintptr_t back) {
    __try {
        const auto* p = reinterpret_cast<const uint8_t*>(rip);
        if (p[0] != 0x48 || p[1] != 0x8B || p[2] != 0x48 || p[3] != 0x28) return false;
        const uint8_t* q = p + 4;
        int32_t rel;
        if (q[0] == 0xE9) {  // jmp rel32
            std::memcpy(&rel, q + 1, 4);
            return reinterpret_cast<uintptr_t>(q + 5) + static_cast<intptr_t>(rel) == back;
        }
        if (q[0] == 0xFF && q[1] == 0x25) {  // jmp [rip+rel32]
            std::memcpy(&rel, q + 2, 4);
            uintptr_t target;
            std::memcpy(&target, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(q + 6) + rel), 8);
            return target == back;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// A general-purpose register of the thread context by its x64 number (0 rax .. 15 r15).
DWORD64* context_reg(CONTEXT& c, uint8_t n) {
    switch (n) {
        case 0: return &c.Rax;
        case 1: return &c.Rcx;
        case 2: return &c.Rdx;
        case 3: return &c.Rbx;
        case 5: return &c.Rbp;
        case 6: return &c.Rsi;
        case 7: return &c.Rdi;
        case 8: return &c.R8;
        case 9: return &c.R9;
        case 10: return &c.R10;
        case 11: return &c.R11;
        case 12: return &c.R12;
        case 13: return &c.R13;
        case 14: return &c.R14;
        case 15: return &c.R15;
    }
    return nullptr;  // rsp (4) is never a target
}

LONG CALLBACK guard_fallback(PEXCEPTION_POINTERS ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD& er = *ep->ExceptionRecord;
    if (er.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er.NumberParameters < 2 ||
        er.ExceptionInformation[1] >= 0x10000) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    CONTEXT& c = *ep->ContextRecord;
    const uintptr_t rip = c.Rip;
    // 0.5.51: the flag chain after the second play guard: a null link -> flag 0, into the null-safe loop
    if (g_flag_loop) {
        for (size_t i = 0; i < std::size(off::kFlagChainReads); ++i) {
            if (!g_flag_sites[i] || rip != g_flag_sites[i]) continue;
            const auto& s = off::kFlagChainReads[i];
            DWORD64* base_reg = context_reg(c, s.base);
            if (!base_reg || *base_reg != 0 || er.ExceptionInformation[1] != s.fault_addr) break;
            c.R15 &= ~DWORD64{0xFF};   // r15b = 0
            c.Rip = g_flag_loop;
            g_flag_chain_skips.fetch_add(1, std::memory_order_relaxed);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    // 0.5.48: an empty playing action's data read ([base+0x28] with base null): the zero page instead
    if (g_zero_page) {
        for (size_t i = 0; i < std::size(off::kEmptyActionReads); ++i) {
            if (!g_empty_sites[i] || rip != g_empty_sites[i]) continue;
            const auto& s = off::kEmptyActionReads[i];
            if (er.ExceptionInformation[1] != s.fault_addr) break;
            DWORD64* base_reg = context_reg(c, s.base);
            DWORD64* dest_reg = context_reg(c, s.dest);
            if (!base_reg || !dest_reg || *base_reg != 0) break;
            *dest_reg = reinterpret_cast<DWORD64>(g_zero_page);
            c.Rip += 4;
            g_empty_action_steps.fetch_add(1, std::memory_order_relaxed);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    // mov r10,[rax+0x28] with rax = [r8] null (0.5.106): nothing changed since its r8 null test; take that path
    if (g_fb_actarg && rip == g_fb_actarg + off::kActionDataArgFaultAt && c.Rax == 0 &&
        er.ExceptionInformation[1] == 0x28) {
        c.Rip = g_fb_actarg_resume;
        g_actarg_skips.fetch_add(1, std::memory_order_relaxed);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    // movzx eax,byte [r13+0x15] with r13 null (0.5.47): the skill built from incoming data has no data
    // here; leave through the function's own error exit with its error code
    if (g_fb_skilluse && rip == g_fb_skilluse && c.R13 == 0 && er.ExceptionInformation[1] == 0x15) {
        uint32_t code = 0;
        __try {
            code = *reinterpret_cast<const uint32_t*>(g_fb_skilluse_err);
            const uintptr_t entry = c.Rbp - 0x30;
            g_skilluse_ids.store((uint64_t{*reinterpret_cast<const uint16_t*>(entry + 0xE8)} << 16) |
                                     *reinterpret_cast<const uint16_t*>(entry + 0xEA),
                                 std::memory_order_relaxed);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        __try {
            *reinterpret_cast<uint32_t*>(c.Rsi) = code ? code : 1;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        c.Rip = g_fb_skilluse_exit;
        g_skilluse_skipped.fetch_add(1, std::memory_order_relaxed);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    // movzx edx,byte [rbx+8] with rbx null: the entry has no table; the game's own "nothing to do"
    if (g_fb_lookup && rip == g_fb_lookup + off::kEntryLookupFaultAt && c.Rbx == 0 &&
        er.ExceptionInformation[1] == 0x8) {
        c.Rip = g_fb_lookup_resume;
        __try {
            const uintptr_t entry = *reinterpret_cast<const uintptr_t*>(c.Rdi);  // [r8] = the skill entry
            const uint16_t id_e8 = *reinterpret_cast<const uint16_t*>(entry + 0xE8);
            const uint16_t id_ea = *reinterpret_cast<const uint16_t*>(entry + 0xEA);
            const uint32_t lv134 = *reinterpret_cast<const uint32_t*>(entry + 0x134);
            const uint32_t lv144 = *reinterpret_cast<const uint32_t*>(entry + 0x144);
            g_lookup_ids.store((uint64_t{id_e8} << 16) | id_ea, std::memory_order_relaxed);
            g_lookup_levels.store((uint64_t{lv134} << 32) | lv144, std::memory_order_relaxed);
            g_lookup_entry.store(entry, std::memory_order_relaxed);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_lookup_entry.store(0, std::memory_order_relaxed);
        }
        g_lookup_skipped.fetch_add(1, std::memory_order_relaxed);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    // mov rcx,[rax+0x28] at +0x0E / movzx eax,word [rcx+0x66] at +0x12 (record null)
    if (g_fb_record && (rip == g_fb_record + 0x0E || rip == g_fb_record + 0x12)) {
        __try {
            *reinterpret_cast<uint16_t*>(c.R14 + 0x38) = 0;  // what the skipped code would have stored
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        c.Rip = g_fb_record + off::kLayerRecordResume;
        g_layer_record_skipped.fetch_add(1, std::memory_order_relaxed);
        g_fb_caught.fetch_add(1, std::memory_order_relaxed);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    // the read relocated into another mod's trampoline (rax null), or movzx at +0x12 (record null)
    if (g_fb_record_reloc &&
        (rip == g_fb_record_reloc + 0x12 ||
         (er.ExceptionInformation[1] == 0x28 && relocated_record_read(rip, g_fb_record_reloc + 0x12)))) {
        __try {
            *reinterpret_cast<uint16_t*>(c.R14 + 0x38) = 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        c.Rip = g_fb_record_reloc + off::kLayerRecordResume;
        g_layer_record_skipped.fetch_add(1, std::memory_order_relaxed);
        g_fb_caught.fetch_add(1, std::memory_order_relaxed);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    // mov rax,[rcx+0x28] at HookAt / movzx edi,byte [rax+0x7E] at HookAt+4 (action null)
    if (g_fb_play && (rip == g_fb_play + off::kLayerPlayHookAt || rip == g_fb_play + off::kLayerPlayHookAt + 4)) {
        c.Rdi = 0;
        c.Rip = g_fb_play + off::kLayerPlayResume;
        g_layer_play_skipped.fetch_add(1, std::memory_order_relaxed);
        g_fb_caught.fetch_add(1, std::memory_order_relaxed);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    // mov rax,[rdx+0x28] at HookAt / movzx ebp,byte [rax+0x7E] at HookAt+4
    if (g_fb_play2 &&
        (rip == g_fb_play2 + off::kLayerPlay2HookAt || rip == g_fb_play2 + off::kLayerPlay2HookAt + 4)) {
        c.Rbp = 0;
        c.Rip = g_fb_play2 + off::kLayerPlay2Resume;
        g_layer_play_skipped.fetch_add(1, std::memory_order_relaxed);
        g_fb_caught.fetch_add(1, std::memory_order_relaxed);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// The instructions the fallback steps over must still be the game's own (bytes from..to of
// the site head): another mod's jump may sit before them, never on them.
bool fallback_bytes_ok(uintptr_t site, const uint8_t* head, size_t from, size_t to) {
    uint8_t got[64];
    if (to > sizeof got || to <= from) return false;
    if (!game::safe_read(site + from, got, to - from)) return false;
    return std::memcmp(got, head + from, to - from) == 0;
}

bool g_layer_read_fixed_early = false;  // set before the hooks go in
void copy_layer_read(safetyhook::Context& ctx) {
    const uint32_t key = copy_layer_read_would_fault(ctx.rcx, g_layer_read_fixed_early);
    if (!key) return;
    g_layer_read_skipped_key.store(key, std::memory_order_relaxed);
    g_layer_read_skipped.fetch_add(1, std::memory_order_relaxed);
    ctx.rax = 0;                                        // its own "return false"
    ctx.rip = reinterpret_cast<uintptr_t>(g_ret_stub);  // at the entry: rsp = return address
}

// The blank stand-in: a layer whose current action is all zero (its +0xDC float 0
// and +0x117 flags 0 are all that function reads from it).
uint8_t* g_blank_layer = nullptr;
SafetyHookMid g_layer_fix1_hook, g_layer_fix2_hook, g_layer_fix3_hook, g_layer_fix4_hook, g_layer_fix5_hook;

void layer_read_fix(safetyhook::Context& ctx) {
    __try {
        if (ctx.rax && *reinterpret_cast<const uintptr_t*>(ctx.rax + off::kLayer_Current) != 0) return;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    ctx.rax = reinterpret_cast<uintptr_t>(g_blank_layer);
    g_layer_read_skipped.fetch_add(1, std::memory_order_relaxed);
}
// 0.5.104 (matth 12-13): at Fix3 the layer is in rcx (`mov rdx,[rcx+0x10]`), and rdi is the actor.
void layer_read_fix3(safetyhook::Context& ctx) {
    __try {
        if (ctx.rcx && *reinterpret_cast<const uintptr_t*>(ctx.rcx + off::kLayer_Current) != 0) return;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    ctx.rcx = reinterpret_cast<uintptr_t>(g_blank_layer);
    g_layer_read_skipped.fetch_add(1, std::memory_order_relaxed);
    __try {
        g_layer_read_skipped_key.store(*reinterpret_cast<const uint32_t*>(ctx.rdi + off::kActor_Key),
                                       std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
// 0.5.105 (DORLORD 12-13): at Fix4 the layer is in rax (`mov rax,[rax+0x10]`), and rbx is the actor.
void layer_read_fix4(safetyhook::Context& ctx) {
    __try {
        if (ctx.rax && *reinterpret_cast<const uintptr_t*>(ctx.rax + off::kLayer_Current) != 0) return;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    ctx.rax = reinterpret_cast<uintptr_t>(g_blank_layer);
    g_layer_read_skipped.fetch_add(1, std::memory_order_relaxed);
    __try {
        g_layer_read_skipped_key.store(*reinterpret_cast<const uint32_t*>(ctx.rbx + off::kActor_Key),
                                       std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
// 0.5.106 (Dem 12-13): at Fix5 r10 is the layer's current ACTION (null-checked earlier for +0x111/+0x18,
// then read at +0x115 unchecked) and r8 the actor: a null one gets the stand-in's blank action.
void layer_read_fix5(safetyhook::Context& ctx) {
    if (ctx.r10) return;
    ctx.r10 = *reinterpret_cast<const uintptr_t*>(g_blank_layer + off::kLayer_Current);  // the blank action, all zero
    g_layer_read_skipped.fetch_add(1, std::memory_order_relaxed);
    __try {
        g_layer_read_skipped_key.store(*reinterpret_cast<const uint32_t*>(ctx.r8 + off::kActor_Key),
                                       std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
// At Fix1 rdi is the actor (it just read [rdi+0x68]): its key, for the log.
void layer_read_fix1(safetyhook::Context& ctx) {
    const uint64_t before = g_layer_read_skipped.load(std::memory_order_relaxed);
    layer_read_fix(ctx);
    if (g_layer_read_skipped.load(std::memory_order_relaxed) == before) return;
    __try {
        g_layer_read_skipped_key.store(*reinterpret_cast<const uint32_t*>(ctx.rdi + off::kActor_Key),
                                       std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool install_layer_read_fix(uintptr_t base) {
    uint8_t s2[sizeof off::kLayerActionReadSite2Head];
    if (!game::safe_read(base + off::kLayerActionReadSite2, s2, sizeof s2) ||
        std::memcmp(s2, off::kLayerActionReadSite2Head, sizeof s2) != 0) {
        return false;
    }
    static_assert(off::kLayer_Current == 0x10, "the stand-in's current action at +0x10");
    auto* mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!mem) return false;
    g_blank_layer = mem;                                                    // layer: 0x100 bytes
    *reinterpret_cast<uintptr_t*>(mem + off::kLayer_Current) = reinterpret_cast<uintptr_t>(mem + 0x100);  // action
    auto h1 = safetyhook::MidHook::create(
        reinterpret_cast<void*>(base + off::kLayerActionReadSite + off::kLayerActionReadFix1), layer_read_fix1);
    auto h2 = safetyhook::MidHook::create(
        reinterpret_cast<void*>(base + off::kLayerActionReadSite2 + off::kLayerActionReadFix2), layer_read_fix);
    if (!h1 || !h2) return false;
    g_layer_fix1_hook = std::move(*h1);
    g_layer_fix2_hook = std::move(*h2);
    // 0.5.104: the third read is optional - a different head only leaves it out
    uint8_t s3[sizeof off::kLayerActionReadSite3Head];
    if (game::safe_read(base + off::kLayerActionReadSite3, s3, sizeof s3) &&
        std::memcmp(s3, off::kLayerActionReadSite3Head, sizeof s3) == 0) {
        auto h3 = safetyhook::MidHook::create(
            reinterpret_cast<void*>(base + off::kLayerActionReadSite3 + off::kLayerActionReadFix3), layer_read_fix3);
        if (h3) g_layer_fix3_hook = std::move(*h3);
    }
    // 0.5.105: the fourth read, optional the same way
    uint8_t s4[sizeof off::kLayerActionReadSite4Head];
    if (game::safe_read(base + off::kLayerActionReadSite4, s4, sizeof s4) &&
        std::memcmp(s4, off::kLayerActionReadSite4Head, sizeof s4) == 0) {
        auto h4 = safetyhook::MidHook::create(
            reinterpret_cast<void*>(base + off::kLayerActionReadSite4 + off::kLayerActionReadFix4), layer_read_fix4);
        if (h4) g_layer_fix4_hook = std::move(*h4);
    }
    // 0.5.106: the fifth read, optional the same way
    uint8_t s5[sizeof off::kLayerActionReadSite5Head];
    if (game::safe_read(base + off::kLayerActionReadSite5, s5, sizeof s5) &&
        std::memcmp(s5, off::kLayerActionReadSite5Head, sizeof s5) == 0) {
        auto h5 = safetyhook::MidHook::create(
            reinterpret_cast<void*>(base + off::kLayerActionReadSite5 + off::kLayerActionReadFix5), layer_read_fix5);
        if (h5) g_layer_fix5_hook = std::move(*h5);
    }
    return true;
}

SafetyHookInline g_ride_on_hook;
SafetyHookInline g_ride_off_hook;
std::atomic<uint64_t> g_ride_forced{0};

uint8_t force_for_puppet(uint8_t ok, void* method, std::atomic<uint64_t>& forced) {
    if (ok) return ok;
    if (const uint32_t o = owner_of_method(method); o == kPuppetUser || o == twin_copy::kUser2) {
        forced.fetch_add(1, std::memory_order_relaxed);
        return 1;
    }
    return ok;
}

uint8_t ride_on_enter(void* method, uint8_t same_method) {
    return force_for_puppet(g_ride_on_hook.unsafe_call<uint8_t>(method, same_method), method, g_ride_forced);
}

// Not forced: forcing RideOff::Enter left the copy stuck in the dismount
// pose for good (live test 1). Unforced, the dismount freezes briefly and the
// next action recovers.
uint8_t ride_off_enter(void* method, uint8_t same_method) {
    return g_ride_off_hook.unsafe_call<uint8_t>(method, same_method);
}

uint8_t point_climb_enter(void* method, uint8_t same_method) {
    const uint8_t ok = g_climb_enter_hook.unsafe_call<uint8_t>(method, same_method);
    if (ok) return ok;
    const uint32_t owner = owner_of_method(method);
    if (owner == kPuppetUser || owner == twin_copy::kUser2) {
        g_climb_forced.fetch_add(1, std::memory_order_relaxed);
        return 1;
    }
    g_climb_last_owner.store(owner, std::memory_order_relaxed);
    g_climb_other_fails.fetch_add(1, std::memory_order_relaxed);
    return ok;
}

}  // namespace

// The horse's load packet carries its position three times (caballo-coop.md
// §2.2); the last Transform is found from its end marker: scale (1,1,1)
// followed by an all-FF parent. Every copy of that position is moved.
bool spawn_horse(const proto::SpawnInfo& info, uint64_t now) {
    Bytes horse = info.horse;
    if (horse.size() < 0x40 || !keys::is_class(info.horse_key, keys::kClassWorld) || is_puppet_key(info.horse_key)) {
        return false;
    }
    replace_u32(horse, info.user_key, kPuppetUser);
    replace_u32(horse, info.player_key, kPuppetPlayer);
    replace_u32(horse, info.horse_key, kPuppetHorse);
    // The copy's user, then its mount in one of the user's mount slots,
    // nothing of ours (security review H1; layout checked on the captures of
    // 5-6 Oct). The horse "Herspia" goes in slot 2, the mount "Rokade" in slot
    // 3 (two-PC test, 6 Oct); the game bounds the slot itself (100 slots,
    // caballo-coop.md §8.4).
    const auto chain = record_chain(horse);
    const auto rider = record_chain(info.user);
    const uint8_t rider_slot = rider && rider->size() == 2 ? (*rider)[1].index : 0;
    const bool mount_slot = chain && chain->size() == 2 && (*chain)[1].index < kSlots && (*chain)[1].index != rider_slot;
    if (!chain || chain->size() != 2 || (*chain)[0].type != 0 || (*chain)[0].key != kPuppetUser || !mount_slot ||
        !head_is((*chain)[1], 5, kPuppetHorse, kPuppetUser, (*chain)[1].index) || names_our_player(horse)) {
        log::warn("Puppet: the other player's horse is not a plain mount load{}; not loaded",
                  chain && chain->size() == 2 ? std::format(" (slot {})", (*chain)[1].index) : std::string());
        return false;
    }
    // Note: loading it without an owner record (+0x12 = 0, caballo-coop.md §8)
    // crashed the game right after the load (live test 2, access violation at
    // exe+0x1F63FE6 on another thread). With the owner it is silently not
    // created; the horse stays experimental and off by default.
    // Party list: ... | player | other member | horse | ... The other member
    // is an actor of the sender's world; give it a key of ours.
    for (size_t i = 0; i + 12 <= horse.size(); ++i) {
        uint32_t a, b, c;
        std::memcpy(&a, horse.data() + i, 4);
        std::memcpy(&b, horse.data() + i + 4, 4);
        std::memcpy(&c, horse.data() + i + 8, 4);
        if (a == kPuppetPlayer && c == kPuppetHorse && keys::is_class(b, keys::kClassWorld) && !is_puppet_key(b)) {
            std::memcpy(horse.data() + i + 4, &kPuppetHorseParty, 4);
        }
    }
    static const uint8_t kMarker[20] = {0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0x3F, 0x00, 0x00,
                                        0x80, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    size_t marker = std::string::npos;
    for (size_t i = horse.size() - sizeof kMarker; i > 28; --i) {
        if (std::memcmp(horse.data() + i, kMarker, sizeof kMarker) == 0) {
            marker = i;
            break;
        }
    }
    if (marker == std::string::npos) {
        log::warn("Puppet: horse packet has no Transform marker; horse not spawned");
        return false;
    }
    uint8_t old_pos[12];
    std::memcpy(old_pos, horse.data() + marker - 28, sizeof old_pos);
    const float pos[3] = {info.horse_pos.x + g_offset_x, info.horse_pos.y, info.horse_pos.z};
    int copies = 0;
    for (size_t i = 0; i + 12 <= horse.size(); ++i) {
        if (std::memcmp(horse.data() + i, old_pos, 12) == 0) {
            std::memcpy(horse.data() + i, pos, 12);
            ++copies;
            i += 11;
        }
    }
    // At least 3 s after the player's packets (the copy's user must be logged
    // in first), and only together with the horse's first action (horse_event).
    {
        std::lock_guard lock(g_mutex);
        g_horse_pending = make_packet(off::kOpActorLoadDataAck, horse);
        g_horse_not_before = now + 3000;
    }
    horse_diag_watch(info.horse_key);
    log::info("Puppet: horse prepared at ({:.1f}, {:.1f}, {:.1f}) ({} bytes, position x{}, sender "
              "horse 0x{:08X}); loaded with its first action",
              pos[0], pos[1], pos[2], horse.size(), copies, info.horse_key);
    return true;
}

bool queue_first_action(const proto::SpawnInfo& info, const float pos[3], uint64_t at);  // 0.5.52, below

void puppet_log_key_context(const proto::SpawnInfo& info) {
    log::info("Puppet diag: their copy keeps failing to load here - where the sender's keys sit in their load "
              "(user 0x{:08X}, player 0x{:08X}, body 0x{:08X}; user packet {} B, body packet {} B, generation {})",
              info.user_key, info.player_key, info.body_key, info.user.size(), info.body.size(), info.generation);
    for (int pk = 0; pk < 2; ++pk) {
        const Bytes& v = pk == 0 ? info.user : info.body;
        for (const auto& [label, key] : {std::pair<const char*, uint32_t>{"user", info.user_key},
                                         {"player", info.player_key}, {"body", info.body_key}}) {
            const auto hits = key_context::find(v, key, 8, 4);
            if (hits.empty()) continue;
            const auto ls = key_context::lines(hits, 12);
            for (size_t i = 0; i < ls.size(); ++i) {
                log::info("Puppet diag: {} packet, {} key x{} ({}/{}): {}", pk == 0 ? "user" : "body", label,
                          hits.size(), i + 1, ls.size(), ls[i]);
            }
        }
    }
}

// The two load packets of a copy from the sender's templates: our keys, its own character number, the place, only
// the records it needs, and every check. False (with a log line) if it must not be loaded.
bool make_load(const proto::SpawnInfo& info, Bytes& user, Bytes& body, float pos_out[3]) {
    user = info.user, body = info.body;
    if (!keys::is_class(info.user_key, keys::kClassUser) || !keys::is_class(info.player_key, keys::kClassPlayer) ||
        !keys::is_class(info.body_key, keys::kClassWorld) || is_puppet_key(info.user_key) ||
        is_puppet_key(info.player_key) || is_puppet_key(info.body_key)) {
        log::warn("Puppet: the other player's character names impossible keys; not loaded");
        return false;
    }
    const uint32_t own_player = capture_own_player_key();
    for (auto* v : {&user, &body}) {
        const int a = replace_u32(*v, info.user_key, kPuppetUser);
        const int b = replace_u32(*v, info.player_key, kPuppetPlayer);
        const int c = replace_u32(*v, info.body_key, kPuppetBody);
        log::info("Puppet: rewrote keys in {} packet: user x{}, player x{}, body x{}",
                  v == &user ? "user" : "body", a, b, c);
        // A sender who loaded again in the same session gets a new player
        // number (0xA0100001 -> 0xA010000F), but its load still names the
        // old one in places. When that old number is OUR player's, the
        // check below refused the whole character (Joseph/elija and
        // laurence/machiats 12-04). It was the sender's own player, so it
        // means the copy.
        if (own_player && own_player != info.player_key) {
            std::string at;
            int n = 0;
            for (size_t i = 0; i + 4 <= v->size(); ++i) {
                if (std::memcmp(v->data() + i, &own_player, 4) != 0) continue;
                if (n < 6) at += std::format("{}+0x{:X}", n ? ", " : "", i);
                std::memcpy(v->data() + i, &kPuppetPlayer, 4);
                ++n;
                i += 3;
            }
            if (n) {
                log::info("Puppet: the other player's {} packet still named an earlier player number of "
                          "theirs, 0x{:08X} (ours too), x{} at {}; it now names the copy",
                          v == &user ? "user" : "body", own_player, n, at);
            }
        }
    }
    // Both packets carry the world position (3 floats) 154 bytes before the
    // end. Changing only the body's copy had no effect in game (the copy kept
    // appearing at the load spot), so write both.
    // At user +0x17 and +0x43; the body embeds a copy of the user record
    // (found by its header). Other fields can hold the same max value, so only
    // these positions are touched.
    if (!set_character_no(user, body)) {
        // Sharing our player's number mixes up our own equipment (live test 1).
        log::warn("Puppet: character number not where expected; not loaded");
        return false;
    }
    if (user.size() < 256 || body.size() < 256) {
        log::warn("Puppet: spawn data too short; ignored");
        return false;
    }
    if (std::fabs(info.pos.x) > proto::kMaxWorldCoord || std::fabs(info.pos.z) > proto::kMaxWorldCoord ||
        std::fabs(info.pos.y) > proto::kMaxWorldHeight) {
        log::warn("Puppet: the other player's character is outside the world; not loaded");
        return false;
    }
    const float pos[3] = {info.pos.x + g_offset_x, info.pos.y, info.pos.z};
    std::memcpy(pos_out, pos, sizeof pos);
    const float rot[4] = {info.rot.x, info.rot.y, info.rot.z, info.rot.w};
    const bool rot_ok = std::fabs(rot[0] * rot[0] + rot[1] * rot[1] + rot[2] * rot[2] + rot[3] * rot[3] - 1.0f) < 0.05f;
    // The Transform is found by its shape, not a fixed offset: a patch that
    // moved it made us write the position into other fields (1.0.0.3732).
    size_t pos_offs[2] = {0, 0};
    for (int i = 0; i < 2; ++i) {
        const Bytes& v = i == 0 ? user : body;
        const auto tf = load_transform::find(v);
        if (!tf && i == 1) continue;  // the body's copy of the user record is cut off below anyway
        if (!tf) {
            log::warn("Puppet: no Transform found in the other player's {} packet ({} bytes); not loaded. "
                      "Please report this line.", i == 0 ? "user" : "body", v.size());
            return false;
        }
        if (!tf->known) {
            log::warn("Puppet: Transform in the {} packet is {} bytes before the end (was {})",
                      i == 0 ? "user" : "body", tf->pos_from_end, load_transform::kKnownPosFromEnd);
        }
        pos_offs[i] = v.size() - tf->pos_from_end;
    }
    for (int i = 0; i < 2; ++i) {
        Bytes& v = i == 0 ? user : body;
        if (!pos_offs[i]) continue;
        std::memcpy(v.data() + pos_offs[i], pos, sizeof pos);
        // Facing: the quaternion right after the position (Transform).
        if (rot_ok) std::memcpy(v.data() + pos_offs[i] + load_transform::kRotFromPos, rot, sizeof rot);
    }
    // The body packet is [u16 len][record]... : its own record, then a byte
    // copy of the user packet. For the real player the client skips the
    // repeated player record (it exists, owned by the local user); for the
    // copy it tries to create 0xA010F001 again and logs "Actor creation
    // failed" (caballo-coop.md §9.7). Send only the body's own record.
    {
        size_t at = 0;
        int records = 0;
        uint16_t first = 0;
        while (at + 2 <= body.size()) {
            uint16_t len = 0;
            std::memcpy(&len, body.data() + at, 2);
            if (records == 0) first = len;
            at += 2 + len;
            ++records;
        }
        if (at == body.size() && records >= 2 && first >= 0x40) {
            body.resize(2 + first);
        } else {
            log::warn("Puppet: body packet layout not as expected ({} records); not loaded", records);
            return false;
        }
    }
    {
        const auto u = record_chain(user);
        const auto b = record_chain(body);
        const char* why = nullptr;
        if (!u || !b || u->size() != 2 || b->size() != 1) why = "record count";
        else if ((*u)[0].type != 0 || (*u)[0].key != kPuppetUser) why = "user record head";
        else if ((*u)[1].index >= kSlots || !head_is((*u)[1], 1, kPuppetPlayer, kPuppetUser, (*u)[1].index)) {
            why = "player record head";
        }
        else if (!head_is((*b)[0], 7, kPuppetBody, 0, 0xFF)) why = "body record head";
        else if (names_our_player(user) || names_our_player(body)) why = "names our own player";
        if (why) {
            std::string heads;
            for (const auto* c : {&u, &b}) {
                if (!*c) continue;
                for (const auto& h : **c) {
                    heads += std::format(" [type {} key 0x{:08X} owner 0x{:08X} index {}]", h.type, h.key, h.owner,
                                         h.index);
                }
            }
            log::warn("Puppet: the other player's character is not a plain player load (records {}/{}, {}:{}); "
                      "not loaded",
                      u ? static_cast<int>(u->size()) : -1, b ? static_cast<int>(b->size()) : -1, why, heads);
            return false;
        }
    }
    // 0.5.154: said once per character, so a log shows whether one in another slot than 0 comes in.
    if (const uint8_t slot = user.size() > 0x16 ? user[0x16] : 0; slot != 0) {
        log::info("Puppet: the other player's character is in slot {} of theirs (player 0x{:08X}: another character, or "
                  "loaded again); it is loaded like any other",
                  slot, info.player_key);
    }
    return true;
}

// Gear the sender changed since its templates were captured, on the copy whose load goes in now.
void queue_spawn_gear(const proto::SpawnInfo& info, uint64_t now);

bool puppet_spawn(const proto::SpawnInfo& info) {
    g_copy_hooked = false;  // a new copy holds no rope
    Bytes user, body;
    float pos[3];
    {
        std::lock_guard lock(g_mutex);
        if (g_spawned) {
            log::warn("Puppet: already spawned; remove it first");
            return false;
        }
        g_spawned = true;
        g_sender_riding = false;
        g_unmounted_moves = 0;
        g_src_player_key = info.player_key;
        g_src_user_key = info.user_key;
        g_sender_horse = info.horse_key;
        g_src_horse_key = 0;  // set once the horse load is queued
        g_horse_spawned = false;
    }
    if (!make_load(info, user, body, pos)) {
        std::lock_guard lock(g_mutex);
        g_spawned = false;
        return false;
    }
    const uint64_t now = steady_ms();
    // The two-friends test keeps its own times (a tagged packet would not get its twin).
    const bool gated = !g_twin.load(std::memory_order_relaxed);
    if (gated) gate_load_queued(0, now);
    enqueue_at(make_packet(off::kOpActorLoadDataAck, user), now, /*movement=*/false, gated ? kTagCopyLoad[0] : 0);
    enqueue_at(make_packet(off::kOpActorLoadDataAck, body), now, /*movement=*/false, gated ? kTagCopyLoad[0] : 0);
    if (g_twin.load(std::memory_order_relaxed)) {
        AcquireSRWLockExclusive(&g_twin_lock);
        const float dx = g_twin_dx;
        std::memcpy(g_twin_ref, pos, sizeof g_twin_ref);
        ReleaseSRWLockExclusive(&g_twin_lock);
        int numbers = 0;
        Bytes user2 = twin_copy::load(user, pos, dx, &numbers);
        Bytes body2 = twin_copy::load(body, pos, dx);
        if (numbers < 2) {
            log::warn("Two-friends test: the second copy's character number did not go in ({} places); not loaded", numbers);
        } else {
            log::info("Two-friends test: second copy queued {:.1f} m beside the first ({} + {} bytes)", dx, user2.size(),
                      body2.size());
            enqueue_one(make_packet(off::kOpActorLoadDataAck, user2), now, /*movement=*/false, 0);
            enqueue_one(make_packet(off::kOpActorLoadDataAck, body2), now, /*movement=*/false, 0);
        }
    }
    bool reuse = false;
    {
        std::lock_guard lock(g_mutex);
        reuse = g_horse_kept && info.horse_key == g_sender_horse && game::find_actor(kPuppetHorse);
        g_horse_kept = false;
        if (reuse) {
            g_horse_spawned = true;
            g_src_horse_key = info.horse_key;
        }
    }
    if (reuse) {
        log::info("Puppet: rider reloaded next to the horse copy that stayed");
    } else if (g_horse_enabled && !info.horse.empty() && info.horse_key && spawn_horse(info, now)) {
        std::lock_guard lock(g_mutex);
        g_horse_spawned = true;
        g_src_horse_key = info.horse_key;
    }
    log::info("Puppet: spawn queued at ({:.1f}, {:.1f}, {:.1f}) (2 packets, {} + {} bytes, "
              "sender player 0x{:08X}, generation {})",
              pos[0], pos[1], pos[2], user.size(), body.size(), info.player_key, info.generation);
    if (!queue_first_action(info, pos, now)) {
        log::info("Puppet: no action of the other player known yet - the copy waits for their first one "
                  "(the empty-action guards cover it)");
    }
    queue_spawn_gear(info, now);
    return true;
}

void queue_spawn_gear(const proto::SpawnInfo& info, uint64_t now) {
    // Gear the sender changed since its templates were captured. The copy
    // loads wearing the template's gear, and the client drops a whole put
    // list if one item lands on an occupied slot: first empty every slot the
    // template had filled (OtherUnequipItemAck, no serial gate), then put the
    // items on, as the live messages left them (ropa-al-desmontar.md section
    // 5.2). Not movement: a purge or a late delivery must not lose them.
    if (g_equip_enabled && EquipState::plausible(info.equip.data(), info.equip.size())) {
        EquipState state;
        state.apply(info.equip);
        const auto removals = state.removals();
        const auto puts = state.puts();
        const uint64_t at = now + 1000;
        for (uint16_t slot : removals) {
            enqueue_at(make_packet(off::kOpOtherUnequipItemAck,
                                   unequip_payload(kPuppetPlayer, slot, next_equip_serial(state.serial()))),
                       at, /*movement=*/false);
        }
        uint32_t serial = 0;
        if (!puts.empty()) {
            serial = next_equip_serial(state.serial());
            enqueue_at(make_packet(off::kOpOtherEquipItemAck, EquipState::payload(kPuppetPlayer, serial, puts)), at,
                       /*movement=*/false);
        }
        if (!t_friend2) g_equip_check_at = at + 1500;
        log::info("Puppet: gear changed since the sender's load, applied after spawn: {} slot(s) emptied, "
                  "{} item(s) put (serial {})",
                  removals.size(), puts.size(), serial);
    }
}

bool puppet_remove() {
    {
        std::lock_guard lock(g_mutex);
        if (!g_spawned) return false;
        g_spawned = false;
    }
    purge_movement();  // no movement for an actor that is about to disappear
    g_gap_ref_stale = true;
    // A horse load not delivered yet never reached the game: it goes, and no remove for it.
    const size_t stale_horse = purge_tagged(kTagHorseLoad);
    // RemoveActorAck payload: 04 00 00 00 00 | type | u32 key. The type byte
    // varies per actor kind and is not understood yet; 0x15 is the most common.
    bool horse = false;
    {
        std::lock_guard lock(g_mutex);
        horse = g_horse_spawned;
        g_horse_spawned = false;
    }
    bool kept = false;
    {
        std::lock_guard lock(g_mutex);
        if (!g_horse_pending.empty() || stale_horse) horse = false;  // never loaded
        g_horse_pending.clear();
        if (g_horse_kept) horse = true;  // left without its rider earlier
        if (horse && g_keep_horse) {
            horse = false;
            kept = g_horse_kept = true;
        } else {
            g_horse_kept = false;
        }
        g_keep_horse = false;
    }
    if (kept) log::info("Puppet: the horse copy stays while its rider reloads");
    if (stale_horse) {
        log::info("Puppet: the horse copy's load had not gone in yet: dropped with its rider ({} packets)", stale_horse);
    }
    const bool gated = !g_twin.load(std::memory_order_relaxed);
    const bool never_in = gated && drop_waiting_load(0);
    const uint64_t now = steady_ms();
    const uint64_t due = gated && !never_in ? gate_remove_queued(0, 2) : now;
    if (horse) {
        Bytes payload = {0x04, 0x00, 0x00, 0x00, 0x00, 0x15, 0, 0, 0, 0};
        std::memcpy(payload.data() + 6, &kPuppetHorse, 4);
        enqueue_at(make_packet(off::kOpRemoveActorAck, payload), due, /*movement=*/false);
    }
    if (never_in) {
        log::info("Puppet: the copy's load had not gone in yet: dropped, nothing to remove");
        return true;
    }
    for (uint32_t key : {kPuppetBody, kPuppetPlayer}) {
        Bytes payload = {0x04, 0x00, 0x00, 0x00, 0x00, 0x15, 0, 0, 0, 0};
        std::memcpy(payload.data() + 6, &key, 4);
        enqueue_at(make_packet(off::kOpRemoveActorAck, payload), due, /*movement=*/false,
                   gated ? kTagCopyRemove[0] : 0);
    }
    log::info("Puppet: remove queued (body 0x{:08X}, player 0x{:08X}){}", kPuppetBody, kPuppetPlayer,
              due > now ? std::format("; it goes in in {} ms (the copy only just loaded)", due - now) : std::string());
    return true;
}

void puppet_forget() {
    g_copy_hooked = false;
    {
        std::lock_guard lock(g_mutex);
        if (!g_spawned) return;
        g_spawned = false;
        g_horse_spawned = false;
        g_horse_pending.clear();
        g_horse_kept = g_keep_horse = false;
    }
    purge_movement();
    purge_tagged(kTagHorseLoad);
    g_gap_ref_stale = true;
    drop_waiting_load(0);  // else it would go in beside the next one
    AcquireSRWLockExclusive(&g_queue_lock);
    g_copy_gate[0].clear();
    g_inject_clock.clear();  // no RemoveActorAck went in for it
    ReleaseSRWLockExclusive(&g_queue_lock);
    log::info("Puppet: forgotten (no longer in the game's actor list)");
}

bool puppet_settled() { return gate_settled(0); }
bool puppet_may_load() { return gate_may_load(0); }
bool puppet2_settled() { return gate_settled(1); }
bool puppet2_may_load() { return gate_may_load(1); }

bool puppet_take_reload_request() { return g_reload_request.exchange(false); }
std::optional<proto::Vec3> puppet_take_reload_at() {
    AcquireSRWLockExclusive(&g_reload_at_lock);
    std::optional<proto::Vec3> at;
    const float p[3] = {g_reload_at.x, g_reload_at.y, g_reload_at.z};
    if (g_reload_at_ms && GetTickCount64() - g_reload_at_ms < 3000 && !move_parent::near_origin(p)) at = g_reload_at;
    g_reload_at_ms = 0;
    ReleaseSRWLockExclusive(&g_reload_at_lock);
    return at;
}
void puppet_request_reload() { g_reload_request = true; }

// 0.5.112: the removal for watch_horse_without_action, on the session thread (it takes g_mutex). The horse copy is
// NOT removed on its own while the rider copy sits on it: the rider is reloaded, and that reload's puppet_remove takes
// the horse and then the rider out, the same order as every link loss while they ride; with g_horse_enabled now off
// the rider comes back with no horse copy and their riding goes the ride-follow way.
void puppet_horse_give_up() {
    if (!g_horse_give_up.exchange(false)) return;
    {
        std::lock_guard lock(g_mutex);
        g_keep_horse = false;   // this reload removes the horse with its rider
    }
    const bool fresh = g_remote_world_ms && GetTickCount64() - g_remote_world_ms < kRemoteWorldFreshMs &&
                       !move_parent::near_origin(g_remote_world.data());
    if (fresh) {
        request_reload_at(g_remote_world.data());
    } else {
        g_reload_request = true;
    }
    log::info("Puppet: the rider is loaded again {} without the horse copy (it goes with that reload); riding is "
              "shown without the horse from now on", fresh ? "at their place" : "at their last known place");
}
int puppet_enemy_start_actions(const std::vector<uint8_t>& action_req, uint64_t due_ms) {
    // They are its pose, not movement: all stamped "now" on this client's game
    // clock. Their recorded times are the sender's, up to minutes old or ahead
    // of ours, and the client held the copy's samples until then (copies drawn
    // between the origin and their place, enemigos-faltan-invitado-7oct.md §4).
    std::optional<uint64_t> game_now = capture_game_clock_trusted() ? game::client_game_clock_ms() : std::nullopt;
    if (!game_now) {
        if (const uint64_t est = capture_game_clock_ms()) game_now = est;  // the estimate (clock read off)
    }
    int with_action = 0;
    static int described = 0;
    for (size_t at = 0; at + off::kActionSize <= action_req.size(); at += off::kActionSize) {
        const Bytes one(action_req.begin() + at, action_req.begin() + at + off::kActionSize);
        // Where the copy is (seeded with its place at spawn), read before the Ack
        // is built: settle_parent overwrites it with the action's own position.
        const uint32_t key = u32_at(one, 0);
        std::optional<std::array<float, 3>> place;
        if (auto it = g_last_world.find(key); it != g_last_world.end() && !move_parent::near_origin(it->second.data())) {
            place = it->second;
        }
        if (auto ack = start_action_ack(one)) {
            constexpr size_t ts_at = off::kActionTs + kAck;
            if (game_now && ack->size() >= ts_at + 8) std::memcpy(ack->data() + ts_at, &*game_now, 8);
            // 12-04 (administrator-94, sungwoo 0.5.18): with no placing Move, 11 of
            // 12 copies whose first action landed read (0,0,0) 1.0-1.5 s later;
            // all 9 whose action never landed were placed. These actions are the
            // sender's record (seconds to minutes old): their MoveData position
            // may be stale or relative. They are the copy's pose: put them where
            // the copy is.
            if (place) {
                const size_t base = kActionMoveData + kAck;
                if (described < 12) {
                    ++described;
                    float w[3], l[3];
                    std::memcpy(w, one.data() + kActionMoveData + move_parent::kWorldPos, 12);
                    std::memcpy(l, one.data() + kActionMoveData + move_parent::kLocalPos, 12);
                    log::info("Enemy relay: copy 0x{:08X} start action: pos ({:.1f}, {:.1f}, {:.1f}) parent 0x{:08X} "
                              "local ({:.1f}, {:.1f}, {:.1f}) target 0x{:08X} lower 0x{:08X} -> placed at "
                              "({:.1f}, {:.1f}, {:.1f})",
                              key, w[0], w[1], w[2], u32_at(one, kActionMoveData + move_parent::kParent), l[0], l[1],
                              l[2], u32_at(one, off::kActionTarget), u32_at(one, off::kActionLowerNew), (*place)[0],
                              (*place)[1], (*place)[2]);
                }
                if (base + move_parent::kEnd <= ack->size()) {
                    std::memcpy(ack->data() + base + move_parent::kWorldPos, place->data(), 12);
                    move_parent::flatten(*ack, base, place->data());
                }
                g_last_world[key] = *place;
            }
            enqueue_at(make_packet(off::kOpStartActionAck, *ack), due_ms ? due_ms : steady_ms(), /*movement=*/false);
            ++with_action;
        }
    }
    return with_action;
}

bool puppet_spawn_enemy(uint32_t copy_key, std::vector<uint8_t> load, std::vector<uint8_t> action_req) {
    // Every copy of its position moves by the puppet offset (found from the
    // last Transform, as for the horse).
    static const uint8_t kMarker[20] = {0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0x3F, 0x00, 0x00,
                                        0x80, 0x3F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    int copies = 0;
    float pos[3] = {NAN, NAN, NAN};
    float orig[3] = {NAN, NAN, NAN};
    float rot[4] = {0, 0, 0, 1};
    for (size_t i = load.size() - sizeof kMarker; i > 28; --i) {
        if (std::memcmp(load.data() + i, kMarker, sizeof kMarker) != 0) continue;
        uint8_t old_pos[12];
        std::memcpy(old_pos, load.data() + i - 28, sizeof old_pos);
        std::memcpy(orig, old_pos, sizeof orig);
        std::memcpy(rot, load.data() + i - 16, sizeof rot);
        std::memcpy(pos, old_pos, sizeof pos);
        pos[0] += g_offset_x;
        for (size_t j = 0; j + 12 <= load.size(); ++j) {
            if (std::memcmp(load.data() + j, old_pos, 12) == 0) {
                std::memcpy(load.data() + j, pos, 12);
                ++copies;
                j += 11;
            }
        }
        break;
    }
    const uint64_t now = steady_ms();
    // Its place is its last real position before anything moves it: an action
    // or a Move that reads at the map origin then puts the copy there instead
    // (settle_parent), from its very first sample.
    if (std::isfinite(orig[0]) && std::isfinite(orig[1]) && std::isfinite(orig[2]) &&
        !move_parent::near_origin(orig)) {
        g_last_world[copy_key] = {orig[0], orig[1], orig[2]};
    } else {
        g_last_world.erase(copy_key);
    }
    enqueue_at(make_packet(off::kOpActorLoadDataAck, load), now, /*movement=*/false);
    // Its recent actions, oldest first, right behind the load (one per action
    // layer at least; see enemy_relay.cpp). These may reach the game before
    // it has made the actor; enemy_relay sends them again once it exists.
    const int with_action = puppet_enemy_start_actions(action_req, now);
    // A network-driven actor is placed (and drawn) from its movement samples:
    // without one the first copies loaded but never showed (live test). One
    // still sample where it stands, built on the other player's last Move.
    // 12-04 (administrator-94, every live log 0.5.2..0.5.15): copies placed by
    // this Move went to the map origin 224 times (42 placed); the 13 queued with
    // NO move all placed (their position samples from enemy_relay place them).
    // It is the other player's Move with its own timestamp and the rest of its
    // state; puppet_enemy_move sets the enemy's. Off (g_enemy_placing_move).
    bool with_move = false;
    if (g_enemy_placing_move && g_last_move.size() == off::kMoveReqSize && std::isfinite(orig[0])) {
        Bytes m = g_last_move;
        std::memcpy(m.data() + 0x00, &copy_key, 4);
        std::memcpy(m.data() + 0x04, orig, 12);
        std::memcpy(m.data() + 0x10, rot, 16);
        std::memcpy(m.data() + 0x4C, orig, 12);  // Path.local = world, no parent
        std::memcpy(m.data() + 0x58, rot, 16);
        const float one[3] = {1.0f, 1.0f, 1.0f};
        std::memcpy(m.data() + 0x68, one, sizeof one);
        std::memset(m.data() + off::kMoveParent, 0xFF, 8);
        std::memset(m.data() + off::kMoveWorld, 0, off::kMoveWorldLen);
        float ref[3];
        std::memcpy(ref, g_ref_pos, sizeof ref);  // the sender's reference stays
        auto ack = move_ack(m);
        std::memcpy(g_ref_pos, ref, sizeof ref);
        if (ack) {
            enqueue_at(make_packet(off::kOpMoveActorAck, *ack), now + 200, /*movement=*/false);
            with_move = true;
        }
    }
    log::info("Enemy relay: copy 0x{:08X} queued at ({:.1f}, {:.1f}, {:.1f}) ({} B, position x{}, {}, {})",
              copy_key, pos[0], pos[1], pos[2], load.size(), copies,
              with_action ? std::to_string(with_action) + " actions" : std::string("NO action"),
              with_move ? "placed by a Move" : "NO move");
    return true;
}

// Each enemy copy's latest (unshifted) position: its own actions carry
// positions near IT, which shift_x_if_near_sender must recognise.
std::map<uint32_t, std::array<float, 3>> g_enemy_pos;

void puppet_enemy_move(uint32_t copy_key, uint64_t ts, const proto::Vec3& pos, const proto::Quat& rot,
                       int64_t ts_shift_ms, uint64_t delay_ms) {
    if (g_last_move.size() != off::kMoveReqSize) return;
    Bytes m = g_last_move;
    const float p[3] = {pos.x, pos.y, pos.z};
    const float q[4] = {rot.x, rot.y, rot.z, rot.w};
    std::memcpy(m.data() + 0x00, &copy_key, 4);
    std::memcpy(m.data() + 0x04, p, sizeof p);
    std::memcpy(m.data() + 0x10, q, sizeof q);
    std::memcpy(m.data() + 0x4C, p, sizeof p);  // Path.local = world, no parent
    std::memcpy(m.data() + 0x58, q, sizeof q);
    const float one[3] = {1.0f, 1.0f, 1.0f};
    std::memcpy(m.data() + 0x68, one, sizeof one);
    std::memset(m.data() + off::kMoveParent, 0xFF, 8);
    std::memset(m.data() + off::kMoveWorld, 0, off::kMoveWorldLen);
    std::memcpy(m.data() + off::kMoveTs, &ts, 8);
    g_enemy_pos[copy_key] = {p[0], p[1], p[2]};
    float ref[3];
    std::memcpy(ref, g_ref_pos, sizeof ref);
    g_ts_shift = ts_shift_ms;
    auto ack = move_ack(m);
    std::memcpy(g_ref_pos, ref, sizeof ref);
    // Movement: overdue samples are dropped and our pauses hold them, as the
    // other player's (a menu or a loading screen replayed seconds of enemy
    // positions at once, analisis-ia2/P2 §5, P5 §6.4). Its actions are not.
    if (ack) enqueue_at(make_packet(off::kOpMoveActorAck, *ack), steady_ms() + delay_ms, /*movement=*/true);
}

void puppet_enemy_action(uint16_t req_op, const std::vector<uint8_t>& req, int64_t ts_shift_ms,
                         uint64_t delay_ms) {
    if (req.size() < 4) return;
    uint32_t key;
    std::memcpy(&key, req.data(), 4);
    float ref[3];
    std::memcpy(ref, g_ref_pos, sizeof ref);
    if (auto it = g_enemy_pos.find(key); it != g_enemy_pos.end()) {
        std::memcpy(g_ref_pos, it->second.data(), sizeof ref);
    }
    g_ts_shift = ts_shift_ms;
    std::optional<Bytes> ack;
    uint16_t op = 0;
    if (req_op == off::kOpStartActionReq) {
        ack = start_action_ack(req);
        op = off::kOpStartActionAck;
    } else if (req_op == off::kOpRotateActorReq) {
        ack = rotate_ack(req);
        op = off::kOpRotateActorAck;
    }
    std::memcpy(g_ref_pos, ref, sizeof ref);
    if (ack) enqueue_at(make_packet(op, *ack), steady_ms() + delay_ms, /*movement=*/false);
}

void puppet_remove_actor(uint32_t key) {
    g_enemy_pos.erase(key);
    g_last_world.erase(key);  // a later copy may get the same key
    Bytes payload = {0x04, 0x00, 0x00, 0x00, 0x00, 0x15, 0, 0, 0, 0};
    std::memcpy(payload.data() + 6, &key, 4);
    enqueue_at(make_packet(off::kOpRemoveActorAck, payload), steady_ms(), /*movement=*/false);
}

void puppet_inject_s2c(uint16_t op, const std::vector<uint8_t>& payload, uint64_t delay_ms) {
    enqueue_at(make_packet(op, payload), steady_ms() + delay_ms, /*movement=*/false);
}

void puppet_inject_s2c_batch(const std::vector<std::pair<uint16_t, std::vector<uint8_t>>>& packets) {
    const uint64_t due = steady_ms();
    AcquireSRWLockExclusive(&g_queue_lock);
    auto it = std::upper_bound(g_queue.begin(), g_queue.end(), due,
                               [](uint64_t d, const Pending& p) { return d < p.due_ms; });
    for (const auto& [op, payload] : packets) {
        it = g_queue.insert(it, {due, /*movement=*/false, make_packet(op, payload)});
        ++it;
    }
    ReleaseSRWLockExclusive(&g_queue_lock);
}

bool puppet_local_paused() { return g_paused_now.load(std::memory_order_relaxed); }

bool puppet_spawned() {
    std::lock_guard lock(g_mutex);
    return g_spawned;
}

std::atomic<uint8_t> g_pin_shape{4}, g_pin_colour{14};

void puppet_map_pin_style(uint8_t shape, uint8_t colour) {
    if (shape < off::kPinShapeCount) g_pin_shape = shape;
    if (colour < off::kPinColourCount) g_pin_colour = colour;
}

void puppet_map_pin(uint32_t owner, const std::optional<proto::Vec3>& pos, bool replace) {
    const uint64_t id = off::kCoopPinId;
    const uint64_t now = steady_ms();
    if (!pos || replace) {
        Bytes r(13, 0);
        std::memcpy(r.data(), &owner, 4);
        std::memcpy(r.data() + 4, &id, 8);
        r[12] = off::kPinGroupNormal;
        enqueue_at(make_packet(off::kOpRemovePinMarkerAck, r), now, /*movement=*/false);
    }
    if (!pos) return;
    // Same due time as the removal: the queue keeps their order.
    Bytes c(6 + 22, 0);
    c[0] = 0x04;
    std::memcpy(c.data() + 1, &owner, 4);
    c[5] = off::kPinGroupNormal;
    std::memcpy(c.data() + 6, &id, 8);
    const float xyz[3] = {pos->x, pos->y, pos->z};
    std::memcpy(c.data() + 14, xyz, sizeof xyz);
    c[26] = g_pin_shape.load();
    c[27] = g_pin_colour.load();
    enqueue_at(make_packet(off::kOpCreateOrChangePinMarkerAck, c), now, /*movement=*/false);
}

namespace {
void put_pin(uint64_t id, uint8_t colour, uint32_t owner, const std::optional<proto::Vec3>& pos) {
    const uint64_t now = steady_ms();
    Bytes r(13, 0);
    std::memcpy(r.data(), &owner, 4);
    std::memcpy(r.data() + 4, &id, 8);
    r[12] = off::kPinGroupNormal;
    enqueue_at(make_packet(off::kOpRemovePinMarkerAck, r), now, /*movement=*/false);
    if (!pos) return;
    Bytes c(6 + 22, 0);
    c[0] = 0x04;
    std::memcpy(c.data() + 1, &owner, 4);
    c[5] = off::kPinGroupNormal;
    std::memcpy(c.data() + 6, &id, 8);
    const float xyz[3] = {pos->x, pos->y, pos->z};
    std::memcpy(c.data() + 14, xyz, sizeof xyz);
    c[26] = g_pin_shape.load();
    c[27] = static_cast<uint8_t>(colour % off::kPinColourCount);
    enqueue_at(make_packet(off::kOpCreateOrChangePinMarkerAck, c), now, /*movement=*/false);
}
}  // namespace

void puppet2_map_pin(uint32_t owner, const std::optional<proto::Vec3>& pos) {
    put_pin(off::kCoopPinId + 2, static_cast<uint8_t>(g_pin_colour.load() + 4), owner, pos);
}

void puppet_ping_pin(uint32_t owner, const std::optional<proto::Vec3>& pos) {
    // Another colour than the other player's own pin, so the two tell apart.
    put_pin(off::kCoopPinId + 1, static_cast<uint8_t>(g_pin_colour.load() + 7), owner, pos);
}

std::optional<proto::Vec3> puppet_position() {
    if (!puppet_spawned()) return std::nullopt;
    return game::actor_world_position(kPuppetPlayer);
}

// ---------------------------------------------------------------- horse
// While the sender rides, its own Moves carry the horse's world transform in
// Path.world (off::kMoveWorld: position, then rotation; caballo-coop.md §1.2) at ~36 Hz,
// whereas the horse itself reports only once a second. Derive a horse Move
// from every rider Move, with the same timestamp, so both copies interpolate
// in step and the rider stays in the saddle.
uint64_t g_horse_ridden_until = 0;

void ride_horse(const Bytes& rider_req, uint64_t now, uint64_t delay_ms) {
    if (!g_horse_spawned) return;
    Bytes h = rider_req;
    std::memcpy(h.data() + 0x00, &kPuppetHorse, 4);
    // The horse's world pose: Path.world on older builds; since game 3840 that is all zero
    // and the pose is worked out from the rider's world pose (+0x4C/+0x58) and seat offset
    // (+0x04/+0x10) instead (ride_math.h, caballo-4014.md).
    float pose[7];  // x y z, qx qy qz qw
    std::memcpy(pose, rider_req.data() + off::kMoveWorld, sizeof pose);
    static std::atomic<int> s_logged{0};
    // 0.5.120: on game 4090 Path.world is no longer all zero while riding but a small offset near the
    // map origin ((-0.86, 0.11, 0.66), MoustiKas<->YeaZy 12-17): taken as the horse's world position it
    // sent ~40 horse Moves a second to the map origin (each replaced by its last real one: the horse
    // copy stood still under a riding player). Only a real world position counts as the horse's pose.
    const bool path_world_zero = pose[0] == 0.0f && pose[1] == 0.0f && pose[2] == 0.0f;
    if (!path_world_zero && std::isfinite(pose[0]) && move_parent::near_origin(pose)) {
        static std::atomic<bool> s_small{false};
        if (!s_small.exchange(true)) {
            log::info("Puppet: the rider's Path.world is a small offset ({:.2f}, {:.2f}, {:.2f}), not the horse's "
                      "world position: the horse pose comes from the rider's seat",
                      pose[0], pose[1], pose[2]);
        }
    }
    if (path_world_zero || !std::isfinite(pose[0]) || move_parent::near_origin(pose)) {
        auto f = [&](size_t o) {
            float v;
            std::memcpy(&v, rider_req.data() + o, 4);
            return v;
        };
        const ride_math::Pose world{{f(0x4C), f(0x50), f(0x54)}, {f(0x58), f(0x5C), f(0x60), f(0x64)}};
        const ride_math::Pose seat{{f(0x04), f(0x08), f(0x0C)}, {f(0x10), f(0x14), f(0x18), f(0x1C)}};
        const auto hp = ride_math::horse_from_rider(world, seat);
        if (!hp) {
            if (s_logged.fetch_add(1) < 3) log::info("Puppet: horse pose from the rider refused (seat or rotation odd)");
            return;
        }
        if (s_logged.fetch_add(1) == 0) {
            log::info("Puppet: horse pose from the rider's seat (game 4014 path), seat {:.2f},{:.2f},{:.2f}", seat.p.x,
                      seat.p.y, seat.p.z);
        }
        const float out[7] = {hp->p.x, hp->p.y, hp->p.z, hp->q.x, hp->q.y, hp->q.z, hp->q.w};
        std::memcpy(pose, out, sizeof pose);
    }
    std::memcpy(h.data() + 0x04, pose, 12);      // horse position
    std::memcpy(h.data() + 0x10, pose + 3, 16);  // horse rotation
    std::memcpy(h.data() + 0x4C, pose, 12);      // Path.local = world, no parent
    std::memcpy(h.data() + 0x58, pose + 3, 16);
    const float one[3] = {1.0f, 1.0f, 1.0f};
    std::memcpy(h.data() + 0x68, one, sizeof one);
    std::memset(h.data() + off::kMoveParent, 0xFF, 8);
    std::memset(h.data() + off::kMoveWorld, 0, off::kMoveWorldLen);
    float hp[3];
    std::memcpy(hp, h.data() + 0x04, sizeof hp);
    if (!std::isfinite(hp[0]) || (hp[0] == 0.0f && hp[2] == 0.0f)) return;
    float ref[3];
    std::memcpy(ref, g_ref_pos, sizeof ref);  // keep the rider's reference position
    auto ack = move_ack(h);
    std::memcpy(g_ref_pos, ref, sizeof ref);
    if (!ack) return;
    enqueue_at(make_packet(off::kOpMoveActorAck, *ack), movement_due(now + delay_ms), /*movement=*/true);
    g_horse_ridden_until = now + 200;
}

// The horse copy's lower action layer (CC layer 1). An idle horse sends upper
// actions only, so the copy's lower layer kept its chart with nothing playing
// and the action-layer guard held the copy still for good (karna 11-29: 20
// horse actions in 6 min, none reached layer 1, 1,300+ skipped steps). The
// last lower record that came with an action, from the other player's horse
// or from our own, goes into the horse actions we deliver until the copy's
// lower layer plays something (off::kActionLowerBegin).
std::mutex g_horse_lower_mutex;
Bytes g_horse_lower;  // [kActionLowerBegin, kActionLowerEnd) of a StartAction with a lower action
// [0, kActionLowerEnd) of a horse StartAction with both layers, per source (horse_action_fill.h Source), and
// which one the copy starts from (0.5.131: a source the game refuses is given up). Under g_horse_lower_mutex.
Bytes g_horse_pairs[horse_fill::kSources];
horse_fill::PairPicker g_pair_picker;
bool g_horse_pair_loaded = false;  // the save file was read (under g_horse_lower_mutex)
std::atomic<int> g_horse_actions_logged{0}, g_own_horse_actions_logged{0};
std::atomic<uint64_t> g_horse_lower_filled{0}, g_horse_pair_filled{0};

static_assert(off::kActionLowerEnd == horse_fill::kRecordsLen && off::kActionLowerBegin == horse_fill::kLowerBegin &&
                  off::kActionLowerNew == horse_fill::kLowerNew,
              "horse_action_fill.h follows the StartAction records");

const char* pair_source_name(int src) {
    switch (src) {
        case horse_fill::kFromTheirHorse: return "learnt from their horse";
        case horse_fill::kSaved: return "saved by an earlier session";
        case horse_fill::kBuiltIn: return "built-in";
        case horse_fill::kFromOurHorse: return "learnt from our own horse";
        default: return "?";
    }
}

void set_pair_locked(int src, Bytes rec) {
    g_horse_pairs[src] = std::move(rec);
    g_pair_picker.set(src, !g_horse_pairs[src].empty());
}

std::wstring horse_pair_path() {
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe, n);
    const size_t slash = p.find_last_of(L"\\/");
    return (slash == std::wstring::npos ? std::wstring() : p.substr(0, slash + 1)) + L"cdmp_horse_action.bin";
}

uint32_t game_pe_stamp() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    return nt->FileHeader.TimeDateStamp;
}

// Under g_horse_lower_mutex: the built-in pair and the one saved by an earlier session, once.
void load_horse_pair_locked() {
    if (g_horse_pair_loaded) return;
    g_horse_pair_loaded = true;
    set_pair_locked(horse_fill::kBuiltIn,
                    Bytes(std::begin(horse_fill::kDefaultPair), std::end(horse_fill::kDefaultPair)));
    if (g_horse_lower.empty()) {
        g_horse_lower.assign(std::begin(horse_fill::kDefaultPair) + off::kActionLowerBegin,
                             std::end(horse_fill::kDefaultPair));
    }
    const char* saved = "none saved";
    HANDLE f = CreateFileW(horse_pair_path().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                           nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        Bytes data(horse_fill::kFileLen + 1);
        DWORD got = 0;
        const BOOL ok = ReadFile(f, data.data(), static_cast<DWORD>(data.size()), &got, nullptr);
        CloseHandle(f);
        data.resize(ok ? got : 0);
        if (auto rec = horse_fill::from_file(data, game_pe_stamp())) {
            // The same as the built-in one: nothing to add.
            if (!std::equal(rec->begin() + horse_fill::kKeyLen, rec->end(),
                            std::begin(horse_fill::kDefaultPair) + horse_fill::kKeyLen)) {
                set_pair_locked(horse_fill::kSaved, std::move(*rec));
            }
            saved = nullptr;
        } else {
            saved = "the saved one is not for this game build (or damaged)";
        }
    }
    const Bytes& s = g_horse_pairs[horse_fill::kSaved];
    log::info("Puppet: horse copy's whole horse actions: built-in (upper 0x{:08X}, lower 0x{:08X}){}; one from "
              "their horse comes first once it sends one, a refused one is given up",
              u32_at(g_horse_pairs[horse_fill::kBuiltIn], horse_fill::kUpperNew),
              u32_at(g_horse_pairs[horse_fill::kBuiltIn], off::kActionLowerNew),
              saved ? std::format(", {}", saved)
                    : s.empty() ? std::string(", the saved one is the same")
                                : std::format(", saved (upper 0x{:08X}, lower 0x{:08X}) tried first",
                                              u32_at(s, horse_fill::kUpperNew), u32_at(s, off::kActionLowerNew)));
}

void save_horse_pair(const Bytes& rec) {
    const auto data = horse_fill::to_file(game_pe_stamp(), rec.data());
    const std::wstring path = horse_pair_path();
    const std::wstring tmp = path + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD put = 0;
    const BOOL ok = WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &put, nullptr);
    CloseHandle(f);
    if (!ok || put != data.size() || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
    }
}

void log_horse_action(const Bytes& req, const char* whose, std::atomic<int>& logged) {
    if (req.size() != off::kActionSize) return;
    const int n = logged.fetch_add(1) + 1;
    if (n > 10) return;
    log::info("Puppet: {} action #{}: upper 0x{:08X}>0x{:08X} lower 0x{:08X}>0x{:08X}", whose, n, u32_at(req, 0x04),
              u32_at(req, 0x08), u32_at(req, off::kActionLowerNew - 4), u32_at(req, off::kActionLowerNew));
}

// theirs: from the other player's horse (the copy's own horse), else from ours.
void note_horse_lower(const Bytes& req, bool theirs) {
    if (req.size() != off::kActionSize || u32_at(req, off::kActionLowerNew) == 0) return;
    const char* from = theirs ? "the other player's horse" : "our own horse";
    const bool pair = horse_fill::is_pair(req.data(), req.size());
    bool first = false, first_pair = false, save = false;
    Bytes rec;
    {
        std::lock_guard lock(g_horse_lower_mutex);
        load_horse_pair_locked();
        static bool lower_logged = false;  // the built-in one may already be in g_horse_lower
        first = !lower_logged;
        lower_logged = true;
        g_horse_lower.assign(req.begin() + off::kActionLowerBegin, req.begin() + off::kActionLowerEnd);
        // Each horse's first one this session is kept (a horse's first actions are its idle start; later ones
        // may be a gallop). The first from their horse goes to the save file (it is the one the copy takes);
        // ours only while nothing is saved.
        const int src = theirs ? horse_fill::kFromTheirHorse : horse_fill::kFromOurHorse;
        if (pair && g_horse_pairs[src].empty()) {
            rec.assign(req.begin(), req.begin() + off::kActionLowerEnd);
            first_pair = true;
            save = theirs || g_horse_pairs[horse_fill::kSaved].empty();
            set_pair_locked(src, rec);
        }
    }
    if (first) {
        log::info("Puppet: horse lower-layer action 0x{:08X} learnt from {}", u32_at(req, off::kActionLowerNew),
                  from);
    }
    if (first_pair) {
        std::string hex;
        hex.reserve(rec.size() * 2);
        for (uint8_t b : rec) hex += std::format("{:02X}", b);
        log::info("Puppet: whole horse action (upper 0x{:08X}, lower 0x{:08X}) learnt from {}: {}",
                  u32_at(req, horse_fill::kUpperNew), u32_at(req, off::kActionLowerNew), from, hex);
    }
    if (save) save_horse_pair(rec);
}

// A horse action delivered to the copy: while the copy's layer 0 plays nothing (or this action loads it) it
// starts from a whole horse action (the first source the game has not refused); while only layer 1 is
// empty, the learnt lower action goes in.
void fill_horse_action(Bytes& req, bool first) {
    if (req.size() != off::kActionSize) return;
    const bool is_pair = horse_fill::is_pair(req.data(), req.size());
    const bool has_lower = u32_at(req, off::kActionLowerNew) != 0;
    const bool upper_playing = horse_diag_horse_upper_playing(2000);
    const bool lower_playing = horse_diag_horse_lower_playing(2000);
    const uint64_t now = GetTickCount64();
    const uint64_t queued = horse_diag_copy_queued();
    const uint64_t loading = horse_diag_copy_load_refused();
    Bytes pair, lower;
    int src = -1, given_up = -1;
    {
        std::lock_guard lock(g_horse_lower_mutex);
        load_horse_pair_locked();
        given_up = g_pair_picker.settle(now, queued, loading);
        src = g_pair_picker.pick();
        if (src >= 0) pair = g_horse_pairs[src];
        lower = g_horse_lower;
    }
    if (given_up >= 0) {
        log::warn("Puppet: the game did not take the horse copy's whole horse action ({}) {} times: {}",
                  pair_source_name(given_up), horse_fill::kMaxRefused,
                  src >= 0 ? std::format("it starts from the {} one now", pair_source_name(src))
                           : std::string("none left, it gets their own actions as they are"));
    }
    const auto fill =
        horse_fill::choose(is_pair, has_lower, first, upper_playing, lower_playing, !pair.empty(), !lower.empty());
    const uint32_t was_upper = u32_at(req, horse_fill::kUpperNew);
    if (fill == horse_fill::Fill::Pair) {
        horse_fill::apply_pair(req.data(), pair.data());
        {
            std::lock_guard lock(g_horse_lower_mutex);
            g_pair_picker.tried(src, now, queued, loading);
        }
        const uint64_t n = g_horse_pair_filled.fetch_add(1) + 1;
        if (n <= 5 || n % 50 == 0) {
            log::info("Puppet: horse copy's {}: it starts from the whole horse action (upper 0x{:08X}, lower "
                      "0x{:08X}, {}) instead of their one-layer action 0x{:08X} ({} so far, {} queued by the game)",
                      first ? "first action" : "layer 0 plays nothing", u32_at(req, horse_fill::kUpperNew),
                      u32_at(req, off::kActionLowerNew), pair_source_name(src), was_upper, n, queued);
        }
        return;
    }
    if (fill == horse_fill::Fill::Lower) {
        std::memcpy(req.data() + off::kActionLowerBegin, lower.data(), lower.size());
        const uint64_t n = g_horse_lower_filled.fetch_add(1) + 1;
        if (n <= 5 || n % 50 == 0) {
            log::info("Puppet: horse copy's lower layer is empty: action 0x{:08X} added to its action ({} so far)",
                      u32_at(req, off::kActionLowerNew), n);
        }
        return;
    }
    if (!is_pair && !has_lower && !lower_playing && lower.empty()) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true)) {
            log::info("Puppet: horse copy: no lower-layer action known yet (none from either horse, none saved); "
                      "it stands still until one comes");
        }
    }
}

void puppet_note_own_horse_action(const Bytes& req) {
    log_horse_action(req, "our horse", g_own_horse_actions_logged);
    note_horse_lower(req, false);
}

// The horse's own messages (unridden moves, actions, turns).
void horse_event(proto::EventKind kind, const Bytes& payload_in, uint64_t now, uint64_t delay_ms) {
    if (!g_horse_spawned) return;
    Bytes payload = payload_in;
    if (kind == proto::EventKind::StartAction) {
        log_horse_action(payload, "the other player's horse", g_horse_actions_logged);
        note_horse_lower(payload, true);
        bool first = false;
        {
            std::lock_guard lock(g_mutex);
            first = !g_horse_pending.empty();
        }
        fill_horse_action(payload, first);
    }
    Bytes load;
    uint64_t load_at = 0;
    {
        std::lock_guard lock(g_mutex);
        if (!g_horse_pending.empty()) {
            // Not loaded yet: only its first action loads it; the rest is moot.
            if (kind != proto::EventKind::StartAction) return;
            if (!game::find_actor(kPuppetPlayer)) return;  // the copy's player first
            load = std::move(g_horse_pending);
            g_horse_pending.clear();
            load_at = std::max(now, g_horse_not_before);
        }
    }
    if (!load.empty()) {
        float keep[3];
        std::memcpy(keep, g_ref_pos, sizeof keep);
        auto first = start_action_ack(payload);
        std::memcpy(g_ref_pos, keep, sizeof keep);
        if (!first) {
            std::lock_guard lock(g_mutex);
            g_horse_pending = std::move(load);  // wait for a usable one
            return;
        }
        // Same due time: the queue is stable, so the action lands right
        // behind the load (retried by the client until the horse exists).
        enqueue_at(std::move(load), load_at, /*movement=*/false, kTagHorseLoad);
        enqueue_at(make_packet(off::kOpStartActionAck, *first), load_at, /*movement=*/false, kTagHorseLoad);
        log::info("Puppet: horse load queued together with its first action ({} bytes)", payload.size());
        return;
    }
    uint16_t op = 0;
    std::optional<Bytes> ack;
    float ref[3];
    std::memcpy(ref, g_ref_pos, sizeof ref);  // the shift reference stays the rider's
    switch (kind) {
        case proto::EventKind::Move:
            // Ridden: its rare own Move repeats a timestamp we already used.
            if (now < g_horse_ridden_until) return;
            op = off::kOpMoveActorAck;
            ack = move_ack(payload);
            break;
        case proto::EventKind::StartAction:
            op = off::kOpStartActionAck;
            ack = start_action_ack(payload);
            break;
        case proto::EventKind::Rotate:
            op = off::kOpRotateActorAck;
            ack = rotate_ack(payload);
            break;
        default:
            return;
    }
    std::memcpy(g_ref_pos, ref, sizeof ref);
    if (ack) enqueue_at(make_packet(op, *ack), movement_due(now + delay_ms), /*movement=*/true);
}

// 0.5.52 ROOT FIX for the 0.5.45-0.5.51 crash run (B9E4CF, B9EB22, BA0775, 9E5C4D, 22794F2, 227978F,
// 2670DF1, 2279817...): the player copy was loaded with NO action. Its layer's playing action stayed null
// until the other player's next StartAction (seconds, or never while they stood still), and many game
// functions read it unchecked. Horse and enemy copies were already loaded together with their first
// action (caballo-coop.md 9.2). Now the other player's latest StartAction is kept even before their copy
// exists (puppet_event dropped them) and goes in right behind the load, at the spawn position, stamped
// with our clock; the sender also sends its current action again right after its character.
std::mutex g_pre_action_mutex;
struct PreAction {
    Bytes action;              // the other player's latest StartAction (their own keys)
    uint64_t ms = 0;
    Bytes walk;                // the latest walking one, see below
    uint64_t walk_ms = 0;
};
PreAction g_pre, g_pre2;       // the first and the second friend's, under the mutex
std::atomic<uint64_t> g_first_actions{0};

// 0.5.67: and their latest WALKING one (no parent, no riding id on any layer). Since 0.5.52 every ride-follow
// reload loaded the copy with their last action, which while they ride hangs on a horse we show no copy of
// (lower 0x89E58B60, upper 0xC6DDF6E0 ... not in kRideActions): the copy was at the map origin 4 s after
// 9 of 10 follow reloads (laurence + machiats 12-09 0.5.52-0.5.55, Black 12-11 0.5.65 on 4014; 0 of 10
// before 0.5.52). While they ride the copy loads with their last walking action instead.
bool action_rides(const Bytes& a) {
    const uint32_t parent = u32_at(a, off::kActionParent);
    return (parent != 0xFFFFFFFFu && parent != 0) || is_ride_action(u32_at(a, 0x04)) ||
           is_ride_action(u32_at(a, 0x08)) || is_ride_action(u32_at(a, off::kActionLowerNew));
}

void note_pre_action(const proto::GameEvent& ev, PreAction& pre = g_pre) {
    if (ev.kind != proto::EventKind::StartAction || ev.payload.size() != off::kActionSize) return;
    const uint32_t key = u32_at(ev.payload, 0);
    if (!keys::is_class(key, keys::kClassPlayer) || is_puppet_key(key)) return;
    const bool rides = action_rides(ev.payload);
    std::lock_guard lock(g_pre_action_mutex);
    pre.action = ev.payload;
    pre.ms = steady_ms();
    if (!rides && (u32_at(ev.payload, 0x08) != 0 || u32_at(ev.payload, off::kActionLowerNew) != 0)) {
        pre.walk = ev.payload;
        pre.walk_ms = pre.ms;
    }
}

// Right behind the copy's load: its first action. False when none is known (the guards stay the net).
bool queue_first_action(const proto::SpawnInfo& info, const float pos[3], uint64_t at) {
    Bytes act, walk;
    uint64_t seen = 0, walk_seen = 0;
    {
        std::lock_guard lock(g_pre_action_mutex);
        const PreAction& pre = t_friend2 ? g_pre2 : g_pre;
        act = pre.action;
        seen = pre.ms;
        walk = pre.walk;
        walk_seen = pre.walk_ms;
    }
    if (act.size() != off::kActionSize || u32_at(act, 0) != info.player_key) return false;
    // A riding action with no horse copy is what froze copies before (puppet_event leaves those out):
    // not as the first one either. Their last walking action stands in (0.5.67); with none, the guards
    // cover the wait for one.
    const bool following = !t_friend2 && g_ride_following.load(std::memory_order_relaxed);
    if (following || action_rides(act)) {
        static uint32_t told = 0;
        if (walk.size() == off::kActionSize && u32_at(walk, 0) == info.player_key) {
            if (told++ < 10) {
                log::info("Puppet: the other player rides (last action upper 0x{:08X} lower 0x{:08X}, parent "
                          "0x{:08X}{}): the copy loads with their last walking action instead (seen {} s ago)",
                          u32_at(act, 0x08), u32_at(act, off::kActionLowerNew), u32_at(act, off::kActionParent),
                          following ? ", ride follow on" : "", (steady_ms() - walk_seen) / 1000);
            }
            act = std::move(walk);
            seen = walk_seen;
        } else {
            if (told++ < 10) {
                log::info("Puppet: the other player's last action is a riding one and no walking one is known - "
                          "not used as the copy's first action");
            }
            return false;
        }
    }
    // Neither layer names an action: nothing to load with (the guards cover the wait).
    if (u32_at(act, 0x08) == 0 && u32_at(act, off::kActionLowerNew) == 0) {
        log::info("Puppet: the other player's last action names no action on either layer - not used");
        return false;
    }
    if (t_friend2) {
        for (size_t i = 4; i + 4 <= act.size(); ++i) {  // a copy in their game: here it would be themselves
            if (is_puppet_key(u32_at(act, i))) std::memset(act.data() + i, 0, 4);
        }
    }
    replace_u32(act, info.player_key, kPuppetPlayer);
    replace_u32(act, info.user_key, kPuppetUser);
    replace_u32(act, info.body_key, kPuppetBody);
    float keep[3];
    std::memcpy(keep, g_ref_pos, sizeof keep);
    auto ack = start_action_ack(act);
    std::memcpy(g_ref_pos, keep, sizeof keep);
    if (!ack) return false;
    if (kActionMoveData + kAck + move_parent::kEnd <= ack->size()) {
        std::memcpy(ack->data() + kActionMoveData + kAck + move_parent::kWorldPos, pos, 12);
        move_parent::flatten(*ack, kActionMoveData + kAck, pos);
    }
    std::optional<uint64_t> game_now = capture_game_clock_trusted() ? game::client_game_clock_ms() : std::nullopt;
    if (!game_now) {
        if (const uint64_t est = capture_game_clock_ms()) game_now = est;
    }
    constexpr size_t ts_at = off::kActionTs + kAck;
    if (game_now && ack->size() >= ts_at + 8) std::memcpy(ack->data() + ts_at, &*game_now, 8);
    // Same due time as the load: the queue is stable, so it lands right behind it.
    enqueue_at(make_packet(off::kOpStartActionAck, *ack), at, /*movement=*/false);
    const uint64_t n = g_first_actions.fetch_add(1) + 1;
    log::info("Puppet: the copy loads together with the other player's last action (upper 0x{:08X} lower 0x{:08X}, "
              "seen {} s ago){}",
              u32_at(act, 0x08), u32_at(act, off::kActionLowerNew), (steady_ms() - seen) / 1000, n > 1 ? std::format(" #{}", n) : "");
    return true;
}

void puppet_note_pre_action(const proto::GameEvent& ev) { note_pre_action(ev); }

void puppet_event(const proto::GameEvent& ev, int64_t ts_shift_ms, uint64_t delay_ms) {
    note_pre_action(ev);
    if (!puppet_spawned() || ev.payload.size() > proto::kMaxEventPayload) return;
    if (g_copy_hooked && steady_ms() - g_rope_seen_ms > kRopeWatchdogMs) {
        enqueue_at(rope_release(), steady_ms() + delay_ms, /*movement=*/true);
        g_copy_hooked = false;
        if (g_hooks_released++ < 50) log::info("Puppet: no rope action from the other player for 5 s: rope let go");
    }
    const uint32_t src = g_src_player_key;
    Bytes payload = ev.payload;
    // Moves arrive without their unused trailing history (local_capture emit).
    if (ev.kind == proto::EventKind::Move && payload.size() == off::kMoveHead) payload.resize(off::kMoveReqSize, 0);
    // The actor key leads every payload, after a fragment marker byte in
    // OtherEquipItemAck.
    const size_t key_at = ev.kind == proto::EventKind::Equip   ? 1
                          : ev.kind == proto::EventKind::Relay ? 2
                                                               : 0;
    if (payload.size() < key_at + 4) return;
    const uint32_t key = u32_at(payload, key_at);
    const uint32_t src_horse = g_src_horse_key;
    const bool is_horse = src_horse && key == src_horse;
    if (key != src && !is_horse) return;
    replace_u32(payload, src, kPuppetPlayer);
    if (src_horse) replace_u32(payload, src_horse, kPuppetHorse);
    if (const uint32_t user = g_src_user_key) {
        // The user key is often 0x90100000, whose bytes "00 00 10 90" also turn
        // up by chance inside other fields (a ReviveAck's "02 00 00 00 10 90 ..."
        // became 0xF0010002): in relayed server messages, only at 4-byte
        // aligned field offsets.
        if (ev.kind == proto::EventKind::Relay) {
            for (size_t i = 2; i + 4 <= payload.size(); i += 4) {
                if (u32_at(payload, i) == user) std::memcpy(payload.data() + i, &kPuppetUser, 4);
            }
        } else {
            replace_u32(payload, user, kPuppetUser);
        }
    }
    g_ts_shift = ts_shift_ms;
    const uint64_t now = steady_ms();
    // How long Moves wait before going in (see kHoldMs); actions: see action_hold_for.
    const uint64_t move_hold = move_hold_for(delay_ms);
    if (!g_action_hold) g_action_hold = delay_ms;

    if (is_horse) {
        horse_event(ev.kind, payload, now, move_hold);
        return;
    }

    if (ev.kind != proto::EventKind::Move && ev.kind != proto::EventKind::StartAction) {
        std::string one = std::format("{}: kind {} {} B", now % 100000, static_cast<int>(ev.kind), payload.size());
        if (ev.kind == proto::EventKind::Relay && payload.size() >= 2) {
            one += std::format(" op {}", static_cast<int>(payload[0] | (payload[1] << 8)));
        } else if (ev.kind == proto::EventKind::Rotate && payload.size() == 176) {
            one += std::format(" parent 0x{:08X}", u32_at(payload, 0x54));
        }
        std::lock_guard lock(g_recent_actions_mutex);
        g_recent_events.push_back(std::move(one));
        if (g_recent_events.size() > 12) g_recent_events.pop_front();
    }
    uint16_t ack_op = 0;
    std::optional<Bytes> ack;
    switch (ev.kind) {
        case proto::EventKind::Move: {
            if (payload.size() != off::kMoveReqSize) return;
            bool rebuilt_move = false;
            // The parent as the sender sent it: riding / carried decisions below
            // and in StartAction use it, whatever the copy gets.
            const uint32_t raw_parent = u32_at(payload, off::kMoveParent);
            if (raw_parent == 0xFFFFFFFFu) {
                g_last_free_move = payload;
            } else if (!(raw_parent == kPuppetHorse && g_horse_enabled && horse_copy_present())) {
                rebuilt_move = true;
                // Riding (or carried) with no horse copy here: flattened riding Moves
                // still froze the copy (TS+0x3DC 1) at the map origin after every
                // reload (nasooor141 + 67uli 12-04, 0.5.15: frozen again 20 s after
                // each reload with only Moves going in). The rest of a riding Move
                // (method, speed, the bytes after Path.local) is riding state. So the
                // copy gets their last walking Move moved to where they are now.
                rebuild_riding_move(payload);
                if (g_ride_follow.load(std::memory_order_relaxed)) {
                    // Ride follow: no Move goes to the copy while they ride unshown.
                    float p[3];
                    bool have = false;
                    if (u32_at(payload, off::kMoveParent) == 0xFFFFFFFFu) {
                        std::memcpy(p, payload.data() + 0x04, sizeof p);
                        have = !move_parent::near_origin(p);
                    }
                    if (!have && g_remote_world_ms && GetTickCount64() - g_remote_world_ms < kRemoteWorldFreshMs &&
                        !move_parent::near_origin(g_remote_world.data())) {
                        std::memcpy(p, g_remote_world.data(), sizeof p);
                        have = true;
                    }
                    if (have) {
                        note_follow_pos(p, now);
                        // the jump check after they dismount compares with their real place
                        g_last_move = payload;
                        g_last_move_ms = now;
                        std::memcpy(&g_last_move_ts, payload.data() + off::kMoveTs, 8);
                        std::memcpy(g_last_move_pos, p, sizeof g_last_move_pos);
                    }
                    g_gap_ref_stale = true;
                    g_move_parent = raw_parent;
                    g_move_parent_ms = now;
                    note_sender_mount(raw_parent, now);
                    g_follow_free_moves = 0;
                    g_follow_exit = false;
                    if (!g_ride_following.exchange(true)) {
                        g_follow_origin_streak = 0;
                        g_follow_judge = false;
                        g_follow_stay_told = false;
                        log::info("Puppet: ride follow: the other player rides 0x{:08X} and there is no horse copy: "
                                  "their copy gets no Moves while they ride (they froze it at the map origin); it is "
                                  "loaded again at their place when it falls {:.0f} m behind or is at the map origin, at most "
                                  "every {} s ({} riding Moves held so far)",
                                  raw_parent, kFollowDist, kFollowEveryMs / 1000, g_follow_held);
                    }
                    ++g_follow_held;
                    return;
                }
            }
            // An unparented Move at the map origin is a horse-relative position with the
            // parent already cleared (it comes once as they mount: KeksSkywalker + Ash
            // 12-05 21:59:01 / 22:00:03, (1.76, 4.83, 1.19) = their Rotate's relative
            // position). 0.5.34 took it as a "jump" target and spawned the copy at the
            // origin; Ash's game ended 20 s later. Never a real place: dropped.
            if (u32_at(payload, off::kMoveParent) == 0xFFFFFFFFu) {
                float p0[3];
                std::memcpy(p0, payload.data() + 0x04, sizeof p0);
                if (move_parent::near_origin(p0)) {
                    if (g_origin_moves_dropped++ < 10) {
                        log::info("Puppet: their Move at the map origin ({:.2f}, {:.2f}, {:.2f}) left out (a relative "
                                  "position without its parent)",
                                  p0[0], p0[1], p0[2]);
                    }
                    return;
                }
            }
            if (raw_parent == 0xFFFFFFFFu && g_ride_following.load(std::memory_order_relaxed)) {
                // Walking Moves while following: held. After kFollowExitMoves in a row they are
                // off the horse: watch_ride_follow loads the copy where they stand, then Moves go in.
                float p[3];
                std::memcpy(p, payload.data() + 0x04, sizeof p);
                g_last_move = payload;
                g_last_move_ms = now;
                std::memcpy(&g_last_move_ts, payload.data() + off::kMoveTs, 8);
                std::memcpy(g_last_move_pos, p, sizeof g_last_move_pos);
                g_move_parent = raw_parent;
                g_move_parent_ms = now;
                g_gap_ref_stale = true;
                note_follow_pos(p, now);
                if (++g_follow_free_moves >= kFollowExitMoves && !g_follow_exit.load()) {
                    AcquireSRWLockExclusive(&g_follow_lock);
                    std::memcpy(g_follow_exit_pos, p, sizeof g_follow_exit_pos);
                    ReleaseSRWLockExclusive(&g_follow_lock);
                    g_follow_exit = true;
                }
                return;
            }
            fill_gap_before(payload, move_hold);
            // A Move that puts the copy far away faster than anything moves (mounting a
            // horse 19 m off, fast travel, a relative position read as a world one) froze
            // it (TS+0x3DC 1) at the map origin within a second (Henzel 12-05 03:07:13:
            // 19 m in 60 ms, then frozen). Such a jump is a reload at their new place
            // instead, like the stuck watch does after the freeze.
            bool jump_reload = false;
            if (g_last_move.size() == off::kMoveReqSize && u32_at(payload, off::kMoveParent) == 0xFFFFFFFFu &&
                u32_at(g_last_move, off::kMoveParent) == 0xFFFFFFFFu) {
                float a[3], b[3];
                std::memcpy(a, g_last_move.data() + 0x04, sizeof a);
                std::memcpy(b, payload.data() + 0x04, sizeof b);
                uint64_t ts_new = 0;
                std::memcpy(&ts_new, payload.data() + off::kMoveTs, 8);
                const float dx = b[0] - a[0], dz = b[2] - a[2];
                const float dist = std::sqrt(dx * dx + dz * dz);
                const uint64_t dt = ts_new > g_last_move_ts ? ts_new - g_last_move_ts : 0;
                const bool is_jump =
                    dist > kGapMaxJump && (dt == 0 || dist * 1000.0f / static_cast<float>(dt) > kImpossibleSpeed);
                const bool state_fresh = g_remote_world_ms && GetTickCount64() - g_remote_world_ms < kRemoteWorldFreshMs;
                const float held_was[3] = {g_jump_track.held_pos[0], g_jump_track.held_pos[1], g_jump_track.held_pos[2]};
                switch (g_jump_track.push(is_jump, b, state_fresh ? g_remote_world.data() : nullptr, now)) {
                    case jump_confirm::Verdict::Hold:
                        // Not applied, not their last Move: the next one is judged from their last real place.
                        if (g_jump_held++ < 20) {
                            log::info("Puppet: their Move jumps {:.1f} m in {} ms to ({:.0f}, {:.0f}) but their state "
                                      "position is {:.0f} m from there; held until a second Move or their state "
                                      "confirms it",
                                      dist, dt, b[0], b[2],
                                      state_fresh ? jump_confirm::flat_dist(b, g_remote_world.data()) : -1.0f);
                        }
                        return;
                    case jump_confirm::Verdict::Stray:
                        if (g_jump_strays++ < 20) {
                            log::info("Puppet: the held far Move at ({:.0f}, {:.0f}) was a stray (their next Move is "
                                      "{:.1f} m from their last place): left out, the copy stays [{} strays]",
                                      held_was[0], held_was[2], dist, g_jump_strays);
                        }
                        break;
                    case jump_confirm::Verdict::Take: {
                        static uint64_t last_jump_reload = 0;
                        if (now - last_jump_reload >= 5000) {
                            last_jump_reload = now;
                            jump_reload = true;
                            if (g_jump_reloads++ < 20) {
                                log::info("Puppet: their Move jumps {:.1f} m in {} ms ({}); the copy is loaded again "
                                          "at their new place instead (a jump like that froze it)",
                                          dist, dt, g_jump_track.why);
                            }
                        }
                        break;
                    }
                    case jump_confirm::Verdict::Normal: break;
                }
            }
            g_last_move = payload;
            g_last_move_ms = now;
            std::memcpy(&g_last_move_ts, payload.data() + off::kMoveTs, 8);
            std::memcpy(g_last_move_pos, payload.data() + 0x04, sizeof g_last_move_pos);
            {
                MoveNote mn{now, g_last_move_ts, {g_last_move_pos[0], g_last_move_pos[1], g_last_move_pos[2]},
                            rebuilt_move && u32_at(payload, off::kMoveParent) == 0xFFFFFFFFu};
                std::lock_guard lock(g_recent_actions_mutex);
                g_recent_moves.push_back(mn);
                if (g_recent_moves.size() > 120) g_recent_moves.pop_front();
            }
            g_move_parent = raw_parent;
            g_move_parent_ms = now;
            note_sender_mount(raw_parent, now);
            if (jump_reload) {
                AcquireSRWLockExclusive(&g_reload_at_lock);
                g_reload_at = {g_last_move_pos[0], g_last_move_pos[1], g_last_move_pos[2]};
                g_reload_at_ms = GetTickCount64();
                ReleaseSRWLockExclusive(&g_reload_at_lock);
                g_reload_request = true;  // respawned at that Move's place (puppet_take_reload_at)
                return;
            }
            ack_op = off::kOpMoveActorAck;
            ack = move_ack(payload);
            if (raw_parent == kPuppetHorse) ride_horse(payload, now, move_hold);
            {
                // Dismounted (parent back to none for a few Moves): unless our
                // copy really rides our copy of the horse, reload it. Only the
                // sender's horse counts: other parents (a pulled tree, a carried
                // animal, a boat) caused reload loops in live test 4.
                const uint32_t parent = raw_parent;
                const uint32_t horse = g_sender_horse;
                const bool riding = horse && (parent == kPuppetHorse || parent == horse);
                if (riding) {
                    g_sender_riding = true;
                    g_unmounted_moves = 0;
                } else if (g_sender_riding && ++g_unmounted_moves >= 5) {
                    g_sender_riding = false;
                    // No horse copy: its riding actions were left out, the copy
                    // never mounted and has nothing to undo.
                    if (!g_horse_enabled) break;
                    // Our horse copy may have been queued but not created by the
                    // game (live tests): look it up before trusting it.
                    bool keep = false;
                    {
                        std::lock_guard lock(g_mutex);
                        keep = g_horse_spawned && g_horse_pending.empty() && game::find_actor(kPuppetHorse);
                        g_keep_horse = keep;
                    }
                    g_reload_request = true;
                    log::info("Puppet: the sender dismounted; reloading the {} (no rider link)",
                              keep ? "rider, the horse stays" : "copy");
                }
            }
            break;
        }

        case proto::EventKind::StartAction:
            // Mounting, riding and dismounting are actions relative to the sender's
            // horse. With no horse copy here they put our copy in the ride method
            // on a horse that does not exist: frozen (TS+0x3DC 1) at the map origin,
            // reloaded every 20 s for the whole ride (machiats 12-04 23:53, 0.5.10,
            // the moment laurence mounted). Left out, the copy follows their real
            // position (flattened Moves) in its last pose.
            // 0.5.13 logs: laurence has two horses (0xB0100003, 0xB0100005) and rode
            // the second one, and other mounts/carriers (0xB0100F10, 0xB0101D79)
            // froze the copy the same way. So: any action attached to what their
            // Moves are attached to right now, unless it is our horse copy.
            if (payload.size() == off::kActionSize) {
                const uint32_t parent = u32_at(payload, off::kActionParent);
                const uint32_t horse = g_sender_horse;
                const bool ours = parent == kPuppetHorse && g_horse_enabled && horse_copy_present();
                // Any other actor of the sender's world as parent: we have no copy of it.
                // A horse summoned after a fast travel is new: its first riding actions
                // came before any Move named it, went in flattened and froze the copy
                // (TS+0x3DC 1) at the map origin 0.4 s later (nasooor141 + 67ULI 12-05
                // 21:29:33, parent 0xB0100298; saqri 20:21:23, 0xB010014A; 12 of 90
                // frozen reports had such an action among the last 3).
                const bool foreign = parent != 0xFFFFFFFFu && parent != 0 && !is_puppet_key(parent);
                if (foreign) note_sender_mount(parent, now);
                const bool riding = parent == kPuppetHorse || (horse && parent == horse) || is_sender_mount(parent, now) ||
                                    foreign;
                const bool carried = parent != 0xFFFFFFFFu && parent != 0 && parent == g_move_parent &&
                                     now - g_move_parent_ms < kMoveParentFreshMs;
                // Mounting and dismounting are not parented: they TARGET the horse
                // (0.5.15 logs: lower 0x9019B16F / 0x00D286FD, target 0xB0100002,
                // parent none) and froze the copy the moment the sender mounted.
                const uint32_t target = u32_at(payload, off::kActionTarget);
                const bool horse_copy = g_horse_enabled && horse_copy_present();
                const bool on_horse = (target == kPuppetHorse && !horse_copy) || (horse && target == horse && !horse_copy) ||
                                      is_sender_mount(target, now);
                // 0.5.17 (sungwoo 12-04 02:41): still frozen at the origin 4 s after
                // mounting with the riding Moves rebuilt, the mount action dropped and
                // no parented Rotate: the rider's own actions have NO parent (riding
                // animations), and played on a copy with no horse they freeze it too.
                // While their Moves hang on something we have no copy of, none go in.
                const bool moves_on_other = sender_rides_unshown(now);
                // The riding actions themselves (our own horse plays 0x26107D3C too): with
                // no horse copy they freeze the copy whatever their parent says. 71 of 97
                // frozen reports in the live logs (to 12-05 12:02) had one of them among
                // the last 3 actions that went in, mostly with parent none (Kronic 12:02:19
                // mid-gallop, saqri 20:21:35); 0 of the stuck-but-not-frozen ones did.
                // 0.5.156: one of the two, 0x26107D3C, is plain standing still: out only around a mount (stand_gate.h).
                if ((!ours && (riding || carried || moves_on_other)) || on_horse) g_stand.note_mount(now);
                bool ride_action = !horse_copy && names_id(payload, stand_gate::kRideVehicle);
                if (!ride_action && !horse_copy && !on_horse && !riding && !carried && !moves_on_other &&
                    names_id(payload, stand_gate::kWaitDefault)) {
                    ride_action = !g_stand.let(now);
                    if (!ride_action && (g_stand.let_in() == 1 || g_stand.let_in() % 500 == 0)) {
                        log::info("Puppet: {} of their standing actions went to the copy (left out before 0.5.156)",
                                  g_stand.let_in());
                    }
                }
                if (ride_action && g_ride_id_drops++ < 10) {
                    log::info("Puppet: their riding action ({:08X}>{:08X} lower {:08X}) left out (no horse copy here)",
                              u32_at(payload, 0x04), u32_at(payload, 0x08), u32_at(payload, off::kActionLowerNew));
                }
                if ((!ours && (riding || carried || moves_on_other || ride_action)) || on_horse) {
                    static uint32_t foreign_logged = 0;
                    if (foreign && parent != g_move_parent && foreign_logged < 10) {
                        ++foreign_logged;
                        log::info("Puppet: their action hangs on 0x{:08X}, which no Move named yet (a new horse?): "
                                  "left out", parent);
                    }
                    if (g_ride_actions_dropped++ == 0) {
                        log::info("Puppet: the other player rides or is carried (parent 0x{:08X}, target 0x{:08X}); "
                                  "their actions on it are left out (it is not here), their character moves at "
                                  "their real position",
                                  parent, target);
                    }
                    return;
                }
            }
            // A StartAction right after a filled climb-up that still carries the
            // frozen start position: move it to where the sender ended up.
            if (payload.size() == off::kActionSize && g_recent_gap.valid) {
                if (now - g_recent_gap.detected_ms <= 300) {
                    for (size_t at : {size_t{0x8E}, size_t{0xD6}}) {
                        float v[3];
                        std::memcpy(v, payload.data() + at, sizeof v);
                        const float ex = v[0] - g_recent_gap.start[0], ey = v[1] - g_recent_gap.start[1],
                                    ez = v[2] - g_recent_gap.start[2];
                        if (ex * ex + ey * ey + ez * ez < 4.0f) {
                            std::memcpy(payload.data() + at, g_recent_gap.end, sizeof g_recent_gap.end);
                        }
                    }
                } else {
                    g_recent_gap.valid = false;
                }
            }
            ack_op = off::kOpStartActionAck;
            ack = start_action_ack(payload);
            if (payload.size() == off::kActionSize) {
                std::string one = std::format("{}: 0x{:08X}>0x{:08X} lower 0x{:08X} parent 0x{:08X} key 0x{:08X} "
                                              "target 0x{:08X}{}",
                                              now % 100000, u32_at(payload, 0x04), u32_at(payload, 0x08),
                                              u32_at(payload, off::kActionLowerNew), u32_at(payload, off::kActionParent),
                                              u32_at(payload, off::kActionKey), u32_at(payload, off::kActionTarget),
                                              ack ? "" : " (dropped)");
                std::lock_guard lock(g_recent_actions_mutex);
                g_recent_actions.push_back(std::move(one));
                if (g_recent_actions.size() > kRecentActions) g_recent_actions.pop_front();
            }
            break;

        case proto::EventKind::Rotate:
            // Riding (or carried) with no horse copy here: a RotateActor's +0x14 is
            // then RELATIVE to the parent (+0x54), so with the parent cleared it put
            // the copy at about (0, 1.7, 0.5), the map origin, where the game froze
            // it (TS+0x3DC 1): Player + gaeChunsick 12-04 on 0.5.16, frozen 20 s
            // after mounting although the riding Moves were rebuilt and the riding
            // actions dropped. The rebuilt Moves carry their position and facing.
            if (payload.size() == 176) {
                const uint32_t rp = u32_at(payload, 0x54);
                if (rp != 0xFFFFFFFFu && rp != 0 && !(rp == kPuppetHorse && g_horse_enabled && horse_copy_present())) {
                    note_sender_mount(rp, now);
                    if (g_ride_rotates_dropped++ == 0) {
                        float v[3];
                        std::memcpy(v, payload.data() + 0x14, sizeof v);
                        log::info("Puppet: the other player rides or is carried (0x{:08X}): their rotations are left "
                                  "out (position in them is relative: ({:.2f}, {:.2f}, {:.2f}))",
                                  rp, v[0], v[1], v[2]);
                    }
                    return;
                }
            }
            // During a Move gap (climbing...), RotateActorReq keeps sending the
            // frozen grab position at +0x14; applied to the puppet it would drag
            // it back to the wall's base between synthesised moves. Use the
            // latest Move position instead (only when that field actually holds
            // a nearby position).
            if (payload.size() == 176 && now - g_last_move_ms >= kMoveSilenceMs &&
                std::isfinite(g_last_move_pos[0])) {
                float v[3];
                std::memcpy(v, payload.data() + 0x14, sizeof v);
                const float dx = v[0] - g_last_move_pos[0], dz = v[2] - g_last_move_pos[2];
                if (dx * dx + dz * dz < 30.0f * 30.0f) {
                    std::memcpy(payload.data() + 0x14, g_last_move_pos, sizeof g_last_move_pos);
                }
            }
            ack_op = off::kOpRotateActorAck;
            ack = rotate_ack(payload);
            break;

        case proto::EventKind::Equip:
            // OtherEquipItemAck: 04 | key | serial | n x {u32 item, u16 slot}.
            if (!g_equip_enabled || !EquipState::plausible(payload.data(), payload.size())) return;
            if (payload.size() == 15 && u32_at(payload, 9) == 0) {
                // A single removal: the MMO sent OtherUnequipItemAck for that.
                const uint16_t slot = static_cast<uint16_t>(payload[13] | (payload[14] << 8));
                enqueue_at(make_packet(off::kOpOtherUnequipItemAck,
                                       unequip_payload(kPuppetPlayer, slot, next_equip_serial(u32_at(payload, 5)))),
                           now + delay_ms, /*movement=*/false);
                g_equip_check_at = now + delay_ms + 1500;
                log::info("Puppet: equipment removed (slot {})", slot);
                return;
            }
            {
                const uint32_t serial = next_equip_serial(u32_at(payload, 5));
                std::memcpy(payload.data() + 5, &serial, 4);
            }
            // Not movement: a menu pause longer than the stale limit must not drop it.
            enqueue_at(make_packet(off::kOpOtherEquipItemAck, payload), now + delay_ms, /*movement=*/false);
            g_equip_check_at = now + delay_ms + 1500;
            log::info("Puppet: equipment change ({} slot(s))", (payload.size() - 9) / 6);
            return;

        case proto::EventKind::Relay: {
            // u16 opcode + a message the sender's server sent about the sender.
            uint16_t op = 0;
            std::memcpy(&op, payload.data(), 2);
            const off::RelayedAck* rule = nullptr;
            for (const auto& r : off::kRelayedAcks) {
                if (r.op == op) rule = &r;
            }
            if (!rule) return;
            if (!rule->reliable && !off::kRelayStateAcks) {
                // A 0.5.36 sender still sends them; they froze the copy (kRelayStateAcks).
                static uint32_t skipped = 0;
                if (skipped++ % 500 == 0) {
                    log::info("Puppet: relayed state message {} left out ({} so far; an older sender)", op, skipped);
                }
                return;
            }
            Bytes body(payload.begin() + 2, payload.end());
            if (rule->size ? body.size() != rule->size : body.size() > 64) return;
            // Secondary key fields (who caused it) name actors of the sender's
            // world, unknown or different here: make them the copy itself.
            for (uint16_t at : rule->other) {
                if (!at || at + 4 > body.size()) continue;
                uint32_t v;
                std::memcpy(&v, body.data() + at, 4);
                if (is_actor_key(v) && !is_puppet_key(v)) std::memcpy(body.data() + at, &kPuppetPlayer, 4);
            }
            bool foreign = false;
            if (rule->fields_known) {
                // Only the key fields: the rest is data that may look like a key.
                foreign = !is_puppet_key(u32_at(body, 0));
                for (uint16_t at : rule->none) {
                    if (at && at + 4 <= body.size() && is_actor_key(u32_at(body, at))) foreign = true;
                }
            } else {
                foreign = has_foreign_key(body);
            }
            if (foreign) {
                if (g_relays_dropped++ % 50 == 0) {
                    log::info("Puppet: relayed opcode {} names another actor of the sender's world; "
                              "dropped ({} so far)",
                              op, g_relays_dropped);
                }
                return;
            }
            if (op == off::kOpRemoteCatchResultAck) {
                if (!hook_tree_here(body)) return;
                // Still on the last tree (its release was missed): let go first.
                if (g_copy_hooked) enqueue_at(rope_release(), now + delay_ms, /*movement=*/true);
                g_copy_hooked = true;
                g_hook_slot = body[4];
                g_rope_seen_ms = now;
                if (g_rope_probes < 20) g_rope_probe_at = now + delay_ms + 1500;
            }
            enqueue_at(make_packet(op, body), now + delay_ms, /*movement=*/true);
            return;
        }

        case proto::EventKind::Docking:
            // Resolved against the action the puppet is playing, which was
            // queued before with the same delay.
            if (payload.size() != off::kDockingAckSize) return;
            if (sender_rides_unshown(now)) return;  // their actions are held back too
            enqueue_at(make_packet(off::kOpChangeDockingSocketByFrameEventAck, payload),
                       action_due(now + g_action_hold), /*movement=*/true);
            return;

        case proto::EventKind::WallUp: {
            // Must arrive just before the climb-up StartAction it belongs to.
            constexpr uint64_t kLead = 40;
            if (auto w = wallup_ack(payload)) {
                enqueue_at(make_packet(off::kOpUpdateWallUpDataAck, *w),
                           action_due(now + (g_action_hold > kLead ? g_action_hold - kLead : 0)), /*movement=*/true);
                g_events.fetch_add(1);
            }
            return;
        }
    }
    if (!ack) {
        // 0.5.81: a Move of the right size whose numbers failed the checks (not finite / off the map / not a
        // rotation) was logged as "unexpected size 238" - misleading in every report that had it.
        if (ev.kind == proto::EventKind::Move && ev.payload.size() == off::kMoveHead) {
            static int bad_moves = 0;
            if (bad_moves++ < 5) {
                float p[3] = {}, q[4] = {};
                std::memcpy(p, ev.payload.data() + 0x04, sizeof p);
                std::memcpy(q, ev.payload.data() + 0x10, sizeof q);
                log::info("Puppet: their Move failed the position/rotation checks ({:.1f}, {:.1f}, {:.1f} | "
                          "{:.2f} {:.2f} {:.2f} {:.2f}); dropped ({} so far)",
                          p[0], p[1], p[2], q[0], q[1], q[2], q[3], bad_moves);
            }
            return;
        }
        log::warn("Puppet: event kind {} ({} bytes) failed its size or content checks; dropped",
                  static_cast<int>(ev.kind), ev.payload.size());
        return;
    }
    if (ev.kind == proto::EventKind::Move) {
        enqueue_at(make_packet(ack_op, *ack), movement_due(now + move_hold), /*movement=*/true);
    } else {
        g_action_hold = action_hold_for(*ack, ev.kind == proto::EventKind::StartAction ? off::kActionTs + kAck : 0x9C, delay_ms);
        const uint64_t due = action_due(now + g_action_hold);
        if (ev.kind == proto::EventKind::StartAction && !is_horse && g_copy_hooked && payload.size() >= 12) {
            const uint32_t next = u32_at(payload, 8);
            if (next) {
                g_copy_pulling = std::find(std::begin(kRopePullActions), std::end(kRopePullActions), next) !=
                                 std::end(kRopePullActions);
            }
            if (next && is_rope_action(next)) {
                g_rope_seen_ms = now;
            } else if (next) {
                // The sender is off the rope: the copy too, with that action.
                enqueue_at(rope_release(), due, /*movement=*/true);
                g_copy_hooked = false;
                if (g_hooks_released++ < 50) {
                    log::info("Puppet: the other player let go of the rope (action 0x{:08X})", next);
                }
            }
        }
        enqueue_at(make_packet(ack_op, *ack), due, /*movement=*/true);
    }
    if (g_events.fetch_add(1) % 500 == 0) {
        log::info("Puppet: {} events replayed (ts shift {} ms, delay {} ms)", g_events.load(),
                  ts_shift_ms, delay_ms);
    }
}

// ---------------------------------------------------------------- the second friend (rooms of three)
// A smaller version of the above for the other friend in a room of three: load, Moves, actions, turns, wall climbs
// and gear. No horse, no rope and no gap filling; while they ride, or after any jump, their copy is loaded again
// where they are (friend2_rules.h). Session thread only, except the atomics.
struct Friend2 {
    uint32_t player = 0, user = 0;   // their own keys
    friend2::MoveFilter moves;
    std::vector<uint32_t> mounts;    // what their Moves and actions hung on lately, newest last
    uint64_t action_hold = 0;
    uint64_t move_due = 0, action_due = 0;  // each kind goes in in the order it came
    uint64_t events = 0, held_back = 0;

    void note_mount(uint32_t key) {
        std::erase(mounts, key);
        if (mounts.size() >= 8) mounts.erase(mounts.begin());
        mounts.push_back(key);
    }
    bool is_mount(uint32_t key) const { return std::find(mounts.begin(), mounts.end(), key) != mounts.end(); }
};
Friend2 g_f2;
std::atomic<bool> g_f2_spawned{false};

// The builders keep the sender's place and clock shift in globals: theirs, for as long as this lives.
struct Friend2Scope {
    float ref[3];
    int64_t shift;
    std::array<float, 3> last{};
    bool had_last = false;
    Friend2Scope() {
        static_assert(sizeof ref == sizeof g_ref_pos);
        std::memcpy(ref, g_ref_pos, sizeof ref);
        shift = g_ts_shift;
        std::memcpy(g_ref_pos, own_ref, sizeof own_ref);
        for (const uint32_t k : {kPuppetPlayer, kPuppetBody}) swap_last(k);
        t_friend2 = true;
    }
    ~Friend2Scope() {
        t_friend2 = false;
        std::memcpy(own_ref, g_ref_pos, sizeof own_ref);
        std::memcpy(g_ref_pos, ref, sizeof ref);
        g_ts_shift = shift;
        for (const uint32_t k : {kPuppetPlayer, kPuppetBody}) swap_last(k);
    }
    Friend2Scope(const Friend2Scope&) = delete;
    Friend2Scope& operator=(const Friend2Scope&) = delete;

private:
    static inline float own_ref[3] = {NAN, NAN, NAN};
    // g_last_world has their places under the second copy's keys between scopes.
    static void swap_last(uint32_t key) {
        const uint32_t theirs = key == kPuppetPlayer ? twin_copy::kPlayer2 : twin_copy::kBody2;
        auto a = g_last_world.extract(key), b = g_last_world.extract(theirs);
        if (a) a.key() = theirs, g_last_world.insert(std::move(a));
        if (b) b.key() = key, g_last_world.insert(std::move(b));
    }
};

bool puppet2_spawned() { return g_f2_spawned.load(); }

bool puppet2_spawn(const proto::SpawnInfo& info) {
    if (g_f2_spawned.load() || g_twin.load(std::memory_order_relaxed)) return false;
    Friend2Scope scope;
    Bytes user, body;
    float pos[3];
    if (!make_load(info, user, body, pos)) return false;
    // Their own character number: the game keeps one equipment list per number.
    int numbers = 0;
    user = twin_copy::load(std::move(user), pos, 0.0f, &numbers);
    body = twin_copy::load(std::move(body), pos, 0.0f);
    if (numbers < 2) {
        log::warn("Friend 2: the character number did not go in ({} places); not loaded", numbers);
        return false;
    }
    g_f2.player = info.player_key;
    g_f2.user = info.user_key;
    const bool rides = g_f2.moves.riding();
    g_f2.moves = {};
    if (rides) g_f2.moves.set_riding();  // loaded again on the way: still no Moves of theirs until they are off
    g_f2.action_hold = 0;
    if (info.horse_key) g_f2.note_mount(info.horse_key);
    const uint64_t now = steady_ms();
    gate_load_queued(1, now);
    enqueue_one(make_packet(off::kOpActorLoadDataAck, user), now, /*movement=*/false, kTagCopyLoad[1]);
    enqueue_one(make_packet(off::kOpActorLoadDataAck, body), now, /*movement=*/false, kTagCopyLoad[1]);
    g_f2_spawned = true;
    const bool first = queue_first_action(info, pos, now);
    queue_spawn_gear(info, now);
    log::info("Friend 2: load queued at ({:.1f}, {:.1f}, {:.1f}) ({} + {} bytes, sender player 0x{:08X}, generation {}, "
              "{} first action)", pos[0], pos[1], pos[2], user.size(), body.size(), info.player_key, info.generation,
              first ? "with their" : "no");
    return true;
}

bool puppet2_remove() {
    if (!g_f2_spawned.exchange(false)) return false;
    purge_movement(/*friend2=*/true);
    if (drop_waiting_load(1)) {
        log::info("Friend 2: their load had not gone in yet: dropped, nothing to remove");
        return true;
    }
    const uint64_t due = gate_remove_queued(1, 2);
    for (uint32_t key : {twin_copy::kBody2, twin_copy::kPlayer2}) {
        Bytes payload = {0x04, 0x00, 0x00, 0x00, 0x00, 0x15, 0, 0, 0, 0};
        std::memcpy(payload.data() + 6, &key, 4);
        enqueue_one(make_packet(off::kOpRemoveActorAck, payload), due, /*movement=*/false, kTagCopyRemove[1]);
    }
    log::info("Friend 2: remove queued");
    return true;
}

void puppet2_forget() {
    if (!g_f2_spawned.exchange(false)) return;
    purge_movement(/*friend2=*/true);
    drop_waiting_load(1);
    AcquireSRWLockExclusive(&g_queue_lock);
    g_copy_gate[1].clear();
    for (uint32_t key : {twin_copy::kBody2, twin_copy::kPlayer2}) g_inject_clock.forget(key);
    ReleaseSRWLockExclusive(&g_queue_lock);
    log::info("Friend 2: forgotten (no longer in the game's actor list)");
}

std::optional<proto::Vec3> puppet2_position() {
    if (!g_f2_spawned.load()) return std::nullopt;
    return game::actor_world_position(twin_copy::kPlayer2);
}

void puppet2_note_position(const proto::Vec3& pos) {
    const float p[3] = {pos.x, pos.y, pos.z};
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]) || move_parent::near_origin(p)) return;
    g_remote_world2 = {p[0], p[1], p[2]};
    g_remote_world2_ms = GetTickCount64();
}

bool puppet2_riding() { return g_f2.moves.riding(); }

void puppet2_reset() {
    g_f2.mounts.clear();
    g_f2.moves = {};
    g_remote_world2_ms = 0;
    std::lock_guard lock(g_pre_action_mutex);
    g_pre2 = {};
}

void puppet2_note_action(const proto::GameEvent& ev) { note_pre_action(ev, g_pre2); }

void puppet2_event(const proto::GameEvent& ev, int64_t ts_shift_ms, uint64_t delay_ms) {
    if (!g_f2_spawned.load() || ev.payload.size() > proto::kMaxEventPayload) return;
    Bytes payload = ev.payload;
    if (ev.kind == proto::EventKind::Move && payload.size() == off::kMoveHead) payload.resize(off::kMoveReqSize, 0);
    const size_t key_at = ev.kind == proto::EventKind::Equip ? 1 : 0;
    if (payload.size() < key_at + 4 || u32_at(payload, key_at) != g_f2.player) return;  // not them: their horse
    // A copy they name is one of THEIR game's (us, or the other friend): here that key would be themselves.
    for (size_t i = key_at + 4; i + 4 <= payload.size(); ++i) {
        if (is_puppet_key(u32_at(payload, i))) std::memset(payload.data() + i, 0, 4);
    }
    replace_u32(payload, g_f2.player, kPuppetPlayer);
    replace_u32(payload, g_f2.user, kPuppetUser);
    Friend2Scope scope;
    g_ts_shift = ts_shift_ms;
    const uint64_t now = steady_ms();
    const auto attached = [](uint32_t parent) { return parent != 0xFFFFFFFFu && parent != 0; };
    uint16_t op = 0;
    std::optional<Bytes> ack;
    uint64_t due = now + delay_ms;
    switch (ev.kind) {
        case proto::EventKind::Move: {
            if (payload.size() != off::kMoveReqSize || !sane_pos(payload, 0x04)) return;
            float p[3];
            uint64_t ts = 0;
            std::memcpy(p, payload.data() + 0x04, sizeof p);
            std::memcpy(&ts, payload.data() + off::kMoveTs, 8);
            if (const uint32_t on = u32_at(payload, off::kMoveParent); attached(on)) g_f2.note_mount(on);
            if (!g_f2.moves.take(attached(u32_at(payload, off::kMoveParent)), p, ts)) {
                ++g_f2.held_back;
                return;
            }
            op = off::kOpMoveActorAck;
            ack = move_ack(payload);
            due = g_f2.move_due = std::max(g_f2.move_due, now + move_hold_for(delay_ms));
            break;
        }
        case proto::EventKind::StartAction:
            if (payload.size() != off::kActionSize) return;
            if (const uint32_t on = u32_at(payload, off::kActionParent); attached(on)) g_f2.note_mount(on);
            if (g_f2.moves.riding() || action_rides(payload) || g_f2.is_mount(u32_at(payload, off::kActionTarget))) {
                ++g_f2.held_back;  // on or about something that is not here: it would freeze the copy
                return;
            }
            {
                float p[3];
                std::memcpy(p, payload.data() + 0x8E, sizeof p);
                if (g_f2.moves.too_far(p)) {
                    ++g_f2.held_back;
                    return;
                }
            }
            op = off::kOpStartActionAck;
            ack = start_action_ack(payload);
            if (ack) g_f2.action_hold = action_hold_for(*ack, off::kActionTs + kAck, delay_ms);
            due = g_f2.action_due = std::max(g_f2.action_due, now + g_f2.action_hold);
            break;
        case proto::EventKind::Rotate:
            if (payload.size() != 176) return;
            if (g_f2.moves.riding() || attached(u32_at(payload, 0x54))) return;
            op = off::kOpRotateActorAck;
            ack = rotate_ack(payload);
            if (ack) due = g_f2.action_due = std::max(g_f2.action_due, now + action_hold_for(*ack, 0x9C, delay_ms));
            break;
        case proto::EventKind::WallUp:
            if (g_f2.moves.riding()) return;
            op = off::kOpUpdateWallUpDataAck;
            ack = wallup_ack(payload);
            due = std::max(g_f2.action_due, now + (g_f2.action_hold > 40 ? g_f2.action_hold - 40 : 0));  // before its action
            g_f2.action_due = due;
            break;
        case proto::EventKind::Equip: {
            if (!g_equip_enabled || !EquipState::plausible(payload.data(), payload.size())) return;
            const uint32_t serial = next_equip_serial(u32_at(payload, 5));
            if (payload.size() == 15 && u32_at(payload, 9) == 0) {
                const uint16_t slot = static_cast<uint16_t>(payload[13] | (payload[14] << 8));
                enqueue_at(make_packet(off::kOpOtherUnequipItemAck, unequip_payload(kPuppetPlayer, slot, serial)), due,
                           /*movement=*/false);
            } else {
                std::memcpy(payload.data() + 5, &serial, 4);
                enqueue_at(make_packet(off::kOpOtherEquipItemAck, payload), due, /*movement=*/false);
            }
            log::info("Friend 2: equipment change ({} bytes)", payload.size());
            return;
        }
        default: return;
    }
    if (!ack) return;
    enqueue_at(make_packet(op, *ack), due, /*movement=*/true);
    if (g_f2.events++ % 2000 == 0) {
        log::info("Friend 2: {} events replayed, {} left out (riding or a jump); ts shift {} ms, delay {} ms",
                  g_f2.events, g_f2.held_back, ts_shift_ms, delay_ms);
    }
}

uint64_t g_ride_forced_logged = 0;

// Ride follow (see kFollowDist): the copy of a rider gets no Moves; load it again at
// their place when it is too far behind or at the map origin.
void watch_ride_follow() {
    if (!g_ride_following.load(std::memory_order_relaxed) || !puppet_spawned()) return;
    const uint64_t now = steady_ms();
    static uint64_t last = 0;
    // 0.5.158: not while the copy still loads (copy_gate.h). Asked again every loop; they get it where they are by
    // then, or not at all if they are back on.
    if (!puppet_settled()) return;
    if (g_follow_exit.load()) {
        if (now - last < kFollowGapMs) return;
        float e[3];
        AcquireSRWLockExclusive(&g_follow_lock);
        std::memcpy(e, now - g_follow_ms < 2000 ? g_follow_pos : g_follow_exit_pos, sizeof e);  // they walked on meanwhile
        ReleaseSRWLockExclusive(&g_follow_lock);
        last = now;
        g_follow_exit = false;
        g_ride_following = false;
        g_follow_free_moves = 0;
        g_follow_origin_streak = 0;
        g_follow_judge = false;
        // 0.5.78: no reload when the copy already stands where they got off. Furkan watching karin 12-12
        // 15:44-15:57: 51 'off the horse' in 13 min at one spot (the parent id changing), each a reload =
        // the copy vanished and came back every ~15 s. Their Moves walk it the last few metres.
        const auto at = game::actor_world_position(kPuppetPlayer);
        float here[3] = {};
        if (at) { here[0] = at->x; here[1] = at->y; here[2] = at->z; }
        const float copy_dist = move_parent::follow_exit_keep(at ? here : nullptr, e, kFollowExitKeepDist);
        const bool keep = copy_dist >= 0.0f;
        if (!keep && !move_parent::near_origin(e)) request_reload_at(e);
        if (keep) ++g_follow_exit_kept;
        if (!keep || g_follow_exit_kept <= 10 || g_follow_exit_kept % 50 == 0) {
            log::info("Puppet: ride follow: they are off the horse ({} riding Moves held, {} follow reloads); the copy "
                      "{} ({:.1f}, {:.1f}, {:.1f}) and gets their Moves again{}",
                      g_follow_held, g_follow_reloads, keep ? "stays (it is near), they are at" : "is loaded at",
                      e[0], e[1], e[2], keep ? std::format(" ({:.1f} m, kept {})", copy_dist, g_follow_exit_kept) : std::string());
        }
        return;
    }
    if (now - last < move_parent::follow_reload_gap_ms(g_follow_origin_streak, kFollowEveryMs)) return;
    float p[3];
    uint64_t ms;
    AcquireSRWLockExclusive(&g_follow_lock);
    std::memcpy(p, g_follow_pos, sizeof p);
    ms = g_follow_ms;
    ReleaseSRWLockExclusive(&g_follow_lock);
    if (!ms || now - ms > 2000) return;  // nothing fresh from them (paused, loading)
    const auto at = game::actor_world_position(kPuppetPlayer);
    if (!at) return;  // gone from the world: coop.cpp loads it again
    const float dx = at->x - p[0], dz = at->z - p[2];
    const float dist = std::sqrt(dx * dx + dz * dz);
    const float here[3] = {at->x, at->y, at->z};
    const bool frozen = game::transform_sync_frozen(kPuppetPlayer).value_or(0) == 1;
    const bool origin = move_parent::near_origin(here);
    if (g_follow_judge) {
        g_follow_judge = false;
        ++(origin ? g_follow_failed : g_follow_worked);
    }
    // Not on the frozen flag alone: with no Moves the game flags the copy frozen where it stands
    // (0.5.39, Rafa1 watching visao 12-06 19:05-19:17: 11 of 11 follow reloads 'frozen', the copy 0-12 m
    // from them, never at the origin). Only too far behind, or at the map origin.
    if (dist <= kFollowDist && !origin) {
        g_follow_origin_streak = 0;  // the last reload stuck
        return;
    }
    // 0.5.95: only behind, and reloads in this game land at the map origin: the copy stays where they got on
    // (seen, standing) instead of going lost; they get it back where they get off.
    if (!origin && !move_parent::follow_behind_reload_proven(g_follow_worked, g_follow_failed)) {
        if (!g_follow_stay_told) {
            g_follow_stay_told = true;
            if (g_follow_stays++ < 10) {
                log::info("Puppet: ride follow: the copy stays where they got on ({:.0f} m behind) - a reload while "
                          "they ride mostly loses it (this game {} of {} went to the map origin); it is loaded where "
                          "they get off", dist, g_follow_failed, g_follow_failed + g_follow_worked);
            }
        }
        return;
    }
    last = now;
    request_reload_at(p);
    g_follow_judge = true;
    g_follow_origin_streak = origin ? g_follow_origin_streak + 1 : 0;
    if (g_follow_reloads++ < 10 || g_follow_reloads % 50 == 0) {
        const uint64_t gap = move_parent::follow_reload_gap_ms(g_follow_origin_streak, kFollowEveryMs);
        log::info("Puppet: ride follow: copy loaded again at their place ({:.1f}, {:.1f}, {:.1f}), it was {:.0f} m "
                  "away{}{} (reload {}){}",
                  p[0], p[1], p[2], dist, frozen ? ", frozen" : "", origin ? ", at the map origin" : "",
                  g_follow_reloads,
                  gap > kFollowEveryMs ? std::format("; it keeps going back to the map origin ({} in a row), next "
                                                     "try in {} s", g_follow_origin_streak, gap / 1000)
                                       : std::string());
    }
}

// A copy that stays far from where its moves put it, while they keep coming,
// is stuck: load it again. Not while riding (the horse moves it) and at most
// every 20 s.
void watch_stuck() {
    static uint64_t off_since = 0, last_reload = 0;
    const uint64_t now = steady_ms();
    float told[3];
    uint64_t told_ms;
    AcquireSRWLockExclusive(&g_queue_lock);
    std::memcpy(told, g_told_pos, sizeof told);
    told_ms = g_told_ms;
    ReleaseSRWLockExclusive(&g_queue_lock);
    const auto at = puppet_spawned() ? game::actor_world_position(kPuppetPlayer) : std::nullopt;
    bool off_path = false;
    // 0.5.128: riding OUR horse copy, their Moves hold the seat relative to it (Manu/felix 12-17 00:59:35: Moves at
    // (0.0, 5.1, 0.9) read as "10890 m off its path"; the reload took the rider and the working horse copy away).
    const bool on_horse_copy = g_move_parent == kPuppetHorse && now - g_move_parent_ms < kMoveParentFreshMs;
    if (at && told_ms && now - told_ms < 1000 && now >= g_horse_ridden_until + 2000 && !on_horse_copy) {
        const float dx = at->x - told[0], dz = at->z - told[2];
        off_path = dx * dx + dz * dz > 6.0f * 6.0f;
    }
    if (!off_path) {
        off_since = 0;
        return;
    }
    if (!off_since) off_since = now;
    // While they ride with no horse copy here the game freezes the copy
    // (TS+0x3DC 1) at the map origin now and then: it is gone from view until
    // reloaded, which took 4 s plus up to 20 s between reloads (cybornFR
    // 12-05 01:18-01:19: 16 s at the origin between two). The flag says it at
    // once, so reload after 0.5 s, at most every 5 s.
    const bool frozen_riding = sender_rides_unshown(now) && game::transform_sync_frozen(kPuppetPlayer).value_or(0) == 1;
    if (frozen_riding) {
        if (now - off_since < 500 || now - last_reload < 5000) return;
    } else if (now - off_since < 4000 || now - last_reload < 20000) {
        return;
    }
    if (game::transform_sync_frozen(kPuppetPlayer).value_or(0) == 1 && g_stand.note_frozen(now)) {
        log::warn("Puppet: the copy froze right after a standing action; those are left out again from here on");
    }
    const auto clock = game::client_game_clock_ms();
    log::warn("Puppet: the copy is stuck ({:.1f} m from where its moves put it for {:.1f} s); reloading it | copy at "
              "({:.1f}, {:.1f}, {:.1f}) | {} | last Move ts {} vs game clock {} (correction {:+} ms)",
              std::sqrt((at->x - told[0]) * (at->x - told[0]) + (at->z - told[2]) * (at->z - told[2])),
              static_cast<double>(now - off_since) / 1000.0, at->x, at->y, at->z, game::transform_sync_diag(kPuppetPlayer), g_told_ts.load(std::memory_order_relaxed),
              clock ? static_cast<int64_t>(*clock) : -1, game::client_clock_correction_ms());
    {
        std::string recent;
        std::lock_guard lock(g_recent_actions_mutex);
        for (const auto& one : g_recent_actions) recent += (recent.empty() ? "" : " | ") + one;
        log::info("Puppet: their last actions before it stuck (ms clock: upper old>new, lower, parent, key, "
                  "target): {}", recent.empty() ? std::string("none") : recent);
        std::string events;
        for (const auto& one : g_recent_events) events += (events.empty() ? "" : " | ") + one;
        log::info("Puppet: off its path since {} ms ago (ms clock now {}); their last other events (kind 3 Rotate, "
                  "5 Equip, 6 Docking, 7 Relay): {}",
                  now - off_since, now % 100000, events.empty() ? std::string("none") : events);
        std::string moves;
        const MoveNote* prev = nullptr;
        // From 1.5 s before it left its path to 0.3 s after, every 3rd Move.
        std::vector<MoveNote> around;
        for (const auto& m : g_recent_moves) {
            if (m.at + 1500 >= off_since && m.at <= off_since + 300) around.push_back(m);
        }
        std::vector<MoveNote> picked;
        for (size_t i = 0; i < around.size(); i += 3) picked.push_back(around[i]);
        if (picked.empty() && !g_recent_moves.empty()) picked.push_back(g_recent_moves.back());
        for (const auto& m : picked) {
            moves += std::format("{}{}: ({:.1f}, {:.1f}, {:.1f}){}", moves.empty() ? "" : " | ", m.at % 100000, m.p[0],
                                 m.p[1], m.p[2], m.rebuilt ? " rebuilt" : "");
            if (prev && m.ts > prev->ts) {
                const float dx = m.p[0] - prev->p[0], dz = m.p[2] - prev->p[2];
                moves += std::format(" {:.1f} m/s dy {:+.2f}", std::sqrt(dx * dx + dz * dz) * 1000.0f /
                                                                 static_cast<float>(m.ts - prev->ts),
                                     m.p[1] - prev->p[1]);
            }
            prev = &m;
        }
        log::info("Puppet: Moves around the moment it left its path (at {}; ms clock: position, speed from their "
                  "timestamps){}: {}",
                  off_since % 100000, frozen_riding ? ", frozen while they ride" : "",
                  moves.empty() ? std::string("none") : moves);
    }
    g_reload_request = true;
    last_reload = now;
    off_since = 0;
}

// What the copy's equipment component holds after an injection, to tell
// whether the client applied it: ClientEquipSlotActorComponent
// [[actor+0x68]+0x38], serial at +0x18, slot list [+0x90] (data +8, count
// +0x10, 0xD0-byte entries with the u16 slot at +0xC8; ropa-al-desmontar.md
// section 5.4). Read only, every read guarded.
std::optional<GearRead> puppet_read_gear(uint32_t key) {
    const auto actor = game::find_actor(key);
    const auto comps = actor ? game::read_ptr(*actor + off::kActor_ComponentTable) : std::nullopt;
    const auto comp = comps ? game::read_ptr(*comps + 0x38) : std::nullopt;
    const auto serial = comp ? game::read<uint32_t>(*comp + 0x18) : std::nullopt;
    const auto list = comp ? game::read_ptr(*comp + 0x90) : std::nullopt;
    const auto data = list ? game::read_ptr(*list + 8) : std::nullopt;
    const auto count = list ? game::read<uint32_t>(*list + 0x10) : std::nullopt;
    if (!serial || !data || !count || *count > 64) return std::nullopt;
    GearRead g;
    g.serial = *serial;
    for (uint32_t i = 0; i < *count; ++i) {
        const auto slot = game::read<uint16_t>(*data + i * 0xD0 + 0xC8);
        if (!slot) return std::nullopt;
        g.slots.push_back(*slot);
    }
    std::sort(g.slots.begin(), g.slots.end());
    return g;
}

void puppet_set_twin(bool on, float dx) {
    AcquireSRWLockExclusive(&g_twin_lock);
    g_twin_dx = dx;
    ReleaseSRWLockExclusive(&g_twin_lock);
    g_twin = on;
}

void puppet_twin_unequip(uint16_t slot, uint32_t serial) {
    enqueue_one(make_packet(off::kOpOtherUnequipItemAck,
                            unequip_payload(twin_copy::kPlayer2, slot, next_equip_serial(serial + 1))),
                steady_ms(), /*movement=*/false, 0);
}

void log_copy_gear() {
    const auto actor = game::find_actor(kPuppetPlayer);
    if (!actor) return;
    const auto comps = game::read_ptr(*actor + off::kActor_ComponentTable);
    const auto comp = comps ? game::read_ptr(*comps + 0x38) : std::nullopt;
    if (!comp) {
        log::info("Puppet: copy gear: equipment component not readable");
        return;
    }
    const auto serial = game::read<uint32_t>(*comp + 0x18);
    const auto list = game::read_ptr(*comp + 0x90);
    const auto data = list ? game::read_ptr(*list + 8) : std::nullopt;
    const auto count = list ? game::read<uint32_t>(*list + 0x10) : std::nullopt;
    std::string slots;
    if (data && count && *count <= 64) {
        for (uint32_t i = 0; i < *count; ++i) {
            if (const auto slot = game::read<uint16_t>(*data + i * 0xD0 + 0xC8)) slots += std::format(" {}", *slot);
        }
    }
    log::info("Puppet: copy gear now: serial {} | {} slot(s):{}", serial ? static_cast<int64_t>(*serial) : -1,
              count ? static_cast<int64_t>(*count) : -1, slots.empty() ? std::string(" ?") : slots);
}

namespace {

// Slot 0 of an actor's rope component, read-only (arbol-cuerda-2.md fix 3).
std::string rope_slot_text(uint32_t key) {
    if (!key) return "no key";
    const auto actor = game::find_actor(key);
    if (!actor) return "no actor";
    const auto c1 = game::read_ptr(*actor + 0x68);
    const auto comp = c1 ? game::read_ptr(*c1 + 0x78) : std::nullopt;
    if (!comp) return "no rope component";
    const auto u8 = [&](size_t off) { return game::read<uint8_t>(*comp + off).value_or(0xEE); };
    const auto u64 = [&](size_t off) { return game::read<uint64_t>(*comp + off).value_or(0xEEEEEEEE); };
    const auto f32 = [&](size_t off) { return game::read<float>(*comp + off).value_or(-1.0f); };
    // The current action's node (+0xF6 == 1 while pulling, hypothesis).
    uint8_t f6 = 0xEE;
    if (const auto a = game::read_ptr(*actor + 0x68)) {
        if (const auto b = game::read_ptr(*a + 0x40)) {
            if (const auto c = game::read_ptr(*b + 0x88)) {
                if (const auto node = game::read_ptr(*c + 0x10)) f6 = game::read<uint8_t>(*node + 0xF6).value_or(0xEE);
            }
        }
    }
    // The rope mesh (handle +0x9A0 -> [h+8]) and its two end nodes (arbol-cuerda-4 R0).
    const auto alive = [&](size_t off) {
        const auto h = game::read_ptr(*comp + off);
        return h && game::read_ptr(*h + 8) ? "ok" : "no";
    };
    uint8_t mesh15 = 0xEE, mesh30 = 0xEE;
    if (const auto h = game::read_ptr(*comp + 0x9A0)) {
        if (const auto o = game::read_ptr(*h + 8)) {
            mesh15 = game::read<uint8_t>(*o + 0x15).value_or(0xEE);
            mesh30 = game::read<uint8_t>(*o + 0x30).value_or(0xEE);
        }
    }
    return std::format("type {} piece 0x{:X} phase {} ({}/{}) flight {:.2f}/{:.2f} rope {:X} {:X} | fx +AC0 {} +ABC {:.2f} "
                       "+AB8 {:.2f} | spline +A98 {} trail n {} d {:.2f} | +CA8 {} +D00 0x{:X} | action +F6 {} | bend "
                       "+4F4 {} f {:.2f} v {:.2f} | mesh {} +15 {} +30 {} A {} B {}",
                       u8(0x20), u64(0x40), u8(0x9BC), u8(0x9F9), u8(0x9FA), f32(0xA90), f32(0xA94), u64(0x928),
                       u64(0x930), u8(0xAC0), f32(0xABC), f32(0xAB8), u8(0xA98),
                       game::read<uint32_t>(*comp + 0xAB0).value_or(0xEEEE), f32(0xAA0), u8(0xCA8), u64(0xD00), f6,
                       u8(0x4F4), f32(0x4E0), f32(0x4E4), alive(0x9A0), mesh15, mesh30, alive(0x950), alive(0x958));
}

}  // namespace

void puppet_note_remote_position(const proto::Vec3& pos) {
    const float p[3] = {pos.x, pos.y, pos.z};
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]) || move_parent::near_origin(p)) return;
    g_remote_world = {p[0], p[1], p[2]};
    g_remote_world_ms = GetTickCount64();
    // A held far Move (fast travel) that no Move followed yet: their state position caught up with it.
    if (g_jump_track.held && steady_ms() - g_jump_track.held_ms <= jump_confirm::kHeldMs &&
        jump_confirm::flat_dist(g_jump_track.held_pos, p) <= jump_confirm::kAgreeDist && puppet_spawned()) {
        const float h[3] = {g_jump_track.held_pos[0], g_jump_track.held_pos[1], g_jump_track.held_pos[2]};
        g_jump_track.reset();
        std::memcpy(g_last_move_pos, h, sizeof g_last_move_pos);
        // their next Move is judged from here (no second jump reload for the same trip)
        if (g_last_move.size() == off::kMoveReqSize) std::memcpy(g_last_move.data() + 0x04, h, sizeof h);
        g_gap_ref_stale = true;
        request_reload_at(h);
        log::info("Puppet: their state position reached the held far Move at ({:.0f}, {:.0f}): the copy is loaded "
                  "again there", h[0], h[2]);
    }
}

// 0.5.112 (HAMTARO + A K A 12-14, both with the launcher's "Show the other player's horse (test)"): the horse copy
// loaded on both PCs, but its lower layer never got an action (every horse action of theirs had lower 0x00000000), so
// the crash guard skipped its movement step 2700+ times: a horse frozen where it loaded, its rider frozen on it ("not
// synced", "I don't see his horse"), until the host quit. A horse copy that stays without an action for
// kHorseNoActionMs while they really ride it is given up for this session: removed (the RemoveActorAck puppet_remove
// sends for it) and riding goes the tested way without a horse copy (ride follow reloads the rider at their place).
constexpr uint64_t kHorseNoActionMs = 10000;

void watch_horse_without_action() {
    static uint64_t first_ms = 0, last_ms = 0, last_count = 0;
    const uint64_t now = steady_ms();
    if (!g_horse_enabled.load() || !horse_copy_present()) {
        first_ms = last_ms = 0;
        return;
    }
    const uint64_t n = g_motion_skipped.load(std::memory_order_relaxed);
    if (n != last_count && g_motion_skipped_key.load(std::memory_order_relaxed) == kPuppetHorse) {
        if (!first_ms || now - last_ms > 1000) first_ms = now;   // a new run of skips
        last_ms = now;
    }
    last_count = n;
    if (!first_ms || now - last_ms > 1000) {
        first_ms = 0;
        return;
    }
    const bool riding_it = g_move_parent == kPuppetHorse && now - g_move_parent_ms < kMoveParentFreshMs;
    if (!riding_it || now - first_ms < kHorseNoActionMs) return;
    g_horse_enabled = false;   // the riding decisions see it at once; the removal itself is on the session thread
    g_horse_give_up = true;    // (g_mutex is never taken on game threads): puppet_horse_give_up
    log::warn("Puppet: the other player's horse copy got no action in {} s while they rode it ({} movement steps "
              "skipped); it is removed and their riding is shown without it for this session (horse=1 is a test)",
              (now - first_ms) / 1000, n);
    first_ms = last_ms = 0;
}

void puppet_tick() {
    horse_diag_tick();
    {
        static uint64_t timing_at = 0;
        if (steady_ms() - timing_at >= 10000) {
            timing_at = steady_ms();
            Timing t[2];
            AcquireSRWLockExclusive(&g_queue_lock);
            std::swap(t[0], g_timing[0]);
            std::swap(t[1], g_timing[1]);
            ReleaseSRWLockExclusive(&g_queue_lock);
            const auto pct = [](std::vector<int64_t>& v, double q) {
                if (v.empty()) return int64_t{0};
                const size_t i = std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size())));
                std::nth_element(v.begin(), v.begin() + static_cast<ptrdiff_t>(i), v.end());
                return v[i];
            };
            for (int c = 0; c < 2; ++c) {
                if (t[c].wait.empty()) continue;
                const size_t n = t[c].margin.size();
                const auto late = std::count_if(t[c].margin.begin(), t[c].margin.end(), [](int64_t m) { return m < 0; });
                log::info("Timing: {} movement, 10 s: {} samples | queue wait p50 {} p95 {} ms | margin to drawing "
                          "p5 {} p50 {} ms, late {} ({:.0f}%)",
                          c ? "enemy copies'" : "the other player's", n, pct(t[c].wait, 0.5), pct(t[c].wait, 0.95),
                          pct(t[c].margin, 0.05), pct(t[c].margin, 0.5), late, 100.0 * late / n);
            }
        }
    }
    if (const uint64_t at = g_rope_probe_at.load(); at && steady_ms() >= at) {
        g_rope_probe_at = g_copy_hooked && g_rope_probes < 40 ? steady_ms() + 3000 : 0;
        ++g_rope_probes;
        log::info("Puppet: rope probe | copy{}: {} | ours: {} | bends {} | rope end: |B-target| copy {:.2f} m "
                  "ours {:.2f} m, set {} times",
                  g_copy_pulling ? " (pulling)" : "", rope_slot_text(kPuppetPlayer),
                  rope_slot_text(capture_own_player_key()), g_bends.load(), g_end_gap_copy.load(),
                  g_end_gap_ours.load(), g_rope_end_sets.load());
    }
    {
        // Our own hook (phase 2-3): probe too, to compare with the copy's.
        static uint64_t checked = 0;
        static bool own_was = false;
        if (steady_ms() - checked >= 1000) {
            checked = steady_ms();
            bool own_on = false;
            if (const auto actor = game::find_actor(capture_own_player_key())) {
                if (const auto c1 = game::read_ptr(*actor + 0x68)) {
                    if (const auto comp = game::read_ptr(*c1 + 0x78)) {
                        const uint8_t type = game::read<uint8_t>(*comp + 0x20).value_or(0xEE);
                        const uint8_t phase = game::read<uint8_t>(*comp + 0x9BC).value_or(0);
                        own_on = type == 0 && (phase == 2 || phase == 3);
                    }
                }
            }
            if (own_on && !own_was && g_rope_probes < 40 && !g_rope_probe_at) g_rope_probe_at = steady_ms() + 800;
            own_was = own_on;
        }
    }
    if (g_rope_bend || g_rope_effect || g_rope_end) {
        static uint64_t refreshed = 0;
        if (steady_ms() - refreshed >= 250) {
            refreshed = steady_ms();
            g_copy_actor = game::find_actor(kPuppetPlayer).value_or(0);
            const uint32_t own = capture_own_player_key();
            g_own_actor = own ? game::find_actor(own).value_or(0) : 0;
        }
    }
    watch_ride_follow();
    watch_horse_without_action();
    watch_stuck();
    if (const bool paused = g_paused_now.load(std::memory_order_relaxed); paused != g_paused_logged) {
        log::info("Puppet: this game is {}", paused ? "paused (menu): copy movement held back"
                                                     : "running again: copy movement resumes");
        g_paused_logged = paused;
    }
    if (const uint64_t n = g_restamped.load(std::memory_order_relaxed); n != g_restamped_logged) {
        static uint64_t last_log = 0;
        if (steady_ms() - last_log >= 5000) {
            log::info("Puppet: {} movement timestamps kept within the client's clock so far ({} repeated "
                      "positions dropped)",
                      n, g_dropped_repeats.load(std::memory_order_relaxed));
            last_log = steady_ms();
            g_restamped_logged = n;
        }
    }
    if (const uint64_t at = g_equip_check_at.load(); at && steady_ms() >= at) {
        g_equip_check_at = 0;
        log_copy_gear();
    }
    const uint64_t skipped = g_layers_skipped.load(std::memory_order_relaxed);
    if (skipped != g_layers_skipped_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_layers_skipped_logged == 0 || now - last_log >= 5000) {
            log::info("Puppet: copy 0x{:08X} has no action yet; its animation update was skipped {} times",
                      g_layers_skipped_key.load(std::memory_order_relaxed), skipped);
            last_log = now;
            g_layers_skipped_logged = skipped;
        }
    }
    if (const uint64_t motion = g_motion_skipped.load(std::memory_order_relaxed); motion != g_motion_skipped_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_motion_skipped_logged == 0 || now - last_log >= 5000) {
            log::info("Puppet: copy 0x{:08X} has no action yet; its movement step was skipped {} times",
                      g_motion_skipped_key.load(std::memory_order_relaxed), motion);
            last_log = now;
            g_motion_skipped_logged = motion;
        }
    }
    {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        const uint64_t flat = g_parents_flattened.load(std::memory_order_relaxed);
        const uint64_t fixed = g_origin_fixed.load(std::memory_order_relaxed);
        if ((flat != g_parents_flattened_logged || fixed != g_origin_fixed_logged) &&
            (g_parents_flattened_logged + g_origin_fixed_logged == 0 || now - last_log >= 10000)) {
            log::info("Puppet: {} moves/actions had a parent we cannot use (horse not here, the sender's own "
                      "actors): put in world position instead of relative; {} positions at the map origin "
                      "replaced by the copy's last real one (their Moves {}, their actions {}, horse {}, enemy "
                      "copies {}, other {})",
                      flat, fixed, g_origin_by_kind[kOriginPlayerMove].load(), g_origin_by_kind[kOriginPlayerAction].load(),
                      g_origin_by_kind[kOriginHorse].load(), g_origin_by_kind[kOriginEnemy].load(),
                      g_origin_by_kind[kOriginOther].load());
            last_log = now;
            g_parents_flattened_logged = flat;
            g_origin_fixed_logged = fixed;
        }
    }
    if (const uint64_t fc = g_flag_chain_skips.load(std::memory_order_relaxed); fc != g_flag_chain_skips_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_flag_chain_skips_logged == 0 || now - last_log >= 10000) {
            log::info("Puppet: a copy with nothing behind its play flag (exe+0x{:X}..0x{:X}) - flag 0, layers updated; "
                      "{} times", off::kFlagChainReads[0].rva, off::kFlagChainReads[std::size(off::kFlagChainReads) - 1].rva, fc);
            last_log = now;
            g_flag_chain_skips_logged = fc;
        }
    }
    if (const uint64_t ea = g_empty_action_steps.load(std::memory_order_relaxed); ea != g_empty_action_steps_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_empty_action_steps_logged == 0 || now - last_log >= 10000) {
            log::info("Puppet: a copy with no action yet met a read that crashed (exe+0x{:X} or another listed one); "
                      "given empty action data {} times", off::kEmptyActionReads[0].rva, ea);   // (and the other listed reads)
            last_log = now;
            g_empty_action_steps_logged = ea;
        }
    }
    if (const uint64_t aa = g_actarg_skips.load(std::memory_order_relaxed); aa != g_actarg_skips_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_actarg_skips_logged == 0 || now - last_log >= 10000) {
            log::info("Puppet: a copy's empty playing action reached exe+0x{:X}; it took the game's own "
                      "no-action path {} times", off::kActionDataArgSite + off::kActionDataArgFaultAt, aa);
            last_log = now;
            g_actarg_skips_logged = aa;
        }
    }
    if (const uint64_t su = g_skilluse_skipped.load(std::memory_order_relaxed); su != g_skilluse_skipped_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_skilluse_skipped_logged == 0 || now - last_log >= 10000) {
            const uint64_t ids = g_skilluse_ids.load(std::memory_order_relaxed);
            log::info("Puppet: a skill this game has no data for was used (exe+0x{:X} would have crashed); "
                      "left out {} times (last: ids +E8 0x{:04X} +EA 0x{:04X})",
                      off::kSkillUseSite, su, (ids >> 16) & 0xFFFF, ids & 0xFFFF);
            last_log = now;
            g_skilluse_skipped_logged = su;
        }
    }
    if (const uint64_t sk = g_skills_removed.load(std::memory_order_relaxed); sk != g_skills_removed_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_skills_removed_logged == 0 || now - last_log >= 10000) {
            const uint64_t ids = g_skill_removed_ids.load(std::memory_order_relaxed);
            const uint64_t lv = g_skill_removed_levels.load(std::memory_order_relaxed);
            log::info("Puppet: {} skill(s) this game has no data for were left out of a character's skill list "
                      "(they crashed the game before; last: ids +E8 0x{:04X} +EA 0x{:04X}, +134 {}, +144 {})",
                      sk, (ids >> 16) & 0xFFFF, ids & 0xFFFF, static_cast<uint32_t>(lv >> 32), static_cast<uint32_t>(lv));
            last_log = now;
            g_skills_removed_logged = sk;
        }
    }
    if (const uint64_t looks = g_lookup_skipped.load(std::memory_order_relaxed); looks != g_lookup_skipped_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_lookup_skipped_logged == 0 || now - last_log >= 5000) {
            const uint64_t ids = g_lookup_ids.load(std::memory_order_relaxed);
            const uint64_t lv = g_lookup_levels.load(std::memory_order_relaxed);
            log::info("Puppet: a skill with no data in this game met the read that crashed (exe+0x{:X}); skipped "
                      "{} times (last: ids +E8 0x{:04X} +EA 0x{:04X}, +134 {}, +144 {}{})",
                      off::kEntryLookupSite + off::kEntryLookupFaultAt, looks, (ids >> 16) & 0xFFFF, ids & 0xFFFF,
                      static_cast<uint32_t>(lv >> 32), static_cast<uint32_t>(lv),
                      g_lookup_entry.load(std::memory_order_relaxed) ? "" : ", entry unreadable");
            last_log = now;
            g_lookup_skipped_logged = looks;
        }
    }
    if (const uint64_t n = g_layer_blend_skipped.load(std::memory_order_relaxed); n != g_layer_blend_skipped_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_layer_blend_skipped_logged == 0 || now - last_log >= 5000) {
            log::info("Puppet: a layer blend call met an empty record; the call that crashed (exe+0x{:X}) "
                      "was skipped {} times", off::kLayerBlendCallSite + 0x1B, n);
            last_log = now;
            g_layer_blend_skipped_logged = n;
        }
    }
    if (const uint64_t plays = g_layer_play_skipped.load(std::memory_order_relaxed); plays != g_layer_play_skipped_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_layer_play_skipped_logged == 0 || now - last_log >= 5000) {
            log::info("Puppet: a layer update met a layer playing nothing; the reads that crashed (exe+0x{:X}, "
                      "exe+0x{:X}) were skipped {} times", off::kLayerPlaySite + off::kLayerPlayHookAt,
                      off::kLayerPlaySite2 + off::kLayerPlay2HookAt, plays);
            last_log = now;
            g_layer_play_skipped_logged = plays;
        }
    }
    if (const uint64_t recs = g_layer_record_skipped.load(std::memory_order_relaxed); recs != g_layer_record_skipped_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_layer_record_skipped_logged == 0 || now - last_log >= 5000) {
            log::info("Puppet: a layer update met an empty action record; the read that crashed (exe+0x{:X}) was "
                      "skipped {} times", off::kLayerRecordSite + off::kLayerRecordHookAt + 5, recs);
            last_log = now;
            g_layer_record_skipped_logged = recs;
        }
    }
    if (const uint64_t reads = g_layer_read_skipped.load(std::memory_order_relaxed); reads != g_layer_read_skipped_logged) {
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_layer_read_skipped_logged == 0 || now - last_log >= 5000) {
            log::info("Puppet: actor 0x{:08X} has no current action; its layer read (exe+0x{:X}) was {} {} times",
                      g_layer_read_skipped_key.load(std::memory_order_relaxed), off::kLayerActionRead,
                      g_layer_read_fixed ? "given a blank action" : "skipped", reads);
            last_log = now;
            g_layer_read_skipped_logged = reads;
        }
    }
    const uint64_t guard = g_layer_guard_fired.load(std::memory_order_relaxed);
    if (guard != g_layer_guard_logged && g_layer_guard_logged < 1000000) {
        static const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        static uint64_t last_log = 0;
        const uint64_t now = steady_ms();
        if (g_layer_guard_logged == 0 || now - last_log >= 5000) {
            const uintptr_t caller = g_layer_guard_caller.load(std::memory_order_relaxed);
            log::info("Puppet: crash guard: an action layer had no action ({} times, from exe+0x{:X})",
                      guard, caller >= base ? caller - base : caller);
            last_log = now;
            g_layer_guard_logged = guard;
        }
    }
    const uint64_t ride = g_ride_forced.load(std::memory_order_relaxed);
    if (ride != g_ride_forced_logged && g_ride_forced_logged < 50) {
        log::info("Puppet: mount/dismount enabled ({} times)", ride);
        g_ride_forced_logged = ride;
    }
    const uint64_t forced = g_climb_forced.load(std::memory_order_relaxed);
    if (forced != g_climb_forced_logged && g_climb_forced_logged < 50) {
        log::info("Puppet: wall climb enabled ({} times)", forced);
        g_climb_forced_logged = forced;
    }
    const uint64_t other = g_climb_other_fails.load(std::memory_order_relaxed);
    if (other != g_climb_other_logged && g_climb_other_logged < 20) {
        log::info("Puppet: PointClimb Enter failed for another actor (owner 0x{:08X}) [{}]",
                  g_climb_last_owner.load(std::memory_order_relaxed), other);
        g_climb_other_logged = other;
    }
}

// The timestamp of an injected movement Ack, if it is one: its offset and buffer.
bool movement_ts(const Bytes& pk, size_t& at, InjectClock::Buffer& buffer) {
    if (pk.size() < 5 + 4) return false;
    const uint16_t op = static_cast<uint16_t>(pk[0] | (pk[1] << 8));
    if (op == off::kOpMoveActorAck) at = 5 + off::kMoveTs, buffer = InjectClock::Buffer::Position;
    else if (op == off::kOpStartActionAck) at = 5 + off::kActionTs + kAck, buffer = InjectClock::Buffer::Both;
    else if (op == off::kOpRotateActorAck) at = 5 + 0x9C, buffer = InjectClock::Buffer::Rotation;
    else return false;
    return pk.size() >= at + 8;
}

namespace {

// The piece id our client gives the tree with this scene id, as the game finds
// it at 0x5947C7: mgr = [[[exe+0x6D69190]+0xC8]]+0x80; 0x1851010(mgr, &att,
// &scene) attaches the scene object (att+8); its body [[obj+0x58]+0xE0] (when
// [obj+0x58]+0x15 != 1) gives the piece through vf 0x70; att is released with
// 0x1434880. ~0 if anything is missing. Client network thread only, where the
// game handles RemoteCatchResultAck itself.
uintptr_t scene_object_manager(uintptr_t base) {
    const auto world = game::read_ptr(base + 0x70AA5B0);
    const auto a = world ? game::read_ptr(*world + 0xC8) : std::nullopt;
    const auto b = a ? game::read_ptr(*a) : std::nullopt;
    // 12-14 (0.5.110): +0x88 on 4014 (+0x80 was 3850's). The port kept +0x80, which handed 0x1AC50A0 the next field:
    // every lookup on 4014 faulted at exe+0x1AC2871 (its lock's vtable read 0xC000000000000000). 14 of the game's own
    // callers of 0x1AC50A0 load the manager from [[[0x70AA5B0]+0xC8]]+0x88 (0x3D6654, 0x64CC87, ...).
    const auto m = b ? game::read_ptr(*b + 0x88) : std::nullopt;
    return m ? *m : 0;
}

uint64_t rope_piece_of(uintptr_t base, const uint8_t* scene) {
    uint64_t piece = ~0ull;
    alignas(16) uint8_t att[0x40] = {};
    const uintptr_t mgr = scene_object_manager(base);
    if (!mgr) return piece;
    using Find = void*(__fastcall*)(uintptr_t, void*, const void*);
    using Release = void(__fastcall*)(void*);
    using PieceOf = uint64_t(__fastcall*)(uintptr_t);
    bool attached = false;
    g_rope_lookup_faulted = true;  // stays so if the game code below faults
    __try {
        reinterpret_cast<Find>(base + 0x1AC50A0)(mgr, att, scene);
        attached = true;
        uintptr_t obj = 0;
        std::memcpy(&obj, att + 8, sizeof obj);
        const uintptr_t h = obj ? *reinterpret_cast<const uintptr_t*>(obj + 0x58) : 0;
        if (h && *reinterpret_cast<const uint8_t*>(h + 0x15) != 1) {
            const uintptr_t body = *reinterpret_cast<const uintptr_t*>(h + 0xE0);
            if (body) {
                const auto vt = *reinterpret_cast<const uintptr_t* const*>(body);
                piece = reinterpret_cast<PieceOf>(vt[0x70 / 8])(body);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        piece = ~0ull;
        attached = false;
        return piece;
    }
    if (attached) {
        __try {
            const uintptr_t vt = base + 0x5D1A1A0;  // ScopeAttacherBase, as the game leaves it
            std::memcpy(att, &vt, sizeof vt);
            reinterpret_cast<Release>(base + 0x17117F0)(att);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return ~0ull;
        }
    }
    g_rope_lookup_faulted = false;
    return piece;
}

// A RemoteCatchResultAck of the copy that names no piece: ours of that tree.
void fill_rope_piece(std::vector<uint8_t>& out) {
    if (!g_rope_lookup || out.size() != 5 + 97 || out[0] != (off::kOpRemoteCatchResultAck & 0xFF) ||
        out[1] != (off::kOpRemoteCatchResultAck >> 8)) {
        return;
    }
    uint32_t key;
    uint64_t piece;
    std::memcpy(&key, out.data() + 5, 4);
    std::memcpy(&piece, out.data() + 5 + kRemoteCatchPiece, 8);
    if (key != kPuppetPlayer || piece != ~0ull) return;
    // No scene object (a point in world coordinates): the game does not look.
    static const uint8_t kNone[12] = {};
    if (std::memcmp(out.data() + 5 + off::kRemoteCatchSceneId, kNone, sizeof kNone) == 0) return;
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    piece = rope_piece_of(base, out.data() + 5 + off::kRemoteCatchSceneId);
    ++g_rope_lookups;
    if (g_rope_lookup_faulted) {
        // Never again this session: the game's lookup faulted here once.
        g_rope_lookup = false;
        log::error("Puppet: the tree piece lookup faulted; it stays off for this session");
        return;
    }
    if (piece == ~0ull || piece == 0) {
        if (g_rope_lookups - g_rope_lookup_found <= 20) log::info("Puppet: the tree's piece was not found here; the rope goes to it at rest");
        return;
    }
    std::memcpy(out.data() + 5 + kRemoteCatchPiece, &piece, 8);
    if (g_rope_lookup_found++ < 20) log::info("Puppet: the tree's piece here is 0x{:016X}", piece);
}

}  // namespace

namespace {

// SetBend on the tree the copy holds, as 0x1190FD0 does for the local player:
// node = 0x5B1600(comp, 0); tree = 0x491AC0(node); hook point from
// 0x5A4760(comp, 0, out) (world x/z at out+0x1C/+0x24); 0x349EA10(tree, dir,
// strength), dir towards the copy, y 0. False if it faulted (then never again).
bool bend_tree(uintptr_t base, uintptr_t copy, uintptr_t own, float copy_x, float copy_z, float strength) {
    using Node = uintptr_t(__fastcall*)(uintptr_t, int);
    using Tree = uintptr_t(__fastcall*)(uintptr_t);
    using Point = bool(__fastcall*)(uintptr_t, int, void*);
    using Bend = void(__fastcall*)(uintptr_t, const float*, float);
    __try {
        const uintptr_t comp =
            *reinterpret_cast<const uintptr_t*>(*reinterpret_cast<const uintptr_t*>(copy + 0x68) + 0x78);
        if (!comp || *reinterpret_cast<const uint8_t*>(comp + 0x20) != 0 ||
            *reinterpret_cast<const uint8_t*>(comp + 0x9BC) != 3) {
            return true;
        }
        // Not while our own player is on a tree too (both threads on one tree).
        if (own) {
            const uintptr_t own_comp =
                *reinterpret_cast<const uintptr_t*>(*reinterpret_cast<const uintptr_t*>(own + 0x68) + 0x78);
            if (own_comp && *reinterpret_cast<const uint8_t*>(own_comp + 0x20) == 0 &&
                *reinterpret_cast<const uint8_t*>(own_comp + 0x9BC) == 3) {
                return true;
            }
        }
        const uintptr_t node = reinterpret_cast<Node>(base + 0x6E7520)(comp, 0);
        if (!node) return true;
        // Only a tree the game itself would bend (0x1191078): p = [node+0x108]
        // ->vf(0x328)(), with p and byte p+0x18 set.
        using CanBend = uintptr_t(__fastcall*)(uintptr_t);
        const uintptr_t obj = *reinterpret_cast<const uintptr_t*>(node + 0x108);
        if (!obj) return true;
        const auto vt = *reinterpret_cast<const uintptr_t* const*>(obj);
        const uintptr_t p = reinterpret_cast<CanBend>(vt[0x328 / 8])(obj);
        if (!p || *reinterpret_cast<const uint8_t*>(p + 0x18) == 0) return true;
        const uintptr_t tree = reinterpret_cast<Tree>(base + 0x5ADE20)(node);
        if (!tree) return true;
        alignas(16) uint8_t out[0x40] = {};
        if (!reinterpret_cast<Point>(base + 0x6DAEC0)(comp, 0, out)) return true;
        float hx, hz;
        std::memcpy(&hx, out + 0x1C, 4);
        std::memcpy(&hz, out + 0x24, 4);
        float dir[3] = {copy_x - hx, 0.0f, copy_z - hz};
        const float len = std::sqrt(dir[0] * dir[0] + dir[2] * dir[2]);
        if (!(len > 0.01f) || !std::isfinite(len)) return true;
        dir[0] /= len, dir[2] /= len;
        reinterpret_cast<Bend>(base + 0x3968820)(tree, dir, strength);
        // The rope's flex, as the local pull leaves it (arbol-cuerda-4 R2): visual only.
        *reinterpret_cast<float*>(comp + 0x4E0) = strength;
        *reinterpret_cast<float*>(comp + 0x4E4) = kBendPerSecond;
        *reinterpret_cast<float*>(comp + 0x4E8) = dir[0];
        *reinterpret_cast<float*>(comp + 0x4EC) = 0.0f;
        *reinterpret_cast<float*>(comp + 0x4F0) = dir[2];
        *reinterpret_cast<uint8_t*>(comp + 0x4F4) = 1;
        g_flex_actor.store(copy, std::memory_order_relaxed);
        g_flex_comp.store(comp, std::memory_order_relaxed);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The flex off again (the copy stopped pulling or let go). Only on the same
// copy, through its live component: a copy removed meanwhile left a freed one.
bool clear_flex(uintptr_t copy) {
    const uintptr_t comp = g_flex_comp.exchange(0, std::memory_order_relaxed);
    const uintptr_t actor = g_flex_actor.exchange(0, std::memory_order_relaxed);
    if (!comp || actor != copy) return true;
    __try {
        if (*reinterpret_cast<const uintptr_t*>(*reinterpret_cast<const uintptr_t*>(copy + 0x68) + 0x78) != comp) {
            return true;
        }
        *reinterpret_cast<uint8_t*>(comp + 0x4F4) = 0;
        *reinterpret_cast<float*>(comp + 0x4E0) = 0.0f;
        *reinterpret_cast<float*>(comp + 0x4E4) = 0.0f;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// R1: the rope's effect state on both slots of the copy, on while its rope is
// on a tree (type 0, phase 2-3), off otherwise; written only when it changes,
// as 0x595FE0 does (no call: that one takes the actor's lock, we are inside
// its update). False if it faulted.
bool rope_effect(uintptr_t copy, bool hooked) {
    __try {
        const uintptr_t comp =
            *reinterpret_cast<const uintptr_t*>(*reinterpret_cast<const uintptr_t*>(copy + 0x68) + 0x78);
        if (!comp) return true;
        const uint8_t phase = *reinterpret_cast<const uint8_t*>(comp + 0x9BC);
        // Flight only: the local player has it off once on the tree (phase 3,
        // arbol-cuerda-5.md §4.5).
        const bool on = hooked && *reinterpret_cast<const uint8_t*>(comp + 0x20) == 0 && phase == 2;
        const bool is_on = g_effect_actor == copy;
        if (on == is_on) return true;
        for (uintptr_t r = 0; r < 2; ++r) {
            *reinterpret_cast<uint8_t*>(comp + 0xAC0 + r * 0x1A0) = on ? 1 : 0;
            *reinterpret_cast<float*>(comp + 0xABC + r * 0x1A0) = on ? 1.0f : 0.0f;
        }
        g_effect_actor = on ? copy : 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A node's world position: 0x26D3940(node, &xf) fills an xf (+0x1C position,
// +0x28/+0x2A int16 sectors of 1000 m on x/z).
bool node_world(uintptr_t base, uintptr_t node, float out[3]) {
    using Get = void*(__fastcall*)(uintptr_t, void*);
    alignas(16) uint8_t xf[0x30] = {};
    reinterpret_cast<Get>(base + 0x2AAEAC0)(node, xf);
    float p[3];
    int16_t sx, sz;
    std::memcpy(p, xf + 0x1C, sizeof p);
    std::memcpy(&sx, xf + 0x28, 2);
    std::memcpy(&sz, xf + 0x2A, 2);
    out[0] = p[0] + 1000.0f * sx, out[1] = p[1], out[2] = p[2] + 1000.0f * sz;
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

// R5, on the per-slot tick (rdi = comp, sil = slot). False if it faulted.
bool rope_end(uintptr_t comp, uint8_t slot) {
    using Target = bool(__fastcall*)(uintptr_t, int, void*);
    using Split = void(__fastcall*)(void*);
    using SetWorld = void(__fastcall*)(uintptr_t, const void*, int, int);
    if (slot != 0 || !comp) return true;  // a tree: slot 0
    const uintptr_t copy = g_copy_actor.load(std::memory_order_relaxed);
    const uintptr_t own = g_own_actor.load(std::memory_order_relaxed);
    __try {
        const uintptr_t actor = *reinterpret_cast<const uintptr_t*>(comp + 8);
        const bool is_copy = actor && actor == copy, is_own = actor && actor == own;
        if (!is_copy && !is_own) return true;
        if (*reinterpret_cast<const uint8_t*>(comp + 0x20) != 0 || *reinterpret_cast<const uint8_t*>(comp + 0x9BC) != 3) {
            return true;
        }
        if (is_copy && !g_copy_hooked.load(std::memory_order_relaxed)) return true;
        const uintptr_t h = *reinterpret_cast<const uintptr_t*>(comp + 0x958);
        const uintptr_t o = h ? *reinterpret_cast<const uintptr_t*>(h + 8) : 0;
        if (!o || *reinterpret_cast<const uint8_t*>(o + 0x15) != 0) return true;  // node B alive
        const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        alignas(16) uint8_t xf[0x30] = {};
        const float unit[7] = {1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        std::memcpy(xf, unit, sizeof unit);
        if (!reinterpret_cast<Target>(base + 0x6DA840)(comp, 0, xf)) return true;
        float t[3], b[3];
        std::memcpy(t, xf + 0x1C, sizeof t);
        if (node_world(base, o - 0x28, b)) {
            const float gap = std::sqrt((b[0] - t[0]) * (b[0] - t[0]) + (b[1] - t[1]) * (b[1] - t[1]) +
                                        (b[2] - t[2]) * (b[2] - t[2]));
            (is_copy ? g_end_gap_copy : g_end_gap_ours).store(gap, std::memory_order_relaxed);
        }
        if (!is_copy) return true;  // ours: measured only
        std::memset(xf + 0x28, 0, 4);
        reinterpret_cast<Split>(base + 0x51C7C0)(xf);
        reinterpret_cast<SetWorld>(base + 0x2AAFCC0)(o - 0x28, xf, 0, 1);
        g_rope_end_sets.fetch_add(1, std::memory_order_relaxed);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void on_rope_slot_tick(safetyhook::Context& ctx) {
    if (!g_rope_end.load(std::memory_order_relaxed)) return;
    if (!rope_end(ctx.rdi, static_cast<uint8_t>(ctx.rsi & 0xFF))) {
        g_rope_end = false;
        log::error("Puppet: placing the copy's rope end faulted; it stays off for this session");
    }
}

// [control+8]: the actor whose control this is (0 if unreadable).
uintptr_t control_actor(uintptr_t control) {
    __try {
        return *reinterpret_cast<const uintptr_t*>(control + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Every actor's control update, on the game's actor-update threads: cheap
// unless it is the copy.
void on_actor_update(safetyhook::Context& ctx) {
    const bool bend = g_rope_bend.load(std::memory_order_relaxed);
    const bool effect = g_rope_effect.load(std::memory_order_relaxed);
    if (!bend && !effect) return;
    const uintptr_t copy = g_copy_actor.load(std::memory_order_relaxed);
    if (!copy || !ctx.rsi || control_actor(ctx.rsi) != copy) return;
    const bool hooked = g_copy_hooked.load(std::memory_order_relaxed);
    if (g_effect_actor && g_effect_actor != copy) g_effect_actor = 0;  // a new copy starts with it off
    if (effect && !rope_effect(copy, hooked)) {
        g_rope_effect = false;
        log::error("Puppet: the copy's rope effect state faulted; it stays off for this session");
    }
    if (!bend) return;
    if (!hooked || !g_copy_pulling.load(std::memory_order_relaxed)) {
        g_pull_seconds.store(0.0f, std::memory_order_relaxed);
        if (!clear_flex(copy)) {
            g_rope_bend = false;
            log::error("Puppet: clearing the copy's rope flex faulted; the tree bend stays off for this session");
        }
        return;
    }
    const float dt = ctx.xmm6.f32[0];
    float t = g_pull_seconds.load(std::memory_order_relaxed);
    if (dt > 0.0f && dt < 0.5f) t += dt;
    g_pull_seconds.store(t, std::memory_order_relaxed);
    const float strength = std::min(kBendMax, kBendPerSecond * t);
    // Where its moves put the copy (no actor-table walk on this hot path).
    const float x = g_told_x.load(std::memory_order_relaxed), z = g_told_z.load(std::memory_order_relaxed);
    if (!std::isfinite(x) || !std::isfinite(z)) return;
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!bend_tree(base, copy, g_own_actor.load(std::memory_order_relaxed), x, z, strength)) {
        g_rope_bend = false;
        log::error("Puppet: bending the tree for the copy faulted; it stays off for this session");
        return;
    }
    g_bends.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace

std::atomic<bool> g_rope_bend_wanted{false};
void puppet_want_rope_bend(bool on) { g_rope_bend_wanted = on; }

bool puppet_install_rope_bend() {
    if (!g_rope_bend_wanted) return false;
    if (g_bend_hook) return true;
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    static const uint8_t kHead[] = {0x48, 0x8B, 0x8E, 0xC8, 0x00, 0x00, 0x00, 0xE8};  // mov rcx,[rsi+0xC8]; call
    uint8_t head[sizeof kHead];
    if (base != off::kImageBase || !game::safe_read(base + 0x9D7835, head, sizeof head) ||
        std::memcmp(head, kHead, sizeof head) != 0) {
        log::warn("Puppet: actor update not recognised; the tree will not bend for the other player");
        return false;
    }
    g_bend_hook = safetyhook::create_mid(reinterpret_cast<void*>(base + 0x9D7835), on_actor_update);
    g_rope_bend = static_cast<bool>(g_bend_hook);
    g_rope_effect = g_rope_bend.load();
    log::info("Puppet: tree bend and rope effect for the other player's rope {}",
              g_rope_bend ? "installed" : "FAILED to install");
    // R5 (arbol-cuerda-5.md): movzx r8d,sil; vmovaps xmm1,xmm6; mov rcx,rdi; call 0x5AEAA0.
    static const uint8_t kSlotTick[] = {0x44, 0x0F, 0xB6, 0xC6, 0xC5, 0xF8, 0x28, 0xCE, 0x48, 0x8B, 0xCF, 0xE8};
    uint8_t at[sizeof kSlotTick];
    if (g_rope_bend && !g_rope_end_hook && game::safe_read(base + 0x6D4022, at, sizeof at) &&
        std::memcmp(at, kSlotTick, sizeof at) == 0) {
        g_rope_end_hook = safetyhook::create_mid(reinterpret_cast<void*>(base + 0x6D4022), on_rope_slot_tick);
        g_rope_end = static_cast<bool>(g_rope_end_hook);
    }
    log::info("Puppet: the other player's rope end on the tree: {}", g_rope_end ? "installed" : "NOT installed");
    return g_rope_bend;
}

void puppet_set_rope_lookup(bool on) { g_rope_lookup = on; }

void puppet_drop_stale_movement() {
    if (!TryAcquireSRWLockExclusive(&g_queue_lock)) return;
    const uint64_t now = steady_ms();
    const size_t before = g_queue.size();
    std::erase_if(g_queue, [&](const Pending& p) { return p.movement && p.due_ms + kStaleMovementMs < now; });
    g_stale_dropped += before - g_queue.size();
    ReleaseSRWLockExclusive(&g_queue_lock);
}


bool puppet_take_injection(std::vector<uint8_t>& out) {
    if (!TryAcquireSRWLockExclusive(&g_queue_lock)) return false;
    // Movement that is long overdue (the game sat in a menu and did not
    // receive packets) would replay seconds of the past at once (capture
    // 183530: 722 packets, 14 s): dropped. Loads and states still go in.
    const uint64_t now = steady_ms();
    while (!g_queue.empty() && g_queue.front().movement && g_queue.front().due_ms + kStaleMovementMs < now) {
        g_queue.pop_front();
        ++g_stale_dropped;
    }
    // This runs on the client's network thread: the game clock read here is
    // the one its handlers compare our timestamps with.
    const auto game_now = capture_game_clock_trusted() ? game::client_game_clock_ms() : std::nullopt;
    const bool paused = game_now && g_local_pause.update(*game_now, now);
    g_paused_now.store(paused, std::memory_order_relaxed);
    // Paused: only what is not movement (loads, removals, gear) goes in.
    bool has = false;
    for (;;) {
        auto it = g_queue.begin();
        while (paused && it != g_queue.end() && it->due_ms <= now && it->movement) ++it;
        if (it == g_queue.end() || it->due_ms > now) break;
        const uint64_t due = it->due_ms;
        out = std::move(it->packet);
        const uint8_t tag = it->tag;
        g_queue.erase(it);
        for (int who = 0; tag && who < 2; ++who) {  // copy_gate.h counts from here
            if (tag == kTagCopyRemove[who]) g_copy_gate[who].remove_in(now);
            if (tag == kTagCopyLoad[who] || (who == 0 && tag == kTagHorseLoad && out.size() > 2 &&
                                             out[0] == (off::kOpActorLoadDataAck & 0xFF) &&
                                             out[1] == (off::kOpActorLoadDataAck >> 8))) {
                g_copy_gate[who].load_in(now);
            }
        }
        size_t ts_at = 0;
        InjectClock::Buffer buffer{};
        if (game_now && movement_ts(out, ts_at, buffer)) {
            uint32_t key;
            uint64_t ts;
            std::memcpy(&key, out.data() + 5, 4);
            std::memcpy(&ts, out.data() + ts_at, 8);
            const uint64_t fixed = g_inject_clock.stamp(key, buffer, ts, *game_now);
            if (fixed == 0) {  // a repeated position sample
                g_dropped_repeats.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            Timing& t = g_timing[(key & 0xFFFF0000u) == 0xB01F0000u ? 1 : 0];
            if (t.wait.size() < 4096) {
                t.wait.push_back(static_cast<int64_t>(now - due));
                t.margin.push_back(static_cast<int64_t>(fixed) -
                                   (static_cast<int64_t>(*game_now) - kClientRenderDelayMs));
            }
            if (fixed != ts) {
                std::memcpy(out.data() + ts_at, &fixed, 8);
                g_restamped.fetch_add(1, std::memory_order_relaxed);
            }
        } else if (out.size() >= 5 + 6 && out[0] == (off::kOpRemoveActorAck & 0xFF) &&
                   out[1] == (off::kOpRemoveActorAck >> 8)) {
            // 04 | u32 | u8 reason | n x u32 key: those buffers are gone.
            for (size_t i = 5 + 6; i + 4 <= out.size(); i += 4) {
                uint32_t key;
                std::memcpy(&key, out.data() + i, 4);
                g_inject_clock.forget(key);
            }
        }
        has = true;
        break;
    }
    if (has) {
        // MoveActorAck: u32 key | f32 x, y, z | ...
        if (out.size() >= 5 + 16 && out[0] == (off::kOpMoveActorAck & 0xFF) && out[1] == (off::kOpMoveActorAck >> 8)) {
            uint32_t key;
            std::memcpy(&key, out.data() + 5, 4);
            if (key == kPuppetPlayer || key == kPuppetBody) {
                std::memcpy(g_told_pos, out.data() + 9, sizeof g_told_pos);
                uint64_t told_ts = 0;
                std::memcpy(&told_ts, out.data() + 5 + off::kMoveTs, 8);
                g_told_ts.store(told_ts, std::memory_order_relaxed);
                g_told_x.store(g_told_pos[0], std::memory_order_relaxed);
                g_told_z.store(g_told_pos[2], std::memory_order_relaxed);
                g_told_ms = now;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_queue_lock);
    if (has) fill_rope_piece(out);
    return has;
}

bool puppet_install_layer_guards() {
    if (g_layer_guard_hook && g_layers_skip_hook) return true;
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    {
        uint8_t h[sizeof off::kActionLayerAdvanceHead];
        if (game::safe_read(base + off::kActionLayerAdvance, h, sizeof h) &&
            std::memcmp(h, off::kActionLayerAdvanceHead, sizeof h) == 0) {
            g_ret_stub = static_cast<uint8_t*>(
                VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (g_ret_stub) {
                g_ret_stub[0] = 0xC3;
                DWORD old = 0;
                VirtualProtect(g_ret_stub, 16, PAGE_EXECUTE_READ, &old);
                FlushInstructionCache(GetCurrentProcess(), g_ret_stub, 16);
                auto hook = safetyhook::MidHook::create(reinterpret_cast<void*>(base + off::kActionLayerAdvance),
                                                        action_layer_advance);
                if (hook) g_layer_guard_hook = std::move(*hook);
                uint8_t h2[sizeof off::kActionLayersAdvanceHead];
                if (game::safe_read(base + off::kActionLayersAdvance, h2, sizeof h2) &&
                    std::memcmp(h2, off::kActionLayersAdvanceHead, sizeof h2) == 0) {
                    auto skip = safetyhook::MidHook::create(
                        reinterpret_cast<void*>(base + off::kActionLayersAdvance), action_layers_advance);
                    if (skip) g_layers_skip_hook = std::move(*skip);
                }
                uint8_t h3[sizeof off::kCopyMotionStepHead];
                if (game::safe_read(base + off::kCopyMotionStep, h3, sizeof h3) &&
                    std::memcmp(h3, off::kCopyMotionStepHead, sizeof h3) == 0) {
                    auto skip = safetyhook::MidHook::create(reinterpret_cast<void*>(base + off::kCopyMotionStep),
                                                            copy_motion_step);
                    if (skip) g_motion_skip_hook = std::move(*skip);
                } else {
                    log::warn("Puppet: movement step (exe+0x{:X}) not recognised", off::kCopyMotionStep);
                }
                // Optional: without it the guard still stands, as on 0.5.3 and before.
                uint8_t h4[sizeof off::kLayerActionReadHead], s4[sizeof off::kLayerActionReadSiteHead];
                if (game::safe_read(base + off::kLayerActionRead, h4, sizeof h4) &&
                    std::memcmp(h4, off::kLayerActionReadHead, sizeof h4) == 0 &&
                    game::safe_read(base + off::kLayerActionReadSite, s4, sizeof s4) &&
                    std::memcmp(s4, off::kLayerActionReadSiteHead, sizeof s4) == 0) {
                    // 0.5.7: a blank stand-in at its two reads; the old whole-function
                    // skip only if those are not where they should be.
                    // The entry check stays for a copy with no layer info at all (the
                    // stand-in starts one link later); with the stand-in in, only then.
                    g_layer_read_fixed = g_layer_read_fixed_early = install_layer_read_fix(base);
                    auto read = safetyhook::MidHook::create(reinterpret_cast<void*>(base + off::kLayerActionRead),
                                                            copy_layer_read);
                    if (read) g_layer_read_hook = std::move(*read);
                }
                uint8_t s5[sizeof off::kLayerRecordSiteHead] = {};
                std::string record_why;  // why it is not guarded (chey_, trist 12-04: 2 of 70 sessions)
                if (!game::safe_read(base + off::kLayerRecordSite, s5, sizeof s5)) {
                    record_why = "unreadable";
                } else if (std::memcmp(s5, off::kLayerRecordSiteHead, sizeof s5) != 0) {
                    record_why = "other bytes there (another mod or overlay?):";
                    for (uint8_t c : s5) record_why += std::format(" {:02X}", c);
                } else {
                    g_layer_record_resume = base + off::kLayerRecordSite + off::kLayerRecordResume;
                    auto rec = safetyhook::MidHook::create(
                        reinterpret_cast<void*>(base + off::kLayerRecordSite + off::kLayerRecordHookAt), layer_record_read);
                    if (rec) g_layer_record_hook = std::move(*rec);
                    else record_why = std::format("bytes match, hook failed (safetyhook error {})",
                                                  static_cast<int>(rec.error().type));
                }
                uint8_t s6[sizeof off::kLayerPlaySiteHead];
                if (game::safe_read(base + off::kLayerPlaySite, s6, sizeof s6) &&
                    std::memcmp(s6, off::kLayerPlaySiteHead, sizeof s6) == 0) {
                    g_layer_play_resume = base + off::kLayerPlaySite + off::kLayerPlayResume;
                    auto play = safetyhook::MidHook::create(
                        reinterpret_cast<void*>(base + off::kLayerPlaySite + off::kLayerPlayHookAt), layer_play_read);
                    if (play) g_layer_play_hook = std::move(*play);
                }
                if (!g_layer_play_hook) {
                    log::warn("Puppet: layer play read (exe+0x{:X}) not recognised: not guarded",
                              off::kLayerPlaySite + off::kLayerPlayHookAt);
                }
                uint8_t s8[sizeof off::kLayerBlendCallSiteHead];
                if (game::safe_read(base + off::kLayerBlendCallSite, s8, sizeof s8) &&
                    std::memcmp(s8, off::kLayerBlendCallSiteHead, sizeof s8) == 0) {
                    g_layer_blend_resume = base + off::kLayerBlendCallSite + off::kLayerBlendCallResume;
                    auto blend = safetyhook::MidHook::create(reinterpret_cast<void*>(base + off::kLayerBlendCallSite),
                                                             layer_blend_call);
                    if (blend) g_layer_blend_hook = std::move(*blend);
                }
                if (!g_layer_blend_hook) {
                    log::warn("Puppet: layer blend call (exe+0x{:X}) not recognised: not guarded",
                              off::kLayerBlendCallSite);
                }
                uint8_t s7[sizeof off::kLayerPlaySite2Head];
                if (game::safe_read(base + off::kLayerPlaySite2, s7, sizeof s7) &&
                    std::memcmp(s7, off::kLayerPlaySite2Head, sizeof s7) == 0) {
                    g_layer_play2_resume = base + off::kLayerPlaySite2 + off::kLayerPlay2Resume;
                    auto play2 = safetyhook::MidHook::create(
                        reinterpret_cast<void*>(base + off::kLayerPlaySite2 + off::kLayerPlay2HookAt), layer_play2_read);
                    if (play2) g_layer_play2_hook = std::move(*play2);
                }
                if (!g_layer_play2_hook) {
                    log::warn("Puppet: second layer play read (exe+0x{:X}) not recognised: not guarded",
                              off::kLayerPlaySite2 + off::kLayerPlay2HookAt);
                }
                if (!g_layer_record_hook) {
                    log::warn("Puppet: layer record read (exe+0x{:X}) not recognised: not guarded ({})",
                              off::kLayerRecordSite + off::kLayerRecordHookAt, record_why);
                }
                // Guard fallback (see guard_fallback): the guards another mod took.
                {
                    std::string armed;
                    if (!g_layer_record_hook &&
                        fallback_bytes_ok(base + off::kLayerRecordSite, off::kLayerRecordSiteHead, 0x0E,
                                          off::kLayerRecordResume)) {
                        g_fb_record = base + off::kLayerRecordSite;
                        armed += std::format(" record exe+0x{:X}", off::kLayerRecordSite + 0x0E);
                    } else if (!g_layer_record_hook &&
                               fallback_bytes_ok(base + off::kLayerRecordSite, off::kLayerRecordSiteHead, 0x12,
                                                 off::kLayerRecordResume)) {
                        g_fb_record_reloc = base + off::kLayerRecordSite;
                        armed += std::format(" record exe+0x{:X} (read moved into the other mod's code)",
                                             off::kLayerRecordSite + 0x0E);
                    }
                    if (!g_layer_play_hook &&
                        fallback_bytes_ok(base + off::kLayerPlaySite, off::kLayerPlaySiteHead, off::kLayerPlayHookAt,
                                          off::kLayerPlayResume)) {
                        g_fb_play = base + off::kLayerPlaySite;
                        armed += std::format(" play exe+0x{:X}", off::kLayerPlaySite + off::kLayerPlayHookAt);
                    }
                    if (!g_layer_play2_hook &&
                        fallback_bytes_ok(base + off::kLayerPlaySite2, off::kLayerPlaySite2Head, off::kLayerPlay2HookAt,
                                          off::kLayerPlay2Resume)) {
                        g_fb_play2 = base + off::kLayerPlaySite2;
                        armed += std::format(" second play exe+0x{:X}", off::kLayerPlaySite2 + off::kLayerPlay2HookAt);
                    }
                    if (!armed.empty() && !g_fb_handler) {
                        g_fb_handler = AddVectoredExceptionHandler(/*first=*/1, guard_fallback);
                        log::info("Puppet: guard fallback {}:{} (another mod patched there; the crash is caught at "
                                  "the read instead, so both mods can stay)",
                                  g_fb_handler ? "on" : "FAILED", armed);
                    }
                    // 0.5.46: skills with no data taken out before the two loops over them.
                    {
                        uint8_t a[sizeof off::kSkillLoopAHead], b[sizeof off::kSkillLoopBHead],
                            l[sizeof off::kSkillLookupHead];
                        if (game::safe_read(base + off::kSkillLookup, l, sizeof l) &&
                            std::memcmp(l, off::kSkillLookupHead, sizeof l) == 0 &&
                            game::safe_read(base + off::kSkillLoopA, a, sizeof a) &&
                            std::memcmp(a, off::kSkillLoopAHead, sizeof a) == 0 &&
                            game::safe_read(base + off::kSkillLoopB, b, sizeof b) &&
                            std::memcmp(b, off::kSkillLoopBHead, sizeof b) == 0) {
                            g_skill_lookup = reinterpret_cast<SkillLookupFn>(base + off::kSkillLookup);
                            auto ha = safetyhook::MidHook::create(reinterpret_cast<void*>(base + off::kSkillLoopA),
                                                                  skill_loop_enter);
                            auto hb = safetyhook::MidHook::create(reinterpret_cast<void*>(base + off::kSkillLoopB),
                                                                  skill_loop_enter);
                            if (ha) g_skill_loop_a = std::move(*ha);
                            if (hb) g_skill_loop_b = std::move(*hb);
                        }
                        log::info("Puppet: skill list check {} (skills this game has no data for are left out)",
                                  g_skill_loop_a && g_skill_loop_b ? "on"
                                  : g_skill_loop_a || g_skill_loop_b ? "half on"
                                                                     : "OFF (not recognised)");
                    }
                    // 0.5.48: empty playing action data reads (no hook; caught when they fault).
                    {
                        static uint8_t* zero = static_cast<uint8_t*>(
                            VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
                        int armed_n = 0;
                        for (size_t i = 0; i < std::size(off::kEmptyActionReads) && zero; ++i) {
                            const auto& s = off::kEmptyActionReads[i];
                            if (fallback_bytes_ok(base + s.rva, s.head, 0, sizeof s.head)) {
                                g_empty_sites[i] = base + s.rva;
                                ++armed_n;
                            }
                        }
                        if (armed_n) {
                            g_zero_page = zero;
                            if (!g_fb_handler) g_fb_handler = AddVectoredExceptionHandler(/*first=*/1, guard_fallback);
                        }
                        log::info("Puppet: empty action guard {} ({} of {} reads)", armed_n && g_fb_handler ? "on" : "OFF",
                                  armed_n, std::size(off::kEmptyActionReads));
                        // 0.5.106: its callee 0x2686C90 (no hook; caught when it faults).
                        if (zero &&
                            fallback_bytes_ok(base + off::kActionDataArgSite, off::kActionDataArgSiteHead, 0,
                                              sizeof off::kActionDataArgSiteHead) &&
                            fallback_bytes_ok(base + off::kActionDataArgResume, off::kActionDataArgResumeHead, 0,
                                              sizeof off::kActionDataArgResumeHead)) {
                            g_fb_actarg_resume = base + off::kActionDataArgResume;
                            g_fb_actarg = base + off::kActionDataArgSite;
                            if (!g_fb_handler) g_fb_handler = AddVectoredExceptionHandler(/*first=*/1, guard_fallback);
                            log::info("Puppet: action data argument guard {} (exe+0x{:X})", g_fb_handler ? "on" : "FAILED",
                                      off::kActionDataArgSite + off::kActionDataArgFaultAt);
                        } else {
                            log::warn("Puppet: action data argument read (exe+0x{:X}) not recognised: not guarded",
                                      off::kActionDataArgSite + off::kActionDataArgFaultAt);
                        }
                    }
                    // 0.5.51: the flag chain after the second play guard (no hook; caught when it faults).
                    {
                        int armed_n = 0;
                        if (fallback_bytes_ok(base + off::kFlagChainLoop, off::kFlagChainLoopHead, 0,
                                              sizeof off::kFlagChainLoopHead)) {
                            for (size_t i = 0; i < std::size(off::kFlagChainReads); ++i) {
                                const auto& s = off::kFlagChainReads[i];
                                if (fallback_bytes_ok(base + s.rva, s.head, 0, sizeof s.head)) {
                                    g_flag_sites[i] = base + s.rva;
                                    ++armed_n;
                                }
                            }
                        }
                        if (armed_n) {
                            g_flag_loop = base + off::kFlagChainLoop;
                            if (!g_fb_handler) g_fb_handler = AddVectoredExceptionHandler(/*first=*/1, guard_fallback);
                        }
                        log::info("Puppet: play flag guard {} ({} of {} reads)", armed_n && g_fb_handler ? "on" : "OFF",
                                  armed_n, std::size(off::kFlagChainReads));
                    }
                    // 0.5.47: the skill-use read (no hook; caught when it faults).
                    if (fallback_bytes_ok(base + off::kSkillUseSite, off::kSkillUseSiteHead, 0,
                                          sizeof off::kSkillUseSiteHead) &&
                        fallback_bytes_ok(base + off::kSkillUseExit, off::kSkillUseExitHead, 0,
                                          sizeof off::kSkillUseExitHead)) {
                        g_fb_skilluse_exit = base + off::kSkillUseExit;
                        g_fb_skilluse_err = base + off::kSkillUseErrorCode;
                        g_fb_skilluse = base + off::kSkillUseSite;
                        if (!g_fb_handler) g_fb_handler = AddVectoredExceptionHandler(/*first=*/1, guard_fallback);
                        log::info("Puppet: skill use guard {} (exe+0x{:X})", g_fb_handler ? "on" : "FAILED",
                                  off::kSkillUseSite);
                    } else {
                        log::warn("Puppet: skill use read (exe+0x{:X}) not recognised: not guarded", off::kSkillUseSite);
                    }
                    // 0.5.45: the entry lookup read (no hook; caught when it faults).
                    if (fallback_bytes_ok(base + off::kEntryLookupSite, off::kEntryLookupSiteHead, 0,
                                          sizeof off::kEntryLookupSiteHead) &&
                        fallback_bytes_ok(base + off::kEntryLookupResume, off::kEntryLookupResumeHead, 0,
                                          sizeof off::kEntryLookupResumeHead)) {
                        g_fb_lookup_resume = base + off::kEntryLookupResume;
                        g_fb_lookup = base + off::kEntryLookupSite;
                        if (!g_fb_handler) g_fb_handler = AddVectoredExceptionHandler(/*first=*/1, guard_fallback);
                        log::info("Puppet: entry lookup guard {} (exe+0x{:X})", g_fb_handler ? "on" : "FAILED",
                                  off::kEntryLookupSite + off::kEntryLookupFaultAt);
                    } else {
                        log::warn("Puppet: entry lookup read (exe+0x{:X}) not recognised: not guarded",
                                  off::kEntryLookupSite + off::kEntryLookupFaultAt);
                    }
                }
                if (!g_layer_read_hook && !g_layer_read_fixed) {
                    log::warn("Puppet: layer read (exe+0x{:X}) not recognised: not guarded", off::kLayerActionRead);
                }
            }
        }
        if (!g_layer_guard_hook || !g_layers_skip_hook || !g_motion_skip_hook) {
            g_layer_guard_hook = {};
            g_layers_skip_hook = {};
            g_motion_skip_hook = {};
            g_layer_read_hook = {};
            g_layer_fix1_hook = {};
            g_layer_fix2_hook = {};
            g_layer_fix3_hook = {};
            g_layer_fix4_hook = {};
            g_layer_fix5_hook = {};
            g_layer_read_fixed = false;
            g_layer_read_fixed_early = false;
            g_layer_record_hook = {};
            g_layer_play_hook = {};
            g_layer_play2_hook = {};
            g_layer_blend_hook = {};
            return false;
        }
        log::info("Puppet: action-layer crash guard installed (layer read guard {}, record guard {}, play guard {}, "
                  "second play guard {}, blend call guard {}, third layer read {}, fourth layer read {}, fifth layer read {})",
                  g_layer_read_fixed ? (g_layer_read_hook ? "on, blank stand-in + entry check" : "on, blank stand-in")
                  : g_layer_read_hook ? "on, skip" : "OFF",
                  g_layer_record_hook                       ? "on"
                  : (g_fb_handler && (g_fb_record || g_fb_record_reloc)) ? "fallback"
                                                                      : "OFF",
                  g_layer_play_hook ? "on" : (g_fb_handler && g_fb_play) ? "fallback" : "OFF",
                  g_layer_play2_hook ? "on" : (g_fb_handler && g_fb_play2) ? "fallback" : "OFF",
                  g_layer_blend_hook ? "on" : "OFF",
                  g_layer_fix3_hook ? "on" : "OFF", g_layer_fix4_hook ? "on" : "OFF",
                  g_layer_fix5_hook ? "on" : "OFF");
    }
    return true;
}

bool puppet_install_climb_fix() {
    if (g_climb_enter_hook) return true;
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const uintptr_t enter = base + off::kPointClimbEnter;
    uint8_t head[sizeof off::kPointClimbEnterHead];
    if (base != off::kImageBase || !game::safe_read(enter, head, sizeof head) ||
        std::memcmp(head, off::kPointClimbEnterHead, sizeof head) != 0) {
        log::warn("Puppet: PointClimb::Enter not recognised; wall climbs will freeze");
        return false;
    }
    g_climb_enter_hook = safetyhook::create_inline(reinterpret_cast<void*>(enter),
                                                   reinterpret_cast<void*>(point_climb_enter));
    const bool ok = static_cast<bool>(g_climb_enter_hook);
    log::info("Puppet: wall-climb fix {}", ok ? "installed" : "FAILED to install");
    // Mount / dismount (same idea). Both share one prologue. Only with the
    // horse: without one, the copy stayed stuck in the dismount pose.
    if (!g_horse_enabled) return ok;
    // A horse copy must never load without the guard (caballo-coop.md §9.4 R1).
    if (!puppet_install_layer_guards()) {
        g_horse_enabled = false;
        log::warn("Puppet: action-layer crash guard not installed; horse copy disabled");
        return ok;
    }
    for (auto [rva, hook, fn, name] :
         {std::tuple{off::kRideOnEnter, &g_ride_on_hook, reinterpret_cast<void*>(ride_on_enter), "RideOn"},
         }) {
        uint8_t h[sizeof off::kRideEnterHead];
        if (!game::safe_read(base + rva, h, sizeof h) || std::memcmp(h, off::kRideEnterHead, sizeof h) != 0) {
            log::warn("Puppet: {}::Enter not recognised; mounting may freeze the other player", name);
            continue;
        }
        *hook = safetyhook::create_inline(reinterpret_cast<void*>(base + rva), fn);
        log::info("Puppet: {} fix {}", name, *hook ? "installed" : "FAILED to install");
    }
    return ok;
}

void puppet_set_offset(float metres) {
    g_offset_x = metres;
    log::info("Puppet offset set to {:.2f} m", metres);
}

float puppet_offset_m() { return g_offset_x.load(); }

void puppet_observe_s2c(const uint8_t* packet, size_t size) {
    if (size < 6) return;  // each branch checks its own size
    uint16_t op = 0;
    std::memcpy(&op, packet, 2);
    const uint8_t* p = packet + 5;
    if (op == off::kOpRemoteCatchResultAck && size >= 5 + kRemoteCatchPoint) {
        // Our own hook (our player, a scene object): that tree's piece id here.
        uint32_t catcher = 0;
        std::memcpy(&catcher, p, 4);
        const uint32_t own = capture_own_player_key();
        if (!own || catcher != own || p[9] != 2) return;
        SceneId id;
        std::memcpy(id.data(), p + off::kRemoteCatchSceneId, id.size());
        uint64_t piece = 0;
        std::memcpy(&piece, p + kRemoteCatchPiece, 8);
        std::lock_guard lock(g_gimmick_mutex);
        if (g_scene_gimmicks.count(id)) g_own_pieces[id] = piece;
        return;
    }
    if (op != off::kOpUpdateOnDemandGimmickAck) return;
    if (size != 5 + 22 || p[0] != 4) {
        if (g_gimmick_acks_odd++ < 3) {
            std::string hex;
            for (size_t i = 5; i < size && i < 5 + 40; ++i) hex += std::format("{:02X}", packet[i]);
            log::info("Puppet: tree load message of {} B (expected 22, first byte 04): {}", size - 5, hex);
        }
        return;
    }
    if (g_gimmick_acks++ < 6) {
        SceneId first;
        std::memcpy(first.data(), p + 6, first.size());
        log::info("Puppet: tree load message: tree {} [{}] {}", scene_text(first), scene_bytes(first),
                  p[5] == 1 ? "loaded" : "unloaded");
    }
    SceneId id;
    std::memcpy(id.data(), p + 6, id.size());
    std::lock_guard lock(g_gimmick_mutex);
    g_own_pieces.erase(id);
    if (p[5] == 1) {
        if (g_scene_gimmicks.size() >= 4096) g_scene_gimmicks.clear(), g_own_pieces.clear();
        g_scene_gimmicks.insert(id);
    } else {
        g_scene_gimmicks.erase(id);
    }
}

}  // namespace cdmp::net

namespace cdmp::net {
void puppet_set_ride_follow(bool on) {
    g_ride_follow = on;
    if (!on) g_ride_following = false;
    log::info("Puppet: ride follow {}", on ? "on (a rider with no horse copy is loaded again at their place)"
                                           : "off ([coop] ride_follow=0)");
}

void puppet_set_horse_enabled(bool on) {
    g_horse_enabled = on;
    log::info("Puppet: horse {}", on ? "enabled (experimental)" : "disabled");
}

void puppet_set_equip_enabled(bool on) {
    g_equip_enabled = on;
    log::info("Puppet: equipment relay {}", on ? "enabled (experimental)" : "disabled");
}
}  // namespace cdmp::net
