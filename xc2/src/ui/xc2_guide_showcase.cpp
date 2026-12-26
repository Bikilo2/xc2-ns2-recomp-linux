// SPDX-License-Identifier: GPL-3.0-or-later
// World Codex Drivers (mode 3), Blades (mode 4), and Weapons (mode 5) Showcase.
#include "ui/xc2_guide_internal.h"

#include <cmath>
#include <cstdio>

namespace xc2::guide::detail {

studio::ModelRequest build_driver_request(const world::DriverEntry &d, int outfit_idx,
                                          studio::WeaponStance stance) {
    studio::ModelRequest req{};
    if (d.outfits.empty()) return req;
    const auto &ov = d.outfits[std::clamp(outfit_idx, 0, static_cast<int>(d.outfits.size()) - 1)];
    req.model_path = ov.model;
    req.head_bone = d.head_bone.empty() ? "JU_head" : d.head_bone;
    req.center_bone = d.center_bone.empty() ? "JU_spB" : d.center_bone;
    const bool has_wpn = !d.wpn_r_model.empty() || !d.wpn_l_model.empty();
    const studio::WeaponStance eff = has_wpn ? stance : studio::WeaponStance::Unarmed;

    if (eff == studio::WeaponStance::Unarmed) {
        req.motion_path = ov.motion_override.empty() ? d.base_motion : ov.motion_override;
        req.clip_suffix = "idle";
        req.key = studio::make_key(req.model_path, "unarmed");
    } else if (eff == studio::WeaponStance::Sheathed) {
        req.motion_path = ov.motion_override.empty() ? d.base_motion : ov.motion_override;
        req.clip_suffix = "idle";
        if (!d.wpn_r_model.empty()) {
            req.attach_model_path = d.wpn_r_model;
            req.attach_motion_path = d.wpn_r_motion;
            req.attach_clip_suffix = "idle";
            req.attach_bone = (!d.mount_r_in.empty() && d.mount_r_in != d.mount_r_out) ? d.mount_r_in : "EX_back";
            req.attach_fallback_bone = req.center_bone;
            req.attach_sheath_fallback = true;
        }
        if (!d.wpn_l_model.empty()) {
            req.attach_l_model_path = d.wpn_l_model;
            req.attach_l_motion_path = d.wpn_l_motion;
            req.attach_l_clip_suffix = "idle";
            req.attach_l_bone = (!d.mount_l_in.empty() && d.mount_l_in != d.mount_l_out) ? d.mount_l_in : "EX_back";
            req.attach_l_fallback_bone = req.center_bone;
            req.attach_l_sheath_fallback = true;
        }
        req.key = studio::make_key(req.model_path, d.wpn_r_model + "#" + d.wpn_l_model + "#sheath");
    } else {
        req.motion_path = d.battle_motion.empty() ? d.base_motion : d.battle_motion;
        req.facial_motion_path = ov.motion_override.empty() ? d.base_motion : ov.motion_override;
        req.clip_suffix = "btidle";
        req.lock_weapon_drawn_pose = true;
        if (!d.wpn_r_model.empty()) {
            req.attach_model_path = d.wpn_r_model;
            req.attach_motion_path = d.wpn_r_motion;
            req.attach_clip_suffix = "btidle";
            req.attach_bone = d.mount_r_out.empty() ? "EX_wp_R" : d.mount_r_out;
        }
        if (!d.wpn_l_model.empty()) {
            req.attach_l_model_path = d.wpn_l_model;
            req.attach_l_motion_path = d.wpn_l_motion;
            req.attach_l_clip_suffix = "btidle";
            req.attach_l_bone = d.mount_l_out.empty() ? "EX_wp_L" : d.mount_l_out;
        }
        req.key = studio::make_key(req.model_path, d.wpn_r_model + "#" + d.wpn_l_model + "#drawn");
    }
    return req;
}

studio::ModelRequest build_blade_request(const world::BladeEntry &b, int outfit_idx,
                                         studio::WeaponStance stance) {
    studio::ModelRequest req{};
    if (b.outfits.empty()) return req;
    const auto &ov = b.outfits[std::clamp(outfit_idx, 0, static_cast<int>(b.outfits.size()) - 1)];
    req.model_path = ov.model;
    req.head_bone = b.head_bone.empty() ? "JU_head" : b.head_bone;
    req.center_bone = b.center_bone.empty() ? "JU_spB" : b.center_bone;
    const bool has_wpn = !b.wpn_r_model.empty() || !b.wpn_l_model.empty();
    const studio::WeaponStance eff = has_wpn ? stance : studio::WeaponStance::Unarmed;

    if (eff == studio::WeaponStance::Unarmed) {
        req.motion_path = ov.motion_override.empty() ? b.base_motion : ov.motion_override;
        req.clip_suffix = "idle";
        req.key = studio::make_key(req.model_path, "unarmed");
    } else if (eff == studio::WeaponStance::Sheathed) {
        req.motion_path = ov.motion_override.empty() ? b.base_motion : ov.motion_override;
        req.clip_suffix = "idle";
        if (!b.wpn_r_model.empty()) {
            req.attach_model_path = b.wpn_r_model;
            req.attach_motion_path = b.wpn_r_motion;
            req.attach_clip_suffix = "idle";
            req.attach_bone = (!b.mount_r_in.empty() && b.mount_r_in != b.mount_r_out) ? b.mount_r_in : "EX_back";
            req.attach_fallback_bone = req.center_bone;
            req.attach_sheath_fallback = true;
        }
        if (!b.wpn_l_model.empty()) {
            req.attach_l_model_path = b.wpn_l_model;
            req.attach_l_motion_path = b.wpn_l_motion;
            req.attach_l_clip_suffix = "idle";
            req.attach_l_bone = (!b.mount_l_in.empty() && b.mount_l_in != b.mount_l_out) ? b.mount_l_in : "EX_back";
            req.attach_l_fallback_bone = req.center_bone;
            req.attach_l_sheath_fallback = true;
        }
        req.key = studio::make_key(req.model_path, b.wpn_r_model + "#" + b.wpn_l_model + "#sheath");
    } else {
        req.motion_path = b.drawn_motion.empty() ? b.base_motion : b.drawn_motion;
        req.facial_motion_path = ov.motion_override.empty() ? b.base_motion : ov.motion_override;
        req.clip_suffix = "btidle";
        req.lock_weapon_drawn_pose = true;
        if (!b.wpn_r_model.empty()) {
            req.attach_model_path = b.wpn_r_model;
            req.attach_motion_path = b.wpn_r_motion;
            req.attach_clip_suffix = "btidle";
            req.attach_bone = b.mount_r_out.empty() ? "EX_wp_R" : b.mount_r_out;
        }
        if (!b.wpn_l_model.empty()) {
            req.attach_l_model_path = b.wpn_l_model;
            req.attach_l_motion_path = b.wpn_l_motion;
            req.attach_l_clip_suffix = "btidle";
            req.attach_l_bone = b.mount_l_out.empty() ? "EX_wp_L" : b.mount_l_out;
        }
        req.key = studio::make_key(req.model_path, b.wpn_r_model + "#" + b.wpn_l_model + "#drawn");
    }
    return req;
}

studio::ModelRequest build_weapon_request(const world::WeaponEntry &we) {
    studio::ModelRequest req{};
    req.hover_on_stage = true;
    if (we.is_dual && !we.model_r.empty() && !we.model_l.empty()) {
        req.model_path = we.model_r;
        req.motion_path = we.motion_r;
        req.clip_suffix = "btidle";
        req.attach_l_model_path = we.model_l;
        req.attach_l_motion_path = we.motion_l;
        req.attach_l_clip_suffix = "btidle";
        req.dual_standalone_pair = true;
        req.key = studio::make_key(we.model_r, we.model_l + "#pair");
    } else {
        const std::string &m = !we.model_r.empty() ? we.model_r : we.model_l;
        const std::string &mot = !we.model_r.empty() ? we.motion_r : we.motion_l;
        req.model_path = m;
        req.motion_path = mot;
        req.clip_suffix = "btidle";
        req.key = studio::make_key(m);
    }
    return req;
}

void WorldPanel::clamp_driver_outfit_unlocked() {
    if (visible_drivers.empty()) return;
    const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
    if (d.outfits.empty()) { driver_outfit = 0; return; }
    driver_outfit = std::clamp(driver_outfit, 0, static_cast<int>(d.outfits.size()) - 1);
    if (!driver_outfit_unlock(d, driver_outfit).unlocked) driver_outfit = 0;
}

void WorldPanel::clamp_blade_outfit_unlocked() {
    if (visible_blades.empty()) return;
    const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
    if (b.outfits.empty()) { blade_outfit = 0; return; }
    blade_outfit = std::clamp(blade_outfit, 0, static_cast<int>(b.outfits.size()) - 1);
    if (!blade_outfit_unlock(b, blade_outfit).unlocked) blade_outfit = 0;
}

int WorldPanel::count_unlocked_driver_outfits(const world::DriverEntry &d) const {
    int c = 0;
    for (int i = 0; i < static_cast<int>(d.outfits.size()); ++i)
        if (driver_outfit_unlock(d, i).unlocked) ++c;
    return c;
}

int WorldPanel::count_unlocked_blade_outfits(const world::BladeEntry &b) const {
    int c = 0;
    for (int i = 0; i < static_cast<int>(b.outfits.size()); ++i)
        if (blade_outfit_unlock(b, i).unlocked) ++c;
    return c;
}

bool WorldPanel::step_driver_outfit(const world::DriverEntry &d, int dir) {
    const int no = static_cast<int>(d.outfits.size());
    if (no <= 1) return false;
    for (int step = 1; step <= no; ++step) {
        const int cand = (driver_outfit + dir * step + no * 4) % no;
        if (driver_outfit_unlock(d, cand).unlocked) {
            if (cand == driver_outfit) return false;
            driver_outfit = cand;
            return true;
        }
    }
    return false;
}

bool WorldPanel::step_blade_outfit(const world::BladeEntry &b, int dir) {
    const int no = static_cast<int>(b.outfits.size());
    if (no <= 1) return false;
    for (int step = 1; step <= no; ++step) {
        const int cand = (blade_outfit + dir * step + no * 4) % no;
        if (blade_outfit_unlock(b, cand).unlocked) {
            if (cand == blade_outfit) return false;
            blade_outfit = cand;
            return true;
        }
    }
    return false;
}

void WorldPanel::filter_drivers() {
    const uint32_t keep = !visible_drivers.empty() && driver_selected < static_cast<int>(visible_drivers.size())
                              ? index.showcase.drivers[visible_drivers[driver_selected]].id
                              : 0u;
    visible_drivers.clear();
    int match = 0;
    for (size_t i = 0; i < index.showcase.drivers.size(); ++i) {
        const auto &d = index.showcase.drivers[i];
        if (driver_scope == 1 && d.torna) continue;
        if (driver_scope == 2 && !d.torna) continue;
        if (d.id == keep) match = static_cast<int>(visible_drivers.size());
        visible_drivers.push_back(i);
    }
    driver_selected = visible_drivers.empty() ? 0 : std::clamp(match, 0, static_cast<int>(visible_drivers.size()) - 1);
    driver_outfit = 0;
}

void WorldPanel::filter_blades() {
    const uint32_t keep = !visible_blades.empty() && blade_selected < static_cast<int>(visible_blades.size())
                              ? index.showcase.blades[visible_blades[blade_selected]].id
                              : 0u;
    visible_blades.clear();
    int match = 0;
    const uint8_t want_role = (blade_role_filter == 1) ? 2u : (blade_role_filter == 2) ? 1u : (blade_role_filter == 3) ? 3u : 0u;
    for (size_t i = 0; i < index.showcase.blades.size(); ++i) {
        const auto &b = index.showcase.blades[i];
        if (want_role && b.role != want_role) continue;
        if (blade_group_filter >= 0 && static_cast<int>(b.group) != blade_group_filter) continue;
        if (b.id == keep) match = static_cast<int>(visible_blades.size());
        visible_blades.push_back(i);
    }
    blade_selected = visible_blades.empty() ? 0 : std::clamp(match, 0, static_cast<int>(visible_blades.size()) - 1);
    blade_outfit = 0;
}

void WorldPanel::filter_weapons() {
    const uint32_t keep_key = (!visible_weapons.empty() && weapon_selected < static_cast<int>(visible_weapons.size()))
                                  ? ((uint32_t(index.showcase.weapons[visible_weapons[weapon_selected]].wpn_type) << 16) |
                                     uint32_t(index.showcase.weapons[visible_weapons[weapon_selected]].rsc_r))
                                  : 0u;
    visible_weapons.clear();
    const world::WeaponOwnerRef *active_owner =
        (weapon_browse_mode == 1 && weapon_owner_filter >= 0 &&
         weapon_owner_filter < static_cast<int>(index.showcase.weapon_owners.size()))
            ? &index.showcase.weapon_owners[weapon_owner_filter]
            : nullptr;
    const uint8_t want_wt = (weapon_browse_mode == 0 && weapon_type_filter >= 0 &&
                             weapon_type_filter < static_cast<int>(index.showcase.weapon_types.size()))
                                ? index.showcase.weapon_types[weapon_type_filter].id
                                : 0u;
    for (size_t i = 0; i < index.showcase.weapons.size(); ++i) {
        const auto &we = index.showcase.weapons[i];
        if (weapon_kind_filter == 1 && !we.is_exclusive) continue;
        if (weapon_kind_filter == 2 && we.is_exclusive) continue;
        if (active_owner) {
            if (!world::weapon_matches_owner(we, *active_owner)) continue;
        } else if (want_wt && we.wpn_type != want_wt) {
            continue;
        }
        visible_weapons.push_back(i);
    }
    if (active_owner) {
        // Pin this Blade's signature weapon first, followed by Core Chip variants (matching transmog)
        std::stable_sort(visible_weapons.begin(), visible_weapons.end(), [&](size_t a, size_t b) {
            const bool sa = world::weapon_is_owner_signature(index.showcase.weapons[a], *active_owner);
            const bool sb = world::weapon_is_owner_signature(index.showcase.weapons[b], *active_owner);
            return sa > sb;
        });
    }
    int match = 0;
    if (keep_key) {
        for (size_t vi = 0; vi < visible_weapons.size(); ++vi) {
            const auto &we = index.showcase.weapons[visible_weapons[vi]];
            const uint32_t k = (uint32_t(we.wpn_type) << 16) | uint32_t(we.rsc_r);
            if (k == keep_key) {
                match = static_cast<int>(vi);
                break;
            }
        }
    }
    weapon_selected = visible_weapons.empty() ? 0 : std::clamp(match, 0, static_cast<int>(visible_weapons.size()) - 1);
}

const world::WeaponOwnerRef *WorldPanel::resolve_weapon_jump_owner(const world::WeaponEntry &we) const {
    if (weapon_browse_mode == 1 && weapon_owner_filter >= 0 &&
        weapon_owner_filter < static_cast<int>(index.showcase.weapon_owners.size())) {
        return &index.showcase.weapon_owners[weapon_owner_filter];
    }
    if (we.exclusive_owner_id != 0u) {
        for (const auto &o : index.showcase.weapon_owners) {
            if (o.id == we.exclusive_owner_id && o.is_driver == we.owner_is_driver) return &o;
        }
    }
    const world::WeaponOwnerRef *sole = nullptr;
    int cnt = 0;
    for (const auto &o : index.showcase.weapon_owners) {
        if (o.wpn_type == we.wpn_type) {
            sole = &o;
            if (++cnt > 1) break;
        }
    }
    return (cnt == 1) ? sole : nullptr;
}

void WorldPanel::jump_to_owner_showcase(const world::WeaponOwnerRef &owner) {
    if (owner.is_driver) {
        mode = 3;
        driver_scope = 0;
        filter_drivers();
        for (size_t i = 0; i < visible_drivers.size(); ++i) {
            if (index.showcase.drivers[visible_drivers[i]].id == owner.id) {
                driver_selected = static_cast<int>(i);
                driver_outfit = 0;
                break;
            }
        }
    } else {
        mode = 4;
        blade_role_filter = 0;
        blade_group_filter = -1;
        filter_blades();
        for (size_t i = 0; i < visible_blades.size(); ++i) {
            if (index.showcase.blades[visible_blades[i]].id == owner.id) {
                blade_selected = static_cast<int>(i);
                blade_outfit = 0;
                break;
            }
        }
    }
    sync_studio_selection();
}

void WorldPanel::tick_showcase_portraits() {
    if (mode == 3) {
        const int total = static_cast<int>(visible_drivers.size());
        const int base = list_first(driver_selected, total, 8);
        for (int j = base; j < std::min(total, base + 12); ++j) {
            const auto &d = index.showcase.drivers[visible_drivers[j]];
            if (d.outfits.empty() || !driver_unlock(d).unlocked) continue;
            studio::ModelRequest preq{};
            preq.model_path = d.outfits[0].model;
            preq.motion_path = d.base_motion;
            preq.clip_suffix = "idle";
            preq.head_bone = d.head_bone;
            preq.center_bone = d.center_bone;
            preq.key = studio::make_key(preq.model_path);
            studio::queue_portrait_bake(preq);
        }
        return;
    }
    if (mode == 4) {
        const int total = static_cast<int>(visible_blades.size());
        const int base = list_first(blade_selected, total, 8);
        for (int j = base; j < std::min(total, base + 12); ++j) {
            const auto &b = index.showcase.blades[visible_blades[j]];
            if (b.outfits.empty() || !blade_unlock(b).unlocked) continue;
            studio::ModelRequest preq{};
            preq.model_path = b.outfits[0].model;
            preq.motion_path = b.base_motion;
            preq.clip_suffix = "idle";
            preq.head_bone = b.head_bone;
            preq.center_bone = b.center_bone;
            preq.key = studio::make_key(preq.model_path);
            studio::queue_portrait_bake(preq);
        }
        return;
    }
    if (mode == 5) {
        const int total = static_cast<int>(visible_weapons.size());
        const int base = list_first(weapon_selected, total, 8);
        for (int j = base; j < std::min(total, base + 12); ++j) {
            const auto &we = index.showcase.weapons[visible_weapons[j]];
            if (!weapon_unlock(we).unlocked) continue;
            auto preq = build_weapon_request(we);
            if (!preq.model_path.empty()) studio::queue_portrait_bake(preq);
        }
    }
}

void WorldPanel::input_showcase(const Event &e, const WorldLayout &w, const Layout &l, float s) {
    if (!loaded) return;
    auto in_rect = [&](Rect a) {
        return e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, a);
    };
    auto clicked = [&](Rect a) { return e.mouse_click && in_rect(a); };

