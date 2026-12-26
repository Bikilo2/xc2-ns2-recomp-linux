// SPDX-License-Identifier: GPL-3.0-or-later
// Internal shared types and declarations for the split F2 Field Guide & World Codex units.
#pragma once

#include "ui/xc2_codex_progress.h"
#include "ui/xc2_codex_tracker.h"
#include "ui/xc2_fitting.h"
#include "ui/xc2_guide_data.h"
#include "ui/xc2_hub_language.h"
#include "ui/xc2_quick_hub.h"
#include "ui/xc2_sdf_widgets.h"
#include "ui/xc2_world_codex.h"
#include "saves/xc2_save_slots.h"
#include "studio/xc2_model_studio.h"
#include "voice/xc2_voice_curation.h"
#include "voice/xc2_voice_overlay.h"
#include "voice/xc2_voice_player.h"
#include "xc2_wardrobe.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace xc2::guide::detail {

using Rect = nxrt::gfx::RectF;
using Canvas = nxrt::gfx::CanvasBuildCtx;
using Event = ui::HubInputEvent;
using ui::tr;
using world::Target;

inline constexpr uint32_t kGold  = ui::sdf::kGold;
inline constexpr uint32_t kCyan  = ui::sdf::kCyan;
inline constexpr uint32_t kWhite = ui::sdf::kWhite;
inline constexpr uint32_t kDim   = ui::sdf::kDim;
inline constexpr uint32_t kAmber = ui::sdf::kAmber;
inline constexpr uint32_t kMint  = ui::sdf::kMint;
inline constexpr uint32_t kCoral = ui::sdf::kCoral;

inline float distance(Point a, Point b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}

inline studio::VoiceMood to_studio_mood(voice::VoiceMood m) {
    switch (m) {
    case voice::VoiceMood::Warm:   return studio::VoiceMood::Warm;
    case voice::VoiceMood::Fierce: return studio::VoiceMood::Fierce;
    case voice::VoiceMood::Shout:  return studio::VoiceMood::Shout;
    case voice::VoiceMood::Wince:  return studio::VoiceMood::Wince;
    case voice::VoiceMood::Neutral:
    default:                       return studio::VoiceMood::None;
    }
}

std::string language();

// Formatting / metadata helpers (xc2_guide.cpp)
uint32_t element_color(uint8_t atr);
const char *element_name(uint8_t atr, bool en);
uint8_t element_weakness(uint8_t atr);
const char *item_kind_label(world::ItemKind k, bool en);
std::string format_combo_bits(uint16_t mask, bool en);
std::string format_prob(uint16_t permille);
const char *role_name(uint8_t role, bool en);
uint32_t role_color(uint8_t role);
const char *blade_group_name(world::BladeGroup g, bool en);

// 3D studio model request builders (xc2_guide_showcase.cpp)
studio::ModelRequest build_driver_request(const world::DriverEntry &d, int outfit_idx,
                                          studio::WeaponStance stance);
studio::ModelRequest build_blade_request(const world::BladeEntry &b, int outfit_idx,
                                         studio::WeaponStance stance);
studio::ModelRequest build_weapon_request(const world::WeaponEntry &we);

struct Layout {
    Rect list, detail, prev, next, action, clear;
    float pitch;
    int visible;

    Layout(Rect r, float s) {
        float w = r.w * .345f, x = r.x + w + 16 * s, dw = r.w - w - 16 * s, y = r.y + r.h - 46 * s;
        list = {r.x, r.y + 42 * s, w, r.h - 42 * s};
        detail = {x, r.y, dw, r.h};
        pitch = 40 * s;
        visible = std::max(1, static_cast<int>(list.h / pitch));
        prev = {x + 18 * s, y, 74 * s, 32 * s};
        next = {x + 100 * s, y, 74 * s, 32 * s};
        action = {x + dw - 188 * s, y, 170 * s, 32 * s};
        clear = {x + dw - 155 * s, r.y + 14 * s, 137 * s, 31 * s};
    }

