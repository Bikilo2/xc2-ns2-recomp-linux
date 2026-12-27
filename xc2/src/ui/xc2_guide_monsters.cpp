// SPDX-License-Identifier: GPL-3.0-or-later
// World Codex Monster Codex (mode 0), Reverse Drop Lookup (mode 1), and field/patrol navigation.
#include "ui/xc2_guide_internal.h"
#include "xc2_nav_overlay.h"

#include <cmath>
#include <cstdio>

namespace xc2::guide::detail {

void WorldPanel::rebuild_ordered_sites() {
    ordered_sites.clear();
    site_idx = 0;
    if (!count()) return;
    const auto &e = entry(selected);
    if (e.isUnique || e.sites.empty()) return;
    for (size_t i = 0; i < e.sites.size(); ++i) {
        if (!scope && !free_view && e.sites[i].story && !monster_unlock(e).unlocked) continue;
        ordered_sites.push_back(i);
    }
    if (ordered_sites.empty()) {
        for (size_t i = 0; i < e.sites.size(); ++i) ordered_sites.push_back(i);
    }
    if (local(e) && located) {
        std::stable_sort(ordered_sites.begin(), ordered_sites.end(), [&](size_t a, size_t b) {
            const auto &sa = e.sites[a], &sb = e.sites[b];
            const float da = sa.spawn ? distance(player, *sa.spawn) : 1e9f;
            const float db = sb.spawn ? distance(player, *sb.spawn) : 1e9f;
            return da < db;
        });
    }
}

const world::Site *WorldPanel::active_site() const {
    if (!count()) return nullptr;
    const auto &e = entry(selected);
    if (e.isUnique || ordered_sites.empty()) return nullptr;
    const size_t si = ordered_sites[std::clamp(site_idx, 0, static_cast<int>(ordered_sites.size()) - 1)];
    return &e.sites[si];
}

size_t WorldPanel::active_site_raw_index() const {
    if (ordered_sites.empty()) return 0;
    return ordered_sites[std::clamp(site_idx, 0, static_cast<int>(ordered_sites.size()) - 1)];
}

const std::vector<Point> &WorldPanel::active_route() const {
    static const std::vector<Point> kEmpty;
    if (!count()) return kEmpty;
    const auto &e = entry(selected);
    if (!e.isUnique) {
        const auto *s = active_site();
        return s ? s->route : kEmpty;
    }
    return e.route;
}

void WorldPanel::choose(int i) {
    restore_site = false;
    selected = count() ? std::clamp(i, 0, count() - 1) : 0;
    patrol = {};
    segment = 0;
    monster_drop_sel = 0;
    rebuild_ordered_sites();
    target = Target::Spawn;
    if (count()) {
        const auto &e = entry(selected);
        if (e.isUnique) {
            if (e.patrol)
                target = Target::Patrol;
            if (e.fieldEvidence < world::Evidence::Static && e.tomb)
                target = Target::Grave;
        } else {
            const auto *s = active_site();
            target = (s && s->patrol) ? Target::Patrol : Target::Spawn;
        }
    }
    sync_studio_selection();
}

void WorldPanel::update_patrol() {
    if (!count() || !located || target != Target::Patrol || segment)
        return;
    const auto &e = entry(selected);
    const auto &rt = active_route();
    if (!local(e) || rt.size() < 2)
        return;
    if (patrol.choices.empty() || distance(patrol.origin, player) > 4.f) {
        patrol = {};
        patrol.origin = player;
        patrol.choices = world::choices(rt, player);
        std::vector<Point> goals;
        for (auto p : patrol.choices)
            goals.push_back(world::along(rt[p.segment], rt[p.segment + 1], p.fraction));
        if (goals.empty())
            return;
        patrol.ticket = nav::request_patrol(e.resource, player, std::move(goals));
        patrol.pending = true;
    }
    int choice = -1;
    if (patrol.pending && nav::poll_patrol(patrol.ticket, choice, &patrol.observation)) {
        patrol.pending = false;
        patrol.connected = choice >= 0 && size_t(choice) < patrol.choices.size();
        patrol.pick = patrol.choices[patrol.connected ? choice : 0];
    }
}

std::optional<world::RoutePick> WorldPanel::route_pick() const {
    if (segment)
        return world::RoutePick{size_t(segment - 1), .5f};
    return located ? patrol.pick : std::nullopt;
}

std::optional<Point> WorldPanel::current() const {
    const auto &e = entry(selected);
    const auto pos = e.isUnique ? world::destination(e, target, map, field.torna(), route_pick())
                                : world::site_destination(e, active_site_raw_index(), map, field.torna(), route_pick());
    if (pos && !segment && target == Target::Patrol && patrol.observation) return patrol.observation;
    return pos;
}

const world::Landmark *WorldPanel::nearby(const world::Entry &e, std::optional<Point> pos,
                                          const std::vector<Point> *route_override) const {
    auto it = index.landmarks.find(e.map);
    if (it == index.landmarks.end())
        return nullptr;
    const world::Landmark *best = nullptr;
    float score = 1e9f;
    for (const auto &lm : it->second) {
        if (!free_view && !live_prog.discovered(lm.row)) continue;
        auto consider = [&](Point p) {
            const auto cost = distance(p, lm.pos) + std::abs(p.y - lm.pos.y);
            if (cost < score) {
                score = cost;
                best = &lm;
            }
        };
        if (pos)
            consider(*pos);
        else if (route_override)
            for (auto p : *route_override)
                consider(p);
        else if (target == Target::Patrol)
            for (auto p : e.route)
                consider(p);
    }
    return best;
}

bool WorldPanel::entry_visible_in_scope(const world::Entry &e) const {
    if (!scope) {
        if (!local(e)) return false;
        return !e.story || free_view || monster_unlock(e).unlocked;
    }
    return e.torna == (scope == 2);
}

void WorldPanel::filter_drops(uint32_t prefer_item_id) {
    const uint32_t keep = prefer_item_id
                              ? prefer_item_id
                              : (!visible_drops.empty() ? index.drops[visible_drops[drop_selected]].itemId : 0u);
    visible_drops.clear();
    int match = 0;
    for (size_t di = 0; di < index.drops.size(); ++di) {
        const auto &de = index.drops[di];
        if (drop_kind_filter >= 0 && static_cast<int>(de.kind) != drop_kind_filter)
            continue;
        bool any_src = false;
        for (const auto &s : de.sources) {
            if (entry_visible_in_scope(index.entries[s.entryIndex])) {
                any_src = true;
                break;
            }
        }
        if (!any_src)
            continue;
        if (de.itemId == keep)
            match = static_cast<int>(visible_drops.size());
        visible_drops.push_back(di);
    }
    drop_selected = visible_drops.empty() ? 0 : std::clamp(match, 0, static_cast<int>(visible_drops.size()) - 1);
    rebuild_drop_sources();
}

void WorldPanel::rebuild_drop_sources() {
    visible_sources.clear();
    source_selected = 0;
    if (visible_drops.empty()) return;
    const auto &de = index.drops[visible_drops[drop_selected]];
    for (size_t si = 0; si < de.sources.size(); ++si) {
        if (entry_visible_in_scope(index.entries[de.sources[si].entryIndex]))
            visible_sources.push_back(si);
    }
    // Prefer local-map monsters first when browsing full rosters.
    std::stable_sort(visible_sources.begin(), visible_sources.end(), [&](size_t a, size_t b) {
        const bool la = local(index.entries[de.sources[a].entryIndex]);
        const bool lb = local(index.entries[de.sources[b].entryIndex]);
        return la > lb;
    });
}

void WorldPanel::filter(int next, uint32_t prefer_config) {
    const auto keep = prefer_config ? prefer_config : (count() ? entry(selected).config : 0u);
    scope = next;
    visible.clear();
    int match = 0;
    for (size_t i = 0; i < index.entries.size(); ++i) {
        const auto &e = index.entries[i];
        if (!entry_visible_in_scope(e))
            continue;
        if (roster_filter == 1 && !e.isUnique)
            continue;
        if (roster_filter == 2 && e.isUnique)
            continue;
        if (cat_filter >= 0 && e.stats.category != static_cast<uint8_t>(cat_filter))
            continue;
        if (e.config == keep)
            match = count();
        visible.push_back(i);
    }
    choose(match);
    filter_drops();
}

void WorldPanel::jump_to_drop_item(uint32_t item_id) {
    save_page();
    mode = 1;
    drop_kind_filter = -1;
    filter_drops(item_id);
    sync_studio_selection();
}

void WorldPanel::jump_to_monster_entry(size_t entry_idx) {
    if (entry_idx >= index.entries.size()) return;
    save_page();
    const auto &e = index.entries[entry_idx];
    mode = 0;
    roster_filter = 0;
    cat_filter = -1;
    detail_tab = 0;
    if (!entry_visible_in_scope(e)) {
        scope = e.torna ? 2 : 1;
    }
    filter(scope, e.config);
    // Configurations can have entries on several maps.
    const auto it = std::find(visible.begin(), visible.end(), entry_idx);
    if (it != visible.end() && *it != visible[selected]) choose(int(it - visible.begin()));
}

void WorldPanel::pin_direct_entry(const world::Entry &e) {
    if (!local(e)) {
        ui::push_toast(tr("请先前往目标区域", "Travel to the area first"),
                       e.area.get(ui::hub_english()));
        return;
    }
    std::optional<Point> pos;
    const char *tag_cn = " · 刷新区域";
    const char *tag_en = " · Spawn";
    if (e.isUnique) {
        Target t = e.patrol ? Target::Patrol : Target::Spawn;
        std::optional<world::RoutePick> pk;
        if (t == Target::Patrol && e.route.size() >= 2) {
            auto ch = located ? world::choices(e.route, player) : std::vector<world::RoutePick>{{0, 0.f}};
            if (!ch.empty()) pk = ch.front();
            tag_cn = " · 巡逻路段";
            tag_en = " · Patrol";
        }
        pos = world::destination(e, t, map, field.torna(), pk);
        if (!pos && e.tomb) {
            pos = world::destination(e, Target::Grave, map, field.torna());
            tag_cn = " · 再战墓碑";
            tag_en = " · Grave";
        }
    } else if (!e.sites.empty()) {
        size_t best_si = 0;
        float best_d = 1e9f;
        for (size_t i = 0; i < e.sites.size(); ++i) {
            if (!scope && !free_view && e.sites[i].story && !monster_unlock(e).unlocked) continue;
            const float d = (located && e.sites[i].spawn) ? distance(player, *e.sites[i].spawn) : float(i);
            if (d < best_d) {
                best_d = d;
                best_si = i;
            }
        }
        const auto &s = e.sites[best_si];
        std::optional<world::RoutePick> pk;
        if (s.patrol && s.route.size() >= 2) {
            auto ch = located ? world::choices(s.route, player) : std::vector<world::RoutePick>{{0, 0.f}};
            if (!ch.empty()) pk = ch.front();
            tag_cn = " · 巡逻路段";
            tag_en = " · Patrol";
        }
        pos = world::site_destination(e, best_si, map, field.torna(), pk);
    }
    if (!pos) {
        ui::push_toast(tr("暂时无法导航", "Cannot pin here"),
                       tr("请进入图鉴详情手动选择刷新点", "Open monster details to pick a site."));
        return;
    }
    const auto cn = e.name.cn + tag_cn;
    const auto en = e.name.en + tag_en;
    if (saves::codex_field().token != field.token ||
        !nav::pin_world(field.token, e.resource, pos->x, pos->y, pos->z, cn, en)) {
        ui::push_toast(tr("暂时无法导航", "Cannot pin here"),
                       tr("请先确认所在地图", "Check the current area."));
        return;
    }
    ui::push_toast(tr("已钉选图鉴目标", "Codex pin set"), ui::hub_english() ? en : cn);
    ui::close_quick_hub();
}

void WorldPanel::pin() {
    const auto &e = entry(selected);
    const auto pos = current();
    if (!pos) {
        if (!local(e))
            ui::push_toast(tr("请先前往目标区域", "Travel to the area first"),
                           e.area.get(ui::hub_english()));
        else if (target == Target::Patrol && !segment)
            ui::push_toast(tr("正在选择路段", "Finding a segment"),
                           tr("也可手动切换路段", "You can also select a segment manually."));
        return;
    }
    const bool grave = e.isUnique && target == Target::Grave;
    const bool moving = target == Target::Patrol;
    const bool nearby = moving && !segment && patrol.observation;
    const auto cn = e.name.cn + (grave ? " · 再战墓碑" : nearby ? " · 附近观察点" : moving ? " · 巡逻路段" : " · 刷新区域");
    const auto en = e.name.en + (grave ? " · Grave" : nearby ? " · Viewpoint" : moving ? " · Patrol" : " · Spawn");
    if (saves::codex_field().token != field.token ||
        !nav::pin_world(field.token, e.resource, pos->x, pos->y, pos->z, cn, en)) {
        ui::push_toast(tr("暂时无法导航", "Cannot pin here"),
                       tr("请先确认所在地图", "Check the current area."));
        return;
    }
    ui::push_toast(tr("已钉选图鉴目标", "Codex pin set"), ui::hub_english() ? en : cn);
    ui::close_quick_hub();
}

void WorldPanel::tick_monsters_and_drops() {
    if (mode == 1) {
        // Queue portraits for visible dropping monsters in Drop Lookup (skip locked spoilers).
        if (!visible_drops.empty()) {
            const auto &de = index.drops[visible_drops[drop_selected]];
            const int sbase = source_first(7);
            for (int j = sbase; j < std::min<int>(static_cast<int>(visible_sources.size()), sbase + 8); ++j) {
                const auto &row = index.entries[de.sources[visible_sources[j]].entryIndex];
                if (row.model.empty() || !monster_unlock(row).unlocked) continue;
                studio::ModelRequest preq{};
                preq.model_path = row.model;
                preq.motion_path = row.motion;
                preq.clip_suffix = "idle";
                preq.head_bone = row.headBone.empty() ? "JU_head" : row.headBone;
                preq.center_bone = row.centerBone;
                preq.key = studio::make_key(row.model);
                studio::queue_portrait_bake(preq);
            }
        }
    } else {
        // Bake portraits for visible window (skip locked spoilers; capped to avoid flooding queue).
        const int base = first(8);
        const int limit = std::min(count(), base + 12);
        for (int j = base; j < limit; ++j) {
            const auto &row = entry(j);
            if (row.model.empty() || !monster_unlock(row).unlocked) continue;
            studio::ModelRequest preq{};
            preq.model_path = row.model;
            preq.motion_path = row.motion;
            preq.clip_suffix = "idle";
            preq.head_bone = row.headBone.empty() ? "JU_head" : row.headBone;
            preq.center_bone = row.centerBone;
            preq.key = studio::make_key(row.model);
            studio::queue_portrait_bake(preq);
        }
    }
    tracking = nav::collection_pin_name();
    const bool was_located = located;
    located = map && nav::field_position(map, player.x, player.y, player.z) && world::valid(player);
    if (located && !was_located && count() && !entry(selected).isUnique) {
        const auto raw = active_site_raw_index();
        rebuild_ordered_sites();
        if (restore_site) {
            const auto match = std::find(ordered_sites.begin(), ordered_sites.end(), raw);
            if (match != ordered_sites.end()) site_idx = int(match - ordered_sites.begin());
            restore_site = false;
        } else {
            segment = 0;
            target = active_site() && active_site()->patrol ? Target::Patrol : Target::Spawn;
        }
    }
    if (!located)
        patrol = {};
    if (mode == 0)
        update_patrol();
}

bool WorldPanel::input_monsters_and_drops(const Event &e, const WorldLayout &w, const Layout &l, float s) {
    auto clicked = [&](Rect a) {
        return e.mouse_click && e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, a);
    };

