// SPDX-License-Identifier: GPL-3.0-or-later
// Host unit tests for P2 shared StudioViewport ownership, overlay drawer exclusivity,
// Codex 3+3 tab order, pure-view zero-HUD, PNG screenshot naming, FP16->u8, and FittingDraft.
#include "../src/ui/xc2_studio_viewport_logic.h"

#include "../src/studio/xc2_actor_rig.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

using namespace xc2::ui::studio_logic;

namespace {

void test_codex_tab_order() {
    assert(kCodexDefaultMode == 4);  // Blades first
    assert(codex_tab_position(4) == 0);
    assert(codex_tab_position(3) == 1);
    assert(codex_tab_position(5) == 2);
    assert(codex_tab_position(0) == 3);
    assert(codex_tab_position(1) == 4);
    assert(codex_tab_position(2) == 5);
    assert(codex_tab_position(8) == 6);
    assert(codex_tab_position(9) == 7);
    assert(codex_tab_position(6) == 8);
    assert(codex_tab_position(7) == 9);

    // Full forward cycle: Blades -> Drivers -> Weapons -> Monsters -> Drops -> Gather -> Shops -> Quests -> Lessons -> Talks -> Blades
    int m = kCodexDefaultMode;
    m = next_codex_mode(m, 1); assert(m == 3);
    m = next_codex_mode(m, 1); assert(m == 5);
    m = next_codex_mode(m, 1); assert(m == 0);
    m = next_codex_mode(m, 1); assert(m == 1);
    m = next_codex_mode(m, 1); assert(m == 2);
    m = next_codex_mode(m, 1); assert(m == 8);
    m = next_codex_mode(m, 1); assert(m == 9);
    m = next_codex_mode(m, 1); assert(m == 6);
    m = next_codex_mode(m, 1); assert(m == 7);
    m = next_codex_mode(m, 1); assert(m == 4);

    // Backward wrap
    assert(next_codex_mode(4, -1) == 7);
    assert(is_codex_showcase_mode(4));
    assert(is_codex_showcase_mode(3));
    assert(is_codex_showcase_mode(5));
    assert(!is_codex_showcase_mode(0));
    assert(!is_codex_showcase_mode(1));
    assert(!is_codex_showcase_mode(2));
    assert(!is_codex_showcase_mode(8));
    assert(!is_codex_showcase_mode(9));
    assert(!is_codex_showcase_mode(6));
}

void test_single_owner_handoff_and_release() {
    ViewportSessionState s{};
    assert(!s.is_owned_by(ViewportOwner::WorldCodex));

    // World Codex claims with anim bar expanded
    auto r1 = s.claim(ViewportOwner::WorldCodex, true);
    assert(r1.owner_changed);
    assert(!r1.should_stop_voice);
    assert(s.is_owned_by(ViewportOwner::WorldCodex));
    assert(s.anim_bar_expanded);

    // Open drawers / pure view inside Codex
    s.open_drawer(OverlayDrawer::Voice);
    s.set_pure_view(true);
    assert(s.drawer == OverlayDrawer::None);  // entering pure view closes Voice drawer
    s.open_drawer(OverlayDrawer::StudioSettings);
    s.set_pure_hud_hidden(true);
    assert(s.drawer == OverlayDrawer::None);  // zero-HUD closes StudioSettings

    // Peer Fitting Room claims -> clean handoff stops voice, clears pure/hud/drawers, collapses anim bar
    auto r2 = s.claim(ViewportOwner::FittingRoom, false);
    assert(r2.owner_changed);
    assert(r2.prev_owner == ViewportOwner::WorldCodex);
    assert(r2.should_stop_voice);
    assert(s.is_owned_by(ViewportOwner::FittingRoom));
    assert(!s.is_owned_by(ViewportOwner::WorldCodex));
    assert(!s.pure_view);
    assert(!s.pure_hud_hidden);
    assert(s.drawer == OverlayDrawer::None);
    assert(!s.anim_bar_expanded);

    // Releasing by a non-owner must be a no-op
    assert(!s.release(ViewportOwner::WorldCodex));
    assert(s.is_owned_by(ViewportOwner::FittingRoom));

    // Releasing by the actual owner resets everything cleanly
    assert(s.release(ViewportOwner::FittingRoom));
    assert(s.owner == ViewportOwner::None);
    assert(!s.is_owned_by(ViewportOwner::FittingRoom));
}

void test_drawer_exclusivity_and_layered_cancel() {
    ViewportSessionState s{};
    s.claim(ViewportOwner::WorldCodex, true);

    s.toggle_drawer(OverlayDrawer::StudioSettings);
    assert(s.drawer == OverlayDrawer::StudioSettings);
    s.toggle_drawer(OverlayDrawer::Voice);
    assert(s.drawer == OverlayDrawer::Voice);
    s.toggle_drawer(OverlayDrawer::QuickFit);
    assert(s.drawer == OverlayDrawer::QuickFit);
    s.toggle_drawer(OverlayDrawer::FittingPresets);
    assert(s.drawer == OverlayDrawer::FittingPresets);
    s.toggle_drawer(OverlayDrawer::FittingTools);
    assert(s.drawer == OverlayDrawer::FittingTools);
    s.toggle_drawer(OverlayDrawer::FittingTools);
    assert(s.drawer == OverlayDrawer::None);

    // Pure View closes FittingPresets / FittingTools automatically
    s.open_drawer(OverlayDrawer::FittingPresets);
    s.set_pure_view(true);
    assert(s.drawer == OverlayDrawer::None);
    s.set_pure_view(false);

    // Layered cancel unwinding: Zero-HUD -> Drawer -> Pure View -> bubble out
    s.set_pure_view(true);
    s.open_drawer(OverlayDrawer::StudioSettings);
    assert(s.handle_cancel());
    assert(s.drawer == OverlayDrawer::None);
    assert(s.pure_view);

    s.set_pure_hud_hidden(true);
    assert(s.pure_hud_hidden);
    assert(s.handle_cancel());
    assert(!s.pure_hud_hidden);
    assert(s.pure_view);

    assert(s.handle_cancel());
    assert(!s.pure_view);

    assert(!s.handle_cancel());  // nothing left to unwind; caller handles cancel
}

void test_controls_and_screenshot_naming() {
    assert(!show_frame_step_buttons(true));
    assert(show_frame_step_buttons(false));
    assert(toggle_head_preset_target(false));
    assert(!toggle_head_preset_target(true));

    assert(sanitize_screenshot_tag("Pyra (Aegis)") == "Pyra_Aegis");
    assert(sanitize_screenshot_tag("  KOS-MOS Re:  ") == "KOS-MOS_Re");
    assert(sanitize_screenshot_tag("焰 / 光") == "studio");  // non-ASCII safely falls back

    const std::string fn = format_screenshot_filename(2026, 12, 26, 10, 5, 9, "Mythra", 3);
    assert(fn == "xc2_studio_20261226_100509_Mythra_3.png");
}

void test_fp16_conversion() {
    assert(fp16_srgb_to_u8(0x0000u) == 0u);     // +0.0
    assert(fp16_srgb_to_u8(0x8000u) == 0u);     // -0.0
    assert(fp16_srgb_to_u8(0x3C00u) == 255u);   // +1.0
    assert(fp16_srgb_to_u8(0x4000u) == 255u);   // +2.0 clamped
    assert(fp16_srgb_to_u8(0xBC00u) == 0u);     // -1.0 clamped
    assert(fp16_srgb_to_u8(0x7E00u) == 0u);     // NaN -> 0
    assert(fp16_srgb_to_u8(0x3800u) == 128u);   // +0.5 -> 128
    assert(std::fabs(fp16_to_f32(0x3800u) - 0.5f) < 1e-6f);
    assert(std::fabs(fp16_to_f32(0x3C00u) - 1.0f) < 1e-6f);
    // Smallest positive subnormal 2^-24
    assert(fp16_to_f32(0x0001u) > 0.f && fp16_to_f32(0x0001u) < 1e-6f);
    assert(fp16_srgb_to_u8(0x0001u) == 0u);
}

void test_fitting_draft_isolation() {
    FittingDraft d{};
    d.snapshot_baseline(1, false, 4);
    assert(!d.dirty());
    assert(d.outfit_idx == 1 && !d.fit_game && d.weapon_idx == 4);

    d.preview_outfit(3, false);
    assert(d.dirty());
    assert(d.outfit_changed && !d.weapon_changed);
    assert(d.outfit_idx == 3);

    d.preview_weapon(12);
    assert(d.weapon_changed && d.weapon_idx == 12);

    // Cancel restores exact baseline and clears dirty flags
    d.cancel();
    assert(!d.dirty());
    assert(d.outfit_idx == 1 && !d.fit_game && d.weapon_idx == 4);
}

void test_wardrobe_dock_row2_bounds() {
    for (float s : {0.5f, 1.0f, 1.5f, 2.0f}) {
        for (float total_w : {480.f * s, 600.f * s, 720.f * s}) {
            const float x0 = 120.f * s;
            const auto row = compute_wardrobe_dock_row2(x0, total_w, s);
            assert(row[0].x >= x0 - 0.01f);
            for (int i = 0; i < 8; ++i) {
                assert(row[static_cast<size_t>(i)].w > 10.f * s);
                if (i > 0) {
                    assert(row[static_cast<size_t>(i)].x >
                           row[static_cast<size_t>(i - 1)].x + row[static_cast<size_t>(i - 1)].w);
                }
            }
            // Rightmost button ("删除") must never overflow the dock inner right edge
            assert(row[7].x + row[7].w <= x0 + total_w + 0.05f);
        }
    }
}

void test_p3_wardrobe_layouts_and_roster_tiers() {
    // Roster tier priority: Active Party < Pending Draft < Owned/Joined < Unlocked < Locked
    assert(wardrobe_roster_tier(true, false, false, true) == 0);
    assert(wardrobe_roster_tier(true, true, true, true) == 0);
    assert(wardrobe_roster_tier(false, true, true, true) == 1);
    assert(wardrobe_roster_tier(false, false, true, true) == 2);
    assert(wardrobe_roster_tier(false, false, false, true) == 3);
    assert(wardrobe_roster_tier(false, false, false, false) == 4);

    auto check_spans = [](const auto& spans, float x0, float total_w) {
        assert(spans[0].x >= x0 - 0.05f);
        for (size_t i = 0; i < spans.size(); ++i) {
            assert(spans[i].w > 5.f);
            if (i > 0) {
                assert(spans[i].x >= spans[i - 1].x + spans[i - 1].w - 0.01f);
            }
        }
        const auto& last = spans.back();
        assert(last.x + last.w <= x0 + total_w + 0.1f);
    };

    for (float s : {0.5f, 1.0f, 1.5f, 2.0f}) {
        for (float lw : {260.f * s, 360.f * s, 460.f * s}) {
            check_spans(compute_wardrobe_filter_tabs(40.f * s, lw, s), 40.f * s, lw);
        }
        for (float dw : {480.f * s, 640.f * s, 820.f * s, 1400.f * s}) {
            const float x0 = 120.f * s;
            check_spans(compute_wardrobe_dock_p3_row1(x0, dw, s), x0, dw);
            check_spans(compute_wardrobe_dock_v2_row2(x0, dw, s), x0, dw);
            const auto row2 = compute_wardrobe_dock_p3_row2(x0, dw, s);
            static_assert(std::tuple_size_v<decltype(row2)> == 7, "P3 row2 must have 7 spans");
            check_spans(row2, x0, dw);
            check_spans(compute_wardrobe_dock_p3_row3(x0, dw, s), x0, dw);
        }
    }
}

}  // namespace

