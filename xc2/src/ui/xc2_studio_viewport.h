// SPDX-License-Identifier: GPL-3.0-or-later
// Shared 3D StudioViewport interaction & rendering controller:
//   - Single active viewport owner handoff across peer Hub modules (World Codex, Fitting Room, future Photo Studio)
//   - Decluttered top-right single-row pills + collapsible [影棚 ▾] settings popover
//   - Shared Voice Studio drawer, RMS lip-sync, and live bilingual floating subtitle bar
//   - Pure View ([H]) + Zero-HUD ([U]) + direct HUD-free 4x MSAA PNG screenshot ([P])
//   - Collapsible .mot animation bar with paused-only frame step (<1f / 1f>) controls
#pragma once

#include "studio/xc2_model_studio.h"
#include "ui/xc2_quick_hub.h"
#include "ui/xc2_studio_viewport_logic.h"
#include "voice/xc2_voice_curation.h"
#include "voice/xc2_voice_overlay.h"
#include "voice/xc2_voice_player.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace xc2::ui {

struct StudioVoiceMeta {
    bool valid = false;
    uint16_t speaker_id = 0;
    std::array<std::string, 3> menu_voices{};
    std::string speaker_name;
    uint32_t speaker_color = 0x67D4E8FFu;
};

struct StudioViewportViewConfig {
    bool is_character = false;      // true for Drivers/Blades (enables Blade .mot cat labels & voice)
    bool allow_quick_fit = false;   // true in World Codex Drivers/Blades; false in Standalone Fitting Room
    bool quick_fit_open = false;    // highlights [试衣] pill when Codex quick-fit drawer is active
    bool can_cycle_stance = false;  // true in Pure View when Up/Down cycles weapon stance
    std::string header_top;
    std::string header_title;
    std::string screenshot_tag;     // ASCII-friendly tag for PNG filename
};

struct StudioViewportInputResult {
    bool consumed = false;
    bool handled_cancel = false;
    bool open_quick_fit = false;    // caller should open/toggle its Quick Fitting drawer
    int cycle_stance_dir = 0;       // -1 / +1 when Pure View Up/Down requests weapon stance cycle
};

class StudioViewportController {
public:
    using Owner = studio_logic::ViewportOwner;
    using Drawer = studio_logic::OverlayDrawer;

    // Acquires exclusive StudioViewport ownership. Resets previous owner's drawers, pure view,
    // dragging/panning, and stops any leftover voice playback.
    void acquire(Owner owner, bool default_anim_bar_expanded);

    // Releases ownership if currently held by `owner`. Stops voice, clears lip-sync,
    // resets pure view/drawers, and deactivates offscreen studio rendering.
    void release(Owner owner);

    bool is_owned_by(Owner owner) const { return session_.is_owned_by(owner); }
    Owner current_owner() const { return session_.owner; }

    bool pure_view() const { return session_.pure_view; }
    bool pure_hud_hidden() const { return session_.pure_hud_hidden; }
    bool anim_bar_expanded() const { return session_.anim_bar_expanded; }
    Drawer active_drawer() const { return session_.drawer; }

    void set_pure_view(bool enabled);
    void set_anim_bar_expanded(bool expanded) { session_.anim_bar_expanded = expanded; }
    void close_drawers() { session_.close_drawers(); }
    void open_drawer(Drawer d);
    void toggle_drawer(Drawer d);
    void open_quick_fit_drawer();
    void close_quick_fit_drawer();

    void reset_pointer_drag() { dragging_ = false; panning_ = false; }

    // Synchronizes curated voice lines & live bilingual subtitle text for the active character.
    void sync_voice(const StudioVoiceMeta& meta, bool owner_active);
    void stop_voice();
    bool voice_available() const;

    // Advances voice playback, lip-sync, studio animation, portrait uploads, and screenshot toasts.
    void tick(Owner owner, float dt_sec, const StudioVoiceMeta& current_voice_meta);

    // Requests a HUD-free PNG capture of the current StudioViewport render target.
    bool trigger_screenshot(const std::string& tag);

    // Processes mouse/keyboard/gamepad input for the studio viewport, top-right controls,
    // collapsible [影棚 ▾] popover, Voice Studio drawer, .mot bar, and Pure View / Zero-HUD.
    StudioViewportInputResult handle_input(Owner owner, const HubInputEvent& e,
                                           nxrt::gfx::RectF view_rect, float s,
                                           bool studio_visible, const StudioViewportViewConfig& cfg);

