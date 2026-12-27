// SPDX-License-Identifier: GPL-3.0-or-later
// ConduitRT game-agnostic Multi-Canvas RTT & analytic Uber-SDF overlay contract.
//
// Color & alpha contract (strictly enforced across all layers):
//   - Working target: VK_FORMAT_R16G16B16A16_SFLOAT, Linear Rec.709 (1.0 = UI paper white),
//     cleared to transparent black (0, 0, 0, 0).
//   - Strict premultiplied alpha: every SDF & ImGui text batch outputs vec4(linear_rgb * a, a)
//     and blends with ONE / ONE_MINUS_SRC_ALPHA on both color and alpha channels.
//   - Compositing runs AFTER HUDLessColor capture (FSR 3 FG safe) and performs exact linear
//     "over" for SDR (sRGB), HDR10 (BT.2020 PQ), and scRGB without rgb/a unpremultiplication
//     or double-multiplying Guest ui_scale.
//   - Zero game-specific symbols, offsets, or asset formats belong in this header.
#pragma once

#include <cstdint>
#include <functional>

namespace nxrt::gfx {

class Device;

enum class CanvasLayerId : uint8_t {
    HudBase  = 0,  // persistent lightweight HUD (e.g., combat cooldown pips)
    ModalHub = 1,  // modal interactive hub (zero allocation & zero draw while inactive)
    Toast    = 2,  // transient notifications / track capsule
    Reserved = 3,
};

constexpr uint32_t kMaxCanvasLayers = 4;

struct RectF {
    float x = 0.f;
    float y = 0.f;
    float w = 0.f;
    float h = 0.f;
};

struct CanvasDesc {
    uint32_t logical_w = 0;         // 0 = match output extent
    uint32_t logical_h = 0;
    bool anchor_safe_16x9 = true;   // center 16:9 safe rect on ultrawide displays
    bool allow_sbs_mirror = true;   // allow SBS stereo half-screen zero-copy sampling
};

enum class SdfMode : uint32_t {
    ChamferBox   = 0,  // 45-degree beveled card
    RoundBox     = 1,  // rounded rectangle card
    DiamondTex   = 2,  // 45-degree diamond clipped texture (replaces CPU BC3 masking)
    ChamferTex   = 3,  // 45-degree beveled clipped texture
};

struct SdfDrawParams {
    float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
    float bevel_px = 10.f;
    float radius_px = 6.f;
    float border_px = 1.5f;
    float glow_softness_px = 6.f;
    float focus_t = 0.f;            // [0..1] subtle diagonal highlight shimmer
    float alpha = 1.f;              // linear scalar multiplier [0..1]
    uint32_t fill_rgba0 = 0x0B1526E6u;   // 0xRRGGBBAA (sRGB packed)
    uint32_t fill_rgba1 = 0x060C18E6u;
    uint32_t border_rgba = 0x5CE1E6FFu;
    uint32_t glow_rgba = 0x38BDF866u;
    SdfMode mode = SdfMode::ChamferBox;
    float u0 = 0.f, v0 = 0.f, u1 = 1.f, v1 = 1.f;
};

struct CanvasView {
    uint64_t image_view = 0;        // opaque VkImageView (cast safely by Vulkan consumers)
    uint32_t width = 0;
    uint32_t height = 0;
    RectF safe_rect{};
    uint64_t frame_id = 0;
    uint32_t slot = 0;
    uint32_t generation = 0;
    bool ready = false;
};

// Pure read-only recording context passed to registered canvas build callbacks.
// Callbacks MUST NOT mutate gameplay state or advance timers (tick() and draw() stay separate).
// Never cache pointers from this struct across frames.
struct CanvasBuildCtx {
    uint32_t width = 0;
    uint32_t height = 0;
    RectF output_rect{};
    RectF safe_rect{};              // centered 16:9 safe zone on 21:9/32:9, full frame on 16:9
    float scale = 1.f;              // safe_rect.h / 1080.0f
    void* draw_list = nullptr;      // layer-private ImDrawList
    void* font = nullptr;
    void* sdf_sink = nullptr;       // internal Uber-SDF command buffer for this layer

    void emit_sdf(const SdfDrawParams& params, uint64_t opt_tex_handle = 0) const;
    void text(float x, float y, float size, uint32_t rgba, const char* str) const;
    void text_outlined(float x, float y, float size, uint32_t rgba, uint32_t outline_rgba, const char* str) const;
    void measure_text(float size, const char* str, float* out_w, float* out_h) const;
};

// Global ConduitRT canvas registry (consumed by OverlaySurfacePool during end_frame).
// Returns a non-zero registration token, or 0 on failure.
using CanvasBuildFn = std::function<void(const CanvasBuildCtx&)>;
uint32_t register_canvas(CanvasLayerId layer, const CanvasDesc& desc, CanvasBuildFn build_fn);
void unregister_canvas(uint32_t token);
bool has_registered_canvases();

// Returns the most recently rendered ready CanvasView for `layer` (for 2D/SBS/future XR consumers).
CanvasView latest_canvas_view(CanvasLayerId layer);

// Optional pre-canvas GPU render hook invoked on the presenting thread inside the frame's VkCommandBuffer
// right before registered canvases are rasterized (e.g. offscreen 3D model viewports).
using PreCanvasRenderFn = std::function<void(Device& dev, void* vk_cmd, uint32_t frame_slot)>;
uint32_t register_pre_canvas_render_hook(PreCanvasRenderFn fn);
void unregister_pre_canvas_render_hook(uint32_t token);

// Helper: computes centered 16:9 safe rect for any viewport extent and checks whether a screen point
// falls inside it (rejecting 21:9 letterbox bars for mouse hit-testing).
RectF compute_safe_rect_16x9(uint32_t vp_w, uint32_t vp_h);
bool point_in_rect(float x, float y, const RectF& r);

}  // namespace nxrt::gfx
