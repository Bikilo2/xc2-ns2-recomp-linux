// SPDX-License-Identifier: GPL-3.0-or-later
// F2 Battle Lessons & World Codex Hub registration, top-level orchestrator, progress/unlock state,
// and shared metadata formatting helpers.
#include "ui/xc2_guide.h"
#include "ui/xc2_guide_internal.h"
#include "xc2_nav_overlay.h"
#include "nxrt/config.h"
#include "nxrt/log.h"

#include <chrono>
#include <cstdio>
#include <memory>

namespace xc2::guide::detail {

uint32_t element_color(uint8_t atr) {
    static constexpr uint32_t kCols[] = {
        0x9AB7CEFFu, // None
        0xFF7052FFu, // Fire
        0x4EC0FFFFu, // Water
        0x6AE890FFu, // Wind
        0xDCA85AFFu, // Earth
        0xFFE052FFu, // Electric
        0x8CEBFFFFu, // Ice
        0xFFF4AAFFu, // Light
        0xBE82FFFFu, // Dark
    };
    return atr < 9 ? kCols[atr] : kCols[0];
}

const char *element_name(uint8_t atr, bool en) {
    static constexpr const char *cn[] = {"无", "火", "水", "风", "地", "雷", "冰", "光", "暗"};
    static constexpr const char *gb[] = {"None", "Fire", "Water", "Wind", "Earth", "Electric", "Ice", "Light", "Dark"};
    return atr < 9 ? (en ? gb[atr] : cn[atr]) : (en ? "None" : "无");
}

uint8_t element_weakness(uint8_t atr) {
    static constexpr uint8_t opp[] = {0, 2, 1, 6, 5, 4, 3, 8, 7};
    return atr < 9 ? opp[atr] : 0;
}

const char *item_kind_label(world::ItemKind k, bool en) {
    switch (k) {
    case world::ItemKind::Accessory:   return en ? "Accessory"   : "饰品";
    case world::ItemKind::Chip:        return en ? "Core Chip"   : "晶片";
    case world::ItemKind::AuxCore:     return en ? "Aux Core"    : "辅助核心";
    case world::ItemKind::Crystal:     return en ? "Crystal"     : "核心水晶";
    case world::ItemKind::Collectible: return en ? "Collectible" : "收藏";
    case world::ItemKind::KeyItem:     return en ? "Key Item"    : "贵重品";
    }
    return "";
}

std::string format_combo_bits(uint16_t mask, bool en) {
    static constexpr const char *cn[] = {"击退", "吹飞", "破防", "倒地", "浮空", "猛击"};
    static constexpr const char *gb[] = {"Knockback", "Blowdown", "Break", "Topple", "Launch", "Smash"};
    std::string out;
    for (int b = 0; b < 6; ++b) {
        if (!(mask & (1u << b))) continue;
        if (!out.empty()) out += " · ";
        out += en ? gb[b] : cn[b];
    }
    return out.empty() ? (en ? "None" : "无") : out;
}

std::string format_prob(uint16_t permille) {
    if (!permille) return "—";
    char buf[32]{};
    if (permille % 10 == 0)
        std::snprintf(buf, sizeof buf, "%u%%", permille / 10u);
    else
        std::snprintf(buf, sizeof buf, "%.1f%%", permille / 10.0f);
    return buf;
}

const char *role_name(uint8_t role, bool en) {
    switch (role) {
    case 1: return en ? "TNK" : "防御";
    case 2: return en ? "ATK" : "攻击";
    case 3: return en ? "HLR" : "回复";
    default: return en ? "Other" : "其他";
    }
}

uint32_t role_color(uint8_t role) {
    switch (role) {
    case 1: return 0x62C2FFFFu; // TNK Blue
    case 2: return 0xFF7A68FFu; // ATK Red/Coral
    case 3: return 0x6CE89AFFu; // HLR Green/Mint
    default: return kDim;
    }
}

const char *blade_group_name(world::BladeGroup g, bool en) {
    switch (g) {
    case world::BladeGroup::Story:         return en ? "Story"         : "主线异刃";
    case world::BladeGroup::Rare:          return en ? "Rare"          : "稀有异刃";
    case world::BladeGroup::TornaNg:       return en ? "Torna NG+"     : "伊拉组织";
    case world::BladeGroup::Dlc:           return en ? "DLC"           : "DLC 联动";
    case world::BladeGroup::TornaVanguard: return en ? "Torna"         : "伊拉先锋";
    case world::BladeGroup::Common:        return en ? "Common"        : "普通异刃";
    }
    return "";
}

void WorldPanel::load_free_view_cfg() {
    if (free_view_loaded) return;
    free_view_loaded = true;
    free_view = nxrt::config_get_bool("xc2", "codex_free_view", false);
}

void WorldPanel::set_free_view(bool enabled, bool notify) {
    load_free_view_cfg();
    if (free_view == enabled) return;
    free_view = enabled;
    const std::string val = enabled ? "true" : "false";
    std::string werr;
    if (!nxrt::config_write_keys("xc2", {{"codex_free_view", val}}, &werr)) {
        nxrt::config_set("xc2", "codex_free_view", val.c_str());
    }
    if (!free_view) {
        clamp_driver_outfit_unlocked();
        clamp_blade_outfit_unlocked();
    }
    if (loaded) {
        filter(scope);
        sync_studio_selection();
    }
    if (notify) {
        ui::push_toast(
            enabled ? tr("已开启自由鉴赏模式", "Free View enabled")
                    : tr("已开启防剧透保护", "Spoiler protection enabled"),
            enabled ? tr("全图鉴条目与外观已自由解锁", "All codex entries and outfits are now unlocked.")
                    : tr("按当前游戏进度与讨伐记录动态解锁", "Entries follow live story progress & defeat history."));
    }
}

void WorldPanel::refresh_progress(bool force) {
    const uint64_t lrev = saves::codex_progress_rev();
    const uint64_t srev = codex_tracker::revision();
    bool changed = force;
    if (force || lrev != live_prog_rev) {
        if (fit_open) close_fit();
        live_prog = saves::codex_progress_snapshot();
        live_prog_rev = saves::codex_progress_rev();
        changed = true;
    }
    if (force || srev != sidecar_rev) {
        sidecar_prog = codex_tracker::snapshot();
        sidecar_rev = srev;
        changed = true;
    }
    if (changed && loaded) {
        if (!free_view) {
            clamp_driver_outfit_unlocked();
            clamp_blade_outfit_unlocked();
        }
        if (mode == 0 && scope == 0) {
            filter(scope);
        } else {
            sync_studio_selection();
        }
    }
}

codex::UnlockResult WorldPanel::driver_unlock(const world::DriverEntry &d) const {
    return codex::evaluate_driver_unlock(d.id, d.torna, live_prog, free_view);
}

codex::UnlockResult WorldPanel::driver_outfit_unlock(const world::DriverEntry &d, int oi) const {
    if (oi < 0 || oi >= static_cast<int>(d.outfits.size())) return {true, {}, {}};
    return codex::evaluate_driver_outfit_unlock(d.id, d.outfits[oi].model, live_prog, free_view);
}

codex::UnlockResult WorldPanel::blade_unlock(const world::BladeEntry &b) const {
    return codex::evaluate_blade_unlock(b.id, b.group, live_prog, free_view);
}

codex::UnlockResult WorldPanel::blade_outfit_unlock(const world::BladeEntry &b, int oi) const {
    if (oi < 0 || oi >= static_cast<int>(b.outfits.size())) return {true, {}, {}};
    return codex::evaluate_blade_outfit_unlock(b.id, b.outfits[oi].model, live_prog, free_view);
}

codex::UnlockResult WorldPanel::weapon_unlock(const world::WeaponEntry &we) const {
    return codex::evaluate_weapon_unlock(we, index.showcase.blades, live_prog, free_view);
}

codex::UnlockResult WorldPanel::monster_unlock(const world::Entry &e) const {
    return codex::evaluate_monster_unlock(e, sidecar_prog, live_prog, free_view);
}

uint32_t WorldPanel::monster_kills(const world::Entry &e) const {
    return codex::effective_monster_kills(e.config, e.book, sidecar_prog, live_prog);
}

bool WorldPanel::monster_seen(const world::Entry &e) const {
    return codex::effective_monster_seen(e.config, e.book, sidecar_prog, live_prog);
}

uint32_t WorldPanel::monster_best_time(const world::Entry &e) const {
    return sidecar_prog.best_clear_time_for(e.config);
}

bool WorldPanel::selected_entry_unlocked() const {
    if (!loaded) return false;
    if (mode == 3) {
        if (visible_drivers.empty()) return false;
        const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
        return driver_unlock(d).unlocked;
    }
    if (mode == 4) {
        if (visible_blades.empty()) return false;
        const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
        return blade_unlock(b).unlocked;
    }
    if (mode == 5) {
        if (visible_weapons.empty()) return false;
        const auto &we = index.showcase.weapons[visible_weapons[std::clamp(weapon_selected, 0, static_cast<int>(visible_weapons.size()) - 1)]];
        return weapon_unlock(we).unlocked;
    }
    if (mode == 0) {
        if (!count()) return false;
        return monster_unlock(entry(selected)).unlocked;
    }
    return true;
}

void WorldPanel::sync_studio_selection() {
    sync_voice_for_current();
    if (!active || mode == 1 || mode == 2) {
        pure_view = false;
        studio::set_active(false);
        return;
    }
    if (mode == 3) {
        if (!loaded || visible_drivers.empty()) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
        if (!driver_unlock(d).unlocked) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        clamp_driver_outfit_unlocked();
        auto req = build_driver_request(d, driver_outfit, driver_stance);
        if (req.model_path.empty()) { studio::set_active(false); return; }
        studio::set_active(true);
        studio::request_model(req);
        return;
    }
    if (mode == 4) {
        if (!loaded || visible_blades.empty()) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
        if (!blade_unlock(b).unlocked) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        clamp_blade_outfit_unlocked();
        auto req = build_blade_request(b, blade_outfit, blade_stance);
        if (fit_open && fit_weapon >= 0 && weapon_unlock(index.showcase.weapons[fit_weapon]).unlocked) {
            auto dressed = b;
            const auto &we = index.showcase.weapons[fit_weapon];
            if (we.rsc_r) { dressed.wpn_r_model = we.model_r; dressed.wpn_r_motion = we.motion_r; }
            if (we.rsc_l) { dressed.wpn_l_model = we.model_l; dressed.wpn_l_motion = we.motion_l; }
            req = build_blade_request(dressed, blade_outfit, blade_stance);
        }
        if (req.model_path.empty()) { studio::set_active(false); return; }
        studio::set_active(true);
        studio::request_model(req);
        return;
    }
    if (mode == 5) {
        if (!loaded || visible_weapons.empty()) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        const auto &we = index.showcase.weapons[visible_weapons[std::clamp(weapon_selected, 0, static_cast<int>(visible_weapons.size()) - 1)]];
        if (!weapon_unlock(we).unlocked) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        auto req = build_weapon_request(we);
        if (req.model_path.empty()) { studio::set_active(false); return; }
        studio::set_active(true);
        studio::request_model(req);
        return;
    }
    if (!loaded || !count()) {
        pure_view = false;
        studio::set_active(false);
        return;
    }
    const auto &e = entry(selected);
    if (!monster_unlock(e).unlocked || e.model.empty()) {
        pure_view = false;
        studio::set_active(false);
        return;
    }
    studio::ModelRequest req{};
    req.model_path = e.model;
    req.motion_path = e.motion;
    req.clip_suffix = "idle";
    req.head_bone = e.headBone.empty() ? "JU_head" : e.headBone;
    req.center_bone = e.centerBone;
    req.key = studio::make_key(req.model_path);
    studio::set_active(true);
    studio::request_model(req);
}

void WorldPanel::opened(bool value) {
    std::lock_guard guard(mu);
    if (fit_open) close_fit();
    active = value;
    dragging = false;
    panning = false;
    pure_view = false;
    if (mode == 2)
        gathering.opened(false);
    mode = 0;
    detail_tab = 0;
    load_free_view_cfg();
    refresh_progress(true);
    field = {};
    map = 0;
    located = false;
    tracking.clear();
    visible.clear();
    visible_drops.clear();
    visible_sources.clear();
    filter(0);
    if (!value) {
        stop_voice_playback();
        voice_drawer_open = false;
        studio::set_active(false);
    } else {
        if (!loaded && !job.valid()) {
            failed = false;
            try {
                job = std::async(std::launch::async, world::load_index);
            } catch (const std::exception &e) {
                failed = true;
                NXLOG_W("guide", "codex worker unavailable: %s", e.what());
            }
        }
        sync_studio_selection();
    }
}

void WorldPanel::tick(float dt_sec) {
    std::lock_guard guard(mu);
    const auto live = saves::codex_field();
    nav::expire_world_pin(live.token);
    if (!active)
        return;
    if ((mode == 3 || mode == 4) && voice_cached_speaker != 0 && ui::hub_english() != voice_cached_en) {
        sync_voice_for_current();
    }
    voice::player::tick();
    voice_st = voice::player::status();
    studio::set_voice_lip_sync(voice_st.playing, voice_st.lip_envelope, to_studio_mood(voice_st.mood));
    studio::tick(dt_sec);
    studio::pump_portraits();
    refresh_progress(false);
    if (field.token != live.token) {
        field = live;
        map = live.map();
        located = false;
        visible.clear();
        filter(0);
    }
    if (job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            index = job.get();
            loaded = !index.entries.empty();
            size_t uniq = 0, norm = 0;
            for (const auto &e : index.entries) (e.isUnique ? uniq : norm)++;
            NXLOG_I("guide",
                    "world codex: %zu unique, %zu normal, %zu drops, %zu drivers, %zu blades, %zu weapons",
                    uniq, norm, index.drops.size(), index.showcase.drivers.size(),
                    index.showcase.blades.size(), index.showcase.weapons.size());
        } catch (const std::exception &e) {
            NXLOG_W("guide", "codex read failed: %s", e.what());
        }
        failed = !loaded;
        filter_drivers();
        filter_blades();
        filter_weapons();
        filter(scope);
    }
    if (mode == 2) {
        gathering.tick(dt_sec);
        return;
    }
    if (mode >= 3) {
        tick_showcase_portraits();
        return;
    }
    tick_monsters_and_drops();
}

