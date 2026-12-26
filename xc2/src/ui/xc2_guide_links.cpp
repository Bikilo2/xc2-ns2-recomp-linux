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
        pitch = 82*s;
        capacity = std::max(1, int(list.h / pitch));
    }
    Rect row(int j) const { return {list.x, list.y + j*pitch, list.w, pitch*.93f}; }
};

std::string node_label(const world::AffinityNode &a) {
    std::string label = a.role == 0 ? tr("关键牵绊", "Key Affinity") :
                        a.role <= 3 ? tr("必杀技 ", "Special ") : tr("战斗技能 ", "Battle Skill ");
    if (a.role) label += std::to_string(a.role <= 3 ? a.role : a.role - 3);
    return label + "   Lv. " + std::to_string(a.level);
}
std::string requirement_label(world::Requirement k) {
    using R = world::Requirement;
    switch (k) {
    case R::NoTask: return tr("无额外任务要求", "No extra task required");
    case R::Battle: return tr("讨伐", "Battle");
    case R::Collect: return tr("收集", "Collect");
    case R::Use: return tr("使用道具", "Use items");
    case R::Reach: return tr("到达地点", "Reach a location");
    case R::Talk: return tr("牵绊对话", "Heart-to-Heart");
    case R::BladeQuest: return tr("异刃任务", "Blade Quest");
    case R::Quest: return tr("任务进度", "Quest progress");
    case R::Trust: return tr("信赖度", "Trust");
    case R::FieldSkill: return tr("场景技能", "Field Skill");
    case R::Stat: return tr("累计记录", "Activity record");
    default: return tr("条件尚未判明", "Unknown requirement");
    }
}

// Safe summaries for verified StatsID values. Never expose archive text through the mask.
std::string stat_label(uint32_t id) {
    switch (id) {
    case 93: case 94: case 95: return tr("使用必杀技 ", "Use Special ") + std::to_string(id - 92);
    case 98: return tr("使用必杀技", "Use Specials");
    case 97: return tr("异刃武技", "Blade Arts");
    case 125: return tr("异刃连击", "Blade Combo");
    case 121: return tr("御刃者连击", "Driver Combo");
    case 127: return tr("异刃连击终结技", "Blade Combo finisher");
    case 123: return tr("御刃者连击终结技", "Driver Combo finisher");
    case 119: return tr("战斗中牵绊最高", "Max Affinity in battle");
    case 143: return tr("累计造成伤害", "Total damage dealt");
    case 145: return tr("累计承受伤害", "Total damage taken");
    case 147: return tr("单次伤害", "Single hit damage");
    case 102: return tr("参加战斗", "Battles");
    case 137: return tr("回避", "Evade");
    case 139: return tr("格挡", "Block");
    case 15: return tr("获取宝藏", "Find treasure");
    case 129: return tr("连锁攻击", "Chain Attacks");
    case 115: return tr("暴击", "Critical hits");
    case 100: return tr("最后一击", "Finishing blows");
    case 135: return tr("取得回复瓶", "Collect HP Potions");
    case 64: return tr("完成佣兵团任务", "Complete Merc Missions");
    case 4: return tr("打捞", "Salvage");
    case 6: case 7: case 8: case 9: case 10: case 11: case 13: case 66:
        return tr("采集", "Gather");
    default: return requirement_label(world::Requirement::Stat);
    }
}