    Rect row(int index) const { return {list.x, list.y + pitch * index, list.w, pitch * .9f}; }
};

// Battle Lessons & Gathering Spots panel (implemented in xc2_guide_field.cpp).
struct FieldGuidePanel {
    explicit FieldGuidePanel(bool collect) : collection(collect) {}

    const bool collection;
    std::mutex mu;
    uint64_t visit = 0;
    bool active = false, reveal = false, ready = false, resort = false;
    std::string key, pending, map_name, res, tracking;
    uint32_t map = 0;
    Point player{};
    bool located = false;
    using Editions = std::map<std::string, Book>;
    std::future<Editions> job;
    Editions editions;
    std::string edition;
    Book book;
    int selected = 0, page = 0;

    int count() const { return static_cast<int>(collection ? book.items.size() : book.lessons.size()); }
    int pages() const {
        return static_cast<int>(collection ? book.items[selected].spots.size()
                                           : book.lessons[selected].pages.size());
    }
    int first(const Layout &l) const {
        return std::clamp(selected - l.visible / 2, 0, std::max(0, count() - l.visible));
    }

    void opened(bool value);
    void tick(float dt_sec = 0.f);
    bool input(const Event &e, Rect r, float s);
    void draw(const Canvas &c, Rect r, float alpha) const;
};

struct WorldLayout {
    Rect monsters, drops, gathering, drivers, blades, weapons, body, clear, free_view_btn;
    std::array<Rect, 3> scope;
    std::array<Rect, 3> roster;     // All / Unique / Normal (or All / Main / Torna)
    std::array<Rect, 4> role_btns;  // Blades: All / ATK / TNK / HLR; Weapons: Type / Blade / Sign / Chip
    Rect cat_prev, cat_box, cat_next;
    Rect monster_prog_bar, mon_list, monster_list, drop_list;
    Rect locked_free_btn;
    std::array<Rect, 3> subtab;     // Nav / Stats / Drops
    std::array<Rect, 2> target;     // Unique: Natural / Grave
    Rect site_prev, site_next;
    Rect view;
    Rect btn_full, btn_head, btn_reset, btn_pure;
    std::array<Rect, 3> btn_cam_mode;  // Studio / Confront / Resonance
    Rect btn_root_lock, btn_theme, btn_expr, btn_voice;
    Rect fitting_btn, fitting_box;
    Rect voice_drawer, voice_lang_jp, voice_lang_en, voice_pose_sync;
    Rect voice_vol_down, voice_vol_up, voice_stop, voice_close;
    std::array<Rect, 4> voice_tab;
    Rect voice_list, voice_sub_bar, voice_sub_stop;
    float voice_row_pitch = 48.f;
    int voice_visible = 5;
    std::array<Rect, 3> stance_btns;  // Drawn / Sheathed / Unarmed
    Rect outfit_prev, outfit_box, outfit_next;
    Rect anim_bar, anim_play, anim_step_b, anim_step_f, anim_prev, anim_clip, anim_next;
    std::array<Rect, 5> anim_cat;
    Rect drop_inspect, drop_pin;
    float monster_pitch = 52.f;
    int mon_visible = 7;
    int monster_visible = 8;
    float drop_row_pitch = 44.f;
    int drop_visible = 9;
    float source_pitch = 48.f;
    int source_visible = 7;
    float s_cached = 1.f;

    Rect fit_cell(int row, int col = 0, int cols = 1) const {
        const float pitch = fitting_box.h / 10.f;
        const float width = (fitting_box.w - 12 * s_cached) / cols;
        return {fitting_box.x + 6 * s_cached + col * width, fitting_box.y + row * pitch + 2 * s_cached,
                width - 3 * s_cached, pitch - 4 * s_cached};
    }