    if (saves::codex_field().token != field.token)
        return false;
    if (e.action_x || (!tracking.empty() && clicked(w.clear))) {
        if (nav::clear_collection_pin())
            ui::push_toast(tr("已取消图鉴导航", "Codex pin cleared"),
                           tr("已恢复任务追踪", "Quest tracking restored"));
        tracking.clear();
        return false;
    }
    if (e.cancel && scope) {
        filter(0);
        return true;
    }
    if (!loaded)
        return false;
    for (int i = 0; i < 3; ++i) {
        if (clicked(w.scope[i]) || (e.action_y && i == (scope + 1) % 3)) {
            if (i != scope)
                filter(i);
            return false;
        }
    }

    const int wheel = (e.mouse_wheel_y < 0) - (e.mouse_wheel_y > 0);
    const bool detail = e.mouse_in_safe && e.mouse_x >= l.detail.x;

    // Mode 1: Reverse Drop Lookup -> Monster Codex / Map Navigation closure
    if (mode == 1) {
        if (!visible_drops.empty()) {
            const auto id = index.drops[visible_drops[drop_selected]].itemId;
            const bool can_mat = index.materials.contains(id) && material_visible(index.materials.at(id));
            const bool can_chip = !can_mat && index.shops.chips.contains(id) && chip_visible(index.shops.chips.at(id));
            if ((can_mat || can_chip) &&
                (e.toggle_hud_hide || (e.zoom_out && e.confirm) || clicked({l.detail.x + l.detail.w - 136*s, l.detail.y + 26*s, 120*s, 32*s}))) {
                if (can_mat) open_material(id);
                else open_chip(id);
                return false;
            }
        }
        if (clicked(w.cat_prev) || clicked(w.cat_next) || clicked(w.cat_box)) {
            const int dir = clicked(w.cat_prev) ? -1 : 1;
            drop_kind_filter = ((drop_kind_filter + 1 + dir + 7) % 7) - 1;
            filter_drops();
            return false;
        }
        if (visible_drops.empty()) return false;
        int di = std::clamp(drop_selected + int(e.down) - int(e.up) + (detail ? 0 : wheel),
                            0, static_cast<int>(visible_drops.size()) - 1);
        const int dbase = drop_first(w.drop_visible);
        for (int j = 0; j < w.drop_visible && dbase + j < static_cast<int>(visible_drops.size()); ++j) {
            if (clicked(w.drop_item_row(j))) di = dbase + j;
        }
        if (di != drop_selected) {
            drop_selected = di;
            rebuild_drop_sources();
            return false;
        }
        if (!visible_sources.empty()) {
            int si = std::clamp(source_selected + int(e.right) - int(e.left) + (detail ? wheel : 0),
                                0, static_cast<int>(visible_sources.size()) - 1);
            const int sbase = source_first(w.source_visible);
            for (int j = 0; j < w.source_visible && sbase + j < static_cast<int>(visible_sources.size()); ++j) {
                if (clicked(w.drop_source_row(l, j, s))) si = sbase + j;
            }
            source_selected = si;
            const auto &de = index.drops[visible_drops[drop_selected]];
            const size_t entry_idx = de.sources[visible_sources[source_selected]].entryIndex;
            const auto &me = index.entries[entry_idx];
            if (clicked(w.drop_inspect)) {
                jump_to_monster_entry(entry_idx);
                return false;
            }
            if (clicked(w.drop_pin) || e.confirm) {
                if (local(me) && monster_unlock(me).unlocked)
                    pin_direct_entry(me);
                else
                    jump_to_monster_entry(entry_idx);
                return false;
            }
        }
        return false;
    }

