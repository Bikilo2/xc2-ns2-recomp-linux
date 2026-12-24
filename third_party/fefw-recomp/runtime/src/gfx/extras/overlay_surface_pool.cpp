// SPDX-License-Identifier: GPL-3.0-or-later
#include "extras/overlay_surface_pool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>

#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include "nxrt/log.h"
#include "vk_gauges.h"

namespace nxrt::gfx {
namespace {

struct RegisteredCanvas {
    uint32_t token = 0;
    CanvasLayerId layer = CanvasLayerId::HudBase;
    CanvasDesc desc{};
    CanvasBuildFn fn;
};

struct RegisteredPreHook {
    uint32_t token = 0;
    PreCanvasRenderFn fn;
};

struct CanvasRegistry {
    std::mutex mu;
    uint32_t next_token = 1;
    std::vector<RegisteredCanvas> items;
    std::vector<RegisteredPreHook> pre_hooks;
    std::array<CanvasView, kMaxCanvasLayers> latest_views{};
};

CanvasRegistry& registry() {
    static CanvasRegistry s_reg;
    return s_reg;
}

inline ImU32 rgba_to_imgui(uint32_t rgba) {
    return IM_COL32((rgba >> 24) & 0xFFu, (rgba >> 16) & 0xFFu, (rgba >> 8) & 0xFFu, rgba & 0xFFu);
}

}  // namespace

RectF compute_safe_rect_16x9(uint32_t vp_w, uint32_t vp_h) {
    RectF r{};
    if (vp_w == 0 || vp_h == 0) return r;
    const float fw = static_cast<float>(vp_w);
    const float fh = static_cast<float>(vp_h);
    const float aspect = fw / fh;
    constexpr float k16x9 = 16.0f / 9.0f;
    if (aspect > k16x9 + 0.02f) {
        r.h = fh;
        r.w = fh * k16x9;
        r.x = (fw - r.w) * 0.5f;
        r.y = 0.0f;
    } else if (aspect < k16x9 - 0.02f) {
        r.w = fw;
        r.h = fw / k16x9;
        r.x = 0.0f;
        r.y = (fh - r.h) * 0.5f;
    } else {
        r.x = 0.0f;
        r.y = 0.0f;
        r.w = fw;
        r.h = fh;
    }
    return r;
}

bool point_in_rect(float x, float y, const RectF& r) {
    return x >= r.x && x <= (r.x + r.w) && y >= r.y && y <= (r.y + r.h);
}

void CanvasBuildCtx::emit_sdf(const SdfDrawParams& params, uint64_t opt_tex_handle) const {
    if (!sdf_sink || params.w <= 0.f || params.h <= 0.f || params.alpha <= 0.001f) return;
    auto* cmds = static_cast<std::vector<extras::SdfCommand>*>(sdf_sink);
    const uint32_t after_idx =
        draw_list ? static_cast<uint32_t>(static_cast<const ImDrawList*>(draw_list)->IdxBuffer.Size) : 0u;
    cmds->push_back({params, opt_tex_handle, after_idx});
}

void CanvasBuildCtx::text(float x, float y, float size, uint32_t rgba, const char* str) const {
    if (!draw_list || !font || !str || !*str || size <= 0.f) return;
    auto* dl = static_cast<ImDrawList*>(draw_list);
    auto* f = static_cast<ImFont*>(font);
    dl->AddText(f, size, ImVec2(x, y), rgba_to_imgui(rgba), str);
}

void CanvasBuildCtx::text_outlined(float x, float y, float size, uint32_t rgba, uint32_t outline_rgba, const char* str) const {
    if (!draw_list || !font || !str || !*str || size <= 0.f) return;
    auto* dl = static_cast<ImDrawList*>(draw_list);
    auto* f = static_cast<ImFont*>(font);
    const ImU32 oc = rgba_to_imgui(outline_rgba);
    const float o = std::max(1.0f, size * 0.055f);
    dl->AddText(f, size, ImVec2(x - o, y), oc, str);
    dl->AddText(f, size, ImVec2(x + o, y), oc, str);
    dl->AddText(f, size, ImVec2(x, y - o), oc, str);
    dl->AddText(f, size, ImVec2(x, y + o), oc, str);
    dl->AddText(f, size, ImVec2(x, y), rgba_to_imgui(rgba), str);
}

void CanvasBuildCtx::measure_text(float size, const char* str, float* out_w, float* out_h) const {
    if (!font || !str || !*str || size <= 0.f) {
        if (out_w) *out_w = 0.f;
        if (out_h) *out_h = 0.f;
        return;
    }
    auto* f = static_cast<ImFont*>(font);
    const ImVec2 sz = f->CalcTextSizeA(size, 1e6f, 0.f, str);
    if (out_w) *out_w = sz.x;
    if (out_h) *out_h = sz.y;
}

uint32_t register_canvas(CanvasLayerId layer, const CanvasDesc& desc, CanvasBuildFn build_fn) {
    if (!build_fn || static_cast<uint32_t>(layer) >= kMaxCanvasLayers) return 0;
    auto& r = registry();
    std::lock_guard<std::mutex> lk(r.mu);
    const uint32_t tok = r.next_token++;
    r.items.push_back({tok, layer, desc, std::move(build_fn)});
    return tok;
}

void unregister_canvas(uint32_t token) {
    if (!token) return;
    auto& r = registry();
    std::lock_guard<std::mutex> lk(r.mu);
    r.items.erase(std::remove_if(r.items.begin(), r.items.end(),
                                 [token](const RegisteredCanvas& rc) { return rc.token == token; }),
                  r.items.end());
    // Clear latest_views for any layer that no longer has a registered callback so consumers never read stale views.
    bool still_used[kMaxCanvasLayers] = {};
    for (const auto& rc : r.items) {
        still_used[static_cast<uint32_t>(rc.layer)] = true;
    }
    for (uint32_t i = 0; i < kMaxCanvasLayers; ++i) {
        if (!still_used[i]) r.latest_views[i] = {};
    }
}

bool has_registered_canvases() {
    auto& r = registry();
    std::lock_guard<std::mutex> lk(r.mu);
    return !r.items.empty();
}

CanvasView latest_canvas_view(CanvasLayerId layer) {
    const uint32_t idx = static_cast<uint32_t>(layer);
    if (idx >= kMaxCanvasLayers) return {};
    auto& r = registry();
    std::lock_guard<std::mutex> lk(r.mu);
    return r.latest_views[idx];
}

uint32_t register_pre_canvas_render_hook(PreCanvasRenderFn fn) {
    if (!fn) return 0;
    auto& r = registry();
    std::lock_guard<std::mutex> lk(r.mu);
    const uint32_t tok = r.next_token++;
    r.pre_hooks.push_back({tok, std::move(fn)});
    return tok;
}

void unregister_pre_canvas_render_hook(uint32_t token) {
    if (!token) return;
    auto& r = registry();
    std::lock_guard<std::mutex> lk(r.mu);
    r.pre_hooks.erase(std::remove_if(r.pre_hooks.begin(), r.pre_hooks.end(),
                                     [token](const RegisteredPreHook& h) { return h.token == token; }),
                      r.pre_hooks.end());
}

namespace detail {
void invoke_pre_canvas_render_hooks(Device& dev, VkCommandBuffer cb, uint32_t slot) {
    std::vector<PreCanvasRenderFn> fns;
    {
        auto& r = registry();
        std::lock_guard<std::mutex> lk(r.mu);
        if (r.pre_hooks.empty()) return;
        fns.reserve(r.pre_hooks.size());
        for (const auto& h : r.pre_hooks) fns.push_back(h.fn);
    }
    for (const auto& fn : fns) {
        if (fn) fn(dev, static_cast<void*>(cb), slot);
    }
}
void publish_canvas_view(CanvasLayerId layer, const CanvasView& view) {
    const uint32_t idx = static_cast<uint32_t>(layer);
    if (idx >= kMaxCanvasLayers) return;
    auto& r = registry();
    std::lock_guard<std::mutex> lk(r.mu);
    r.latest_views[idx] = view;
}

void snapshot_registered_canvases(std::vector<std::pair<CanvasLayerId, CanvasBuildFn>>& out) {
    out.clear();
    auto& r = registry();
    std::lock_guard<std::mutex> lk(r.mu);
    out.reserve(r.items.size());
    for (const auto& it : r.items) {
        out.emplace_back(it.layer, it.fn);
    }
}
}  // namespace detail

}  // namespace nxrt::gfx

