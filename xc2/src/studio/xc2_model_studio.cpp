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
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "nxrt/gfx.h"
#include "nxrt/log.h"
#include "nxrt/overlay_canvas.h"
#include "nxrt/play.h"
#include "ontos.h"
#include "studio/studio_shaders.inc"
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
constexpr uint32_t kViewportW = 960;
constexpr uint32_t kViewportH = 720;
constexpr uint32_t kPortraitDim = 160;
constexpr uint32_t kUboSlots = 3;
constexpr uint32_t kUboStride = 256; // >= max(sizeof(StudioUbo)=128, minUniformBufferOffsetAlignment)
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
    m[0] = f / aspect;
    m[5] = -f;
    m[10] = zfar / (znear - zfar);
    m[11] = -1.0f;
    m[14] = (zfar * znear) / (znear - zfar);
    return m;
}

struct StudioUbo {
    float view_proj[16];
    float cam_pos[4];
    float key_dir[4];
    float fill_dir[4];
    float rim_dir[4];
};
static_assert(sizeof(StudioUbo) == 128);

struct StudioPush {
    float model_xform[16];
    float mat_params[4];  // x=alpha_ref, y=has_normal, z=has_alpha_test, w=alpha_blend
    float base_color[4];  // rgb=tint, a=encode_srgb
};
static_assert(sizeof(StudioPush) == 96);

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

// Decoded CPU payload produced on the background worker thread.
struct DecodedPart {
    OntosAsset* asset = nullptr;
    OntosAssetInfo info{};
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

struct DecodedBundle {
    std::string key;
    uint64_t req_gen = 0;
    std::unique_ptr<DecodedPart> main_part;
    std::unique_ptr<DecodedPart> attach_part;
    Mat4 attach_xform = mat4_identity();
    int32_t attach_bone_idx = -1;
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    Vec3 head_pos{};
    bool has_head = false;
    bool ok = false;
};

struct GpuPart {
    OntosAsset* asset = nullptr;
    nxrt::gfx::Buffer vbo;
    nxrt::gfx::Buffer ibo;
    nxrt::gfx::Buffer bone_ssbo;
    uint32_t bone_count = 0;
    VkDeviceSize bone_stride = 256;
    std::vector<float> cur_skin_mats;
    std::vector<float> cur_model_mats;
    std::array<bool, kUboSlots> slot_bones_dirty = {false, false, false};
    int32_t initial_clip = -1;
    std::vector<nxrt::gfx::Image> textures;
    std::vector<VkDescriptorSet> mat_sets;
    struct MatMeta {
        float base_color[3] = {1.f, 1.f, 1.f};
        float alpha_test_ref = 0.35f;
        bool has_normal = false;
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

struct ClipMeta {
    int32_t index = -1;
    std::string short_name;
    float duration = 0.f;
};

struct GpuBundle {
    std::string key;
    uint64_t last_use = 0;
    GpuPart main_part;
    bool has_attach = false;
    GpuPart attach_part;
    Mat4 attach_xform = mat4_identity();
    int32_t attach_bone_idx = -1;
    float attach_duration = 0.f;
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    Vec3 head_pos{};
    bool has_head = false;
    bool portrait_captured = false;
    std::vector<ClipMeta> clips;
    std::array<std::vector<int32_t>, 5> cat_clips;
    uint8_t avail_cats = 0;
    int32_t active_clip = -1;
    float clip_time = 0.f;
    float clip_duration = 0.f;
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
        // Strip model stem prefix (e.g. "en010201_arts_00" -> "arts_00")
        return s.substr(us + 1);
    }
    return s;
}

void classify_bundle_clips(GpuBundle& gb) {
    gb.clips.clear();
    for (auto& v : gb.cat_clips) v.clear();
    gb.avail_cats = 0;
    if (!gb.main_part.asset || !gb.main_part.clip_count) return;

    struct Scored { int prio; int32_t idx; };
    std::array<std::vector<Scored>, 5> buckets;

    for (uint32_t i = 0; i < gb.main_part.clip_count; ++i) {
        const char* cname = ontos_clip_name(gb.main_part.asset, i);
        const float dur = ontos_clip_duration(gb.main_part.asset, i);
        std::string sh = strip_clip_name(cname);
        if (sh.empty()) sh = "clip_" + std::to_string(i);
        gb.clips.push_back({static_cast<int32_t>(i), sh, dur});

        if (dur <= 0.001f) continue;
        const std::string lo = to_lower_ascii(sh);
        // Count underscores to prefer primary clips (e.g. "arts_00") over sub-fragments ("arts_00_01").
        int underscores = 0;
        for (char c : lo) if (c == '_') ++underscores;
        const int frag_pen = (underscores >= 2) ? 20 : 0;

        if (lo == "idle" || lo == "fld_idle" || lo == "wait") {
            buckets[0].push_back({0, static_cast<int32_t>(i)});
        } else if (lo.find("idle") != std::string::npos && lo.find("bt") == std::string::npos) {
            buckets[0].push_back({5 + frag_pen, static_cast<int32_t>(i)});
        } else if (lo == "walk" || lo == "run" || lo.find("movef") != std::string::npos) {
            buckets[0].push_back({15 + frag_pen, static_cast<int32_t>(i)});
        }

        if (lo == "btidle" || lo == "bt_idle" || lo == "btwait") {
            buckets[1].push_back({0, static_cast<int32_t>(i)});
        } else if (lo.find("btidle") != std::string::npos || lo == "weaponchange_02" || lo.find("btmove") != std::string::npos) {
            buckets[1].push_back({8 + frag_pen, static_cast<int32_t>(i)});
        }

        if (lo.find("arts") != std::string::npos || lo.find("atk") != std::string::npos || lo.find("attack") != std::string::npos) {
            buckets[2].push_back({frag_pen, static_cast<int32_t>(i)});
        }

        if (lo.find("deathblow") != std::string::npos || lo.find("special") != std::string::npos ||
            lo.find("shout") != std::string::npos || lo.find("roar") != std::string::npos ||
            lo.find("anger") != std::string::npos || lo.find("rage") != std::string::npos ||
            lo.find("talent") != std::string::npos) {
            buckets[3].push_back({frag_pen, static_cast<int32_t>(i)});
        }

        if (lo == "damage" || lo == "dmg" || lo == "down" || lo == "bounce") {
            buckets[4].push_back({0, static_cast<int32_t>(i)});
        } else if (lo.find("damage") != std::string::npos || lo.find("dmg") != std::string::npos ||
                   lo.find("down") != std::string::npos || lo.find("blow") != std::string::npos ||
                   lo.find("dead") != std::string::npos || lo.find("guard") != std::string::npos) {
            buckets[4].push_back({10 + frag_pen, static_cast<int32_t>(i)});
        }
    }

    // Fallback for monsters without explicit deathblow/roar clips: use later primary arts clips for Special.
    if (buckets[3].empty() && buckets[2].size() >= 2) {
        for (size_t k = buckets[2].size() / 2; k < buckets[2].size(); ++k) {
            buckets[3].push_back(buckets[2][k]);
        }
    }

    for (size_t c = 0; c < 5; ++c) {
        std::stable_sort(buckets[c].begin(), buckets[c].end(),
                         [](const Scored& a, const Scored& b) { return a.prio < b.prio; });
        for (const auto& s : buckets[c]) gb.cat_clips[c].push_back(s.idx);
        if (!gb.cat_clips[c].empty()) gb.avail_cats |= static_cast<uint8_t>(1u << c);
    }

    gb.active_clip = gb.main_part.initial_clip;
    if (gb.active_clip < 0 && !gb.clips.empty()) {
        gb.active_clip = !gb.cat_clips[0].empty() ? gb.cat_clips[0].front() : 0;
    }
    if (gb.active_clip >= 0 && static_cast<size_t>(gb.active_clip) < gb.clips.size()) {
        gb.clip_duration = gb.clips[gb.active_clip].duration;
    }
    gb.clip_time = 0.f;
    gb.anim_playing = false;

    if (gb.has_attach && gb.attach_part.asset && gb.attach_part.initial_clip >= 0) {
        gb.attach_duration = ontos_clip_duration(gb.attach_part.asset, static_cast<uint32_t>(gb.attach_part.initial_clip));
    }
}

struct PortraitEntry {
    uint64_t tex_handle = 0;
    bool disk_checked = false;
    bool pending_upload = false;
    bool bake_queued = false;
    bool bake_failed = false;
    std::vector<uint8_t> rgba;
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
                                                const std::string& clip_suffix) {
    if (model_path.empty()) return nullptr;
    std::vector<uint8_t> wimdo, wismt, arc, mot;
    const std::string prefix = "/model/" + model_path;
    if (!xc2::nav::read_archive_file((prefix + ".wimdo").c_str(), wimdo)) {
        NXLOG_W(kTag, "missing %s.wimdo", prefix.c_str());
        return nullptr;
    }
    xc2::nav::read_archive_file((prefix + ".wismt").c_str(), wismt);
    xc2::nav::read_archive_file((prefix + ".arc").c_str(), arc);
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

    auto part = std::make_unique<DecodedPart>();
    part->asset = asset;
    if (ontos_get_info(asset, &part->info) != ONTOS_OK) {
        return nullptr;
    }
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
        } else if (active && !prev) {
            dirty_.store(true, std::memory_order_release);
            cv_.notify_one();
        }
    }