    // Mode 0: Full Monster Codex (Unique + Normal + 9 Categories + Stats + Drops)
    for (int i = 0; i < 3; ++i) {
        if (clicked(w.roster[i])) {
            if (roster_filter != i) {
                roster_filter = i;
                filter(scope);
            }
            return false;
        }
    }
    if (clicked(w.cat_prev) || clicked(w.cat_next) || clicked(w.cat_box)) {
        const int dir = clicked(w.cat_prev) ? -1 : 1;
        cat_filter = ((cat_filter + 1 + dir + 10) % 10) - 1;
        filter(scope);
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (clicked(w.subtab[i])) {
            detail_tab = i;
            return false;
        }
    }
    if (!count())
        return false;

    int i = std::clamp(selected + int(e.down) - int(e.up) + (detail ? 0 : wheel), 0, count() - 1);
    const int base = first(w.mon_visible);
    for (int j = 0; j < w.mon_visible && base + j < count(); ++j)
        if (clicked(w.mon_row(j)))
            i = base + j;
    if (i != selected) {
        choose(i);
        return false;
    }

    const auto &row = entry(selected);
    if (!monster_unlock(row).unlocked) {
        if (clicked(w.locked_free_btn) || e.confirm) {
            set_free_view(true);
        }
        return false;
    }
    if (detail_tab == 2) {
        const int nd = static_cast<int>(row.drops.size());
        if (nd > 0) {
            const int ddelta = int(e.right) - int(e.left) + (detail ? wheel : 0);
            monster_drop_sel = std::clamp(monster_drop_sel + ddelta, 0, nd - 1);
            const int dvis = 5;
            const int dbase = std::clamp(monster_drop_sel - dvis / 2, 0, std::max(0, nd - dvis));
            for (int j = 0; j < dvis && dbase + j < nd; ++j) {
                if (clicked(w.monster_drop_row(l, j, s))) {
                    jump_to_drop_item(row.drops[dbase + j].itemId);
                    return false;
                }
            }
            if (e.confirm) {
                jump_to_drop_item(row.drops[monster_drop_sel].itemId);
                return false;
            }
        }
        return false;
    }
    if (detail_tab == 1) {
        if (e.left) detail_tab = 0;
        else if (e.right) detail_tab = 2;
        return false;
    }

