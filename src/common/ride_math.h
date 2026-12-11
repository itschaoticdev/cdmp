#pragma once
// The horse's world pose from its rider's Move (0.5.74, docs/research/caballo-4014.md).
// Since game 3840 a rider's MoveActorReq no longer carries the horse's transform in Path.world
// (it is all zero when the parent is a horse): +0x04/+0x10 hold the rider's seat offset relative
// to the horse and Path.local +0x4C/+0x58 the rider's world pose. So
//   q_horse = q_world * conj(q_seat),   p_horse = p_world - rotate(q_horse, p_seat).
// Quaternions are x, y, z, w (the game's order in Moves).
#include <cmath>
#include <optional>

namespace cdmp::ride_math {

struct V3 {
    float x = 0, y = 0, z = 0;
};
struct Q {
    float x = 0, y = 0, z = 0, w = 1;
};

inline Q mul(const Q& a, const Q& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Q conj(const Q& q) { return {-q.x, -q.y, -q.z, q.w}; }
inline V3 rotate(const Q& q, const V3& v) {
    const Q p{v.x, v.y, v.z, 0.0f};
    const Q r = mul(mul(q, p), conj(q));
    return {r.x, r.y, r.z};
}
inline float norm(const Q& q) { return std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w); }

struct Pose {
    V3 p;
    Q q;
};

// The horse's pose from the rider's world pose and seat offset; nullopt when the inputs do not
// look like that (not unit quaternions, a seat offset over 5 m, non-finite values).
inline std::optional<Pose> horse_from_rider(const Pose& rider_world, const Pose& seat) {
    for (float v : {rider_world.p.x, rider_world.p.y, rider_world.p.z, seat.p.x, seat.p.y, seat.p.z}) {
        if (!std::isfinite(v)) return std::nullopt;
    }
    if (std::fabs(norm(rider_world.q) - 1.0f) > 0.05f || std::fabs(norm(seat.q) - 1.0f) > 0.05f) return std::nullopt;
    const float seat_len = std::sqrt(seat.p.x * seat.p.x + seat.p.y * seat.p.y + seat.p.z * seat.p.z);
    if (seat_len > 5.0f) return std::nullopt;
    Pose h;
    h.q = mul(rider_world.q, conj(seat.q));
    const V3 off = rotate(h.q, seat.p);
    h.p = {rider_world.p.x - off.x, rider_world.p.y - off.y, rider_world.p.z - off.z};
    return h;
}

}  // namespace cdmp::ride_math
