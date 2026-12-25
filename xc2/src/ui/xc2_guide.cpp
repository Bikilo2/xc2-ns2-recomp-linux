// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/xc2_hub_language.h"
#include "xc2_guide.h"
#include "xc2_world_codex.h"
#include "xc2_quick_hub.h"
#include "../saves/xc2_save_slots.h"
#include "../studio/xc2_model_studio.h"
#include "../xc2_nav_overlay.h"
#include "nxrt/log.h"
#include "nxrt/services.h"

#include <chrono>
#include <cstdio>
#include <future>
#include <memory>
#include <mutex>

namespace xc2::guide {
namespace {
using Rect = nxrt::gfx::RectF;
using Canvas = nxrt::gfx::CanvasBuildCtx;
using Event = ui::HubInputEvent;

std::string language() {
    const auto choice = ui::hub_language.load();
    if (choice == ui::HubLanguage::English)
        return "gb";
    if (choice == ui::HubLanguage::Chinese)
        return "cn";
    using L = nxrt::services::Language;
    switch (nxrt::services::profile().language) {
    case L::Japanese:
        return "jp";
    case L::SimplifiedChinese:
        return "cn";
    case L::TraditionalChinese:
    case L::Chinese:
    case L::Taiwanese:
        return "tw";
    case L::Korean:
        return "kr";
    case L::French:
    case L::CanadianFrench:
        return "fr";
    case L::German:
        return "ge";
    case L::Italian:
        return "it";
    case L::Spanish:
    case L::LatinAmericanSpanish:
        return "sp";
    default:
        return "gb";
    }
}

float distance(Point a, Point b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}

constexpr uint32_t gold = 0xF5D27AFFu, cyan = 0x70DEEDFFu, white = 0xEDF7FFFFu, dim = 0x9AB7CEFFu;

void box(const Canvas &c, Rect r, bool focus, float alpha) {
    nxrt::gfx::SdfDrawParams p{};
    p.mode = nxrt::gfx::SdfMode::ChamferBox;
    p.x = r.x;
    p.y = r.y;
    p.w = r.w;
    p.h = r.h;
    p.bevel_px = 7 * c.scale;
    p.border_px = c.scale;
    p.alpha = alpha;
    p.fill_rgba0 = focus ? 0x1B4863F0u : 0x0D2239E0u;
    p.fill_rgba1 = focus ? 0x12344FF0u : 0x08182DE0u;
    p.border_rgba = focus ? gold : 0x47749399u;
    c.emit_sdf(p);
}

float width(const Canvas &c, float size, const std::string &s) {
    float w = 0, h = 0;
    c.measure_text(size, s.c_str(), &w, &h);
    return w;
}

void label(const Canvas &c, float x, float y, float size, uint32_t color, std::string s, float maxw) {
    const float font = size * c.scale;
    if (width(c, font, s) > maxw) {
        const float tail = width(c, font, "…");
        while (!s.empty() && width(c, font, s) + tail > maxw) {
            size_t i = s.size() - 1;
            while (i && (s[i] & 0xc0) == 0x80)
                --i;
            s.resize(i);
        }
        s += "…";
    }
    c.text(x, y, font, color, s.c_str());
}

// Respect authored line breaks, fitting long translations without splitting UTF-8 code points.
void prose(const Canvas &c, Rect r, const std::string &text) {
    std::vector<std::string> lines;
    float font = 22 * c.scale;
    for (;;) {
        lines.clear();
        std::string line;
        for (size_t i = 0; i < text.size();) {
            size_t end = i + 1;
            while (end < text.size() && (text[end] & 0xc0) == 0x80)
                ++end;
            auto ch = text.substr(i, end - i);
            if (ch == "\n") {
                lines.push_back(line);
                line.clear();
            } else {
                if (!line.empty() && width(c, font, line + ch) > r.w) {
                    const auto split = ui::hub_english() ? line.rfind(' ') : std::string::npos;
                    if (split != std::string::npos && split && ch != " ") {
                        lines.push_back(line.substr(0, split));
                        line.erase(0, split + 1);
                    } else {
                        lines.push_back(line);
                        line.clear();
                    }
                }
                if (!line.empty() || ch != " ")
                    line += ch;
            }
            i = end;
        }
        if (!line.empty())
            lines.push_back(line);
        if (font * 1.43f * lines.size() <= r.h || font <= 11 * c.scale)
            break;
        font -= c.scale;
    }
    float y = r.y;
    for (const auto &line : lines) {
        if (y + font > r.y + r.h)
            break;
        c.text(r.x, y, font, white, line.c_str());
        y += font * 1.43f;
    }
}

struct Layout {
    Rect list, detail, prev, next, action, clear;
    float pitch;
    int visible;
    Layout(Rect r, float s) {
        float w = r.w * .345f, x = r.x + w + 16 * s, dw = r.w - w - 16 * s, y = r.y + r.h - 46 * s;
        list = {r.x, r.y + 42 * s, w, r.h - 42 * s};
        detail = {x, r.y, dw, r.h};
        pitch = 40 * s;
        visible = std::max(1, static_cast<int>(list.h / pitch));
        prev = {x + 18 * s, y, 74 * s, 32 * s};
        next = {x + 100 * s, y, 74 * s, 32 * s};
        action = {x + dw - 188 * s, y, 170 * s, 32 * s};
        clear = {x + dw - 155 * s, r.y + 14 * s, 137 * s, 31 * s};
    }
    Rect row(int index) const { return {list.x, list.y + pitch * index, list.w, pitch * .9f}; }
};

struct Panel {
    explicit Panel(bool collect) : collection(collect) {}
    const bool collection;
    std::mutex mu;
    uint64_t visit = 0;
    bool active = false, reveal = false, ready = false, resort = false;
    std::string key, pending, map_name, res, tracking;
    uint32_t map = 0;
    Point player{};
    bool located = false;
    using Editions = std::map<std::string, Book>;
    std::future<Editions> job;
    Editions editions;
    std::string edition;
    Book book;
    int selected = 0, page = 0;
    int count() const { return static_cast<int>(collection ? book.items.size() : book.lessons.size()); }
    int pages() const {
        return static_cast<int>(collection ? book.items[selected].spots.size()
                                           : book.lessons[selected].pages.size());
    }
    int first(const Layout &l) const {
        return std::clamp(selected - l.visible / 2, 0, std::max(0, count() - l.visible));
    }
    void opened(bool value) {
        std::lock_guard guard(mu);
        active = value;
        if (!count())
            key.clear();
        reveal = collection;
        ready = false;
        map = 0;
        located = false;
        selected = page = 0;
    }
    void tick() {
        std::lock_guard guard(mu);
        if (!active)
            return;
        ready = false;
        if (collection) {
            tracking = nav::collection_pin_name();
            const auto field = saves::codex_field();
            const auto id = field.torna() ? 0u : field.map();
            if (field.token != visit) {
                visit = field.token;
                map = 0;
            }
            if (!id) {
                map = 0;
                located = false;
                return;
            }
            const bool was_located = located;
            located = nav::field_position(id, player.x, player.y, player.z);
            if (located != was_located && id == map)
                NXLOG_I("guide", "map=%u position=%d", id, int(located));
            if (id != map) {
                char name[256]{}, resource[64]{};
                nav::resolve_map_label(id, name, sizeof name, resource, sizeof resource);
                map = id;
                NXLOG_I("guide", "browse map=%u resource=%s position=%d", id, resource[0] ? resource : "archive",
                        int(located));
                map_name = name[0] ? name : "地图 " + std::to_string(id);
                res = resource;
                selected = page = 0;
                resort = true;
            }
        }
        const auto lang = language();
        const auto wanted = collection ? res + "/" + std::to_string(map) : std::string("lessons");
        if (job.valid()) {
            if (job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return;
            Editions result;
            try {
                result = job.get();
            } catch (const std::exception &error) {
                NXLOG_W("guide", "archive task failed: %s", error.what());
            }
            if (pending == wanted) {
                editions = std::move(result);
                edition.clear();
                book = {};
                key = pending;
                selected = page = 0;
                resort = collection;
            }
        }
        if (key != wanted) {
            pending = wanted;
            try {
                job = std::async(std::launch::async, [lang, resource = res, id = map] {
                    Editions result;
                    for (const auto &code : {lang, std::string("cn"), std::string("gb")})
                        if (!result.contains(code))
                            result.emplace(code, load(code, resource, id));
                    return result;
                });
            } catch (const std::exception &error) {
                NXLOG_W("guide", "cannot start worker: %s", error.what());
                book = {};
                editions.clear();
                edition.clear();
                key = wanted;
            }
            return;
        }
        if (edition != lang) {
            // Keep the same collection point even if a locale is missing an item.
            uint32_t item_id = 0, spot_row = 0;
            if (collection && count()) {
                item_id = book.items[selected].id;
                spot_row = book.items[selected].spots[page].row;
            }
            if (!edition.empty())
                editions[edition] = std::move(book);
            book = std::move(editions[lang]);
            if (item_id) {
                const auto it = std::find_if(book.items.begin(), book.items.end(),
                                             [&](const Item &item) { return item.id == item_id; });
                if (it != book.items.end()) {
                    selected = static_cast<int>(it - book.items.begin());
                    const auto spot = std::find_if(it->spots.begin(), it->spots.end(),
                                                   [&](const Spot &entry) { return entry.row == spot_row; });
                    page = spot == it->spots.end() ? 0 : static_cast<int>(spot - it->spots.begin());
                }
            }
            edition = lang;
            selected = std::clamp(selected, 0, std::max(0, count() - 1));
            page = count() ? std::clamp(page, 0, pages() - 1) : 0;
            NXLOG_I("guide", "show %s/%s (%d entries)", lang.c_str(), key.c_str(), count());
        }
        if (resort) {
            const auto sort_spots = [&](Book &b) {
                for (auto &item : b.items)
                    std::stable_sort(item.spots.begin(), item.spots.end(), [&](const Spot &a, const Spot &b) {
                        return located ? distance(player, a.pos) < distance(player, b.pos) : a.row < b.row;
                    });
            };
            sort_spots(book);
            for (auto &entry : editions)
                sort_spots(entry.second);
            resort = false;
        }
        if (collection && !tracking.empty()) {
            for (const auto &[code, other] : editions) {
                auto old = std::find_if(other.items.begin(), other.items.end(),
                                        [&](const Item &item) { return item.name == tracking; });
                if (old == other.items.end())
                    continue;
                auto translated = std::find_if(book.items.begin(), book.items.end(),
                                               [&](const Item &item) { return item.id == old->id; });
                if (translated != book.items.end())
                    tracking = translated->name;
                break;
            }
        }
        ready = true;
    }
    bool input(const Event &e, Rect r, float s) {
        std::lock_guard guard(mu);
        if (!active)
            return false;
        Layout l(r, s);
        auto clicked = [&](Rect a) {
            return e.mouse_click && e.mouse_in_safe && e.mouse_x >= a.x && e.mouse_x < a.x + a.w &&
                   e.mouse_y >= a.y && e.mouse_y < a.y + a.h;
        };
        if (collection && (e.action_x || (!tracking.empty() && clicked(l.clear)))) {
            if (nav::clear_collection_pin())
                ui::push_toast(ui::tr("已取消图鉴导航","Codex pin cleared"),ui::tr("已恢复任务追踪","Quest tracking restored"));
            tracking.clear();
            return false;
        }
        if (!ready || !count())
            return false;
        if (!reveal) {
            if (e.confirm || clicked(l.action))
                reveal = true;
            return false;
        }
        if (e.cancel && !collection) {
            reveal = false;
            return true;
        }
        int choice = selected;
        const bool detail_wheel = e.mouse_in_safe && e.mouse_x >= l.detail.x;
        const int wheel = (e.mouse_wheel_y < 0) - (e.mouse_wheel_y > 0);
        choice += int(e.down) - int(e.up) + (detail_wheel ? 0 : wheel);
        for (int j = 0; j < l.visible && first(l) + j < count(); ++j)
            if (clicked(l.row(j)))
                choice = first(l) + j;
        choice = std::clamp(choice, 0, count() - 1);
        if (choice != selected) {
            selected = choice;
            page = 0;
        }
        const int delta =
            int(e.right || clicked(l.next)) - int(e.left || clicked(l.prev)) + (detail_wheel ? wheel : 0);
        page = std::clamp(page + delta, 0, pages() - 1);
        if (e.confirm || clicked(l.action)) {
            if (!collection) {
                page = (page + 1) % pages();
                return false;
            }
            auto &item = book.items[selected];
            const auto p = item.spots[page].pos;
            char resource[64]{};
            nav::resolve_map_label(map, nullptr, 0, resource, sizeof resource);
            if (map && saves::guide_field_map() == map && !book.resource.empty() &&
                (!resource[0] || book.resource == resource) &&
                nav::pin_collection(visit, p.x, p.y, p.z, item.name)) {
                ui::push_toast(ui::tr("已设为采集目标", "Collection pin set"),
                               item.name + ui::tr("   ·   F4 可取消追踪", "   ·   F4 to clear"));
                ui::close_quick_hub();
            } else
                ui::push_toast(ui::tr("暂时无法导航", "Cannot pin here"),
                               ui::tr("请回到当前地图的探索状态", "Return to the current field map."));
        }
        return false;
    }
    void draw(const Canvas &c, Rect r, float alpha) const {
        if (!active)
            return;
        const float s = c.scale;
        Layout l(r, s);
        auto button = [&](Rect a, const std::string &text, bool focus = false) {
            box(c, a, focus, alpha);
            label(c, a.x + 12 * s, a.y + 7 * s, 15, focus ? gold : cyan, text, a.w - 20 * s);
        };
        auto message = [&](const std::string &title, const std::string &hint) {
            box(c, r, false, alpha);
            label(c, r.x + 32 * s, r.y + 58 * s, 24, gold, title, r.w - 64 * s);
            label(c, r.x + 32 * s, r.y + 110 * s, 17, white, hint, r.w - 64 * s);
        };
        if (!ready || !count() || !reveal) {
            if (collection && !map)
                message(
                    xc2::ui::tr("当前地图不可用", "Waiting for a map"),
                    xc2::ui::tr(
                        "正在等待本篇地图编号。标题、读档期间及伊拉模式不可用。",
                        "Open the main story to browse gathering spots. Unavailable while loading or in Torna."));
            else if (!ready)
                message(xc2::ui::tr("正在整理资料…", "Loading…"),
                        xc2::ui::tr("从本机游戏资源读取，请稍候。", "Reading local game data."));
            else if (!count())
                message(collection ? xc2::ui::tr("当前区域没有可定位的采集点", "No gathering spots in this area")
                                   : xc2::ui::tr("未找到本篇教学", "No battle lessons found"),
                        xc2::ui::tr("请检查游戏数据或切换区域后重试。",
                                    "Check your game files or try a different area."));
            else {
                message(xc2::ui::tr("本篇战斗教学回顾", "Battle lessons"),
                        xc2::ui::tr("包含后期战斗机制和剧情提示。尚未按存档筛选，展开将显示全部课程。",
                                    "All lessons will be shown, including spoilers for later chapters."));
                button(l.action, xc2::ui::tr("查看全部课程  ›", "All lessons  ›"), true);
            }
            if (collection && !tracking.empty())
                button(l.clear, xc2::ui::tr("取消追踪", "Clear pin"));
            return;
        }
        const float x = l.detail.x + 24 * s, y = r.y, w = l.detail.w - 48 * s;
        box(c, l.detail, false, alpha);
        label(c, r.x, y + 6 * s, 17, cyan,
              (collection ? xc2::ui::tr("本区采集物   ", "Collectibles   ")
                          : xc2::ui::tr("战斗教学   ", "Lessons   ")) +
                  std::to_string(selected + 1) + " / " + std::to_string(count()),
              l.list.w);
        for (int j = 0; j < l.visible && first(l) + j < count(); ++j) {
            const int i = first(l) + j;
            const auto a = l.row(j);
            box(c, a, i == selected, alpha);
            label(c, a.x + 14 * s, a.y + 8 * s, 16, i == selected ? gold : white,
                  collection ? book.items[i].name : book.lessons[i].title, a.w - 28 * s);
        }
        const auto counter = std::to_string(page + 1) + " / " + std::to_string(pages());
        if (collection) {
            const auto &item = book.items[selected];
            const auto &spot = item.spots[page];
            label(c, x, y + 20 * s, 16, cyan,
                  (book.area.empty() ? map_name : book.area) + xc2::ui::tr("   /   采集点 ", "   /   Spot ") +
                      counter,
                  w - 142 * s);
            if (!tracking.empty())
                button(l.clear, xc2::ui::tr("取消追踪", "Clear pin"));
            label(c, x, y + 72 * s, 26, gold, item.name, w);
            char buf[180];
            std::snprintf(
                buf, sizeof buf,
                xc2::ui::tr("直线距离  %.1f m      高差  %+.1f m", "Distance  %.1f m     Height  %+.1f m"),
                distance(player, spot.pos), spot.pos.y - player.y);
            label(c, x, y + 138 * s, 21, white,
                  located ? buf : xc2::ui::tr("定位中 · 可先钉选目标", "Locating… You can still pin a spot."), w);
            std::snprintf(buf, sizeof buf, "#%u     X %.1f     Y %.1f     Z %.1f", spot.row, spot.pos.x,
                          spot.pos.y, spot.pos.z);
            label(c, x, y + 181 * s, 16, dim, buf, w);
            label(c, x, y + 241 * s, 16, cyan,
                  spot.conditional ? xc2::ui::tr("此点有出现条件，可能受时间、天气或进度限制。",
                                                 "May depend on time, weather or story progress.")
                                   : xc2::ui::tr("此处可能采集到该物品，实际产出随机。",
                                                 "You may find this item here. Drops vary."),
                  w);
            label(c, x, y + 277 * s, 15, dim,
                  xc2::ui::tr("距离和高差为估算值，实际路线可能更远。",
                              "Distances are estimates. The route may be longer."),
                  w);
            if (!tracking.empty())
                label(c, x, y + 327 * s, 16, gold, xc2::ui::tr("正在追踪   ", "Tracking   ") + tracking, w);
            button(l.action, xc2::ui::tr("钉选并导航  ›", "Pin and navigate  ›"), true);
        } else {
            const auto &lesson = book.lessons[selected];
            label(c, x, y + 22 * s, 16, cyan,
                  xc2::ui::tr("本篇战斗教学     /     第 ", "Battle lessons     /     Page ") + counter +
                      xc2::ui::tr(" 页", ""),
                  w);
            label(c, x, y + 64 * s, 23, gold, lesson.title, w);
            prose(c, {x, y + 116 * s, w, r.h - 188 * s}, lesson.pages[page]);
            button(l.action,
                   page + 1 == pages() ? xc2::ui::tr("从头回顾", "Start over")
                                       : xc2::ui::tr("下一页  ›", "Next page  ›"),
                   true);
        }
        button(l.prev, xc2::ui::tr("‹  上一", "‹ Prev"));
        button(l.next, xc2::ui::tr("下一  ›", "Next ›"));
    }
};
using ui::tr;
using world::Target;

struct WorldLayout {
    Rect monsters, gathering, blades, body, clear;
    std::array<Rect, 3> scope;
    std::array<Rect, 2> target;
    Rect view;
    Rect btn_full, btn_head, btn_reset, btn_weapon;
    float monster_pitch = 52.f;
    int monster_visible = 10;
    WorldLayout(Rect r, float s) {
        auto tab = [&](float x, float w) { return Rect{r.x + x * s, r.y, w * s, 34 * s}; };
        monsters  = tab(0,   148);
        gathering = tab(156, 134);
        blades    = tab(298, 168);
        body = {r.x, r.y + 48 * s, r.w, r.h - 48 * s};
        scope = {tab(484, 128), tab(620, 126), tab(754, 110)};
        clear = tab(878, 152);
        Layout l(body, s);
        monster_pitch = 52 * s;
        monster_visible = std::max(1, static_cast<int>(l.list.h / monster_pitch));
        view = {l.detail.x + 14 * s, l.detail.y + 12 * s, l.detail.w - 28 * s, std::min(372 * s, l.detail.h * 0.56f)};
        const float bw = 82 * s, bh = 28 * s, by = view.y + 10 * s;
        btn_reset = {view.x + view.w - bw - 10 * s, by, bw, bh};
        btn_head  = {btn_reset.x - bw - 6 * s, by, bw, bh};
        btn_full  = {btn_head.x - bw - 6 * s, by, bw, bh};
        btn_weapon = {l.detail.x + 22 * s, l.detail.y + l.detail.h - 46 * s, 290 * s, 34 * s};
        const float info_y = view.y + view.h + 10 * s;
        const float tw = (l.detail.w - 52 * s) / 2;
        for (int i = 0; i < 2; i++)
            target[i] = {l.detail.x + 22 * s + i * (tw + 8 * s), info_y, tw, 34 * s};
    }
    Rect monster_row(const Layout &l, int index) const {
        return {l.list.x, l.list.y + monster_pitch * index, l.list.w, monster_pitch * 0.90f};
    }
    Rect blade_view(const Layout &l, float s) const {
        return {l.detail.x + 14 * s, l.detail.y + 12 * s, l.detail.w - 28 * s, l.detail.h - 70 * s};
    }
};

struct BladeShowcaseItem {
    const char *name_cn;
    const char *name_en;
    const char *sub_cn;
    const char *sub_en;
    const char *model_path;
    const char *motion_path;
    const char *clip_suffix;
};

static constexpr BladeShowcaseItem kBladeShowcase[] = {
    {"焰 · 原版造型", "Pyra · Classic", "bl/bl000101 · 经典天之圣杯", "bl/bl000101 · Classic Aegis",
     "bl/bl000101", "bl/bl000101", "idle"},
    {"焰 · NS2 新造型", "Pyra · NS2 New Style", "bl/bl140101 · 3.0.1 限定披风造型", "bl/bl140101 · NS2 Exclusive Style",
     "bl/bl140101", "bl/bl000101", "idle"},
};

struct WorldPanel {
    std::mutex mu;
    Panel gathering{true};
    bool active = false, loaded = false, failed = false, located = false;
    int mode = 0; // 0 = Unique Monsters, 1 = Collectibles, 2 = Blade Studio (P1)
    int blade_selected = 0;
    bool blade_weapon = true;
    bool spoilers = false;
    bool dragging = false;
    float drag_x = 0.f, drag_y = 0.f;
    float last_view_click_sec = -10.f;
    uint32_t map = 0;
    Point player{};
    int scope = 0, selected = 0;
    Target target = Target::Spawn;
    saves::CodexField field{};
    // 0 = automatic, 1..N = manual segment midpoint.
    int segment = 0;
    struct Patrol {
        Point origin{};
        uint64_t ticket{};
        std::vector<world::RoutePick> choices;
        bool pending{}, connected{};
        std::optional<world::RoutePick> pick;
    } patrol;
    std::future<world::Index> job;
    world::Index index;
    std::vector<size_t> visible;
    std::string tracking;

