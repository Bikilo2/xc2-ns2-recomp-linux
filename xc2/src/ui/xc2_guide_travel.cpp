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

int route_rank(nav::RouteKind kind) {
    switch (kind) {
        case nav::RouteKind::Complete:  return 0;
        case nav::RouteKind::Viewpoint: return 1;
        case nav::RouteKind::Partial:   return 2;
        case nav::RouteKind::Unknown:   return 3;
    }
    return 3;
}

void sort_candidates(std::vector<WorldPanel::TravelCandidate> &cands) {
    auto tier = [](const WorldPanel::TravelCandidate &c) -> int {
        const bool known_route = c.route != nav::RouteKind::Unknown;
        if (c.discovered && known_route) return 0;
        if (!c.discovered && known_route) return 1; // Free View only; still tagged undiscovered & auto_confirm=false
        if (c.discovered) return 2;
        return 3;
    };
    std::stable_sort(cands.begin(), cands.end(), [&](const auto &a, const auto &b) {
        const int ta = tier(a), tb = tier(b);
        if (ta != tb) return ta < tb;
        const int ra = route_rank(a.route), rb = route_rank(b.route);
        if (ra != rb) return ra < rb;
        if (a.route != nav::RouteKind::Unknown && a.walk_len != b.walk_len) return a.walk_len < b.walk_len;
        if (a.has_landing != b.has_landing) return a.has_landing > b.has_landing;
        if (a.direct_dist != b.direct_dist) return a.direct_dist < b.direct_dist;
        return a.landmark_idx < b.landmark_idx;
    });
}
} // namespace

const WorldPanel::TravelCandidate *WorldPanel::active_travel_candidate() const {
    if (!count() || hint.candidates.empty() ||
        !hint.matches(visible[selected], active_site_raw_index(), target, segment, free_view, seen_state_rev)) {
        return nullptr;
    }
    const int idx = std::clamp(hint.picked, 0, int(hint.candidates.size()) - 1);
    return &hint.candidates[idx];
}

const world::Landmark *WorldPanel::selected_landmark() const {
    const auto *cand = active_travel_candidate();
    if (!cand) return nullptr;
    const auto it = index.landmarks.find(entry(selected).map);
    if (it == index.landmarks.end() || cand->landmark_idx >= it->second.size()) return nullptr;
    return &it->second[cand->landmark_idx];
}

const world::Landmark *WorldPanel::recommended() const {
    return selected_landmark();
}

void WorldPanel::step_travel_candidate(int dir) {
    if (!dir || hint.candidates.size() <= 1) return;
    const int n = int(hint.candidates.size());
    hint.picked = (hint.picked + (dir > 0 ? 1 : -1) + n) % n;
    hint.manual_pick = true;
}

