#pragma once
// Addresses and struct offsets for ONE game build. Every 2976 value was
// verified live with cdmp_probe; see docs/research/hallazgos-en-vivo.md.
// On any other build the mod refuses to read game memory.

#include <cstddef>
#include <cstdint>

namespace cdmp::game::build_4090 {

// CrimsonDesert.exe 1.0.0.3999 (Steam build 27279318, PE 0x6B2386B5, 12-09). Ported OFFLINE from 3850
// (docs/research/port-3999.md): RTTI stripped, about half the message ids renumbered (all mapped), one
// used layout changed (DoFrameEventReq entries 685 -> 720 B), the mod's struct offsets checked per class
// (tools/port/field_diff.py: all kept). Below, the 3850 notes:
// CrimsonDesert.exe 1.0.0.3850 (Steam build 27031466, depot manifest 2026-11-30). Ported
// OFFLINE from 3840 (docs/research/port-3850.md: small hotfix, all messages + layouts same).
// 3840 itself was ported from 3460 and
// 2976 (docs/research/port-3840.md); struct offsets carried from 3732 (tester-verified).
// RVAs quoted in comments below are still the 2976 ones from the research.
inline constexpr uint32_t kPeTimestamp = 0x6B2386B5;
inline constexpr uintptr_t kImageBase = 0x140000000;  // fixed, no ASLR

// Static globals (RVAs).
inline constexpr uintptr_t kWorldSystemSlot = 0x70AA5B0;  // -> WorldSystem*
inline constexpr uintptr_t kChunkOrigin = 0x7096030;      // vec3: world = physics local + this
inline constexpr uintptr_t kStaticPlayerPos = 0x70B9688;  // vec3 world pos (cross-check)
// The client's game clock (game_clock.h): exe+0x1416B80 returns, on client
// threads, [kClientFrameClockMs] + [kClientFrameClockUs] / 1000 (cached per
// frame; checked live against our Req timestamps); handlers add the server
// offset [kClientClockBias].
inline constexpr uintptr_t kClientClock = 0x16F3250;
inline constexpr uint8_t kClientClockHead[] = {0x80, 0x3D, 0x1A, 0xE7, 0x8C, 0x05, 0x00, 0x75, 0x17};
inline constexpr uintptr_t kClientFrameClockMs = 0x6FC19B0;  // u64
inline constexpr uintptr_t kClientFrameClockUs = 0x6FC19A8;  // u64
inline constexpr uintptr_t kClientClockBias = 0x70AA858;     // i64, set by ServerTimeInfoAck
// The client's copy of the time of day, pa::FieldTime (32 bytes; field_time.h,
// hora-del-dia.md section 8). The server's copy is at +0x20 (0x6EA39B8).
// Ported offline 11-09 (cd_port.py, 4/4 RIP-xref votes; server copy agrees).
inline constexpr uintptr_t kFieldTimeClient = 0x6EDA238;
inline constexpr uint16_t kOpSetFieldTimeReq = 2728;  // FieldTime(31) | u8 flag | u32 key
inline constexpr uint16_t kOpSetFieldTimeAck = 2840;  // u32 key | FieldTime(31)
// 12-11: these were raw numbers in player_hits / piece4_test / mod.cpp and kept old builds' ids
// (2927 = ActivateContentsPhaseGamePlayTriggerInfoAck on 4014). As kOp constants the port fixes them.
// AttackByCollisionReq: victim | attacker | u32 | vec3 point | vec3 dir | u32 projectile | u32
// (44 B, same 7 fields on 3850 and 4014: troc_layout.py).
inline constexpr uint16_t kOpAttackByCollisionReq = 2244;
inline constexpr uint16_t kOpReviveReq = 2534;  // u32 player | u8 type | u8 | u8 | u8 (revive.h)
inline constexpr uint16_t kOpVaryStatByAccInputReq = 2764;  // u32 key | u32 stat | i64 delta (16 B)

// vtables (RVAs), used to validate every hop of the chain.
inline constexpr uintptr_t kVtClientActorManager = 0x5BA22C0;
inline constexpr uintptr_t kVtControlledActor = 0x5B74540;  // ClientChildOnlyInGameActor
inline constexpr uintptr_t kVtCharacterControl = 0x5BA18A8;
inline constexpr uintptr_t kVtStatusComponent = 0x5B7C248;
// No RTTI: ported by constructor `lea` refs (2/2 votes, same 3-slot shape as
// 2976). Verified in game 11-25 (tester log: runtime search hit this vtable).
inline constexpr uintptr_t kVtPhysicsObject = 0x62BFB48;

// WorldSystem
inline constexpr uint32_t kWorldSystem_ActorManager = 0x30;
// ClientActorManager
inline constexpr uint32_t kActorManager_ControlledActor = 0x50;
// ClientChildOnlyInGameActor
inline constexpr uint32_t kActor_ComponentTable = 0x68;
// Component table
inline constexpr uint32_t kComponents_Status = 0x20;
inline constexpr uint32_t kComponents_CharacterControl = 0x40;
// ClientCharacterControlActorComponent -> physics object
inline constexpr uint32_t kControl_Inner = 0x140;
// 3732: 0x2D0 (was 0x2C0 in 3460), from a tester's "physics object found at" line.
inline constexpr uint32_t kControlInner_Physics = 0x2D0;
// Physics object: rows are the local X/Y/Z axes, then the chunk-local position.
inline constexpr uint32_t kPhysics_AxisX = 0x60;
inline constexpr uint32_t kPhysics_AxisY = 0x70;
inline constexpr uint32_t kPhysics_AxisZ = 0x80;
inline constexpr uint32_t kPhysics_Position = 0x90;

// Stats: entries = [[Status+0x18]+0x58], count = u32 at container+0x60,
// each entry 0x90 bytes: +0x00 id, +0x08 current, +0x10 regen, +0x18 max
// (int64, value * 1000).
inline constexpr uint32_t kStatus_StatContainer = 0x18;
inline constexpr uint32_t kStatContainer_Entries = 0x58;
inline constexpr uint32_t kStatContainer_Count = 0x60;
inline constexpr uint32_t kStatEntry_Size = 0x90;
inline constexpr uint32_t kStatEntry_Id = 0x00;
inline constexpr uint32_t kStatEntry_Current = 0x08;
inline constexpr uint32_t kStatEntry_Max = 0x18;
inline constexpr uint64_t kStatId_Health = 0;    // verified: regenerates, max 300
// 3732: id 22 is gone (tester log 11-25: stamina 0/0); read_stats logs the list once.
// 3840: 25 is the best guess (11-25 logs: 200/200 on the further-along player,
// 120/120 on the newer one = grows with upgrades; 27 is 120 on both). Unverified.
inline constexpr uint64_t kStatId_Stamina = 25;  // 2976: id 22, drains while sprinting, max 120
inline constexpr uint32_t kMaxStatEntries = 64;  // sanity bound

// Camera (CrimsonDesertTelemetry layout; vtable and sentinel checked live).
inline constexpr uintptr_t kCameraSlot = 0x6FC1B70;
inline constexpr uintptr_t kVtCamera = 0x62DF598;
// 3732: 0x430 (was 0x428), from a tester's "Camera: block found at" line.
inline constexpr uint32_t kCamera_Block = 0x430;
inline constexpr uint32_t kCameraBlock_Position = 0x80;
inline constexpr uint32_t kCameraBlock_Forward = 0x90;
inline constexpr uint32_t kCameraBlock_View = 0x3E0;
inline constexpr uint32_t kCameraBlock_Projection = 0x4E0;
inline constexpr uint32_t kCameraBlock_Sentinel = 0xAC0;
inline constexpr float kCameraBlockSentinelValue = 6360000.0f;

// Internal client/server messages (docs/research/troc-sintesis.md). Wire
// packet: u16 opcode | u8 slot | u16 payload_len | payload.
inline constexpr uintptr_t kClientPostPacket = 0x3BB980;    // client -> server bytes
inline constexpr uintptr_t kClientOnRecvPacket = 0x3BBD10;  // server -> client bytes
// First bytes of both functions, checked before hooking (from the AOBs).
inline constexpr uint8_t kClientPostPacketHead[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x4C, 0x89, 0x4C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x41};
inline constexpr uint8_t kClientOnRecvPacketHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24};
// At both entries: r9 = packet, [rsp+0x28] = u16 size; PostPacket r8d = session.
inline constexpr uint32_t kHookArgSizeStackOffset = 0x28;
// Static Troc handler instances (0x90 bytes each) live in this range.
inline constexpr uintptr_t kTrocInstancesBegin = 0x6EBCD10;
inline constexpr uintptr_t kTrocInstancesEnd = 0x6EF1310;
inline constexpr uint32_t kTroc_Kind = 0x08;    // u32: 4 Req, 1 Ack/Nak, 2 auth, 0x7FFFFFFE internal
inline constexpr uint32_t kTroc_Opcode = 0x0C;  // u16
// Opcodes of this build (verified against the Troc table / RTTI at runtime).
inline constexpr uint16_t kOpActorLoadDataAck = 2005;
inline constexpr uint16_t kOpRemoveActorAck = 2514;
inline constexpr uint16_t kOpMoveActorReq = 3107;
inline constexpr uint16_t kOpMoveActorAck = 2116;
inline constexpr uint16_t kOpStartActionReq = 2210;
inline constexpr uint16_t kOpStartActionAck = 3011;
inline constexpr uint16_t kOpRotateActorReq = 2660;
inline constexpr uint16_t kOpRotateActorAck = 2786;
inline constexpr uint16_t kOpUpdateWallUpDataAck = 2659;
inline constexpr uint16_t kOpUnequipItemAck = 2668;
inline constexpr uint16_t kOpOtherEquipItemAck = 2852;
inline constexpr uint16_t kOpOtherUnequipItemAck = 3172;  // u32 key | u16 slot | u32 serial

