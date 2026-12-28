// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/xc2_guide_internal.h"
#include "xc2_nav_overlay.h"

namespace xc2::guide::detail {
namespace {
struct TalkLayout {
    Rect back, clear, body;
    int capacity;
    float pitch;
    TalkLayout(Rect r, float s)
        : back{r.x, r.y, 100 * s, 34 * s}, clear{r.x + r.w - 128 * s, r.y, 128 * s, 34 * s},
          body{r.x, r.y + 42 * s, r.w, r.h - 78 * s}, pitch(42 * s) {
        capacity = std::max(1, int(body.h / pitch));
    }
    Rect row(int i) const { return {body.x, body.y + i * pitch, body.w, pitch * .93f}; }
};
const world::Talk *find_talk(const world::Index &idx, uint32_t id) {
    for (const auto &t : idx.talks)
        if (t.id == id)
            return &t;
    return nullptr;
}
const world::Landmark *nearest(const world::Index &idx, const world::TalkSite &site,
                               const codex::LiveProgressSnapshot &progress, bool discovered) {
    const auto it = idx.landmarks.find(site.map);
    if (it == idx.landmarks.end())
        return nullptr;
    const world::Landmark *best = nullptr;
    float score = 0;
    for (const auto &lm : it->second) {
        if (discovered && (!lm.jump || !lm.landing || !progress.discovered(lm.row)))
            continue;
        const auto d = distance(site.point, discovered ? *lm.landing : lm.pos);
        if (!best || d < score) {
            best = &lm;
            score = d;
        }
    }
    return best;
}
uint32_t gallery_id(const world::Index &index, uint32_t id) {
    for (auto [gallery, playable] : index.affinity.alternate_chart)
        if (playable == id)
            return gallery;
    return id;
}
int other_form(int id) {
    switch (id) {
    case 2:
        return 1011;
    case 1011:
        return 2;
    case 1001:
        return 1002;
    case 1002:
        return 1001;
    case 1022:
        return 1050;
    case 1050:
        return 1022;
    default:
        return id;
    }
}
} // namespace

// -1 means there is insufficient evidence. Presence, ownership and being
// selected in a combat slot are distinct native predicates.
int WorldPanel::talk_gate(const world::TalkGate &g) const {
    if (!live_prog.valid || live_prog.is_torna || !g.id)
        return -1;
    if (g.type == 1 && g.high && live_prog.scenario_flag) {
        const auto sc = live_prog.scenario_flag;
        return sc >= g.low && sc <= g.high && !(g.except_low && sc >= g.except_low && sc <= g.except_high);
    }
    if (g.type == 2 && g.quest_flag >= 35840 && g.quest_flag < 35968) {
        const auto bit = g.quest_flag - 35840;
        const auto value = (live_prog.quest_words[bit / 16] >> (2 * (bit % 16))) & 3;
        return value >= g.low && value <= g.high;
    }
    if (g.type == 9) {
        const codex::AffinityProgress *found = nullptr;
        for (const auto *rows : {&index.affinity.rows, &index.affinity.field_requirements})
            for (const auto &a : *rows)
                if (a.set_id == g.id && a.level == g.low) {
                    if (auto p = live_prog.affinity(a)) {
                        if (found && found != p)
                            return -1;
                        found = p;
                    }
                }
        if (found)
            return found->unlocked;
    }
    if (g.type != 6 || (g.low != 0 && g.low != 5 && g.low != 6))
        return -1;
    auto check = [&](uint32_t id) -> int {
        if (id < 17)
            return live_prog.joined_drivers.contains(id);
        if (id < 1001 || id > 1050)
            return -1;
        const auto slot = id <= 1013 ? id - 1001 : id - 994;
        if (g.low == 5)
            return live_prog.talk_acquired[slot] != 0;
        if (g.low == 6) {
            const auto bond = live_prog.talk_bonds[slot];
            if (!bond)
                return 0;
            if (id > 1042 && id < 1050)
                return 1;
            if (live_prog.joined_drivers.contains(bond))
                return 1;
            return bond == 2 ? -1 : 0;
        }
        const auto owner = live_prog.talk_owners[slot];
        if (!owner || !live_prog.joined_drivers.contains(owner) || live_prog.talk_acquired[slot] == 2)
            return 0;
        return live_prog.talk_acquired[slot] != 0;
    };
    const int a = check(g.id), b = check(other_form(g.id));
    return a == 1 || b == 1 ? 1 : std::min(a, b);
}

bool WorldPanel::talk_visible(const world::Talk &t) const {
    if (free_view)
        return true;
    const int state = live_prog.talk_state(t.id);
    if (!t.checked || state < 0)
        return false;
    if (state == 2)
        return true;
    if (!live_prog.in_game || !live_prog.scenario_flag || !t.step(state))
        return false;
    const auto met = [&](const auto &g) { return talk_gate(g) == 1; };
    for (auto id : t.people) {
        bool visible = false;
        for (const auto &d : index.showcase.drivers)
            if (d.id == id && driver_unlock(d).unlocked)
                visible = true;
        for (const auto &b : index.showcase.blades)
            if (b.id == gallery_id(index, id) && blade_unlock(b).unlocked)
                visible = true;
        if (!visible)
            return false;
    }
    return (state || std::all_of(t.before.begin(), t.before.end(), met)) &&
           std::all_of(t.appearance.begin(), t.appearance.end(), met) &&
           std::all_of(t.interaction.begin(), t.interaction.end(), met);
}

uint32_t WorldPanel::linked_talk() const {
    if (mode != 4 || affinity_cursor < 0 || affinity_cursor >= int(links.size()))
        return 0;
    const auto &link = links[affinity_cursor];
    if (link.partner || link.row >= index.affinity.rows.size())
        return 0;
    const auto &node = index.affinity.rows[link.row];
    for (const auto &g : node.gates)
        if (g.talk) {
            const auto *t = find_talk(index, g.talk);
            if (t && talk_visible(*t))
                return t->id;
        }
    return 0;
}

void WorldPanel::open_talk(uint32_t id, uint32_t person) {
    save_page();
    mode = 7;
    talk_page = {person, id, 0};
    sync_studio_selection();
}

void WorldPanel::update_talk_route() {
    auto &plan = talk_route;
    const auto *t = loaded && talk_page.id ? find_talk(index, talk_page.id) : nullptr;
    const int state = live_prog.talk_state(talk_page.id);
    const auto *site = t ? t->step(state) : nullptr;
    if (!site || !map || field.torna() || !live_prog.in_game || !talk_visible(*t) ||
        !index.resources.contains(site->map)) {
        plan = {};
        return;
    }
    Point pos{};
    const bool local = map == site->map;
    const bool located_now = local && nav::field_position(map, pos.x, pos.y, pos.z) && world::valid(pos);
    if (!plan.matches(field.token, t->id, state, seen_state_rev) ||
        (located_now && (!plan.origin || distance(pos, *plan.origin) > 4.f))) {
        plan = {};
        plan.id = t->id;
        plan.state = state;
        plan.visit = field.token;
        plan.revision = seen_state_rev;
        std::vector<Point> starts;
        // Row zero represents walking from here, never a travel destination.
        if (located_now) {
            plan.origin = pos;
            starts.push_back(pos);
            plan.rows.push_back(0);
        }
        if (auto it = index.landmarks.find(site->map); it != index.landmarks.end()) {
            for (const auto &lm : it->second) {
                if (!lm.row || !lm.jump || !lm.landing)
                    continue;
                starts.push_back(*lm.landing);
                plan.rows.push_back(lm.row);
            }
        }
        plan.ticket = nav::request_landmark(index.resources.at(site->map), std::move(starts),
                                            {site->point}, false, site->map);
    }
    std::vector<nav::LandmarkEstimate> routes;
    bool stale = false;
    if (!plan.ticket || !nav::poll_landmarks(plan.ticket, routes, &stale))
        return;
    plan.ticket = 0;
    if (stale) {
        plan = {};
        return;
    }
    auto discovered = [&](uint32_t row) { return live_prog.discovered(row); };
    if (auto route = world::talk_approach(routes, plan.rows, discovered)) {
        plan.landing = plan.rows[route->index];
        plan.stage = route->stage;
        plan.action = route->action_key;
        plan.walk = !plan.landing;
        if (plan.walk)
            for (const auto &r : routes)
                if (r.index >= 0 && size_t(r.index) < plan.rows.size() && r.stage == plan.stage &&
                    r.action_key == plan.action && (r.kind == nav::RouteKind::Complete || r.kind == nav::RouteKind::Partial))
                    plan.approaches.push_back(plan.rows[r.index]);
    }
}

const world::Landmark *WorldPanel::talk_landing(const world::TalkSite &site) const {
    if (talk_route.landing && talk_route.matches(field.token, talk_page.id, live_prog.talk_state(talk_page.id),
                                                  seen_state_rev)) {
        if (auto it = index.landmarks.find(site.map); it != index.landmarks.end())
            for (const auto &lm : it->second)
                if (lm.row == talk_route.landing)
                    return &lm;
    }
    return map == site.map ? nullptr : nearest(index, site, live_prog, true);
}

std::vector<WorldPanel::TalkLine> WorldPanel::talk_lines() const {
    std::vector<TalkLine> lines;
    const bool en = ui::hub_english();
    using A = TalkAction;
    auto add = [&](std::string text, A action = A::Info, size_t key = 0, uint32_t color = kWhite) {
        lines.push_back({std::move(text), action, key, color});
    };
    auto status = [&](int state) {
        return state == 2   ? tr("已完成", "Complete")
               : state == 1 ? tr("已开启", "Opened")
               : state == 0 ? tr("未完成", "Incomplete")
                            : tr("状态未知", "Unknown");
    };
    if (!loaded) {
        add(failed ? tr("读取失败", "Load failed") : tr("加载中…", "Loading…"));
        return lines;
    }
    if (!talk_page.id) {
        for (const auto &t : index.talks) {
            const bool visible = talk_visible(t);
            if (talk_page.person &&
                (!visible || (std::none_of(t.people.begin(), t.people.end(),
                                           [&](auto id) { return gallery_id(index, id) == talk_page.person; }) &&
                              std::none_of(t.nodes.begin(), t.nodes.end(), [&](auto j) {
                                  return gallery_id(index, index.affinity.rows[j].blade) == talk_page.person;
                              }))))
                continue;
            if (!visible) {
                std::string hint = tr("？？？    ·    防剧透", "???    ·    Hidden");
                std::set<uint32_t> types;
                for (const auto *list : {&t.before, &t.appearance, &t.interaction})
                    for (const auto &g : *list)
                        types.insert(g.type);
                if (types.contains(1))
                    hint += tr("    主线", "    Story");
                if (types.contains(2))
                    hint += tr("    任务", "    Quest");
                if (types.contains(9))
                    hint += tr("    牵绊", "    Affinity");
                if (types.contains(6))
                    hint += tr("    队伍", "    Party");
                add(hint, A::Info, 0, kDim);
                continue;
            }
            const int state = live_prog.talk_state(t.id);
            const auto *step = t.step(state);
            std::string name = t.name.get(en);
            if (step)
                name += "     /     " + step->area.get(en);
            add(std::string(status(state)) + "     " + name, A::Open, t.id, state == 2 ? kMint : kWhite);
        }
        if (lines.empty())
            add(tr("暂无可查看的对话", "No visible Heart-to-Hearts"));
        return lines;
    }
    const auto *p = find_talk(index, talk_page.id);
    if (!p || !talk_visible(*p)) {
        add(tr("防剧透已隐藏此页", "Hidden by spoiler protection"));
        return lines;
    }
    const auto &t = *p;
    const int state = live_prog.talk_state(t.id);
    const auto *step = t.step(state);
    const bool current = talk_route.matches(field.token, t.id, state, seen_state_rev);
    const auto *landing = step ? talk_landing(*step) : nullptr;
    const bool hidden = landing && !free_view && !live_prog.discovered(landing->row);
    auto destination = [&](const world::TalkSite &site) {
        auto result = site.area.get(en);
        if (!site.map)
            return std::string(tr("地点待确认", "Location unknown"));
        if (!site.inn.cn.empty())
            result += "  ›  " + site.inn.get(en);
        else if (&site == step && current && talk_route.walk) {
            const auto *lm = nearest(index, site, live_prog, !free_view);
            const auto &rows = talk_route.approaches;
            if (lm && std::find(rows.begin(), rows.end(), lm->row) != rows.end())
                result = world::format_landmark_path(site.area, *lm, en) + tr(" 附近", " vicinity");
            else
                result += tr("  ›  从当前位置出发", "  ›  From here");
        }
        else if (&site == step && landing && !hidden && current && talk_route.landing)
            result = world::format_landmark_path(site.area, *landing, en) + tr(" 出发", " approach");
        else if (&site == step && hidden)
            result += tr("  ›  地标未发现", "  ›  Undiscovered landmark");
        else if (auto lm = nearest(index, site, live_prog, !free_view))
            result = world::format_landmark_path(site.area, *lm, en) + tr(" 附近", " vicinity");
        return result;
    };
    if (step && map && !field.torna() && live_prog.in_game) {
        const auto *lm = landing;
        const bool travel = map != step->map || lm;
        std::string target = step == &t.first ? tr("前置接待人", "Host")
                             : !step->inn.cn.empty() ? tr("留宿", "Inn")
                                                    : tr("对话触发点", "Talk site");
        target += travel ? tr("  ·  跳跃旅行  ›  ", "  ·  Skip Travel  ›  ") : "  ›  ";
        target += lm ? world::format_landmark_path(step->area, *lm, en) : destination(*step);
        if (current && talk_route.ticket)
            add(tr("正在检查步行路线和旅行落点…", "Checking routes and travel points…"), A::Info, 0, kDim);
        else if (hidden)
            add(tr("通路所在的地标尚未发现", "The approach landmark is undiscovered"), A::Info, 0, kAmber);
        else if (lm && !live_prog.discovered(lm->row))
            add(std::string(tr("请先发现地标  ›  ", "Discover first  ›  ")) + lm->name.get(en), A::Info, 0, kAmber);
        else
            add(std::move(target), A::Route, t.id, kCyan);
        if (current && !hidden && talk_route.stage != nav::Stage::None) {
            auto it = index.talk_actions.find(talk_route.action);
            if (it != index.talk_actions.end())
                add(std::string(tr("途经  ·  ", "Via  ·  ")) + it->second.get(en), A::Info, 0, kGold);
            add(tr("先跟随路线到机关，使用后自动续线", "Follow the route to the field action. Use it to resume."),
                A::Info, 0, kCyan);
        }
    } else if (state < 0 && live_prog.valid && !live_prog.is_torna)
        add(tr("原生未计入完成，当前阶段待确认", "Not counted as complete. Stage unknown."), A::Info, 0, kDim);
    else
        add(status(state), A::Info, 0, state == 2 ? kMint : kDim);
    auto person = [&](uint32_t id) -> TalkLine {
        id = gallery_id(index, id);
        const auto &sc = index.showcase;
        for (size_t i = 0; i < sc.drivers.size(); ++i)
            if (sc.drivers[i].id == id && driver_unlock(sc.drivers[i]).unlocked)
                return {sc.drivers[i].name.get(en), A::Driver, i, kCyan};
        for (size_t i = 0; i < sc.blades.size(); ++i)
            if (sc.blades[i].id == id && blade_unlock(sc.blades[i]).unlocked)
                return {sc.blades[i].name.get(en), A::Blade, i, kCyan};
        return {tr("相关人物", "Character")};
    };
    auto gates = [&](const auto &items, const std::string &kind) {
        for (const auto &g : items) {
            const int ok = talk_gate(g);
            std::string s = kind + "    ";
            TalkLine jump{};
            if (g.type == 1) {
                s += tr("主线 第 ", "Story Ch. ") + std::to_string(g.low / 1000) + tr(" 章起  ·  ", "  ·  ") +
                     std::to_string(g.low) + "–" + std::to_string(g.high);
                if (live_prog.valid && !live_prog.is_torna)
                    s += tr("  当前 ", "  Current ") + std::to_string(live_prog.scenario_flag);
                if (g.except_low)
                    s += tr("  排除 ", "  Except ") + std::to_string(g.except_low) + "–" +
                         std::to_string(g.except_high);
            } else if (g.type == 6) {
                jump = person(g.id);
                s += g.low == 0   ? tr("在队  ·  ", "Party  ·  ")
                     : g.low == 5 ? tr("已取得  ·  ", "Recruited  ·  ")
                                  : tr("搭档条件  ·  ", "Partner check  ·  ");
                s += jump.text;
            } else if (g.type == 9) {
                for (const auto &a : index.affinity.rows)
                    if (a.set_id == g.id && a.level == g.low) {
                        jump = person(a.blade);
                        break;
                    }
                s += jump.text + tr("  牵绊 Lv. ", "  Affinity Lv. ") + std::to_string(g.low);
            } else if (g.type == 2)
                s += tr("任务  ·  ", "Quest  ·  ") + g.name.get(en) + tr("  阶段 ", "  Stage ") +
                     std::to_string(g.low) + "–" + std::to_string(g.high);
            else
                s += tr("附加条件", "Additional requirement");
            add(s + (ok == 1   ? tr("    已满足", "    Met")
                     : ok == 0 ? tr("    未满足", "    Unmet")
                               : tr("    待确认", "    Unknown")),
                jump.action, jump.key,
                ok == 1   ? kMint
                : ok == 0 ? kAmber
                          : kDim);
        }
    };
    if (t.staged) {
        add(std::string(state >= 1 ? tr("① 已开启  ·  ", "1  Opened  ·  ") : tr("① 先到访  ·  ", "1  Visit  ·  ")) +
                destination(t.first),
            A::Info, 0, kGold);
        if (state == 0)
            add(tr("与旅店或住处的接待人交谈后，回到本页即可导航至对话触发点",
                   "Speak to the host, then return here to navigate to the talk site."),
                A::Info, 0, kCyan);
        gates(t.before, tr("前置", "First"));
    }

    if (!t.staged || state > 0 || free_view) {
        add(std::string(t.staged ? "②  " : "") +
                (!t.final.inn.cn.empty() ? tr("留宿  ·  ", "Stay overnight  ·  ")
                                         : tr("触发点  ·  ", "Talk  ·  ")) +
                destination(t.final),
            A::Info, 0, kGold);
        if (!t.final.inn.cn.empty())
            gates(t.before, tr("留宿", "Inn"));
        if (t.final.inn.cn.empty())
            gates(t.appearance, tr("出现", "Appear"));
        if (t.final.inn.cn.empty() || t.before.empty())
            gates(t.interaction, tr("互动", "Interact"));
    } else
        add(tr("② 完成前置后查看正式地点", "2  Finish the first step to reveal the talk site"), A::Info, 0, kDim);
    for (auto row : t.nodes) {
        const auto &node = index.affinity.rows[row];
        auto who = person(node.blade);
        if (who.action != A::Blade)
            continue;
        const auto chart = index.affinity.chart_for(index.showcase.blades[who.key].id, [&](auto id) {
            return live_prog.valid && live_prog.charts.contains(id);
        });
        if (chart != node.blade)
            continue;
        add(tr("牵绊环  ›  ", "Chart  ›  ") + who.text + "    " + node_label(node), A::Node, row, kCyan);
    }
    if (free_view && !t.nodes.empty()) {
        auto note = index.affinity.rows[t.nodes.front()].description.get(en);
        if (auto pos = note.find("[ML:Dash ]"); pos != std::string::npos)
            note.replace(pos, 10, "—");
        if (!note.empty())
            add(note, A::Info, 0, kDim);
    }
    return lines;
}

bool WorldPanel::input_talks(const Event &e, Rect r, float s) {
    TalkLayout l(r, s);
    auto click = [&](Rect a) {
        return e.mouse_click && e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, a);
    };
    const bool materials = mode == 2;
    if (e.cancel || ((!materials || material_page.id) && click(l.back))) {
        if (materials && history.empty()) {
            if (!material_page.id) return false;
            material_page = {};
            return true;
        }
        if (history.empty()) {
            if (talk_page.id || talk_page.person) {
                talk_page = {};
                return true;
            }
            return false;
        }
        restore_page();
        return true;
    }
    if (e.action_x || click(l.clear)) {
        if (nav::clear_collection_pin())
            ui::push_toast(tr("已取消导航", "Pin cleared"), "");
        return false;
    }
    if (materials && !material_page.id &&
        (e.action_y || click({r.x, r.y, 110 * s, 34 * s}))) {
        material_page.filter = (material_page.filter + 1) % 4;
        material_page.cursor = 0;
        return false;
    }
    const auto lines = materials ? material_lines() : talk_lines();
    const int n = int(lines.size());
    if (!n)
        return false;
    auto &cursor = materials ? material_page.cursor : talk_page.cursor;
    if (materials) cursor = material_cursor(lines);
    const int first = list_first(cursor, n, l.capacity);
    cursor = std::clamp(cursor + int(e.down) - int(e.up) + (e.mouse_wheel_y < 0) - (e.mouse_wheel_y > 0) +
                            (int(e.right) - int(e.left)) * l.capacity,
                        0, n - 1);
    bool open = e.confirm;
    for (int i = 0; i < l.capacity && first + i < n; ++i)
        if (click(l.row(i))) {
            cursor = first + i;
            open = true;
        }
    if (materials && (open || e.up || e.down || e.left || e.right || e.mouse_wheel_y))
        material_page.focus = lines[cursor].action == TalkAction::Site ? lines[cursor].key : size_t(-1);
    if (!open)
        return false;
    const auto &line = lines[cursor];
    using A = TalkAction;
    if (line.action == A::Material) open_material(uint32_t(line.key));
    else if (line.action == A::Monster) jump_to_monster_entry(line.key);
    else if (line.action == A::Quest) open_quest(uint32_t(line.key));
    else if (line.action == A::Shop) open_shop(uint32_t(line.key));
    else if (line.action == A::Site) {
        save_page();
        material_page.site = line.key;
        material_page.cursor = 0;
    } else if (line.action == A::Pin) route_material();
    else if (line.action == A::Open)
        open_talk(uint32_t(line.key));
    else if (line.action == A::Route) {
        if (auto t = find_talk(index, uint32_t(line.key)))
            route_talk(*t);
    } else if (line.action == A::Driver) {
        save_page();
        mode = 3;
        driver_scope = 0;
        filter_drivers();
        driver_selected = int(line.key);
        sync_studio_selection();
    } else if (line.action == A::Blade || line.action == A::Node) {
        size_t blade = line.key;
        if (line.action == A::Node) {
            const auto id = gallery_id(index, index.affinity.rows[line.key].blade);
            const auto &all = index.showcase.blades;
            auto it = std::find_if(all.begin(), all.end(), [&](const auto &b) { return b.id == id; });
            if (it == all.end())
                return false;
            blade = size_t(it - all.begin());
        }
        save_page();
        mode = 4;
        blade_group_filter = -1;
        blade_role_filter = 0;
        filter_blades();
        blade_selected = int(blade);
        if (line.action == A::Node) {
            affinity_cursor = 0;
            build_links();
            auto it = std::find_if(links.begin(), links.end(), [&](auto &link) { return link.row == line.key; });
            if (it == links.end()) {
                restore_page();
                return false;
            }
            affinity_cursor = int(it - links.begin());
        }
        sync_studio_selection();
    }
    return false;
}