    const int list_wheel = (e.mouse_wheel_y < 0) - (e.mouse_wheel_y > 0);
    const bool in_detail_col = e.mouse_in_safe && e.mouse_x >= l.detail.x;

    // Mode 3: Drivers Showcase (Main + Torna, Outfits, 3 Weapon Stances)
    if (mode == 3) {
        for (int i = 0; i < 3; ++i) {
            if (clicked(w.roster[i])) {
                if (driver_scope != i) {
                    driver_scope = i;
                    filter_drivers();
                    sync_studio_selection();
                }
                return;
            }
        }
        if (visible_drivers.empty()) return;
        const int n = static_cast<int>(visible_drivers.size());
        int next_d = std::clamp(driver_selected + int(e.down) - int(e.up) + (in_detail_col ? 0 : list_wheel), 0, n - 1);
        const int base = list_first(driver_selected, n, w.monster_visible);
        for (int j = 0; j < w.monster_visible && base + j < n; ++j)
            if (clicked(w.monster_row(j))) next_d = base + j;
        if (next_d != driver_selected) {
            driver_selected = next_d;
            driver_outfit = 0;
            sync_studio_selection();
            return;
        }
        const auto &cur = index.showcase.drivers[visible_drivers[driver_selected]];
        if (!driver_unlock(cur).unlocked) {
            if (clicked(w.locked_free_btn) || e.confirm) {
                set_free_view(true);
            }
            return;
        }
        for (int si = 0; si < 3; ++si) {
            if (clicked(w.stance_btns[si])) {
                const auto next_st = static_cast<studio::WeaponStance>(si);
                if (next_st != driver_stance) {
                    driver_stance = next_st;
                    sync_studio_selection();
                }
                return;
            }
        }
        const int unlocked_no = count_unlocked_driver_outfits(cur);
        if (unlocked_no > 1 && (clicked(w.outfit_prev) || clicked(w.outfit_next) || clicked(w.outfit_box) || e.left || e.right)) {
            const int dir = (clicked(w.outfit_prev) || e.left) ? -1 : 1;
            if (step_driver_outfit(cur, dir)) sync_studio_selection();
            return;
        }
        if (e.confirm || (unlocked_no <= 1 && (e.left || e.right))) {
            const int dir = e.left ? 2 : 1;
            driver_stance = static_cast<studio::WeaponStance>((static_cast<int>(driver_stance) + dir) % 3);
            sync_studio_selection();
        }
        return;
    }