bool WorldPanel::input(const Event &e, Rect r, float s) {
    std::lock_guard guard(mu);
    if (!active)
        return false;
    WorldLayout w(r, s);
    Layout l(w.body, s);
    auto clicked = [&](Rect a) {
        return e.mouse_click && e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, a);
    };

    auto switch_mode = [&](int next_mode) {
        if (next_mode == mode) return;
        dragging = false;
        panning = false;
        pure_view = false;
        if (mode == 2) gathering.opened(false);
        mode = next_mode;
        if (mode == 2) gathering.opened(true);
        if (mode == 1) filter_drops();
        sync_studio_selection();
    };

    const bool studio_visible =
        ((mode == 3 && loaded && !visible_drivers.empty()) ||
         (mode == 4 && loaded && !visible_blades.empty()) ||
         (mode == 5 && loaded && !visible_weapons.empty()) ||
         (mode == 0 && loaded && count() > 0)) &&
        selected_entry_unlocked();
    if (!studio_visible) pure_view = false;

    if (fit_open) {
        w.layout_view_controls(w.showcase_view(l, s), s);
        return fit_input(e, w);
    }
    if (pure_view && e.cancel) {
        pure_view = false;
        return true;
    }
    if (voice_drawer_open && e.cancel) {
        voice_drawer_open = false;
        return true;
    }

    if (!pure_view) {
        if (e.action_l) {
            switch_mode((mode + 1) % 6);
            return false;
        }
        if (mode != 2 && clicked(w.free_view_btn)) {
            set_free_view(!free_view);
            return false;
        }
        if (clicked(w.monsters))  { switch_mode(0); return false; }
        if (clicked(w.drops))     { switch_mode(1); return false; }
        if (clicked(w.gathering)) { switch_mode(2); return false; }
        if (clicked(w.drivers))   { switch_mode(3); return false; }
        if (clicked(w.blades))    { switch_mode(4); return false; }
        if (clicked(w.weapons))   { switch_mode(5); return false; }
    }

    if (mode == 2) {
        if (saves::codex_field().token != field.token) return false;
        return gathering.input(e, w.body, s);
    }

    if (input_studio_viewport(e, r, w, l, s, studio_visible)) {
        return false;
    }

    if (mode >= 3) {
        input_showcase(e, w, l, s);
        return false;
    }

    return input_monsters_and_drops(e, w, l, s);
}

