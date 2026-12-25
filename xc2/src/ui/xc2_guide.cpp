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
    void tick(float = 0.f) {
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

constexpr uint32_t amber = 0xF5A855FFu, mint = 0x7CE8B5FFu, coral = 0xFF7B6BFFu;

void pill(const Canvas &c, Rect r, bool focus, float alpha, uint32_t accent = 0u) {
    nxrt::gfx::SdfDrawParams p{};
    p.mode = nxrt::gfx::SdfMode::RoundBox;
    p.x = r.x;
    p.y = r.y;
    p.w = r.w;
    p.h = r.h;
    p.radius_px = std::min(r.h * 0.48f, 12.f * c.scale);
    p.border_px = focus ? 1.35f * c.scale : 0.9f * c.scale;
    p.glow_softness_px = focus ? 4.f * c.scale : 0.f;
    p.focus_t = focus ? 0.30f : 0.f;
    p.alpha = alpha;
    p.fill_rgba0 = focus ? 0x164460E6u : 0x071524CCu;
    p.fill_rgba1 = focus ? 0x0E2F48E6u : 0x040E19CCu;
    p.border_rgba = accent ? accent : (focus ? gold : 0x568FA866u);
    p.glow_rgba = accent ? ((accent & 0xFFFFFF00u) | 0x44u) : 0xF5D27A3Cu;
    c.emit_sdf(p);
}

void flat_panel(const Canvas &c, Rect r, float alpha) {
    nxrt::gfx::SdfDrawParams p{};
    p.mode = nxrt::gfx::SdfMode::ChamferBox;
    p.x = r.x;
    p.y = r.y;
    p.w = r.w;
    p.h = r.h;
    p.bevel_px = 9 * c.scale;
    p.border_px = 0.9f * c.scale;
    p.alpha = alpha;
    p.fill_rgba0 = 0x091728CCu;
    p.fill_rgba1 = 0x06101ED8u;
    p.border_rgba = 0x3A67804Cu;
    c.emit_sdf(p);
}

void stat_bar(const Canvas &c, float x, float y, float w, float h, float frac, uint32_t col, float alpha) {
    nxrt::gfx::SdfDrawParams track{};
    track.mode = nxrt::gfx::SdfMode::RoundBox;
    track.x = x; track.y = y; track.w = w; track.h = h;
    track.radius_px = h * 0.5f;
    track.border_px = 0.f;
    track.alpha = alpha * 0.85f;
    track.fill_rgba0 = 0x0A1C2EE0u;
    track.fill_rgba1 = 0x0A1C2EE0u;
    c.emit_sdf(track);

    const float fw = std::clamp(frac, 0.f, 1.f) * w;
    if (fw >= 2.f) {
        nxrt::gfx::SdfDrawParams fill{};
        fill.mode = nxrt::gfx::SdfMode::RoundBox;
        fill.x = x; fill.y = y; fill.w = fw; fill.h = h;
        fill.radius_px = h * 0.5f;
        fill.border_px = 0.f;
        fill.alpha = alpha;
        fill.fill_rgba0 = col;
        fill.fill_rgba1 = (col & 0xFFFFFF00u) | 0xCCu;
        c.emit_sdf(fill);
    }
}

uint32_t element_color(uint8_t atr) {
    static constexpr uint32_t kCols[] = {
        0x9AB7CEFFu, // None
        0xFF7052FFu, // Fire
        0x4EC0FFFFu, // Water
        0x6AE890FFu, // Wind
        0xDCA85AFFu, // Earth
        0xFFE052FFu, // Electric
        0x8CEBFFFFu, // Ice
        0xFFF4AAFFu, // Light
        0xBE82FFFFu, // Dark
    };
    return atr < 9 ? kCols[atr] : kCols[0];
}

const char *element_name(uint8_t atr, bool en) {
    static constexpr const char *cn[] = {"无", "火", "水", "风", "地", "雷", "冰", "光", "暗"};
    static constexpr const char *gb[] = {"None", "Fire", "Water", "Wind", "Earth", "Electric", "Ice", "Light", "Dark"};
    return atr < 9 ? (en ? gb[atr] : cn[atr]) : (en ? "None" : "无");
}

uint8_t element_weakness(uint8_t atr) {
    static constexpr uint8_t opp[] = {0, 2, 1, 6, 5, 4, 3, 8, 7};
    return atr < 9 ? opp[atr] : 0;
}

const char *item_kind_label(world::ItemKind k, bool en) {
    switch (k) {
    case world::ItemKind::Accessory:   return en ? "Accessory"   : "饰品";
    case world::ItemKind::Chip:        return en ? "Core Chip"   : "晶片";
    case world::ItemKind::AuxCore:     return en ? "Aux Core"    : "辅助核心";
    case world::ItemKind::Crystal:     return en ? "Crystal"     : "核心水晶";
    case world::ItemKind::Collectible: return en ? "Collectible" : "收藏";
    case world::ItemKind::KeyItem:     return en ? "Key Item"    : "贵重品";
    }
    return "";
}

std::string format_combo_bits(uint16_t mask, bool en) {
    static constexpr const char *cn[] = {"击退", "吹飞", "破防", "倒地", "浮空", "猛击"};
    static constexpr const char *gb[] = {"Knockback", "Blowdown", "Break", "Topple", "Launch", "Smash"};
    std::string out;
    for (int b = 0; b < 6; ++b) {
        if (!(mask & (1u << b))) continue;
        if (!out.empty()) out += " · ";
        out += en ? gb[b] : cn[b];
    }
    return out.empty() ? (en ? "None" : "无") : out;
}

std::string format_prob(uint16_t permille) {
    if (!permille) return "—";
    char buf[32]{};
    if (permille % 10 == 0)
        std::snprintf(buf, sizeof buf, "%u%%", permille / 10u);
    else
        std::snprintf(buf, sizeof buf, "%.1f%%", permille / 10.0f);
    return buf;
}

struct WorldLayout {
    Rect monsters, drops, gathering, blades, body, clear;
    std::array<Rect, 3> scope;
    std::array<Rect, 3> roster; // All / Unique / Normal
    Rect cat_prev, cat_box, cat_next;
    Rect monster_list, drop_list;
    std::array<Rect, 3> subtab; // Nav / Stats / Drops
    std::array<Rect, 2> target; // Unique: Natural/Grave
    Rect site_prev, site_next;
    Rect view;
    Rect btn_full, btn_head, btn_reset, btn_pure;
    std::array<Rect, 3> stance_btns; // Blade Studio: Drawn / Sheathed / Standalone
    // Animation bar inside studio viewport
    Rect anim_bar, anim_play, anim_step_b, anim_step_f, anim_prev, anim_clip, anim_next;
    std::array<Rect, 5> anim_cat;
    // Drop Lookup right-panel controls
    Rect drop_inspect, drop_pin;
    float monster_pitch = 52.f;
    int monster_visible = 8;
    float drop_row_pitch = 44.f;
    int drop_visible = 9;
    float source_pitch = 48.f;
    int source_visible = 7;

    WorldLayout(Rect r, float s) {
        auto tab = [&](float x, float w) { return Rect{r.x + x * s, r.y, w * s, 34 * s}; };
        monsters  = tab(0,   116);
        drops     = tab(122, 112);
        gathering = tab(240, 96);
        blades    = tab(342, 114);
        scope = {tab(472, 108), tab(586, 106), tab(698, 98)};
        clear = tab(804, 128);

        body = {r.x, r.y + 44 * s, r.w, r.h - 44 * s};
        Layout l(body, s);

        const float lw = l.list.w;
        const float rw0 = (lw - 10 * s) / 3.f;
        for (int i = 0; i < 3; ++i)
            roster[i] = {l.list.x + i * (rw0 + 5 * s), body.y, rw0, 27 * s};

        const float cy = body.y + 32 * s;
        cat_prev = {l.list.x, cy, 30 * s, 27 * s};
        cat_next = {l.list.x + lw - 30 * s, cy, 30 * s, 27 * s};
        cat_box  = {l.list.x + 34 * s, cy, lw - 68 * s, 27 * s};

        monster_list = {l.list.x, body.y + 65 * s, lw, body.h - 65 * s};
        monster_pitch = 52 * s;
        monster_visible = std::max(1, static_cast<int>(monster_list.h / monster_pitch));

        drop_list = {l.list.x, body.y + 65 * s, lw, body.h - 65 * s};
        drop_row_pitch = 44 * s;
        drop_visible = std::max(1, static_cast<int>(drop_list.h / drop_row_pitch));

        view = {l.detail.x + 6 * s, l.detail.y + 6 * s, l.detail.w - 12 * s, std::min(284 * s, l.detail.h * 0.56f)};
        layout_view_controls(view, s);

        const float sy = l.detail.y + l.detail.h - 38 * s;
        const float sbw = 122 * s;
        for (int i = 0; i < 3; ++i)
            stance_btns[i] = {l.detail.x + 12 * s + i * (sbw + 6 * s), sy, sbw, 30 * s};

        const float sub_y = view.y + view.h + 6 * s;
        const float sw = (l.detail.w - 24 * s) / 3.f;
        for (int i = 0; i < 3; ++i)
            subtab[i] = {l.detail.x + 6 * s + i * (sw + 6 * s), sub_y, sw, 26 * s};

        const float info_y = sub_y + 32 * s;
        const float tw = (l.detail.w - 20 * s) / 2.f;
        for (int i = 0; i < 2; ++i)
            target[i] = {l.detail.x + 6 * s + i * (tw + 8 * s), info_y, tw, 26 * s};
        site_prev = {l.detail.x + 6 * s, info_y, 92 * s, 26 * s};
        site_next = {l.detail.x + l.detail.w - 98 * s, info_y, 92 * s, 26 * s};

        source_pitch = 48 * s;
        source_visible = std::max(1, static_cast<int>((l.detail.h - 118 * s) / source_pitch));
        const float act_y = l.detail.y + l.detail.h - 42 * s;
        drop_inspect = {l.detail.x + 16 * s, act_y, 176 * s, 32 * s};
        drop_pin     = {l.detail.x + l.detail.w - 192 * s, act_y, 176 * s, 32 * s};
    }

    void layout_view_controls(Rect vr, float s) {
        const float bw = 58 * s, pw = 66 * s, bh = 24 * s, by = vr.y + 8 * s;
        btn_pure  = {vr.x + vr.w - pw - 8 * s, by, pw, bh};
        btn_reset = {btn_pure.x - bw - 4 * s, by, bw, bh};
        btn_head  = {btn_reset.x - bw - 4 * s, by, bw, bh};
        btn_full  = {btn_head.x - bw - 4 * s, by, bw, bh};
        layout_anim_bar(vr, s);
    }

    void layout_anim_bar(Rect vr, float s) {
        const float ah = 24 * s;
        const float ay = vr.y + vr.h - ah - 7 * s;
        anim_bar = {vr.x + 8 * s, ay, vr.w - 16 * s, ah};
        float x = anim_bar.x + 4 * s;
        auto take = [&](float w) {
            Rect r{x, ay + 1 * s, w * s, ah - 2 * s};
            x += (w + 3.f) * s;
            return r;
        };
        anim_play   = take(30);
        anim_step_b = take(32);
        anim_step_f = take(32);
        anim_prev   = take(22);
        anim_clip   = take(std::min(190.f, std::max(122.f, (vr.w / s) * 0.24f)));
        anim_next   = take(22);
        const float rem = std::max(145.f * s, (anim_bar.x + anim_bar.w - 4 * s) - x);
        const float cw = (rem - 12 * s) / 5.f;
        for (int i = 0; i < 5; ++i) {
            anim_cat[i] = {x + i * (cw + 3 * s), ay + 1 * s, cw, ah - 2 * s};
        }
    }

    Rect monster_row(int index) const {
        return {monster_list.x, monster_list.y + monster_pitch * index, monster_list.w, monster_pitch * 0.90f};
    }
    Rect drop_item_row(int index) const {
        return {drop_list.x, drop_list.y + drop_row_pitch * index, drop_list.w, drop_row_pitch * 0.88f};
    }
    Rect drop_source_row(const Layout &l, int index, float s) const {
        return {l.detail.x + 16 * s, l.detail.y + 62 * s + source_pitch * index, l.detail.w - 32 * s, source_pitch * 0.88f};
    }
    Rect monster_drop_row(const Layout &l, int index, float s) const {
        const float y0 = subtab[0].y + 32 * s;
        return {l.detail.x + 6 * s, y0 + 26 * s * index, l.detail.w - 12 * s, 23 * s};
    }
    Rect blade_view(const Layout &l, float s) const {
        return {l.detail.x + 6 * s, l.detail.y + 6 * s, l.detail.w - 12 * s, l.detail.h - 52 * s};
    }
    Rect blade_row(const Layout &l, int index) const {
        return {l.list.x, l.list.y + monster_pitch * index, l.list.w, monster_pitch * 0.90f};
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
    bool is_weapon;
};

static constexpr BladeShowcaseItem kBladeShowcase[] = {
    {"焰 · 原版造型", "Pyra · Classic", "bl/bl000101 · 经典天之圣杯", "bl/bl000101 · Classic Aegis",
     "bl/bl000101", "bl/bl000101", "idle", false},
    {"焰 · NS2 新造型", "Pyra · NS2 New Style", "bl/bl140101 · 3.0.1 限定披风造型", "bl/bl140101 · NS2 Exclusive Style",
     "bl/bl140101", "bl/bl000101", "idle", false},
    {"天之圣杯之剑", "Aegis Sword", "wp/wp010101 · 武器独立鉴赏", "wp/wp010101 · Standalone Weapon",
     "wp/wp010101", "wp/wp010101", "btidle", true},
};
static constexpr int kBladeShowcaseCount = static_cast<int>(sizeof(kBladeShowcase) / sizeof(kBladeShowcase[0]));

struct WorldPanel {
    std::mutex mu;
    Panel gathering{true};
    bool active = false, loaded = false, failed = false, located = false;
    int mode = 0;          // 0 = Monsters (Unique+Normal), 1 = Drop Lookup, 2 = Collectibles, 3 = Blade Studio
    int roster_filter = 0; // 0 = All, 1 = Unique, 2 = Normal
    int cat_filter = -1;   // -1 = All 9 categories, 0..8 = menu_enemy_category
    int detail_tab = 0;    // 0 = Nav, 1 = Stats, 2 = Drops
    int monster_drop_sel = 0;
    int site_idx = 0;      // active spawn site index for Normal monsters (into ordered_sites)
    std::vector<size_t> ordered_sites;

    // Reverse Drop Lookup state (mode == 1)
    int drop_kind_filter = -1; // -1 = All, 0..5 = ItemKind
    std::vector<size_t> visible_drops;
    int drop_selected = 0;
    std::vector<size_t> visible_sources; // indices into index.drops[...].sources
    int source_selected = 0;

    int blade_selected = 0;
    studio::WeaponStance blade_stance = studio::WeaponStance::Drawn;
    bool pure_view = false;
    bool spoilers = false;
    bool dragging = false;
    bool panning = false;
    float drag_x = 0.f, drag_y = 0.f;
    float pan_x = 0.f, pan_y = 0.f;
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
    int drop_first(int vis) const {
        return std::clamp(drop_selected - vis / 2, 0, std::max(0, static_cast<int>(visible_drops.size()) - vis));
    }
    int source_first(int vis) const {
        return std::clamp(source_selected - vis / 2, 0, std::max(0, static_cast<int>(visible_sources.size()) - vis));
    }
    bool local(const world::Entry &e) const { return map && e.map == map && e.torna == field.torna(); }

    void rebuild_ordered_sites() {
        ordered_sites.clear();
        site_idx = 0;
        if (!count()) return;
        const auto &e = entry(selected);
        if (e.isUnique || e.sites.empty()) return;
        for (size_t i = 0; i < e.sites.size(); ++i) {
            if (!scope && !spoilers && e.sites[i].story) continue;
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

    const world::Site *active_site() const {
        if (!count()) return nullptr;
        const auto &e = entry(selected);
        if (e.isUnique || ordered_sites.empty()) return nullptr;
        const size_t si = ordered_sites[std::clamp(site_idx, 0, static_cast<int>(ordered_sites.size()) - 1)];
        return &e.sites[si];
    }

    size_t active_site_raw_index() const {
        if (ordered_sites.empty()) return 0;
        return ordered_sites[std::clamp(site_idx, 0, static_cast<int>(ordered_sites.size()) - 1)];
    }

    const std::vector<Point> &active_route() const {
        static const std::vector<Point> kEmpty;
        if (!count()) return kEmpty;
        const auto &e = entry(selected);
        if (!e.isUnique) {
            const auto *s = active_site();
            return s ? s->route : kEmpty;
        }
        return e.route;
    }

    void sync_studio_selection() {
        if (!active || mode == 1 || mode == 2) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        if (mode == 3) {
            const auto &b = kBladeShowcase[std::clamp(blade_selected, 0, kBladeShowcaseCount - 1)];
            studio::ModelRequest req{};
            if (b.is_weapon) {
                req.model_path = b.model_path;
                req.motion_path = b.motion_path;
                req.clip_suffix = b.clip_suffix;
                req.key = studio::make_key(b.model_path);
            } else if (blade_stance == studio::WeaponStance::Unarmed) {
                // Pure character showcase without attached weapon (full bl000101 living idle & uniqueA/B/C).
                req.model_path = b.model_path;
                req.motion_path = b.motion_path;
                req.clip_suffix = b.clip_suffix;
                req.head_bone = "JU_head";
                req.center_bone = "JU_spB";
                req.lock_weapon_drawn_pose = false;
                req.key = studio::make_key(req.model_path, "unarmed");
            } else if (blade_stance == studio::WeaponStance::Sheathed) {
                req.model_path = b.model_path;
                req.motion_path = b.motion_path;
                req.clip_suffix = b.clip_suffix;
                req.head_bone = "JU_head";
                req.center_bone = "JU_spB";
                req.attach_model_path = "wp/wp010101";
                req.attach_motion_path = "wp/wp010101";
                req.attach_clip_suffix = "idle";
                req.attach_bone = "EX_back";
                req.attach_fallback_bone = "JU_spB";
                req.attach_sheath_fallback = true;
                req.lock_weapon_drawn_pose = false;
                req.key = studio::make_key(req.model_path, "wp/wp010101#sheath_v2");
            } else {
                // Drawn stance (Option B verified): Torna Vanguard Pyra motion (bl/bl000109.mot) natively
                // matches bl000101 & bl140101's 122-bone skeleton with a true palm-gripped btidle (|hR-wp|=4.6cm),
                // 3-hit sword combo, upright guard, and telekinetic flame Special!
                req.model_path = b.model_path;
                req.motion_path = "bl/bl000109";
                req.clip_suffix = "btidle";
                req.head_bone = "JU_head";
                req.center_bone = "JU_spB";
                req.attach_model_path = "wp/wp010101";
                req.attach_motion_path = "wp/wp010101";
                req.attach_clip_suffix = "btidle";
                req.attach_bone = "EX_wp_R";
                req.lock_weapon_drawn_pose = true;
                req.key = studio::make_key(req.model_path, "wp/wp010101#drawn_v2");
            }
            studio::set_active(true);
            studio::request_model(req);
            return;
        }
        if (!loaded || !count() || (scope && !spoilers)) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        const auto &e = entry(selected);
        if (e.model.empty()) {
            pure_view = false;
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

    void update_patrol() {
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
        const auto &e = entry(selected);
        if (!e.isUnique)
            return world::site_destination(e, active_site_raw_index(), map, field.torna(), route_pick());
        return world::destination(e, target, map, field.torna(), route_pick());
    }

    const world::Landmark *nearby(const world::Entry &e, std::optional<Point> pos,
                                  const std::vector<Point> *route_override = nullptr) const {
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
            else if (route_override)
                for (auto p : *route_override)
                    consider(p);
            else if (target == Target::Patrol)
                for (auto p : e.route)
                    consider(p);
        }
        return best;
    }

    bool entry_visible_in_scope(const world::Entry &e) const {
        return !scope ? (local(e) && !e.story) : (spoilers && e.torna == (scope == 2));
    }

    void filter_drops(uint32_t prefer_item_id = 0) {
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

    void rebuild_drop_sources() {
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

    void filter(int next, uint32_t prefer_config = 0) {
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

    void jump_to_drop_item(uint32_t item_id) {
        mode = 1;
        drop_kind_filter = -1;
        filter_drops(item_id);
        sync_studio_selection();
    }

    void jump_to_monster_entry(size_t entry_idx) {
        if (entry_idx >= index.entries.size()) return;
        const auto &e = index.entries[entry_idx];
        mode = 0;
        roster_filter = 0;
        cat_filter = -1;
        detail_tab = 0;
        if (!entry_visible_in_scope(e)) {
            spoilers = true;
            scope = e.torna ? 2 : 1;
        }
        filter(scope, e.config);
    }

    void pin_direct_entry(const world::Entry &e) {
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
                if (!scope && !spoilers && e.sites[i].story) continue;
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

    void opened(bool value) {
        std::lock_guard guard(mu);
        active = value;
        dragging = false;
        panning = false;
        pure_view = false;
        if (mode == 2)
            gathering.opened(false);
        mode = 0;
        detail_tab = 0;
        spoilers = false;
        field = {};
        map = 0;
        located = false;
        tracking.clear();
        visible.clear();
        visible_drops.clear();
        visible_sources.clear();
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

    void tick(float dt_sec) {
        std::lock_guard guard(mu);
        const auto live = saves::codex_field();
        nav::expire_world_pin(live.token);
        if (!active)
            return;
        studio::tick(dt_sec);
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
                size_t uniq = 0, norm = 0;
                for (const auto &e : index.entries) (e.isUnique ? uniq : norm)++;
                NXLOG_I("guide", "world codex: %zu unique, %zu normal, %zu drop items",
                        uniq, norm, index.drops.size());
            } catch (const std::exception &e) {
                NXLOG_W("guide", "codex read failed: %s", e.what());
            }
            failed = !loaded;
            filter(scope);
        }
        if (mode == 2) {
            gathering.tick(dt_sec);
            return;
        }
        if (mode == 3) {
            for (const auto &b : kBladeShowcase) {
                studio::ModelRequest preq{};
                preq.model_path = b.model_path;
                preq.motion_path = b.motion_path;
                preq.clip_suffix = b.clip_suffix;
                preq.head_bone = "JU_head";
                preq.center_bone = "JU_spB";
                preq.key = studio::make_key(b.model_path);
                studio::queue_portrait_bake(preq);
                studio::preload_portrait(studio::make_key(b.model_path, "wp/wp010101#drawn_v2"));
                studio::preload_portrait(studio::make_key(b.model_path, "wp/wp010101"));
            }
            return;
        }
        if (mode == 1) {
            // Queue portraits for visible dropping monsters in Drop Lookup.
            if (!visible_drops.empty()) {
                const auto &de = index.drops[visible_drops[drop_selected]];
                const int sbase = source_first(7);
                for (int j = sbase; j < std::min<int>(static_cast<int>(visible_sources.size()), sbase + 8); ++j) {
                    const auto &row = index.entries[de.sources[visible_sources[j]].entryIndex];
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
            }
        } else {
            // Bake portraits for visible window (capped to avoid flooding queue with 600+ monsters at once).
            const int base = first(8);
            const int limit = std::min(count(), base + 12);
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
        }
        tracking = nav::collection_pin_name();
        const bool was_located = located;
        located = map && nav::field_position(map, player.x, player.y, player.z) && world::valid(player);
        if (located && !was_located && count() && !entry(selected).isUnique) {
            rebuild_ordered_sites();
        }
        if (!located)
            patrol = {};
        if (mode == 0)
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
        const bool grave = e.isUnique && target == Target::Grave;
        const bool moving = target == Target::Patrol;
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
            panning = false;
            pure_view = false;
            if (mode == 2) gathering.opened(false);
            mode = next_mode;
            if (mode == 2) gathering.opened(true);
            if (mode == 1) filter_drops();
            sync_studio_selection();
        };

        const bool studio_visible = (mode == 3) || (mode == 0 && loaded && count() > 0 && (!scope || spoilers));
        if (!studio_visible) pure_view = false;

        if (pure_view && e.cancel) {
            pure_view = false;
            return true;
        }

        if (!pure_view) {
            if (e.action_l) {
                switch_mode((mode + 1) % 4);
                return false;
            }
            if (clicked(w.monsters))  { switch_mode(0); return false; }
            if (clicked(w.drops))     { switch_mode(1); return false; }
            if (clicked(w.gathering)) { switch_mode(2); return false; }
            if (clicked(w.blades))    { switch_mode(3); return false; }
        }

        if (mode == 2) {
            if (saves::codex_field().token != field.token) return false;
            return gathering.input(e, w.body, s);
        }

        // Shared 3D viewport camera + .mot animation controls (Monsters mode + Blade Studio mode).
        const Rect active_view = pure_view
                                     ? Rect{r.x + 2 * s, r.y + 2 * s, r.w - 4 * s, r.h - 4 * s}
                                     : ((mode == 3) ? w.blade_view(l, s) : w.view);
        w.layout_view_controls(active_view, s);
        if (studio_visible) {
            if (active_view.h > 10.f) {
                studio::set_viewport_aspect(active_view.w / active_view.h);
            }
            if (e.toggle_pure_view || clicked(w.btn_pure)) {
                pure_view = !pure_view;
                dragging = false;
                panning = false;
                return false;
            }
            if (clicked(w.btn_full))  { studio::set_camera_preset(studio::CameraPreset::Full); return false; }
            if (clicked(w.btn_head))  { studio::set_camera_preset(studio::CameraPreset::Head); return false; }
            if (clicked(w.btn_reset) || e.reset_view) { studio::reset_camera(); return false; }

            // .mot animation player bar clicks
            if (clicked(w.anim_play))   { studio::toggle_anim_playing(); return false; }
            if (clicked(w.anim_step_b)) { studio::step_anim(-1); return false; }
            if (clicked(w.anim_step_f)) { studio::step_anim(1); return false; }
            if (clicked(w.anim_prev))   { studio::cycle_clip(-1); return false; }
            if (clicked(w.anim_next))   { studio::cycle_clip(1); return false; }
            for (int c = 0; c < 5; ++c) {
                if (clicked(w.anim_cat[c])) {
                    studio::select_anim_category(static_cast<studio::AnimCategory>(c));
                    return false;
                }
            }

            // Gamepad orbit (Right Stick), pan (Pure-View: bare Left Stick; Normal: Hold L3 + Left Stick), zoom (ZL/ZR)
            if (std::fabs(e.stick_rx) > 0.001f || std::fabs(e.stick_ry) > 0.001f) {
                studio::orbit(e.stick_rx * 2.5f * e.dt_sec, -e.stick_ry * 1.9f * e.dt_sec);
            }
            if ((pure_view || e.pad_ls_held) &&
                (std::fabs(e.stick_lx) > 0.001f || std::fabs(e.stick_ly) > 0.001f)) {
                studio::pan(e.stick_lx * 1.45f * e.dt_sec, e.stick_ly * 1.45f * e.dt_sec);
            }
            if (e.zoom_in) studio::zoom(2.8f * e.dt_sec);
            if (e.zoom_out) studio::zoom(-2.8f * e.dt_sec);

            const bool on_controls = in_rect(w.anim_bar) || in_rect(w.btn_full) || in_rect(w.btn_head) ||
                                     in_rect(w.btn_reset) || in_rect(w.btn_pure);
            // Mouse Left Drag = Orbit (Double-click = Smooth Reset)
            if (e.mouse_click && in_rect(active_view) && !on_controls) {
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

            // Mouse Right or Middle Drag = Intuitive Screen-Space Pan
            if (e.mouse_pan_click && in_rect(active_view)) {
                panning = true;
                pan_x = e.mouse_x;
                pan_y = e.mouse_y;
                return false;
            }
            if (panning) {
                if (!e.mouse_pan_down) {
                    panning = false;
                } else if (e.mouse_in_safe && active_view.h > 10.f) {
                    const float dx = e.mouse_x - pan_x;
                    const float dy = e.mouse_y - pan_y;
                    pan_x = e.mouse_x;
                    pan_y = e.mouse_y;
                    if (std::fabs(dx) > 0.01f || std::fabs(dy) > 0.01f) {
                        studio::pan(-dx / active_view.h, dy / active_view.h);
                    }
                }
            }

            if (std::fabs(e.mouse_wheel_y) > 0.001f && in_rect(active_view)) {
                studio::zoom(e.mouse_wheel_y > 0.f ? 1.0f : -1.0f);
                return false;
            }

            // Pure-View mode absorbs directional/confirm controls directly for showcase browsing.
            if (pure_view) {
                if (e.left)  { studio::cycle_clip(-1); return false; }
                if (e.right) { studio::cycle_clip(1);  return false; }
                if (e.confirm) { studio::toggle_anim_playing(); return false; }
                if (mode == 3 && (e.up || e.down)) {
                    const auto &cur = kBladeShowcase[std::clamp(blade_selected, 0, kBladeShowcaseCount - 1)];
                    if (!cur.is_weapon) {
                        const int st = (static_cast<int>(blade_stance) + (e.down ? 1 : 2)) % 3;
                        blade_stance = static_cast<studio::WeaponStance>(st);
                        sync_studio_selection();
                    }
                }
                return false;
            }
        } else {
            dragging = false;
            panning = false;
        }

        if (mode == 3) {
            int next_b = std::clamp(blade_selected + int(e.down) - int(e.up), 0, kBladeShowcaseCount - 1);
            for (int j = 0; j < kBladeShowcaseCount; ++j)
                if (clicked(w.blade_row(l, j))) next_b = j;
            if (next_b != blade_selected) {
                blade_selected = next_b;
                sync_studio_selection();
                return false;
            }
            const auto &cur = kBladeShowcase[std::clamp(blade_selected, 0, kBladeShowcaseCount - 1)];
            if (!cur.is_weapon) {
                for (int si = 0; si < 3; ++si) {
                    if (clicked(w.stance_btns[si])) {
                        const auto next_st = static_cast<studio::WeaponStance>(si);
                        if (next_st != blade_stance) {
                            blade_stance = next_st;
                            sync_studio_selection();
                        }
                        return false;
                    }
                }
                if (e.confirm || e.right || e.left) {
                    const int dir = e.left ? 2 : 1;
                    blade_stance = static_cast<studio::WeaponStance>((static_cast<int>(blade_stance) + dir) % 3);
                    sync_studio_selection();
                }
            } else if (e.left || e.right) {
                studio::cycle_clip(e.right ? 1 : -1);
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
        for (int i = 0; i < 3; ++i) {
            if (clicked(w.scope[i]) || (e.action_y && i == (scope + 1) % 3)) {
                if (i != scope)
                    filter(i);
                return false;
            }
        }
        if (scope && !spoilers) {
            if (e.confirm || clicked(l.action)) {
                spoilers = true;
                filter(scope);
            }
            return false;
        }

        const int wheel = (e.mouse_wheel_y < 0) - (e.mouse_wheel_y > 0);
        const bool detail = e.mouse_in_safe && e.mouse_x >= l.detail.x;

        // Mode 1: Reverse Drop Lookup -> Monster Codex / Map Navigation closure
        if (mode == 1) {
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
                    if (local(me))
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
        const int base = first(w.monster_visible);
        for (int j = 0; j < w.monster_visible && base + j < count(); ++j)
            if (clicked(w.monster_row(j)))
                i = base + j;
        if (i != selected) {
            choose(i);
            return false;
        }

        const auto &row = entry(selected);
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
        if (row.isUnique) {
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
        } else {
            const int nsites = static_cast<int>(ordered_sites.size());
            if (nsites > 1 && (clicked(w.site_prev) || clicked(w.site_next) || e.left || e.right || (detail && wheel))) {
                const int sdir = (clicked(w.site_next) || e.right || (detail && wheel > 0)) ? 1 : -1;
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
        if (e.confirm || clicked(l.action))
            pin();
        return false;
    }

    void draw_studio_viewport(const Canvas &c, Rect vr, WorldLayout w, float s, float alpha,
                              const std::string &header_top, const std::string &header_title) const {
        w.layout_view_controls(vr, s);
        const auto st = studio::status();
        if (st.tex_handle && st.has_model) {
            // Edge-to-edge full-bleed 4x MSAA studio render (aspect matches vr dynamically).
            nxrt::gfx::SdfDrawParams vp{};
            vp.mode = nxrt::gfx::SdfMode::ChamferTex;
            vp.x = vr.x;
            vp.y = vr.y;
            vp.w = vr.w;
            vp.h = vr.h;
            vp.bevel_px = 9 * s;
            vp.border_px = 1.0f * s;
            vp.alpha = alpha;
            vp.fill_rgba0 = 0xFFFFFFFFu;
            vp.fill_rgba1 = 0xFFFFFFFFu;
            vp.border_rgba = 0x5892A858u;
            c.emit_sdf(vp, st.tex_handle);
        } else {
            nxrt::gfx::SdfDrawParams stage{};
            stage.mode = nxrt::gfx::SdfMode::ChamferBox;
            stage.x = vr.x; stage.y = vr.y; stage.w = vr.w; stage.h = vr.h;
            stage.bevel_px = 9 * s;
            stage.border_px = 1.0f * s;
            stage.alpha = alpha;
            stage.fill_rgba0 = 0x16323EE8u;
            stage.fill_rgba1 = 0x08161EEFu;
            stage.border_rgba = 0x568B9858u;
            c.emit_sdf(stage);
            const char *msg = st.failed
                ? tr("模型读取失败，文字与导航仍可正常使用。", "Model unavailable; text and navigation remain active.")
                : tr("正在解码原生 3D 模型…", "Loading native 3D model…");
            label(c, vr.x + 24 * s, vr.y + vr.h * 0.44f, 15, dim, msg, vr.w - 48 * s);
        }

        // Top-left floating title over clean backdrop (no heavy nested border)
        const float title_maxw = std::max(120 * s, w.btn_full.x - vr.x - 24 * s);
        c.text_outlined(vr.x + 14 * s, vr.y + 8 * s, 12.5f * s, cyan, 0x040B14E0u, header_top.c_str());
        label(c, vr.x + 14 * s, vr.y + 24 * s, pure_view ? 22 : 19, gold, header_title, title_maxw);

        auto mini_pill = [&](Rect a, const std::string &str, bool focus, bool enabled = true) {
            pill(c, a, focus, alpha * (enabled ? 0.94f : 0.42f));
            const float pad = std::max(4 * s, (a.w - width(c, 11.5f * s, str)) / 2);
            label(c, a.x + pad, a.y + (a.h - 13.5f * s) / 2, 11.5f,
                  !enabled ? dim : (focus ? gold : cyan), str, a.w - 2 * pad + 1);
        };
        mini_pill(w.btn_full,  tr("全身", "Full"),  st.preset == studio::CameraPreset::Full);
        mini_pill(w.btn_head,  tr("特写", "Head"),  st.preset == studio::CameraPreset::Head);
        mini_pill(w.btn_reset, tr("复位", "Reset"), false);
        mini_pill(w.btn_pure,  pure_view ? tr("退出 H", "Exit H") : tr("纯享 H", "Pure H"), pure_view);

        // Subtle camera control hint floating above bottom capsule in Pure-View
        if (pure_view) {
            const char *hint = tr(
                "左键/右摇杆: 旋转   ·   右/中键/左摇杆: 平移   ·   滚轮/ZL·ZR: 缩放   ·   双击/R/RS: 复位   ·   [H/B] 退出纯享",
                "LMB/R-Stick: Orbit  ·  RMB/MMB/L-Stick: Pan  ·  Wheel/ZL·ZR: Zoom  ·  DblClick/R/RS: Reset  ·  [H/B] Exit");
            const float hy = w.anim_bar.y - 22 * s;
            pill(c, {vr.x + 10 * s, hy, vr.w - 20 * s, 19 * s}, false, alpha * 0.72f);
            label(c, vr.x + 18 * s, hy + 3 * s, 11, dim, hint, vr.w - 36 * s);
        }

        // Bottom floating translucent .mot capsule
        pill(c, w.anim_bar, false, alpha * 0.88f);

        const bool has_clips = st.has_model && st.clip_count > 0;
        mini_pill(w.anim_play,   st.anim_playing ? "||" : ">", st.anim_playing, has_clips);
        mini_pill(w.anim_step_b, "<1f", false, has_clips);
        mini_pill(w.anim_step_f, "1f>", false, has_clips);
        mini_pill(w.anim_prev,   "<",   false, has_clips);
        mini_pill(w.anim_next,   ">",   false, has_clips);

        char clip_lbl[120]{};
        if (has_clips && st.clip_index >= 0) {
            if (st.clip_stages > 1) {
                std::snprintf(clip_lbl, sizeof clip_lbl, "%s [%u/%u] %.1f/%.1fs",
                              st.clip_name.empty() ? "clip" : st.clip_name.c_str(),
                              static_cast<unsigned>(st.clip_stage_cur + 1u),
                              static_cast<unsigned>(st.clip_stages),
                              st.clip_time, st.clip_duration);
            } else {
                std::snprintf(clip_lbl, sizeof clip_lbl, "%s  %.1f/%.1fs",
                              st.clip_name.empty() ? "clip" : st.clip_name.c_str(),
                              st.clip_time, st.clip_duration);
            }
        } else {
            std::snprintf(clip_lbl, sizeof clip_lbl, "%s", tr("静态姿态", "Static pose"));
        }
        label(c, w.anim_clip.x + 4 * s, w.anim_clip.y + 5 * s, 11,
              st.anim_playing ? gold : white, clip_lbl, w.anim_clip.w - 8 * s);

        static constexpr const char *kBladeCatCN[5] = {"待机", "战斗", "战技", "必杀", "防/受"};
        static constexpr const char *kBladeCatEN[5] = {"Idle", "Btl",  "Art",  "Spec", "Grd"};
        static constexpr const char *kMonCatCN[5]   = {"待机", "战斗", "战技", "生态", "受击"};
        static constexpr const char *kMonCatEN[5]   = {"Idle", "Btl",  "Art",  "Eco",  "Hit"};
        const bool en = ui::hub_english();
        const char *const *cat_lbls = (mode == 3) ? (en ? kBladeCatEN : kBladeCatCN)
                                                  : (en ? kMonCatEN : kMonCatCN);
        for (int ci = 0; ci < 5; ++ci) {
            const bool avail = has_clips && ((st.avail_cats & (1u << ci)) != 0);
            const bool is_cur = avail && (st.active_cat == ci);
            mini_pill(w.anim_cat[ci], cat_lbls[ci], is_cur, avail);
        }
    }

    void draw_portrait_badge(const Canvas &c, Rect cell, uint64_t tex, float s, float alpha,
                             bool is_unique = false) const {
        nxrt::gfx::SdfDrawParams p{};
        p.x = cell.x; p.y = cell.y; p.w = cell.w; p.h = cell.h;
        p.bevel_px = 6 * s;
        p.border_px = s;
        p.alpha = alpha;
        if (tex) {
            p.mode = nxrt::gfx::SdfMode::ChamferTex;
            p.fill_rgba0 = 0xFFFFFFFFu;
            p.fill_rgba1 = 0xFFFFFFFFu;
            p.border_rgba = is_unique ? 0xF5D27ACCu : 0x70DEEDAAu;
            c.emit_sdf(p, tex);
        } else {
            p.mode = nxrt::gfx::SdfMode::ChamferBox;
            p.fill_rgba0 = 0x1D3B47E0u;
            p.fill_rgba1 = 0x0C1D28E0u;
            p.border_rgba = is_unique ? 0xF5D27A88u : 0x47749377u;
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

        // Pure-View showcase mode ([H] / L3 tap): full-canvas unobstructed 3D studio stage!
        if (pure_view && ((mode == 3) || (mode == 0 && loaded && count() > 0 && (!scope || spoilers)))) {
            const Rect full_vr{r.x + 2 * s, r.y + 2 * s, r.w - 4 * s, r.h - 4 * s};
            std::string hdr_top, hdr_title;
            if (mode == 3) {
                const auto &cur = kBladeShowcase[std::clamp(blade_selected, 0, kBladeShowcaseCount - 1)];
                const char *st_lbl = cur.is_weapon
                                         ? tr("武器独立鉴赏 · wp010101", "Weapon Showcase · wp010101")
                                     : blade_stance == studio::WeaponStance::Drawn
                                         ? tr("拔刀持握 · EX_wp_R", "Drawn · EX_wp_R")
                                     : blade_stance == studio::WeaponStance::Sheathed
                                         ? tr("收刀背负 · 折叠背负", "Sheathed · Back")
                                         : tr("纯人物 · 卸武独赏", "Unarmed · Character Only");
                hdr_top = std::string(tr("纯享鉴赏  ·  ", "Pure Showcase  ·  ")) + st_lbl;
                hdr_title = std::string(en ? cur.name_en : cur.name_cn);
            } else {
                const auto &e = entry(selected);
                hdr_top = std::string(tr("纯享鉴赏  ·  ", "Pure Showcase  ·  ")) +
                          (e.torna ? tr("伊拉", "Torna") : tr("本篇", "Main")) +
                          " / " + e.area.get(en) + " · Lv " + std::to_string(e.level);
                hdr_title = e.name.get(en);
            }
            draw_studio_viewport(c, full_vr, w, s, alpha, hdr_top, hdr_title);
            return;
        }

        auto button = [&](Rect a, const std::string &str, bool focus = false, float fsz = 14.f) {
            box(c, a, focus, alpha);
            const float pad = std::max(6 * s, (a.w - width(c, fsz * s, str)) / 2);
            label(c, a.x + pad, a.y + (a.h - (fsz + 3.f) * s) / 2, fsz, focus ? gold : cyan, str, a.w - 2 * pad + 1);
        };
        auto pill_btn = [&](Rect a, const std::string &str, bool focus = false, float fsz = 12.5f) {
            pill(c, a, focus, alpha);
            const float pad = std::max(6 * s, (a.w - width(c, fsz * s, str)) / 2);
            label(c, a.x + pad, a.y + (a.h - (fsz + 2.5f) * s) / 2, fsz, focus ? gold : cyan, str, a.w - 2 * pad + 1);
        };
        button(w.monsters,  tr("怪物图鉴", "Monsters"),     mode == 0);
        button(w.drops,     tr("掉落反查", "Drop Lookup"),  mode == 1);
        button(w.gathering, tr("采集物",   "Gather"),       mode == 2);
        button(w.blades,    tr("异刃展柜", "Blades"),       mode == 3);

        if (mode == 2 && field.torna()) {
            box(c, w.body, false, alpha);
            label(c, r.x + 32 * s, w.body.y + 56 * s, 20, white,
                  tr("采集物图鉴目前支持本篇地图。", "Collectibles are available on main story maps."),
                  r.w - 64 * s);
            return;
        }
        if (mode == 2) {
            label(c, r.x + 472 * s, r.y + 7 * s, 15, dim,
                  tr("当前地图  /  选择物品后切换采集点", "Local area  /  Pick an item, then choose a spot."),
                  r.w - 480 * s);
            gathering.draw(c, w.body, alpha);
            return;
        }
        if (mode == 3) {
            label(c, r.x + 472 * s, r.y + 7 * s, 14, cyan,
                  tr("Ontos 原生影棚  ·  PBR/4x MSAA · 持武三态 · 独立武器",
                     "Ontos Native Studio  ·  PBR/4x MSAA · 3 Character Stances · Weapon"),
                  r.w - 480 * s);
            label(c, r.x, w.body.y + 6 * s, 16, cyan,
                  tr("异刃与武器   3", "Blades & Weapons   3"), l.list.w);
            for (int j = 0; j < kBladeShowcaseCount; ++j) {
                const auto &b = kBladeShowcase[j];
                auto a = w.blade_row(l, j);
                box(c, a, j == blade_selected, alpha);
                const float psz = a.h - 8 * s;
                uint64_t ptex = 0;
                if (!b.is_weapon) {
                    ptex = studio::portrait_texture(studio::make_key(b.model_path, "wp/wp010101#drawn_v2"));
                }
                if (!ptex) ptex = studio::portrait_texture(studio::make_key(b.model_path));
                draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, !b.is_weapon);
                label(c, a.x + psz + 14 * s, a.y + 6 * s, 15, j == blade_selected ? gold : white,
                      en ? b.name_en : b.name_cn, a.w - psz - 22 * s);
                label(c, a.x + psz + 14 * s, a.y + 26 * s, 12, b.is_weapon ? cyan : dim,
                      en ? b.sub_en : b.sub_cn, a.w - psz - 22 * s);
            }
            flat_panel(c, l.detail, alpha);
            const auto &cur = kBladeShowcase[std::clamp(blade_selected, 0, kBladeShowcaseCount - 1)];
            const auto st = studio::status();
            char meta[180]{};
            if (st.has_model) {
                std::snprintf(meta, sizeof meta, "%s  ·  %ux MSAA  ·  %u verts  ·  %u clips",
                              cur.model_path, st.msaa_samples, st.vert_count, st.clip_count);
            } else {
                std::snprintf(meta, sizeof meta, "%s", cur.model_path);
            }
            const std::string title = std::string(en ? cur.name_en : cur.name_cn);
            draw_studio_viewport(c, w.blade_view(l, s), w, s, alpha, meta, title);
            if (!cur.is_weapon) {
                pill_btn(w.stance_btns[0], tr("拔刀持握", "Drawn"),    blade_stance == studio::WeaponStance::Drawn,    12.5f);
                pill_btn(w.stance_btns[1], tr("收刀背负", "Sheathed"), blade_stance == studio::WeaponStance::Sheathed, 12.5f);
                pill_btn(w.stance_btns[2], tr("纯人物",   "Unarmed"),  blade_stance == studio::WeaponStance::Unarmed,  12.5f);
                const float hx = w.stance_btns[2].x + w.stance_btns[2].w + 10 * s;
                label(c, hx, w.stance_btns[0].y + 7 * s, 12, dim,
                      tr("[A/←→] 持武三态   [右/中键] 平移   [H] 纯享",
                         "[A/←→] Stance   [RMB/MMB] Pan   [H] Pure"),
                      l.detail.x + l.detail.w - hx - 8 * s);
            } else {
                label(c, l.detail.x + 14 * s, w.stance_btns[0].y + 7 * s, 12.5f, cyan,
                      tr("武器独立鉴赏  ·  [←→] 展开/折叠姿态   [左键/右摇杆] 旋转   [右/中键] 平移   [H] 纯享",
                         "Standalone Weapon  ·  [←→] Clips   [LMB/R-Stick] Orbit   [RMB/MMB] Pan   [H] Pure"),
                      l.detail.w - 28 * s);
            }
            return;
        }

        // Scope buttons + optional Clear Pin (shared by Mode 0 Monsters and Mode 1 Drop Lookup)
        button(w.scope[0], tr("当前区域", "Nearby"), scope == 0, 13.f);
        button(w.scope[1], tr("本篇全览", "Main"),   scope == 1, 13.f);
        button(w.scope[2], tr("伊拉全览", "Torna"),  scope == 2, 13.f);
        if (!tracking.empty())
            button(w.clear, tr("取消追踪", "Clear pin"), false, 13.f);

        if (!loaded || (scope && !spoilers)) {
            box(c, w.body, false, alpha);
            std::string title, hint;
            if (failed) {
                title = tr("未能读取怪物图鉴数据", "Codex data unavailable");
                hint = tr("请检查本机游戏资源，重新打开图鉴。", "Check local game files and reopen the codex.");
            } else if (!loaded) {
                title = tr("正在整理世界图鉴（冠名 / 普通怪 / 掉落表）…", "Loading World Codex (Monsters & Drops)…");
                hint = tr("可先浏览采集物或异刃展柜。", "You can browse collectibles or Blade Studio while this loads.");
            } else {
                title = tr("全览含后期区域、怪物与掉落信息", "Spoilers for later areas, monsters & drops");
                hint = tr("本篇与伊拉全览会显示尚未探索的区域和剧情相关目标。",
                          "Full lists reveal unexplored locations and story encounters in both campaigns.");
                button(l.action, tr("展开全览  ›", "Show full lists  ›"), true);
            }
            label(c, r.x + 32 * s, w.body.y + 56 * s, 23, gold, title, r.w - 64 * s);
            label(c, r.x + 32 * s, w.body.y + 108 * s, 16, white, hint, r.w - 64 * s);
            return;
        }

        // ================= Mode 1: Drop Reverse Lookup -> Map Navigation =================
        if (mode == 1) {
            label(c, w.drop_list.x, w.body.y + 4 * s, 15, gold,
                  std::string(tr("掉落道具反查  ", "Drop Reverse Lookup  ")) +
                      (visible_drops.empty() ? "0" : (std::to_string(drop_selected + 1) + " / " + std::to_string(visible_drops.size()))),
                  w.drop_list.w);

            button(w.cat_prev, "‹", false, 14.f);
            button(w.cat_next, "›", false, 14.f);
            std::string klabel = drop_kind_filter < 0
                                     ? tr("道具分类：全部", "Kind: All")
                                     : (std::string(tr("分类：", "Kind: ")) +
                                        item_kind_label(static_cast<world::ItemKind>(drop_kind_filter), en));
            box(c, w.cat_box, drop_kind_filter >= 0, alpha);
            label(c, w.cat_box.x + 10 * s, w.cat_box.y + 6 * s, 13, drop_kind_filter >= 0 ? gold : cyan, klabel, w.cat_box.w - 20 * s);

            if (visible_drops.empty()) {
                box(c, l.detail, false, alpha);
                label(c, l.detail.x + 24 * s, l.detail.y + 48 * s, 18, gold,
                      tr("当前筛选下暂无掉落记录", "No drop entries in this scope"), l.detail.w - 48 * s);
                label(c, l.detail.x + 24 * s, l.detail.y + 84 * s, 15, dim,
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
                box(c, a, idx == drop_selected, alpha);
                label(c, a.x + 10 * s, a.y + 5 * s, 14, idx == drop_selected ? gold : white,
                      de.name.get(en), a.w - 20 * s);
                size_t match_cnt = 0;
                for (const auto &src : de.sources)
                    if (entry_visible_in_scope(index.entries[src.entryIndex])) ++match_cnt;
                label(c, a.x + 10 * s, a.y + 22 * s, 12, cyan,
                      std::string(item_kind_label(de.kind, en)) + "  ·  " + std::to_string(match_cnt) +
                          tr(" 种怪物掉落", " monsters"),
                      a.w - 20 * s);
            }

            box(c, l.detail, false, alpha);
            const auto &de = index.drops[visible_drops[drop_selected]];
            label(c, l.detail.x + 18 * s, l.detail.y + 12 * s, 13, cyan,
                  std::string(item_kind_label(de.kind, en)) + "   ·   #" + std::to_string(de.itemId) +
                      "   ·   " + std::to_string(visible_sources.size()) + tr(" 条来源（已审计，不含挑战模式）", " sources (audited, non-MP)"),
                  l.detail.w - 36 * s);
            label(c, l.detail.x + 18 * s, l.detail.y + 32 * s, 21, gold, de.name.get(en), l.detail.w - 36 * s);

            const int sbase = source_first(w.source_visible);
            for (int j = 0; j < w.source_visible && sbase + j < static_cast<int>(visible_sources.size()); ++j) {
                const int si = sbase + j;
                const auto &src = de.sources[visible_sources[si]];
                const auto &me = index.entries[src.entryIndex];
                auto a = w.drop_source_row(l, j, s);
                box(c, a, si == source_selected, alpha);
                const float psz = a.h - 8 * s;
                const uint64_t ptex = me.model.empty() ? 0 : studio::portrait_texture(studio::make_key(me.model));
                draw_portrait_badge(c, {a.x + 5 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, me.isUnique);
                const float tx = a.x + psz + 12 * s;
                std::string title = (me.isUnique ? (en ? "[U] " : "[冠] ") : "") + me.name.get(en);
                label(c, tx, a.y + 5 * s, 14, si == source_selected ? gold : white, title, a.w - psz - 135 * s);
                std::string sub = "Lv " + std::to_string(me.level) + " · " + me.area.get(en);
                if (local(me)) sub += tr("  [当前区域]", "  [Here]");
                label(c, tx, a.y + 23 * s, 12, local(me) ? mint : cyan, sub, a.w - psz - 135 * s);

                std::string prob = format_prob(src.prob);
                if (src.firstNamed) prob += tr(" 首杀", " 1st");
                if (src.isQuest) prob += tr(" 任务", " Qst");
                else if (src.isBonus) prob += tr(" 追加", " +");
                label(c, a.x + a.w - 116 * s, a.y + 12 * s, 13, src.firstNamed ? gold : amber, prob, 110 * s);
            }

            if (!visible_sources.empty()) {
                const auto &src = de.sources[visible_sources[source_selected]];
                const auto &me = index.entries[src.entryIndex];
                button(w.drop_inspect, tr("查看3D与详情  ›", "Inspect Monster  ›"), false, 13.f);
                if (local(me)) {
                    button(w.drop_pin, tr("一键钉选导航  ›", "Pin & Navigate  ›"), true, 13.f);
                } else {
                    label(c, w.drop_inspect.x + w.drop_inspect.w + 14 * s, w.drop_inspect.y + 7 * s, 13, dim,
                          tr("前往 ", "Travel to ") + me.area.get(en) + tr(" 后可一键导航", " to pin directly"),
                          l.detail.w - w.drop_inspect.w - 48 * s);
                }
            }
            return;
        }

        // ================= Mode 0: Full Monster Codex (Unique + Normal) =================
        button(w.roster[0], tr("全部", "All"),    roster_filter == 0, 13.f);
        button(w.roster[1], tr("冠名", "Unique"), roster_filter == 1, 13.f);
        button(w.roster[2], tr("普通", "Normal"), roster_filter == 2, 13.f);

        button(w.cat_prev, "‹", false, 14.f);
        button(w.cat_next, "›", false, 14.f);
        std::string cat_txt;
        if (cat_filter < 0) {
            cat_txt = std::string(tr("9类：全部  ", "Cat: All  ")) + std::to_string(count());
        } else {
            const auto &cname = index.categories[cat_filter].get(en);
            cat_txt = (cname.empty() ? std::to_string(cat_filter + 1) : cname) + "  (" + std::to_string(count()) + ")";
        }
        box(c, w.cat_box, cat_filter >= 0, alpha);
        label(c, w.cat_box.x + 8 * s, w.cat_box.y + 6 * s, 13, cat_filter >= 0 ? gold : cyan, cat_txt, w.cat_box.w - 16 * s);

        if (!count()) {
            box(c, l.detail, false, alpha);
            label(c, l.detail.x + 28 * s, l.detail.y + 52 * s, 20, gold,
                  map ? tr("当前筛选下暂无条目", "No monsters match this filter")
                      : tr("等待进入地图", "Waiting for a field map"),
                  l.detail.w - 56 * s);
            label(c, l.detail.x + 28 * s, l.detail.y + 92 * s, 15, white,
                  tr("可切换「全部 / 冠名 / 普通」、9 大类别或「本篇 / 伊拉全览」。",
                     "Try changing All/Unique/Normal, the 9-category filter, or Main/Torna scope."),
                  l.detail.w - 56 * s);
            return;
        }

        const int base = first(w.monster_visible);
        for (int j = 0; j < w.monster_visible && base + j < count(); ++j) {
            const auto i = base + j;
            const auto &row = entry(i);
            auto a = w.monster_row(j);
            box(c, a, i == selected, alpha);
            const float psz = a.h - 8 * s;
            const uint64_t ptex = row.model.empty() ? 0 : studio::portrait_texture(studio::make_key(row.model));
            draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, row.isUnique);
            const float tx = a.x + psz + 12 * s;
            const std::string title = (row.isUnique ? (en ? "[U] " : "[冠] ") : "") + row.name.get(en);
            label(c, tx, a.y + 5 * s, 14, i == selected ? gold : white, title, a.w - (tx - a.x) - 8 * s);
            std::string sub = "Lv " + std::to_string(row.level);
            if (!row.stats.genusName.get(en).empty()) sub += " · " + row.stats.genusName.get(en);
            sub += " · " + row.area.get(en);
            label(c, tx, a.y + 25 * s, 12, row.isUnique ? amber : cyan, sub, a.w - (tx - a.x) - 8 * s);
        }

        const auto &e = entry(selected);
        flat_panel(c, l.detail, alpha);
        std::string hdr_top = std::string(e.torna ? tr("伊拉", "Torna") : tr("本篇", "Main")) +
                              " / " + e.area.get(en) + " · Lv " + std::to_string(e.level);
        if (!e.stats.categoryName.get(en).empty())
            hdr_top += " · " + e.stats.categoryName.get(en);
        if (!e.stats.genusName.get(en).empty())
            hdr_top += "/" + e.stats.genusName.get(en);
        draw_studio_viewport(c, w.view, w, s, alpha, hdr_top, e.name.get(en));

        // 3 official mnu022_en_book detail subtabs (sleek floating pills)
        pill_btn(w.subtab[0], tr("位置与导航", "Location & Nav"), detail_tab == 0, 12.5f);
        pill_btn(w.subtab[1], tr("基本 / 详细属性", "Stats & Resists"), detail_tab == 1, 12.5f);
        pill_btn(w.subtab[2],
                 std::string(tr("掉落道具 (", "Drops (")) + std::to_string(e.drops.size()) + ")",
                 detail_tab == 2, 12.5f);

        const float x = l.detail.x + 12 * s, info_y = w.subtab[0].y + 32 * s, dw = l.detail.w - 24 * s;
        auto line = [&](float dy, float sz, uint32_t color, const std::string &text) {
            label(c, x, info_y + dy * s, sz, color, text, dw);
        };

        if (detail_tab == 1) {
            const auto &st = e.stats;
            const uint8_t weak = element_weakness(st.element);
            const uint32_t elem_col = element_color(st.element);
            const uint32_t weak_col = element_color(weak);

            // Row 0: Element + Weakness color pills + HP / Crit / Guard readout
            const float py = info_y;
            const Rect ep{x, py, 86 * s, 22 * s};
            pill(c, ep, false, alpha, elem_col);
            label(c, ep.x + 8 * s, ep.y + 4 * s, 12, elem_col,
                  std::string(tr("属性 ", "Elem ")) + element_name(st.element, en), ep.w - 14 * s);

            float rx = ep.x + ep.w + 6 * s;
            if (weak) {
                const Rect wp{rx, py, 86 * s, 22 * s};
                pill(c, wp, false, alpha, weak_col);
                label(c, wp.x + 8 * s, wp.y + 4 * s, 12, weak_col,
                      std::string(tr("弱点 ", "Weak ")) + element_name(weak, en), wp.w - 14 * s);
                rx = wp.x + wp.w + 10 * s;
            }
            char hp_buf[128]{};
            std::snprintf(hp_buf, sizeof hp_buf, "HP %u   ·   %s %u%%   ·   %s %u%%",
                          st.hp, tr("会心", "Crit"), st.critRate, tr("格挡", "Guard"), st.guardRate);
            label(c, rx, py + 4 * s, 13, gold, hp_buf, x + dw - rx);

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
                label(c, bx, by, 12, dim, en ? bars[bi].en : bars[bi].cn, 34 * s);
                const float bar_x = bx + 36 * s;
                const float bar_w = col_w - 86 * s;
                stat_bar(c, bar_x, by + 5 * s, bar_w, 7 * s,
                         std::sqrt(std::min(1.f, static_cast<float>(bars[bi].val) / bars[bi].cap)),
                         bars[bi].col, alpha);
                char vb[24]{};
                std::snprintf(vb, sizeof vb, "%u", bars[bi].val);
                label(c, bar_x + bar_w + 6 * s, by, 12, white, vb, 44 * s);
            }

            // Phys & Ether defense color-coded pills in bottom-right slot (row 2 col 1)
            const float def_x = x + col_w + 12 * s;
            const float def_y = info_y + 71 * s;
            const float dpw = (col_w - 6 * s) * 0.5f;
            auto draw_def = [&](float px, const char *lbl, int val) {
                const uint32_t col = val > 0 ? mint : (val < 0 ? coral : dim);
                pill(c, {px, def_y, dpw, 20 * s}, false, alpha, (col & 0xFFFFFF00u) | 0x88u);
                char db[48]{};
                std::snprintf(db, sizeof db, "%s %+d%%", lbl, val);
                label(c, px + 7 * s, def_y + 3 * s, 11.5f, col, db, dpw - 12 * s);
            };
            draw_def(def_x, tr("物防", "Phys"), int(st.rstPhys));
            draw_def(def_x + dpw + 6 * s, tr("以防", "Eth"), int(st.rstEther));

            // Row 3: Reaction Immunity / Resistance + Rewards & IDs
            line(97, 12.5f, amber,
                 std::string(tr("反应免疫: ", "Immune: ")) + format_combo_bits(st.ivdCombo, en) +
                     tr("   |   反应耐性: ", "   |   Resist: ") + format_combo_bits(st.rstCombo, en));

            char b4[160]{};
            std::snprintf(b4, sizeof b4, "%s EXP %u%% · G %u%% · WP %u%% · SP %u%%   |   #%u",
                          tr("报酬", "Rev"), st.expRev, st.goldRev, st.wpRev, st.spRev, e.config);
            line(118, 12, dim, b4);
            return;
        }

        if (detail_tab == 2) {
            const int nd = static_cast<int>(e.drops.size());
            if (!nd) {
                line(18, 15, dim, tr("该怪物没有配置常规掉落表（BTL_EnDropItem / Quest）。",
                                     "No standard drop table configured for this monster."));
                return;
            }
            const int dvis = 5;
            const int dbase = std::clamp(monster_drop_sel - dvis / 2, 0, std::max(0, nd - dvis));
            for (int j = 0; j < dvis && dbase + j < nd; ++j) {
                const int di = dbase + j;
                const auto &d = e.drops[di];
                auto a = w.monster_drop_row(l, j, s);
                box(c, a, di == monster_drop_sel, alpha);
                label(c, a.x + 8 * s, a.y + 4 * s, 13, cyan, item_kind_label(d.kind, en), 74 * s);
                label(c, a.x + 86 * s, a.y + 4 * s, 13, di == monster_drop_sel ? gold : white,
                      d.name.get(en), a.w - 220 * s);
                std::string tags = format_prob(d.prob);
                if (d.firstNamed) tags += tr(" · 首杀", " · 1st");
                if (d.isQuest) tags += tr(" · 任务", " · Quest");
                else if (d.isBonus) tags += tr(" · 追加", " · Bonus");
                label(c, a.x + a.w - 130 * s, a.y + 4 * s, 12, d.firstNamed ? gold : amber, tags, 124 * s);
            }
            line(142, 12, cyan, tr("点击任意道具或按 [A/Enter] 跳转到「掉落反查」，对比全图鉴来源并导航。",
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
            button(w.target[0], e.patrol ? tr("巡逻路线", "Patrol route") : tr("自然刷新", "Natural spawn"),
                   target != Target::Grave, 13.f);
            button(w.target[1], tr("再战墓碑", "Rematch grave"), target == Target::Grave, 13.f);
        } else {
            const int nsites = static_cast<int>(ordered_sites.size());
            if (nsites > 1) {
                button(w.site_prev, tr("‹ 上一刷新点", "‹ Prev site"), false, 12.f);
                button(w.site_next, tr("下一刷新点 ›", "Next site ›"), false, 12.f);
            }
            char sbuf[128]{};
            std::snprintf(sbuf, sizeof sbuf, "%s %d / %d  ·  %s",
                          tr("刷新点", "Spawn site"),
                          nsites ? (site_idx + 1) : 0, nsites,
                          moving ? tr("巡逻路线 (RENM)", "Patrol (RENM)") : tr("定点刷新 (ENEM)", "Static (ENEM)"));
            const float cx = nsites > 1 ? (w.site_prev.x + w.site_prev.w + 10 * s) : x;
            const float cw = nsites > 1 ? (w.site_next.x - cx - 10 * s) : dw;
            label(c, cx, info_y + 6 * s, 13, gold, sbuf, cw);
        }

        if (evidence < world::Evidence::Static) {
            line(38, 14, dim,
                 evidence == world::Evidence::Ambiguous
                     ? tr("存在多个匹配地点，无法确定目标。", "Multiple locations match this target.")
                     : tr("缺少有效位置，请选择另一目的地。", "Location missing. Try another destination."));
        } else {
            const auto *rt_ptr = e.isUnique ? &e.route : (asite ? &asite->route : nullptr);
            if (auto lm = nearby(e, reference, moving ? rt_ptr : nullptr))
                line(36, 15, white, tr("附近地标   ", "Landmark   ") + lm->name.get(en));

            const bool cond_flag = e.isUnique ? e.conditional : (asite && asite->conditional);
            const uint32_t c_time = e.isUnique ? e.time : (asite ? asite->time : 256u);
            const uint32_t c_wea  = e.isUnique ? e.weather : (asite ? asite->weather : 255u);
            const uint32_t c_smin = e.isUnique ? e.scenarioMin : (asite ? asite->scenarioMin : 0u);
            const uint32_t c_smax = e.isUnique ? e.scenarioMax : (asite ? asite->scenarioMax : 0u);
            const uint32_t c_qst  = e.isUnique ? e.quest : (asite ? asite->quest : 0u);
            const uint32_t c_cnd  = e.isUnique ? e.condition : (asite ? asite->condition : 0u);

            std::string note;
            if (grave)
                note = tr("击败后可在此调查墓碑，发起再战。", "After defeat, inspect the grave for a rematch.");
            else if (cond_flag) {
                auto add = [&](const char *value) {
                    if (!note.empty()) note += " / ";
                    note += value;
                };
                if (c_time != 256) add(tr("时段", "Time"));
                if (c_wea != 255)  add(tr("天气", "Weather"));
                if (c_smin || c_smax) add(tr("剧情", "Story"));
                if (c_qst) add(tr("任务", "Quest"));
                if (c_cnd) add(tr("其他条件", "Other"));
                note = tr("出现条件   ", "Conditions   ") + note;
            } else {
                note = moving ? tr("沿路线寻找，怪物会移动。", "Search along the route for the roaming monster.")
                              : tr("到达后请在刷新点周围寻找。", "Search around the spawn area on arrival.");
            }
            line(60, 14, dim, note);

            if (moving && rt_ptr && rt_ptr->size() >= 2) {
                std::string route =
                    segment            ? tr("手动", "Manual")
                    : !local(e)        ? tr("巡逻范围", "Patrol area")
                    : patrol.pending   ? tr("正在比对可达路段…", "Checking access…")
                    : !located         ? tr("等待定位，可手选路段", "Locating player. Manual selection available.")
                    : patrol.connected ? tr("自动 · 优先连通路段", "Auto · Connected terrain")
                                       : tr("自动 · 按距离和高差", "Auto · Distance and height");
                if (pick)
                    route += "  " + std::to_string(pick->segment + 1) + "/" + std::to_string(rt_ptr->size() - 1);
                line(84, 14, cyan, route);
                button(l.prev, tr("‹ 上段", "‹ Prev"), false, 13.f);
                button(l.next, tr("下段 ›", "Next ›"), false, 13.f);
            }
            if (!local(e)) {
                line(108, 14, cyan,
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
                line(108, 14, cyan, located ? buf : tr("等待玩家定位", "Locating player"));
                button(l.action,
                       tracking.empty() ? tr("钉选并导航  ›", "Pin and navigate  ›")
                                        : tr("替换当前导航  ›", "Replace pin  ›"),
                       true, 13.f);
            }
        }
        if (!tracking.empty())
            line(132, 12, gold, tr("追踪中  ", "Tracking  ") + tracking);
    }
};

template <class P> void bind_panel(ui::HubModuleDesc d, std::shared_ptr<P> p) {
    d.on_open = [p] { p->opened(true); };
    d.on_close = [p] { p->opened(false); };
    d.on_tick = [p](float dt, bool) { p->tick(dt); };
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
    d.subtitle = "怪物图鉴、掉落反查、采集物与异刃展柜";
    d.footer_hint = "[-/L] 分类  [左键/右摇杆] 旋转  [右中键/L3+左摇杆] 平移  [滚轮/ZL·ZR] 缩放  [R/RS] 复位  [H/L3] 纯享";
    d.title_en = "World Codex";
    d.subtitle_en = "Monsters, Drop Lookup, Collectibles & Blade Studio";
    d.footer_en =
        "[-/L] Mode  [LMB/R-Stick] Orbit  [RMB/L3+L-Stick] Pan  [Wheel/ZL·ZR] Zoom  [R/RS] Reset  [H/L3] Pure";
    d.order = 30;
    bind_panel(d, std::make_shared<WorldPanel>());
}
} // namespace xc2::guide
