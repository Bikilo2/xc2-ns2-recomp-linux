// SPDX-License-Identifier: GPL-3.0-or-later
// Thin WorldPanel bridge to the shared StudioViewportController, FittingSession, and Codex badges.
#include "ui/xc2_guide_internal.h"

#include <algorithm>
#include <string>

namespace xc2::guide::detail {

ui::StudioVoiceMeta WorldPanel::current_voice_meta() const {
    ui::StudioVoiceMeta meta{};
    if (!loaded) return meta;
    const bool en = ui::hub_english();
    if (mode == 3 && !visible_drivers.empty()) {
        const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
        if (!driver_unlock(d).unlocked || d.voice_id == 0) return meta;
        meta.valid = true;
        meta.speaker_id = d.voice_id;
        meta.speaker_name = d.name.get(en);
        meta.speaker_color = d.torna ? kCyan : kGold;
        return meta;
    }
    if (mode == 4 && !visible_blades.empty()) {
        const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
        if (!blade_unlock(b).unlocked || b.voice_id == 0) return meta;
        meta.valid = true;
        meta.speaker_id = b.voice_id;
        meta.menu_voices = b.menu_voices;
        meta.speaker_name = b.name.get(en);
        meta.speaker_color = element_color(b.element);
        return meta;
    }
    return meta;
}

std::string WorldPanel::current_screenshot_tag() const {
    if (!loaded) return "codex";
    if (mode == 3 && !visible_drivers.empty()) {
        const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
        return d.name.get(true);
    }
    if (mode == 4 && !visible_blades.empty()) {
        const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
        return b.name.get(true);
    }
    if (mode == 5 && !visible_weapons.empty()) {
        const auto &we = index.showcase.weapons[visible_weapons[std::clamp(weapon_selected, 0, static_cast<int>(visible_weapons.size()) - 1)]];
        return we.name.get(true);
    }
    if (mode == 0 && count() > 0) {
        const auto &e = entry(selected);
        return e.name.get(true);
    }
    return "codex";
}

ui::StudioViewportViewConfig WorldPanel::current_view_config(const std::string &header_top,
                                                             const std::string &header_title) const {
    ui::StudioViewportViewConfig cfg{};
    cfg.is_character = (mode == 3 || mode == 4);
    cfg.allow_quick_fit = (mode == 3 || mode == 4);
    cfg.quick_fit_open = fit_open;
    cfg.can_cycle_stance = (mode == 3 || mode == 4);
    cfg.header_top = header_top;
    cfg.header_title = header_title;
    cfg.screenshot_tag = current_screenshot_tag();
    return cfg;
}

void WorldPanel::open_fit() {
    auto &vp = ui::shared_studio_viewport();
    if (!loaded) return;
    FittingTarget tgt{};
    int cur_outfit = 0;
    studio::WeaponStance cur_stance = studio::WeaponStance::Drawn;
    if (mode == 3 && !visible_drivers.empty()) {
        tgt = FittingTarget::driver(visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]);
        cur_outfit = driver_outfit;
        cur_stance = driver_stance;
    } else if (mode == 4 && !visible_blades.empty()) {
        tgt = FittingTarget::blade(visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]);
        cur_outfit = blade_outfit;
        cur_stance = blade_stance;
    } else {
        return;
    }
    vp.stop_voice();
    vp.open_quick_fit_drawer();
    fit_open = true;
    fit_session.begin_for(store, tgt, cur_outfit, cur_stance);
    sync_studio_selection();
}

void WorldPanel::close_fit() {
    if (!fit_open) return;
    fit_open = false;
    fit_session.cancel_preview();
    ui::shared_studio_viewport().close_quick_fit_drawer();
    sync_studio_selection();
}

