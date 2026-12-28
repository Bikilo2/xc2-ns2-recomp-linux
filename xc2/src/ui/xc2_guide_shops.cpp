// SPDX-License-Identifier: GPL-3.0-or-later
// F2 World Codex P4D.2: Pouch items, Core Chips, Shops, Stock Unlock Conditions & Deeds.
#include "ui/xc2_guide_internal.h"
#include "xc2_nav_overlay.h"

namespace xc2::guide::detail {
namespace {

struct ShopLayout {
    Rect back, filter, clear, body;
    int capacity;
    float pitch;
    ShopLayout(Rect r, float s)
        : back{r.x, r.y, 100 * s, 34 * s},
          filter{r.x, r.y, 118 * s, 34 * s},
          clear{r.x + r.w - 128 * s, r.y, 128 * s, 34 * s},
          body{r.x, r.y + 42 * s, r.w, r.h - 78 * s},
          pitch(42 * s) {
        capacity = std::max(1, int(body.h / pitch));
    }
    Rect row(int i) const { return {body.x, body.y + i * pitch, body.w, pitch * .93f}; }
};

bool map_has_discovered_landmark(const world::Index &index, const codex::LiveProgressSnapshot &prog, uint32_t m) {
    if (!prog.in_game || !m) return false;
    const auto it = index.landmarks.find(m);
    if (it == index.landmarks.end()) return false;
    return std::any_of(it->second.begin(), it->second.end(),
                       [&](const auto &lm) { return prog.discovered(lm.row); });
}

std::string price_str(uint32_t g) {
    return std::to_string(g) + " G";
}

// -1 = unknown, 0 = unmet, 1 = met. Only returns 0/1 when both rule and live value are verified.
int eval_cond_item(const world::ShopCondItem &ci, const codex::LiveProgressSnapshot &prog) {
    const int owned = prog.precious_owned(ci.item_id);
    if (owned < 0) return -1;
    if (ci.count == 0u) return owned == 0 ? 1 : 0;
    return owned >= 1 ? 1 : 0;
}

int eval_cond_story(const world::ShopCondition &c, const codex::LiveProgressSnapshot &prog) {
    if (!c.scen_min && !c.scen_max) return -1;
    if (!prog.valid || !prog.scenario_flag) return -1;
    const uint32_t sc = prog.scenario_flag;
    if ((sc >= 11000u) != (c.scen_min >= 11000u)) return -1;
    if (c.scen_min && sc < c.scen_min) return 0;
    if (c.scen_max && sc > c.scen_max) return 0;
    if (c.not_scen_min && sc >= c.not_scen_min && sc <= c.not_scen_max) return 0;
    return 1;
}

int eval_cond_merc(const world::ShopCondition &c, const codex::LiveProgressSnapshot &prog) {
    if (!c.merc_rank_min && !c.merc_rank_max) return -1;
    const int r = prog.merc_group_rank();
    if (r < 0) return -1;
    if (c.merc_rank_min && uint32_t(r) < c.merc_rank_min) return 0;
    if (c.merc_rank_max && uint32_t(r) > c.merc_rank_max) return 0;
    return 1;
}

int eval_cond_talk(const world::ShopCondition &c, const codex::LiveProgressSnapshot &prog) {
    if (!c.talk_id) return -1;
    const int st = prog.talk_state(c.talk_id);
    if (st < 0) return -1;
    return st == 2 ? 1 : 0;
}

int eval_cond_quest_shop(const world::ShopCondQuest &sq, const world::QuestCatalog &qc,
                         const codex::LiveProgressSnapshot &prog) {
    const auto *qe = qc.find(sq.quest_id, sq.is_torna);
    if (!qe || !qe->flag_prt || !prog.valid || prog.is_torna != qe->torna) return -1;
    const int st = prog.quest_flag_state(qe->flag_prt, qe->kind == world::QuestKind::Merc);
    if (st < 0) return -1;
    const uint32_t lo = sq.min_stage;
    const uint32_t hi = sq.max_stage ? sq.max_stage : 3u;
    return (uint32_t(st) >= lo && uint32_t(st) <= hi) ? 1 : 0;
}

int eval_shop_condition(const world::ShopCondition &c, const codex::LiveProgressSnapshot &prog,
                        const world::QuestCatalog *qc = nullptr) {
    std::vector<int> states;
    if (c.scen_min || c.scen_max) states.push_back(eval_cond_story(c, prog));
    if (c.merc_rank_min || c.merc_rank_max) states.push_back(eval_cond_merc(c, prog));
    if (c.talk_id) states.push_back(eval_cond_talk(c, prog));
    for (const auto &ci : c.items) states.push_back(eval_cond_item(ci, prog));
    for (const auto &sq : c.quests) states.push_back(qc ? eval_cond_quest_shop(sq, *qc, prog) : -1);
    if (c.has_party) states.push_back(-1);
    if (c.ach_set) states.push_back(-1);
    if (c.env_time || c.env_weather || c.env_tide) states.push_back(-1);
    if (c.has_flag) states.push_back(-1);
    if (c.has_other) states.push_back(-1);
    if (states.empty()) return -1;
    if (c.any_of) {
        bool all_no = true;
        for (int v : states) {
            if (v == 1) return 1;
            if (v != 0) all_no = false;
        }
        return all_no ? 0 : -1;
    }
    bool all_yes = true;
    for (int v : states) {
        if (v == 0) return 0;
        if (v != 1) all_yes = false;
    }
    return all_yes ? 1 : -1;
}

const char *status_tag(int v, bool en) {
    if (v == 1) return en ? xc2::ui::loc("Met") : "已满足";
    if (v == 0) return en ? xc2::ui::loc("Unmet") : "未满足";
    return en ? xc2::ui::loc("Unverified") : "待确认";
}

} // namespace

bool WorldPanel::shop_npc_visible(const world::ShopNpc &n) const {
    if (free_view) return true;
    if (!map || n.torna != field.torna()) return false;
    const uint32_t sc = live_prog.valid ? live_prog.scenario_flag : 0u;
    if (n.scen_min && sc && (sc >= 11000u) == (n.scen_min >= 11000u) && sc < n.scen_min) return false;
    return n.map && (n.map == map || map_has_discovered_landmark(index, live_prog, n.map));
}

bool WorldPanel::shop_source_visible(const world::ShopEntry &sh, bool is_add, uint32_t cond_id) const {
    if (!shop_visible(sh)) return false;
    if (!free_view && is_add && cond_id) {
        if (auto cit = index.shops.conditions.find(cond_id); cit != index.shops.conditions.end()) {
            if (eval_shop_condition(cit->second, live_prog, &index.quests) == 0) return false;
        }
    }
    return true;
}

std::string WorldPanel::shop_cond_brief(const world::ShopCondition &c, bool en) const {
    const bool merc_open =
        free_view || (live_prog.valid && !live_prog.is_torna &&
                      (live_prog.chapter >= 4u || live_prog.merc_group_rank() >= 1));
    std::string out;
    auto add = [&](const std::string &s) {
        if (s.empty()) return;
        if (!out.empty()) out += c.any_of ? " / " : " · ";
        out += s;
    };
    for (const auto &ci : c.items) {
        const int ok = eval_cond_item(ci, live_prog);
        if (!free_view && ci.is_contract && ok == 0 && !merc_open) {
            add(en ? xc2::ui::loc("Shop Contract") : "商铺契约书");
        } else if (ci.count == 0u) {
            add((en ? xc2::ui::loc("Without ") : "未持有") + ci.name.get(en));
        } else {
            add(ci.name.get(en));
        }
    }
    if (c.merc_rank_min)
        add((en ? xc2::ui::loc("Merc Lv.") : "佣兵团 Lv.") + std::to_string(c.merc_rank_min));
    if (c.scen_min) {
        if (c.scen_min >= 11000u) add(en ? xc2::ui::loc("Torna story") : "伊拉主线");
        else add((en ? xc2::ui::loc("Ch.") : "第 ") + std::to_string(std::max(1u, c.scen_min / 1000u)) + (en ? "+" : " 章起"));
    }
    if (c.talk_id) {
        bool vis = free_view;
        if (!vis) {
            for (const auto &t : index.talks)
                if (t.id == c.talk_id && talk_visible(t)) { vis = true; break; }
        }
        add(vis && !c.talk_name.get(en).empty() ? c.talk_name.get(en) : (en ? xc2::ui::loc("Heart-to-Heart") : "指定牵绊对话"));
    }
    for (const auto &q : c.quests) {
        const auto *qe = index.quests.find(q.quest_id, q.is_torna);
        const bool vis = free_view || (qe && quest_visible(*qe));
        add(vis && !q.title.get(en).empty() ? q.title.get(en) : (en ? xc2::ui::loc("Quest") : "指定任务"));
    }
    if (c.has_party) add(en ? xc2::ui::loc("Party") : "队伍编成");
    if (c.ach_set) add(en ? xc2::ui::loc("Affinity") : "牵绊环");
    if (c.env_time || c.env_weather || c.env_tide) add(en ? xc2::ui::loc("Time/Env") : "环境时段");
    if (c.has_flag || c.has_other) add(en ? xc2::ui::loc("Progress") : "进度条件");
    return out;
}

const world::ShopNpc *WorldPanel::active_shop_npc(const world::ShopEntry &sh) const {
    if (sh.npcs.empty()) return nullptr;
    if (shop_page.shop_id == sh.id && shop_page.npc_idx < sh.npcs.size() && sh.npcs.size() > 1) {
        // Explicit user-selected clerk index takes precedence when visible.
        if (shop_page.npc_manual && shop_npc_visible(sh.npcs[shop_page.npc_idx]))
            return &sh.npcs[shop_page.npc_idx];
    }
    const uint32_t sc = live_prog.valid ? live_prog.scenario_flag : 0u;
    const world::ShopNpc *best = nullptr;
    int best_score = -1000;
    for (const auto &n : sh.npcs) {
        if (!shop_npc_visible(n)) continue;
        int score = 0;
        if (n.torna == field.torna()) score += 40;
        if (n.has_point) score += 20;
        if (map && n.map == map) score += 15;
        if (sc) {
            const bool in_min = !n.scen_min || sc >= n.scen_min;
            const bool in_max = !n.scen_max || sc <= n.scen_max;
            if (in_min && in_max) score += 30;
            else score -= 30;
        }
        if (!n.quest_flag && !n.condition) score += 5;
        if (!best || score > best_score) {
            best = &n;
            best_score = score;
        }
    }
    return best;
}

bool WorldPanel::shop_visible(const world::ShopEntry &sh) const {
    if (free_view) return true;
    if (!map || sh.torna != field.torna()) return false;
    if (sh.shop_type == 1u) {
        // Torna camp crafting is available in Torna campaign; main-game craft stations
        // stay hidden unless a visible clerk post is reached or a crafted output is held.
        if (sh.torna) return true;
        for (const auto &n : sh.npcs) {
            if (shop_npc_visible(n)) return true;
        }
        for (const auto &cr : sh.crafts) {
            if (cr.kind == world::ShopItemKind::Pouch && live_prog.pouch_owned_count(cr.item_id) > 0) return true;
        }
        return false;
    }
    if (sh.npcs.empty() || sh.is_special) return false;
    for (const auto &n : sh.npcs) {
        if (shop_npc_visible(n)) return true;
    }
    return false;
}

bool WorldPanel::pouch_visible(const world::PouchItemEntry &p) const {
    if (free_view) return true;
    if (live_prog.pouch_owned_count(p.id) > 0) return true;
    for (const auto &src : p.sources) {
        if (auto it = index.shops.shops.find(src.shop_id);
            it != index.shops.shops.end() && shop_source_visible(it->second, src.is_add, src.condition_id))
            return true;
    }
    return false;
}

bool WorldPanel::chip_visible(const world::ChipItemEntry &c) const {
    if (free_view) return true;
    if (live_prog.chip_owned_count(c.id) > 0) return true;
    for (const auto &ref : c.shops) {
        if (auto it = index.shops.shops.find(ref.shop_id);
            it != index.shops.shops.end() && shop_source_visible(it->second, ref.is_add, ref.condition_id))
            return true;
    }
    if (c.drop_idx < index.drops.size()) {
        for (const auto &src : index.drops[c.drop_idx].sources)
            if (drop_visible(src)) return true;
    }
    return false;
}

uint32_t WorldPanel::linked_pouch() const {
    if (mode != 4 || affinity_cursor < 0 || size_t(affinity_cursor) >= links.size()) return 0;
    const auto &link = links[affinity_cursor];
    if (link.partner || link.row >= index.affinity.rows.size()) return 0;
    const auto &node = index.affinity.rows[link.row];
    if (!node.pouch_item || !index.shops.pouch_items.contains(node.pouch_item)) return 0;
    if (!node.can_route(free_view, live_prog.in_game ? live_prog.scenario_flag : 0, [&](auto &n, auto &g) {
        const auto *need = index.affinity.prerequisite(n, g);
        const auto *state = need ? live_prog.affinity(*need) : nullptr;
        return live_prog.in_game && state && state->unlocked;
    })) return 0;
    return pouch_visible(index.shops.pouch_items.at(node.pouch_item)) ? node.pouch_item : 0;
}

void WorldPanel::open_shop(uint32_t id) {
    const auto it = index.shops.shops.find(id);
    if (it == index.shops.shops.end() || !shop_visible(it->second)) return;
    save_page();
    mode = 8;
    shop_page = {id, 0, 0, shop_page.filter, 0, 0, false};
    shop_route = {};
    sync_studio_selection();
}

void WorldPanel::open_pouch(uint32_t id) {
    const auto it = index.shops.pouch_items.find(id);
    if (it == index.shops.pouch_items.end() || !pouch_visible(it->second)) return;
    save_page();
    mode = 8;
    shop_page = {0, id, 0, 1, 0, 0, false};
    shop_route = {};
    sync_studio_selection();
}

void WorldPanel::open_chip(uint32_t id) {
    const auto it = index.shops.chips.find(id);
    if (it == index.shops.chips.end() || !chip_visible(it->second)) return;
    save_page();
    mode = 8;
    shop_page = {0, 0, id, 2, 0, 0, false};
    shop_route = {};
    sync_studio_selection();
}

void WorldPanel::update_shop_route() {
    auto &r = shop_route;
    if (!loaded || !shop_page.shop_id) {
        r = {};
        return;
    }
    const auto it = index.shops.shops.find(shop_page.shop_id);
    if (it == index.shops.shops.end() || !shop_visible(it->second)) {
        r = {};
        return;
    }
    const auto &sh = it->second;
    const auto *npc = active_shop_npc(sh);
    if (!npc || !npc->has_point || !npc->map || !index.resources.contains(npc->map) ||
        npc->torna != field.torna() || !map || !live_prog.in_game) {
        r = {};
        return;
    }
    Point p{};
    const bool here = map == npc->map && nav::field_position(map, p.x, p.y, p.z) && world::valid(p);
    if (r.visit != field.token || r.revision != seen_state_rev || r.shop_id != sh.id ||
        r.pop_row != npc->pop_row || (here && (!r.origin || distance(p, *r.origin) > 4.f))) {
        r = {};
        r.visit = field.token;
        r.revision = seen_state_rev;
        r.shop_id = sh.id;
        r.pop_row = npc->pop_row;
        if (here) r.origin = p;
        std::vector<Point> starts;
        if (here) {
            r.starts.push_back(0);
            starts.push_back(p);
        }
        if (auto lit = index.landmarks.find(npc->map); lit != index.landmarks.end()) {
            for (const auto &lm : lit->second) {
                if (lm.row && lm.jump && lm.landing && live_prog.discovered(lm.row)) {
                    r.starts.push_back(lm.row);
                    starts.push_back(*lm.landing);
                }
            }
        }
        if (!starts.empty()) {
            r.ticket = nav::request_landmark(index.resources.at(npc->map), std::move(starts),
                                             {npc->point}, false, npc->map);
        }
        if (!r.ticket) r.checked = true;
    }
    if (!r.ticket) return;
    std::vector<nav::LandmarkEstimate> choices;
    bool stale = false;
    if (!nav::poll_landmarks(r.ticket, choices, &stale)) return;
    r.ticket = 0;
    if (stale) {
        r = {};
        return;
    }
    r.checked = true;
    if (auto pick = world::talk_approach(choices, r.starts, [&](auto row) { return live_prog.discovered(row); })) {
        r.landing = r.starts[pick->index];
        r.kind = pick->kind;
        r.length = pick->walk_len;
        r.action = pick->action_key;
        r.walk = !r.landing;
    }
}

void WorldPanel::route_shop() {
    const auto &r = shop_route;
    const auto session = saves::travel_session();
    if (!session || !map || !shop_page.shop_id || saves::codex_field().token != field.token) return;
    const auto it = index.shops.shops.find(shop_page.shop_id);
    if (it == index.shops.shops.end() || !shop_visible(it->second)) return;
    const auto &sh = it->second;
    const auto *npc = active_shop_npc(sh);
    if (!npc || !npc->has_point || !npc->map || npc->torna != field.torna() ||
        !index.resources.contains(npc->map)) {
        ui::push_toast(tr("店员坐标未定位", "Clerk location unverified"), sh.area.get(ui::hub_english()));
        return;
    }
    if (r.visit != field.token || r.revision != seen_state_rev || r.shop_id != sh.id ||
        r.pop_row != npc->pop_row || !r.checked) {
        ui::push_toast(tr("正在核对路线，请稍候", "Checking route. Try again shortly."), "");
        return;
    }
    if (!r.landing) {
        if (map != npc->map || !nav::pin_world(field.token, index.resources.at(map),
                                               npc->point.x, npc->point.y, npc->point.z,
                                               sh.name.cn, sh.name.en)) {
            ui::push_toast(tr("暂时无法钉选该店铺", "Cannot pin this shop"), "");
            return;
        }
        if (journey.reservation) nav::cancel_world_reservation(journey.reservation);
        journey = {};
        ui::push_toast(tr("已钉选店员位置", "Shop clerk pinned"), sh.name.get(ui::hub_english()));
        ui::close_quick_hub();
        return;
    }
    const auto latest = saves::codex_progress_snapshot();
    if (!latest.in_game || !latest.discovered(r.landing) || !index.landmarks.contains(npc->map)) return;
    for (const auto &lm : index.landmarks.at(npc->map)) {
        if (lm.row != r.landing || !lm.jump || !lm.landing) continue;
        if (journey.reservation) nav::cancel_world_reservation(journey.reservation);
        journey = {};
        journey.serial = ++travel_serial_seq;
        journey.session = session;
        journey.visit = field.token;
        journey.map = npc->map;
        journey.torna = npc->torna;
        journey.shop = sh.id;
        journey.pop = npc->pop_row;
        journey.reservation = nav::reserve_world_pin("待抵达 · " + sh.name.cn, xc2::ui::loc("Pending · ") + sh.name.en);
        saves::TravelRequest req{};
        req.visit = field.token;
        req.serial = journey.serial;
        req.target_map = npc->map;
        req.landmark_row = lm.row;
        req.menu_group = lm.menuGroup;
        req.jump_id = lm.jump;
        req.msg_id = lm.msgId;
        req.auto_confirm = true;
        ui::push_toast(tr("请在原生地图确认旅行", "Confirm travel on the game map"),
                       lm.name.get(ui::hub_english()));
        ui::close_quick_hub();
        if (!saves::request_travel_target(req)) {
            nav::cancel_world_reservation(journey.reservation);
            journey = {};
        } else {
            shop_session = session;
            shop_session_id = sh.id;
            talk_session = 0; talk_session_id = 0;
            material_session = 0; material_session_id = 0;
            quest_session = 0; quest_session_uid = 0; quest_session_comm = 0;
        }
        return;
    }
}

std::vector<WorldPanel::TalkLine> WorldPanel::shop_lines() const {
    const bool en = ui::hub_english();
    using A = TalkAction;
    std::vector<TalkLine> lines;
    auto add = [&](std::string text, A action = A::Info, size_t key = 0, uint32_t color = kWhite) {
        lines.push_back({std::move(text), action, key, color});
    };
    if (!loaded) {
        add(failed ? tr("读取失败", "Load failed") : tr("加载中…", "Loading…"));
        return lines;
    }

    // ---- 1. Shop Detail Page ----
    if (shop_page.shop_id) {
        const auto it = index.shops.shops.find(shop_page.shop_id);
        if (it == index.shops.shops.end() || !shop_visible(it->second)) {
            add(tr("防剧透已隐藏此商铺", "Hidden by spoiler protection"));
            return lines;
        }
        const auto &sh = it->second;
        const auto *npc = active_shop_npc(sh);
        const auto &r = shop_route;
        const bool r_ready = npc && npc->has_point && r.visit == field.token && r.revision == seen_state_rev &&
                             r.shop_id == sh.id && r.pop_row == npc->pop_row;

        // Navigation / Location Header Row
        if (npc && npc->has_point && npc->map && index.resources.contains(npc->map)) {
            if (npc->torna != field.torna()) {
                add(tr("位置  ·  ", "Location  ·  ") + npc->area.get(en) + tr("（请先切换篇章）", " (switch campaign)"),
                    A::Info, 0, kAmber);
            } else if (!map || !live_prog.in_game) {
                add(tr("位置  ·  ", "Location  ·  ") + npc->area.get(en) + tr("（进入地图后可导航）", " (enter field to route)"),
                    A::Info, 0, kDim);
            } else if (!r_ready || !r.checked) {
                add(tr("正在核对店员路线与落点…", "Checking route to shop clerk…"), A::Info, 0, kDim);
            } else {
                const bool can_pin = r.landing || map == npc->map;
                std::string label;
                if (r.kind == nav::RouteKind::Unknown) label = tr("通路未确认", "Route unknown");
                else {
                    label = r.landing ? tr("旅行后 · ", "After travel · ") : tr("当前位置 · ", "From here · ");
                    label += r.kind == nav::RouteKind::Partial
                                 ? tr("分段通行", "Staged route")
                                 : tr("步行 ", "Walk ") + std::to_string(int(r.length + .5f)) + " m";
                }
                add(std::move(label), can_pin ? A::ShopPin : A::Info, sh.id, can_pin ? kCyan : kAmber);
            }
            const world::Landmark *lm = nullptr;
            if (auto lit = index.landmarks.find(npc->map); lit != index.landmarks.end()) {
                for (const auto &v : lit->second) {
                    if (r_ready && r.landing && v.row == r.landing) { lm = &v; break; }
                    if ((!r_ready || !r.landing) && (free_view || live_prog.discovered(v.row)) &&
                        (!lm || distance(v.pos, npc->point) < distance(lm->pos, npc->point))) lm = &v;
                }
            }
            std::string loc = lm ? ((r_ready && r.landing ? tr("出发  ", "Start  ") : tr("附近  ", "Near  ")) +
                                    world::format_landmark_path(npc->area, *lm, en))
                                 : npc->area.get(en);
            if (!npc->npc_name.get(en).empty())
                loc += tr("    ·    店员：", "    ·    Clerk: ") + npc->npc_name.get(en);
            add(std::move(loc), A::Info, 0, kGold);
            if (r_ready && !r.action.empty() && index.talk_actions.contains(r.action))
                add(tr("途经  ·  ", "Via  ·  ") + index.talk_actions.at(r.action).get(en), A::Info, 0, kGold);
            if (r_ready && r.checked && r.kind == nav::RouteKind::Unknown) {
                add(npc->map == map ? tr("仅提供方向，未确认可步行抵达", "Direction only; walkable path unverified.")
                                    : tr("未找到已发现且可步行的地标落点", "No verified walk from a discovered landmark."),
                    A::Info, 0, kAmber);
            }
        } else if (!free_view && !sh.npcs.empty()) {
            add(tr("定位  ·  对应驻点尚未抵达", "Location  ·  Craft post not yet reached"), A::Info, 0, kDim);
        } else {
            // Honest fallback to area/region when clerk coordinates are unavailable.
            std::string fb = tr("定位  ·  ", "Location  ·  ") +
                             (!sh.area.get(en).empty() ? sh.area.get(en) : tr("未固定区域", "Unfixed area"));
            if (npc && !npc->npc_name.get(en).empty())
                fb += tr(" · 店员：", " · Clerk: ") + npc->npc_name.get(en);
            fb += tr("（未能确认店员坐标，已退至区域提示）", " (clerk position unverified; showing area only)");
            add(std::move(fb), A::Info, 0, kAmber);
        }

        std::vector<size_t> vis_npcs;
        for (size_t i = 0; i < sh.npcs.size(); ++i) {
            if (shop_npc_visible(sh.npcs[i])) vis_npcs.push_back(i);
        }
        if (vis_npcs.size() > 1) {
            std::string switcher = tr("多处驻点  ·  ", "Multiple posts  ·  ");
            for (size_t vi = 0; vi < vis_npcs.size(); ++vi) {
                const auto &vn = sh.npcs[vis_npcs[vi]];
                if (vi) switcher += " / ";
                switcher += vn.area.get(en);
                if (vn.scen_min || (vn.scen_max && vn.scen_max < 10048u)) {
                    switcher += en ? xc2::ui::loc(" (story)") : "（分剧情阶段）";
                }
            }
            add(std::move(switcher), A::ShopNpcCycle, sh.id, kCyan);
        }

        // Shop type & Development Discount (explicitly separated from stock unlocking!)
        const uint8_t town = npc && npc->dev_town ? npc->dev_town : sh.dev_town;
        const int dev_lv = (!sh.torna && town) ? live_prog.town_dev_level(town) : -1;
        std::string type_line = tr("商店类型  ·  ", "Shop type  ·  ") + sh.category.get(en);
        if (sh.shop_type == 1u) type_line += tr("（手艺 / 交换，非金币购买）", " (Craft / Exchange, not Gold purchase)");
        else if (sh.torna) type_line += tr("（伊拉篇）", " (Torna)");
        add(std::move(type_line), A::Info, 0, kWhite);

        if (sh.shop_type == 0u) {
            if (world::shop_has_discount(sh.discounts) && town) {
                std::string tname = sh.dev_town_name.get(en);
                if (tname.empty() && npc) tname = npc->area.get(en);
                if (dev_lv >= 1 && dev_lv <= 5) {
                    const uint8_t pct = sh.discounts[static_cast<size_t>(dev_lv - 1)];
                    add(tr("发展度折扣  ·  ", "Dev discount  ·  ") + tname + " Lv." + std::to_string(dev_lv) +
                        " → -" + std::to_string(pct) + "%" +
                        tr("（仅降低买价，不影响商品上架）", " (price discount only; does not unlock stock)"),
                        A::Info, 0, kMint);
                } else {
                    add(tr("发展度折扣  ·  ", "Dev discount  ·  ") + tname +
                        " Lv.1–5: -" + std::to_string(sh.discounts[0]) + "%–-" + std::to_string(sh.discounts[4]) + "%" +
                        tr("（仅降低买价，当前发展度待确认）", " (price discount only; current dev level unverified)"),
                        A::Info, 0, kDim);
                }
            } else {
                add(tr("发展度折扣  ·  无（不按发展度打折，也不影响上架）",
                       "Dev discount  ·  None (no development discount or stock gate)"),
                    A::Info, 0, kDim);
            }
        }

        // Shop Deed (权利书): explicitly separate condition, purchase history, and ownership!
        if (sh.shop_type == 0u) {
            if (sh.deed.item_id) {
                const int owned = live_prog.precious_owned(sh.deed.item_id);
                const int bought_mask = live_prog.shop_bought_mask(sh.deed.priv_flag);
                const unsigned req_cnt = world::shop_mask_popcount(sh.deed.required_mask);
                const unsigned got_cnt = bought_mask >= 0
                    ? world::shop_mask_popcount(static_cast<uint32_t>(bought_mask) & sh.deed.required_mask)
                    : 0u;
                unsigned excl_cnt = 0;
                for (const auto &sl : sh.stock)
                    if (sl.deed_excluded) ++excl_cnt;

                std::string dline = tr("店铺权利书  ·  ", "Shop Deed  ·  ") + sh.deed.name.get(en);
                if (!sh.deed.effect.get(en).empty()) dline += "  ·  " + sh.deed.effect.get(en);
                if (sh.deed.price) dline += "  ·  " + price_str(sh.deed.price);
                add(std::move(dline), A::Info, 0, kGold);

                std::string dstat = tr("权利书持有  ·  ", "Deed ownership  ·  ");
                dstat += owned == 1 ? tr("已持有", "Owned")
                       : owned == 0 ? tr("未持有", "Not owned")
                                    : tr("待确认", "Unverified");
                dstat += tr("    ｜    上架条件：必购商品各买至少 1 次", "    |    Condition: buy each required item once");
                if (excl_cnt)
                    dstat += en ? xc2::ui::loc(" (excludes ") + std::to_string(excl_cnt) + xc2::ui::loc(" special)")
                                : "（不含 " + std::to_string(excl_cnt) + " 件特殊追加商品）";
                add(std::move(dstat), A::Info, 0, owned == 1 ? kMint : kCyan);

                if (bought_mask >= 0) {
                    const bool ready_to_buy = (got_cnt >= req_cnt && req_cnt > 0);
                    std::string hist = tr("购买履历  ·  已购必购商品 ", "Purchase history  ·  Bought ") +
                                       std::to_string(got_cnt) + " / " + std::to_string(req_cnt);
                    if (ready_to_buy && owned == 0)
                        hist += tr("（已达标，可在店内购买权利书）", " (eligible to buy Deed in shop)");
                    else if (ready_to_buy && owned == 1)
                        hist += tr("（已全部购齐）", " (all bought)");
                    add(std::move(hist), A::Info, 0, ready_to_buy ? kMint : kWhite);
                } else {
                    add(tr("购买履历  ·  当前购买履历待确认", "Purchase history  ·  Unverified"), A::Info, 0, kDim);
                }
            } else {
                add(tr("店铺权利书  ·  无（本店不设权利书，购买履历不追踪）",
                       "Shop Deed  ·  None (no deed; purchase history not tracked)"),
                    A::Info, 0, kDim);
            }
        }

        // Regular Stock: Default (DefItem1..10) & Additional (Addtem1..5)
        const int bought_mask = sh.deed.priv_flag ? live_prog.shop_bought_mask(sh.deed.priv_flag) : -1;
        auto append_stock = [&](bool want_add) {
            bool header_done = false;
            for (const auto &sl : sh.stock) {
                if (sl.is_add != want_add) continue;
                if (!header_done) {
                    header_done = true;
                    add(want_add ? tr("── 追加库存（需满足增售条件后上架） ──", "── Additional Stock (requires unlock condition) ──")
                                 : tr("── 默认库存（开店即售） ──", "── Default Stock (available immediately) ──"),
                        A::Info, 0, kCyan);
                }
                int cond_state = -1;
                if (want_add && sl.condition_id) {
                    if (auto cit = index.shops.conditions.find(sl.condition_id); cit != index.shops.conditions.end())
                        cond_state = eval_shop_condition(cit->second, live_prog, &index.quests);
                }
                const int bag_cnt = sl.kind == world::ShopItemKind::Pouch ? live_prog.pouch_owned_count(sl.item_id)
                                  : sl.kind == world::ShopItemKind::Chip  ? live_prog.chip_owned_count(sl.item_id)
                                                                          : -1;
                const bool mask_stock = !free_view && want_add && cond_state == 0 && bag_cnt <= 0;
                const uint32_t eff_price = world::shop_discounted_price(sl.price, sh.discounts, dev_lv);
                std::string row = (want_add ? tr("追加  ", "Add  ") : tr("默认  ", "Def  ")) +
                                  (mask_stock ? std::string(tr("未解锁追加商品", "Locked additional item"))
                                              : sl.name.get(en)) +
                                  "  ·  " + world::shop_item_kind_label(sl.kind, en);
                if (!mask_stock && sl.price) {
                    row += "  ·  " + price_str(eff_price);
                    if (eff_price != sl.price) row += " (" + price_str(sl.price) + ")";
                }
                if (sl.deed_excluded) row += tr("  ·  不计入权利书", "  ·  Not required for Deed");
                else if (bought_mask >= 0 && sh.deed.item_id) {
                    const bool bought = ((bought_mask >> sl.slot_bit) & 1) != 0;
                    row += bought ? tr("  ·  已购", "  ·  Bought") : tr("  ·  未购", "  ·  Unbought");
                }
                if (!mask_stock && bag_cnt >= 0) {
                    row += tr("  ·  背包 ", "  ·  Bag ") + std::to_string(bag_cnt);
                }
                A act = A::Info;
                size_t key = 0;
                if (!mask_stock && sl.kind == world::ShopItemKind::Pouch &&
                    index.shops.pouch_items.contains(sl.item_id) &&
                    pouch_visible(index.shops.pouch_items.at(sl.item_id))) {
                    act = A::Pouch;
                    key = sl.item_id;
                } else if (!mask_stock && sl.kind == world::ShopItemKind::Chip &&
                           index.shops.chips.contains(sl.item_id) &&
                           chip_visible(index.shops.chips.at(sl.item_id))) {
                    act = A::Chip;
                    key = sl.item_id;
                }
                const uint32_t col = !want_add ? kWhite
                                               : (cond_state == 1 ? kMint : cond_state == 0 ? kAmber : kWhite);
                add(std::move(row), act, key, col);

                // Expand stock unlock conditions right underneath each Additional slot.
                if (want_add && sl.condition_id) {
                    if (auto cit = index.shops.conditions.find(sl.condition_id); cit != index.shops.conditions.end()) {
                        const auto &c = cit->second;
                        const bool merc_open =
                            free_view || (live_prog.valid && !live_prog.is_torna &&
                                          (live_prog.chapter >= 4u || live_prog.merc_group_rank() >= 1));
                        for (const auto &ci : c.items) {
                            const int ok = eval_cond_item(ci, live_prog);
                            const bool hide_contract = !free_view && ci.is_contract && ok == 0 && !merc_open;
                            std::string cl = ci.is_contract ? tr("   ↳ 契约条件 · 需要 ", "   ↳ Contract · Need ")
                                                            : tr("   ↳ 道具条件 · ", "   ↳ Item · ");
                            if (hide_contract) {
                                cl += tr("商铺契约书（第 4 章佣兵团解锁）", "Shop Contract (Ch.4+ Merc)");
                            } else {
                                if (ci.count == 0u) cl += tr("未持有 ", "Without ");
                                else if (!ci.is_contract) cl += tr("持有 ", "Hold ");
                                cl += ci.name.get(en);
                            }
                            uint32_t link_uid = 0;
                            std::vector<const world::QuestEntry *> vis_quests;
                            for (uint32_t uid : ci.quest_uids) {
                                if (const auto *qe = index.quests.find_uid(uid); qe && quest_visible(*qe)) {
                                    if (!link_uid) link_uid = uid;
                                    vis_quests.push_back(qe);
                                }
                            }
                            if (free_view) {
                                if (!ci.merc_missions.empty()) {
                                    cl += tr("（佣兵团：", " (Merc: ");
                                    for (size_t mi = 0; mi < ci.merc_missions.size(); ++mi) {
                                        if (mi) cl += " / ";
                                        cl += ci.merc_missions[mi].get(en);
                                    }
                                    cl += en ? ")" : "）";
                                } else if (!ci.quests.empty()) {
                                    cl += tr("（任务：", " (Quest: ") + ci.quests.front().get(en) + (en ? ")" : "）");
                                }
                            } else if (!vis_quests.empty()) {
                                const bool is_m = vis_quests.front()->kind == world::QuestKind::Merc;
                                cl += is_m ? tr("（佣兵团：", " (Merc: ") : tr("（任务：", " (Quest: ");
                                for (size_t vi = 0; vi < vis_quests.size(); ++vi) {
                                    if (vi) cl += " / ";
                                    cl += vis_quests[vi]->title.get(en);
                                }
                                cl += en ? ")" : "）";
                            } else if (!ci.merc_missions.empty()) {
                                if (!hide_contract) cl += tr("（需推进佣兵团任务）", " (via Merc Mission)");
                            } else if (!ci.quests.empty()) {
                                cl += tr("（需推进指定任务）", " (via quest)");
                            }
                            cl += "    " + std::string(status_tag(ok, en));
                            add(std::move(cl), link_uid ? A::Quest : A::Info, link_uid,
                                ok == 1 ? kMint : ok == 0 ? kAmber : (link_uid ? kCyan : kDim));
                        }
                        if (c.merc_rank_min || c.merc_rank_max) {
                            const int ok = eval_cond_merc(c, live_prog);
                            std::string ml = tr("   ↳ 佣兵团条件 · 需要佣兵团 Lv.", "   ↳ Merc Group · Need Lv.") +
                                             std::to_string(c.merc_rank_min);
                            if (c.merc_rank_max && c.merc_rank_max != c.merc_rank_min)
                                ml += "–" + std::to_string(c.merc_rank_max);
                            if (const int cur = live_prog.merc_group_rank(); cur >= 0)
                                ml += tr("（当前 Lv.", " (Now Lv.") + std::to_string(cur) + (en ? ")" : "）");
                            ml += "    " + std::string(status_tag(ok, en));
                            add(std::move(ml), A::Info, 0, ok == 1 ? kMint : ok == 0 ? kAmber : kDim);
                        }
                        if (c.scen_min || c.scen_max) {
                            const int ok = eval_cond_story(c, live_prog);
                            std::string sl_txt = tr("   ↳ 剧情条件 · ", "   ↳ Story · ");
                            if (c.scen_min >= 11000u) sl_txt += tr("伊拉篇主线进度", "Torna story progress");
                            else sl_txt += tr("主线第 ", "Main story Ch.") + std::to_string(std::max(1u, c.scen_min / 1000u)) + tr(" 章起", "+");
                            sl_txt += "    " + std::string(status_tag(ok, en));
                            add(std::move(sl_txt), A::Info, 0, ok == 1 ? kMint : ok == 0 ? kAmber : kDim);
                        }
                        if (c.talk_id) {
                            const int ok = eval_cond_talk(c, live_prog);
                            uint32_t link_talk = 0;
                            for (const auto &t : index.talks)
                                if (t.id == c.talk_id && talk_visible(t)) { link_talk = t.id; break; }
                            const bool show_talk = free_view || link_talk != 0u;
                            std::string tl = tr("   ↳ 牵绊对话 · 需要完成 ", "   ↳ Heart-to-Heart · Need ") +
                                             (show_talk && !c.talk_name.get(en).empty()
                                                  ? c.talk_name.get(en)
                                                  : tr("未解锁牵绊对话", "Locked Heart-to-Heart")) +
                                             "    " + status_tag(ok, en);
                            add(std::move(tl), link_talk ? A::Open : A::Info, link_talk,
                                ok == 1 ? kMint : ok == 0 ? kAmber : (link_talk ? kCyan : kDim));
                        }
                        for (const auto &q : c.quests) {
                            const int ok = eval_cond_quest_shop(q, index.quests, live_prog);
                            const auto *qe = index.quests.find(q.quest_id, q.is_torna);
                            const uint32_t link_uid = (qe && quest_visible(*qe)) ? qe->uid : 0u;
                            const bool show_q = free_view || link_uid != 0u;
                            std::string ql = tr("   ↳ 任务条件 · 需要 ", "   ↳ Quest · Need ") +
                                             (show_q && !q.title.get(en).empty()
                                                  ? q.title.get(en)
                                                  : tr("未解锁任务", "Locked Quest")) +
                                             "    " + status_tag(ok, en);
                            add(std::move(ql), link_uid ? A::Quest : A::Info, link_uid,
                                ok == 1 ? kMint : ok == 0 ? kAmber : (link_uid ? kCyan : kDim));
                        }
                        if (c.has_party) {
                            std::string pl = tr("   ↳ 队伍条件 · 需要指定角色在队", "   ↳ Party · Specific members");
                            if (free_view && !c.party_names.empty()) {
                                pl += " (";
                                for (size_t pi = 0; pi < c.party_names.size(); ++pi) {
                                    if (pi) pl += " / ";
                                    pl += c.party_names[pi].get(en);
                                }
                                pl += ")";
                            }
                            pl += "    " + std::string(status_tag(-1, en));
                            add(std::move(pl), A::Info, 0, kDim);
                        }
                        if (c.ach_set)
                            add(tr("   ↳ 牵绊环条件 · 需要达成对应节点    待确认",
                                   "   ↳ Affinity Chart · Need node unlock    Unverified"), A::Info, 0, kDim);
                        if (c.env_time || c.env_weather || c.env_tide)
                            add(tr("   ↳ 环境条件 · 需要特定时段或环境    待确认",
                                   "   ↳ Environment · Specific time/weather    Unverified"), A::Info, 0, kDim);
                        if (c.has_flag || c.has_other)
                            add(tr("   ↳ 进度条件 · 需满足特定事件旗标    待确认",
                                   "   ↳ Progress · Specific event flag    Unverified"), A::Info, 0, kDim);
                        if (c.any_of)
                            add(tr("   ↳ 以上条件满足任一即可", "   ↳ Any one condition above applies"), A::Info, 0, kDim);
                    } else {
                        add(tr("   ↳ 增售条件待确认", "   ↳ Stock unlock condition unverified"), A::Info, 0, kDim);
                    }
                }
            }
        };
        if (sh.shop_type == 0u) {
            append_stock(false);
            append_stock(true);
            if (bought_mask < 0) {
                add(tr("提示：当前实时库存可用状态与购买履历待确认。",
                       "Note: live stock availability and purchase history are unverified."),
                    A::Info, 0, kDim);
            }
        } else if (!sh.crafts.empty()) {
            add(tr("── 手艺 / 交换产出 ──", "── Craft / Exchange Outputs ──"), A::Info, 0, kCyan);
            for (const auto &cr : sh.crafts) {
                std::string row = (cr.is_add ? tr("追加配方  ", "Extra  ") : tr("常规配方  ", "Base  ")) + cr.name.get(en);
                if (cr.condition_id) row += tr("  ·  有解锁条件（待确认）", "  ·  Unlock condition unverified");
                A act = A::Info;
                size_t key = 0;
                if (cr.kind == world::ShopItemKind::Pouch && index.shops.pouch_items.contains(cr.item_id) &&
                    pouch_visible(index.shops.pouch_items.at(cr.item_id))) {
                    act = A::Pouch;
                    key = cr.item_id;
                }
                add(std::move(row), act, key, kWhite);
            }
            add(tr("提示：手艺与交换配方解锁状态与当前制作履历待确认。",
                   "Note: craft/exchange recipe unlock state and history are unverified."),
                A::Info, 0, kDim);
        }
        return lines;
    }

    // ---- 2. Pouch Item Detail Page ----
    if (shop_page.pouch_id) {
        const auto it = index.shops.pouch_items.find(shop_page.pouch_id);
        if (it == index.shops.pouch_items.end() || !pouch_visible(it->second)) {
            add(tr("防剧透已隐藏此收纳包道具", "Hidden by spoiler protection"));
            return lines;
        }
        const auto &p = it->second;
        std::string meta = p.category.get(en);
        if (p.price) meta += std::string("  ·  ") + tr("原价 ", "Base ") + price_str(p.price);
        if (p.duration_min) meta += std::string("  ·  ") + tr("持续 ", "Duration ") + std::to_string(p.duration_min) + tr(" 分钟", " min");
        if (p.max_hold) meta += std::string("  ·  ") + tr("上限 ", "Max ") + std::to_string(p.max_hold);
        if (p.trust) meta += std::string("  ·  ") + tr("信赖度 +", "Trust +") + std::to_string(p.trust);
        add(std::move(meta), A::Info, 0, kGold);

        const int cnt = live_prog.pouch_owned_count(p.id);
        add(cnt >= 0 ? tr("当前背包持有  ·  ", "Currently in bag  ·  ") + std::to_string(cnt)
                     : tr("当前背包持有  ·  待确认", "Currently in bag  ·  Unverified"),
            A::Info, 0, cnt > 0 ? kMint : kDim);

        if (!p.effects.get(en).empty())
            add(tr("效果  ·  ", "Effects  ·  ") + p.effects.get(en), A::Info, 0, kCyan);

        int shown_shops = 0;
        for (const auto &src : p.sources) {
            const auto sit = index.shops.shops.find(src.shop_id);
            if (sit == index.shops.shops.end() || !shop_source_visible(sit->second, src.is_add, src.condition_id)) continue;
            const auto &sh = sit->second;
            ++shown_shops;
            std::string row = (src.is_craft ? tr("手艺/交换  ›  ", "Craft/Exchange  ›  ")
                                            : tr("商铺  ›  ", "Shop  ›  ")) + sh.name.get(en);
            const auto *snpc = active_shop_npc(sh);
            const world::Text &sarea = (snpc && !snpc->area.cn.empty()) ? snpc->area : sh.area;
            if ((snpc || free_view || sh.npcs.empty()) && !sarea.get(en).empty()) row += "  ·  " + sarea.get(en);
            if (!src.is_craft) {
                row += src.is_add ? tr("  ·  追加库存", "  ·  Additional") : tr("  ·  默认库存", "  ·  Default");
                if (src.is_add && src.condition_id) {
                    if (auto cit = index.shops.conditions.find(src.condition_id); cit != index.shops.conditions.end()) {
                        const auto brief = shop_cond_brief(cit->second, en);
                        if (!brief.empty()) row += " (" + brief + ")";
                        const int ok = eval_shop_condition(cit->second, live_prog, &index.quests);
                        row += " · " + std::string(status_tag(ok, en));
                    }
                }
                if (sh.deed.item_id) {
                    const int d_own = live_prog.precious_owned(sh.deed.item_id);
                    row += d_own == 1 ? tr("  ·  权利书已持有", "  ·  Deed owned")
                         : d_own == 0 ? tr("  ·  有权利书", "  ·  Has Deed")
                                      : tr("  ·  权利书待确认", "  ·  Deed unverified");
                }
            }
            add(std::move(row), A::Shop, sh.id, src.is_craft ? kWhite : kCyan);
        }
        if (!shown_shops)
            add(tr("商铺  ·  暂无可见商铺或手艺来源", "Shops  ·  No visible shop or craft source"), A::Info, 0, kDim);
        int reward_links = 0;
        if (auto qit = index.quests.item_to_quests.find(p.id); qit != index.quests.item_to_quests.end()) {
            for (uint32_t uid : qit->second) {
                const auto *qe = index.quests.find_uid(uid);
                if (!qe || !quest_visible(*qe)) continue;
                add(tr("任务报酬  ›  ", "Quest reward  ›  ") + qe->title.get(en), A::Quest, uid, kGold);
                ++reward_links;
            }
        }
        if (free_view && !reward_links) {
            for (const auto &rw : p.rewards)
                add(tr("任务奖励配置  ·  ", "Listed quest reward  ·  ") + rw.get(en), A::Info, 0, kGold);
        }
        return lines;
    }

    // ---- 3. Core Chip Detail Page ----
    if (shop_page.chip_id) {
        const auto it = index.shops.chips.find(shop_page.chip_id);
        if (it == index.shops.chips.end() || !chip_visible(it->second)) {
            add(tr("防剧透已隐藏此晶片", "Hidden by spoiler protection"));
            return lines;
        }
        const auto &ch = it->second;
        std::string meta = tr("武器晶片  ·  品级 ", "Core Chip  ·  Rank ") + std::to_string(ch.rank);
        if (ch.price) meta += std::string("  ·  ") + tr("本篇 ", "Main ") + price_str(ch.price);
        if (ch.price_ira && (free_view || field.torna()))
            meta += std::string("  ·  ") + tr("伊拉 ", "Torna ") + price_str(ch.price_ira);
        add(std::move(meta), A::Info, 0, kGold);

        const int cnt = live_prog.chip_owned_count(ch.id);
        add(cnt >= 0 ? tr("当前背包持有  ·  ", "Currently in bag  ·  ") + std::to_string(cnt)
                     : tr("当前背包持有  ·  待确认", "Currently in bag  ·  Unverified"),
            A::Info, 0, cnt > 0 ? kMint : kDim);

        int shown_shops = 0;
        for (const auto &ref : ch.shops) {
            const auto sit = index.shops.shops.find(ref.shop_id);
            if (sit == index.shops.shops.end() || !shop_source_visible(sit->second, ref.is_add, ref.condition_id)) continue;
            const auto &sh = sit->second;
            ++shown_shops;
            std::string row = tr("商铺  ›  ", "Shop  ›  ") + sh.name.get(en);
            const auto *snpc = active_shop_npc(sh);
            const world::Text &sarea = (snpc && !snpc->area.cn.empty()) ? snpc->area : sh.area;
            if ((snpc || free_view || sh.npcs.empty()) && !sarea.get(en).empty()) row += "  ·  " + sarea.get(en);
            row += ref.is_add ? tr("  ·  追加库存", "  ·  Additional") : tr("  ·  默认库存", "  ·  Default");
            if (ref.is_add && ref.condition_id) {
                if (auto cit = index.shops.conditions.find(ref.condition_id); cit != index.shops.conditions.end()) {
                    const auto brief = shop_cond_brief(cit->second, en);
                    if (!brief.empty()) row += " (" + brief + ")";
                    const int ok = eval_shop_condition(cit->second, live_prog, &index.quests);
                    row += " · " + std::string(status_tag(ok, en));
                }
            }
            if (sh.deed.item_id) {
                const int d_own = live_prog.precious_owned(sh.deed.item_id);
                row += d_own == 1 ? tr("  ·  权利书已持有", "  ·  Deed owned")
                     : d_own == 0 ? tr("  ·  有权利书", "  ·  Has Deed")
                                  : tr("  ·  权利书待确认", "  ·  Deed unverified");
            }
            add(std::move(row), A::Shop, sh.id, kCyan);
        }
        if (!shown_shops)
            add(tr("商铺  ·  普通商铺未查到销售记录", "Shops  ·  No regular shop listing found"), A::Info, 0, kDim);

        int shown_drops = 0;
        if (ch.drop_idx < index.drops.size()) {
            for (const auto &src : index.drops[ch.drop_idx].sources) {
                if (!drop_visible(src)) continue;
                const auto &m = index.entries[src.entryIndex];
                add((src.isQuest ? tr("任务掉落  ›  ", "Quest drop  ›  ") : tr("怪物掉落  ›  ", "Monster drop  ›  ")) +
                    m.name.get(en) + "    " + m.area.get(en),
                    A::Monster, src.entryIndex, kCyan);
                ++shown_drops;
            }
        }
        if (!shown_drops)
            add(tr("怪物掉落  ·  暂无可见掉落来源", "Monster drops  ·  No visible drop sources"), A::Info, 0, kDim);
        int reward_links = 0;
        if (auto qit = index.quests.item_to_quests.find(ch.id); qit != index.quests.item_to_quests.end()) {
            for (uint32_t uid : qit->second) {
                const auto *qe = index.quests.find_uid(uid);
                if (!qe || !quest_visible(*qe)) continue;
                add(tr("任务报酬  ›  ", "Quest reward  ›  ") + qe->title.get(en), A::Quest, uid, kGold);
                ++reward_links;
            }
        }
        if (free_view && !reward_links) {
            for (const auto &rw : ch.rewards)
                add(tr("任务奖励配置  ·  ", "Listed quest reward  ·  ") + rw.get(en), A::Info, 0, kGold);
        }
        return lines;
    }

    // ---- 4. Top-level Directory (cached per revision/filter/language) ----
    if (shop_directory.visit == field.token && shop_directory.revision == seen_state_rev &&
        shop_directory.data == seen_data_rev && shop_directory.filter == shop_page.filter &&
        shop_directory.english == en && shop_directory.free == free_view) {
        return shop_directory.rows;
    }

    if (shop_page.filter == 0 || shop_page.filter == 3) {
        for (const auto &[sid, sh] : index.shops.shops) {
            if (!shop_visible(sh)) continue;
            const auto *npc = active_shop_npc(sh);
            const bool is_local = map && ((npc && npc->map == map) || sh.map == map);
            if (shop_page.filter == 3 && !is_local) continue;
            std::string row = sh.name.get(en) + "  ·  " + sh.category.get(en);
            const world::Text &area = (npc && !npc->area.cn.empty()) ? npc->area : sh.area;
            if ((npc || free_view || sh.npcs.empty()) && !area.get(en).empty()) row += "  ·  " + area.get(en);
            if (sh.shop_type == 0u) {
                size_t defs = 0, adds = 0;
                for (const auto &sl : sh.stock) (sl.is_add ? adds : defs) += 1;
                row += tr("    默认 ", "    Def ") + std::to_string(defs);
                if (adds) row += tr(" + 追加 ", " + Add ") + std::to_string(adds);
                if (sh.deed.item_id) {
                    const int own = live_prog.precious_owned(sh.deed.item_id);
                    const int bmask = live_prog.shop_bought_mask(sh.deed.priv_flag);
                    if (own == 1) row += tr("    权利书·已持有", "    Deed · Owned");
                    else if (bmask >= 0) {
                        const unsigned req = world::shop_mask_popcount(sh.deed.required_mask);
                        const unsigned got = world::shop_mask_popcount(static_cast<uint32_t>(bmask) & sh.deed.required_mask);
                        row += got >= req && req
                                   ? tr("    权利书·可购买", "    Deed · Ready")
                                   : tr("    权利书 ", "    Deed ") + std::to_string(got) + "/" + std::to_string(req);
                    } else {
                        row += tr("    权利书", "    Deed");
                    }
                }
            } else {
                row += tr("    产出 ", "    Crafts ") + std::to_string(sh.crafts.size());
            }
            add(std::move(row), A::Shop, sid, is_local ? kMint : kWhite);
        }
    } else if (shop_page.filter == 1) {
        for (const auto &[pid, p] : index.shops.pouch_items) {
            if (!pouch_visible(p)) continue;
            int shop_cnt = 0, craft_cnt = 0;
            for (const auto &src : p.sources) {
                auto sit = index.shops.shops.find(src.shop_id);
                if (sit == index.shops.shops.end() || !shop_source_visible(sit->second, src.is_add, src.condition_id)) continue;
                if (src.is_craft) ++craft_cnt; else ++shop_cnt;
            }
            std::string row = p.name.get(en);
            if (!p.category.get(en).empty()) row += "  ·  " + p.category.get(en);
            if (shop_cnt) row += tr("    商铺 ", "    Shops ") + std::to_string(shop_cnt);
            if (craft_cnt) row += tr("    手艺 ", "    Craft ") + std::to_string(craft_cnt);
            if (!shop_cnt && !craft_cnt) row += tr("    非商铺来源", "    Non-shop");
            const int cnt = live_prog.pouch_owned_count(pid);
            if (cnt > 0) row += tr("    持有 ", "    Bag ") + std::to_string(cnt);
            if (!p.effects.get(en).empty()) row += "    " + p.effects.get(en);
            add(std::move(row), A::Pouch, pid, cnt > 0 ? kMint : kWhite);
        }
    } else if (shop_page.filter == 2) {
        for (const auto &[cid, ch] : index.shops.chips) {
            if (!chip_visible(ch)) continue;
            int shop_cnt = 0, drop_cnt = 0;
            for (const auto &ref : ch.shops) {
                auto sit = index.shops.shops.find(ref.shop_id);
                if (sit != index.shops.shops.end() && shop_source_visible(sit->second, ref.is_add, ref.condition_id)) ++shop_cnt;
            }
            if (ch.drop_idx < index.drops.size()) {
                for (const auto &src : index.drops[ch.drop_idx].sources)
                    if (drop_visible(src)) ++drop_cnt;
            }
            std::string row = ch.name.get(en) + tr("  ·  品级 ", "  ·  Rank ") + std::to_string(ch.rank);
            if (shop_cnt) row += tr("    商铺 ", "    Shops ") + std::to_string(shop_cnt);
            if (drop_cnt) row += tr("    掉落 ", "    Drops ") + std::to_string(drop_cnt);
            if (!shop_cnt && !drop_cnt) row += tr("    来源待确认", "    Source unknown");
            const int cnt = live_prog.chip_owned_count(cid);
            if (cnt > 0) row += tr("    持有 ", "    Bag ") + std::to_string(cnt);
            add(std::move(row), A::Chip, cid, shop_cnt ? kWhite : kCyan);
        }
    }

    if (lines.empty())
        add(tr("暂无可见商铺或道具，可按 Y 切换分类或切换自由鉴赏",
               "No visible entries. Press Y to switch category or toggle Free View."));
    shop_directory = {field.token, seen_state_rev, seen_data_rev, shop_page.filter, en, free_view, lines};
    return lines;
}

bool WorldPanel::input_shops(const Event &e, Rect r, float s) {
    ShopLayout l(r, s);
    auto click = [&](Rect a) {
        return e.mouse_click && e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, a);
    };
    const bool in_detail = shop_page.shop_id || shop_page.pouch_id || shop_page.chip_id;
    if (e.cancel || (in_detail && click(l.back))) {
        if (!history.empty()) {
            restore_page();
            return true;
        }
        if (in_detail) {
            const int next_filter =
                (shop_page.shop_id && (shop_page.filter == 1 || shop_page.filter == 2)) ? 0 : shop_page.filter;
            shop_page = {0, 0, 0, next_filter, 0, 0, false};
            shop_route = {};
            return true;
        }
        return false;
    }
    if (e.action_x || click(l.clear)) {
        if (nav::clear_collection_pin())
            ui::push_toast(tr("已取消导航", "Pin cleared"), "");
        return false;
    }
    if (!in_detail && (e.action_y || click(l.filter))) {
        shop_page.filter = (shop_page.filter + 1) % 4;
        shop_page.cursor = 0;
        return false;
    }
    const auto lines = shop_lines();
    const int n = int(lines.size());
    if (!n) return false;
    const int first = list_first(shop_page.cursor, n, l.capacity);
    shop_page.cursor = std::clamp(
        shop_page.cursor + int(e.down) - int(e.up) + (e.mouse_wheel_y < 0) - (e.mouse_wheel_y > 0) +
            (int(e.right) - int(e.left)) * l.capacity,
        0, n - 1);
    bool open = e.confirm;
    for (int i = 0; i < l.capacity && first + i < n; ++i) {
        if (click(l.row(i))) {
            shop_page.cursor = first + i;
            open = true;
        }
    }
    if (!open) return false;
    const auto &line = lines[shop_page.cursor];
    using A = TalkAction;
    if (line.action == A::Shop) open_shop(uint32_t(line.key));
    else if (line.action == A::Pouch) open_pouch(uint32_t(line.key));
    else if (line.action == A::Chip) open_chip(uint32_t(line.key));
    else if (line.action == A::Quest) open_quest(uint32_t(line.key));
    else if (line.action == A::Open) open_talk(uint32_t(line.key));
    else if (line.action == A::Monster) jump_to_monster_entry(line.key);
    else if (line.action == A::ShopPin) route_shop();
    else if (line.action == A::ShopNpcCycle) {
        if (auto it = index.shops.shops.find(shop_page.shop_id);
            it != index.shops.shops.end() && it->second.npcs.size() > 1) {
            const auto &npcs = it->second.npcs;
            size_t base_idx = shop_page.npc_idx;
            if (!shop_page.npc_manual) {
                if (const auto *cur = active_shop_npc(it->second)) {
                    for (size_t i = 0; i < npcs.size(); ++i)
                        if (&npcs[i] == cur) { base_idx = i; break; }
                }
            }
            for (size_t step = 1; step <= npcs.size(); ++step) {
                const size_t cand = (base_idx + step) % npcs.size();
                if (shop_npc_visible(npcs[cand])) {
                    shop_page.npc_idx = cand;
                    shop_page.npc_manual = true;
                    shop_route = {};
                    break;
                }
            }
        }
    }
    return false;
}