// Message layouts of this build. Measured by running the game's own Troc
// parsers (vf2) in an emulator on both builds and recording every field read
// (tools/port/troc_layout.py; table in docs/research/port-3840.md). In
// brackets: 1.0.0.2976, which the 3460/3732 ports had still assumed, so
// every MoveActorReq/StartActionReq was dropped as "wrong size" and the
// other player's copy never moved.
// MoveActorReq: 0xEE head + 10 x 28-byte history; only the head is sent.
inline constexpr size_t kMoveReqSize = 518;    // [514]
inline constexpr size_t kMoveHead = 0xEE;      // [0xEA]
inline constexpr size_t kMoveAckSplit = 0xE2;  // Ack = head[0:split] + u8 0 + head[split:]  [0xDE]
inline constexpr size_t kMoveAckSize = kMoveHead + 1;  // 239 [235]
// DoFrameEventReq: its target entries (u32 key first) close the message, each this long on the wire. The parser
// divides the rest by it: 685 on 3840/3850, 720 on 3999. The mod kept 2976's 665 since 3840, so no target was
// ever found (no "Piece 4: we hit the copy" in 400 sessions) - 12-10.
inline constexpr size_t kFrameEventEntry = 720;
inline constexpr size_t kMoveTs = 0xD4;        // u64 game ms, same offset in the Ack  [0xD5]
inline constexpr size_t kMoveParent = 0x44;    // u64 parent (horse when riding), all-FF = none  [0x8C]
inline constexpr size_t kMoveWorld = 0x8C;     // a transform nothing here needs
inline constexpr size_t kMoveWorldLen = 0x28;
// 0.5.162 (the game's own reader, exe+0x27BD660; move_parent.h): the Path comes FIRST now. +0x04 / +0x10 are
// relative to the parent, +0x4C / +0x58 the parent's own world place, and what the game plays is behind them.
inline constexpr size_t kMoveSampleRot = 0xB4;  // world rotation  [0x10]
inline constexpr size_t kMoveSamplePos = 0xC4;  // world position  [0x04]
// StartActionReq = StartActionAck size; the Req's last u8 moves to Ack +0x8E,
// so every Req offset >= 0x8E is one byte later in the Ack.
inline constexpr size_t kActionSize = 729;     // [725]
inline constexpr size_t kActionForce = 0x2D8;  // [0x2D4]
inline constexpr size_t kActionParent = 0xCE;  // u64 Req  [0x116]
inline constexpr size_t kActionTs = 0x15E;     // u64 Req  [0x15F]
inline constexpr size_t kActionKey = 0x16C;    // u32 Req, may name another actor  [0x168]
inline constexpr size_t kActionTarget = 0x170; // u32 Req, action target  [0x16C]
// [Req 0xAA u32 key: gone, 0xAA is a vec3 now]
// Two action records, one per action layer: the upper one at +0x04 (prev
// +0x04, new +0x08) and the lower one 0x45 bytes later (prev +0x49, new
// +0x4D) up to +0x8A. Same on 2976 and 3840 (troc_layout: the field list
// from +0x45 repeats the one from +0x00; enemigos-agachados-apose.md).
inline constexpr size_t kActionLowerBegin = 0x45;
inline constexpr size_t kActionLowerNew = 0x4D;
inline constexpr size_t kActionLowerEnd = 0x8A;
// RotateActorReq 176 / Ack 177: unchanged.
// UpdateWallUpDataAck: 135 [132] (3 u8 at 0x55 became u32 + 2 u8). Our copy
// is read from the client's memory with 2976 struct offsets: off until a
// tester's capture confirms the new ones.
inline constexpr size_t kWallUpAckSize = 135;
// ChangeDockingSocketByFrameEventAck: 17 [16] (u8 appended). Relay is off.
inline constexpr size_t kDockingAckSize = 17;
// ApplyActionRestrictionAck: 69 [77] (u64 +0x1C became u32 and one u32 pair
// went; the instance/hash offsets can't be told apart from types alone, the
// source key is +0x41 [0x49]). The stagger relay only uses 77-byte templates,
// so it stays off on this build until a capture shows the new offsets.
inline constexpr size_t kAarSize = 69;
inline constexpr size_t kAarSource = 0x41;  // [0x49] u32 source key (troc_layout: 3C..40 u8 x5, then 41:4)
// The shape every layout above must keep (a wrong port fails to build).
static_assert(kMoveHead + 10 * 28 == kMoveReqSize, "Move = head + 10 x 28 history");
static_assert(kAarSource + 4 == kAarSize, "ApplyActionRestriction source key ends the message");
static_assert(kMoveTs + 8 <= kMoveAckSplit && kMoveAckSplit < kMoveHead, "Move ts before the Ack's extra byte");
static_assert(kMoveParent + 8 <= 0x4C && kMoveWorld + kMoveWorldLen == kMoveSampleRot && kMoveSamplePos + 12 <= kMoveTs,
              "Move parent / transform / played place");
