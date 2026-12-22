// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/xc2_ui_sample.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

#include "nxrt/config.h"
#include "nxrt/input_arbiter.h"
#include "nxrt/log.h"
#include "nxrt/overlay_canvas.h"
#include "ui/xc2_atlas_cache.h"

namespace xc2::ui {
namespace {

constexpr const char* kTag = "xc2.ui";

struct SampleState {
    std::atomic<bool> enabled{false};
    std::atomic<bool> hub_open{false};
    std::atomic<float> anim_time{0.f};
    std::atomic<float> hub_open_t{0.f};
    uint32_t toast_token = 0;
    uint32_t hub_token = 0;
};

SampleState& st() {
    static SampleState s;
    return s;
}

void set_hub_open(bool want) {
    auto& s = st();
    if (want && nxrt::input::global_arbiter().has_higher_active_layer(nxrt::input::InputLayerId::ModalOverlay)) {
        return;
    }
    const bool prev = s.hub_open.exchange(want, std::memory_order_acq_rel);
    if (prev == want) return;
    nxrt::input::global_arbiter().set_layer_active(
        nxrt::input::InputLayerId::ModalOverlay, want, nxrt::input::LayerPolicy::modal_all());
    NXLOG_I(kTag, "ConduitRT QuickHub sample %s", want ? "opened" : "closed");
}

void draw_toast_sample(const nxrt::gfx::CanvasBuildCtx& c) {
    const auto& s = st();
    if (!s.enabled.load(std::memory_order_relaxed)) return;

    const float sc = c.scale;
    const float t = s.anim_time.load(std::memory_order_relaxed);
    const float shimmer = 0.5f + 0.5f * std::sin(t * 1.6f);

    const float card_x = c.safe_rect.x + 28.f * sc;
    const float card_y = c.safe_rect.y + 26.f * sc;
    const float card_w = 392.f * sc;
    const float card_h = 84.f * sc;

    // 1) XC2-inspired 45-degree chamfered deep-navy/cyan-gold translucent card.
    nxrt::gfx::SdfDrawParams card{};
    card.x = card_x;
    card.y = card_y;
    card.w = card_w;
    card.h = card_h;
    card.bevel_px = 14.f * sc;
    card.border_px = 1.6f * sc;
    card.glow_softness_px = 8.f * sc;
    card.focus_t = shimmer * 0.65f;
    card.alpha = 0.96f;
    card.fill_rgba0 = 0x0A182AE0u;
    card.fill_rgba1 = 0x050C17E8u;
    card.border_rgba = 0x62E2F5F0u;
    card.glow_rgba = 0x2AB8E055u;
    card.mode = nxrt::gfx::SdfMode::ChamferBox;
    c.emit_sdf(card);

    // 2) Analytic 45-degree diamond portrait directly from shared immutable /menu/image/face.wilay (Pyra cell 0).
    const WilayAtlas* face = acquire_wilay("/menu/image/face.wilay");
    AtlasCellUV uv{};
    const float dia = 62.f * sc;
    const float px = card_x + 14.f * sc;
    const float py = card_y + (card_h - dia) * 0.5f;
    if (compute_cell_uv(face, 256u, 0u, 0.03f, uv)) {
        nxrt::gfx::SdfDrawParams p{};
        p.x = px;
        p.y = py;
        p.w = dia;
        p.h = dia;
        p.border_px = 1.8f * sc;
        p.glow_softness_px = 5.f * sc;
        p.alpha = 1.0f;
        p.fill_rgba0 = 0xFFFFFFFFu;
        p.fill_rgba1 = 0xFFFFFFFFu;
        p.border_rgba = 0xF5D27AFFu;
        p.glow_rgba = 0x5CE1E660u;
        p.mode = nxrt::gfx::SdfMode::DiamondTex;
        p.u0 = uv.u0; p.v0 = uv.v0; p.u1 = uv.u1; p.v1 = uv.v1;
        c.emit_sdf(p, uv.tex_handle);
    }

    // 3) 5-step translucent grayscale verification swatches (verifies Linear Premultiplied anti-halo).
    const float sw_x = card_x + 88.f * sc;
    const float sw_y = card_y + 62.f * sc;
    const float sw_w = 24.f * sc;
    const float sw_h = 10.f * sc;
    static constexpr uint32_t kSwatches[5] = {
        0x141B26CCu, 0x4A586BCCu, 0x8A9BB0CCu, 0xC8D6E5CCu, 0xFFFFFFCCu,
    };
    for (int i = 0; i < 5; ++i) {
        nxrt::gfx::SdfDrawParams sw{};
        sw.x = sw_x + static_cast<float>(i) * (sw_w + 5.f * sc);
        sw.y = sw_y;
        sw.w = sw_w;
        sw.h = sw_h;
        sw.radius_px = 2.f * sc;
        sw.border_px = 0.75f * sc;
        sw.glow_softness_px = 0.f;
        sw.fill_rgba0 = kSwatches[i];
        sw.fill_rgba1 = kSwatches[i];
        sw.border_rgba = 0xFFFFFF44u;
        sw.glow_rgba = 0u;
        sw.mode = nxrt::gfx::SdfMode::RoundBox;
        c.emit_sdf(sw);
    }

    // 4) Linear Premultiplied text (ASCII + CJK).
    const float tx = card_x + 88.f * sc;
    c.text_outlined(tx, card_y + 12.f * sc, 17.f * sc, 0xE8F7FFFFu, 0x040A14E0u,
                    "ConduitRT UI · 线性预乘验证");
    char meta[128];
    std::snprintf(meta, sizeof meta, "%ux%u | Safe %.0fx%.0f | Atlas #%u | [F2] Hub",
                  c.width, c.height, c.safe_rect.w, c.safe_rect.h, atlas_upload_count());
    c.text(tx, card_y + 37.f * sc, 13.5f * sc, 0x9BD4E8EEu, meta);
}

void draw_hub_sample(const nxrt::gfx::CanvasBuildCtx& c) {
    const auto& s = st();
    if (!s.enabled.load(std::memory_order_relaxed)) return;
    const float open_t = s.hub_open_t.load(std::memory_order_relaxed);
    if (open_t <= 0.005f) return;

    const float sc = c.scale;
    const float w = 460.f * sc;
    const float h = 280.f * sc;
    const float slide = (1.0f - open_t) * 28.f * sc;
    const float x = c.safe_rect.x + (c.safe_rect.w - w) * 0.5f;
    const float y = c.safe_rect.y + (c.safe_rect.h - h) * 0.5f + slide;

    nxrt::gfx::SdfDrawParams panel{};
    panel.x = x;
    panel.y = y;
    panel.w = w;
    panel.h = h;
    panel.bevel_px = 18.f * sc;
    panel.border_px = 2.0f * sc;
    panel.glow_softness_px = 14.f * sc;
    panel.focus_t = open_t * 0.5f;
    panel.alpha = open_t;
    panel.fill_rgba0 = 0x0A1628EBu;
    panel.fill_rgba1 = 0x040B16F2u;
    panel.border_rgba = 0x6BE7F8FFu;
    panel.glow_rgba = 0x2AB8E066u;
    panel.mode = nxrt::gfx::SdfMode::ChamferBox;
    c.emit_sdf(panel);

    c.text_outlined(x + 26.f * sc, y + 20.f * sc, 21.f * sc, 0xF0FAFFFFu, 0x030912E8u,
                    "QUICK HUB · Step 1 只读验证壳");
    c.text(x + 26.f * sc, y + 52.f * sc, 14.f * sc, 0x8FCDE2E6u,
           "InputArbiter 独占模式已激活（无 Guest 写入 / 松手防穿透）");

    static constexpr const char* kRows[3] = {
        "◆  配装预设 Loadouts           [Step 3 · 门禁锁定]",
        "◆  BGM 主题频道 / 电台         [Step 3 · 待音频审计]",
        "◆  内置图鉴 / 3D 导航钉选      [Step 2 · 只读就绪]",
    };
    for (int i = 0; i < 3; ++i) {
        const float ry = y + (88.f + static_cast<float>(i) * 48.f) * sc;
        nxrt::gfx::SdfDrawParams row{};
        row.x = x + 22.f * sc;
        row.y = ry;
        row.w = w - 44.f * sc;
        row.h = 38.f * sc;
        row.bevel_px = 8.f * sc;
        row.border_px = 1.1f * sc;
        row.glow_softness_px = (i == 0) ? 5.f * sc : 0.f;
        row.focus_t = (i == 0) ? 0.45f : 0.f;
        row.alpha = open_t;
        row.fill_rgba0 = (i == 0) ? 0x132B47DCu : 0x0C1A2DCCu;
        row.fill_rgba1 = (i == 0) ? 0x0E223ADCu : 0x081322CCu;
        row.border_rgba = (i == 0) ? 0xF5D27AE8u : 0x4E8BA888u;
        row.glow_rgba = 0xF5D27A40u;
        row.mode = nxrt::gfx::SdfMode::ChamferBox;
        c.emit_sdf(row);
        c.text(x + 36.f * sc, ry + 10.f * sc, 15.f * sc,
               (i == 0) ? 0xFFF6DCFFu : 0xB8D4E4E0u, kRows[i]);
    }

    c.text(x + 26.f * sc, y + h - 32.f * sc, 13.f * sc, 0x8BA8BCE0u,
           "[F2 / Esc / B] 关闭并测试跨设备 Release Latch 防穿透");
}

}  // namespace

void init_conduit_sample() {
    auto& s = st();
    const bool en = nxrt::config_get_bool("xc2", "ui_conduit", false);
    s.enabled.store(en, std::memory_order_relaxed);
    if (!en) return;

    nxrt::gfx::CanvasDesc toast_desc{};
    toast_desc.anchor_safe_16x9 = true;
    toast_desc.allow_sbs_mirror = true;
    s.toast_token = nxrt::gfx::register_canvas(nxrt::gfx::CanvasLayerId::Toast, toast_desc, draw_toast_sample);

    nxrt::gfx::CanvasDesc hub_desc{};
    hub_desc.anchor_safe_16x9 = true;
    hub_desc.allow_sbs_mirror = true;
    s.hub_token = nxrt::gfx::register_canvas(nxrt::gfx::CanvasLayerId::ModalHub, hub_desc, draw_hub_sample);

    NXLOG_I(kTag, "ConduitRT UI sample armed ([xc2] ui_conduit = true, press F2 for QuickHub skeleton)");
}

void shutdown_conduit_sample() {
    auto& s = st();
    if (s.hub_open.exchange(false, std::memory_order_acq_rel)) {
        nxrt::input::global_arbiter().set_layer_active(nxrt::input::InputLayerId::ModalOverlay, false);
    }
    if (s.toast_token) {
        nxrt::gfx::unregister_canvas(s.toast_token);
        s.toast_token = 0;
    }
    if (s.hub_token) {
        nxrt::gfx::unregister_canvas(s.hub_token);
        s.hub_token = 0;
    }
    s.enabled.store(false, std::memory_order_relaxed);
}

bool conduit_sample_enabled() {
    return st().enabled.load(std::memory_order_relaxed);
}

void poll_conduit_sample_input(bool focused, bool f2_edge, bool esc_edge, bool pad_b_edge) {
    auto& s = st();
    if (!s.enabled.load(std::memory_order_relaxed) || !focused) return;

    const bool open = s.hub_open.load(std::memory_order_acquire);
    if (f2_edge) {
        set_hub_open(!open);
    } else if (open && (esc_edge || pad_b_edge)) {
        set_hub_open(false);
    }
}

void tick_conduit_sample(float dt_sec) {
    auto& s = st();
    if (!s.enabled.load(std::memory_order_relaxed)) return;
    const float clamped_dt = std::clamp(dt_sec, 0.0f, 0.1f);
    s.anim_time.store(s.anim_time.load(std::memory_order_relaxed) + clamped_dt, std::memory_order_relaxed);

    const float target = s.hub_open.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
    const float cur = s.hub_open_t.load(std::memory_order_relaxed);
    // Smooth exponential damping (~140 ms feel, zero ImGui snap).
    const float alpha = 1.0f - std::exp(-18.0f * clamped_dt);
    float next = cur + (target - cur) * alpha;
    if (std::fabs(next - target) < 0.002f) next = target;
    s.hub_open_t.store(next, std::memory_order_relaxed);
}

}  // namespace xc2::ui