    void tick(float dt_sec) {
        if (!active_.load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        if (!b.anim_playing || b.active_clip < 0 || b.clip_duration <= 0.001f || !b.main_part.asset) return;

        const float dt = std::clamp(dt_sec, 0.f, 0.1f);
        b.clip_time += dt;
        if (b.clip_time >= b.clip_duration) {
            b.clip_time = std::fmod(b.clip_time, b.clip_duration);
        }
        eval_bundle_pose_locked(b);
    }

    void toggle_anim_playing() {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        if (b.clips.empty()) return;
        if (b.active_clip < 0 || b.clip_duration <= 0.001f) {
            // Find first playable clip
            for (const auto& c : b.clips) {
                if (c.duration > 0.001f) {
                    b.active_clip = c.index;
                    b.clip_duration = c.duration;
                    b.clip_time = 0.f;
                    break;
                }
            }
        }
        if (b.clip_duration > 0.001f) {
            b.anim_playing = !b.anim_playing;
            eval_bundle_pose_locked(b);
        }
    }

    void set_anim_playing(bool playing) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        b.anim_playing = playing && b.clip_duration > 0.001f;
        if (b.anim_playing) eval_bundle_pose_locked(b);
    }

    void step_anim(int frames) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        if (b.active_clip < 0 || b.clip_duration <= 0.001f || !b.main_part.asset) return;
        b.anim_playing = false;
        b.clip_time = std::fmod(b.clip_time + static_cast<float>(frames) / 30.0f, b.clip_duration);
        if (b.clip_time < 0.f) b.clip_time += b.clip_duration;
        eval_bundle_pose_locked(b);
    }

    void cycle_clip(int delta) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        if (b.clips.empty() || !b.main_part.asset) return;
        const int n = static_cast<int>(b.clips.size());
        int cur = std::clamp(b.active_clip, 0, n - 1);
        for (int tries = 0; tries < n; ++tries) {
            cur = (cur + delta + n) % n;
            if (b.clips[cur].duration > 0.001f || tries + 1 == n) break;
        }
        b.active_clip = b.clips[cur].index;
        b.clip_duration = b.clips[cur].duration;
        b.clip_time = 0.f;
        b.anim_playing = b.clip_duration > 0.001f;
        eval_bundle_pose_locked(b);
    }

    void select_anim_category(AnimCategory cat) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it == gpu_cache_.end()) return;
        GpuBundle& b = *it->second;
        const size_t ci = static_cast<size_t>(cat);
        if (ci >= b.cat_clips.size() || b.cat_clips[ci].empty() || !b.main_part.asset) return;
        const auto& list = b.cat_clips[ci];
        auto pos = std::find(list.begin(), list.end(), b.active_clip);
        int32_t next_clip = list.front();
        if (pos != list.end() && list.size() > 1) {
            const size_t idx = static_cast<size_t>(pos - list.begin());
            next_clip = list[(idx + 1) % list.size()];
        }
        b.active_clip = next_clip;
        b.clip_duration = (next_clip >= 0 && static_cast<size_t>(next_clip) < b.clips.size())
                              ? b.clips[next_clip].duration
                              : 0.f;
        b.clip_time = 0.f;
        b.anim_playing = b.clip_duration > 0.001f;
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
            it->second->last_use = ++lru_clock_;
            it->second->anim_playing = false;
            loading_ = false;
            apply_default_camera_locked(*it->second, CameraPreset::Full);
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

    void set_camera_preset(CameraPreset preset) {
        std::lock_guard<std::mutex> lk(mu_);
        preset_ = preset;
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end()) {
            apply_default_camera_locked(*it->second, preset);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void reset_camera() {
        set_camera_preset(preset_);
    }

    void orbit(float dyaw_rad, float dpitch_rad) {
        std::lock_guard<std::mutex> lk(mu_);
        cam_yaw_ += dyaw_rad;
        cam_pitch_ = std::clamp(cam_pitch_ + dpitch_rad, -1.35f, 1.35f);
        dirty_.store(true, std::memory_order_release);
    }

    void zoom(float wheel_steps) {
        std::lock_guard<std::mutex> lk(mu_);
        const float factor = std::pow(0.88f, wheel_steps);
        cam_dist_ = std::clamp(cam_dist_ * factor, cam_min_dist_, cam_max_dist_);
        dirty_.store(true, std::memory_order_release);
    }

    ViewportStatus status() {
        std::lock_guard<std::mutex> lk(mu_);
        ViewportStatus s{};
        s.tex_handle = rt_hud_handle_;
        s.loading = loading_;
        s.failed = failed_;
        s.preset = preset_;
        s.active_key = current_req_key_;
        auto it = gpu_cache_.find(active_gpu_key_);
        if (it != gpu_cache_.end()) {
            const auto& b = *it->second;
            s.has_model = true;
            s.vert_count = b.main_part.vert_count;
            s.submesh_count = static_cast<uint32_t>(b.main_part.submeshes.size());
            s.tex_count = static_cast<uint32_t>(b.main_part.textures.size());
            s.clip_count = b.main_part.clip_count;
            s.clip_index = b.active_clip;
            s.clip_time = b.clip_time;
            s.clip_duration = b.clip_duration;
            s.anim_playing = b.anim_playing;
            s.avail_cats = b.avail_cats;
            if (b.active_clip >= 0 && static_cast<size_t>(b.active_clip) < b.clips.size()) {
                s.clip_name = b.clips[b.active_clip].short_name;
            }
        }
        return s;
    }

    uint64_t portrait_texture(const std::string& key) {
        if (key.empty()) return 0;
        std::lock_guard<std::mutex> lk(portrait_mu_);
        auto it = portraits_.find(key);
        return (it != portraits_.end()) ? it->second.tex_handle : 0;
    }

    void preload_portrait(const std::string& key) {
        if (key.empty()) return;
        std::lock_guard<std::mutex> lk(portrait_mu_);
        auto& entry = portraits_[key];
        if (entry.tex_handle || entry.disk_checked) return;
        entry.disk_checked = true;
        std::vector<uint8_t> rgba;
        if (load_portrait_from_disk(key, rgba)) {
            entry.rgba = std::move(rgba);
            entry.pending_upload = true;
        }
    }

    void queue_portrait_bake(const ModelRequest& req) {
        if (req.key.empty() || req.model_path.empty()) return;
        {
            std::lock_guard<std::mutex> lk(portrait_mu_);
            auto& entry = portraits_[req.key];
            if (entry.tex_handle || entry.pending_upload || entry.bake_queued || entry.bake_failed) return;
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
        // Upload at most 2 cached portraits per tick so frame pacing stays rock-solid.
        int uploaded = 0;
        std::lock_guard<std::mutex> lk(portrait_mu_);
        for (auto& [k, entry] : portraits_) {
            if (uploaded >= 2) break;
            if (!entry.tex_handle && entry.pending_upload && !entry.rgba.empty()) {
                const uint64_t h = nxrt::play::create_hud_texture_rgba8(
                    kPortraitDim, kPortraitDim, entry.rgba.data(), entry.rgba.size());
                if (h) {
                    entry.tex_handle = h;
                    entry.pending_upload = false;
                    entry.rgba.clear();
                    entry.rgba.shrink_to_fit();
                    ++uploaded;
                }
            }
        }
    }

private:
    static std::unique_ptr<DecodedBundle> decode_bundle(const ModelRequest& req, uint64_t gen, bool include_attach) {
        auto bundle = std::make_unique<DecodedBundle>();
        bundle->key = req.key;
        bundle->req_gen = gen;
        bundle->main_part = decode_single_part(req.model_path, req.motion_path, req.clip_suffix);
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
                    break;
                }
            }
            if (include_attach && !req.attach_model_path.empty()) {
                bundle->attach_part = decode_single_part(
                    req.attach_model_path, req.attach_motion_path, req.attach_clip_suffix);
                if (bundle->attach_part && !req.attach_bone.empty()) {
                    const int32_t bi = ontos_find_bone(bundle->main_part->asset, req.attach_bone.c_str());
                    bundle->attach_bone_idx = bi;
                    if (bi >= 0 && static_cast<size_t>(bi + 1) * 16u <= bundle->main_part->model_mats.size()) {
                        std::memcpy(bundle->attach_xform.data(),
                                    bundle->main_part->model_mats.data() + static_cast<size_t>(bi) * 16u, 64);
                    }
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
                // Skip if portrait already became available (e.g. user selected this model while queued).
                bool already_done = false;
                {
                    std::lock_guard<std::mutex> plk(portrait_mu_);
                    auto it = portraits_.find(req.key);
                    if (it != portraits_.end() && (it->second.tex_handle || it->second.pending_upload)) {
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

            // Drop stale results if user already switched to another model.
            if (req_gen_.load(std::memory_order_acquire) != gen) continue;

            std::lock_guard<std::mutex> lk(mu_);
            if (req_gen_.load(std::memory_order_acquire) != gen) continue;
            ready_decode_ = std::move(bundle);
            dirty_.store(true, std::memory_order_release);
        }
    }

    void eval_bundle_pose_locked(GpuBundle& b) {
        if (!b.main_part.asset || !b.main_part.bone_count) return;
        const uint32_t nb = b.main_part.bone_count;
        if (b.main_part.cur_skin_mats.size() < static_cast<size_t>(nb) * 16u)
            b.main_part.cur_skin_mats.resize(static_cast<size_t>(nb) * 16u);
        if (b.main_part.cur_model_mats.size() < static_cast<size_t>(nb) * 16u)
            b.main_part.cur_model_mats.resize(static_cast<size_t>(nb) * 16u);

        if (ontos_eval_pose(b.main_part.asset, b.active_clip, b.clip_time,
                            b.main_part.cur_skin_mats.data(), b.main_part.cur_model_mats.data(),
                            nb) == ONTOS_OK) {
            b.main_part.slot_bones_dirty = {true, true, true};
            if (b.has_attach && b.attach_bone_idx >= 0 &&
                static_cast<size_t>(b.attach_bone_idx + 1) * 16u <= b.main_part.cur_model_mats.size()) {
                std::memcpy(b.attach_xform.data(),
                            b.main_part.cur_model_mats.data() + static_cast<size_t>(b.attach_bone_idx) * 16u, 64);
            }
        }
        if (b.has_attach && b.attach_part.asset && b.attach_part.bone_count > 0 &&
            b.attach_part.initial_clip >= 0 && b.attach_duration > 0.001f) {
            const uint32_t anb = b.attach_part.bone_count;
            if (b.attach_part.cur_skin_mats.size() < static_cast<size_t>(anb) * 16u)
                b.attach_part.cur_skin_mats.resize(static_cast<size_t>(anb) * 16u);
            const float at = std::fmod(b.clip_time, b.attach_duration);
            if (ontos_eval_pose(b.attach_part.asset, b.attach_part.initial_clip, at,
                                b.attach_part.cur_skin_mats.data(), nullptr, anb) == ONTOS_OK) {
                b.attach_part.slot_bones_dirty = {true, true, true};
            }
        }
        dirty_.store(true, std::memory_order_release);
    }

    void apply_default_camera_locked(const GpuBundle& b, CameraPreset preset) {
        preset_ = preset;
        const Vec3 size = b.bounds_max - b.bounds_min;
        const float radius = std::max(0.25f, 0.5f * std::sqrt(dot3(size, size)));
        const Vec3 center = (b.bounds_min + b.bounds_max) * 0.5f;
        cam_min_dist_ = std::max(0.18f, radius * 0.30f);
        cam_max_dist_ = std::max(4.0f, radius * 6.0f);

        if (preset == CameraPreset::Head && b.has_head) {
            cam_target_ = b.head_pos;
            cam_yaw_ = 0.22f;
            cam_pitch_ = 0.06f;
            cam_dist_ = std::clamp(radius * 0.80f, 0.42f, radius * 1.40f);
        } else {
            cam_target_ = {center.x, b.bounds_min.y + size.y * 0.48f, center.z};
            cam_yaw_ = -0.35f;
            cam_pitch_ = 0.12f;
            cam_dist_ = std::max(0.8f, radius * 2.45f);
        }
    }

    bool init_gpu(nxrt::gfx::Device& dev) {
        if (gpu_ready_) return true;
        dev_ = &dev;
        VkDevice d = dev.device();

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
        sampler_ = samplers_[1 * 3 + 1]; // default Repeat/Repeat

        // Descriptor set layout (0=Dynamic UBO, 1=Dynamic Bone SSBO, 2=Albedo, 3=Normal)
        VkDescriptorSetLayoutBinding binds[4] = {};
        binds[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        binds[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
        binds[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        binds[3] = {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo dsl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dsl.bindingCount = 4;
        dsl.pBindings = binds;
        if (vkCreateDescriptorSetLayout(d, &dsl, nullptr, &ds_layout_) != VK_SUCCESS) return false;

        VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(StudioPush)};
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &ds_layout_;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(d, &pli, nullptr, &pipe_layout_) != VK_SUCCESS) return false;

        VkDescriptorPoolSize pool_sizes[3] = {
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 512},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 512},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024},
        };
        VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dpi.maxSets = 512;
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
        if (!vs_ || !fs_) return false;

        auto make_pipe = [&](VkFormat color_fmt, VkCullModeFlags cull, uint8_t blend_mode, bool depth_write) -> VkPipeline {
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
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

            VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            ds.depthTestEnable = VK_TRUE;
            ds.depthWriteEnable = depth_write ? VK_TRUE : VK_FALSE;
            ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

            VkPipelineColorBlendAttachmentState cba = {};
            cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            if (blend_mode == 1) {
                // Straight-alpha blend matching straight sRGB viewport output.
                cba.blendEnable = VK_TRUE;
                cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                cba.colorBlendOp = VK_BLEND_OP_ADD;
                cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                cba.alphaBlendOp = VK_BLEND_OP_ADD;
            } else if (blend_mode == 2) {
                // Additive VFX/aura blend (e.g. Aegis Sword flames).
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

        pipe_opaque_cull_   = make_pipe(VK_FORMAT_R16G16B16A16_SFLOAT, VK_CULL_MODE_BACK_BIT, 0, true);
        pipe_opaque_nocull_ = make_pipe(VK_FORMAT_R16G16B16A16_SFLOAT, VK_CULL_MODE_NONE,     0, true);
        pipe_blend_nocull_  = make_pipe(VK_FORMAT_R16G16B16A16_SFLOAT, VK_CULL_MODE_NONE,     1, false);
        pipe_add_nocull_    = make_pipe(VK_FORMAT_R16G16B16A16_SFLOAT, VK_CULL_MODE_NONE,     2, false);
        pipe_port_cull_     = make_pipe(VK_FORMAT_R8G8B8A8_UNORM,      VK_CULL_MODE_BACK_BIT, 0, true);
        pipe_port_nocull_   = make_pipe(VK_FORMAT_R8G8B8A8_UNORM,      VK_CULL_MODE_NONE,     0, true);
        if (!pipe_opaque_cull_ || !pipe_opaque_nocull_ || !pipe_blend_nocull_ || !pipe_add_nocull_ ||
            !pipe_port_cull_ || !pipe_port_nocull_) return false;

        // Per-slot UBO ring (+ 1 dedicated portrait slot)
        if (dev.create_buffer(static_cast<VkDeviceSize>(kUboSlots + 1u) * kUboStride,
                              VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                              nxrt::gfx::MemoryUse::Upload, &ubo_buf_, "studio_ubo") != VK_SUCCESS)
            return false;

        // Dummy 1x1 white & flat-normal textures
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
        const uint8_t white[4] = {255, 255, 255, 255};
        const uint8_t flat_n[4] = {128, 128, 255, 255};
        if (!upload_1x1(white, dummy_white_, "studio_white")) return false;
        if (!upload_1x1(flat_n, dummy_normal_, "studio_flat_nrm")) return false;

        // Main offscreen viewport RT (RGBA16F Linear Rec.709 Premul + D32F)
        nxrt::gfx::ImageDesc cid;
        cid.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        cid.width = kViewportW; cid.height = kViewportH;
        cid.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        cid.name = "studio_rt_color";
        if (dev.create_image(cid, &rt_color_) != VK_SUCCESS) return false;

        nxrt::gfx::ImageDesc did;
        did.format = VK_FORMAT_D32_SFLOAT;
        did.width = kViewportW; did.height = kViewportH;
        did.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        did.name = "studio_rt_depth";
        if (dev.create_image(did, &rt_depth_) != VK_SUCCESS) return false;

        // Initialize RT to transparent black so sampling before first model finishes is clean.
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
        });
        rt_in_read_layout_ = true;

        rt_hud_handle_ = nxrt::play::register_external_hud_texture(reinterpret_cast<uint64_t>(rt_color_.view));

        // Portrait offscreen target (160x160 RGBA8 + D32F + readback buffer)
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
        NXLOG_I(kTag, "StudioViewport GPU ready (%ux%u RGBA16F, handle=0x%llx)",
                kViewportW, kViewportH, static_cast<unsigned long long>(rt_hud_handle_));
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
        for (auto& [k, b] : gpu_cache_) {
            destroy_gpu_part(dev, b->main_part);
            if (b->has_attach) destroy_gpu_part(dev, b->attach_part);
        }
        gpu_cache_.clear();
        if (port_readback_) dev.destroy_buffer(port_readback_);
        if (port_color_) dev.destroy_image(port_color_);
        if (port_depth_) dev.destroy_image(port_depth_);
        if (rt_color_) dev.destroy_image(rt_color_);
        if (rt_depth_) dev.destroy_image(rt_depth_);
        if (dummy_white_) dev.destroy_image(dummy_white_);
        if (dummy_normal_) dev.destroy_image(dummy_normal_);
        if (ubo_buf_) dev.destroy_buffer(ubo_buf_);
        VkDevice d = dev.device();
        for (VkPipeline p : {pipe_opaque_cull_, pipe_opaque_nocull_, pipe_blend_nocull_, pipe_add_nocull_, pipe_port_cull_, pipe_port_nocull_}) {
            if (p) vkDestroyPipeline(d, p, nullptr);
        }
        if (vs_) vkDestroyShaderModule(d, vs_, nullptr);
        if (fs_) vkDestroyShaderModule(d, fs_, nullptr);
        if (desc_pool_) vkDestroyDescriptorPool(d, desc_pool_, nullptr);
        if (pipe_layout_) vkDestroyPipelineLayout(d, pipe_layout_, nullptr);
        if (ds_layout_) vkDestroyDescriptorSetLayout(d, ds_layout_, nullptr);
        for (VkSampler& s : samplers_) {
            if (s) {
                vkDestroySampler(d, s, nullptr);
                s = VK_NULL_HANDLE;
            }
        }
        sampler_ = VK_NULL_HANDLE;
        gpu_ready_ = false;
    }

    bool upload_gpu_part(nxrt::gfx::Device& dev, DecodedPart& src, GpuPart& dst, bool keep_asset) {
        const auto& info = src.info;
        if (!info.vertex_count || !info.index_count) return false;
        dst.vert_count = info.vertex_count;
        dst.clip_count = info.clip_count;
        dst.bone_count = info.bone_count;
        dst.initial_clip = src.initial_clip;
        dst.cur_skin_mats = src.skin_mats;
        dst.cur_model_mats = src.model_mats;
        dst.slot_bones_dirty = {false, false, false};

        const VkDeviceSize vb_sz = static_cast<VkDeviceSize>(info.vertex_count) * sizeof(OntosVertex);
        const VkDeviceSize ib_sz = static_cast<VkDeviceSize>(info.index_count) * sizeof(uint32_t);
        const VkDeviceSize raw_bone_sz = std::max<VkDeviceSize>(64, src.skin_mats.size() * sizeof(float));
        dst.bone_stride = (raw_bone_sz + 255u) & ~static_cast<VkDeviceSize>(255u);
        const VkDeviceSize bone_ring_sz = dst.bone_stride * kUboSlots;

        if (dev.create_buffer(vb_sz, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, nxrt::gfx::MemoryUse::Upload, &dst.vbo, "studio_vb") != VK_SUCCESS)
            return false;
        std::memcpy(dst.vbo.mapped, info.vertices, vb_sz);
        dev.flush_buffer(dst.vbo);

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

        // Materials & per-material descriptor sets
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
                mm.alpha_test_ref = sm.alpha_test_ref;
                mm.has_alpha_test = sm.has_alpha_test != 0;
                mm.alpha_blend = sm.alpha_blend;
                mm.double_sided = sm.double_sided != 0;
                mm.is_outline = sm.is_outline != 0;
                if (sm.albedo_tex >= 0 && static_cast<uint32_t>(sm.albedo_tex) < dst.textures.size() &&
                    dst.textures[sm.albedo_tex]) {
                    alb_v = dst.textures[sm.albedo_tex].view;
                }
                if (sm.normal_tex >= 0 && static_cast<uint32_t>(sm.normal_tex) < dst.textures.size() &&
                    dst.textures[sm.normal_tex]) {
                    nrm_v = dst.textures[sm.normal_tex].view;
                    mm.has_normal = true;
                }
            }

            VkDescriptorBufferInfo ubo_bi = {ubo_buf_.buffer, 0, sizeof(StudioUbo)};
            VkDescriptorBufferInfo ssbo_bi = {dst.bone_ssbo.buffer, 0, dst.bone_stride};
            VkDescriptorImageInfo alb_ii = {mat_sampler, alb_v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo nrm_ii = {mat_sampler, nrm_v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet writes[4] = {};
            writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, nullptr, &ubo_bi, nullptr};
            writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, nullptr, &ssbo_bi, nullptr};
            writes[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &alb_ii, nullptr, nullptr};
            writes[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dst.mat_sets[i], 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &nrm_ii, nullptr, nullptr};
            vkUpdateDescriptorSets(dev.device(), 4, writes, 0, nullptr);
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
        VkDeviceSize off = 0;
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
            pc.base_color[3] = portrait_mode ? 1.f : 0.f;
            vkCmdPushConstants(cb, pipe_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(pc), &pc);
            vkCmdDrawIndexed(cb, sm.index_count, 1, sm.index_offset, static_cast<int32_t>(sm.vertex_offset), 0);
        }
    }

    void write_camera_ubo(nxrt::gfx::Device& dev, uint32_t ubo_slot, Vec3 target, float yaw, float pitch, float dist, float aspect) {
        const float cp = std::cos(pitch), sp = std::sin(pitch);
        const float cy = std::cos(yaw), sy = std::sin(yaw);
        const Vec3 eye = {
            target.x + dist * cp * sy,
            target.y + dist * sp,
            target.z + dist * cp * cy,
        };
        const Mat4 view = mat4_look_at(eye, target, {0.f, 1.f, 0.f});
        const Mat4 proj = mat4_perspective_vk(38.0f * kPi / 180.0f, aspect, std::max(0.02f, dist * 0.02f), std::max(50.f, dist * 20.f));
        const Mat4 vp = mat4_mul(proj, view);

        // Camera-anchored 3-point studio lighting so rotating the model keeps crisp form & rim light.
        const Vec3 fwd = norm3(target - eye);
        const Vec3 right = norm3(cross3(fwd, {0.f, 1.f, 0.f}));
        const Vec3 up = cross3(right, fwd);
        const Vec3 key_l = norm3((right * 0.65f) + (up * 0.72f) - (fwd * 0.75f));
        const Vec3 fill_l = norm3((right * -0.80f) + (up * 0.15f) - (fwd * 0.45f));
        const Vec3 rim_l = norm3((right * -0.35f) + (up * 0.65f) + (fwd * 0.85f));

        StudioUbo ubo{};
        std::memcpy(ubo.view_proj, vp.data(), 64);
        ubo.cam_pos[0] = eye.x; ubo.cam_pos[1] = eye.y; ubo.cam_pos[2] = eye.z; ubo.cam_pos[3] = 1.f;
        ubo.key_dir[0] = key_l.x; ubo.key_dir[1] = key_l.y; ubo.key_dir[2] = key_l.z; ubo.key_dir[3] = 0.88f;
        ubo.fill_dir[0] = fill_l.x; ubo.fill_dir[1] = fill_l.y; ubo.fill_dir[2] = fill_l.z; ubo.fill_dir[3] = 0.34f;
        ubo.rim_dir[0] = rim_l.x; ubo.rim_dir[1] = rim_l.y; ubo.rim_dir[2] = rim_l.z; ubo.rim_dir[3] = 0.38f;
        std::memcpy(static_cast<uint8_t*>(ubo_buf_.mapped) + static_cast<size_t>(ubo_slot) * kUboStride,
                    &ubo, sizeof(ubo));
        dev.flush_buffer(ubo_buf_);
    }

    void capture_portrait_once(nxrt::gfx::Device& dev, GpuBundle& b) {
        if (!port_color_ || !port_depth_ || !port_readback_ || b.portrait_captured) return;
        b.portrait_captured = true;

        // Skip capture if portrait already exists in cache or on disk.
        {
            std::lock_guard<std::mutex> plk(portrait_mu_);
            auto& pe = portraits_[b.key];
            if (pe.tex_handle || pe.pending_upload) return;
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
            draw_gpu_part(cb, b.main_part, mat4_identity(), kUboSlots * kUboStride, 0, true, 0);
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
        // Composite over the codex341 radial teal card backdrop (#6d8e8f -> #1e333d).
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

    void on_pre_canvas_render(nxrt::gfx::Device& dev, VkCommandBuffer cb, uint32_t slot) {
        // Guardrail #1: zero GPU / CPU work when Quick Hub / Codex is not active!
        if (!active_.load(std::memory_order_acquire)) return;

        if (!gpu_ready_) {
            if (!init_gpu(dev)) return;
        }

        // Pull any freshly decoded model (priority 1: viewport; priority 2: 1 background portrait bake per frame).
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
                if (it != portraits_.end() && (it->second.tex_handle || it->second.pending_upload)) skip = true;
            }
            if (!skip && ready_portrait->ok && ready_portrait->main_part) {
                GpuBundle tmp{};
                tmp.key = ready_portrait->key;
                tmp.bounds_min = ready_portrait->bounds_min;
                tmp.bounds_max = ready_portrait->bounds_max;
                tmp.head_pos = ready_portrait->head_pos;
                tmp.has_head = ready_portrait->has_head;
                if (upload_gpu_part(dev, *ready_portrait->main_part, tmp.main_part, false)) {
                    capture_portrait_once(dev, tmp);
                } else {
                    std::lock_guard<std::mutex> plk(portrait_mu_);
                    portraits_[ready_portrait->key].bake_failed = true;
                }
                // capture_portrait_once uses submit_once (synchronous on queue), so temp GPU resources are safe to free immediately.
                destroy_gpu_part(dev, tmp.main_part);
            }
        }
        if (ready) {
            if (!ready->ok || !ready->main_part) {
                std::lock_guard<std::mutex> lk(mu_);
                loading_ = false;
                failed_ = true;
            } else {
                // LRU eviction if resident cache exceeds limit (<= 4 models).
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
                    if (oldest->second->has_attach) destroy_gpu_part(dev, oldest->second->attach_part);
                    gpu_cache_.erase(oldest);
                }

                auto gb = std::make_unique<GpuBundle>();
                gb->key = ready->key;
                gb->last_use = ++lru_clock_;
                gb->bounds_min = ready->bounds_min;
                gb->bounds_max = ready->bounds_max;
                gb->head_pos = ready->head_pos;
                gb->has_head = ready->has_head;
                gb->attach_xform = ready->attach_xform;
                gb->attach_bone_idx = ready->attach_bone_idx;
                bool ok = upload_gpu_part(dev, *ready->main_part, gb->main_part, true);
                if (ok && ready->attach_part) {
                    gb->has_attach = upload_gpu_part(dev, *ready->attach_part, gb->attach_part, true);
                }
                if (ok) {
                    classify_bundle_clips(*gb);
                    capture_portrait_once(dev, *gb);
                    std::lock_guard<std::mutex> lk(mu_);
                    const std::string key = gb->key;
                    GpuBundle* ptr = gb.get();
                    gpu_cache_[key] = std::move(gb);
                    active_gpu_key_ = key;
                    loading_ = false;
                    failed_ = false;
                    apply_default_camera_locked(*ptr, CameraPreset::Full);
                    dirty_.store(true, std::memory_order_release);
                    NXLOG_I(kTag, "uploaded GPU model '%s' (verts=%u, texs=%zu, attach=%d)",
                            key.c_str(), ptr->main_part.vert_count, ptr->main_part.textures.size(),
                            int(ptr->has_attach));
                } else {
                    destroy_gpu_part(dev, gb->main_part);
                    if (gb->has_attach) destroy_gpu_part(dev, gb->attach_part);
                    std::lock_guard<std::mutex> lk(mu_);
                    loading_ = false;
                    failed_ = true;
                }
            }
        }

        // Guardrail #2: dirty-flag skip — 0.00 ms GPU cost when static!
        if (!dirty_.exchange(false, std::memory_order_acq_rel)) return;

        Vec3 target{};
        float yaw = 0.f, pitch = 0.f, dist = 3.f;
        GpuBundle* active = nullptr;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = gpu_cache_.find(active_gpu_key_);
            if (it != gpu_cache_.end()) {
                active = it->second.get();
                active->last_use = ++lru_clock_;
                target = cam_target_;
                yaw = cam_yaw_;
                pitch = cam_pitch_;
                dist = cam_dist_;
            }
        }

        const uint32_t ubo_slot = slot % kUboSlots;
        const uint32_t ubo_off = ubo_slot * kUboStride;
        Mat4 attach_xform = mat4_identity();
        if (active) {
            std::lock_guard<std::mutex> lk(mu_);
            attach_xform = active->attach_xform;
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
            sync_bones(active->main_part);
            if (active->has_attach) sync_bones(active->attach_part);
            write_camera_ubo(dev, ubo_slot, target, yaw, pitch, dist,
                             static_cast<float>(kViewportW) / static_cast<float>(kViewportH));
        }

        // Record offscreen 3D render pass into current frame's command buffer (zero extra submit!).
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
        ca.imageView = rt_color_.view;
        ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        ca.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};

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

        if (active) {
            // Pass 1: Opaque + Alpha-Test geometry
            draw_gpu_part(cb, active->main_part, mat4_identity(), ubo_off, ubo_slot, false, 0);
            if (active->has_attach) {
                draw_gpu_part(cb, active->attach_part, attach_xform, ubo_off, ubo_slot, false, 0);
            }
            // Pass 2: Standard translucent geometry
            draw_gpu_part(cb, active->main_part, mat4_identity(), ubo_off, ubo_slot, false, 1);
            if (active->has_attach) {
                draw_gpu_part(cb, active->attach_part, attach_xform, ubo_off, ubo_slot, false, 1);
            }
            // Pass 3: Additive VFX / aura geometry (e.g. Aegis Sword flames)
            draw_gpu_part(cb, active->main_part, mat4_identity(), ubo_off, ubo_slot, false, 2);
            if (active->has_attach) {
                draw_gpu_part(cb, active->attach_part, attach_xform, ubo_off, ubo_slot, false, 2);
            }
        }
        vkCmdEndRendering(cb);

        img_barrier(cb, rt_color_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        rt_in_read_layout_ = true;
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
    Vec3 cam_target_{};
    float cam_yaw_ = -0.45f;
    float cam_pitch_ = 0.14f;
    float cam_dist_ = 3.0f;
    float cam_min_dist_ = 0.3f;
    float cam_max_dist_ = 20.f;

    // GPU objects (owned on render thread)
    nxrt::gfx::Device* dev_ = nullptr;
    bool gpu_ready_ = false;
    bool rt_in_read_layout_ = false;
    VkSampler sampler_ = VK_NULL_HANDLE;
    std::array<VkSampler, 9> samplers_{};
    VkDescriptorSetLayout ds_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipe_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    VkPipeline pipe_opaque_cull_ = VK_NULL_HANDLE;
    VkPipeline pipe_opaque_nocull_ = VK_NULL_HANDLE;
    VkPipeline pipe_blend_nocull_ = VK_NULL_HANDLE;
    VkPipeline pipe_add_nocull_ = VK_NULL_HANDLE;
    VkPipeline pipe_port_cull_ = VK_NULL_HANDLE;
    VkPipeline pipe_port_nocull_ = VK_NULL_HANDLE;
    nxrt::gfx::Buffer ubo_buf_;
    nxrt::gfx::Image dummy_white_;
    nxrt::gfx::Image dummy_normal_;
    nxrt::gfx::Image rt_color_;
    nxrt::gfx::Image rt_depth_;
    uint64_t rt_hud_handle_ = 0;

    nxrt::gfx::Image port_color_;
    nxrt::gfx::Image port_depth_;
    nxrt::gfx::Buffer port_readback_;

    uint64_t lru_clock_ = 0;
    std::unordered_map<std::string, std::unique_ptr<GpuBundle>> gpu_cache_;

    std::mutex portrait_mu_;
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
void set_camera_preset(CameraPreset preset) { studio().set_camera_preset(preset); }
void reset_camera() { studio().reset_camera(); }
void orbit(float dyaw_rad, float dpitch_rad) { studio().orbit(dyaw_rad, dpitch_rad); }
void zoom(float wheel_steps) { studio().zoom(wheel_steps); }
void toggle_anim_playing() { studio().toggle_anim_playing(); }
void set_anim_playing(bool playing) { studio().set_anim_playing(playing); }
void step_anim(int frames) { studio().step_anim(frames); }
void cycle_clip(int delta) { studio().cycle_clip(delta); }
void select_anim_category(AnimCategory cat) { studio().select_anim_category(cat); }
ViewportStatus status() { return studio().status(); }
uint64_t portrait_texture(const std::string& key) { return studio().portrait_texture(key); }
void preload_portrait(const std::string& key) { studio().preload_portrait(key); }
void queue_portrait_bake(const ModelRequest& req) { studio().queue_portrait_bake(req); }
void pump_portraits() { studio().pump_portraits(); }

std::string make_key(const std::string& model_path, const std::string& attach_model_path) {
    return attach_model_path.empty() ? model_path : (model_path + "+" + attach_model_path);
}

}  // namespace xc2::studio