    WorldLayout(Rect r, float s) {
        auto tab = [&](float x, float w) { return Rect{r.x + x * s, r.y, w * s, 34 * s}; };
        monsters  = tab(0,   72);
        drops     = tab(77,  70);
        gathering = tab(152, 64);
        drivers   = tab(221, 78);
        blades    = tab(304, 68);
        weapons   = tab(377, 68);
        scope = {tab(454, 84), tab(543, 84), tab(632, 84)};
        free_view_btn = {r.x + r.w - 158 * s, r.y, 158 * s, 34 * s};
        clear = {free_view_btn.x - 114 * s, r.y, 108 * s, 34 * s};

        body = {r.x, r.y + 44 * s, r.w, r.h - 44 * s};
        Layout l(body, s);

        const float lw = l.list.w;
        const float rw0 = (lw - 10 * s) / 3.f;
        for (int i = 0; i < 3; ++i)
            roster[i] = {l.list.x + i * (rw0 + 5 * s), body.y, rw0, 27 * s};
        const float rw4 = (lw - 12 * s) / 4.f;
        for (int i = 0; i < 4; ++i)
            role_btns[i] = {l.list.x + i * (rw4 + 4 * s), body.y, rw4, 27 * s};

        const float cy = body.y + 32 * s;
        cat_prev = {l.list.x, cy, 30 * s, 27 * s};
        cat_next = {l.list.x + lw - 30 * s, cy, 30 * s, 27 * s};
        cat_box  = {l.list.x + 34 * s, cy, lw - 68 * s, 27 * s};

        monster_prog_bar = {l.list.x, body.y + 63 * s, lw, 20 * s};
        mon_list = {l.list.x, body.y + 87 * s, lw, std::max(52 * s, body.h - 87 * s)};
        monster_list = {l.list.x, body.y + 65 * s, lw, body.h - 65 * s};
        monster_pitch = 52 * s;
        mon_visible = std::max(1, static_cast<int>(mon_list.h / monster_pitch));
        monster_visible = std::max(1, static_cast<int>(monster_list.h / monster_pitch));

        const float lbw = std::min(256 * s, l.detail.w - 48 * s);
        locked_free_btn = {l.detail.x + (l.detail.w - lbw) * 0.5f,
                           l.detail.y + l.detail.h * 0.5f + 56 * s, lbw, 38 * s};

        drop_list = {l.list.x, body.y + 65 * s, lw, body.h - 65 * s};
        drop_row_pitch = 44 * s;
        drop_visible = std::max(1, static_cast<int>(drop_list.h / drop_row_pitch));

        view = {l.detail.x + 6 * s, l.detail.y + 6 * s, l.detail.w - 12 * s, std::min(284 * s, l.detail.h * 0.56f)};
        layout_view_controls(view, s);

        const float sy = l.detail.y + l.detail.h - 34 * s;
        const float sbw = 92 * s;
        for (int i = 0; i < 3; ++i)
            stance_btns[i] = {l.detail.x + 10 * s + i * (sbw + 5 * s), sy, sbw, 28 * s};
        const float ox = stance_btns[2].x + stance_btns[2].w + 10 * s;
        const float ow = std::max(120 * s, (l.detail.x + l.detail.w - 10 * s) - ox);
        outfit_prev = {ox, sy, 26 * s, 28 * s};
        outfit_next = {ox + ow - 26 * s, sy, 26 * s, 28 * s};
        outfit_box  = {ox + 29 * s, sy, std::max(40 * s, ow - 58 * s), 28 * s};

        const float sub_y = view.y + view.h + 6 * s;
        const float sw = (l.detail.w - 24 * s) / 3.f;
        for (int i = 0; i < 3; ++i)
            subtab[i] = {l.detail.x + 6 * s + i * (sw + 6 * s), sub_y, sw, 26 * s};

        const float info_y = sub_y + 32 * s;
        const float tw = (l.detail.w - 20 * s) / 2.f;
        for (int i = 0; i < 2; ++i)
            target[i] = {l.detail.x + 6 * s + i * (tw + 8 * s), info_y, tw, 26 * s};
        site_prev = {l.detail.x + 6 * s, info_y, 92 * s, 26 * s};
        site_next = {l.detail.x + l.detail.w - 98 * s, info_y, 92 * s, 26 * s};

        source_pitch = 48 * s;
        source_visible = std::max(1, static_cast<int>((l.detail.h - 118 * s) / source_pitch));
        const float act_y = l.detail.y + l.detail.h - 42 * s;
        drop_inspect = {l.detail.x + 16 * s, act_y, 176 * s, 32 * s};
        drop_pin     = {l.detail.x + l.detail.w - 192 * s, act_y, 176 * s, 32 * s};
    }

