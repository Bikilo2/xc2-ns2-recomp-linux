// SPDX-License-Identifier: GPL-3.0-or-later
// Phase 1 PBR & screen-space lighting pass: G-Buffer capture, depth linearization,
// half-res XeGTAO, half-res screen-space contact shadows, and bilateral composite.
#include "extras/pbr_lighting.h"
#include "extras/pbr_world_profile.h"
#include "live_snapshot.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/extras.h"
#include "nxrt/gfx.h"
#include "nxrt/log.h"
#include "vk_gauges.h"

namespace nxrt::extras {
namespace {

constexpr const char* kTag = "pbr";

// The official XC2 toon gradient LUTs the game module hands over (nxrt::extras::pbr_set_toon_grad_tables): four
// 512x256 RGBA8 ramps stacked in one storage buffer, day/night and DLC day/night.
constexpr uint32_t kToonGradWidth = 512;
constexpr uint32_t kToonGradHeight = 256;
constexpr uint32_t kToonGradTableBytes = kToonGradWidth * kToonGradHeight * 4u;

#include "extras/pbr_shaders.inc"

// ---- 4x4 column-major matrix helpers ----------------------------------------------------------------------------------------------
struct M4 {
    double m[16] = {};
    double& at(int r, int c) { return m[c * 4 + r]; }
    double at(int r, int c) const { return m[c * 4 + r]; }
};

M4 mul(const M4& a, const M4& b) {
    M4 o;
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            double s = 0;
            for (int k = 0; k < 4; ++k) s += a.at(r, k) * b.at(k, c);
            o.at(r, c) = s;
        }
    return o;
}

bool inverse(const M4& in, M4& out) {
    double a[4][8];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            a[r][c] = in.at(r, c);
            a[r][c + 4] = r == c ? 1.0 : 0.0;
        }
    for (int c = 0; c < 4; ++c) {
        int p = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
        if (std::fabs(a[p][c]) < 1e-300) return false;
        if (p != c)
            for (int k = 0; k < 8; ++k) std::swap(a[p][k], a[c][k]);
        const double d = a[c][c];
        for (int k = 0; k < 8; ++k) a[c][k] /= d;
        for (int r = 0; r < 4; ++r) {
            if (r == c) continue;
            const double f = a[r][c];
            if (f != 0.0)
                for (int k = 0; k < 8; ++k) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) out.at(r, c) = a[r][c + 4];
    return true;
}

struct CameraInfo {
    bool valid = false;
    M4 view;
    double p00 = 1.35, p11 = 2.4;
    double p22 = 0.0, p23 = 0.0, p32 = -1.0, zsgn = -1.0;
    double jit_x = 0.0, jit_y = 0.0;
};

bool extract_camera(const M4& v, const M4& vp, CameraInfo& cam) {
    for (double x : v.m)
        if (!std::isfinite(x)) return false;
    for (double x : vp.m)
        if (!std::isfinite(x)) return false;
    if (std::fabs(v.at(3, 0)) > 1e-3 || std::fabs(v.at(3, 1)) > 1e-3 ||
        std::fabs(v.at(3, 2)) > 1e-3 || std::fabs(v.at(3, 3) - 1.0) > 1e-3) {
        return false;
    }
    for (int r = 0; r < 3; ++r) {
        double len = 0;
        for (int c = 0; c < 3; ++c) len += v.at(r, c) * v.at(r, c);
        if (std::fabs(len - 1.0) > 0.05) return false;
    }
    M4 vinv;
    if (!inverse(v, vinv)) return false;
    const M4 p = mul(vp, vinv);
    if (std::fabs(std::fabs(p.at(3, 2)) - 1.0) > 0.05 ||
        std::fabs(p.at(0, 0)) < 0.05 || std::fabs(p.at(1, 1)) < 0.05) {
        return false;
    }
    cam.valid = true;
    cam.view = v;
    cam.p00 = std::fabs(p.at(0, 0));
    cam.p11 = std::fabs(p.at(1, 1));
    cam.p32 = p.at(3, 2);
    cam.zsgn = cam.p32 > 0.0 ? 1.0 : -1.0;
    cam.p22 = p.at(2, 2);
    cam.p23 = p.at(2, 3);
    cam.jit_x = p.at(0, 2) / cam.p32;
    cam.jit_y = p.at(1, 2) / cam.p32;
    return true;
}

// ---- Push constant structs (all <= 112 bytes) --------------------------------------------------------------------------------------
struct DepthLinPush {
    float inv_size[4];
    float proj_zw[4];
    float zmap[4];
    float fallback_nf[4];
};
static_assert(sizeof(DepthLinPush) == 64);

struct PrepHalfPush {
    float dims[4];
    float params[4];
    float proj_xy[4];
    float inv_v_row1[4];
};
static_assert(sizeof(PrepHalfPush) == 64);

struct SkyProbePush {
    float dims[4];
    float proj_xy[4];
    float inv_v_row0[4];
    float inv_v_row1[4];
    float inv_v_row2[4];
    float params[4];
    float inv_v_trans[4];
    float late_depth[4];
};
static_assert(sizeof(SkyProbePush) == 128);

struct SsgiPrefilterPush {
    float dims[4];
    float params[4];
};
static_assert(sizeof(SsgiPrefilterPush) == 32);

struct SsgiPush {
    float dims[4];
    float proj_xy[4];
    float params0[4];
    float params1[4];
};
static_assert(sizeof(SsgiPush) == 64);

struct ContactShadowsPush {
    float dims[4];
    float proj_xy[4];
    float light_dir_vs[4];
    float v_row0[4];
    float v_row1[4];
    float v_row2[4];
    float params[4];
};
static_assert(sizeof(ContactShadowsPush) == 112);

struct SsrPush {
    float dims[4];
    float proj_xy[4];
    float params0[4];
    float params1[4];
};
static_assert(sizeof(SsrPush) == 64);

struct ProbePush {
    float uv_dims[4];     // x: u, y: v, z: gbuf_w, w: gbuf_h
    float scene_info[4];  // x: scene_w, y: scene_h, z: flip_nom_y, w: 0
};
static_assert(sizeof(ProbePush) == 32);

struct TemporalPush {
    float dims[4];
    float curr_proj_xy[4];
    float prev_proj_xy[4];
    float c2p_row0[4];
    float c2p_row1[4];
    float c2p_row2[4];
    float params[4];
};
static_assert(sizeof(TemporalPush) == 112);

struct ShadowFilterUbo {
    float dims[4];
    float proj_xy[4];
    float csm_m0[16];
    float csm_m1[16];
    float csm_m2[16];
    float csm_dist[4];
    float csm_bias[4];
    float csm_zdepth[4];
    float csm_uv_scale[4];
    float csm_texel[4];
    float filter_params[4];
    float pcss_params[4];
    float shadow_tone[4];
};
static_assert(sizeof(ShadowFilterUbo) == 352);

struct CsmCopyPush {
    float dims[4];
};
static_assert(sizeof(CsmCopyPush) == 16);

struct FroxelPush {
    float c2p_row0[4];
    float c2p_row1[4];
    float c2p_row2[4];
    float prev_proj_xy[4];
    float vol_params[4];
    float vol_misc[4];
    float grid_dims[4];
};
static_assert(sizeof(FroxelPush) == 112);

struct FroxelIntPush {
    float params[4];
    float params2[4];
};
static_assert(sizeof(FroxelIntPush) == 32);

struct BloomPush {
    float dims[4];
    float params[4];
};
static_assert(sizeof(BloomPush) == 32);

struct BloomApplyPush {
    float dims[4];
    float params[4];
    float tm[4];
};
static_assert(sizeof(BloomApplyPush) == 48);

struct DofPush {
    float dims[4];
    float coc[4];
    float params[4];
};
static_assert(sizeof(DofPush) == 48);

struct WaterfallPush {
    float dims[4];
    float params0[4];
    float sun_col_w[4];
    float sky_col_in[4];
};
static_assert(sizeof(WaterfallPush) == 64);

struct BloomDownPush {
    float dims[4];
    float params[4];
    float extra[4];
};
static_assert(sizeof(BloomDownPush) == 48);

struct StatsPush {
    float dims[4];
    uint32_t flags[4];
};
static_assert(sizeof(StatsPush) == 32);

struct PbrThreeRateRaw {
    uint32_t u[512];
    uint32_t flags_hist[256];
    uint32_t trow_hist[256];
};
static_assert(sizeof(PbrThreeRateRaw) == 4096);

struct CompUbo {
    float dims[4];
    float proj_xy[4];
    float inv_v_row0[4];
    float inv_v_row1[4];
    float inv_v_row2[4];
    float inv_v_trans[4];
    float manual_sun_ws[4];
    float engine_sun_dir[4];
    float engine_sun_col[4];
    float engine_amb_col[4];
    float engine_char_dir[4];
    float pt_pos_rad[8][4];
    float pt_col_int[8][4];
    float cfg0[4];
    float cfg1[4];
    float cfg2[4];
    float cfg3[4];
    float cfg4[4];
    float cfg5[4];
    float cfg6[4];
    float cfg7[4];
    float cfg8[4];
    float cfg9[4];
    float cfg10[4];
    float cfg11[4];
    float csm_m0[16];
    float csm_m1[16];
    float csm_m2[16];
    float csm_dist[4];
    float csm_bias[4];
    float toon_cfg[4];      // x: official toon ramp enabled, y: strength, z: DLC table, w: day-weight override (-1 = auto)
    float eye_cfg2[4];      // x: environment colour, y: iris refraction/limbal depth, z: lid + sclera warmth
    float late_depth[4];
    float eye_cfg3[4];      // x: sky reflection on top of the environment colour
    // ---- Gen-2 Material Remap & Unified Lighting (M0/M1/M2) ----
    float gen2_mat_cfg[4];
    float gen2_rule_match[8][4];
    float gen2_rule_gate[8][4];
    float gen2_rule_adj[8][4];
    float gen2_rule_ext[8][4];
    float gen2_light_cfg0[4];
    float gen2_light_cfg1[4];  // x: night_ambient_floor, y: indoor_outdoor_blend, z: cloud_sea_shore_fog, w: 0
    // ---- Gen-2 M3 Stylized Character Sub-Material & Shading ----
    float gen2_char_cfg0[4];
    float gen2_char_cfg1[4];
    float gen2_char_cfg2[4];
    float gen2_char_cfg3[4];
    // ---- Gen-2 M4 World Atmosphere & Environmental Response ----
    float gen2_world_cfg0[4];  // x: enabled, y: eff_wetness, z: rain_roughness_drop, w: rain_albedo_darken
    float gen2_world_cfg1[4];  // x: rain_puddle_strength, y: aerial_strength, z: aerial_start_dist, w: aerial_height_falloff
    float gen2_world_cfg2[4];  // x: foliage_translucency, y: foliage_softness, z: water_crystal_boost, w: cloud_sea_relief
    float gen2_world_cfg3[4];  // x: cloud_sea_transmittance, y: rock_triplanar_strength, z: rock_slope_detail, w: foliage_depth_detail
    // ---- R3-A Next-Gen Deferred Water (authoritative G-Buffer (flags & 0x0Fu) == 9u) ----
    float gen2_water_cfg0[4];  // x: enabled, y: refl_strength, z: glint_strength, w: clarity_sss
};
static_assert(sizeof(CompUbo) == 1616);

struct DeferredUbo {
    float c3[29 * 4];
    float dims[4];
    float params[4];
    uint32_t flags[4];
};
static_assert(sizeof(DeferredUbo) == 512);

// ---- Vulkan resource management ----------------------------------------------------------------------------------------------------
struct TrackedTex {
    gfx::Image img;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    void destroy(gfx::Device& dev) {
        if (img) dev.destroy_image(img);
        img = gfx::Image{};
        layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
};

struct ProbeJob {
    bool active = false;
    uint32_t req_id = 0;
    float qx = 0.0f;
    float qy = 0.0f;
    float px = -1.0f;
    float py = -1.0f;
    float u = 0.0f;
    float v = 0.0f;
    float sw = 1.0f;
    float sh = 1.0f;
};

struct TargetEntry {
    uint32_t w = 0, h = 0;
    VkFormat col_fmt = VK_FORMAT_UNDEFINED;
    VkFormat etc_fmt = VK_FORMAT_UNDEFINED;
    VkFormat nom_fmt = VK_FORMAT_UNDEFINED;
    TrackedTex gbuf_col, gbuf_etc, gbuf_nom, gbuf_vel, gbuf_sem;
    bool gbuf_vel_valid = false;
    bool gbuf_sem_valid = false;
    float depth_transform[4] = {};
    TrackedTex lin_depth, shadow_raw, shadow_raw_full, shadow_mask, shadow_mask_raw;
    bool shadow_mask_valid = false;
    TrackedTex csm_depth[3];
    bool csm_valid = false;
    uint32_t csm_res = 0;
    static constexpr uint32_t kSsgiMips = 3;
    TrackedTex radiance_half, lin_depth_half[2];
    TrackedTex ssgi_depth_mip[kSsgiMips], ssgi_rad_mip[kSsgiMips];
    uint32_t ssgi_mip_w[kSsgiMips] = {}, ssgi_mip_h[kSsgiMips] = {};
    TrackedTex sky_probe[2];
    TrackedTex gi_raw, ssr_raw;
    TrackedTex gi_hist[2], ssr_hist[2];
    TrackedTex froxel_raw[2], froxel_acc;
    bool hist_valid = false;
    bool froxel_hist_valid = false;
    uint32_t hist_idx = 0;
    // Stage 1 (#2409 post-deferred) -> Stage 2 (#3275 pre-ToneMap) per-frame handoff
    bool surface_done = false;
    uint64_t surface_capture_gen = 0;
    uint32_t surface_curr_idx = 0;
    uint32_t surface_dslot = 0;
    bool surface_takeover_active = false;
    bool surface_cs_full = false;
    bool surface_reset_history = true;
    M4 surface_c2p;
    float surface_prev_mul_x = 1.0f;
    float surface_prev_mul_y = 1.0f;
    ProbeJob surface_probe_job;
    // Material flags histogram: gbuf_etc is copied into this host-visible buffer and read back a few frames later.
    gfx::Buffer etc_readback;
    uint32_t etc_readback_w = 0, etc_readback_h = 0;
    PendingReadback histogram;
    uint32_t last_mat_version = 0;
    CameraInfo prev_cam;
    uint64_t last_used = 0;

    void destroy(gfx::Device& dev) {
        gbuf_col.destroy(dev);
        gbuf_etc.destroy(dev);
        gbuf_nom.destroy(dev);
        gbuf_vel.destroy(dev);
        gbuf_vel_valid = false;
        gbuf_sem.destroy(dev);
        gbuf_sem_valid = false;
        lin_depth.destroy(dev);
        shadow_raw.destroy(dev);
        shadow_raw_full.destroy(dev);
        shadow_mask.destroy(dev);
        shadow_mask_raw.destroy(dev);
        shadow_mask_valid = false;
        for (auto& ct : csm_depth) ct.destroy(dev);
        csm_valid = false;
        csm_res = 0;
        radiance_half.destroy(dev);
        lin_depth_half[0].destroy(dev);
        lin_depth_half[1].destroy(dev);
        for (uint32_t m = 0; m < kSsgiMips; ++m) {
            ssgi_depth_mip[m].destroy(dev);
            ssgi_rad_mip[m].destroy(dev);
            ssgi_mip_w[m] = ssgi_mip_h[m] = 0;
        }
        sky_probe[0].destroy(dev);
        sky_probe[1].destroy(dev);
        gi_raw.destroy(dev);
        ssr_raw.destroy(dev);
        gi_hist[0].destroy(dev);
        gi_hist[1].destroy(dev);
        ssr_hist[0].destroy(dev);
        ssr_hist[1].destroy(dev);
        froxel_raw[0].destroy(dev);
        froxel_raw[1].destroy(dev);
        froxel_acc.destroy(dev);
        hist_valid = false;
        froxel_hist_valid = false;
        hist_idx = 0;
        surface_done = false;
        surface_capture_gen = 0;
        surface_dslot = 0;
        surface_takeover_active = false;
        surface_probe_job = {};
        if (etc_readback) {
            dev.destroy_buffer(etc_readback);
            etc_readback = gfx::Buffer{};
        }
        etc_readback_w = etc_readback_h = 0;
        histogram = {};
        last_mat_version = 0;
    }
};

struct OutEntry {
    uint32_t w = 0, h = 0;
    TrackedTex out_color;
    TrackedTex orig_hdr;       // Pre-translucency native HDR RT0 snapshot captured at #2409 before Stage 1 writeback
    TrackedTex out_emissive;   // Stage 2B Phase B3/B4: dedicated emissive output (blitted back to native RT1 t423)
    bool emissive_written = false;
    // Lazily allocated 7-mip energy-conserving Soft Bloom chain (zero VRAM when soft bloom is off)
    static constexpr uint32_t kBloomMips = 7;
    TrackedTex bloom_down[kBloomMips];
    TrackedTex bloom_up[kBloomMips - 1];
    TrackedTex bloom_out;
    TrackedTex dof_out;        // R2-B: lazily allocated full-res foreground-safe DoF output (RGBA16F)
    TrackedTex water_pre;      // R3-B: lazily allocated pre-waterfall HDR snapshot (RGBA16F)
    TrackedTex water_post;     // R3-B: lazily allocated post-waterfall HDR snapshot (RGBA16F)
    TrackedTex water_out;      // R3-B: lazily allocated enhanced waterfall output (RGBA16F)
    uint32_t bloom_w[kBloomMips] = {};
    uint32_t bloom_h[kBloomMips] = {};
    bool bloom_ready = false;
    uint64_t last_used = 0;

    void destroy(gfx::Device& dev) {
        out_color.destroy(dev);
        orig_hdr.destroy(dev);
        out_emissive.destroy(dev);
        emissive_written = false;
        for (auto& t : bloom_down) t.destroy(dev);
        for (auto& t : bloom_up) t.destroy(dev);
        bloom_out.destroy(dev);
        dof_out.destroy(dev);
        water_pre.destroy(dev);
        water_post.destroy(dev);
        water_out.destroy(dev);
        bloom_ready = false;
    }
};

struct PipeObj {
    VkDescriptorSetLayout sl = VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    static constexpr uint32_t kRing = 16;
    VkDescriptorSet sets[kRing] = {};
    uint32_t next = 0;
};

struct State {
    std::mutex cam_mu;
    CameraInfo direct_cam;
    CameraInfo ubo_cam;
    uint64_t frame_counter = 0;

    std::mutex light_mu;
    PbrLightSnapshot light_snap;

    std::mutex csm_mu;
    PbrCsmSnapshot csm_snap;

    std::mutex diag_mu;
    PbrDiagSnapshot diag;
    PbrLookDevLive last_cfg_written;
    PbrDebugLive last_dbg_written;
    bool has_written_cfg = false;
    std::chrono::steady_clock::time_point last_diag_write{};
    std::chrono::steady_clock::time_point last_flags_hist_req{};
    bool has_flags_hist_req = false;
    // 256x256 joint (flags byte, toon row) counts, render thread only; published as the 64 largest pairs.
    std::vector<uint32_t> etc_joint;

    gfx::Device* dev = nullptr;
    bool init_tried = false, init_ok = false;
    VkSampler nearest = VK_NULL_HANDLE;
    VkSampler linear = VK_NULL_HANDLE;
    VkSampler repeat_linear = VK_NULL_HANDLE;
    TrackedTex cloud_vol_3d;
    gfx::Buffer cloud_vol_3d_staging;
    bool cloud_vol_3d_uploaded = false;
    TrackedTex dummy_white_2d;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    PipeObj p_lin, p_prep, p_sky, p_ssgi, p_ssgi_r5, p_cs, p_ssr, p_temp, p_shadow_filter, p_csm_copy, p_froxel_inject, p_froxel_integrate, p_comp, p_deferred, p_probe, p_stats;
    PipeObj p_ssgi_prefilter[TargetEntry::kSsgiMips];
    PipeObj p_bloom_down[OutEntry::kBloomMips];
    PipeObj p_bloom_up[OutEntry::kBloomMips - 1];
    PipeObj p_bloom_apply;
    PipeObj p_dof_gather;
    PipeObj p_waterfall_enhance;
    gfx::Buffer comp_ubos[PipeObj::kRing] = {};
    gfx::Buffer shadow_ubos[PipeObj::kRing] = {};
    gfx::Buffer deferred_ubos[PipeObj::kRing] = {};
    gfx::Buffer cluster_ssbos[PipeObj::kRing] = {};
    gfx::Buffer sub_cluster_ssbos[PipeObj::kRing] = {};

    // Render-thread frame-exact CSM 0..2 matrices & shadow tone read directly from SunShadowMask draw UBO3 (fp_c3).
    struct RtCsmFrame {
        bool valid = false;
        bool has_tone = false;
        uint64_t capture_gen = 0;
        float mat[3][16] = {};
        float tone_contrast = 1.0f;
        float tone_floor = 0.0f;
    } rt_csm;

    // Read-only G-Buffer pixel probe (lazily allocated only when clicked; zero overhead when unused).
    gfx::Buffer probe_buf;
    uint64_t capture_gen = 0;
    std::mutex probe_mu;
    bool probe_has_req = false;
    uint32_t probe_next_id = 0;
    uint32_t probe_req_id = 0;
    float probe_req_qx = 0.5f, probe_req_qy = 0.5f;
    PendingReadback probe_inflight;
    uint32_t probe_inflight_id = 0;
    uint64_t probe_inflight_cap_gen = 0;
    uint32_t probe_inflight_sw = 0, probe_inflight_sh = 0;
    uint32_t probe_inflight_gw = 0, probe_inflight_gh = 0;
    float probe_inflight_qx = 0.0f, probe_inflight_qy = 0.0f;
    PbrProbeResult probe_res;

    // §1122 On-demand Three-Rate Fullscreen Statistics Probe (lazily allocated on first trigger; 0 GPU work when idle).
    gfx::Buffer stats_gpu_buf;
    gfx::Buffer stats_rb_buf;
    std::mutex stats_mu;
    bool stats_has_req = false;
    uint32_t stats_next_id = 0;
    uint32_t stats_req_id = 0;
    char stats_req_tag[64] = {};
    int stats_env_mode = 0;  // 0=off, 1=one-shot after eval_frames>=90, >1=periodic every N seconds
    bool stats_env_fired = false;
    std::chrono::steady_clock::time_point stats_last_auto{};
    PendingReadback stats_inflight;
    uint32_t stats_inflight_id = 0;
    uint32_t stats_inflight_sw = 0, stats_inflight_sh = 0;
    bool stats_inflight_s1 = false;
    bool stats_inflight_takeover = false;
    bool stats_inflight_live_rt1 = false;
    char stats_inflight_tag[64] = {};
    PbrThreeRateResult stats_res;

    // Official toon gradient LUTs (game module -> extras.h): the upload waits for the tables, then happens once.
    std::mutex toon_grad_mu;
    ToonGradTables toon_grad_in;
    bool toon_grad_has = false;
    gfx::Buffer toon_grad_buf;
    bool toon_grad_uploaded = false;   // an upload was attempted (valid or refused)
    bool toon_grad_valid = false;      // the composite may sample the tables

    static constexpr size_t kMaxEntries = 4;
    std::vector<TargetEntry> entries;
    std::vector<OutEntry> out_entries;
    TargetEntry* last_captured = nullptr;
    uint32_t last_w = 0, last_h = 0;
};

State& st() {
    static State s;
    return s;
}

std::string diag_json_path() {
    const std::string save_dir = config_get_str("fs", "save_dir", "");
    if (!save_dir.empty()) {
        std::error_code ec;
        std::filesystem::path p(save_dir);
        std::filesystem::path parent = p.parent_path();
        if (!parent.empty() && std::filesystem::exists(parent, ec)) {
            return (parent / "pbr_diag.json").string();
        }
    }
    return "pbr_diag.json";
}

void maybe_write_diag_json(bool force = false) {
    State& s = st();
    const PbrLookDevLive cfg = pbr_lookdev_live();
    const PbrDebugLive dbg = pbr_debug_live();
    const auto now = std::chrono::steady_clock::now();

    PbrDiagSnapshot snap;
    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        const bool cfg_changed = !s.has_written_cfg ||
                                 std::memcmp(&cfg, &s.last_cfg_written, sizeof cfg) != 0 ||
                                 std::memcmp(&dbg, &s.last_dbg_written, sizeof dbg) != 0;
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - s.last_diag_write).count();
        if (!force && !(cfg_changed && elapsed_ms >= 100) && elapsed_ms < 1000) return;
        s.last_diag_write = now;
        s.last_cfg_written = cfg;
        s.last_dbg_written = dbg;
        s.has_written_cfg = true;
        snap = s.diag;
    }

    static const std::string path = diag_json_path();
    const std::string tmp_path = path + ".tmp";
    FILE* f = std::fopen(tmp_path.c_str(), "w");
    if (!f) return;

    // The flags histogram is a few hundred numbers, so it is assembled as text instead of hundreds of format specifiers.
    auto hist_text = [](const uint32_t* v, int n) {
        std::string out;
        out.reserve(static_cast<size_t>(n) * 8u);
        for (int i = 0; i < n; ++i) {
            if (i) out += ',';
            out += std::to_string(v[i]);
        }
        return out;
    };
    const std::string etc_a_hist_text = hist_text(snap.etc_a_hist, 256);
    const std::string etc_b_hist_text = hist_text(snap.etc_b_hist, 256);
    std::string etc_top_text = "[";
    {
        // Twelve most frequent Etc.a values as [value, pixels] pairs: the first thing to read in the file.
        bool first = true;
        bool taken[256] = {};
        for (int k = 0; k < 12; ++k) {
            int best_v = -1;
            uint32_t best_c = 0;
            for (int v = 0; v < 256; ++v) {
                if (taken[v]) continue;
                if (snap.etc_a_hist[v] > best_c) {
                    best_c = snap.etc_a_hist[v];
                    best_v = v;
                }
            }
            if (best_v < 0 || best_c == 0) break;
            taken[best_v] = true;
            if (!first) etc_top_text += ',';
            first = false;
            etc_top_text += '[';
            etc_top_text += std::to_string(best_v);
            etc_top_text += ',';
            etc_top_text += std::to_string(best_c);
            etc_top_text += ']';
        }
        etc_top_text += ']';
    }
    std::string etc_pairs_text = "[";
    for (uint32_t i = 0; i < snap.etc_pair_count && i < 64u; ++i) {
        if (i) etc_pairs_text += ',';
        etc_pairs_text += '[';
        etc_pairs_text += std::to_string(snap.etc_pair_a[i]);
        etc_pairs_text += ',';
        etc_pairs_text += std::to_string(snap.etc_pair_b[i]);
        etc_pairs_text += ',';
        etc_pairs_text += std::to_string(snap.etc_pair_n[i]);
        etc_pairs_text += ']';
    }
    etc_pairs_text += ']';
    std::string etc_bbox_text = "[";
    for (uint32_t i = 0; i < snap.etc_bbox_count && i < 8u; ++i) {
        if (i) etc_bbox_text += ',';
        etc_bbox_text += '[';
        etc_bbox_text += std::to_string(snap.etc_bbox_a[i]);
        etc_bbox_text += ',';
        etc_bbox_text += std::to_string(snap.etc_bbox_x0[i]);
        etc_bbox_text += ',';
        etc_bbox_text += std::to_string(snap.etc_bbox_y0[i]);
        etc_bbox_text += ',';
        etc_bbox_text += std::to_string(snap.etc_bbox_x1[i]);
        etc_bbox_text += ',';
        etc_bbox_text += std::to_string(snap.etc_bbox_y1[i]);
        etc_bbox_text += ',';
        etc_bbox_text += std::to_string(snap.etc_bbox_n[i]);
        etc_bbox_text += ']';
    }
    etc_bbox_text += ']';

    std::fprintf(f,
        "{\n"
        "  \"settings\": {\n"
        "    \"enabled\": %s,\n"
        "    \"debug_view\": %d,\n"
        "    \"gtao_enable\": %s,\n"
        "    \"gtao_strength\": %.3f,\n"
        "    \"gtao_radius\": %.3f,\n"
        "    \"contact_shadows_enable\": %s,\n"
        "    \"contact_shadows_strength\": %.3f,\n"
        "    \"contact_shadows_length\": %.3f,\n"
        "    \"toon_protection\": %.3f,\n"
        "    \"split_x\": %.3f,\n"
        "    \"sun_azimuth\": %.3f,\n"
        "    \"sun_elevation\": %.3f,\n"
        "    \"ssgi_enable\": %s,\n"
        "    \"ssgi_strength\": %.3f,\n"
        "    \"ssgi_saturation\": %.3f,\n"
        "    \"temporal_denoise\": %s,\n"
        "    \"ssr_enable\": %s,\n"
        "    \"ssr_strength\": %.3f,\n"
        "    \"ssr_max_roughness\": %.3f,\n"
        "    \"auto_sun\": %s,\n"
        "    \"ibl_enable\": %s,\n"
        "    \"ibl_strength\": %.3f,\n"
        "    \"wetness\": %.3f,\n"
        "    \"skylight_enable\": %s,\n"
        "    \"skylight_strength\": %.3f,\n"
        "    \"shadow_contrast\": %.3f,\n"
        "    \"atmo_enable\": %s,\n"
        "    \"atmo_strength\": %.3f,\n"
        "    \"atmo_density\": %.3f,\n"
        "    \"atmo_sun_halo\": %.3f,\n"
        "    \"relink_mode\": %s,\n"
        "    \"toon_grad_enable\": %s,\n"
        "    \"toon_grad_strength\": %.3f,\n"
        "    \"toon_grad_dlc\": %s,\n"
        "    \"toon_grad_albedo\": %s,\n"
        "    \"toon_grad_day_override\": %.3f,\n"
        "    \"flags_hist\": %s\n"
        "  },\n"
        "  \"diag\": {\n"
        "    \"gbuf_seen_frames\": %llu,\n"
        "    \"gbuf_captured_frames\": %llu,\n"
        "    \"tonemap_hits\": %llu,\n"
        "    \"eval_frames\": %llu,\n"
        "    \"gbuf_size\": [%u, %u],\n"
        "    \"scene_size\": [%u, %u],\n"
        "    \"gbuf_formats\": [%d, %d, %d],\n"
        "    \"depth_mode\": %d,\n"
        "    \"cam_source\": %d,\n"
        "    \"cam_proj\": [%.4f, %.4f, %.4f, %.4f],\n"
        "    \"gbuf_draws\": %u,\n"
        "    \"gbuf_draws_after_cap\": %u,\n"
        "    \"gbuf_tex_ids\": [%u, %u, %u, %u],\n"
        "    \"scene_tex_id\": %u,\n"
        "    \"capture_trigger\": \"%s\",\n"
        "    \"tonemap_hash\": \"%s\",\n"
        "    \"last_skip\": \"%s\",\n"
        "    \"etc_hist_valid\": %s,\n"
        "    \"etc_hist_frames\": %u,\n"
        "    \"etc_hist_size\": [%u, %u],\n"
        "    \"etc_matid_hist\": [%u, %u, %u, %u],\n"
        "    \"etc_a7_hist\": [%u, %u, %u, %u, %u, %u, %u, %u],\n"
        "    \"etc_a_top\": %s,\n"
        "    \"etc_a_hist\": [%s],\n"
        "    \"etc_b_hist\": [%s],\n"
        "    \"etc_pairs\": %s,\n"
        "    \"etc_a_bbox\": %s\n"
        "  }\n"
        "}\n",
        cfg.enabled ? "true" : "false", dbg.debug_view,
        cfg.gtao_enable ? "true" : "false", cfg.gtao_strength, cfg.gtao_radius,
        cfg.contact_shadows_enable ? "true" : "false", cfg.contact_shadows_strength, cfg.contact_shadows_length,
        cfg.toon_protection, dbg.split_x, dbg.sun_azimuth, dbg.sun_elevation,
        cfg.ssgi_enable ? "true" : "false", cfg.ssgi_strength, cfg.ssgi_saturation,
        cfg.temporal_denoise ? "true" : "false",
        cfg.ssr_enable ? "true" : "false", cfg.ssr_strength, cfg.ssr_max_roughness,
        cfg.auto_sun ? "true" : "false",
        cfg.ibl_enable ? "true" : "false", cfg.ibl_strength, cfg.legacy.wetness,
        cfg.skylight_enable ? "true" : "false", cfg.skylight_strength, cfg.shadow_contrast,
        cfg.legacy.atmo_enable ? "true" : "false", cfg.legacy.atmo_strength, cfg.legacy.atmo_density, cfg.legacy.atmo_sun_halo,
        cfg.legacy.relink_mode ? "true" : "false",
        cfg.toon_grad_enable ? "true" : "false", cfg.toon_grad_strength,
        cfg.toon_grad_dlc ? "true" : "false", dbg.toon_grad_albedo ? "true" : "false",
        dbg.toon_grad_day_override, dbg.flags_hist ? "true" : "false",
        static_cast<unsigned long long>(snap.gbuf_seen_frames),
        static_cast<unsigned long long>(snap.gbuf_captured_frames),
        static_cast<unsigned long long>(snap.tonemap_hits),
        static_cast<unsigned long long>(snap.eval_frames),
        snap.gbuf_w, snap.gbuf_h, snap.scene_w, snap.scene_h,
        snap.gbuf_col_fmt, snap.gbuf_etc_fmt, snap.gbuf_nom_fmt,
        snap.depth_mode, snap.cam_source,
        snap.cam_p00, snap.cam_p11, snap.cam_p22, snap.cam_p23,
        snap.gbuf_draws, snap.gbuf_draws_after_cap,
        snap.gbuf_tex_ids[0], snap.gbuf_tex_ids[1], snap.gbuf_tex_ids[2], snap.gbuf_tex_ids[3],
        snap.scene_tex_id, snap.capture_trigger,
        snap.tonemap_hash, snap.last_skip,
        snap.etc_hist_valid ? "true" : "false",
        snap.etc_hist_frames,
        snap.etc_hist_w, snap.etc_hist_h,
        snap.etc_matid_hist[0], snap.etc_matid_hist[1], snap.etc_matid_hist[2], snap.etc_matid_hist[3],
        snap.etc_a7_hist[0], snap.etc_a7_hist[1], snap.etc_a7_hist[2], snap.etc_a7_hist[3],
        snap.etc_a7_hist[4], snap.etc_a7_hist[5], snap.etc_a7_hist[6], snap.etc_a7_hist[7],
        etc_top_text.c_str(), etc_a_hist_text.c_str(), etc_b_hist_text.c_str(), etc_pairs_text.c_str(),
        etc_bbox_text.c_str());
    std::fclose(f);
    std::error_code ec;
    std::filesystem::rename(tmp_path, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(tmp_path, path, ec);
    }
}

