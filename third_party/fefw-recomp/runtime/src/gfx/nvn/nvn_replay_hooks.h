// SPDX-License-Identifier: GPL-3.0-or-later
// Narrow internal seam between the generic NVN replay core (nvn_replay.cpp) and optional
// graphics-enhancement / authoring-workbench extensions:
//   - nvn_replay_pbr_hdr.cpp    (PBR G-Buffer/CSM/evaluate, HDR tonemap/highlight, FSR/TSR upscaling, vanilla bloom, scene VP)
//   - nvn_replay_workbench.cpp  (T1.2 Deep Pick, T2 PNG Texture Export, T3 Hash Texture Override & Highlight, T1.5 Scene Scanner)
// Render thread only. Keeping GState/Pass/BoundDynState private to nvn_replay.cpp establishes a clean
// core-vs-specialization boundary for shared multi-title replay reuse.
#pragma once
#include <cstddef>
#include <cstdint>

#include <volk.h>

#include "nvn_decoded.h"
#include "nvn_gpu_internal.h"
#include "nvn_pipeline.h"

namespace nxrt::nvn::be::gpu {

const GraphicsKey* replay_host_graphics_key();

enum Stage { kVertex = 0, kFragment = 1, kGeometry = 2, kTessCtl = 3, kTessEval = 4, kCompute = 5 };

enum : uint32_t {
    kPipe = 1,
    kDesc = 2,
    kVb = 4,
    kDynVp = 8,
    kDynRaster = 16,
    kDynDepth = 32,
    kDynStencil = 64,
    kDynBias = 128,
    kDynBlend = 256,
    kDescUbo = 512,
    kAllDirty = 0x3ff
};

struct TexResolved {
    Texture* tex = nullptr;
    TextureViewInfo view;
    bool has_view = false;
    const SamplerInfo* smp_ptr = nullptr;
    VkSampler vk_sampler = VK_NULL_HANDLE;
    bool has_sampler = false;
};

struct DeepPickSavedScissor {
    uint32_t q = 0;
    uint32_t sc_count = 0;
    VkRect2D sc[16] = {};
};

struct ReplayUboBind {
    uint64_t addr = 0;
    uint64_t size = 0;
};

// ---- Core host accessors implemented by nvn_replay.cpp -------------------------------------------------------------------------
Frame* replay_host_frame();
const ProgLayout* replay_host_layout();
bool replay_host_end_pass(bool to_pass = false);
void replay_host_mark_dirty(uint32_t mask);

TexResolved replay_host_resolve_texture(const BindingDesc& d);
const TexResolved& replay_host_resolve_texture_ref(const BindingDesc& d, TexResolved& tmp);
ViewRequest replay_host_make_request(const DescriptorBinding& b, const TexResolved& r);
VkImageViewType replay_host_view_type_for(const DescriptorBinding& b);
bool replay_host_shares_image(Texture* a, const Texture* b);
int replay_host_effective_depth_func();

uint32_t replay_host_ncolor();
Texture* replay_host_color_tex(uint32_t i);
Ref<Texture> replay_host_color_tex_ref(uint32_t i);
Texture* replay_host_depth_tex();
Ref<Texture> replay_host_depth_tex_ref();
const ShaderInfo* replay_host_stage(int stage);
ReplayUboBind replay_host_ubo(int stage, uint32_t slot);
ReplayUboBind replay_host_ssbo(int stage, uint32_t slot);
const DepthStencilInfo& replay_host_ds();
const ColorInfo& replay_host_color_info();
const BlendInfo& replay_host_blend(uint32_t i);
int replay_host_depth_mode();

VkExtent2D replay_host_pass_extent();
uint32_t replay_host_pass_ncolor();
VkFormat replay_host_pass_color_fmt(uint32_t i);
Texture* replay_host_pass_depth_tex();
VkFormat replay_host_pass_depth_fmt();
bool replay_host_bound_scissor(uint32_t* out_count, const VkRect2D** out_rects);
bool replay_host_occ_busy();

// ---- PBR / HDR / Upscaler / Scene-Camera specialization hooks (nvn_replay_pbr_hdr.cpp) -----------------------------------------
bool replay_hdr_highlights_kept();
bool replay_hdr_sdr_tone_map(bool xfb, const ShaderInfo* fs_stage);

bool replay_temporal_wanted();
void replay_tsr_cache_clear();
bool replay_tsr_try_bind_ubo(const BindingDesc& d, int idx, const ReplayUboBind& bind, const BufRef& br,
                             VkDeviceSize want, VkDeviceSize align, float ufs, VkDescriptorBufferInfo* out_bi);
bool replay_tsr_jitter_block(uint32_t* words, size_t n_words);

void replay_pbr_adjust_csm_bias(VkBool32* bias, float* factor, float* units);
void replay_pbr_before_draw(const ProgLayout& pl);
void replay_scene_upscale_for_draw(const ProgLayout& pl);
bool replay_pbr_dof_replace_draw(const ProgLayout& pl);
bool replay_scene_upscale_override(const Texture* tex, VkImageView* out_view);

void replay_vanilla_bloom_prepare_draw();
float replay_vanilla_bloom_active_scale();
void replay_vanilla_bloom_abort_draw();
void replay_vanilla_bloom_finish_draw();

void replay_pbr_before_clear_target(Texture* ct, const char* trigger);
bool replay_pbr_sem_id_begin_pass(uint32_t ncolor, const Ref<Texture> color_tex[8], Texture* depth_tex,
                                  VkExtent2D extent, VkImageView* out_view, bool* out_clear);
uint32_t replay_pbr_sem_id_for_draw(const ProgLayout& pl);
void replay_pbr_hdr_shutdown();

// ---- Authoring / Diagnostic Workbench hooks (nvn_replay_workbench.cpp) ---------------------------------------------------------
void replay_workbench_begin_submit(Frame& f);
void replay_workbench_end_submit(Frame& f);
bool replay_workbench_draw_begin(DeepPickSavedScissor* out);
void replay_workbench_draw_end(const DeepPickSavedScissor& saved);
bool replay_workbench_deep_pick_recording();
VkImageView replay_workbench_tex_override_lookup(Texture* t);
uint64_t replay_workbench_tex_content_hash(const Texture* t);
std::string replay_workbench_scene_scan_file(const char* filename);
void replay_workbench_shutdown();

}  // namespace nxrt::nvn::be::gpu