static_assert(kActionForce == kActionSize - 1, "StartAction force flag is the Req's last byte");
static_assert(kActionLowerEnd <= 0x8E, "the lower record sits before the Ack's extra byte");
static_assert(kActionParent >= 0x8E && kActionTarget + 4 <= kActionForce, "StartAction fields after the Ack's byte");

// Map pins (docs/research/mapa-minimapa.md §1; capture cdmp_packets_20261003-211630):
//   CreateOrChangePinMarkerAck (6 + 22 N B): 04 | u32 owner | u8 group |
//                       N x {u64 id | f32 x, y, z (world) | u8 shape | u8 colour}
//   RemovePinMarkerAck (13 B): u32 owner | u64 id | u8 group
// The owner must be the LOCAL player (anything else is ignored). The group is
// not range-checked by the client: only 0 (normal) or 1 (trace), anything
// else writes past its two lists. The server accepts shape < 14, colour < 15
// and hands out ids from 0 (lowest free); ids are only compared, so ours sits
// far outside its range. Re-sending an id moves the icon but not the stored
// position (the UI rebuilds from it), so a move is Remove + Create. Pins
// created by an Ack alone never reach the server, nor the save.
inline constexpr uint16_t kOpCreateOrChangePinMarkerAck = 2353;
inline constexpr uint16_t kOpRemovePinMarkerAck = 2842;
inline constexpr uint64_t kCoopPinId = 0x7FDD00000000F001ull;
inline constexpr uint8_t kPinGroupNormal = 0;
inline constexpr uint8_t kPinShapeCount = 14, kPinColourCount = 15;

// Minimap icon of an actor (mapa-minimapa.md §2, §4): 0x9E89C0(minimap
// component, u16* icon, u16* sub icon, u8* a, u8* b), void; component +0x08 =
// actor. Icon keys come from a table of u16 at [[[[exe+root]]+8]+0x270].
inline constexpr uintptr_t kMinimapIconDecide = 0xB8D9E0;
// UI time scale (menu_pause.h): float(views) = the first open view's timeScale, 1.0 if none;
// the frame's dt function multiplies the world's dt by it (2976: 0x35CD990, Together's research).
inline constexpr uintptr_t kUiTimeScale = 0x3AA4FD0;
inline constexpr uint8_t kUiTimeScaleHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48};
inline constexpr uint8_t kMinimapIconDecideHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x55};
inline constexpr uintptr_t kMinimapIconRoot = 0x70AA948;
inline constexpr uintptr_t kMinimapIconRootAlt = 0x70AA950;  // used under a TLS flag
inline constexpr int kMinimapIconPlayerArrow = 0x126;       // the local player's arrow
inline constexpr int kMinimapIconCompanion = 0x100;         // a mercenary in our clan
inline constexpr int kMinimapIconOutlinedArrow = 0x124;     // key 23, the co-op default
inline constexpr uint32_t kActor_Key = 0x60;                 // u32 actor key

// Server-side writer of OtherEquipItemAck (what the MMO sent to OTHER players
// when someone changed gear; docs/research/apariencia-estado-coop.md §1). It
// runs on every equip path even in single player (then it has no recipients),
// so its arguments tell us the item ids, which no packet to our own client
// carries. rcx = server actor (u32 key at +0x60), r8 = u32* serial,
// r9 = vector {item* data, u32 count at +8}, items {u32 itemKey, u16 slot, pad} (8 B).
inline constexpr uintptr_t kServerOtherEquipWriter = 0x2E3E490;
inline constexpr uint8_t kServerOtherEquipWriterHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x4C, 0x89, 0x4C,
                                                          0x24, 0x20, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x55};
inline constexpr uint32_t kServerActor_Key = 0x60;

// Server-side writer of ChangeDockingSocketByFrameEventAck (2747): the MMO's
// relay of "weapon to hand / to back" frame events to other players
// (combate-coop.md §3 and annex). rcx = server actor, r8 = FrameEventAccessor:
// u8 type +0x08 (0 = action), u8 slot +0x10, u32 action hash +0x14,
// u16 id +0x18, u32 frame-event index +0x1C.
inline constexpr uint16_t kOpChangeDockingSocketByFrameEventAck = 2135;

// Messages the MMO server sent to every nearby player ("ToNear"), the subject
// included, so the sender's own client receives exactly the bytes the others
// got (apariencia-estado-coop.md §2.1). The subject actor's key is at +0.
// Any other actor key left in a relayed message would name an unrelated actor
// of the receiver's world, so such messages are dropped. Unless the layout is
// known (`fields_known`), every byte offset is checked; that also hits floats,
// hashes and ids that happen to look like a key (the tree hook's scene id and
// quaternion: both hooks of the 6 Oct Shadow test were dropped).
struct RelayedAck {
    uint16_t op;
    bool reliable;      // state that must not get lost (sent in order)
    uint16_t size;      // exact payload size seen in the captures; 0 = not measured
    uint16_t other[3];  // fields that may hold ANOTHER actor's key (source, caster,
                        // killer); when they do, they are set to the copy. 0 = unused
    bool fields_known = false;  // +0 and other[] / none[] are the only key fields
    uint16_t none[2] = {};      // key fields that must name no actor (else dropped). 0 = unused
};
// Message ids of game build 3850 (= 3840; tools/port/check_opcodes.py checks them
// against troc_messages_<build>.csv). Until 0.5.36 these were still the 3460 ids:
// HP / buffs / death never went across, and 2386 (UpdateStageStateAck here)
// flooded the relay at ~750 packets/s, which then dropped the sender's Moves.
// Sizes: troc_layout.py 3850 (StaticStat grew 41 -> 49).
// 0.5.37: the unreliable rows (HP / regen / stat / buff level / elemental: state that
// comes many times a second) are NOT relayed. With the right ids in 0.5.36 they reached
// the copy for the first time on 3850, and in the first pair (elaina + mg, 12-06) all 5
// copy freezes (+3DC 1, copy at the origin) came right after bursts of 2376 / 2883.
// Only the reliable rows (buff on/off, death, revive, appearance, rope hook) go across.
inline constexpr bool kRelayStateAcks = false;
inline constexpr RelayedAck kRelayedAcks[] = {
    {2352, false, 92, {0x54}},              // VaryHPAck: HP; +0x54 = who caused it
    {2299, false, 90, {0x54}},              // DataDefinedRegenerateValueAck; +0x54 = source
    {2507, false, 49, {}},                  // VaryDataDefinedStaticStatAck
    {2872, true, 77, {0x18, 0x1C, 0x21}},   // ApplyBuffAck: caster, target, tagged source (0x22 = actor)
    {2696, true, 77, {0x18, 0x1C, 0x21}},   // UnapplyBuffAck
    {2316, false, 42, {}},                  // UpdateChangeBuffLevelAck
    {2800, false, 118, {0x26, 0x28}},       // UpdateElementalAck (wet, burning...); source: +0x28 on old
                                            // builds, the 3850 reader has a u32 at +0x26
    {2664, true, 19, {0x04}},               // NotifyHandleDeadAck: +0 dead (the sender), +4 killer
    {2813, true, 24, {}},                    // NotifyHandleFatalAck
    {2326, true, 20, {}},                    // NotifyHandleReviveAck
    {2563, true, 18, {}},                   // ReviveAck
    {2509, true, 279, {}},                  // CharacterCustomizationAck
    // World interactions (interacciones-mundo.md): hooking a tree with the
    // rope. Carries a scene-object id (not an actor key), same on every PC.
    // +0 who hooks | +0x04 u8 slot | +0x05 u8 type | +0x09 u8 target class (2 =
    // scene object) | +0x0A target actor (0 for a tree) | +0x0E scene id 16 B |
    // +0x1E u64 piece (made by the hooking client: local to its PC) | +0x26
    // vec3 hook point | +0x32 vec3 | +0x3E quat | +0x4E string ... (reader
    // 0xB5B710; arbol-cuerda-fallo.md).
    {2388, true, 97, {}, true, {0x0A}},     // RemoteCatchResultAck
};
inline constexpr uint16_t kOpRemoteCatchResultAck = 2388;
inline constexpr size_t kRemoteCatchSceneId = 0x0E;  // 16 B
// UpdateOnDemandGimmickAck: 04 | u32 player | u8 1 spawned / 0 unspawned |
// scene id 16 B. A tree becomes a gimmick (an actor) only near each player,
// on each PC on its own (interacciones-mundo.md §1.1).
inline constexpr uint16_t kOpUpdateOnDemandGimmickAck = 3093;
inline constexpr uintptr_t kServerDockingWriter = 0x2DB6EE0;
inline constexpr uint8_t kServerDockingWriterHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x55, 0x56, 0x57,
                                                       0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
