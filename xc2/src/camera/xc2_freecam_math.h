// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cmath>

namespace xc2::freecam {

// Pure 6DoF camera pose & math shared by Freecam and future CameraAdapter modes.
// Coordinate convention matches XC2's ml::ScnObjCam row-vector View matrix:
//   p_view = vec4(p_world, 1) * V
// Right-handed Y-up: +X = Right, +Y = Up, -Z = Forward (columns 0, 1, 2 of V are Right, Up, Back).
struct CameraPose {
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float yaw = 0.0f;       // radians; 0 looks along -Z, +yaw turns right (+X)
    float pitch = 0.0f;     // radians; +pitch looks up (+Y), clamped to (-pi/2, +pi/2)
    float roll = 0.0f;      // radians; +roll tilts clockwise around Forward
    float fov_deg = 45.0f;  // vertical FOV in degrees
};

struct Basis3 {
    float right[3];
    float up[3];
    float forward[3];
};

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kMaxPitch = 1.55334303f;  // ~89 deg

inline float clamp_pitch(float p) {
    return std::clamp(p, -kMaxPitch, kMaxPitch);
}

inline float wrap_angle(float a) {
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

inline float dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline void cross3(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

inline bool normalize3(float v[3]) {
    const float len2 = dot3(v, v);
    if (len2 < 1e-12f || !std::isfinite(len2)) return false;
    const float inv = 1.0f / std::sqrt(len2);
    v[0] *= inv;
    v[1] *= inv;
    v[2] *= inv;
    return true;
}

inline Basis3 pose_to_basis(const CameraPose& p) {
    const float cy = std::cos(p.yaw);
    const float sy = std::sin(p.yaw);
    const float cp = std::cos(p.pitch);
    const float sp = std::sin(p.pitch);
    const float cr = std::cos(p.roll);
    const float sr = std::sin(p.roll);

    Basis3 b{};
    b.forward[0] = sy * cp;
    b.forward[1] = sp;
    b.forward[2] = -cy * cp;

    const float right0[3] = {cy, 0.0f, sy};
    float up0[3];
    cross3(right0, b.forward, up0);

    for (int i = 0; i < 3; ++i) {
        b.right[i] = right0[i] * cr + up0[i] * sr;
        b.up[i] = -right0[i] * sr + up0[i] * cr;
    }
    return b;
}

// Writes a 4x4 row-vector camera World matrix (camera-to-world) matching ml::ScnObjCam [info + 0x40..0x7f]:
//   row 0 = Right, row 1 = Up, row 2 = Back (-Forward), row 3 = +Pos (w = 1).
// ml::ScnObjCam::updateViewMatrix (f_7100bc2770) copies this to [info + 0x80] and inverts it into View at [info + 0xc0].
inline void pose_to_world_matrix(const CameraPose& p, float out_m[16]) {
    const Basis3 b = pose_to_basis(p);
    const float back[3] = {-b.forward[0], -b.forward[1], -b.forward[2]};

    out_m[0] = b.right[0];
    out_m[1] = b.right[1];
    out_m[2] = b.right[2];
    out_m[3] = 0.0f;

    out_m[4] = b.up[0];
    out_m[5] = b.up[1];
    out_m[6] = b.up[2];
    out_m[7] = 0.0f;

    out_m[8] = back[0];
    out_m[9] = back[1];
    out_m[10] = back[2];
    out_m[11] = 0.0f;

    out_m[12] = p.pos[0];
    out_m[13] = p.pos[1];
    out_m[14] = p.pos[2];
    out_m[15] = 1.0f;
}

inline bool is_valid_world_matrix(const float m[16]) {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) return false;
    }
    const float r[3] = {m[0], m[1], m[2]};
    const float u[3] = {m[4], m[5], m[6]};
    const float b[3] = {m[8], m[9], m[10]};
    if (std::fabs(dot3(r, r) - 1.0f) > 0.05f) return false;
    if (std::fabs(dot3(u, u) - 1.0f) > 0.05f) return false;
    if (std::fabs(dot3(b, b) - 1.0f) > 0.05f) return false;
    if (std::fabs(dot3(r, u)) > 0.05f) return false;
    if (std::fabs(dot3(r, b)) > 0.05f) return false;
    if (std::fabs(dot3(u, b)) > 0.05f) return false;
    return true;
}

// Extracts exact 6DoF CameraPose from a row-vector camera World matrix (ml::ScnObjCam [info + 0x40..0x7f]).
inline bool world_matrix_to_pose(const float m[16], float fov_deg, CameraPose& out) {
    if (!is_valid_world_matrix(m)) return false;

    float r[3] = {m[0], m[1], m[2]};
    float u[3] = {m[4], m[5], m[6]};
    float b[3] = {m[8], m[9], m[10]};
    if (!normalize3(r) || !normalize3(u) || !normalize3(b)) return false;

    const float fwd[3] = {-b[0], -b[1], -b[2]};
    out.pos[0] = m[12];
    out.pos[1] = m[13];
    out.pos[2] = m[14];

    out.pitch = clamp_pitch(std::asin(std::clamp(fwd[1], -1.0f, 1.0f)));
    out.yaw = std::atan2(fwd[0], -fwd[2]);

    const float right0[3] = {std::cos(out.yaw), 0.0f, std::sin(out.yaw)};
    float up0[3];
    cross3(right0, fwd, up0);
    out.roll = std::atan2(dot3(r, up0), dot3(r, right0));
    out.fov_deg = std::clamp(fov_deg, 10.0f, 120.0f);
    return true;
}

// Writes a 4x4 row-vector View matrix (world-to-camera) for future stereo/UBO patching.
inline void pose_to_view_matrix(const CameraPose& p, float out_v[16]) {
    const Basis3 b = pose_to_basis(p);
    const float back[3] = {-b.forward[0], -b.forward[1], -b.forward[2]};

    out_v[0] = b.right[0];
    out_v[1] = b.up[0];
    out_v[2] = back[0];
    out_v[3] = 0.0f;

    out_v[4] = b.right[1];
    out_v[5] = b.up[1];
    out_v[6] = back[1];
    out_v[7] = 0.0f;

    out_v[8] = b.right[2];
    out_v[9] = b.up[2];
    out_v[10] = back[2];
    out_v[11] = 0.0f;

    out_v[12] = -dot3(p.pos, b.right);
    out_v[13] = -dot3(p.pos, b.up);
    out_v[14] = -dot3(p.pos, back);
    out_v[15] = 1.0f;
}

inline bool is_valid_view_matrix(const float v[16]) {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(v[i])) return false;
    }
    const float r[3] = {v[0], v[4], v[8]};
    const float u[3] = {v[1], v[5], v[9]};
    const float b[3] = {v[2], v[6], v[10]};
    if (std::fabs(dot3(r, r) - 1.0f) > 0.05f) return false;
    if (std::fabs(dot3(u, u) - 1.0f) > 0.05f) return false;
    if (std::fabs(dot3(b, b) - 1.0f) > 0.05f) return false;
    if (std::fabs(dot3(r, u)) > 0.05f) return false;
    if (std::fabs(dot3(r, b)) > 0.05f) return false;
    if (std::fabs(dot3(u, b)) > 0.05f) return false;
    return true;
}