void copy_str(char* dst, size_t n, const char* src) {
    if (!dst || n == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    std::snprintf(dst, n, "%s", src);
}

void img_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout old_l, VkImageLayout new_l,
                 VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                 VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = src_stage;
    b.srcAccessMask = src_access;
    b.dstStageMask = dst_stage;
    b.dstAccessMask = dst_access;
    b.oldLayout = old_l;
    b.newLayout = new_l;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &di);
}

void transition_tex(VkCommandBuffer cb, TrackedTex& t, VkImageLayout target,
                    VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                    VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    const bool dst_writes = (dst_access & (VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT)) != 0;
    if (t.layout == target && src_access == 0 && !dst_writes) return;
    img_barrier(cb, t.img.image, t.layout, target, src_stage, src_access, dst_stage, dst_access);
    t.layout = target;
}

bool make_pipe_obj(gfx::Device& dev, VkDescriptorPool pool, uint32_t num_samplers, uint32_t num_storage,
                   uint32_t num_ubos, uint32_t push_bytes, const uint32_t* code, size_t code_bytes, PipeObj& o,
                   uint32_t num_ssbos = 0) {
    VkDevice d = dev.device();
    const uint32_t total_binds = num_samplers + num_storage + num_ubos + num_ssbos;
    std::vector<VkDescriptorSetLayoutBinding> binds(total_binds);
    for (uint32_t i = 0; i < total_binds; ++i) {
        binds[i].binding = i;
        binds[i].descriptorType = (i < num_samplers)
            ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
            : (i < num_samplers + num_storage) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
            : (i < num_samplers + num_storage + num_ubos) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                                          : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        binds[i].descriptorCount = 1;
        binds[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo sli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sli.bindingCount = static_cast<uint32_t>(binds.size());
    sli.pBindings = binds.data();
    if (vkCreateDescriptorSetLayout(d, &sli, nullptr, &o.sl) != VK_SUCCESS) return false;
    vk_gauge_descriptor_set_layouts().add(1);

    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &o.sl;
    pli.pushConstantRangeCount = push_bytes > 0 ? 1u : 0u;
    pli.pPushConstantRanges = push_bytes > 0 ? &pcr : nullptr;
    if (vkCreatePipelineLayout(d, &pli, nullptr, &o.pl) != VK_SUCCESS) return false;
    vk_gauge_pipeline_layouts().add(1);

    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = code_bytes;
    mi.pCode = code;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(d, &mi, nullptr, &mod) != VK_SUCCESS) return false;

    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
    ci.layout = o.pl;
    const VkResult res = vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, &o.pipe);
    vkDestroyShaderModule(d, mod, nullptr);
    if (res != VK_SUCCESS) return false;
    vk_gauge_pipelines().add(1);

    VkDescriptorSetLayout ls[PipeObj::kRing];
    for (auto& x : ls) x = o.sl;
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = PipeObj::kRing;
    ai.pSetLayouts = ls;
    if (vkAllocateDescriptorSets(d, &ai, o.sets) != VK_SUCCESS) return false;
    vk_gauge_descriptor_sets().add(PipeObj::kRing);
    return true;
}

void destroy_pipe_obj(VkDevice d, PipeObj& o) {
    if (o.pipe) { vkDestroyPipeline(d, o.pipe, nullptr); vk_gauge_pipelines().sub(1); o.pipe = VK_NULL_HANDLE; }
    if (o.pl) { vkDestroyPipelineLayout(d, o.pl, nullptr); vk_gauge_pipeline_layouts().sub(1); o.pl = VK_NULL_HANDLE; }
    if (o.sl) { vkDestroyDescriptorSetLayout(d, o.sl, nullptr); vk_gauge_descriptor_set_layouts().sub(1); o.sl = VK_NULL_HANDLE; }
    std::memset(o.sets, 0, sizeof o.sets);
    o.next = 0;
}

// Copies the tables the game module loaded into the GPU buffer. It runs on the render thread at most once (refused or
// not); the buffer exists from ensure_init, so the composite's descriptor is valid even before the tables arrive.
void upload_toon_grad_if_ready(gfx::Device& dev) {
    State& s = st();
    if (s.toon_grad_uploaded) return;
    ToonGradTables tables;
    {
        std::lock_guard<std::mutex> lk(s.toon_grad_mu);
        if (!s.toon_grad_has) return;
        tables = s.toon_grad_in;
    }
    s.toon_grad_uploaded = true;
    const size_t want = kToonGradTableBytes;
    if (tables.width != kToonGradWidth || tables.height != kToonGradHeight || tables.day.size() != want ||
        tables.night.size() != want || tables.dlc_day.size() != want || tables.dlc_night.size() != want) {
        NXLOG_E(kTag, "toon gradient tables have an unexpected shape (%ux%u, %zu/%zu/%zu/%zu B); ramp sampling stays off",
                tables.width, tables.height, tables.day.size(), tables.night.size(), tables.dlc_day.size(),
                tables.dlc_night.size());
        return;
    }
    if (!s.toon_grad_buf.mapped) return;
    auto* dst = static_cast<uint8_t*>(s.toon_grad_buf.mapped);
    std::memcpy(dst, tables.day.data(), want);
    std::memcpy(dst + want, tables.night.data(), want);
    std::memcpy(dst + 2 * want, tables.dlc_day.data(), want);
    std::memcpy(dst + 3 * want, tables.dlc_night.data(), want);
    dev.flush_buffer(s.toon_grad_buf);
    s.toon_grad_valid = true;
    NXLOG_I(kTag, "toon gradient tables uploaded to the composite (day/night/dlc, %u B each)", kToonGradTableBytes);
}

bool ensure_init(gfx::Device* dev) {
    State& s = st();
    if (!dev) return false;
    if (s.dev == dev && s.init_tried) return s.init_ok;
    if (s.dev && s.dev != dev) pbr_shutdown();

    s.dev = dev;
    s.init_tried = true;
    s.init_ok = false;
    VkDevice d = dev->device();

    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = 0.0f;
    if (vkCreateSampler(d, &sci, nullptr, &s.nearest) != VK_SUCCESS) { pbr_shutdown(); return false; }
    vk_gauge_samplers().add(1);

    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    if (vkCreateSampler(d, &sci, nullptr, &s.linear) != VK_SUCCESS) { pbr_shutdown(); return false; }
    vk_gauge_samplers().add(1);

    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    if (vkCreateSampler(d, &sci, nullptr, &s.repeat_linear) != VK_SUCCESS) { pbr_shutdown(); return false; }
    vk_gauge_samplers().add(1);

    const VkDescriptorPoolSize ps[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 384},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 256},
    };
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = PipeObj::kRing * 48;
    dpi.poolSizeCount = 4;
    dpi.pPoolSizes = ps;
    if (vkCreateDescriptorPool(d, &dpi, nullptr, &s.pool) != VK_SUCCESS) { pbr_shutdown(); return false; }
    vk_gauge_descriptor_pools().add(1);

    if (!make_pipe_obj(*dev, s.pool, 1, 1, 0, sizeof(DepthLinPush), kPbrDepthLinearizeCs, sizeof(kPbrDepthLinearizeCs), s.p_lin) ||
        !make_pipe_obj(*dev, s.pool, 3, 2, 0, sizeof(PrepHalfPush), kPbrPrepHalfCs, sizeof(kPbrPrepHalfCs), s.p_prep) ||
        !make_pipe_obj(*dev, s.pool, 4, 1, 0, sizeof(SkyProbePush), kPbrSkyProbeCs, sizeof(kPbrSkyProbeCs), s.p_sky) ||
        !make_pipe_obj(*dev, s.pool, 4, 1, 0, sizeof(SsgiPush), kPbrSsgiCs, sizeof(kPbrSsgiCs), s.p_ssgi) ||
        !make_pipe_obj(*dev, s.pool, 8, 1, 0, sizeof(SsgiPush), kPbrSsgiR5Cs, sizeof(kPbrSsgiR5Cs), s.p_ssgi_r5) ||
        !make_pipe_obj(*dev, s.pool, 4, 1, 1, sizeof(ContactShadowsPush), kPbrContactShadowsCs, sizeof(kPbrContactShadowsCs), s.p_cs, 1) ||
        !make_pipe_obj(*dev, s.pool, 4, 1, 1, sizeof(SsrPush), kPbrSsrCs, sizeof(kPbrSsrCs), s.p_ssr) ||
        !make_pipe_obj(*dev, s.pool, 7, 2, 0, sizeof(TemporalPush), kPbrTemporalDenoiseCs, sizeof(kPbrTemporalDenoiseCs), s.p_temp) ||
        !make_pipe_obj(*dev, s.pool, 7, 1, 1, 0, kPbrShadowFilterCs, sizeof(kPbrShadowFilterCs), s.p_shadow_filter) ||
        !make_pipe_obj(*dev, s.pool, 1, 1, 0, sizeof(CsmCopyPush), kPbrCsmCopyCs, sizeof(kPbrCsmCopyCs), s.p_csm_copy) ||
        !make_pipe_obj(*dev, s.pool, 5, 1, 1, sizeof(FroxelPush), kPbrFroxelInjectCs, sizeof(kPbrFroxelInjectCs), s.p_froxel_inject, 1) ||
        !make_pipe_obj(*dev, s.pool, 1, 1, 0, sizeof(FroxelIntPush), kPbrFroxelIntegrateCs, sizeof(kPbrFroxelIntegrateCs), s.p_froxel_integrate) ||
        !make_pipe_obj(*dev, s.pool, 17, 1, 1, 0, kPbrCompositeCs, sizeof(kPbrCompositeCs), s.p_comp, 2) ||
        !make_pipe_obj(*dev, s.pool, 22, 2, 2, 0, kPbrDeferredTakeoverCs, sizeof(kPbrDeferredTakeoverCs), s.p_deferred, 4) ||
        !make_pipe_obj(*dev, s.pool, 11, 0, 1, sizeof(ProbePush), kPbrProbeCs, sizeof(kPbrProbeCs), s.p_probe, 1) ||
        !make_pipe_obj(*dev, s.pool, 15, 0, 2, sizeof(StatsPush), kPbrStatsCs, sizeof(kPbrStatsCs), s.p_stats, 2) ||
        !make_pipe_obj(*dev, s.pool, 2, 1, 0, sizeof(BloomApplyPush), kPbrBloomApplyCs, sizeof(kPbrBloomApplyCs), s.p_bloom_apply) ||
        !make_pipe_obj(*dev, s.pool, 2, 1, 0, sizeof(DofPush), kPbrDofGatherCs, sizeof(kPbrDofGatherCs), s.p_dof_gather) ||
        !make_pipe_obj(*dev, s.pool, 3, 1, 0, sizeof(WaterfallPush), kPbrWaterfallEnhanceCs, sizeof(kPbrWaterfallEnhanceCs), s.p_waterfall_enhance)) {
        NXLOG_E(kTag, "pipeline creation failed");
        pbr_shutdown();
        return false;
    }
    for (uint32_t i = 0; i < TargetEntry::kSsgiMips; ++i) {
        if (!make_pipe_obj(*dev, s.pool, 2, 2, 0, sizeof(SsgiPrefilterPush), kPbrSsgiPrefilterCs, sizeof(kPbrSsgiPrefilterCs), s.p_ssgi_prefilter[i])) {
            NXLOG_E(kTag, "ssgi prefilter pipeline creation failed");
            pbr_shutdown();
            return false;
        }
    }
    for (uint32_t i = 0; i < OutEntry::kBloomMips; ++i) {
        if (!make_pipe_obj(*dev, s.pool, 2, 1, 0, sizeof(BloomDownPush), kPbrBloomDownCs, sizeof(kPbrBloomDownCs), s.p_bloom_down[i])) {
            NXLOG_E(kTag, "bloom down pipeline creation failed");
            pbr_shutdown();
            return false;
        }
    }
    for (uint32_t i = 0; i < OutEntry::kBloomMips - 1; ++i) {
        if (!make_pipe_obj(*dev, s.pool, 2, 1, 0, sizeof(BloomPush), kPbrBloomUpCs, sizeof(kPbrBloomUpCs), s.p_bloom_up[i])) {
            NXLOG_E(kTag, "bloom up pipeline creation failed");
            pbr_shutdown();
            return false;
        }
    }

    for (uint32_t i = 0; i < PipeObj::kRing; ++i) {
        if (dev->create_buffer(sizeof(CompUbo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, gfx::MemoryUse::Upload, &s.comp_ubos[i], "pbr_comp_ubo") != VK_SUCCESS ||
            dev->create_buffer(sizeof(ShadowFilterUbo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, gfx::MemoryUse::Upload, &s.shadow_ubos[i], "pbr_shadow_ubo") != VK_SUCCESS ||
            dev->create_buffer(sizeof(DeferredUbo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, gfx::MemoryUse::Upload, &s.deferred_ubos[i], "pbr_deferred_ubo") != VK_SUCCESS ||
            dev->create_buffer(sizeof(PbrClusterLightsBlob), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, gfx::MemoryUse::Upload, &s.cluster_ssbos[i], "pbr_cluster_ssbo") != VK_SUCCESS ||
            dev->create_buffer(sizeof(PbrClusterLightsBlob), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, gfx::MemoryUse::Upload, &s.sub_cluster_ssbos[i], "pbr_sub_cluster_ssbo") != VK_SUCCESS) {
            NXLOG_E(kTag, "failed to create PBR UBO/SSBO");
            pbr_shutdown();
            return false;
        }
        if (s.cluster_ssbos[i].mapped) std::memset(s.cluster_ssbos[i].mapped, 0, sizeof(PbrClusterLightsBlob));
        if (s.sub_cluster_ssbos[i].mapped) std::memset(s.sub_cluster_ssbos[i].mapped, 0, sizeof(PbrClusterLightsBlob));
        dev->flush_buffer(s.cluster_ssbos[i]);
        dev->flush_buffer(s.sub_cluster_ssbos[i]);
    }
    {
        gfx::ImageDesc dd;
        dd.format = VK_FORMAT_R8G8B8A8_UNORM;
        dd.width = 1;
        dd.height = 1;
        dd.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        dd.name = "pbr_dummy_white_2d";
        if (dev->create_image(dd, &s.dummy_white_2d.img) != VK_SUCCESS) {
            NXLOG_E(kTag, "failed to create PBR dummy 2D image");
            pbr_shutdown();
            return false;
        }
    }

    if (dev->create_buffer(static_cast<VkDeviceSize>(kToonGradTableBytes) * 4u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                           gfx::MemoryUse::Upload, &s.toon_grad_buf, "pbr_toon_grad") != VK_SUCCESS) {
        NXLOG_E(kTag, "failed to create the toon gradient buffer");
        pbr_shutdown();
        return false;
    }
    if (s.toon_grad_buf.mapped) {
        std::memset(s.toon_grad_buf.mapped, 0, static_cast<size_t>(s.toon_grad_buf.size));
    }
    dev->flush_buffer(s.toon_grad_buf);

    if (dev->create_buffer(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, gfx::MemoryUse::Readback,
                           &s.probe_buf, "pbr_probe_readback") != VK_SUCCESS) {
        NXLOG_E(kTag, "failed to create the PBR probe readback buffer");
        pbr_shutdown();
        return false;
    }
    if (s.probe_buf.mapped) {
        std::memset(s.probe_buf.mapped, 0, static_cast<size_t>(s.probe_buf.size));
    }
    dev->flush_buffer(s.probe_buf);

    // Precompute tileable 64x64x64 RGBA8 3D Perlin-Worley cloud noise volume (1 MB, L2-resident)
    {
        constexpr uint32_t kN = 64;
        gfx::ImageDesc cd;
        cd.type = VK_IMAGE_TYPE_3D;
        cd.format = VK_FORMAT_R8G8B8A8_UNORM;
        cd.width = kN;
        cd.height = kN;
        cd.depth = kN;
        cd.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        cd.name = "pbr_cloud_vol_3d";
        const VkDeviceSize vbytes = static_cast<VkDeviceSize>(kN) * kN * kN * 4u;
        if (dev->create_image(cd, &s.cloud_vol_3d.img) != VK_SUCCESS ||
            dev->create_buffer(vbytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, gfx::MemoryUse::Upload,
                               &s.cloud_vol_3d_staging, "pbr_cloud_vol_3d_stage") != VK_SUCCESS) {
            NXLOG_E(kTag, "failed to create 3D cloud volume texture");
            pbr_shutdown();
            return false;
        }
        auto hash3 = [](int x, int y, int z, uint32_t seed) -> float {
            uint32_t h = static_cast<uint32_t>(x) * 374761393u
                       ^ static_cast<uint32_t>(y) * 668265263u
                       ^ static_cast<uint32_t>(z) * 2147483647u
                       ^ (seed * 1274126177u);
            h = (h ^ (h >> 13)) * 1274126177u;
            h ^= (h >> 16);
            return static_cast<float>(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
        };
        auto worley3 = [&](float fx, float fy, float fz, int cells, uint32_t seed) -> float {
            const float px = fx * cells, py = fy * cells, pz = fz * cells;
            const int ix = static_cast<int>(std::floor(px));
            const int iy = static_cast<int>(std::floor(py));
            const int iz = static_cast<int>(std::floor(pz));
            float min_d2 = 10.0f;
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int cx = ((ix + dx) % cells + cells) % cells;
                        const int cy = ((iy + dy) % cells + cells) % cells;
                        const int cz = ((iz + dz) % cells + cells) % cells;
                        const float jx = hash3(cx, cy, cz, seed + 1u);
                        const float jy = hash3(cx, cy, cz, seed + 2u);
                        const float jz = hash3(cx, cy, cz, seed + 3u);
                        const float rx = (ix + dx + jx) - px;
                        const float ry = (iy + dy + jy) - py;
                        const float rz = (iz + dz + jz) - pz;
                        const float d2 = rx * rx + ry * ry + rz * rz;
                        if (d2 < min_d2) min_d2 = d2;
                    }
                }
            }
            const float d = std::sqrt(std::min(min_d2, 1.0f));
            return std::clamp(1.0f - d, 0.0f, 1.0f);
        };
        auto vnoise3 = [&](float fx, float fy, float fz, int cells, uint32_t seed) -> float {
            const float px = fx * cells, py = fy * cells, pz = fz * cells;
            const int ix = static_cast<int>(std::floor(px));
            const int iy = static_cast<int>(std::floor(py));
            const int iz = static_cast<int>(std::floor(pz));
            const float tx = px - ix, ty = py - iy, tz = pz - iz;
            const float ux = tx * tx * (3.0f - 2.0f * tx);
            const float uy = ty * ty * (3.0f - 2.0f * ty);
            const float uz = tz * tz * (3.0f - 2.0f * tz);
            auto g = [&](int dx, int dy, int dz) {
                const int cx = ((ix + dx) % cells + cells) % cells;
                const int cy = ((iy + dy) % cells + cells) % cells;
                const int cz = ((iz + dz) % cells + cells) % cells;
                return hash3(cx, cy, cz, seed);
            };
            const float c000 = g(0, 0, 0), c100 = g(1, 0, 0);
            const float c010 = g(0, 1, 0), c110 = g(1, 1, 0);
            const float c001 = g(0, 0, 1), c101 = g(1, 0, 1);
            const float c011 = g(0, 1, 1), c111 = g(1, 1, 1);
            const float x00 = c000 + (c100 - c000) * ux;
            const float x10 = c010 + (c110 - c010) * ux;
            const float x01 = c001 + (c101 - c001) * ux;
            const float x11 = c011 + (c111 - c011) * ux;
            const float y0 = x00 + (x10 - x00) * uy;
            const float y1 = x01 + (x11 - x01) * uy;
            return y0 + (y1 - y0) * uz;
        };
        uint8_t* dst = static_cast<uint8_t*>(s.cloud_vol_3d_staging.mapped);
        if (dst) {
            constexpr float invN = 1.0f / static_cast<float>(kN);
            for (uint32_t z = 0; z < kN; ++z) {
                const float fz = (static_cast<float>(z) + 0.5f) * invN;
                for (uint32_t y = 0; y < kN; ++y) {
                    const float fy = (static_cast<float>(y) + 0.5f) * invN;
                    for (uint32_t x = 0; x < kN; ++x) {
                        const float fx = (static_cast<float>(x) + 0.5f) * invN;
                        const float p4 = vnoise3(fx, fy, fz, 4, 11u);
                        const float p8 = vnoise3(fx, fy, fz, 8, 23u);
                        const float perlin = p4 * 0.65f + p8 * 0.35f;
                        const float w4 = worley3(fx, fy, fz, 4, 37u);
                        const float w8 = worley3(fx, fy, fz, 8, 53u);
                        const float w16 = worley3(fx, fy, fz, 16, 71u);
                        // R: Perlin-Worley base cumulus billow; G: medium Worley FBM; B: fine Worley wisps; A: macro swell
                        const float pw = std::clamp(perlin * 0.48f + (w4 * 0.68f + w8 * 0.32f) * 0.68f - 0.10f, 0.0f, 1.0f);
                        const float wfbm = std::clamp(w8 * 0.65f + w16 * 0.35f, 0.0f, 1.0f);
                        const float swell = std::clamp(p4 * 0.72f + vnoise3(fx, fy, fz, 8, 97u) * 0.28f, 0.0f, 1.0f);
                        const size_t idx = (static_cast<size_t>(z) * kN * kN + y * kN + x) * 4u;
                        dst[idx + 0] = static_cast<uint8_t>(std::lround(pw * 255.0f));
                        dst[idx + 1] = static_cast<uint8_t>(std::lround(wfbm * 255.0f));
                        dst[idx + 2] = static_cast<uint8_t>(std::lround(w16 * 255.0f));
                        dst[idx + 3] = static_cast<uint8_t>(std::lround(swell * 255.0f));
                    }
                }
            }
            dev->flush_buffer(s.cloud_vol_3d_staging);
        }
        s.cloud_vol_3d_uploaded = false;
    }

    s.init_ok = true;
    NXLOG_I(kTag, "Phase 2B PBR & screen-space lighting pipelines ready (SkyProbe + IBL + Atmo + SSGI + SSR + Temporal)");
    return true;
}

TargetEntry* get_or_create_entry(gfx::Device& dev, uint32_t w, uint32_t h,
                                 VkFormat col_fmt, VkFormat etc_fmt, VkFormat nom_fmt) {
    State& s = st();
    ++s.frame_counter;
    for (auto& e : s.entries) {
        if (e.w == w && e.h == h && e.col_fmt == col_fmt && e.etc_fmt == etc_fmt && e.nom_fmt == nom_fmt) {
            e.last_used = s.frame_counter;
            return &e;
        }
    }
    if (s.entries.size() >= State::kMaxEntries) {
        dev.wait_idle();
        auto oldest = std::min_element(s.entries.begin(), s.entries.end(),
                                       [](const TargetEntry& a, const TargetEntry& b) { return a.last_used < b.last_used; });
        if (s.last_captured == &(*oldest)) s.last_captured = nullptr;
        oldest->destroy(dev);
        s.entries.erase(oldest);
    }

    TargetEntry e;
    e.w = w;
    e.h = h;
    e.col_fmt = col_fmt;
    e.etc_fmt = etc_fmt;
    e.nom_fmt = nom_fmt;
    e.last_used = s.frame_counter;

    auto mk = [&](TrackedTex& dst, uint32_t tw, uint32_t th, VkFormat fmt, VkImageUsageFlags usage, const char* name) {
        gfx::ImageDesc d;
        d.format = fmt;
        d.width = tw;
        d.height = th;
        d.usage = usage;
        d.name = name;
        return dev.create_image(d, &dst.img) == VK_SUCCESS;
    };

    auto mk3d = [&](TrackedTex& dst, uint32_t tw, uint32_t th, uint32_t td, VkFormat fmt, VkImageUsageFlags usage, const char* name) {
        gfx::ImageDesc d;
        d.type = VK_IMAGE_TYPE_3D;
        d.format = fmt;
        d.width = tw;
        d.height = th;
        d.depth = td;
        d.usage = usage;
        d.name = name;
        return dev.create_image(d, &dst.img) == VK_SUCCESS;
    };

    const uint32_t hw = std::max(1u, (w + 1u) / 2u);
    const uint32_t hh = std::max(1u, (h + 1u) / 2u);
    const VkImageUsageFlags half_rw = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!mk(e.gbuf_col, w, h, col_fmt, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, "pbr_gbuf_col") ||
        !mk(e.gbuf_etc, w, h, etc_fmt,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            "pbr_gbuf_etc") ||
        !mk(e.gbuf_nom, w, h, nom_fmt, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, "pbr_gbuf_nom") ||
        !mk(e.gbuf_vel, w, h, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, "pbr_gbuf_vel") ||
        !mk(e.gbuf_sem, w, h, VK_FORMAT_R8_UINT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, "pbr_gbuf_sem") ||
        !mk(e.lin_depth, w, h, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT, "pbr_lin_depth") ||
        !mk(e.shadow_raw, hw, hh, VK_FORMAT_R16G16_SFLOAT, half_rw, "pbr_shadow_raw") ||
        !mk(e.shadow_raw_full, w, h, VK_FORMAT_R16G16_SFLOAT, half_rw, "pbr_shadow_raw_full") ||
        !mk(e.shadow_mask, w, h, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            "pbr_shadow_mask") ||
        !mk(e.shadow_mask_raw, w, h, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            "pbr_shadow_mask_raw") ||
        !mk(e.radiance_half, hw, hh, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_radiance_half") ||
        !mk(e.lin_depth_half[0], hw, hh, VK_FORMAT_R32_SFLOAT, half_rw, "pbr_lin_depth_half0") ||
        !mk(e.lin_depth_half[1], hw, hh, VK_FORMAT_R32_SFLOAT, half_rw, "pbr_lin_depth_half1") ||
        !mk(e.sky_probe[0], 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, half_rw, "pbr_sky_probe0") ||
        !mk(e.sky_probe[1], 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, half_rw, "pbr_sky_probe1") ||
        !mk(e.gi_raw, hw, hh, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_gi_raw") ||
        !mk(e.ssr_raw, hw, hh, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_ssr_raw") ||
        !mk(e.gi_hist[0], hw, hh, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_gi_hist0") ||
        !mk(e.gi_hist[1], hw, hh, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_gi_hist1") ||
        !mk(e.ssr_hist[0], hw, hh, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_ssr_hist0") ||
        !mk(e.ssr_hist[1], hw, hh, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_ssr_hist1") ||
        !mk(e.csm_depth[0], 1024, 1024, VK_FORMAT_R32_SFLOAT, half_rw, "pbr_csm_depth0") ||
        !mk(e.csm_depth[1], 1024, 1024, VK_FORMAT_R32_SFLOAT, half_rw, "pbr_csm_depth1") ||
        !mk(e.csm_depth[2], 1024, 1024, VK_FORMAT_R32_SFLOAT, half_rw, "pbr_csm_depth2") ||
        !mk3d(e.froxel_raw[0], 160, 90, 64, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_froxel_raw0") ||
        !mk3d(e.froxel_raw[1], 160, 90, 64, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_froxel_raw1") ||
        !mk3d(e.froxel_acc, 160, 90, 64, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_froxel_acc")) {
        e.destroy(dev);
        NXLOG_E(kTag, "failed to create PBR G-buffer / Phase 2 targets (%ux%u)", w, h);
        return nullptr;
    }
    {
        uint32_t mw = hw, mh = hh;
        for (uint32_t m = 0; m < TargetEntry::kSsgiMips; ++m) {
            mw = std::max(1u, (mw + 1u) / 2u);
            mh = std::max(1u, (mh + 1u) / 2u);
            e.ssgi_mip_w[m] = mw;
            e.ssgi_mip_h[m] = mh;
            if (!mk(e.ssgi_depth_mip[m], mw, mh, VK_FORMAT_R32_SFLOAT, half_rw, "pbr_ssgi_depth_mip") ||
                !mk(e.ssgi_rad_mip[m], mw, mh, VK_FORMAT_R16G16B16A16_SFLOAT, half_rw, "pbr_ssgi_rad_mip")) {
                e.destroy(dev);
                NXLOG_E(kTag, "failed to create PBR SSGI mip pyramid (%ux%u)", mw, mh);
                return nullptr;
            }
        }
    }
    e.csm_res = 1024;

    s.entries.push_back(std::move(e));
    return &s.entries.back();
}

OutEntry* get_or_create_out_entry(gfx::Device& dev, uint32_t w, uint32_t h) {
    State& s = st();
    for (auto& o : s.out_entries) {
        if (o.w == w && o.h == h) {
            o.last_used = s.frame_counter;
            return &o;
        }
    }
    if (s.out_entries.size() >= State::kMaxEntries) {
        dev.wait_idle();
        auto oldest = std::min_element(s.out_entries.begin(), s.out_entries.end(),
                                       [](const OutEntry& a, const OutEntry& b) { return a.last_used < b.last_used; });
        oldest->destroy(dev);
        s.out_entries.erase(oldest);
    }

    OutEntry o;
    o.w = w;
    o.h = h;
    o.last_used = s.frame_counter;
    gfx::ImageDesc d;
    d.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    d.width = w;
    d.height = h;
    d.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    d.name = "pbr_out_color";
    if (dev.create_image(d, &o.out_color.img) != VK_SUCCESS) {
        NXLOG_E(kTag, "failed to create PBR output target (%ux%u)", w, h);
        return nullptr;
    }
    s.out_entries.push_back(std::move(o));
    return &s.out_entries.back();
}

void write_desc_compute_ex(VkDevice d, VkDescriptorSet set,
                           const std::vector<std::pair<VkSampler, std::pair<VkImageView, VkImageLayout>>>& samplers,
                           const std::vector<VkImageView>& storage_views,
                           const std::vector<std::pair<VkBuffer, VkDeviceSize>>& ubos,
                           const std::vector<std::pair<VkBuffer, VkDeviceSize>>& ssbos) {
    const size_t total = samplers.size() + storage_views.size();
    const size_t buffers = ubos.size() + ssbos.size();
    std::vector<VkDescriptorImageInfo> infos(total);
    std::vector<VkDescriptorBufferInfo> buf_infos(buffers);
    std::vector<VkWriteDescriptorSet> writes(total + buffers);
    for (size_t i = 0; i < samplers.size(); ++i) {
        infos[i] = {samplers[i].first, samplers[i].second.first, samplers[i].second.second};
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstSet = set;
        writes[i].dstBinding = static_cast<uint32_t>(i);
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &infos[i];
    }
    for (size_t j = 0; j < storage_views.size(); ++j) {
        const size_t idx = samplers.size() + j;
        infos[idx] = {VK_NULL_HANDLE, storage_views[j], VK_IMAGE_LAYOUT_GENERAL};
        writes[idx] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[idx].dstSet = set;
        writes[idx].dstBinding = static_cast<uint32_t>(idx);
        writes[idx].descriptorCount = 1;
        writes[idx].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[idx].pImageInfo = &infos[idx];
    }
    size_t bi = 0;
    uint32_t next_binding = static_cast<uint32_t>(total);
    for (const auto& u : ubos) {
        buf_infos[bi] = {u.first, 0, u.second};
        VkWriteDescriptorSet& w = writes[next_binding];
        w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = next_binding++;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w.pBufferInfo = &buf_infos[bi++];
    }
    for (const auto& sb : ssbos) {
        buf_infos[bi] = {sb.first, 0, sb.second};
        VkWriteDescriptorSet& w = writes[next_binding];
        w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = next_binding++;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &buf_infos[bi++];
    }
    vkUpdateDescriptorSets(d, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
}

void write_desc_compute(VkDevice d, VkDescriptorSet set,
                        const std::vector<std::pair<VkSampler, std::pair<VkImageView, VkImageLayout>>>& samplers,
                        const std::vector<VkImageView>& storage_views,
                        VkBuffer ubo = VK_NULL_HANDLE, VkDeviceSize ubo_size = 0,
                        VkBuffer ssbo = VK_NULL_HANDLE, VkDeviceSize ssbo_size = 0,
                        VkBuffer ssbo2 = VK_NULL_HANDLE, VkDeviceSize ssbo2_size = 0) {
    std::vector<std::pair<VkBuffer, VkDeviceSize>> ubos;
    if (ubo != VK_NULL_HANDLE) ubos.push_back({ubo, ubo_size});
    std::vector<std::pair<VkBuffer, VkDeviceSize>> ssbos;
    if (ssbo != VK_NULL_HANDLE) ssbos.push_back({ssbo, ssbo_size});
    if (ssbo2 != VK_NULL_HANDLE) ssbos.push_back({ssbo2, ssbo2_size});
    write_desc_compute_ex(d, set, samplers, storage_views, ubos, ssbos);
}

void clear_tex_ro(VkCommandBuffer cb, TrackedTex& t, float r, float g, float b, float a) {
    transition_tex(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkClearColorValue cv = {{r, g, b, a}};
    VkImageSubresourceRange rng = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cb, t.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &rng);
    transition_tex(cb, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

CameraInfo active_camera(int* out_src = nullptr) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.cam_mu);
    // Prefer the render-thread same-frame G-Buffer UBO camera (zero frame lag vs depth/G-Buffer);
    // fall back to guest main-thread direct_cam only when a frame did not capture a G-Buffer camera UBO.
    if (s.ubo_cam.valid) { if (out_src) *out_src = 1; return s.ubo_cam; }
    if (s.direct_cam.valid) { if (out_src) *out_src = 2; return s.direct_cam; }
    if (out_src) *out_src = 0;
    return CameraInfo{};
}

}  // namespace

bool pbr_lighting_wanted() {
    return pbr_lighting_enabled();
}

void pbr_set_toon_grad_tables(const ToonGradTables& tables) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.toon_grad_mu);
    s.toon_grad_in = tables;
    s.toon_grad_has = true;
    s.toon_grad_uploaded = false;
    s.toon_grad_valid = false;
}

bool pbr_toon_grad_available() {
    return st().toon_grad_valid;
}

PbrDiagSnapshot pbr_diag_snapshot() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.diag_mu);
    return s.diag;
}

void pbr_note_diag_gbuf_seen() {
    State& s = st();
    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        ++s.diag.gbuf_seen_frames;
    }
    maybe_write_diag_json();
}

void pbr_note_diag_gbuf_meta(uint32_t draws, uint32_t draws_after, uint32_t col_id, uint32_t etc_id, uint32_t nom_id, uint32_t dep_id, const char* trigger) {
    State& s = st();
    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        s.diag.gbuf_draws = draws;
        s.diag.gbuf_draws_after_cap = draws_after;
        s.diag.gbuf_tex_ids[0] = col_id;
        s.diag.gbuf_tex_ids[1] = etc_id;
        s.diag.gbuf_tex_ids[2] = nom_id;
        s.diag.gbuf_tex_ids[3] = dep_id;
        if (trigger && trigger[0]) copy_str(s.diag.capture_trigger, sizeof s.diag.capture_trigger, trigger);
    }
    maybe_write_diag_json();
}

void pbr_note_diag_scene_tex(uint32_t scene_id) {
    State& s = st();
    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        s.diag.scene_tex_id = scene_id;
    }
}

void pbr_note_diag_tonemap(const char* hash) {
    State& s = st();
    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        ++s.diag.tonemap_hits;
        copy_str(s.diag.tonemap_hash, sizeof s.diag.tonemap_hash, hash);
    }
    maybe_write_diag_json();
}

void pbr_note_diag_skip(const char* reason) {
    State& s = st();
    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        copy_str(s.diag.last_skip, sizeof s.diag.last_skip, reason);
    }
    maybe_write_diag_json();
}

