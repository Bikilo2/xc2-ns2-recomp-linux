// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/xc2_guide_internal.h"

namespace xc2::guide::detail {
namespace {
struct LinkLayout {
    Rect back, list, action;
    float pitch;
    int capacity;
    LinkLayout(Rect r, float s) {
        back = {r.x, r.y, 114*s, 34*s};
        list = {r.x, r.y + 54*s, r.w, r.h - 112*s};
        action = {r.x + r.w - 196*s, r.y + r.h - 38*s, 196*s, 36*s};
        pitch = 68*s;
        capacity = std::max(1, int(list.h / pitch));
    }
    Rect row(int j) const { return {list.x, list.y + j*pitch, list.w, pitch*.93f}; }
};

std::string node_label(const world::AffinityBattle &a) {
    std::string label = a.role == 0 ? tr("关键牵绊", "Key Affinity") :
                        a.role <= 3 ? tr("必杀技 ", "Special ") : tr("战斗技能 ", "Battle Skill ");
    if (a.role) label += std::to_string(a.role <= 3 ? a.role : a.role - 3);
    return label + "   Lv. " + std::to_string(a.level);
}
} // namespace

void WorldPanel::reset_pages() {
    restore_landmark = 0;
    history.clear();
    links.clear();
    affinity_cursor = -1;
}

void WorldPanel::save_page() {
    if (history.size() >= 32) history.erase(history.begin());
    const auto* lm = mode == 0 && hint.manual_pick ? selected_landmark() : nullptr;
    history.push_back({mode, affinity_cursor, blade_role_filter, blade_group_filter, blade_outfit,
        blade_stance, visible_blades.empty() ? size_t(-1) : visible_blades[blade_selected],
        count() ? visible[selected] : size_t(-1), active_site_raw_index(),
        scope, roster_filter, cat_filter, detail_tab, monster_drop_sel, segment, target,
        drop_kind_filter, drop_selected, source_selected, lm ? lm->row : 0u});
    affinity_cursor = -1;
    links.clear();
}

void WorldPanel::restore_page() {
    if (history.empty()) {
        reset_pages();
        sync_studio_selection();
        return;
    }
    const auto p = history.back();
    history.pop_back();
    hint = {};
    restore_landmark = 0;
    mode = p.mode;
    affinity_cursor = p.affinity_cursor;
    blade_role_filter = p.role;
    blade_group_filter = p.group;
    filter_blades();
    const auto blade = std::find(visible_blades.begin(), visible_blades.end(), p.blade);
    if (blade != visible_blades.end()) blade_selected = int(blade - visible_blades.begin());
    blade_outfit = p.outfit;
    blade_stance = p.stance;
    clamp_blade_outfit_unlocked();

    roster_filter = p.roster;
    cat_filter = p.category;
    drop_kind_filter = p.kind;
    filter(p.scope);
    const auto monster = std::find(visible.begin(), visible.end(), p.monster);
    if (monster != visible.end()) {
        choose(int(monster - visible.begin()));
        const auto site = std::find(ordered_sites.begin(), ordered_sites.end(), p.site);
        if (site != ordered_sites.end()) {
            site_idx = int(site - ordered_sites.begin());
            restore_site = !located;
        }
        segment = p.segment;
        target = p.target;
        monster_drop_sel = p.drop_row;
        if (active_site_raw_index() == p.site) restore_landmark = p.manual_landmark;
    }
    detail_tab = p.tab;
    if (mode == 1 && p.item < int(visible_drops.size())) {
        drop_selected = p.item;
        rebuild_drop_sources();
        if (p.source < int(visible_sources.size())) source_selected = p.source;
    }
    build_links();
    sync_studio_selection();
}

// Resolve against the current gallery and unlock policy at the time of browsing.
// A configuration may have more than one map. Keep each destination distinct.
void WorldPanel::build_links() {
    links.clear();
    if (affinity_cursor < 0) return;
    if (!selected_entry_unlocked()) {
        reset_pages();
        sync_studio_selection();
        return;
    }
    const auto &a = index.affinity;
    const auto &blades = index.showcase.blades;
    const bool forward = mode == 4;
    const auto key = forward ? blades[visible_blades[blade_selected]].id : entry(selected).config;
    links = a.resolve(forward, key, [&](size_t j) {
        return forward ? monster_unlock(index.entries[j]).unlocked : blade_unlock(blades[j]).unlocked;
    });
    affinity_cursor = std::min(affinity_cursor, std::max(0, int(links.size()) - 1));
}

bool WorldPanel::input_links(const Event &e, Rect r, float s) {
    const LinkLayout l(r, s);
    auto clicked = [&](Rect rect) {
        return e.mouse_click && e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, rect);
    };
    if (e.cancel || clicked(l.back)) { restore_page(); return true; }
    if (links.empty()) return false;
    const int n = int(links.size());
    const int first = list_first(affinity_cursor, n, l.capacity);
    const int wheel = (e.mouse_wheel_y < 0) - (e.mouse_wheel_y > 0);
    affinity_cursor = std::clamp(affinity_cursor + int(e.down) - int(e.up) + wheel +
                                (int(e.right) - int(e.left))*l.capacity, 0, n - 1);
    bool open = e.confirm || clicked(l.action);
    for (int j = 0; j < l.capacity && first + j < n; ++j) {
        if (clicked(l.row(j))) { affinity_cursor = first + j; open = true; }
    }
    if (!open) return false;
    const size_t dest = links[affinity_cursor].destination;
    if (mode == 4) {
        jump_to_monster_entry(dest);
    } else {
        save_page();
        mode = 4;
        blade_role_filter = 0;
        blade_group_filter = -1;
        filter_blades();
        blade_selected = int(dest); // unfiltered gallery is in index order
        sync_studio_selection();
    }
    return false;
}