// ActorLoadDataAck: Transform at the end (position, rotation quaternion, scale).
inline constexpr size_t kLoadRotationFromEnd = 142;

// Ledge climb-up ("WallUp") path of a character, which a remote copy needs to
// place its climb-up animation (broadcast-servidor-movimiento.md §10).
inline constexpr uint32_t kControl_MoveController = 0xC8;  // X = [CC+0xC8]
inline constexpr uint32_t kMoveController_Method = 0xF0;   // u8 active movement method
inline constexpr uint32_t kMoveController_WallUp = 0x120;  // WallUpMovementMethod*
inline constexpr uintptr_t kVtWallUpMovementMethod = 0x5B85738;
inline constexpr uint8_t kMoveMethodWallUp = 5;
inline constexpr uint32_t kControl_WallData = 0xD8;        // D = [CC+0xD8]

// PointClimbMovementMethod::Enter (vf7). Fails on a remote copy (its climb
// sensor only runs for the local character), which freezes the remote copy for
// the whole wall climb (build/research/pointclimb/informe-pointclimb.md).
inline constexpr uintptr_t kPointClimbEnter = 0x7E26D0;
inline constexpr uint8_t kPointClimbEnterHead[] = {0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x5B, 0x10, 0x49, 0x89, 0x6B, 0x18, 0x49, 0x89, 0x73, 0x20, 0x57};
// RideOn / RideOff movement methods (6 / 7): their Enter needs the rider<->
// mount link in the vehicle component, which a remote copy never gets
// (docs/research/caballo-coop.md §3.4). Same prologue for both.
// Advances the play time of one action layer of a character's control
// component (caballo-coop.md §9.1). rcx = &layer+0x18 (the playback of the
// layer's current action), xmm1-3 times, [rsp+0x28] float* rest; returns the
// time used in xmm0. Its caller 0x2329700 does not check for a null playback,
// which a network-driven horse copy has until its first action: crash at
// +0x76 reading 0x10. Nothing to advance -> return 0 (as the caller does when
// the rate is <= 0).
inline constexpr uintptr_t kActionLayerAdvance = 0x22919C0;
inline constexpr uint8_t kActionLayerAdvanceHead[] = {0x48, 0x8B, 0xC4, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, 0xC5, 0xF8, 0x29, 0x78, 0xD8};
// Advances both action layers of a character-control component
// (rcx = component; +0x08 actor; layers at +0x88 / +0x90, each with the
// playback at +0x18 and its own action chart at +0x110). Called once per
// frame from 0x863E80 at 0x8641C6, which checks every layer itself
// afterwards and ignores the return value; the out floats at rdx keep the
// caller's defaults when it is skipped. A layer with a chart and no playback
// crashes more than one function below it (live test 2026-10-03: exe+0x1F63FE6
// and exe+0x232D5FF), so the puppet's update is skipped in that state.
inline constexpr uintptr_t kActionLayersAdvance = 0x2691590;
inline constexpr uint8_t kActionLayersAdvanceHead[] = {0x48, 0x8B, 0xC4, 0x41, 0x55, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x68, 0xC5, 0xF8, 0x29, 0x70, 0xC8};
inline constexpr uint32_t kControl_Layer0 = 0x88;
inline constexpr uint32_t kLayer_Current = 0x10;  // the layer's current action
inline constexpr uint32_t kLayer_Playback = 0x18;
inline constexpr uint32_t kLayer_Chart = 0x110;
// Per-frame movement/animation step of a character, called from 0x9BB8C0
// (at 0x9BBC9A, rcx = [actor part +0x108], return value unused; the function
// has its own early return when [[rcx]+0xB8]+0x1C == 0). rcx = X with
// [X] = the character-control component (CC). Below it 0x85F000 reads
// [[CC+0x88+8*layer]+0x10]+0x116 with no null check: karna 2026-11-29 21:40:30
// crashed there ("Fault ... exe+0x85F1D6 reading 0x116") 0.5 s after an enemy
// copy loaded with no action on either layer. Not reached by the
// kActionLayersAdvance skip. Skipped for our copies in that state.
inline constexpr uintptr_t kCopyMotionStep = 0x877D10;
// 3999: same function, the prologue is compiled as mov rax,rsp + rax-relative saves.
inline constexpr uint8_t kCopyMotionStepHead[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x68, 0x18, 0x48, 0x89, 0x70, 0x20, 0x57};
// Third member of that family: bool 0x9F20F0 (rcx = X, actor = [[X+0x60]+8]) reads
// CC = [[actor+0x68]+0x40], layer [CC+0x88+8*byte [[CC+0x30]+0x1B]], its current action
// [layer+0x10] and then [current+0xDC] with no null check (karna 2026-12-03 23:10:17:
// "Fault exe+0x9D653B reading 0xDC", enemy copy 0xB01F0055 updated 0 ms before). Has a
// plain "return false" path (0x9D64E6). Returns false at once for our copies whose layer
// has no current action. Same bytes on 3840; the site check pins the read itself.
inline constexpr uintptr_t kLayerActionRead = 0x9F20F0;
inline constexpr uint8_t kLayerActionReadHead[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x18, 0x48, 0x89, 0x68, 0x20, 0x56, 0x57, 0x41, 0x54, 0x41};
// Fourth: in the layer update 0x266E710, [rsp+0x48] (an action record, null on some paths:
// 0x266EEE9 sets it to 0) is stored at layer+0x18 and then read at +0x28 with no check,
// although the code right after (0x266F64C) tests it for null (karna 2026-12-03 23:37:19:
// "Fault exe+0x266F622 reading 0x28", horse copy 0xB010F002 with no action for 6220
// steps). A mid hook at kLayerRecordSite+9 jumps past the read (+0x1B) when it is null,
// leaving [layer+0x38] 0; the game's own null path follows. Site = 0x26900B4..0x266F62F
// (on 3840 the same bytes at 0x266F724).
inline constexpr uintptr_t kLayerRecordSite = 0x26900B4;
inline constexpr uint8_t kLayerRecordSiteHead[] = {0x48, 0x8B, 0x44, 0x24, 0x48, 0x49, 0x89, 0x46, 0x18, 0x48, 0x8B, 0x44, 0x24, 0x48, 0x48, 0x8B, 0x48, 0x28, 0x0F, 0xB7, 0x41, 0x66, 0x66, 0x41, 0x89, 0x46, 0x38};
inline constexpr uint32_t kLayerRecordHookAt = 0x09;   // mov rax, [rsp+0x48] (5 bytes)
inline constexpr uint32_t kLayerRecordResume = 0x1B;   // imul rdx, r12, 0x78
// Fifth, same function: [CC+0x88+8*[[CC+0x30]+0x1B]] (the current layer), its playing
// action +0x18, read at +0x28 then +0x7E with no check (laurence 2026-12-04 21:06:18 and
// 21:13:38, 0.5.10: "Fault exe+0x266FE24 reading 0x28", rcx 0, just after enemy copies
// 0xB01F0028 / 0xB01F003E updated: a copy whose layer plays nothing). The loop right
// after (0x266FE78) already skips a layer whose +0x18 is null; the flag read there (dil)
// only picks one of two blend writes. A mid hook at +0x14 sets edi 0 and jumps to +0x1C
// when the action or its +0x28 is null.
inline constexpr uintptr_t kLayerPlaySite = 0x26908B0;
inline constexpr uint8_t kLayerPlaySiteHead[] = {0x49, 0x8B, 0x47, 0x30, 0x0F, 0xB6, 0x58, 0x1B, 0x49, 0x8B, 0x84, 0xDF, 0x88, 0x00, 0x00, 0x00,
                                                 0x48, 0x8B, 0x48, 0x18, 0x48, 0x8B, 0x41, 0x28, 0x0F, 0xB6, 0x78, 0x7E, 0x49, 0x8B, 0x4F, 0x08};