    // Mode 4: Full Blades Showcase (65 Blades, 6 Groups, Role Filter, Outfits, 3 Weapon Stances)
    if (mode == 4) {
        for (int i = 0; i < 4; ++i) {
            if (clicked(w.role_btns[i])) {
                if (blade_role_filter != i) {
                    blade_role_filter = i;
                    filter_blades();
                    sync_studio_selection();
                }
                return;
            }
        }
        if (clicked(w.cat_prev) || clicked(w.cat_next) || clicked(w.cat_box)) {
            const int dir = clicked(w.cat_prev) ? -1 : 1;
            blade_group_filter = ((blade_group_filter + 1 + dir + 7) % 7) - 1;
            filter_blades();
            sync_studio_selection();
            return;
        }
        if (visible_blades.empty()) return;
        const int n = static_cast<int>(visible_blades.size());
        int next_b = std::clamp(blade_selected + int(e.down) - int(e.up) + (in_detail_col ? 0 : list_wheel), 0, n - 1);
        const int base = list_first(blade_selected, n, w.monster_visible);
        for (int j = 0; j < w.monster_visible && base + j < n; ++j)
            if (clicked(w.monster_row(j))) next_b = base + j;
        if (next_b != blade_selected) {
            blade_selected = next_b;
            blade_outfit = 0;
            sync_studio_selection();
            return;
        }
        const auto &cur = index.showcase.blades[visible_blades[blade_selected]];
        if (!blade_unlock(cur).unlocked) {
            if (clicked(w.locked_free_btn) || e.confirm) {
                set_free_view(true);
            }
            return;
        }
        for (int si = 0; si < 3; ++si) {
            if (clicked(w.stance_btns[si])) {
                const auto next_st = static_cast<studio::WeaponStance>(si);
                if (next_st != blade_stance) {
                    blade_stance = next_st;
                    sync_studio_selection();
                }
                return;
            }
        }
        const int unlocked_no = count_unlocked_blade_outfits(cur);
        if (unlocked_no > 1 && (clicked(w.outfit_prev) || clicked(w.outfit_next) || clicked(w.outfit_box) || e.left || e.right)) {
            const int dir = (clicked(w.outfit_prev) || e.left) ? -1 : 1;
            if (step_blade_outfit(cur, dir)) sync_studio_selection();
            return;
        }
        if (e.confirm || (unlocked_no <= 1 && (e.left || e.right))) {
            const int dir = e.left ? 2 : 1;
            blade_stance = static_cast<studio::WeaponStance>((static_cast<int>(blade_stance) + dir) % 3);
            sync_studio_selection();
        }
        return;
    }

