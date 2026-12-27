// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/xc2_guide_internal.h"

namespace xc2::guide::detail {
namespace {
struct LinkLayout {
    Rect back, list, action, secondary, details;
    float pitch;
    int capacity;
    LinkLayout(Rect r, float s) {
        back = {r.x, r.y, 114*s, 34*s};
        list = {r.x, r.y + 54*s, r.w, r.h - 112*s};
        action = {r.x + r.w - 196*s, r.y + r.h - 38*s, 196*s, 36*s};
        secondary = {action.x - 166*s, action.y, 156*s, 36*s};
        details = {r.x + r.w - 156*s, r.y, 156*s, 34*s};
        pitch = 82*s;
        capacity = std::max(1, int(list.h / pitch));
    }
    Rect row(int j) const { return {list.x, list.y + j*pitch, list.w, pitch*.93f}; }
};

enum class LinkAct { None, Dest, Material, Pouch, Talk, Quest };

struct LinkActionPlan {
    LinkAct primary = LinkAct::None;
    uint32_t primary_id = 0;
    LinkAct secondary = LinkAct::None;
    uint32_t secondary_id = 0;
};

LinkActionPlan plan_link_actions(size_t dest, uint32_t mat, uint32_t pouch, uint32_t talk, uint32_t quest) {
    LinkActionPlan p{};
    auto push = [&](LinkAct a, uint32_t id) {
        if (p.primary == LinkAct::None) {
            p.primary = a;
            p.primary_id = id;
        } else if (p.secondary == LinkAct::None) {
            p.secondary = a;
            p.secondary_id = id;
        }
    };
    if (dest != world::AffinityLink::none) push(LinkAct::Dest, 0);
    if (mat) push(LinkAct::Material, mat);
    if (pouch) push(LinkAct::Pouch, pouch);
    if (talk) push(LinkAct::Talk, talk);
    if (quest) push(LinkAct::Quest, quest);
    return p;
}

} // namespace
std::string node_label(const world::AffinityNode &a) {
    std::string label = a.role == 0 ? tr("关键牵绊", "Key Affinity") :
                        a.role <= 3 ? tr("必杀技 ", "Special ") :
                        a.role <= 6 ? tr("战斗技能 ", "Battle Skill ") : tr("场景技能 ", "Field Skill ");
    if (a.role) label += std::to_string((a.role - 1) % 3 + 1);
    return label + " Lv. " + std::to_string(a.level);
}
namespace {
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
    case R::Chart: return tr("牵绊环等级", "Affinity Chart level");
    case R::Party: return tr("队伍编成", "Party composition");
    case R::Craft: return tr("用手艺制作全部可制作的道具", "Craft every available item");
    case R::MercRank: return tr("提升佣兵团等级", "Raise Merc Group level");
    case R::MercMission: return tr("完成佣兵团任务", "Complete a Merc Mission");
    case R::Development: return tr("提升地区发展度", "Raise development level");
    case R::Unique: return tr("讨伐不同种类的珍稀种", "Defeat different Unique Monsters");
    case R::Delivery: return tr("填满食物箱", "Fill a food box");
    case R::Dig: return tr("在各地采掘", "Excavate at different sites");
    case R::Deeds: return tr("积累善行", "Perform good deeds");
    case R::Visit: return tr("与同伴前往指定地点", "Visit a location with allies");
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

struct Conditions {
    std::string pending, other, met;
    bool unresolved = false;
};

Conditions explain(const world::AffinityIndex &index, const world::AffinityNode &node,
                   const codex::LiveProgressSnapshot &progress) {
    Conditions out;
    const auto *self = progress.affinity(node);
    if (self && self->unlocked) return out;
    auto append = [](std::string &dst, const std::string &label) {
        if (dst.find(label) != std::string::npos) return;
        if (!dst.empty()) dst += "   /   ";
        dst += label;
    };
    for (const auto &g : node.gates) {
        if (g.objective && g.kind == node.kind && g.kind != world::Requirement::Unknown) continue;
        if (g.story()) {
            const auto scenario = progress.scenario_flag;
            if (!progress.valid || !progress.in_game || !scenario ||
                (scenario >= 11000) != (g.minimum >= 11000)) {
                append(out.other, tr("主线进度", "Story progress"));
            } else if (scenario < g.minimum) {
                std::string next = tr("推进主线", "Advance the story");
                if (g.minimum < 11000 && scenario / 1000 < g.minimum / 1000)
                    next += tr("至第 ", " to Chapter ") + std::to_string(g.minimum / 1000) + tr(" 章", "");
                append(out.pending, next);
            } else if (g.excluded(scenario)) {
                append(out.pending, tr("当前主线阶段除外", "Excluded at this story stage"));
            } else if (scenario > g.maximum) {
                append(out.pending, tr("已超出主线条件范围", "Past the story window"));
            } else append(out.met, tr("主线进度", "Story progress"));
        } else if (g.kind == world::Requirement::Chart) {
            const auto *need = index.prerequisite(node, g);
            const auto *state = need ? progress.affinity(*need) : nullptr;
            const auto label = need ? node_label(*need) :
                tr("其他牵绊节点 Lv. ", "Other affinity node Lv. ") + std::to_string(g.minimum);
            if (state && state->unlocked) append(out.met, label);
            else if (state) append(out.pending, tr("先解锁", "Unlock ") + label);
            else append(out.other, label);
        } else if (g.kind != world::Requirement::Unknown) {
            auto label = requirement_label(g.kind);
            if (g.minimum) label += " " + std::to_string(g.minimum);
            append(out.other, label);
        } else out.unresolved = true;
    }
    return out;
}
} // namespace

void WorldPanel::reset_pages() {
    restore_landmark = 0;
    history.clear();
    talk_page = {};
    talk_session = 0; talk_session_id = 0;
    material_page = {};
    material_routes = {};
    material_session = 0; material_session_id = 0;
    shop_page = {};
    shop_route = {};
    shop_session = 0; shop_session_id = 0;
    quest_page = {};
    quest_route = {};
    quest_session = 0; quest_session_uid = 0; quest_session_comm = 0;
    links.clear();
    affinity_cursor = -1;
    affinity_detail = false;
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
        driver_stance, talk_page, affinity_detail, material_page, shop_page, quest_page});
    affinity_cursor = -1;
    affinity_detail = false;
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
    talk_page = p.talk;
    material_page = p.material;
    shop_page = p.shop;
    shop_route = {};
    quest_page = p.quest;
    quest_route = {};
    affinity_detail = p.detail;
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
        }, free_view, scenario, [&](const auto &node, const auto &gate) {
            const auto *need = a.prerequisite(node, gate);
            const auto *state = need ? live_prog.affinity(*need) : nullptr;
            return live_prog.in_game && state && state->unlocked;
        });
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
    if (links.empty() || links[affinity_cursor].partner) affinity_detail = false;
}