inline constexpr uint32_t kLayerPlayHookAt = 0x14;  // mov rax, [rcx+0x28]
inline constexpr uint32_t kLayerPlayResume = 0x1C;  // mov rcx, [r15+8]
// Sixth, the next function 0x2670DA0: the same read (current layer [CC+0x88+8*[[CC+0x30]+0x1B]],
// its playing action +0x18, then +0x28, then +0x7E) with no check (moka1 2026-12-06 11:37:11,
// 0.5.37: "Fault exe+0x2670DDD reading 0x28", rdx 0, 0.25 s after the other player's copy was
// loaded; the game crashed). Its loop (0x2670E26) already skips a layer whose +0x18 is null and
// bpl only picks one of two blend writes, as in the fifth. A mid hook at +0x1F sets ebp 0 and
// jumps to +0x27 when the action or its +0x28 is null.
inline constexpr uintptr_t kLayerPlaySite2 = 0x26918CE;
inline constexpr uint8_t kLayerPlaySite2Head[] = {0x48, 0x8B, 0x41, 0x30, 0x48, 0x8D, 0xB1, 0x88, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xF1,
                                                  0x44, 0x0F, 0xB6, 0x60, 0x1B, 0x4A, 0x8B, 0x84, 0xE1, 0x88, 0x00, 0x00, 0x00,
                                                  0x48, 0x8B, 0x50, 0x18, 0x48, 0x8B, 0x42, 0x28, 0x0F, 0xB6, 0x68, 0x7E, 0x48, 0x8B, 0x41, 0x08};
inline constexpr uint32_t kLayerPlay2HookAt = 0x1F;  // mov rax, [rdx+0x28]
inline constexpr uint32_t kLayerPlay2Resume = 0x27;  // mov rax, [rcx+8]
// 0.5.117: further down the kLayerPlaySite function, a blend call through [[[r15+8]+0x68]+0x170]
// (vtable +0x140, r8 = rbx) goes to 0xB16580, which reads [[rbx]+0x10]+0x11D with no check
// (MoustiKas 2026-12-17 17:19:06, 0.5.116 guest: "Fault exe+0xB1659C reading 0x11D", enemy copy
// 0xB01F000E restored to no action 73 ms before, kLayerPlaySite guard skipped on the same update;
// the game crashed). A mid hook at the site (mov rax,[r15+8]) jumps past the call to +0x21
// (mov rax,[r15]: rax is reloaded, the call's result is never used) when rbx, [rbx] or
// [[rbx]+0x10] is null - only where the game would fault anyway. Bytes unique on 4014 and 4090.
inline constexpr uintptr_t kLayerBlendCallSite = 0x2690E4C;
inline constexpr uint8_t kLayerBlendCallSiteHead[] = {0x49, 0x8B, 0x47, 0x08, 0x48, 0x8B, 0x48, 0x68, 0x48, 0x8B, 0x89, 0x70, 0x01,
                                                      0x00, 0x00, 0x48, 0x8B, 0x01, 0x4C, 0x8B, 0xCF, 0x4C, 0x8B, 0xC3, 0x49, 0x8B,
                                                      0xD4, 0xFF, 0x90, 0x40, 0x01, 0x00, 0x00};
inline constexpr uint32_t kLayerBlendCallResume = 0x21;  // mov rax, [r15]
// Seventh (0.5.45): 0xB9E430, called per entry by the loop at 0x9C32DDE (0x150-byte entries),
// takes a table pointer for the entry from 0x2529E20 and reads its +8 with no check (Azero273
// 2026-12-07 06:09 session, 0.5.43 host: "Fault exe+0xB9E4CF reading 0x8", rbx 0, 0.14 s after
// the other player's character packets went in; the game crashed). Its own "nothing to do"
// path (0xBBEA20: result 0, which the loop takes as fine) follows; rbx is loaded again before
// any later use. Caught at the fault (no patch), only for that read with rbx null.
inline constexpr uintptr_t kEntryLookupSite = 0xBBE6C6;
inline constexpr uint8_t kEntryLookupSiteHead[] = {0xFF, 0x90, 0xA0, 0x01, 0x00, 0x00, 0x88, 0x45,
                                                   0xF3, 0x0F, 0xB6, 0x53, 0x08, 0x48, 0x8B, 0xCE};