// Extracts exact 6DoF CameraPose from a row-vector View matrix.
inline bool view_matrix_to_pose(const float v[16], float fov_deg, CameraPose& out) {
    if (!is_valid_view_matrix(v)) return false;

    float r[3] = {v[0], v[4], v[8]};
    float u[3] = {v[1], v[5], v[9]};
    float b[3] = {v[2], v[6], v[10]};
    if (!normalize3(r) || !normalize3(u) || !normalize3(b)) return false;

    const float fwd[3] = {-b[0], -b[1], -b[2]};
    out.pos[0] = -(v[12] * r[0] + v[13] * u[0] + v[14] * b[0]);
    out.pos[1] = -(v[12] * r[1] + v[13] * u[1] + v[14] * b[1]);
    out.pos[2] = -(v[12] * r[2] + v[13] * u[2] + v[14] * b[2]);

    out.pitch = clamp_pitch(std::asin(std::clamp(fwd[1], -1.0f, 1.0f)));
    out.yaw = std::atan2(fwd[0], -fwd[2]);

    const float right0[3] = {std::cos(out.yaw), 0.0f, std::sin(out.yaw)};
    float up0[3];
    cross3(right0, fwd, up0);
    out.roll = std::atan2(dot3(r, up0), dot3(r, right0));
    out.fov_deg = std::clamp(fov_deg, 10.0f, 120.0f);
    return true;
}

struct MoveInput {
    float forward = 0.0f;  // -1..+1
    float right = 0.0f;    // -1..+1
    float up = 0.0f;       // -1..+1 (world Y)
    float yaw_delta = 0.0f;
    float pitch_delta = 0.0f;
    float roll_delta = 0.0f;
    float fov_delta = 0.0f;
    float speed = 10.0f;   // world units / sec
};

inline void step_pose(CameraPose& p, const MoveInput& in, float dt_sec) {
    p.yaw = wrap_angle(p.yaw + in.yaw_delta);
    p.pitch = clamp_pitch(p.pitch + in.pitch_delta);
    p.roll = wrap_angle(p.roll + in.roll_delta);
    p.fov_deg = std::clamp(p.fov_deg + in.fov_delta, 10.0f, 120.0f);

    if (dt_sec <= 0.0f) return;
    const Basis3 b = pose_to_basis(p);
    const float step = in.speed * dt_sec;
    for (int i = 0; i < 3; ++i) {
        p.pos[i] += (b.forward[i] * in.forward + b.right[i] * in.right) * step;
    }
    p.pos[1] += in.up * step;
}

}  // namespace xc2::freecam