bool WorldPanel::input_links(const Event &e, Rect r, float s) {
    const LinkLayout l(r, s);
    auto clicked = [&](Rect rect) {
        return e.mouse_click && e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, rect);
    };
    const Rect talks{r.x + r.w - 292*s, r.y, 126*s, 34*s};
    if (!affinity_detail && (mode == 3 || mode == 4) && (e.action_y || clicked(talks))) {
        const auto person = mode == 3 ? index.showcase.drivers[visible_drivers[driver_selected]].id :
                                        index.showcase.blades[visible_blades[blade_selected]].id;
        open_talk(0, person);
        return false;
    }
    auto run_action = [&](LinkAct act, uint32_t id) -> bool {
        if (act == LinkAct::Material) { open_material(id); return true; }
        if (act == LinkAct::Pouch) { open_pouch(id); return true; }
        if (act == LinkAct::Talk) { open_talk(id); return true; }
        if (act == LinkAct::Quest) { open_quest(id); return true; }
        if (act == LinkAct::Dest && affinity_cursor >= 0 && size_t(affinity_cursor) < links.size()) {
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
            return true;
        }
        return false;
    };
    if (affinity_detail) {
        const size_t dest = (affinity_cursor >= 0 && size_t(affinity_cursor) < links.size())
                                ? links[affinity_cursor].destination : world::AffinityLink::none;
        const auto plan = plan_link_actions(dest, linked_material(), linked_pouch(), linked_talk(), linked_quest());
        if ((e.action_y || clicked(l.secondary)) && plan.secondary != LinkAct::None) {
            run_action(plan.secondary, plan.secondary_id);
            return false;
        }
        if ((e.confirm || clicked(l.action)) && plan.primary != LinkAct::None) {
            run_action(plan.primary, plan.primary_id);
            return false;
        }
        if (e.cancel || e.action_x || clicked(l.back) || clicked(l.details) || clicked(l.action) || e.confirm)
            affinity_detail = false;
        return e.cancel;
    }
    if (e.cancel || clicked(l.back)) { restore_page(); return true; }
    if (links.empty()) return false;
    if ((e.action_x || clicked(l.details)) && !links[affinity_cursor].partner) {
        affinity_detail = true;
        return false;
    }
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
    const auto plan = plan_link_actions(links[affinity_cursor].destination,
                                        linked_material(), linked_pouch(), linked_talk(), linked_quest());
    if (run_action(plan.primary, plan.primary_id)) return false;
    affinity_detail = true;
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
    ui::sdf::label(c, r.x + 132*s, r.y + 5*s, 19, kGold, heading, r.w - 434*s);
    if ((mode == 3 || mode == 4) && !affinity_detail)
        ui::sdf::button(c, {r.x+r.w-292*s,r.y,126*s,34*s}, tr("关联对话  Y", "Talks  Y"), false, alpha, 14);
    if (links.empty()) {
        ui::sdf::box(c, l.list, false, alpha);
        ui::sdf::label(c, r.x + 22*s, l.list.y + 24*s, 16, kDim,
            tr("当前没有可查看的关联。", "No visible links for this entry."), r.w - 44*s);
        return;
    }
    const auto &selected_link = links[affinity_cursor];
    if (!selected_link.partner) {
        ui::sdf::button(c, l.details, affinity_detail ? tr("列表  X", "List  X") : tr("条件详情  X", "Details  X"),
                        affinity_detail, alpha, 14);
    }
    auto action_label = [&](LinkAct act, bool is_detail, const char *key_suffix) -> std::string {
        switch (act) {
        case LinkAct::Material: return std::string(tr("素材来源  ", "Sources  ")) + key_suffix;
        case LinkAct::Pouch:    return std::string(tr("商铺来源  ", "Shop info  ")) + key_suffix;
        case LinkAct::Talk:     return std::string(tr("查看对话  ", "View talk  ")) + key_suffix;
        case LinkAct::Quest:    return std::string(tr("查看任务  ", "View quest  ")) + key_suffix;
        case LinkAct::Dest:
            if (!forward) return std::string(tr("查看异刃  ", "View Blade  ")) + key_suffix;
            return std::string(selected_link.partner ? tr("查看御刃者  ", "View Driver  ")
                                                     : tr("查看怪物  ", "View monster  ")) + key_suffix;
        default:
            return std::string(is_detail ? tr("返回列表  ", "Back to list  ")
                                         : tr("条件详情  ", "Details  ")) + key_suffix;
        }
    };
    const auto plan = plan_link_actions(selected_link.destination,
                                        linked_material(), linked_pouch(), linked_talk(), linked_quest());
    if (affinity_detail && !selected_link.partner) {
        const auto &node = index.affinity.rows[selected_link.row];
        const auto *state = live_prog.affinity(node);
        const auto info = explain(index.affinity, node, live_prog);
        ui::sdf::box(c, l.list, false, alpha);
        const float x = l.list.x + 22*s, width = l.list.w - 44*s;
        float y = l.list.y + 16*s;
        auto line = [&](const std::string &text, uint32_t color, float size = 16.f) {
            if (text.empty()) return;
            const auto lines = ui::sdf::wrap_two_lines(c, size, text, width, en);
            for (const auto *part : {&lines.first, &lines.second}) {
                if (part->empty() || y + 23*s > l.list.y + l.list.h) continue;
                ui::sdf::label(c, x, y, size, color, *part, width);
                y += (size + 8)*s;
            }
            y += 6*s;
        };
        std::string title = node_label(node);
        if (free_view) title += "   " + node.ability.get(en);
        title += !state ? tr("    状态未知", "    Status unknown") :
                 state->unlocked ? tr("    已解锁", "    Unlocked") : tr("    未解锁", "    Locked");
        line(title, kGold, 19);
        line(info.pending, kCyan);
        std::string task = node.stat ? stat_label(node.stat) : requirement_label(node.kind);
        if (state && state->target && node.slot == 1 && state->type == node.task_type)
            task += "    " + std::to_string(state->current) + " / " + std::to_string(state->target);
        else if (node.required) task += tr("    要求 ", "    Need ") + std::to_string(node.required);
        line(task, kWhite);
        if (node.enemy_group) {
            std::string group = tr("组内目标共用讨伐进度", "Group targets share one counter");
            if (node.group_normal) group += tr(" · 不含珍稀种", " · Excludes Unique Monsters");
            if (node.group_unique) group += tr(" · 仅珍稀种", " · Unique Monsters only");
            line(group, kDim, 14);
        }
        if (forward && selected_link.destination != world::AffinityLink::none) {
            const auto &target = index.entries[selected_link.destination];
            line(target.name.get(en) + (free_view ? "   ·   " + target.area.get(en) : ""), kWhite);
        }
        if (!info.other.empty()) line(tr("相关条件  ", "Conditions  ") + info.other, kWhite);
        if (free_view) line(node.description.get(en), kWhite);
        else if (!node.description.get(en).empty())
            line(tr("防剧透已隐藏任务原文", "Spoiler protection hides the original task text"), kDim, 14);
        if (!info.met.empty()) line(tr("已满足  ", "Met  ") + info.met, kDim, 14);
        if (info.unresolved) line(tr("另有附加条件，具体要求尚未确认", "An additional condition is not yet identified"), kDim, 14);
        if (plan.secondary != LinkAct::None)
            ui::sdf::button(c, l.secondary, action_label(plan.secondary, true, "Y"), false, alpha, 14);
        ui::sdf::button(c, l.action, action_label(plan.primary, true, "A"), true, alpha, 14);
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
        if (a.enemy_group) title += tr(" · 敌人组", " · Group");
        const auto info = explain(index.affinity, a, live_prog);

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
        std::string detail = info.pending;
        if (!info.other.empty()) {
            if (!detail.empty()) detail += "   /   ";
            detail += info.other;
        }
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
        if (detail.empty() && !info.met.empty()) detail = tr("已满足  ", "Met  ") + info.met;
        const auto lines = ui::sdf::wrap_two_lines(c, 14, detail, text_width, en);
        ui::sdf::label(c, box.x + 16*s, box.y + 32*s, 14, info.pending.empty() ? kDim : kCyan, lines.first, text_width);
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
    ui::sdf::button(c, l.action, action_label(plan.primary, false, "A"), true, alpha, 14);
}
} // namespace xc2::guide::detail