    void layout_view_controls(Rect vr, float s) {
        const float bw = 58 * s, pw = 66 * s, bh = 24 * s, by = vr.y + 8 * s;
        btn_pure  = {vr.x + vr.w - pw - 8 * s, by, pw, bh};
        btn_reset = {btn_pure.x - bw - 4 * s, by, bw, bh};
        btn_head  = {btn_reset.x - bw - 4 * s, by, bw, bh};
        btn_full  = {btn_head.x - bw - 4 * s, by, bw, bh};

        const float bh2 = 22 * s, by2 = by + bh + 4 * s;
        const float tw = 74 * s, rw = 52 * s, mw = 46 * s, ew = 70 * s;
        btn_theme       = {vr.x + vr.w - tw - 8 * s, by2, tw, bh2};
        btn_root_lock   = {btn_theme.x - rw - 4 * s, by2, rw, bh2};
        btn_cam_mode[2] = {btn_root_lock.x - mw - 4 * s, by2, mw, bh2};
        btn_cam_mode[1] = {btn_cam_mode[2].x - mw - 3 * s, by2, mw, bh2};
        btn_cam_mode[0] = {btn_cam_mode[1].x - mw - 3 * s, by2, mw, bh2};
        btn_expr        = {btn_cam_mode[0].x - ew - 4 * s, by2, ew, bh2};
        btn_voice       = {btn_expr.x - 66 * s - 4 * s, by2, 66 * s, bh2};
        layout_anim_bar(vr, s);
        fitting_btn = {btn_full.x - 86 * s, by, 82 * s, bh};
        const float fw = std::min(318 * s, vr.w * 0.48f);
        const float fy = by2 + bh2 + 5 * s;
        fitting_box = {vr.x + vr.w - fw - 8 * s, fy, fw, std::min(314 * s, anim_bar.y - fy - 4 * s)};
    }