bool pbr_note_gbuffer_camera(const uint32_t* words, size_t n_words) {
    if (!words || n_words < 44) return false;
    const size_t cap = std::min<size_t>(n_words, 68);
    float f[68];
    std::memcpy(f, words, cap * sizeof(float));

    CameraInfo cam;
    bool found = false;

    // Fast path: XC2 G-Buffer scene camera UBO (vp_c3, typically 164 floats / 656 B):
    //   f[ 0..11] = View matrix V (3x4 row-major, implicit row 3 = [0,0,0,1])
    //   f[12..27] = Projection matrix P (4x4 row-major, with exact per-frame TAA jitter)
    //   f[28..43] = View-Projection matrix VP (4x4 row-major)
    //   f[44..55] = Inverse View matrix inv(V) (3x4 row-major)
    {
        bool fin = true;
        for (int i = 0; i < 44; ++i) {
            if (!std::isfinite(f[i])) { fin = false; break; }
        }
        if (fin) {
            M4 v;
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    v.at(r, c) = f[r * 4 + c];
            v.at(3, 0) = 0.0; v.at(3, 1) = 0.0; v.at(3, 2) = 0.0; v.at(3, 3) = 1.0;

            bool ortho = true;
            for (int r = 0; r < 3; ++r) {
                double len = 0.0;
                for (int c = 0; c < 3; ++c) len += v.at(r, c) * v.at(r, c);
                if (std::fabs(len - 1.0) > 0.02) { ortho = false; break; }
            }
            if (ortho) {
                const double d01 = v.at(0, 0) * v.at(1, 0) + v.at(0, 1) * v.at(1, 1) + v.at(0, 2) * v.at(1, 2);
                const double d02 = v.at(0, 0) * v.at(2, 0) + v.at(0, 1) * v.at(2, 1) + v.at(0, 2) * v.at(2, 2);
                if (std::fabs(d01) > 0.02 || std::fabs(d02) > 0.02) ortho = false;
            }
            if (ortho) {
                M4 p;
                for (int r = 0; r < 4; ++r)
                    for (int c = 0; c < 4; ++c)
                        p.at(r, c) = f[12 + r * 4 + c];
                const bool proj_ok =
                    std::fabs(std::fabs(p.at(3, 2)) - 1.0) < 0.01 &&
                    std::fabs(p.at(0, 0)) >= 0.2 && std::fabs(p.at(0, 0)) <= 8.0 &&
                    std::fabs(p.at(1, 1)) >= 0.2 && std::fabs(p.at(1, 1)) <= 8.0 &&
                    std::fabs(p.at(0, 1)) < 1e-3 && std::fabs(p.at(0, 3)) < 1e-3 &&
                    std::fabs(p.at(1, 0)) < 1e-3 && std::fabs(p.at(1, 3)) < 1e-3 &&
                    std::fabs(p.at(2, 0)) < 1e-3 && std::fabs(p.at(2, 1)) < 1e-3 &&
                    std::fabs(p.at(3, 0)) < 1e-3 && std::fabs(p.at(3, 1)) < 1e-3 &&
                    std::fabs(p.at(3, 3)) < 1e-3;
                if (proj_ok) {
                    // Cross-check VP row 3 (f[40..43]) == p(3,2) * V row 2 (f[8..11])
                    const double s32 = p.at(3, 2);
                    const bool vp_ok =
                        std::fabs(f[40] - s32 * f[8]) < 0.02 &&
                        std::fabs(f[41] - s32 * f[9]) < 0.02 &&
                        std::fabs(f[42] - s32 * f[10]) < 0.02 &&
                        std::fabs(f[43] - s32 * f[11]) < 0.05;
                    if (vp_ok) {
                        cam.valid = true;
                        cam.view = v;
                        cam.p00 = std::fabs(p.at(0, 0));
                        cam.p11 = std::fabs(p.at(1, 1));
                        cam.p22 = p.at(2, 2);
                        cam.p23 = p.at(2, 3);
                        cam.p32 = s32;
                        cam.zsgn = (s32 > 0.0) ? 1.0 : -1.0;
                        cam.jit_x = p.at(0, 2) / s32;
                        cam.jit_y = p.at(1, 2) / s32;
                        found = true;
                    }
                }
            }
        }
    }

    // Legacy fallback: upstream 68-float column-major UBO (vp=0..15, v=52..67)
    if (!found && cap >= 68) {
        M4 vp, v;
        for (int i = 0; i < 16; ++i) {
            vp.m[i] = f[i];
            v.m[i] = f[52 + i];
        }
        found = extract_camera(v, vp, cam);
    }

    if (!found) return false;
    State& s = st();
    {
        std::lock_guard<std::mutex> lk(s.cam_mu);
        s.ubo_cam = cam;
    }
    static bool s_logged_ubo_cam = false;
    if (!s_logged_ubo_cam) {
        s_logged_ubo_cam = true;
        NXLOG_I(kTag, "render-thread G-Buffer camera locked (vp_c3 3x4 V + 4x4 P, n_words=%zu p00=%.4f p11=%.4f jit=(%+.5f,%+.5f))",
                n_words, cam.p00, cam.p11, cam.jit_x, cam.jit_y);
    }
    return true;
}

void pbr_set_camera_matrices(const float view[16], const float vp[16]) {
    if (!view || !vp) return;
    M4 v, mvp;
    for (int i = 0; i < 16; ++i) {
        v.m[i] = view[i];
        mvp.m[i] = vp[i];
    }
    CameraInfo cam;
    if (!extract_camera(v, mvp, cam)) return;
    State& s = st();
    std::lock_guard<std::mutex> lk(s.cam_mu);
    s.direct_cam = cam;
}

void pbr_set_light_snapshot(const PbrLightSnapshot& snap) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.light_mu);
    s.light_snap = snap;
}

PbrLightSnapshot pbr_light_snapshot() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.light_mu);
    return s.light_snap;
}

void pbr_set_csm_snapshot(const PbrCsmSnapshot& snap) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.csm_mu);
    s.csm_snap = snap;
}

PbrCsmSnapshot pbr_csm_snapshot() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.csm_mu);
    return s.csm_snap;
}

