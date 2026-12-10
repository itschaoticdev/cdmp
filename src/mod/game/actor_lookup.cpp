#include "mod/game/actor_lookup.h"

#include <windows.h>

#include <cmath>
#include <format>

#include "mod/game/offsets.h"
#include "mod/game/safe_memory.h"

namespace cdmp::game {
namespace {
namespace off = build_3999;

// Hash table of the ClientActorManager (same layout as the server's).
constexpr uint32_t kManager_Table = 0x08;
constexpr uint32_t kTable_BucketCount = 0x88;
constexpr uint32_t kTable_Buckets = 0x98;
constexpr uint32_t kTable_Nodes = 0xA0;
constexpr uint32_t kBucketStride = 0x100;
constexpr uint32_t kBucketMaxEntries = (kBucketStride - 8) / 8;
constexpr uint32_t kNode_Key = 0x04;
constexpr uint32_t kNode_Actor = 0x08;
// TransformSync component and its world position.
constexpr uint32_t kComponents_TransformSync = 0x1A0;
constexpr uint32_t kTransformSync_Position = 0xB4;   // vec3, local to the sector
constexpr uint32_t kTransformSync_Sector = 0xC0;     // i16 x, i16 z (1000 m sectors)
constexpr uint32_t kTransformSync_Rotation = 0xA4;   // quaternion (caballo-coop.md §5)
constexpr float kSectorSize = 1000.0f;

}  // namespace

std::optional<uintptr_t> find_actor(uint32_t key) {
    static const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (base != off::kImageBase) return std::nullopt;
    auto world = read_ptr(base + off::kWorldSystemSlot);
    if (!world) return std::nullopt;
    auto manager = read_ptr(*world + off::kWorldSystem_ActorManager);
    if (!manager) return std::nullopt;
    auto table = read_ptr(*manager + kManager_Table);
    if (!table) return std::nullopt;
    auto buckets = read<uint32_t>(*table + kTable_BucketCount);
    if (!buckets || *buckets == 0 || *buckets > (1u << 24)) return std::nullopt;
    auto bucket_base = read_ptr(*table + kTable_Buckets);
    auto nodes = read_ptr(*table + kTable_Nodes);
    if (!bucket_base || !nodes) return std::nullopt;
    const uintptr_t bucket = *bucket_base + static_cast<uintptr_t>(key % *buckets) * kBucketStride;
    auto count = read<uint32_t>(bucket);
    if (!count) return std::nullopt;
    for (uint32_t i = 0; i < *count && i < kBucketMaxEntries; ++i) {
        auto k = read<uint32_t>(bucket + 8 + i * 8);
        if (!k || *k != key) continue;
        auto idx = read<uint32_t>(bucket + 0xC + i * 8);
        if (!idx) return std::nullopt;
        auto node = read_ptr(*nodes + static_cast<uintptr_t>(*idx) * 8);
        if (!node) return std::nullopt;
        auto nk = read<uint32_t>(*node + kNode_Key);
        if (!nk || *nk != key) return std::nullopt;
        return read_ptr(*node + kNode_Actor);
    }
    return std::nullopt;
}

std::optional<proto::Vec3> actor_world_position(uint32_t key) {
    auto actor = find_actor(key);
    if (!actor) return std::nullopt;
    auto components = read_ptr(*actor + off::kActor_ComponentTable);
    if (!components) return std::nullopt;
    auto ts = read_ptr(*components + kComponents_TransformSync);
    if (!ts) return std::nullopt;
    float p[3];
    int16_t sector[2];
    if (!safe_read(*ts + kTransformSync_Position, p, sizeof p) ||
        !safe_read(*ts + kTransformSync_Sector, sector, sizeof sector)) {
        return std::nullopt;
    }
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return std::nullopt;
    return proto::Vec3{p[0] + sector[0] * kSectorSize, p[1], p[2] + sector[1] * kSectorSize};
}


std::optional<uint8_t> transform_sync_frozen(uint32_t key) {
    auto actor = find_actor(key);
    if (!actor) return std::nullopt;
    auto components = read_ptr(*actor + off::kActor_ComponentTable);
    auto ts = components ? read_ptr(*components + kComponents_TransformSync) : std::nullopt;
    if (!ts) return std::nullopt;
    return read<uint8_t>(*ts + 0x3DC);
}

std::string transform_sync_diag(uint32_t key) {
    auto actor = find_actor(key);
    if (!actor) return "no actor";
    auto components = read_ptr(*actor + off::kActor_ComponentTable);
    auto ts = components ? read_ptr(*components + kComponents_TransformSync) : std::nullopt;
    if (!ts) return "no TransformSync";
    const auto field = read<uint16_t>(*ts + 0x28);
    const auto frozen = read<uint8_t>(*ts + 0x3DC);
    const auto pending = read<uint8_t>(*ts + 0x5B8);
    const auto tick = read<uint64_t>(*ts + 0x18);
    const auto prev = read<uint64_t>(*ts + 0x5C0);
    // Other reasons a Move is ignored (broadcast-servidor-movimiento.md §2, TS::CanMove,
    // server offsets): docked to something (Docking comps+0x170, +0x18) or held
    // (Catch comps+0x70, +0x28). -1 = component missing.
    int64_t docked = -1, caught = -1;
    if (auto dock = read_ptr(*components + 0x170)) docked = static_cast<int64_t>(read<uint64_t>(*dock + 0x18).value_or(0xEE));
    if (auto c = read_ptr(*components + 0x70)) caught = static_cast<int64_t>(read<uint8_t>(*c + 0x28).value_or(0xEE));
    return std::format("TS field +28 0x{:04X} frozen +3DC {} pending +5B8 {} tick +18 {} prev-pos ts +5C0 {} | "
                       "docking+18 0x{:X} catch+28 {}",
                       field.value_or(0xEEEE), frozen.value_or(0xEE), pending.value_or(0xEE),
                       tick ? static_cast<int64_t>(*tick) : -1, prev ? static_cast<int64_t>(*prev) : -1, docked, caught);
}

std::string interp_diag(uint32_t key) {
    constexpr uint32_t kComponents_Control = 0x40;  // ClientCharacterControlActorComponent
    constexpr uint32_t kControl_Flags = 0x60;       // [CC+0x60]+0x10: bit 0 ignore net, 1 mode 3, 2 local
    constexpr uint32_t kControl_Move = 0xC8;        // mc
    constexpr uint32_t kMc_Method = 0xF0;
    constexpr uint32_t kMc_PosBuffer = 0x3D0;
    constexpr uint32_t kBuf_Done = 0x00, kBuf_Array = 0x08, kBuf_Count = 0x10, kBuf_Cap = 0x14, kBuf_Last = 0x18;
    constexpr uint32_t kSampleSize = 0xA0, kSample_Ts = 0x98;
    constexpr uint32_t kTransformSync_NetPos = 0x534;
    auto actor = find_actor(key);
    if (!actor) return "buf: no actor";
    auto components = read_ptr(*actor + off::kActor_ComponentTable);
    if (!components) return "buf: no components";
    const auto owner = read<uint32_t>(*actor + 0x90);
    auto cc = read_ptr(*components + kComponents_Control);
    if (!cc) return "buf: no CC";
    uint8_t flags = 0xEE;
    if (auto f = read_ptr(*cc + kControl_Flags)) flags = read<uint8_t>(*f + 0x10).value_or(0xEE);
    auto mc = read_ptr(*cc + kControl_Move);
    if (!mc) return std::format("buf: no mc | flags 0x{:X} owner 0x{:08X}", flags, owner.value_or(0));
    const uintptr_t b = *mc + kMc_PosBuffer;
    const auto method = read<uint8_t>(*mc + kMc_Method);
    const auto done = read<uint8_t>(b + kBuf_Done);
    const auto count = read<uint32_t>(b + kBuf_Count);
    const auto cap = read<uint32_t>(b + kBuf_Cap);
    float last[3] = {NAN, NAN, NAN};
    safe_read(b + kBuf_Last, last, sizeof last);
    const auto last_ts = read<uint64_t>(b + kBuf_Last + kSample_Ts);
    std::string samples;
    if (count && *count > 0 && *count <= 64) {
        if (auto arr = read_ptr(b + kBuf_Array)) {
            for (uint32_t i : {0u, *count - 1}) {
                float p[3] = {NAN, NAN, NAN};
                safe_read(*arr + i * kSampleSize, p, sizeof p);
                const auto ts = read<uint64_t>(*arr + i * kSampleSize + kSample_Ts);
                samples += std::format(" s{}=({:.1f}, {:.1f}, {:.1f})@{}", i, p[0], p[1], p[2],
                                       ts ? static_cast<int64_t>(*ts) : -1);
                if (*count == 1) break;
            }
        }
    }
    float net[3] = {NAN, NAN, NAN};
    if (auto ts = read_ptr(*components + kComponents_TransformSync)) safe_read(*ts + kTransformSync_NetPos, net, sizeof net);
    return std::format("buf: flags 0x{:X} owner 0x{:08X} method {} | done {} n {} cap {} last=({:.1f}, {:.1f}, {:.1f})@{}{} | "
                       "net+534 ({:.1f}, {:.1f}, {:.1f})",
                       flags, owner.value_or(0), method.value_or(0xEE), done.value_or(0xEE),
                       count ? static_cast<int64_t>(*count) : -1, cap ? static_cast<int64_t>(*cap) : -1, last[0],
                       last[1], last[2], last_ts ? static_cast<int64_t>(*last_ts) : -1, samples, net[0], net[1],
                       net[2]);
}

std::optional<proto::Quat> actor_world_rotation(uint32_t key) {
    auto actor = find_actor(key);
    if (!actor) return std::nullopt;
    auto components = read_ptr(*actor + build_3999::kActor_ComponentTable);
    if (!components) return std::nullopt;
    auto ts = read_ptr(*components + kComponents_TransformSync);
    if (!ts) return std::nullopt;
    float q[4];
    if (!safe_read(*ts + kTransformSync_Rotation, q, sizeof q)) return std::nullopt;
    const float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!std::isfinite(n) || std::fabs(n - 1.0f) > 0.02f) return std::nullopt;
    return proto::Quat{q[0], q[1], q[2], q[3]};
}

bool actor_world_transform(uint32_t key, proto::Vec3& pos, proto::Quat& rot) {
    auto actor = find_actor(key);
    if (!actor) return false;
    auto components = read_ptr(*actor + off::kActor_ComponentTable);
    if (!components) return false;
    auto ts = read_ptr(*components + kComponents_TransformSync);
    if (!ts) return false;
    float p[3], q[4];
    int16_t sector[2];
    if (!safe_read(*ts + kTransformSync_Position, p, sizeof p) ||
        !safe_read(*ts + kTransformSync_Sector, sector, sizeof sector) ||
        !safe_read(*ts + kTransformSync_Rotation, q, sizeof q)) {
        return false;
    }
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return false;
    const float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!std::isfinite(n) || std::fabs(n - 1.0f) > 0.02f) return false;
    pos = {p[0] + sector[0] * kSectorSize, p[1], p[2] + sector[1] * kSectorSize};
    rot = {q[0], q[1], q[2], q[3]};
    return true;
}

}  // namespace cdmp::game