    // Pure read-only rendering inside `view_rect`. Never mutates state or touches disk.
    void draw(const nxrt::gfx::CanvasBuildCtx& c, nxrt::gfx::RectF view_rect, float s, float alpha,
              const StudioViewportViewConfig& cfg) const;

    // Computes where the Codex Quick Fitting drawer and its toggle button sit inside `view_rect`.
    nxrt::gfx::RectF quick_fit_drawer_rect(nxrt::gfx::RectF view_rect, float s) const;
    nxrt::gfx::RectF quick_fit_button_rect(nxrt::gfx::RectF view_rect, float s) const;

private:
    struct ControlRects {
        // Decluttered top-right single row (normal mode)
        nxrt::gfx::RectF btn_pure{};
        nxrt::gfx::RectF btn_studio{};
        nxrt::gfx::RectF btn_framing{};   // merged Full/Head toggle
        nxrt::gfx::RectF btn_voice{};
        nxrt::gfx::RectF btn_fit{};
        // Pure-view minimal top-right controls
        nxrt::gfx::RectF btn_pure_hud{};  // [净屏 U]
        nxrt::gfx::RectF btn_pure_shot{}; // [截屏 P]
        // Collapsible [影棚 ▾] popover
        nxrt::gfx::RectF studio_pop{};
        nxrt::gfx::RectF pop_full{}, pop_head{}, pop_reset{};
        std::array<nxrt::gfx::RectF, 3> pop_cam_mode{};
        nxrt::gfx::RectF pop_root_lock{}, pop_anim_toggle{};
        nxrt::gfx::RectF pop_expr{};
        nxrt::gfx::RectF pop_theme{};
        nxrt::gfx::RectF pop_shot{};
        nxrt::gfx::RectF pop_path_hint{};
        // Collapsible .mot animation bar
        nxrt::gfx::RectF anim_expand_pill{};
        nxrt::gfx::RectF anim_bar{};
        nxrt::gfx::RectF anim_play{}, anim_step_b{}, anim_step_f{};
        nxrt::gfx::RectF anim_prev{}, anim_clip{}, anim_next{};
        std::array<nxrt::gfx::RectF, 5> anim_cat{};
        nxrt::gfx::RectF anim_collapse{};
        // Voice Studio drawer & floating subtitle bar
        nxrt::gfx::RectF voice_drawer{};
        nxrt::gfx::RectF voice_lang_jp{}, voice_lang_en{}, voice_pose_sync{};
        nxrt::gfx::RectF voice_vol_down{}, voice_vol_up{}, voice_stop{}, voice_close{};
        std::array<nxrt::gfx::RectF, 4> voice_tab{};
        nxrt::gfx::RectF voice_list{}, voice_sub_bar{}, voice_sub_stop{};
        float voice_row_pitch = 44.f;
        int voice_visible = 5;
        float s_cached = 1.f;

        nxrt::gfx::RectF voice_row(int j) const {
            return {voice_list.x, voice_list.y + voice_row_pitch * j,
                    voice_list.w - 6.f * s_cached, voice_row_pitch - 4.f * s_cached};
        }
    };

    ControlRects compute_rects(nxrt::gfx::RectF vr, float s, bool has_facial, bool anim_playing,
                               bool voice_avail, bool allow_fit, bool no_sub_banner) const;
    const voice::VoiceDatabase& active_voice_db(bool en) const;
    void play_voice_line(const voice::CuratedVoiceLine& line);

    studio_logic::ViewportSessionState session_{};

    // Pointer interaction state
    bool dragging_ = false;
    bool panning_ = false;
    float drag_x_ = 0.f, drag_y_ = 0.f;
    float pan_x_ = 0.f, pan_y_ = 0.f;
    float last_click_sec_ = -10.f;

    // Voice Studio state
    StudioVoiceMeta voice_meta_{};
    bool voice_pose_sync_ = true;
    voice::VoiceFilter voice_filter_ = voice::VoiceFilter::Featured;
    int voice_scroll_ = 0;
    uint16_t voice_cached_speaker_ = 0;
    bool voice_cached_en_ = false;
    std::array<std::string, 3> voice_cached_menu_{};
    voice::CuratedSpeakerVoices cur_voices_{};
    voice::player::PlayStatus voice_st_{};

    uint32_t shot_seq_ = 0;
};

StudioViewportController& shared_studio_viewport();

}  // namespace xc2::ui