void WorldPanel::draw_talks(const Canvas &c, Rect r, float alpha) const {
    const float s = c.scale;
    TalkLayout l(r, s);
    const bool materials = mode == 2;
    const auto lines = materials ? material_lines() : talk_lines();
    const int n = int(lines.size()), cursor = std::clamp(materials ? material_cursor(lines) : talk_page.cursor, 0, std::max(0, n - 1));
    std::string heading = tr("牵绊对话", "Heart-to-Hearts");
    const auto *t = find_talk(index, talk_page.id);
    if (t && talk_visible(*t)) {
        heading += "    /    " + t->name.get(ui::hub_english());
        const auto state = live_prog.talk_state(t->id);
        if (state == 0 || state == 1)
            heading += t->staged ? (state ? tr("    第 2 步", "    Step 2") : tr("    第 1 步", "    Step 1"))
                                 : tr("    未完成", "    Incomplete");
    } else if (talk_page.person)
        heading += tr("    /    人物关联", "    /    Character links");
    else if (live_prog.valid && !live_prog.is_torna) {
        const auto done = std::count_if(index.talks.begin(), index.talks.end(),
                                        [&](auto &item) { return live_prog.talk_state(item.id) == 2; });
        heading += tr("     已完成 ", "     Complete ") + std::to_string(done) + " / " +
                   std::to_string(index.talks.size());
    }
    if (materials) {
        heading = tr("全局素材", "Materials");
        const auto it = index.materials.find(material_page.id);
        if (it != index.materials.end() && material_visible(it->second))
            heading += "    /    " + world::format_material_name(it->second, ui::hub_english());
        if (material_page.id && material_page.site == size_t(-1) && material_routes.ticket)
            heading += tr("   ·   路线核对中", "   ·   Checking routes");
        if (!material_page.id)
            ui::sdf::button(c, {r.x, r.y, 110 * s, 34 * s},
                material_page.filter == 1 ? tr("本区  Y", "Local  Y") :
                material_page.filter == 2 ? tr("掉落  Y", "Drops  Y") :
                material_page.filter == 3 ? tr("打捞  Y", "Salvage  Y") : tr("全部  Y", "All  Y"), false, alpha, 14);
    }
    if (!history.empty() || (materials ? material_page.id : talk_page.id || talk_page.person))
        ui::sdf::button(c, l.back, tr("返回  B", "Back  B"), false, alpha, 14);
    ui::sdf::button(c, l.clear, tr("取消导航  X", "Clear pin  X"), false, alpha, 13);
    ui::sdf::label(c, r.x + 112 * s, r.y + 5 * s, 18, kGold, heading, r.w - 250 * s);
    const int first = list_first(cursor, n, l.capacity);
    for (int j = 0; j < l.capacity && first + j < n; ++j) {
        const auto &line = lines[first + j];
        const auto box = l.row(j);
        const bool focus = first + j == cursor;
        if (line.action == TalkAction::Route || line.action == TalkAction::Pin) {
            const float width = std::min(box.w, (ui::hub_english() ? 252.f : 172.f) * s);
            const std::string label = materials ? tr("导航至此处", "Navigate to site") : tr("导航至当前步骤", "Navigate to current step");
            ui::sdf::button(c, {box.x, box.y, width, box.h}, focus ? "A   " + label : label, focus, alpha, 15);
            if (box.w > width + 24 * s)
                ui::sdf::label(c, box.x + width + 12 * s, box.y + 8 * s, 15, kCyan, line.text,
                               box.w - width - 18 * s);
            continue;
        }
        ui::sdf::box(c, box, focus, alpha);
        const bool linked = line.action != TalkAction::Info;
        ui::sdf::label(c, box.x + 14 * s, box.y + 8 * s, 15, focus ? kGold : line.color, line.text, box.w - 66 * s);
        if (linked)
            ui::sdf::label(c, box.x + box.w - 40 * s, box.y + 8 * s, 15, kCyan, focus ? "A" : "›", 36 * s);
    }
    const std::string footer =
        std::to_string(cursor + 1) + " / " + std::to_string(n) +
        tr("    ↑↓ 选择    ←→ 翻页", "    Up/Down Select    Left/Right Page") +
        (materials && n && lines[cursor].action == TalkAction::Pin ? tr("    A 导航", "    A Navigate") : n && lines[cursor].action == TalkAction::Route
             ? tr("    A 导航至当前步骤", "    A Navigate to current step")
             : tr("    A 打开", "    A Open"));
    if (materials && material_page.id && material_page.site == size_t(-1) &&
        index.materials.contains(material_page.id) && material_visible(index.materials.at(material_page.id))) {
        const auto hint = std::to_string(cursor + 1) + " / " + std::to_string(n) +
            tr("    A 查看    ←→ 翻页    优先通路与环境，再看是否需旅行、步行距离和权重",
               "    A Open    ←→ Page    By route, conditions, travel, walk length, then weight");
        ui::sdf::label(c, r.x, r.y + r.h - 26 * s, 14, kDim, hint, r.w);
    } else
        ui::sdf::label(c, r.x, r.y + r.h - 26 * s, 14, kDim, footer, r.w);
}