void WorldPanel::draw_links(const Canvas &c, Rect r, float alpha) const {
    const float s = c.scale;
    const LinkLayout l(r, s);
    const bool en = ui::hub_english();
    const bool forward = mode == 4;
    const auto &blades = index.showcase.blades;
    const auto &name = forward ? blades[visible_blades[blade_selected]].name : entry(selected).name;
    ui::sdf::button(c, l.back, tr("‹  返回  B", "‹  Back  B"), false, alpha, 14);
    ui::sdf::label(c, r.x + 132*s, r.y + 5*s, 19, kGold,
        name.get(en) + tr("   /   牵绊环 · 讨伐要求", "   /   Affinity Chart · Battle targets"), r.w - 144*s);
    if (links.empty()) {
        ui::sdf::box(c, l.list, false, alpha);
        ui::sdf::label(c, r.x + 22*s, l.list.y + 24*s, 16, kDim,
            tr("当前没有可查看的单体讨伐关联。", "No direct battle targets visible in this view."), r.w - 44*s);
        return;
    }
    const int n = int(links.size());
    const int first = list_first(affinity_cursor, n, l.capacity);
    for (int j = 0; j < l.capacity && first + j < n; ++j) {
        const auto &link = links[first + j];
        const auto &a = index.affinity.rows[link.row];
        const auto box = l.row(j);
        const bool focus = first + j == affinity_cursor;
        ui::sdf::box(c, box, focus, alpha);
        const auto &dest = forward ? index.entries[link.destination].name : blades[link.destination].name;
        std::string title = dest.get(en);
        if (forward) title += "   ·   " + index.entries[link.destination].area.get(en);
        ui::sdf::label(c, box.x + 16*s, box.y + 8*s, 16, focus ? kGold : kWhite, title, box.w - 320*s);
        ui::sdf::label(c, box.x + box.w - 286*s, box.y + 8*s, 15, kCyan, node_label(a), 270*s);
        ui::sdf::label(c, box.x + 16*s, box.y + 34*s, 14, kDim, a.description.get(en), box.w - 174*s);
        if (a.required) ui::sdf::label(c, box.x + box.w - 140*s, box.y + 34*s, 14, kMint,
            tr("要求数量  ", "Required  ") + std::to_string(a.required), 130*s);
    }
    ui::sdf::label(c, r.x, l.action.y + 8*s, 14, kDim,
        std::to_string(affinity_cursor + 1) + " / " + std::to_string(n) +
        tr("    ↑↓ 选择    ←→ 翻页    仅显示要求，未读取当前进度", "    Up/Down Select    Left/Right Page    Requirements only, no live counts"),
        r.w - 208*s);
    ui::sdf::button(c, l.action, forward ? tr("查看怪物  A", "View monster  A") :
                    tr("查看异刃  A", "View Blade  A"), true, alpha, 14);
}
} // namespace xc2::guide::detail
