// SPDX-License-Identifier: GPL-3.0-or-later
// Single shared World Codex / Showcase store, unlock evaluators, 3D model request builders,
// and reusable portrait/spoiler-lock SDF badges shared across World Codex and Standalone Fitting Room.
#pragma once

#include "saves/xc2_save_slots.h"
#include "studio/xc2_model_studio.h"
#include "ui/xc2_codex_progress.h"
#include "ui/xc2_codex_tracker.h"
#include "ui/xc2_hub_language.h"
#include "ui/xc2_sdf_widgets.h"
#include "ui/xc2_world_codex.h"
#include "xc2_wardrobe.h"

#include <cstdint>
#include <filesystem>
#include <future>
#include <string>
#include <vector>

namespace xc2::guide {

// Shared metadata formatting helpers
uint32_t element_color(uint8_t atr);
const char *element_name(uint8_t atr, bool en);
uint8_t element_weakness(uint8_t atr);
const char *item_kind_label(world::ItemKind k, bool en);
std::string format_combo_bits(uint16_t mask, bool en);
std::string format_prob(uint16_t permille);
const char *role_name(uint8_t role, bool en);
uint32_t role_color(uint8_t role);
const char *blade_group_name(world::BladeGroup g, bool en);

// Shared 3D studio model request builders
studio::ModelRequest build_driver_request(const world::DriverEntry &d, int outfit_idx,
                                          studio::WeaponStance stance);
studio::ModelRequest build_blade_request(const world::BladeEntry &b, int outfit_idx,
                                         studio::WeaponStance stance);
studio::ModelRequest build_weapon_request(const world::WeaponEntry &we);

// Resolves the clean studio screenshot output directory (`<save_root>/../screenshots`,
// falling back to `<cwd>/screenshots`), and returns a concise display label for UI/Toast.
std::filesystem::path studio_screenshot_dir();
std::string studio_screenshot_display_dir();

// Reusable portrait & spoiler-lock SDF badges (strictly read-only during on_draw)
void draw_portrait_badge(const nxrt::gfx::CanvasBuildCtx &c, nxrt::gfx::RectF cell,
                         studio::PortraitTex tex, float s, float alpha, bool is_unique = false);
void draw_locked_badge(const nxrt::gfx::CanvasBuildCtx &c, nxrt::gfx::RectF cell, float s, float alpha);
void draw_free_view_pill(const nxrt::gfx::CanvasBuildCtx &c, nxrt::gfx::RectF btn,
                         bool free_view, float s, float alpha);

// Single shared read-mostly store owned on the present thread (shared by World Codex & Fitting Room).
// Eliminates duplicate BDAT world::Index loads, mod_looks merges, progress snapshots, and free_view state.
struct CodexStore {
    bool loaded = false;
    bool failed = false;
    bool mods_added = false;
    bool free_view = false;
    bool free_view_loaded = false;

    std::future<world::Index> job;
    world::Index index;
    std::vector<wardrobe::ModLook> mod_looks;

    codex::LiveProgressSnapshot live_prog{};
    codex::SidecarProgress sidecar_prog{};
    uint64_t live_prog_rev = ~0ull;
    uint64_t sidecar_rev = ~0ull;
    uint64_t data_rev = 0;       // increments when index loads or mod_looks merge
    uint64_t state_rev = 0;      // increments when progress, sidecar, or free_view changes

    void ensure_loading();
    void load_free_view_cfg();
    void set_free_view(bool enabled, bool notify = true);
    void ensure_mod_looks();
    // Returns true if index finished loading or progress/free_view changed.
    bool poll_and_refresh(bool force_progress = false);

    codex::UnlockResult driver_unlock(const world::DriverEntry &d) const;
    codex::UnlockResult driver_outfit_unlock(const world::DriverEntry &d, int oi) const;
    codex::UnlockResult blade_unlock(const world::BladeEntry &b) const;
    codex::UnlockResult blade_outfit_unlock(const world::BladeEntry &b, int oi) const;
    codex::UnlockResult weapon_unlock(const world::WeaponEntry &we) const;
    codex::UnlockResult monster_unlock(const world::Entry &e) const;
    uint32_t monster_kills(const world::Entry &e) const;
    bool monster_seen(const world::Entry &e) const;
    uint32_t monster_best_time(const world::Entry &e) const;

    std::string row_key(wardrobe::Kind kind, uint32_t id) const;
    size_t mod_count_for(wardrobe::Kind kind, uint32_t id) const;
    bool character_has_mods(wardrobe::Kind kind, uint32_t id) const { return mod_count_for(kind, id) > 0; }
    bool save_wardrobe_book(const codex::LookBook &book, const std::vector<std::string> &unlocks);
};

// Single shared instance for all F2 modules (accessed on the present thread).
CodexStore &shared_codex_store();

}  // namespace xc2::guide