namespace nxrt::extras {
namespace {

constexpr const char* kTag = "conduit-ui";

#include "extras/conduit_ui_shaders.inc"

struct TextPush {
    float scale[2];
    float translate[2];
    uint32_t meta[4];
};
static_assert(sizeof(TextPush) == 32);

struct SdfPush {
    float rect[4];
    float inv_vp[4];
    float style[4];
    uint32_t colors[4];
    float uv[4];
    uint32_t meta[4];
};
static_assert(sizeof(SdfPush) == 96);

struct CompPush {
    float dest_rect[4];
    float params[4];
};
static_assert(sizeof(CompPush) == 32);

void img_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to,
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
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &di);
}

VkShaderModule make_shader(VkDevice d, const uint32_t* words, size_t bytes) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = words;
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(d, &ci, nullptr, &m) != VK_SUCCESS) return VK_NULL_HANDLE;
    vk_gauge_shader_modules().add(1);
    return m;
}

VkPipelineColorBlendAttachmentState premul_blend_state() {
    VkPipelineColorBlendAttachmentState cba = {};
    cba.blendEnable = VK_TRUE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                       | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    return cba;
}

}  // namespace

bool OverlaySurfacePool::init(gfx::Device& dev) {
    if (dev_) return true;
    dev_ = &dev;
    VkDevice d = dev.device();
    auto fail = [&](const char* what) {
        NXLOG_E(kTag, "%s failed", what);
        shutdown();
        return false;
    };

    // Linear clamp-to-edge sampler shared by text, SDF texture sampling, and compositor.
    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = 0.0f;
    if (vkCreateSampler(d, &sci, nullptr, &linear_sampler_) != VK_SUCCESS) return fail("sampler");
    vk_gauge_samplers().add(1);

    // Set 0 for text & SDF: SAMPLED_IMAGE (100% layout-compatible with ImGui 1.92 ImTextureID).
    {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = 1;
        ci.pBindings = &b;
        if (vkCreateDescriptorSetLayout(d, &ci, nullptr, &tex_set_layout_) != VK_SUCCESS) return fail("tex set layout");
        vk_gauge_descriptor_set_layouts().add(1);
    }
    // Set 1 for text & SDF: SAMPLER.
    {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = 1;
        ci.pBindings = &b;
        if (vkCreateDescriptorSetLayout(d, &ci, nullptr, &samp_set_layout_) != VK_SUCCESS) return fail("samp set layout");
        vk_gauge_descriptor_set_layouts().add(1);
    }
    // Set 0 for compositor: binding 0 = u_canvas, binding 1 = u_scene.
    {
        VkDescriptorSetLayoutBinding bs[2] = {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        };
        VkDescriptorSetLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = 2;
        ci.pBindings = bs;
        if (vkCreateDescriptorSetLayout(d, &ci, nullptr, &comp_set_layout_) != VK_SUCCESS) return fail("comp set layout");
        vk_gauge_descriptor_set_layouts().add(1);
    }

    // Pipeline layouts
    {
        VkDescriptorSetLayout ls[2] = {tex_set_layout_, samp_set_layout_};
        VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(TextPush)};
        VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = 2;
        ci.pSetLayouts = ls;
        ci.pushConstantRangeCount = 1;
        ci.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(d, &ci, nullptr, &text_layout_) != VK_SUCCESS) return fail("text pipeline layout");
        vk_gauge_pipeline_layouts().add(1);
    }
    {
        VkDescriptorSetLayout ls[2] = {tex_set_layout_, samp_set_layout_};
        VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(SdfPush)};
        VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = 2;
        ci.pSetLayouts = ls;
        ci.pushConstantRangeCount = 1;
        ci.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(d, &ci, nullptr, &sdf_layout_) != VK_SUCCESS) return fail("sdf pipeline layout");
        vk_gauge_pipeline_layouts().add(1);
    }
    {
        VkPushConstantRange pcr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(CompPush)};
        VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = 1;
        ci.pSetLayouts = &comp_set_layout_;
        ci.pushConstantRangeCount = 1;
        ci.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(d, &ci, nullptr, &comp_layout_) != VK_SUCCESS) return fail("comp pipeline layout");
        vk_gauge_pipeline_layouts().add(1);
    }

    // Descriptor pool & sets
    {
        VkDescriptorPoolSize sizes[3] = {
            {VK_DESCRIPTOR_TYPE_SAMPLER, 1},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kCompSetRing * 2},
        };
        VkDescriptorPoolCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        ci.maxSets = 2 + kCompSetRing;
        ci.poolSizeCount = 3;
        ci.pPoolSizes = sizes;
        if (vkCreateDescriptorPool(d, &ci, nullptr, &pool_) != VK_SUCCESS) return fail("descriptor pool");
        vk_gauge_descriptor_pools().add(1);

        auto alloc_one = [&](VkDescriptorSetLayout lay, VkDescriptorSet* out) -> bool {
            VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = pool_;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &lay;
            return vkAllocateDescriptorSets(d, &ai, out) == VK_SUCCESS;
        };
        if (!alloc_one(samp_set_layout_, &sampler_set_)) return fail("sampler set");
        if (!alloc_one(tex_set_layout_, &dummy_tex_set_)) return fail("dummy tex set");
        VkDescriptorSetLayout cls[kCompSetRing];
        for (auto& l : cls) l = comp_set_layout_;
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool_;
        ai.descriptorSetCount = kCompSetRing;
        ai.pSetLayouts = cls;
        if (vkAllocateDescriptorSets(d, &ai, comp_sets_) != VK_SUCCESS) return fail("comp sets");
        vk_gauge_descriptor_sets().add(2 + kCompSetRing);
    }

    // Create 1x1 white dummy texture so pure-geometric SDF draws always have a valid set=0 binding.
    {
        gfx::ImageDesc id;
        id.format = VK_FORMAT_R8G8B8A8_UNORM;
        id.width = 1;
        id.height = 1;
        id.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        id.name = "conduit_dummy_white";
        if (dev.create_image(id, &dummy_white_) != VK_SUCCESS) return fail("dummy white image");

        gfx::Buffer stg;
        const uint32_t white = 0xFFFFFFFFu;
        if (dev.create_buffer(4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, gfx::MemoryUse::Upload, &stg, "conduit_dummy_stg") != VK_SUCCESS || !stg.mapped) {
            if (stg) dev.destroy_buffer(stg);
            return fail("dummy white staging");
        }
        std::memcpy(stg.mapped, &white, 4);
        dev.flush_buffer(stg);
        dev.submit_once([&](VkCommandBuffer cb) {
            img_barrier(cb, dummy_white_.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, VK_ACCESS_2_NONE,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            VkBufferImageCopy reg = {};
            reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            reg.imageExtent = {1, 1, 1};
            vkCmdCopyBufferToImage(cb, stg.buffer, dummy_white_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
            img_barrier(cb, dummy_white_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        });
        dev.destroy_buffer(stg);

        VkDescriptorImageInfo samp_ii = {linear_sampler_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        VkDescriptorImageInfo tex_ii  = {VK_NULL_HANDLE, dummy_white_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet ws[2] = {};
        ws[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        ws[0].dstSet = sampler_set_;
        ws[0].descriptorCount = 1;
        ws[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        ws[0].pImageInfo = &samp_ii;
        ws[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        ws[1].dstSet = dummy_tex_set_;
        ws[1].descriptorCount = 1;
        ws[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        ws[1].pImageInfo = &tex_ii;
        vkUpdateDescriptorSets(d, 2, ws, 0, nullptr);
    }

    // Shader modules
    text_vs_ = make_shader(d, kConduitTextVert, sizeof kConduitTextVert);
    text_fs_ = make_shader(d, kConduitTextFrag, sizeof kConduitTextFrag);
    sdf_vs_  = make_shader(d, kConduitSdfVert,  sizeof kConduitSdfVert);
    sdf_fs_  = make_shader(d, kConduitSdfFrag,  sizeof kConduitSdfFrag);
    comp_vs_ = make_shader(d, kConduitCompVert, sizeof kConduitCompVert);
    comp_fs_ = make_shader(d, kConduitCompFrag, sizeof kConduitCompFrag);
    if (!text_vs_ || !text_fs_ || !sdf_vs_ || !sdf_fs_ || !comp_vs_ || !comp_fs_) return fail("shader modules");

    // Fixed RGBA16F pipelines (Linear Premultiplied text + Uber-SDF)
    const VkFormat rtt_fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineColorBlendAttachmentState cba = premul_blend_state();
    VkPipelineColorBlendStateCreateInfo cb_state = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb_state.attachmentCount = 1;
    cb_state.pAttachments = &cba;
    VkPipelineRenderingCreateInfo pri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    pri.colorAttachmentCount = 1;
    pri.pColorAttachmentFormats = &rtt_fmt;

    // 1) Linear Premultiplied ImGui text pipeline
    {
        VkPipelineShaderStageCreateInfo stages[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, text_vs_, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, text_fs_, "main", nullptr},
        };
        VkVertexInputBindingDescription vbd = {0, sizeof(ImDrawVert), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription vad[3] = {
            {0, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<uint32_t>(offsetof(ImDrawVert, pos))},
            {1, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<uint32_t>(offsetof(ImDrawVert, uv))},
            {2, 0, VK_FORMAT_R8G8B8A8_UNORM, static_cast<uint32_t>(offsetof(ImDrawVert, col))},
        };
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &vbd;
        vi.vertexAttributeDescriptionCount = 3;
        vi.pVertexAttributeDescriptions = vad;
        VkGraphicsPipelineCreateInfo gpi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pri};
        gpi.stageCount = 2;
        gpi.pStages = stages;
        gpi.pVertexInputState = &vi;
        gpi.pInputAssemblyState = &ia;
        gpi.pViewportState = &vp;
        gpi.pRasterizationState = &rs;
        gpi.pMultisampleState = &ms;
        gpi.pColorBlendState = &cb_state;
        gpi.pDynamicState = &ds;
        gpi.layout = text_layout_;
        if (vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gpi, nullptr, &text_pipe_) != VK_SUCCESS) return fail("text pipeline");
        vk_gauge_pipelines().add(1);
    }

    // 2) Analytic Uber-SDF pipeline
    {
        VkPipelineShaderStageCreateInfo stages[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, sdf_vs_, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, sdf_fs_, "main", nullptr},
        };
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkGraphicsPipelineCreateInfo gpi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pri};
        gpi.stageCount = 2;
        gpi.pStages = stages;
        gpi.pVertexInputState = &vi;
        gpi.pInputAssemblyState = &ia;
        gpi.pViewportState = &vp;
        gpi.pRasterizationState = &rs;
        gpi.pMultisampleState = &ms;
        gpi.pColorBlendState = &cb_state;
        gpi.pDynamicState = &ds;
        gpi.layout = sdf_layout_;
        if (vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gpi, nullptr, &sdf_pipe_) != VK_SUCCESS) return fail("sdf pipeline");
        vk_gauge_pipelines().add(1);
    }

    NXLOG_I(kTag, "ConduitRT OverlaySurfacePool initialized (RGBA16F Linear Premultiplied + Uber-SDF)");
    return true;
}

void OverlaySurfacePool::shutdown() {
    if (!dev_) return;
    VkDevice d = dev_->device();
    dev_->wait_idle();

    for (uint32_t i = 0; i < gfx::kMaxCanvasLayers; ++i) {
        gfx::detail::publish_canvas_view(static_cast<gfx::CanvasLayerId>(i), {});
        for (uint32_t s = 0; s < kMaxSlots; ++s) {
            if (layers_[i].targets[s]) dev_->destroy_image(layers_[i].targets[s]);
            layers_[i].targets[s] = gfx::Image();
            layers_[i].in_read_layout[s] = false;
        }
        layers_[i].extent = {};
        layers_[i].sdf_cmds.clear();
        delete layers_[i].draw_list;
        layers_[i].draw_list = nullptr;
    }
    for (uint32_t s = 0; s < kMaxSlots; ++s) {
        if (scene_copy_[s]) dev_->destroy_image(scene_copy_[s]);
        scene_copy_[s] = gfx::Image();
        scene_copy_read_[s] = false;
        if (vbs_[s]) dev_->destroy_buffer(vbs_[s]);
        if (ibs_[s]) dev_->destroy_buffer(ibs_[s]);
        vbs_[s] = gfx::Buffer();
        ibs_[s] = gfx::Buffer();
    }
    scene_copy_extent_ = {};
    scene_copy_format_ = VK_FORMAT_UNDEFINED;

    if (dummy_white_) dev_->destroy_image(dummy_white_);
    dummy_white_ = gfx::Image();

    for (auto& [k, p] : comp_pipes_) {
        if (p) { vkDestroyPipeline(d, p, nullptr); vk_gauge_pipelines().sub(1); }
    }
    comp_pipes_.clear();
    if (text_pipe_) { vkDestroyPipeline(d, text_pipe_, nullptr); vk_gauge_pipelines().sub(1); text_pipe_ = VK_NULL_HANDLE; }
    if (sdf_pipe_)  { vkDestroyPipeline(d, sdf_pipe_,  nullptr); vk_gauge_pipelines().sub(1); sdf_pipe_  = VK_NULL_HANDLE; }
    if (text_layout_) { vkDestroyPipelineLayout(d, text_layout_, nullptr); vk_gauge_pipeline_layouts().sub(1); text_layout_ = VK_NULL_HANDLE; }
    if (sdf_layout_)  { vkDestroyPipelineLayout(d, sdf_layout_,  nullptr); vk_gauge_pipeline_layouts().sub(1); sdf_layout_  = VK_NULL_HANDLE; }
    if (comp_layout_) { vkDestroyPipelineLayout(d, comp_layout_, nullptr); vk_gauge_pipeline_layouts().sub(1); comp_layout_ = VK_NULL_HANDLE; }

    if (pool_) {
        vkDestroyDescriptorPool(d, pool_, nullptr);
        vk_gauge_descriptor_pools().sub(1);
        if (sampler_set_) vk_gauge_descriptor_sets().sub(2 + kCompSetRing);
        pool_ = VK_NULL_HANDLE;
    }
    sampler_set_ = dummy_tex_set_ = VK_NULL_HANDLE;
    std::fill(std::begin(comp_sets_), std::end(comp_sets_), VK_NULL_HANDLE);
    next_comp_set_ = 0;

    if (tex_set_layout_)  { vkDestroyDescriptorSetLayout(d, tex_set_layout_,  nullptr); vk_gauge_descriptor_set_layouts().sub(1); tex_set_layout_  = VK_NULL_HANDLE; }
    if (samp_set_layout_) { vkDestroyDescriptorSetLayout(d, samp_set_layout_, nullptr); vk_gauge_descriptor_set_layouts().sub(1); samp_set_layout_ = VK_NULL_HANDLE; }
    if (comp_set_layout_) { vkDestroyDescriptorSetLayout(d, comp_set_layout_, nullptr); vk_gauge_descriptor_set_layouts().sub(1); comp_set_layout_ = VK_NULL_HANDLE; }

    auto kill_sh = [&](VkShaderModule& m) {
        if (m) { vkDestroyShaderModule(d, m, nullptr); vk_gauge_shader_modules().sub(1); m = VK_NULL_HANDLE; }
    };
    kill_sh(text_vs_); kill_sh(text_fs_);
    kill_sh(sdf_vs_);  kill_sh(sdf_fs_);
    kill_sh(comp_vs_); kill_sh(comp_fs_);

    if (linear_sampler_) { vkDestroySampler(d, linear_sampler_, nullptr); vk_gauge_samplers().sub(1); linear_sampler_ = VK_NULL_HANDLE; }
    dev_ = nullptr;
}

bool OverlaySurfacePool::ensure_layer_target(uint32_t layer_idx, VkExtent2D extent) {
    if (!dev_ || layer_idx >= gfx::kMaxCanvasLayers || !extent.width || !extent.height) return false;
    LayerSlot& ls = layers_[layer_idx];
    if (ls.targets[0] && ls.extent.width == extent.width && ls.extent.height == extent.height) return true;

    if (ls.targets[0]) {
        dev_->wait_idle();
        ++generation_;
        for (uint32_t s = 0; s < kMaxSlots; ++s) {
            if (ls.targets[s]) dev_->destroy_image(ls.targets[s]);
            ls.targets[s] = gfx::Image();
            ls.in_read_layout[s] = false;
        }
    }
    gfx::ImageDesc id;
    id.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    id.width = extent.width;
    id.height = extent.height;
    id.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    id.name = "conduit_canvas_rgba16f";
    for (uint32_t s = 0; s < kMaxSlots; ++s) {
        if (dev_->create_image(id, &ls.targets[s]) != VK_SUCCESS) {
            for (uint32_t j = 0; j < s; ++j) {
                dev_->destroy_image(ls.targets[j]);
                ls.targets[j] = gfx::Image();
            }
            return false;
        }
        ls.in_read_layout[s] = false;
    }
    ls.extent = extent;
    return true;
}

bool OverlaySurfacePool::ensure_scene_copy(VkExtent2D extent, VkFormat fmt) {
    if (!dev_ || !extent.width || !extent.height) return false;
    if (scene_copy_[0] && scene_copy_extent_.width == extent.width &&
        scene_copy_extent_.height == extent.height && scene_copy_format_ == fmt) {
        return true;
    }
    if (scene_copy_[0]) {
        dev_->wait_idle();
        for (uint32_t s = 0; s < kMaxSlots; ++s) {
            if (scene_copy_[s]) dev_->destroy_image(scene_copy_[s]);
            scene_copy_[s] = gfx::Image();
            scene_copy_read_[s] = false;
        }
    }
    gfx::ImageDesc id;
    id.format = fmt;
    id.width = extent.width;
    id.height = extent.height;
    id.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    id.name = "conduit_scene_copy";
    for (uint32_t s = 0; s < kMaxSlots; ++s) {
        if (dev_->create_image(id, &scene_copy_[s]) != VK_SUCCESS) {
            for (uint32_t j = 0; j < s; ++j) {
                dev_->destroy_image(scene_copy_[j]);
                scene_copy_[j] = gfx::Image();
            }
            return false;
        }
        scene_copy_read_[s] = false;
    }
    scene_copy_extent_ = extent;
    scene_copy_format_ = fmt;
    return true;
}

bool OverlaySurfacePool::ensure_slot_vb_ib(uint32_t slot, VkDeviceSize vb_bytes, VkDeviceSize ib_bytes) {
    slot %= kMaxSlots;
    if (vb_bytes > 0 && (!vbs_[slot] || vbs_[slot].size < vb_bytes)) {
        if (vbs_[slot]) {
            dev_->wait_idle();
            dev_->destroy_buffer(vbs_[slot]);
            vbs_[slot] = gfx::Buffer();
        }
        const VkDeviceSize alloc_sz = std::max<VkDeviceSize>(vb_bytes * 2, 64 * 1024);
        if (dev_->create_buffer(alloc_sz, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, gfx::MemoryUse::Upload,
                                &vbs_[slot], "conduit_text_vb") != VK_SUCCESS || !vbs_[slot].mapped) {
            return false;
        }
    }
    if (ib_bytes > 0 && (!ibs_[slot] || ibs_[slot].size < ib_bytes)) {
        if (ibs_[slot]) {
            dev_->wait_idle();
            dev_->destroy_buffer(ibs_[slot]);
            ibs_[slot] = gfx::Buffer();
        }
        const VkDeviceSize alloc_sz = std::max<VkDeviceSize>(ib_bytes * 2, 32 * 1024);
        if (dev_->create_buffer(alloc_sz, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, gfx::MemoryUse::Upload,
                                &ibs_[slot], "conduit_text_ib") != VK_SUCCESS || !ibs_[slot].mapped) {
            return false;
        }
    }
    return true;
}

VkPipeline OverlaySurfacePool::comp_pipeline_for(VkFormat fmt, bool blend_mode) {
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(fmt)) << 1) | (blend_mode ? 1ull : 0ull);
    auto it = comp_pipes_.find(key);
    if (it != comp_pipes_.end()) return it->second;

    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, comp_vs_, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, comp_fs_, "main", nullptr},
    };
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba = {};
    if (blend_mode) {
        cba = premul_blend_state();
    } else {
        cba.blendEnable = VK_FALSE;
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                           | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    }
    VkPipelineColorBlendStateCreateInfo cb_state = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb_state.attachmentCount = 1;
    cb_state.pAttachments = &cba;

    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;

    VkPipelineRenderingCreateInfo pri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    pri.colorAttachmentCount = 1;
    pri.pColorAttachmentFormats = &fmt;

    VkGraphicsPipelineCreateInfo gpi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &pri};
    gpi.stageCount = 2;
    gpi.pStages = stages;
    gpi.pVertexInputState = &vi;
    gpi.pInputAssemblyState = &ia;
    gpi.pViewportState = &vp;
    gpi.pRasterizationState = &rs;
    gpi.pMultisampleState = &ms;
    gpi.pColorBlendState = &cb_state;
    gpi.pDynamicState = &ds;
    gpi.layout = comp_layout_;

    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(dev_->device(), VK_NULL_HANDLE, 1, &gpi, nullptr, &p) != VK_SUCCESS) {
        NXLOG_E(kTag, "compositor pipeline for format %d (blend=%d) failed", static_cast<int>(fmt), blend_mode ? 1 : 0);
        p = VK_NULL_HANDLE;
    } else {
        vk_gauge_pipelines().add(1);
    }
    comp_pipes_[key] = p;
    return p;
}

