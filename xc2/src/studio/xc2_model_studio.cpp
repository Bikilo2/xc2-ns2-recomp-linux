// SPDX-License-Identifier: GPL-3.0-or-later
#include "studio/xc2_model_studio.h"

#include <volk.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "nxrt/gfx.h"
#include "nxrt/services.h"
#include "nxrt/log.h"
#include "nxrt/overlay_canvas.h"
#include "nxrt/play.h"
#include "ontos.h"
#include "studio/studio_shaders.inc"
#include "ui/xc2_studio_viewport_logic.h"
#include "xc2_nav_mesh.h"

// intel_tex_2 (transitive dev-encoder via xc3_model -> image_dds) ships a prebuilt /MD C++ object
// (ispc_texcomp_astc.o) for unused ASTC encoding. Ontos never encodes textures, so build_lib.ps1 strips
// those dead ASTC encoder objects and these unreachable C stubs satisfy lld-link under /MT.
extern "C" {
void pack_block_c() {}
int get_programCount() { return 0; }
void astc_rank_ispc() {}
void astc_encode_ispc() {}
}

namespace xc2::studio {
namespace {

constexpr const char* kTag = "xc2.studio";
constexpr uint32_t kViewportW = 1280;
constexpr uint32_t kViewportH = 720;
constexpr uint32_t kShadowDim = 1024;
constexpr uint32_t kPortraitDim = 160;
constexpr uint32_t kPortraitAtlasCols = 16;
constexpr uint32_t kPortraitAtlasRows = 16;
constexpr uint32_t kPortraitAtlasSlots = kPortraitAtlasCols * kPortraitAtlasRows; // 256 LRU tiles in ONE ImGui descriptor
constexpr uint32_t kPortraitAtlasDim = kPortraitDim * kPortraitAtlasCols;         // 2560x2560 RGBA8 (~25 MiB VRAM)
constexpr uint32_t kPortraitUploadsPerFrame = 4;
constexpr VkDeviceSize kPortraitByteSize = static_cast<VkDeviceSize>(kPortraitDim) * kPortraitDim * 4u;
constexpr uint32_t kUboSlots = 3;
constexpr uint32_t kUboStride = 512; // >= max(sizeof(StudioUbo)=304, minUniformBufferOffsetAlignment)
constexpr size_t kMaxResidentModels = 4;
constexpr float kPi = 3.14159265358979323846f;

struct Vec3 {
    float x = 0.f, y = 0.f, z = 0.f;
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross3(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline Vec3 norm3(Vec3 v) {
    const float l = std::sqrt(dot3(v, v));
    return l > 1e-6f ? Vec3{v.x / l, v.y / l, v.z / l} : Vec3{0.f, 1.f, 0.f};
}

using Mat4 = std::array<float, 16>;

Mat4 mat4_identity() {
    return {1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            0, 0, 0, 1};
}

Mat4 mat4_mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int c = 0; c < 4; ++c) {
        for (int row = 0; row < 4; ++row) {
            r[c * 4 + row] =
                a[0 * 4 + row] * b[c * 4 + 0] +
                a[1 * 4 + row] * b[c * 4 + 1] +
                a[2 * 4 + row] * b[c * 4 + 2] +
                a[3 * 4 + row] * b[c * 4 + 3];
        }
    }
    return r;
}

Vec3 mat4_transform_point(const Mat4& m, Vec3 p) {
    return {
        m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
        m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
        m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14],
    };
}

Mat4 mat4_look_at(Vec3 eye, Vec3 center, Vec3 up) {
    const Vec3 f = norm3(center - eye);
    const Vec3 s = norm3(cross3(f, up));
    const Vec3 u = cross3(s, f);
    Mat4 m = mat4_identity();
    m[0] = s.x;  m[4] = s.y;  m[8]  = s.z;  m[12] = -dot3(s, eye);
    m[1] = u.x;  m[5] = u.y;  m[9]  = u.z;  m[13] = -dot3(u, eye);
    m[2] = -f.x; m[6] = -f.y; m[10] = -f.z; m[14] = dot3(f, eye);
    return m;
}

// Right-handed Vulkan perspective projection (depth [0, 1], Y-flipped for Vulkan framebuffer coords).
Mat4 mat4_perspective_vk(float fovy_rad, float aspect, float znear, float zfar) {
    const float f = 1.0f / std::tan(fovy_rad * 0.5f);
    Mat4 m{};
    m[0] = f / std::max(0.25f, aspect);
    m[5] = -f;
    m[10] = zfar / (znear - zfar);
    m[11] = -1.0f;
    m[14] = (zfar * znear) / (znear - zfar);
    return m;
}

// Symmetric right-handed Vulkan orthographic projection (depth [0, 1], Y-flipped for Vulkan coords).
Mat4 mat4_ortho_vk(float half_extent, float znear, float zfar) {
    const float inv_r = 1.0f / std::max(0.05f, half_extent);
    const float inv_d = 1.0f / std::max(0.01f, zfar - znear);
    Mat4 m{};
    m[0] = inv_r;
    m[5] = -inv_r;
    m[10] = -inv_d;
    m[14] = -znear * inv_d;
    m[15] = 1.0f;
    return m;
}

struct Quat {
    float x = 0.f, y = 0.f, z = 0.f, w = 1.f;
};

struct Trs {
    Vec3 t{};
    Quat q{};
    Vec3 s{1.f, 1.f, 1.f};
};

Quat quat_norm(Quat q) {
    const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return l > 1e-6f ? Quat{q.x / l, q.y / l, q.z / l, q.w / l} : Quat{0.f, 0.f, 0.f, 1.f};
}

Quat quat_slerp_shortest(Quat a, Quat b, float w) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0.f) {
        d = -d;
        b = {-b.x, -b.y, -b.z, -b.w};
    }
    if (d > 0.9995f) {
        return quat_norm({
            a.x + (b.x - a.x) * w,
            a.y + (b.y - a.y) * w,
            a.z + (b.z - a.z) * w,
            a.w + (b.w - a.w) * w,
        });
    }
    const float theta = std::acos(std::clamp(d, -1.f, 1.f));
    const float s = std::sin(theta);
    if (s < 1e-6f) return a;
    const float wa = std::sin((1.f - w) * theta) / s;
    const float wb = std::sin(w * theta) / s;
    return quat_norm({
        a.x * wa + b.x * wb,
        a.y * wa + b.y * wb,
        a.z * wa + b.z * wb,
        a.w * wa + b.w * wb,
    });
}

Mat4 mat4_inverse_affine(const Mat4& m) {
    const float a00 = m[0], a10 = m[1], a20 = m[2];
    const float a01 = m[4], a11 = m[5], a21 = m[6];
    const float a02 = m[8], a12 = m[9], a22 = m[10];
    const float c00 = a11 * a22 - a12 * a21;
    const float c01 = a12 * a20 - a10 * a22;
    const float c02 = a10 * a21 - a11 * a20;
    const float det = a00 * c00 + a01 * c01 + a02 * c02;
    if (std::fabs(det) < 1e-10f || !std::isfinite(det)) return mat4_identity();
    const float inv_d = 1.0f / det;
    const float i00 = c00 * inv_d;
    const float i01 = (a02 * a21 - a01 * a22) * inv_d;
    const float i02 = (a01 * a12 - a02 * a11) * inv_d;
    const float i10 = c01 * inv_d;
    const float i11 = (a00 * a22 - a02 * a20) * inv_d;
    const float i12 = (a02 * a10 - a00 * a12) * inv_d;
    const float i20 = c02 * inv_d;
    const float i21 = (a01 * a20 - a00 * a21) * inv_d;
    const float i22 = (a00 * a11 - a01 * a10) * inv_d;
    const float tx = m[12], ty = m[13], tz = m[14];
    Mat4 r = mat4_identity();
    r[0] = i00; r[1] = i10; r[2]  = i20;
    r[4] = i01; r[5] = i11; r[6]  = i21;
    r[8] = i02; r[9] = i12; r[10] = i22;
    r[12] = -(i00 * tx + i01 * ty + i02 * tz);
    r[13] = -(i10 * tx + i11 * ty + i12 * tz);
    r[14] = -(i20 * tx + i21 * ty + i22 * tz);
    return r;
}

Trs mat4_to_trs(const Mat4& m) {
    Trs out{};
    out.t = {m[12], m[13], m[14]};
    Vec3 c0{m[0], m[1], m[2]};
    Vec3 c1{m[4], m[5], m[6]};
    Vec3 c2{m[8], m[9], m[10]};
    float sx = std::sqrt(dot3(c0, c0));
    float sy = std::sqrt(dot3(c1, c1));
    float sz = std::sqrt(dot3(c2, c2));
    if (sx < 1e-6f || sy < 1e-6f || sz < 1e-6f) {
        out.s = {sx, sy, sz};
        return out;
    }
    Vec3 r0 = c0 * (1.f / sx);
    Vec3 r1 = c1 * (1.f / sy);
    Vec3 r2 = c2 * (1.f / sz);
    if (dot3(cross3(r0, r1), r2) < 0.f) {
        sz = -sz;
        r2 = r2 * -1.f;
    }
    out.s = {sx, sy, sz};
    // Shepperd's method: columns r0, r1, r2 -> R(row,col): m00=r0.x, m10=r0.y, m20=r0.z, ...
    const float m00 = r0.x, m01 = r1.x, m02 = r2.x;
    const float m10 = r0.y, m11 = r1.y, m12 = r2.y;
    const float m20 = r0.z, m21 = r1.z, m22 = r2.z;
    const float tr = m00 + m11 + m22;
    Quat q{};
    if (tr > 0.f) {
        const float S = std::sqrt(tr + 1.0f) * 2.0f;
        q = {(m21 - m12) / S, (m02 - m20) / S, (m10 - m01) / S, 0.25f * S};
    } else if (m00 > m11 && m00 > m22) {
        const float S = std::sqrt(std::max(1e-8f, 1.0f + m00 - m11 - m22)) * 2.0f;
        q = {0.25f * S, (m01 + m10) / S, (m02 + m20) / S, (m21 - m12) / S};
    } else if (m11 > m22) {
        const float S = std::sqrt(std::max(1e-8f, 1.0f + m11 - m00 - m22)) * 2.0f;
        q = {(m01 + m10) / S, 0.25f * S, (m12 + m21) / S, (m02 - m20) / S};
    } else {
        const float S = std::sqrt(std::max(1e-8f, 1.0f + m22 - m00 - m11)) * 2.0f;
        q = {(m02 + m20) / S, (m12 + m21) / S, 0.25f * S, (m10 - m01) / S};
    }
    out.q = quat_norm(q);
    return out;
}

Mat4 trs_to_mat4(const Trs& tr) {
    const Quat q = quat_norm(tr.q);
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    Mat4 m = mat4_identity();
    m[0]  = (1.f - 2.f * (yy + zz)) * tr.s.x;
    m[1]  = (2.f * (xy + wz))       * tr.s.x;
    m[2]  = (2.f * (xz - wy))       * tr.s.x;
    m[4]  = (2.f * (xy - wz))       * tr.s.y;
    m[5]  = (1.f - 2.f * (xx + zz)) * tr.s.y;
    m[6]  = (2.f * (yz + wx))       * tr.s.y;
    m[8]  = (2.f * (xz + wy))       * tr.s.z;
    m[9]  = (2.f * (yz - wx))       * tr.s.z;
    m[10] = (1.f - 2.f * (xx + yy)) * tr.s.z;
    m[12] = tr.t.x;
    m[13] = tr.t.y;
    m[14] = tr.t.z;
    return m;
}

Trs trs_blend(const Trs& a, const Trs& b, float w) {
    return {
        a.t + (b.t - a.t) * w,
        quat_slerp_shortest(a.q, b.q, w),
        a.s + (b.s - a.s) * w,
    };
}

// Implicit critically-damped 2nd-order spring (unconditionally stable for any dt).
void damp_spring_1d(float& x, float& v, float target, float omega, float dt) {
    const float f = 1.0f + 2.0f * dt * omega;
    const float oo = omega * omega;
    const float hoo = dt * oo;
    const float hhoo = dt * hoo;
    const float det_inv = 1.0f / (f + hhoo);
    const float next_x = (f * x + dt * v + hhoo * target) * det_inv;
    const float next_v = (v + hoo * (target - x)) * det_inv;
    x = next_x;
    v = next_v;
}

float smoothstep01(float u) {
    u = std::clamp(u, 0.f, 1.f);
    return u * u * (3.f - 2.f * u);
}

float smootherstep01(float u) {
    u = std::clamp(u, 0.f, 1.f);
    return u * u * u * (u * (u * 6.f - 15.f) + 10.f);
}

struct StudioUbo {
    float view_proj[16];
    float light_vp[16];
    float cam_pos[4];
    float key_dir[4];
    float fill_dir[4];
    float rim_dir[4];
    float shadow_info[4]; // x=enabled, y=inv_res, z=normal_bias, w=depth_bias
    float key_color[4];   // rgb=key tint, w=env_spec_boost
    float fill_color[4];  // rgb=fill tint, w=shadow_floor_bias
    float rim_color[4];   // rgb=rim tint, w=0
    float amb_ground[4];  // rgb=hemi ground ambient, w=0
    float amb_sky[4];     // rgb=hemi sky ambient, w=0
    float theme_info[4];  // x=theme_id(0..3), y=time_sec, z=cam_yaw, w=cam_pitch
};
static_assert(sizeof(StudioUbo) == 304);

struct StudioPush {
    float model_xform[16];
    float mat_params[4];   // x=alpha_ref, y=has_normal, z=has_alpha_test, w=alpha_blend
    float base_color[4];   // rgb=tint, a=translucent_alpha
    float pbr_params[4];   // x=orm_mode, y=has_emissive, z=emissive_is_mask, w=emissive_boost
    float style_params[4]; // x=mat_class (0=def,1=skin,2=hair,3=eye,4=cloth), y=is_character, z=0, w=0
};
static_assert(sizeof(StudioPush) == 128);

struct StagePush {
    float center_rad[4];    // xyz = world center on floor, w = stage radius
    float shadow_params[4]; // x = footprint_rx, y = footprint_rz, z = pulse, w = shadow_strength
    float foot_offset[4];   // xy = live foot XZ offset from stage center, z = foot height, w = 0
};
static_assert(sizeof(StagePush) == 48);

VkFormat to_vk_format(OntosPixelFormat fmt) {
    switch (fmt) {
    case ONTOS_FMT_RGBA8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case ONTOS_FMT_BC1_UNORM:   return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case ONTOS_FMT_BC3_UNORM:   return VK_FORMAT_BC3_UNORM_BLOCK;
    case ONTOS_FMT_BC4_UNORM:   return VK_FORMAT_BC4_UNORM_BLOCK;
    case ONTOS_FMT_BC5_UNORM:   return VK_FORMAT_BC5_UNORM_BLOCK;
    case ONTOS_FMT_BC7_UNORM:   return VK_FORMAT_BC7_UNORM_BLOCK;
    default:                    return VK_FORMAT_UNDEFINED;
    }
}

void img_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect,
                 VkImageLayout from, VkImageLayout to,
                 VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                 VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = src_stage;
    b.srcAccessMask = src_access;
    b.dstStageMask = dst_stage;
    b.dstAccessMask = dst_access;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {aspect, 0, 1, 0, 1};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &di);
}

// Computes an orthonormal back-sheath transform anchored to JU_spB / JU_head when EX_back is absent
// (e.g. Blades like bl000101 / bl140101). In wp010101's folded `idle` clip, the blade lies along local Z
// (length ~1.05 m) and its flat side normal is local Y (thickness +/-0.03 m), so we align local Y to
// character `back` and angle local Z diagonally across the upper back behind the cape.
Mat4 compute_sheath_fallback_xform(const std::vector<float>& model_mats,
                                   int32_t spine_idx, int32_t head_idx, bool mirror_left = false) {
    if (spine_idx < 0 || static_cast<size_t>(spine_idx + 1) * 16u > model_mats.size())
        return mat4_identity();
    const float* sp = model_mats.data() + static_cast<size_t>(spine_idx) * 16u;
    const Vec3 p_sp{sp[12], sp[13], sp[14]};
    Vec3 up{0.f, 1.f, 0.f};
    if (head_idx >= 0 && static_cast<size_t>(head_idx + 1) * 16u <= model_mats.size()) {
        const float* hd = model_mats.data() + static_cast<size_t>(head_idx) * 16u;
        const Vec3 p_hd{hd[12], hd[13], hd[14]};
        const Vec3 d = p_hd - p_sp;
        if (dot3(d, d) > 1e-4f) up = norm3(d);
    }
    const Vec3 ref_right{1.f, 0.f, 0.f};
    const Vec3 fwd = norm3(cross3(ref_right, up));
    const Vec3 right = norm3(cross3(up, fwd));
    const Vec3 back = fwd * -1.0f;

    // Centered behind upper spine/cape; dual weapons form a clean symmetric X-cross on the back.
    const float back_off = mirror_left ? 0.25f : 0.22f;
    const Vec3 origin = p_sp + back * back_off + up * 0.04f;
    const Vec3 axis_y = back;
    const float r_sign = mirror_left ? -0.60f : 0.60f;
    const Vec3 axis_z = norm3(right * r_sign - up * 0.80f);
    const Vec3 axis_x = norm3(cross3(axis_y, axis_z));
    const Vec3 axis_z_ortho = norm3(cross3(axis_x, axis_y));

    Mat4 m = mat4_identity();
    m[0] = axis_x.x;       m[1] = axis_x.y;       m[2] = axis_x.z;
    m[4] = axis_y.x;       m[5] = axis_y.y;       m[6] = axis_y.z;
    m[8] = axis_z_ortho.x; m[9] = axis_z_ortho.y; m[10] = axis_z_ortho.z;
    m[12] = origin.x;      m[13] = origin.y;      m[14] = origin.z;
    return m;
}

// Decoded CPU payload produced on the background worker thread.
struct DecodedPart {
    OntosAsset* asset = nullptr;
    OntosAssetInfo info{};
    OntosFacialInfo facial_info{};
    std::vector<float> skin_mats;
    std::vector<float> model_mats;
    int32_t initial_clip = -1;
    ~DecodedPart() {
        if (asset) ontos_free(asset);
    }
    DecodedPart() = default;
    DecodedPart(const DecodedPart&) = delete;
    DecodedPart& operator=(const DecodedPart&) = delete;
};

struct DecodedAttach {
    std::unique_ptr<DecodedPart> part;
    Mat4 xform = mat4_identity();
    int32_t bone_idx = -1;
    int32_t ref_spine_idx = -1;
    int32_t sheath_head_idx = -1;
    bool use_sheath_fallback = false;
    bool mirror_sheath = false;
    bool fixed_xform = false; // true for dual_standalone_pair secondary weapon
};

struct DecodedBundle {
    std::string key;
    uint64_t req_gen = 0;
    std::unique_ptr<DecodedPart> main_part;
    Mat4 main_xform = mat4_identity();
    std::array<DecodedAttach, 2> attaches;
    bool lock_weapon_drawn_pose = false;
    bool hover_on_stage = false;
    bool is_character = false;
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    Vec3 head_pos{};
    bool has_head = false;
    int32_t head_bone_idx = -1;
    Vec3 rest_head_pos{};
    int32_t track_bone_idx = -1;
    Vec3 rest_track_pos{};
    bool ok = false;
};

struct FacialIds {
    // Eyelid morphs
    int32_t mabu_close_l = -1, mabu_close_r = -1;
    int32_t mabu_half_l = -1, mabu_half_r = -1;
    int32_t mabu_nirami = -1, mabu_over = -1, mabu_mabusi = -1, mabu_smile = -1;
    // Eyebrow morphs
    int32_t mayu_joy_l = -1, mayu_joy_r = -1;
    int32_t mayu_angry_l = -1, mayu_angry_r = -1;
    int32_t mayu_angryb_l = -1, mayu_angryb_r = -1;
    int32_t mayu_sad_l = -1, mayu_sad_r = -1;
    int32_t mayu_fear_l = -1, mayu_fear_r = -1;
    int32_t mayu_hi_l = -1, mayu_hi_r = -1;
    int32_t mayu_low_l = -1, mayu_low_r = -1;
    int32_t mayu_in_l = -1, mayu_in_r = -1;
    // Mouth morphs
    int32_t mouth_smile = -1, mouth_smileb = -1, mouth_smilec = -1;
    int32_t mouth_shout = -1, ex_mouth_shouta = -1;
    int32_t mouth_o = -1, mouth_shock = -1, mouth_open = -1, mouth_talk = -1;
    int32_t mouth_oko_l = -1, mouth_oko_r = -1;
    int32_t mouth_niyari_l = -1, mouth_niyari_r = -1;
    // Key FC_* facial bones (eye micro-saccades + fallback bone-only expression polish)
    int32_t fc_eye_l = -1, fc_eye_r = -1;
    int32_t fc_jaw = -1;
    int32_t fc_dim_l = -1, fc_dim_r = -1;
    int32_t fc_bwa_l = -1, fc_bwa_r = -1;
};

struct FacialState {
    uint32_t rng = 0x9E3779B9u;
    float blink_timer = 2.8f;      // seconds until next blink starts
    float blink_phase = -1.f;      // <0 = open; >=0 = active blink progress in seconds
    bool blink_double = false;     // natural quick double-blink queued
    float gaze_timer = 1.8f;       // seconds until next subtle eye saccade
    float gaze_yaw = 0.f;
    float gaze_pitch = 0.f;
    float gaze_goal_yaw = 0.f;
    float gaze_goal_pitch = 0.f;
    float breathe_phase = 0.f;     // gentle alive micro-expression breathing modulation
    float transition_rem = 0.f;    // allows smooth expression blend even when body animation is paused
    float w_close = 0.f;           // smoothed official eye_close overlay weight
    float w_battle = 0.f;          // smoothed official eye_battle overlay weight
    float w_lip = 0.f;             // smoothed official lip_talk overlay weight
    float w_surprise = 0.f;        // smoothed official surprise overlay weight
    float lip_time = 0.f;          // sample timestamp in lip_talk clip
    float bone_smile = 0.f;        // subtle FC_dim/FC_bw gentle lift for bone-only characters
    std::vector<float> cur_morphs;
    std::vector<float> prev_applied_morphs;
    bool morphs_initialized = false;
    int32_t last_raw_clip = -1;
    float last_local_time = 0.f;