bool WorldPanel::input_studio_viewport(const Event &e, Rect r, const WorldLayout &w, const Layout &l,
                                       float s, bool studio_visible, bool &out_handled_cancel) {
    out_handled_cancel = false;
    auto &vp = ui::shared_studio_viewport();
    const Rect active_view = vp.pure_view()
        ? Rect{r.x + 2 * s, r.y + 2 * s, r.w - 4 * s, r.h - 4 * s}
        : ((mode >= 3) ? w.showcase_view(l, s) : w.view);
    const auto cfg = current_view_config({}, {});
    const auto vres = vp.handle_input(ui::studio_logic::ViewportOwner::WorldCodex, e, active_view, s,
                                      studio_visible, cfg);
    if (vres.open_quick_fit) {
        open_fit();
        return true;
    }
    if (vres.cycle_stance_dir != 0 && (mode == 3 || mode == 4)) {
        auto &st_ref = (mode == 3) ? driver_stance : blade_stance;
        st_ref = static_cast<studio::WeaponStance>((static_cast<int>(st_ref) + (vres.cycle_stance_dir > 0 ? 1 : 2)) % 3);
        sync_studio_selection();
    }
    out_handled_cancel = vres.handled_cancel;
    return vres.consumed;
}

void WorldPanel::draw_studio_viewport(const Canvas &c, Rect vr, const WorldLayout &, float s, float alpha,
                                      const std::string &header_top, const std::string &header_title) const {
    const auto &vp = ui::shared_studio_viewport();
    vp.draw(c, vr, s, alpha, current_view_config(header_top, header_title));
    if (fit_open && !vp.pure_view() && (mode == 3 || mode == 4)) {
        fit_session.draw_quick_drawer(store, c, vp.quick_fit_drawer_rect(vr, s), s, alpha);
    }
}

void WorldPanel::draw_pure_view(const Canvas &c, Rect r, const WorldLayout &w, float s, float alpha) const {
    const bool en = ui::hub_english();
    const Rect full_vr{r.x + 2 * s, r.y + 2 * s, r.w - 4 * s, r.h - 4 * s};
    std::string hdr_top, hdr_title;
    auto stance_lbl = [&](studio::WeaponStance st) {
        return st == studio::WeaponStance::Drawn    ? tr("拔刀持握", "Drawn")
             : st == studio::WeaponStance::Sheathed ? tr("收刀背负", "Sheathed")
                                                    : tr("纯人物", "Unarmed");
    };
    if (mode == 3) {
        const auto &d = index.showcase.drivers[visible_drivers[driver_selected]];
        const auto &ov = d.outfits[std::clamp(driver_outfit, 0, static_cast<int>(d.outfits.size()) - 1)];
        hdr_top = std::string(tr("纯享鉴赏  ·  御刃者  ·  ", "Pure Showcase  ·  Driver  ·  ")) +
                  ov.name.get(en) + "  ·  " + stance_lbl(driver_stance);
        hdr_title = d.name.get(en);
    } else if (mode == 4) {
        const auto &b = index.showcase.blades[visible_blades[blade_selected]];
        const auto &ov = b.outfits[std::clamp(blade_outfit, 0, static_cast<int>(b.outfits.size()) - 1)];
        hdr_top = std::string(tr("纯享鉴赏  ·  异刃  ·  ", "Pure Showcase  ·  Blade  ·  ")) +
                  ov.name.get(en) + "  ·  " + stance_lbl(blade_stance);
        hdr_title = b.name.get(en);
    } else if (mode == 5) {
        const auto &we = index.showcase.weapons[visible_weapons[weapon_selected]];
        hdr_top = std::string(tr("纯享鉴赏  ·  武器  ·  ", "Pure Showcase  ·  Weapon  ·  ")) +
                  we.wpn_type_name.get(en) + (we.is_dual ? tr(" · 双持", " · Dual") : "");
        hdr_title = we.name.get(en);
    } else {
        const auto &e = entry(selected);
        hdr_top = std::string(tr("纯享鉴赏  ·  ", "Pure Showcase  ·  ")) +
                  (e.torna ? tr("伊拉", "Torna") : tr("本篇", "Main")) +
                  " / " + e.area.get(en) + " · Lv " + std::to_string(e.level);
        hdr_title = e.name.get(en);
    }
    draw_studio_viewport(c, full_vr, w, s, alpha, hdr_top, hdr_title);
}