    void layout_voice_overlay(Rect vr, float s, bool has_facial, bool voice_playing, bool no_sub_banner = false) {
        const float vw = 66 * s, bh2 = 22 * s;
        const float anchor_x = has_facial ? btn_expr.x : btn_cam_mode[0].x;
        btn_voice = {anchor_x - vw - 4 * s, btn_theme.y, vw, bh2};

        const float sub_h = 48 * s;
        voice_sub_bar = {vr.x + 10 * s, anim_bar.y - sub_h - 6 * s, vr.w - 20 * s, sub_h};
        voice_sub_stop = {voice_sub_bar.x + voice_sub_bar.w - 30 * s, voice_sub_bar.y + 4 * s, 24 * s, 18 * s};

        const float dw = std::clamp(vr.w * 0.41f, 276 * s, 360 * s);
        const float dx = vr.x + vr.w - dw - 8 * s;
        const float dy = btn_theme.y + btn_theme.h + 6 * s;
        const float bot = (voice_playing ? voice_sub_bar.y : anim_bar.y) - 6 * s;
        const float dh = std::max(120 * s, bot - dy);
        voice_drawer = {dx, dy, dw, dh};

        const float pad = 7 * s;
        const float r1y = dy + 6 * s;
        const float r1h = 22 * s;
        float tx = dx + pad;
        auto take_top = [&](float w) {
            Rect rr{tx, r1y, w * s, r1h};
            tx += (w + 3.f) * s;
            return rr;
        };
        voice_lang_jp   = take_top(38);
        voice_lang_en   = take_top(38);
        voice_pose_sync = take_top(66);
        voice_close     = {dx + dw - pad - 22 * s, r1y, 22 * s, r1h};
        voice_stop      = {voice_close.x - 26 * s - 3 * s, r1y, 26 * s, r1h};
        voice_vol_up    = {voice_stop.x - 20 * s - 3 * s, r1y, 20 * s, r1h};
        voice_vol_down  = {voice_vol_up.x - 20 * s - 2 * s, r1y, 20 * s, r1h};

        const float r2y = r1y + r1h + 5 * s;
        const float r2h = 21 * s;
        const float tw4 = (dw - 2 * pad - 9 * s) / 4.f;
        for (int i = 0; i < 4; ++i) {
            voice_tab[i] = {dx + pad + i * (tw4 + 3 * s), r2y, tw4, r2h};
        }

        const float banner_h = no_sub_banner ? 18 * s : 0.f;
        const float ly = r2y + r2h + 6 * s + banner_h;
        voice_list = {dx + pad, ly, dw - 2 * pad, std::max(44 * s, dy + dh - ly - 6 * s)};
        voice_row_pitch = 44 * s;
        voice_visible = std::max(1, static_cast<int>(voice_list.h / voice_row_pitch));
    }

    Rect voice_row(int j) const {
        return {voice_list.x, voice_list.y + voice_row_pitch * j, voice_list.w - 6 * s_cached,
                voice_row_pitch - 4 * s_cached};
    }

    void layout_anim_bar(Rect vr, float s) {
        s_cached = s;
        const float ah = 24 * s;
        const float ay = vr.y + vr.h - ah - 7 * s;
        anim_bar = {vr.x + 8 * s, ay, vr.w - 16 * s, ah};
        float x = anim_bar.x + 4 * s;
        auto take = [&](float w) {
            Rect r{x, ay + 1 * s, w * s, ah - 2 * s};
            x += (w + 3.f) * s;
            return r;
        };
        anim_play   = take(30);
        anim_step_b = take(32);
        anim_step_f = take(32);
        anim_prev   = take(22);
        anim_clip   = take(std::min(190.f, std::max(122.f, (vr.w / s) * 0.24f)));
        anim_next   = take(22);
        const float rem = std::max(145.f * s, (anim_bar.x + anim_bar.w - 4 * s) - x);
        const float cw = (rem - 12 * s) / 5.f;
        for (int i = 0; i < 5; ++i) {
            anim_cat[i] = {x + i * (cw + 3 * s), ay + 1 * s, cw, ah - 2 * s};
        }
    }

    Rect mon_row(int index) const {
        return {mon_list.x, mon_list.y + monster_pitch * index, mon_list.w, monster_pitch * 0.90f};
    }
    Rect monster_row(int index) const {
        return {monster_list.x, monster_list.y + monster_pitch * index, monster_list.w, monster_pitch * 0.90f};
    }
    Rect drop_item_row(int index) const {
        return {drop_list.x, drop_list.y + drop_row_pitch * index, drop_list.w, drop_row_pitch * 0.88f};
    }
    Rect drop_source_row(const Layout &l, int index, float s) const {
        return {l.detail.x + 16 * s, l.detail.y + 62 * s + source_pitch * index, l.detail.w - 32 * s,
                source_pitch * 0.88f};
    }
    Rect monster_drop_row(const Layout &l, int index, float s) const {
        const float y0 = subtab[0].y + 32 * s;
        return {l.detail.x + 6 * s, y0 + 26 * s * index, l.detail.w - 12 * s, 23 * s};
    }
    Rect showcase_view(const Layout &l, float s) const {
        return {l.detail.x + 6 * s, l.detail.y + 6 * s, l.detail.w - 12 * s, l.detail.h - 102 * s};
    }
};