void OverlaySurfacePool::render_and_composite(VkCommandBuffer cb,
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
                                              uint64_t font_tex_id) {
    if (!dev_ || !dst_view || !dst_extent.width || !dst_extent.height) return;

    std::vector<std::pair<gfx::CanvasLayerId, gfx::CanvasBuildFn>> cbs;
    gfx::detail::snapshot_registered_canvases(cbs);
    if (cbs.empty()) return;

    const uint32_t sl = slot % kMaxSlots;
    gfx::detail::invoke_pre_canvas_render_hooks(*dev_, cb, sl);
    const gfx::RectF out_rect{0.f, 0.f, static_cast<float>(dst_extent.width), static_cast<float>(dst_extent.height)};
    const gfx::RectF safe_rect = gfx::compute_safe_rect_16x9(dst_extent.width, dst_extent.height);
    const float scale = std::max(0.5f, safe_rect.h / 1080.0f);

    // 1) Record every registered callback into its layer-private draw list & SDF sink.
    bool layer_has_cb[gfx::kMaxCanvasLayers] = {};
    for (const auto& [lid, fn] : cbs) {
        layer_has_cb[static_cast<uint32_t>(lid)] = true;
    }

    ImDrawListSharedData* shared = ImGui::GetDrawListSharedData();
    ImTextureRef font_ref = ImGui::GetIO().Fonts->TexRef;
    for (uint32_t i = 0; i < gfx::kMaxCanvasLayers; ++i) {
        LayerSlot& ls = layers_[i];
        ls.sdf_cmds.clear();
        if (!layer_has_cb[i]) {
            gfx::detail::publish_canvas_view(static_cast<gfx::CanvasLayerId>(i), {});
            continue;
        }
        if (!ls.draw_list) ls.draw_list = new ImDrawList(shared);
        ls.draw_list->_ResetForNewFrame();
        ls.draw_list->PushClipRect(ImVec2(0.f, 0.f), ImVec2(out_rect.w, out_rect.h), false);
        ls.draw_list->PushTexture(font_ref);
    }

    for (const auto& [lid, fn] : cbs) {
        const uint32_t idx = static_cast<uint32_t>(lid);
        LayerSlot& ls = layers_[idx];
        gfx::CanvasBuildCtx ctx{};
        ctx.width = dst_extent.width;
        ctx.height = dst_extent.height;
        ctx.output_rect = out_rect;
        ctx.safe_rect = safe_rect;
        ctx.scale = scale;
        ctx.draw_list = ls.draw_list;
        ctx.font = font;
        ctx.sdf_sink = &ls.sdf_cmds;
        fn(ctx);
    }

    // Flush any newly rasterized ImGui 1.92 font glyphs requested by ConduitRT canvases on this exact frame.
    if (ImDrawData* dd = ImGui::GetDrawData(); dd && dd->Textures) {
        for (ImTextureData* tex : *dd->Textures) {
            if (tex && tex->Status != ImTextureStatus_OK) {
                ImGui_ImplVulkan_UpdateTexture(tex);
            }
        }
    }
    const uint64_t live_font_tex_id = static_cast<uint64_t>(ImGui::GetIO().Fonts->TexRef.GetTexID());
    if (live_font_tex_id) font_tex_id = live_font_tex_id;

    // 2) Determine which layers actually produced geometry this frame (zero GPU work for empty layers!).
    uint32_t active_layers[gfx::kMaxCanvasLayers] = {};
    uint32_t active_count = 0;
    size_t total_verts = 0;
    size_t total_idxs = 0;
    for (uint32_t i = 0; i < gfx::kMaxCanvasLayers; ++i) {
        LayerSlot& ls = layers_[i];
        const bool has_sdf = !ls.sdf_cmds.empty();
        const bool has_geo = ls.draw_list && !ls.draw_list->VtxBuffer.empty() && !ls.draw_list->IdxBuffer.empty();
        if (!has_sdf && !has_geo) {
            gfx::detail::publish_canvas_view(static_cast<gfx::CanvasLayerId>(i), {});
            continue;
        }
        if (!ensure_layer_target(i, dst_extent)) {
            gfx::detail::publish_canvas_view(static_cast<gfx::CanvasLayerId>(i), {});
            continue;
        }
        active_layers[active_count++] = i;
        if (has_geo) {
            total_verts += static_cast<size_t>(ls.draw_list->VtxBuffer.Size);
            total_idxs  += static_cast<size_t>(ls.draw_list->IdxBuffer.Size);
        }
    }
    if (active_count == 0) return;

    // 3) Upload combined ImDrawList vertex/index data for this slot once.
    const VkDeviceSize vb_bytes = static_cast<VkDeviceSize>(total_verts * sizeof(ImDrawVert));
    const VkDeviceSize ib_bytes = static_cast<VkDeviceSize>(total_idxs * sizeof(ImDrawIdx));
    const bool have_geo_bufs = (total_verts == 0 || ensure_slot_vb_ib(sl, vb_bytes, ib_bytes));
    size_t layer_vtx_off[gfx::kMaxCanvasLayers] = {};
    size_t layer_idx_off[gfx::kMaxCanvasLayers] = {};
    if (have_geo_bufs && total_verts > 0) {
        auto* vdst = static_cast<ImDrawVert*>(vbs_[sl].mapped);
        auto* idst = static_cast<ImDrawIdx*>(ibs_[sl].mapped);
        size_t vo = 0, io = 0;
        for (uint32_t k = 0; k < active_count; ++k) {
            const uint32_t i = active_layers[k];
            ImDrawList* dl = layers_[i].draw_list;
            if (!dl || dl->VtxBuffer.empty() || dl->IdxBuffer.empty()) continue;
            layer_vtx_off[i] = vo;
            layer_idx_off[i] = io;
            std::memcpy(vdst + vo, dl->VtxBuffer.Data, static_cast<size_t>(dl->VtxBuffer.Size) * sizeof(ImDrawVert));
            std::memcpy(idst + io, dl->IdxBuffer.Data, static_cast<size_t>(dl->IdxBuffer.Size) * sizeof(ImDrawIdx));
            vo += static_cast<size_t>(dl->VtxBuffer.Size);
            io += static_cast<size_t>(dl->IdxBuffer.Size);
        }
        dev_->flush_buffer(vbs_[sl]);
        dev_->flush_buffer(ibs_[sl]);
    }

    const VkViewport full_vp = {0.f, 0.f, out_rect.w, out_rect.h, 0.f, 1.f};
    const VkRect2D full_sc = {{0, 0}, dst_extent};

    // 4) Render each active layer into its RGBA16F Linear Premultiplied RTT.
    for (uint32_t k = 0; k < active_count; ++k) {
        const uint32_t i = active_layers[k];
        LayerSlot& ls = layers_[i];
        gfx::Image& tgt = ls.targets[sl];

        if (ls.in_read_layout[sl]) {
            img_barrier(cb, tgt.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        } else {
            img_barrier(cb, tgt.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        }

        VkRenderingAttachmentInfo att = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        att.imageView = tgt.view;
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.clearValue.color = {{0.f, 0.f, 0.f, 0.f}};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = full_sc;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &att;
        vkCmdBeginRendering(cb, &ri);
        vkCmdSetViewport(cb, 0, 1, &full_vp);
        vkCmdSetScissor(cb, 0, 1, &full_sc);

        // 4a/4b) Interleaved painter's-order replay: flush ImGui text indices up to each SDF batch's
        // `after_idx_count`, then emit all consecutive SDF commands at that barrier, then remaining text.
        // Prevents background card text from bleeding on top of modal scrims/dialogs in the same canvas layer.
        const bool has_text_geo =
            have_geo_bufs && ls.draw_list && !ls.draw_list->VtxBuffer.empty() && !ls.draw_list->IdxBuffer.empty();
        const int32_t base_vtx = static_cast<int32_t>(layer_vtx_off[i]);
        const uint32_t base_idx = static_cast<uint32_t>(layer_idx_off[i]);
        const uint32_t total_layer_idx =
            has_text_geo ? static_cast<uint32_t>(ls.draw_list->IdxBuffer.Size) : 0u;

        enum class BoundPipe : uint8_t { None = 0, Sdf, Text };
        BoundPipe bound_pipe = BoundPipe::None;
        VkDescriptorSet last_sdf_tex = VK_NULL_HANDLE;
        VkDescriptorSet last_text_tex = VK_NULL_HANDLE;
        int cmd_cursor = 0;
        uint32_t cmd_local_off = 0;
        uint32_t emitted_idx = 0;

        auto flush_text_up_to = [&](uint32_t target_idx) {
            if (!has_text_geo || target_idx <= emitted_idx) return;
            const uint32_t clamped_target = (std::min)(target_idx, total_layer_idx);
            const auto& cmd_buf = ls.draw_list->CmdBuffer;
            while (emitted_idx < clamped_target && cmd_cursor < cmd_buf.Size) {
                const ImDrawCmd& cmd = cmd_buf[cmd_cursor];
                if (cmd.ElemCount == 0 || cmd.UserCallback != nullptr) {
                    ++cmd_cursor;
                    cmd_local_off = 0;
                    continue;
                }
                const uint32_t cmd_rem = cmd.ElemCount - cmd_local_off;
                if (cmd_rem == 0) {
                    ++cmd_cursor;
                    cmd_local_off = 0;
                    continue;
                }
                const uint32_t take = (std::min)(cmd_rem, clamped_target - emitted_idx);
                const uint64_t tid = static_cast<uint64_t>(cmd.GetTexID());
                if (tid) {
                    const int32_t sx0 = std::clamp(static_cast<int32_t>(std::floor(cmd.ClipRect.x)), 0, static_cast<int32_t>(dst_extent.width));
                    const int32_t sy0 = std::clamp(static_cast<int32_t>(std::floor(cmd.ClipRect.y)), 0, static_cast<int32_t>(dst_extent.height));
                    const int32_t sx1 = std::clamp(static_cast<int32_t>(std::ceil(cmd.ClipRect.z)),  0, static_cast<int32_t>(dst_extent.width));
                    const int32_t sy1 = std::clamp(static_cast<int32_t>(std::ceil(cmd.ClipRect.w)),  0, static_cast<int32_t>(dst_extent.height));
                    if (sx1 > sx0 && sy1 > sy0) {
                        if (bound_pipe != BoundPipe::Text) {
                            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, text_pipe_);
                            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, text_layout_, 1, 1, &sampler_set_, 0, nullptr);
                            const VkDeviceSize vb_off = 0;
                            vkCmdBindVertexBuffers(cb, 0, 1, &vbs_[sl].buffer, &vb_off);
                            vkCmdBindIndexBuffer(cb, ibs_[sl].buffer, 0,
                                                 sizeof(ImDrawIdx) == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
                            bound_pipe = BoundPipe::Text;
                            last_text_tex = VK_NULL_HANDLE;
                        }
                        VkDescriptorSet tex = reinterpret_cast<VkDescriptorSet>(tid);
                        if (tex != last_text_tex) {
                            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, text_layout_, 0, 1, &tex, 0, nullptr);
                            last_text_tex = tex;
                        }
                        VkRect2D sc = {{sx0, sy0}, {static_cast<uint32_t>(sx1 - sx0), static_cast<uint32_t>(sy1 - sy0)}};
                        vkCmdSetScissor(cb, 0, 1, &sc);

                        TextPush tpc{};
                        tpc.scale[0] = 2.0f / out_rect.w;
                        tpc.scale[1] = 2.0f / out_rect.h;
                        tpc.translate[0] = -1.0f;
                        tpc.translate[1] = -1.0f;
                        tpc.meta[0] = (tid == font_tex_id) ? 0u : 1u;  // 0 = font alpha atlas, 1 = UNORM sRGB icon
                        vkCmdPushConstants(cb, text_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                           0, sizeof tpc, &tpc);
                        vkCmdDrawIndexed(cb, take, 1, base_idx + cmd.IdxOffset + cmd_local_off,
                                         base_vtx + static_cast<int32_t>(cmd.VtxOffset), 0);
                    }
                }
                cmd_local_off += take;
                emitted_idx += take;
                if (cmd_local_off >= cmd.ElemCount) {
                    ++cmd_cursor;
                    cmd_local_off = 0;
                }
            }
        };

        auto emit_sdf_cmd = [&](const SdfCommand& sc) {
            if (bound_pipe != BoundPipe::Sdf) {
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, sdf_pipe_);
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, sdf_layout_, 1, 1, &sampler_set_, 0, nullptr);
                vkCmdSetScissor(cb, 0, 1, &full_sc);
                bound_pipe = BoundPipe::Sdf;
                last_sdf_tex = VK_NULL_HANDLE;
            }
            VkDescriptorSet tex = sc.tex_handle ? reinterpret_cast<VkDescriptorSet>(sc.tex_handle) : dummy_tex_set_;
            if (tex != last_sdf_tex) {
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, sdf_layout_, 0, 1, &tex, 0, nullptr);
                last_sdf_tex = tex;
            }
            SdfPush pc{};
            pc.rect[0] = sc.params.x;
            pc.rect[1] = sc.params.y;
            pc.rect[2] = sc.params.w;
            pc.rect[3] = sc.params.h;
            pc.inv_vp[0] = 2.0f / out_rect.w;
            pc.inv_vp[1] = 2.0f / out_rect.h;
            pc.inv_vp[2] = sc.params.bevel_px;
            pc.inv_vp[3] = sc.params.border_px;
            pc.style[0] = sc.params.glow_softness_px;
            pc.style[1] = sc.params.focus_t;
            pc.style[2] = sc.params.alpha;
            pc.style[3] = sc.params.radius_px;
            pc.colors[0] = sc.params.fill_rgba0;
            pc.colors[1] = sc.params.fill_rgba1;
            pc.colors[2] = sc.params.border_rgba;
            pc.colors[3] = sc.params.glow_rgba;
            pc.uv[0] = sc.params.u0;
            pc.uv[1] = sc.params.v0;
            pc.uv[2] = sc.params.u1;
            pc.uv[3] = sc.params.v1;
            pc.meta[0] = static_cast<uint32_t>(sc.params.mode);
            vkCmdPushConstants(cb, sdf_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof pc, &pc);
            vkCmdDraw(cb, 6, 1, 0, 0);
        };

        for (const auto& sc : ls.sdf_cmds) {
            flush_text_up_to(sc.after_idx_count);
            emit_sdf_cmd(sc);
        }
        flush_text_up_to(total_layer_idx);

        vkCmdEndRendering(cb);
        img_barrier(cb, tgt.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        ls.in_read_layout[sl] = true;

        gfx::CanvasView cv{};
        cv.image_view = reinterpret_cast<uint64_t>(tgt.view);
        cv.width = dst_extent.width;
        cv.height = dst_extent.height;
        cv.safe_rect = safe_rect;
        cv.frame_id = frame_id;
        cv.slot = sl;
        cv.generation = generation_;
        cv.ready = true;
        gfx::detail::publish_canvas_view(static_cast<gfx::CanvasLayerId>(i), cv);
    }

    // 5) Composite active canvases in Z-order onto dst_image/dst_view using exact linear math.
    const bool is_scrgb = (output_kind == OutputKind::ScRgb);
    const bool is_hdr10 = (output_kind == OutputKind::Hdr10);
    const bool use_exact_copy = (!is_scrgb && dst_image != VK_NULL_HANDLE && ensure_scene_copy(dst_extent, dst_format));

    if (is_scrgb || !use_exact_copy) {
        VkPipeline pipe = comp_pipeline_for(dst_format, true);
        if (!pipe) return;
        VkRenderingAttachmentInfo att = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        att.imageView = dst_view;
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = full_sc;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &att;
        vkCmdBeginRendering(cb, &ri);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdSetViewport(cb, 0, 1, &full_vp);
        vkCmdSetScissor(cb, 0, 1, &full_sc);
        for (uint32_t k = 0; k < active_count; ++k) {
            const uint32_t i = active_layers[k];
            VkDescriptorSet set = comp_sets_[next_comp_set_];
            next_comp_set_ = (next_comp_set_ + 1) % kCompSetRing;
            VkDescriptorImageInfo dii[2] = {
                {linear_sampler_, layers_[i].targets[sl].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {linear_sampler_, dummy_white_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            };
            VkWriteDescriptorSet ws[2] = {};
            for (int b = 0; b < 2; ++b) {
                ws[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                ws[b].dstSet = set;
                ws[b].dstBinding = static_cast<uint32_t>(b);
                ws[b].descriptorCount = 1;
                ws[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                ws[b].pImageInfo = &dii[b];
            }
            vkUpdateDescriptorSets(dev_->device(), 2, ws, 0, nullptr);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, comp_layout_, 0, 1, &set, 0, nullptr);
            CompPush pc = {{0.f, 0.f, 1.f, 1.f}, {0.f, paper_white_nits, peak_nits, 1.0f}};
            vkCmdPushConstants(cb, comp_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
            vkCmdDraw(cb, 3, 1, 0, 0);
        }
        vkCmdEndRendering(cb);
    } else {
        // Exact linear "over" for SDR (sRGB) and HDR10 (BT.2020 PQ): zero rgb/a division, zero PQ-domain blend error.
        VkPipeline pipe = comp_pipeline_for(dst_format, false);
        if (!pipe) return;
        const float mode = is_hdr10 ? 2.0f : 1.0f;
        for (uint32_t k = 0; k < active_count; ++k) {
            const uint32_t i = active_layers[k];
            // Snapshot current dst_image -> scene_copy_[sl]
            img_barrier(cb, dst_image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            img_barrier(cb, scene_copy_[sl].image,
                        scene_copy_read_[sl] ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        scene_copy_read_[sl] ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_NONE,
                        scene_copy_read_[sl] ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT : VK_ACCESS_2_NONE,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

            VkImageCopy2 region = {VK_STRUCTURE_TYPE_IMAGE_COPY_2};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.extent = {dst_extent.width, dst_extent.height, 1};
            VkCopyImageInfo2 ci = {VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2};
            ci.srcImage = dst_image;
            ci.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            ci.dstImage = scene_copy_[sl].image;
            ci.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            ci.regionCount = 1;
            ci.pRegions = &region;
            vkCmdCopyImage2(cb, &ci);

            img_barrier(cb, scene_copy_[sl].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            scene_copy_read_[sl] = true;
            img_barrier(cb, dst_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

            VkDescriptorSet set = comp_sets_[next_comp_set_];
            next_comp_set_ = (next_comp_set_ + 1) % kCompSetRing;
            VkDescriptorImageInfo dii[2] = {
                {linear_sampler_, layers_[i].targets[sl].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {linear_sampler_, scene_copy_[sl].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            };
            VkWriteDescriptorSet ws[2] = {};
            for (int b = 0; b < 2; ++b) {
                ws[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                ws[b].dstSet = set;
                ws[b].dstBinding = static_cast<uint32_t>(b);
                ws[b].descriptorCount = 1;
                ws[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                ws[b].pImageInfo = &dii[b];
            }
            vkUpdateDescriptorSets(dev_->device(), 2, ws, 0, nullptr);

            VkRenderingAttachmentInfo att = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            att.imageView = dst_view;
            att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = full_sc;
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &att;
            vkCmdBeginRendering(cb, &ri);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, comp_layout_, 0, 1, &set, 0, nullptr);
            vkCmdSetViewport(cb, 0, 1, &full_vp);
            vkCmdSetScissor(cb, 0, 1, &full_sc);
            CompPush pc = {{0.f, 0.f, 1.f, 1.f}, {mode, paper_white_nits, peak_nits, 1.0f}};
            vkCmdPushConstants(cb, comp_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
            vkCmdDraw(cb, 3, 1, 0, 0);
            vkCmdEndRendering(cb);
        }
    }
}

}  // namespace nxrt::extras
