// SPDX-License-Identifier: GPL-3.0-or-later
// ConduitRT Multi-Canvas RTT (RGBA16F Linear Premultiplied) + Uber-SDF + exact linear compositor GPU test.
#include "gfx_test_util.h"
#include "nxrt/overlay.h"
#include "nxrt/overlay_canvas.h"

NXTEST_GROUP(gfx_conduit_ui)

using namespace gfxtest;
using namespace nxrt::gfx;

namespace {

struct ConduitRig {
    std::unique_ptr<Device> dev;
    std::unique_ptr<Renderer> rend;
    FrameLimiter limiter;
    std::unique_ptr<Overlay> overlay;

    bool make(uint32_t w, uint32_t h) {
        DeviceDesc dd;
        dd.validation = 1;
        dd.headless = 1;
        dev = Device::create(dd);
        if (!dev) return false;
        RendererDesc rd;
        rd.headless_width = w;
        rd.headless_height = h;
        rend = Renderer::create(*dev, rd);
        if (!rend) return false;
        Overlay::Context oc;
        oc.device = dev.get();
        oc.renderer = rend.get();
        oc.limiter = &limiter;
        oc.has_window = false;
        overlay = Overlay::create(oc);
        if (!overlay) return false;
        overlay->install_on_renderer();
        return true;
    }

    void frame() {
        FrameInfo fi;
        if (!rend->begin_frame(&fi)) return;
        VkRenderingAttachmentInfo att = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        att.imageView = fi.view;
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.clearValue.color = {{0.08f, 0.10f, 0.14f, 1.0f}};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, fi.extent};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &att;
        vkCmdBeginRendering(fi.cmd, &ri);
        vkCmdEndRendering(fi.cmd);
        rend->end_frame();
    }

    ~ConduitRig() {
        overlay.reset();
        rend.reset();
        dev.reset();
    }
};

}  // namespace

NXTEST(safe_rect_21x9_and_hit_rejection) {
    const RectF r = compute_safe_rect_16x9(3440, 1440);
    CHECK(r.h == 1440.0f);
    CHECK(r.w > 2559.0f && r.w < 2561.0f);
    CHECK(r.x > 439.0f && r.x < 441.0f);
    CHECK(!point_in_rect(100.0f, 720.0f, r));   // left letterbox rejected
    CHECK(point_in_rect(1720.0f, 720.0f, r));   // center accepted
    CHECK(!point_in_rect(3340.0f, 720.0f, r));  // right letterbox rejected
}

NXTEST(multi_canvas_sdf_and_linear_text_zero_validation_errors) {
    ConduitRig rig;
    REQUIRE(rig.make(1280, 720));

    uint32_t tok_toast = register_canvas(CanvasLayerId::Toast, {}, [](const CanvasBuildCtx& c) {
        SdfDrawParams card{};
        card.x = c.safe_rect.x + 24.f;
        card.y = c.safe_rect.y + 24.f;
        card.w = 320.f;
        card.h = 72.f;
        card.bevel_px = 12.f;
        card.border_px = 1.5f;
        card.glow_softness_px = 6.f;
        card.focus_t = 0.5f;
        card.mode = SdfMode::ChamferBox;
        c.emit_sdf(card);
        c.text_outlined(card.x + 16.f, card.y + 18.f, 18.f, 0xF0FAFFFFu, 0x040A14E0u, "ConduitRT Toast");
    });
    uint32_t tok_hub = register_canvas(CanvasLayerId::ModalHub, {}, [](const CanvasBuildCtx& c) {
        SdfDrawParams panel{};
        panel.x = c.safe_rect.x + 420.f;
        panel.y = c.safe_rect.y + 200.f;
        panel.w = 400.f;
        panel.h = 220.f;
        panel.radius_px = 8.f;
        panel.border_px = 1.5f;
        panel.mode = SdfMode::RoundBox;
        c.emit_sdf(panel);
        c.text(panel.x + 20.f, panel.y + 24.f, 16.f, 0xE8F7FFFFu, "ModalHub Sample");
    });
    REQUIRE(tok_toast != 0);
    REQUIRE(tok_hub != 0);

    // Render 4 frames across all 3 in-flight slots to exercise barrier transitions & descriptor rings.
    for (int i = 0; i < 4; ++i) rig.frame();
    rig.dev->wait_idle();

    const CanvasView v_toast = latest_canvas_view(CanvasLayerId::Toast);
    const CanvasView v_hub = latest_canvas_view(CanvasLayerId::ModalHub);
    const CanvasView v_hud = latest_canvas_view(CanvasLayerId::HudBase);
    CHECK(v_toast.ready);
    CHECK(v_toast.image_view != 0);
    CHECK_EQ(v_toast.width, 1280u);
    CHECK_EQ(v_toast.height, 720u);
    CHECK(v_hub.ready);
    CHECK(v_hub.image_view != 0);
    CHECK(!v_hud.ready);  // unregistered layer stays inactive

    const ValidationStats vs = rig.dev->validation_stats();
    CHECK_MSG(vs.errors == 0, vs.first_error);

    unregister_canvas(tok_toast);
    unregister_canvas(tok_hub);
    rig.frame();
    rig.dev->wait_idle();
    CHECK(!latest_canvas_view(CanvasLayerId::Toast).ready);
    CHECK(!latest_canvas_view(CanvasLayerId::ModalHub).ready);
}