struct WorldPanel {
    static constexpr const char *letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

    std::mutex mu;
    FieldGuidePanel gathering{true};
    bool active = false, loaded = false, failed = false, located = false;
    int mode = 0;          // 0=Monsters, 1=Drops, 2=Gather, 3=Drivers, 4=Blades, 5=Weapons
    int roster_filter = 0; // 0 = All, 1 = Unique, 2 = Normal
    int cat_filter = -1;   // -1 = All 9 categories, 0..8 = menu_enemy_category
    int detail_tab = 0;    // 0 = Nav, 1 = Stats, 2 = Drops
    int monster_drop_sel = 0;
    int site_idx = 0;      // active spawn site index for Normal monsters (into ordered_sites)
    std::vector<size_t> ordered_sites;

    // Reverse Drop Lookup state (mode == 1)
    int drop_kind_filter = -1; // -1 = All, 0..5 = ItemKind
    std::vector<size_t> visible_drops;
    int drop_selected = 0;
    std::vector<size_t> visible_sources; // indices into index.drops[...].sources
    int source_selected = 0;

    // Showcase state (mode == 3 Drivers, 4 Blades, 5 Weapons)
    int driver_scope = 0;    // 0=All, 1=Main, 2=Torna
    std::vector<size_t> visible_drivers;
    int driver_selected = 0;
    int driver_outfit = 0;
    studio::WeaponStance driver_stance = studio::WeaponStance::Drawn;

    int blade_role_filter = 0;   // 0=All, 1=ATK(2), 2=TNK(1), 3=HLR(3)
    int blade_group_filter = -1; // -1=All, 0..5=BladeGroup
    std::vector<size_t> visible_blades;
    int blade_selected = 0;
    int blade_outfit = 0;
    studio::WeaponStance blade_stance = studio::WeaponStance::Drawn;

    int weapon_browse_mode = 0;  // 0=By Weapon Type, 1=By Owner Blade
    int weapon_kind_filter = 0;  // 0=All, 1=Exclusive, 2=Core Chip
    int weapon_type_filter = -1; // -1=All, 0..N-1 index into index.showcase.weapon_types
    int weapon_owner_filter = -1;// -1=All, 0..M-1 index into index.showcase.weapon_owners
    std::vector<size_t> visible_weapons;
    int weapon_selected = 0;

    bool pure_view = false;
    bool free_view = false;
    bool free_view_loaded = false;

    // Voice Studio & Quick Fitting state (Drivers / Blades)
    bool voice_drawer_open = false;
    bool fit_open = false, mods_added = false, editing_name = false;
    int fit_slot = 0, fit_weapon = -1, fit_focus = 0, pending = -1, letter = 0;
    std::string edit_name, fit_key, fit_notice;
    std::vector<wardrobe::ModLook> mod_looks;
    bool fit_game = true, outfit_changed = false, weapon_changed = false;
    int old_outfit = 0;
    studio::WeaponStance old_stance{};
    bool voice_pose_sync = true;
    voice::VoiceFilter voice_filter = voice::VoiceFilter::Featured;
    int voice_scroll = 0;
    uint16_t voice_cached_speaker = 0;
    bool voice_cached_en = false;
    std::array<std::string, 3> voice_cached_menu{};
    voice::CuratedSpeakerVoices cur_voices{};
    voice::player::PlayStatus voice_st{};

    codex::LiveProgressSnapshot live_prog{};
    codex::SidecarProgress sidecar_prog{};
    uint64_t live_prog_rev = ~0ull;
    uint64_t sidecar_rev = ~0ull;

