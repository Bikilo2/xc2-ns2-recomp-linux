// SPDX-License-Identifier: GPL-3.0-or-later
// ConduitRT Multi-Canvas RTT (RGBA16F Linear Rec.709 Premultiplied) + Linear Premultiplied ImGui Text
// + Analytic Uber-SDF + Exact Linear SDR/HDR10/scRGB Compositor.
#pragma once

#include <volk.h>

#include <cstdint>
#include <map>
#include <vector>

#include "nxrt/extras.h"
#include "nxrt/gfx.h"
#include "nxrt/overlay_canvas.h"

struct ImDrawList;
struct ImFont;

namespace nxrt::extras {

struct SdfCommand {
    gfx::SdfDrawParams params;
    uint64_t tex_handle = 0;         // ImTextureID (VkDescriptorSet of SAMPLED_IMAGE), 0 = none
    uint32_t after_idx_count = 0;    // ImDrawList::IdxBuffer.Size when emitted (preserves exact painter's order)
};

class OverlaySurfacePool {
public:
    OverlaySurfacePool() = default;
    ~OverlaySurfacePool() { shutdown(); }
    OverlaySurfacePool(const OverlaySurfacePool&) = delete;
    OverlaySurfacePool& operator=(const OverlaySurfacePool&) = delete;

    bool init(gfx::Device& dev);
    void shutdown();
    bool initialised() const { return dev_ != nullptr; }

    // Records all registered active canvases into per-layer RGBA16F Linear Premultiplied RTTs,
    // then composites them cleanly onto dst_image/dst_view (AFTER HUDLessColor capture, BEFORE F1 ImGui).
    // Zero GPU cost when no canvases are registered or none emit draws this frame.
    void render_and_composite(VkCommandBuffer cb,
                              VkImage dst_image,
                              VkImageView dst_view,
                              VkFormat dst_format,
                              VkExtent2D dst_extent,
                              uint32_t slot,
                              uint64_t frame_id,
                              OutputKind output_kind,
                              float paper_white_nits,
                              float peak_nits,
                              ImFont* font,
                              uint64_t font_tex_id);

    static constexpr uint32_t kMaxSlots = 3;
    static constexpr uint32_t kCompSetRing = 24;

private:
    struct LayerSlot {
        gfx::Image targets[kMaxSlots] = {};
        bool in_read_layout[kMaxSlots] = {};
        VkExtent2D extent = {};
        ImDrawList* draw_list = nullptr;
        std::vector<SdfCommand> sdf_cmds;
    };

    bool ensure_layer_target(uint32_t layer_idx, VkExtent2D extent);
    bool ensure_scene_copy(VkExtent2D extent, VkFormat fmt);
    bool ensure_slot_vb_ib(uint32_t slot, VkDeviceSize vb_bytes, VkDeviceSize ib_bytes);
    VkPipeline comp_pipeline_for(VkFormat fmt, bool blend_mode);

    gfx::Device* dev_ = nullptr;
    uint32_t generation_ = 1;

    VkSampler linear_sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout tex_set_layout_ = VK_NULL_HANDLE;     // set 0: SAMPLED_IMAGE (matches ImGui 1.92)
    VkDescriptorSetLayout samp_set_layout_ = VK_NULL_HANDLE;    // set 1: SAMPLER
    VkDescriptorSetLayout comp_set_layout_ = VK_NULL_HANDLE;    // set 0: 2x COMBINED_IMAGE_SAMPLER

    VkPipelineLayout text_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout sdf_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout comp_layout_ = VK_NULL_HANDLE;

    VkShaderModule text_vs_ = VK_NULL_HANDLE, text_fs_ = VK_NULL_HANDLE;
    VkShaderModule sdf_vs_ = VK_NULL_HANDLE, sdf_fs_ = VK_NULL_HANDLE;
    VkShaderModule comp_vs_ = VK_NULL_HANDLE, comp_fs_ = VK_NULL_HANDLE;

    VkPipeline text_pipe_ = VK_NULL_HANDLE;   // targets RGBA16F, ONE / ONE_MINUS_SRC_ALPHA
    VkPipeline sdf_pipe_ = VK_NULL_HANDLE;    // targets RGBA16F, ONE / ONE_MINUS_SRC_ALPHA
    std::map<uint64_t, VkPipeline> comp_pipes_;

    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet sampler_set_ = VK_NULL_HANDLE;
    VkDescriptorSet dummy_tex_set_ = VK_NULL_HANDLE;
    VkDescriptorSet comp_sets_[kCompSetRing] = {};
    uint32_t next_comp_set_ = 0;

    gfx::Image dummy_white_;
    LayerSlot layers_[gfx::kMaxCanvasLayers] = {};

    gfx::Image scene_copy_[kMaxSlots] = {};
    bool scene_copy_read_[kMaxSlots] = {};
    VkExtent2D scene_copy_extent_ = {};
    VkFormat scene_copy_format_ = VK_FORMAT_UNDEFINED;

    gfx::Buffer vbs_[kMaxSlots] = {};
    gfx::Buffer ibs_[kMaxSlots] = {};
};

}  // namespace nxrt::extras
