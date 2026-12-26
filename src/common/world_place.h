#pragma once
// Where an actor really is, from its TransformSync component.
//
// The component holds the position and facing RELATIVE to what the actor is attached to (a mount, a seat, the
// player it is held by) and, right behind them, that parent's own place in the world. The game's reader (4090:
// exe+0x623A80) puts the two together; ours took the first part alone. Someone attached to something then read as
// (0, 0, 0): in the logs of 12-15..12-25 1431 of 1471 "impossible" reads of a host's enemies were within 100 m of
// the map origin and 11 km off, and when the first read of an enemy was one of them the host sent it, so the
// other PC had the copy at the map origin or gliding from there ("still not placed after 4 looks").
//
// Checked against the game's own function in tools/horse_sim.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "common/protocol.h"

namespace cdmp::world_place {

inline constexpr double kSectorSize = 1000.0;

// One read of the component, from kFrom on (+0xA4..+0xFB).
inline constexpr size_t kFrom = 0xA4;
#pragma pack(push, 1)
struct Raw {
    float rot[4];              // +0xA4 quaternion, relative to the parent
    float pos[3];              // +0xB4 relative to the parent, inside its sector
    int16_t sector[2];         // +0xC0 x, z (1000 m each)
    uint8_t between[0xC];      // +0xC4 (the parent's key and more: not needed)
    float parent_scale[3];     // +0xD0
    float parent_rot[4];       // +0xDC
    float parent_pos[3];       // +0xEC
    int16_t parent_sector[2];  // +0xF8
};
#pragma pack(pop)
static_assert(sizeof(Raw) == 0xFC - 0xA4);

inline bool unit(const float q[4]) {
    const float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    return std::isfinite(n) && std::fabs(n - 1.0f) <= 0.02f;
}

// Can the parent part be used? Not while the game has none in it (zeros) or it reads as garbage.
inline bool parent_ok(const Raw& r) {
    for (float s : r.parent_scale) {
        if (!std::isfinite(s) || s < 0.01f || s > 100.0f) return false;
    }
    for (float p : r.parent_pos) {
        if (!std::isfinite(p)) return false;
    }
    return unit(r.parent_rot);
}

// World position (false: not a position).
inline bool position(const Raw& r, proto::Vec3& out) {
    double v[3] = {r.pos[0] + r.sector[0] * kSectorSize, r.pos[1], r.pos[2] + r.sector[1] * kSectorSize};
    if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) return false;
    if (parent_ok(r)) {
        for (int i = 0; i < 3; ++i) v[i] *= r.parent_scale[i];
        const double x = r.parent_rot[0], y = r.parent_rot[1], z = r.parent_rot[2], w = r.parent_rot[3];
        const double tx = 2 * (y * v[2] - z * v[1]), ty = 2 * (z * v[0] - x * v[2]), tz = 2 * (x * v[1] - y * v[0]);
        const double rx = v[0] + w * tx + (y * tz - z * ty);
        const double ry = v[1] + w * ty + (z * tx - x * tz);
        const double rz = v[2] + w * tz + (x * ty - y * tx);
        v[0] = rx + r.parent_pos[0] + r.parent_sector[0] * kSectorSize;
        v[1] = ry + r.parent_pos[1];
        v[2] = rz + r.parent_pos[2] + r.parent_sector[1] * kSectorSize;
    }
    out = {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])};
    return true;
}

// World facing (false: not a rotation).
inline bool rotation(const Raw& r, proto::Quat& out) {
    if (!unit(r.rot)) return false;
    out = {r.rot[0], r.rot[1], r.rot[2], r.rot[3]};
    if (!parent_ok(r)) return true;
    const float *a = r.rot, *b = r.parent_rot;  // the game's order (4090: exe+0x3F6AD0): parent * own
    out = {b[3] * a[0] + b[0] * a[3] + b[1] * a[2] - b[2] * a[1],
           b[3] * a[1] - b[0] * a[2] + b[1] * a[3] + b[2] * a[0],
           b[3] * a[2] + b[0] * a[1] - b[1] * a[0] + b[2] * a[3],
           b[3] * a[3] - b[0] * a[0] - b[1] * a[1] - b[2] * a[2]};
    return true;
}

}  // namespace cdmp::world_place
