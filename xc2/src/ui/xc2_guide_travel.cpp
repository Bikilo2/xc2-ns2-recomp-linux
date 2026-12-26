// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/xc2_guide_internal.h"
#include "xc2_nav_overlay.h"

namespace xc2::guide::detail {
namespace {
std::optional<Point> endpoint(const world::Entry &e, size_t site, Target target,
                              std::optional<world::RoutePick> pick) {
    return e.isUnique ? world::destination(e, target, e.map, e.torna, pick)
                      : world::site_destination(e, site, e.map, e.torna, pick);
}

std::optional<world::RoutePick> fixed_pick(Target t, int segment) {
    if (t != Target::Patrol) return {};
    return world::RoutePick{segment ? size_t(segment - 1) : 0, .5f};
}
} // namespace

const world::Landmark *WorldPanel::recommended() const {
    if (!count() || hint.best < 0 ||
        !hint.matches(visible[selected], active_site_raw_index(), target, segment)) return nullptr;
    const auto it = index.landmarks.find(entry(selected).map);
    if (it == index.landmarks.end() || size_t(hint.best) >= it->second.size()) return nullptr;
    return &it->second[hint.best];
}

void WorldPanel::update_hint(float dt) {
    const auto &e = entry(selected);
    const auto site = active_site_raw_index();
    if (!hint.matches(visible[selected], site, target, segment)) {
        hint = {};
        hint.entry = visible[selected];
        hint.site = site;
        hint.target = target;
        hint.segment = segment;
    }
    if (hint.ticket) {
        int k = -1;
        if (nav::poll_patrol(hint.ticket, k)) {
            hint.ticket = 0;
            if (k >= 0 && size_t(k) < hint.candidates.size()) hint.best = int(hint.candidates[k]);
        }
        return;
    }
    // Debounce scrolling. Local patrol selection owns the worker first.
    if (hint.delay < 0 || (patrol.pending && !segment && target == Target::Patrol) || journey.reservation) return;
    hint.delay += dt;
    if (hint.delay < .25f) return;
    hint.delay = -1;
    const auto it = index.landmarks.find(e.map);
    const auto p = endpoint(e, site, target, fixed_pick(target, segment));
    if (!p || it == index.landmarks.end()) return;
    std::vector<Point> starts, goals;
    for (size_t i = 0; i < it->second.size(); ++i) {
        const auto &lm = it->second[i];
        if (!lm.landing || (!free_view && !live_prog.discovered(lm.row))) continue;
        starts.push_back(*lm.landing);
        hint.candidates.push_back(i);
    }
    if (starts.empty()) return;
    const bool automatic = target == Target::Patrol && !segment;
    if (automatic) {
        const auto &rt = active_route();
        for (auto pick : world::choices(rt, *p))
            goals.push_back(world::along(rt[pick.segment], rt[pick.segment+1], pick.fraction));
    } else goals.push_back(*p);
    hint.ticket = nav::request_landmark(e.resource, std::move(starts), std::move(goals), automatic);
}

void WorldPanel::start_travel() {
    if (!count() || !map || saves::codex_field().token != field.token) return;
    const auto &e = entry(selected);
    const auto session = saves::travel_session();
    const auto site = active_site_raw_index();
    const auto pos = endpoint(e, site, target, fixed_pick(target, segment));
    if (!session || e.torna != field.torna() || !pos || !monster_unlock(e).unlocked) {
        ui::push_toast(tr("无法安排跳跃旅行", "Travel unavailable"), e.area.get(ui::hub_english()));
        return;
    }
    journey = {};
    journey.session = session;
    journey.visit = field.token;
    journey.map = e.map;
    journey.torna = e.torna;
    journey.config = e.config;
    journey.pop = e.isUnique ? e.pop : e.sites[site].pop;
    journey.target = target;
    journey.segment = segment;
    if (located) journey.last = player;
    journey.reservation = nav::reserve_world_pin("待抵达 · " + e.name.cn, "Pending · " + e.name.en);
    const auto *lm = recommended();
    const bool en = ui::hub_english();
    ui::push_toast(tr("请在原生地图确认旅行", "Confirm travel on the game map"),
                   e.area.get(en) + (lm ? " · " + lm->name.get(en) : ""), 0x62E2F5FFu, 6.f);
    ui::close_quick_hub();
    saves::request_travel_menu(field.token);
}

// This runs on the Hub tick even while the panel is closed. Retain identities,
// never a previous field's coordinates, pin token, UI indices or patrol result.
void WorldPanel::resume_travel(saves::CodexField live, float dt) {
    auto &j = journey;
    auto cancel = [&] {
        nav::cancel_world_reservation(j.reservation);
        journey = {};
    };
    j.age += dt;
    if (!nav::world_pin_pending(j.reservation) || !j.session || j.session != saves::travel_session() ||
        j.age > 300 || (live.map() && live.torna() != j.torna)) {
        cancel();
        return;
    }
    if (!live.map() || !loaded || ui::quick_hub_open()) return;
    if (live.map() != j.map) {
        if (live.map() != saves::CodexField{j.visit}.map() || j.arrival) cancel();
        return;
    }
    Point player_now{};
    if (!saves::travel_position(live.token, player_now.x, player_now.y, player_now.z)) {
        j.stable = 0;
        return;
    }
    // Some same-map transfers retain the visit. Require a discontinuity,
    // not elapsed time or accumulated walking, before accepting that case.
    if (!j.arrival && live.token == j.visit && (!j.last || distance(player_now, *j.last) < 15.f)) {
        j.last = player_now;
        return;
    }
    if (j.arrival != live.token || !j.last || distance(player_now, *j.last) > 4.f) {
        j.arrival = live.token;
        j.last = player_now;
        j.stable = 0;
        j.ticket = 0;
        j.choices.clear();
        return;
    }
    if ((j.stable += dt) < .2f) return;
    const auto it = std::find_if(index.entries.begin(), index.entries.end(), [&](const auto &e) {
        return e.map == j.map && e.torna == j.torna && e.config == j.config &&
               (!e.isUnique || e.pop == j.pop);
    });
    if (it == index.entries.end()) { cancel(); return; }
    const auto &e = *it;
    const auto site_it = std::find_if(e.sites.begin(), e.sites.end(), [&](const auto &s) { return s.pop == j.pop; });
    if (!e.isUnique && site_it == e.sites.end()) { cancel(); return; }
    const size_t site = size_t(site_it - e.sites.begin());
    auto pick = fixed_pick(j.target, j.segment);
    std::optional<Point> observation;
    if (j.target == Target::Patrol && !j.segment) {
        if (!j.ticket) {
            const auto &rt = e.isUnique ? e.route : site_it->route;
            j.choices = world::choices(rt, player_now);
            if (j.choices.empty()) { cancel(); return; }
            std::vector<Point> goals;
            for (auto c : j.choices)
                goals.push_back(world::along(rt[c.segment], rt[c.segment+1], c.fraction));
            j.ticket = nav::request_patrol(e.resource, player_now, std::move(goals));
            return;
        }
        int k = -1;
        if (!nav::poll_patrol(j.ticket, k, &observation)) return;
        pick = j.choices[k >= 0 && size_t(k) < j.choices.size() ? k : 0];
    }
    auto pos = endpoint(e, site, j.target, pick);
    if (!pos) { cancel(); return; }
    if (observation) pos = observation;
    const auto cn = e.name.cn + (observation ? " · 附近观察点" : j.target == Target::Grave ? " · 再战墓碑" :
                                 j.target == Target::Patrol ? " · 巡逻路段" : " · 刷新区域");
    const auto en = e.name.en + (observation ? " · Viewpoint" : j.target == Target::Grave ? " · Grave" :
                                 j.target == Target::Patrol ? " · Patrol" : " · Spawn");
    if (nav::pin_world(live.token, e.resource, pos->x, pos->y, pos->z, cn, en, j.reservation)) {
        ui::push_toast(tr("已续接图鉴导航", "Codex navigation resumed"), ui::hub_english() ? en : cn);
        journey = {};
    }
}
} // namespace xc2::guide::detail