void WorldPanel::draw_shops(const Canvas &c, Rect r, float alpha) const {
    const float s = c.scale;
    const bool en = ui::hub_english();
    ShopLayout l(r, s);
    const auto lines = shop_lines();
    const int n = int(lines.size());
    const int cursor = std::clamp(shop_page.cursor, 0, std::max(0, n - 1));
    const bool in_detail = shop_page.shop_id || shop_page.pouch_id || shop_page.chip_id;

    std::string heading = tr("商铺与商品", "Shops & Goods");
    if (shop_page.shop_id) {
        if (auto it = index.shops.shops.find(shop_page.shop_id); it != index.shops.shops.end() && shop_visible(it->second))
            heading = tr("商铺  /  ", "Shop  /  ") + it->second.name.get(en);
    } else if (shop_page.pouch_id) {
        if (auto it = index.shops.pouch_items.find(shop_page.pouch_id);
            it != index.shops.pouch_items.end() && pouch_visible(it->second))
            heading = tr("收纳包  /  ", "Pouch  /  ") + it->second.name.get(en);
    } else if (shop_page.chip_id) {
        if (auto it = index.shops.chips.find(shop_page.chip_id);
            it != index.shops.chips.end() && chip_visible(it->second))
            heading = tr("晶片  /  ", "Chip  /  ") + it->second.name.get(en);
    }

    if (in_detail || !history.empty()) {
        ui::sdf::button(c, l.back, tr("返回  B", "Back  B"), false, alpha, 14);
    } else {
        const char *flabel = shop_page.filter == 1 ? tr("收纳包  Y", "Pouch  Y")
                           : shop_page.filter == 2 ? tr("晶片  Y", "Chips  Y")
                           : shop_page.filter == 3 ? tr("本区  Y", "Local  Y")
                                                   : tr("商铺  Y", "Shops  Y");
        ui::sdf::button(c, l.filter, flabel, false, alpha, 14);
    }
    ui::sdf::button(c, l.clear, tr("取消导航  X", "Clear pin  X"), false, alpha, 13);
    ui::sdf::label(c, r.x + 124 * s, r.y + 5 * s, 18, kGold, heading, r.w - 262 * s);

    const int first = list_first(cursor, n, l.capacity);
    for (int j = 0; j < l.capacity && first + j < n; ++j) {
        const auto &line = lines[first + j];
        const auto box = l.row(j);
        const bool focus = first + j == cursor;
        if (line.action == TalkAction::ShopPin) {
            const float width = std::min(box.w, (en ? 228.f : 168.f) * s);
            const std::string label = tr("导航至店员", "Navigate to clerk");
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
        std::to_string(n ? cursor + 1 : 0) + " / " + std::to_string(n) +
        tr("    ↑↓ 选择    ←→ 翻页", "    Up/Down Select    Left/Right Page") +
        (!in_detail ? tr("    Y 切商铺/收纳包/晶片/本区    A 查看", "    Y Filter    A Open")
         : n && lines[cursor].action == TalkAction::ShopPin ? tr("    A 导航至店员", "    A Navigate to clerk")
                                                            : tr("    A 查看关联    B 返回", "    A Open link    B Back"));
    ui::sdf::label(c, r.x, r.y + r.h - 26 * s, 14, kDim, footer, r.w);
}

} // namespace xc2::guide::detail