    // Mode 5: Full Weapons Showcase (2B Dual-View: By Weapon Type / By Owner Blade + Signature/Chip filters)
    if (mode == 5) {
        if (clicked(w.role_btns[0])) {
            if (weapon_browse_mode != 0) {
                weapon_browse_mode = 0;
                filter_weapons();
                sync_studio_selection();
            }
            return;
        }
        if (clicked(w.role_btns[1])) {
            if (weapon_browse_mode != 1) {
                weapon_browse_mode = 1;
                if (weapon_owner_filter < 0 && !index.showcase.weapon_owners.empty())
                    weapon_owner_filter = 0;
                filter_weapons();
                sync_studio_selection();
            }
            return;
        }
        if (clicked(w.role_btns[2])) {
            weapon_kind_filter = (weapon_kind_filter == 1) ? 0 : 1;
            filter_weapons();
            sync_studio_selection();
            return;
        }
        if (clicked(w.role_btns[3])) {
            weapon_kind_filter = (weapon_kind_filter == 2) ? 0 : 2;
            filter_weapons();
            sync_studio_selection();
            return;
        }

        const bool on_cat_row = in_rect(w.cat_prev) || in_rect(w.cat_box) || in_rect(w.cat_next);
        const int cat_wheel = (on_cat_row && std::fabs(e.mouse_wheel_y) > 0.001f)
                                  ? ((e.mouse_wheel_y < 0.f) ? 1 : -1)
                                  : 0;
        const int cat_dir = clicked(w.cat_prev) ? -1
                          : (clicked(w.cat_next) || clicked(w.cat_box)) ? 1
                          : cat_wheel;
        if (cat_dir != 0) {
            if (weapon_browse_mode == 0) {
                const int nwt = static_cast<int>(index.showcase.weapon_types.size());
                if (nwt > 0) {
                    weapon_type_filter = ((weapon_type_filter + 1 + cat_dir + (nwt + 1)) % (nwt + 1)) - 1;
                    filter_weapons();
                    sync_studio_selection();
                }
            } else {
                const int now = static_cast<int>(index.showcase.weapon_owners.size());
                if (now > 0) {
                    weapon_owner_filter = ((weapon_owner_filter + 1 + cat_dir + (now + 1)) % (now + 1)) - 1;
                    filter_weapons();
                    sync_studio_selection();
                }
            }
            return;
        }
        if (visible_weapons.empty()) return;
        const auto &cur = index.showcase.weapons[visible_weapons[weapon_selected]];
        const bool cur_w_unlocked = weapon_unlock(cur).unlocked;
        const Rect jump_owner_btn{l.detail.x + l.detail.w - 178 * s, w.stance_btns[0].y, 168 * s, 28 * s};
        if (cur_w_unlocked) {
            if (const auto *jowner = resolve_weapon_jump_owner(cur); jowner && clicked(jump_owner_btn)) {
                jump_to_owner_showcase(*jowner);
                return;
            }
        } else if (clicked(w.locked_free_btn) || e.confirm) {
            set_free_view(true);
            return;
        }
        const int n = static_cast<int>(visible_weapons.size());
        int next_w = std::clamp(weapon_selected + int(e.down) - int(e.up) + (in_detail_col ? 0 : list_wheel), 0, n - 1);
        const int base = list_first(weapon_selected, n, w.monster_visible);
        for (int j = 0; j < w.monster_visible && base + j < n; ++j)
            if (clicked(w.monster_row(j))) next_w = base + j;
        if (next_w != weapon_selected) {
            weapon_selected = next_w;
            sync_studio_selection();
            return;
        }
        if (cur_w_unlocked && (e.left || e.right)) {
            studio::cycle_clip(e.right ? 1 : -1);
        }
    }
}