    bool dragging = false;
    bool panning = false;
    float drag_x = 0.f, drag_y = 0.f;
    float pan_x = 0.f, pan_y = 0.f;
    float last_view_click_sec = -10.f;

    uint32_t map = 0;
    Point player{};
    int scope = 0, selected = 0;
    Target target = Target::Spawn;
    saves::CodexField field{};
    int segment = 0;  // 0 = automatic, 1..N = manual segment midpoint.
    struct Patrol {
        Point origin{};
        uint64_t ticket{};
        std::vector<world::RoutePick> choices;
        bool pending{}, connected{};
        std::optional<world::RoutePick> pick;
    } patrol;

    std::future<world::Index> job;
    world::Index index;
    std::vector<size_t> visible;
    std::string tracking;

    // Inline accessors
    int count() const { return static_cast<int>(visible.size()); }
    const world::Entry &entry(int i) const { return index.entries[visible[i]]; }
    int first(int vis) const {
        return std::clamp(selected - vis / 2, 0, std::max(0, count() - vis));
    }
    int drop_first(int vis) const {
        return std::clamp(drop_selected - vis / 2, 0, std::max(0, static_cast<int>(visible_drops.size()) - vis));
    }
    int source_first(int vis) const {
        return std::clamp(source_selected - vis / 2, 0, std::max(0, static_cast<int>(visible_sources.size()) - vis));
    }
    int list_first(int sel, int total, int vis) const {
        return std::clamp(sel - vis / 2, 0, std::max(0, total - vis));
    }
    bool local(const world::Entry &e) const { return map && e.map == map && e.torna == field.torna(); }

    const world::BladeEntry &fit_blade() const { return index.showcase.blades[visible_blades[blade_selected]]; }
    const world::DriverEntry &fit_driver() const { return index.showcase.drivers[visible_drivers[driver_selected]]; }
    const std::vector<world::OutfitVariant> &fit_looks() const {
        return mode == 3 ? fit_driver().outfits : fit_blade().outfits;
    }
    int fit_index() const { return mode == 3 ? driver_outfit : blade_outfit; }

    // Hub orchestrator, progress & unlock evaluation (xc2_guide.cpp)
    void load_free_view_cfg();
    void set_free_view(bool enabled, bool notify = true);
    void refresh_progress(bool force = false);
    codex::UnlockResult driver_unlock(const world::DriverEntry &d) const;
    codex::UnlockResult driver_outfit_unlock(const world::DriverEntry &d, int oi) const;
    codex::UnlockResult blade_unlock(const world::BladeEntry &b) const;
    codex::UnlockResult blade_outfit_unlock(const world::BladeEntry &b, int oi) const;
    codex::UnlockResult weapon_unlock(const world::WeaponEntry &we) const;
    codex::UnlockResult monster_unlock(const world::Entry &e) const;
    uint32_t monster_kills(const world::Entry &e) const;
    bool monster_seen(const world::Entry &e) const;
    uint32_t monster_best_time(const world::Entry &e) const;
    bool selected_entry_unlocked() const;
    void sync_studio_selection();
    void opened(bool value);
    void tick(float dt_sec);
    bool input(const Event &e, Rect r, float s);
    void draw(const Canvas &c, Rect r, float alpha) const;

    // Monster Codex, Drop Reverse Lookup & Navigation (xc2_guide_monsters.cpp)
    void rebuild_ordered_sites();
    const world::Site *active_site() const;
    size_t active_site_raw_index() const;
    const std::vector<Point> &active_route() const;
    void choose(int i);
    void update_patrol();
    std::optional<world::RoutePick> route_pick() const;
    std::optional<Point> current() const;
    const world::Landmark *nearby(const world::Entry &e, std::optional<Point> pos,
                                  const std::vector<Point> *route_override = nullptr) const;
    bool entry_visible_in_scope(const world::Entry &e) const;
    void filter_drops(uint32_t prefer_item_id = 0);
    void rebuild_drop_sources();
    void filter(int next, uint32_t prefer_config = 0);
    void jump_to_drop_item(uint32_t item_id);
    void jump_to_monster_entry(size_t entry_idx);
    void pin_direct_entry(const world::Entry &e);
    void pin();
    void tick_monsters_and_drops();
    bool input_monsters_and_drops(const Event &e, const WorldLayout &w, const Layout &l, float s);
    void draw_drops(const Canvas &c, const WorldLayout &w, const Layout &l, float s, float alpha) const;
    void draw_monsters(const Canvas &c, const WorldLayout &w, const Layout &l, float s, float alpha) const;