    // Sub-tab 0: Location & Navigation
    if (hint.candidates.size() > 1) {
        if (clicked(w.lm_prev) || ((e.zoom_out || e.zoom_in) && e.left)) {
            step_travel_candidate(-1);
            return false;
        }
        if (clicked(w.lm_next) || clicked(w.lm_box) || ((e.zoom_out || e.zoom_in) && e.right)) {
            step_travel_candidate(1);
            return false;
        }
    }
    if (row.isUnique) {
        const int segments = row.patrol && !row.route.empty() ? int(row.route.size()) - 1 : 0;
        const auto natural = row.patrol ? Target::Patrol : Target::Spawn;
        const int delta = (e.zoom_out || e.zoom_in) ? 0 : (int(e.right) - int(e.left) + (detail ? wheel : 0));
        if (delta) {
            const int n = segments + 2;
            const int at = target == Target::Grave ? 1 : segment ? segment + 1 : 0;
            const int next = (at + delta + n) % n;
            target = next == 1 ? Target::Grave : natural;
            segment = next > 1 ? next - 1 : 0;
        }
        if (clicked(w.target[0]) || clicked(w.target[1])) {
            target = clicked(w.target[0]) ? natural : Target::Grave;
            segment = 0;
        }
        if (target == Target::Patrol && segments > 0 && (clicked(l.prev) || clicked(l.next)))
            segment = (segment + (clicked(l.next) ? 1 : -1) + segments + 1) % (segments + 1);
    } else {
        const int nsites = static_cast<int>(ordered_sites.size());
        const bool pad_lr = !(e.zoom_out || e.zoom_in) && (e.left || e.right);
        if (nsites > 1 && (clicked(w.site_prev) || clicked(w.site_next) || pad_lr || (detail && wheel))) {
            const int sdir = (clicked(w.site_next) || (!e.zoom_out && !e.zoom_in && e.right) || (detail && wheel > 0)) ? 1 : -1;
            site_idx = (site_idx + sdir + nsites) % nsites;
            patrol = {};
            segment = 0;
            const auto *as = active_site();
            target = (as && as->patrol) ? Target::Patrol : Target::Spawn;
        }
        const auto *as = active_site();
        const int segments = (as && as->patrol && !as->route.empty()) ? int(as->route.size()) - 1 : 0;
        if (target == Target::Patrol && segments > 0 && (clicked(l.prev) || clicked(l.next)))
            segment = (segment + (clicked(l.next) ? 1 : -1) + segments + 1) % (segments + 1);
    }
    update_patrol();
    if ((local(row) && (clicked(l.travel) || (e.confirm && e.zoom_in))) ||
        (!local(row) && (e.confirm || clicked(l.action))))
        start_travel();
    else if (e.confirm || clicked(l.action))
        pin();
    return false;
}

