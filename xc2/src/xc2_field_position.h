// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cmath>

namespace xc2::game {
struct Position { float x, y, z; };
inline bool valid_position(Position p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
           std::fabs(p.x) < 1.e6f && std::fabs(p.y) < 1.e6f && std::fabs(p.z) < 1.e6f;
}
inline float distance_squared(Position a, Position b) {
    const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x*x + y*y + z*z;
}
inline bool valid_leader(bool captured, Position leader, Position control) {
    // Same controlled actor, sampled on the same tick. Reject invalid, default or stale captures.
    return captured && valid_position(leader) && valid_position(control) && distance_squared(control, {}) > 1.e-6f &&
           distance_squared(leader, {}) > 1.e-6f && distance_squared(leader, control) <= 1.f;
}
} // namespace xc2::game