void WorldPanel::draw(const Canvas &c, Rect r, float alpha) const {
    if (!active)
        return;
    const auto s = c.scale;
    WorldLayout w(r, s);
    Layout l(w.body, s);

    // Pure-View showcase mode ([H] / L3 tap): full-canvas unobstructed 3D studio stage!
    const bool pure_ok = pure_view && selected_entry_unlocked() &&
                         ((mode == 3 && loaded && !visible_drivers.empty()) ||
                          (mode == 4 && loaded && !visible_blades.empty()) ||
                          (mode == 5 && loaded && !visible_weapons.empty()) ||
                          (mode == 0 && loaded && count() > 0));
    if (pure_ok) {
        draw_pure_view(c, r, w, s, alpha);
        return;
    }

    ui::sdf::button(c, w.monsters,  tr("怪物",   "Monsters"), mode == 0, alpha, 13.f);
    ui::sdf::button(c, w.drops,     tr("掉落",   "Drops"),    mode == 1, alpha, 13.f);
    ui::sdf::button(c, w.gathering, tr("采集",   "Gather"),   mode == 2, alpha, 13.f);
    ui::sdf::button(c, w.drivers,   tr("御刃者", "Drivers"),  mode == 3, alpha, 13.f);
    ui::sdf::button(c, w.blades,    tr("异刃",   "Blades"),   mode == 4, alpha, 13.f);
    ui::sdf::button(c, w.weapons,   tr("武器",   "Weapons"),  mode == 5, alpha, 13.f);

    if (mode == 2 && field.torna()) {
        ui::sdf::box(c, w.body, false, alpha);
        ui::sdf::label(c, r.x + 32 * s, w.body.y + 56 * s, 20, kWhite,
                       tr("采集物图鉴目前支持本篇地图。", "Collectibles are available on main story maps."),
                       r.w - 64 * s);
        return;
    }
    if (mode == 2) {
        ui::sdf::label(c, r.x + 480 * s, r.y + 7 * s, 14, kDim,
                       tr("当前地图  /  选择物品后切换采集点", "Local area  /  Pick an item, then choose a spot."),
                       r.w - 488 * s);
        gathering.draw(c, w.body, alpha);
        return;
    }

    if (mode >= 3) {
        draw_showcase(c, r, w, l, s, alpha);
        return;
    }

    // Scope buttons + Free View toggle + optional Clear Pin (shared by Mode 0 Monsters and Mode 1 Drop Lookup)
    ui::sdf::button(c, w.scope[0], tr("当前区域", "Nearby"), scope == 0, alpha, 13.f);
    ui::sdf::button(c, w.scope[1], tr("本篇全览", "Main"),   scope == 1, alpha, 13.f);
    ui::sdf::button(c, w.scope[2], tr("伊拉全览", "Torna"),  scope == 2, alpha, 13.f);
    draw_free_view_toggle(c, w, s, alpha);
    if (!tracking.empty())
        ui::sdf::button(c, w.clear, tr("取消追踪", "Clear pin"), false, alpha, 12.5f);

    if (!loaded) {
        ui::sdf::box(c, w.body, false, alpha);
        std::string title, hint;
        if (failed) {
            title = tr("未能读取怪物图鉴数据", "Codex data unavailable");
            hint = tr("请检查本机游戏资源，重新打开图鉴。", "Check local game files and reopen the codex.");
        } else {
            title = tr("正在整理世界图鉴（冠名 / 普通怪 / 掉落表）…", "Loading World Codex (Monsters & Drops)…");
            hint = tr("可先浏览采集物或异刃展柜。", "You can browse collectibles or Blade Studio while this loads.");
        }
        ui::sdf::label(c, r.x + 32 * s, w.body.y + 56 * s, 23, kGold, title, r.w - 64 * s);
        ui::sdf::label(c, r.x + 32 * s, w.body.y + 108 * s, 16, kWhite, hint, r.w - 64 * s);
        return;
    }

    if (mode == 1) {
        draw_drops(c, w, l, s, alpha);
        return;
    }

    draw_monsters(c, w, l, s, alpha);
}