void WorldPanel::draw_drops(const Canvas &c, const WorldLayout &w, const Layout &l, float s, float alpha) const {
    const bool en = ui::hub_english();

    ui::sdf::label(c, w.drop_list.x, w.body.y + 4 * s, 15, kGold,
                   std::string(tr("掉落道具反查  ", "Drop Reverse Lookup  ")) +
                       (visible_drops.empty()
                            ? "0"
                            : (std::to_string(drop_selected + 1) + " / " + std::to_string(visible_drops.size()))),
                   w.drop_list.w);

    ui::sdf::button(c, w.cat_prev, "‹", false, alpha, 14.f);
    ui::sdf::button(c, w.cat_next, "›", false, alpha, 14.f);
    std::string klabel = drop_kind_filter < 0
                             ? tr("道具分类：全部", "Kind: All")
                             : (std::string(tr("分类：", "Kind: ")) +
                                item_kind_label(static_cast<world::ItemKind>(drop_kind_filter), en));
    ui::sdf::box(c, w.cat_box, drop_kind_filter >= 0, alpha);
    ui::sdf::label(c, w.cat_box.x + 10 * s, w.cat_box.y + 6 * s, 13, drop_kind_filter >= 0 ? kGold : kCyan, klabel,
                   w.cat_box.w - 20 * s);

    if (visible_drops.empty()) {
        ui::sdf::box(c, l.detail, false, alpha);
        ui::sdf::label(c, l.detail.x + 24 * s, l.detail.y + 48 * s, 18, kGold,
                       tr("当前筛选下暂无掉落记录", "No drop entries in this scope"), l.detail.w - 48 * s);
        ui::sdf::label(c, l.detail.x + 24 * s, l.detail.y + 84 * s, 15, kDim,
                       tr("可切换「本篇全览 / 伊拉全览」或切换道具分类。",
                          "Switch to Main / Torna scope or change the item category filter."),
                       l.detail.w - 48 * s);
        return;
    }

    const int dbase = drop_first(w.drop_visible);
    for (int j = 0; j < w.drop_visible && dbase + j < static_cast<int>(visible_drops.size()); ++j) {
        const int idx = dbase + j;
        const auto &de = index.drops[visible_drops[idx]];
        auto a = w.drop_item_row(j);
        ui::sdf::box(c, a, idx == drop_selected, alpha);
        ui::sdf::label(c, a.x + 10 * s, a.y + 5 * s, 14, idx == drop_selected ? kGold : kWhite,
                       de.name.get(en), a.w - 20 * s);
        size_t match_cnt = 0;
        for (const auto &src : de.sources)
            if (entry_visible_in_scope(index.entries[src.entryIndex])) ++match_cnt;
        ui::sdf::label(c, a.x + 10 * s, a.y + 22 * s, 12, kCyan,
                       std::string(item_kind_label(de.kind, en)) + "  ·  " + std::to_string(match_cnt) +
                           tr(" 种怪物掉落", " monsters"),
                       a.w - 20 * s);
    }

    ui::sdf::box(c, l.detail, false, alpha);
    const auto &de = index.drops[visible_drops[drop_selected]];
    ui::sdf::label(c, l.detail.x + 18 * s, l.detail.y + 12 * s, 13, kCyan,
                   std::string(item_kind_label(de.kind, en)) + "   ·   #" + std::to_string(de.itemId) +
                       "   ·   " + std::to_string(visible_sources.size()) +
                       tr(" 条来源（已审计，不含挑战模式）", " sources (audited, non-MP)"),
                   l.detail.w - 36 * s);
    ui::sdf::label(c, l.detail.x + 18 * s, l.detail.y + 32 * s, 21, kGold, de.name.get(en), l.detail.w - 156 * s);
    if ((index.materials.contains(de.itemId) && material_visible(index.materials.at(de.itemId))) ||
        (index.shops.chips.contains(de.itemId) && chip_visible(index.shops.chips.at(de.itemId))))
        ui::sdf::button(c, {l.detail.x + l.detail.w - 136*s, l.detail.y + 26*s, 120*s, 32*s},
                        tr("来源 ZL+A", "Sources ZL+A"), false, alpha, 13);

    const int sbase = source_first(w.source_visible);
    for (int j = 0; j < w.source_visible && sbase + j < static_cast<int>(visible_sources.size()); ++j) {
        const int si = sbase + j;
        const auto &src = de.sources[visible_sources[si]];
        const auto &me = index.entries[src.entryIndex];
        const bool unlocked = monster_unlock(me).unlocked;
        auto a = w.drop_source_row(l, j, s);
        ui::sdf::box(c, a, si == source_selected, alpha);
        const float psz = a.h - 8 * s;
        const float tx = a.x + psz + 12 * s;
        if (!unlocked) {
            draw_locked_badge(c, {a.x + 5 * s, a.y + 4 * s, psz, psz}, s, alpha);
            ui::sdf::label(c, tx, a.y + 5 * s, 14, si == source_selected ? kGold : kDim,
                           me.isUnique ? (en ? "[U] ???" : "[冠] ???") : "???", a.w - psz - 135 * s);
            ui::sdf::label(c, tx, a.y + 23 * s, 12, kDim, tr("剧情未解锁", "Locked · Progress"),
                           a.w - psz - 135 * s);
        } else {
            const studio::PortraitTex ptex =
                me.model.empty() ? studio::PortraitTex{} : studio::portrait_texture(studio::make_key(me.model));
            draw_portrait_badge(c, {a.x + 5 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, me.isUnique);
            std::string title = (me.isUnique ? (en ? "[U] " : "[冠] ") : "") + me.name.get(en);
            ui::sdf::label(c, tx, a.y + 5 * s, 14, si == source_selected ? kGold : kWhite, title,
                           a.w - psz - 135 * s);
            std::string sub = "Lv " + std::to_string(me.level) + " · " + me.area.get(en);
            if (local(me)) sub += tr("  [当前区域]", "  [Here]");
            ui::sdf::label(c, tx, a.y + 23 * s, 12, local(me) ? kMint : kCyan, sub, a.w - psz - 135 * s);
        }

        std::string prob = format_prob(src.prob);
        if (src.firstNamed) prob += tr(" 首杀", " 1st");
        if (src.isQuest) prob += tr(" 任务", " Qst");
        else if (src.isBonus) prob += tr(" 追加", " +");
        ui::sdf::label(c, a.x + a.w - 116 * s, a.y + 12 * s, 13, src.firstNamed ? kGold : kAmber, prob, 110 * s);
    }

    if (!visible_sources.empty()) {
        const auto &src = de.sources[visible_sources[source_selected]];
        const auto &me = index.entries[src.entryIndex];
        const bool unlocked = monster_unlock(me).unlocked;
        ui::sdf::button(c, w.drop_inspect,
                        unlocked ? tr("查看3D与详情  ›", "Inspect Monster  ›")
                                 : tr("查看解锁条件  ›", "Unlock Condition  ›"),
                        false, alpha, 13.f);
        if (unlocked && local(me)) {
            ui::sdf::button(c, w.drop_pin, tr("一键钉选导航  ›", "Pin & Navigate  ›"), true, alpha, 13.f);
        } else if (unlocked) {
            ui::sdf::label(c, w.drop_inspect.x + w.drop_inspect.w + 14 * s, w.drop_inspect.y + 7 * s, 13, kDim,
                           tr("前往 ", "Travel to ") + me.area.get(en) + tr(" 后可一键导航", " to pin directly"),
                           l.detail.w - w.drop_inspect.w - 48 * s);
        }
    }
}

void WorldPanel::draw_monsters(const Canvas &c, const WorldLayout &w, const Layout &l, float s, float alpha) const {
    const bool en = ui::hub_english();

    ui::sdf::button(c, w.roster[0], tr("全部", "All"),    roster_filter == 0, alpha, 13.f);
    ui::sdf::button(c, w.roster[1], tr("冠名", "Unique"), roster_filter == 1, alpha, 13.f);
    ui::sdf::button(c, w.roster[2], tr("普通", "Normal"), roster_filter == 2, alpha, 13.f);

    ui::sdf::button(c, w.cat_prev, "‹", false, alpha, 14.f);
    ui::sdf::button(c, w.cat_next, "›", false, alpha, 14.f);
    std::string cat_txt;
    if (cat_filter < 0) {
        cat_txt = std::string(tr("9类：全部  ", "Cat: All  ")) + std::to_string(count());
    } else {
        const auto &cname = index.categories[cat_filter].get(en);
        cat_txt = (cname.empty() ? std::to_string(cat_filter + 1) : cname) + "  (" + std::to_string(count()) + ")";
    }
    ui::sdf::box(c, w.cat_box, cat_filter >= 0, alpha);
    ui::sdf::label(c, w.cat_box.x + 8 * s, w.cat_box.y + 6 * s, 13, cat_filter >= 0 ? kGold : kCyan, cat_txt,
                   w.cat_box.w - 16 * s);

    // Defeat progress bar above the monster list
    uint32_t defeated_species = 0;
    uint64_t total_kills = 0;
    for (size_t idx : visible) {
        const uint32_t k = monster_kills(index.entries[idx]);
        if (k > 0u) {
            ++defeated_species;
            total_kills += k;
        }
    }
    ui::sdf::pill(c, w.monster_prog_bar, false, alpha * 0.9f, defeated_species > 0 ? 0x34D39988u : 0x47749366u);
    char prog_buf[128]{};
    std::snprintf(prog_buf, sizeof prog_buf,
                  tr("已讨伐 %u / %zu  ·  累计 %llu", "Defeated %u / %zu  ·  Total %llu"),
                  defeated_species, visible.size(), static_cast<unsigned long long>(total_kills));
    ui::sdf::label(c, w.monster_prog_bar.x + 10 * s, w.monster_prog_bar.y + 3 * s, 11.5f,
                   defeated_species > 0 ? kMint : kDim, prog_buf, w.monster_prog_bar.w - 20 * s);

    if (!count()) {
        ui::sdf::box(c, l.detail, false, alpha);
        ui::sdf::label(c, l.detail.x + 28 * s, l.detail.y + 52 * s, 20, kGold,
                       map ? tr("当前筛选下暂无条目", "No monsters match this filter")
                           : tr("等待进入地图", "Waiting for a field map"),
                       l.detail.w - 56 * s);
        ui::sdf::label(c, l.detail.x + 28 * s, l.detail.y + 92 * s, 15, kWhite,
                       tr("可切换「全部 / 冠名 / 普通」、9 大类别或「本篇 / 伊拉全览」。",
                          "Try changing All/Unique/Normal, the 9-category filter, or Main/Torna scope."),
                       l.detail.w - 56 * s);
        return;
    }

    const int base = first(w.mon_visible);
    for (int j = 0; j < w.mon_visible && base + j < count(); ++j) {
        const auto i = base + j;
        const auto &row = entry(i);
        const bool unlocked = monster_unlock(row).unlocked;
        auto a = w.mon_row(j);
        ui::sdf::box(c, a, i == selected, alpha);
        const float psz = a.h - 8 * s;
        const float tx = a.x + psz + 12 * s;
        if (!unlocked) {
            draw_locked_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, s, alpha);
            const std::string ltitle = row.isUnique ? (en ? "[U] ???" : "[冠] ???") : "???";
            ui::sdf::label(c, tx, a.y + 5 * s, 14, i == selected ? kGold : kDim, ltitle, a.w - (tx - a.x) - 8 * s);
            ui::sdf::label(c, tx, a.y + 25 * s, 12, kDim,
                           std::string(tr("进度未解锁", "Locked")) + " · " + row.area.get(en),
                           a.w - (tx - a.x) - 8 * s);
        } else {
            const studio::PortraitTex ptex =
                row.model.empty() ? studio::PortraitTex{} : studio::portrait_texture(studio::make_key(row.model));
            draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, row.isUnique);
            const uint32_t k = monster_kills(row);
            const bool seen = monster_seen(row);
            float badge_w = 0.f;
            if (k > 0u) {
                char kb[24]{};
                std::snprintf(kb, sizeof kb, "×%u", k);
                badge_w = std::max(34 * s, ui::sdf::text_width(c, 12 * s, kb) + 12 * s);
                const Rect kr{a.x + a.w - badge_w - 6 * s, a.y + 6 * s, badge_w, 19 * s};
                ui::sdf::pill(c, kr, false, alpha, row.isUnique ? 0xF5D27AAAu : 0x7CE8B5AAu);
                const float ktw = ui::sdf::text_width(c, 11.5f * s, kb);
                ui::sdf::label(c, kr.x + (kr.w - ktw) * 0.5f, kr.y + 2.5f * s, 11.5f,
                               row.isUnique ? kGold : kMint, kb, kr.w - 4 * s);
            } else if (seen) {
                const char *sl = tr("已遇", "Seen");
                badge_w = std::max(34 * s, ui::sdf::text_width(c, 11 * s, sl) + 10 * s);
                ui::sdf::label(c, a.x + a.w - badge_w - 4 * s, a.y + 7 * s, 11, kDim, sl, badge_w);
            }
            const std::string title = (row.isUnique ? (en ? "[U] " : "[冠] ") : "") + row.name.get(en);
            ui::sdf::label(c, tx, a.y + 5 * s, 14, i == selected ? kGold : kWhite, title,
                           a.w - (tx - a.x) - badge_w - 12 * s);
            std::string sub = "Lv " + std::to_string(row.level);
            if (!row.stats.genusName.get(en).empty()) sub += " · " + row.stats.genusName.get(en);
            sub += " · " + row.area.get(en);
            ui::sdf::label(c, tx, a.y + 25 * s, 12, row.isUnique ? kAmber : kCyan, sub, a.w - (tx - a.x) - 8 * s);
        }
    }

    const auto &e = entry(selected);
    const auto e_ur = monster_unlock(e);
    if (!e_ur.unlocked) {
        draw_locked_detail(c, l, w, s, alpha, e_ur, e.isUnique ? tr("冠名怪", "Unique Monster") : tr("怪物", "Monster"));
        return;
    }
    ui::sdf::flat_panel(c, l.detail, alpha);
    const uint32_t e_kills = monster_kills(e);
    const uint32_t e_best_t = monster_best_time(e);
    std::string hdr_top = std::string(e.torna ? tr("伊拉", "Torna") : tr("本篇", "Main")) +
                          " / " + e.area.get(en) + " · Lv " + std::to_string(e.level);
    if (!e.stats.categoryName.get(en).empty())
        hdr_top += " · " + e.stats.categoryName.get(en);
    if (!e.stats.genusName.get(en).empty())
        hdr_top += "/" + e.stats.genusName.get(en);
    if (e_kills > 0u) {
        hdr_top += std::string(tr(" · 讨伐 ×", " · ×")) + std::to_string(e_kills);
    }
    draw_studio_viewport(c, w.view, w, s, alpha, hdr_top, e.name.get(en));

    // 3 official mnu022_en_book detail subtabs (sleek floating pills)
    ui::sdf::pill_button(c, w.subtab[0], tr("位置与导航", "Location & Nav"), detail_tab == 0, alpha, 12.5f);
    ui::sdf::pill_button(c, w.subtab[1], tr("基本 / 详细属性", "Stats & Resists"), detail_tab == 1, alpha, 12.5f);
    ui::sdf::pill_button(c, w.subtab[2],
                         std::string(tr("掉落道具 (", "Drops (")) + std::to_string(e.drops.size()) + ")",
                         detail_tab == 2, alpha, 12.5f);

    const float x = l.detail.x + 12 * s, info_y = w.subtab[0].y + 32 * s, dw = l.detail.w - 24 * s;
    auto line = [&](float dy, float sz, uint32_t color, const std::string &text) {
        ui::sdf::label(c, x, info_y + dy * s, sz, color, text, dw);
    };

    if (detail_tab == 1) {
        const auto &st = e.stats;
        const uint8_t weak = element_weakness(st.element);
        const uint32_t elem_col = element_color(st.element);
        const uint32_t weak_col = element_color(weak);

        // Row 0: Element + Weakness color pills + HP / Crit / Guard readout
        const float py = info_y;
        const Rect ep{x, py, 86 * s, 22 * s};
        ui::sdf::pill(c, ep, false, alpha, elem_col);
        ui::sdf::label(c, ep.x + 8 * s, ep.y + 4 * s, 12, elem_col,
                       std::string(tr("属性 ", "Elem ")) + element_name(st.element, en), ep.w - 14 * s);

        float rx = ep.x + ep.w + 6 * s;
        if (weak) {
            const Rect wp{rx, py, 86 * s, 22 * s};
            ui::sdf::pill(c, wp, false, alpha, weak_col);
            ui::sdf::label(c, wp.x + 8 * s, wp.y + 4 * s, 12, weak_col,
                           std::string(tr("弱点 ", "Weak ")) + element_name(weak, en), wp.w - 14 * s);
            rx = wp.x + wp.w + 10 * s;
        }
        char hp_buf[192]{};
        if (e_kills > 0u && e_best_t > 0u) {
            const std::string bt = codex::format_clear_time(e_best_t);
            std::snprintf(hp_buf, sizeof hp_buf, "HP %u · %s %u%% · %s %u%% · %s ×%u (%s)",
                          st.hp, tr("会心", "Crit"), st.critRate, tr("格挡", "Guard"), st.guardRate,
                          tr("讨伐", "K"), e_kills, bt.c_str());
        } else if (e_kills > 0u) {
            std::snprintf(hp_buf, sizeof hp_buf, "HP %u · %s %u%% · %s %u%% · %s ×%u",
                          st.hp, tr("会心", "Crit"), st.critRate, tr("格挡", "Guard"), st.guardRate,
                          tr("已讨伐", "Defeated"), e_kills);
        } else {
            std::snprintf(hp_buf, sizeof hp_buf, "HP %u   ·   %s %u%%   ·   %s %u%%",
                          st.hp, tr("会心", "Crit"), st.critRate, tr("格挡", "Guard"), st.guardRate);
        }
        ui::sdf::label(c, rx, py + 4 * s, 13, kGold, hp_buf, x + dw - rx);

        // Row 1-2: 5 Lightweight visual stat bars (2 columns on left, Phys/Ether defense pills on right)
        struct StatRow { const char *cn; const char *en; uint32_t val; uint32_t col; float cap; };
        const StatRow bars[5] = {
            {"力量", "Str", st.strength, 0xFF8A65FFu, 1500.f},
            {"以太", "Eth", st.ether,    0x6BE4FFFFu, 1500.f},
            {"灵巧", "Dex", st.dex,      0x8CE88CFFu, 600.f},
            {"敏捷", "Agi", st.agility,  0xFFE066FFu, 600.f},
            {"运气", "Lck", st.luck,     0xD59BFFFFu, 600.f},
        };
        const float col_w = dw * 0.48f;
        for (int bi = 0; bi < 5; ++bi) {
            const int col_i = bi >= 3 ? 1 : 0;
            const int row_i = bi >= 3 ? (bi - 3) : bi;
            const float bx = x + col_i * (col_w + 12 * s);
            const float by = info_y + (29.f + row_i * 21.f) * s;
            ui::sdf::label(c, bx, by, 12, kDim, en ? bars[bi].en : bars[bi].cn, 34 * s);
            const float bar_x = bx + 36 * s;
            const float bar_w = col_w - 86 * s;
            ui::sdf::stat_bar(c, bar_x, by + 5 * s, bar_w, 7 * s,
                              std::sqrt(std::min(1.f, static_cast<float>(bars[bi].val) / bars[bi].cap)),
                              bars[bi].col, alpha);
            char vb[24]{};
            std::snprintf(vb, sizeof vb, "%u", bars[bi].val);
            ui::sdf::label(c, bar_x + bar_w + 6 * s, by, 12, kWhite, vb, 44 * s);
        }

        // Phys & Ether defense color-coded pills in bottom-right slot (row 2 col 1)
        const float def_x = x + col_w + 12 * s;
        const float def_y = info_y + 71 * s;
        const float dpw = (col_w - 6 * s) * 0.5f;
        auto draw_def = [&](float px, const char *lbl, int val) {
            const uint32_t col = val > 0 ? kMint : (val < 0 ? kCoral : kDim);
            ui::sdf::pill(c, {px, def_y, dpw, 20 * s}, false, alpha, (col & 0xFFFFFF00u) | 0x88u);
            char db[48]{};
            std::snprintf(db, sizeof db, "%s %+d%%", lbl, val);
            ui::sdf::label(c, px + 7 * s, def_y + 3 * s, 11.5f, col, db, dpw - 12 * s);
        };
        draw_def(def_x, tr("物防", "Phys"), int(st.rstPhys));
        draw_def(def_x + dpw + 6 * s, tr("以防", "Eth"), int(st.rstEther));

        // Row 3: Reaction Immunity / Resistance + Rewards & IDs
        line(97, 12.5f, kAmber,
             std::string(tr("反应免疫: ", "Immune: ")) + format_combo_bits(st.ivdCombo, en) +
                 tr("   |   反应耐性: ", "   |   Resist: ") + format_combo_bits(st.rstCombo, en));

        char b4[160]{};
        std::snprintf(b4, sizeof b4, "%s EXP %u%% · G %u%% · WP %u%% · SP %u%%   |   #%u",
                      tr("报酬", "Rev"), st.expRev, st.goldRev, st.wpRev, st.spRev, e.config);
        line(118, 12, kDim, b4);
        return;
    }

    if (detail_tab == 2) {
        const int nd = static_cast<int>(e.drops.size());
        if (!nd) {
            line(18, 15, kDim, tr("该怪物没有配置常规掉落表（BTL_EnDropItem / Quest）。",
                                  "No standard drop table configured for this monster."));
            return;
        }
        const int dvis = 5;
        const int dbase = std::clamp(monster_drop_sel - dvis / 2, 0, std::max(0, nd - dvis));
        for (int j = 0; j < dvis && dbase + j < nd; ++j) {
            const int di = dbase + j;
            const auto &d = e.drops[di];
            auto a = w.monster_drop_row(l, j, s);
            ui::sdf::box(c, a, di == monster_drop_sel, alpha);
            ui::sdf::label(c, a.x + 8 * s, a.y + 4 * s, 13, kCyan, item_kind_label(d.kind, en), 74 * s);
            ui::sdf::label(c, a.x + 86 * s, a.y + 4 * s, 13, di == monster_drop_sel ? kGold : kWhite,
                           d.name.get(en), a.w - 220 * s);
            std::string tags = format_prob(d.prob);
            if (d.firstNamed) tags += tr(" · 首杀", " · 1st");
            if (d.isQuest) tags += tr(" · 任务", " · Quest");
            else if (d.isBonus) tags += tr(" · 追加", " · Bonus");
            ui::sdf::label(c, a.x + a.w - 130 * s, a.y + 4 * s, 12, d.firstNamed ? kGold : kAmber, tags, 124 * s);
        }
        line(142, 12, kCyan, tr("点击任意道具或按 [A/Enter] 跳转到「掉落反查」，对比全图鉴来源并导航。",
                                "Click any item or press [A/Enter] to open Drop Lookup and compare sources."));
        return;
    }

    // Sub-tab 0: Location & Navigation (Unique: Spawn/Patrol + Grave; Normal: multi-site cycle + Patrol)
    const bool grave = e.isUnique && target == Target::Grave;
    const bool moving = target == Target::Patrol;
    const auto pick = route_pick();
    const auto pos = current();
    const world::Site *asite = active_site();
    const auto reference = e.isUnique
                               ? world::destination(e, target, e.map, e.torna, pick)
                               : world::site_destination(e, active_site_raw_index(), e.map, e.torna, pick);
    const auto evidence = e.isUnique
                              ? (grave ? e.graveEvidence : e.fieldEvidence)
                              : (asite ? asite->evidence : world::Evidence::Missing);

    if (e.isUnique) {
        ui::sdf::button(c, w.target[0], e.patrol ? tr("巡逻路线", "Patrol route") : tr("自然刷新", "Natural spawn"),
                        target != Target::Grave, alpha, 13.f);
        ui::sdf::button(c, w.target[1], tr("再战墓碑", "Rematch grave"), target == Target::Grave, alpha, 13.f);
    } else {
        const int nsites = static_cast<int>(ordered_sites.size());
        if (nsites > 1) {
            ui::sdf::button(c, w.site_prev, tr("‹ 上一刷新点", "‹ Prev site"), false, alpha, 12.f);
            ui::sdf::button(c, w.site_next, tr("下一刷新点 ›", "Next site ›"), false, alpha, 12.f);
        }
        char sbuf[128]{};
        std::snprintf(sbuf, sizeof sbuf, "%s %d / %d  ·  %s",
                      tr("刷新点", "Spawn site"),
                      nsites ? (site_idx + 1) : 0, nsites,
                      moving ? tr("巡逻路线 (RENM)", "Patrol (RENM)") : tr("定点刷新 (ENEM)", "Static (ENEM)"));
        const float cx = nsites > 1 ? (w.site_prev.x + w.site_prev.w + 10 * s) : x;
        const float cw = nsites > 1 ? (w.site_next.x - cx - 10 * s) : dw;
        ui::sdf::label(c, cx, info_y + 6 * s, 13, kGold, sbuf, cw);
    }

    if (evidence < world::Evidence::Static) {
        line(38, 14, kDim,
             evidence == world::Evidence::Ambiguous
                 ? tr("存在多个匹配地点，无法确定目标。", "Multiple locations match this target.")
                 : tr("缺少有效位置，请选择另一目的地。", "Location missing. Try another destination."));
    } else {
        const auto *rt_ptr = e.isUnique ? &e.route : (asite ? &asite->route : nullptr);
        const auto *cand = active_travel_candidate();
        const auto *lm = selected_landmark();
        const bool multi_lm = hint.candidates.size() > 1;
        if (lm && cand) {
            const std::string path_str = world::format_landmark_path(e.area, *lm, en);
            const uint32_t lm_col = !cand->discovered
                ? kAmber
                : (cand->route == nav::RouteKind::Complete ? kMint
                   : (cand->route == nav::RouteKind::Viewpoint || cand->route == nav::RouteKind::Partial ? kCyan : kWhite));
            std::string hdr = path_str;
            if (multi_lm) {
                char cb[32]{};
                std::snprintf(cb, sizeof cb, "  (%d/%zu)", hint.picked + 1, hint.candidates.size());
                hdr += cb;
            }
            const float max_w = multi_lm ? (w.lm_prev.x - x - 6 * s) : dw;
            ui::sdf::label(c, x, info_y + 32 * s, 14, lm_col, hdr, max_w);
            if (multi_lm) {
                ui::sdf::button(c, w.lm_prev, "‹", false, alpha, 12.f);
                ui::sdf::button(c, w.lm_next, "›", false, alpha, 12.f);
            }

            // Line 2: Walking distance from actual FRPC landing point & explicit route classification.
            std::string dist_line;
            char db[96]{};
            if (hint.ticket) {
                dist_line = tr("正在核算地标落点步行距离…", "Checking walking route from landmark…");
            } else if (!cand->has_landing) {
                dist_line = tr("缺少传送落点，通路未知", "Landing point missing · route unknown");
            } else if (cand->route == nav::RouteKind::Complete) {
                std::snprintf(db, sizeof db, tr("预计步行约 %.0f m（完整步行路径）", "Est. walk ~%.0f m (full path)"),
                              cand->walk_len);
                dist_line = db;
            } else if (cand->route == nav::RouteKind::Viewpoint) {
                std::snprintf(db, sizeof db, tr("附近观察点 · 预计步行约 %.0f m", "Nearby viewpoint · est. walk ~%.0f m"),
                              cand->walk_len);
                dist_line = db;
            } else if (cand->route == nav::RouteKind::Partial) {
                std::snprintf(db, sizeof db, tr("需分段通行（攀爬/跳跃等）· 首段约 %.0f m", "Segmented route · first leg ~%.0f m"),
                              cand->walk_len);
                dist_line = db;
            } else {
                dist_line = tr("通路未知（未找到连通步行路径）", "Route unknown (no verified walk)");
            }
            if (!cand->discovered) {
                dist_line += tr("  ·  [未发现 · 不可直接传送]", "  ·  [Undiscovered · cannot direct-travel]");
            } else if (multi_lm) {
                dist_line += tr("  ·  [ZL+←/→ 换地标]", "  ·  [ZL+←/→ Switch]");
            }
            line(53, 12.5f, !cand->discovered ? kAmber : (cand->route == nav::RouteKind::Complete ? kMint : kCyan), dist_line);
        } else {
            line(34, 14, kDim,
                 e.area.get(en) + tr("  ·  暂无已发现可传送地标", "  ·  No discovered Skip Travel landmarks"));
            line(53, 12.5f, kDim,
                 tr("发现该区域地标后可自动推荐步行路径并确认传送。", "Discover a landmark in this area to enable direct travel."));
        }

        world::SpawnNote note;
        if (grave) {
            note.text = tr("击败后可在此调查墓碑，发起再战。", "After defeat, inspect the grave for a rematch.");
        } else {
            const auto now = local(e) ? env_debug::field_environment() : env_debug::FieldEnvironment{};
            auto describe = [&](const auto &site) {
                return world::spawn_note(index.environment, e.map, site.time, site.weather, site.condition,
                                         site.scenarioMin || site.scenarioMax, site.quest, en, now);
            };
            if (e.isUnique) note = describe(e);
            else if (asite) note = describe(*asite);
            if (note.text.empty())
                note.text = moving ? tr("沿路线寻找，怪物会移动。", "Search along the route for the roaming monster.")
                                   : tr("到达后请在刷新点周围寻找。", "Search around the spawn area on arrival.");
        }
        const auto color = note.match == world::Match::No ? kAmber :
                           note.match == world::Match::Yes ? kMint : kDim;
        const bool has_route = moving && rt_ptr && rt_ptr->size() >= 2;
        const float font = has_route && ui::sdf::text_width(c, 13.f * s, note.text) > dw ? 11.5f : 13.f;
        if (has_route) line(74, font, color, note.text);
        else {
            const auto rows = ui::sdf::wrap_two_lines(c, font, note.text, dw, en);
            line(74, font, color, rows.first);
            if (!rows.second.empty()) line(94, font, color, rows.second);
        }

        if (has_route) {
            std::string route =
                segment            ? tr("手动", "Manual")
                : !local(e)        ? tr("巡逻范围", "Patrol area")
                : patrol.pending   ? tr("正在比对可达路段…", "Checking access…")
                : !located         ? tr("等待定位，可手选路段", "Locating player. Manual selection available.")
                : patrol.observation ? tr("自动 · 附近观察点，抵达后请抬头寻找", "Auto · Nearby viewpoint, look around on arrival")
                : patrol.connected ? tr("自动 · 优先连通路段", "Auto · Connected terrain")
                                   : tr("自动 · 按距离和高差", "Auto · Distance and height");
            if (pick)
                route += "  " + std::to_string(pick->segment + 1) + "/" + std::to_string(rt_ptr->size() - 1);
            line(95, 13.5f, kCyan, route);
            ui::sdf::button(c, l.prev, tr("‹ 上段", "‹ Prev"), false, alpha, 13.f);
            ui::sdf::button(c, l.next, tr("下段 ›", "Next ›"), false, alpha, 13.f);
        }
        const bool can_travel = map && field.torna() == e.torna;
        if (can_travel)
            ui::sdf::button(c, local(e) ? l.travel : l.action,
                            local(e) ? tr("跳跃旅行 ZR+A", "Travel ZR+A") : tr("跳跃旅行并续接 A", "Travel & track A"),
                            !local(e), alpha, 12.f);
        if (!local(e)) {
            line(116, 13.5f, kCyan,
                 map && field.torna() != e.torna
                     ? (e.torna ? tr("请进入伊拉篇后导航。", "Switch to Torna to navigate.")
                                : tr("请进入本篇后导航。", "Switch to the main story to navigate."))
                     : (cand && cand->discovered
                            ? tr("按旅行键直达该地标原生确认窗，确认后自动续接导航。",
                                 "Press Travel for native landmark confirmation; tracking resumes on arrival.")
                            : tr("在原生地图确认地标，抵达后自动导航。",
                                 "Confirm a landmark in the game map. Tracking resumes on arrival.")));
        } else if (pos) {
            char buf[128]{};
            if (located)
                std::snprintf(buf, sizeof buf,
                              tr("直线距离 %.1f m    高差 %+.1f m", "Distance %.1f m    Height %+.1f m"),
                              distance(player, *pos), pos->y - player.y);
            line(116, 13.5f, kCyan, located ? buf : tr("等待玩家定位", "Locating player"));
            ui::sdf::button(c, l.action,
                            tracking.empty() ? tr("钉选并导航  ›", "Pin and navigate  ›")
                                             : tr("替换当前导航  ›", "Replace pin  ›"),
                            true, alpha, 13.f);
        }
    }
    if (!tracking.empty() && info_y + 154*s <= l.action.y)
        line(136, 12, kGold, tr("追踪中  ", "Tracking  ") + tracking);
}

}  // namespace xc2::guide::detail