    // Drivers, Blades & Weapons Showcase (xc2_guide_showcase.cpp)
    void clamp_driver_outfit_unlocked();
    void clamp_blade_outfit_unlocked();
    int count_unlocked_driver_outfits(const world::DriverEntry &d) const;
    int count_unlocked_blade_outfits(const world::BladeEntry &b) const;
    bool step_driver_outfit(const world::DriverEntry &d, int dir);
    bool step_blade_outfit(const world::BladeEntry &b, int dir);
    void filter_drivers();
    void filter_blades();
    void filter_weapons();
    const world::WeaponOwnerRef *resolve_weapon_jump_owner(const world::WeaponEntry &we) const;
    void jump_to_owner_showcase(const world::WeaponOwnerRef &owner);
    void tick_showcase_portraits();
    void input_showcase(const Event &e, const WorldLayout &w, const Layout &l, float s);
    void draw_showcase(const Canvas &c, Rect r, const WorldLayout &w, const Layout &l, float s, float alpha) const;

    // Shared 3D Studio Viewport, Voice Studio & Quick Fitting (xc2_guide_viewport.cpp)
    void stop_voice_playback();
    bool current_character_voice_meta(uint16_t &out_sp, std::array<std::string, 3> &out_menu,
                                      std::string &out_name, uint32_t &out_color) const;
    const voice::VoiceDatabase &active_voice_db(bool en) const;
    void sync_voice_for_current();
    bool voice_available_for_current() const;
    void play_voice_line(const voice::CuratedVoiceLine &line);
    bool weapon_capable() const;
    std::string row_key(wardrobe::Kind kind, uint32_t id) const;
    void add_mod_looks();
    fitting::Options fit_options(bool natural = false) const;
    int find_weapon(fitting::wt::TransmogSlot slot) const;
    bool valid_team(const codex::TeamLook &look) const;
    codex::TeamLook capture_team() const;
    bool save_book(const codex::LookBook &book);
    void preview_team(const codex::TeamLook &look, bool from_slot = false);
    void close_fit();
    void open_fit();
    void step_fit(int dir);
    void step_weapon(int dir);
    void write_fit(bool team);
    Rect fit_button(const WorldLayout &w, int id) const;
    void fit_action(int id, int dir);
    bool fit_input(const Event &e, const WorldLayout &w);
    bool input_studio_viewport(const Event &e, Rect r, WorldLayout &w, const Layout &l, float s, bool studio_visible);
    void draw_studio_viewport(const Canvas &c, Rect vr, WorldLayout w, float s, float alpha,
                              const std::string &header_top, const std::string &header_title) const;
    void draw_pure_view(const Canvas &c, Rect r, const WorldLayout &w, float s, float alpha) const;
    void draw_portrait_badge(const Canvas &c, Rect cell, studio::PortraitTex tex, float s, float alpha,
                             bool is_unique = false) const;
    void draw_locked_badge(const Canvas &c, Rect cell, float s, float alpha) const;
    void draw_locked_detail(const Canvas &c, const Layout &l, const WorldLayout &w, float s, float alpha,
                            const codex::UnlockResult &ur, const std::string &kind_label) const;
    void draw_free_view_toggle(const Canvas &c, const WorldLayout &w, float s, float alpha) const;
};

}  // namespace xc2::guide::detail
