// SPDX-License-Identifier: GPL-3.0-or-later
// Phase 1 PBR & screen-space lighting pass (XeGTAO + Screen-Space Contact Shadows + G-Buffer Debug).
#pragma once
#include <volk.h>

#include <cstddef>
#include <cstdint>

namespace nxrt::extras {

// True when Phase 1 PBR lighting or G-Buffer debug overlay is enabled in the live F1 state.
bool pbr_lighting_wanted();

// Feed camera matrices from G-Buffer vertex UBO0 (same convention as temporal_note_gbuffer).
bool pbr_note_gbuffer_camera(const uint32_t* words, size_t n_words);

// Feed frame-exact CSM 0..2 matrices and shadow tone (fp_c3[4..15], fp_c3[29].xy) from SunShadowMask draw UBO.
bool pbr_note_shadow_mask_ubo(const float* fp_c3, size_t n_floats);

// Telemetry helpers for replay diagnostics (live F1 status + work/pbr_diag.json).
void pbr_note_diag_gbuf_seen();
void pbr_note_diag_gbuf_meta(uint32_t draws, uint32_t draws_after, uint32_t col_id, uint32_t etc_id, uint32_t nom_id, uint32_t dep_id, const char* trigger);
void pbr_note_diag_scene_tex(uint32_t scene_id);
void pbr_note_diag_tonemap(const char* hash);
void pbr_note_diag_skip(const char* reason);

// Copies G-Buffer color targets (col=albedo, etc=metal/gloss/matid, nom=view normal+ao) and linearizes hardware depth.
// Must be called outside any active render pass. `col`, `etc`, `nom` must be in VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
// `depth_view` must be in `depth_layout` (readable by compute shader).
bool pbr_capture_gbuffer(void* gfx_device, VkCommandBuffer cb,
                         VkImage col, VkFormat col_fmt,
                         VkImage etc, VkFormat etc_fmt,
                         VkImage nom, VkFormat nom_fmt,
                         VkImageView depth_view, VkImageLayout depth_layout,
                         VkExtent2D extent, int depth_mode,
                         VkImage vel = VK_NULL_HANDLE, VkFormat vel_fmt = VK_FORMAT_UNDEFINED,
                         VkImage sem_id = VK_NULL_HANDLE);

// Re-copies post-decal G-Buffer color MRTs (COL/ETC/NOM) into the active TargetEntry after deferred decals write
// into them following an earlier G-Buffer capture (e.g. before_shadow_mask), leaving depth/shadow/sem/vel untouched (issue #262).
bool pbr_refresh_gbuffer_mrts(void* gfx_device, VkCommandBuffer cb,
                              VkImage col, VkImage etc, VkImage nom,
                              VkExtent2D extent);

bool pbr_shadow_pcss_wanted();

bool pbr_capture_shadow_mask(void* gfx_device, VkCommandBuffer cb,
                             VkImage src_image, VkFormat src_format,
                             VkExtent2D extent,
                             const VkImageView csm_views[3] = nullptr,
                             const VkImageLayout csm_layouts[3] = nullptr,
                             const VkExtent2D csm_extents[3] = nullptr);

void pbr_copy_shadow_mask_back(void* gfx_device, VkCommandBuffer cb,
                                VkImage dst_image, VkFormat dst_format,
                                VkExtent2D extent);

bool pbr_csm_capture_wanted();
void pbr_capture_csm_cascades(void* gfx_device, VkCommandBuffer cb,
                              const VkImageView views[3], const VkImageLayout layouts[3],
                              const VkExtent2D extents[3], uint32_t count);

// Render-thread zero-skew native DrShdLgtClustered buffer blob (Stage 2B Phase B3).
// Matches ClusterBuf std430 layout byte-for-byte: s0(48) + pt(12288) + spt(16384) + s1(30720) + s2(76800) = 136,240 B.
struct PbrClusterLightsBlob {
    static constexpr size_t kS0Bytes = 48;
    static constexpr size_t kPtBytes = 256 * 48;
    static constexpr size_t kSptBytes = 256 * 64;
    static constexpr size_t kS1Bytes = 3840 * 8;
    static constexpr size_t kS2Bytes = 3840 * 20;
    static constexpr size_t kTotalBytes = kS0Bytes + kPtBytes + kSptBytes + kS1Bytes + kS2Bytes;
    uint32_t s0[12] = {};
    float pt[256 * 12] = {};
    float spt[256 * 16] = {};
    uint32_t s1[3840 * 2] = {};
    uint32_t s2[19200] = {};
};
static_assert(sizeof(PbrClusterLightsBlob) == PbrClusterLightsBlob::kTotalBytes);

struct PbrDeferredCapture {
    enum TexSlot : uint32_t {
        kDep = 0,
        kSpecCol = 1,
        kHalfDepth = 2,
        kTssao = 3,
        kDiffGibl = 4,
        kSpecGibl = 5,
        kBrdfLut = 6,
        kShadowMask = 7,
        kToonDark = 8,
        kToonBright = 9,
        kToonClamp = 10,
        kLiveRt1 = 11,
        kTexCount = 12,
    };
    bool valid = false;
    bool has_sub = false;
    uint32_t class_flags = 0;       // bits 0..4 seen, 8..12 fog, 16..20 wet, 24 subtract
    uint32_t tex_mask = 0;          // bit (1u << TexSlot) set when tex_view[slot] is valid
    float c3[29 * 4] = {};          // 464 B exact native fp_c3[0..28]
    const PbrClusterLightsBlob* main_cluster = nullptr;
    const PbrClusterLightsBlob* sub_cluster = nullptr;
    VkImageView tex_view[kTexCount] = {};
    VkImageLayout tex_layout[kTexCount] = {};
};

// Stage 1 (#2409 post-deferred / pre-translucency) opaque surface PBR pass.
// `src_hdr_image` must be in VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; copies native HDR into internal orig_hdr,
// optionally runs 1:1 DrShdLgtClustered deferred takeover (producing takeover_hdr + out_emissive), and evaluates
// XeGTAO/SSGI/CS/SSR/Temporal + Stage 1 surface composite into OutEntry::out_color.
// Returns true if surface color should be blitted back into the game's HDR RT0 (and RT1 when takeover ran) via pbr_copy_surface_back().
bool pbr_evaluate_surface(void* gfx_device, VkCommandBuffer cb,
                          VkImage src_hdr_image, VkFormat src_hdr_format,
                          VkExtent2D scene_extent, uint32_t frame_index,
                          uint64_t serial, uint64_t completed,
                          const PbrDeferredCapture* deferred_cap = nullptr,
                          bool* out_takeover_active = nullptr);

// Blits Stage 1 PBR surface output back into the game's HDR RT0 (`dst_hdr_image` in TRANSFER_DST_OPTIMAL)
// and, when deferred takeover wrote emissive, RT1 (`dst_emissive_image` in TRANSFER_DST_OPTIMAL)
// before auto-exposure, sky, forward reflection copy, and forward translucent passes.
void pbr_copy_surface_back(void* gfx_device, VkCommandBuffer cb,
                           VkImage dst_hdr_image, VkFormat dst_hdr_format,
                           VkExtent2D scene_extent,
                           VkImage dst_emissive_image = VK_NULL_HANDLE,
                           VkFormat dst_emissive_format = VK_FORMAT_UNDEFINED);

// Keeps OutEntry::out_color/bloom_out tracked layout in sync when external upscalers transition the returned image.
void pbr_note_out_layout(VkImage image, VkImageLayout layout);

// Runs Stage 2 (#3275 pre-ToneMap: SkyProbe + Froxel + post-translucency atmosphere/CloudSea/SoftBloom/Debug/Probe),
// or full unified evaluation if Stage 1 did not run on this frame.
// Must be called outside any active render pass. `scene_color` must be in `scene_layout`.
// `late_depth_mode`: 0=none, 1=generic depth-writing foreground, 2=includes Cloud Sea.
// Returns an RGBA16F VkImageView in VK_IMAGE_LAYOUT_GENERAL (or VK_NULL_HANDLE on failure / if G-Buffer wasn't captured).
VkImageView pbr_evaluate(void* gfx_device, VkCommandBuffer cb,
                         VkImageView scene_color, VkImageLayout scene_layout,
                         VkImageView late_depth, VkImageLayout late_layout,
                         VkExtent2D scene_extent, uint32_t frame_index,
                         uint64_t serial, uint64_t completed,
                         VkImage* out_image = nullptr,
                         int late_depth_mode = 0,
                         VkImageView emissive_rt1 = VK_NULL_HANDLE,
                         VkImageLayout emissive_layout = VK_IMAGE_LAYOUT_UNDEFINED,
                         float bloom_exposure = 0.0f,
                         float bloom_rt1_mul = 0.0f,
                         float tm_exposure = 0.0f);

// R2-B: Runs full-res foreground-safe 24-tap Vogel disc DoF gather into OutEntry::dof_out using native
// fp_c3[1] = (focus_dist, inv_focus_range, max_strength, coc_gamma) and 24-bit linear depth texture.
// Returns true when dof_out was written and ready for pbr_copy_dof_back().
bool pbr_run_dof(void* gfx_device, VkCommandBuffer cb,
                 VkImageView scene_color, VkImageLayout scene_layout,
                 VkImageView depth24_view, VkImageLayout depth24_layout,
                 VkExtent2D scene_extent, const float coc_params[4],
                 float radius_u, uint64_t serial, uint64_t completed);

// Blits OutEntry::dof_out (RGBA16F) back to XC2's main HDR scene target (dst_hdr_image in TRANSFER_DST_OPTIMAL).
void pbr_copy_dof_back(void* gfx_device, VkCommandBuffer cb,
                       VkImage dst_hdr_image, VkExtent2D scene_extent);

// R3-B: Captures pre-waterfall main HDR target (`t502`, in TRANSFER_SRC_OPTIMAL) into OutEntry::water_pre.
bool pbr_waterfall_capture_pre(void* gfx_device, VkCommandBuffer cb,
                               VkImage src_hdr_image, VkExtent2D scene_extent);

// R3-B: Captures post-waterfall `t502` (in TRANSFER_SRC_OPTIMAL), runs `pbr_waterfall_enhance.comp`,
// and blits enhanced RGBA16F result back to `dst_hdr_image` (caller transitions dst to TRANSFER_DST_OPTIMAL after? No:
// this function reads src in TRANSFER_SRC_OPTIMAL, writes OutEntry::water_out, and leaves caller to blit or handles
// copy-back via pbr_waterfall_copy_back()).
bool pbr_waterfall_run(void* gfx_device, VkCommandBuffer cb,
                       VkImage src_hdr_image, VkExtent2D scene_extent,
                       uint32_t waterfall_draws, float live_exposure,
                       uint64_t serial, uint64_t completed);

void pbr_waterfall_copy_back(void* gfx_device, VkCommandBuffer cb,
                             VkImage dst_hdr_image, VkExtent2D scene_extent);

void pbr_shutdown();

}  // namespace nxrt::extras