    int count() const { return static_cast<int>(visible.size()); }
    const world::Entry &entry(int i) const { return index.entries[visible[i]]; }
    int first(int vis) const {
        return std::clamp(selected - vis / 2, 0, std::max(0, count() - vis));
    }
    void sync_studio_selection() {
        if (!active || mode == 1) {
            studio::set_active(false);
            return;
        }
        if (mode == 2) {
            const auto &b = kBladeShowcase[std::clamp(blade_selected, 0, 1)];
            studio::ModelRequest req{};
            req.model_path = b.model_path;
            req.motion_path = b.motion_path;
            // In bl000101_btidle Pyra stands empty-handed behind Rex (right arm folded across chest),
            // whereas weaponchange_02 holds EX_wp_R cleanly extended out to her right side (0.61m clear of body).
            req.clip_suffix = blade_weapon ? "weaponchange_02" : b.clip_suffix;
            req.head_bone = "JU_head";
            req.center_bone = "JU_spB";
            if (blade_weapon) {
                req.attach_model_path = "wp/wp010101";
                req.attach_motion_path = "wp/wp010101";
                req.attach_clip_suffix = "btidle";
                req.attach_bone = "EX_wp_R";
            }
            req.key = studio::make_key(req.model_path, req.attach_model_path);
            studio::set_active(true);
            studio::request_model(req);
            return;
        }
        if (!loaded || !count() || (scope && !spoilers)) {
            studio::set_active(false);
            return;
        }
        const auto &e = entry(selected);
        if (e.model.empty()) {
            studio::set_active(false);
            return;
        }
        studio::ModelRequest req{};
        req.model_path = e.model;
        req.motion_path = e.motion;
        req.clip_suffix = "idle";
        req.head_bone = e.headBone.empty() ? "JU_head" : e.headBone;
        req.center_bone = e.centerBone;
        req.key = studio::make_key(req.model_path);
        studio::set_active(true);
        studio::request_model(req);
    }
    void choose(int i) {
        selected = i;
        patrol = {};
        segment = 0;
        target = Target::Spawn;
        if (count()) {
            const auto &e = entry(i);
            if (e.patrol)
                target = Target::Patrol;
            if (e.fieldEvidence < world::Evidence::Static && e.tomb)
                target = Target::Grave;
        }
        sync_studio_selection();
    }
    bool local(const world::Entry &e) const { return map && e.map == map && e.torna == field.torna(); }
    void update_patrol() {
        if (!count() || !located || target != Target::Patrol || segment)
            return;
        const auto &e = entry(selected);
        if (!local(e) || e.route.size() < 2)
            return;
        if (patrol.choices.empty() || distance(patrol.origin, player) > 4.f) {
            patrol = {};
            patrol.origin = player;
            patrol.choices = world::choices(e.route, player);
            std::vector<Point> goals;
            for (auto p : patrol.choices)
                goals.push_back(world::along(e.route[p.segment], e.route[p.segment + 1], p.fraction));
            if (goals.empty())
                return;
            patrol.ticket = nav::request_patrol(e.resource, player, std::move(goals));
            patrol.pending = true;
        }
        int choice = -1;
        if (patrol.pending && nav::poll_patrol(patrol.ticket, choice)) {
            patrol.pending = false;
            patrol.connected = choice >= 0 && size_t(choice) < patrol.choices.size();
            patrol.pick = patrol.choices[patrol.connected ? choice : 0];
        }
    }
    std::optional<world::RoutePick> route_pick() const {
        if (segment)
            return world::RoutePick{size_t(segment - 1), .5f};
        return located ? patrol.pick : std::nullopt;
    }
    std::optional<Point> current() const {
        return world::destination(entry(selected), target, map, field.torna(), route_pick());
    }
    const world::Landmark *nearby(const world::Entry &e, std::optional<Point> pos) const {
        auto it = index.landmarks.find(e.map);
        if (it == index.landmarks.end())
            return nullptr;
        const world::Landmark *best = nullptr;
        float score = 1e9f;
        for (const auto &lm : it->second) {
            auto consider = [&](Point p) {
                const auto cost = distance(p, lm.pos) + std::abs(p.y - lm.pos.y);
                if (cost < score) {
                    score = cost;
                    best = &lm;
                }
            };
            if (pos)
                consider(*pos);
            else if (target == Target::Patrol)
                for (auto p : e.route)
                    consider(p);
        }
        return best;
    }
    void filter(int next) {
        const auto keep = count() ? entry(selected).config : 0u;
        scope = next;
        visible.clear();
        int match = 0;
        for (size_t i = 0; i < index.entries.size(); ++i) {
            const auto &e = index.entries[i];
            if (!scope ? (!local(e) || e.story) : (!spoilers || e.torna != (scope == 2)))
                continue;
            if (e.config == keep)
                match = count();
            visible.push_back(i);
        }
        choose(match);
    }
    void opened(bool value) {
        std::lock_guard guard(mu);
        active = value;
        dragging = false;
        if (mode == 1)
            gathering.opened(false);
        mode = 0;
        spoilers = false;
        field = {};
        map = 0;
        located = false;
        tracking.clear();
        visible.clear();
        filter(0);
        if (!value) {
            studio::set_active(false);
        } else {
            if (!loaded && !job.valid()) {
                failed = false;
                try {
                    job = std::async(std::launch::async, world::load_index);
                } catch (const std::exception &e) {
                    failed = true;
                    NXLOG_W("guide", "codex worker unavailable: %s", e.what());
                }
            }
            sync_studio_selection();
        }
    }
    void tick() {
        std::lock_guard guard(mu);
        const auto live = saves::codex_field();
        nav::expire_world_pin(live.token);
        if (!active)
            return;
        studio::pump_portraits();
        if (field.token != live.token) {
            field = live;
            map = live.map();
            located = false;
            visible.clear();
            spoilers = false;
            filter(0);
        }
        if (job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                index = job.get();
                loaded = !index.entries.empty();
                NXLOG_I("guide", "world codex: %zu roster entries", index.entries.size());
            } catch (const std::exception &e) {
                NXLOG_W("guide", "codex read failed: %s", e.what());
            }
            failed = !loaded;
            filter(scope);
        }
        if (mode == 1) {
            gathering.tick();
            return;
        }
        if (mode == 2) {
            for (const auto &b : kBladeShowcase) {
                studio::ModelRequest preq{};
                preq.model_path = b.model_path;
                preq.motion_path = b.motion_path;
                preq.clip_suffix = b.clip_suffix;
                preq.head_bone = "JU_head";
                preq.center_bone = "JU_spB";
                preq.key = studio::make_key(b.model_path);
                studio::queue_portrait_bake(preq);
                studio::preload_portrait(studio::make_key(b.model_path, "wp/wp010101"));
            }
            return;
        }
        // Automatically bake & cache portraits in the background for the current area (all nearby rows)
        // or the visible window in full-roster scopes, so portraits populate without manual scrolling.
        const int base = (scope == 0) ? 0 : first(12);
        const int limit = (scope == 0) ? count() : std::min(count(), base + 14);
        for (int j = base; j < limit; ++j) {
            const auto &row = entry(j);
            if (row.model.empty()) continue;
            studio::ModelRequest preq{};
            preq.model_path = row.model;
            preq.motion_path = row.motion;
            preq.clip_suffix = "idle";
            preq.head_bone = row.headBone.empty() ? "JU_head" : row.headBone;
            preq.center_bone = row.centerBone;
            preq.key = studio::make_key(row.model);
            studio::queue_portrait_bake(preq);
        }
        tracking = nav::collection_pin_name();
        located = map && nav::field_position(map, player.x, player.y, player.z) && world::valid(player);
        if (!located)
            patrol = {};
        update_patrol();
    }
    void pin() {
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
        const bool grave = target == Target::Grave, moving = target == Target::Patrol;
        const auto cn = e.name.cn + (grave ? " · 再战墓碑" : moving ? " · 巡逻路段" : " · 刷新区域");
        const auto en = e.name.en + (grave ? " · Grave" : moving ? " · Patrol" : " · Spawn");
        if (saves::codex_field().token != field.token ||
            !nav::pin_world(field.token, e.resource, pos->x, pos->y, pos->z, cn, en)) {
            ui::push_toast(tr("暂时无法导航", "Cannot pin here"),
                           tr("请先确认所在地图", "Check the current area."));
            return;
        }
        ui::push_toast(tr("已钉选图鉴目标", "Codex pin set"), ui::hub_english() ? en : cn);
        ui::close_quick_hub();
    }
    bool input(const Event &e, Rect r, float s) {
        std::lock_guard guard(mu);
        if (!active)
            return false;
        WorldLayout w(r, s);
        Layout l(w.body, s);
        auto in_rect = [&](Rect a) {
            return e.mouse_in_safe && e.mouse_x >= a.x && e.mouse_x < a.x + a.w &&
                   e.mouse_y >= a.y && e.mouse_y < a.y + a.h;
        };
        auto clicked = [&](Rect a) { return e.mouse_click && in_rect(a); };

        auto switch_mode = [&](int next_mode) {
            if (next_mode == mode) return;
            dragging = false;
            if (mode == 1) gathering.opened(false);
            mode = next_mode;
            if (mode == 1) gathering.opened(true);
            sync_studio_selection();
        };

        if (e.action_l) {
            switch_mode((mode + 1) % 3);
            return false;
        }
        if (clicked(w.monsters)) { switch_mode(0); return false; }
        if (clicked(w.gathering)) { switch_mode(1); return false; }
        if (clicked(w.blades)) { switch_mode(2); return false; }

        if (mode == 1) {
            if (saves::codex_field().token != field.token) return false;
            return gathering.input(e, w.body, s);
        }

        // Shared 3D viewport camera interaction (Monsters mode + Blade Studio mode).
        const Rect active_view = (mode == 2) ? w.blade_view(l, s) : w.view;
        const bool studio_visible = (mode == 2) || (loaded && count() > 0 && (!scope || spoilers));
        if (studio_visible) {
            if (clicked(w.btn_full)) { studio::set_camera_preset(studio::CameraPreset::Full); return false; }
            if (clicked(w.btn_head)) { studio::set_camera_preset(studio::CameraPreset::Head); return false; }
            if (clicked(w.btn_reset) || e.reset_view) { studio::reset_camera(); return false; }

            if (std::fabs(e.stick_rx) > 0.001f || std::fabs(e.stick_ry) > 0.001f) {
                studio::orbit(e.stick_rx * 2.4f * e.dt_sec, -e.stick_ry * 1.8f * e.dt_sec);
            }
            if (e.zoom_in) studio::zoom(2.6f * e.dt_sec);
            if (e.zoom_out) studio::zoom(-2.6f * e.dt_sec);

            if (e.mouse_click && in_rect(active_view)) {
                if (e.now_sec - last_view_click_sec < 0.32f) {
                    studio::reset_camera();
                    last_view_click_sec = -10.f;
                } else {
                    last_view_click_sec = e.now_sec;
                }
                dragging = true;
                drag_x = e.mouse_x;
                drag_y = e.mouse_y;
                return false;
            }
            if (dragging) {
                if (!e.mouse_down) {
                    dragging = false;
                } else if (e.mouse_in_safe) {
                    const float dx = e.mouse_x - drag_x;
                    const float dy = e.mouse_y - drag_y;
                    drag_x = e.mouse_x;
                    drag_y = e.mouse_y;
                    if (std::fabs(dx) > 0.01f || std::fabs(dy) > 0.01f) {
                        studio::orbit(-dx * 0.0085f, dy * 0.0075f);
                    }
                }
            }
            if (std::fabs(e.mouse_wheel_y) > 0.001f && in_rect(active_view)) {
                studio::zoom(e.mouse_wheel_y > 0.f ? 1.0f : -1.0f);
                return false;
            }
        } else {
            dragging = false;
        }

        if (mode == 2) {
            int next_b = std::clamp(blade_selected + int(e.down) - int(e.up), 0, 1);
            for (int j = 0; j < 2; ++j)
                if (clicked(w.monster_row(l, j))) next_b = j;
            if (next_b != blade_selected) {
                blade_selected = next_b;
                sync_studio_selection();
                return false;
            }
            if (e.confirm || e.left || e.right || clicked(w.btn_weapon)) {
                blade_weapon = !blade_weapon;
                sync_studio_selection();
            }
            return false;
        }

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
            spoilers = false;
            filter(0);
            return true;
        }
        if (!loaded)
            return false;
        for (int i = 0; i < 3; ++i)
            if (clicked(w.scope[i]) || (e.action_y && i == (scope + 1) % 3)) {
                if (i != scope)
                    filter(i);
                return false;
            }
        if (scope && !spoilers) {
            if (e.confirm || clicked(l.action)) {
                spoilers = true;
                filter(scope);
            }
            return false;
        }
        if (!count())
            return false;
        const int wheel = (e.mouse_wheel_y < 0) - (e.mouse_wheel_y > 0);
        const bool detail = e.mouse_in_safe && e.mouse_x >= l.detail.x;
        int i = std::clamp(selected + int(e.down) - int(e.up) + (detail ? 0 : wheel), 0, count() - 1);
        const int base = first(w.monster_visible);
        for (int j = 0; j < w.monster_visible && base + j < count(); ++j)
            if (clicked(w.monster_row(l, j)))
                i = base + j;
        if (i != selected) {
            choose(i);
            return false;
        }
        const auto &row = entry(selected);
        const int segments = row.patrol && !row.route.empty() ? int(row.route.size()) - 1 : 0;
        const auto natural = row.patrol ? Target::Patrol : Target::Spawn;
        const int delta = int(e.right) - int(e.left) + (detail ? wheel : 0);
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
        update_patrol();
        if (e.confirm || clicked(l.action))
            pin();
        return false;
    }
    void draw_studio_viewport(const Canvas &c, Rect vr, const WorldLayout &w, float s, float alpha,
                              const std::string &header_top, const std::string &header_title) const {
        // Dark teal studio stage card
        nxrt::gfx::SdfDrawParams stage{};
        stage.mode = nxrt::gfx::SdfMode::ChamferBox;
        stage.x = vr.x; stage.y = vr.y; stage.w = vr.w; stage.h = vr.h;
        stage.bevel_px = 10 * s;
        stage.border_px = s;
        stage.alpha = alpha;
        stage.fill_rgba0 = 0x16323EE8u;
        stage.fill_rgba1 = 0x08161EEFu;
        stage.border_rgba = 0x568B9866u;
        c.emit_sdf(stage);

        const auto st = studio::status();
        if (st.tex_handle && st.has_model) {
            // Preserve exact 4:3 (960x720) aspect ratio inside `vr` so models never stretch.
            const float target_aspect = 4.0f / 3.0f;
            float dw = vr.w - 8 * s, dh = vr.h - 8 * s;
            if (dw / dh > target_aspect) dw = dh * target_aspect;
            else dh = dw / target_aspect;
            nxrt::gfx::SdfDrawParams vp{};
            vp.mode = nxrt::gfx::SdfMode::ChamferTex;
            vp.x = vr.x + (vr.w - dw) * 0.5f;
            vp.y = vr.y + (vr.h - dh) * 0.5f;
            vp.w = dw;
            vp.h = dh;
            vp.bevel_px = 4 * s;
            vp.border_px = 0.f;
            vp.alpha = alpha;
            vp.fill_rgba0 = 0xFFFFFFFFu;
            vp.fill_rgba1 = 0xFFFFFFFFu;
            vp.border_rgba = 0x00000000u;
            c.emit_sdf(vp, st.tex_handle);
        } else {
            const char *msg = st.failed
                ? tr("模型读取失败，文字与导航仍可正常使用。", "Model unavailable; text and navigation remain active.")
                : tr("正在解码原生 3D 模型…", "Loading native 3D model…");
            label(c, vr.x + 24 * s, vr.y + vr.h * 0.48f, 16, dim, msg, vr.w - 48 * s);
        }

        // Top-left floating title overlay
        label(c, vr.x + 16 * s, vr.y + 12 * s, 14, cyan, header_top, vr.w - 290 * s);
        label(c, vr.x + 16 * s, vr.y + 34 * s, 22, gold, header_title, vr.w - 290 * s);

        // Top-right camera preset buttons (Full / Head / Reset)
        auto mini_btn = [&](Rect a, const std::string &str, bool focus) {
            box(c, a, focus, alpha);
            const float pad = std::max(6 * s, (a.w - width(c, 13 * s, str)) / 2);
            label(c, a.x + pad, a.y + (a.h - 16 * s) / 2, 13, focus ? gold : cyan, str, a.w - 2 * pad + 1);
        };
        mini_btn(w.btn_full, tr("全身", "Full"), st.preset == studio::CameraPreset::Full);
        mini_btn(w.btn_head, tr("特写", "Head"), st.preset == studio::CameraPreset::Head);
        mini_btn(w.btn_reset, tr("复位", "Reset"), false);

        // Bottom-right caption
        const std::string cap = tr("原生模型 / 待机姿态 · 拖动或右摇杆旋转 · 滚轮/ZL·ZR缩放",
                                   "Native Model / Idle · Drag or R-Stick Orbit · Wheel/ZL·ZR Zoom");
        const float cw = width(c, 12 * s, cap);
        label(c, vr.x + vr.w - std::min(cw, vr.w - 24 * s) - 14 * s, vr.y + vr.h - 22 * s, 12, dim, cap, vr.w - 28 * s);
    }
    void draw_portrait_badge(const Canvas &c, Rect cell, uint64_t tex, float s, float alpha) const {
        nxrt::gfx::SdfDrawParams p{};
        p.x = cell.x; p.y = cell.y; p.w = cell.w; p.h = cell.h;
        p.bevel_px = 6 * s;
        p.border_px = s;
        p.alpha = alpha;
        if (tex) {
            p.mode = nxrt::gfx::SdfMode::ChamferTex;
            p.fill_rgba0 = 0xFFFFFFFFu;
            p.fill_rgba1 = 0xFFFFFFFFu;
            p.border_rgba = 0x70DEEDAAu;
            c.emit_sdf(p, tex);
        } else {
            p.mode = nxrt::gfx::SdfMode::ChamferBox;
            p.fill_rgba0 = 0x1D3B47E0u;
            p.fill_rgba1 = 0x0C1D28E0u;
            p.border_rgba = 0x47749377u;
            c.emit_sdf(p);
        }
    }
    void draw(const Canvas &c, Rect r, float alpha) const {
        if (!active)
            return;
        const auto s = c.scale;
        const bool en = ui::hub_english();
        WorldLayout w(r, s);
        Layout l(w.body, s);
        auto button = [&](Rect a, const std::string &str, bool focus = false) {
            box(c, a, focus, alpha);
            const float pad = std::max(8 * s, (a.w - width(c, 15 * s, str)) / 2);
            label(c, a.x + pad, a.y + (a.h - 18 * s) / 2, 15, focus ? gold : cyan, str, a.w - 2 * pad + 1);
        };
        button(w.monsters, tr("冠名怪", "Unique Monsters"), mode == 0);
        button(w.gathering, tr("采集物", "Collectibles"), mode == 1);
        button(w.blades, tr("异刃展柜 (P1)", "Blade Studio (P1)"), mode == 2);

        if (mode == 1 && field.torna()) {
            box(c, w.body, false, alpha);
            label(c, r.x + 32 * s, w.body.y + 56 * s, 20, white,
                  tr("采集物图鉴目前支持本篇地图。", "Collectibles are available on main story maps."),
                  r.w - 64 * s);
            return;
        }
        if (mode == 1) {
            label(c, r.x + 484 * s, r.y + 7 * s, 16, dim,
                  tr("当前地图  /  选择物品后切换采集点", "Local area  /  Pick an item, then choose a spot."),
                  r.w - 496 * s);
            gathering.draw(c, w.body, alpha);
            return;
        }
        if (mode == 2) {
            label(c, r.x + 484 * s, r.y + 7 * s, 15, cyan,
                  tr("Ontos 原生模型验证  ·  NS2 3.0.1 服装热切与武器挂点",
                     "Ontos Native Studio  ·  NS2 3.0.1 Outfit Swap & Weapon Mount"),
                  r.w - 496 * s);
            label(c, r.x, w.body.y + 6 * s, 16, cyan, tr("异刃与造型   2", "Blades & Outfits   2"), l.list.w);
            for (int j = 0; j < 2; ++j) {
                const auto &b = kBladeShowcase[j];
                auto a = w.monster_row(l, j);
                box(c, a, j == blade_selected, alpha);
                const float psz = a.h - 8 * s;
                const auto pkey = studio::make_key(b.model_path, blade_weapon ? "wp/wp010101" : "");
                uint64_t ptex = studio::portrait_texture(pkey);
                if (!ptex) ptex = studio::portrait_texture(studio::make_key(b.model_path));
                draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha);
                label(c, a.x + psz + 16 * s, a.y + 6 * s, 16, j == blade_selected ? gold : white,
                      en ? b.name_en : b.name_cn, a.w - psz - 24 * s);
                label(c, a.x + psz + 16 * s, a.y + 26 * s, 12, dim,
                      en ? b.sub_en : b.sub_cn, a.w - psz - 24 * s);
            }
            box(c, l.detail, false, alpha);
            const auto &cur = kBladeShowcase[std::clamp(blade_selected, 0, 1)];
            const auto st = studio::status();
            char meta[160]{};
            if (st.has_model) {
                std::snprintf(meta, sizeof meta, "%s   ·   %u verts   ·   %u texs   ·   %u clips",
                              cur.model_path, st.vert_count, st.tex_count, st.clip_count);
            } else {
                std::snprintf(meta, sizeof meta, "%s", cur.model_path);
            }
            draw_studio_viewport(c, w.blade_view(l, s), w, s, alpha, meta, en ? cur.name_en : cur.name_cn);
            button(w.btn_weapon,
                   blade_weapon ? tr("圣杯之剑 (EX_wp_R)：已挂载", "Aegis Sword (EX_wp_R): Mounted")
                                : tr("圣杯之剑 (EX_wp_R)：未挂载", "Aegis Sword (EX_wp_R): Hidden"),
                   blade_weapon);
            label(c, w.btn_weapon.x + w.btn_weapon.w + 18 * s, w.btn_weapon.y + 8 * s, 14, dim,
                  tr("[A / Enter / ←→] 切换武器挂载   [R / 双击] 复位视角",
                     "[A / Enter / ←→] Toggle Weapon   [R / Double-click] Reset View"),
                  l.detail.w - w.btn_weapon.w - 64 * s);
            return;
        }

