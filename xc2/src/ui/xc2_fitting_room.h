// SPDX-License-Identifier: GPL-3.0-or-later
// Shared Fitting Room core (try-on draft, preview cancel, 8-slot team presets, natural-only
// wardrobe_unlocks, unified apply via GameActions) shared by World Codex Quick Fitting drawer
// and the peer Standalone Fitting Room Quick Hub module ("wardrobe", order 30).
#pragma once

#include "studio/xc2_model_studio.h"
#include "ui/xc2_codex_shared.h"
#include "ui/xc2_fitting.h"
#include "ui/xc2_quick_hub.h"
#include "ui/xc2_studio_viewport.h"
#include "ui/xc2_studio_viewport_logic.h"

#include <cstdint>
#include <string>

namespace xc2::guide {

struct FittingTarget {
    bool is_driver = false;
    size_t entry_index = 0;  // index into CodexStore::index.showcase.drivers or blades
    bool valid = false;
};

// Single shared try-on & team-preset logic used by BOTH Codex Quick Fitting and Standalone Fitting Room.
struct FittingSession {
    static constexpr const char *kLetters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

    FittingTarget target{};
    ui::studio_logic::FittingDraft draft{};
    studio::WeaponStance stance = studio::WeaponStance::Drawn;
    studio::WeaponStance saved_stance = studio::WeaponStance::Drawn;

    int slot = 0;            // 0..7 team preset slot
    int focus = 0;           // 0..9 keyboard/gamepad focus in quick drawer
    int pending = -1;        // two-step confirm action id
    bool editing_name = false;
    int letter = 0;
    std::string edit_name;
    std::string fit_key;
    std::string notice;

    bool weapon_capable(const CodexStore &store) const;
    const std::vector<world::OutfitVariant> &looks(const CodexStore &store) const;
    fitting::Options options(const CodexStore &store, bool natural = false) const;
    int find_weapon(const CodexStore &store, fitting::wt::TransmogSlot s) const;
    bool valid_team(const CodexStore &store, const codex::TeamLook &look) const;
    codex::TeamLook capture_team(const CodexStore &store) const;
    bool save_book(CodexStore &store, const codex::LookBook &book);

    // Initializes a try-on session for `tgt` from current live F1 configuration.
    void begin_for(CodexStore &store, FittingTarget tgt, int initial_outfit, studio::WeaponStance initial_stance);

    // Previews a TeamLook (either current F1 or a saved preset slot) without writing settings.
    void preview_team(const CodexStore &store, const codex::TeamLook &look, bool from_slot = false);

    // Cancels unapplied draft and restores saved baseline.
    void cancel_preview();

    void step_outfit(const CodexStore &store, int dir);
    void step_weapon(const CodexStore &store, int dir);
    void cycle_stance(int dir);

    // Writes current draft (team == false) or selected preset slot (team == true) via actions::apply_appearance.
    void apply(CodexStore &store, bool team);

    // Executes one of the 10 shared actions (0=outfit, 1=weapon, 2=apply char, 3=reload F1,
    // 4=slot, 5=preview slot, 6=apply team, 7=save F1, 8=rename, 9=delete).
    // Returns true if the 3D preview model should be refreshed.
    bool perform_action(CodexStore &store, int id, int dir);

    // Builds the 3D studio ModelRequest reflecting the current try-on outfit, weapon skin, and stance.
    studio::ModelRequest build_request(const CodexStore &store) const;

    // Compact Quick Fitting overlay drawer (used by World Codex).
    // Returns true if `cancel` or close button requested closing the drawer.
    bool input_quick_drawer(CodexStore &store, const ui::HubInputEvent &e,
                            nxrt::gfx::RectF drawer_box, nxrt::gfx::RectF fit_btn,
                            float s, bool &out_request_model_sync);
    void draw_quick_drawer(const CodexStore &store, const nxrt::gfx::CanvasBuildCtx &c,
                           nxrt::gfx::RectF drawer_box, float s, float alpha) const;
};

// Registers the peer Standalone Fitting Room Quick Hub module ("wardrobe", order 30).
void register_fitting_room_module();

}  // namespace xc2::guide