bool pbr_capture_gbuffer(void* gfx_device, VkCommandBuffer cb,
                         VkImage col, VkFormat col_fmt,
                         VkImage etc, VkFormat etc_fmt,
                         VkImage nom, VkFormat nom_fmt,
                         VkImageView depth_view, VkImageLayout depth_layout,
                         VkExtent2D extent, int depth_mode,
                         VkImage vel, VkFormat vel_fmt,
                         VkImage sem_id) {
    st().last_captured = nullptr;
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    if (!ensure_init(dev) || !cb || !col || !etc || !nom || !depth_view || extent.width < 16 || extent.height < 16) {
        pbr_note_diag_skip("capture_bad_args");
        return false;
    }

    TargetEntry* e = get_or_create_entry(*dev, extent.width, extent.height, col_fmt, etc_fmt, nom_fmt);
    if (!e) {
        pbr_note_diag_skip("capture_alloc_fail");
        return false;
    }

    State& s = st();
    s.last_w = extent.width;
    s.last_h = extent.height;

    transition_tex(cb, e->gbuf_col, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    transition_tex(cb, e->gbuf_etc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    transition_tex(cb, e->gbuf_nom, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    VkImageCopy region = {};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {extent.width, extent.height, 1};
    vkCmdCopyImage(cb, col, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->gbuf_col.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    vkCmdCopyImage(cb, etc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->gbuf_etc.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    vkCmdCopyImage(cb, nom, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->gbuf_nom.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    transition_tex(cb, e->gbuf_col, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    transition_tex(cb, e->gbuf_etc, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    transition_tex(cb, e->gbuf_nom, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    if (vel && vel_fmt == VK_FORMAT_R16G16_SFLOAT) {
        transition_tex(cb, e->gbuf_vel, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vkCmdCopyImage(cb, vel, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->gbuf_vel.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        transition_tex(cb, e->gbuf_vel, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        e->gbuf_vel_valid = true;
    } else {
        e->gbuf_vel_valid = false;
        if (e->gbuf_vel.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            clear_tex_ro(cb, e->gbuf_vel, 0.0f, 0.0f, 0.0f, 0.0f);
        }
    }

    if (sem_id) {
        transition_tex(cb, e->gbuf_sem, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vkCmdCopyImage(cb, sem_id, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->gbuf_sem.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        transition_tex(cb, e->gbuf_sem, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        e->gbuf_sem_valid = true;
    } else {
        e->gbuf_sem_valid = false;
        if (e->gbuf_sem.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            transition_tex(cb, e->gbuf_sem, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                           VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            VkClearColorValue cv{};
            cv.uint32[0] = 0u;
            VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cb, e->gbuf_sem.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &sr);
            transition_tex(cb, e->gbuf_sem, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        }
    }

    transition_tex(cb, e->lin_depth, VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    int cam_src = 0;
    const CameraInfo cam = active_camera(&cam_src);
    const bool rev_z = (depth_mode & 1) != 0;
    const bool neg1 = (depth_mode & 2) != 0;
    DepthLinPush pc = {};
    pc.inv_size[0] = 1.0f / static_cast<float>(extent.width);
    pc.inv_size[1] = 1.0f / static_cast<float>(extent.height);
    pc.inv_size[2] = static_cast<float>(extent.width);
    pc.inv_size[3] = static_cast<float>(extent.height);
    pc.proj_zw[0] = static_cast<float>(cam.p22);
    pc.proj_zw[1] = static_cast<float>(cam.p23);
    pc.proj_zw[2] = static_cast<float>(cam.p32);
    pc.proj_zw[3] = static_cast<float>(cam.zsgn);
    pc.zmap[0] = neg1 ? 2.0f : 1.0f;
    pc.zmap[1] = neg1 ? -1.0f : 0.0f;
    pc.zmap[2] = (cam.valid && std::fabs(cam.p23) > 1e-6) ? 1.0f : 0.0f;
    pc.zmap[3] = rev_z ? 1.0f : 0.0f;
    // Keep the exact projection used for this opaque capture.
    e->depth_transform[0] = pc.zmap[2] > 0.5f ? pc.proj_zw[3] * pc.proj_zw[1] : 0.0f;
    e->depth_transform[1] = pc.zmap[0] * pc.proj_zw[2];
    e->depth_transform[2] = pc.zmap[1] * pc.proj_zw[2] - pc.proj_zw[0];
    pc.fallback_nf[0] = 0.1f;
    pc.fallback_nf[1] = 5000.0f;

    VkDescriptorSet set = s.p_lin.sets[s.p_lin.next];
    s.p_lin.next = (s.p_lin.next + 1) % PipeObj::kRing;
    write_desc_compute(dev->device(), set, {{s.nearest, {depth_view, depth_layout}}}, {e->lin_depth.img.view});

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_lin.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_lin.pl, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cb, s.p_lin.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cb, (extent.width + 7) / 8, (extent.height + 7) / 8, 1);

    transition_tex(cb, e->lin_depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        ++s.diag.gbuf_captured_frames;
        s.diag.gbuf_w = extent.width;
        s.diag.gbuf_h = extent.height;
        s.diag.gbuf_col_fmt = static_cast<int>(col_fmt);
        s.diag.gbuf_etc_fmt = static_cast<int>(etc_fmt);
        s.diag.gbuf_nom_fmt = static_cast<int>(nom_fmt);
        s.diag.depth_mode = depth_mode;
        s.diag.cam_source = cam_src;
        s.diag.cam_p00 = static_cast<float>(cam.p00);
        s.diag.cam_p11 = static_cast<float>(cam.p11);
        s.diag.cam_p22 = static_cast<float>(cam.p22);
        s.diag.cam_p23 = static_cast<float>(cam.p23);
    }
    e->surface_done = false;
    ++s.capture_gen;
    s.last_captured = e;
    maybe_write_diag_json();
    return true;
}

bool pbr_refresh_gbuffer_mrts(void* gfx_device, VkCommandBuffer cb,
                              VkImage col, VkImage etc, VkImage nom,
                              VkExtent2D extent) {
    State& s = st();
    TargetEntry* e = s.last_captured;
    if (!gfx_device || !cb || !e || !col || !etc || !nom) return false;
    if (e->w != extent.width || e->h != extent.height) return false;

    transition_tex(cb, e->gbuf_col, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    transition_tex(cb, e->gbuf_etc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    transition_tex(cb, e->gbuf_nom, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    VkImageCopy region = {};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {extent.width, extent.height, 1};
    vkCmdCopyImage(cb, col, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->gbuf_col.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    vkCmdCopyImage(cb, etc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->gbuf_etc.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    vkCmdCopyImage(cb, nom, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->gbuf_nom.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    transition_tex(cb, e->gbuf_col, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    transition_tex(cb, e->gbuf_etc, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    transition_tex(cb, e->gbuf_nom, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    return true;
}

bool pbr_note_shadow_mask_ubo(const float* fp_c3, size_t n_floats) {
    if (!fp_c3 || n_floats < 120) return false;  // need at least vec4[0..29] (120 floats = 480 B)
    // SunShadowMask fp_c3 layout (verified in 292faa92cb07ee59.frag / a299a459f92d0361.frag):
    //   vec4[4..7]   = CSM cascade 0 matrix (view-space -> UVZ)
    //   vec4[8..11]  = CSM cascade 1 matrix
    //   vec4[12..15] = CSM cascade 2 matrix
    //   vec4[29].xy  = shadow contrast (x) and shadow floor (y), lit ceiling = x + y
    float uv_scale[3] = {};
    for (int k = 0; k < 3; ++k) {
        const float* m = fp_c3 + (4 + k * 4) * 4;
        for (int i = 0; i < 16; ++i) {
            if (!std::isfinite(m[i])) return false;
        }
        if (std::fabs(m[3]) > 1e-3f || std::fabs(m[7]) > 1e-3f || std::fabs(m[11]) > 1e-3f) return false;
        const float lu = std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
        const float lv = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
        uv_scale[k] = 0.5f * (lu + lv);
        if (uv_scale[k] < 1e-5f || uv_scale[k] > 5.0f) return false;
    }
    if (!(uv_scale[0] > uv_scale[1] * 1.05f && uv_scale[1] > uv_scale[2] * 1.05f)) return false;

    State& s = st();
    for (int k = 0; k < 3; ++k) {
        std::memcpy(s.rt_csm.mat[k], fp_c3 + (4 + k * 4) * 4, sizeof(s.rt_csm.mat[k]));
    }
    const float tx = fp_c3[29 * 4 + 0];
    const float ty = fp_c3[29 * 4 + 1];
    s.rt_csm.has_tone = std::isfinite(tx) && std::isfinite(ty) && tx >= -0.05f && tx <= 1.25f &&
                        ty >= -0.05f && ty <= 1.25f && (tx + ty) >= 0.05f && (tx + ty) <= 1.25f;
    s.rt_csm.tone_contrast = s.rt_csm.has_tone ? std::clamp(tx, 0.0f, 1.0f) : 1.0f;
    s.rt_csm.tone_floor = s.rt_csm.has_tone ? std::clamp(ty, 0.0f, 1.0f) : 0.0f;
    s.rt_csm.valid = true;
    return true;
}

bool pbr_shadow_pcss_wanted() {
    const WorldOverrideLive wcfg = world_override_live();
    return wcfg.csm_enable && wcfg.shadow_pcss_enable;
}

bool pbr_capture_shadow_mask(void* gfx_device, VkCommandBuffer cb,
                             VkImage src_image, VkFormat src_format,
                             VkExtent2D extent,
                             const VkImageView csm_views[3],
                             const VkImageLayout csm_layouts[3],
                             const VkExtent2D csm_extents[3]) {
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    State& s = st();
    TargetEntry* e = s.last_captured;
    if (!ensure_init(dev) || !cb || !src_image || !e || extent.width < 16 || extent.height < 16) {
        return false;
    }

    auto copy_or_blit_in = [&](TrackedTex& dst) {
        transition_tex(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        if (extent.width == e->w && extent.height == e->h && src_format == VK_FORMAT_R8G8B8A8_UNORM) {
            VkImageCopy region = {};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.extent = {e->w, e->h, 1};
            vkCmdCopyImage(cb, src_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           dst.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        } else {
            VkImageBlit blit = {};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.srcOffsets[1] = {static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height), 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.dstOffsets[1] = {static_cast<int32_t>(e->w), static_cast<int32_t>(e->h), 1};
            vkCmdBlitImage(cb, src_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           dst.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           1, &blit, VK_FILTER_LINEAR);
        }
    };

    const WorldOverrideLive wcfg = world_override_live();
    const bool do_bilat = wcfg.csm_enable && wcfg.shadow_soft_filter && wcfg.shadow_soft_radius > 0.05f;
    const bool do_pcss  = wcfg.csm_enable && wcfg.shadow_pcss_enable;
    const bool do_filter = (do_bilat || do_pcss) && s.p_shadow_filter.pipe != VK_NULL_HANDLE;
    if (!do_filter) {
        copy_or_blit_in(e->shadow_mask);
        transition_tex(cb, e->shadow_mask, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        e->shadow_mask_valid = true;
        return false;
    }

    copy_or_blit_in(e->shadow_mask_raw);
    transition_tex(cb, e->shadow_mask_raw, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    transition_tex(cb, e->shadow_mask, VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    const bool have_csm_views = csm_views && csm_layouts && csm_extents &&
                                csm_views[0] && csm_views[1] && csm_views[2] &&
                                csm_extents[0].width >= 16 && csm_extents[1].width >= 16 && csm_extents[2].width >= 16;
    const PbrCsmSnapshot csms = pbr_csm_snapshot();
    int cam_src = 0;
    const CameraInfo cam = active_camera(&cam_src);
    const PbrLightSnapshot ls = pbr_light_snapshot();

    const uint32_t slot = s.p_shadow_filter.next;
    s.p_shadow_filter.next = (s.p_shadow_filter.next + 1) % PipeObj::kRing;

    ShadowFilterUbo sf_ubo = {};
    sf_ubo.dims[0] = static_cast<float>(e->w);
    sf_ubo.dims[1] = static_cast<float>(e->h);
    sf_ubo.dims[2] = 1.0f / static_cast<float>(e->w);
    sf_ubo.dims[3] = 1.0f / static_cast<float>(e->h);
    const float aspect = static_cast<float>(e->w) / static_cast<float>(std::max(1u, e->h));
    sf_ubo.proj_xy[0] = cam.valid ? static_cast<float>(std::fabs(cam.p32) / cam.p00) : (aspect * 0.57735f);
    sf_ubo.proj_xy[1] = cam.valid ? static_cast<float>(std::fabs(cam.p32) / cam.p11) : 0.57735f;
    sf_ubo.proj_xy[2] = static_cast<float>(cam.jit_x);
    sf_ubo.proj_xy[3] = static_cast<float>(cam.jit_y);

    const bool use_rt_csm = s.rt_csm.valid;
    s.rt_csm.valid = false;
    const bool csm_ready = have_csm_views && (use_rt_csm || csms.valid) && cam.valid;
    for (int i = 0; i < 16; ++i) {
        sf_ubo.csm_m0[i] = use_rt_csm ? s.rt_csm.mat[0][i] : csms.mat[0][i];
        sf_ubo.csm_m1[i] = use_rt_csm ? s.rt_csm.mat[1][i] : csms.mat[1][i];
        sf_ubo.csm_m2[i] = use_rt_csm ? s.rt_csm.mat[2][i] : csms.mat[2][i];
    }
    sf_ubo.csm_dist[0] = csms.dist[0];
    sf_ubo.csm_dist[1] = csms.dist[1];
    sf_ubo.csm_dist[2] = csms.dist[2];
    sf_ubo.csm_dist[3] = csm_ready ? 1.0f : 0.0f;
    sf_ubo.csm_bias[0] = csms.bias[0];
    sf_ubo.csm_bias[1] = csms.bias[1];
    sf_ubo.csm_bias[2] = csms.bias[2];
    sf_ubo.csm_bias[3] = std::clamp(wcfg.csm_normal_bias, 0.25f, 4.0f);
    for (int k = 0; k < 3; ++k) {
        const float* m = use_rt_csm ? s.rt_csm.mat[k] : csms.mat[k];
        const float lu = std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
        const float lv = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
        const float lz = std::sqrt(m[2] * m[2] + m[6] * m[6] + m[10] * m[10]);
        sf_ubo.csm_uv_scale[k] = 0.5f * (lu + lv);
        sf_ubo.csm_zdepth[k] = (csms.zdepth[k] > 1.0f) ? csms.zdepth[k] : (lz > 1e-7f ? (1.0f / lz) : 1500.0f);
        sf_ubo.csm_texel[k] = have_csm_views ? (1.0f / static_cast<float>(csm_extents[k].width)) : (1.0f / 2048.0f);
    }
    sf_ubo.csm_zdepth[3] = ls.valid ? std::clamp(ls.sun_weight, 0.0f, 1.0f) : 0.0f;
    sf_ubo.csm_uv_scale[3] = std::clamp(wcfg.csm_char_dist, 10.0f, 100.0f);
    sf_ubo.csm_texel[3] = 0.0f;

    sf_ubo.filter_params[0] = do_bilat ? std::clamp(wcfg.shadow_soft_radius, 0.5f, 4.0f) : 0.0f;
    sf_ubo.filter_params[1] = 0.015f;
    sf_ubo.filter_params[2] = 8.0f;
    sf_ubo.filter_params[3] = 1.0f;
    sf_ubo.pcss_params[0] = (do_pcss && csm_ready) ? 1.0f : 0.0f;
    sf_ubo.pcss_params[1] = std::clamp(wcfg.shadow_pcss_light_size, 0.2f, 3.0f);
    sf_ubo.pcss_params[2] = std::clamp(wcfg.shadow_csm_blend, 0.0f, 0.35f);
    sf_ubo.pcss_params[3] = std::clamp(wcfg.shadow_far_fade, 0.0f, 0.40f);
    sf_ubo.shadow_tone[0] = (use_rt_csm && s.rt_csm.has_tone) ? s.rt_csm.tone_contrast : 1.0f;
    sf_ubo.shadow_tone[1] = (use_rt_csm && s.rt_csm.has_tone) ? s.rt_csm.tone_floor : 0.0f;
    sf_ubo.shadow_tone[2] = (use_rt_csm && s.rt_csm.has_tone) ? std::clamp(s.rt_csm.tone_contrast + s.rt_csm.tone_floor, 0.05f, 1.0f) : 1.0f;
    sf_ubo.shadow_tone[3] = (use_rt_csm && s.rt_csm.has_tone) ? 1.0f : 0.0f;

    if (s.shadow_ubos[slot].mapped) {
        std::memcpy(s.shadow_ubos[slot].mapped, &sf_ubo, sizeof sf_ubo);
        dev->flush_buffer(s.shadow_ubos[slot]);
    }

    VkImageView v0 = have_csm_views ? csm_views[0] : e->lin_depth.img.view;
    VkImageView v1 = have_csm_views ? csm_views[1] : e->lin_depth.img.view;
    VkImageView v2 = have_csm_views ? csm_views[2] : e->lin_depth.img.view;
    VkImageLayout l0 = have_csm_views ? csm_layouts[0] : e->lin_depth.layout;
    VkImageLayout l1 = have_csm_views ? csm_layouts[1] : e->lin_depth.layout;
    VkImageLayout l2 = have_csm_views ? csm_layouts[2] : e->lin_depth.layout;

    VkDescriptorSet sf_set = s.p_shadow_filter.sets[slot];
    write_desc_compute(dev->device(), sf_set, {
        {s.linear,  {e->shadow_mask_raw.img.view, e->shadow_mask_raw.layout}},
        {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
        {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
        {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
        {s.nearest, {v0, l0}},
        {s.nearest, {v1, l1}},
        {s.nearest, {v2, l2}},
    }, {e->shadow_mask.img.view}, s.shadow_ubos[slot].buffer, sizeof sf_ubo);

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_shadow_filter.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_shadow_filter.pl, 0, 1, &sf_set, 0, nullptr);
    vkCmdDispatch(cb, (e->w + 7) / 8, (e->h + 7) / 8, 1);

    transition_tex(cb, e->shadow_mask, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                   VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
    e->shadow_mask_valid = true;

    static bool s_logged_pcss = false;
    if (!s_logged_pcss && do_pcss && csm_ready) {
        s_logged_pcss = true;
        NXLOG_I(kTag, "PCSS active on native CSM0..2 (%ux%u, %ux%u, %ux%u) src=%s tone=(%.2f,%.2f,h=%d) light_size=%.2f csm_blend=%.2f far_fade=%.2f sun_w=%.2f",
                csm_extents[0].width, csm_extents[0].height,
                csm_extents[1].width, csm_extents[1].height,
                csm_extents[2].width, csm_extents[2].height,
                use_rt_csm ? "rt_ubo" : "async_snap",
                sf_ubo.shadow_tone[0], sf_ubo.shadow_tone[1], (sf_ubo.shadow_tone[3] > 0.5f) ? 1 : 0,
                sf_ubo.pcss_params[1], sf_ubo.pcss_params[2], sf_ubo.pcss_params[3], sf_ubo.csm_zdepth[3]);
    }
    return true;
}

void pbr_copy_shadow_mask_back(void* gfx_device, VkCommandBuffer cb,
                                VkImage dst_image, VkFormat dst_format,
                                VkExtent2D extent) {
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    State& s = st();
    TargetEntry* e = s.last_captured;
    if (!ensure_init(dev) || !cb || !dst_image || !e || !e->shadow_mask_valid ||
        extent.width < 16 || extent.height < 16) {
        return;
    }

    transition_tex(cb, e->shadow_mask, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

    if (extent.width == e->w && extent.height == e->h && dst_format == VK_FORMAT_R8G8B8A8_UNORM) {
        VkImageCopy region = {};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {e->w, e->h, 1};
        vkCmdCopyImage(cb, e->shadow_mask.img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    } else {
        VkImageBlit blit = {};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32_t>(e->w), static_cast<int32_t>(e->h), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[1] = {static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height), 1};
        vkCmdBlitImage(cb, e->shadow_mask.img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1, &blit, VK_FILTER_LINEAR);
    }

    transition_tex(cb, e->shadow_mask, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

bool pbr_csm_capture_wanted() {
    static const bool env_verify = []() {
        const char* v = std::getenv("NXRT_PBR_CSM_VERIFY");
        return v && v[0] == '1';
    }();
    const PbrLookDevLive cfg = pbr_lookdev_live();
    const PbrDebugLive dbg = pbr_debug_live();
    return env_verify || dbg.debug_view == 17 || dbg.debug_view == 18 || (cfg.enabled && cfg.volumetric_enable);
}

void pbr_capture_csm_cascades(void* gfx_device, VkCommandBuffer cb,
                              const VkImageView views[3], const VkImageLayout layouts[3],
                              const VkExtent2D extents[3], uint32_t count) {
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    State& s = st();
    TargetEntry* e = s.last_captured;
    if (!ensure_init(dev) || !cb || !e || count < 3 || s.p_csm_copy.pipe == VK_NULL_HANDLE || e->csm_res == 0) {
        return;
    }
    for (uint32_t i = 0; i < 3; ++i) {
        if (!views[i] || extents[i].width < 16 || extents[i].height < 16) return;
    }

    for (uint32_t i = 0; i < 3; ++i) {
        transition_tex(cb, e->csm_depth[i], VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

        const uint32_t slot = s.p_csm_copy.next;
        s.p_csm_copy.next = (s.p_csm_copy.next + 1) % PipeObj::kRing;
        VkDescriptorSet set = s.p_csm_copy.sets[slot];
        write_desc_compute(dev->device(), set, {
            {s.nearest, {views[i], layouts[i]}},
        }, {e->csm_depth[i].img.view});

        CsmCopyPush pc = {};
        pc.dims[0] = static_cast<float>(e->csm_res);
        pc.dims[1] = static_cast<float>(e->csm_res);
        pc.dims[2] = 1.0f / pc.dims[0];
        pc.dims[3] = 1.0f / pc.dims[1];

        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_csm_copy.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_csm_copy.pl, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cb, s.p_csm_copy.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vkCmdDispatch(cb, (e->csm_res + 7) / 8, (e->csm_res + 7) / 8, 1);

        transition_tex(cb, e->csm_depth[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    e->csm_valid = true;

    static bool s_logged_csm_cap = false;
    if (!s_logged_csm_cap) {
        s_logged_csm_cap = true;
        NXLOG_I(kTag, "captured CSM0..2 depth maps src=(%ux%u,%ux%u,%ux%u) -> %ux%u R32_SFLOAT",
                extents[0].width, extents[0].height,
                extents[1].width, extents[1].height,
                extents[2].width, extents[2].height,
                e->csm_res, e->csm_res);
    }
}

// ---- material flags histogram ------------------------------------------------------------------------------------------------
// The game writes a "flags byte" into the alpha of the second G-Buffer target (Etc). Its low two bits are what the composite
// calls mat_id and Etc.b is the toon-row source; the byte itself is a constant the game's own model shaders emit, so the only
// honest way to learn what the values mean is to measure a real frame. While the End page switch is on, this copies that target
// back every couple of seconds and publishes the distribution in pbr_diag.json. It observes; it does not change the picture.
constexpr uint32_t kFlagsHistIntervalMs = 2000;
void flags_hist_publish(gfx::Device& dev, TargetEntry* e) {
    if (!e->etc_readback || !e->etc_readback.mapped || e->etc_readback_w == 0 || e->etc_readback_h == 0) return;
    dev.invalidate_buffer(e->etc_readback);
    const uint8_t* px = static_cast<const uint8_t*>(e->etc_readback.mapped);
    const size_t n = static_cast<size_t>(e->etc_readback_w) * static_cast<size_t>(e->etc_readback_h);
    uint32_t a_hist[256] = {}, b_hist[256] = {}, a7[8] = {}, mid[4] = {};
    // Where each value lives, for the eight that will be published: a screenshot of debug view 20 is only useful if the
    // file also says which part of the 2560x1440 frame to crop.
    struct BBox {
        uint32_t x0 = ~0u, y0 = ~0u, x1 = 0, y1 = 0, n = 0;
    };
    BBox boxes[256];
    State& s = st();
    if (s.etc_joint.size() != 256u * 256u) {
        s.etc_joint.assign(256u * 256u, 0u);
    } else {
        std::fill(s.etc_joint.begin(), s.etc_joint.end(), 0u);
    }
    std::vector<uint32_t>& joint = s.etc_joint;
    const uint32_t w = e->etc_readback_w;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t a = px[i * 4u + 3u];
        const uint8_t b = px[i * 4u + 2u];
        ++a_hist[a];
        ++b_hist[b];
        ++a7[a & 7u];
        ++mid[a & 3u];
        ++joint[(static_cast<size_t>(a) << 8) | b];
        BBox& bb = boxes[a];
        const uint32_t x = static_cast<uint32_t>(i % w);
        const uint32_t y = static_cast<uint32_t>(i / w);
        if (x < bb.x0) bb.x0 = x;
        if (y < bb.y0) bb.y0 = y;
        if (x > bb.x1) bb.x1 = x;
        if (y > bb.y1) bb.y1 = y;
        ++bb.n;
    }

    // Only the largest pairs are kept: a frame shows a handful of distinct flags values, so the joint table is sparse.
    std::vector<std::pair<uint32_t, uint32_t>> pairs;   // (count, key)
    pairs.reserve(4096);
    for (uint32_t key = 0; key < 256u * 256u; ++key) {
        if (joint[key]) pairs.emplace_back(joint[key], key);
    }
    constexpr size_t kMaxPairs = 64;
    if (pairs.size() > kMaxPairs) {
        std::partial_sort(pairs.begin(), pairs.begin() + kMaxPairs, pairs.end(),
                          [](const std::pair<uint32_t, uint32_t>& x, const std::pair<uint32_t, uint32_t>& y) {
                              return x.first > y.first;
                          });
        pairs.resize(kMaxPairs);
    } else {
        std::sort(pairs.begin(), pairs.end(),
                  [](const std::pair<uint32_t, uint32_t>& x, const std::pair<uint32_t, uint32_t>& y) {
                      return x.first > y.first;
                  });
    }
    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        ++s.diag.etc_hist_frames;
        s.diag.etc_hist_valid = true;
        s.diag.etc_hist_w = e->etc_readback_w;
        s.diag.etc_hist_h = e->etc_readback_h;
        for (int i = 0; i < 256; ++i) {
            s.diag.etc_a_hist[i] = a_hist[i];
            s.diag.etc_b_hist[i] = b_hist[i];
        }
        for (int i = 0; i < 8; ++i) s.diag.etc_a7_hist[i] = a7[i];
        for (int i = 0; i < 4; ++i) s.diag.etc_matid_hist[i] = mid[i];
        s.diag.etc_pair_count = static_cast<uint32_t>(std::min<size_t>(pairs.size(), kMaxPairs));
        for (size_t i = 0; i < kMaxPairs; ++i) {
            if (i < pairs.size()) {
                s.diag.etc_pair_a[i] = (pairs[i].second >> 8) & 0xFFu;
                s.diag.etc_pair_b[i] = pairs[i].second & 0xFFu;
                s.diag.etc_pair_n[i] = pairs[i].first;
            } else {
                s.diag.etc_pair_a[i] = s.diag.etc_pair_b[i] = s.diag.etc_pair_n[i] = 0;
            }
        }
        // Bounding boxes of the eight most frequent values, same selection order as etc_a_top so the two entries line up.
        {
            bool taken[256] = {};
            uint32_t out = 0;
            for (uint32_t k = 0; k < 8; ++k) {
                int best_v = -1;
                uint32_t best_c = 0;
                for (int v = 0; v < 256; ++v) {
                    if (taken[v] || a_hist[v] == 0) continue;
                    if (a_hist[v] > best_c) {
                        best_c = a_hist[v];
                        best_v = v;
                    }
                }
                if (best_v < 0) break;
                taken[best_v] = true;
                const BBox& bb = boxes[best_v];
                s.diag.etc_bbox_a[out] = static_cast<uint32_t>(best_v);
                s.diag.etc_bbox_x0[out] = bb.x0;
                s.diag.etc_bbox_y0[out] = bb.y0;
                s.diag.etc_bbox_x1[out] = bb.x1;
                s.diag.etc_bbox_y1[out] = bb.y1;
                s.diag.etc_bbox_n[out] = bb.n;
                ++out;
            }
            for (uint32_t k = out; k < 8; ++k) {
                s.diag.etc_bbox_a[k] = s.diag.etc_bbox_x0[k] = s.diag.etc_bbox_y0[k] = 0;
                s.diag.etc_bbox_x1[k] = s.diag.etc_bbox_y1[k] = s.diag.etc_bbox_n[k] = 0;
            }
            s.diag.etc_bbox_count = out;
        }
    }

    uint32_t top_v[6] = {}, top_c[6] = {};
    for (int v = 0; v < 256; ++v) {
        const uint32_t c = a_hist[v];
        for (int k = 0; k < 6; ++k) {
            if (c > top_c[k]) {
                for (int j = 5; j > k; --j) {
                    top_c[j] = top_c[j - 1];
                    top_v[j] = top_v[j - 1];
                }
                top_c[k] = c;
                top_v[k] = static_cast<uint32_t>(v);
                break;
            }
        }
    }
    NXLOG_I(kTag,
            "flags histogram %ux%u: mat_id(flags&3)=%u/%u/%u/%u  top Etc.a = %u:%u %u:%u %u:%u %u:%u %u:%u %u:%u",
            e->etc_readback_w, e->etc_readback_h,
            mid[0], mid[1], mid[2], mid[3],
            top_v[0], top_c[0], top_v[1], top_c[1], top_v[2], top_c[2],
            top_v[3], top_c[3], top_v[4], top_c[4], top_v[5], top_c[5]);
    maybe_write_diag_json(true);
}

void flags_hist_tick(gfx::Device& dev, VkCommandBuffer cb, TargetEntry* e, const PbrDebugLive& dbg,
                     uint64_t serial, uint64_t completed) {
    if (!e || !cb) return;
    State& s = st();
    if (dev.device_lost()) return;
    if (e->histogram.retire(completed) && dbg.flags_hist) flags_hist_publish(dev, e);
    if (!dbg.flags_hist || e->histogram.serial || !serial) return;
    // Publication decodes bytes 2 and 3 of tightly packed RGBA8 texels.
    if (e->etc_fmt != VK_FORMAT_R8G8B8A8_UNORM && e->etc_fmt != VK_FORMAT_R8G8B8A8_SRGB &&
        e->etc_fmt != VK_FORMAT_R8G8B8A8_UINT) return;

    const auto now = std::chrono::steady_clock::now();
    if (s.has_flags_hist_req &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - s.last_flags_hist_req).count() <
            static_cast<long long>(kFlagsHistIntervalMs)) {
        return;
    }

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(e->w) * static_cast<VkDeviceSize>(e->h) * 4u;
    if (!e->etc_readback || e->etc_readback.size < bytes) {
        if (e->etc_readback) {
            dev.destroy_buffer(e->etc_readback);
            e->etc_readback = gfx::Buffer{};
        }
        if (dev.create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, gfx::MemoryUse::Readback, &e->etc_readback,
                              "pbr_etc_readback") != VK_SUCCESS) {
            pbr_note_diag_skip("flags_hist_alloc_fail");
            return;
        }
    }

    transition_tex(cb, e->gbuf_etc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkBufferImageCopy region = {};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {e->w, e->h, 1};
    vkCmdCopyImageToBuffer(cb, e->gbuf_etc.img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e->etc_readback.buffer, 1,
                           &region);
    transition_tex(cb, e->gbuf_etc, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    e->etc_readback_w = e->w;
    e->etc_readback_h = e->h;
    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &host, 0, nullptr, 0, nullptr);
    e->histogram.serial = serial;
    s.last_flags_hist_req = now;
    s.has_flags_hist_req = true;
}

void probe_retire_completed(gfx::Device& dev, uint64_t completed) {
    State& s = st();
    if (dev.device_lost()) return;
    if (s.probe_inflight.retire(completed)) {
        if (s.probe_buf && s.probe_buf.mapped) {
            dev.invalidate_buffer(s.probe_buf);
            float out[32] = {};
            std::memcpy(out, s.probe_buf.mapped, sizeof out);
            std::lock_guard<std::mutex> lk(s.probe_mu);
            if (s.probe_res.request_id == s.probe_inflight_id) {
                s.probe_res.valid = true;
                s.probe_res.pending = false;
                s.probe_res.stale = false;
                s.probe_res.capture_gen = s.probe_inflight_cap_gen;
                s.probe_res.scene_w = s.probe_inflight_sw;
                s.probe_res.scene_h = s.probe_inflight_sh;
                s.probe_res.gbuf_w = s.probe_inflight_gw;
                s.probe_res.gbuf_h = s.probe_inflight_gh;
                s.probe_res.qx = s.probe_inflight_qx;
                s.probe_res.qy = s.probe_inflight_qy;
                s.probe_res.col_rgb[0] = out[0];
                s.probe_res.col_rgb[1] = out[1];
                s.probe_res.col_rgb[2] = out[2];
                s.probe_res.nom_xyz[0] = out[8];
                s.probe_res.nom_xyz[1] = out[9];
                s.probe_res.nom_xyz[2] = out[10];
                s.probe_res.lin_depth = out[11];
                s.probe_res.r0 = out[12];
                s.probe_res.m0 = out[13];
                s.probe_res.r1 = out[14];
                s.probe_res.m1 = out[15];
                s.probe_res.flags = static_cast<uint32_t>(std::max(0.0f, out[16] + 0.5f));
                s.probe_res.etc_b = static_cast<uint32_t>(std::max(0.0f, out[17] + 0.5f));
                s.probe_res.mat_id = static_cast<uint32_t>(std::max(0.0f, out[18] + 0.5f));
                s.probe_res.sem_id = static_cast<uint32_t>(std::max(0.0f, out[44] + 0.5f));
                s.probe_res.matched_rule = static_cast<int>(std::floor(out[19] + 0.5f));
                s.probe_res.gbuf_x = static_cast<uint32_t>(std::max(0.0f, out[20] + 0.5f));
                s.probe_res.gbuf_y = static_cast<uint32_t>(std::max(0.0f, out[21] + 0.5f));
                s.probe_res.scene_x = static_cast<uint32_t>(std::max(0.0f, out[22] + 0.5f));
                s.probe_res.scene_y = static_cast<uint32_t>(std::max(0.0f, out[23] + 0.5f));
                s.probe_res.probe_ao = out[25];
                s.probe_res.probe_wet = out[26];
                s.probe_res.energy_final = out[27];
                s.probe_res.energy_base = out[28];
                s.probe_res.energy_indirect = out[29];
                s.probe_res.energy_spec = out[30];
                s.probe_res.energy_atmo = out[31];
                const WorldEnvDebugSnapshot env = world_env_debug_snapshot();
                s.probe_res.env_valid = env.valid;
                s.probe_res.map_id = env.map_id;
                s.probe_res.weather_id = env.current_weather_id;
                s.probe_res.weather_slot = env.current_slot;
                s.probe_res.time_hour = env.hour;
                s.probe_res.time_minute = env.minute;
                copy_str(s.probe_res.map_name, sizeof s.probe_res.map_name, env.map_name);
                copy_str(s.probe_res.map_res, sizeof s.probe_res.map_res, env.map_res);
                copy_str(s.probe_res.status, sizeof s.probe_res.status, "ok");
            }
        }
    }
}

ProbeJob probe_dequeue_job(VkExtent2D scene_extent, uint64_t serial) {
    State& s = st();
    ProbeJob job;
    if (s.probe_inflight.serial || !serial || !s.probe_buf) return job;
    {
        std::lock_guard<std::mutex> lk(s.probe_mu);
        if (!s.probe_has_req) return job;
        job.active = true;
        job.req_id = s.probe_req_id;
        job.qx = s.probe_req_qx;
        job.qy = s.probe_req_qy;
        s.probe_has_req = false;
    }
    job.sw = static_cast<float>(std::max(1u, scene_extent.width));
    job.sh = static_cast<float>(std::max(1u, scene_extent.height));
    job.px = std::clamp(std::floor(job.qx * job.sw), 0.0f, job.sw - 1.0f);
    job.py = std::clamp(std::floor(job.qy * job.sh), 0.0f, job.sh - 1.0f);
    job.u = (job.px + 0.5f) / job.sw;
    job.v = (job.py + 0.5f) / job.sh;
    return job;
}

void probe_dispatch(gfx::Device& dev, VkCommandBuffer cb, TargetEntry* e,
                    const ProbeJob& job,
                    VkImageView scene_color, VkImageLayout scene_layout,
                    const TrackedTex& gi_ao, const TrackedTex& cs_tex,
                    const TrackedTex& ssr_tex, const TrackedTex& sky_probe_tex,
                    const TrackedTex& out_color_tex,
                    VkExtent2D scene_extent, uint32_t cslot, uint64_t serial) {
    State& s = st();
    if (!job.active || !e || !cb || dev.device_lost() || !s.probe_buf) return;

    // Synchronize COMPOSITE_COMP's stage writeback (data[8..10]) into s.probe_buf before PROBE_COMP reads it.
    VkMemoryBarrier2 ssbo_mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    ssbo_mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    ssbo_mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    ssbo_mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    ssbo_mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    VkDependencyInfo ssbo_di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    ssbo_di.memoryBarrierCount = 1;
    ssbo_di.pMemoryBarriers = &ssbo_mb;
    vkCmdPipelineBarrier2(cb, &ssbo_di);

    ProbePush ppc = {};
    ppc.uv_dims[0] = job.u;
    ppc.uv_dims[1] = job.v;
    ppc.uv_dims[2] = static_cast<float>(e->w);
    ppc.uv_dims[3] = static_cast<float>(e->h);
    ppc.scene_info[0] = job.sw;
    ppc.scene_info[1] = job.sh;
    ppc.scene_info[2] = 0.0f;
    ppc.scene_info[3] = 0.0f;

    VkDescriptorSet pset = s.p_probe.sets[s.p_probe.next];
    s.p_probe.next = (s.p_probe.next + 1) % PipeObj::kRing;
    write_desc_compute(dev.device(), pset, {
        {s.nearest, {e->gbuf_col.img.view, e->gbuf_col.layout}},
        {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
        {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
        {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
        {s.nearest, {scene_color, scene_layout}},
        {s.linear, {gi_ao.img.view, gi_ao.layout}},
        {s.linear, {cs_tex.img.view, cs_tex.layout}},
        {s.linear, {ssr_tex.img.view, ssr_tex.layout}},
        {s.nearest, {sky_probe_tex.img.view, sky_probe_tex.layout}},
        {s.nearest, {out_color_tex.img.view, out_color_tex.layout}},
        {s.nearest, {e->gbuf_sem.img.view, e->gbuf_sem.layout}},
    }, {}, s.comp_ubos[cslot].buffer, sizeof(CompUbo), s.probe_buf.buffer, s.probe_buf.size);

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_probe.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_probe.pl, 0, 1, &pset, 0, nullptr);
    vkCmdPushConstants(cb, s.p_probe.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof ppc, &ppc);
    vkCmdDispatch(cb, 1, 1, 1);

    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    host.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &host, 0, nullptr, 0, nullptr);

    s.probe_inflight.serial = serial;
    s.probe_inflight_id = job.req_id;
    s.probe_inflight_cap_gen = s.capture_gen;
    s.probe_inflight_sw = scene_extent.width;
    s.probe_inflight_sh = scene_extent.height;
    s.probe_inflight_gw = e->w;
    s.probe_inflight_gh = e->h;
    s.probe_inflight_qx = job.qx;
    s.probe_inflight_qy = job.qy;
}

// ---- §1122 Three-Rate Fullscreen Statistics Probe (on-demand 2-phase compute + async readback) -----------------------------------
struct StatsJob {
    bool active = false;
    uint32_t req_id = 0;
    char tag[64] = {};
};

std::filesystem::path three_rate_base_dir() {
    const std::string save_dir = config_get_str("fs", "save_dir", "");
    if (!save_dir.empty()) {
        std::filesystem::path p(save_dir);
        return p.parent_path().empty() ? p : p.parent_path();
    }
    return std::filesystem::path("work");
}

void write_three_rate_json(const PbrThreeRateRaw& raw, const PbrThreeRateResult& res,
                           const WorldEnvDebugSnapshot& env, std::string* out_path_str) {
    const auto base = three_rate_base_dir();
    const auto dir = base / "three_rate";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    auto now_t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm_v{};
#ifdef _WIN32
    localtime_s(&tm_v, &now_t);
#else
    localtime_r(&now_t, &tm_v);
#endif
    char ts[32];
    std::snprintf(ts, sizeof ts, "%04d%02d%02d-%02d%02d%02d",
                  tm_v.tm_year + 1900, tm_v.tm_mon + 1, tm_v.tm_mday,
                  tm_v.tm_hour, tm_v.tm_min, tm_v.tm_sec);
    const char* map_stem = (env.valid && env.map_res[0]) ? env.map_res : "unknown";
    char fname[128];
    std::snprintf(fname, sizeof fname, "%s_w%u_%s.json", map_stem, env.current_weather_id, ts);
    const auto hist_path = dir / fname;
    const auto latest_path = base / "pbr_three_rate_latest.json";

    auto sum_fp = [&](uint32_t idx) -> double {
        const uint64_t lo = raw.u[104u + idx * 2u];
        const uint64_t hi = raw.u[104u + idx * 2u + 1u];
        return static_cast<double>((hi << 32) | lo) / 256.0;
    };
    const uint32_t total = std::max(raw.u[0], 1u);
    const uint32_t opaque = std::max(raw.u[2], 1u);

    // Top 12 flags & top 16 toon rows
    std::vector<std::pair<uint32_t, uint32_t>> top_flags, top_trows;
    for (uint32_t i = 0; i < 256u; ++i) {
        if (raw.flags_hist[i] > 0u) top_flags.push_back({raw.flags_hist[i], i});
        if (raw.trow_hist[i] > 0u) top_trows.push_back({raw.trow_hist[i], i});
    }
    std::sort(top_flags.begin(), top_flags.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::sort(top_trows.begin(), top_trows.end(), [](auto& a, auto& b) { return a.first > b.first; });

    auto fmt_pairs = [&](const std::vector<std::pair<uint32_t, uint32_t>>& v, size_t cap, uint32_t denom) {
        std::string out = "[";
        const size_t n = std::min(v.size(), cap);
        for (size_t i = 0; i < n; ++i) {
            char b[96];
            std::snprintf(b, sizeof b, "%s{\"val\":%u,\"hex\":\"0x%02x\",\"px\":%u,\"pct\":%.3f}",
                          i ? "," : "", v[i].second, v[i].second, v[i].first,
                          100.0 * static_cast<double>(v[i].first) / static_cast<double>(std::max(denom, 1u)));
            out += b;
        }
        out += "]";
        return out;
    };

    const std::string flags_json = fmt_pairs(top_flags, 16, total);
    const std::string trows_json = fmt_pairs(top_trows, 16, std::max(raw.u[44], 1u));

    auto write_one = [&](const std::filesystem::path& dst) {
        const auto tmp = dst.string() + ".tmp";
        FILE* f = std::fopen(tmp.c_str(), "wb");
        if (!f) return false;
        std::fprintf(f,
            "{\n"
            "  \"schema\": \"xc2.three_rate.v1\",\n"
            "  \"timestamp\": \"%s\",\n"
            "  \"tag\": \"%s\",\n"
            "  \"resolution\": [%u, %u],\n"
            "  \"context\": {\n"
            "    \"map_id\": %u, \"map_res\": \"%s\", \"map_name\": \"%s\",\n"
            "    \"weather_id\": %u, \"time\": \"%02d:%02d\",\n"
            "    \"stage1_ran\": %s, \"takeover_active\": %s, \"has_live_rt1\": %s\n"
            "  },\n"
            "  \"coverage\": {\n"
            "    \"total_px\": %u, \"opaque_px\": %u, \"sky_px\": %u,\n"
            "    \"opaque_pct\": %.3f, \"sky_pct\": %.3f,\n"
            "    \"takeover_of_opaque_pct\": %.3f,\n"
            "    \"mat_class_px\": [%u, %u, %u, %u, %u, %u],\n"
            "    \"mat_class_pct_of_opaque\": [%.3f, %.3f, %.3f, %.3f, %.3f],\n"
            "    \"late_depth_fg_px\": %u, \"late_depth_fg_pct\": %.3f,\n"
            "    \"fwd_changed_opaque_px\": %u, \"fwd_changed_opaque_pct\": %.3f,\n"
            "    \"fwd_emissive_added_px\": %u, \"fwd_emissive_added_pct\": %.3f,\n"
            "    \"ssgi_miskip_z150_px\": %u, \"ssgi_miskip_z150_pct\": %.3f,\n"
            "    \"ssgi_bad_nom_px\": %u,\n"
            "    \"cluster_lit_pct\": %.3f, \"cluster_gt8_pct\": %.3f, \"cluster_avg_lights\": %.2f,\n"
            "    \"ssr_eligible_px\": %u, \"ssr_hit_px\": %u, \"ssr_hit_of_elig_pct\": %.3f,\n"
            "    \"xegtao_active_pct\": %.3f, \"ssgi_active_pct\": %.3f, \"cs_active_pct\": %.3f,\n"
            "    \"froxel_active_pct\": %.3f, \"live_rt1_pct\": %.3f, \"s1_rt1_px\": %u, \"live_rt1_px\": %u\n"
            "  },\n"
            "  \"utilization\": {\n"
            "    \"m1_world_eligible_px\": %u, \"m1_matched_pct\": %.3f, \"m1_unmatched_pct\": %.3f,\n"
            "    \"m1_rule_px\": [%u, %u, %u, %u, %u, %u, %u, %u],\n"
            "    \"m1_rule_pct\": [%.3f, %.3f, %.3f, %.3f, %.3f, %.3f, %.3f, %.3f],\n"
            "    \"m1_flags1_b0_px\": %u, \"m1_rule1_wood_band_px\": %u, \"m1_rule1_wood_band_pct\": %.3f,\n"
            "    \"m1_mean_abs_dr\": %.4f, \"m1_mean_abs_dm\": %.4f,\n"
            "    \"m3_char_px\": %u, \"m3_c3_px\": %u, \"m3_char_pct\": %.3f,\n"
            "    \"m3_submat_px\": [%u, %u, %u, %u, %u],\n"
            "    \"m3_submat_pct\": [%.3f, %.3f, %.3f, %.3f, %.3f],\n"
            "    \"m3_hair_by_flag_px\": %u, \"m3_hair_by_row_px\": %u,\n"
            "    \"m3_skin_by_row_px\": %u, \"m3_skin_by_rgb_px\": %u, \"m3_skin_by_rgb_pct\": %.3f,\n"
            "    \"m3_crystal_px\": %u,\n"
            "    \"m4_wet_pct\": %.3f, \"m4_native_wet_px\": %u, \"m4_rock_tri_pct\": %.3f,\n"
            "    \"m4_foliage_pct\": %.3f, \"m4_micro_nom_px\": %u,\n"
            "    \"gbuf_ao_used_pct\": %.3f, \"gbuf_emissive_used_pct\": %.3f,\n"
            "    \"gbuf_speccol_used_pct\": %.3f, \"gbuf_etc_b_nz_px\": %u,\n"
            "    \"unique_flags\": %u, \"unique_toon_rows\": %u,\n"
            "    \"sem_valid_pct\": %.3f,\n"
            "    \"sem_id_px\": [%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u],\n"
            "    \"sem_id_pct\": [%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f],\n"
            "    \"top_flags\": %s,\n"
            "    \"top_toon_rows\": %s\n"
            "  },\n"
            "  \"visual_contribution\": {\n"
            "    \"y_orig_opaque_mean\": %.5f, \"y_s1_opaque_mean\": %.5f,\n"
            "    \"y_scene_all_mean\": %.5f, \"y_s2_all_mean\": %.5f, \"y_final_all_mean\": %.5f,\n"
            "    \"y_s1_rt1_mean\": %.6f, \"y_live_rt1_mean\": %.6f,\n"
            "    \"s1_rel_delta_pct\": %.3f, \"s1_gt5_pct\": %.3f, \"s1_gt15_pct\": %.3f,\n"
            "    \"s1_cls_delta_pct\": [%.3f, %.3f, %.3f, %.3f, %.3f],\n"
            "    \"s1_m1_hit_abs_dy_mean\": %.5f, \"s1_m1_unmatched_abs_dy_mean\": %.5f,\n"
            "    \"fwd_opaque_abs_dy_mean\": %.5f,\n"
            "    \"s2_rel_delta_pct\": %.3f, \"s2_gt5_pct\": %.3f, \"s2_gt15_px\": %u,\n"
            "    \"bloom_rel_delta_pct\": %.3f, \"bloom_gt5_pct\": %.3f, \"bloom_on_rt1_dy_mean\": %.5f, \"bloom_non_rt1_dy_mean\": %.5f,\n"
            "    \"sky_orig_y_mean\": %.5f, \"sky_scene_y_mean\": %.5f,\n"
            "    \"xegtao_mean_dark_pct\": %.3f, \"ssgi_mean_y\": %.5f, \"ssr_mean_y\": %.5f,\n"
            "    \"cs_mean_dark_pct\": %.3f, \"froxel_mean_1mtrans\": %.5f, \"froxel_mean_inscat_y\": %.5f,\n"
            "    \"overexp_gt2_pct\": %.3f, \"overexp_gt4_px\": %u, \"nan_inf_px\": %u,\n"
            "    \"y_final_p05\": %.5f, \"y_final_p50\": %.5f, \"y_final_p95\": %.5f,\n"
            "    \"s2_near_gt5_pct\": %.3f, \"s2_far_gt5_pct\": %.3f\n"
            "  }\n"
            "}\n",
            ts, res.tag, res.scene_w, res.scene_h,
            env.map_id, map_stem, env.map_name,
            env.current_weather_id, env.hour, env.minute,
            res.stage1_ran ? "true" : "false", res.takeover_active ? "true" : "false", res.has_live_rt1 ? "true" : "false",
            raw.u[0], raw.u[2], raw.u[1],
            res.opaque_pct, res.sky_pct,
            res.takeover_of_opaque_pct,
            raw.u[3], raw.u[4], raw.u[5], raw.u[6], raw.u[7], raw.u[8],
            res.mat_class_pct[0], res.mat_class_pct[1], res.mat_class_pct[2], res.mat_class_pct[3], res.mat_class_pct[4],
            raw.u[13], res.late_depth_fg_pct,
            raw.u[14], res.fwd_changed_opaque_pct,
            raw.u[15], res.fwd_emissive_added_pct,
            raw.u[16], res.ssgi_miskip_z150_pct,
            raw.u[17],
            res.cluster_lit_pct, res.cluster_gt8_pct, res.cluster_avg_lights,
            raw.u[22], raw.u[23], res.ssr_hit_of_elig_pct,
            res.xegtao_active_pct, res.ssgi_active_pct, res.cs_active_pct,
            res.froxel_active_pct, res.live_rt1_pct, raw.u[28], raw.u[27],
            raw.u[32], res.m1_matched_pct, res.m1_unmatched_pct,
            raw.u[33], raw.u[34], raw.u[35], raw.u[36], raw.u[37], raw.u[38], raw.u[39], raw.u[40],
            res.m1_rule_pct[0], res.m1_rule_pct[1], res.m1_rule_pct[2], res.m1_rule_pct[3],
            res.m1_rule_pct[4], res.m1_rule_pct[5], res.m1_rule_pct[6], res.m1_rule_pct[7],
            raw.u[42], raw.u[43], res.m1_rule1_wood_band_pct,
            sum_fp(31) / std::max(raw.u[32], 1u), sum_fp(32) / std::max(raw.u[32], 1u),
            raw.u[44], raw.u[45], res.m3_char_pct,
            raw.u[46], raw.u[47], raw.u[48], raw.u[49], raw.u[50],
            res.m3_submat_pct[0], res.m3_submat_pct[1], res.m3_submat_pct[2], res.m3_submat_pct[3], res.m3_submat_pct[4],
            raw.u[51], raw.u[52],
            raw.u[53], raw.u[54], res.m3_skin_by_rgb_pct,
            raw.u[55],
            res.m4_wet_pct, raw.u[57], res.m4_rock_tri_pct,
            res.m4_foliage_pct, raw.u[60],
            res.gbuf_ao_used_pct, res.gbuf_emissive_used_pct,
            res.gbuf_speccol_used_pct, raw.u[64],
            res.unique_flags, res.unique_toon_rows,
            res.sem_valid_pct,
            raw.u[180], raw.u[181], raw.u[182], raw.u[183], raw.u[184], raw.u[185],
            raw.u[186], raw.u[187], raw.u[188], raw.u[189], raw.u[190], raw.u[191],
            raw.u[192], raw.u[193], raw.u[194], raw.u[195], raw.u[196], raw.u[197],
            res.sem_id_pct[0], res.sem_id_pct[1], res.sem_id_pct[2], res.sem_id_pct[3], res.sem_id_pct[4], res.sem_id_pct[5],
            res.sem_id_pct[6], res.sem_id_pct[7], res.sem_id_pct[8], res.sem_id_pct[9], res.sem_id_pct[10], res.sem_id_pct[11],
            res.sem_id_pct[12], res.sem_id_pct[13], res.sem_id_pct[14], res.sem_id_pct[15], res.sem_id_pct[16], res.sem_id_pct[17],
            flags_json.c_str(), trows_json.c_str(),
            res.y_orig_mean, res.y_s1_mean,
            res.y_scene_mean, res.y_s2_mean, res.y_final_mean,
            res.y_s1_rt1_mean, res.y_live_rt1_mean,
            res.s1_rel_delta_pct, res.s1_gt5_pct, res.s1_gt15_pct,
            res.s1_cls_delta_pct[0], res.s1_cls_delta_pct[1], res.s1_cls_delta_pct[2], res.s1_cls_delta_pct[3], res.s1_cls_delta_pct[4],
            sum_fp(15) / std::max(raw.u[32] - raw.u[41], 1u), sum_fp(16) / std::max(raw.u[41], 1u),
            sum_fp(17) / opaque,
            res.s2_rel_delta_pct, res.s2_gt5_pct, raw.u[68],
            res.bloom_rel_delta_pct, res.bloom_gt5_pct,
            sum_fp(20) / std::max(raw.u[27], 1u), sum_fp(21) / std::max(total - raw.u[27], 1u),
            res.sky_orig_y_mean, res.sky_scene_y_mean,
            res.xegtao_mean_dark_pct, res.ssgi_mean_y, res.ssr_mean_y,
            res.cs_mean_dark_pct, sum_fp(27) / total, sum_fp(28) / total,
            res.overexp_gt2_pct, raw.u[75], raw.u[76],
            res.y_final_p05, res.y_final_p50, res.y_final_p95,
            res.s2_near_gt5_pct, res.s2_far_gt5_pct);
        std::fclose(f);
        std::error_code rec;
        std::filesystem::rename(tmp, dst, rec);
        if (rec) {
            std::filesystem::remove(dst, rec);
            std::filesystem::rename(tmp, dst, rec);
        }
        return !rec;
    };

    write_one(hist_path);
    write_one(latest_path);
    if (out_path_str) *out_path_str = hist_path.string();
}

void stats_retire_completed(gfx::Device& dev, uint64_t completed) {
    State& s = st();
    if (dev.device_lost()) return;
    if (!s.stats_inflight.retire(completed)) return;
    if (!s.stats_rb_buf || !s.stats_rb_buf.mapped) return;

    dev.invalidate_buffer(s.stats_rb_buf);
    PbrThreeRateRaw raw{};
    std::memcpy(&raw, s.stats_rb_buf.mapped, sizeof raw);

    auto pct = [](uint32_t num, uint32_t den) -> float {
        return den > 0u ? static_cast<float>(100.0 * static_cast<double>(num) / static_cast<double>(den)) : 0.0f;
    };
    auto sum_fp = [&](uint32_t idx) -> double {
        const uint64_t lo = raw.u[104u + idx * 2u];
        const uint64_t hi = raw.u[104u + idx * 2u + 1u];
        return static_cast<double>((hi << 32) | lo) / 256.0;
    };

    const uint32_t total = raw.u[0];
    const uint32_t sky = raw.u[1];
    const uint32_t opaque = raw.u[2];
    const uint32_t m1_elig = raw.u[32];
    const uint32_t m3_char = raw.u[44];

    PbrThreeRateResult res{};
    res.valid = (total > 0u);
    res.pending = false;
    res.request_id = s.stats_inflight_id;
    res.scene_w = s.stats_inflight_sw;
    res.scene_h = s.stats_inflight_sh;
    res.stage1_ran = s.stats_inflight_s1;
    res.takeover_active = s.stats_inflight_takeover;
    res.has_live_rt1 = s.stats_inflight_live_rt1;
    copy_str(res.tag, sizeof res.tag, s.stats_inflight_tag);

    res.opaque_pct = pct(opaque, total);
    res.sky_pct = pct(sky, total);
    res.takeover_of_opaque_pct = pct(raw.u[30], opaque);
    for (int i = 0; i < 5; ++i) res.mat_class_pct[i] = pct(raw.u[3 + i], opaque);
    res.late_depth_fg_pct = pct(raw.u[13], total);
    res.fwd_changed_opaque_pct = pct(raw.u[14], opaque);
    res.fwd_emissive_added_pct = pct(raw.u[15], total);
    res.ssgi_miskip_z150_pct = pct(raw.u[16], opaque);
    res.cluster_lit_pct = pct(raw.u[19], opaque);
    res.cluster_gt8_pct = pct(raw.u[20], opaque);
    res.cluster_avg_lights = opaque > 0u ? static_cast<float>(static_cast<double>(raw.u[21]) / opaque) : 0.0f;
    res.ssr_hit_of_elig_pct = pct(raw.u[23], raw.u[22]);
    res.xegtao_active_pct = pct(raw.u[24], opaque);
    res.ssgi_active_pct = pct(raw.u[25], opaque);
    res.cs_active_pct = pct(raw.u[26], opaque);
    res.froxel_active_pct = pct(raw.u[29], total);
    res.live_rt1_pct = pct(raw.u[27], total);

    const uint32_t m1_hit = (m1_elig >= raw.u[41]) ? (m1_elig - raw.u[41]) : 0u;
    res.m1_matched_pct = pct(m1_hit, m1_elig);
    res.m1_unmatched_pct = pct(raw.u[41], m1_elig);
    res.m1_rule1_wood_band_pct = pct(raw.u[43], m1_elig);
    for (int i = 0; i < 8; ++i) res.m1_rule_pct[i] = pct(raw.u[33 + i], m1_elig);
    res.m3_char_pct = pct(m3_char, opaque);
    for (int i = 0; i < 5; ++i) res.m3_submat_pct[i] = pct(raw.u[46 + i], m3_char);
    res.m3_skin_by_rgb_pct = pct(raw.u[54], raw.u[49]);
    res.m4_wet_pct = pct(raw.u[56], opaque);
    res.m4_rock_tri_pct = pct(raw.u[58], opaque);
    res.m4_foliage_pct = pct(raw.u[59], opaque);
    res.gbuf_emissive_used_pct = pct(raw.u[61], opaque);
    res.gbuf_ao_used_pct = pct(raw.u[62], opaque);
    res.gbuf_speccol_used_pct = pct(raw.u[63], opaque);
    for (uint32_t i = 0; i < 256u; ++i) {
        if (raw.flags_hist[i] > 0u) ++res.unique_flags;
        if (raw.trow_hist[i] > 0u) ++res.unique_toon_rows;
    }
    uint32_t sem_valid_px = 0u;
    for (uint32_t i = 0; i < 18u; ++i) {
        res.sem_id_pct[i] = pct(raw.u[180u + i], opaque);
        if (i > 0u) sem_valid_px += raw.u[180u + i];
    }
    res.sem_valid_pct = pct(sem_valid_px, opaque);

    const double d_tot = static_cast<double>(std::max(total, 1u));
    const double d_opq = static_cast<double>(std::max(opaque, 1u));
    const double d_sky = static_cast<double>(std::max(sky, 1u));
    res.y_orig_mean = static_cast<float>(sum_fp(0) / d_opq);
    res.y_s1_mean = static_cast<float>(sum_fp(1) / d_opq);
    res.y_scene_mean = static_cast<float>(sum_fp(2) / d_tot);
    res.y_s2_mean = static_cast<float>(sum_fp(4) / d_tot);
    res.y_final_mean = static_cast<float>(sum_fp(5) / d_tot);
    res.y_s1_rt1_mean = static_cast<float>(sum_fp(6) / d_tot);
    res.y_live_rt1_mean = static_cast<float>(sum_fp(7) / d_tot);
    res.s1_rel_delta_pct = (sum_fp(0) > 1e-3) ? static_cast<float>(100.0 * sum_fp(8) / sum_fp(0)) : 0.0f;
    res.s1_gt5_pct = pct(raw.u[65], opaque);
    res.s1_gt15_pct = pct(raw.u[66], opaque);
    for (int i = 0; i < 5; ++i) {
        const double cls_y = sum_fp(33u + i);
        res.s1_cls_delta_pct[i] = (cls_y > 1e-3) ? static_cast<float>(100.0 * sum_fp(10u + i) / cls_y) : 0.0f;
    }
    res.s2_rel_delta_pct = (sum_fp(2) > 1e-3) ? static_cast<float>(100.0 * sum_fp(18) / sum_fp(2)) : 0.0f;
    res.s2_gt5_pct = pct(raw.u[67], total);
    res.bloom_rel_delta_pct = (sum_fp(4) > 1e-3) ? static_cast<float>(100.0 * sum_fp(19) / sum_fp(4)) : 0.0f;
    res.bloom_gt5_pct = pct(raw.u[69], total);
    res.bloom_on_rt1_dy_mean = static_cast<float>(sum_fp(20) / static_cast<double>(std::max(raw.u[27], 1u)));
    res.bloom_non_rt1_dy_mean = static_cast<float>(sum_fp(21) / static_cast<double>(std::max(total - raw.u[27], 1u)));
    res.sky_orig_y_mean = (sky > 0u) ? static_cast<float>(sum_fp(29) / d_sky) : 0.0f;
    res.sky_scene_y_mean = (sky > 0u) ? static_cast<float>(sum_fp(30) / d_sky) : 0.0f;
    res.xegtao_mean_dark_pct = static_cast<float>(100.0 * sum_fp(22) / d_opq);
    res.ssgi_mean_y = static_cast<float>(sum_fp(23) / d_opq);
    res.ssr_mean_y = static_cast<float>(sum_fp(25) / d_opq);
    res.cs_mean_dark_pct = static_cast<float>(100.0 * sum_fp(26) / d_opq);
    res.overexp_gt2_pct = pct(raw.u[74], total);
    res.nan_inf_px = raw.u[76];
    // R1: Interpolate P05/P50/P95 from 16-bin log2(y_fin) histogram [-10..+5] in u[200..215]
    {
        uint64_t htot = 0;
        for (int b = 0; b < 16; ++b) htot += raw.u[200u + static_cast<uint32_t>(b)];
        auto hist_q = [&](double q) -> float {
            if (htot == 0) return 0.0f;
            const double target = q * static_cast<double>(htot);
            uint64_t acc = 0;
            for (int b = 0; b < 16; ++b) {
                const uint64_t c = raw.u[200u + static_cast<uint32_t>(b)];
                if (static_cast<double>(acc + c) >= target && c > 0) {
                    const double frac = (target - static_cast<double>(acc)) / static_cast<double>(c);
                    const double log2_y = -10.0 + (static_cast<double>(b) + std::clamp(frac, 0.0, 1.0)) * (15.0 / 16.0);
                    return static_cast<float>(std::exp2(log2_y));
                }
                acc += c;
            }
            return 32.0f;
        };
        res.y_final_p05 = hist_q(0.05);
        res.y_final_p50 = hist_q(0.50);
        res.y_final_p95 = hist_q(0.95);
        res.s2_near_gt5_pct = (raw.u[216] > 0u) ? pct(raw.u[217], raw.u[216]) : 0.0f;
        res.s2_far_gt5_pct  = (raw.u[218] > 0u) ? pct(raw.u[219], raw.u[218]) : 0.0f;
    }
    copy_str(res.status, sizeof res.status, "ok");

    const WorldEnvDebugSnapshot env = world_env_debug_snapshot();
    std::string out_json;
    write_three_rate_json(raw, res, env, &out_json);
    copy_str(res.json_path, sizeof res.json_path, out_json.c_str());

    {
        std::lock_guard<std::mutex> lk(s.stats_mu);
        s.stats_res = res;
    }

    NXLOG_I("pbr.stats",
            "[3-Rate Coverage] %ux%u opq=%.1f%% sky=%.1f%% takeover=%.1f%% cls=[%.1f/%.1f/%.1f/%.1f/%.1f%%] fg=%.1f%% fwd_mod=%.1f%% fwd_rt1_add=%.2f%% z150_skip=%.1f%% cl>8=%.1f%%(avg=%.1f) ssr=%.1f%% ao=%.1f%% ssgi=%.1f%%",
            res.scene_w, res.scene_h, res.opaque_pct, res.sky_pct, res.takeover_of_opaque_pct,
            res.mat_class_pct[0], res.mat_class_pct[1], res.mat_class_pct[2], res.mat_class_pct[3], res.mat_class_pct[4],
            res.late_depth_fg_pct, res.fwd_changed_opaque_pct, res.fwd_emissive_added_pct,
            res.ssgi_miskip_z150_pct, res.cluster_gt8_pct, res.cluster_avg_lights,
            res.ssr_hit_of_elig_pct, res.xegtao_active_pct, res.ssgi_active_pct);
    NXLOG_I("pbr.stats",
            "[3-Rate Utilization] M1 hit=%.1f%% miss=%.1f%% rule1_wood=%.1f%% | M3 char=%.1f%% [eye=%.1f hair=%.1f met=%.1f skin=%.1f(rgb=%.0f%%) cloth=%.1f%%] | M4 wet=%.1f%% rock=%.1f%% fol=%.1f%% | GBUF ao=%.1f%% em=%.2f%% spec=%.1f%% sem=%.1f%% uflags=%u utrow=%u",
            res.m1_matched_pct, res.m1_unmatched_pct, res.m1_rule1_wood_band_pct,
            res.m3_char_pct, res.m3_submat_pct[0], res.m3_submat_pct[1], res.m3_submat_pct[2],
            res.m3_submat_pct[3], res.m3_skin_by_rgb_pct, res.m3_submat_pct[4],
            res.m4_wet_pct, res.m4_rock_tri_pct, res.m4_foliage_pct,
            res.gbuf_ao_used_pct, res.gbuf_emissive_used_pct, res.gbuf_speccol_used_pct,
            res.sem_valid_pct, res.unique_flags, res.unique_toon_rows);
    NXLOG_I("pbr.stats",
            "[3-Rate Visual] Y[orig=%.3f s1=%.3f scn=%.3f s2=%.3f fin=%.3f] RT1[s1=%.5f live=%.5f] dS1=%.1f%%(>5:%.1f%% >15:%.1f%%) dS2=%.1f%% dBlm=%.1f%% skyDeficit[%.3f->%.3f] AOdark=%.1f%% over>2=%.2f%% NaN=%u -> %s",
            res.y_orig_mean, res.y_s1_mean, res.y_scene_mean, res.y_s2_mean, res.y_final_mean,
            res.y_s1_rt1_mean, res.y_live_rt1_mean,
            res.s1_rel_delta_pct, res.s1_gt5_pct, res.s1_gt15_pct,
            res.s2_rel_delta_pct, res.bloom_rel_delta_pct,
            res.sky_orig_y_mean, res.sky_scene_y_mean,
            res.xegtao_mean_dark_pct, res.overexp_gt2_pct, res.nan_inf_px, res.json_path);
}

StatsJob stats_dequeue_job(uint64_t serial) {
    State& s = st();
    StatsJob job;
    if (s.stats_inflight.serial || !serial) return job;
    uint64_t evals = 0;
    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        evals = s.diag.eval_frames;
    }
    std::lock_guard<std::mutex> lk(s.stats_mu);
    if (!s.stats_has_req && s.stats_env_mode > 0) {
        const auto now = std::chrono::steady_clock::now();
        if (s.stats_env_mode == 1) {
            if (!s.stats_env_fired && evals >= 90u) {
                s.stats_env_fired = true;
                s.stats_has_req = true;
                s.stats_req_id = ++s.stats_next_id;
                copy_str(s.stats_req_tag, sizeof s.stats_req_tag, "env_oneshot");
            }
        } else if (evals >= 60u && (!s.stats_env_fired ||
                   std::chrono::duration_cast<std::chrono::seconds>(now - s.stats_last_auto).count() >= s.stats_env_mode)) {
            s.stats_env_fired = true;
            s.stats_last_auto = now;
            s.stats_has_req = true;
            s.stats_req_id = ++s.stats_next_id;
            copy_str(s.stats_req_tag, sizeof s.stats_req_tag, "env_periodic");
        }
    }
    if (!s.stats_has_req) return job;
    job.active = true;
    job.req_id = s.stats_req_id;
    copy_str(job.tag, sizeof job.tag, s.stats_req_tag);
    s.stats_has_req = false;
    return job;
}

bool stats_ensure_buffers(gfx::Device& dev) {
    State& s = st();
    if (!s.stats_gpu_buf) {
        if (dev.create_buffer(sizeof(PbrThreeRateRaw),
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              gfx::MemoryUse::GpuOnly, &s.stats_gpu_buf, "pbr_stats_gpu") != VK_SUCCESS) {
            return false;
        }
    }
    if (!s.stats_rb_buf) {
        if (dev.create_buffer(sizeof(PbrThreeRateRaw),
                              VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              gfx::MemoryUse::Readback, &s.stats_rb_buf, "pbr_stats_rb") != VK_SUCCESS) {
            return false;
        }
    }
    return true;
}

void stats_dispatch_phase_a(gfx::Device& dev, VkCommandBuffer cb, TargetEntry* e, OutEntry* oe,
                            const StatsJob& job, bool stage1_ran,
                            VkImageView scene_color, VkImageLayout scene_layout,
                            VkImageView late_depth, VkImageLayout late_layout,
                            VkImageView emissive_rt1, VkImageLayout emissive_layout,
                            const TrackedTex& gi_ao, const TrackedTex& cs_tex, const TrackedTex& ssr_tex,
                            VkExtent2D scene_extent, uint32_t cslot) {
    State& s = st();
    if (!job.active || !e || !oe || !cb || dev.device_lost()) return;
    if (!stats_ensure_buffers(dev)) return;

    if (s.dummy_white_2d.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        clear_tex_ro(cb, s.dummy_white_2d, 1.0f, 1.0f, 1.0f, 1.0f);
    }

    const bool has_orig = stage1_ran && static_cast<bool>(oe->orig_hdr.img);
    const bool has_s1_out = stage1_ran && static_cast<bool>(oe->out_color.img);
    const bool has_s1_rt1 = stage1_ran && oe->emissive_written && static_cast<bool>(oe->out_emissive.img);
    const bool has_live_rt1 = (emissive_rt1 != VK_NULL_HANDLE && emissive_layout != VK_IMAGE_LAYOUT_UNDEFINED);
    if (has_s1_out && oe->out_color.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        transition_tex(cb, oe->out_color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                       VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    if (has_s1_rt1 && oe->out_emissive.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        transition_tex(cb, oe->out_emissive, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                       VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }

    vkCmdFillBuffer(cb, s.stats_gpu_buf.buffer, 0, sizeof(PbrThreeRateRaw), 0u);
    VkMemoryBarrier2 clr_mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    clr_mb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    clr_mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    clr_mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    clr_mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    VkDependencyInfo clr_di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    clr_di.memoryBarrierCount = 1;
    clr_di.pMemoryBarriers = &clr_mb;
    vkCmdPipelineBarrier2(cb, &clr_di);

    const uint32_t dslot = (stage1_ran && e->surface_takeover_active) ? (e->surface_dslot % PipeObj::kRing) : 0u;
    const VkImageView s1_rt1_v = has_s1_rt1 ? oe->out_emissive.img.view : s.dummy_white_2d.img.view;
    const VkImageLayout s1_rt1_l = has_s1_rt1 ? oe->out_emissive.layout : s.dummy_white_2d.layout;
    const VkImageView live_rt1_v = has_live_rt1 ? emissive_rt1 : s1_rt1_v;
    const VkImageLayout live_rt1_l = has_live_rt1 ? emissive_layout : s1_rt1_l;

    VkDescriptorSet dset = s.p_stats.sets[s.p_stats.next];
    s.p_stats.next = (s.p_stats.next + 1u) % PipeObj::kRing;
    write_desc_compute_ex(dev.device(), dset, {
        {s.nearest, {has_orig ? oe->orig_hdr.img.view : scene_color, has_orig ? oe->orig_hdr.layout : scene_layout}},
        {s.nearest, {has_s1_out ? oe->out_color.img.view : scene_color, has_s1_out ? oe->out_color.layout : scene_layout}},
        {s.nearest, {scene_color, scene_layout}},
        {s.nearest, {s1_rt1_v, s1_rt1_l}},
        {s.nearest, {live_rt1_v, live_rt1_l}},
        {s.nearest, {e->gbuf_col.img.view, e->gbuf_col.layout}},
        {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
        {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
        {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
        {s.nearest, {late_depth ? late_depth : e->lin_depth.img.view, late_depth ? late_layout : e->lin_depth.layout}},
        {s.linear,  {gi_ao.img.view, gi_ao.layout}},
        {s.linear,  {cs_tex.img.view, cs_tex.layout}},
        {s.linear,  {ssr_tex.img.view, ssr_tex.layout}},
        {s.linear,  {e->froxel_acc.img.view, e->froxel_acc.layout}},
        {s.nearest, {e->gbuf_sem.img.view, e->gbuf_sem.layout}},
    }, {}, {
        {s.comp_ubos[cslot].buffer, sizeof(CompUbo)},
        {s.deferred_ubos[dslot].buffer, sizeof(DeferredUbo)},
    }, {
        {s.cluster_ssbos[dslot].buffer, sizeof(PbrClusterLightsBlob)},
        {s.stats_gpu_buf.buffer, sizeof(PbrThreeRateRaw)},
    });

    StatsPush sp = {};
    sp.dims[0] = static_cast<float>(scene_extent.width);
    sp.dims[1] = static_cast<float>(scene_extent.height);
    sp.dims[2] = 1.0f / static_cast<float>(scene_extent.width);
    sp.dims[3] = 1.0f / static_cast<float>(scene_extent.height);
    sp.flags[0] = 0u; // Phase A
    sp.flags[1] = has_s1_out ? 1u : 0u;
    sp.flags[2] = has_live_rt1 ? 1u : 0u;
    sp.flags[3] = (late_depth ? 1u : 0u) |
                  ((stage1_ran && e->surface_takeover_active) ? 2u : 0u) |
                  (has_s1_rt1 ? 4u : 0u);

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_stats.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_stats.pl, 0, 1, &dset, 0, nullptr);
    vkCmdPushConstants(cb, s.p_stats.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof sp, &sp);
    vkCmdDispatch(cb, (scene_extent.width + 15u) / 16u, (scene_extent.height + 15u) / 16u, 1u);
}

void stats_dispatch_phase_b(gfx::Device& dev, VkCommandBuffer cb, TargetEntry* e, OutEntry* oe,
                            const StatsJob& job, bool stage1_ran,
                            VkImageView scene_color, VkImageLayout scene_layout,
                            const TrackedTex& final_out,
                            VkImageView emissive_rt1, VkImageLayout emissive_layout,
                            const TrackedTex& gi_ao, const TrackedTex& cs_tex, const TrackedTex& ssr_tex,
                            VkExtent2D scene_extent, uint32_t cslot, uint64_t serial) {
    State& s = st();
    if (!job.active || !e || !oe || !cb || dev.device_lost() || !s.stats_gpu_buf || !s.stats_rb_buf) return;

    // Ensure Phase A SSBO writes complete before Phase B atomic adds.
    VkMemoryBarrier2 ab_mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    ab_mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    ab_mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    ab_mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    ab_mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    VkDependencyInfo ab_di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    ab_di.memoryBarrierCount = 1;
    ab_di.pMemoryBarriers = &ab_mb;
    vkCmdPipelineBarrier2(cb, &ab_di);

    const bool has_s1_rt1 = stage1_ran && oe->emissive_written && static_cast<bool>(oe->out_emissive.img);
    const bool has_live_rt1 = (emissive_rt1 != VK_NULL_HANDLE && emissive_layout != VK_IMAGE_LAYOUT_UNDEFINED);
    const uint32_t dslot = (stage1_ran && e->surface_takeover_active) ? (e->surface_dslot % PipeObj::kRing) : 0u;
    const VkImageView s1_rt1_v = has_s1_rt1 ? oe->out_emissive.img.view : s.dummy_white_2d.img.view;
    const VkImageLayout s1_rt1_l = has_s1_rt1 ? oe->out_emissive.layout : s.dummy_white_2d.layout;
    const VkImageView live_rt1_v = has_live_rt1 ? emissive_rt1 : s1_rt1_v;
    const VkImageLayout live_rt1_l = has_live_rt1 ? emissive_layout : s1_rt1_l;

    VkDescriptorSet dset = s.p_stats.sets[s.p_stats.next];
    s.p_stats.next = (s.p_stats.next + 1u) % PipeObj::kRing;
    write_desc_compute_ex(dev.device(), dset, {
        {s.nearest, {scene_color, scene_layout}},
        {s.nearest, {oe->out_color.img.view, oe->out_color.layout}},
        {s.nearest, {final_out.img.view, final_out.layout}},
        {s.nearest, {s1_rt1_v, s1_rt1_l}},
        {s.nearest, {live_rt1_v, live_rt1_l}},
        {s.nearest, {e->gbuf_col.img.view, e->gbuf_col.layout}},
        {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
        {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
        {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
        {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
        {s.linear,  {gi_ao.img.view, gi_ao.layout}},
        {s.linear,  {cs_tex.img.view, cs_tex.layout}},
        {s.linear,  {ssr_tex.img.view, ssr_tex.layout}},
        {s.linear,  {e->froxel_acc.img.view, e->froxel_acc.layout}},
        {s.nearest, {e->gbuf_sem.img.view, e->gbuf_sem.layout}},
    }, {}, {
        {s.comp_ubos[cslot].buffer, sizeof(CompUbo)},
        {s.deferred_ubos[dslot].buffer, sizeof(DeferredUbo)},
    }, {
        {s.cluster_ssbos[dslot].buffer, sizeof(PbrClusterLightsBlob)},
        {s.stats_gpu_buf.buffer, sizeof(PbrThreeRateRaw)},
    });

    StatsPush sp = {};
    sp.dims[0] = static_cast<float>(scene_extent.width);
    sp.dims[1] = static_cast<float>(scene_extent.height);
    sp.dims[2] = 1.0f / static_cast<float>(scene_extent.width);
    sp.dims[3] = 1.0f / static_cast<float>(scene_extent.height);
    sp.flags[0] = 1u; // Phase B
    sp.flags[1] = stage1_ran ? 1u : 0u;
    sp.flags[2] = has_live_rt1 ? 1u : 0u;
    sp.flags[3] = (has_s1_rt1 ? 4u : 0u);

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_stats.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_stats.pl, 0, 1, &dset, 0, nullptr);
    vkCmdPushConstants(cb, s.p_stats.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof sp, &sp);
    vkCmdDispatch(cb, (scene_extent.width + 15u) / 16u, (scene_extent.height + 15u) / 16u, 1u);

    VkMemoryBarrier2 cp_mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    cp_mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    cp_mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    cp_mb.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    cp_mb.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    VkDependencyInfo cp_di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    cp_di.memoryBarrierCount = 1;
    cp_di.pMemoryBarriers = &cp_mb;
    vkCmdPipelineBarrier2(cb, &cp_di);

    VkBufferCopy bc = {0, 0, sizeof(PbrThreeRateRaw)};
    vkCmdCopyBuffer(cb, s.stats_gpu_buf.buffer, s.stats_rb_buf.buffer, 1, &bc);

    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &host, 0, nullptr, 0, nullptr);

    s.stats_inflight.serial = serial;
    s.stats_inflight_id = job.req_id;
    s.stats_inflight_sw = scene_extent.width;
    s.stats_inflight_sh = scene_extent.height;
    s.stats_inflight_s1 = stage1_ran;
    s.stats_inflight_takeover = (stage1_ran && e->surface_takeover_active);
    s.stats_inflight_live_rt1 = has_live_rt1;
    copy_str(s.stats_inflight_tag, sizeof s.stats_inflight_tag, job.tag);
}

void upload_static_pbr_resources(gfx::Device& dev, VkCommandBuffer cb) {
    State& s = st();
    upload_toon_grad_if_ready(dev);
    if (!s.cloud_vol_3d_uploaded && s.cloud_vol_3d.img.image && s.cloud_vol_3d_staging.buffer) {
        transition_tex(cb, s.cloud_vol_3d, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkBufferImageCopy reg = {};
        reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        reg.imageSubresource.layerCount = 1;
        reg.imageExtent = {64, 64, 64};
        vkCmdCopyBufferToImage(cb, s.cloud_vol_3d_staging.buffer, s.cloud_vol_3d.img.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        transition_tex(cb, s.cloud_vol_3d, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        s.cloud_vol_3d_uploaded = true;
    }
}

void build_comp_ubo(State& s, TargetEntry* e, const CameraInfo& cam,
                    const PbrLookDevLive& cfg, const PbrDebugLive& dbg,
                    const PbrGen2MaterialLive& mat_live, const PbrGen2LightingLive& light_live,
                    const PbrGen2CharacterLive& char_live, const PbrGen2WorldLive& world_live,
                    const PbrLightSnapshot& ls, const PbrCsmSnapshot& csms,
                    const ProbeJob& probe_job, VkExtent2D scene_extent,
                    float mul_x, float mul_y,
                    VkImageView late_depth, int late_depth_mode,
                    float stage_mode, bool froxel_ready, bool advance_smooth,
                    CompUbo& ubo, float& out_moon_eff) {
    ubo = {};
    if (late_depth) {
        std::copy_n(e->depth_transform, 3, ubo.late_depth);
        ubo.late_depth[3] = static_cast<float>(std::clamp(late_depth_mode, 0, 2));
    }
    ubo.dims[0] = static_cast<float>(scene_extent.width);
    ubo.dims[1] = static_cast<float>(scene_extent.height);
    ubo.dims[2] = 1.0f / ubo.dims[0];
    ubo.dims[3] = 1.0f / ubo.dims[1];
    ubo.proj_xy[0] = mul_x;
    ubo.proj_xy[1] = mul_y;
    ubo.proj_xy[2] = static_cast<float>(cam.jit_x);
    ubo.proj_xy[3] = static_cast<float>(cam.jit_y);
    if (cam.valid) {
        for (int c = 0; c < 3; ++c) {
            ubo.inv_v_row0[c] = static_cast<float>(cam.view.at(c, 0));
            ubo.inv_v_row1[c] = static_cast<float>(cam.view.at(c, 1));
            ubo.inv_v_row2[c] = static_cast<float>(cam.view.at(c, 2));
        }
        ubo.inv_v_row0[3] = 1.0f;
        M4 inv_v;
        if (inverse(cam.view, inv_v)) {
            ubo.inv_v_trans[0] = static_cast<float>(inv_v.at(0, 3));
            ubo.inv_v_trans[1] = static_cast<float>(inv_v.at(1, 3));
            ubo.inv_v_trans[2] = static_cast<float>(inv_v.at(2, 3));
            ubo.inv_v_trans[3] = 1.0f;
        }
    } else {
        ubo.inv_v_row0[0] = 1.0f;
        ubo.inv_v_row1[1] = 1.0f;
        ubo.inv_v_row2[2] = 1.0f;
        ubo.inv_v_row0[3] = 0.0f;
    }
    const double ce = std::cos(dbg.sun_elevation), se = std::sin(dbg.sun_elevation);
    const double ca = std::cos(dbg.sun_azimuth), sa = std::sin(dbg.sun_azimuth);
    ubo.manual_sun_ws[0] = static_cast<float>(ce * ca);
    ubo.manual_sun_ws[1] = static_cast<float>(se);
    ubo.manual_sun_ws[2] = static_cast<float>(ce * sa);
    ubo.manual_sun_ws[3] = cfg.auto_sun ? 1.0f : 0.0f;
    ubo.engine_sun_dir[0] = ls.sun_dir_ws[0];
    ubo.engine_sun_dir[1] = ls.sun_dir_ws[1];
    ubo.engine_sun_dir[2] = ls.sun_dir_ws[2];
    ubo.engine_sun_dir[3] = ls.valid ? std::clamp(ls.sun_weight, 0.0f, 1.0f) : 0.0f;
    ubo.engine_sun_col[0] = ls.sun_color[0];
    ubo.engine_sun_col[1] = ls.sun_color[1];
    ubo.engine_sun_col[2] = ls.sun_color[2];
    ubo.engine_sun_col[3] = ls.sun_intensity;
    ubo.engine_amb_col[0] = ls.ambient_color[0];
    ubo.engine_amb_col[1] = ls.ambient_color[1];
    ubo.engine_amb_col[2] = ls.ambient_color[2];
    ubo.engine_amb_col[3] = ls.valid ? 1.0f : 0.0f;
    ubo.engine_char_dir[0] = ls.char_dir_ws[0];
    ubo.engine_char_dir[1] = ls.char_dir_ws[1];
    ubo.engine_char_dir[2] = ls.char_dir_ws[2];
    const uint32_t n_pts = ls.valid ? (std::min)(ls.point_light_count, PbrLightSnapshot::kMaxPointLights) : 0u;
    ubo.engine_char_dir[3] = static_cast<float>(n_pts);
    for (uint32_t i = 0; i < n_pts; ++i) {
        const auto& pt = ls.point_lights[i];
        ubo.pt_pos_rad[i][0] = pt.pos_ws[0];
        ubo.pt_pos_rad[i][1] = pt.pos_ws[1];
        ubo.pt_pos_rad[i][2] = pt.pos_ws[2];
        ubo.pt_pos_rad[i][3] = pt.radius;
        ubo.pt_col_int[i][0] = pt.color[0];
        ubo.pt_col_int[i][1] = pt.color[1];
        ubo.pt_col_int[i][2] = pt.color[2];
        ubo.pt_col_int[i][3] = pt.intensity;
    }
    ubo.cfg0[0] = std::clamp(cfg.gtao_strength, 0.0f, 2.0f);
    ubo.cfg0[1] = std::clamp(cfg.contact_shadows_strength, 0.0f, 1.0f);
    ubo.cfg0[2] = std::clamp(cfg.toon_protection, 0.0f, 1.0f);
    ubo.cfg0[3] = std::clamp(dbg.split_x, 0.0f, 1.0f);
    ubo.cfg1[0] = static_cast<float>(std::clamp(dbg.debug_view, 0, 22));
    ubo.cfg1[1] = cfg.gtao_enable ? 1.0f : 0.0f;
    ubo.cfg1[2] = cfg.contact_shadows_enable ? 1.0f : 0.0f;
    ubo.cfg1[3] = cfg.ssgi_enable ? 1.0f : 0.0f;
    ubo.cfg2[0] = std::clamp(cfg.ssgi_strength, 0.0f, 3.0f);
    ubo.cfg2[1] = std::clamp(cfg.ssgi_saturation, 0.0f, 2.0f);
    ubo.cfg2[2] = cfg.ssr_enable ? 1.0f : 0.0f;
    ubo.cfg2[3] = std::clamp(cfg.ssr_strength, 0.0f, 2.0f);
    // R1: Evaluate Map x Weather x Time art-direction profile (6 orthogonal scalars, smoothly damped).
    static WorldProfileEngine s_world_profile_engine;
    if (pbr_world_profile_consume_reload()) {
        const bool ext = s_world_profile_engine.reload();
        NXLOG_I(kTag, "world_profiles: reloaded (external_json=%d)", ext ? 1 : 0);
    }
    const WorldEnvDebugSnapshot wp_env = world_env_debug_snapshot();
    const PbrWorldProfileSnapshot wp = s_world_profile_engine.tick(
        wp_env, world_live.enabled && world_live.world_profiles_enable, advance_smooth);
    if (advance_smooth) {
        set_pbr_world_profile_snapshot(wp);
    }

    ubo.cfg3[0] = cfg.ibl_enable ? 1.0f : 0.0f;
    ubo.cfg3[1] = std::clamp(cfg.ibl_strength * wp.ibl_cap_scale, 0.0f, 2.5f);
    ubo.cfg3[2] = probe_job.active ? probe_job.px : -1.0f;
    ubo.cfg3[3] = probe_job.active ? probe_job.py : -1.0f;
    ubo.cfg4[0] = cfg.skylight_enable ? std::clamp(cfg.skylight_strength, 0.0f, 2.0f) : 0.0f;
    ubo.cfg4[1] = std::clamp(cfg.shadow_contrast, 0.0f, 1.0f);
    ubo.cfg4[2] = cfg.legacy.atmo_enable ? 1.0f : 0.0f;
    ubo.cfg4[3] = std::clamp(cfg.legacy.atmo_strength, 0.0f, 1.5f);
    ubo.cfg5[0] = std::clamp(cfg.legacy.atmo_density, 0.05f, 3.0f);
    ubo.cfg5[1] = std::clamp(cfg.legacy.atmo_sun_halo, 0.0f, 2.5f);
    ubo.cfg5[2] = std::clamp(cfg.legacy.atmo_start_dist, 10.0f, 200.0f);
    ubo.cfg5[3] = 0.0f;
    ubo.cfg6[0] = std::clamp(cfg.legacy.relink_ao_tint, 0.0f, 1.0f);
    ubo.cfg6[1] = std::clamp(cfg.legacy.relink_shadow_tint, 0.0f, 1.0f);
    ubo.cfg6[2] = std::clamp(cfg.legacy.relink_shadow_sat, 0.8f, 1.6f);
    ubo.cfg6[3] = std::clamp(cfg.legacy.relink_terminator_sss, 0.0f, 1.5f);
    ubo.cfg7[0] = std::clamp(cfg.legacy.relink_rim_strength, 0.0f, 1.5f);
    ubo.cfg7[1] = std::clamp(cfg.legacy.relink_rim_width, 0.5f, 4.0f);
    ubo.cfg7[2] = std::clamp(cfg.legacy.relink_rough_floor, 0.04f, 0.75f);
    ubo.cfg7[3] = std::clamp(cfg.legacy.relink_metal_boost, 0.5f, 2.5f);
    ubo.cfg8[0] = cfg.eye_enable ? std::clamp(cfg.eye_strength, 0.0f, 1.5f) : 0.0f;
    ubo.cfg8[1] = std::clamp(cfg.legacy.relink_black_lift, 0.0f, 0.01f);
    ubo.cfg8[2] = e->shadow_mask_valid ? 1.0f : 0.0f;
    ubo.cfg8[3] = cfg.legacy.point_light_pbr_enable ? std::clamp(cfg.legacy.point_light_pbr_strength, 0.0f, 2.5f) : 0.0f;
    ubo.cfg9[0] = std::clamp(cfg.char_shadow_weight, 0.0f, 1.0f);
    ubo.cfg9[1] = std::clamp(cfg.char_armor_spec, 0.5f, 2.0f);
    ubo.cfg9[2] = cfg.contact_shadows_full_res ? 1.0f : 0.0f;
    const bool outdoor_night = ls.valid && ls.has_time_of_day && ls.sun_simulated &&
                               (ls.sun_dir_ws[1] > 0.08f) && (std::clamp(ls.sun_weight, 0.0f, 1.0f) < 0.25f);
    out_moon_eff = (cfg.moon_enable && outdoor_night) ? std::clamp(cfg.moon_strength, 0.0f, 2.0f) : 0.0f;
    ubo.cfg9[3] = out_moon_eff;
    ubo.cfg10[0] = std::clamp(cfg.legacy.relink_char_light_couple, 0.0f, 1.5f);
    const bool wd_on = cfg.world_detail_enable;
    ubo.cfg10[1] = wd_on ? std::clamp(cfg.macro_variation, 0.0f, 1.5f) : 0.0f;
    ubo.cfg10[2] = wd_on ? std::clamp(cfg.micro_normal_strength, 0.0f, 1.5f) : 0.0f;
    ubo.cfg10[3] = 0.0f;  // retired delight_strength (Phase B4)
    ubo.cfg11[0] = (wd_on && cfg.legacy.atmo_enable) ? std::clamp(cfg.legacy.atmo_height_fog, 0.0f, 2.0f) : 0.0f;
    ubo.cfg11[1] = wd_on ? std::clamp(cfg.crystal_refract_strength, 0.0f, 1.5f) : 0.0f;
    ubo.cfg11[2] = cfg.volumetric_enable ? std::clamp(cfg.volumetric_strength, 0.0f, 2.0f) : 0.0f;
    ubo.cfg11[3] = froxel_ready ? 1.0f : 0.0f;

    for (int i = 0; i < 16; ++i) {
        ubo.csm_m0[i] = csms.mat[0][i];
        ubo.csm_m1[i] = csms.mat[1][i];
        ubo.csm_m2[i] = csms.mat[2][i];
    }
    ubo.csm_dist[0] = csms.dist[0];
    ubo.csm_dist[1] = csms.dist[1];
    ubo.csm_dist[2] = csms.dist[2];
    ubo.csm_dist[3] = (e->csm_valid && csms.valid) ? 1.0f : 0.0f;
    ubo.csm_bias[0] = csms.bias[0];
    ubo.csm_bias[1] = csms.bias[1];
    ubo.csm_bias[2] = csms.bias[2];
    ubo.csm_bias[3] = 0.0f;
    ubo.toon_cfg[0] = (s.toon_grad_valid && cfg.toon_grad_enable) ? (dbg.toon_grad_albedo ? 2.0f : 1.0f) : 0.0f;
    ubo.toon_cfg[1] = std::clamp(cfg.toon_grad_strength, 0.0f, 1.0f);
    ubo.toon_cfg[2] = cfg.toon_grad_dlc ? 1.0f : 0.0f;
    ubo.toon_cfg[3] = std::clamp(dbg.toon_grad_day_override, -1.0f, 1.0f);
    ubo.eye_cfg2[0] = std::clamp(cfg.eye_ssr_strength, 0.0f, 2.0f);
    ubo.eye_cfg2[1] = std::clamp(cfg.eye_depth_strength, 0.0f, 2.0f);
    ubo.eye_cfg2[2] = std::clamp(cfg.eye_lid_strength, 0.0f, 2.0f);
    ubo.eye_cfg2[3] = 0.0f;
    ubo.eye_cfg3[0] = std::clamp(cfg.eye_sky_strength, 0.0f, 2.0f);
    ubo.eye_cfg3[1] = std::clamp(cfg.eye_layer_strength, 0.0f, 2.0f);
    ubo.eye_cfg3[2] = std::clamp(cfg.eye_highlight_strength, 0.0f, 2.0f);
    ubo.eye_cfg3[3] = std::fmod(static_cast<float>(s.frame_counter) * (1.0f / 60.0f), 3600.0f);

    if (cam.valid && csms.valid && ubo.inv_v_trans[3] > 0.5f) {
        static bool s_logged_csm_proj = false;
        if (!s_logged_csm_proj) {
            s_logged_csm_proj = true;
            const float px = ubo.inv_v_trans[0] - ubo.inv_v_row0[2] * 5.0f;
            const float py = ubo.inv_v_trans[1] - ubo.inv_v_row1[2] * 5.0f;
            const float pz = ubo.inv_v_trans[2] - ubo.inv_v_row2[2] * 5.0f;
            auto mul_col = [](const float m[16], float x, float y, float z, float o[4]) {
                for (int r = 0; r < 4; ++r)
                    o[r] = m[0 + r] * x + m[4 + r] * y + m[8 + r] * z + m[12 + r];
            };
            auto mul_row = [](const float m[16], float x, float y, float z, float o[4]) {
                for (int r = 0; r < 4; ++r)
                    o[r] = m[r * 4 + 0] * x + m[r * 4 + 1] * y + m[r * 4 + 2] * z + m[r * 4 + 3];
            };
            float wc[4], wr[4], vc[4], vr[4];
            mul_col(csms.mat[0], px, py, pz, wc);
            mul_row(csms.mat[0], px, py, pz, wr);
            mul_col(csms.mat[0], 0.0f, 0.0f, -5.0f, vc);
            mul_row(csms.mat[0], 0.0f, 0.0f, -5.0f, vr);
            NXLOG_I(kTag,
                    "CSM0 proj test cam=(%.2f,%.2f,%.2f) p_ws=(%.2f,%.2f,%.2f) | "
                    "WS_col=(%.4f,%.4f,%.4f,%.4f) WS_row=(%.4f,%.4f,%.4f,%.4f) | "
                    "VS_col=(%.4f,%.4f,%.4f,%.4f) VS_row=(%.4f,%.4f,%.4f,%.4f)",
                    ubo.inv_v_trans[0], ubo.inv_v_trans[1], ubo.inv_v_trans[2], px, py, pz,
                    wc[0], wc[1], wc[2], wc[3], wr[0], wr[1], wr[2], wr[3],
                    vc[0], vc[1], vc[2], vc[3], vr[0], vr[1], vr[2], vr[3]);
        }
    }

    ubo.gen2_mat_cfg[0] = mat_live.enabled ? 1.0f : 0.0f;
    ubo.gen2_mat_cfg[1] = mat_live.show_hit_mask ? 1.0f : 0.0f;
    ubo.gen2_mat_cfg[2] = static_cast<float>(std::clamp(mat_live.highlight_rule, -1, 7));
    ubo.gen2_mat_cfg[3] = static_cast<float>(mat_live.version & 0xFFFFu);
    for (uint32_t i = 0; i < PbrGen2MaterialLive::kMaxRules; ++i) {
        const PbrMatRule& r = mat_live.rules[i];
        ubo.gen2_rule_match[i][0] = r.enabled ? 1.0f : 0.0f;
        ubo.gen2_rule_match[i][1] = static_cast<float>(std::clamp(r.flags, 0, 255));
        ubo.gen2_rule_match[i][2] = r.match_etc_b ? 1.0f : 0.0f;
        ubo.gen2_rule_match[i][3] = static_cast<float>(std::clamp(r.etc_b, 0, 255));
        ubo.gen2_rule_gate[i][0] = std::clamp(r.r0_min, 0.0f, 1.0f);
        ubo.gen2_rule_gate[i][1] = std::clamp(r.r0_max, 0.0f, 1.0f);
        ubo.gen2_rule_gate[i][2] = std::clamp(r.m0_min, 0.0f, 1.0f);
        ubo.gen2_rule_gate[i][3] = std::clamp(r.m0_max, 0.0f, 1.0f);
        ubo.gen2_rule_adj[i][0] = std::clamp(r.roughness_scale, 0.25f, 3.0f);
        ubo.gen2_rule_adj[i][1] = std::clamp(r.roughness_bias, -0.95f, 0.95f);
        ubo.gen2_rule_adj[i][2] = std::clamp(r.roughness_min, 0.04f, 0.995f);
        ubo.gen2_rule_adj[i][3] = std::clamp(r.roughness_max, 0.04f, 0.995f);
        ubo.gen2_rule_ext[i][0] = std::clamp(r.metal_bias, -1.0f, 1.0f);
        ubo.gen2_rule_ext[i][1] = std::clamp(r.spec_scale, 0.0f, 4.0f);
        ubo.gen2_rule_ext[i][2] = 0.0f;
        ubo.gen2_rule_ext[i][3] = 0.0f;
    }
    ubo.gen2_light_cfg0[0] = light_live.enabled ? 1.0f : 0.0f;
    ubo.gen2_light_cfg0[1] = 0.0f;
    ubo.gen2_light_cfg0[2] = std::clamp(light_live.pt_spec_scale, 0.0f, 2.0f);
    ubo.gen2_light_cfg0[3] = 0.0f;  // retired native_light_dedup_strength (Phase B4)
    ubo.gen2_light_cfg1[0] = std::clamp(light_live.night_ambient_floor + wp.night_floor_offset, 0.0f, 0.5f);
    ubo.gen2_light_cfg1[1] = std::clamp(light_live.indoor_outdoor_blend, -1.0f, 1.0f);
    ubo.gen2_light_cfg1[2] = std::clamp(world_live.cloud_sea_shore_fog, 0.0f, 1.5f);
    ubo.gen2_light_cfg1[3] = stage_mode;

    ubo.gen2_char_cfg0[0] = char_live.enabled ? 1.0f : 0.0f;
    ubo.gen2_char_cfg0[1] = char_live.show_submat_mask ? 1.0f : 0.0f;
    ubo.gen2_char_cfg0[2] = std::clamp(char_live.skin_sss_strength, 0.0f, 1.5f);
    ubo.gen2_char_cfg0[3] = std::clamp(char_live.skin_shadow_lift, 0.0f, 1.0f);
    ubo.gen2_char_cfg1[0] = std::clamp(char_live.hair_spec_strength, 0.0f, 1.5f);
    ubo.gen2_char_cfg1[1] = std::clamp(char_live.hair_stability, 0.0f, 1.0f);
    ubo.gen2_char_cfg1[2] = std::clamp(char_live.cloth_sheen_strength, 0.0f, 1.5f);
    ubo.gen2_char_cfg1[3] = std::clamp(char_live.cloth_shadow_sat, 0.8f, 1.5f);
    ubo.gen2_char_cfg2[0] = std::clamp(char_live.armor_spec_boost, 0.5f, 2.5f);
    ubo.gen2_char_cfg2[1] = std::clamp(char_live.shadow_ramp_strength, 0.0f, 1.2f);
    ubo.gen2_char_cfg2[2] = std::clamp(char_live.rim_strength, 0.0f, 1.5f);
    ubo.gen2_char_cfg2[3] = std::clamp(char_live.rim_width, 0.5f, 2.0f);
    ubo.gen2_char_cfg3[0] = std::clamp(char_live.contact_shadow_boost, 0.0f, 1.0f);
    ubo.gen2_char_cfg3[1] = std::clamp(char_live.skin_ssss_radius, 0.0f, 1.5f);
    ubo.gen2_char_cfg3[2] = std::clamp(char_live.hair_aniso_strand, 0.0f, 1.5f);
    ubo.gen2_char_cfg3[3] = std::clamp(char_live.face_shadow_softness, 0.0f, 1.0f);

    static float s_gen2_wet_smooth = 0.0f;
    if (advance_smooth) {
        float target_wet = 0.0f;
        if (world_live.enabled) {
            if (world_live.wetness_override >= 0.0f) {
                target_wet = std::clamp(world_live.wetness_override, 0.0f, 1.0f);
            } else {
                const WorldEnvDebugSnapshot& env = wp_env;
                if (env.valid && env.current_slot != 5u) {
                    switch (env.current_weather_id) {
                        case 3u: target_wet = 0.75f; break;
                        case 4u: target_wet = 0.95f; break;
                        case 5u: target_wet = 1.00f; break;
                        case 6u:
                        case 14u: target_wet = 0.22f; break;
                        case 1u:
                        case 12u: target_wet = 0.08f; break;
                        default: target_wet = 0.0f; break;
                    }
                }
                target_wet = (std::max)(target_wet, wp.wetness_base);
            }
        }
        if (!world_live.enabled) {
            s_gen2_wet_smooth = 0.0f;
        } else if (world_live.wetness_override >= 0.0f) {
            s_gen2_wet_smooth = target_wet;
        } else {
            s_gen2_wet_smooth += (target_wet - s_gen2_wet_smooth) * 0.04f;
            if (std::fabs(target_wet - s_gen2_wet_smooth) < 0.002f) s_gen2_wet_smooth = target_wet;
        }
    }
    ubo.gen2_world_cfg0[0] = world_live.enabled ? 1.0f : 0.0f;
    ubo.gen2_world_cfg0[1] = std::clamp(s_gen2_wet_smooth, 0.0f, 1.0f);
    ubo.gen2_world_cfg0[2] = std::clamp(world_live.rain_roughness_drop, 0.0f, 1.0f);
    ubo.gen2_world_cfg0[3] = std::clamp(world_live.rain_albedo_darken, 0.0f, 0.6f);
    ubo.gen2_world_cfg1[0] = std::clamp(world_live.rain_puddle_strength, 0.0f, 1.5f);
    ubo.gen2_world_cfg1[1] = std::clamp(world_live.aerial_strength * wp.aerial_scale, 0.0f, 1.5f);
    ubo.gen2_world_cfg1[2] = std::clamp(world_live.aerial_start_dist, 10.0f, 200.0f);
    ubo.gen2_world_cfg1[3] = std::clamp(world_live.aerial_height_falloff, 0.0f, 1.0f);
    ubo.gen2_world_cfg2[0] = std::clamp(world_live.foliage_translucency, 0.0f, 1.5f);
    ubo.gen2_world_cfg2[1] = std::clamp(world_live.foliage_softness, 0.0f, 1.0f);
    ubo.gen2_world_cfg2[2] = std::clamp(world_live.water_crystal_boost, 0.0f, 1.5f);
    ubo.gen2_world_cfg2[3] = std::clamp(world_live.cloud_sea_relief, 0.0f, 1.5f);
    ubo.gen2_world_cfg3[0] = std::clamp(world_live.cloud_sea_transmittance, 0.0f, 1.5f);
    ubo.gen2_world_cfg3[1] = std::clamp(world_live.rock_triplanar_strength, 0.0f, 1.5f);
    ubo.gen2_world_cfg3[2] = std::clamp(world_live.rock_slope_detail, 0.0f, 1.5f);
    ubo.gen2_world_cfg3[3] = std::clamp(world_live.foliage_depth_detail, 0.0f, 1.5f);
    ubo.gen2_water_cfg0[0] = (world_live.enabled && world_live.water_pbr_enable) ? 1.0f : 0.0f;
    ubo.gen2_water_cfg0[1] = std::clamp(world_live.water_refl_strength, 0.0f, 1.5f);
    ubo.gen2_water_cfg0[2] = std::clamp(world_live.water_glint_strength, 0.0f, 1.5f);
    ubo.gen2_water_cfg0[3] = std::clamp(world_live.water_clarity_sss, 0.0f, 1.5f);
}

void dispatch_prep_half(gfx::Device& dev, VkCommandBuffer cb, State& s, TargetEntry* e,
                        uint32_t curr_idx, uint32_t hw, uint32_t hh,
                        VkImageView scene_color, VkImageLayout scene_layout,
                        const TrackedTex& sky_probe_tex, bool fill_sky,
                        float mul_x, float mul_y, const CameraInfo& cam, const float inv_v_row1[4],
                        bool build_ssgi_mips = false) {
    transition_tex(cb, e->radiance_half, VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    transition_tex(cb, e->lin_depth_half[curr_idx], VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    PrepHalfPush pc = {};
    pc.dims[0] = static_cast<float>(hw);
    pc.dims[1] = static_cast<float>(hh);
    pc.dims[2] = 1.0f / pc.dims[0];
    pc.dims[3] = 1.0f / pc.dims[1];
    pc.params[0] = 6.0f;
    pc.params[1] = fill_sky ? 1.0f : 0.0f;
    pc.proj_xy[0] = mul_x;
    pc.proj_xy[1] = mul_y;
    pc.proj_xy[2] = static_cast<float>(cam.jit_x);
    pc.proj_xy[3] = static_cast<float>(cam.jit_y);
    std::copy_n(inv_v_row1, 4, pc.inv_v_row1);

    VkDescriptorSet set = s.p_prep.sets[s.p_prep.next];
    s.p_prep.next = (s.p_prep.next + 1) % PipeObj::kRing;
    write_desc_compute(dev.device(), set, {
        {s.linear, {scene_color, scene_layout}},
        {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
        {s.nearest, {sky_probe_tex.img.view, sky_probe_tex.layout}},
    }, {e->radiance_half.img.view, e->lin_depth_half[curr_idx].img.view});

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_prep.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_prep.pl, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cb, s.p_prep.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cb, (hw + 7) / 8, (hh + 7) / 8, 1);

    transition_tex(cb, e->radiance_half, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    transition_tex(cb, e->lin_depth_half[curr_idx], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    // R5-A: Build 3-level Hi-Z depth + energy-preserving radiance mip pyramid only when R5-A Bitmask SSGI is enabled.
    if (build_ssgi_mips) {
        uint32_t src_w = hw, src_h = hh;
        for (uint32_t m = 0; m < TargetEntry::kSsgiMips; ++m) {
            const TrackedTex& src_d = (m == 0) ? e->lin_depth_half[curr_idx] : e->ssgi_depth_mip[m - 1];
            const TrackedTex& src_r = (m == 0) ? e->radiance_half : e->ssgi_rad_mip[m - 1];
            TrackedTex& dst_d = e->ssgi_depth_mip[m];
            TrackedTex& dst_r = e->ssgi_rad_mip[m];
            const uint32_t dst_w = e->ssgi_mip_w[m];
            const uint32_t dst_h = e->ssgi_mip_h[m];

            transition_tex(cb, dst_d, VK_IMAGE_LAYOUT_GENERAL,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            transition_tex(cb, dst_r, VK_IMAGE_LAYOUT_GENERAL,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

            SsgiPrefilterPush ppc = {};
            ppc.dims[0] = static_cast<float>(dst_w);
            ppc.dims[1] = static_cast<float>(dst_h);
            ppc.dims[2] = static_cast<float>(src_w);
            ppc.dims[3] = static_cast<float>(src_h);
            ppc.params[0] = 16.0f;

            PipeObj& po = s.p_ssgi_prefilter[m];
            VkDescriptorSet pset = po.sets[po.next];
            po.next = (po.next + 1) % PipeObj::kRing;
            write_desc_compute(dev.device(), pset, {
                {s.nearest, {src_d.img.view, src_d.layout}},
                {s.linear,  {src_r.img.view, src_r.layout}},
            }, {dst_d.img.view, dst_r.img.view});

            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, po.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, po.pl, 0, 1, &pset, 0, nullptr);
            vkCmdPushConstants(cb, po.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof ppc, &ppc);
            vkCmdDispatch(cb, (dst_w + 7) / 8, (dst_h + 7) / 8, 1);

            transition_tex(cb, dst_d, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            transition_tex(cb, dst_r, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

            src_w = dst_w;
            src_h = dst_h;
        }
    } else {
        for (uint32_t m = 0; m < TargetEntry::kSsgiMips; ++m) {
            if (e->ssgi_depth_mip[m].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
                clear_tex_ro(cb, e->ssgi_depth_mip[m], 10000.0f, 0.0f, 0.0f, 0.0f);
            }
            if (e->ssgi_rad_mip[m].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
                clear_tex_ro(cb, e->ssgi_rad_mip[m], 0.0f, 0.0f, 0.0f, 1.0f);
            }
        }
    }
}

void dispatch_screen_space_passes(gfx::Device& dev, VkCommandBuffer cb, State& s, TargetEntry* e,
                                  const CameraInfo& cam, const PbrLookDevLive& cfg, const PbrDebugLive& dbg,
                                  const PbrGen2MaterialLive& mat_live, const PbrLightSnapshot& ls,
                                  uint32_t curr_idx, uint32_t prev_idx, uint32_t hw, uint32_t hh,
                                  float mul_x, float mul_y, float moon_eff,
                                  uint32_t frame_index, uint32_t cslot,
                                  const TrackedTex& sky_probe_tex,
                                  VkBuffer cluster_ssbo, bool has_cluster,
                                  M4& out_c2p, bool& out_reset_history,
                                  float& out_prev_mul_x, float& out_prev_mul_y,
                                  bool r5_ssgi_on = false) {
    const bool need_ssgi_pass = (dbg.debug_view == 0 && (cfg.gtao_enable || cfg.ssgi_enable)) ||
                                dbg.debug_view == 6 || dbg.debug_view == 9;
    const bool do_ssgi_bounce = (dbg.debug_view == 0 && cfg.ssgi_enable) || dbg.debug_view == 9;
    const bool need_cs = (dbg.debug_view == 0 && cfg.contact_shadows_enable) || dbg.debug_view == 7;
    const bool need_ssr = (dbg.debug_view == 0 && cfg.ssr_enable) || dbg.debug_view == 10;
    const bool wd_on = cfg.world_detail_enable;
    const bool cs_full = cfg.contact_shadows_full_res;
    const double ce = std::cos(dbg.sun_elevation), se = std::sin(dbg.sun_elevation);
    const double ca = std::cos(dbg.sun_azimuth), sa = std::sin(dbg.sun_azimuth);

    if (need_ssgi_pass) {
        transition_tex(cb, e->gi_raw, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        SsgiPush pc = {};
        pc.dims[0] = static_cast<float>(hw);
        pc.dims[1] = static_cast<float>(hh);
        pc.dims[2] = 1.0f / pc.dims[0];
        pc.dims[3] = 1.0f / pc.dims[1];
        pc.proj_xy[0] = mul_x;
        pc.proj_xy[1] = mul_y;
        pc.proj_xy[2] = static_cast<float>(cam.jit_x);
        pc.proj_xy[3] = static_cast<float>(cam.jit_y);
        pc.params0[0] = std::clamp(cfg.gtao_radius, 0.1f, 8.0f);
        pc.params0[1] = 0.85f;
        pc.params0[2] = static_cast<float>(frame_index & 63u);
        pc.params0[3] = cfg.temporal_denoise ? 1.0f : 0.0f;
        pc.params1[0] = do_ssgi_bounce ? 1.0f : 0.0f;
        pc.params1[1] = 2.4f;
        pc.params1[2] = 0.0f;
        pc.params1[3] = (do_ssgi_bounce && wd_on) ? std::clamp(cfg.ssgi_emissive_boost, 0.0f, 2.5f) : 0.0f;

        if (r5_ssgi_on) {
            VkDescriptorSet set = s.p_ssgi_r5.sets[s.p_ssgi_r5.next];
            s.p_ssgi_r5.next = (s.p_ssgi_r5.next + 1) % PipeObj::kRing;
            write_desc_compute(dev.device(), set, {
                {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
                {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
                {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
                {s.linear,  {e->radiance_half.img.view, e->radiance_half.layout}},
                {s.nearest, {e->ssgi_depth_mip[0].img.view, e->ssgi_depth_mip[0].layout}},
                {s.nearest, {e->ssgi_depth_mip[1].img.view, e->ssgi_depth_mip[1].layout}},
                {s.linear,  {e->ssgi_rad_mip[0].img.view, e->ssgi_rad_mip[0].layout}},
                {s.linear,  {e->ssgi_rad_mip[1].img.view, e->ssgi_rad_mip[1].layout}},
            }, {e->gi_raw.img.view});

            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_ssgi_r5.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_ssgi_r5.pl, 0, 1, &set, 0, nullptr);
            vkCmdPushConstants(cb, s.p_ssgi_r5.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
            vkCmdDispatch(cb, (hw + 7) / 8, (hh + 7) / 8, 1);
        } else {
            VkDescriptorSet set = s.p_ssgi.sets[s.p_ssgi.next];
            s.p_ssgi.next = (s.p_ssgi.next + 1) % PipeObj::kRing;
            write_desc_compute(dev.device(), set, {
                {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
                {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
                {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
                {s.linear,  {e->radiance_half.img.view, e->radiance_half.layout}},
            }, {e->gi_raw.img.view});

            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_ssgi.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_ssgi.pl, 0, 1, &set, 0, nullptr);
            vkCmdPushConstants(cb, s.p_ssgi.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
            vkCmdDispatch(cb, (hw + 7) / 8, (hh + 7) / 8, 1);
        }

        transition_tex(cb, e->gi_raw, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    } else if (e->gi_raw.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        clear_tex_ro(cb, e->gi_raw, 0.0f, 0.0f, 0.0f, 1.0f);
    }

    TrackedTex& cs_dst = cs_full ? e->shadow_raw_full : e->shadow_raw;
    const uint32_t cs_w = cs_full ? e->w : hw;
    const uint32_t cs_h = cs_full ? e->h : hh;
    if (need_cs) {
        transition_tex(cb, cs_dst, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

        double wx = ce * ca, wy = se, wz = ce * sa;
        float cs_mode = cfg.auto_sun ? 1.0f : 0.0f;
        float pt_radius = 0.0f;
        double lx = wx, ly = wy, lz = wz;
        bool is_pt_pos = false;

        if (cfg.auto_sun && ls.valid) {
            const float sun_w = std::clamp(ls.sun_weight, 0.0f, 1.0f);
            if (sun_w >= 0.15f) {
                wx = ls.sun_dir_ws[0]; wy = ls.sun_dir_ws[1]; wz = ls.sun_dir_ws[2];
                cs_mode = 2.0f;
            } else if (cam.valid && (has_cluster || ls.point_light_count > 0 || moon_eff > 0.001f)) {
                if (ls.point_light_count > 0) {
                    const auto& pt = ls.point_lights[0];
                    lx = cam.view.at(0, 0) * pt.pos_ws[0] + cam.view.at(0, 1) * pt.pos_ws[1] + cam.view.at(0, 2) * pt.pos_ws[2] + cam.view.at(0, 3);
                    ly = cam.view.at(1, 0) * pt.pos_ws[0] + cam.view.at(1, 1) * pt.pos_ws[1] + cam.view.at(1, 2) * pt.pos_ws[2] + cam.view.at(1, 3);
                    lz = cam.view.at(2, 0) * pt.pos_ws[0] + cam.view.at(2, 1) * pt.pos_ws[1] + cam.view.at(2, 2) * pt.pos_ws[2] + cam.view.at(2, 3);
                    pt_radius = pt.radius;
                    is_pt_pos = true;
                } else {
                    wx = ls.sun_dir_ws[0]; wy = ls.sun_dir_ws[1]; wz = ls.sun_dir_ws[2];
                }
                cs_mode = 3.0f;
            } else {
                wx = ls.sun_dir_ws[0]; wy = ls.sun_dir_ws[1]; wz = ls.sun_dir_ws[2];
                cs_mode = 2.0f;
            }
        }
        if (!is_pt_pos) {
            lx = wx; ly = wy; lz = wz;
            if (cam.valid) {
                lx = cam.view.at(0, 0) * wx + cam.view.at(0, 1) * wy + cam.view.at(0, 2) * wz;
                ly = cam.view.at(1, 0) * wx + cam.view.at(1, 1) * wy + cam.view.at(1, 2) * wz;
                lz = cam.view.at(2, 0) * wx + cam.view.at(2, 1) * wy + cam.view.at(2, 2) * wz;
                const double len = std::sqrt(lx * lx + ly * ly + lz * lz);
                if (len > 1e-6) { lx /= len; ly /= len; lz /= len; }
            }
        }

        ContactShadowsPush pc = {};
        pc.dims[0] = static_cast<float>(cs_w);
        pc.dims[1] = static_cast<float>(cs_h);
        pc.dims[2] = 1.0f / pc.dims[0];
        pc.dims[3] = 1.0f / pc.dims[1];
        pc.proj_xy[0] = mul_x;
        pc.proj_xy[1] = mul_y;
        pc.proj_xy[2] = static_cast<float>(cam.jit_x);
        pc.proj_xy[3] = static_cast<float>(cam.jit_y);
        pc.light_dir_vs[0] = static_cast<float>(lx);
        pc.light_dir_vs[1] = static_cast<float>(ly);
        pc.light_dir_vs[2] = static_cast<float>(lz);
        pc.light_dir_vs[3] = std::clamp(cfg.contact_shadows_length, 0.01f, 0.40f);
        if (cam.valid) {
            for (int c = 0; c < 3; ++c) {
                pc.v_row0[c] = static_cast<float>(cam.view.at(0, c));
                pc.v_row1[c] = static_cast<float>(cam.view.at(1, c));
                pc.v_row2[c] = static_cast<float>(cam.view.at(2, c));
            }
            pc.v_row0[3] = 1.0f;
        } else {
            pc.v_row0[0] = 1.0f;
            pc.v_row1[1] = 1.0f;
            pc.v_row2[2] = 1.0f;
            pc.v_row0[3] = 0.0f;
        }
        pc.v_row1[3] = pt_radius;
        pc.v_row2[3] = has_cluster ? 1.0f : 0.0f;
        pc.params[0] = 0.35f;
        pc.params[1] = static_cast<float>(frame_index & 63u);
        pc.params[2] = 0.0f;
        pc.params[3] = cs_mode;

        VkDescriptorSet set = s.p_cs.sets[s.p_cs.next];
        s.p_cs.next = (s.p_cs.next + 1) % PipeObj::kRing;
        write_desc_compute(dev.device(), set, {
            {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
            {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
            {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
            {s.nearest, {sky_probe_tex.img.view, sky_probe_tex.layout}},
        }, {cs_dst.img.view}, s.comp_ubos[cslot].buffer, sizeof(CompUbo),
           cluster_ssbo ? cluster_ssbo : s.cluster_ssbos[0].buffer, sizeof(PbrClusterLightsBlob));

        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_cs.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_cs.pl, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cb, s.p_cs.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vkCmdDispatch(cb, (cs_w + 7) / 8, (cs_h + 7) / 8, 1);

        transition_tex(cb, cs_dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    } else if (cs_dst.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        clear_tex_ro(cb, cs_dst, 1.0f, 1.0f, 0.0f, 0.0f);
    }

    if (need_ssr) {
        transition_tex(cb, e->ssr_raw, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        SsrPush pc = {};
        pc.dims[0] = static_cast<float>(hw);
        pc.dims[1] = static_cast<float>(hh);
        pc.dims[2] = 1.0f / pc.dims[0];
        pc.dims[3] = 1.0f / pc.dims[1];
        pc.proj_xy[0] = mul_x;
        pc.proj_xy[1] = mul_y;
        pc.proj_xy[2] = static_cast<float>(cam.jit_x);
        pc.proj_xy[3] = static_cast<float>(cam.jit_y);
        pc.params0[0] = std::clamp(cfg.ssr_max_roughness, 0.1f, 0.95f);
        pc.params0[1] = static_cast<float>(frame_index & 63u);
        pc.params0[2] = cfg.temporal_denoise ? 1.0f : 0.0f;
        pc.params0[3] = std::clamp(cfg.toon_protection, 0.0f, 1.0f);
        pc.params1[0] = 0.25f;
        pc.params1[1] = 60.0f;
        pc.params1[2] = 0.0f;

        VkDescriptorSet set = s.p_ssr.sets[s.p_ssr.next];
        s.p_ssr.next = (s.p_ssr.next + 1) % PipeObj::kRing;
        write_desc_compute(dev.device(), set, {
            {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
            {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
            {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
            {s.linear, {e->radiance_half.img.view, e->radiance_half.layout}},
        }, {e->ssr_raw.img.view}, s.comp_ubos[cslot].buffer, sizeof(CompUbo));

        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_ssr.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_ssr.pl, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cb, s.p_ssr.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vkCmdDispatch(cb, (hw + 7) / 8, (hh + 7) / 8, 1);

        transition_tex(cb, e->ssr_raw, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    } else if (e->ssr_raw.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        clear_tex_ro(cb, e->ssr_raw, 0.0f, 0.0f, 0.0f, 0.0f);
    }

    M4 curr_view_inv;
    const bool inv_ok = cam.valid && inverse(cam.view, curr_view_inv);
    out_c2p = {};
    for (int i = 0; i < 4; ++i) out_c2p.at(i, i) = 1.0;

    out_reset_history = !e->hist_valid || !cam.valid || !e->prev_cam.valid || !inv_ok;
    if (e->last_mat_version != mat_live.version) {
        out_reset_history = true;
        e->last_mat_version = mat_live.version;
    }
    if (!out_reset_history) {
        out_c2p = mul(e->prev_cam.view, curr_view_inv);
        const double tx = out_c2p.at(0, 3), ty = out_c2p.at(1, 3), tz = out_c2p.at(2, 3);
        if (tx * tx + ty * ty + tz * tz > 15.0 * 15.0 || out_c2p.at(2, 2) < 0.7) {
            out_reset_history = true;
        }
    }
    out_prev_mul_x = e->prev_cam.valid ? static_cast<float>(std::fabs(e->prev_cam.p32) / e->prev_cam.p00) : mul_x;
    out_prev_mul_y = e->prev_cam.valid ? static_cast<float>(std::fabs(e->prev_cam.p32) / e->prev_cam.p11) : mul_y;

    {
        if (e->lin_depth_half[prev_idx].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            clear_tex_ro(cb, e->lin_depth_half[prev_idx], 10000.0f, 0.0f, 0.0f, 0.0f);
        }
        if (e->gi_hist[prev_idx].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            clear_tex_ro(cb, e->gi_hist[prev_idx], 0.0f, 0.0f, 0.0f, 1.0f);
        }
        if (e->ssr_hist[prev_idx].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            clear_tex_ro(cb, e->ssr_hist[prev_idx], 0.0f, 0.0f, 0.0f, 0.0f);
        }

        transition_tex(cb, e->gi_hist[curr_idx], VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        transition_tex(cb, e->ssr_hist[curr_idx], VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

        TemporalPush pc = {};
        pc.dims[0] = static_cast<float>(hw);
        pc.dims[1] = static_cast<float>(hh);
        pc.dims[2] = 1.0f / pc.dims[0];
        pc.dims[3] = 1.0f / pc.dims[1];
        pc.curr_proj_xy[0] = mul_x;
        pc.curr_proj_xy[1] = mul_y;
        pc.curr_proj_xy[2] = static_cast<float>(cam.jit_x);
        pc.curr_proj_xy[3] = static_cast<float>(cam.jit_y);
        pc.prev_proj_xy[0] = out_prev_mul_x;
        pc.prev_proj_xy[1] = out_prev_mul_y;
        pc.prev_proj_xy[2] = static_cast<float>(e->prev_cam.jit_x);
        pc.prev_proj_xy[3] = static_cast<float>(e->prev_cam.jit_y);
        for (int c = 0; c < 4; ++c) {
            pc.c2p_row0[c] = static_cast<float>(out_c2p.at(0, c));
            pc.c2p_row1[c] = static_cast<float>(out_c2p.at(1, c));
            pc.c2p_row2[c] = static_cast<float>(out_c2p.at(2, c));
        }
        if (e->gbuf_vel.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            clear_tex_ro(cb, e->gbuf_vel, 0.0f, 0.0f, 0.0f, 0.0f);
        }
        pc.params[0] = 0.12f;
        pc.params[1] = out_reset_history ? 1.0f : 0.0f;
        pc.params[2] = 0.08f;
        pc.params[3] = !cfg.temporal_denoise ? 0.0f : ((cfg.temporal_motion_vectors && e->gbuf_vel_valid) ? 2.0f : 1.0f);

        VkDescriptorSet set = s.p_temp.sets[s.p_temp.next];
        s.p_temp.next = (s.p_temp.next + 1) % PipeObj::kRing;
        write_desc_compute(dev.device(), set, {
            {s.nearest, {e->lin_depth_half[curr_idx].img.view, e->lin_depth_half[curr_idx].layout}},
            {s.nearest, {e->lin_depth_half[prev_idx].img.view, e->lin_depth_half[prev_idx].layout}},
            {s.nearest, {e->gi_raw.img.view, e->gi_raw.layout}},
            {s.linear, {e->gi_hist[prev_idx].img.view, e->gi_hist[prev_idx].layout}},
            {s.nearest, {e->ssr_raw.img.view, e->ssr_raw.layout}},
            {s.linear, {e->ssr_hist[prev_idx].img.view, e->ssr_hist[prev_idx].layout}},
            {s.nearest, {e->gbuf_vel.img.view, e->gbuf_vel.layout}},
        }, {e->gi_hist[curr_idx].img.view, e->ssr_hist[curr_idx].img.view});

        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_temp.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_temp.pl, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cb, s.p_temp.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vkCmdDispatch(cb, (hw + 7) / 8, (hh + 7) / 8, 1);

        transition_tex(cb, e->gi_hist[curr_idx], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        transition_tex(cb, e->ssr_hist[curr_idx], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
}

bool pbr_evaluate_surface(void* gfx_device, VkCommandBuffer cb,
                          VkImage src_hdr_image, VkFormat /*src_hdr_format*/,
                          VkExtent2D scene_extent, uint32_t frame_index,
                          uint64_t serial, uint64_t completed,
                          const PbrDeferredCapture* deferred_cap,
                          bool* out_takeover_active) {
    if (out_takeover_active) *out_takeover_active = false;
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    State& s = st();
    TargetEntry* e = s.last_captured;
    if (!ensure_init(dev) || !cb || !src_hdr_image || !e || scene_extent.width < 16 || scene_extent.height < 16) {
        return false;
    }
    const PbrLookDevLive cfg = pbr_lookdev_live();
    const PbrDebugLive dbg = pbr_debug_live();
    if (!cfg.enabled) return false;

    upload_static_pbr_resources(*dev, cb);
    const PbrGen2MaterialLive mat_live = pbr_gen2_material_live();
    const PbrGen2LightingLive light_live = pbr_gen2_lighting_live();
    const PbrGen2CharacterLive char_live = pbr_gen2_character_live();
    const PbrGen2WorldLive world_live = pbr_gen2_world_live();

    OutEntry* oe = get_or_create_out_entry(*dev, scene_extent.width, scene_extent.height);
    if (!oe) return false;
    oe->emissive_written = false;

    if (!oe->orig_hdr.img) {
        gfx::ImageDesc od;
        od.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        od.width = scene_extent.width;
        od.height = scene_extent.height;
        od.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        od.name = "pbr_orig_hdr";
        if (dev->create_image(od, &oe->orig_hdr.img) != VK_SUCCESS) return false;
    }

    // Snapshot native pre-translucency HDR RT0 (B10G11R11 -> RGBA16F via 1:1 nearest blit).
    transition_tex(cb, oe->orig_hdr, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageBlit snap_blit = {};
    snap_blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    snap_blit.srcOffsets[1] = {static_cast<int32_t>(scene_extent.width), static_cast<int32_t>(scene_extent.height), 1};
    snap_blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    snap_blit.dstOffsets[1] = {static_cast<int32_t>(scene_extent.width), static_cast<int32_t>(scene_extent.height), 1};
    vkCmdBlitImage(cb, src_hdr_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   oe->orig_hdr.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &snap_blit, VK_FILTER_NEAREST);
    transition_tex(cb, oe->orig_hdr, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    int cam_src = 0;
    const CameraInfo cam = active_camera(&cam_src);
    const float aspect = static_cast<float>(e->w) / static_cast<float>(std::max(1u, e->h));
    const float mul_x = cam.valid ? static_cast<float>(std::fabs(cam.p32) / cam.p00) : (aspect * 0.57735f);
    const float mul_y = cam.valid ? static_cast<float>(std::fabs(cam.p32) / cam.p11) : 0.57735f;
    const uint32_t hw = std::max(1u, (e->w + 1u) / 2u);
    const uint32_t hh = std::max(1u, (e->h + 1u) / 2u);
    const uint32_t curr_idx = e->hist_idx & 1u;
    const uint32_t prev_idx = 1u - curr_idx;

    // Retire completed probe BEFORE dequeueing a new job so Stage 1 COMPOSITE_COMP never overwrites an in-flight readback.
    probe_retire_completed(*dev, completed);
    const ProbeJob probe_job = probe_dequeue_job(scene_extent, serial);

    const PbrLightSnapshot ls = pbr_light_snapshot();
    const PbrCsmSnapshot csms = pbr_csm_snapshot();
    CompUbo ubo = {};
    float moon_eff = 0.0f;
    build_comp_ubo(s, e, cam, cfg, dbg, mat_live, light_live, char_live, world_live, ls, csms, probe_job,
                   scene_extent, mul_x, mul_y, VK_NULL_HANDLE, 0, 1.0f, false, true, ubo, moon_eff);

    const uint32_t cslot = s.p_comp.next;
    s.p_comp.next = (s.p_comp.next + 1) % PipeObj::kRing;
    if (s.comp_ubos[cslot].mapped) {
        std::memcpy(s.comp_ubos[cslot].mapped, &ubo, sizeof ubo);
        dev->flush_buffer(s.comp_ubos[cslot]);
    }

    // Use previous frame's temporally-smoothed sky probe (sky pass #394 runs right after #2409).
    if (e->sky_probe[prev_idx].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        clear_tex_ro(cb, e->sky_probe[prev_idx], 0.25f, 0.45f, 0.85f, 0.0f);
    }

    // Hoist 256-point + 256-spot ClusterBuf upload before screen-space passes so Contact Shadows & Froxel share exact frame lights.
    const bool has_cluster_cap = (deferred_cap && deferred_cap->valid && deferred_cap->main_cluster != nullptr);
    uint32_t dslot = 0u;
    if (has_cluster_cap) {
        dslot = s.p_deferred.next;
        s.p_deferred.next = (dslot + 1u) % PipeObj::kRing;
        if (s.cluster_ssbos[dslot].mapped) {
            std::memcpy(s.cluster_ssbos[dslot].mapped, deferred_cap->main_cluster, sizeof(PbrClusterLightsBlob));
            dev->flush_buffer(s.cluster_ssbos[dslot]);
        }
    }

    const bool r5_ssgi_on = world_live.enabled && world_live.r5_ssgi_enable;
    dispatch_prep_half(*dev, cb, s, e, curr_idx, hw, hh, oe->orig_hdr.img.view, oe->orig_hdr.layout,
                       e->sky_probe[prev_idx], true, mul_x, mul_y, cam, ubo.inv_v_row1, r5_ssgi_on);

    M4 c2p;
    bool reset_history = true;
    float prev_mul_x = mul_x, prev_mul_y = mul_y;
    dispatch_screen_space_passes(*dev, cb, s, e, cam, cfg, dbg, mat_live, ls,
                                 curr_idx, prev_idx, hw, hh, mul_x, mul_y, moon_eff,
                                 frame_index, cslot, e->sky_probe[prev_idx],
                                 s.cluster_ssbos[dslot].buffer, has_cluster_cap,
                                 c2p, reset_history, prev_mul_x, prev_mul_y, r5_ssgi_on);

    e->surface_done = true;
    e->surface_capture_gen = s.capture_gen;
    e->surface_curr_idx = curr_idx;
    e->surface_dslot = dslot;
    e->surface_takeover_active = has_cluster_cap;
    e->surface_cs_full = cfg.contact_shadows_full_res;
    e->surface_reset_history = reset_history;
    e->surface_c2p = c2p;
    e->surface_prev_mul_x = prev_mul_x;
    e->surface_prev_mul_y = prev_mul_y;
    e->surface_probe_job = probe_job;

    // When a debug view is active, leave native HDR RT0 untouched for forward passes and render the debug view at Stage 2.
    if (dbg.debug_view != 0) {
        return false;
    }

    for (int i = 0; i < 3; ++i) {
        if (e->csm_depth[i].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            clear_tex_ro(cb, e->csm_depth[i], 1.0f, 0.0f, 0.0f, 0.0f);
        }
    }
    if (e->froxel_acc.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        clear_tex_ro(cb, e->froxel_acc, 0.0f, 0.0f, 0.0f, 1.0f);
    }
    if (!e->shadow_mask_valid) {
        clear_tex_ro(cb, e->shadow_mask, 1.0f, 1.0f, 1.0f, 1.0f);
    }

    TrackedTex& cs_dst = cfg.contact_shadows_full_res ? e->shadow_raw_full : e->shadow_raw;
    transition_tex(cb, oe->out_color, VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    // Stage 2B Phase B4: Single-pass Physical (mat_class 0/1/4) vs Anime (mat_class 2/3) deferred takeover.
    // Writes directly into oe->out_color (RT0), oe->out_emissive (RT1), and s.probe_buf (Stage 1->2 handoff),
    // skipping the redundant Stage 1 p_comp pass completely when active.
    const bool want_takeover = light_live.deferred_takeover && has_cluster_cap;
    if (want_takeover) {
        if (!oe->out_emissive.img) {
            gfx::ImageDesc ed;
            ed.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            ed.width = scene_extent.width;
            ed.height = scene_extent.height;
            ed.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            ed.name = "pbr_out_emissive";
            if (dev->create_image(ed, &oe->out_emissive.img) != VK_SUCCESS) {
                oe->out_emissive.destroy(*dev);
            }
        }
        if (oe->out_emissive.img) {
            if (s.dummy_white_2d.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
                clear_tex_ro(cb, s.dummy_white_2d, 1.0f, 1.0f, 1.0f, 1.0f);
            }

            DeferredUbo dubo = {};
            std::memcpy(dubo.c3, deferred_cap->c3, sizeof dubo.c3);
            dubo.dims[0] = static_cast<float>(scene_extent.width);
            dubo.dims[1] = static_cast<float>(scene_extent.height);
            dubo.dims[2] = 1.0f / static_cast<float>(scene_extent.width);
            dubo.dims[3] = 1.0f / static_cast<float>(scene_extent.height);
            dubo.params[0] = dbg.split_x;
            dubo.params[1] = (cfg.gtao_enable && cfg.gtao_strength > 0.001f)
                ? std::clamp(1.0f - cfg.gtao_strength, 0.0f, 1.0f)
                : 1.0f;
            dubo.flags[0] = deferred_cap->class_flags;
            dubo.flags[1] = deferred_cap->tex_mask;
            dubo.flags[2] = (deferred_cap->has_sub && deferred_cap->sub_cluster) ? 1u : 0u;
            dubo.flags[3] = 0u;

            if (s.deferred_ubos[dslot].mapped) {
                std::memcpy(s.deferred_ubos[dslot].mapped, &dubo, sizeof dubo);
                dev->flush_buffer(s.deferred_ubos[dslot]);
            }
            if (dubo.flags[2] != 0u && s.sub_cluster_ssbos[dslot].mapped) {
                std::memcpy(s.sub_cluster_ssbos[dslot].mapped, deferred_cap->sub_cluster, sizeof(PbrClusterLightsBlob));
                dev->flush_buffer(s.sub_cluster_ssbos[dslot]);
            }

            transition_tex(cb, oe->out_emissive, VK_IMAGE_LAYOUT_GENERAL,
                           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

            auto def_tex = [&](PbrDeferredCapture::TexSlot slot) -> std::pair<VkImageView, VkImageLayout> {
                if ((deferred_cap->tex_mask & (1u << slot)) && deferred_cap->tex_view[slot] != VK_NULL_HANDLE) {
                    return {deferred_cap->tex_view[slot], deferred_cap->tex_layout[slot]};
                }
                return {s.dummy_white_2d.img.view, s.dummy_white_2d.layout};
            };

            VkDescriptorSet dset = s.p_deferred.sets[dslot];
            write_desc_compute_ex(dev->device(), dset, {
                {s.nearest, {oe->orig_hdr.img.view, oe->orig_hdr.layout}},
                {s.nearest, {e->gbuf_col.img.view, e->gbuf_col.layout}},
                {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
                {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
                {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
                {s.linear,  {e->gi_hist[curr_idx].img.view, e->gi_hist[curr_idx].layout}},
                {s.linear,  {cs_dst.img.view, cs_dst.layout}},
                {s.linear,  {e->ssr_hist[curr_idx].img.view, e->ssr_hist[curr_idx].layout}},
                {s.nearest, {e->sky_probe[prev_idx].img.view, e->sky_probe[prev_idx].layout}},
                {s.nearest, def_tex(PbrDeferredCapture::kDep)},
                {s.nearest, def_tex(PbrDeferredCapture::kSpecCol)},
                {s.nearest, def_tex(PbrDeferredCapture::kHalfDepth)},
                {s.linear,  def_tex(PbrDeferredCapture::kTssao)},
                {s.linear,  def_tex(PbrDeferredCapture::kDiffGibl)},
                {s.linear,  def_tex(PbrDeferredCapture::kSpecGibl)},
                {s.linear,  def_tex(PbrDeferredCapture::kBrdfLut)},
                {s.linear,  def_tex(PbrDeferredCapture::kShadowMask)},
                {s.linear,  def_tex(PbrDeferredCapture::kToonDark)},
                {s.linear,  def_tex(PbrDeferredCapture::kToonBright)},
                {s.linear,  def_tex(PbrDeferredCapture::kToonClamp)},
                {s.nearest, def_tex(PbrDeferredCapture::kLiveRt1)},
                {s.nearest, {e->gbuf_sem.img.view, e->gbuf_sem.layout}},
            }, {oe->out_color.img.view, oe->out_emissive.img.view},
            {
                {s.comp_ubos[cslot].buffer, sizeof ubo},
                {s.deferred_ubos[dslot].buffer, sizeof dubo},
            },
            {
                {s.cluster_ssbos[dslot].buffer, sizeof(PbrClusterLightsBlob)},
                {s.sub_cluster_ssbos[dslot].buffer, sizeof(PbrClusterLightsBlob)},
                {s.toon_grad_buf.buffer, s.toon_grad_buf.size},
                {s.probe_buf.buffer, s.probe_buf.size},
            });

            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_deferred.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_deferred.pl, 0, 1, &dset, 0, nullptr);
            vkCmdDispatch(cb, (scene_extent.width + 7) / 8, (scene_extent.height + 7) / 8, 1);

            e->surface_dslot = dslot;
            e->surface_takeover_active = true;
            oe->emissive_written = true;
            if (out_takeover_active) *out_takeover_active = true;
            return true;
        }
    }

    e->surface_takeover_active = false;
    // Legacy A/B fallback (deferred_takeover=false or missing capture): run Stage 1 p_comp over native orig_hdr.
    VkDescriptorSet cset = s.p_comp.sets[cslot];
    write_desc_compute(dev->device(), cset, {
        {s.nearest, {oe->orig_hdr.img.view, oe->orig_hdr.layout}},
        {s.nearest, {e->gbuf_col.img.view, e->gbuf_col.layout}},
        {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
        {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
        {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
        {s.linear, {e->gi_hist[curr_idx].img.view, e->gi_hist[curr_idx].layout}},
        {s.linear, {cs_dst.img.view, cs_dst.layout}},
        {s.linear, {e->ssr_hist[curr_idx].img.view, e->ssr_hist[curr_idx].layout}},
        {s.nearest, {e->sky_probe[prev_idx].img.view, e->sky_probe[prev_idx].layout}},
        {s.linear, {e->shadow_mask.img.view, e->shadow_mask.layout}},
        {s.nearest, {e->csm_depth[0].img.view, e->csm_depth[0].layout}},
        {s.nearest, {e->csm_depth[1].img.view, e->csm_depth[1].layout}},
        {s.nearest, {e->csm_depth[2].img.view, e->csm_depth[2].layout}},
        {s.linear, {e->froxel_acc.img.view, e->froxel_acc.layout}},
        {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
        {s.repeat_linear, {s.cloud_vol_3d.img.view, s.cloud_vol_3d.layout}},
        {s.nearest, {e->gbuf_sem.img.view, e->gbuf_sem.layout}},
    }, {oe->out_color.img.view}, s.comp_ubos[cslot].buffer, sizeof ubo,
       s.toon_grad_buf.buffer, s.toon_grad_buf.size,
       s.probe_buf.buffer, s.probe_buf.size);

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_comp.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_comp.pl, 0, 1, &cset, 0, nullptr);
    vkCmdDispatch(cb, (scene_extent.width + 7) / 8, (scene_extent.height + 7) / 8, 1);
    return true;
}

void pbr_copy_surface_back(void* gfx_device, VkCommandBuffer cb,
                           VkImage dst_hdr_image, VkFormat /*dst_hdr_format*/,
                           VkExtent2D scene_extent,
                           VkImage dst_emissive_image, VkFormat /*dst_emissive_format*/) {
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    State& s = st();
    if (!ensure_init(dev) || !cb || !dst_hdr_image || scene_extent.width < 16 || scene_extent.height < 16) return;
    OutEntry* oe = get_or_create_out_entry(*dev, scene_extent.width, scene_extent.height);
    if (!oe || !oe->out_color.img) return;

    transition_tex(cb, oe->out_color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

    VkImageBlit blit = {};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {static_cast<int32_t>(oe->w), static_cast<int32_t>(oe->h), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {static_cast<int32_t>(scene_extent.width), static_cast<int32_t>(scene_extent.height), 1};
    vkCmdBlitImage(cb, oe->out_color.img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst_hdr_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, VK_FILTER_NEAREST);

    if (oe->emissive_written && oe->out_emissive.img && dst_emissive_image != VK_NULL_HANDLE) {
        transition_tex(cb, oe->out_emissive, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        vkCmdBlitImage(cb, oe->out_emissive.img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst_emissive_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1, &blit, VK_FILTER_NEAREST);
    }
}

void pbr_note_out_layout(VkImage image, VkImageLayout layout) {
    if (!image) return;
    State& s = st();
    for (auto& o : s.out_entries) {
        if (o.out_color.img.image == image) o.out_color.layout = layout;
        if (o.bloom_out.img.image == image) o.bloom_out.layout = layout;
    }
}

VkImageView pbr_evaluate(void* gfx_device, VkCommandBuffer cb,
                         VkImageView scene_color, VkImageLayout scene_layout,
                         VkImageView late_depth, VkImageLayout late_layout,
                         VkExtent2D scene_extent, uint32_t frame_index,
                         uint64_t serial, uint64_t completed,
                         VkImage* out_image,
                         int late_depth_mode,
                         VkImageView emissive_rt1,
                         VkImageLayout emissive_layout,
                         float bloom_exposure,
                         float bloom_rt1_mul,
                         float tm_exposure) {
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    State& s = st();
    TargetEntry* e = s.last_captured;
    if (!ensure_init(dev) || !cb || !scene_color || !e || scene_extent.width < 16 || scene_extent.height < 16) {
        pbr_note_diag_skip(!e ? "eval_no_gbuf" : "eval_bad_args");
        return VK_NULL_HANDLE;
    }
    upload_static_pbr_resources(*dev, cb);

    const PbrLookDevLive cfg = pbr_lookdev_live();
    const PbrDebugLive dbg = pbr_debug_live();
    const PbrGen2MaterialLive mat_live = pbr_gen2_material_live();
    const PbrGen2LightingLive light_live = pbr_gen2_lighting_live();
    const PbrGen2CharacterLive char_live = pbr_gen2_character_live();
    const PbrGen2WorldLive world_live = pbr_gen2_world_live();
    if (!cfg.enabled) return VK_NULL_HANDLE;

    flags_hist_tick(*dev, cb, e, dbg, serial, completed);
    stats_retire_completed(*dev, completed);
    const StatsJob stats_job = stats_dequeue_job(serial);

    OutEntry* oe = get_or_create_out_entry(*dev, scene_extent.width, scene_extent.height);
    if (!oe) {
        pbr_note_diag_skip("eval_out_alloc_fail");
        return VK_NULL_HANDLE;
    }

    int cam_src = 0;
    const CameraInfo cam = active_camera(&cam_src);
    const float aspect = static_cast<float>(e->w) / static_cast<float>(std::max(1u, e->h));
    const float mul_x = cam.valid ? static_cast<float>(std::fabs(cam.p32) / cam.p00) : (aspect * 0.57735f);
    const float mul_y = cam.valid ? static_cast<float>(std::fabs(cam.p32) / cam.p11) : 0.57735f;
    const uint32_t hw = std::max(1u, (e->w + 1u) / 2u);
    const uint32_t hh = std::max(1u, (e->h + 1u) / 2u);

    const bool stage1_ran = e->surface_done && (e->surface_capture_gen == s.capture_gen);
    const uint32_t curr_idx = stage1_ran ? e->surface_curr_idx : (e->hist_idx & 1u);
    const uint32_t prev_idx = 1u - curr_idx;

    ProbeJob probe_job = {};
    if (stage1_ran) {
        probe_job = e->surface_probe_job;
    } else {
        probe_retire_completed(*dev, completed);
        probe_job = probe_dequeue_job(scene_extent, serial);
    }

    const PbrLightSnapshot ls = pbr_light_snapshot();
    const PbrCsmSnapshot csms = pbr_csm_snapshot();
    const bool do_froxel = (cfg.volumetric_enable && (dbg.debug_view == 0 || dbg.debug_view == 18)) || dbg.debug_view == 18;
    const bool froxel_ready = do_froxel && cam.valid;
    const float stage_mode = (stage1_ran && dbg.debug_view == 0) ? 2.0f : 0.0f;

    CompUbo ubo = {};
    float moon_eff = 0.0f;
    build_comp_ubo(s, e, cam, cfg, dbg, mat_live, light_live, char_live, world_live, ls, csms, probe_job,
                   scene_extent, mul_x, mul_y, late_depth, late_depth_mode,
                   stage_mode, froxel_ready, !stage1_ran, ubo, moon_eff);

    const uint32_t cslot = s.p_comp.next;
    s.p_comp.next = (s.p_comp.next + 1) % PipeObj::kRing;
    if (s.comp_ubos[cslot].mapped) {
        std::memcpy(s.comp_ubos[cslot].mapped, &ubo, sizeof ubo);
        dev->flush_buffer(s.comp_ubos[cslot]);
    }

    // Pass 1: Refresh half-res HDR radiance (now containing live Sky + Cloud Sea + forward translucents) for SkyProbe
    if (e->sky_probe[prev_idx].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        clear_tex_ro(cb, e->sky_probe[prev_idx], 0.25f, 0.45f, 0.85f, 0.0f);
    }
    dispatch_prep_half(*dev, cb, s, e, curr_idx, hw, hh, scene_color, scene_layout,
                       e->sky_probe[prev_idx], false, mul_x, mul_y, cam, ubo.inv_v_row1);

    // Pass 1b: Dynamic GPU Sky & Sun Auto-Probe (256-sample temporal hemisphere average on live post-sky HDR)
    {
        transition_tex(cb, e->sky_probe[curr_idx], VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

        SkyProbePush pc = {};
        pc.dims[0] = static_cast<float>(hw);
        pc.dims[1] = static_cast<float>(hh);
        pc.dims[2] = 1.0f / pc.dims[0];
        pc.dims[3] = 1.0f / pc.dims[1];
        pc.proj_xy[0] = mul_x;
        pc.proj_xy[1] = mul_y;
        pc.proj_xy[2] = static_cast<float>(cam.jit_x);
        pc.proj_xy[3] = static_cast<float>(cam.jit_y);
        if (cam.valid) {
            for (int c = 0; c < 3; ++c) {
                pc.inv_v_row0[c] = static_cast<float>(cam.view.at(c, 0));
                pc.inv_v_row1[c] = static_cast<float>(cam.view.at(c, 1));
                pc.inv_v_row2[c] = static_cast<float>(cam.view.at(c, 2));
            }
        } else {
            pc.inv_v_row0[0] = 1.0f;
            pc.inv_v_row1[1] = 1.0f;
            pc.inv_v_row2[2] = 1.0f;
        }
        pc.params[0] = e->hist_valid ? 0.0f : 1.0f;
        pc.params[1] = 0.06f;
        pc.params[2] = cam.valid ? 1.0f : 0.0f;
        std::copy_n(ubo.inv_v_trans, 4, pc.inv_v_trans);
        std::copy_n(ubo.late_depth, 4, pc.late_depth);

        VkDescriptorSet set = s.p_sky.sets[s.p_sky.next];
        s.p_sky.next = (s.p_sky.next + 1) % PipeObj::kRing;
        write_desc_compute(dev->device(), set, {
            {s.linear, {e->radiance_half.img.view, e->radiance_half.layout}},
            {s.nearest, {e->lin_depth_half[curr_idx].img.view, e->lin_depth_half[curr_idx].layout}},
            {s.nearest, {e->sky_probe[prev_idx].img.view, e->sky_probe[prev_idx].layout}},
            {s.nearest, {late_depth ? late_depth : e->lin_depth.img.view,
                         late_depth ? late_layout : e->lin_depth.layout}},
        }, {e->sky_probe[curr_idx].img.view});

        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_sky.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_sky.pl, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cb, s.p_sky.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vkCmdDispatch(cb, 1, 1, 1);

        transition_tex(cb, e->sky_probe[curr_idx], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }

    M4 c2p;
    bool reset_history = true;
    float prev_mul_x = mul_x, prev_mul_y = mul_y;
    const bool cs_full = stage1_ran ? e->surface_cs_full : cfg.contact_shadows_full_res;
    TrackedTex& cs_dst = cs_full ? e->shadow_raw_full : e->shadow_raw;
    if (stage1_ran) {
        c2p = e->surface_c2p;
        reset_history = e->surface_reset_history;
        prev_mul_x = e->surface_prev_mul_x;
        prev_mul_y = e->surface_prev_mul_y;
    } else {
        dispatch_screen_space_passes(*dev, cb, s, e, cam, cfg, dbg, mat_live, ls,
                                     curr_idx, prev_idx, hw, hh, mul_x, mul_y, moon_eff,
                                     frame_index, cslot, e->sky_probe[curr_idx],
                                     s.cluster_ssbos[0].buffer, false,
                                     c2p, reset_history, prev_mul_x, prev_mul_y);
    }

    for (int i = 0; i < 3; ++i) {
        if (e->csm_depth[i].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            clear_tex_ro(cb, e->csm_depth[i], 1.0f, 0.0f, 0.0f, 0.0f);
        }
    }

    // Pass 5.5: True 3D Froxel Volumetric Injection + Front-to-Back Integration (160x90x64)
    if (froxel_ready && s.p_froxel_inject.pipe != VK_NULL_HANDLE && s.p_froxel_integrate.pipe != VK_NULL_HANDLE) {
        if (e->froxel_raw[prev_idx].layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            clear_tex_ro(cb, e->froxel_raw[prev_idx], 0.0f, 0.0f, 0.0f, 0.0f);
        }
        transition_tex(cb, e->froxel_raw[curr_idx], VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

        FroxelPush fpc = {};
        for (int c = 0; c < 4; ++c) {
            fpc.c2p_row0[c] = static_cast<float>(c2p.at(0, c));
            fpc.c2p_row1[c] = static_cast<float>(c2p.at(1, c));
            fpc.c2p_row2[c] = static_cast<float>(c2p.at(2, c));
        }
        fpc.prev_proj_xy[0] = prev_mul_x;
        fpc.prev_proj_xy[1] = prev_mul_y;
        fpc.prev_proj_xy[2] = static_cast<float>(e->prev_cam.jit_x);
        fpc.prev_proj_xy[3] = static_cast<float>(e->prev_cam.jit_y);
        const PbrWorldProfileSnapshot wp_frox = pbr_world_profile_snapshot();
        fpc.vol_params[0] = std::clamp(cfg.volumetric_density * wp_frox.froxel_density_scale, 0.05f, 2.0f);
        fpc.vol_params[1] = std::clamp(cfg.volumetric_anisotropy, 0.10f, 0.92f);
        fpc.vol_params[2] = std::clamp(cfg.volumetric_pt_boost, 0.0f, 2.5f);
        fpc.vol_params[3] = std::clamp(cfg.volumetric_height_falloff, 0.0f, 0.15f);
        const bool frox_has_cluster = (stage1_ran && e->surface_takeover_active);
        const uint32_t frox_dslot = frox_has_cluster ? (e->surface_dslot % PipeObj::kRing) : 0u;
        fpc.vol_misc[0] = 0.5f;
        fpc.vol_misc[1] = 260.0f;
        fpc.vol_misc[2] = std::fmod(static_cast<float>(frame_index) * 0.6180339887f, 1.0f);
        fpc.vol_misc[3] = ((!e->froxel_hist_valid || reset_history) ? 1.0f : 0.0f) + (frox_has_cluster ? 2.0f : 0.0f);
        fpc.grid_dims[0] = 160.0f;
        fpc.grid_dims[1] = 90.0f;
        fpc.grid_dims[2] = 64.0f;
        fpc.grid_dims[3] = 1.0f / 64.0f;

        const uint32_t islot = s.p_froxel_inject.next;
        s.p_froxel_inject.next = (s.p_froxel_inject.next + 1) % PipeObj::kRing;
        VkDescriptorSet iset = s.p_froxel_inject.sets[islot];
        write_desc_compute(dev->device(), iset, {
            {s.nearest, {e->csm_depth[0].img.view, e->csm_depth[0].layout}},
            {s.nearest, {e->csm_depth[1].img.view, e->csm_depth[1].layout}},
            {s.nearest, {e->csm_depth[2].img.view, e->csm_depth[2].layout}},
            {s.nearest, {e->sky_probe[curr_idx].img.view, e->sky_probe[curr_idx].layout}},
            {s.linear, {e->froxel_raw[prev_idx].img.view, e->froxel_raw[prev_idx].layout}},
        }, {e->froxel_raw[curr_idx].img.view}, s.comp_ubos[cslot].buffer, sizeof ubo,
           s.cluster_ssbos[frox_dslot].buffer, sizeof(PbrClusterLightsBlob));

        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_froxel_inject.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_froxel_inject.pl, 0, 1, &iset, 0, nullptr);
        vkCmdPushConstants(cb, s.p_froxel_inject.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof fpc, &fpc);
        vkCmdDispatch(cb, 20, 12, 64);

        transition_tex(cb, e->froxel_raw[curr_idx], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

        transition_tex(cb, e->froxel_acc, VK_IMAGE_LAYOUT_GENERAL,
                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

        FroxelIntPush ipc = {};
        ipc.params[0] = 160.0f;
        ipc.params[1] = 90.0f;
        ipc.params[2] = 0.5f;
        ipc.params[3] = 260.0f;
        ipc.params2[0] = ubo.engine_sun_dir[3];

        const uint32_t rslot = s.p_froxel_integrate.next;
        s.p_froxel_integrate.next = (s.p_froxel_integrate.next + 1) % PipeObj::kRing;
        VkDescriptorSet rset = s.p_froxel_integrate.sets[rslot];
        write_desc_compute(dev->device(), rset, {
            {s.nearest, {e->froxel_raw[curr_idx].img.view, e->froxel_raw[curr_idx].layout}},
        }, {e->froxel_acc.img.view});

        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_froxel_integrate.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_froxel_integrate.pl, 0, 1, &rset, 0, nullptr);
        vkCmdPushConstants(cb, s.p_froxel_integrate.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof ipc, &ipc);
        vkCmdDispatch(cb, 20, 12, 1);

        transition_tex(cb, e->froxel_acc, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        e->froxel_hist_valid = true;
    } else {
        e->froxel_hist_valid = false;
        if (e->froxel_acc.layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            clear_tex_ro(cb, e->froxel_acc, 0.0f, 0.0f, 0.0f, 1.0f);
        }
    }

    // Synchronize Stage 1's probe_buf stage writes before Stage 2 reads/updates probe_buf.data[9..10].
    if (stage1_ran && probe_job.active && s.probe_buf) {
        VkMemoryBarrier2 pmb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        pmb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        pmb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        pmb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        pmb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        VkDependencyInfo pdi = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        pdi.memoryBarrierCount = 1;
        pdi.pMemoryBarriers = &pmb;
        vkCmdPipelineBarrier2(cb, &pdi);
    }

    // §1122 Three-Rate Probe Phase A: runs on-demand right before Pass 6 overwrites oe->out_color
    // (while oe->orig_hdr, Stage 1 oe->out_color, scene_color, and live post-forward RT1 are all live simultaneously).
    if (stats_job.active) {
        stats_dispatch_phase_a(*dev, cb, e, oe, stats_job, stage1_ran,
                               scene_color, scene_layout, late_depth, late_layout,
                               emissive_rt1, emissive_layout,
                               e->gi_hist[curr_idx], cs_dst, e->ssr_hist[curr_idx],
                               scene_extent, cslot);
    }

    // Pass 6: Full-res bilateral upsample & Phase 2B composite (Stage 2 post-translucency, or unified fallback)
    transition_tex(cb, oe->out_color, VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    if (!e->shadow_mask_valid) {
        clear_tex_ro(cb, e->shadow_mask, 1.0f, 1.0f, 1.0f, 1.0f);
    }

    VkDescriptorSet cset = s.p_comp.sets[cslot];
    write_desc_compute(dev->device(), cset, {
        {s.nearest, {scene_color, scene_layout}},
        {s.nearest, {e->gbuf_col.img.view, e->gbuf_col.layout}},
        {s.nearest, {e->gbuf_etc.img.view, e->gbuf_etc.layout}},
        {s.nearest, {e->gbuf_nom.img.view, e->gbuf_nom.layout}},
        {s.nearest, {e->lin_depth.img.view, e->lin_depth.layout}},
        {s.linear, {e->gi_hist[curr_idx].img.view, e->gi_hist[curr_idx].layout}},
        {s.linear, {cs_dst.img.view, cs_dst.layout}},
        {s.linear, {e->ssr_hist[curr_idx].img.view, e->ssr_hist[curr_idx].layout}},
        {s.nearest, {e->sky_probe[curr_idx].img.view, e->sky_probe[curr_idx].layout}},
        {s.linear, {e->shadow_mask.img.view, e->shadow_mask.layout}},
        {s.nearest, {e->csm_depth[0].img.view, e->csm_depth[0].layout}},
        {s.nearest, {e->csm_depth[1].img.view, e->csm_depth[1].layout}},
        {s.nearest, {e->csm_depth[2].img.view, e->csm_depth[2].layout}},
        {s.linear, {e->froxel_acc.img.view, e->froxel_acc.layout}},
        {s.nearest, {late_depth ? late_depth : e->lin_depth.img.view,
                     late_depth ? late_layout : e->lin_depth.layout}},
        {s.repeat_linear, {s.cloud_vol_3d.img.view, s.cloud_vol_3d.layout}},
        {s.nearest, {e->gbuf_sem.img.view, e->gbuf_sem.layout}},
    }, {oe->out_color.img.view}, s.comp_ubos[cslot].buffer, sizeof ubo,
       s.toon_grad_buf.buffer, s.toon_grad_buf.size,
       s.probe_buf.buffer, s.probe_buf.size);

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_comp.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_comp.pl, 0, 1, &cset, 0, nullptr);
    vkCmdDispatch(cb, (scene_extent.width + 7) / 8, (scene_extent.height + 7) / 8, 1);

    img_barrier(cb, oe->out_color.img.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);

    // Pass 7 (optional): Modern 5-Mip Karis-Averaged Soft Bloom + R2-A Exposure-Space Hue-Preserving ToneMap Soft Shoulder
    // (lazily allocates mips only when Soft Bloom is enabled; bloom_out allocated whenever Soft Bloom or ToneMap Shoulder runs; skipped in debug views)
    TrackedTex* final_out = &oe->out_color;
    const bool dbg_clean = (dbg.debug_view == 0 && !char_live.show_submat_mask && !mat_live.show_hit_mask);
    const bool want_soft_bloom = light_live.enabled && light_live.soft_bloom_enable &&
                                 light_live.soft_bloom_strength > 0.001f && dbg_clean;
    const bool have_live_tm_exp = std::isfinite(tm_exposure) && tm_exposure > 0.05f && tm_exposure < 120.0f;
    const float tm_exp_scale = have_live_tm_exp ? std::clamp(tm_exposure, 0.20f, 48.0f) : 0.0f;
    const HdrState hs_live = hdr_state();
    // Follow the live swapchain output kind (not just startup scene_hdr) so switching F1 HDR->Off takes effect immediately,
    // and in live HDR output scale the shoulder ceiling to hs_live.peak_ratio so HDR peak luminance is never clipped.
    const bool hdr_output_live = hs_live.scene_hdr && hs_live.output != OutputKind::Sdr8 && hs_live.peak_ratio > 1.05f;
    const float tm_ceiling = hdr_output_live ? std::clamp(hs_live.peak_ratio, 1.05f, 12.0f) : 1.0f;
    const float base_knee = std::clamp(light_live.tonemap_shoulder_knee, 0.40f, 0.95f);
    const float tm_eff_knee = (hdr_output_live ? std::max(base_knee, 0.85f) : base_knee) * tm_ceiling;
    const bool want_tm_shoulder = light_live.enabled && light_live.tonemap_shoulder_enable &&
                                  light_live.tonemap_shoulder_strength > 0.001f &&
                                  have_live_tm_exp && dbg_clean;
    if ((want_soft_bloom || want_tm_shoulder) && scene_extent.width >= 64 && scene_extent.height >= 64) {
        if (!oe->bloom_out.img) {
            gfx::ImageDesc bo;
            bo.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            bo.width = scene_extent.width;
            bo.height = scene_extent.height;
            bo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            bo.name = "pbr_bloom_out";
            (void)dev->create_image(bo, &oe->bloom_out.img);
        }
        bool bloom_chain_ok = false;
        float exp_scale = 1.0f;
        float b_str = 0.0f;
        if (want_soft_bloom && oe->bloom_out.img) {
            if (!oe->bloom_ready) {
                bool ok = true;
                uint32_t mw = scene_extent.width, mh = scene_extent.height;
                for (uint32_t i = 0; i < OutEntry::kBloomMips && ok; ++i) {
                    mw = std::max(mw / 2u, 1u);
                    mh = std::max(mh / 2u, 1u);
                    oe->bloom_w[i] = mw;
                    oe->bloom_h[i] = mh;
                    gfx::ImageDesc bd;
                    bd.format = VK_FORMAT_R16G16B16A16_SFLOAT;
                    bd.width = mw;
                    bd.height = mh;
                    bd.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
                    bd.name = "pbr_bloom_down";
                    if (dev->create_image(bd, &oe->bloom_down[i].img) != VK_SUCCESS) ok = false;
                    if (ok && i < OutEntry::kBloomMips - 1) {
                        bd.name = "pbr_bloom_up";
                        if (dev->create_image(bd, &oe->bloom_up[i].img) != VK_SUCCESS) ok = false;
                    }
                }
                if (ok) {
                    oe->bloom_ready = true;
                } else {
                    for (auto& t : oe->bloom_down) t.destroy(*dev);
                    for (auto& t : oe->bloom_up) t.destroy(*dev);
                }
            }
            if (oe->bloom_ready) {
                const float sun_luma = 0.2126f * std::max(ubo.engine_sun_col[0], 0.0f) +
                                       0.7152f * std::max(ubo.engine_sun_col[1], 0.0f) +
                                       0.0722f * std::max(ubo.engine_sun_col[2], 0.0f);
                const float day_w = std::clamp(ubo.engine_sun_dir[3] * std::clamp(sun_luma / 2.5f, 0.0f, 1.0f), 0.0f, 1.0f);
                const float adapt_scale = 0.42f + 0.58f * day_w;
                // Operate Soft Bloom in live exposed space (col * exp_scale -> prefilter & shoulder -> / exp_scale)
                // using XC2's own per-frame bloom exposure (931dc23486c3f879 fp_c3[18].w), keeping Uraya cavern
                // bioluminescent flora cores & halos exposure-invariant without blowing out sunny daytime scenes.
                const bool have_live_exp = std::isfinite(bloom_exposure) && bloom_exposure > 0.05f && bloom_exposure < 120.0f;
                exp_scale = have_live_exp ? std::clamp(bloom_exposure, 0.20f, 48.0f) : 1.0f;
                const PbrWorldProfileSnapshot wp_blm = pbr_world_profile_snapshot();
                const float eff_blm_thresh = std::clamp(light_live.soft_bloom_threshold * wp_blm.bloom_thresh_scale, 0.15f, 3.0f);
                const float b_thresh = have_live_exp
                    ? eff_blm_thresh
                    : std::max(std::clamp(eff_blm_thresh, 0.2f, 3.0f) * adapt_scale, 0.08f);
                const float b_knee = b_thresh * 0.65f;
                const float b_radius = std::clamp(light_live.soft_bloom_radius, 0.2f, 1.2f);
                b_str = std::clamp(light_live.soft_bloom_strength, 0.0f, 1.5f);

                // Prefer live post-forward RT1 (t423/t503/t519), which preserves 7-MRT pre-deferred RT6 + native deferred
                // emissive + post-deferred forward flora & VFX composite writes; fall back to Stage 1 oe->out_emissive only
                // if live RT1 was unavailable.
                const bool have_live_rt1 = (emissive_rt1 != VK_NULL_HANDLE && emissive_layout != VK_IMAGE_LAYOUT_UNDEFINED);
                const bool have_stage1_rt1 = (!have_live_rt1 && stage1_ran && oe->emissive_written && static_cast<bool>(oe->out_emissive.img));
                const bool have_rt1_emissive = have_live_rt1 || have_stage1_rt1;
                const float vbloom_active = pbr_vanilla_bloom_scale();
                // Vanilla Bloom amplifies raw RT1 by fp_c3[18].z (~9.0x-13.5x) and sums wide separable Gaussian octaves;
                // calibrate Soft Bloom RT1 gain against apply_scale (b_str * 0.45) and native bloom_rt1_mul so thin
                // glowing flora blades keep full halo energy while b_soft shoulder protects bright torches.
                const float apply_scale = std::max(b_str * 0.45f, 0.06f);
                const float native_rt1_scale = (std::isfinite(bloom_rt1_mul) && bloom_rt1_mul > 0.5f && bloom_rt1_mul < 80.0f)
                    ? std::clamp(bloom_rt1_mul / 9.0f, 0.75f, 3.0f)
                    : 1.0f;
                const float rt1_em_gain = have_rt1_emissive
                    ? (std::clamp((5.4f * native_rt1_scale) / apply_scale, 5.0f, 64.0f) * std::clamp(1.0f - vbloom_active, 0.0f, 1.0f))
                    : 0.0f;
                if (have_stage1_rt1) {
                    transition_tex(cb, oe->out_emissive, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                   VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                }

                // 5-mip Jimenez downsample chain (mip 0 uses Karis average on HDR RT0 + non-Karis 13-tap on live RT1 emissive)
                for (uint32_t i = 0; i < OutEntry::kBloomMips; ++i) {
                    TrackedTex& dst = oe->bloom_down[i];
                    const VkImageView src_view = (i == 0) ? oe->out_color.img.view : oe->bloom_down[i - 1].img.view;
                    const VkImageLayout src_lay = (i == 0) ? oe->out_color.layout : oe->bloom_down[i - 1].layout;
                    const VkImageView em_view = (i == 0 && have_live_rt1) ? emissive_rt1
                                              : (i == 0 && have_stage1_rt1) ? oe->out_emissive.img.view
                                              : src_view;
                    const VkImageLayout em_lay = (i == 0 && have_live_rt1) ? emissive_layout
                                               : (i == 0 && have_stage1_rt1) ? oe->out_emissive.layout
                                               : src_lay;
                    const uint32_t sw = (i == 0) ? scene_extent.width : oe->bloom_w[i - 1];
                    const uint32_t sh = (i == 0) ? scene_extent.height : oe->bloom_h[i - 1];
                    transition_tex(cb, dst, VK_IMAGE_LAYOUT_GENERAL,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
                    VkDescriptorSet dset = s.p_bloom_down[i].sets[cslot];
                    write_desc_compute(dev->device(), dset,
                                       {{s.linear, {src_view, src_lay}}, {s.linear, {em_view, em_lay}}},
                                       {dst.img.view});
                    BloomDownPush bp = {};
                    bp.dims[0] = static_cast<float>(oe->bloom_w[i]);
                    bp.dims[1] = static_cast<float>(oe->bloom_h[i]);
                    bp.dims[2] = 1.0f / static_cast<float>(std::max(sw, 1u));
                    bp.dims[3] = 1.0f / static_cast<float>(std::max(sh, 1u));
                    bp.params[0] = (i == 0) ? 1.0f : 0.0f;
                    bp.params[1] = b_thresh;
                    bp.params[2] = b_knee;
                    bp.params[3] = 24.0f;
                    bp.extra[0] = (i == 0) ? rt1_em_gain : 0.0f;
                    bp.extra[1] = ubo.cfg0[3];
                    bp.extra[2] = exp_scale;
                    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_bloom_down[i].pipe);
                    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_bloom_down[i].pl, 0, 1, &dset, 0, nullptr);
                    vkCmdPushConstants(cb, s.p_bloom_down[i].pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof bp, &bp);
                    vkCmdDispatch(cb, (oe->bloom_w[i] + 7) / 8, (oe->bloom_h[i] + 7) / 8, 1);
                    transition_tex(cb, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                }

                // 4-mip progressive 9-tap tent upsample chain
                for (int i = static_cast<int>(OutEntry::kBloomMips) - 2; i >= 0; --i) {
                    TrackedTex& prev_up = (i == static_cast<int>(OutEntry::kBloomMips) - 2) ? oe->bloom_down[i + 1] : oe->bloom_up[i + 1];
                    TrackedTex& curr_dn = oe->bloom_down[i];
                    TrackedTex& dst = oe->bloom_up[i];
                    transition_tex(cb, dst, VK_IMAGE_LAYOUT_GENERAL,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
                    VkDescriptorSet uset = s.p_bloom_up[i].sets[cslot];
                    write_desc_compute(dev->device(), uset,
                                       {{s.linear, {prev_up.img.view, prev_up.layout}},
                                        {s.linear, {curr_dn.img.view, curr_dn.layout}}},
                                       {dst.img.view});
                    BloomPush bp = {};
                    bp.dims[0] = static_cast<float>(oe->bloom_w[i]);
                    bp.dims[1] = static_cast<float>(oe->bloom_h[i]);
                    bp.dims[2] = 1.0f / static_cast<float>(std::max(oe->bloom_w[i + 1], 1u));
                    bp.dims[3] = 1.0f / static_cast<float>(std::max(oe->bloom_h[i + 1], 1u));
                    bp.params[0] = 0.55f + 1.35f * b_radius;
                    bp.params[1] = std::clamp(0.42f + 0.45f * b_radius, 0.30f, 0.90f);
                    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_bloom_up[i].pipe);
                    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_bloom_up[i].pl, 0, 1, &uset, 0, nullptr);
                    vkCmdPushConstants(cb, s.p_bloom_up[i].pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof bp, &bp);
                    vkCmdDispatch(cb, (oe->bloom_w[i] + 7) / 8, (oe->bloom_h[i] + 7) / 8, 1);
                    transition_tex(cb, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                }
                bloom_chain_ok = true;
            }
        }

        if (oe->bloom_out.img && (bloom_chain_ok || want_tm_shoulder)) {
            // Full-res energy-conserving soft bloom apply + R2-A exposure-space hue-preserving ToneMap soft shoulder
            transition_tex(cb, oe->bloom_out, VK_IMAGE_LAYOUT_GENERAL,
                           VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            VkDescriptorSet aset = s.p_bloom_apply.sets[cslot];
            const VkImageView bloom_src_view = bloom_chain_ok ? oe->bloom_up[0].img.view : oe->out_color.img.view;
            const VkImageLayout bloom_src_lay = bloom_chain_ok ? oe->bloom_up[0].layout : oe->out_color.layout;
            write_desc_compute(dev->device(), aset,
                               {{s.nearest, {oe->out_color.img.view, oe->out_color.layout}},
                                {s.linear, {bloom_src_view, bloom_src_lay}}},
                               {oe->bloom_out.img.view});
            BloomApplyPush ap = {};
            ap.dims[0] = static_cast<float>(scene_extent.width);
            ap.dims[1] = static_cast<float>(scene_extent.height);
            ap.dims[2] = 1.0f / static_cast<float>(scene_extent.width);
            ap.dims[3] = 1.0f / static_cast<float>(scene_extent.height);
            ap.params[0] = bloom_chain_ok ? b_str : 0.0f;
            ap.params[1] = ubo.cfg0[3]; // split_x
            ap.params[2] = 1.0f / exp_scale;
            ap.params[3] = want_tm_shoulder ? std::clamp(light_live.tonemap_shoulder_strength, 0.0f, 1.0f) : 0.0f;
            ap.tm[0] = tm_eff_knee;
            ap.tm[1] = want_tm_shoulder ? tm_exp_scale : 0.0f;
            ap.tm[2] = (want_tm_shoulder && tm_exp_scale > 0.01f) ? (1.0f / tm_exp_scale) : 1.0f;
            ap.tm[3] = tm_ceiling;
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_bloom_apply.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_bloom_apply.pl, 0, 1, &aset, 0, nullptr);
            vkCmdPushConstants(cb, s.p_bloom_apply.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof ap, &ap);
            vkCmdDispatch(cb, (scene_extent.width + 7) / 8, (scene_extent.height + 7) / 8, 1);
            img_barrier(cb, oe->bloom_out.img.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                        VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
            final_out = &oe->bloom_out;
        }
    }

    // Read-only single-pixel G-Buffer + true 4-item energy breakdown probe (zero GPU work unless user clicked to pick).
    probe_dispatch(*dev, cb, e, probe_job, scene_color, scene_layout,
                   e->gi_hist[curr_idx], cs_dst, e->ssr_hist[curr_idx], e->sky_probe[curr_idx], *final_out,
                   scene_extent, cslot, serial);

    // §1122 Three-Rate Probe Phase B: captures Stage 2 atmo/froxel + Soft Bloom + final HDR & copies 4 KiB to readback.
    if (stats_job.active) {
        stats_dispatch_phase_b(*dev, cb, e, oe, stats_job, stage1_ran,
                               scene_color, scene_layout, *final_out,
                               emissive_rt1, emissive_layout,
                               e->gi_hist[curr_idx], cs_dst, e->ssr_hist[curr_idx],
                               scene_extent, cslot, serial);
    }

    e->prev_cam = cam;
    e->hist_valid = true;
    e->hist_idx ^= 1u;
    e->surface_done = false;
    e->shadow_mask_valid = false;
    e->csm_valid = false;
    {
        std::lock_guard<std::mutex> lk(s.cam_mu);
        s.ubo_cam.valid = false;
    }

    {
        std::lock_guard<std::mutex> lk(s.diag_mu);
        ++s.diag.eval_frames;
        s.diag.scene_w = scene_extent.width;
        s.diag.scene_h = scene_extent.height;
        s.diag.cam_source = cam_src;
        copy_str(s.diag.last_skip, sizeof s.diag.last_skip, "ok");
    }
    maybe_write_diag_json();

    if (out_image) *out_image = final_out->img.image;
    return final_out->img.view;
}

bool pbr_run_dof(void* gfx_device, VkCommandBuffer cb,
                 VkImageView scene_color, VkImageLayout scene_layout,
                 VkImageView depth24_view, VkImageLayout depth24_layout,
                 VkExtent2D scene_extent, const float coc_params[4],
                 float radius_u, uint64_t serial, uint64_t /*completed*/) {
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    State& s = st();
    if (!ensure_init(dev) || !cb || !scene_color || !depth24_view || !coc_params ||
        scene_extent.width < 64 || scene_extent.height < 64 || !s.p_dof_gather.pipe) {
        return false;
    }
    OutEntry* oe = get_or_create_out_entry(*dev, scene_extent.width, scene_extent.height);
    if (!oe) return false;
    oe->last_used = serial;
    if (!oe->dof_out.img) {
        gfx::ImageDesc dd;
        dd.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        dd.width = scene_extent.width;
        dd.height = scene_extent.height;
        dd.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        dd.name = "pbr_dof_out";
        if (dev->create_image(dd, &oe->dof_out.img) != VK_SUCCESS) return false;
    }

    const PbrDebugLive dbg = pbr_debug_live();
    const PbrGen2LightingLive light_live = pbr_gen2_lighting_live();
    const float rad_scale = std::clamp(light_live.dof_radius_scale, 0.50f, 1.50f);
    const float eff_ru = std::clamp(radius_u * rad_scale, 0.002f, 0.036f);
    const float aspect = static_cast<float>(scene_extent.width) / static_cast<float>(std::max(scene_extent.height, 1u));
    const float eff_rv = eff_ru * aspect;
    const float split_x = std::clamp(dbg.split_x, 0.0f, 1.0f);

    transition_tex(cb, oe->dof_out, VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                   VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    const uint32_t dslot = s.p_dof_gather.next;
    s.p_dof_gather.next = (s.p_dof_gather.next + 1u) % PipeObj::kRing;
    VkDescriptorSet dset = s.p_dof_gather.sets[dslot];
    write_desc_compute(dev->device(), dset,
                       {{s.linear, {scene_color, scene_layout}},
                        {s.nearest, {depth24_view, depth24_layout}}},
                       {oe->dof_out.img.view});

    DofPush dp = {};
    dp.dims[0] = static_cast<float>(scene_extent.width);
    dp.dims[1] = static_cast<float>(scene_extent.height);
    dp.dims[2] = 1.0f / static_cast<float>(scene_extent.width);
    dp.dims[3] = 1.0f / static_cast<float>(scene_extent.height);
    dp.coc[0] = coc_params[0];
    dp.coc[1] = coc_params[1];
    dp.coc[2] = coc_params[2];
    dp.coc[3] = coc_params[3];
    dp.params[0] = eff_ru;
    dp.params[1] = eff_rv;
    dp.params[2] = split_x;
    dp.params[3] = 0.0f;

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_dof_gather.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_dof_gather.pl, 0, 1, &dset, 0, nullptr);
    vkCmdPushConstants(cb, s.p_dof_gather.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof dp, &dp);
    vkCmdDispatch(cb, (scene_extent.width + 7u) / 8u, (scene_extent.height + 7u) / 8u, 1u);
    return true;
}

void pbr_copy_dof_back(void* gfx_device, VkCommandBuffer cb,
                       VkImage dst_hdr_image, VkExtent2D scene_extent) {
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    if (!ensure_init(dev) || !cb || !dst_hdr_image || scene_extent.width < 64 || scene_extent.height < 64) return;
    OutEntry* oe = get_or_create_out_entry(*dev, scene_extent.width, scene_extent.height);
    if (!oe || !oe->dof_out.img) return;

    transition_tex(cb, oe->dof_out, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

    VkImageBlit blit = {};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {static_cast<int32_t>(oe->w), static_cast<int32_t>(oe->h), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {static_cast<int32_t>(scene_extent.width), static_cast<int32_t>(scene_extent.height), 1};
    vkCmdBlitImage(cb, oe->dof_out.img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst_hdr_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, VK_FILTER_NEAREST);
}

static bool ensure_waterfall_tex(gfx::Device& dev, TrackedTex& t, uint32_t w, uint32_t h, const char* name) {
    if (t.img) return true;
    gfx::ImageDesc d{};
    d.width = w;
    d.height = h;
    d.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    d.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
              VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    d.name = name;
    if (dev.create_image(d, &t.img) != VK_SUCCESS) return false;
    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

bool pbr_waterfall_capture_pre(void* gfx_device, VkCommandBuffer cb,
                               VkImage src_hdr_image, VkExtent2D scene_extent) {
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    if (!ensure_init(dev) || !cb || !src_hdr_image ||
        scene_extent.width < 64 || scene_extent.height < 64 || !st().p_waterfall_enhance.pipe) {
        return false;
    }
    OutEntry* oe = get_or_create_out_entry(*dev, scene_extent.width, scene_extent.height);
    if (!oe || !ensure_waterfall_tex(*dev, oe->water_pre, oe->w, oe->h, "pbr_water_pre")) return false;

    transition_tex(cb, oe->water_pre, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    VkImageBlit blit = {};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {static_cast<int32_t>(scene_extent.width), static_cast<int32_t>(scene_extent.height), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {static_cast<int32_t>(oe->w), static_cast<int32_t>(oe->h), 1};
    vkCmdBlitImage(cb, src_hdr_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   oe->water_pre.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, VK_FILTER_NEAREST);
    return true;
}

bool pbr_waterfall_run(void* gfx_device, VkCommandBuffer cb,
                       VkImage src_hdr_image, VkExtent2D scene_extent,
                       uint32_t waterfall_draws, float live_exposure,
                       uint64_t serial, uint64_t completed) {
    (void)serial;
    (void)completed;
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    State& s = st();
    if (!ensure_init(dev) || !cb || !src_hdr_image ||
        scene_extent.width < 64 || scene_extent.height < 64 || !s.p_waterfall_enhance.pipe) {
        return false;
    }
    const PbrGen2WorldLive wd = pbr_gen2_world_live();
    if (!wd.enabled || !wd.waterfall_pbr_enable) return false;
    OutEntry* oe = get_or_create_out_entry(*dev, scene_extent.width, scene_extent.height);
    if (!oe || !oe->water_pre.img) return false;
    if (!ensure_waterfall_tex(*dev, oe->water_post, oe->w, oe->h, "pbr_water_post") ||
        !ensure_waterfall_tex(*dev, oe->water_out, oe->w, oe->h, "pbr_water_out")) {
        return false;
    }

    transition_tex(cb, oe->water_post, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageBlit blit = {};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {static_cast<int32_t>(scene_extent.width), static_cast<int32_t>(scene_extent.height), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {static_cast<int32_t>(oe->w), static_cast<int32_t>(oe->h), 1};
    vkCmdBlitImage(cb, src_hdr_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   oe->water_post.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, VK_FILTER_NEAREST);

    transition_tex(cb, oe->water_pre, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    transition_tex(cb, oe->water_post, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    transition_tex(cb, oe->water_out, VK_IMAGE_LAYOUT_GENERAL,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    VkImageView depth_view = s.dummy_white_2d.img.view;
    VkImageLayout depth_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (s.last_captured && s.last_captured->lin_depth.img) {
        transition_tex(cb, s.last_captured->lin_depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        depth_view = s.last_captured->lin_depth.img.view;
        depth_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    const uint32_t dslot = s.p_waterfall_enhance.next;
    s.p_waterfall_enhance.next = (s.p_waterfall_enhance.next + 1u) % PipeObj::kRing;
    VkDescriptorSet dset = s.p_waterfall_enhance.sets[dslot];
    write_desc_compute(dev->device(), dset,
                       {{s.linear, {oe->water_pre.img.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
                        {s.linear, {oe->water_post.img.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
                        {s.nearest, {depth_view, depth_layout}}},
                       {oe->water_out.img.view});

    const PbrDebugLive dbg = pbr_debug_live();
    const PbrLightSnapshot el = pbr_light_snapshot();
    const float split_x = std::clamp(dbg.split_x, 0.0f, 1.0f);
    static const auto s_t0 = std::chrono::steady_clock::now();
    const float time_s = std::chrono::duration<float>(std::chrono::steady_clock::now() - s_t0).count();

    float sun_r = 1.0f, sun_g = 1.0f, sun_b = 1.0f, sun_w = 0.5f;
    float sky_r = 0.85f, sky_g = 0.95f, sky_b = 1.05f;
    if (el.valid) {
        sun_w = std::clamp(el.sun_weight, 0.0f, 1.0f);
        const float sl = std::max(0.2126f * std::max(el.sun_color[0], 0.0f) +
                                  0.7152f * std::max(el.sun_color[1], 0.0f) +
                                  0.0722f * std::max(el.sun_color[2], 0.0f), 1e-4f);
        sun_r = std::clamp(el.sun_color[0] / sl, 0.70f, 1.35f);
        sun_g = std::clamp(el.sun_color[1] / sl, 0.70f, 1.35f);
        sun_b = std::clamp(el.sun_color[2] / sl, 0.70f, 1.35f);
        const float al = std::max(0.2126f * std::max(el.ambient_color[0], 0.0f) +
                                  0.7152f * std::max(el.ambient_color[1], 0.0f) +
                                  0.0722f * std::max(el.ambient_color[2], 0.0f), 1e-4f);
        sky_r = std::clamp(el.ambient_color[0] / al, 0.65f, 1.30f);
        sky_g = std::clamp(el.ambient_color[1] / al, 0.65f, 1.30f);
        sky_b = std::clamp(el.ambient_color[2] / al, 0.65f, 1.30f);
    }

    WaterfallPush wp{};
    wp.dims[0] = static_cast<float>(oe->w);
    wp.dims[1] = static_cast<float>(oe->h);
    wp.dims[2] = 1.0f / static_cast<float>(oe->w);
    wp.dims[3] = 1.0f / static_cast<float>(oe->h);
    wp.params0[0] = std::clamp(wd.waterfall_refract_strength, 0.0f, 1.5f);
    wp.params0[1] = std::clamp(wd.waterfall_foam_glow, 0.0f, 1.5f);
    wp.params0[2] = time_s;
    wp.params0[3] = split_x;
    wp.sun_col_w[0] = sun_r;
    wp.sun_col_w[1] = sun_g;
    wp.sun_col_w[2] = sun_b;
    wp.sun_col_w[3] = sun_w;
    const float eff_exp = (std::isfinite(live_exposure) && live_exposure > 0.05f)
        ? std::clamp(live_exposure, 0.25f, 24.0f) : 1.0f;
    wp.sky_col_in[0] = sky_r;
    wp.sky_col_in[1] = sky_g;
    wp.sky_col_in[2] = sky_b;
    wp.sky_col_in[3] = eff_exp;

    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_waterfall_enhance.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.p_waterfall_enhance.pl, 0, 1, &dset, 0, nullptr);
    vkCmdPushConstants(cb, s.p_waterfall_enhance.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof wp, &wp);
    vkCmdDispatch(cb, (oe->w + 7u) / 8u, (oe->h + 7u) / 8u, 1u);

    PbrWaterfallLiveStatus st_live{};
    st_live.active = true;
    st_live.draws = waterfall_draws;
    st_live.width = oe->w;
    st_live.height = oe->h;
    pbr_note_waterfall_live_status(st_live);
    return true;
}

void pbr_waterfall_copy_back(void* gfx_device, VkCommandBuffer cb,
                             VkImage dst_hdr_image, VkExtent2D scene_extent) {
    auto* dev = static_cast<gfx::Device*>(gfx_device);
    if (!ensure_init(dev) || !cb || !dst_hdr_image || scene_extent.width < 64 || scene_extent.height < 64) return;
    OutEntry* oe = get_or_create_out_entry(*dev, scene_extent.width, scene_extent.height);
    if (!oe || !oe->water_out.img) return;

    transition_tex(cb, oe->water_out, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

    VkImageBlit blit = {};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {static_cast<int32_t>(oe->w), static_cast<int32_t>(oe->h), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {static_cast<int32_t>(scene_extent.width), static_cast<int32_t>(scene_extent.height), 1};
    vkCmdBlitImage(cb, oe->water_out.img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dst_hdr_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, VK_FILTER_NEAREST);
}

void pbr_shutdown() {
    State& s = st();
    if (!s.dev) return;
    VkDevice d = s.dev->device();
    s.dev->wait_idle();
    for (auto& e : s.entries) e.destroy(*s.dev);
    s.entries.clear();
    for (auto& o : s.out_entries) o.destroy(*s.dev);
    s.out_entries.clear();
    s.last_captured = nullptr;
    destroy_pipe_obj(d, s.p_lin);
    destroy_pipe_obj(d, s.p_prep);
    destroy_pipe_obj(d, s.p_sky);
    for (auto& po : s.p_ssgi_prefilter) destroy_pipe_obj(d, po);
    destroy_pipe_obj(d, s.p_ssgi);
    destroy_pipe_obj(d, s.p_ssgi_r5);
    destroy_pipe_obj(d, s.p_cs);
    destroy_pipe_obj(d, s.p_ssr);
    destroy_pipe_obj(d, s.p_temp);
    destroy_pipe_obj(d, s.p_shadow_filter);
    destroy_pipe_obj(d, s.p_csm_copy);
    destroy_pipe_obj(d, s.p_froxel_inject);
    destroy_pipe_obj(d, s.p_froxel_integrate);
    destroy_pipe_obj(d, s.p_comp);
    destroy_pipe_obj(d, s.p_deferred);
    destroy_pipe_obj(d, s.p_probe);
    destroy_pipe_obj(d, s.p_stats);
    for (auto& p : s.p_bloom_down) destroy_pipe_obj(d, p);
    for (auto& p : s.p_bloom_up) destroy_pipe_obj(d, p);
    destroy_pipe_obj(d, s.p_bloom_apply);
    destroy_pipe_obj(d, s.p_dof_gather);
    destroy_pipe_obj(d, s.p_waterfall_enhance);
    for (auto& b : s.comp_ubos) {
        if (b) { s.dev->destroy_buffer(b); b = gfx::Buffer{}; }
    }
    for (auto& b : s.shadow_ubos) {
        if (b) { s.dev->destroy_buffer(b); b = gfx::Buffer{}; }
    }
    for (auto& b : s.deferred_ubos) {
        if (b) { s.dev->destroy_buffer(b); b = gfx::Buffer{}; }
    }
    for (auto& b : s.cluster_ssbos) {
        if (b) { s.dev->destroy_buffer(b); b = gfx::Buffer{}; }
    }
    for (auto& b : s.sub_cluster_ssbos) {
        if (b) { s.dev->destroy_buffer(b); b = gfx::Buffer{}; }
    }
    s.dummy_white_2d.destroy(*s.dev);
    if (s.probe_buf) {
        s.dev->destroy_buffer(s.probe_buf);
        s.probe_buf = gfx::Buffer{};
    }
    if (s.stats_gpu_buf) {
        s.dev->destroy_buffer(s.stats_gpu_buf);
        s.stats_gpu_buf = gfx::Buffer{};
    }
    if (s.stats_rb_buf) {
        s.dev->destroy_buffer(s.stats_rb_buf);
        s.stats_rb_buf = gfx::Buffer{};
    }
    {
        std::lock_guard<std::mutex> lk(s.stats_mu);
        s.stats_has_req = false;
        s.stats_inflight = {};
    }
    {
        std::lock_guard<std::mutex> lk(s.probe_mu);
        s.probe_has_req = false;
        s.probe_inflight = {};
        if (s.probe_res.valid || s.probe_res.pending) {
            s.probe_res.pending = false;
            s.probe_res.stale = true;
            copy_str(s.probe_res.status, sizeof s.probe_res.status, "device_reset");
        }
    }
    s.cloud_vol_3d.destroy(*s.dev);
    if (s.cloud_vol_3d_staging) {
        s.dev->destroy_buffer(s.cloud_vol_3d_staging);
        s.cloud_vol_3d_staging = gfx::Buffer{};
    }
    s.cloud_vol_3d_uploaded = false;
    if (s.toon_grad_buf) {
        s.dev->destroy_buffer(s.toon_grad_buf);
        s.toon_grad_buf = gfx::Buffer{};
    }
    s.toon_grad_uploaded = false;
    s.toon_grad_valid = false;
    if (s.pool) { vkDestroyDescriptorPool(d, s.pool, nullptr); vk_gauge_descriptor_pools().sub(1); s.pool = VK_NULL_HANDLE; }
    if (s.nearest) { vkDestroySampler(d, s.nearest, nullptr); vk_gauge_samplers().sub(1); s.nearest = VK_NULL_HANDLE; }
    if (s.repeat_linear) { vkDestroySampler(d, s.repeat_linear, nullptr); vk_gauge_samplers().sub(1); s.repeat_linear = VK_NULL_HANDLE; }
    if (s.linear) { vkDestroySampler(d, s.linear, nullptr); vk_gauge_samplers().sub(1); s.linear = VK_NULL_HANDLE; }
    s.dev = nullptr;
    s.init_tried = false;
    s.init_ok = false;
}

uint32_t pbr_probe_request(float qx, float qy) {
    State& s = st();
    if (!std::isfinite(qx) || !std::isfinite(qy) || qx < 0.0f || qx >= 1.0f || qy < 0.0f || qy >= 1.0f) {
        return 0;
    }
    std::lock_guard<std::mutex> lk(s.probe_mu);
    const uint32_t id = ++s.probe_next_id;
    s.probe_has_req = true;
    s.probe_req_id = id;
    s.probe_req_qx = qx;
    s.probe_req_qy = qy;
    s.probe_res.request_id = id;
    s.probe_res.pending = true;
    s.probe_res.stale = false;
    s.probe_res.qx = qx;
    s.probe_res.qy = qy;
    copy_str(s.probe_res.status, sizeof s.probe_res.status, "pending");
    return id;
}

void pbr_probe_clear() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.probe_mu);
    s.probe_has_req = false;
    s.probe_res = PbrProbeResult{};
}

PbrProbeResult pbr_probe_result() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.probe_mu);
    return s.probe_res;
}

uint32_t pbr_three_rate_request(const char* tag) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.stats_mu);
    const uint32_t id = ++s.stats_next_id;
    s.stats_has_req = true;
    s.stats_req_id = id;
    copy_str(s.stats_req_tag, sizeof s.stats_req_tag, (tag && tag[0]) ? tag : "manual");
    s.stats_res.request_id = id;
    s.stats_res.pending = true;
    copy_str(s.stats_res.status, sizeof s.stats_res.status, "pending");
    return id;
}

PbrThreeRateResult pbr_three_rate_result() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.stats_mu);
    return s.stats_res;
}

void pbr_three_rate_set_env_interval(int mode_or_seconds) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.stats_mu);
    s.stats_env_mode = std::max(0, mode_or_seconds);
    s.stats_env_fired = false;
}

}  // namespace nxrt::extras
