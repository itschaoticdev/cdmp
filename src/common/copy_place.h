#pragma once

// Where an enemy copy reads 2 s after loading, against the place its load gave.
//
// karna + Freelance 11-29 22:31-22:33 (0.4.5, 3840): 21 copies that had their
// action were removed as "went wrong (far from where it was put)". Every one of
// them read either (0, 0, 0) or an exact fraction of its place, the same on all
// three axes (0xB01F000B 1/1.226, 0xB01F000C 1/3.867, 0xB01F0017 1/9.955): the
// game had not finished placing it yet, its world position still on the way
// from the map origin. Such a copy is not somewhere else; it is looked at again.
// Only a copy that reads far away AND off that line is really elsewhere.

#include <algorithm>
#include <cmath>

#include "common/math3d.h"

namespace cdmp::copy_place {

enum class Verdict {
    Placed,        // within far_m of its place
    NotPlacedYet,  // far, but on the segment from the map origin to its place (or at the origin)
    Elsewhere,     // far and off that segment: really somewhere else
};

// Side tolerance of "on the segment": 0.5% of the place's distance from the
// origin, at least 5 m (the 11-29 reads were on the line to ~0.1%).
inline Verdict judge(const proto::Vec3& at, const proto::Vec3& place, float far_m) {
    using namespace cdmp::math;
    if (!is_finite(at) || !is_finite(place)) return Verdict::Elsewhere;
    if (length(sub(at, place)) <= far_m) return Verdict::Placed;
    const float pp = dot(place, place);
    if (pp < 1.0f) return Verdict::Elsewhere;  // a place at the origin itself: nothing to tell apart
    const float s = dot(at, place) / pp;
    if (s < -0.02f || s > 1.02f) return Verdict::Elsewhere;
    const Vec3 on = {place.x * s, place.y * s, place.z * s};
    const float side = length(sub(at, on));
    const float tol = std::max(5.0f, 0.005f * std::sqrt(pp));
    return side <= tol ? Verdict::NotPlacedYet : Verdict::Elsewhere;
}

}  // namespace cdmp::copy_place