inline constexpr uint32_t kEntryLookupFaultAt = 0x09;  // movzx edx, byte [rbx+8]
inline constexpr uintptr_t kEntryLookupResume = 0xBBEA20;
inline constexpr uint8_t kEntryLookupResumeHead[] = {0x45, 0x89, 0x26, 0x80, 0x7D, 0xF3, 0x00, 0x0F, 0x84};
// 0.5.46: the cause behind the seventh. ClientSkillActorComponent (vtable 0x5B63948) keeps its
// skills at +0x58 (0x150-byte entries, count u32 at +0x60). 0x2529E20(entry) gives a skill's
// level data: by id +0xEA (table, level index +0x134) or id +0xE8 (table, level +0x144 in
// 1..max); 0 when this game has no data for it. 167 of its 450 callers use the result with no
// check. The other player's copy brought a skill this game has none for (Azero273 + rkc10
// 12-07: slot 18 -> 0xB9E4CF, then slot 24 0x9C335E0 -> 0xB9EAF0 -> "Fault exe+0xB9EB22
// reading 0x48", twice). Hooks at the entry of the two loops over the list (slots 18 and 24)
// move such entries past the count first; nothing changes for a list the game could use.
inline constexpr uintptr_t kSkillLookup = 0x2529E20;
inline constexpr uint8_t kSkillLookupHead[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB7, 0x91, 0xEA, 0x00, 0x00, 0x00};
inline constexpr uintptr_t kSkillLoopA = 0x97BF3F0;  // vtable slot 18 (thunk 0xBBCD40)
inline constexpr uint8_t kSkillLoopAHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
inline constexpr uintptr_t kSkillLoopB = 0x97C1A60;  // vtable slot 24 (thunk 0xBBCF70)
inline constexpr uint8_t kSkillLoopBHead[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x57, 0x41, 0x56, 0xB8, 0x80};
// 0.5.47: the same lookup on a skill built from incoming data, not from the list (Freelance host +
// karna 12-08 00:54, 0.5.46: "Fault exe+0xBC0995 reading 0x15", r13 0, 2.5 min after karna's character
// went in; the game crashed). 0xBA06E0 (called from 0xDD7910) builds a skill entry at [rbp-0x30]
// (0x250AD10 / 0x250B160), r13 = 0x2529E20(entry), then reads [r13+0x15] with no check. Its own error
// exits store an error code (a dword the game sets at start, 0x7033A30) to [rsi] and jump to 0xBC0B49
// (frees [rbp-0x50], returns rsi); the caller (0xDD7B2C) treats non-zero as "didn't work". Caught at the
// fault (no patch), only for that read with r13 null.
// 0.5.48: a fresh copy whose layer plays nothing yet (Justin guest + Kiara host 12-08 16:13, 0.5.47:
// "Fault exe+0xA01561 reading 0x28", rcx 0, 0.14 s after Kiara's character went in, "copy has no action
// yet"; the game crashed). 0x9E58B0 boxes the current layer's playing action ([layer+0x18], 0x9E5AFF)
// and later reads box->action->+0x28 (the action's data) with no check, four times; 0x2670590 does the
// same once. Everything read from that data is a byte or a half float (+0x14 +0x24..+0x28 +0x44 +0x45
// +0x48 +0x4E +0x58 +0x5A), so a zero page stands in for it: at the fault (no patch), the loaded
// register gets the zero page and the instruction is stepped over.
struct EmptyActionRead {
    uintptr_t rva;
    uint8_t head[4];
    uint8_t dest;   // register number (x64 order): 0 rax, 1 rcx, 7 rdi, 9 r9, 15 r15
    uint8_t base;   // register number of the null base
    uint8_t fault_addr = 0x28;   // the offset it reads at
};
inline constexpr EmptyActionRead kEmptyActionReads[] = {
    {0xA01561, {0x48, 0x8B, 0x41, 0x28}, 0, 1},   // mov rax, [rcx+0x28]
    {0xA01C99, {0x48, 0x8B, 0x41, 0x28}, 0, 1},   // mov rax, [rcx+0x28]
    {0xA01D8D, {0x4C, 0x8B, 0x49, 0x28}, 9, 1},   // mov r9, [rcx+0x28]
    {0xA01EF1, {0x4C, 0x8B, 0x49, 0x28}, 9, 1},   // mov r9, [rcx+0x28]
    {0x2691095, {0x4C, 0x8B, 0x48, 0x28}, 9, 0},  // mov r9, [rax+0x28]
    // 0.5.49 (Justin 12-08 16:38 on 0.5.48, right after the zero page was handed out once): 0x22794DE loads
    // [r15+0x28] BEFORE its own "test r15,r15 / je" (the compiler hoisted it) - with r15 null the je path
    // never uses rdi, so stepping over with the zero page lets the game's own null branch run.
    {0x2290452, {0x49, 0x8B, 0x7F, 0x28}, 7, 15}, // mov rdi, [r15+0x28]
    // 0.5.50 (presa guest + hunter host 12-08 19:20 on 0.5.49): same function, a later read of the boxed
    // action ([r12] -> rax, null): "Fault exe+0x22906EF reading 0x28". With the zero page the next
    // "cmp byte [rcx+0x7a], r14b" sees 0 = r14b (r14d zeroed at 0x2279514), so the je skips the
    // [rax+0x38] read after it.
    {0x22906EF, {0x48, 0x8B, 0x48, 0x28}, 1, 0},  // mov rcx, [rax+0x28]
    // 0.5.51 (Easter 12-08 21:07 on 0.5.50, after the zero page was handed out 3 times): the boxed action's
    // +0x18 read directly - "Fault exe+0x2290777 reading 0x18", rax 0. Only "cmp byte [rcx+0x118],0 / jl"
    // and stack math follow, then ret, so the zero page is safe.
    {0x2290777, {0x48, 0x8B, 0x48, 0x18}, 1, 0, 0x18},  // mov rcx, [rax+0x18]
    // 0.5.51, found by scanning the same function's chunks for every [r12] box read (not crashed yet):
    // both read only the float at +0x20 for sin/cos.
    {0x2290592, {0x48, 0x8B, 0x48, 0x28}, 1, 0},  // mov rcx, [rax+0x28]
    {0x2290639, {0x48, 0x8B, 0x48, 0x28}, 1, 0},  // mov rcx, [rax+0x28]
    // 0.5.106 (Codfish host 12-13 20:59:49 on 0.5.105: "Fault exe+0xA02681 reading 0x28", rax 0, 0.36 s after
    // the other player's copy went in riding, with no action yet; the game crashed). Same function as the
    // first four: the current layer's playing action ([layer+0x18], kept at [rsp+0x690]) is read at +0x28,
    // then byte +0x45, then 0x2686C90 gets r8 = &[rsp+0x690] (see kActionDataArgSite).
    {0xA02681, {0x48, 0x8B, 0x50, 0x28}, 2, 0},   // mov rdx, [rax+0x28]
};
// 0.5.106: 0x2686C90 (rcx = CC, dl = action byte +0x45, r8 = action** or null, r9 = out) tests r8 for null
// (0x26894C6, je 0x268960E) but not the action it points at: mov rax,[r8] / mov r10,[rax+0x28] at
// 0x2686D22. Reached with a null action from 0xA01FA9 (the read above). At the fault (rax null, reading
// 0x28) nothing has changed since the null test, so it resumes at the game's own r8 == 0 path.
inline constexpr uintptr_t kActionDataArgSite = 0x26894C6;
inline constexpr uint8_t kActionDataArgSiteHead[] = {0x4D, 0x85, 0xC0, 0x0F, 0x84, 0x3F, 0x01, 0x00,
                                                     0x00, 0x49, 0x8B, 0x00, 0x4C, 0x8B, 0x50, 0x28};