    float next_rand01() {
        uint32_t x = rng ? rng : 0x6D2B79F5u;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rng = x;
        return static_cast<float>(x & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    }
};

struct GpuPart {
    OntosAsset* asset = nullptr;
    OntosFacialInfo facial_info{};
    FacialIds facial_ids{};
    nxrt::gfx::Buffer vbo;
    VkDeviceSize vbo_stride = 0; // 0 = single static VBO; >0 = kUboSlots ring VBO for live morph targets
    std::vector<OntosVertex> morphed_verts;
    std::array<bool, kUboSlots> slot_morphs_dirty = {false, false, false};
    nxrt::gfx::Buffer ibo;
    nxrt::gfx::Buffer bone_ssbo;
    uint32_t bone_count = 0;
    VkDeviceSize bone_stride = 256;
    std::vector<int32_t> bone_parents;
    std::vector<Mat4> bone_inv_binds;
    std::vector<uint32_t> bone_topo;
    std::vector<float> base_body_skin_mats;
    std::vector<float> base_body_model_mats;
    std::vector<float> cur_skin_mats;
    std::vector<float> cur_model_mats;
    std::array<bool, kUboSlots> slot_bones_dirty = {false, false, false};
    int32_t initial_clip = -1;
    std::vector<nxrt::gfx::Image> textures;
    std::vector<VkDescriptorSet> mat_sets;
    struct MatMeta {
        float base_color[4] = {1.f, 1.f, 1.f, 1.f};
        float alpha_test_ref = 0.35f;
        bool has_normal = false;
        uint8_t orm_mode = 0; // 0 = none, 1 = 3-ch SPM/PRM (R=Metal,G=Gloss,B=AO), 2 = 1-ch *_MTL, 3 = 1-ch *_SPC
        uint8_t mat_class = 0; // 0 = default/weapon/monster, 1 = skin/face, 2 = hair, 3 = eye, 4 = cloth
        bool is_character = false;
        bool has_emissive = false;
        bool emissive_is_mask = false;
        bool has_alpha_test = false;
        uint8_t alpha_blend = 0;  // 0 = opaque, 1 = alpha blend, 2 = additive
        bool double_sided = false;
        bool is_outline = false;
    };
    std::vector<MatMeta> materials;
    std::vector<OntosSubmesh> submeshes;
    uint32_t vert_count = 0;
    uint32_t clip_count = 0;
};

// A logical playable animation entry: either 1 standalone clip or a chained 2..3-stage SAR1 sequence (_00->_01->_02).
struct AnimEntry {
    std::string display_name;
    std::vector<int32_t> segments;
    std::vector<float> seg_durations;
    float total_duration = 0.f;
    bool loop = true;
};

struct AttachClipMatch {
    int32_t clip_idx = -1;
    float duration = 0.f;
    bool loop = true;
};

struct GpuAttach {
    bool active = false;
    GpuPart part;
    Mat4 xform = mat4_identity();
    int32_t bone_idx = -1;
    int32_t ref_spine_idx = -1;
    int32_t sheath_head_idx = -1;
    bool use_sheath_fallback = false;
    bool mirror_sheath = false;
    bool fixed_xform = false;
    bool hidden_pose = false;
    float duration = 0.f;
    uint32_t synced_clip_count = 0;
    std::vector<AttachClipMatch> clip_map;  // O(1) indexed by main_part raw_clip
};

struct GpuBundle {
    std::string key;
    uint64_t last_use = 0;
    GpuPart main_part;
    Mat4 main_xform = mat4_identity();
    std::array<GpuAttach, 2> attaches;
    bool lock_weapon_drawn_pose = false;
    bool hover_on_stage = false;
    float hover_phase = 0.f;
    float hover_drop = 0.f;
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    Vec3 head_pos{};
    bool has_head = false;
    int32_t head_bone_idx = -1;
    Vec3 rest_head_pos{};
    int32_t track_bone_idx = -1;
    Vec3 rest_track_pos{};
    bool is_rigged_actor = false;
    bool has_facial = false;
    FacialState facial{};
    Vec3 live_raw_delta{};
    Vec3 live_root_shift{};
    Vec3 live_world_delta{};
    Vec3 clip_strike_xz{};
    float clip_max_y = 0.f;
    std::vector<Trs> blend_from_local;
    float blend_elapsed = 0.f;
    float blend_duration = 0.f;
    bool blend_active() const {
        return blend_duration > 0.f && blend_elapsed < blend_duration && !blend_from_local.empty();
    }
    bool portrait_captured = false;
    std::vector<AnimEntry> entries;
    std::array<std::vector<int32_t>, 5> cat_entries; // indices into `entries`
    uint8_t avail_cats = 0;
    int32_t active_entry = -1;
    int8_t active_cat = -1;
    int32_t rest_return_entry = -1; // btidle (battle return after one-shot Art/Special/Hit)
    int32_t idle_base_entry = -1;   // base standing idle (or btidle when drawn-locked)
    std::vector<int32_t> idle_fidget_entries; // official uniqueA/B/C living-character idles
    bool living_idle_mode = false;
    uint32_t idle_loop_count = 0;
    size_t next_fidget_idx = 0;
    uint8_t active_stage = 0;
    float clip_time = 0.f;
    bool anim_playing = false;
};

inline std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

inline std::string strip_clip_name(const char* raw) {
    if (!raw || !raw[0]) return {};
    std::string s(raw);
    const auto dot = s.find('.');
    if (dot != std::string::npos) s.resize(dot);
    const auto us = s.find('_');
    if (us != std::string::npos && us + 1 < s.size()) {
        s = s.substr(us + 1);
    }
    // Strip optional hand prefix on weapon clips (e.g. "r_bl001001_arts_00_00" -> "bl001001_arts_00_00").
    if (s.size() > 2 && (s[0] == 'r' || s[0] == 'l' || s[0] == 'R' || s[0] == 'L') && s[1] == '_') {
        s = s.substr(2);
    }
    // Strip secondary pc/bl/en owner prefix on weapon clips (e.g. "pc000101_btidle" -> "btidle").
    if (s.size() > 9 &&
        (s.rfind("pc", 0) == 0 || s.rfind("bl", 0) == 0 || s.rfind("en", 0) == 0) &&
        s[8] == '_') {
        s = s.substr(9);
    }
    // Strip 2-digit weapon-type prefix on Driver/Blade combat clips (e.g. "01_btidle" -> "btidle", "01_arts_00_00" -> "arts_00_00").
    if (s.size() > 3 && s[0] >= '0' && s[0] <= '9' && s[1] >= '0' && s[1] <= '9' && s[2] == '_') {
        s = s.substr(3);
    }
    return s;
}

inline bool is_noise_or_placeholder_clip(const std::string& lo) {
    if (lo.empty() || lo == "fall") return true;
    static constexpr const char* kNoise[] = {
        "test", "skinline", "lip_", "eye_", "brow_", "slope", "chair", "table",
        "camp", "water", "swim", "climb", "inculde", "talk", "lure", "access",
        "send_", "uplanding", "downlanding", "jumproll", "falldead", "field_",
    };
    for (const char* kw : kNoise) {
        if (lo.find(kw) != std::string::npos) return true;
    }
    return false;
}

// Parses trailing "_00" / "_01" / "_02" stage suffix from multi-stage SAR1 clips.
// Excludes "weaponchange_00/02" so weaponchange_02 stays directly addressable as Drawn stance.
inline bool parse_stage_suffix(const std::string& sh, std::string& out_stem, int& out_stage) {
    if (sh.size() <= 3) return false;
    const size_t n = sh.size();
    if (sh[n - 3] != '_' || sh[n - 2] != '0') return false;
    const char d = sh[n - 1];
    if (d < '0' || d > '2') return false;
    const std::string stem = sh.substr(0, n - 3);
    const std::string lo = to_lower_ascii(stem);
    if (lo == "weaponchange" || lo == "change") return false;
    // Do NOT split "arts_00" itself when there is no third stage number (e.g. "arts_00" has stem "arts").
    // Real XC2 multi-stage names are "arts_00_00..02", "01_arts_00_00..02", "specialA_00..02",
    // "01_deathblow_00_00..02", "down_00..01".
    if (lo == "arts" || lo == "01_arts" || lo == "deathblow" || lo == "01_deathblow") return false;
    out_stem = stem;
    out_stage = d - '0';
    return true;
}

int8_t infer_entry_category(const GpuBundle& gb, int32_t entry_idx) {
    if (entry_idx < 0) return -1;
    for (int c = 0; c < 5; ++c) {
        const auto& v = gb.cat_entries[static_cast<size_t>(c)];
        if (std::find(v.begin(), v.end(), entry_idx) != v.end()) {
            return static_cast<int8_t>(c);
        }
    }
    return -1;
}

void classify_bundle_clips(GpuBundle& gb) {
    gb.entries.clear();
    for (auto& v : gb.cat_entries) v.clear();
    gb.avail_cats = 0;
    gb.active_entry = -1;
    gb.active_cat = -1;
    gb.rest_return_entry = -1;
    gb.idle_base_entry = -1;
    gb.idle_fidget_entries.clear();
    gb.living_idle_mode = false;
    gb.idle_loop_count = 0;
    gb.next_fidget_idx = 0;
    gb.active_stage = 0;
    if (!gb.main_part.asset || !gb.main_part.clip_count) return;

    struct RawClip {
        int32_t raw_idx;
        std::string sh;
        std::string lo;
        float dur;
    };
    std::vector<RawClip> raws;
    raws.reserve(gb.main_part.clip_count);
    for (uint32_t i = 0; i < gb.main_part.clip_count; ++i) {
        const float dur = ontos_clip_duration(gb.main_part.asset, i);
        if (dur <= 0.001f) continue;
        std::string sh = strip_clip_name(ontos_clip_name(gb.main_part.asset, i));
        if (sh.empty()) sh = "clip_" + std::to_string(i);
        std::string lo = to_lower_ascii(sh);
        if (is_noise_or_placeholder_clip(lo)) continue;
        // In Drawn Vanguard mode (bl000109.mot), exclude empty-handed field `idle` so the sword never clips.
        if (gb.lock_weapon_drawn_pose && (lo == "idle" || lo == "fld_idle" || lo == "wait")) continue;
        raws.push_back({static_cast<int32_t>(i), std::move(sh), std::move(lo), dur});
    }

    // Group SAR1 _00/_01/_02 segments sharing the same action stem.
    struct StageGroup {
        std::string display_stem;
        std::map<int, RawClip> by_stage;
    };
    std::map<std::string, StageGroup> groups;
    std::vector<RawClip> singles;
    for (const auto& rc : raws) {
        std::string stem;
        int stage = 0;
        if (parse_stage_suffix(rc.sh, stem, stage)) {
            const std::string key = to_lower_ascii(stem);
            auto& g = groups[key];
            if (g.display_stem.empty()) g.display_stem = stem;
            if (!g.by_stage.contains(stage)) g.by_stage.emplace(stage, rc);
        } else {
            singles.push_back(rc);
        }
    }

    auto make_loop_flag = [](const std::string& lo) -> bool {
        return lo == "idle" || lo == "fld_idle" || lo == "wait" || lo == "btidle" || lo == "bt_idle" ||
               lo == "btwait" || lo == "max" || lo == "walk" || lo == "run" ||
               lo.find("move") != std::string::npos || lo.find("turn") != std::string::npos;
    };

    // Emit grouped multi-stage entries (or singleton if only 1 stage existed).
    for (auto& [k, g] : groups) {
        AnimEntry ae{};
        if (g.by_stage.size() >= 2) {
            ae.display_name = g.display_stem;
            for (const auto& [st_num, rc] : g.by_stage) {
                ae.segments.push_back(rc.raw_idx);
                ae.seg_durations.push_back(rc.dur);
                ae.total_duration += rc.dur;
            }
            ae.loop = false;
        } else {
            const auto& rc = g.by_stage.begin()->second;
            ae.display_name = rc.sh;
            ae.segments.push_back(rc.raw_idx);
            ae.seg_durations.push_back(rc.dur);
            ae.total_duration = rc.dur;
            ae.loop = make_loop_flag(rc.lo);
        }
        gb.entries.push_back(std::move(ae));
    }

    for (const auto& rc : singles) {
        AnimEntry ae{};
        ae.display_name = rc.sh;
        ae.segments.push_back(rc.raw_idx);
        ae.seg_durations.push_back(rc.dur);
        ae.total_duration = rc.dur;
        ae.loop = make_loop_flag(rc.lo);
        gb.entries.push_back(std::move(ae));
    }

    // Sort entries cleanly by display name for predictable < / > stepping.
    std::stable_sort(gb.entries.begin(), gb.entries.end(),
                     [](const AnimEntry& a, const AnimEntry& b) { return a.display_name < b.display_name; });

    struct Scored { int prio; int32_t entry_idx; };
    std::array<std::vector<Scored>, 5> buckets;

    for (size_t ei = 0; ei < gb.entries.size(); ++ei) {
        const auto& ae = gb.entries[ei];
        const std::string lo = to_lower_ascii(ae.display_name);
        const int32_t idx = static_cast<int32_t>(ei);
        const bool is_chain = ae.segments.size() >= 2;

        // Category 0: Idle / Official Living-Character Fidgets (idle + uniqueA/B/C + walk/run)
        if (gb.lock_weapon_drawn_pose) {
            // In Drawn Vanguard stance (bl000109.mot), sword-ready btidle is the canonical living idle.
            if (lo == "btidle" || lo == "bt_idle") {
                buckets[0].push_back({0, idx});
                if (gb.idle_base_entry < 0) gb.idle_base_entry = idx;
            }
        } else {
            if (lo == "idle" || lo == "fld_idle" || lo == "wait") {
                buckets[0].push_back({0, idx});
                if (gb.idle_base_entry < 0) gb.idle_base_entry = idx;
            } else if (lo.rfind("unique", 0) == 0) {
                // Official XC2 .asm idle fidgets (uniqueA/B/C) live in Idle, NOT Special!
                buckets[0].push_back({2, idx});
                gb.idle_fidget_entries.push_back(idx);
            } else if (lo.find("idle") != std::string::npos && lo.find("bt") == std::string::npos) {
                buckets[0].push_back({6, idx});
            } else if (lo == "walk" || lo == "run" || lo.find("movef") != std::string::npos) {
                buckets[0].push_back({15, idx});
            }
        }

        // Category 1: Battle Idle / Support Stance (btidle, Max Affinity `max`, btstart/btend)
        if (lo == "btidle" || lo == "bt_idle" || lo == "btwait") {
            buckets[1].push_back({0, idx});
        } else if (lo == "max") {
            buckets[1].push_back({3, idx});
        } else if (lo.find("btidle") != std::string::npos) {
            buckets[1].push_back({5, idx});
        } else if (lo == "btstart" || lo == "btend" || lo.find("btmove") != std::string::npos) {
            buckets[1].push_back({10, idx});
        }

        // Category 2: Combat Arts (prefer complete 3-stage SAR1 chains!)
        if (lo.find("arts") != std::string::npos || lo.find("atk") != std::string::npos ||
            lo.find("attack") != std::string::npos) {
            buckets[2].push_back({is_chain ? 0 : 12, idx});
        }

        // Category 3: Specials (Blade Lv1-3 deathblow / Vanguard specialskill) or Monster Ecology (specialA/B/C)
        if (lo.find("deathblow") != std::string::npos || lo.find("specialskill") != std::string::npos) {
            buckets[3].push_back({is_chain ? 0 : 8, idx});
        } else if (lo.find("special") != std::string::npos) {
            buckets[3].push_back({is_chain ? 1 : 9, idx});
        } else if (lo.find("shout") != std::string::npos || lo.find("roar") != std::string::npos ||
                   lo.find("anger") != std::string::npos || lo.find("rage") != std::string::npos ||
                   lo.find("talent") != std::string::npos) {
            buckets[3].push_back({6, idx});
        }

        // Category 4: Hit / Guard / Reaction (damage, guard_00..02, chained down/bounce/knockback, dead)
        if (lo == "guard" || lo.rfind("guard_", 0) == 0) {
            buckets[4].push_back({gb.lock_weapon_drawn_pose ? 0 : 4, idx});
        } else if (lo == "damage" || lo == "dmg") {
            buckets[4].push_back({1, idx});
        } else if (lo == "down" || lo == "bounce" || lo == "knockback") {
            buckets[4].push_back({is_chain ? 2 : 4, idx});
        } else if (lo.find("damage") != std::string::npos || lo.find("dmg") != std::string::npos ||
                   lo.find("down") != std::string::npos || lo.find("blow") != std::string::npos ||
                   lo.find("dead") != std::string::npos || lo.find("defense") != std::string::npos ||
                   lo.find("reflection") != std::string::npos || lo == "rise") {
            buckets[4].push_back({8, idx});
        }
    }

    // Fallback for monsters without explicit special/ecology clips: use later arts chains.
    if (buckets[3].empty() && buckets[2].size() >= 2) {
        for (size_t k = buckets[2].size() / 2; k < buckets[2].size(); ++k) {
            buckets[3].push_back(buckets[2][k]);
        }
    }

    for (size_t c = 0; c < 5; ++c) {
        std::stable_sort(buckets[c].begin(), buckets[c].end(),
                         [](const Scored& a, const Scored& b) { return a.prio < b.prio; });
        for (const auto& s : buckets[c]) gb.cat_entries[c].push_back(s.entry_idx);
        if (!gb.cat_entries[c].empty()) gb.avail_cats |= static_cast<uint8_t>(1u << c);
    }

    // Determine auto-return resting battle pose after one-shot combat arts/specials/hits finish.
    if (!gb.cat_entries[1].empty()) {
        gb.rest_return_entry = gb.cat_entries[1].front();
    } else if (!gb.cat_entries[0].empty()) {
        gb.rest_return_entry = gb.cat_entries[0].front();
    }
    if (gb.idle_base_entry < 0 && !gb.cat_entries[0].empty()) {
        gb.idle_base_entry = gb.cat_entries[0].front();
    }

    // Match initial clip from ModelRequest to its AnimEntry.
    if (gb.main_part.initial_clip >= 0) {
        for (size_t ei = 0; ei < gb.entries.size(); ++ei) {
            for (int32_t seg : gb.entries[ei].segments) {
                if (seg == gb.main_part.initial_clip) {
                    gb.active_entry = static_cast<int32_t>(ei);
                    break;
                }
            }
            if (gb.active_entry >= 0) break;
        }
    }
    if (gb.active_entry < 0 && !gb.entries.empty()) {
        if (gb.lock_weapon_drawn_pose && !gb.cat_entries[1].empty())
            gb.active_entry = gb.cat_entries[1].front();
        else if (gb.idle_base_entry >= 0)
            gb.active_entry = gb.idle_base_entry;
        else
            gb.active_entry = 0;
    }

    gb.clip_time = 0.f;
    gb.active_stage = 0;
    gb.active_cat = infer_entry_category(gb, gb.active_entry);
    // Auto-start living breathing/fidget loop on genuine multi-frame clips (>0.10 s); keep 1-frame static assets (like wp010101 btidle 0.03 s) at 0.00 ms GPU!
    const bool multi_frame = gb.active_entry >= 0 && static_cast<size_t>(gb.active_entry) < gb.entries.size() &&
                             gb.entries[static_cast<size_t>(gb.active_entry)].total_duration > 0.10f;
    gb.anim_playing = multi_frame;
    gb.living_idle_mode = multi_frame && (gb.active_entry == gb.idle_base_entry);

    auto is_attach_loop_action = [](const std::string& act) -> bool {
        return act == "idle" || act == "fld_idle" || act == "wait" || act == "btidle" ||
               act == "bt_idle" || act == "btwait" || act == "max" || act == "walk" || act == "run";
    };

    auto parse_weapon_clip_meta = [](const char* raw, char& out_hand, std::string& out_owner, std::string& out_action) {
        out_hand = 0;
        out_owner.clear();
        out_action.clear();
        if (!raw || !raw[0]) return;
        std::string s = to_lower_ascii(raw);
        const auto dot = s.find('.');
        if (dot != std::string::npos) s.resize(dot);
        const auto us = s.find('_');
        if (us != std::string::npos && us + 1 < s.size()) {
            s = s.substr(us + 1);
        }
        if (s.size() > 2 && (s[0] == 'r' || s[0] == 'l') && s[1] == '_') {
            out_hand = s[0];
            s = s.substr(2);
        }
        if (s.size() > 9 &&
            (s.rfind("pc", 0) == 0 || s.rfind("bl", 0) == 0 || s.rfind("en", 0) == 0 || s.rfind("np", 0) == 0) &&
            s[8] == '_') {
            out_owner = s.substr(0, 8);
            s = s.substr(9);
        }
        if (s.size() > 3 && s[0] >= '0' && s[0] <= '9' && s[1] >= '0' && s[1] <= '9' && s[2] == '_') {
            s = s.substr(3);
        }
        out_action = std::move(s);
    };

    auto parse_main_owner_stem = [](const char* raw, std::string& out_owner, std::string& out_owner_alt) {
        out_owner.clear();
        out_owner_alt.clear();
        if (!raw || !raw[0]) return;
        std::string s = to_lower_ascii(raw);
        const auto dot = s.find('.');
        if (dot != std::string::npos) s.resize(dot);
        const auto us = s.find('_');
        std::string first = (us != std::string::npos) ? s.substr(0, us) : s;
        // For standalone dual weapons (wpXXXXXX_r_pc000201_arts_00_00), extract the embedded owner token.
        if (first.rfind("wp", 0) == 0 && us != std::string::npos && us + 1 < s.size()) {
            std::string rest = s.substr(us + 1);
            if (rest.size() > 2 && (rest[0] == 'r' || rest[0] == 'l') && rest[1] == '_') {
                rest = rest.substr(2);
            }
            if (rest.size() > 9 &&
                (rest.rfind("pc", 0) == 0 || rest.rfind("bl", 0) == 0 ||
                 rest.rfind("en", 0) == 0 || rest.rfind("np", 0) == 0) &&
                rest[8] == '_') {
                out_owner = rest.substr(0, 8);
                return;
            }
        }
        out_owner = first;
        // Vanguard combat motions use blXXXX09 while weapon .mot clips reference base blXXXX01.
        if (first.size() == 8 && first.rfind("bl", 0) == 0 && first[6] == '0' && first[7] == '9') {
            out_owner_alt = first.substr(0, 6) + "01";
        }
    };

    for (size_t ai = 0; ai < gb.attaches.size(); ++ai) {
        auto& att = gb.attaches[ai];
        att.clip_map.clear();
        att.synced_clip_count = 0;
        if (!att.active || !att.part.asset) continue;
        if (att.part.initial_clip >= 0) {
            att.duration = ontos_clip_duration(att.part.asset, static_cast<uint32_t>(att.part.initial_clip));
        }
        if (!att.part.clip_count || !gb.main_part.clip_count) continue;

        struct WpnClipInfo {
            int32_t idx;
            char hand;
            std::string owner;
            std::string action;
            float dur;
            bool loop;
        };
        std::vector<WpnClipInfo> wclips;
        wclips.reserve(att.part.clip_count);
        const char pref_hand = (ai == 1u) ? 'l' : 'r';

        AttachClipMatch fb_btidle{};
        AttachClipMatch fb_idle{};
        AttachClipMatch fb_init{att.part.initial_clip, att.duration, true};
        if (att.part.initial_clip >= 0) {
            const std::string init_act = to_lower_ascii(strip_clip_name(
                ontos_clip_name(att.part.asset, static_cast<uint32_t>(att.part.initial_clip))));
            fb_init.loop = is_attach_loop_action(init_act);
        }

        for (uint32_t wi = 0; wi < att.part.clip_count; ++wi) {
            const float wd = ontos_clip_duration(att.part.asset, wi);
            if (wd < 0.f) continue;  // allow 0.0f single-frame pose clips (e.g. folded idle vs deployed btidle)
            char hand = 0;
            std::string owner, action;
            parse_weapon_clip_meta(ontos_clip_name(att.part.asset, wi), hand, owner, action);
            if (action.empty()) continue;
            const bool lp = is_attach_loop_action(action);
            wclips.push_back({static_cast<int32_t>(wi), hand, owner, action, wd, lp});
            if ((action == "btidle" || action == "bt_idle") &&
                (fb_btidle.clip_idx < 0 || hand == pref_hand)) {
                fb_btidle = {static_cast<int32_t>(wi), wd, true};
            }
            if ((action == "idle" || action == "fld_idle") &&
                (fb_idle.clip_idx < 0 || hand == pref_hand)) {
                fb_idle = {static_cast<int32_t>(wi), wd, true};
            }
        }

        att.clip_map.resize(gb.main_part.clip_count, fb_init);
        for (uint32_t mi = 0; mi < gb.main_part.clip_count; ++mi) {
            const char* mraw = ontos_clip_name(gb.main_part.asset, mi);
            std::string m_owner, m_owner_alt;
            parse_main_owner_stem(mraw, m_owner, m_owner_alt);
            const std::string m_action = to_lower_ascii(strip_clip_name(mraw));
            // Alias Vanguard specialskill_XX_YY -> deathblow_XX_YY when weapon lacks specialskill_*.
            std::string m_action_alias;
            if (m_action.rfind("specialskill_", 0) == 0) {
                m_action_alias = "deathblow_" + m_action.substr(13);
            }

            // 3-tier match: (1) <owner>_<action>, (2) *_<action>, (3) btidle / idle / initial_clip
            int best_score = -1;
            AttachClipMatch best = fb_init;
            if (!m_action.empty()) {
                for (const auto& wc : wclips) {
                    const bool exact_act = (wc.action == m_action);
                    const bool alias_act = (!exact_act && !m_action_alias.empty() && wc.action == m_action_alias);
                    if (!exact_act && !alias_act) continue;
                    int score = exact_act ? 10 : 6;  // tier 2: *_<action>
                    if (!wc.owner.empty() &&
                        ((!m_owner.empty() && wc.owner == m_owner) ||
                         (!m_owner_alt.empty() && wc.owner == m_owner_alt))) {
                        score = exact_act ? 30 : 20;  // tier 1: <owner>_<action>
                    }
                    if (wc.hand == pref_hand) score += 4;
                    else if (wc.hand == 0) score += 2;
                    // Prefer genuine multi-frame weapon animations over 0-sec static placeholder clips (e.g. bl200101 in wp121001).
                    if (wc.dur > 0.05f) score += 1;
                    if (score > best_score) {
                        best_score = score;
                        best = {wc.idx, wc.dur, wc.loop};
                    }
                }
            }
            if (best_score >= 0) {
                ++att.synced_clip_count;
            } else {
                const bool combat_action =
                    gb.lock_weapon_drawn_pose ||
                    m_action.rfind("bt", 0) == 0 ||
                    m_action.find("arts") != std::string::npos ||
                    m_action.find("deathblow") != std::string::npos ||
                    m_action.find("special") != std::string::npos ||
                    m_action.find("guard") != std::string::npos ||
                    m_action.find("damage") != std::string::npos;
                if (combat_action && fb_btidle.clip_idx >= 0) best = fb_btidle;
                else if (!combat_action && fb_idle.clip_idx >= 0) best = fb_idle;
                else if (fb_btidle.clip_idx >= 0) best = fb_btidle;
                else if (fb_idle.clip_idx >= 0) best = fb_idle;
                else best = fb_init;
            }
            att.clip_map[mi] = best;
        }
    }
}

struct PortraitEntry {
    int32_t atlas_slot = -1;
    bool disk_checked = false;
    bool pending_upload = false;
    bool bake_queued = false;
    bool bake_failed = false;
    std::vector<uint8_t> rgba;
};

struct PortraitAtlasSlot {
    std::string owner_key;
    uint64_t last_used_frame = 0;
};

std::filesystem::path portrait_cache_dir() {
    static const std::filesystem::path dir = [] {
        std::error_code ec;
        const auto cwd = std::filesystem::current_path(ec);
        if (!ec) {
            const auto work_cache = cwd / "work" / "cache" / "codex_portraits";
            if (std::filesystem::exists(cwd / "work", ec)) return work_cache;
            return cwd / "cache" / "codex_portraits";
        }
        return std::filesystem::path("cache/codex_portraits");
    }();
    return dir;
}

std::string sanitize_filename(const std::string& key) {
    std::string out;
    out.reserve(key.size());
    for (char c : key) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
            out.push_back(c);
        else
            out.push_back('_');
    }
    return out;
}

bool load_portrait_from_disk(const std::string& key, std::vector<uint8_t>& out_rgba) {
    const auto path = portrait_cache_dir() / (sanitize_filename(key) + ".x2pt");
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char magic[4]{};
    uint32_t w = 0, h = 0;
    f.read(magic, 4);
    f.read(reinterpret_cast<char*>(&w), 4);
    f.read(reinterpret_cast<char*>(&h), 4);
    if (!f || std::memcmp(magic, "X2P3", 4) != 0 || w != kPortraitDim || h != kPortraitDim) return false;
    out_rgba.resize(static_cast<size_t>(w) * h * 4u);
    f.read(reinterpret_cast<char*>(out_rgba.data()), static_cast<std::streamsize>(out_rgba.size()));
    return static_cast<bool>(f);
}

void save_portrait_to_disk(const std::string& key, const std::vector<uint8_t>& rgba) {
    if (rgba.size() != static_cast<size_t>(kPortraitDim) * kPortraitDim * 4u) return;
    std::error_code ec;
    const auto dir = portrait_cache_dir();
    std::filesystem::create_directories(dir, ec);
    const auto path = dir / (sanitize_filename(key) + ".x2pt");
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return;
    const char magic[4] = {'X', '2', 'P', '3'};
    const uint32_t dim = kPortraitDim;
    f.write(magic, 4);
    f.write(reinterpret_cast<const char*>(&dim), 4);
    f.write(reinterpret_cast<const char*>(&dim), 4);
    f.write(reinterpret_cast<const char*>(rgba.data()), static_cast<std::streamsize>(rgba.size()));
}

std::unique_ptr<DecodedPart> decode_single_part(const std::string& model_path,
                                                const std::string& motion_path,
                                                const std::string& clip_suffix,
                                                const std::string& facial_motion_path = {}) {
    if (model_path.empty()) return nullptr;
    std::vector<uint8_t> wimdo, wismt, arc, mot;
    const std::string prefix = "/model/" + model_path;
    auto read_part = [&](const char* suffix, std::vector<uint8_t>& dest) {
        const auto path = prefix + suffix;
        return nxrt::services::mounted_romfs_file(path, &dest) || xc2::nav::read_archive_file(path, dest);
    };
    if (!read_part(".wimdo", wimdo)) {
        NXLOG_W(kTag, "missing %s.wimdo", prefix.c_str());
        return nullptr;
    }
    read_part(".wismt", wismt);
    read_part(".arc", arc);
    if (!motion_path.empty()) {
        xc2::nav::read_archive_file(("/model/" + motion_path + ".mot").c_str(), mot);
    }

    OntosAsset* asset = ontos_load_xc2_memory(
        wimdo.data(), wimdo.size(),
        wismt.empty() ? nullptr : wismt.data(), wismt.size(),
        arc.empty() ? nullptr : arc.data(), arc.size(),
        mot.empty() ? nullptr : mot.data(), mot.size());
    if (!asset) {
        NXLOG_W(kTag, "ontos_load_xc2_memory failed for %s: %s", model_path.c_str(), ontos_last_error());
        return nullptr;
    }

    if (!facial_motion_path.empty() && facial_motion_path != motion_path) {
        std::vector<uint8_t> fmot;
        if (xc2::nav::read_archive_file(("/model/" + facial_motion_path + ".mot").c_str(), fmot) && !fmot.empty()) {
            ontos_load_extra_mot(asset, fmot.data(), fmot.size());
        }
    }

    auto part = std::make_unique<DecodedPart>();
    part->asset = asset;
    if (ontos_get_info(asset, &part->info) != ONTOS_OK) {
        return nullptr;
    }
    ontos_get_facial_info(asset, &part->facial_info);
    const uint32_t nb = std::max(1u, part->info.bone_count);
    part->skin_mats.resize(static_cast<size_t>(nb) * 16u);
    part->model_mats.resize(static_cast<size_t>(nb) * 16u);
    if (part->info.bone_count == 0) {
        auto id = mat4_identity();
        std::memcpy(part->skin_mats.data(), id.data(), 64);
        std::memcpy(part->model_mats.data(), id.data(), 64);
    } else {
        int32_t clip = -1;
        if (!clip_suffix.empty() && part->info.clip_count > 0) {
            clip = ontos_find_clip(asset, clip_suffix.c_str());
            if (clip < 0 && clip_suffix == "btidle") {
                clip = ontos_find_clip(asset, "idle");
            } else if (clip < 0 && clip_suffix == "idle") {
                clip = ontos_find_clip(asset, "btidle");
            }
        }
        part->initial_clip = clip;
        if (ontos_eval_pose(asset, clip, 0.0f, part->skin_mats.data(), part->model_mats.data(),
                            part->info.bone_count) != ONTOS_OK) {
            part->initial_clip = -1;
            ontos_eval_pose(asset, -1, 0.0f, part->skin_mats.data(), part->model_mats.data(),
                            part->info.bone_count);
        }
    }
    return part;
}

void compute_skinned_bounds(const DecodedPart& part, Vec3& out_min, Vec3& out_max) {
    Vec3 mn{1e9f, 1e9f, 1e9f};
    Vec3 mx{-1e9f, -1e9f, -1e9f};
    const uint32_t nb = std::max(1u, part.info.bone_count);
    bool any = false;
    for (uint32_t si = 0; si < part.info.submesh_count; ++si) {
        const auto& sm = part.info.submeshes[si];
        if (!sm.is_base_lod) continue;
        if (sm.material_index < part.info.material_count && part.info.materials[sm.material_index].is_outline)
            continue;
        const uint32_t step = sm.vertex_count > 4000 ? 4u : 1u;
        for (uint32_t vi = 0; vi < sm.vertex_count; vi += step) {
            const auto& v = part.info.vertices[sm.vertex_offset + vi];
            const float wsum = v.bone_weights[0] + v.bone_weights[1] + v.bone_weights[2] + v.bone_weights[3];
            Vec3 p{v.pos[0], v.pos[1], v.pos[2]};
            if (part.info.bone_count > 0 && wsum > 0.001f) {
                Vec3 acc{0, 0, 0};
                for (int k = 0; k < 4; ++k) {
                    if (v.bone_weights[k] <= 0.f) continue;
                    const uint32_t bi = std::min<uint32_t>(v.bone_indices[k], nb - 1u);
                    Mat4 m{};
                    std::memcpy(m.data(), part.skin_mats.data() + static_cast<size_t>(bi) * 16u, 64);
                    acc = acc + mat4_transform_point(m, p) * (v.bone_weights[k] / wsum);
                }
                p = acc;
            }
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
            mn.x = std::min(mn.x, p.x); mn.y = std::min(mn.y, p.y); mn.z = std::min(mn.z, p.z);
            mx.x = std::max(mx.x, p.x); mx.y = std::max(mx.y, p.y); mx.z = std::max(mx.z, p.z);
            any = true;
        }
    }
    if (!any) {
        mn = {part.info.bounds_min[0], part.info.bounds_min[1], part.info.bounds_min[2]};
        mx = {part.info.bounds_max[0], part.info.bounds_max[1], part.info.bounds_max[2]};
    }
    if (mx.x <= mn.x || mx.y <= mn.y || mx.z <= mn.z) {
        mn = {-1.f, 0.f, -1.f};
        mx = {1.f, 2.f, 1.f};
    }
    out_min = mn;
    out_max = mx;
}