void WorldPanel::draw_portrait_badge(const Canvas &c, Rect cell, studio::PortraitTex tex, float s, float alpha,
                                     bool is_unique) const {
    guide::draw_portrait_badge(c, cell, tex, s, alpha, is_unique);
}

void WorldPanel::draw_locked_badge(const Canvas &c, Rect cell, float s, float alpha) const {
    guide::draw_locked_badge(c, cell, s, alpha);
}

void WorldPanel::draw_locked_detail(const Canvas &c, const Layout &l, const WorldLayout &w, float s, float alpha,
                                    const codex::UnlockResult &ur, const std::string &kind_label) const {
    const bool en = ui::hub_english();
    ui::sdf::flat_panel(c, l.detail, alpha);
    const float cx = l.detail.x + l.detail.w * 0.5f;
    const float cy = l.detail.y + l.detail.h * 0.5f;

    const float em_sz = 72 * s;
    draw_locked_badge(c, {cx - em_sz * 0.5f, cy - 118 * s, em_sz, em_sz}, s, alpha);

    const std::string heading = std::string(tr("防剧透锁定  ·  ", "Spoiler Lock  ·  ")) + kind_label;
    const float hw = ui::sdf::text_width(c, 22 * s, heading);
    ui::sdf::label(c, cx - std::min(hw, l.detail.w - 48 * s) * 0.5f, cy - 34 * s, 22, kGold, heading, l.detail.w - 48 * s);

    const std::string reason = ur.reason(en).empty()
                                   ? std::string(tr("推进游戏进度后自动解锁", "Unlocks automatically as you progress"))
                                   : ur.reason(en);
    const float rw = ui::sdf::text_width(c, 16 * s, reason);
    ui::sdf::label(c, cx - std::min(rw, l.detail.w - 56 * s) * 0.5f, cy + 4 * s, 16, kWhite, reason, l.detail.w - 56 * s);

    std::string prog_line;
    if (live_prog.valid) {
        if (live_prog.is_torna) {
            prog_line = tr("当前存档进度：黄金之国伊拉", "Current progress: Torna DLC");
        } else {
            prog_line = std::string(tr("当前存档进度：本篇 第 ", "Current progress: Main Story Ch. ")) +
                        std::to_string(live_prog.chapter) + tr(" 章", "");
            if (live_prog.ng_plus) prog_line += " · NG+";
        }
        if (!live_prog.in_game) prog_line += tr("（读自本地存档）", " (from local save)");
    } else {
        prog_line = tr("尚未检测到本地存档（默认按第 1 章进度防剧透）",
                       "No local save detected (defaulting to Chapter 1 spoiler lock)");
    }
    const float pw = ui::sdf::text_width(c, 13 * s, prog_line);
    ui::sdf::label(c, cx - std::min(pw, l.detail.w - 56 * s) * 0.5f, cy + 30 * s, 13, kDim, prog_line, l.detail.w - 56 * s);

    ui::sdf::pill(c, w.locked_free_btn, true, alpha, kGold);
    const std::string blbl = tr("开启自由鉴赏（全解锁） ›", "Enable Free View (Unlock All) ›");
    const float bw = ui::sdf::text_width(c, 14 * s, blbl);
    ui::sdf::label(c, w.locked_free_btn.x + std::max(10 * s, (w.locked_free_btn.w - bw) * 0.5f),
                   w.locked_free_btn.y + (w.locked_free_btn.h - 17 * s) * 0.5f,
                   14, kGold, blbl, w.locked_free_btn.w - 20 * s);
}

void WorldPanel::draw_free_view_toggle(const Canvas &c, const WorldLayout &w, float s, float alpha) const {
    guide::draw_free_view_pill(c, w.free_view_btn, free_view, s, alpha);
}

}  // namespace xc2::guide::detail
