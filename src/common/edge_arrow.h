#pragma once
// Where to draw the arrow to the other player when they are off screen (0.5.88).
//
// Their name tag only shows while they are in front of the camera and on screen; after a
// respawn, a fast travel or a fight in the forest the player had no way to tell which way
// to go. No other Crimson Desert co-op mod has this (round-3 review, 12-12).
//
// Input: the other player relative to the camera, in camera axes (right, up, forward =
// depth; metres), and the screen size. Output: nothing when they are on screen; otherwise
// a point on a margin rectangle inside the screen edge and the arrow's angle (radians,
// screen space: 0 = right, pi/2 = down). Behind the camera the direction is mirrored, so
// "behind and to the left" points left and down, the way the player has to turn.
#include <cmath>
#include <optional>

namespace cdmp::edge_arrow {

struct Arrow {
    float x = 0, y = 0;  // screen pixels
    float angle = 0;     // radians, screen space (y down)
};

inline std::optional<Arrow> place(float right, float up, float depth, float p00, float p11, float width,
                                  float height, float margin = 48.0f) {
    if (!(width > 2 * margin) || !(height > 2 * margin) || !std::isfinite(right) || !std::isfinite(up) ||
        !std::isfinite(depth)) {
        return std::nullopt;
    }
    const float cx = width * 0.5f, cy = height * 0.5f;
    if (depth > 0.1f) {
        const float x = (right * p00 / depth * 0.5f + 0.5f) * width;
        const float y = (0.5f - up * p11 / depth * 0.5f) * height;
        if (x >= margin && x <= width - margin && y >= margin && y <= height - margin) return std::nullopt;
    }
    // Direction from the screen centre. Behind the camera: straight down when dead behind,
    // otherwise to the side they are on (no perspective divide: it flips behind).
    float dx = right, dy = -up;
    if (depth <= 0.1f) {
        dy = std::fabs(dy) + std::fabs(depth) * 0.25f;  // lean towards the bottom edge
        if (std::fabs(dx) < 1e-3f && dy < 1e-3f) dy = 1.0f;
    }
    if (std::fabs(dx) < 1e-6f && std::fabs(dy) < 1e-6f) dy = 1.0f;
    const float hx = cx - margin, hy = cy - margin;
    const float sx = std::fabs(dx) > 1e-6f ? hx / std::fabs(dx) : INFINITY;
    const float sy = std::fabs(dy) > 1e-6f ? hy / std::fabs(dy) : INFINITY;
    const float s = sx < sy ? sx : sy;
    Arrow a;
    a.x = cx + dx * s;
    a.y = cy + dy * s;
    a.angle = std::atan2(dy, dx);
    return a;
}

}  // namespace cdmp::edge_arrow