void WorldPanel::draw_showcase(const Canvas &c, Rect r, const WorldLayout &w, const Layout &l,
                               float s, float alpha) const {
    const bool en = ui::hub_english();

    draw_free_view_toggle(c, w, s, alpha);
    const char *mode_banner =
        (mode == 3) ? tr("全御刃者展柜  ·  本篇 + 伊拉 · 服装切换 · 持武三态",
                         "Driver Showcase  ·  Main + Torna · Outfits · 3 Stances")
      : (mode == 4) ? tr("全异刃展柜  ·  65 异刃 · 服装/NS2新造型 · 声优与画师",
                         "Blade Showcase  ·  65 Blades · Outfits & NS2 Style · Cast & Art")
                    : tr("全武器展柜  ·  36 武器类别 · 专属与核心晶片外观 · 双持同屏",
                         "Weapon Showcase  ·  36 Types · Signature & Core Chips · Dual Pairs");
    const float banner_x = r.x + 454 * s;
    const float banner_maxw = std::max(80 * s, w.free_view_btn.x - banner_x - 10 * s);
    ui::sdf::label(c, banner_x, r.y + 8 * s, 13.f, kCyan, mode_banner, banner_maxw);

    if (!loaded) {
        ui::sdf::box(c, w.body, false, alpha);
        ui::sdf::label(c, r.x + 32 * s, w.body.y + 56 * s, 22, kGold,
                       failed ? tr("未能读取展柜数据", "Showcase data unavailable")
                              : tr("正在整理御刃者 / 异刃 / 武器名录…", "Loading Drivers, Blades & Weapons…"),
                       r.w - 64 * s);
        return;
    }

    const Rect vr = w.showcase_view(l, s);
    const float meta_y1 = vr.y + vr.h + 7 * s;
    const float meta_y2 = meta_y1 + 27 * s;
    const float dx = l.detail.x + 12 * s;
    const float dw = l.detail.w - 24 * s;
    const auto st = studio::status();

    if (mode == 3) {
        ui::sdf::button(c, w.roster[0], tr("全部", "All"),   driver_scope == 0, alpha, 12.5f);
        ui::sdf::button(c, w.roster[1], tr("本篇", "Main"),  driver_scope == 1, alpha, 12.5f);
        ui::sdf::button(c, w.roster[2], tr("伊拉", "Torna"), driver_scope == 2, alpha, 12.5f);
        ui::sdf::box(c, {w.cat_prev.x, w.cat_prev.y, l.list.w, w.cat_prev.h}, false, alpha);
        char cnt_buf[64]{};
        std::snprintf(cnt_buf, sizeof cnt_buf, "%s   %zu / %zu",
                      tr("御刃者名录", "Drivers"),
                      visible_drivers.empty() ? 0 : static_cast<size_t>(driver_selected + 1),
                      visible_drivers.size());
        ui::sdf::label(c, w.cat_prev.x + 10 * s, w.cat_prev.y + 6 * s, 13, kCyan, cnt_buf, l.list.w - 20 * s);

        if (visible_drivers.empty()) {
            ui::sdf::flat_panel(c, l.detail, alpha);
            return;
        }
        const int n = static_cast<int>(visible_drivers.size());
        const int base = list_first(driver_selected, n, w.monster_visible);
        for (int j = 0; j < w.monster_visible && base + j < n; ++j) {
            const int i = base + j;
            const auto &d = index.showcase.drivers[visible_drivers[i]];
            const bool unlocked = driver_unlock(d).unlocked;
            auto a = w.monster_row(j);
            ui::sdf::box(c, a, i == driver_selected, alpha);
            const float psz = a.h - 8 * s;
            const float tx = a.x + psz + 12 * s;
            if (!unlocked) {
                draw_locked_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, s, alpha);
                ui::sdf::label(c, tx, a.y + 5 * s, 14.5f, i == driver_selected ? kGold : kDim, "???",
                               a.w - (tx - a.x) - 8 * s);
                ui::sdf::label(c, tx, a.y + 25 * s, 12, kDim,
                               std::string(d.torna ? tr("伊拉", "Torna") : tr("本篇", "Main")) +
                                   tr(" · 进度未解锁", " · Locked"),
                               a.w - (tx - a.x) - 8 * s);
            } else {
                const studio::PortraitTex ptex =
                    d.outfits.empty() ? studio::PortraitTex{} : studio::portrait_texture(studio::make_key(d.outfits[0].model));
                draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, !d.torna);
                ui::sdf::label(c, tx, a.y + 5 * s, 14.5f, i == driver_selected ? kGold : kWhite, d.name.get(en),
                               a.w - (tx - a.x) - 8 * s);
                std::string sub = std::string(d.torna ? tr("伊拉", "Torna") : tr("本篇", "Main")) + " · " +
                                  d.wpn_type_name.get(en);
                if (d.outfits.size() > 1)
                    sub += " · " + std::to_string(d.outfits.size()) + tr("套外观", " looks");
                ui::sdf::label(c, tx, a.y + 25 * s, 12, d.torna ? kCyan : kAmber, sub, a.w - (tx - a.x) - 8 * s);
            }
        }

        const auto &cur = index.showcase.drivers[visible_drivers[driver_selected]];
        const auto cur_ur = driver_unlock(cur);
        if (!cur_ur.unlocked) {
            draw_locked_detail(c, l, w, s, alpha, cur_ur, tr("御刃者", "Driver"));
            return;
        }
        ui::sdf::flat_panel(c, l.detail, alpha);
        const auto &ov = cur.outfits[std::clamp(driver_outfit, 0, static_cast<int>(cur.outfits.size()) - 1)];
        char meta[192]{};
        if (st.has_model) {
            std::snprintf(meta, sizeof meta, "%s  ·  %ux MSAA  ·  %u verts  ·  %u clips",
                          ov.model.c_str(), st.msaa_samples, st.vert_count, st.clip_count);
        } else {
            std::snprintf(meta, sizeof meta, "%s", ov.model.c_str());
        }
        draw_studio_viewport(c, vr, w, s, alpha, meta, cur.name.get(en));

        float px = dx;
        ui::sdf::badge_pill(c, px, meta_y1, cur.torna ? tr("伊拉篇", "Torna") : tr("本篇", "Main"),
                            cur.torna ? kCyan : kGold, alpha);
        if (cur.role) ui::sdf::badge_pill(c, px, meta_y1, role_name(cur.role, en), role_color(cur.role), alpha);
        if (!cur.wpn_type_name.get(en).empty()) ui::sdf::badge_pill(c, px, meta_y1, cur.wpn_type_name.get(en), kWhite, alpha);

        char stat_buf[180]{};
        std::snprintf(stat_buf, sizeof stat_buf,
                      "Lv99  HP %u · %s %u · %s %u · %s %u · %s %u · %s %u",
                      cur.hp99, tr("力", "Str"), cur.str99, tr("以", "Eth"), cur.eth99,
                      tr("巧", "Dex"), cur.dex99, tr("敏", "Agi"), cur.agi99, tr("运", "Lck"), cur.lck99);
        ui::sdf::label(c, dx, meta_y2, 12.5f, kDim, stat_buf, dw);

        ui::sdf::pill_button(c, w.stance_btns[0], tr("拔刀持握", "Drawn"),    driver_stance == studio::WeaponStance::Drawn,    alpha, 12.f);
        ui::sdf::pill_button(c, w.stance_btns[1], tr("收刀背负", "Sheathed"), driver_stance == studio::WeaponStance::Sheathed, alpha, 12.f);
        ui::sdf::pill_button(c, w.stance_btns[2], tr("纯人物",   "Unarmed"),  driver_stance == studio::WeaponStance::Unarmed,  alpha, 12.f);
        const int unlocked_no = count_unlocked_driver_outfits(cur);
        if (unlocked_no > 1) {
            ui::sdf::pill_button(c, w.outfit_prev, "‹", false, alpha, 13.f);
            ui::sdf::pill_button(c, w.outfit_next, "›", false, alpha, 13.f);
            ui::sdf::pill(c, w.outfit_box, driver_outfit > 0, alpha, ov.is_ns2 ? kGold : 0u);
            std::string olbl = std::string(tr("外观 ", "Look ")) + std::to_string(driver_outfit + 1) + "/" +
                               std::to_string(cur.outfits.size()) + ": " + ov.name.get(en);
            if (unlocked_no < static_cast<int>(cur.outfits.size()))
                olbl += tr(" (含锁定)", " (some locked)");
            ui::sdf::label(c, w.outfit_box.x + 8 * s, w.outfit_box.y + 6.5f * s, 12,
                           driver_outfit > 0 ? kGold : kWhite, olbl, w.outfit_box.w - 16 * s);
        } else {
            ui::sdf::label(c, w.outfit_prev.x, w.outfit_prev.y + 6 * s, 12, kDim,
                           cur.outfits.size() > 1
                               ? tr("部分剧透外观待进度解锁  ·  [H] 纯享", "Spoiler outfits locked  ·  [H] Pure View")
                               : tr("[A/←→] 持武三态   [H] 纯享模式", "[A/←→] Stance   [H] Pure View"),
                           l.detail.x + l.detail.w - w.outfit_prev.x - 10 * s);
        }
        return;
    }

    if (mode == 4) {
        ui::sdf::button(c, w.role_btns[0], tr("全部", "All"), blade_role_filter == 0, alpha, 12.f);
        ui::sdf::button(c, w.role_btns[1], tr("攻击", "ATK"), blade_role_filter == 1, alpha, 12.f);
        ui::sdf::button(c, w.role_btns[2], tr("防御", "TNK"), blade_role_filter == 2, alpha, 12.f);
        ui::sdf::button(c, w.role_btns[3], tr("回复", "HLR"), blade_role_filter == 3, alpha, 12.f);

        ui::sdf::button(c, w.cat_prev, "‹", false, alpha, 14.f);
        ui::sdf::button(c, w.cat_next, "›", false, alpha, 14.f);
        std::string glbl = blade_group_filter < 0
                               ? (std::string(tr("分类：全部  ", "Group: All  ")) + std::to_string(visible_blades.size()))
                               : (std::string(blade_group_name(static_cast<world::BladeGroup>(blade_group_filter), en)) +
                                  "  (" + std::to_string(visible_blades.size()) + ")");
        ui::sdf::box(c, w.cat_box, blade_group_filter >= 0, alpha);
        ui::sdf::label(c, w.cat_box.x + 8 * s, w.cat_box.y + 6 * s, 12.5f,
                       blade_group_filter >= 0 ? kGold : kCyan, glbl, w.cat_box.w - 16 * s);

        if (visible_blades.empty()) {
            ui::sdf::flat_panel(c, l.detail, alpha);
            ui::sdf::label(c, dx, l.detail.y + 48 * s, 18, kGold,
                           tr("当前筛选下暂无异刃", "No blades match this filter"), dw);
            return;
        }
        const int n = static_cast<int>(visible_blades.size());
        const int base = list_first(blade_selected, n, w.monster_visible);
        for (int j = 0; j < w.monster_visible && base + j < n; ++j) {
            const int i = base + j;
            const auto &b = index.showcase.blades[visible_blades[i]];
            const bool unlocked = blade_unlock(b).unlocked;
            auto a = w.monster_row(j);
            ui::sdf::box(c, a, i == blade_selected, alpha);
            const float psz = a.h - 8 * s;
            const float tx = a.x + psz + 12 * s;
            if (!unlocked) {
                draw_locked_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, s, alpha);
                ui::sdf::label(c, tx, a.y + 5 * s, 14.5f, i == blade_selected ? kGold : kDim, "???",
                               a.w - (tx - a.x) - 8 * s);
                ui::sdf::label(c, tx, a.y + 25 * s, 12, kDim,
                               std::string(blade_group_name(b.group, en)) + tr(" · 进度未解锁", " · Locked"),
                               a.w - (tx - a.x) - 8 * s);
            } else {
                const studio::PortraitTex ptex =
                    b.outfits.empty() ? studio::PortraitTex{} : studio::portrait_texture(studio::make_key(b.outfits[0].model));
                draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha,
                                    b.group == world::BladeGroup::Story);
                ui::sdf::label(c, tx, a.y + 5 * s, 14.5f, i == blade_selected ? kGold : kWhite, b.name.get(en),
                               a.w - (tx - a.x) - 8 * s);
                std::string sub = std::string(element_name(b.element, en)) + " · " + role_name(b.role, en) +
                                  " · " + b.wpn_type_name.get(en);
                if (b.outfits.size() > 1) sub += " +" + std::to_string(b.outfits.size() - 1);
                ui::sdf::label(c, tx, a.y + 25 * s, 12, element_color(b.element), sub, a.w - (tx - a.x) - 8 * s);
            }
        }

        const auto &cur = index.showcase.blades[visible_blades[blade_selected]];
        const auto cur_ur = blade_unlock(cur);
        if (!cur_ur.unlocked) {
            draw_locked_detail(c, l, w, s, alpha, cur_ur, tr("异刃", "Blade"));
            return;
        }
        ui::sdf::flat_panel(c, l.detail, alpha);
        const auto &ov = cur.outfits[std::clamp(blade_outfit, 0, static_cast<int>(cur.outfits.size()) - 1)];
        char meta[192]{};
        if (st.has_model) {
            std::snprintf(meta, sizeof meta, "%s  ·  %ux MSAA  ·  %u verts  ·  %u clips",
                          ov.model.c_str(), st.msaa_samples, st.vert_count, st.clip_count);
        } else {
            std::snprintf(meta, sizeof meta, "%s", ov.model.c_str());
        }
        draw_studio_viewport(c, vr, w, s, alpha, meta, cur.name.get(en));

        float px = dx;
        ui::sdf::badge_pill(c, px, meta_y1, std::string(tr("属性 ", "")) + element_name(cur.element, en),
                            element_color(cur.element), alpha);
        if (cur.role) ui::sdf::badge_pill(c, px, meta_y1, role_name(cur.role, en), role_color(cur.role), alpha);
        if (!cur.wpn_type_name.get(en).empty()) ui::sdf::badge_pill(c, px, meta_y1, cur.wpn_type_name.get(en), kWhite, alpha);
        ui::sdf::badge_pill(c, px, meta_y1, blade_group_name(cur.group, en), kCyan, alpha);
        char def_buf[96]{};
        std::snprintf(def_buf, sizeof def_buf, "%s %u · %s %d%% · %s %d%%",
                      tr("核心槽", "Aux"), static_cast<unsigned>(cur.orb_num),
                      tr("物防", "Phys"), int(cur.p_armor), tr("以防", "Eth"), int(cur.e_armor));
        if (px + 60 * s < dx + dw) {
            ui::sdf::label(c, px + 4 * s, meta_y1 + 3.5f * s, 11.5f, kDim, def_buf, dx + dw - px - 4 * s);
        }

        std::string credit;
        if (!cur.cast.get(en).empty()) credit += std::string("CV: ") + cur.cast.get(en);
        if (!cur.illustrator.get(en).empty()) {
            if (!credit.empty()) credit += "     ·     ";
            credit += std::string(tr("画师: ", "Art: ")) + cur.illustrator.get(en);
        }
        if (credit.empty()) {
            credit = std::string(tr("左键/右摇杆旋转 · 右中键平移 · 滚轮缩放 · [H] 纯享",
                                    "LMB/R-Stick Orbit · RMB/MMB Pan · Wheel Zoom · [H] Pure"));
        }
        ui::sdf::label(c, dx, meta_y2, 12.5f, cur.cast.get(en).empty() ? kDim : kWhite, credit, dw);

        ui::sdf::pill_button(c, w.stance_btns[0], tr("拔刀持握", "Drawn"),    blade_stance == studio::WeaponStance::Drawn,    alpha, 12.f);
        ui::sdf::pill_button(c, w.stance_btns[1], tr("收刀背负", "Sheathed"), blade_stance == studio::WeaponStance::Sheathed, alpha, 12.f);
        ui::sdf::pill_button(c, w.stance_btns[2], tr("纯人物",   "Unarmed"),  blade_stance == studio::WeaponStance::Unarmed,  alpha, 12.f);
        const int unlocked_no = count_unlocked_blade_outfits(cur);
        if (unlocked_no > 1) {
            ui::sdf::pill_button(c, w.outfit_prev, "‹", false, alpha, 13.f);
            ui::sdf::pill_button(c, w.outfit_next, "›", false, alpha, 13.f);
            ui::sdf::pill(c, w.outfit_box, blade_outfit > 0, alpha, ov.is_ns2 ? kGold : 0u);
            std::string olbl = std::string(tr("外观 ", "Look ")) + std::to_string(blade_outfit + 1) + "/" +
                               std::to_string(cur.outfits.size()) + ": " + ov.name.get(en);
            if (unlocked_no < static_cast<int>(cur.outfits.size()))
                olbl += tr(" (含锁定)", " (some locked)");
            ui::sdf::label(c, w.outfit_box.x + 8 * s, w.outfit_box.y + 6.5f * s, 12,
                           ov.is_ns2 ? kGold : (blade_outfit > 0 ? kCyan : kWhite), olbl, w.outfit_box.w - 16 * s);
        } else {
            ui::sdf::label(c, w.outfit_prev.x, w.outfit_prev.y + 6 * s, 12, kDim,
                           cur.outfits.size() > 1
                               ? tr("部分剧透外观待进度解锁  ·  [H] 纯享", "Spoiler outfits locked  ·  [H] Pure View")
                               : tr("[A/←→] 持武三态   [H] 纯享模式", "[A/←→] Stance   [H] Pure View"),
                           l.detail.x + l.detail.w - w.outfit_prev.x - 10 * s);
        }
        return;
    }

    // Mode 5: Full Weapons Showcase (2B Dual-View: By Weapon Type / By Owner Blade)
    ui::sdf::button(c, w.role_btns[0], tr("按类型", "Type"),  weapon_browse_mode == 0, alpha, 12.f);
    ui::sdf::button(c, w.role_btns[1], tr("按异刃", "Blade"), weapon_browse_mode == 1, alpha, 12.f);
    ui::sdf::button(c, w.role_btns[2], tr("仅专属", "Sign."), weapon_kind_filter == 1, alpha, 12.f);
    ui::sdf::button(c, w.role_btns[3], tr("仅晶片", "Chip"),  weapon_kind_filter == 2, alpha, 12.f);

    ui::sdf::button(c, w.cat_prev, "‹", false, alpha, 14.f);
    ui::sdf::button(c, w.cat_next, "›", false, alpha, 14.f);
    std::string wtlbl;
    bool cat_active = false;
    uint32_t cat_col = kCyan;
    if (weapon_browse_mode == 0) {
        if (weapon_type_filter < 0 || weapon_type_filter >= static_cast<int>(index.showcase.weapon_types.size())) {
            wtlbl = std::string(tr("武器类型：全部  ", "Type: All  ")) + std::to_string(visible_weapons.size());
        } else {
            const auto &wt = index.showcase.weapon_types[weapon_type_filter];
            wtlbl = "[" + std::string(role_name(wt.role, en)) + "] " + wt.name.get(en) +
                    " (" + std::to_string(visible_weapons.size()) + ")";
            cat_active = true;
            cat_col = role_color(wt.role);
        }
    } else {
        if (weapon_owner_filter < 0 || weapon_owner_filter >= static_cast<int>(index.showcase.weapon_owners.size())) {
            wtlbl = std::string(tr("归属异刃：全部  ", "Blade: All  ")) + std::to_string(visible_weapons.size());
        } else {
            const auto &ow = index.showcase.weapon_owners[weapon_owner_filter];
            wtlbl = ow.name.get(en) + " · " + ow.wpn_type_name.get(en) +
                    " (" + std::to_string(visible_weapons.size()) + ")";
            cat_active = true;
            cat_col = ow.element ? element_color(ow.element) : kGold;
        }
    }
    ui::sdf::box(c, w.cat_box, cat_active, alpha);
    ui::sdf::label(c, w.cat_box.x + 8 * s, w.cat_box.y + 6 * s, 12.5f, cat_col, wtlbl, w.cat_box.w - 16 * s);

    if (visible_weapons.empty()) {
        ui::sdf::flat_panel(c, l.detail, alpha);
        ui::sdf::label(c, dx, l.detail.y + 48 * s, 18, kGold,
                       tr("当前筛选下暂无武器", "No weapons match this filter"), dw);
        return;
    }
    const world::WeaponOwnerRef *cur_filter_owner =
        (weapon_browse_mode == 1 && weapon_owner_filter >= 0 &&
         weapon_owner_filter < static_cast<int>(index.showcase.weapon_owners.size()))
            ? &index.showcase.weapon_owners[weapon_owner_filter]
            : nullptr;

    const int n = static_cast<int>(visible_weapons.size());
    const int base = list_first(weapon_selected, n, w.monster_visible);
    for (int j = 0; j < w.monster_visible && base + j < n; ++j) {
        const int i = base + j;
        const auto &we = index.showcase.weapons[visible_weapons[i]];
        const bool unlocked = weapon_unlock(we).unlocked;
        auto a = w.monster_row(j);
        ui::sdf::box(c, a, i == weapon_selected, alpha);
        const float psz = a.h - 8 * s;
        const float tx = a.x + psz + 12 * s;
        if (!unlocked) {
            draw_locked_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, s, alpha);
            ui::sdf::label(c, tx, a.y + 5 * s, 14, i == weapon_selected ? kGold : kDim, "???",
                           a.w - (tx - a.x) - 8 * s);
            ui::sdf::label(c, tx, a.y + 25 * s, 12, kDim,
                           std::string(tr("专属武器 · 未解锁", "Signature · Locked")) + " · " + we.wpn_type_name.get(en),
                           a.w - (tx - a.x) - 8 * s);
        } else {
            const auto pkey = we.is_dual ? studio::make_key(we.model_r, we.model_l + "#pair")
                                         : studio::make_key(!we.model_r.empty() ? we.model_r : we.model_l);
            const studio::PortraitTex ptex = studio::portrait_texture(pkey);
            const bool is_sig = cur_filter_owner ? world::weapon_is_owner_signature(we, *cur_filter_owner) : we.is_exclusive;
            draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, is_sig);
            ui::sdf::label(c, tx, a.y + 5 * s, 14, i == weapon_selected ? kGold : kWhite, we.name.get(en),
                           a.w - (tx - a.x) - 8 * s);
            std::string sub;
            if (is_sig) {
                const std::string &oname = !we.owner_name.get(en).empty()
                                               ? we.owner_name.get(en)
                                               : (cur_filter_owner ? cur_filter_owner->name.get(en) : std::string{});
                sub = std::string(tr("★ 归属 ", "★ ")) + (!oname.empty() ? oname : std::string(tr("专属", "Sign."))) +
                      " · " + we.wpn_type_name.get(en);
                if (we.is_dual) sub += tr(" · 双持", " · Dual");
            } else {
                sub = "[" + we.wpn_type_name.get(en) + "]";
                if (we.is_dual) sub += tr(" 双持", " Dual");
                if (!we.source_tag.get(en).empty()) sub += " · " + we.source_tag.get(en);
            }
            ui::sdf::label(c, tx, a.y + 25 * s, 12, is_sig ? kAmber : kCyan, sub, a.w - (tx - a.x) - 8 * s);
        }
    }

    const auto &cur = index.showcase.weapons[visible_weapons[weapon_selected]];
    const auto cur_ur = weapon_unlock(cur);
    if (!cur_ur.unlocked) {
        draw_locked_detail(c, l, w, s, alpha, cur_ur, tr("专属武器", "Signature Weapon"));
        return;
    }
    ui::sdf::flat_panel(c, l.detail, alpha);
    const std::string &primary_m = !cur.model_r.empty() ? cur.model_r : cur.model_l;
    char meta[192]{};
    if (st.has_model) {
        std::snprintf(meta, sizeof meta, "%s%s  ·  %ux MSAA  ·  %u verts  ·  %u clips",
                      primary_m.c_str(), cur.is_dual ? " + L" : "",
                      st.msaa_samples, st.vert_count, st.clip_count);
    } else {
        std::snprintf(meta, sizeof meta, "%s", primary_m.c_str());
    }
    draw_studio_viewport(c, vr, w, s, alpha, meta, cur.name.get(en));

    float px = dx;
    if (cur.role) ui::sdf::badge_pill(c, px, meta_y1, role_name(cur.role, en), role_color(cur.role), alpha);
    ui::sdf::badge_pill(c, px, meta_y1, cur.wpn_type_name.get(en), kWhite, alpha);
    if (cur.is_exclusive && !cur.owner_name.get(en).empty()) {
        ui::sdf::badge_pill(c, px, meta_y1, std::string(tr("归属：", "Blade: ")) + cur.owner_name.get(en), kGold, alpha);
    } else {
        std::vector<std::string> compat;
        for (const auto &o : index.showcase.weapon_owners) {
            if (o.wpn_type == cur.wpn_type) compat.push_back(o.name.get(en));
        }
        if (compat.size() == 1) {
            ui::sdf::badge_pill(c, px, meta_y1, std::string(tr("归属：", "Blade: ")) + compat[0], kGold, alpha);
        } else if (compat.size() > 1) {
            std::string clbl = std::string(tr("适用：", "For: ")) + compat[0] + " / " + compat[1];
            if (compat.size() > 2) {
                clbl += en ? (" +" + std::to_string(compat.size() - 2))
                           : (" 等" + std::to_string(compat.size()) + "位");
            }
            ui::sdf::badge_pill(c, px, meta_y1, clbl, kCyan, alpha);
        }
    }
    if (cur.is_dual) ui::sdf::badge_pill(c, px, meta_y1, tr("双持", "Dual"), kCyan, alpha);
    if (!cur.is_exclusive && !cur.source_tag.get(en).empty() && px + 70 * s < dx + dw) {
        ui::sdf::badge_pill(c, px, meta_y1, cur.source_tag.get(en), kMint, alpha);
    }

    char wstat[180]{};
    std::snprintf(wstat, sizeof wstat, "%s %u   ·   %s %u%%   ·   %s %u%%   ·   Rsc #%u%s",
                  tr("自动攻击", "Auto-Atk"), cur.damage,
                  tr("会心", "Crit"), cur.crit_rate,
                  tr("格挡", "Block"), cur.guard_rate,
                  cur.rsc_r ? cur.rsc_r : cur.rsc_l,
                  cur.is_dual ? ("/" + std::to_string(cur.rsc_l)).c_str() : "");
    ui::sdf::label(c, dx, meta_y2, 12.5f, kGold, wstat, dw);

    const auto *jowner = resolve_weapon_jump_owner(cur);
    const Rect jump_owner_btn{l.detail.x + l.detail.w - 178 * s, w.stance_btns[0].y, 168 * s, 28 * s};
    const float hint_w = jowner ? (jump_owner_btn.x - dx - 10 * s) : dw;
    ui::sdf::label(c, dx, w.stance_btns[0].y + 6 * s, 12, kDim,
                   tr("[←→] 姿态   [左键/右摇杆] 旋转   [滚轮] 筛选/缩放   [H] 纯享",
                      "[←→] Clips   [LMB/R-Stick] Orbit   [Wheel] Filter/Zoom   [H] Pure"),
                   hint_w);
    if (jowner) {
        std::string jlbl = std::string(jowner->is_driver ? tr("御刃者：", "Driver: ") : tr("查看异刃：", "Blade: ")) +
                           jowner->name.get(en) + " ›";
        ui::sdf::pill_button(c, jump_owner_btn, jlbl, false, alpha, 12.f);
    }
}

}  // namespace xc2::guide::detail