namespace {
template <class P> void bind_panel(ui::HubModuleDesc d, std::shared_ptr<P> p) {
    d.on_open = [p] { p->opened(true); };
    d.on_close = [p] { p->opened(false); };
    d.on_tick = [p](float dt, bool) { p->tick(dt); };
    d.on_input = [p](const Event &e, Rect r, float s) { return p->input(e, r, s); };
    d.on_draw = [p](const Canvas &c, Rect r, float a) {
        std::lock_guard guard(p->mu);
        p->draw(c, r, a);
    };
    ui::register_hub_module(std::move(d));
}
}  // namespace

}  // namespace xc2::guide::detail

namespace xc2::guide {

void init() {
    ui::HubModuleDesc d{};
    d.id = "battle_lessons";
    d.title = "战斗教学";
    d.subtitle = "本篇 · 战斗教学回顾";
    d.footer_hint = "[↑↓] 课程   [←→] 翻页   [A/Enter] 查看   [B/Esc] 收起   [滚轮] 浏览";
    d.title_en = "Battle lessons";
    d.subtitle_en = "Main story · Battle lessons";
    d.footer_en = "[↑↓] Lesson   [←→] Page   [A/Enter] Read   [B/Esc] Hide   [Wheel] Browse";
    d.order = 20;
    detail::bind_panel(d, std::make_shared<detail::FieldGuidePanel>(false));

    d.id = "world_codex";
    d.title = "世界图鉴";
    d.subtitle = "怪物、掉落、采集与御刃者 / 异刃 / 武器全展柜";
    d.footer_hint = "[-/L] 分类  [左键/右摇杆] 旋转  [右中键/L3+左摇杆] 平移  [滚轮/ZL·ZR] 缩放  [R/RS] 复位  [V] 语音  [H/L3] 纯享";
    d.title_en = "World Codex";
    d.subtitle_en = "Monsters, Drops, Gather & Drivers / Blades / Weapons";
    d.footer_en =
        "[-/L] Mode  [LMB/R-Stick] Orbit  [RMB/L3+L-Stick] Pan  [Wheel/ZL·ZR] Zoom  [R/RS] Reset  [V] Voice  [H/L3] Pure";
    d.order = 30;
    detail::bind_panel(d, std::make_shared<detail::WorldPanel>());
}

}  // namespace xc2::guide