std::string gate_label(const world::AffinityNode &a, uint32_t scenario) {
    std::string result;
    for (const auto &g : a.gates) {
        std::string label;
        if (g.story()) {
            label = tr("主线进度", "Story");
            if (scenario && (scenario >= 11000) == (g.minimum >= 11000)) {
                if (scenario < g.minimum) label += tr("未到", " pending");
                else if (scenario > g.maximum) label += tr("超出区间", " outside range");
                else label += tr("在区间内", " in range");
            }
        } else if (g.kind != a.kind || g.kind == world::Requirement::Unknown) {
            label = g.kind == world::Requirement::Unknown ? tr("其他条件待核实", "Other condition unknown")
                                                          : requirement_label(g.kind);
        }
        if (!label.empty() && result.find(label) == std::string::npos) {
            if (!result.empty()) result += "  /  ";
            result += label;
        }
    }
    return result;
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
        drop_kind_filter, drop_selected, source_selected, lm ? lm->row : 0u,
        driver_scope, driver_outfit, visible_drivers.empty() ? size_t(-1) : visible_drivers[driver_selected],
        driver_stance});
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
    driver_scope = p.driver_scope;
    filter_drivers();
    const auto driver = std::find(visible_drivers.begin(), visible_drivers.end(), p.driver);
    if (driver != visible_drivers.end()) driver_selected = int(driver - visible_drivers.begin());
    driver_outfit = p.driver_outfit;
    driver_stance = p.driver_stance;
    clamp_driver_outfit_unlocked();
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
    const auto &drivers = index.showcase.drivers;
    if (mode == 3) {
        const auto &driver = drivers[visible_drivers[driver_selected]];
        for (size_t i = 0; i < blades.size(); ++i) {
            const bool active = live_prog.paired(driver.id, blades[i].id);
            if ((active || driver.linked_blades.contains(blades[i].id)) && blade_unlock(blades[i]).unlocked)
                links.push_back({world::AffinityLink::none, i, true, active});
        }
    } else {
        const bool forward = mode == 4;
        const auto key = forward ? blades[visible_blades[blade_selected]].id : entry(selected).config;
        const auto scenario = live_prog.valid && live_prog.in_game ? live_prog.scenario_flag : 0u;
        const auto chart = [&](uint32_t id) {
            return a.chart_for(id, [&](uint32_t bid) { return live_prog.valid && live_prog.charts.contains(bid); });
        };
        links = a.resolve(forward, forward ? chart(key) : key, [&](size_t j) {
            return forward ? monster_unlock(index.entries[j]).unlocked : blade_unlock(blades[j]).unlocked;
        }, free_view, scenario);
        if (!forward) {
            std::erase_if(links, [&](const auto &link) {
                return chart(blades[link.destination].id) != a.rows[link.row].blade;
            });
        }
        if (forward) {
            for (size_t i = 0; i < drivers.size(); ++i) {
                const bool active = live_prog.paired(drivers[i].id, key);
                if ((active || drivers[i].linked_blades.contains(key)) && driver_unlock(drivers[i]).unlocked)
                    links.push_back({world::AffinityLink::none, i, true, active});
            }
        }
    }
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
    if (dest == world::AffinityLink::none) return false;
    if (mode == 4 && links[affinity_cursor].partner) {
        save_page();
        mode = 3;
        driver_scope = 0;
        filter_drivers();
        driver_selected = int(dest);
        sync_studio_selection();
    } else if (mode == 4) {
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
    const auto &drivers = index.showcase.drivers;
    const auto &name = mode == 3 ? drivers[visible_drivers[driver_selected]].name : forward ? blades[visible_blades[blade_selected]].name : entry(selected).name;
    ui::sdf::button(c, l.back, tr("‹  返回  B", "‹  Back  B"), false, alpha, 14);
    std::string heading = name.get(en) + (mode == 3 ? tr("   /   搭档", "   /   Partners") :
                                                     tr("   /   牵绊环", "   /   Affinity Chart"));
    if (forward) {
        const auto totals = live_prog.chart_totals(index.affinity, links);
        if (totals.known == 35)
            heading += tr("    已解锁 ", "    Unlocked ") + std::to_string(totals.unlocked) + " / 35";
        else if (totals.known)
            heading += tr("    已核对 ", "    Verified ") + std::to_string(totals.known) + " / 35";
    }
    ui::sdf::label(c, r.x + 132*s, r.y + 5*s, 19, kGold, heading, r.w - 144*s);
    if (links.empty()) {
        ui::sdf::box(c, l.list, false, alpha);
        ui::sdf::label(c, r.x + 22*s, l.list.y + 24*s, 16, kDim,
            tr("当前没有可查看的关联。", "No visible links for this entry."), r.w - 44*s);
        return;
    }
    const int n = int(links.size());
    const int first = list_first(affinity_cursor, n, l.capacity);
    for (int j = 0; j < l.capacity && first + j < n; ++j) {
        const auto &link = links[first + j];
        const auto box = l.row(j);
        const bool focus = first + j == affinity_cursor;
        ui::sdf::box(c, box, focus, alpha);
        if (link.partner) {
            const auto &partner = forward ? drivers[link.destination].name : blades[link.destination].name;
            ui::sdf::label(c, box.x + 16*s, box.y + 8*s, 16, focus ? kGold : kWhite, partner.get(en), box.w - 32*s);
            ui::sdf::label(c, box.x + 16*s, box.y + 34*s, 14, kDim,
                link.active ? tr("当前队伍搭档", "Active party partner") : tr("预设搭档", "Preset partner"), box.w - 32*s);
            continue;
        }
        const auto &a = index.affinity.rows[link.row];
        std::string title = forward ? node_label(a) : blades[link.destination].name.get(en) + "   /   " + node_label(a);
        if (free_view && !a.ability.get(en).empty()) title += "  " + a.ability.get(en);
        if (a.slot > 1) title += tr("  条件 ", "  Slot ") + std::to_string(a.slot);
        title += "    " + (a.stat ? stat_label(a.stat) : requirement_label(a.kind));
        const auto gates = gate_label(a, live_prog.valid && live_prog.in_game ? live_prog.scenario_flag : 0u);

        const auto *progress = live_prog.affinity(a);
        const bool counted = progress && progress->target && a.slot == 1 && progress->type == a.task_type;
        const float status_x = box.x + box.w - 184*s;
        const float text_width = box.w - 210*s;
        ui::sdf::label(c, box.x + 16*s, box.y + 8*s, 16, focus ? kGold : kWhite, title, text_width);
        ui::sdf::label(c, status_x, box.y + 8*s, 15, !progress ? kDim : progress->unlocked ? kMint : kCyan,
            !progress ? tr("状态未知", "Status unknown") :
            progress->unlocked ? tr("已解锁", "Unlocked") : tr("未解锁", "Locked"), 174*s);
        if (counted) {
            ui::sdf::label(c, status_x, box.y + 34*s, 14, kWhite,
                std::to_string(progress->current) + " / " + std::to_string(progress->target), 174*s);
        } else if (a.required) {
            ui::sdf::label(c, status_x, box.y + 34*s, 14, kDim,
                tr("要求  ", "Need  ") + std::to_string(a.required), 174*s);
        }
        std::string detail = gates;
        if (forward && link.destination != world::AffinityLink::none) {
            const auto &monster = index.entries[link.destination];
            if (!detail.empty()) detail += "   /   ";
            detail += monster.name.get(en);
            if (free_view) detail += "   ·   " + monster.area.get(en);
        }
        if (free_view && !a.description.get(en).empty()) {
            if (!detail.empty()) detail += "   /   ";
            detail += a.description.get(en);
        }
        if (detail.empty() && a.kind != world::Requirement::NoTask)
            detail = !a.purpose ? tr("未找到对应任务", "Task unavailable") :
            free_view ? tr("无详细说明", "Details unavailable") :
                        tr("防剧透已隐藏详情", "Details hidden by spoiler protection");
        const auto lines = ui::sdf::wrap_two_lines(c, 14, detail, text_width, en);
        ui::sdf::label(c, box.x + 16*s, box.y + 32*s, 14, kDim, lines.first, text_width);
        if (!lines.second.empty())
            ui::sdf::label(c, box.x + 16*s, box.y + 51*s, 14, kDim, lines.second, text_width);
    }
    std::string footer = std::to_string(affinity_cursor + 1) + " / " + std::to_string(n) +
        tr("    ↑↓ 选择    ←→ 翻页", "    Up/Down Select    Left/Right Page");
    if (mode != 3) {
        const bool has_progress = std::any_of(links.begin(), links.end(), [&](const auto &link) {
            return !link.partner && live_prog.affinity(index.affinity.rows[link.row]);
        });
        if (has_progress)
            footer += live_prog.in_game ? tr("    当前游戏 · 当前值 / 目标", "    Live · Current / Target")
                                        : tr("    存档 · 当前值 / 目标", "    Save · Current / Target");
        else footer += tr("    暂无节点进度", "    Node progress unavailable");
    }
    ui::sdf::label(c, r.x, l.action.y + 8*s, 14, kDim, footer, r.w - 208*s);
    const auto &selected_link = links[affinity_cursor];
    if (selected_link.destination != world::AffinityLink::none)
        ui::sdf::button(c, l.action, !forward ? tr("查看异刃  A", "View Blade  A") :
            selected_link.partner ? tr("查看御刃者  A", "View Driver  A") :
                                    tr("查看怪物  A", "View monster  A"), true, alpha, 14);
}
} // namespace xc2::guide::detail