        button(w.scope[0], tr("当前区域", "Nearby"), scope == 0);
        button(w.scope[1], tr("本篇全览", "Main story"), scope == 1);
        button(w.scope[2], tr("伊拉全览", "Torna"), scope == 2);
        if (!tracking.empty())
            button(w.clear, tr("取消追踪", "Clear pin"));
        if (!loaded || !count()) {
            box(c, w.body, false, alpha);
            std::string title, hint;
            if (failed) {
                title = tr("未能读取冠名名单", "Roster unavailable");
                hint =
                    tr("请检查本机游戏资源，重新打开图鉴。", "Check local game files and reopen the codex.");
            } else if (!loaded) {
                title = tr("正在整理世界图鉴…", "Loading world codex…");
                hint = tr("可先浏览采集物或异刃展柜。", "You can browse collectibles or Blade Studio while this loads.");
            } else if (scope && !spoilers) {
                title = tr("全览含后期区域与怪物名称", "Spoilers for later areas and encounters");
                hint = tr("本篇与伊拉全览会显示尚未探索的区域和剧情相关目标。",
                          "Full lists reveal unexplored locations and story encounters in both campaigns.");
                button(l.action, tr("展开全览  ›", "Show full lists  ›"), true);
            } else {
                title = map ? tr("本区暂无可公开条目", "No local entries to show")
                            : tr("等待进入地图", "Waiting for a field map");
                hint = tr("可主动切换本篇或伊拉全览，查看包含剧透的名单。",
                          "Choose Main story or Torna to browse the full roster with spoilers.");
            }
            label(c, r.x + 32 * s, w.body.y + 56 * s, 24, gold, title, r.w - 64 * s);
            label(c, r.x + 32 * s, w.body.y + 110 * s, 17, white, hint, r.w - 64 * s);
            return;
        }
        const auto &e = entry(selected);
        label(c, r.x, w.body.y + 6 * s, 16, cyan,
              std::string(tr("等级  ↑    ", "Level  ↑    ")) + std::to_string(selected + 1) + " / " +
                  std::to_string(count()),
              l.list.w);
        const int base = first(w.monster_visible);
        for (int j = 0; j < w.monster_visible && base + j < count(); ++j) {
            const auto i = base + j;
            const auto &row = entry(i);
            auto a = w.monster_row(l, j);
            box(c, a, i == selected, alpha);
            const float psz = a.h - 8 * s;
            const uint64_t ptex = row.model.empty() ? 0 : studio::portrait_texture(studio::make_key(row.model));
            draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha);
            const float tx = a.x + psz + 14 * s;
            label(c, tx, a.y + 6 * s, 15, i == selected ? gold : white, row.name.get(en), a.w - (tx - a.x) - 10 * s);
            label(c, tx, a.y + 26 * s, 13, cyan,
                  "Lv " + std::to_string(row.level) + "  ·  " + row.area.get(en), a.w - (tx - a.x) - 10 * s);
        }

