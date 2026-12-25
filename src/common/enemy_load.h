#pragma once
// Reading an NPC's ActorLoadDataAck payload (u16 len | one record), and the
// enemy-zone predicate of phase 5 (fase5-suprimir-enemigos-invitado.md §3.2):
// which of a world's enemies the HOST relays as copies inside the zone and,
// exactly the same ones, which the GUEST hides there. It lives here, once,
// so both sides use the same function (the "golden rule": if the host relays
// less than the guest hides, the guest sees empty camps; more, duplicates).
//
// Offsets of the payload (build 1.0.0.2976): +2 u8 type | +3 u32 key |
// +7 u32 owner | +0x14 control user | +0x18 variant | +0x1C faction |
// +0x20 u32 n + UTF-16 name | ... T0 (first Transform, after the signature
// 0C 00 | 8 x 00 | FF x 4 + 4) ... | last Transform: position (12 B) and
// rotation (16 B) right before the scale (1, 1, 1) and FF x 8 | ... |
// Hierarchy u16 m + m keys | u32 parent (actor+0xAC) | u16 n + n child keys
// (actor+0xB0).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/protocol.h"

namespace cdmp::enemy_load {

// The fixed header of a one-record load; nullopt if `load` is not exactly one
// record of at least 0x40 bytes.
struct Head {
    uint8_t type = 0;  // 3 person, 4 named character, 5 mount, 6 animal, 7 object
    uint32_t key = 0, owner = 0, variant = 0, faction = 0;
};
std::optional<Head> read_head(std::span<const uint8_t> load);

// Visible name (+0x20), printable ASCII, at most 40 characters.
std::string name(std::span<const uint8_t> load);

// The load's last Transform: where the actor is placed.
struct Transform {
    size_t at = 0;  // offset of the position
    proto::Vec3 pos;
    proto::Quat rot;
};
std::optional<Transform> last_transform(std::span<const uint8_t> load);

// Read from the end with its own counters: u16 n | n keys ends the record
// (up to kMaxTailPad bytes after it are allowed: 1.0.0.3840 added some), the
// parent before it, and the Hierarchy u16 m | m keys before that.
inline constexpr size_t kMaxTailPad = 8;
struct Tail {
    size_t ac = 0;  // offset of actor+0xAC (parent)
    uint32_t parent = 0;
    std::vector<uint32_t> children;   // actor+0xB0 (a camp leader's members)
    std::vector<uint32_t> hierarchy;  // Hierarchy children, just before
    size_t pad = 0;                   // bytes after the children list
};
std::optional<Tail> parse_tail(std::span<const uint8_t> load);
// The same with no bytes allowed after the children list.
std::optional<Tail> parse_tail_at(std::span<const uint8_t> load);

// Where the enemy spawns from (ids-enemigos-verificacion.md §2), relative to
// its first Transform T0: a schedule (hash + element id), a sequence (hash +
// id), a faction camp node (node + slot) or nothing (road bandits).
enum class OriginKind : char { Unknown = '?', Schedule = 'S', Sequence = 'Q', FactionNode = 'F', None = '-' };
struct Origin {
    OriginKind kind = OriginKind::Unknown;  // Unknown: T0 not found
    uint32_t id = 0;   // schedule / sequence hash, or faction node
    uint32_t sub = 0;  // element id, sequence id or camp slot
};
Origin origin(std::span<const uint8_t> load);
// Offset of T0 in the load (the origin fields are relative to it), if found.
std::optional<size_t> t0_offset(std::span<const uint8_t> load);
// Where the sequence block (hash | 0 | id) sits after T0 on builds 3999..4090, if it names one.
std::optional<size_t> sequence_block(std::span<const uint8_t> load, size_t t0);

// 0.5.151: what keeps a copy "still loading" for good on the other PC (docs/research/bosses-4090.md).
//   scene: an enemy a scene brought in says "wait until my scene starts" (component comps+0xB0, byte +0x320). That
//     scene never runs for a copy. Its record: u32 | u32 instance | u64 | u32 | u32 hash | u32 | u32 player |
//     u8 WAIT | 3 x u8 | Transform. Exactly one place fits in all 66 saved loads of 4014 and 4090.
//   tie: a u32 actor key 46 bytes before the last Transform (TransformSync +0x39C), with another Transform between:
//     the login waits until that actor is in too.
inline constexpr size_t kSceneIdentity = 32;  // from the record's start (hash, instance, id: 16 bytes) to the byte
struct Waits {
    size_t scene_at = 0;  // offset of the byte, 0 = not found (or more than one place fits)
    size_t tie_at = 0;    // offset of the key, 0 = not found
    bool scene = false;
    uint32_t tie = 0;
};
Waits find_waits(std::span<const uint8_t> load);

// 0.5.159: the list of objects docked on an enemy (what it holds in its hand, each an actor of its own):
//   03 04 FF FF FF FF | u32 n | n entries | 24 zeros | FF FF
// An entry was the object's u32 key until build 2976 and is 20 bytes on 4090 (the key and 16 more). Only the keys were
// taken out, so 16 bytes per object were left over and the other game refused the whole enemy ("could not unpack"):
// all 14 saved loads it refused have them, none of the 52 it took. The bytes after the list say which size it is.
struct Docked {
    size_t at = 0;  // offset of n, 0 = no list with objects in it, or not one we can read whole
    size_t entry = 0;  // bytes of one entry
    std::vector<uint32_t> keys;
};
Docked find_docked(std::span<const uint8_t> load);
// Empties that list (n = 0, no entries). The record length at +0 is left to the caller.
void erase_docked(std::vector<uint8_t>& load, const Docked& docked);
// Offset of the 16 bytes that a host before 0.5.159 left after an emptied list, 0 if there are none.
size_t find_docked_leftover(std::span<const uint8_t> load);
inline constexpr size_t kDockedLeftover = 16;

// Horizontal distance (the zone is a disk: x, z).
float flat_distance(const proto::Vec3& a, const proto::Vec3& b);

// ---- the predicate
struct ZoneRules {
    bool caution = false;  // also node and faction event sequences ([coop] suppress_node_events)
    // Hostile factions learnt in this session (the host's, shared through
    // EnemyZone), on top of the static table.
    std::span<const uint32_t> learnt_factions;
};
enum class Verdict : uint8_t {
    No,            // never hidden nor relayed by zone
    Yes,           // a zone enemy (still to be checked against the zone disk)
    FollowParent,  // a camp member: hidden / relayed exactly when its leader is
};
struct Check {
    Verdict verdict = Verdict::No;
    uint32_t parent = 0;           // for FollowParent
    const char* why = "";          // why not, for the logs
};
// Everything is read from the load, nothing from game memory:
//   one record, type 3 (a person: never 4 named, 5 mount, 6 animal, 7 object),
//   owner 0 (no mercenary or pet), a key of the game's world (not our copies),
//   a hostile faction (table or learnt), not a Boss / MiddleBoss / Unique
//   variant, an allowed origin (schedule or sequence in the allowed list, or
//   caution with the switch; a faction node; none), no Hierarchy children.
//   With a parent: FollowParent (the parent decides; one that is a mount or a
//   tower is not a zone enemy, so riders never are).
Check zone_check(std::span<const uint8_t> load, const ZoneRules& rules);

// Lookups in the build-2976 tables (enemy_tables_2976.h).
bool is_table_hostile_faction(uint32_t faction);
// Town guards: they fight a player who broke the law, but the rest of them stay peaceful. Never learnt as hostile
// (0.5.142: one guard's blow and the host sent 20 guards of the town, the guest hid its own).
inline constexpr bool is_town_guard_faction(uint32_t faction) { return faction == 1000131 || faction == 1000080; }
bool is_excluded_variant(uint32_t variant);
// 1 allowed, 2 caution, 0 neither (quests, bosses, contents...: never).
int origin_class(uint32_t hash);

// A short identity of where an enemy comes from, for the breaker (a spawner
// that keeps sending what it does not see): variant + origin, and for loads
// with no origin the variant + their 10 m cell.
uint64_t spawn_identity(std::span<const uint8_t> load);

// 0.5.96: mounted enemies. Their copy has no mount here, and a riding action on it makes the game read the
// missing mount (exe+0xBDC6F4), so before they were refused for good (64 refused on 12-12, 4 players).
// `rides[i]`: action i of the copy's kept list (oldest first) rides. Wait = its newest one rides: it waits,
// with no action, for its next one on foot. Load = load it; `keep` says which (older riding ones go).
//
// 0.5.152: what "rides" means for an ENEMY's action. Until then 0x26107D3C counted too (0.5.57, a guess after one
// crash), but that is wait_default, plain standing still, on either layer and as the action before: every enemy that
// stood idle was taken for a rider and never loaded, while the guest's own was hidden (12-24: 16 sent, 0 loaded).
// The crash itself read an empty action layer (exe+0xBDC6F4 on 3850), guarded in horse_diag.cpp now. A real rider's
// action hangs on its mount: the sender knows it (action_on_mount in enemy_relay.cpp) and sends none of those.
inline constexpr uint32_t kRideLower = 0x25DC7FB9;  // lower layer, mounted on a vehicle
inline bool enemy_action_rides(uint32_t prev, uint32_t next, uint32_t lower) {
    return prev == kRideLower || next == kRideLower || lower == kRideLower;
}
enum class RideFilter { Load, Wait };
inline RideFilter ride_filter(const std::vector<bool>& rides, std::vector<bool>& keep) {
    keep.assign(rides.size(), true);
    if (!rides.empty() && rides.back()) return RideFilter::Wait;
    for (size_t i = 0; i < rides.size(); ++i) keep[i] = !rides[i];
    return RideFilter::Load;
}

}  // namespace cdmp::enemy_load