static void test_actor_rig() {
    using namespace xc2::studio;
    ModelRequest req{};
    req.head_bone = "custom";
    req.center_bone = "center";
    auto lookup = [](std::string_view name) {
        return name == "custom" ? 7 : name == "head" ? 3 : name == "center" ? 0 : name == "JU_hip" ? 2 : -1;
    };
    auto rig = ActorRigProfile::resolve(req, 8, lookup);
    assert(rig.head == 7 && rig.track == 2);
    assert(ActorRigProfile::resolve(req, 4, lookup).head == 3);
    assert(ActorRigProfile::resolve(req, 0, lookup).track == -1);
    assert(ActorRigProfile::supports_pose(false, 8, rig.track));
    assert(!ActorRigProfile::supports_pose(true, 8, rig.track));
    assert(ActorRigProfile::character_materials("bl/example"));
    assert(!ActorRigProfile::character_materials("wp/example"));
}

int main() {
    test_actor_rig();
    test_codex_tab_order();
    test_single_owner_handoff_and_release();
    test_drawer_exclusivity_and_layered_cancel();
    test_controls_and_screenshot_naming();
    test_fp16_conversion();
    test_fitting_draft_isolation();
    test_wardrobe_dock_row2_bounds();
    test_p3_wardrobe_layouts_and_roster_tiers();
    std::printf("test_studio_viewport_logic: ALL PASS\n");
    return 0;
}