inline constexpr uint32_t kActionDataArgFaultAt = 0x0C;   // mov r10, [rax+0x28]
inline constexpr uintptr_t kActionDataArgResume = 0x268960E;
inline constexpr uint8_t kActionDataArgResumeHead[] = {0x48, 0x8B, 0x43, 0x08, 0x48, 0x8D, 0x50, 0x08, 0x33, 0xC9};
// 0.5.51: right after the second play guard (kLayerPlaySite2, resume +0x27 = 0x26918F5) the same function
// reads a flag through actor->+8->+0x68->+0x58->+0x48->+0x34 (bit 19 into r15b) with no checks; a fresh copy
// has nothing there (Easter guest + Angerick host 12-08 21:05 on 0.5.50: "Fault exe+0x2691901 reading 0x48",
// rax 0; hunter 19:20 "Fault exe+0x26918F5" on the same path). The flag only picks between two blend writes
// in the per-layer loop at 0x2691911, whose own checks are null-safe: at a fault on any link (base null),
// r15b = 0 and the loop starts.
struct FlagChainRead {
    uintptr_t rva;
    uint8_t head[4];
    uint8_t base;           // register number of the link that is null
    uint8_t fault_addr;     // the offset it reads at
};
inline constexpr FlagChainRead kFlagChainReads[] = {
    {0x26918F5, {0x48, 0x8B, 0x41, 0x08}, 1, 0x08},  // mov rax, [rcx+8]
    {0x26918F9, {0x48, 0x8B, 0x50, 0x68}, 0, 0x68},  // mov rdx, [rax+0x68]
    {0x26918FD, {0x48, 0x8B, 0x42, 0x58}, 2, 0x58},  // mov rax, [rdx+0x58]
    {0x2691901, {0x48, 0x8B, 0x50, 0x48}, 0, 0x48},  // mov rdx, [rax+0x48]
    {0x2691905, {0x44, 0x8B, 0x7A, 0x34}, 2, 0x34},  // mov r15d, [rdx+0x34]
};
inline constexpr uintptr_t kFlagChainLoop = 0x2691911;
inline constexpr uint8_t kFlagChainLoopHead[] = {0x40, 0x32, 0xFF};   // xor dil, dil
inline constexpr uintptr_t kSkillUseSite = 0xBC0995;
inline constexpr uint8_t kSkillUseSiteHead[] = {0x41, 0x0F, 0xB6, 0x45, 0x15, 0x41, 0xB8, 0xFF, 0xFF, 0x00, 0x00};
inline constexpr uintptr_t kSkillUseExit = 0xBC0B49;
inline constexpr uint8_t kSkillUseExitHead[] = {0x48, 0x8D, 0x3D, 0x50, 0x96, 0x15, 0x05, 0x48, 0x89, 0x7D, 0xB0};
inline constexpr uintptr_t kSkillUseErrorCode = 0x7033A30;
inline constexpr uint32_t kSkillList = 0x58;
inline constexpr uint32_t kSkillCount = 0x60;
inline constexpr uint32_t kSkillEntrySize = 0x150;
inline constexpr uintptr_t kLayerActionReadSite = 0x9F230F;
inline constexpr uint8_t kLayerActionReadSiteHead[] = {0x48, 0x8B, 0x47, 0x68, 0x48, 0x8B, 0x50, 0x40, 0x48, 0x8B, 0x42, 0x30, 0x0F, 0xB6, 0x48, 0x1B, 0x48, 0x8B, 0x84, 0xCA, 0x88, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x48, 0x10, 0xC5, 0x7A, 0x10, 0xA9, 0xDC, 0x00, 0x00, 0x00};
// Instead of skipping the whole function (0.5.4-0.5.5), its two reads of the layer's
// current action get a blank stand-in when there is none: `mov rcx,[rax+0x10]` at
// Site+0x18 (then +0xDC read) and `mov rdx,[rax+0x10]` at Site2+0x20 (then +0x117).
inline constexpr uint32_t kLayerActionReadFix1 = 0x18;  // from kLayerActionReadSite
inline constexpr uintptr_t kLayerActionReadSite2 = 0x9F2360;
inline constexpr uint8_t kLayerActionReadSite2Head[] = {0x4C, 0x8B, 0x53, 0x60, 0x49, 0x8B, 0x4A, 0x08, 0x4C, 0x8B, 0x59, 0x68, 0x4D, 0x8B, 0x43, 0x40, 0x49, 0x8B, 0x40, 0x30, 0x0F, 0xB6, 0x50, 0x1B, 0x49, 0x8B, 0x84, 0xD0, 0x88, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x50, 0x10, 0x0F, 0xB6, 0xAA, 0x17, 0x01, 0x00, 0x00};
inline constexpr uint32_t kLayerActionReadFix2 = 0x20;  // from kLayerActionReadSite2
// 0.5.104 (matth 12-13, exe+0x23A0B45 reading 0xE right after an enemy copy loaded with no move): a third read
// of the layer's current action, `mov rdx,[rcx+0x10]` (layer in rcx) at Site3+0x1B, then `test [rdx+0xE],0x18`.
inline constexpr uintptr_t kLayerActionReadSite3 = 0x23A32E6;
inline constexpr uint8_t kLayerActionReadSite3Head[] = {0x48, 0x8B, 0x4F, 0x68, 0x4C, 0x8B, 0xD0, 0x4C, 0x8B, 0x41, 0x40, 0x49, 0x8B, 0x48, 0x30, 0x0F, 0xB6, 0x51, 0x1B, 0x49, 0x8B, 0x8C, 0xD0, 0x88, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x51, 0x10, 0xF6, 0x42, 0x0E, 0x18};
inline constexpr uint32_t kLayerActionReadFix3 = 0x1B;  // from kLayerActionReadSite3
// 0.5.105 (DORLORD 12-13, exe+0x19EDD5D reading 0xFE right after an enemy copy loaded with no action): a fourth read.
// The game checks the layer's current action for null before its +0xFD read, then reads +0xFE from it unchecked:
// `mov rax,[rax+0x10]` (layer in rax, actor in rbx) at Site4+0x48, then `movzx eax,byte [rax+0xFE]`.
inline constexpr uintptr_t kLayerActionReadSite4 = 0x19F0391;
inline constexpr uint8_t kLayerActionReadSite4Head[] = {0x48, 0x8B, 0x43, 0x68, 0x48, 0x8B, 0x50, 0x40, 0x48, 0x8B, 0x42, 0x30, 0x0F, 0xB6, 0x48, 0x1B, 0x48, 0x8B, 0x84, 0xCA, 0x88, 0x00, 0x00, 0x00, 0x48, 0x83, 0x38, 0x00, 0x74, 0x22, 0x48, 0x83, 0x78, 0x08, 0x00, 0x74, 0x1B, 0x48, 0x8B, 0x48, 0x10, 0x48, 0x85, 0xC9, 0x74, 0x12, 0x80, 0xB9, 0x11, 0x01, 0x00, 0x00, 0x00, 0x74, 0x09, 0x0F, 0xB6, 0x89, 0xFD, 0x00, 0x00, 0x00, 0xEB, 0x02, 0x32, 0xC9, 0x88, 0x8F, 0xA0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x40, 0x10, 0x0F, 0xB6, 0x80, 0xFE, 0x00, 0x00, 0x00};
inline constexpr uint32_t kLayerActionReadFix4 = 0x48;  // from kLayerActionReadSite4
// 0.5.106 (Dem 12-13 21:00:15, guest, 0.5.105: "Fault exe+0xA9FF84 reading 0x115", r10 0, while the host's copy
// loaded with no action): a fifth read. In 0xA9FD40 the current action r10 = [layer+0x10] is null-checked for
// +0x111/+0x18 (A9FE9E), then read at +0x115 unchecked: `mov rcx,r10` at Site5+0x56, then
// `movzx eax,byte [r10+0x115]` (actor in r8). Every later use of r10 up to its reload (AA0144) reads +0x111,
// +0x5C, +0x115, +0x117 or +0x18; with the blank (all zero) action each takes the branch a missing action would.
inline constexpr uintptr_t kLayerActionReadSite5 = 0xAA066B;
inline constexpr uint8_t kLayerActionReadSite5Head[] = {0x49, 0x8B, 0x40, 0x68, 0x48, 0x8B, 0x48, 0x40, 0x48, 0x8B, 0x41, 0x58, 0x48, 0x8B, 0x08, 0x48, 0x8B, 0x41, 0x68, 0x48, 0x8B, 0x48, 0x40, 0x48, 0x8B, 0x81, 0x88, 0x00, 0x00, 0x00, 0x48, 0x83, 0x38, 0x00, 0x74, 0x22, 0x48, 0x83, 0x78, 0x08, 0x00, 0x74, 0x1B, 0x48, 0x8B, 0x40, 0x10, 0x48, 0x85, 0xC0, 0x74, 0x12, 0x80, 0xB8, 0x11, 0x01, 0x00, 0x00, 0x00, 0x74, 0x09, 0x0F, 0xB6, 0x88, 0x03, 0x01, 0x00, 0x00, 0xEB, 0x02, 0x32, 0xC9, 0x3A, 0xD1, 0x0F, 0x85, 0x0B, 0x01, 0x00, 0x00, 0x42, 0xC6, 0x44, 0x34, 0x20, 0x01, 0x49, 0x8B, 0xCA, 0x41, 0x0F, 0xB6, 0x82, 0x15, 0x01, 0x00, 0x00};
inline constexpr uint32_t kLayerActionReadFix5 = 0x56;  // from kLayerActionReadSite5
// 4014 (checked 12-11, docs/research/caballo-4014.md): vf7 (Enter) of the RideOn vtable 0x5B82F18 and of
// the RideOff vtable 0x5B82E78; 3850 0x7B6060 / 0x7B7030 (vtables 0x5B36238 / 0x5B36290). Same layout of
// both vtables (every slot +0x1AEC0) and same function lengths (1593 / 1716 B, only rel32s differ).
inline constexpr uintptr_t kRideOnEnter = 0x7D15C0;
inline constexpr uintptr_t kRideOffEnter = 0x7D2590;
// kRideEnter = kRideOnEnter, only so tools/port/check_heads.py checks kRideEnterHead (the shared head the
// mod compares at both); kRideOffEnterHead checks the RideOff copy of it.
inline constexpr uintptr_t kRideEnter = 0x7D15C0;
inline constexpr uint8_t kRideEnterHead[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48,
                                             0x89, 0x70, 0x18, 0x55, 0x57, 0x41, 0x54, 0x41};