        box(c, l.detail, false, alpha);
        const std::string hdr_top = std::string(e.torna ? tr("伊拉", "Torna") : tr("本篇", "Main story")) +
                                    "   /   " + e.area.get(en) + "     ·     Lv " + std::to_string(e.level);
        draw_studio_viewport(c, w.view, w, s, alpha, hdr_top, e.name.get(en));

        const float x = l.detail.x + 22 * s, info_y = w.view.y + w.view.h + 10 * s, dw = l.detail.w - 44 * s;
        auto line = [&](float dy, float sz, uint32_t color, const std::string &text) {
            label(c, x, info_y + dy * s, sz, color, text, dw);
        };
        button(w.target[0], e.patrol ? tr("巡逻路线", "Patrol route") : tr("自然刷新", "Natural spawn"),
               target != Target::Grave);
        button(w.target[1], tr("再战墓碑", "Rematch grave"), target == Target::Grave);
        const bool grave = target == Target::Grave, moving = target == Target::Patrol;
        const auto pick = route_pick();
        const auto pos = current();
        const auto reference = world::destination(e, target, e.map, e.torna, pick);
        const auto evidence = grave ? e.graveEvidence : e.fieldEvidence;
        if (evidence < world::Evidence::Static) {
            line(
                50, 16, dim,
                evidence == world::Evidence::Ambiguous
                    ? tr("存在多个匹配地点，无法确定目标。", "Multiple locations match this target.")
                    : tr("缺少有效位置，请选择另一目的地。", "Location missing. Try the other destination."));
        } else {
            if (auto lm = nearby(e, reference))
                line(46, 17, white, tr("附近地标    ", "Landmark    ") + lm->name.get(en));
            std::string note;
            if (grave)
                note =
                    tr("击败后可在此调查墓碑，发起再战。", "After defeat, inspect the grave for a rematch.");
            else if (e.conditional) {
                auto add = [&](const char *value) {
                    if (!note.empty())
                        note += " / ";
                    note += value;
                };
                if (e.time != 256)
                    add(tr("时段", "Time"));
                if (e.weather != 255)
                    add(tr("天气", "Weather"));
                if (e.scenarioMin || e.scenarioMax)
                    add(tr("剧情", "Story"));
                if (e.quest)
                    add(tr("任务", "Quest"));
                if (e.condition)
                    add(tr("其他条件", "Other"));
                note = tr("出现条件    ", "Conditions    ") + note;
            } else
                note = moving
                           ? tr("沿路线寻找，怪物会移动。", "Search along the route for the roaming monster.")
                           : tr("到达后请在刷新点周围寻找。", "Search around the spawn area on arrival.");
            line(76, 15, dim, note);
            if (moving) {
                std::string route =
                    segment          ? tr("手动", "Manual")
                    : !local(e)      ? tr("巡逻范围", "Patrol area")
                    : patrol.pending ? tr("正在比对可达路段…", "Checking access…")
                    : !located ? tr("等待定位，可手选路段", "Locating player. Manual selection available.")
                    : patrol.connected ? tr("自动 · 优先连通路段", "Auto · Connected terrain")
                                       : tr("自动 · 按距离和高差", "Auto · Distance and height");
                if (pick)
                    route += "    " + std::to_string(pick->segment + 1) + " / " +
                             std::to_string(e.route.size() - 1);
                line(104, 15, cyan, route);
                button(l.prev, tr("‹ 上段", "‹ Prev"));
                button(l.next, tr("下段 ›", "Next ›"));
                label(c, l.next.x + 86 * s, l.next.y + 6 * s, 14, dim, tr("← → 切换", "← → Cycle"),
                      dw - 365 * s);
            }
            if (!local(e)) {
                line(134, 15, cyan,
                     map && field.torna() != e.torna
                         ? (e.torna ? tr("请进入伊拉篇后导航。", "Switch to Torna to navigate.")
                                    : tr("请进入本篇后导航。", "Switch to the main story to navigate."))
                         : tr("抵达上方区域后即可钉选。", "Travel to this area to pin the location."));
            } else if (pos) {
                char buf[128]{};
                if (located)
                    std::snprintf(buf, sizeof buf,
                                  tr("直线距离 %.1f m    高差 %+.1f m", "Distance %.1f m    Height %+.1f m"),
                                  distance(player, *pos), pos->y - player.y);
                line(134, 16, cyan, located ? buf : tr("等待玩家定位", "Locating player"));
                button(l.action,
                       tracking.empty() ? tr("钉选并导航  ›", "Pin and navigate  ›")
                                        : tr("替换当前导航  ›", "Replace pin  ›"),
                       true);
            }
        }
        if (!scope)
            line(164, 14, dim, tr("本区 · 已隐藏可能涉及剧情的条目", "Local list · Story-sensitive entries hidden"));
        if (!tracking.empty())
            line(188, 14, gold, tr("追踪中   ", "Tracking   ") + tracking);
    }
};