void WorldPanel::route_talk(const world::Talk &t) {
    const auto latest = saves::codex_progress_snapshot();
    const int state = latest.talk_state(t.id);
    const auto *site = t.step(state);
    const auto session = saves::travel_session();
    if (!site || !session || !latest.in_game || latest.talk_state(t.id) != live_prog.talk_state(t.id) ||
        latest.scenario_flag != live_prog.scenario_flag || !talk_visible(t) || !map || field.torna() ||
        saves::codex_field().token != field.token || !index.resources.contains(site->map)) {
        ui::push_toast(tr("请重新核对对话状态", "Refresh talk progress"), "");
        return;
    }
    const auto *lm = talk_landing(*site);
    if (!talk_route.matches(field.token, t.id, state, seen_state_rev) || talk_route.ticket ||
        (lm && !latest.discovered(lm->row))) {
        ui::push_toast(tr("请稍候，正在核对路线", "Checking route. Try again shortly."), "");
        return;
    }
    if (map == site->map && !lm) {
        const auto p = site->point;
        if (nav::pin_world(field.token, index.resources.at(map), p.x, p.y, p.z, t.name.cn, t.name.en)) {
            if (journey.reservation) {
                nav::cancel_world_reservation(journey.reservation);
                journey = {};
            }
            ui::push_toast(tr("已钉选当前步骤", "Current step pinned"), t.name.get(ui::hub_english()));
            ui::close_quick_hub();
        } else
            ui::push_toast(tr("当前点暂时无法导航", "Cannot pin this step"), "");
        return;
    }
    if (journey.reservation)
        nav::cancel_world_reservation(journey.reservation);
    journey = {};
    journey.serial = ++travel_serial_seq;
    journey.session = session;
    journey.visit = field.token;
    journey.map = site->map;
    journey.talk = t.id;
    journey.talk_state = state;
    journey.reservation = nav::reserve_world_pin("待抵达 · " + t.name.cn, xc2::ui::loc("Pending · ") + t.name.en);
    saves::TravelRequest req{};
    req.visit = field.token;
    req.serial = journey.serial;
    req.target_map = site->map;
    if (lm) {
        req.landmark_row = lm->row;
        req.menu_group = lm->menuGroup;
        req.jump_id = lm->jump;
        req.msg_id = lm->msgId;
        req.auto_confirm = true;
    }
    ui::push_toast(tr("请在原生地图确认旅行", "Confirm travel on the game map"), site->area.get(ui::hub_english()));
    ui::close_quick_hub();
    if (!saves::request_travel_target(req)) {
        nav::cancel_world_reservation(journey.reservation);
        journey = {};
    } else {
        talk_session = session;
        talk_session_id = t.id;
        material_session = 0; material_session_id = 0;
        shop_session = 0; shop_session_id = 0;
        quest_session = 0; quest_session_uid = 0; quest_session_comm = 0;
    }
}
} // namespace xc2::guide::detail