inline constexpr uint8_t kRideOffEnterHead[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48,
                                                0x89, 0x70, 0x18, 0x55, 0x57, 0x41, 0x54, 0x41};
inline constexpr uint8_t kLoadKindMount = 5;  // ActorLoadDataAck +0x0D: 1 player, 5 mount
inline constexpr uint32_t kMethod_Actor = 0x20;       // movement method -> its actor
inline constexpr uint32_t kActor_OwnerUser = 0x90;    // u32 owning user key (0 = none)
// ActorLoadDataAck (both the user-owned player actor and its world body):
// world position (3 floats) sits this many bytes before the end of the payload.
inline constexpr size_t kLoadPositionFromEnd = 154;

// While a save loads the actor sits at (0, 1000, 0) before being placed.
inline constexpr float kLoadingParkHeight = 1000.0f;
inline constexpr float kLoadingParkRadius = 5.0f;


// Shared campaign progress (quest_link.cpp, docs/research/campaign-4090.md). Static work on this exe, 12-23.
inline constexpr uintptr_t kQuestAdvance = 0x2D58090;
inline constexpr uint8_t kQuestAdvanceHead[16] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41};
inline constexpr uintptr_t kQuestFinishStep = 0x2D577C0;
inline constexpr uint8_t kQuestFinishStepHead[16] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x55};
inline constexpr uintptr_t kMissionTriggerHandler = 0x30C1390;
inline constexpr uint8_t kMissionTriggerHandlerHead[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x4C};
inline constexpr uintptr_t kUserWorldHandle = 0x1A65720;
inline constexpr uint8_t kUserWorldHandleHead[16] = {0x48, 0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xDA, 0xC7, 0x44, 0x24};
inline constexpr uintptr_t kSharedLockGuard = 0x3F7200;
inline constexpr uint8_t kSharedLockGuardHead[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48};
inline constexpr uintptr_t kHandleRelease = 0x17117F0;
inline constexpr uint8_t kHandleReleaseHead[16] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48};
inline constexpr uintptr_t kHandleBaseVtable = 0x5D1A1A0;  // set before kHandleRelease, as the game does
inline constexpr uintptr_t kMissionTable = 0x70AD450;      // -> table
// (table, index) -> info, +0 = the key; loads it if needed (infos are loaded on demand and dropped after 30 s).
inline constexpr uintptr_t kMissionInfoOf = 0x54C250;
inline constexpr uint8_t kMissionInfoOfHead[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57};
inline constexpr uint32_t kMissionInfo_Children = 0x38;    // u32: how many steps this quest is made of; 0 = a step
inline constexpr uint32_t kMissionTable_ByKey = 0x58;      // hash key -> node (+4 key, +8 u16 index), same layout as below
inline constexpr uint32_t kQuestManager_UnderWay = 0x140;  // hash of steps in progress, by key
inline constexpr uint32_t kStepRecordSize = 0xD8;          // +0x28 key
inline constexpr uint32_t kStepRecord_State = 0xCD;        // u8, quest_share.h StepState
inline constexpr uint32_t kMissionInfo_BeginFirst = 0x12;  // u8
inline constexpr uint16_t kOpMissionTriggerInOutReq = 3042;

}  // namespace cdmp::game::build_4090