template <class P> void bind_panel(ui::HubModuleDesc d, std::shared_ptr<P> p) {
    d.on_open = [p] { p->opened(true); };
    d.on_close = [p] { p->opened(false); };
    d.on_tick = [p](float, bool) { p->tick(); };
    d.on_input = [p](const Event &e, Rect r, float s) { return p->input(e, r, s); };
    d.on_draw = [p](const Canvas &c, Rect r, float a) {
        std::lock_guard guard(p->mu);
        p->draw(c, r, a);
    };
    ui::register_hub_module(std::move(d));
}
} // namespace

void init() {
    ui::HubModuleDesc d{};
    d.id = "battle_lessons";
    d.title = "战斗教学";
    d.subtitle = "本篇 · 战斗教学回顾";
    d.footer_hint = "[↑↓] 课程   [←→] 翻页   [A/Enter] 查看   [B/Esc] 收起   [滚轮] 浏览";
    d.title_en = "Battle lessons";
    d.subtitle_en = "Main story · Battle lessons";
    d.footer_en = "[↑↓] Lesson   [←→] Page   [A/Enter] Read   [B/Esc] Hide   [Wheel] Browse";
    d.order = 20;
    bind_panel(d, std::make_shared<Panel>(false));

    d.id = "world_codex";
    d.title = "世界图鉴";
    d.subtitle = "冠名怪、采集物与异刃展柜";
    d.footer_hint = "[-/L] 分类   [Y/Del] 范围   [↑↓] 选择   [←→] 目标   [拖动/右摇杆] 旋转   [滚轮/ZL·ZR] 缩放   [R] 复位";
    d.title_en = "World Codex";
    d.subtitle_en = "Unique Monsters, Collectibles & Blade Studio";
    d.footer_en =
        "[-/L] Category   [Y/Del] Scope   [↑↓] Select   [←→] Target   [Drag/R-Stick] Orbit   [Wheel/ZL·ZR] Zoom   [R] Reset";
    d.order = 30;
    bind_panel(d, std::make_shared<WorldPanel>());
}
} // namespace xc2::guide