class StudioState {
public:
    void init() {
        std::lock_guard<std::mutex> lk(mu_);
        if (initialized_) return;
        initialized_ = true;
        stop_worker_ = false;
        worker_ = std::thread([this] { worker_loop(); });
        hook_token_ = nxrt::gfx::register_pre_canvas_render_hook(
            [this](nxrt::gfx::Device& dev, void* vk_cmd, uint32_t slot) {
                on_pre_canvas_render(dev, static_cast<VkCommandBuffer>(vk_cmd), slot);
            });
        NXLOG_I(kTag, "Ontos StudioViewport initialized (version %s)", ontos_version());
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!initialized_) return;
            initialized_ = false;
            stop_worker_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
        if (shot_writer_.joinable()) shot_writer_.join();
        if (hook_token_) {
            nxrt::gfx::unregister_pre_canvas_render_hook(hook_token_);
            hook_token_ = 0;
        }
        if (dev_) {
            destroy_gpu(*dev_);
            dev_ = nullptr;
        }
    }

    void set_active(bool active) {
        const bool prev = active_.exchange(active, std::memory_order_acq_rel);
        if (!active && prev) {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = gpu_cache_.find(active_gpu_key_);
            if (it != gpu_cache_.end()) it->second->anim_playing = false;
            cam_moving_ = false;
            resonance_active_ = false;
            resonance_orbit_ = false;
        } else if (active && !prev) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = gpu_cache_.find(active_gpu_key_);
                if (it != gpu_cache_.end()) {
                    auto& b = *it->second;
                    if (b.active_entry >= 0 && static_cast<size_t>(b.active_entry) < b.entries.size() &&
                        b.entries[static_cast<size_t>(b.active_entry)].total_duration > 0.10f) {
                        b.anim_playing = true;
                    }
                }
            }
            dirty_.store(true, std::memory_order_release);
            cv_.notify_one();
        }
    }

    void tick(float dt_sec) {
        if (!active_.load(std::memory_order_acquire)) return;
        const float dt = std::clamp(dt_sec, 0.f, 0.1f);
        std::lock_guard<std::mutex> lk(mu_);

        auto it = gpu_cache_.find(active_gpu_key_);
        GpuBundle* active_b = (it != gpu_cache_.end()) ? it->second.get() : nullptr;

        bool any_motion = false;

        // 1) Advance Resonance choreographed reveal / gentle cinematic orbit (yields on manual drag).
        if (active_b && camera_mode_ == CameraMode::Resonance) {
            if (resonance_active_) {
                resonance_t_ = std::min(1.0f, resonance_t_ + dt / 3.2f);
                const float u_arc = smoothstep01(resonance_t_);
                const float u_pull = smootherstep01(std::clamp((resonance_t_ - 0.14f) / 0.86f, 0.f, 1.f));
                cam_target_ = res_start_target_ + (res_end_target_ - res_start_target_) * u_pull;
                cam_yaw_ = res_start_yaw_ + (res_end_yaw_ - res_start_yaw_) * u_arc;
                cam_pitch_ = res_start_pitch_ + (res_end_pitch_ - res_start_pitch_) * u_pull;
                cam_dist_ = res_start_dist_ + (res_end_dist_ - res_start_dist_) * u_pull;
                goal_target_ = cam_target_;
                goal_yaw_ = cam_yaw_;
                goal_pitch_ = cam_pitch_;
                goal_dist_ = cam_dist_;
                cam_moving_ = false;
                any_motion = true;
                if (resonance_t_ >= 1.0f) {
                    resonance_active_ = false;
                    resonance_orbit_ = true;
                }
            } else if (resonance_orbit_ && (active_b->anim_playing || active_b->hover_on_stage)) {
                cam_yaw_ += 0.14f * dt;
                goal_yaw_ = cam_yaw_;
                any_motion = true;
            }
        }

        // 2) Smooth 0.25 s inertial camera damping (stops marking dirty once settled -> 0.00 ms GPU).
        if (cam_moving_) {
            const float k = 1.0f - std::exp(-16.0f * dt);
            cam_yaw_ += (goal_yaw_ - cam_yaw_) * k;
            cam_pitch_ += (goal_pitch_ - cam_pitch_) * k;
            cam_dist_ += (goal_dist_ - cam_dist_) * k;
            cam_target_ = cam_target_ + (goal_target_ - cam_target_) * k;

            const float eps_pos = std::max(1e-4f, model_radius_ * 2e-4f);
            const Vec3 dtgt = goal_target_ - cam_target_;
            const bool done = std::fabs(goal_yaw_ - cam_yaw_) < 2e-4f &&
                              std::fabs(goal_pitch_ - cam_pitch_) < 2e-4f &&
                              std::fabs(goal_dist_ - cam_dist_) < eps_pos &&
                              std::sqrt(dot3(dtgt, dtgt)) < eps_pos;
            if (done) {
                cam_yaw_ = goal_yaw_;
                cam_pitch_ = goal_pitch_;
                cam_dist_ = goal_dist_;
                cam_target_ = goal_target_;
                cam_moving_ = false;
            }
            any_motion = true;
        }

        if (!active_b) {
            if (any_motion) dirty_.store(true, std::memory_order_release);
            return;
        }
        GpuBundle& b = *active_b;

        if (b.hover_on_stage) {
            b.hover_phase = std::fmod(b.hover_phase + dt * 1.65f, 2.0f * kPi);
            any_motion = true;
        }

        // 3) Advance live .mot playback + 0.25–0.36 s local-TRS pose crossfade on transitions.
        if (b.anim_playing && b.active_entry >= 0 && static_cast<size_t>(b.active_entry) < b.entries.size() &&
            b.main_part.asset) {
            const auto& ae = b.entries[static_cast<size_t>(b.active_entry)];
            if (ae.total_duration > 0.001f) {
                if (b.blend_active()) {
                    b.blend_elapsed += dt;
                    if (b.blend_elapsed >= b.blend_duration) {
                        b.blend_duration = 0.f;
                        b.blend_from_local.clear();
                    }
                }
                b.clip_time += dt;
                if (b.clip_time >= ae.total_duration) {
                    if (b.living_idle_mode && b.idle_base_entry >= 0 &&
                        static_cast<size_t>(b.idle_base_entry) < b.entries.size()) {
                        if (b.active_entry == b.idle_base_entry) {
                            b.clip_time = std::fmod(b.clip_time, ae.total_duration);
                            if (!b.idle_fidget_entries.empty() && ++b.idle_loop_count >= 2u) {
                                // Official XC2 living-character idle: after 2 base idle cycles, blend into next uniqueA/B/C!
                                begin_pose_blend_locked(b, 0.28f);
                                b.idle_loop_count = 0;
                                b.active_entry = b.idle_fidget_entries[b.next_fidget_idx % b.idle_fidget_entries.size()];
                                b.next_fidget_idx = (b.next_fidget_idx + 1u) % b.idle_fidget_entries.size();
                                b.active_cat = 0;
                                b.clip_time = 0.f;
                                b.active_stage = 0;
                            }
                        } else {
                            // Finished uniqueA/B/C fidget -> smoothly crossfade back to base idle breathing!
                            begin_pose_blend_locked(b, 0.28f);
                            b.active_entry = b.idle_base_entry;
                            b.active_cat = 0;
                            b.idle_loop_count = 0;
                            b.clip_time = 0.f;
                            b.active_stage = 0;
                        }
                    } else if (ae.loop) {
                        b.clip_time = std::fmod(b.clip_time, ae.total_duration);
                    } else if (b.rest_return_entry >= 0 && b.rest_return_entry != b.active_entry &&
                               static_cast<size_t>(b.rest_return_entry) < b.entries.size()) {
                        // Multi-stage Art / Special / Hit finished -> graceful 0.26-0.36 s crossfade back to btidle!
                        const float hdisp = std::hypot(b.live_raw_delta.x, b.live_raw_delta.z);
                        const float blend_dur = std::clamp(0.26f + hdisp * 0.04f, 0.26f, 0.36f);
                        begin_pose_blend_locked(b, blend_dur);
                        b.active_entry = b.rest_return_entry;
                        b.active_cat = infer_entry_category(b, b.active_entry);
                        b.clip_time = 0.f;
                        b.active_stage = 0;
                        scan_clip_strike_apex_locked(b);
                    } else {
                        b.clip_time = std::fmod(b.clip_time, ae.total_duration);
                    }
                }
                eval_bundle_pose_locked(b);
                any_motion = true;
            }
        }

        // 3.5) Advance adaptive micro-expression engine (natural blink + mood morphs/FC_* bones + eye saccade + voice lip-sync).
        // Strictly idle (0.00 ms GPU) when body animation is paused, silent, and no expression transition is active.
        if (b.has_facial && (b.anim_playing || b.facial.transition_rem > 0.f || !b.facial.morphs_initialized ||
                             voice_speaking_ || voice_env_smooth_ > 1e-3f)) {
            bool facial_dirty = false;
            advance_facial_state_locked(b, dt, facial_dirty);
            if (facial_dirty) {
                apply_facial_to_bundle_locked(b);
                any_motion = true;
            }
        }

        // 4) Critically-damped spring follow camera chasing 100% live 3D torso/head displacement
        //    (full vertical Y follow + aerial distance pullback so sky-high Specials never crop the character).
        const Vec3 follow_goal = b.is_rigged_actor ? b.live_world_delta : Vec3{0.f, 0.f, 0.f};
        const float elev = std::max(0.f, follow_goal.y);
        const float hdisp = std::hypot(follow_goal.x, follow_goal.z);
        float boost_goal = 0.f;
        if (b.is_rigged_actor && !resonance_active_ && !(camera_mode_ == CameraMode::Confront && confront_anchored_)) {
            const float boost_h = (hdisp > model_radius_ * 0.45f)
                ? std::min(model_radius_ * 0.68f, (hdisp - model_radius_ * 0.45f) * 0.30f)
                : 0.f;
            const float boost_y = (elev > 0.20f)
                ? std::min(model_radius_ * 1.40f, (elev - 0.20f) * 0.50f)
                : 0.f;
            boost_goal = std::max(boost_h, boost_y);
        }
        const float eps_f = std::max(1e-4f, model_radius_ * 2.5e-4f);
        const Vec3 fd = follow_goal - follow_offset_;
        const bool follow_busy = std::sqrt(dot3(fd, fd)) > eps_f ||
                                 std::sqrt(dot3(follow_vel_, follow_vel_)) > eps_f ||
                                 std::fabs(boost_goal - follow_dist_boost_) > eps_f ||
                                 std::fabs(follow_boost_vel_) > eps_f;
        if (follow_busy) {
            const float omega_xz = (camera_mode_ == CameraMode::Confront) ? 14.5f : 12.5f;
            const float omega_y = 18.5f; // snappy zero-overshoot vertical tracking for rapid skyward leaps
            damp_spring_1d(follow_offset_.x, follow_vel_.x, follow_goal.x, omega_xz, dt);
            damp_spring_1d(follow_offset_.y, follow_vel_.y, follow_goal.y, omega_y, dt);
            damp_spring_1d(follow_offset_.z, follow_vel_.z, follow_goal.z, omega_xz, dt);
            damp_spring_1d(follow_dist_boost_, follow_boost_vel_, boost_goal, 7.5f, dt);

            const Vec3 fd2 = follow_goal - follow_offset_;
            if (std::sqrt(dot3(fd2, fd2)) < eps_f &&
                std::sqrt(dot3(follow_vel_, follow_vel_)) < eps_f * 2.f &&
                std::fabs(boost_goal - follow_dist_boost_) < eps_f &&
                std::fabs(follow_boost_vel_) < eps_f * 2.f) {
                follow_offset_ = follow_goal;
                follow_vel_ = {0.f, 0.f, 0.f};
                follow_dist_boost_ = boost_goal;
                follow_boost_vel_ = 0.f;
            }
            any_motion = true;
        }

        // 5) Confront mode: anchor camera eye dead-ahead at the defender/impact position (受击位置)
        //    so lunging Arts/Specials charge straight into the lens instead of drifting off to the side.
        if (camera_mode_ == CameraMode::Confront && confront_anchored_) {
            const Vec3 goal_eye = compute_confront_eye_goal_locked(b);
            const Vec3 ed = goal_eye - confront_eye_;
            if (std::sqrt(dot3(ed, ed)) > eps_f || std::sqrt(dot3(confront_eye_vel_, confront_eye_vel_)) > eps_f) {
                damp_spring_1d(confront_eye_.x, confront_eye_vel_.x, goal_eye.x, 10.5f, dt);
                damp_spring_1d(confront_eye_.y, confront_eye_vel_.y, goal_eye.y, 14.0f, dt);
                damp_spring_1d(confront_eye_.z, confront_eye_vel_.z, goal_eye.z, 10.5f, dt);
                const Vec3 ed2 = goal_eye - confront_eye_;
                if (std::sqrt(dot3(ed2, ed2)) < eps_f &&
                    std::sqrt(dot3(confront_eye_vel_, confront_eye_vel_)) < eps_f * 2.f) {
                    confront_eye_ = goal_eye;
                    confront_eye_vel_ = {};
                }
                any_motion = true;
            }
        }

        // Advance procedural studio background clock ONLY while active motion exists (0.00 ms GPU when paused!).
        if (any_motion) {
            theme_time_ = std::fmod(theme_time_ + dt, 3600.f);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void toggle_anim_playing() {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        if (b.entries.empty()) return;
        if (b.active_entry < 0 || static_cast<size_t>(b.active_entry) >= b.entries.size()) {
            b.active_entry = 0;
            b.clip_time = 0.f;
        }
        if (b.entries[static_cast<size_t>(b.active_entry)].total_duration > 0.001f) {
            b.anim_playing = !b.anim_playing;
            eval_bundle_pose_locked(b);
        }
    }

    void set_anim_playing(bool playing) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        const bool playable = b.active_entry >= 0 && static_cast<size_t>(b.active_entry) < b.entries.size() &&
                              b.entries[static_cast<size_t>(b.active_entry)].total_duration > 0.001f;
        b.anim_playing = playing && playable;
        if (b.anim_playing) eval_bundle_pose_locked(b);
    }

    void step_anim(int frames) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        if (b.active_entry < 0 || static_cast<size_t>(b.active_entry) >= b.entries.size() || !b.main_part.asset)
            return;
        const float dur = b.entries[static_cast<size_t>(b.active_entry)].total_duration;
        if (dur <= 0.001f) return;
        b.anim_playing = false;
        b.blend_duration = 0.f;
        b.blend_from_local.clear();
        b.clip_time = std::fmod(b.clip_time + static_cast<float>(frames) / 30.0f, dur);
        if (b.clip_time < 0.f) b.clip_time += dur;
        eval_bundle_pose_locked(b);
        if (b.has_facial) {
            b.facial.morphs_initialized = false; // snap embedded clip morphs cleanly to stepped frame
            bool fch = false;
            advance_facial_state_locked(b, 0.033f, fch);
            apply_facial_to_bundle_locked(b);
        }
    }

    void cycle_clip(int delta) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        if (b.entries.empty() || !b.main_part.asset) return;
        const int n = static_cast<int>(b.entries.size());
        int cur = std::clamp(b.active_entry, 0, n - 1);
        for (int tries = 0; tries < n; ++tries) {
            cur = (cur + delta + n) % n;
            const auto& ae = b.entries[static_cast<size_t>(cur)];
            if (ae.total_duration > 0.001f || tries + 1 == n) break;
        }
        const bool playable = b.entries[static_cast<size_t>(cur)].total_duration > 0.001f;
        if (cur != b.active_entry && playable) begin_pose_blend_locked(b, 0.25f);
        else if (!playable) {
            b.blend_duration = 0.f;
            b.blend_from_local.clear();
            b.clip_strike_xz = {};
            b.clip_max_y = 0.f;
        }
        b.active_entry = cur;
        b.active_cat = infer_entry_category(b, cur);
        b.living_idle_mode = (cur == b.idle_base_entry) ||
                             (std::find(b.idle_fidget_entries.begin(), b.idle_fidget_entries.end(), cur) !=
                              b.idle_fidget_entries.end());
        b.idle_loop_count = 0;
        b.clip_time = 0.f;
        b.active_stage = 0;
        b.anim_playing = playable;
        scan_clip_strike_apex_locked(b);
        eval_bundle_pose_locked(b);
    }

    void select_anim_category(AnimCategory cat) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        const size_t ci = static_cast<size_t>(cat);
        if (ci >= b.cat_entries.size() || b.cat_entries[ci].empty() || !b.main_part.asset) return;
        const auto& list = b.cat_entries[ci];
        auto pos = std::find(list.begin(), list.end(), b.active_entry);
        int32_t next_entry = list.front();
        if (pos != list.end() && list.size() > 1) {
            const size_t idx = static_cast<size_t>(pos - list.begin());
            next_entry = list[(idx + 1) % list.size()];
        }
        const bool playable = (next_entry >= 0 && static_cast<size_t>(next_entry) < b.entries.size() &&
                               b.entries[static_cast<size_t>(next_entry)].total_duration > 0.001f);
        if (playable) begin_pose_blend_locked(b, 0.25f);
        else {
            b.blend_duration = 0.f;
            b.blend_from_local.clear();
            b.clip_strike_xz = {};
            b.clip_max_y = 0.f;
        }
        b.active_entry = next_entry;
        b.active_cat = static_cast<int8_t>(ci);
        b.living_idle_mode = (cat == AnimCategory::Idle) &&
                             (next_entry == b.idle_base_entry ||
                              std::find(b.idle_fidget_entries.begin(), b.idle_fidget_entries.end(), next_entry) !=
                                  b.idle_fidget_entries.end());
        b.idle_loop_count = 0;
        b.clip_time = 0.f;
        b.active_stage = 0;
        b.anim_playing = (next_entry >= 0 && static_cast<size_t>(next_entry) < b.entries.size() &&
                          b.entries[static_cast<size_t>(next_entry)].total_duration > 0.001f);
        scan_clip_strike_apex_locked(b);
        eval_bundle_pose_locked(b);
    }

    void request_model(const ModelRequest& req) {
        std::lock_guard<std::mutex> lk(mu_);
        if (req.key == current_req_key_) return;
        if (auto prev = gpu_cache_.find(active_gpu_key_); prev != gpu_cache_.end()) {
            prev->second->anim_playing = false;
        }
        current_req_key_ = req.key;
        failed_ = false;

        // Fast hit in GPU LRU cache?
        auto it = gpu_cache_.find(req.key);
        if (it != gpu_cache_.end()) {
            active_gpu_key_ = req.key;
            auto& b = *it->second;
            b.last_use = ++lru_clock_;
            b.blend_duration = 0.f;
            b.blend_from_local.clear();
            b.clip_strike_xz = {};
            b.clip_max_y = 0.f;
            // Resume living idle loop cleanly when revisiting a cached model.
            if (b.idle_base_entry >= 0 && static_cast<size_t>(b.idle_base_entry) < b.entries.size()) {
                b.active_entry = b.idle_base_entry;
                b.active_cat = infer_entry_category(b, b.active_entry);
                b.clip_time = 0.f;
                b.active_stage = 0;
                b.idle_loop_count = 0;
                const bool multi_frame = b.entries[static_cast<size_t>(b.active_entry)].total_duration > 0.10f;
                b.anim_playing = multi_frame;
                b.living_idle_mode = multi_frame;
                eval_bundle_pose_locked(b);
            } else {
                b.anim_playing = false;
                update_live_track_delta_locked(b);
            }
            if (b.has_facial) {
                b.facial.transition_rem = 0.22f;
                bool fch = false;
                advance_facial_state_locked(b, 0.016f, fch);
                apply_facial_to_bundle_locked(b);
            }
            loading_ = false;
            reset_follow_spring_locked();
            apply_camera_for_active_mode_locked(b, /*snap=*/true);
            dirty_.store(true, std::memory_order_release);
            return;
        }

        // Queue async decode (cancels any older pending decode).
        pending_req_ = req;
        has_pending_req_ = true;
        loading_ = true;
        req_gen_.fetch_add(1, std::memory_order_acq_rel);
        cv_.notify_one();
    }

    void set_viewport_aspect(float aspect) {
        const float clamped = std::clamp(aspect, 0.5f, 3.5f);
        std::lock_guard<std::mutex> lk(mu_);
        if (std::fabs(clamped - viewport_aspect_) > 0.005f) {
            viewport_aspect_ = clamped;
            dirty_.store(true, std::memory_order_release);
        }
    }

    void set_external_camera(const ExternalCamera& cam) {
        std::lock_guard<std::mutex> lk(mu_);
        bool changed = (ext_cam_.enabled != cam.enabled) ||
                       (std::fabs(ext_cam_.yaw_hint - cam.yaw_hint) > 1e-5f) ||
                       (std::fabs(ext_cam_.pitch_hint - cam.pitch_hint) > 1e-5f);
        if (!changed && cam.enabled) {
            for (int i = 0; i < 16 && !changed; ++i) {
                if (std::fabs(ext_cam_.view[i] - cam.view[i]) > 1e-5f ||
                    std::fabs(ext_cam_.proj[i] - cam.proj[i]) > 1e-5f) {
                    changed = true;
                }
            }
            for (int i = 0; i < 3 && !changed; ++i) {
                if (std::fabs(ext_cam_.eye_pos[i] - cam.eye_pos[i]) > 1e-5f ||
                    std::fabs(ext_cam_.target_pos[i] - cam.target_pos[i]) > 1e-5f) {
                    changed = true;
                }
            }
        }
        if (changed) {
            ext_cam_ = cam;
            dirty_.store(true, std::memory_order_release);
        }
    }

    void clear_external_camera() {
        std::lock_guard<std::mutex> lk(mu_);
        if (ext_cam_.enabled) {
            ext_cam_.enabled = false;
            dirty_.store(true, std::memory_order_release);
        }
    }

    void set_camera_preset(CameraPreset preset) {
        std::lock_guard<std::mutex> lk(mu_);
        preset_ = preset;
        resonance_active_ = false;
        resonance_orbit_ = false;
        if (camera_mode_ != CameraMode::Studio) {
            camera_mode_ = CameraMode::Studio;
        }
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end()) {
            apply_default_camera_locked(*it->second, preset, /*snap=*/false);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void set_camera_mode(CameraMode mode) {
        std::lock_guard<std::mutex> lk(mu_);
        camera_mode_ = mode;
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end()) {
            apply_camera_for_active_mode_locked(*it->second, /*snap=*/false);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void set_root_lock(bool locked) {
        std::lock_guard<std::mutex> lk(mu_);
        if (root_lock_ == locked) return;
        root_lock_ = locked;
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end()) {
            update_live_track_delta_locked(*it->second);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void toggle_root_lock() {
        std::lock_guard<std::mutex> lk(mu_);
        root_lock_ = !root_lock_;
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end()) {
            update_live_track_delta_locked(*it->second);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void set_studio_theme(StudioTheme theme) {
        std::lock_guard<std::mutex> lk(mu_);
        const auto clamped = static_cast<StudioTheme>(static_cast<uint8_t>(theme) % 4u);
        if (theme_ == clamped) return;
        theme_ = clamped;
        dirty_.store(true, std::memory_order_release);
    }

    void cycle_studio_theme(int delta) {
        std::lock_guard<std::mutex> lk(mu_);
        const int cur = static_cast<int>(theme_);
        theme_ = static_cast<StudioTheme>((cur + (delta % 4) + 4) % 4);
        dirty_.store(true, std::memory_order_release);
    }

    void set_expression_mode(ExpressionMode mode) {
        std::lock_guard<std::mutex> lk(mu_);
        const auto clamped = static_cast<ExpressionMode>(static_cast<uint8_t>(mode) % 8u);
        if (expression_mode_ == clamped) return;
        expression_mode_ = clamped;
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end() && it->second->has_facial) {
            it->second->facial.transition_rem = 0.24f;
            bool changed = false;
            advance_facial_state_locked(*it->second, 0.016f, changed);
            apply_facial_to_bundle_locked(*it->second);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void cycle_expression_mode(int delta) {
        std::lock_guard<std::mutex> lk(mu_);
        const int cur = static_cast<int>(expression_mode_);
        expression_mode_ = static_cast<ExpressionMode>((cur + (delta % 8) + 8) % 8);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end() && it->second->has_facial) {
            it->second->facial.transition_rem = 0.24f;
            bool changed = false;
            advance_facial_state_locked(*it->second, 0.016f, changed);
            apply_facial_to_bundle_locked(*it->second);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void set_voice_lip_sync(bool speaking, float envelope_01, VoiceMood mood) {
        std::lock_guard<std::mutex> lk(mu_);
        const bool was_speaking = voice_speaking_;
        voice_speaking_ = speaking;
        voice_env_ = speaking ? std::clamp(envelope_01, 0.f, 1.f) : 0.f;
        voice_mood_ = speaking ? mood : VoiceMood::None;
        if (was_speaking != speaking) {
            auto it = gpu_cache_.find(active_gpu_key_);
            if (it != gpu_cache_.end() && it->second->has_facial) {
                it->second->facial.transition_rem = std::max(it->second->facial.transition_rem, speaking ? 0.20f : 0.28f);
                if (!speaking) {
                    dirty_.store(true, std::memory_order_release);
                }
            }
        }
    }

    void reset_camera() {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end()) {
            apply_camera_for_active_mode_locked(*it->second, /*snap=*/false);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void release_confront_anchor_locked() {
        if (camera_mode_ == CameraMode::Confront && confront_anchored_) {
            const Vec3 cur_target = base_center_ + follow_offset_;
            const Vec3 diff = confront_eye_ - cur_target;
            const float d = std::max(cam_min_dist_, std::sqrt(dot3(diff, diff)));
            cam_target_ = base_center_;
            goal_target_ = base_center_;
            cam_dist_ = std::clamp(d, cam_min_dist_, cam_max_dist_);
            goal_dist_ = cam_dist_;
            cam_yaw_ = std::atan2(diff.x, diff.z);
            goal_yaw_ = cam_yaw_;
            cam_pitch_ = std::asin(std::clamp(diff.y / d, -0.95f, 0.95f));
            goal_pitch_ = cam_pitch_;
            confront_anchored_ = false;
        }
    }

    void orbit(float dyaw_rad, float dpitch_rad) {
        std::lock_guard<std::mutex> lk(mu_);
        resonance_active_ = false;
        resonance_orbit_ = false;
        release_confront_anchor_locked();
        goal_yaw_ += dyaw_rad;
        goal_pitch_ = std::clamp(goal_pitch_ + dpitch_rad, -1.30f, 1.35f);
        cam_moving_ = true;
        dirty_.store(true, std::memory_order_release);
    }

    void pan(float dright_norm, float dup_norm) {
        std::lock_guard<std::mutex> lk(mu_);
        resonance_active_ = false;
        resonance_orbit_ = false;
        release_confront_anchor_locked();
        const float cp = std::cos(goal_pitch_), sp = std::sin(goal_pitch_);
        const float cy = std::cos(goal_yaw_), sy = std::sin(goal_yaw_);
        const Vec3 eye_dir = norm3(Vec3{-cp * sy, -sp, -cp * cy});
        const Vec3 right = norm3(cross3(eye_dir, {0.f, 1.f, 0.f}));
        const Vec3 up = cross3(right, eye_dir);
        const float scale = goal_dist_ * 0.72f;
        Vec3 next = goal_target_ + right * (dright_norm * scale) + up * (dup_norm * scale);
        const Vec3 offset = next - base_center_;
        const float max_pan = std::max(0.45f, model_radius_ * 1.65f);
        const float olen = std::sqrt(dot3(offset, offset));
        if (olen > max_pan) {
            next = base_center_ + offset * (max_pan / olen);
        }
        goal_target_ = next;
        cam_moving_ = true;
        dirty_.store(true, std::memory_order_release);
    }

    void zoom(float wheel_steps) {
        std::lock_guard<std::mutex> lk(mu_);
        resonance_active_ = false;
        resonance_orbit_ = false;
        release_confront_anchor_locked();
        const float factor = std::pow(0.86f, wheel_steps);
        goal_dist_ = std::clamp(goal_dist_ * factor, cam_min_dist_, cam_max_dist_);
        cam_moving_ = true;
        dirty_.store(true, std::memory_order_release);
    }

    ViewportStatus status() {
        std::lock_guard<std::mutex> lk(mu_);
        ViewportStatus s{};
        s.tex_handle = rt_hud_handle_;
        s.loading = loading_;
        s.failed = failed_;
        s.preset = preset_;
        s.camera_mode = camera_mode_;
        s.theme = theme_;
        s.expression_mode = expression_mode_;
        s.root_lock = root_lock_;
        s.active_key = current_req_key_;
        s.msaa_samples = static_cast<uint32_t>(msaa_samples_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end()) {
            const auto& b = *it->second;
            s.has_model = true;
            s.has_facial = b.has_facial;
            s.can_root_lock = b.is_rigged_actor;
            s.blend_active = b.blend_active();
            s.vert_count = b.main_part.vert_count;
            s.submesh_count = static_cast<uint32_t>(b.main_part.submeshes.size());
            s.tex_count = static_cast<uint32_t>(b.main_part.textures.size());
            s.clip_count = static_cast<uint32_t>(b.entries.size());
            s.clip_index = b.active_entry;
            s.clip_time = b.clip_time;
            s.anim_playing = b.anim_playing;
            s.avail_cats = b.avail_cats;
            s.active_cat = b.active_cat;
            s.living_idle = b.living_idle_mode;
            s.clip_stage_cur = b.active_stage;
            if (b.active_entry >= 0 && static_cast<size_t>(b.active_entry) < b.entries.size()) {
                const auto& ae = b.entries[static_cast<size_t>(b.active_entry)];
                s.clip_duration = ae.total_duration;
                s.clip_name = ae.display_name;
                s.clip_stages = static_cast<uint8_t>(std::min<size_t>(ae.segments.size(), 9));
            }
        }
        return s;
    }

    PortraitTex portrait_texture(const std::string& key) {
        if (key.empty()) return {};
        const uint64_t atlas_h = portrait_atlas_handle_.load(std::memory_order_acquire);
        if (!atlas_h) return {};
        std::lock_guard<std::mutex> lk(portrait_mu_);
        auto it = portraits_.find(key);
        if (it == portraits_.end() || it->second.atlas_slot < 0) return {};
        const uint32_t s = static_cast<uint32_t>(it->second.atlas_slot);
        if (s >= kPortraitAtlasSlots) return {};
        atlas_slots_[s].last_used_frame = portrait_frame_.load(std::memory_order_relaxed);
        const uint32_t col = s % kPortraitAtlasCols;
        const uint32_t row = s / kPortraitAtlasCols;
        constexpr float kInv = 1.0f / static_cast<float>(kPortraitAtlasDim);
        constexpr float kHalfPx = 0.5f * kInv;
        const float x0 = static_cast<float>(col * kPortraitDim) * kInv;
        const float y0 = static_cast<float>(row * kPortraitDim) * kInv;
        const float x1 = static_cast<float>((col + 1u) * kPortraitDim) * kInv;
        const float y1 = static_cast<float>((row + 1u) * kPortraitDim) * kInv;
        return PortraitTex{atlas_h, x0 + kHalfPx, y0 + kHalfPx, x1 - kHalfPx, y1 - kHalfPx};
    }

    void preload_portrait(const std::string& key) {
        if (key.empty()) return;
        std::lock_guard<std::mutex> lk(portrait_mu_);
        auto& entry = portraits_[key];
        if (entry.atlas_slot >= 0 || entry.disk_checked) return;
        entry.disk_checked = true;
        std::vector<uint8_t> rgba;
        if (load_portrait_from_disk(key, rgba)) {
            entry.rgba = std::move(rgba);
            entry.pending_upload = true;
        }
    }

    bool request_screenshot(const std::string& output_path) {
        if (output_path.empty() || !active_.load(std::memory_order_acquire)) return false;
        std::lock_guard<std::mutex> lk(mu_);
        if (!gpu_ready_ || gpu_cache_.find(active_gpu_key_) == gpu_cache_.end()) return false;
        if (shot_busy_) return false;
        shot_req_path_ = output_path;
        shot_req_pending_ = true;
        shot_busy_ = true;
        return true;
    }

    bool take_screenshot_result(ScreenshotResult& out) {
        std::lock_guard<std::mutex> lk(shot_result_mu_);
        if (!shot_result_ready_) return false;
        out = std::move(shot_result_);
        shot_result_ = {};
        shot_result_ready_ = false;
        return true;
    }

    void queue_portrait_bake(const ModelRequest& req) {
        if (req.key.empty() || req.model_path.empty()) return;
        {
            std::lock_guard<std::mutex> lk(portrait_mu_);
            auto& entry = portraits_[req.key];
            if (entry.atlas_slot >= 0 || entry.pending_upload || entry.bake_queued || entry.bake_failed) return;
            if (!entry.disk_checked) {
                entry.disk_checked = true;
                std::vector<uint8_t> rgba;
                if (load_portrait_from_disk(req.key, rgba)) {
                    entry.rgba = std::move(rgba);
                    entry.pending_upload = true;
                    return;
                }
            }
            entry.bake_queued = true;
        }
        bool wake = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (portrait_queue_.size() < 64) {
                portrait_queue_.push_back(req);
                wake = true;
            }
        }
        if (wake) cv_.notify_one();
    }

    void pump_portraits() {
        // Portrait uploads are now recorded asynchronously onto the studio's frame command buffer
        // into the single-descriptor 2560x2560 Portrait Atlas (zero ImGui descriptor churn, zero stalls).
    }

private:
    static std::unique_ptr<DecodedBundle> decode_bundle(const ModelRequest& req, uint64_t gen, bool include_attach) {
        auto bundle = std::make_unique<DecodedBundle>();
        bundle->key = req.key;
        bundle->req_gen = gen;
        bundle->lock_weapon_drawn_pose = req.lock_weapon_drawn_pose;
        bundle->hover_on_stage = req.hover_on_stage;
        bundle->is_character = (req.model_path.rfind("pc/", 0) == 0 ||
                                req.model_path.rfind("bl/", 0) == 0 ||
                                req.model_path.rfind("np/", 0) == 0);
        bundle->main_part = decode_single_part(req.model_path, req.motion_path, req.clip_suffix,
                                               req.facial_motion_path);
        if (bundle->main_part) {
            compute_skinned_bounds(*bundle->main_part, bundle->bounds_min, bundle->bounds_max);
            const char* head_candidates[] = {
                req.head_bone.empty() ? nullptr : req.head_bone.c_str(),
                "JU_head", "head",
                req.center_bone.empty() ? nullptr : req.center_bone.c_str(),
                "JU_spB", "JU_spA"
            };
            for (const char* bname : head_candidates) {
                if (!bname) continue;
                const int32_t bi = ontos_find_bone(bundle->main_part->asset, bname);
                if (bi >= 0 && static_cast<size_t>(bi + 1) * 16u <= bundle->main_part->model_mats.size()) {
                    const float* m = bundle->main_part->model_mats.data() + static_cast<size_t>(bi) * 16u;
                    bundle->head_pos = {m[12], m[13], m[14]};
                    bundle->has_head = true;
                    bundle->head_bone_idx = bi;
                    bundle->rest_head_pos = bundle->head_pos;
                    break;
                }
            }
            // Prefer true anatomical torso/pelvis bones BEFORE BDAT CenterBone (which on some XC2
            // characters is a ground-pinned locator like EX_center that stays at Y=0 during aerial leaps!).
            const char* track_candidates[] = {
                "JU_spB", "JU_spA", "JU_hip", "JU_spine", "JU_pelvis",
                req.center_bone.empty() ? nullptr : req.center_bone.c_str(),
                "JU_head", "head", "JU_root", "root"
            };
            for (const char* bname : track_candidates) {
                if (!bname) continue;
                const int32_t bi = ontos_find_bone(bundle->main_part->asset, bname);
                if (bi >= 0 && static_cast<size_t>(bi + 1) * 16u <= bundle->main_part->model_mats.size()) {
                    const float* m = bundle->main_part->model_mats.data() + static_cast<size_t>(bi) * 16u;
                    bundle->track_bone_idx = bi;
                    bundle->rest_track_pos = {m[12], m[13], m[14]};
                    break;
                }
            }
            if (bundle->track_bone_idx < 0 && bundle->main_part->info.bone_count > 0 &&
                bundle->main_part->model_mats.size() >= 16u) {
                bundle->track_bone_idx = 0;
                const float* m = bundle->main_part->model_mats.data();
                bundle->rest_track_pos = {m[12], m[13], m[14]};
            }
            auto setup_attach = [&](DecodedAttach& dst, const std::string& mpath, const std::string& motpath,
                                    const std::string& csuf, const std::string& bone, const std::string& fbone,
                                    bool sheath_fb, bool mirror_left) {
                if (mpath.empty()) return;
                dst.part = decode_single_part(mpath, motpath, csuf);
                if (!dst.part) return;
                dst.mirror_sheath = mirror_left;
                int32_t sp_ref = ontos_find_bone(bundle->main_part->asset, "JU_spB");
                if (sp_ref < 0) sp_ref = ontos_find_bone(bundle->main_part->asset, "JU_spA");
                dst.ref_spine_idx = sp_ref;
                int32_t bi = !bone.empty() ? ontos_find_bone(bundle->main_part->asset, bone.c_str()) : -1;
                if (bi >= 0 && static_cast<size_t>(bi + 1) * 16u <= bundle->main_part->model_mats.size()) {
                    dst.bone_idx = bi;
                    dst.use_sheath_fallback = false;
                    std::memcpy(dst.xform.data(),
                                bundle->main_part->model_mats.data() + static_cast<size_t>(bi) * 16u, 64);
                } else if (sheath_fb) {
                    const char* fb = !fbone.empty() ? fbone.c_str() : "JU_spB";
                    int32_t sp = ontos_find_bone(bundle->main_part->asset, fb);
                    if (sp < 0) sp = ontos_find_bone(bundle->main_part->asset, "JU_spA");
                    int32_t hd = ontos_find_bone(bundle->main_part->asset, "JU_head");
                    dst.bone_idx = sp;
                    dst.sheath_head_idx = hd;
                    dst.use_sheath_fallback = (sp >= 0);
                    if (dst.use_sheath_fallback) {
                        dst.xform = compute_sheath_fallback_xform(
                            bundle->main_part->model_mats, sp, hd, mirror_left);
                    }
                }
            };

            if (include_attach) {
                if (req.dual_standalone_pair && !req.attach_l_model_path.empty()) {
                    // Side-by-side standalone dual-wield weapon showcase (main = R, attaches[1] = L)
                    auto& sec = bundle->attaches[1];
                    sec.part = decode_single_part(req.attach_l_model_path, req.attach_l_motion_path,
                                                  req.attach_l_clip_suffix);
                    if (sec.part) {
                        Vec3 smin{}, smax{};
                        compute_skinned_bounds(*sec.part, smin, smax);
                        const float mw = bundle->bounds_max.x - bundle->bounds_min.x;
                        const float sw = smax.x - smin.x;
                        const float shift = std::clamp(std::max(mw, sw) * 0.52f + 0.14f, 0.24f, 0.90f);
                        bundle->main_xform = mat4_identity();
                        bundle->main_xform[12] = shift;
                        sec.xform = mat4_identity();
                        sec.xform[12] = -shift;
                        sec.fixed_xform = true;
                        // Merge shifted AABBs so studio camera & pedestal frame both weapons cleanly.
                        bundle->bounds_min.x = std::min(bundle->bounds_min.x + shift, smin.x - shift);
                        bundle->bounds_max.x = std::max(bundle->bounds_max.x + shift, smax.x - shift);
                        bundle->bounds_min.y = std::min(bundle->bounds_min.y, smin.y);
                        bundle->bounds_max.y = std::max(bundle->bounds_max.y, smax.y);
                        bundle->bounds_min.z = std::min(bundle->bounds_min.z, smin.z);
                        bundle->bounds_max.z = std::max(bundle->bounds_max.z, smax.z);
                    }
                } else {
                    setup_attach(bundle->attaches[0], req.attach_model_path, req.attach_motion_path,
                                 req.attach_clip_suffix, req.attach_bone, req.attach_fallback_bone,
                                 req.attach_sheath_fallback, false);
                    setup_attach(bundle->attaches[1], req.attach_l_model_path, req.attach_l_motion_path,
                                 req.attach_l_clip_suffix, req.attach_l_bone, req.attach_l_fallback_bone,
                                 req.attach_l_sheath_fallback, true);
                }
            }
            bundle->ok = true;
        }
        return bundle;
    }

    void worker_loop() {
        for (;;) {
            ModelRequest req;
            uint64_t gen = 0;
            bool is_portrait_job = false;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [this] {
                    return stop_worker_ || has_pending_req_ ||
                           (active_.load(std::memory_order_acquire) && !ready_portrait_decode_ && !portrait_queue_.empty());
                });
                if (stop_worker_) return;
                if (has_pending_req_) {
                    req = std::move(pending_req_);
                    has_pending_req_ = false;
                    gen = req_gen_.load(std::memory_order_acquire);
                } else {
                    req = std::move(portrait_queue_.front());
                    portrait_queue_.pop_front();
                    is_portrait_job = true;
                }
            }

            if (is_portrait_job) {
                bool already_done = false;
                {
                    std::lock_guard<std::mutex> plk(portrait_mu_);
                    auto it = portraits_.find(req.key);
                    if (it != portraits_.end() && (it->second.atlas_slot >= 0 || it->second.pending_upload)) {
                        already_done = true;
                    }
                }
                if (already_done) continue;

                auto bundle = decode_bundle(req, 0, false);
                if (!bundle->ok || !bundle->main_part) {
                    std::lock_guard<std::mutex> plk(portrait_mu_);
                    portraits_[req.key].bake_failed = true;
                    continue;
                }
                std::lock_guard<std::mutex> lk(mu_);
                ready_portrait_decode_ = std::move(bundle);
                continue;
            }

            auto bundle = decode_bundle(req, gen, true);

            if (req_gen_.load(std::memory_order_acquire) != gen) continue;

            std::lock_guard<std::mutex> lk(mu_);
            if (req_gen_.load(std::memory_order_acquire) != gen) continue;
            ready_decode_ = std::move(bundle);
            dirty_.store(true, std::memory_order_release);
        }
    }

    static void extract_local_trs(const GpuPart& p, std::vector<Trs>& out) {
        const uint32_t nb = p.bone_count;
        out.resize(nb);
        if (nb == 0 || p.cur_model_mats.size() < static_cast<size_t>(nb) * 16u) return;
        std::vector<Mat4> inv_models(nb);
        for (uint32_t i = 0; i < nb; ++i) {
            Mat4 m{};
            std::memcpy(m.data(), p.cur_model_mats.data() + static_cast<size_t>(i) * 16u, 64);
            inv_models[i] = mat4_inverse_affine(m);
        }
        for (uint32_t i = 0; i < nb; ++i) {
            Mat4 m{};
            std::memcpy(m.data(), p.cur_model_mats.data() + static_cast<size_t>(i) * 16u, 64);
            const int32_t par = (i < p.bone_parents.size()) ? p.bone_parents[i] : -1;
            const Mat4 local = (par >= 0 && static_cast<uint32_t>(par) < nb)
                                   ? mat4_mul(inv_models[static_cast<uint32_t>(par)], m)
                                   : m;
            out[i] = mat4_to_trs(local);
        }
    }

    void begin_pose_blend_locked(GpuBundle& b, float duration) {
        if (duration <= 0.01f || b.main_part.bone_count == 0 ||
            b.main_part.cur_model_mats.size() < static_cast<size_t>(b.main_part.bone_count) * 16u ||
            b.main_part.bone_inv_binds.size() != b.main_part.bone_count) {
            b.blend_duration = 0.f;
            b.blend_from_local.clear();
            b.clip_strike_xz = {};
            b.clip_max_y = 0.f;
            return;
        }
        extract_local_trs(b.main_part, b.blend_from_local);
        b.blend_elapsed = 0.f;
        b.blend_duration = duration;
    }

    void update_live_track_delta_locked(GpuBundle& b) {
        if (!b.is_rigged_actor || b.track_bone_idx < 0 ||
            static_cast<size_t>(b.track_bone_idx + 1) * 16u > b.main_part.cur_model_mats.size()) {
            b.live_raw_delta = {};
            b.live_root_shift = {};
            b.live_world_delta = {};
            return;
        }
        const float max_d = std::max(18.0f, model_radius_ * 24.0f);
        auto clamp_delta = [&](Vec3 v) -> Vec3 {
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) return {};
            const float len = std::sqrt(dot3(v, v));
            return (len > max_d) ? (v * (max_d / len)) : v;
        };
        const float* m = b.main_part.cur_model_mats.data() + static_cast<size_t>(b.track_bone_idx) * 16u;
        Vec3 d_track = clamp_delta({m[12] - b.rest_track_pos.x, m[13] - b.rest_track_pos.y, m[14] - b.rest_track_pos.z});
        Vec3 raw = d_track;
        if (b.head_bone_idx >= 0 && b.head_bone_idx != b.track_bone_idx &&
            static_cast<size_t>(b.head_bone_idx + 1) * 16u <= b.main_part.cur_model_mats.size()) {
            const float* hm = b.main_part.cur_model_mats.data() + static_cast<size_t>(b.head_bone_idx) * 16u;
            const Vec3 d_head = clamp_delta({hm[12] - b.rest_head_pos.x, hm[13] - b.rest_head_pos.y, hm[14] - b.rest_head_pos.z});
            if (dot3(d_track, d_track) < 0.08f * 0.08f && dot3(d_head, d_head) > 0.30f * 0.30f) {
                // Fallback if track bone stayed grounded while character jumped/flew.
                raw = d_head;
            } else {
                // Blend torso + head 50/50 vertically so upright leaps track 100% Y and flips stay centered.
                raw = {
                    d_track.x * 0.70f + d_head.x * 0.30f,
                    d_track.y * 0.50f + d_head.y * 0.50f,
                    d_track.z * 0.70f + d_head.z * 0.30f,
                };
            }
        }
        b.live_raw_delta = raw;
        if (root_lock_) {
            const float hlen = std::hypot(raw.x, raw.z);
            const float deadzone = std::clamp(model_radius_ * 0.12f, 0.08f, 0.20f);
            if (hlen > deadzone) {
                const float excess = (hlen - deadzone) / hlen;
                b.live_root_shift = {-raw.x * excess, 0.f, -raw.z * excess};
            } else {
                b.live_root_shift = {};
            }
        } else {
            b.live_root_shift = {};
        }
        b.live_world_delta = b.live_raw_delta + b.live_root_shift;
    }

    void scan_clip_strike_apex_locked(GpuBundle& b) {
        b.clip_strike_xz = {};
        b.clip_max_y = 0.f;
        if (!b.is_rigged_actor || !b.main_part.asset || b.track_bone_idx < 0 ||
            b.active_entry < 0 || static_cast<size_t>(b.active_entry) >= b.entries.size()) {
            return;
        }
        const auto& ae = b.entries[static_cast<size_t>(b.active_entry)];
        if (ae.loop || ae.total_duration <= 0.05f) return;

        const uint32_t nb = b.main_part.bone_count;
        std::vector<float> tmp_models(static_cast<size_t>(nb) * 16u);
        constexpr int kSamples = 14;
        float best_z = -1e9f;
        Vec3 best_z_xz{};
        float best_r = 0.f;
        Vec3 best_r_xz{};
        float max_y = 0.f;
        for (int si = 0; si <= kSamples; ++si) {
            const float t_glob = ae.total_duration * (static_cast<float>(si) / static_cast<float>(kSamples));
            int32_t raw_clip = -1;
            float local_t = t_glob;
            float acc = 0.f;
            for (size_t k = 0; k < ae.segments.size(); ++k) {
                const float sd = ae.seg_durations[k];
                if (t_glob <= acc + sd || k + 1 == ae.segments.size()) {
                    raw_clip = ae.segments[k];
                    local_t = std::clamp(t_glob - acc, 0.f, sd);
                    break;
                }
                acc += sd;
            }
            if (raw_clip < 0) continue;
            if (ontos_eval_pose(b.main_part.asset, raw_clip, local_t, nullptr, tmp_models.data(), nb) != ONTOS_OK)
                continue;
            const float* m = tmp_models.data() + static_cast<size_t>(b.track_bone_idx) * 16u;
            const float dx = m[12] - b.rest_track_pos.x;
            const float dy = m[13] - b.rest_track_pos.y;
            const float dz = m[14] - b.rest_track_pos.z;
            if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz)) continue;
            const float max_d = std::max(18.0f, model_radius_ * 24.0f);
            if (std::sqrt(dx * dx + dy * dy + dz * dz) > max_d) continue;
            max_y = std::max(max_y, dy);
            if (dz > best_z) {
                best_z = dz;
                best_z_xz = {dx, 0.f, dz};
            }
            const float r = std::hypot(dx, dz);
            if (r > best_r) {
                best_r = r;
                best_r_xz = {dx, 0.f, dz};
            }
        }
        b.clip_max_y = max_y;
        // Prefer the forward (+Z) strike apex so backsteps never place the Confront camera behind the character.
        if (best_z > 0.30f) {
            b.clip_strike_xz = best_z_xz;
        } else if (best_r > 0.45f) {
            b.clip_strike_xz = best_r_xz;
        }
    }

    Vec3 compute_confront_eye_goal_locked(const GpuBundle& b) const {
        const float base_stand = std::max(0.75f, model_radius_ * 2.25f);
        float dir_x = 0.f;
        float dir_z = 1.f;
        float strike_x = 0.f;
        float strike_z = 0.f;
        float stand_dist = base_stand;

        if (b.is_rigged_actor && !root_lock_) {
            const float slen = std::hypot(b.clip_strike_xz.x, b.clip_strike_xz.z);
            if (slen > 0.30f) {
                dir_x = b.clip_strike_xz.x / slen;
                dir_z = b.clip_strike_xz.z / slen;
                strike_x = b.clip_strike_xz.x;
                strike_z = b.clip_strike_xz.z;
                stand_dist = std::max(0.85f, model_radius_ * 2.00f);
            }
        }

        // Fixed defender / impact position (受击位置) directly ahead of the character's lunge line.
        float ex = base_center_.x + strike_x + dir_x * stand_dist;
        float ez = base_center_.z + strike_z + dir_z * stand_dist;

        // If the character rises high in the air, lift and back up gently along the front axis so full body stays framed.
        const float elev = std::max(0.f, follow_offset_.y);
        float ey = base_center_.y - model_radius_ * 0.14f;
        if (elev > 0.30f) {
            ey += (elev - 0.30f) * 0.80f;
            const float extra_back = std::min(model_radius_ * 1.45f, (elev - 0.30f) * 0.55f);
            ex += dir_x * extra_back;
            ez += dir_z * extra_back;
        }

        // Real-time near-plane cushion strictly along the attack axis (never sideways!) if a frame overshoots strike apex.
        const float min_gap = std::max(0.78f, model_radius_ * 1.60f);
        const float live_x = base_center_.x + follow_offset_.x;
        const float live_z = base_center_.z + follow_offset_.z;
        const float along = (ex - live_x) * dir_x + (ez - live_z) * dir_z;
        if (along < min_gap) {
            const float push = min_gap - along;
            ex += dir_x * push;
            ez += dir_z * push;
        }
        return {ex, ey, ez};
    }

    static FacialIds resolve_facial_ids(const OntosAsset* asset) {
        FacialIds f{};
        if (!asset) return f;
        auto fm = [&](const char* a, const char* b = nullptr) -> int32_t {
            int32_t r = ontos_find_morph(asset, a);
            if (r < 0 && b) r = ontos_find_morph(asset, b);
            return r;
        };
        f.mabu_close_l = fm("mabu_close_L", "mabu_closeB_L");
        f.mabu_close_r = fm("mabu_close_R", "mabu_closeB_R");
        f.mabu_half_l  = fm("mabu_half_L");
        f.mabu_half_r  = fm("mabu_half_R");
        f.mabu_nirami  = fm("mabu_nirami");
        f.mabu_over    = fm("mabu_over");
        f.mabu_mabusi  = fm("mabu_mabusi");
        f.mabu_smile   = fm("mabu_smile", "mabu_smileB");

        f.mayu_joy_l    = fm("mayu_joy_L");
        f.mayu_joy_r    = fm("mayu_joy_R");
        f.mayu_angry_l  = fm("mayu_angry_L", "mayu_angryA_L");
        f.mayu_angry_r  = fm("mayu_angry_R", "mayu_angryA_R");
        f.mayu_angryb_l = fm("mayu_angryB_L");
        f.mayu_angryb_r = fm("mayu_angryB_R");
        f.mayu_sad_l    = fm("mayu_sad_L");
        f.mayu_sad_r    = fm("mayu_sad_R");
        f.mayu_fear_l   = fm("mayu_fear_L");
        f.mayu_fear_r   = fm("mayu_fear_R");
        f.mayu_hi_l     = fm("mayu_hi_L");
        f.mayu_hi_r     = fm("mayu_hi_R");
        f.mayu_low_l    = fm("mayu_low_L");
        f.mayu_low_r    = fm("mayu_low_R");
        f.mayu_in_l     = fm("mayu_in_L");
        f.mayu_in_r     = fm("mayu_in_R");

        f.mouth_smile    = fm("mouth_smile", "mouth_smileB");
        f.mouth_smileb   = fm("mouth_smileB", "mouth_smile");
        f.mouth_smilec   = fm("mouth_smileC");
        f.mouth_shout    = fm("mouth_shout", "EX_mouth_shoutA");
        f.ex_mouth_shouta = fm("EX_mouth_shoutA", "EX_mouth_shoutB");
        f.mouth_o        = fm("mouth_o", "mouth_shock");
        f.mouth_shock    = fm("mouth_shock", "mouth_o");
        f.mouth_open     = fm("mouth_open", "mouth_talk");
        f.mouth_talk     = fm("mouth_talk", "mouth_open");
        f.mouth_oko_l    = fm("mouth_oko_L");
        f.mouth_oko_r    = fm("mouth_oko_R");
        f.mouth_niyari_l = fm("mouth_niyari_L");
        f.mouth_niyari_r = fm("mouth_niyari_R");

        f.fc_eye_l = ontos_find_bone(asset, "FC_eye_L");
        f.fc_eye_r = ontos_find_bone(asset, "FC_eye_R");
        f.fc_jaw   = ontos_find_bone(asset, "FC_jaw");
        f.fc_dim_l = ontos_find_bone(asset, "FC_dim_L");
        f.fc_dim_r = ontos_find_bone(asset, "FC_dim_R");
        f.fc_bwa_l = ontos_find_bone(asset, "FC_bwA_L");
        f.fc_bwa_r = ontos_find_bone(asset, "FC_bwA_R");
        return f;
    }

    static void init_facial_state(GpuBundle& b) {
        const auto& fi = b.main_part.facial_info;
        const bool has_morph = (fi.morph_count > 0 && fi.morph_vert_max > fi.morph_vert_min);
        const bool has_clips = (fi.has_eye_close || fi.has_eye_battle || fi.has_lip_talk || fi.has_surprise);
        b.has_facial = b.is_rigged_actor && (has_morph || has_clips);
        b.facial = FacialState{};
        uint32_t h = 2166136261u;
        for (char c : b.key) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
        b.facial.rng = h ? h : 0x9E3779B9u;
        b.facial.blink_timer = 1.6f + b.facial.next_rand01() * 2.4f;
        b.facial.gaze_timer = 1.2f + b.facial.next_rand01() * 2.0f;
        b.facial.lip_time = fi.lip_talk_peak_sec;
        if (fi.morph_count > 0) {
            b.facial.cur_morphs.assign(fi.morph_count, 0.f);
            b.facial.prev_applied_morphs.assign(fi.morph_count, 0.f);
        }
    }

    void advance_facial_state_locked(GpuBundle& b, float dt, bool& out_changed) {
        out_changed = false;
        if (!b.has_facial || !b.main_part.asset) return;
        auto& fs = b.facial;
        const auto& fi = b.main_part.facial_info;
        const auto& ids = b.main_part.facial_ids;
        const uint32_t mc = fi.morph_count;
        if (mc > 0 && fs.cur_morphs.size() != mc) {
            fs.cur_morphs.assign(mc, 0.f);
            fs.prev_applied_morphs.assign(mc, 0.f);
        }

        const bool playing = b.anim_playing;
        const bool alive = playing || voice_speaking_;
        if (fs.transition_rem > 0.f) {
            fs.transition_rem = std::max(0.f, fs.transition_rem - dt);
        }
        // Smooth live voice RMS envelope (snappy attack, organic release) for natural speech lip-sync.
        if (voice_speaking_) {
            const float rate = (voice_env_ > voice_env_smooth_) ? 30.f : 15.f;
            const float kv = 1.f - std::exp(-rate * std::max(dt, 0.004f));
            voice_env_smooth_ += (voice_env_ - voice_env_smooth_) * kv;
            voice_phase_ = std::fmod(voice_phase_ + dt * (10.5f + 5.5f * voice_env_smooth_), 2.0f * kPi);
        } else if (voice_env_smooth_ > 0.f) {
            const float kv = 1.f - std::exp(-18.f * std::max(dt, 0.004f));
            voice_env_smooth_ *= (1.f - kv);
            if (voice_env_smooth_ < 1e-3f) voice_env_smooth_ = 0.f;
        }

        // 1) Check embedded morph tracks on the currently playing body clip (e.g. damage/down/knockback/dead/rise).
        std::vector<float> clip_morphs(mc, 0.f);
        uint8_t has_clip_morphs = 0;
        if (mc > 0 && fs.last_raw_clip >= 0) {
            ontos_eval_clip_morphs(b.main_part.asset, fs.last_raw_clip, fs.last_local_time,
                                   clip_morphs.data(), mc, &has_clip_morphs);
        }

        // 2) Natural blink cadence (only advances while playing; suppressed when eyes are already shut).
        const bool suppress_blink =
            (expression_mode_ == ExpressionMode::Closed) ||
            (expression_mode_ == ExpressionMode::Wince) ||
            (expression_mode_ == ExpressionMode::Auto && has_clip_morphs != 0 &&
             ((ids.mabu_close_l >= 0 && clip_morphs[static_cast<size_t>(ids.mabu_close_l)] > 0.35f) ||
              (ids.mabu_mabusi >= 0 && clip_morphs[static_cast<size_t>(ids.mabu_mabusi)] > 0.45f)));

        float blink_w = 0.f;
        if (alive) {
            fs.breathe_phase = std::fmod(fs.breathe_phase + dt * 1.45f, 2.0f * kPi);
            if (suppress_blink) {
                fs.blink_phase = -1.f;
                fs.blink_timer = std::max(fs.blink_timer, 0.8f);
            } else if (fs.blink_phase >= 0.f) {
                fs.blink_phase += dt;
                constexpr float kClose = 0.065f;
                constexpr float kHold  = 0.032f;
                constexpr float kOpen  = 0.115f;
                constexpr float kTotal = kClose + kHold + kOpen;
                if (fs.blink_phase < kClose) {
                    const float u = fs.blink_phase / kClose;
                    blink_w = u * u;
                } else if (fs.blink_phase < kClose + kHold) {
                    blink_w = 1.f;
                } else if (fs.blink_phase < kTotal) {
                    const float u = (fs.blink_phase - kClose - kHold) / kOpen;
                    blink_w = 1.f - smoothstep01(u);
                } else {
                    fs.blink_phase = -1.f;
                    if (fs.blink_double) {
                        fs.blink_double = false;
                        fs.blink_timer = 0.19f + fs.next_rand01() * 0.07f;
                    } else {
                        const bool combat_cat = (b.active_cat >= 1 && b.active_cat <= 3);
                        fs.blink_timer = (combat_cat ? 3.5f : 2.6f) + fs.next_rand01() * 2.7f;
                        fs.blink_double = (!combat_cat && fs.next_rand01() < 0.18f);
                    }
                }
            } else {
                fs.blink_timer -= dt;
                if (fs.blink_timer <= 0.f) {
                    fs.blink_phase = 0.f;
                }
            }

            // Subtle living eye gaze micro-saccades (FC_eye_L/R)
            if (suppress_blink || expression_mode_ == ExpressionMode::Closed) {
                fs.gaze_goal_yaw = 0.f;
                fs.gaze_goal_pitch = 0.f;
            } else {
                fs.gaze_timer -= dt;
                if (fs.gaze_timer <= 0.f) {
                    fs.gaze_timer = (voice_speaking_ ? 1.8f : 2.2f) + fs.next_rand01() * 2.4f;
                    if (fs.next_rand01() < (voice_speaking_ ? 0.72f : 0.58f)) {
                        fs.gaze_goal_yaw = 0.f;
                        fs.gaze_goal_pitch = 0.f;
                    } else {
                        const float spread = voice_speaking_ ? 0.55f : 1.0f;
                        fs.gaze_goal_yaw = (fs.next_rand01() * 2.f - 1.f) * 0.036f * spread;   // +/- 2.0 deg
                        fs.gaze_goal_pitch = (fs.next_rand01() * 2.f - 1.f) * 0.017f * spread; // +/- 1.0 deg
                    }
                }
            }
            const float kg = 1.f - std::exp(-14.f * dt);
            fs.gaze_yaw += (fs.gaze_goal_yaw - fs.gaze_yaw) * kg;
            fs.gaze_pitch += (fs.gaze_goal_pitch - fs.gaze_pitch) * kg;
        }

        // 3) Compute target morph weights + official FC_* overlay weights for active mood.
        std::vector<float> goal_m(mc, 0.f);
        auto add_m = [&](int32_t idx, float val) {
            if (idx >= 0 && static_cast<uint32_t>(idx) < mc) {
                goal_m[static_cast<size_t>(idx)] = std::clamp(goal_m[static_cast<size_t>(idx)] + val, -0.5f, 1.15f);
            }
        };
        auto add_pair = [&](int32_t l, int32_t r, float val) {
            add_m(l, val);
            add_m(r, val);
        };

        float goal_close = 0.f;
        float goal_battle = 0.f;
        float goal_lip = 0.f;
        float goal_surprise = 0.f;
        float goal_bone_smile = 0.f;
        float target_lip_time = fi.lip_talk_peak_sec;

        const bool has_rich = (mc >= 16);
        const float breathe = 0.5f + 0.5f * std::sin(fs.breathe_phase);

        auto apply_battle_morphs = [&](float strength) {
            if (fi.has_eye_battle && mc > 0) {
                ontos_overlay_facial_clip(b.main_part.asset, ONTOS_FACIAL_EYE_BATTLE, -1.f, strength,
                                          goal_m.data(), mc, nullptr, nullptr, 0);
            } else if (has_rich) {
                add_m(ids.mabu_nirami, 0.52f * strength);
                add_pair(ids.mayu_angry_l, ids.mayu_angry_r, 0.62f * strength);
                add_pair(ids.mayu_in_l, ids.mayu_in_r, 0.25f * strength);
            }
            if (!has_rich) goal_battle = std::max(goal_battle, strength);
        };

        auto apply_smile_mood = [&](float strength) {
            if (has_rich) {
                add_m(ids.mouth_smile, 0.52f * strength);
                if (ids.mouth_smileb >= 0 && ids.mouth_smileb != ids.mouth_smile) {
                    add_m(ids.mouth_smileb, 0.20f * strength);
                }
                add_pair(ids.mayu_joy_l, ids.mayu_joy_r, 0.22f * strength);
                add_m(ids.mabu_smile, 0.16f * strength);
            } else {
                goal_bone_smile = std::max(goal_bone_smile, strength);
            }
        };

        auto apply_shout_mood = [&](float battle_w, float mouth_w) {
            apply_battle_morphs(battle_w);
            if (has_rich) {
                add_m(ids.mouth_shout, 0.85f * mouth_w);
                if (ids.ex_mouth_shouta >= 0 && ids.ex_mouth_shouta != ids.mouth_shout) {
                    add_m(ids.ex_mouth_shouta, 0.35f * mouth_w);
                }
                if (ids.mouth_shout < 0) add_m(ids.mouth_open, 0.80f * mouth_w);
            } else if (fi.has_lip_talk) {
                goal_lip = std::max(goal_lip, mouth_w);
                target_lip_time = fi.lip_talk_peak_sec;
            }
        };

        auto apply_wince_mood = [&](float strength) {
            if (has_rich) {
                add_m(ids.mabu_mabusi, 0.85f * strength);
                add_pair(ids.mabu_close_l, ids.mabu_close_r, 0.36f * strength);
                add_pair(ids.mayu_angryb_l, ids.mayu_angryb_r, 0.55f * strength);
                add_pair(ids.mayu_fear_l, ids.mayu_fear_r, 0.45f * strength);
                add_pair(ids.mouth_oko_l, ids.mouth_oko_r, 0.65f * strength);
                add_m(ids.mouth_shock, 0.28f * strength);
            } else {
                goal_battle = std::max(goal_battle, 0.85f * strength);
                goal_close = std::max(goal_close, 0.52f * strength);
            }
        };

        auto apply_surprise_mood = [&](float strength) {
            if (fi.has_surprise && mc > 0) {
                ontos_overlay_facial_clip(b.main_part.asset, ONTOS_FACIAL_EYE_SURPRISE, -1.f, strength,
                                          goal_m.data(), mc, nullptr, nullptr, 0);
                ontos_overlay_facial_clip(b.main_part.asset, ONTOS_FACIAL_BROW_SURPRISE, -1.f, strength,
                                          goal_m.data(), mc, nullptr, nullptr, 0);
                add_m(ids.mouth_o, 0.65f * strength);
            } else if (has_rich) {
                add_m(ids.mabu_over, 0.88f * strength);
                add_pair(ids.mayu_hi_l, ids.mayu_hi_r, 0.78f * strength);
                add_m(ids.mouth_o, 0.62f * strength);
                if (ids.mouth_o < 0) add_m(ids.mouth_open, 0.55f * strength);
            } else {
                if (fi.has_surprise) goal_surprise = std::max(goal_surprise, strength);
                if (fi.has_lip_talk) {
                    goal_lip = std::max(goal_lip, 0.48f * strength);
                    target_lip_time = fi.lip_talk_peak_sec;
                }
            }
        };

        switch (expression_mode_) {
        case ExpressionMode::Auto: {
            if (has_clip_morphs != 0) {
                // Honor official hand-authored clip morph tracks (damage / knockback / down / dead / rise) at 100%!
                goal_m = clip_morphs;
            } else if (voice_speaking_ && voice_mood_ != VoiceMood::None) {
                // Voice-driven adaptive mood while speaking in Auto mode.
                if (voice_mood_ == VoiceMood::Warm) {
                    const float smile_w = (0.72f + 0.06f * breathe) * (1.f - 0.30f * voice_env_smooth_);
                    apply_smile_mood(smile_w);
                } else if (voice_mood_ == VoiceMood::Fierce) {
                    apply_battle_morphs(0.78f);
                } else if (voice_mood_ == VoiceMood::Shout) {
                    apply_battle_morphs(0.96f);
                } else if (voice_mood_ == VoiceMood::Wince) {
                    apply_wince_mood(0.58f);
                }
            } else if (b.active_cat == static_cast<int8_t>(AnimCategory::Idle)) {
                const bool is_fidget = (b.active_entry != b.idle_base_entry &&
                                        std::find(b.idle_fidget_entries.begin(), b.idle_fidget_entries.end(),
                                                  b.active_entry) != b.idle_fidget_entries.end());
                const float smile_w = (is_fidget ? 0.92f : 0.68f) + 0.08f * breathe;
                apply_smile_mood(smile_w);
            } else if (b.active_cat == static_cast<int8_t>(AnimCategory::BattleIdle)) {
                apply_battle_morphs(0.88f);
                if (has_rich) add_pair(ids.mouth_oko_l, ids.mouth_oko_r, 0.18f);
            } else if (b.active_cat == static_cast<int8_t>(AnimCategory::Art) ||
                       b.active_cat == static_cast<int8_t>(AnimCategory::Special)) {
                const bool is_sp = (b.active_cat == static_cast<int8_t>(AnimCategory::Special));
                float dur = 0.f;
                if (b.active_entry >= 0 && static_cast<size_t>(b.active_entry) < b.entries.size()) {
                    dur = b.entries[static_cast<size_t>(b.active_entry)].total_duration;
                }
                const float u = (dur > 0.05f) ? std::clamp(b.clip_time / dur, 0.f, 1.f) : 0.5f;
                const float env = std::sin(kPi * std::clamp((u - 0.12f) / 0.66f, 0.f, 1.f));
                apply_shout_mood(1.0f, env * (is_sp ? 0.92f : 0.68f));
            } else if (b.active_cat == static_cast<int8_t>(AnimCategory::Hit)) {
                apply_wince_mood(0.95f);
            }
            break;
        }
        case ExpressionMode::Smile:
            apply_smile_mood(1.05f + 0.06f * breathe);
            break;
        case ExpressionMode::Fierce:
            apply_battle_morphs(1.0f);
            if (has_rich) add_pair(ids.mouth_oko_l, ids.mouth_oko_r, 0.25f);
            break;
        case ExpressionMode::Shout:
            apply_shout_mood(1.0f, 0.95f + 0.05f * breathe);
            break;
        case ExpressionMode::Wince:
            apply_wince_mood(1.0f);
            break;
        case ExpressionMode::Surprise:
            apply_surprise_mood(1.0f);
            break;
        case ExpressionMode::Closed:
            if (fi.has_eye_close && mc > 0) {
                ontos_overlay_facial_clip(b.main_part.asset, ONTOS_FACIAL_EYE_CLOSE, -1.f, 1.0f,
                                          goal_m.data(), mc, nullptr, nullptr, 0);
            } else if (has_rich) {
                add_pair(ids.mabu_close_l, ids.mabu_close_r, 1.0f);
            } else {
                goal_close = 1.0f;
            }
            apply_smile_mood(0.45f);
            break;
        case ExpressionMode::Neutral:
        default:
            break;
        }

        // Layer natural blink smoothly on top (works on both morph-driven and FC_libA bone-driven characters).
        if (blink_w > 1e-3f) {
            if (fi.has_eye_close && mc > 0) {
                std::vector<float> blink_m(mc, 0.f);
                ontos_overlay_facial_clip(b.main_part.asset, ONTOS_FACIAL_EYE_CLOSE, -1.f, blink_w,
                                          blink_m.data(), mc, nullptr, nullptr, 0);
                for (uint32_t i = 0; i < mc; ++i) {
                    if (blink_m[i] > goal_m[i]) goal_m[i] = blink_m[i];
                }
            } else if (has_rich) {
                if (ids.mabu_close_l >= 0) {
                    auto& dst = goal_m[static_cast<size_t>(ids.mabu_close_l)];
                    dst = std::max(dst, blink_w);
                }
                if (ids.mabu_close_r >= 0) {
                    auto& dst = goal_m[static_cast<size_t>(ids.mabu_close_r)];
                    dst = std::max(dst, blink_w);
                }
            } else {
                goal_close = std::max(goal_close, blink_w);
            }
        }

        // Real-time RMS voice lip-sync overlay (works seamlessly on both Morph Target and FC_* bone-only characters).
        const bool lip_active = voice_speaking_ || voice_env_smooth_ > 1e-3f;
        if (lip_active && voice_env_smooth_ > 1e-3f) {
            const float amp = std::clamp(voice_env_smooth_, 0.f, 1.f);
            const float syl = 0.5f + 0.5f * std::sin(voice_phase_);
            if (has_rich) {
                // Relax static closed-mouth frown while speaking so jaw/lip morphs stay natural.
                if (ids.mouth_oko_l >= 0) goal_m[static_cast<size_t>(ids.mouth_oko_l)] *= (1.f - 0.85f * amp);
                if (ids.mouth_oko_r >= 0) goal_m[static_cast<size_t>(ids.mouth_oko_r)] *= (1.f - 0.85f * amp);
                if (ids.mouth_talk >= 0) {
                    add_m(ids.mouth_talk, amp * (0.66f + 0.28f * syl));
                } else if (ids.mouth_open >= 0) {
                    add_m(ids.mouth_open, amp * (0.64f + 0.26f * syl));
                }
                if (ids.mouth_open >= 0 && ids.mouth_open != ids.mouth_talk) {
                    add_m(ids.mouth_open, amp * (0.22f + 0.16f * syl));
                }
                if (ids.mouth_o >= 0) {
                    add_m(ids.mouth_o, amp * 0.26f * (1.f - syl));
                }
                if (voice_mood_ == VoiceMood::Shout && amp > 0.45f) {
                    add_m(ids.mouth_shout, (amp - 0.45f) * 1.15f);
                }
            } else if (fi.has_lip_talk) {
                goal_lip = std::max(goal_lip, std::clamp(amp * 1.15f, 0.f, 1.0f));
                const float ldur = fi.lip_talk_duration;
                if (ldur > 0.08f) {
                    const float u = 0.15f + 0.70f * (0.5f + 0.5f * std::sin(voice_phase_ * 0.65f));
                    target_lip_time = ldur * u;
                } else {
                    target_lip_time = fi.lip_talk_peak_sec;
                }
            }
        }

        // Smooth interpolation (~0.14 s for mood shifts; snappy for fast blink close and voice lip-sync).
        const float k_mood = (!fs.morphs_initialized) ? 1.f : (1.f - std::exp(-16.f * std::max(dt, 0.008f)));
        const float k_fast = (!fs.morphs_initialized || blink_w > 0.05f) ? 1.f : k_mood;
        const float k_lip  = (!fs.morphs_initialized) ? 1.f : (1.f - std::exp(-34.f * std::max(dt, 0.008f)));

        auto blend_scalar = [&](float& cur, float goal, float k) {
            const float next = cur + (goal - cur) * k;
            if (std::fabs(next - cur) > 1e-4f) out_changed = true;
            cur = (std::fabs(goal - next) < 5e-4f) ? goal : next;
        };
        blend_scalar(fs.w_close, goal_close, k_fast);
        blend_scalar(fs.w_battle, goal_battle, k_mood);
        blend_scalar(fs.w_lip, goal_lip, lip_active ? k_lip : k_mood);
        blend_scalar(fs.w_surprise, goal_surprise, k_mood);
        blend_scalar(fs.bone_smile, goal_bone_smile, k_mood);
        if (lip_active && std::fabs(target_lip_time - fs.lip_time) > 1e-3f) out_changed = true;
        fs.lip_time = target_lip_time;

        for (uint32_t i = 0; i < mc; ++i) {
            const int32_t ii = static_cast<int32_t>(i);
            const bool is_lid = (ii == ids.mabu_close_l || ii == ids.mabu_close_r);
            const bool is_lip_m = lip_active && (ii == ids.mouth_talk || ii == ids.mouth_open ||
                                                 ii == ids.mouth_o || ii == ids.mouth_shout);
            const float k = is_lid ? k_fast : (is_lip_m ? k_lip : k_mood);
            const float next = fs.cur_morphs[i] + (goal_m[i] - fs.cur_morphs[i]) * k;
            if (std::fabs(next - fs.cur_morphs[i]) > 2e-4f) out_changed = true;
            fs.cur_morphs[i] = (std::fabs(goal_m[i] - next) < 5e-4f) ? goal_m[i] : next;
        }
        if (!fs.morphs_initialized) {
            fs.morphs_initialized = true;
            out_changed = true;
        }
        if (alive && (std::fabs(fs.gaze_yaw - fs.gaze_goal_yaw) > 1e-4f ||
                      std::fabs(fs.gaze_pitch - fs.gaze_goal_pitch) > 1e-4f)) {
            out_changed = true;
        }
    }

    void apply_facial_to_bundle_locked(GpuBundle& b) {
        if (!b.has_facial || !b.main_part.asset) return;
        auto& mp = b.main_part;
        auto& fs = b.facial;
        const auto& fi = mp.facial_info;
        const auto& ids = mp.facial_ids;
        const uint32_t nb = mp.bone_count;

        // 1) Restore clean post-crossfade body pose before overlaying FC_* facial bones (prevents drift when paused!).
        if (nb > 0 && mp.base_body_model_mats.size() >= static_cast<size_t>(nb) * 16u &&
            mp.base_body_skin_mats.size() >= static_cast<size_t>(nb) * 16u) {
            mp.cur_model_mats = mp.base_body_model_mats;
            mp.cur_skin_mats = mp.base_body_skin_mats;
            bool bones_modified = false;

            if (fs.w_battle > 1e-3f && fi.has_eye_battle) {
                ontos_overlay_facial_clip(mp.asset, ONTOS_FACIAL_EYE_BATTLE, -1.f, fs.w_battle,
                                          nullptr, 0, mp.cur_model_mats.data(), mp.cur_skin_mats.data(), nb);
                bones_modified = true;
            }
            if (fs.w_surprise > 1e-3f && fi.has_surprise) {
                ontos_overlay_facial_clip(mp.asset, ONTOS_FACIAL_EYE_SURPRISE, -1.f, fs.w_surprise,
                                          nullptr, 0, mp.cur_model_mats.data(), mp.cur_skin_mats.data(), nb);
                ontos_overlay_facial_clip(mp.asset, ONTOS_FACIAL_BROW_SURPRISE, -1.f, fs.w_surprise,
                                          nullptr, 0, mp.cur_model_mats.data(), mp.cur_skin_mats.data(), nb);
                bones_modified = true;
            }
            if (fs.w_lip > 1e-3f && fi.has_lip_talk) {
                ontos_overlay_facial_clip(mp.asset, ONTOS_FACIAL_LIP_TALK, fs.lip_time, fs.w_lip,
                                          nullptr, 0, mp.cur_model_mats.data(), mp.cur_skin_mats.data(), nb);
                bones_modified = true;
            }
            if (fs.w_close > 1e-3f && fi.has_eye_close) {
                ontos_overlay_facial_clip(mp.asset, ONTOS_FACIAL_EYE_CLOSE, -1.f, fs.w_close,
                                          nullptr, 0, mp.cur_model_mats.data(), mp.cur_skin_mats.data(), nb);
                bones_modified = true;
            }

            // Subtle smile lift on bone-only rare blades (FC_dim_L/R corners + gentle FC_bwA lift)
            if (fs.bone_smile > 1e-3f && fi.morph_count < 16) {
                auto shift_bone_local = [&](int32_t bi, Vec3 dt) {
                    if (bi < 0 || static_cast<uint32_t>(bi) >= nb || mp.bone_inv_binds.size() != nb) return;
                    Mat4 cur{};
                    std::memcpy(cur.data(), mp.cur_model_mats.data() + static_cast<size_t>(bi) * 16u, 64);
                    Mat4 dm = mat4_identity();
                    dm[12] = dt.x; dm[13] = dt.y; dm[14] = dt.z;
                    const Mat4 nm = mat4_mul(cur, dm);
                    const Mat4 sk = mat4_mul(nm, mp.bone_inv_binds[static_cast<size_t>(bi)]);
                    std::memcpy(mp.cur_model_mats.data() + static_cast<size_t>(bi) * 16u, nm.data(), 64);
                    std::memcpy(mp.cur_skin_mats.data() + static_cast<size_t>(bi) * 16u, sk.data(), 64);
                    bones_modified = true;
                };
                shift_bone_local(ids.fc_dim_l, {0.f, 0.0028f * fs.bone_smile, 0.f});
                shift_bone_local(ids.fc_dim_r, {0.f, 0.0028f * fs.bone_smile, 0.f});
                shift_bone_local(ids.fc_bwa_l, {0.f, 0.0018f * fs.bone_smile, 0.f});
                shift_bone_local(ids.fc_bwa_r, {0.f, 0.0018f * fs.bone_smile, 0.f});
            }

            // Subtle living eye gaze micro-saccade on FC_eye_L / FC_eye_R
            if ((std::fabs(fs.gaze_yaw) > 1e-4f || std::fabs(fs.gaze_pitch) > 1e-4f) &&
                mp.bone_inv_binds.size() == nb) {
                const float hy = fs.gaze_yaw * 0.5f;
                const float hp = fs.gaze_pitch * 0.5f;
                const Quat qy{0.f, std::sin(hy), 0.f, std::cos(hy)};
                const Quat qz{0.f, 0.f, std::sin(hp), std::cos(hp)};
                const Quat qg = quat_norm({
                    qy.w * qz.x + qy.x * qz.w + qy.y * qz.z - qy.z * qz.y,
                    qy.w * qz.y - qy.x * qz.z + qy.y * qz.w + qy.z * qz.x,
                    qy.w * qz.z + qy.x * qz.y - qy.y * qz.x + qy.z * qz.w,
                    qy.w * qz.w - qy.x * qz.x - qy.y * qz.y - qy.z * qz.z,
                });
                const Mat4 rot_m = trs_to_mat4({{}, qg, {1.f, 1.f, 1.f}});
                for (int32_t ebi : {ids.fc_eye_l, ids.fc_eye_r}) {
                    if (ebi < 0 || static_cast<uint32_t>(ebi) >= nb) continue;
                    Mat4 cur{};
                    std::memcpy(cur.data(), mp.cur_model_mats.data() + static_cast<size_t>(ebi) * 16u, 64);
                    const Mat4 nm = mat4_mul(cur, rot_m);
                    const Mat4 sk = mat4_mul(nm, mp.bone_inv_binds[static_cast<size_t>(ebi)]);
                    std::memcpy(mp.cur_model_mats.data() + static_cast<size_t>(ebi) * 16u, nm.data(), 64);
                    std::memcpy(mp.cur_skin_mats.data() + static_cast<size_t>(ebi) * 16u, sk.data(), 64);
                    bones_modified = true;
                }
            }

            if (bones_modified) {
                mp.slot_bones_dirty = {true, true, true};
            }
        }

        // 2) Apply sparse vertex morph targets strictly onto [morph_vert_min .. morph_vert_max] when weights changed.
        if (mp.vbo_stride > 0 && !mp.morphed_verts.empty() && !fs.cur_morphs.empty()) {
            bool weights_changed = (fs.prev_applied_morphs.size() != fs.cur_morphs.size());
            if (!weights_changed) {
                for (size_t i = 0; i < fs.cur_morphs.size(); ++i) {
                    if (std::fabs(fs.cur_morphs[i] - fs.prev_applied_morphs[i]) > 2e-4f) {
                        weights_changed = true;
                        break;
                    }
                }
            }
            if (weights_changed) {
                ontos_apply_morphs(mp.asset, fs.cur_morphs.data(), static_cast<uint32_t>(fs.cur_morphs.size()),
                                   mp.morphed_verts.data(), fi.morph_vert_min,
                                   static_cast<uint32_t>(mp.morphed_verts.size()));
                fs.prev_applied_morphs = fs.cur_morphs;
                mp.slot_morphs_dirty = {true, true, true};
            }
        }
    }

    void eval_bundle_pose_locked(GpuBundle& b) {
        if (!b.main_part.asset || !b.main_part.bone_count) return;
        const uint32_t nb = b.main_part.bone_count;
        if (b.main_part.cur_skin_mats.size() < static_cast<size_t>(nb) * 16u)
            b.main_part.cur_skin_mats.resize(static_cast<size_t>(nb) * 16u);
        if (b.main_part.cur_model_mats.size() < static_cast<size_t>(nb) * 16u)
            b.main_part.cur_model_mats.resize(static_cast<size_t>(nb) * 16u);

        int32_t raw_clip = -1;
        float local_time = b.clip_time;
        b.active_stage = 0;
        if (b.active_entry >= 0 && static_cast<size_t>(b.active_entry) < b.entries.size()) {
            const auto& ae = b.entries[static_cast<size_t>(b.active_entry)];
            float acc = 0.f;
            for (size_t si = 0; si < ae.segments.size(); ++si) {
                const float sd = ae.seg_durations[si];
                if (b.clip_time <= acc + sd || si + 1 == ae.segments.size()) {
                    raw_clip = ae.segments[si];
                    local_time = std::clamp(b.clip_time - acc, 0.f, sd);
                    b.active_stage = static_cast<uint8_t>(si);
                    break;
                }
                acc += sd;
            }
        }

        if (ontos_eval_pose(b.main_part.asset, raw_clip, local_time,
                            b.main_part.cur_skin_mats.data(), b.main_part.cur_model_mats.data(),
                            nb) == ONTOS_OK) {
            if (b.blend_active() && b.blend_from_local.size() == nb &&
                b.main_part.bone_inv_binds.size() == nb && b.main_part.bone_topo.size() == nb) {
                const float w = smoothstep01(b.blend_elapsed / b.blend_duration);
                std::vector<Trs> target_local;
                extract_local_trs(b.main_part, target_local);
                std::vector<Mat4> blended_models(nb, mat4_identity());
                for (uint32_t bi : b.main_part.bone_topo) {
                    const Mat4 loc = trs_to_mat4(trs_blend(b.blend_from_local[bi], target_local[bi], w));
                    const int32_t par = (bi < b.main_part.bone_parents.size()) ? b.main_part.bone_parents[bi] : -1;
                    blended_models[bi] = (par >= 0 && static_cast<uint32_t>(par) < nb)
                                             ? mat4_mul(blended_models[static_cast<uint32_t>(par)], loc)
                                             : loc;
                }
                for (uint32_t bi = 0; bi < nb; ++bi) {
                    const Mat4 sk = mat4_mul(blended_models[bi], b.main_part.bone_inv_binds[bi]);
                    std::memcpy(b.main_part.cur_model_mats.data() + static_cast<size_t>(bi) * 16u,
                                blended_models[bi].data(), 64);
                    std::memcpy(b.main_part.cur_skin_mats.data() + static_cast<size_t>(bi) * 16u,
                                sk.data(), 64);
                }
            }
            b.facial.last_raw_clip = raw_clip;
            b.facial.last_local_time = local_time;
            b.main_part.base_body_model_mats = b.main_part.cur_model_mats;
            b.main_part.base_body_skin_mats = b.main_part.cur_skin_mats;
            if (b.has_facial) {
                apply_facial_to_bundle_locked(b);
            }
            b.main_part.slot_bones_dirty = {true, true, true};
            update_live_track_delta_locked(b);
            for (auto& att : b.attaches) {
                if (!att.active || att.fixed_xform || att.bone_idx < 0 ||
                    static_cast<size_t>(att.bone_idx + 1) * 16u > b.main_part.cur_model_mats.size())
                    continue;
                if (att.use_sheath_fallback) {
                    att.hidden_pose = false;
                    att.xform = compute_sheath_fallback_xform(
                        b.main_part.cur_model_mats, att.bone_idx, att.sheath_head_idx, att.mirror_sheath);
                } else {
                    const float* wm = b.main_part.cur_model_mats.data() + static_cast<size_t>(att.bone_idx) * 16u;
                    std::memcpy(att.xform.data(), wm, 64);
                    // Systemic guard: hide weapon during Blade toss-away frames where EX_wp_R/L shoots off-screen.
                    bool tossed = false;
                    if (att.ref_spine_idx >= 0 &&
                        static_cast<size_t>(att.ref_spine_idx + 1) * 16u <= b.main_part.cur_model_mats.size()) {
                        const float* sp = b.main_part.cur_model_mats.data() + static_cast<size_t>(att.ref_spine_idx) * 16u;
                        const Vec3 d{wm[12] - sp[12], wm[13] - sp[13], wm[14] - sp[14]};
                        tossed = (dot3(d, d) > 2.2f * 2.2f);
                    }
                    att.hidden_pose = tossed;
                }
            }
        }
        for (auto& att : b.attaches) {
            if (!att.active || !att.part.asset || att.part.bone_count == 0)
                continue;
            AttachClipMatch m{att.part.initial_clip, att.duration, true};
            if (raw_clip >= 0 && static_cast<size_t>(raw_clip) < att.clip_map.size()) {
                m = att.clip_map[static_cast<size_t>(raw_clip)];
            }
            if (m.clip_idx < 0)
                continue;
            const uint32_t anb = att.part.bone_count;
            if (att.part.cur_skin_mats.size() < static_cast<size_t>(anb) * 16u)
                att.part.cur_skin_mats.resize(static_cast<size_t>(anb) * 16u);
            const float at = (m.duration <= 0.001f)
                                 ? 0.f
                                 : (m.loop ? std::fmod(b.clip_time, m.duration)
                                           : std::clamp(local_time, 0.f, m.duration));
            if (ontos_eval_pose(att.part.asset, m.clip_idx, at,
                                att.part.cur_skin_mats.data(), nullptr, anb) == ONTOS_OK) {
                att.part.slot_bones_dirty = {true, true, true};
            }
        }
        dirty_.store(true, std::memory_order_release);
    }

    void reset_follow_spring_locked() {
        follow_offset_ = {};
        follow_vel_ = {};
        follow_dist_boost_ = 0.f;
        follow_boost_vel_ = 0.f;
    }

    void refresh_model_metrics_locked(const GpuBundle& b) {
        const Vec3 size = b.bounds_max - b.bounds_min;
        const float radius = std::max(0.25f, 0.5f * std::sqrt(dot3(size, size)));
        const Vec3 center = (b.bounds_min + b.bounds_max) * 0.5f;
        model_radius_ = radius;
        base_center_ = {center.x, b.bounds_min.y + size.y * 0.48f, center.z};
        if (b.hover_on_stage) {
            // Frame both the levitating weapon and the Aether pedestal disc cleanly in view.
            base_center_.y -= b.hover_drop * 0.22f;
        }
        cam_min_dist_ = std::max(0.18f, radius * 0.28f);
        cam_max_dist_ = std::max(4.0f, radius * 6.0f);
    }

    void apply_default_camera_locked(const GpuBundle& b, CameraPreset preset, bool snap) {
        preset_ = preset;
        resonance_active_ = false;
        resonance_orbit_ = false;
        confront_anchored_ = false;
        refresh_model_metrics_locked(b);

        if (preset == CameraPreset::Head && b.has_head) {
            goal_target_ = b.head_pos;
            goal_yaw_ = 0.22f;
            goal_pitch_ = 0.06f;
            goal_dist_ = std::clamp(model_radius_ * 0.78f, 0.40f, model_radius_ * 1.38f);
        } else {
            goal_target_ = base_center_;
            goal_yaw_ = -0.35f;
            goal_pitch_ = b.hover_on_stage ? 0.18f : 0.14f;
            goal_dist_ = std::max(0.75f, model_radius_ * (b.hover_on_stage ? 2.52f : 2.38f));
        }

        if (snap) {
            cam_target_ = goal_target_;
            cam_yaw_ = goal_yaw_;
            cam_pitch_ = goal_pitch_;
            cam_dist_ = goal_dist_;
            cam_moving_ = false;
        } else {
            cam_moving_ = true;
        }
    }

    void start_resonance_sweep_locked(const GpuBundle& b) {
        refresh_model_metrics_locked(b);
        resonance_active_ = true;
        resonance_orbit_ = false;
        resonance_t_ = 0.f;
        res_start_target_ = b.has_head
            ? (b.head_pos * 0.72f + base_center_ * 0.28f)
            : (base_center_ + Vec3{0.f, model_radius_ * 0.30f, 0.f});
        res_start_yaw_ = 0.62f;
        res_start_pitch_ = -0.08f;
        res_start_dist_ = std::clamp(model_radius_ * 0.92f, 0.42f, model_radius_ * 1.28f);

        res_end_target_ = base_center_;
        res_end_yaw_ = -0.36f;
        res_end_pitch_ = b.hover_on_stage ? 0.18f : 0.13f;
        res_end_dist_ = std::max(0.75f, model_radius_ * (b.hover_on_stage ? 2.55f : 2.42f));

        cam_target_ = res_start_target_;
        cam_yaw_ = res_start_yaw_;
        cam_pitch_ = res_start_pitch_;
        cam_dist_ = res_start_dist_;
        goal_target_ = cam_target_;
        goal_yaw_ = cam_yaw_;
        goal_pitch_ = cam_pitch_;
        goal_dist_ = cam_dist_;
        cam_moving_ = false;
    }

    void apply_camera_for_active_mode_locked(const GpuBundle& b, bool snap) {
        if (camera_mode_ == CameraMode::Resonance) {
            confront_anchored_ = false;
            start_resonance_sweep_locked(b);
            return;
        }
        if (camera_mode_ == CameraMode::Confront) {
            const bool was_anchored = confront_anchored_;
            resonance_active_ = false;
            resonance_orbit_ = false;
            refresh_model_metrics_locked(b);
            confront_anchored_ = true;
            const Vec3 goal_eye = compute_confront_eye_goal_locked(b);
            if (snap) {
                confront_eye_ = goal_eye;
                confront_eye_vel_ = {};
            } else if (!was_anchored) {
                // Start smooth transition from current orbit eye into the fixed impact position.
                const float cp = std::cos(cam_pitch_), sp = std::sin(cam_pitch_);
                const float cy = std::cos(cam_yaw_), sy = std::sin(cam_yaw_);
                const Vec3 cur_tgt = cam_target_ + follow_offset_;
                confront_eye_ = {
                    cur_tgt.x + cam_dist_ * cp * sy,
                    cur_tgt.y + cam_dist_ * sp,
                    cur_tgt.z + cam_dist_ * cp * cy,
                };
                confront_eye_vel_ = {};
            }
            cam_target_ = base_center_;
            goal_target_ = base_center_;
            cam_yaw_ = 0.f;
            goal_yaw_ = 0.f;
            cam_pitch_ = -0.07f;
            goal_pitch_ = -0.07f;
            cam_dist_ = std::max(0.75f, model_radius_ * 2.25f);
            goal_dist_ = cam_dist_;
            cam_moving_ = false;
            return;
        }
        confront_anchored_ = false;
        apply_default_camera_locked(b, snap ? CameraPreset::Full : preset_, snap);
    }

    bool init_gpu(nxrt::gfx::Device& dev) {
        if (gpu_ready_) return true;
        dev_ = &dev;
        VkDevice d = dev.device();

        // Detect 4x MSAA support on both color and depth targets.
        const auto& limits = dev.properties().limits;
        const VkSampleCountFlags msaa_mask =
            limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts;
        msaa_samples_ = (msaa_mask & VK_SAMPLE_COUNT_4_BIT) ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;

        // 3x3 sampler table indexed by (wrap_u * 3 + wrap_v): 0=ClampToEdge, 1=Repeat, 2=MirrorRepeat.
        const VkSamplerAddressMode kModes[3] = {
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            VK_SAMPLER_ADDRESS_MODE_REPEAT,
            VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
        };
        for (int u = 0; u < 3; ++u) {
            for (int v = 0; v < 3; ++v) {
                VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
                sci.magFilter = VK_FILTER_LINEAR;
                sci.minFilter = VK_FILTER_LINEAR;
                sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
                sci.addressModeU = kModes[u];
                sci.addressModeV = kModes[v];
                sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                sci.maxAnisotropy = dev.features().sampler_anisotropy ? 4.0f : 1.0f;
                sci.anisotropyEnable = dev.features().sampler_anisotropy ? VK_TRUE : VK_FALSE;
                if (vkCreateSampler(d, &sci, nullptr, &samplers_[u * 3 + v]) != VK_SUCCESS) return false;
            }
        }
        sampler_ = samplers_[1 * 3 + 1];

        // Hardware PCF comparison sampler for the 1024x1024 studio shadow map
        {
            VkSamplerCreateInfo ssci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            ssci.magFilter = VK_FILTER_LINEAR;
            ssci.minFilter = VK_FILTER_LINEAR;
            ssci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            ssci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
            ssci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
            ssci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
            ssci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
            ssci.compareEnable = VK_TRUE;
            ssci.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
            if (vkCreateSampler(d, &ssci, nullptr, &shadow_sampler_) != VK_SUCCESS) return false;
        }

        // Mesh descriptor set layout (0=Dynamic UBO, 1=Dynamic Bone SSBO, 2=Albedo, 3=Normal, 4=ORM/SPM, 5=Emissive/GLO, 6=ShadowMap)
        VkDescriptorSetLayoutBinding binds[7] = {};
        binds[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        binds[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
        binds[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        binds[3] = {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        binds[4] = {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        binds[5] = {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        binds[6] = {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo dsl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dsl.bindingCount = 7;
        dsl.pBindings = binds;
        if (vkCreateDescriptorSetLayout(d, &dsl, nullptr, &ds_layout_) != VK_SUCCESS) return false;

        VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(StudioPush)};
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &ds_layout_;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(d, &pli, nullptr, &pipe_layout_) != VK_SUCCESS) return false;

        // Stage descriptor set layout (0=Dynamic UBO) + pipeline layout
        VkDescriptorSetLayoutBinding stage_bind = {
            0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo stage_dsl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        stage_dsl.bindingCount = 1;
        stage_dsl.pBindings = &stage_bind;
        if (vkCreateDescriptorSetLayout(d, &stage_dsl, nullptr, &stage_ds_layout_) != VK_SUCCESS) return false;

        VkPushConstantRange stage_pcr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(StagePush)};
        VkPipelineLayoutCreateInfo stage_pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        stage_pli.setLayoutCount = 1;
        stage_pli.pSetLayouts = &stage_ds_layout_;
        stage_pli.pushConstantRangeCount = 1;
        stage_pli.pPushConstantRanges = &stage_pcr;
        if (vkCreatePipelineLayout(d, &stage_pli, nullptr, &stage_pipe_layout_) != VK_SUCCESS) return false;

        // Backdrop pipeline layout (shares Dynamic StudioUbo for theme_info & parallax)
        VkPipelineLayoutCreateInfo bg_pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        bg_pli.setLayoutCount = 1;
        bg_pli.pSetLayouts = &stage_ds_layout_;
        if (vkCreatePipelineLayout(d, &bg_pli, nullptr, &bg_pipe_layout_) != VK_SUCCESS) return false;

        VkDescriptorPoolSize pool_sizes[3] = {
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1024},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6144},
        };
        VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dpi.maxSets = 1024;
        dpi.poolSizeCount = 3;
        dpi.pPoolSizes = pool_sizes;
        if (vkCreateDescriptorPool(d, &dpi, nullptr, &desc_pool_) != VK_SUCCESS) return false;

        // Shader modules
        auto make_mod = [&](const uint32_t* words, size_t bytes) -> VkShaderModule {
            VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.codeSize = bytes;
            ci.pCode = words;
            VkShaderModule m = VK_NULL_HANDLE;
            return vkCreateShaderModule(d, &ci, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
        };
        vs_ = make_mod(kStudioMeshVertSpv, sizeof(kStudioMeshVertSpv));
        fs_ = make_mod(kStudioMeshFragSpv, sizeof(kStudioMeshFragSpv));
        shadow_vs_ = make_mod(kStudioShadowVertSpv, sizeof(kStudioShadowVertSpv));
        shadow_fs_ = make_mod(kStudioShadowFragSpv, sizeof(kStudioShadowFragSpv));
        bg_vs_ = make_mod(kStudioBgVertSpv, sizeof(kStudioBgVertSpv));
        bg_fs_ = make_mod(kStudioBgFragSpv, sizeof(kStudioBgFragSpv));
        stage_vs_ = make_mod(kStudioStageVertSpv, sizeof(kStudioStageVertSpv));
        stage_fs_ = make_mod(kStudioStageFragSpv, sizeof(kStudioStageFragSpv));
        if (!vs_ || !fs_ || !shadow_vs_ || !shadow_fs_ || !bg_vs_ || !bg_fs_ || !stage_vs_ || !stage_fs_) return false;

        auto make_mesh_pipe = [&](VkFormat color_fmt, VkSampleCountFlagBits samples,
                                  VkCullModeFlags cull, uint8_t blend_mode, bool depth_write) -> VkPipeline {
            VkPipelineShaderStageCreateInfo stages[2] = {};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs_, "main", nullptr};
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs_, "main", nullptr};

            VkVertexInputBindingDescription vbind = {0, sizeof(OntosVertex), VK_VERTEX_INPUT_RATE_VERTEX};
            VkVertexInputAttributeDescription vattrs[5] = {
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(OntosVertex, pos))},
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(OntosVertex, normal))},
                {2, 0, VK_FORMAT_R32G32_SFLOAT,    static_cast<uint32_t>(offsetof(OntosVertex, uv0))},
                {3, 0, VK_FORMAT_R16G16B16A16_UINT, static_cast<uint32_t>(offsetof(OntosVertex, bone_indices))},
                {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(OntosVertex, bone_weights))},
            };
            VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &vbind;
            vi.vertexAttributeDescriptionCount = 5;
            vi.pVertexAttributeDescriptions = vattrs;

            VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

            VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = 1;
            vp.scissorCount = 1;

            VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = cull;
            rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rs.lineWidth = 1.0f;

            VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = samples;

            VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            ds.depthTestEnable = VK_TRUE;
            ds.depthWriteEnable = depth_write ? VK_TRUE : VK_FALSE;
            ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

            VkPipelineColorBlendAttachmentState cba = {};
            cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            if (blend_mode == 1) {
                cba.blendEnable = VK_TRUE;
                cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                cba.colorBlendOp = VK_BLEND_OP_ADD;
                cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                cba.alphaBlendOp = VK_BLEND_OP_ADD;
            } else if (blend_mode == 2) {
                cba.blendEnable = VK_TRUE;
                cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.colorBlendOp = VK_BLEND_OP_ADD;
                cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.alphaBlendOp = VK_BLEND_OP_ADD;
            }
            VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = 1;
            cb.pAttachments = &cba;

            VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dyn.dynamicStateCount = 2;
            dyn.pDynamicStates = dyn_states;

            VkPipelineRenderingCreateInfo rend = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            rend.colorAttachmentCount = 1;
            rend.pColorAttachmentFormats = &color_fmt;
            rend.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;

            VkGraphicsPipelineCreateInfo pci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            pci.pNext = &rend;
            pci.stageCount = 2;
            pci.pStages = stages;
            pci.pVertexInputState = &vi;
            pci.pInputAssemblyState = &ia;
            pci.pViewportState = &vp;
            pci.pRasterizationState = &rs;
            pci.pMultisampleState = &ms;
            pci.pDepthStencilState = &ds;
            pci.pColorBlendState = &cb;
            pci.pDynamicState = &dyn;
            pci.layout = pipe_layout_;

            VkPipeline p = VK_NULL_HANDLE;
            return vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &pci, nullptr, &p) == VK_SUCCESS ? p : VK_NULL_HANDLE;
        };

        auto make_proc_pipe = [&](VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout,
                                  bool depth_test, bool alpha_blend) -> VkPipeline {
            VkPipelineShaderStageCreateInfo stages[2] = {};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};

            VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = 1;
            vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = msaa_samples_;
            VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            ds.depthTestEnable = depth_test ? VK_TRUE : VK_FALSE;
            ds.depthWriteEnable = VK_FALSE;
            ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

            VkPipelineColorBlendAttachmentState cba = {};
            cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            if (alpha_blend) {
                cba.blendEnable = VK_TRUE;
                cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                cba.colorBlendOp = VK_BLEND_OP_ADD;
                cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                cba.alphaBlendOp = VK_BLEND_OP_ADD;
            }
            VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = 1;
            cb.pAttachments = &cba;

            VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dyn.dynamicStateCount = 2;
            dyn.pDynamicStates = dyn_states;

            VkFormat color_fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
            VkPipelineRenderingCreateInfo rend = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            rend.colorAttachmentCount = 1;
            rend.pColorAttachmentFormats = &color_fmt;
            rend.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;

            VkGraphicsPipelineCreateInfo pci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            pci.pNext = &rend;
            pci.stageCount = 2;
            pci.pStages = stages;
            pci.pVertexInputState = &vi;
            pci.pInputAssemblyState = &ia;
            pci.pViewportState = &vp;
            pci.pRasterizationState = &rs;
            pci.pMultisampleState = &ms;
            pci.pDepthStencilState = &ds;
            pci.pColorBlendState = &cb;
            pci.pDynamicState = &dyn;
            pci.layout = layout;

            VkPipeline p = VK_NULL_HANDLE;
            return vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &pci, nullptr, &p) == VK_SUCCESS ? p : VK_NULL_HANDLE;
        };

        auto make_shadow_pipe = [&](VkCullModeFlags cull) -> VkPipeline {
            VkPipelineShaderStageCreateInfo stages[2] = {};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, shadow_vs_, "main", nullptr};
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, shadow_fs_, "main", nullptr};

            VkVertexInputBindingDescription vbind = {0, sizeof(OntosVertex), VK_VERTEX_INPUT_RATE_VERTEX};
            VkVertexInputAttributeDescription vattrs[5] = {
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(OntosVertex, pos))},
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(OntosVertex, normal))},
                {2, 0, VK_FORMAT_R32G32_SFLOAT,    static_cast<uint32_t>(offsetof(OntosVertex, uv0))},
                {3, 0, VK_FORMAT_R16G16B16A16_UINT, static_cast<uint32_t>(offsetof(OntosVertex, bone_indices))},
                {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(OntosVertex, bone_weights))},
            };
            VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &vbind;
            vi.vertexAttributeDescriptionCount = 5;
            vi.pVertexAttributeDescriptions = vattrs;

            VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = 1;
            vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = cull;
            rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rs.depthBiasEnable = VK_TRUE;
            rs.depthBiasConstantFactor = 1.25f;
            rs.depthBiasSlopeFactor = 1.75f;
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            ds.depthTestEnable = VK_TRUE;
            ds.depthWriteEnable = VK_TRUE;
            ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
            VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = 0;
            VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dyn.dynamicStateCount = 2;
            dyn.pDynamicStates = dyn_states;
            VkPipelineRenderingCreateInfo rend = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            rend.colorAttachmentCount = 0;
            rend.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;

            VkGraphicsPipelineCreateInfo pci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            pci.pNext = &rend;
            pci.stageCount = 2;
            pci.pStages = stages;
            pci.pVertexInputState = &vi;
            pci.pInputAssemblyState = &ia;
            pci.pViewportState = &vp;
            pci.pRasterizationState = &rs;
            pci.pMultisampleState = &ms;
            pci.pDepthStencilState = &ds;
            pci.pColorBlendState = &cb;
            pci.pDynamicState = &dyn;
            pci.layout = pipe_layout_;

            VkPipeline p = VK_NULL_HANDLE;
            return vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &pci, nullptr, &p) == VK_SUCCESS ? p : VK_NULL_HANDLE;
        };

        pipe_bg_            = make_proc_pipe(bg_vs_, bg_fs_, bg_pipe_layout_, false, false);
        pipe_stage_         = make_proc_pipe(stage_vs_, stage_fs_, stage_pipe_layout_, true, true);
        pipe_shadow_cull_   = make_shadow_pipe(VK_CULL_MODE_BACK_BIT);
        pipe_shadow_nocull_ = make_shadow_pipe(VK_CULL_MODE_NONE);
        pipe_opaque_cull_   = make_mesh_pipe(VK_FORMAT_R16G16B16A16_SFLOAT, msaa_samples_, VK_CULL_MODE_BACK_BIT, 0, true);
        pipe_opaque_nocull_ = make_mesh_pipe(VK_FORMAT_R16G16B16A16_SFLOAT, msaa_samples_, VK_CULL_MODE_NONE,     0, true);
        pipe_blend_nocull_  = make_mesh_pipe(VK_FORMAT_R16G16B16A16_SFLOAT, msaa_samples_, VK_CULL_MODE_NONE,     1, false);
        pipe_add_nocull_    = make_mesh_pipe(VK_FORMAT_R16G16B16A16_SFLOAT, msaa_samples_, VK_CULL_MODE_NONE,     2, false);
        pipe_port_cull_     = make_mesh_pipe(VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_CULL_MODE_BACK_BIT, 0, true);
        pipe_port_nocull_   = make_mesh_pipe(VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_CULL_MODE_NONE,     0, true);
        if (!pipe_bg_ || !pipe_stage_ || !pipe_shadow_cull_ || !pipe_shadow_nocull_ ||
            !pipe_opaque_cull_ || !pipe_opaque_nocull_ ||
            !pipe_blend_nocull_ || !pipe_add_nocull_ || !pipe_port_cull_ || !pipe_port_nocull_)
            return false;

        // Per-slot UBO ring (+ 1 dedicated portrait slot)
        if (dev.create_buffer(static_cast<VkDeviceSize>(kUboSlots + 1u) * kUboStride,
                              VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                              nxrt::gfx::MemoryUse::Upload, &ubo_buf_, "studio_ubo") != VK_SUCCESS)
            return false;

        // Allocate stage UBO descriptor set
        VkDescriptorSetAllocateInfo sai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        sai.descriptorPool = desc_pool_;
        sai.descriptorSetCount = 1;
        sai.pSetLayouts = &stage_ds_layout_;
        if (vkAllocateDescriptorSets(d, &sai, &stage_ds_) != VK_SUCCESS) return false;
        VkDescriptorBufferInfo stage_bi = {ubo_buf_.buffer, 0, sizeof(StudioUbo)};
        VkWriteDescriptorSet stage_w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, stage_ds_, 0, 0, 1,
                                        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, nullptr, &stage_bi, nullptr};
        vkUpdateDescriptorSets(d, 1, &stage_w, 0, nullptr);

        // Dummy 1x1 textures (white albedo, flat normal, default ORM, black emissive)
        auto upload_1x1 = [&](const uint8_t rgba[4], nxrt::gfx::Image& img, const char* name) -> bool {
            nxrt::gfx::ImageDesc id;
            id.format = VK_FORMAT_R8G8B8A8_UNORM;
            id.width = 1; id.height = 1;
            id.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            id.name = name;
            if (dev.create_image(id, &img) != VK_SUCCESS) return false;
            nxrt::gfx::Buffer stg;
            if (dev.create_buffer(4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, nxrt::gfx::MemoryUse::Upload, &stg, name) != VK_SUCCESS)
                return false;
            std::memcpy(stg.mapped, rgba, 4);
            dev.flush_buffer(stg);
            dev.submit_once([&](VkCommandBuffer cb) {
                img_barrier(cb, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                            VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                VkBufferImageCopy r = {};
                r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                r.imageExtent = {1, 1, 1};
                vkCmdCopyBufferToImage(cb, stg.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
                img_barrier(cb, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                            VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                            VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            });
            dev.destroy_buffer(stg);
            return true;
        };
        const uint8_t white[4]   = {255, 255, 255, 255};
        const uint8_t flat_n[4]  = {128, 128, 255, 255};
        const uint8_t def_orm[4] = {10,  96,  255, 255};
        const uint8_t black[4]   = {0,   0,   0,   255};
        if (!upload_1x1(white,   dummy_white_,  "studio_white")) return false;
        if (!upload_1x1(flat_n,  dummy_normal_, "studio_flat_nrm")) return false;
        if (!upload_1x1(def_orm, dummy_orm_,    "studio_def_orm")) return false;
        if (!upload_1x1(black,   dummy_black_,  "studio_black")) return false;

        // Main offscreen resolve/sampled RT (1280x720 RGBA16F)
        nxrt::gfx::ImageDesc cid;
        cid.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        cid.width = kViewportW; cid.height = kViewportH;
        cid.samples = VK_SAMPLE_COUNT_1_BIT;
        cid.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        cid.name = "studio_rt_color";
        if (dev.create_image(cid, &rt_color_) != VK_SUCCESS) return false;

        if (msaa_samples_ > VK_SAMPLE_COUNT_1_BIT) {
            nxrt::gfx::ImageDesc mid;
            mid.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            mid.width = kViewportW; mid.height = kViewportH;
            mid.samples = msaa_samples_;
            mid.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            mid.name = "studio_rt_msaa_color";
            if (dev.create_image(mid, &rt_msaa_color_) != VK_SUCCESS) return false;
        }

        nxrt::gfx::ImageDesc did;
        did.format = VK_FORMAT_D32_SFLOAT;
        did.width = kViewportW; did.height = kViewportH;
        did.samples = msaa_samples_;
        did.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        did.name = "studio_rt_depth";
        if (dev.create_image(did, &rt_depth_) != VK_SUCCESS) return false;

        // Lightweight 1024x1024 D32F key-light shadow map (rendered only on dirty frames -> 0.00 ms when static)
        nxrt::gfx::ImageDesc sid;
        sid.format = VK_FORMAT_D32_SFLOAT;
        sid.width = kShadowDim; sid.height = kShadowDim;
        sid.samples = VK_SAMPLE_COUNT_1_BIT;
        sid.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        sid.name = "studio_shadow_depth";
        if (dev.create_image(sid, &shadow_depth_) != VK_SUCCESS) return false;

        // Single shared Portrait Atlas (16x16 = 256 LRU tiles of 160x160 -> 2560x2560 RGBA8)
        // Uses EXACTLY ONE ImGui VkDescriptorSet forever so the 256-slot ImGui pool can never overflow.
        nxrt::gfx::ImageDesc paid;
        paid.format = VK_FORMAT_R8G8B8A8_UNORM;
        paid.width = kPortraitAtlasDim; paid.height = kPortraitAtlasDim;
        paid.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        paid.name = "studio_portrait_atlas";
        const bool atlas_ok = (dev.create_image(paid, &portrait_atlas_) == VK_SUCCESS);

        // Initialize resolve RT + Portrait Atlas to clean initial layouts in one submit.
        dev.submit_once([&](VkCommandBuffer cb) {
            img_barrier(cb, rt_color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            ca.imageView = rt_color_.view;
            ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {kViewportW, kViewportH}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &ca;
            vkCmdBeginRendering(cb, &ri);
            vkCmdEndRendering(cb);
            img_barrier(cb, rt_color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            // Initialize shadow map to 1.0 in DEPTH_STENCIL_READ_ONLY_OPTIMAL so portrait/mesh binds are always valid.
            img_barrier(cb, shadow_depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
            VkRenderingAttachmentInfo sda = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            sda.imageView = shadow_depth_.view;
            sda.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            sda.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            sda.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            sda.clearValue.depthStencil = {1.0f, 0};
            VkRenderingInfo sri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
            sri.renderArea = {{0, 0}, {kShadowDim, kShadowDim}};
            sri.layerCount = 1;
            sri.pDepthAttachment = &sda;
            vkCmdBeginRendering(cb, &sri);
            vkCmdEndRendering(cb);
            img_barrier(cb, shadow_depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            if (atlas_ok && portrait_atlas_) {
                img_barrier(cb, portrait_atlas_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                            VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                VkClearColorValue zero_col = {{0.f, 0.f, 0.f, 0.f}};
                VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                vkCmdClearColorImage(cb, portrait_atlas_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero_col, 1, &sr);
                img_barrier(cb, portrait_atlas_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                            VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                            VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            }
        });
        rt_in_read_layout_ = true;

        rt_hud_handle_ = nxrt::play::register_external_hud_texture(reinterpret_cast<uint64_t>(rt_color_.view));
        if (atlas_ok && portrait_atlas_) {
            const uint64_t ah = nxrt::play::register_external_hud_texture(reinterpret_cast<uint64_t>(portrait_atlas_.view));
            portrait_atlas_handle_.store(ah, std::memory_order_release);
            dev.create_buffer(static_cast<VkDeviceSize>(kUboSlots) * kPortraitUploadsPerFrame * kPortraitByteSize,
                              VK_BUFFER_USAGE_TRANSFER_SRC_BIT, nxrt::gfx::MemoryUse::Upload,
                              &portrait_upload_buf_, "studio_portrait_upload");
        }

        // Portrait offscreen target (160x160 1x RGBA8 + D32F + readback buffer)
        nxrt::gfx::ImageDesc pid;
        pid.format = VK_FORMAT_R8G8B8A8_UNORM;
        pid.width = kPortraitDim; pid.height = kPortraitDim;
        pid.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        pid.name = "studio_portrait_color";
        dev.create_image(pid, &port_color_);

        nxrt::gfx::ImageDesc pdid;
        pdid.format = VK_FORMAT_D32_SFLOAT;
        pdid.width = kPortraitDim; pdid.height = kPortraitDim;
        pdid.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        pdid.name = "studio_portrait_depth";
        dev.create_image(pdid, &port_depth_);

        dev.create_buffer(static_cast<VkDeviceSize>(kPortraitDim) * kPortraitDim * 4u,
                          VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback,
                          &port_readback_, "studio_portrait_rb");

        gpu_ready_ = true;
        NXLOG_I(kTag, "StudioViewport GPU ready (%ux%u RGBA16F %ux MSAA, handle=0x%llx)",
                kViewportW, kViewportH, static_cast<unsigned>(msaa_samples_),
                static_cast<unsigned long long>(rt_hud_handle_));
        return true;
    }

    void destroy_gpu_part(nxrt::gfx::Device& dev, GpuPart& p) {
        if (p.asset) {
            ontos_free(p.asset);
            p.asset = nullptr;
        }
        if (!p.mat_sets.empty() && desc_pool_) {
            vkFreeDescriptorSets(dev.device(), desc_pool_, static_cast<uint32_t>(p.mat_sets.size()), p.mat_sets.data());
            p.mat_sets.clear();
        }
        for (auto& img : p.textures) {
            if (img) dev.destroy_image(img);
        }
        p.textures.clear();
        if (p.vbo) dev.destroy_buffer(p.vbo);
        if (p.ibo) dev.destroy_buffer(p.ibo);
        if (p.bone_ssbo) dev.destroy_buffer(p.bone_ssbo);
    }

    void destroy_gpu(nxrt::gfx::Device& dev) {
        if (!gpu_ready_) return;
        dev.wait_idle();
        if (rt_hud_handle_) {
            nxrt::play::destroy_hud_texture(rt_hud_handle_);
            rt_hud_handle_ = 0;
        }
        if (const uint64_t ah = portrait_atlas_handle_.exchange(0, std::memory_order_acq_rel)) {
            nxrt::play::destroy_hud_texture(ah);
        }
        {
            std::lock_guard<std::mutex> plk(portrait_mu_);
            for (auto& sl : atlas_slots_) sl = {};
            for (auto& [k, pe] : portraits_) {
                pe.atlas_slot = -1;
                pe.disk_checked = false;
                pe.pending_upload = false;
                pe.rgba.clear();
            }
        }
        if (portrait_upload_buf_) dev.destroy_buffer(portrait_upload_buf_);
        if (portrait_atlas_) dev.destroy_image(portrait_atlas_);
        for (auto& [k, b] : gpu_cache_) {
            destroy_gpu_part(dev, b->main_part);
            for (auto& att : b->attaches) {
                if (att.active) destroy_gpu_part(dev, att.part);
            }
        }
        gpu_cache_.clear();
        if (shot_readback_) dev.destroy_buffer(shot_readback_);
        if (port_readback_) dev.destroy_buffer(port_readback_);
        if (port_color_) dev.destroy_image(port_color_);
        if (port_depth_) dev.destroy_image(port_depth_);
        if (rt_msaa_color_) dev.destroy_image(rt_msaa_color_);
        if (rt_color_) dev.destroy_image(rt_color_);
        if (rt_depth_) dev.destroy_image(rt_depth_);
        if (shadow_depth_) dev.destroy_image(shadow_depth_);
        if (dummy_white_) dev.destroy_image(dummy_white_);
        if (dummy_normal_) dev.destroy_image(dummy_normal_);
        if (dummy_orm_) dev.destroy_image(dummy_orm_);
        if (dummy_black_) dev.destroy_image(dummy_black_);
        if (ubo_buf_) dev.destroy_buffer(ubo_buf_);
        VkDevice d = dev.device();
        for (VkPipeline p : {pipe_bg_, pipe_stage_, pipe_shadow_cull_, pipe_shadow_nocull_,
                             pipe_opaque_cull_, pipe_opaque_nocull_,
                             pipe_blend_nocull_, pipe_add_nocull_, pipe_port_cull_, pipe_port_nocull_}) {
            if (p) vkDestroyPipeline(d, p, nullptr);
        }
        for (VkShaderModule m : {vs_, fs_, shadow_vs_, shadow_fs_, bg_vs_, bg_fs_, stage_vs_, stage_fs_}) {
            if (m) vkDestroyShaderModule(d, m, nullptr);
        }
        if (desc_pool_) vkDestroyDescriptorPool(d, desc_pool_, nullptr);
        if (pipe_layout_) vkDestroyPipelineLayout(d, pipe_layout_, nullptr);
        if (stage_pipe_layout_) vkDestroyPipelineLayout(d, stage_pipe_layout_, nullptr);
        if (bg_pipe_layout_) vkDestroyPipelineLayout(d, bg_pipe_layout_, nullptr);
        if (ds_layout_) vkDestroyDescriptorSetLayout(d, ds_layout_, nullptr);
        if (stage_ds_layout_) vkDestroyDescriptorSetLayout(d, stage_ds_layout_, nullptr);
        if (shadow_sampler_) {
            vkDestroySampler(d, shadow_sampler_, nullptr);
            shadow_sampler_ = VK_NULL_HANDLE;
        }
        for (VkSampler& s : samplers_) {
            if (s) {
                vkDestroySampler(d, s, nullptr);
                s = VK_NULL_HANDLE;
            }
        }
        sampler_ = VK_NULL_HANDLE;
        stage_ds_ = VK_NULL_HANDLE;
        gpu_ready_ = false;
    }

    static uint8_t classify_m3_material(bool is_character, const char* mat_name, const char* alb_tex_name) {
        if (!is_character) return 0u;
        std::string m = mat_name ? to_lower_ascii(mat_name) : std::string{};
        std::string t = alb_tex_name ? to_lower_ascii(alb_tex_name) : std::string{};
        auto has = [&](const char* kw) {
            return m.find(kw) != std::string::npos || t.find(kw) != std::string::npos;
        };
        // Eyebrows / eyelashes / eyeline belong to hair/line rather than eye jewel cornea
        if (has("eyebrow") || has("eyelash") || has("eyeline") || has("mayu") || has("matsuge")) return 2u;
        if (has("eye") || has("hitomi") || has("iris")) return 3u;
        if (has("hair") || has("kami")) return 2u;
        if (has("skin") || has("face") || has("hada") || has("mouth") || has("lip")) return 1u;
        if (has("cloth") || has("skirt") || has("cape") || has("mant") || has("ribbon") || has("dress")) return 4u;
        return 0u;
    }

    bool upload_gpu_part(nxrt::gfx::Device& dev, DecodedPart& src, GpuPart& dst, bool keep_asset, bool is_character) {
        const auto& info = src.info;
        if (!info.vertex_count || !info.index_count) return false;
        dst.vert_count = info.vertex_count;
        dst.clip_count = info.clip_count;
        dst.bone_count = info.bone_count;
        dst.initial_clip = src.initial_clip;
        dst.facial_info = src.facial_info;
        dst.facial_ids = keep_asset ? resolve_facial_ids(src.asset) : FacialIds{};
        dst.base_body_skin_mats = src.skin_mats;
        dst.base_body_model_mats = src.model_mats;
        dst.cur_skin_mats = src.skin_mats;
        dst.cur_model_mats = src.model_mats;
        dst.slot_bones_dirty = {false, false, false};
        dst.slot_morphs_dirty = {false, false, false};
        dst.vbo_stride = 0;
        dst.morphed_verts.clear();
        dst.bone_parents.clear();
        dst.bone_inv_binds.clear();
        dst.bone_topo.clear();
        if (info.bone_count > 0 && info.bones) {
            dst.bone_parents.resize(info.bone_count, -1);
            dst.bone_inv_binds.resize(info.bone_count, mat4_identity());
            for (uint32_t bi = 0; bi < info.bone_count; ++bi) {
                dst.bone_parents[bi] = info.bones[bi].parent_index;
                std::memcpy(dst.bone_inv_binds[bi].data(), info.bones[bi].inv_bind_mat, 64);
            }
            std::vector<uint8_t> visited(info.bone_count, 0);
            dst.bone_topo.reserve(info.bone_count);
            for (uint32_t pass = 0; pass < info.bone_count && dst.bone_topo.size() < info.bone_count; ++pass) {
                bool progress = false;
                for (uint32_t bi = 0; bi < info.bone_count; ++bi) {
                    if (visited[bi]) continue;
                    const int32_t par = dst.bone_parents[bi];
                    if (par < 0 || static_cast<uint32_t>(par) >= info.bone_count || visited[static_cast<uint32_t>(par)]) {
                        visited[bi] = 1;
                        dst.bone_topo.push_back(bi);
                        progress = true;
                    }
                }
                if (!progress) {
                    for (uint32_t bi = 0; bi < info.bone_count; ++bi) {
                        if (!visited[bi]) dst.bone_topo.push_back(bi);
                    }
                    break;
                }
            }
        }

        const VkDeviceSize vb_sz = static_cast<VkDeviceSize>(info.vertex_count) * sizeof(OntosVertex);
        const VkDeviceSize ib_sz = static_cast<VkDeviceSize>(info.index_count) * sizeof(uint32_t);
        const VkDeviceSize raw_bone_sz = std::max<VkDeviceSize>(64, src.skin_mats.size() * sizeof(float));
        dst.bone_stride = (raw_bone_sz + 255u) & ~static_cast<VkDeviceSize>(255u);
        const VkDeviceSize bone_ring_sz = dst.bone_stride * kUboSlots;

        const bool use_morph_ring = keep_asset &&
                                    dst.facial_info.morph_count > 0 &&
                                    dst.facial_info.morph_vert_max > dst.facial_info.morph_vert_min &&
                                    dst.facial_info.morph_vert_max <= info.vertex_count;
        if (use_morph_ring) {
            dst.vbo_stride = (vb_sz + 255u) & ~static_cast<VkDeviceSize>(255u);
            if (dev.create_buffer(dst.vbo_stride * kUboSlots, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                  nxrt::gfx::MemoryUse::Upload, &dst.vbo, "studio_vb_morph") != VK_SUCCESS)
                return false;
            for (uint32_t sl = 0; sl < kUboSlots; ++sl) {
                std::memcpy(static_cast<uint8_t*>(dst.vbo.mapped) + sl * dst.vbo_stride, info.vertices, vb_sz);
            }
            dev.flush_buffer(dst.vbo);
            dst.morphed_verts.resize(dst.facial_info.morph_vert_max - dst.facial_info.morph_vert_min);
        } else {
            if (dev.create_buffer(vb_sz, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, nxrt::gfx::MemoryUse::Upload, &dst.vbo, "studio_vb") != VK_SUCCESS)
                return false;
            std::memcpy(dst.vbo.mapped, info.vertices, vb_sz);
            dev.flush_buffer(dst.vbo);
        }

        if (dev.create_buffer(ib_sz, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, nxrt::gfx::MemoryUse::Upload, &dst.ibo, "studio_ib") != VK_SUCCESS)
            return false;
        std::memcpy(dst.ibo.mapped, info.indices, ib_sz);
        dev.flush_buffer(dst.ibo);

        if (dev.create_buffer(bone_ring_sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, nxrt::gfx::MemoryUse::Upload, &dst.bone_ssbo, "studio_bones") != VK_SUCCESS)
            return false;
        for (uint32_t sl = 0; sl < kUboSlots; ++sl) {
            std::memcpy(static_cast<uint8_t*>(dst.bone_ssbo.mapped) + sl * dst.bone_stride,
                        src.skin_mats.data(), src.skin_mats.size() * sizeof(float));
        }
        dev.flush_buffer(dst.bone_ssbo);

        // Upload native BCn / RGBA8 textures in a single batched submit_once!
        dst.textures.resize(info.texture_count);
        struct StagedTex {
            uint32_t idx;
            uint32_t w, h;
            nxrt::gfx::Buffer stg;
        };
        std::vector<StagedTex> staged;
        staged.reserve(info.texture_count);
        for (uint32_t i = 0; i < info.texture_count; ++i) {
            const auto& t = info.textures[i];
            const VkFormat vkfmt = to_vk_format(t.format);
            if (vkfmt == VK_FORMAT_UNDEFINED || !t.data || !t.data_size || !t.width || !t.height) continue;
            nxrt::gfx::ImageDesc id;
            id.format = vkfmt;
            id.width = t.width;
            id.height = t.height;
            id.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            id.name = t.name ? t.name : "studio_tex";
            if (dev.create_image(id, &dst.textures[i]) != VK_SUCCESS) continue;
            nxrt::gfx::Buffer sb;
            if (dev.create_buffer(t.data_size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, nxrt::gfx::MemoryUse::Upload, &sb, "studio_tex_stg") != VK_SUCCESS) {
                dev.destroy_image(dst.textures[i]);
                continue;
            }
            std::memcpy(sb.mapped, t.data, t.data_size);
            dev.flush_buffer(sb);
            staged.push_back({i, t.width, t.height, sb});
        }
        if (!staged.empty()) {
            dev.submit_once([&](VkCommandBuffer cb) {
                for (const auto& s : staged) {
                    img_barrier(cb, dst.textures[s.idx].image, VK_IMAGE_ASPECT_COLOR_BIT,
                                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                                VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                    VkBufferImageCopy r = {};
                    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    r.imageExtent = {s.w, s.h, 1};
                    vkCmdCopyBufferToImage(cb, s.stg.buffer, dst.textures[s.idx].image,
                                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
                    img_barrier(cb, dst.textures[s.idx].image, VK_IMAGE_ASPECT_COLOR_BIT,
                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                }
            });
            for (auto& s : staged) dev.destroy_buffer(s.stg);
        }

        // Materials & per-material descriptor sets (6 bindings: UBO, Bones, Albedo, Normal, ORM/SPM, Emissive/GLO)
        const uint32_t mcount = std::max(1u, info.material_count);
        dst.materials.resize(mcount);
        dst.mat_sets.resize(mcount, VK_NULL_HANDLE);
        std::vector<VkDescriptorSetLayout> layouts(mcount, ds_layout_);
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = desc_pool_;
        ai.descriptorSetCount = mcount;
        ai.pSetLayouts = layouts.data();
        if (vkAllocateDescriptorSets(dev.device(), &ai, dst.mat_sets.data()) != VK_SUCCESS) {
            dst.mat_sets.clear();
            return false;
        }

        for (uint32_t i = 0; i < mcount; ++i) {
            VkImageView alb_v = dummy_white_.view;
            VkImageView nrm_v = dummy_normal_.view;
            VkImageView orm_v = dummy_orm_.view;
            VkImageView emi_v = dummy_black_.view;
            auto& mm = dst.materials[i];
            VkSampler mat_sampler = sampler_;
            if (i < info.material_count) {
                const auto& sm = info.materials[i];
                const int su = std::clamp<int>(sm.wrap_u, 0, 2);
                const int sv = std::clamp<int>(sm.wrap_v, 0, 2);
                if (samplers_[su * 3 + sv]) mat_sampler = samplers_[su * 3 + sv];
                mm.base_color[0] = sm.base_color[0] > 0.01f ? sm.base_color[0] : 1.f;
                mm.base_color[1] = sm.base_color[1] > 0.01f ? sm.base_color[1] : 1.f;
                mm.base_color[2] = sm.base_color[2] > 0.01f ? sm.base_color[2] : 1.f;
                mm.base_color[3] = (sm.alpha_blend != 0) ? std::clamp(sm.base_color[3], 0.f, 1.f) : 1.f;
                mm.alpha_test_ref = sm.alpha_test_ref;
                mm.has_alpha_test = sm.has_alpha_test != 0;
                mm.alpha_blend = sm.alpha_blend;
                mm.double_sided = sm.double_sided != 0;
                mm.is_outline = sm.is_outline != 0;
                mm.emissive_is_mask = sm.emissive_is_mask != 0;
                mm.is_character = is_character;
                const char* alb_tname = nullptr;
                if (sm.albedo_tex >= 0 && static_cast<uint32_t>(sm.albedo_tex) < dst.textures.size() &&
                    dst.textures[sm.albedo_tex]) {
                    alb_v = dst.textures[sm.albedo_tex].view;
                    if (info.textures && static_cast<uint32_t>(sm.albedo_tex) < info.texture_count) {
                        alb_tname = info.textures[sm.albedo_tex].name;
                    }
                }
                mm.mat_class = classify_m3_material(is_character, sm.name, alb_tname);
                if (sm.normal_tex >= 0 && static_cast<uint32_t>(sm.normal_tex) < dst.textures.size() &&
                    dst.textures[sm.normal_tex]) {
                    nrm_v = dst.textures[sm.normal_tex].view;
                    mm.has_normal = true;
                }
                if (sm.orm_tex >= 0 && static_cast<uint32_t>(sm.orm_tex) < dst.textures.size() &&
                    dst.textures[sm.orm_tex]) {
                    orm_v = dst.textures[sm.orm_tex].view;
                    mm.orm_mode = 1;
                    if (info.textures && static_cast<uint32_t>(sm.orm_tex) < info.texture_count &&
                        info.textures[sm.orm_tex].name) {
                        std::string tname = to_lower_ascii(info.textures[sm.orm_tex].name);
                        if (tname.find("_mtl") != std::string::npos) {
                            mm.orm_mode = 2; // Single-channel grayscale metalness map: never darken AO with B=0!
                        } else if (tname.find("_spc") != std::string::npos) {
                            mm.orm_mode = 3; // Single-channel grayscale specular/gloss map
                        }
                    }
                }
                if (sm.emissive_is_mask == 2) {
                    // Self-emissive untextured solid-color glow (e.g. Vess rings, Godfrey/Kasandra core lines).
                    emi_v = dummy_white_.view;
                    mm.has_emissive = true;
                    mm.emissive_is_mask = true;
                } else if (sm.emissive_tex >= 0 && static_cast<uint32_t>(sm.emissive_tex) < dst.textures.size() &&
                           dst.textures[sm.emissive_tex]) {
                    emi_v = dst.textures[sm.emissive_tex].view;
                    mm.has_emissive = true;
                }
            }

            VkDescriptorBufferInfo ubo_bi = {ubo_buf_.buffer, 0, sizeof(StudioUbo)};
            VkDescriptorBufferInfo ssbo_bi = {dst.bone_ssbo.buffer, 0, dst.bone_stride};
            VkDescriptorImageInfo alb_ii = {mat_sampler, alb_v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo nrm_ii = {mat_sampler, nrm_v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo orm_ii = {mat_sampler, orm_v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo emi_ii = {mat_sampler, emi_v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo shd_ii = {shadow_sampler_, shadow_depth_.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet writes[7] = {};
            writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, nullptr, &ubo_bi, nullptr};
            writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, nullptr, &ssbo_bi, nullptr};
            writes[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &alb_ii, nullptr, nullptr};
            writes[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &nrm_ii, nullptr, nullptr};
            writes[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 4, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &orm_ii, nullptr, nullptr};
            writes[5] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 5, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &emi_ii, nullptr, nullptr};
            writes[6] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 6, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &shd_ii, nullptr, nullptr};
            vkUpdateDescriptorSets(dev.device(), 7, writes, 0, nullptr);
        }

        dst.submeshes.assign(info.submeshes, info.submeshes + info.submesh_count);
        if (keep_asset) {
            dst.asset = src.asset;
            src.asset = nullptr;
        }
        return true;
    }

    void draw_gpu_part(VkCommandBuffer cb, const GpuPart& p, const Mat4& xform,
                       uint32_t ubo_dyn_offset, uint32_t bone_slot, bool portrait_mode, uint8_t pass_mode) {
        if (!p.vbo || !p.ibo || p.mat_sets.empty()) return;
        VkDeviceSize off = (p.vbo_stride > 0) ? (static_cast<VkDeviceSize>(bone_slot) * p.vbo_stride) : 0u;
        vkCmdBindVertexBuffers(cb, 0, 1, &p.vbo.buffer, &off);
        vkCmdBindIndexBuffer(cb, p.ibo.buffer, 0, VK_INDEX_TYPE_UINT32);
        const uint32_t dyn_offsets[2] = {ubo_dyn_offset, static_cast<uint32_t>(bone_slot * p.bone_stride)};

        VkPipeline cur_pipe = VK_NULL_HANDLE;
        for (const auto& sm : p.submeshes) {
            if (!sm.is_base_lod) continue;
            const uint32_t mi = sm.material_index < p.materials.size() ? sm.material_index : 0u;
            const auto& mm = p.materials[mi];
            if (mm.is_outline) continue;
            if (mm.alpha_blend != pass_mode) continue;
            if (portrait_mode && pass_mode != 0) continue;

            VkPipeline want = VK_NULL_HANDLE;
            if (portrait_mode) {
                want = mm.double_sided ? pipe_port_nocull_ : pipe_port_cull_;
            } else if (pass_mode == 2) {
                want = pipe_add_nocull_;
            } else if (pass_mode == 1) {
                want = pipe_blend_nocull_;
            } else {
                want = mm.double_sided ? pipe_opaque_nocull_ : pipe_opaque_cull_;
            }
            if (want != cur_pipe) {
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, want);
                cur_pipe = want;
            }

            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout_, 0, 1,
                                    &p.mat_sets[mi], 2, dyn_offsets);

            StudioPush pc{};
            std::memcpy(pc.model_xform, xform.data(), 64);
            pc.mat_params[0] = mm.alpha_test_ref;
            pc.mat_params[1] = mm.has_normal ? 1.f : 0.f;
            pc.mat_params[2] = mm.has_alpha_test ? 1.f : 0.f;
            pc.mat_params[3] = static_cast<float>(mm.alpha_blend);
            pc.base_color[0] = mm.base_color[0];
            pc.base_color[1] = mm.base_color[1];
            pc.base_color[2] = mm.base_color[2];
            pc.base_color[3] = mm.base_color[3];
            pc.pbr_params[0] = static_cast<float>(mm.orm_mode);
            pc.pbr_params[1] = mm.has_emissive ? 1.f : 0.f;
            pc.pbr_params[2] = mm.emissive_is_mask ? 1.f : 0.f;
            pc.pbr_params[3] = 1.45f;
            pc.style_params[0] = static_cast<float>(mm.mat_class);
            pc.style_params[1] = mm.is_character ? 1.f : 0.f;
            pc.style_params[2] = 0.f;
            pc.style_params[3] = 0.f;
            vkCmdPushConstants(cb, pipe_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(pc), &pc);
            vkCmdDrawIndexed(cb, sm.index_count, 1, sm.index_offset, static_cast<int32_t>(sm.vertex_offset), 0);
        }
    }

    void draw_shadow_part(VkCommandBuffer cb, const GpuPart& p, const Mat4& xform,
                          uint32_t ubo_dyn_offset, uint32_t bone_slot) {
        if (!p.vbo || !p.ibo || p.mat_sets.empty() || !pipe_shadow_cull_ || !pipe_shadow_nocull_) return;
        VkDeviceSize off = (p.vbo_stride > 0) ? (static_cast<VkDeviceSize>(bone_slot) * p.vbo_stride) : 0u;
        vkCmdBindVertexBuffers(cb, 0, 1, &p.vbo.buffer, &off);
        vkCmdBindIndexBuffer(cb, p.ibo.buffer, 0, VK_INDEX_TYPE_UINT32);
        const uint32_t dyn_offsets[2] = {ubo_dyn_offset, static_cast<uint32_t>(bone_slot * p.bone_stride)};

        VkPipeline cur_pipe = VK_NULL_HANDLE;
        for (const auto& sm : p.submeshes) {
            if (!sm.is_base_lod) continue;
            const uint32_t mi = sm.material_index < p.materials.size() ? sm.material_index : 0u;
            const auto& mm = p.materials[mi];
            if (mm.is_outline || mm.alpha_blend != 0) continue;

            VkPipeline want = mm.double_sided ? pipe_shadow_nocull_ : pipe_shadow_cull_;
            if (want != cur_pipe) {
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, want);
                cur_pipe = want;
            }
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout_, 0, 1,
                                    &p.mat_sets[mi], 2, dyn_offsets);
            StudioPush pc{};
            std::memcpy(pc.model_xform, xform.data(), 64);
            pc.mat_params[0] = mm.alpha_test_ref;
            pc.mat_params[2] = mm.has_alpha_test ? 1.f : 0.f;
            vkCmdPushConstants(cb, pipe_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(pc), &pc);
            vkCmdDrawIndexed(cb, sm.index_count, 1, sm.index_offset, static_cast<int32_t>(sm.vertex_offset), 0);
        }
    }

    void draw_studio_stage(VkCommandBuffer cb, const GpuBundle& b, uint32_t ubo_dyn_offset, Vec3 foot_delta) {
        if (!pipe_stage_ || !stage_ds_) return;
        const Vec3 size = b.bounds_max - b.bounds_min;
        const float cx = (b.bounds_min.x + b.bounds_max.x) * 0.5f;
        const float cz = (b.bounds_min.z + b.bounds_max.z) * 0.5f;
        const float horiz = std::max(size.x, size.z);
        const float stage_r = std::clamp(std::max(horiz * 1.15f, size.y * 0.65f), 0.55f, 18.0f);
        const float bob_s = b.hover_on_stage ? std::sin(b.hover_phase) : 0.f;

        StagePush sp{};
        sp.center_rad[0] = cx;
        sp.center_rad[1] = b.bounds_min.y - (b.hover_on_stage ? b.hover_drop : 0.004f);
        sp.center_rad[2] = cz;
        sp.center_rad[3] = stage_r;
        const float sh_scale = b.hover_on_stage ? (1.18f + 0.06f * bob_s) : 1.0f;
        sp.shadow_params[0] = std::max(0.18f, size.x * 0.44f) * sh_scale;
        sp.shadow_params[1] = std::max(0.18f, size.z * 0.44f) * sh_scale;
        sp.shadow_params[2] = b.hover_on_stage ? (0.68f + 0.14f * bob_s) : 0.f;
        sp.shadow_params[3] = b.hover_on_stage ? (0.42f - 0.06f * bob_s) : 0.72f;
        sp.foot_offset[0] = foot_delta.x;
        sp.foot_offset[1] = foot_delta.z;
        sp.foot_offset[2] = std::max(0.f, foot_delta.y);
        sp.foot_offset[3] = 0.f;

        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_stage_);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, stage_pipe_layout_, 0, 1,
                                &stage_ds_, 1, &ubo_dyn_offset);
        vkCmdPushConstants(cb, stage_pipe_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(sp), &sp);
        vkCmdDraw(cb, 6, 1, 0, 0);
    }

    void write_camera_ubo_matrices(nxrt::gfx::Device& dev, uint32_t ubo_slot,
                                   const Mat4& view, const Mat4& proj,
                                   Vec3 eye, Vec3 target,
                                   float yaw_hint, float pitch_hint,
                                   const Vec3* shadow_center = nullptr, float shadow_radius = 0.f,
                                   StudioTheme theme = StudioTheme::Aether, float theme_time = 0.f) {
        const Mat4 vp = mat4_mul(proj, view);

        // Theme-tuned 3/4 sculptural studio lighting (strictly energy-conserving with albedo / PI in shader).
        const Vec3 fwd = norm3(target - eye);
        const Vec3 right = norm3(cross3(fwd, {0.f, 1.f, 0.f}));
        const Vec3 up = cross3(right, fwd);
        const bool is_obsidian = (theme == StudioTheme::Obsidian);
        const Vec3 key_l = is_obsidian
            ? norm3((right * 0.68f) + (up * 0.78f) - (fwd * 0.44f))
            : norm3((right * 0.78f) + (up * 0.58f) - (fwd * 0.56f));
        const Vec3 fill_l = norm3((right * -0.84f) + (up * 0.22f) - (fwd * 0.30f));
        const Vec3 rim_l = norm3((right * -0.35f) + (up * 0.58f) + (fwd * 0.85f));

        StudioUbo ubo{};
        std::memcpy(ubo.view_proj, vp.data(), 64);
        Mat4 lvp = mat4_identity();
        if (shadow_center && shadow_radius > 0.01f) {
            const float sr = std::max(0.25f, shadow_radius * 1.24f);
            const Vec3 l_eye = *shadow_center + key_l * (sr * 2.2f);
            const Vec3 l_up = (std::fabs(key_l.y) > 0.92f) ? Vec3{0.f, 0.f, 1.f} : Vec3{0.f, 1.f, 0.f};
            const Mat4 l_view = mat4_look_at(l_eye, *shadow_center, l_up);
            const Mat4 l_proj = mat4_ortho_vk(sr, 0.05f * sr, 4.5f * sr);
            lvp = mat4_mul(l_proj, l_view);
            ubo.shadow_info[0] = 1.0f;
            ubo.shadow_info[1] = 1.0f / static_cast<float>(kShadowDim);
            ubo.shadow_info[2] = sr * 0.0085f;
            ubo.shadow_info[3] = 0.0018f;
        }
        std::memcpy(ubo.light_vp, lvp.data(), 64);
        ubo.cam_pos[0] = eye.x; ubo.cam_pos[1] = eye.y; ubo.cam_pos[2] = eye.z; ubo.cam_pos[3] = 1.f;
        ubo.key_dir[0] = key_l.x; ubo.key_dir[1] = key_l.y; ubo.key_dir[2] = key_l.z;
        ubo.fill_dir[0] = fill_l.x; ubo.fill_dir[1] = fill_l.y; ubo.fill_dir[2] = fill_l.z;
        ubo.rim_dir[0] = rim_l.x; ubo.rim_dir[1] = rim_l.y; ubo.rim_dir[2] = rim_l.z;

        switch (theme) {
        case StudioTheme::Resonance:
            ubo.key_dir[3] = 2.55f;
            ubo.fill_dir[3] = 0.82f;
            ubo.rim_dir[3] = 0.42f;
            ubo.key_color[0]  = 0.96f; ubo.key_color[1]  = 0.98f; ubo.key_color[2]  = 1.00f; ubo.key_color[3]  = 1.18f;
            ubo.fill_color[0] = 0.54f; ubo.fill_color[1] = 0.78f; ubo.fill_color[2] = 1.00f; ubo.fill_color[3] = -0.04f;
            ubo.rim_color[0]  = 0.38f; ubo.rim_color[1]  = 0.90f; ubo.rim_color[2]  = 1.00f; ubo.rim_color[3]  = 0.f;
            ubo.amb_ground[0] = 0.032f; ubo.amb_ground[1] = 0.068f; ubo.amb_ground[2] = 0.115f;
            ubo.amb_sky[0]    = 0.105f; ubo.amb_sky[1]    = 0.185f; ubo.amb_sky[2]    = 0.285f;
            break;
        case StudioTheme::CloudSea:
            ubo.key_dir[3] = 2.72f;
            ubo.fill_dir[3] = 0.92f;
            ubo.rim_dir[3] = 0.24f;
            ubo.key_color[0]  = 1.00f; ubo.key_color[1]  = 0.96f; ubo.key_color[2]  = 0.86f; ubo.key_color[3]  = 0.95f;
            ubo.fill_color[0] = 0.76f; ubo.fill_color[1] = 0.89f; ubo.fill_color[2] = 1.00f; ubo.fill_color[3] = 0.10f;
            ubo.rim_color[0]  = 0.98f; ubo.rim_color[1]  = 0.94f; ubo.rim_color[2]  = 0.84f; ubo.rim_color[3]  = 0.f;
            ubo.amb_ground[0] = 0.135f; ubo.amb_ground[1] = 0.155f; ubo.amb_ground[2] = 0.175f;
            ubo.amb_sky[0]    = 0.175f; ubo.amb_sky[1]    = 0.245f; ubo.amb_sky[2]    = 0.345f;
            break;
        case StudioTheme::Obsidian:
            ubo.key_dir[3] = 2.95f;
            ubo.fill_dir[3] = 0.42f;
            ubo.rim_dir[3] = 0.36f;
            ubo.key_color[0]  = 1.00f; ubo.key_color[1]  = 0.93f; ubo.key_color[2]  = 0.82f; ubo.key_color[3]  = 1.38f;
            ubo.fill_color[0] = 0.62f; ubo.fill_color[1] = 0.70f; ubo.fill_color[2] = 0.82f; ubo.fill_color[3] = -0.08f;
            ubo.rim_color[0]  = 0.96f; ubo.rim_color[1]  = 0.82f; ubo.rim_color[2]  = 0.56f; ubo.rim_color[3]  = 0.f;
            ubo.amb_ground[0] = 0.022f; ubo.amb_ground[1] = 0.024f; ubo.amb_ground[2] = 0.028f;
            ubo.amb_sky[0]    = 0.078f; ubo.amb_sky[1]    = 0.082f; ubo.amb_sky[2]    = 0.090f;
            break;
        case StudioTheme::Aether:
        default:
            ubo.key_dir[3] = 2.65f;
            ubo.fill_dir[3] = 0.74f;
            ubo.rim_dir[3] = 0.26f;
            ubo.key_color[0]  = 1.00f; ubo.key_color[1]  = 0.95f; ubo.key_color[2]  = 0.88f; ubo.key_color[3]  = 1.00f;
            ubo.fill_color[0] = 0.74f; ubo.fill_color[1] = 0.86f; ubo.fill_color[2] = 1.00f; ubo.fill_color[3] = 0.00f;
            ubo.rim_color[0]  = 0.56f; ubo.rim_color[1]  = 0.80f; ubo.rim_color[2]  = 0.94f; ubo.rim_color[3]  = 0.f;
            ubo.amb_ground[0] = 0.055f; ubo.amb_ground[1] = 0.072f; ubo.amb_ground[2] = 0.098f;
            ubo.amb_sky[0]    = 0.165f; ubo.amb_sky[1]    = 0.195f; ubo.amb_sky[2]    = 0.235f;
            break;
        }
        ubo.theme_info[0] = static_cast<float>(static_cast<uint8_t>(theme));
        ubo.theme_info[1] = theme_time;
        ubo.theme_info[2] = yaw_hint;
        ubo.theme_info[3] = pitch_hint;

        std::memcpy(static_cast<uint8_t*>(ubo_buf_.mapped) + static_cast<size_t>(ubo_slot) * kUboStride,
                    &ubo, sizeof(ubo));
        dev.flush_buffer(ubo_buf_);
    }

    void write_camera_ubo_eye(nxrt::gfx::Device& dev, uint32_t ubo_slot, Vec3 eye, Vec3 target,
                              float yaw_hint, float pitch_hint, float aspect,
                              const Vec3* shadow_center = nullptr, float shadow_radius = 0.f,
                              StudioTheme theme = StudioTheme::Aether, float theme_time = 0.f) {
        const Vec3 diff = eye - target;
        const float dist = std::max(0.15f, std::sqrt(dot3(diff, diff)));
        const Mat4 view = mat4_look_at(eye, target, {0.f, 1.f, 0.f});
        const Mat4 proj = mat4_perspective_vk(38.0f * kPi / 180.0f, aspect,
                                              std::max(0.02f, dist * 0.02f), std::max(50.f, dist * 20.f));
        write_camera_ubo_matrices(dev, ubo_slot, view, proj, eye, target, yaw_hint, pitch_hint,
                                  shadow_center, shadow_radius, theme, theme_time);
    }

    void write_camera_ubo(nxrt::gfx::Device& dev, uint32_t ubo_slot, Vec3 target, float yaw, float pitch, float dist,
                          float aspect, const Vec3* shadow_center = nullptr, float shadow_radius = 0.f,
                          StudioTheme theme = StudioTheme::Aether, float theme_time = 0.f) {
        const float cp = std::cos(pitch), sp = std::sin(pitch);
        const float cy = std::cos(yaw), sy = std::sin(yaw);
        const Vec3 eye = {
            target.x + dist * cp * sy,
            target.y + dist * sp,
            target.z + dist * cp * cy,
        };
        write_camera_ubo_eye(dev, ubo_slot, eye, target, yaw, pitch, aspect,
                             shadow_center, shadow_radius, theme, theme_time);
    }

    void capture_portrait_once(nxrt::gfx::Device& dev, GpuBundle& b) {
        if (!port_color_ || !port_depth_ || !port_readback_ || b.portrait_captured) return;
        b.portrait_captured = true;

        {
            std::lock_guard<std::mutex> plk(portrait_mu_);
            auto& pe = portraits_[b.key];
            if (pe.atlas_slot >= 0 || pe.pending_upload) return;
            if (!pe.disk_checked) {
                pe.disk_checked = true;
                std::vector<uint8_t> existing;
                if (load_portrait_from_disk(b.key, existing)) {
                    pe.rgba = std::move(existing);
                    pe.pending_upload = true;
                    return;
                }
            }
        }

        const Vec3 size = b.bounds_max - b.bounds_min;
        const float radius = std::max(0.25f, 0.5f * std::sqrt(dot3(size, size)));
        const Vec3 target = b.has_head ? b.head_pos : Vec3{(b.bounds_min.x + b.bounds_max.x) * 0.5f,
                                                           b.bounds_min.y + size.y * 0.65f,
                                                           (b.bounds_min.z + b.bounds_max.z) * 0.5f};
        const float dist = b.has_head ? std::clamp(radius * 0.72f, 0.38f, radius * 1.25f)
                                      : std::max(0.6f, radius * 1.9f);
        write_camera_ubo(dev, kUboSlots, target, -0.35f, 0.08f, dist, 1.0f);

        dev.submit_once([&](VkCommandBuffer cb) {
            img_barrier(cb, port_color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            img_barrier(cb, port_depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

            VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            ca.imageView = port_color_.view;
            ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            ca.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};

            VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            da.imageView = port_depth_.view;
            da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            da.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            da.clearValue.depthStencil = {1.0f, 0};

            VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {kPortraitDim, kPortraitDim}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &ca;
            ri.pDepthAttachment = &da;

            vkCmdBeginRendering(cb, &ri);
            VkViewport vp = {0.f, 0.f, static_cast<float>(kPortraitDim), static_cast<float>(kPortraitDim), 0.f, 1.f};
            VkRect2D sc = {{0, 0}, {kPortraitDim, kPortraitDim}};
            vkCmdSetViewport(cb, 0, 1, &vp);
            vkCmdSetScissor(cb, 0, 1, &sc);
            draw_gpu_part(cb, b.main_part, b.main_xform, kUboSlots * kUboStride, 0, true, 0);
            if (b.attaches[1].active && b.attaches[1].fixed_xform) {
                draw_gpu_part(cb, b.attaches[1].part, b.attaches[1].xform, kUboSlots * kUboStride, 0, true, 0);
            }
            vkCmdEndRendering(cb);

            img_barrier(cb, port_color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                        VK_ACCESS_2_TRANSFER_READ_BIT);
            VkBufferImageCopy r = {};
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageExtent = {kPortraitDim, kPortraitDim, 1};
            vkCmdCopyImageToBuffer(cb, port_color_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, port_readback_.buffer, 1, &r);
        });

        dev.invalidate_buffer(port_readback_);
        std::vector<uint8_t> rgba(static_cast<size_t>(kPortraitDim) * kPortraitDim * 4u);
        const auto* src = static_cast<const uint8_t*>(port_readback_.mapped);
        const float half = static_cast<float>(kPortraitDim) * 0.5f;
        for (uint32_t y = 0; y < kPortraitDim; ++y) {
            for (uint32_t x = 0; x < kPortraitDim; ++x) {
                const float dx = (static_cast<float>(x) - half) / half;
                const float dy = (static_cast<float>(y) - half) / half;
                const float t = std::min(1.0f, std::sqrt(dx * dx + dy * dy));
                const float bg_r = 109.f + (30.f - 109.f) * t;
                const float bg_g = 142.f + (51.f - 142.f) * t;
                const float bg_b = 143.f + (61.f - 143.f) * t;
                const size_t idx = (static_cast<size_t>(y) * kPortraitDim + x) * 4u;
                const float a = static_cast<float>(src[idx + 3]) / 255.0f;
                rgba[idx + 0] = static_cast<uint8_t>(std::clamp(src[idx + 0] * a + bg_r * (1.f - a), 0.f, 255.f));
                rgba[idx + 1] = static_cast<uint8_t>(std::clamp(src[idx + 1] * a + bg_g * (1.f - a), 0.f, 255.f));
                rgba[idx + 2] = static_cast<uint8_t>(std::clamp(src[idx + 2] * a + bg_b * (1.f - a), 0.f, 255.f));
                rgba[idx + 3] = 255u;
            }
        }
        save_portrait_to_disk(b.key, rgba);
        {
            std::lock_guard<std::mutex> plk(portrait_mu_);
            auto& pe = portraits_[b.key];
            pe.rgba = std::move(rgba);
            pe.pending_upload = true;
            pe.disk_checked = true;
        }
    }

    void record_portrait_uploads(nxrt::gfx::Device& dev, VkCommandBuffer cb, uint32_t ubo_slot, uint64_t cur_frame) {
        if (!portrait_atlas_ || !portrait_upload_buf_ || !portrait_upload_buf_.mapped ||
            !portrait_atlas_handle_.load(std::memory_order_acquire)) {
            return;
        }
        struct CopyJob {
            uint32_t atlas_slot = 0;
            VkDeviceSize src_offset = 0;
        };
        std::array<CopyJob, kPortraitUploadsPerFrame> jobs{};
        uint32_t job_count = 0;
        const VkDeviceSize ring_base = static_cast<VkDeviceSize>(ubo_slot) * kPortraitUploadsPerFrame * kPortraitByteSize;
        auto* dst_base = static_cast<uint8_t*>(portrait_upload_buf_.mapped);

        {
            std::lock_guard<std::mutex> plk(portrait_mu_);
            for (auto& [k, entry] : portraits_) {
                if (job_count >= kPortraitUploadsPerFrame) break;
                if (entry.atlas_slot >= 0 || !entry.pending_upload) continue;
                if (entry.rgba.size() != static_cast<size_t>(kPortraitByteSize)) {
                    entry.pending_upload = false;
                    entry.rgba.clear();
                    continue;
                }

                // Prefer an empty tile; otherwise recycle the least-recently-used tile idle for >= 6 frames.
                int32_t chosen = -1;
                uint64_t best_frame = UINT64_MAX;
                for (uint32_t si = 0; si < kPortraitAtlasSlots; ++si) {
                    if (atlas_slots_[si].owner_key.empty()) {
                        chosen = static_cast<int32_t>(si);
                        break;
                    }
                    if (cur_frame >= atlas_slots_[si].last_used_frame + 6u &&
                        atlas_slots_[si].last_used_frame < best_frame) {
                        best_frame = atlas_slots_[si].last_used_frame;
                        chosen = static_cast<int32_t>(si);
                    }
                }
                if (chosen < 0) break; // All 256 tiles were actively drawn in the last 6 frames; retry next frame.

                auto& slot_rec = atlas_slots_[static_cast<uint32_t>(chosen)];
                if (!slot_rec.owner_key.empty()) {
                    auto old_it = portraits_.find(slot_rec.owner_key);
                    if (old_it != portraits_.end() && old_it->second.atlas_slot == chosen) {
                        old_it->second.atlas_slot = -1;
                        old_it->second.disk_checked = false;
                        old_it->second.bake_queued = false;
                    }
                }
                slot_rec.owner_key = k;
                slot_rec.last_used_frame = cur_frame;

                const VkDeviceSize off = ring_base + static_cast<VkDeviceSize>(job_count) * kPortraitByteSize;
                std::memcpy(dst_base + off, entry.rgba.data(), static_cast<size_t>(kPortraitByteSize));
                entry.atlas_slot = chosen;
                entry.pending_upload = false;
                entry.rgba.clear();
                entry.rgba.shrink_to_fit();

                jobs[job_count++] = {static_cast<uint32_t>(chosen), off};
            }
        }

        if (job_count == 0) return;
        dev.flush_buffer(portrait_upload_buf_);

        img_barrier(cb, portrait_atlas_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

        for (uint32_t ji = 0; ji < job_count; ++ji) {
            const uint32_t col = jobs[ji].atlas_slot % kPortraitAtlasCols;
            const uint32_t row = jobs[ji].atlas_slot / kPortraitAtlasCols;
            VkBufferImageCopy reg = {};
            reg.bufferOffset = jobs[ji].src_offset;
            reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            reg.imageOffset = {static_cast<int32_t>(col * kPortraitDim), static_cast<int32_t>(row * kPortraitDim), 0};
            reg.imageExtent = {kPortraitDim, kPortraitDim, 1};
            vkCmdCopyBufferToImage(cb, portrait_upload_buf_.buffer, portrait_atlas_.image,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        }

        img_barrier(cb, portrait_atlas_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }

    void finish_screenshot_readback_if_ready(nxrt::gfx::Device& dev) {
        if (!shot_copy_in_flight_) return;
        if (++shot_wait_frames_ < kUboSlots + 1u) return;
        shot_copy_in_flight_ = false;
        std::string out_path;
        {
            std::lock_guard<std::mutex> lk(mu_);
            out_path = shot_active_path_;
            shot_active_path_.clear();
        }
        if (!shot_readback_ || !shot_readback_.mapped || out_path.empty()) {
            std::lock_guard<std::mutex> lk(mu_);
            shot_busy_ = false;
            return;
        }
        dev.invalidate_buffer(shot_readback_);
        const auto* src = static_cast<const uint16_t*>(shot_readback_.mapped);
        const size_t pixels = static_cast<size_t>(kViewportW) * kViewportH;
        std::vector<uint8_t> rgba(pixels * 4u);
        for (size_t i = 0; i < pixels; ++i) {
            rgba[i * 4u + 0u] = xc2::ui::studio_logic::fp16_srgb_to_u8(src[i * 4u + 0u]);
            rgba[i * 4u + 1u] = xc2::ui::studio_logic::fp16_srgb_to_u8(src[i * 4u + 1u]);
            rgba[i * 4u + 2u] = xc2::ui::studio_logic::fp16_srgb_to_u8(src[i * 4u + 2u]);
            rgba[i * 4u + 3u] = 255u;
        }
        if (shot_writer_.joinable()) shot_writer_.join();
        shot_writer_ = std::thread([this, path = std::move(out_path), pixels_rgba = std::move(rgba)]() mutable {
            std::error_code ec;
            const auto p = std::filesystem::path(std::u8string(
                reinterpret_cast<const char8_t*>(path.data()), path.size()));
            if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
            const bool ok = nxrt::gfx::save_png_rgba(path, pixels_rgba.data(), kViewportW, kViewportH);
            if (ok) {
                NXLOG_I(kTag, "saved HUD-free Studio PNG (%ux%u) -> %s", kViewportW, kViewportH, path.c_str());
            } else {
                NXLOG_W(kTag, "failed to save Studio PNG -> %s", path.c_str());
            }
            {
                std::lock_guard<std::mutex> rlk(shot_result_mu_);
                shot_result_ = {ok, path};
                shot_result_ready_ = true;
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                shot_busy_ = false;
            }
        });
    }

    void record_screenshot_copy_if_pending(nxrt::gfx::Device& dev, VkCommandBuffer cb) {
        if (shot_copy_in_flight_ || !rt_color_ || !rt_in_read_layout_) return;
        std::string req_path;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!shot_req_pending_) return;
            shot_req_pending_ = false;
            req_path = std::move(shot_req_path_);
            shot_active_path_ = req_path;
        }
        if (!shot_readback_) {
            const VkDeviceSize bytes = static_cast<VkDeviceSize>(kViewportW) * kViewportH * 8u;
            if (dev.create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  nxrt::gfx::MemoryUse::Readback, &shot_readback_,
                                  "studio_shot_rb") != VK_SUCCESS) {
                NXLOG_W(kTag, "could not allocate studio screenshot readback buffer");
                {
                    std::lock_guard<std::mutex> rlk(shot_result_mu_);
                    shot_result_ = {false, req_path};
                    shot_result_ready_ = true;
                }
                std::lock_guard<std::mutex> lk(mu_);
                shot_active_path_.clear();
                shot_busy_ = false;
                return;
            }
        }
        img_barrier(cb, rt_color_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy reg = {};
        reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        reg.imageExtent = {kViewportW, kViewportH, 1};
        vkCmdCopyImageToBuffer(cb, rt_color_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               shot_readback_.buffer, 1, &reg);
        img_barrier(cb, rt_color_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        shot_copy_in_flight_ = true;
        shot_wait_frames_ = 0;
    }

    void on_pre_canvas_render(nxrt::gfx::Device& dev, VkCommandBuffer cb, uint32_t slot) {
        if (shot_copy_in_flight_) {
            finish_screenshot_readback_if_ready(dev);
        }
        // Guardrail #1: zero GPU / CPU work when Quick Hub / Codex is not active!
        if (!active_.load(std::memory_order_acquire)) return;

        if (!gpu_ready_) {
            if (!init_gpu(dev)) return;
        }
        const uint64_t cur_frame = portrait_frame_.fetch_add(1, std::memory_order_relaxed) + 1u;

        std::unique_ptr<DecodedBundle> ready;
        std::unique_ptr<DecodedBundle> ready_portrait;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (ready_decode_) ready = std::move(ready_decode_);
            else if (ready_portrait_decode_) ready_portrait = std::move(ready_portrait_decode_);
        }
        if (ready_portrait) {
            cv_.notify_one();
            bool skip = false;
            {
                std::lock_guard<std::mutex> plk(portrait_mu_);
                auto it = portraits_.find(ready_portrait->key);
                if (it != portraits_.end() && (it->second.atlas_slot >= 0 || it->second.pending_upload)) skip = true;
            }
            if (!skip && ready_portrait->ok && ready_portrait->main_part) {
                GpuBundle tmp{};
                tmp.key = ready_portrait->key;
                tmp.bounds_min = ready_portrait->bounds_min;
                tmp.bounds_max = ready_portrait->bounds_max;
                tmp.head_pos = ready_portrait->head_pos;
                tmp.has_head = ready_portrait->has_head;
                if (upload_gpu_part(dev, *ready_portrait->main_part, tmp.main_part, false, ready_portrait->is_character)) {
                    capture_portrait_once(dev, tmp);
                } else {
                    std::lock_guard<std::mutex> plk(portrait_mu_);
                    portraits_[ready_portrait->key].bake_failed = true;
                }
                destroy_gpu_part(dev, tmp.main_part);
            }
        }
        if (ready) {
            if (!ready->ok || !ready->main_part) {
                std::lock_guard<std::mutex> lk(mu_);
                loading_ = false;
                failed_ = true;
            } else {
                while (gpu_cache_.size() >= kMaxResidentModels) {
                    auto oldest = gpu_cache_.end();
                    for (auto it = gpu_cache_.begin(); it != gpu_cache_.end(); ++it) {
                        if (it->first == ready->key) continue;
                        if (oldest == gpu_cache_.end() || it->second->last_use < oldest->second->last_use)
                            oldest = it;
                    }
                    if (oldest == gpu_cache_.end()) break;
                    dev.wait_idle();
                    destroy_gpu_part(dev, oldest->second->main_part);
                    for (auto& att : oldest->second->attaches) {
                        if (att.active) destroy_gpu_part(dev, att.part);
                    }
                    gpu_cache_.erase(oldest);
                }

                auto gb = std::make_unique<GpuBundle>();
                gb->key = ready->key;
                gb->last_use = ++lru_clock_;
                gb->main_xform = ready->main_xform;
                gb->bounds_min = ready->bounds_min;
                gb->bounds_max = ready->bounds_max;
                gb->head_pos = ready->head_pos;
                gb->has_head = ready->has_head;
                gb->head_bone_idx = ready->head_bone_idx;
                gb->rest_head_pos = ready->rest_head_pos;
                gb->track_bone_idx = ready->track_bone_idx;
                gb->rest_track_pos = ready->rest_track_pos;
                gb->lock_weapon_drawn_pose = ready->lock_weapon_drawn_pose;
                gb->hover_on_stage = ready->hover_on_stage;
                gb->hover_phase = 0.f;
                if (gb->hover_on_stage) {
                    const Vec3 sz = gb->bounds_max - gb->bounds_min;
                    const float span = std::max(sz.y, std::max(sz.x, sz.z));
                    gb->hover_drop = std::clamp(span * 0.27f, 0.24f, 0.58f);
                }
                bool ok = upload_gpu_part(dev, *ready->main_part, gb->main_part, true, ready->is_character);
                gb->is_rigged_actor = ok && !gb->hover_on_stage && gb->main_part.bone_count >= 4 && gb->track_bone_idx >= 0;
                int att_cnt = 0;
                if (ok) {
                    for (size_t ai = 0; ai < 2u; ++ai) {
                        auto& src_a = ready->attaches[ai];
                        auto& dst_a = gb->attaches[ai];
                        if (!src_a.part) continue;
                        dst_a.xform = src_a.xform;
                        dst_a.bone_idx = src_a.bone_idx;
                        dst_a.ref_spine_idx = src_a.ref_spine_idx;
                        dst_a.sheath_head_idx = src_a.sheath_head_idx;
                        dst_a.use_sheath_fallback = src_a.use_sheath_fallback;
                        dst_a.mirror_sheath = src_a.mirror_sheath;
                        dst_a.fixed_xform = src_a.fixed_xform;
                        dst_a.active = upload_gpu_part(dev, *src_a.part, dst_a.part, true, false);
                        if (dst_a.active) ++att_cnt;
                    }
                }
                if (ok) {
                    classify_bundle_clips(*gb);
                    init_facial_state(*gb);
                    // Only auto-capture portrait for canonical list keys (skip #drawn/#sheath/#unarmed viewport stance variants).
                    const bool is_stance_variant =
                        gb->key.find("#drawn") != std::string::npos ||
                        gb->key.find("#sheath") != std::string::npos ||
                        gb->key.find("#unarmed") != std::string::npos;
                    if (!is_stance_variant) {
                        capture_portrait_once(dev, *gb);
                    }
                    std::lock_guard<std::mutex> lk(mu_);
                    const std::string key = gb->key;
                    GpuBundle* ptr = gb.get();
                    gpu_cache_[key] = std::move(gb);
                    active_gpu_key_ = key;
                    loading_ = false;
                    failed_ = false;
                    // Align rest_track_pos & rest_head_pos with the initial active entry's t=0 pose to avoid startup offset.
                    if (ptr->is_rigged_actor && ptr->active_entry >= 0) {
                        eval_bundle_pose_locked(*ptr);
                        if (ptr->has_facial) {
                            bool fch = false;
                            advance_facial_state_locked(*ptr, 0.016f, fch);
                            apply_facial_to_bundle_locked(*ptr);
                        }
                        if (ptr->track_bone_idx >= 0 &&
                            static_cast<size_t>(ptr->track_bone_idx + 1) * 16u <= ptr->main_part.cur_model_mats.size()) {
                            const float* m = ptr->main_part.cur_model_mats.data() + static_cast<size_t>(ptr->track_bone_idx) * 16u;
                            ptr->rest_track_pos = {m[12], m[13], m[14]};
                        }
                        if (ptr->head_bone_idx >= 0 &&
                            static_cast<size_t>(ptr->head_bone_idx + 1) * 16u <= ptr->main_part.cur_model_mats.size()) {
                            const float* hm = ptr->main_part.cur_model_mats.data() + static_cast<size_t>(ptr->head_bone_idx) * 16u;
                            ptr->rest_head_pos = {hm[12], hm[13], hm[14]};
                        }
                        ptr->live_raw_delta = {};
                        ptr->live_root_shift = {};
                        ptr->live_world_delta = {};
                        scan_clip_strike_apex_locked(*ptr);
                    }
                    reset_follow_spring_locked();
                    apply_camera_for_active_mode_locked(*ptr, /*snap=*/true);
                    dirty_.store(true, std::memory_order_release);
                    uint32_t wpn_sync_cnt = 0;
                    for (const auto& att : ptr->attaches) {
                        if (att.active) wpn_sync_cnt += att.synced_clip_count;
                    }
                    NXLOG_I(kTag, "uploaded GPU model '%s' (verts=%u, texs=%zu, entries=%zu, attaches=%d, wpn_sync=%u, morphs=%u, fc=%u)",
                            key.c_str(), ptr->main_part.vert_count, ptr->main_part.textures.size(),
                            ptr->entries.size(), att_cnt, wpn_sync_cnt,
                            ptr->main_part.facial_info.morph_count,
                            ptr->main_part.facial_info.fc_bone_count);
                } else {
                    destroy_gpu_part(dev, gb->main_part);
                    for (auto& att : gb->attaches) {
                        if (att.active) destroy_gpu_part(dev, att.part);
                    }
                    std::lock_guard<std::mutex> lk(mu_);
                    loading_ = false;
                    failed_ = true;
                }
            }
        }

        // Stream up to 4 pending portraits into the single-descriptor Portrait Atlas on `cb`
        // BEFORE the static-model early exit so list thumbnails stay snappy even when paused.
        record_portrait_uploads(dev, cb, slot % kUboSlots, cur_frame);

        // Guardrail #2: dirty-flag skip — 0.00 ms GPU cost when static!
        if (!dirty_.exchange(false, std::memory_order_acq_rel)) {
            record_screenshot_copy_if_pending(dev, cb);
            return;
        }

        Vec3 target{};
        Vec3 fixed_eye{};
        bool use_fixed_eye = false;
        float yaw = 0.f, pitch = 0.f, dist = 3.f, aspect = static_cast<float>(kViewportW) / static_cast<float>(kViewportH);
        StudioTheme cur_theme = StudioTheme::Obsidian;
        float cur_theme_time = 0.f;
        Vec3 foot_delta{};
        ExternalCamera ext_cam{};
        GpuBundle* active = nullptr;
        {
            std::lock_guard<std::mutex> lk(mu_);
            aspect = viewport_aspect_;
            cur_theme = theme_;
            cur_theme_time = theme_time_;
            ext_cam = ext_cam_;
            auto it = gpu_cache_.find(active_gpu_key_);
            if (it != gpu_cache_.end()) {
                active = it->second.get();
                active->last_use = ++lru_clock_;
                if (camera_mode_ == CameraMode::Confront && confront_anchored_) {
                    use_fixed_eye = true;
                    fixed_eye = confront_eye_;
                    target = base_center_ + follow_offset_;
                    const Vec3 diff = fixed_eye - target;
                    const float dd = std::max(0.15f, std::sqrt(dot3(diff, diff)));
                    yaw = std::atan2(diff.x, diff.z);
                    pitch = std::asin(std::clamp(diff.y / dd, -0.95f, 0.95f));
                } else {
                    target = cam_target_ + follow_offset_;
                    yaw = cam_yaw_;
                    pitch = cam_pitch_;
                    dist = std::clamp(cam_dist_ + follow_dist_boost_, cam_min_dist_, cam_max_dist_ * 1.80f);
                }
            }
        }

        const uint32_t ubo_slot = slot % kUboSlots;
        const uint32_t ubo_off = ubo_slot * kUboStride;
        Mat4 main_xform = mat4_identity();
        std::array<Mat4, 2> attach_xforms = {mat4_identity(), mat4_identity()};
        std::array<bool, 2> attach_visible = {false, false};
        if (active) {
            std::lock_guard<std::mutex> lk(mu_);
            main_xform = active->main_xform;
            float hover_y = 0.f;
            if (active->hover_on_stage) {
                const float bob_amp = std::clamp(active->hover_drop * 0.10f, 0.018f, 0.045f);
                hover_y = std::sin(active->hover_phase) * bob_amp;
                main_xform[13] += hover_y;
            }
            const Vec3 root_shift = active->live_root_shift;
            main_xform[12] += root_shift.x;
            main_xform[14] += root_shift.z;
            foot_delta = active->live_world_delta;

            auto sync_bones = [&](GpuPart& gp) {
                if (gp.slot_bones_dirty[ubo_slot] && gp.bone_ssbo && !gp.cur_skin_mats.empty()) {
                    const size_t bytes = std::min<size_t>(gp.cur_skin_mats.size() * sizeof(float),
                                                          static_cast<size_t>(gp.bone_stride));
                    std::memcpy(static_cast<uint8_t*>(gp.bone_ssbo.mapped) + ubo_slot * gp.bone_stride,
                                gp.cur_skin_mats.data(), bytes);
                    dev.flush_buffer(gp.bone_ssbo);
                    gp.slot_bones_dirty[ubo_slot] = false;
                }
            };
            auto sync_morphs = [&](GpuPart& gp) {
                if (gp.vbo_stride > 0 && gp.slot_morphs_dirty[ubo_slot] && gp.vbo && !gp.morphed_verts.empty()) {
                    const VkDeviceSize slice_off =
                        static_cast<VkDeviceSize>(gp.facial_info.morph_vert_min) * sizeof(OntosVertex);
                    const size_t slice_bytes = gp.morphed_verts.size() * sizeof(OntosVertex);
                    std::memcpy(static_cast<uint8_t*>(gp.vbo.mapped) + ubo_slot * gp.vbo_stride + slice_off,
                                gp.morphed_verts.data(), slice_bytes);
                    dev.flush_buffer(gp.vbo);
                    gp.slot_morphs_dirty[ubo_slot] = false;
                }
            };
            sync_bones(active->main_part);
            sync_morphs(active->main_part);
            for (size_t ai = 0; ai < 2u; ++ai) {
                auto& att = active->attaches[ai];
                if (att.active) {
                    sync_bones(att.part);
                    attach_xforms[ai] = att.xform;
                    if (active->hover_on_stage && att.fixed_xform) {
                        attach_xforms[ai][13] += hover_y;
                    } else if (!att.fixed_xform) {
                        attach_xforms[ai][12] += root_shift.x;
                        attach_xforms[ai][14] += root_shift.z;
                    }
                    attach_visible[ai] = !att.hidden_pose;
                }
            }
            const Vec3 shadow_ctr = (active->bounds_min + active->bounds_max) * 0.5f
                                  + active->live_world_delta + Vec3{0.f, hover_y, 0.f};
            if (ext_cam.enabled) {
                Mat4 ev{}, ep{};
                std::memcpy(ev.data(), ext_cam.view, 64);
                std::memcpy(ep.data(), ext_cam.proj, 64);
                const Vec3 e_eye{ext_cam.eye_pos[0], ext_cam.eye_pos[1], ext_cam.eye_pos[2]};
                const Vec3 e_tgt{ext_cam.target_pos[0], ext_cam.target_pos[1], ext_cam.target_pos[2]};
                write_camera_ubo_matrices(dev, ubo_slot, ev, ep, e_eye, e_tgt,
                                          ext_cam.yaw_hint, ext_cam.pitch_hint,
                                          &shadow_ctr, model_radius_, cur_theme, cur_theme_time);
            } else if (use_fixed_eye) {
                write_camera_ubo_eye(dev, ubo_slot, fixed_eye, target, yaw, pitch, aspect,
                                     &shadow_ctr, model_radius_, cur_theme, cur_theme_time);
            } else {
                write_camera_ubo(dev, ubo_slot, target, yaw, pitch, dist, aspect,
                                 &shadow_ctr, model_radius_, cur_theme, cur_theme_time);
            }
        } else {
            if (ext_cam.enabled) {
                Mat4 ev{}, ep{};
                std::memcpy(ev.data(), ext_cam.view, 64);
                std::memcpy(ep.data(), ext_cam.proj, 64);
                const Vec3 e_eye{ext_cam.eye_pos[0], ext_cam.eye_pos[1], ext_cam.eye_pos[2]};
                const Vec3 e_tgt{ext_cam.target_pos[0], ext_cam.target_pos[1], ext_cam.target_pos[2]};
                write_camera_ubo_matrices(dev, ubo_slot, ev, ep, e_eye, e_tgt,
                                          ext_cam.yaw_hint, ext_cam.pitch_hint,
                                          nullptr, 0.f, cur_theme, cur_theme_time);
            } else {
                write_camera_ubo(dev, ubo_slot, target, yaw, pitch, dist, aspect,
                                 nullptr, 0.f, cur_theme, cur_theme_time);
            }
        }

        // Shadow Pass: lightweight 1024x1024 key-light depth map (only runs on dirty frames -> 0.00 ms when static)
        if (active && shadow_depth_) {
            img_barrier(cb, shadow_depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT,
                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
            VkRenderingAttachmentInfo sda = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            sda.imageView = shadow_depth_.view;
            sda.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            sda.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            sda.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            sda.clearValue.depthStencil = {1.0f, 0};
            VkRenderingInfo sri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
            sri.renderArea = {{0, 0}, {kShadowDim, kShadowDim}};
            sri.layerCount = 1;
            sri.pDepthAttachment = &sda;
            vkCmdBeginRendering(cb, &sri);
            VkViewport svp = {0.f, 0.f, static_cast<float>(kShadowDim), static_cast<float>(kShadowDim), 0.f, 1.f};
            VkRect2D ssc = {{0, 0}, {kShadowDim, kShadowDim}};
            vkCmdSetViewport(cb, 0, 1, &svp);
            vkCmdSetScissor(cb, 0, 1, &ssc);
            draw_shadow_part(cb, active->main_part, main_xform, ubo_off, ubo_slot);
            for (size_t ai = 0; ai < 2u; ++ai) {
                if (attach_visible[ai]) {
                    draw_shadow_part(cb, active->attaches[ai].part, attach_xforms[ai], ubo_off, ubo_slot);
                }
            }
            vkCmdEndRendering(cb);
            img_barrier(cb, shadow_depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT,
                        VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        }

        const bool use_msaa = (msaa_samples_ > VK_SAMPLE_COUNT_1_BIT && rt_msaa_color_);
        if (use_msaa) {
            img_barrier(cb, rt_msaa_color_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        }
        img_barrier(cb, rt_color_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    rt_in_read_layout_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    rt_in_read_layout_ ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                    rt_in_read_layout_ ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT : 0,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        img_barrier(cb, rt_depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

        VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        if (use_msaa) {
            ca.imageView = rt_msaa_color_.view;
            ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            ca.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            ca.resolveImageView = rt_color_.view;
            ca.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        } else {
            ca.imageView = rt_color_.view;
            ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        }
        ca.clearValue.color = {{0.03f, 0.06f, 0.09f, 1.0f}};

        VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        da.imageView = rt_depth_.view;
        da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        da.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        da.clearValue.depthStencil = {1.0f, 0};

        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {kViewportW, kViewportH}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        ri.pDepthAttachment = &da;

        vkCmdBeginRendering(cb, &ri);
        VkViewport vp = {0.f, 0.f, static_cast<float>(kViewportW), static_cast<float>(kViewportH), 0.f, 1.f};
        VkRect2D sc = {{0, 0}, {kViewportW, kViewportH}};
        vkCmdSetViewport(cb, 0, 1, &vp);
        vkCmdSetScissor(cb, 0, 1, &sc);

        // Pass 0: Theme-aware procedural studio backdrop
        if (pipe_bg_ && stage_ds_) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_bg_);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, bg_pipe_layout_, 0, 1,
                                    &stage_ds_, 1, &ubo_off);
            vkCmdDraw(cb, 3, 1, 0, 0);
        }

        if (active) {
            auto draw_pass = [&](uint8_t pass_mode) {
                draw_gpu_part(cb, active->main_part, main_xform, ubo_off, ubo_slot, false, pass_mode);
                for (size_t ai = 0; ai < 2u; ++ai) {
                    if (attach_visible[ai]) {
                        draw_gpu_part(cb, active->attaches[ai].part, attach_xforms[ai],
                                      ubo_off, ubo_slot, false, pass_mode);
                    }
                }
            };
            // Pass 1: Opaque + Alpha-Test geometry (GGX PBR + SPM + GLO)
            draw_pass(0);
            // Pass 1.5: Theme-aware 3D Studio Pedestal + Live Contact Shadow (depth-tested against opaque feet)
            draw_studio_stage(cb, *active, ubo_off, foot_delta);
            // Pass 2: Standard translucent geometry
            draw_pass(1);
            // Pass 3: Additive VFX / aura geometry
            draw_pass(2);
        }
        vkCmdEndRendering(cb);

        img_barrier(cb, rt_color_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        rt_in_read_layout_ = true;
        record_screenshot_copy_if_pending(dev, cb);
    }

    std::mutex mu_;
    std::condition_variable cv_;
    bool initialized_ = false;
    bool stop_worker_ = false;
    std::thread worker_;
    uint32_t hook_token_ = 0;

    std::atomic<bool> active_{false};
    std::atomic<bool> dirty_{false};
    std::atomic<uint64_t> req_gen_{0};

    ModelRequest pending_req_;
    bool has_pending_req_ = false;
    std::unique_ptr<DecodedBundle> ready_decode_;
    std::deque<ModelRequest> portrait_queue_;
    std::unique_ptr<DecodedBundle> ready_portrait_decode_;
    std::string current_req_key_;
    std::string active_gpu_key_;
    bool loading_ = false;
    bool failed_ = false;

    CameraPreset preset_ = CameraPreset::Full;
    CameraMode camera_mode_ = CameraMode::Studio;
    StudioTheme theme_ = StudioTheme::Obsidian;
    ExpressionMode expression_mode_ = ExpressionMode::Auto;
    bool voice_speaking_ = false;
    float voice_env_ = 0.f;
    float voice_env_smooth_ = 0.f;
    float voice_phase_ = 0.f;
    VoiceMood voice_mood_ = VoiceMood::None;
    bool root_lock_ = false;
    float theme_time_ = 0.f;
    float viewport_aspect_ = static_cast<float>(kViewportW) / static_cast<float>(kViewportH);
    Vec3 base_center_{};
    float model_radius_ = 1.0f;
    Vec3 cam_target_{};
    float cam_yaw_ = -0.35f;
    float cam_pitch_ = 0.14f;
    float cam_dist_ = 3.0f;
    Vec3 goal_target_{};
    float goal_yaw_ = -0.35f;
    float goal_pitch_ = 0.14f;
    float goal_dist_ = 3.0f;
    bool cam_moving_ = false;
    float cam_min_dist_ = 0.3f;
    float cam_max_dist_ = 20.f;

    // Live spring bone-tracking follow camera state
    Vec3 follow_offset_{};
    Vec3 follow_vel_{};
    float follow_dist_boost_ = 0.f;
    float follow_boost_vel_ = 0.f;

    // Confront (受击位置) anchored eye state
    bool confront_anchored_ = false;
    Vec3 confront_eye_{};
    Vec3 confront_eye_vel_{};

    // Resonance reveal sweep state
    bool resonance_active_ = false;
    bool resonance_orbit_ = false;
    float resonance_t_ = 0.f;
    Vec3 res_start_target_{};
    float res_start_yaw_ = 0.62f;
    float res_start_pitch_ = -0.08f;
    float res_start_dist_ = 1.0f;
    Vec3 res_end_target_{};
    float res_end_yaw_ = -0.36f;
    float res_end_pitch_ = 0.13f;
    float res_end_dist_ = 2.5f;

    // External camera matrix override (e.g. stereo / VR eye injection; zero cost when disabled).
    ExternalCamera ext_cam_{};

    // GPU objects (owned on render thread)
    nxrt::gfx::Device* dev_ = nullptr;
    bool gpu_ready_ = false;
    bool rt_in_read_layout_ = false;
    VkSampleCountFlagBits msaa_samples_ = VK_SAMPLE_COUNT_1_BIT;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkSampler shadow_sampler_ = VK_NULL_HANDLE;
    std::array<VkSampler, 9> samplers_{};
    VkDescriptorSetLayout ds_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout stage_ds_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipe_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout stage_pipe_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout bg_pipe_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet stage_ds_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    VkShaderModule shadow_vs_ = VK_NULL_HANDLE;
    VkShaderModule shadow_fs_ = VK_NULL_HANDLE;
    VkShaderModule bg_vs_ = VK_NULL_HANDLE;
    VkShaderModule bg_fs_ = VK_NULL_HANDLE;
    VkShaderModule stage_vs_ = VK_NULL_HANDLE;
    VkShaderModule stage_fs_ = VK_NULL_HANDLE;
    VkPipeline pipe_bg_ = VK_NULL_HANDLE;
    VkPipeline pipe_stage_ = VK_NULL_HANDLE;
    VkPipeline pipe_shadow_cull_ = VK_NULL_HANDLE;
    VkPipeline pipe_shadow_nocull_ = VK_NULL_HANDLE;
    VkPipeline pipe_opaque_cull_ = VK_NULL_HANDLE;
    VkPipeline pipe_opaque_nocull_ = VK_NULL_HANDLE;
    VkPipeline pipe_blend_nocull_ = VK_NULL_HANDLE;
    VkPipeline pipe_add_nocull_ = VK_NULL_HANDLE;
    VkPipeline pipe_port_cull_ = VK_NULL_HANDLE;
    VkPipeline pipe_port_nocull_ = VK_NULL_HANDLE;
    nxrt::gfx::Buffer ubo_buf_;
    nxrt::gfx::Image dummy_white_;
    nxrt::gfx::Image dummy_normal_;
    nxrt::gfx::Image dummy_orm_;
    nxrt::gfx::Image dummy_black_;
    nxrt::gfx::Image rt_msaa_color_;
    nxrt::gfx::Image rt_color_;
    nxrt::gfx::Image rt_depth_;
    nxrt::gfx::Image shadow_depth_;
    uint64_t rt_hud_handle_ = 0;

    nxrt::gfx::Image port_color_;
    nxrt::gfx::Image port_depth_;
    nxrt::gfx::Buffer port_readback_;
    nxrt::gfx::Buffer shot_readback_;
    bool shot_req_pending_ = false;
    bool shot_busy_ = false;
    bool shot_copy_in_flight_ = false;
    uint32_t shot_wait_frames_ = 0;
    std::string shot_req_path_;
    std::string shot_active_path_;
    std::thread shot_writer_;
    std::mutex shot_result_mu_;
    ScreenshotResult shot_result_{};
    bool shot_result_ready_ = false;
    nxrt::gfx::Image portrait_atlas_;
    nxrt::gfx::Buffer portrait_upload_buf_;
    std::atomic<uint64_t> portrait_atlas_handle_{0};
    std::atomic<uint64_t> portrait_frame_{0};

    uint64_t lru_clock_ = 0;
    std::unordered_map<std::string, std::unique_ptr<GpuBundle>> gpu_cache_;

    std::mutex portrait_mu_;
    std::array<PortraitAtlasSlot, kPortraitAtlasSlots> atlas_slots_{};
    std::unordered_map<std::string, PortraitEntry> portraits_;
};

StudioState& studio() {
    static StudioState s;
    return s;
}

}  // namespace

void init() { studio().init(); }
void shutdown() { studio().shutdown(); }
void set_active(bool active) { studio().set_active(active); }
void tick(float dt_sec) { studio().tick(dt_sec); }
void request_model(const ModelRequest& req) { studio().request_model(req); }
void set_viewport_aspect(float aspect) { studio().set_viewport_aspect(aspect); }
void set_external_camera(const ExternalCamera& cam) { studio().set_external_camera(cam); }
void clear_external_camera() { studio().clear_external_camera(); }
void set_camera_preset(CameraPreset preset) { studio().set_camera_preset(preset); }
void set_camera_mode(CameraMode mode) { studio().set_camera_mode(mode); }
void set_root_lock(bool locked) { studio().set_root_lock(locked); }
void toggle_root_lock() { studio().toggle_root_lock(); }
void set_studio_theme(StudioTheme theme) { studio().set_studio_theme(theme); }
void cycle_studio_theme(int delta) { studio().cycle_studio_theme(delta); }
void set_expression_mode(ExpressionMode mode) { studio().set_expression_mode(mode); }
void cycle_expression_mode(int delta) { studio().cycle_expression_mode(delta); }
void set_voice_lip_sync(bool speaking, float envelope_01, VoiceMood mood) {
    studio().set_voice_lip_sync(speaking, envelope_01, mood);
}
void reset_camera() { studio().reset_camera(); }
void orbit(float dyaw_rad, float dpitch_rad) { studio().orbit(dyaw_rad, dpitch_rad); }
void pan(float dright_norm, float dup_norm) { studio().pan(dright_norm, dup_norm); }
void zoom(float wheel_steps) { studio().zoom(wheel_steps); }
void toggle_anim_playing() { studio().toggle_anim_playing(); }
void set_anim_playing(bool playing) { studio().set_anim_playing(playing); }
void step_anim(int frames) { studio().step_anim(frames); }
void cycle_clip(int delta) { studio().cycle_clip(delta); }
void select_anim_category(AnimCategory cat) { studio().select_anim_category(cat); }
ViewportStatus status() { return studio().status(); }
PortraitTex portrait_texture(const std::string& key) { return studio().portrait_texture(key); }
void preload_portrait(const std::string& key) { studio().preload_portrait(key); }
void queue_portrait_bake(const ModelRequest& req) { studio().queue_portrait_bake(req); }
void pump_portraits() { studio().pump_portraits(); }

std::string make_key(const std::string& model_path, const std::string& attach_model_path) {
    return attach_model_path.empty() ? model_path : (model_path + "+" + attach_model_path);
}

bool request_screenshot(const std::string& output_path) { return studio().request_screenshot(output_path); }
bool take_screenshot_result(ScreenshotResult& out) { return studio().take_screenshot_result(out); }

}  // namespace xc2::studio