void WorldPanel::update_hint(float dt) {
    const auto &e = entry(selected);
    const auto site = active_site_raw_index();
    const auto p = endpoint(e, site, target, fixed_pick(target, segment));

    if (!hint.matches(visible[selected], site, target, segment, free_view, seen_state_rev)) {
        hint = {};
        hint.entry = visible[selected];
        hint.site = site;
        hint.target = target;
        hint.segment = segment;
        hint.free_view = free_view;
        hint.prog_rev = seen_state_rev;

        // Build immediate candidate list so 3-level hierarchy & candidate switching are
        // available before the async navmesh worker completes.
        const auto it = index.landmarks.find(e.map);
        if (it != index.landmarks.end() && p) {
            const bool automatic = target == Target::Patrol && !segment;
            const auto &rt = active_route();
            for (size_t i = 0; i < it->second.size(); ++i) {
                const auto &lm = it->second[i];
                const bool disc = live_prog.discovered(lm.row);
                // Normal mode: only discovered landmarks with valid jump IDs are selectable.
                if (!free_view && (!disc || !lm.jump)) continue;
                const Point origin = lm.landing ? *lm.landing : lm.pos;
                float best_d = distance(origin, *p) + std::abs(origin.y - p->y);
                if (automatic && rt.size() >= 2) {
                    for (const auto &rp : rt) {
                        best_d = std::min(best_d, distance(origin, rp) + std::abs(origin.y - rp.y));
                    }
                }
                hint.candidates.push_back({i, disc, lm.landing.has_value(), nav::RouteKind::Unknown, 0.f, best_d});
            }
            sort_candidates(hint.candidates);
            if (restore_landmark) {
                for (size_t i = 0; i < hint.candidates.size(); ++i) {
                    if (it->second[hint.candidates[i].landmark_idx].row != restore_landmark) continue;
                    hint.picked = int(i);
                    hint.manual_pick = true;
                    break;
                }
            }
        }
    }

    restore_landmark = 0;
    if (hint.ticket) {
        std::vector<nav::LandmarkEstimate> estimates;
        if (nav::poll_landmarks(hint.ticket, estimates)) {
            hint.ticket = 0;
            hint.evaluated = true;
            const size_t keep_lm = (!hint.candidates.empty() && hint.manual_pick)
                ? hint.candidates[std::clamp(hint.picked, 0, int(hint.candidates.size()) - 1)].landmark_idx
                : size_t(-1);
            for (const auto &est : estimates) {
                if (est.index < 0 || size_t(est.index) >= hint.submitted.size()) continue;
                const size_t ci = hint.submitted[est.index];
                if (ci >= hint.candidates.size()) continue;
                hint.candidates[ci].route = est.kind;
                hint.candidates[ci].walk_len = est.walk_len;
            }
            sort_candidates(hint.candidates);
            if (keep_lm != size_t(-1)) {
                auto mit = std::find_if(hint.candidates.begin(), hint.candidates.end(),
                                        [&](const auto &c) { return c.landmark_idx == keep_lm; });
                hint.picked = (mit != hint.candidates.end()) ? int(mit - hint.candidates.begin()) : 0;
            } else {
                hint.picked = 0;
            }
        }
        return;
    }

    // Debounce scrolling. Local patrol selection owns the worker first.
    if (hint.delay < 0 || (patrol.pending && !segment && target == Target::Patrol) || journey.reservation) return;
    hint.delay += dt;
    if (hint.delay < .25f) return;
    hint.delay = -1;
    const auto it = index.landmarks.find(e.map);
    if (!p || it == index.landmarks.end() || hint.candidates.empty()) return;

    std::vector<Point> starts, goals;
    hint.submitted.clear();
    for (size_t ci = 0; ci < hint.candidates.size(); ++ci) {
        const auto &c = hint.candidates[ci];
        if (!c.has_landing) continue;
        starts.push_back(*it->second[c.landmark_idx].landing);
        hint.submitted.push_back(ci);
    }
    if (starts.empty()) {
        hint.evaluated = true;
        return;
    }
    const bool automatic = target == Target::Patrol && !segment;
    if (automatic) {
        const auto &rt = active_route();
        for (auto pick : world::choices(rt, *p))
            goals.push_back(world::along(rt[pick.segment], rt[pick.segment + 1], pick.fraction));
    } else {
        goals.push_back(*p);
    }
    hint.ticket = nav::request_landmark(e.resource, std::move(starts), std::move(goals), automatic, e.map);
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
    // Cancel any previous pending reservation cleanly before starting a new request.
    if (journey.reservation) nav::cancel_world_reservation(journey.reservation);
    journey = {};
    journey.serial = ++travel_serial_seq;
    journey.session = session;
    journey.visit = field.token;
    journey.map = e.map;
    journey.torna = e.torna;
    journey.config = e.config;
    journey.pop = e.isUnique ? e.pop : e.sites[site].pop;
    journey.target = target;
    journey.segment = segment;
    journey.reservation = nav::reserve_world_pin("待抵达 · " + e.name.cn, xc2::ui::loc("Pending · ") + e.name.en);

    const auto *cand = active_travel_candidate();
    const auto *lm = selected_landmark();
    const bool en = ui::hub_english();

    saves::TravelRequest req{};
    req.visit = field.token;
    req.serial = journey.serial;
    req.target_map = e.map;
    if (lm && lm->row && lm->jump && cand && (cand->discovered || free_view)) {
        req.landmark_row = lm->row;
        req.menu_group = lm->menuGroup;
        req.jump_id = lm->jump;
        req.msg_id = lm->msgId;
        // Only discovered landmarks may pop the direct native confirm dialog.
        // Native 0x537040 also re-checks discovery & story restrictions on the game thread.
        req.auto_confirm = cand->discovered;
    } else {
        req.auto_confirm = false;
    }

    const std::string sub = lm ? world::format_landmark_path(e.area, *lm, en) : e.area.get(en);
    ui::push_toast(req.auto_confirm ? tr("请在原生窗口确认跳跃旅行", "Confirm Skip Travel in game dialog")
                                    : tr("请在原生地图确认旅行", "Confirm travel on the game map"),
                   sub, 0x62E2F5FFu, 5.f);
    ui::close_quick_hub();
    if (!saves::request_travel_target(req)) {
        nav::cancel_world_reservation(journey.reservation);
        journey = {};
    }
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
        (j.serial && saves::travel_cancelled_serial() == j.serial) ||
        j.age > 300 || (live.map() && live.torna() != j.torna)) {
        cancel();
        return;
    }
    if (!live.map() || !loaded || ui::quick_hub_open()) return;
    if (live.map() != j.map) {
        if (live.map() != saves::CodexField{j.visit}.map() || j.arrival ||
            saves::travel_completed_serial() == j.serial) cancel();
        return;
    }
    // A field visit may survive a same-map jump. Require the exact native
    // sequence to finish even if the player was already standing at the landing.
    if (saves::travel_completed_serial() != j.serial) return;
    Point player_now{};
    if (!saves::travel_position(live.token, player_now.x, player_now.y, player_now.z)) {
        j.stable = 0;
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
    if (j.community_flag) {
        const auto *m = index.quests.find_community(j.community_flag);
        if (!m || !index.resources.contains(j.map)) { cancel(); return; }
        for (const auto &anc : m->anchors) {
            if (!anc.has_point || anc.pop_row != j.pop || anc.map != j.map || anc.torna != j.torna) continue;
            if (!nav::pin_world(live.token, index.resources.at(j.map), anc.point.x, anc.point.y, anc.point.z,
                                m->name.cn, m->name.en, j.reservation)) { cancel(); return; }
            ui::push_toast(tr("已续接人和之力导航", "Community NPC route resumed"), m->name.get(ui::hub_english()));
            journey = {};
            return;
        }
        cancel();
        return;
    }
    if (j.quest_uid) {
        const auto *q = index.quests.find_uid(j.quest_uid);
        if (!q || !index.resources.contains(j.map)) { cancel(); return; }
        auto try_pin = [&](const world::QuestAnchor &anc) -> bool {
            if (!anc.has_point || anc.pop_row != j.pop || anc.map != j.map || anc.torna != j.torna) return false;
            if (!nav::pin_world(live.token, index.resources.at(j.map), anc.point.x, anc.point.y, anc.point.z,
                                q->title.cn, q->title.en, j.reservation)) { cancel(); return true; }
            ui::push_toast(tr("已续接任务导航", "Quest route resumed"), q->title.get(ui::hub_english()));
            journey = {};
            return true;
        };
        for (const auto &anc : q->anchors) if (try_pin(anc)) return;
        for (const auto &st : q->stages) if (st.anchor && try_pin(*st.anchor)) return;
        cancel();
        return;
    }
    if (j.shop) {
        const auto sit = index.shops.shops.find(j.shop);
        if (sit == index.shops.shops.end() || !index.resources.contains(j.map)) { cancel(); return; }
        for (const auto &npc : sit->second.npcs) {
            if (!npc.has_point || npc.pop_row != j.pop || npc.map != j.map || npc.torna != j.torna) continue;
            const auto &name = sit->second.name;
            if (!nav::pin_world(live.token, index.resources.at(j.map), npc.point.x, npc.point.y, npc.point.z,
                                name.cn, name.en, j.reservation)) { cancel(); return; }
            ui::push_toast(tr("已续接商铺导航", "Shop route resumed"), name.get(ui::hub_english()));
            journey = {};
            return;
        }
        cancel();
        return;
    }
    if (j.material) {
        const auto item = index.materials.find(j.material);
        if (item == index.materials.end() || !index.resources.contains(j.map)) { cancel(); return; }
        for (const auto &site : item->second.sites) {
            if (site.salvage != j.salvage || site.row != j.pop || site.map != j.map || site.torna != j.torna) continue;
            const auto &name = item->second.name;
            const auto p = site.point;
            if (!nav::pin_world(live.token, index.resources.at(j.map), p.x, p.y, p.z,
                                name.cn, name.en, j.reservation)) { cancel(); return; }
            ui::push_toast(tr("已续接采集导航", "Gathering route resumed"), name.get(ui::hub_english()));
            journey = {};
            return;
        }
        cancel();
        return;
    }
    if (j.talk) {
        const auto current = saves::codex_progress_snapshot();
        if (!current.valid || !current.in_game) return;
        const auto it = std::find_if(index.talks.begin(), index.talks.end(), [&](const auto &t) { return t.id == j.talk; });
        if (it == index.talks.end() || current.talk_state(j.talk) != j.talk_state) { cancel(); return; }
        const auto *site = it->step(j.talk_state);
        if (!site || site->map != live.map() || !index.resources.contains(j.map)) { cancel(); return; }
        const auto p = site->point;
        if (!nav::pin_world(live.token, index.resources.at(j.map), p.x, p.y, p.z,
                            it->name.cn, it->name.en, j.reservation)) { cancel(); return; }
        ui::push_toast(tr("已续接对话导航", "Talk navigation resumed"), it->name.get(ui::hub_english()));
        journey = {};
        return;
    }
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
    } else {
        cancel();
    }
}
} // namespace xc2::guide::detail
