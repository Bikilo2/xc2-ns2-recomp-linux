// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/xc2_hub_language.h"
#include "xc2_guide.h"
#include "xc2_fitting.h"
#include "../xc2_wardrobe.h"
#include "../xc2_weapon_transmog.h"
#include "xc2_codex_progress.h"
#include "xc2_codex_tracker.h"
#include "xc2_world_codex.h"
#include "xc2_quick_hub.h"
#include "../saves/xc2_save_slots.h"
#include "../studio/xc2_model_studio.h"
#include "../voice/xc2_voice_curation.h"
#include "../voice/xc2_voice_overlay.h"
#include "../voice/xc2_voice_player.h"
#include "../xc2_nav_overlay.h"
#include "nxrt/config.h"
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

// Wrap UTF-8 text into up to 2 display lines fitting maxw (ellipsizing only if line 2 overflows).
std::pair<std::string, std::string> wrap_two_lines(const Canvas &c, float size, const std::string &src, float maxw) {
    const float font = size * c.scale;
    if (maxw <= 16.f || width(c, font, src) <= maxw) return {src, {}};
    std::string l1, l2;
    size_t i = 0;
    size_t last_space_pos = std::string::npos;
    while (i < src.size()) {
        size_t end = i + 1;
        while (end < src.size() && (src[end] & 0xc0) == 0x80) ++end;
        const std::string ch = src.substr(i, end - i);
        if (ch == "\n") {
            i = end;
            break;
        }
        if (!l1.empty() && width(c, font, l1 + ch) > maxw) {
            if (ui::hub_english() && last_space_pos != std::string::npos && last_space_pos > l1.size() / 2) {
                const size_t cut = last_space_pos;
                l2 = l1.substr(cut + 1);
                l1.resize(cut);
            }
            break;
        }
        if (ch == " ") last_space_pos = l1.size();
        l1 += ch;
        i = end;
    }
    if (i < src.size()) {
        l2 += src.substr(i);
        for (char &ch : l2) {
            if (ch == '\n' || ch == '\r') ch = ' ';
        }
        while (!l2.empty() && l2.front() == ' ') l2.erase(l2.begin());
    }
    if (!l2.empty() && width(c, font, l2) > maxw) {
        const float tail = width(c, font, "…");
        while (!l2.empty() && width(c, font, l2) + tail > maxw) {
            size_t k = l2.size() - 1;
            while (k && (l2[k] & 0xc0) == 0x80) --k;
            l2.resize(k);
        }
        l2 += "…";
    }
    return {l1, l2};
}

studio::VoiceMood to_studio_mood(voice::VoiceMood m) {
    switch (m) {
    case voice::VoiceMood::Warm:   return studio::VoiceMood::Warm;
    case voice::VoiceMood::Fierce: return studio::VoiceMood::Fierce;
    case voice::VoiceMood::Shout:  return studio::VoiceMood::Shout;
    case voice::VoiceMood::Wince:  return studio::VoiceMood::Wince;
    case voice::VoiceMood::Neutral:
    default:                       return studio::VoiceMood::None;
    }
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

const char *role_name(uint8_t role, bool en) {
    switch (role) {
    case 1: return en ? "TNK" : "防御";
    case 2: return en ? "ATK" : "攻击";
    case 3: return en ? "HLR" : "回复";
    default: return en ? "Other" : "其他";
    }
}

uint32_t role_color(uint8_t role) {
    switch (role) {
    case 1: return 0x62C2FFFFu; // TNK Blue
    case 2: return 0xFF7A68FFu; // ATK Red/Coral
    case 3: return 0x6CE89AFFu; // HLR Green/Mint
    default: return dim;
    }
}

const char *blade_group_name(world::BladeGroup g, bool en) {
    switch (g) {
    case world::BladeGroup::Story:         return en ? "Story"         : "主线异刃";
    case world::BladeGroup::Rare:          return en ? "Rare"          : "稀有异刃";
    case world::BladeGroup::TornaNg:       return en ? "Torna NG+"     : "伊拉组织";
    case world::BladeGroup::Dlc:           return en ? "DLC"           : "DLC 联动";
    case world::BladeGroup::TornaVanguard: return en ? "Torna"         : "伊拉先锋";
    case world::BladeGroup::Common:        return en ? "Common"        : "普通异刃";
    }
    return "";
}

struct WorldLayout {
    Rect monsters, drops, gathering, drivers, blades, weapons, body, clear, free_view_btn;
    std::array<Rect, 3> scope;
    std::array<Rect, 3> roster; // All / Unique / Normal (or All / Main / Torna, or All / Signature / Chip)
    std::array<Rect, 4> role_btns; // Blades: All / ATK / TNK / HLR
    Rect cat_prev, cat_box, cat_next;
    Rect monster_prog_bar, mon_list, monster_list, drop_list;
    Rect locked_free_btn;
    std::array<Rect, 3> subtab; // Nav / Stats / Drops
    std::array<Rect, 2> target; // Unique: Natural/Grave
    Rect site_prev, site_next;
    Rect view;
    Rect btn_full, btn_head, btn_reset, btn_pure;
    std::array<Rect, 3> btn_cam_mode; // Studio / Confront / Resonance
    Rect btn_root_lock, btn_theme, btn_expr, btn_voice;
    // Voice Studio drawer & floating subtitle bar (Drivers / Blades)
    Rect fitting_btn, fitting_box;
    Rect fit_cell(int row, int col = 0, int cols = 1) const {
        const float pitch = fitting_box.h / 10.f;
        const float width = (fitting_box.w - 12 * s_cached) / cols;
        return {fitting_box.x + 6 * s_cached + col * width, fitting_box.y + row * pitch + 2 * s_cached,
                width - 3 * s_cached, pitch - 4 * s_cached};
    }
    Rect voice_drawer, voice_lang_jp, voice_lang_en, voice_pose_sync;
    Rect voice_vol_down, voice_vol_up, voice_stop, voice_close;
    std::array<Rect, 4> voice_tab;
    Rect voice_list, voice_sub_bar, voice_sub_stop;
    float voice_row_pitch = 48.f;
    int voice_visible = 5;
    std::array<Rect, 3> stance_btns; // Drawn / Sheathed / Unarmed
    Rect outfit_prev, outfit_box, outfit_next;
    // Animation bar inside studio viewport
    Rect anim_bar, anim_play, anim_step_b, anim_step_f, anim_prev, anim_clip, anim_next;
    std::array<Rect, 5> anim_cat;
    // Drop Lookup right-panel controls
    Rect drop_inspect, drop_pin;
    float monster_pitch = 52.f;
    int mon_visible = 7;
    int monster_visible = 8;
    float drop_row_pitch = 44.f;
    int drop_visible = 9;
    float source_pitch = 48.f;
    int source_visible = 7;

    WorldLayout(Rect r, float s) {
        auto tab = [&](float x, float w) { return Rect{r.x + x * s, r.y, w * s, 34 * s}; };
        monsters  = tab(0,   72);
        drops     = tab(77,  70);
        gathering = tab(152, 64);
        drivers   = tab(221, 78);
        blades    = tab(304, 68);
        weapons   = tab(377, 68);
        scope = {tab(454, 84), tab(543, 84), tab(632, 84)};
        free_view_btn = {r.x + r.w - 158 * s, r.y, 158 * s, 34 * s};
        clear = {free_view_btn.x - 114 * s, r.y, 108 * s, 34 * s};

        body = {r.x, r.y + 44 * s, r.w, r.h - 44 * s};
        Layout l(body, s);

        const float lw = l.list.w;
        const float rw0 = (lw - 10 * s) / 3.f;
        for (int i = 0; i < 3; ++i)
            roster[i] = {l.list.x + i * (rw0 + 5 * s), body.y, rw0, 27 * s};
        const float rw4 = (lw - 12 * s) / 4.f;
        for (int i = 0; i < 4; ++i)
            role_btns[i] = {l.list.x + i * (rw4 + 4 * s), body.y, rw4, 27 * s};

        const float cy = body.y + 32 * s;
        cat_prev = {l.list.x, cy, 30 * s, 27 * s};
        cat_next = {l.list.x + lw - 30 * s, cy, 30 * s, 27 * s};
        cat_box  = {l.list.x + 34 * s, cy, lw - 68 * s, 27 * s};

        monster_prog_bar = {l.list.x, body.y + 63 * s, lw, 20 * s};
        mon_list = {l.list.x, body.y + 87 * s, lw, std::max(52 * s, body.h - 87 * s)};
        monster_list = {l.list.x, body.y + 65 * s, lw, body.h - 65 * s};
        monster_pitch = 52 * s;
        mon_visible = std::max(1, static_cast<int>(mon_list.h / monster_pitch));
        monster_visible = std::max(1, static_cast<int>(monster_list.h / monster_pitch));

        const float lbw = std::min(256 * s, l.detail.w - 48 * s);
        locked_free_btn = {l.detail.x + (l.detail.w - lbw) * 0.5f,
                           l.detail.y + l.detail.h * 0.5f + 56 * s, lbw, 38 * s};

        drop_list = {l.list.x, body.y + 65 * s, lw, body.h - 65 * s};
        drop_row_pitch = 44 * s;
        drop_visible = std::max(1, static_cast<int>(drop_list.h / drop_row_pitch));

        view = {l.detail.x + 6 * s, l.detail.y + 6 * s, l.detail.w - 12 * s, std::min(284 * s, l.detail.h * 0.56f)};
        layout_view_controls(view, s);

        const float sy = l.detail.y + l.detail.h - 34 * s;
        const float sbw = 92 * s;
        for (int i = 0; i < 3; ++i)
            stance_btns[i] = {l.detail.x + 10 * s + i * (sbw + 5 * s), sy, sbw, 28 * s};
        const float ox = stance_btns[2].x + stance_btns[2].w + 10 * s;
        const float ow = std::max(120 * s, (l.detail.x + l.detail.w - 10 * s) - ox);
        outfit_prev = {ox, sy, 26 * s, 28 * s};
        outfit_next = {ox + ow - 26 * s, sy, 26 * s, 28 * s};
        outfit_box  = {ox + 29 * s, sy, std::max(40 * s, ow - 58 * s), 28 * s};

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

        const float bh2 = 22 * s, by2 = by + bh + 4 * s;
        const float tw = 74 * s, rw = 52 * s, mw = 46 * s, ew = 70 * s;
        btn_theme       = {vr.x + vr.w - tw - 8 * s, by2, tw, bh2};
        btn_root_lock   = {btn_theme.x - rw - 4 * s, by2, rw, bh2};
        btn_cam_mode[2] = {btn_root_lock.x - mw - 4 * s, by2, mw, bh2};
        btn_cam_mode[1] = {btn_cam_mode[2].x - mw - 3 * s, by2, mw, bh2};
        btn_cam_mode[0] = {btn_cam_mode[1].x - mw - 3 * s, by2, mw, bh2};
        btn_expr        = {btn_cam_mode[0].x - ew - 4 * s, by2, ew, bh2};
        btn_voice       = {btn_expr.x - 66 * s - 4 * s, by2, 66 * s, bh2};
        layout_anim_bar(vr, s);
        fitting_btn = {btn_full.x - 86 * s, by, 82 * s, bh};
        const float fw = std::min(318 * s, vr.w * 0.48f);
        const float fy = by2 + bh2 + 5 * s;
        fitting_box = {vr.x + vr.w - fw - 8 * s, fy, fw, std::min(314 * s, anim_bar.y - fy - 4 * s)};
    }

    void layout_voice_overlay(Rect vr, float s, bool has_facial, bool voice_playing, bool no_sub_banner = false) {
        const float vw = 66 * s, bh2 = 22 * s;
        const float anchor_x = has_facial ? btn_expr.x : btn_cam_mode[0].x;
        btn_voice = {anchor_x - vw - 4 * s, btn_theme.y, vw, bh2};

        const float sub_h = 48 * s;
        voice_sub_bar = {vr.x + 10 * s, anim_bar.y - sub_h - 6 * s, vr.w - 20 * s, sub_h};
        voice_sub_stop = {voice_sub_bar.x + voice_sub_bar.w - 30 * s, voice_sub_bar.y + 4 * s, 24 * s, 18 * s};

        const float dw = std::clamp(vr.w * 0.41f, 276 * s, 360 * s);
        const float dx = vr.x + vr.w - dw - 8 * s;
        const float dy = btn_theme.y + btn_theme.h + 6 * s;
        const float bot = (voice_playing ? voice_sub_bar.y : anim_bar.y) - 6 * s;
        const float dh = std::max(120 * s, bot - dy);
        voice_drawer = {dx, dy, dw, dh};

        const float pad = 7 * s;
        const float r1y = dy + 6 * s;
        const float r1h = 22 * s;
        float tx = dx + pad;
        auto take_top = [&](float w) {
            Rect rr{tx, r1y, w * s, r1h};
            tx += (w + 3.f) * s;
            return rr;
        };
        voice_lang_jp   = take_top(38);
        voice_lang_en   = take_top(38);
        voice_pose_sync = take_top(66);
        voice_close     = {dx + dw - pad - 22 * s, r1y, 22 * s, r1h};
        voice_stop      = {voice_close.x - 26 * s - 3 * s, r1y, 26 * s, r1h};
        voice_vol_up    = {voice_stop.x - 20 * s - 3 * s, r1y, 20 * s, r1h};
        voice_vol_down  = {voice_vol_up.x - 20 * s - 2 * s, r1y, 20 * s, r1h};

        const float r2y = r1y + r1h + 5 * s;
        const float r2h = 21 * s;
        const float tw4 = (dw - 2 * pad - 9 * s) / 4.f;
        for (int i = 0; i < 4; ++i) {
            voice_tab[i] = {dx + pad + i * (tw4 + 3 * s), r2y, tw4, r2h};
        }

        const float banner_h = no_sub_banner ? 18 * s : 0.f;
        const float ly = r2y + r2h + 6 * s + banner_h;
        voice_list = {dx + pad, ly, dw - 2 * pad, std::max(44 * s, dy + dh - ly - 6 * s)};
        voice_row_pitch = 44 * s;
        voice_visible = std::max(1, static_cast<int>(voice_list.h / voice_row_pitch));
    }

    Rect voice_row(int j) const {
        return {voice_list.x, voice_list.y + voice_row_pitch * j, voice_list.w - 6 * s_cached, voice_row_pitch - 4 * s_cached};
    }
    float s_cached = 1.f;

    void layout_anim_bar(Rect vr, float s) {
        s_cached = s;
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

    Rect mon_row(int index) const {
        return {mon_list.x, mon_list.y + monster_pitch * index, mon_list.w, monster_pitch * 0.90f};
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
    Rect showcase_view(const Layout &l, float s) const {
        return {l.detail.x + 6 * s, l.detail.y + 6 * s, l.detail.w - 12 * s, l.detail.h - 102 * s};
    }
};

studio::ModelRequest build_driver_request(const world::DriverEntry &d, int outfit_idx,
                                          studio::WeaponStance stance) {
    studio::ModelRequest req{};
    if (d.outfits.empty()) return req;
    const auto &ov = d.outfits[std::clamp(outfit_idx, 0, static_cast<int>(d.outfits.size()) - 1)];
    req.model_path = ov.model;
    req.head_bone = d.head_bone.empty() ? "JU_head" : d.head_bone;
    req.center_bone = d.center_bone.empty() ? "JU_spB" : d.center_bone;
    const bool has_wpn = !d.wpn_r_model.empty() || !d.wpn_l_model.empty();
    const studio::WeaponStance eff = has_wpn ? stance : studio::WeaponStance::Unarmed;

    if (eff == studio::WeaponStance::Unarmed) {
        req.motion_path = ov.motion_override.empty() ? d.base_motion : ov.motion_override;
        req.clip_suffix = "idle";
        req.key = studio::make_key(req.model_path, "unarmed");
    } else if (eff == studio::WeaponStance::Sheathed) {
        req.motion_path = ov.motion_override.empty() ? d.base_motion : ov.motion_override;
        req.clip_suffix = "idle";
        if (!d.wpn_r_model.empty()) {
            req.attach_model_path = d.wpn_r_model;
            req.attach_motion_path = d.wpn_r_motion;
            req.attach_clip_suffix = "idle";
            req.attach_bone = (!d.mount_r_in.empty() && d.mount_r_in != d.mount_r_out) ? d.mount_r_in : "EX_back";
            req.attach_fallback_bone = req.center_bone;
            req.attach_sheath_fallback = true;
        }
        if (!d.wpn_l_model.empty()) {
            req.attach_l_model_path = d.wpn_l_model;
            req.attach_l_motion_path = d.wpn_l_motion;
            req.attach_l_clip_suffix = "idle";
            req.attach_l_bone = (!d.mount_l_in.empty() && d.mount_l_in != d.mount_l_out) ? d.mount_l_in : "EX_back";
            req.attach_l_fallback_bone = req.center_bone;
            req.attach_l_sheath_fallback = true;
        }
        req.key = studio::make_key(req.model_path, d.wpn_r_model + "#" + d.wpn_l_model + "#sheath");
    } else {
        req.motion_path = d.battle_motion.empty() ? d.base_motion : d.battle_motion;
        req.facial_motion_path = ov.motion_override.empty() ? d.base_motion : ov.motion_override;
        req.clip_suffix = "btidle";
        req.lock_weapon_drawn_pose = true;
        if (!d.wpn_r_model.empty()) {
            req.attach_model_path = d.wpn_r_model;
            req.attach_motion_path = d.wpn_r_motion;
            req.attach_clip_suffix = "btidle";
            req.attach_bone = d.mount_r_out.empty() ? "EX_wp_R" : d.mount_r_out;
        }
        if (!d.wpn_l_model.empty()) {
            req.attach_l_model_path = d.wpn_l_model;
            req.attach_l_motion_path = d.wpn_l_motion;
            req.attach_l_clip_suffix = "btidle";
            req.attach_l_bone = d.mount_l_out.empty() ? "EX_wp_L" : d.mount_l_out;
        }
        req.key = studio::make_key(req.model_path, d.wpn_r_model + "#" + d.wpn_l_model + "#drawn");
    }
    return req;
}

studio::ModelRequest build_blade_request(const world::BladeEntry &b, int outfit_idx,
                                         studio::WeaponStance stance) {
    studio::ModelRequest req{};
    if (b.outfits.empty()) return req;
    const auto &ov = b.outfits[std::clamp(outfit_idx, 0, static_cast<int>(b.outfits.size()) - 1)];
    req.model_path = ov.model;
    req.head_bone = b.head_bone.empty() ? "JU_head" : b.head_bone;
    req.center_bone = b.center_bone.empty() ? "JU_spB" : b.center_bone;
    const bool has_wpn = !b.wpn_r_model.empty() || !b.wpn_l_model.empty();
    const studio::WeaponStance eff = has_wpn ? stance : studio::WeaponStance::Unarmed;

    if (eff == studio::WeaponStance::Unarmed) {
        req.motion_path = ov.motion_override.empty() ? b.base_motion : ov.motion_override;
        req.clip_suffix = "idle";
        req.key = studio::make_key(req.model_path, "unarmed");
    } else if (eff == studio::WeaponStance::Sheathed) {
        req.motion_path = ov.motion_override.empty() ? b.base_motion : ov.motion_override;
        req.clip_suffix = "idle";
        if (!b.wpn_r_model.empty()) {
            req.attach_model_path = b.wpn_r_model;
            req.attach_motion_path = b.wpn_r_motion;
            req.attach_clip_suffix = "idle";
            req.attach_bone = (!b.mount_r_in.empty() && b.mount_r_in != b.mount_r_out) ? b.mount_r_in : "EX_back";
            req.attach_fallback_bone = req.center_bone;
            req.attach_sheath_fallback = true;
        }
        if (!b.wpn_l_model.empty()) {
            req.attach_l_model_path = b.wpn_l_model;
            req.attach_l_motion_path = b.wpn_l_motion;
            req.attach_l_clip_suffix = "idle";
            req.attach_l_bone = (!b.mount_l_in.empty() && b.mount_l_in != b.mount_l_out) ? b.mount_l_in : "EX_back";
            req.attach_l_fallback_bone = req.center_bone;
            req.attach_l_sheath_fallback = true;
        }
        req.key = studio::make_key(req.model_path, b.wpn_r_model + "#" + b.wpn_l_model + "#sheath");
    } else {
        req.motion_path = b.drawn_motion.empty() ? b.base_motion : b.drawn_motion;
        req.facial_motion_path = ov.motion_override.empty() ? b.base_motion : ov.motion_override;
        req.clip_suffix = "btidle";
        req.lock_weapon_drawn_pose = true;
        if (!b.wpn_r_model.empty()) {
            req.attach_model_path = b.wpn_r_model;
            req.attach_motion_path = b.wpn_r_motion;
            req.attach_clip_suffix = "btidle";
            req.attach_bone = b.mount_r_out.empty() ? "EX_wp_R" : b.mount_r_out;
        }
        if (!b.wpn_l_model.empty()) {
            req.attach_l_model_path = b.wpn_l_model;
            req.attach_l_motion_path = b.wpn_l_motion;
            req.attach_l_clip_suffix = "btidle";
            req.attach_l_bone = b.mount_l_out.empty() ? "EX_wp_L" : b.mount_l_out;
        }
        req.key = studio::make_key(req.model_path, b.wpn_r_model + "#" + b.wpn_l_model + "#drawn");
    }
    return req;
}

studio::ModelRequest build_weapon_request(const world::WeaponEntry &we) {
    studio::ModelRequest req{};
    req.hover_on_stage = true;
    if (we.is_dual && !we.model_r.empty() && !we.model_l.empty()) {
        req.model_path = we.model_r;
        req.motion_path = we.motion_r;
        req.clip_suffix = "btidle";
        req.attach_l_model_path = we.model_l;
        req.attach_l_motion_path = we.motion_l;
        req.attach_l_clip_suffix = "btidle";
        req.dual_standalone_pair = true;
        req.key = studio::make_key(we.model_r, we.model_l + "#pair");
    } else {
        const std::string &m = !we.model_r.empty() ? we.model_r : we.model_l;
        const std::string &mot = !we.model_r.empty() ? we.motion_r : we.motion_l;
        req.model_path = m;
        req.motion_path = mot;
        req.clip_suffix = "btidle";
        req.key = studio::make_key(m);
    }
    return req;
}

struct WorldPanel {
    std::mutex mu;
    Panel gathering{true};
    bool active = false, loaded = false, failed = false, located = false;
    int mode = 0;          // 0=Monsters, 1=Drops, 2=Gather, 3=Drivers, 4=Blades, 5=Weapons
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

    // Phase 3 Showcase state (mode == 3 Drivers, 4 Blades, 5 Weapons)
    int driver_scope = 0;    // 0=All, 1=Main, 2=Torna
    std::vector<size_t> visible_drivers;
    int driver_selected = 0;
    int driver_outfit = 0;
    studio::WeaponStance driver_stance = studio::WeaponStance::Drawn;

    int blade_role_filter = 0;  // 0=All, 1=ATK(2), 2=TNK(1), 3=HLR(3)
    int blade_group_filter = -1; // -1=All, 0..5=BladeGroup
    std::vector<size_t> visible_blades;
    int blade_selected = 0;
    int blade_outfit = 0;
    studio::WeaponStance blade_stance = studio::WeaponStance::Drawn;

    int weapon_browse_mode = 0;  // 0=By Weapon Type, 1=By Owner Blade (aligned with transmog)
    int weapon_kind_filter = 0;  // 0=All, 1=Exclusive, 2=Core Chip
    int weapon_type_filter = -1; // -1=All, 0..N-1 index into index.showcase.weapon_types
    int weapon_owner_filter = -1;// -1=All, 0..M-1 index into index.showcase.weapon_owners
    std::vector<size_t> visible_weapons;
    int weapon_selected = 0;

    bool pure_view = false;
    bool free_view = false;
    bool free_view_loaded = false;
    // Voice Studio state (Drivers / Blades)
    bool voice_drawer_open = false;
    bool fit_open = false, mods_added = false, editing_name = false;
    int fit_slot = 0, fit_weapon = -1, fit_focus = 0, pending = -1, letter = 0;
    std::string edit_name, fit_key, fit_notice;
    std::vector<wardrobe::ModLook> mod_looks;
    bool fit_game = true, outfit_changed = false, weapon_changed = false;
    int old_outfit = 0;
    studio::WeaponStance old_stance{};
    bool voice_pose_sync = true; // Optional Combat/Special action pose sync toggle
    voice::VoiceFilter voice_filter = voice::VoiceFilter::Featured;
    int voice_scroll = 0;
    uint16_t voice_cached_speaker = 0;
    bool voice_cached_en = false;
    std::array<std::string, 3> voice_cached_menu{};
    voice::CuratedSpeakerVoices cur_voices{};
    voice::player::PlayStatus voice_st{};
    codex::LiveProgressSnapshot live_prog{};
    codex::SidecarProgress sidecar_prog{};
    uint64_t live_prog_rev = ~0ull;
    uint64_t sidecar_rev = ~0ull;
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
    int list_first(int sel, int total, int vis) const {
        return std::clamp(sel - vis / 2, 0, std::max(0, total - vis));
    }
    bool local(const world::Entry &e) const { return map && e.map == map && e.torna == field.torna(); }

    void load_free_view_cfg() {
        if (free_view_loaded) return;
        free_view_loaded = true;
        free_view = nxrt::config_get_bool("xc2", "codex_free_view", false);
    }

    void set_free_view(bool enabled, bool notify = true) {
        load_free_view_cfg();
        if (free_view == enabled) return;
        free_view = enabled;
        const std::string val = enabled ? "true" : "false";
        std::string werr;
        if (!nxrt::config_write_keys("xc2", {{"codex_free_view", val}}, &werr)) {
            nxrt::config_set("xc2", "codex_free_view", val.c_str());
        }
        if (!free_view) {
            clamp_driver_outfit_unlocked();
            clamp_blade_outfit_unlocked();
        }
        if (loaded) {
            filter(scope);
            sync_studio_selection();
        }
        if (notify) {
            ui::push_toast(
                enabled ? tr("已开启自由鉴赏模式", "Free View enabled")
                        : tr("已开启防剧透保护", "Spoiler protection enabled"),
                enabled ? tr("全图鉴条目与外观已自由解锁", "All codex entries and outfits are now unlocked.")
                        : tr("按当前游戏进度与讨伐记录动态解锁", "Entries follow live story progress & defeat history."));
        }
    }

    void refresh_progress(bool force = false) {
        const uint64_t lrev = saves::codex_progress_rev();
        const uint64_t srev = codex_tracker::revision();
        bool changed = force;
        if (force || lrev != live_prog_rev) {
            if (fit_open) close_fit();
            live_prog = saves::codex_progress_snapshot();
            live_prog_rev = saves::codex_progress_rev();
            changed = true;
        }
        if (force || srev != sidecar_rev) {
            sidecar_prog = codex_tracker::snapshot();
            sidecar_rev = srev;
            changed = true;
        }
        if (changed && loaded) {
            if (!free_view) {
                clamp_driver_outfit_unlocked();
                clamp_blade_outfit_unlocked();
            }
            if (mode == 0 && scope == 0) {
                filter(scope);
            } else {
                sync_studio_selection();
            }
        }
    }

    codex::UnlockResult driver_unlock(const world::DriverEntry &d) const {
        return codex::evaluate_driver_unlock(d.id, d.torna, live_prog, free_view);
    }
    codex::UnlockResult driver_outfit_unlock(const world::DriverEntry &d, int oi) const {
        if (oi < 0 || oi >= static_cast<int>(d.outfits.size())) return {true, {}, {}};
        return codex::evaluate_driver_outfit_unlock(d.id, d.outfits[oi].model, live_prog, free_view);
    }
    codex::UnlockResult blade_unlock(const world::BladeEntry &b) const {
        return codex::evaluate_blade_unlock(b.id, b.group, live_prog, free_view);
    }
    codex::UnlockResult blade_outfit_unlock(const world::BladeEntry &b, int oi) const {
        if (oi < 0 || oi >= static_cast<int>(b.outfits.size())) return {true, {}, {}};
        return codex::evaluate_blade_outfit_unlock(b.id, b.outfits[oi].model, live_prog, free_view);
    }
    codex::UnlockResult weapon_unlock(const world::WeaponEntry &we) const {
        return codex::evaluate_weapon_unlock(we, index.showcase.blades, live_prog, free_view);
    }
    codex::UnlockResult monster_unlock(const world::Entry &e) const {
        return codex::evaluate_monster_unlock(e, sidecar_prog, live_prog, free_view);
    }
    uint32_t monster_kills(const world::Entry &e) const {
        return codex::effective_monster_kills(e.config, e.book, sidecar_prog, live_prog);
    }
    bool monster_seen(const world::Entry &e) const {
        return codex::effective_monster_seen(e.config, e.book, sidecar_prog, live_prog);
    }
    uint32_t monster_best_time(const world::Entry &e) const {
        return sidecar_prog.best_clear_time_for(e.config);
    }

    void clamp_driver_outfit_unlocked() {
        if (visible_drivers.empty()) return;
        const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
        if (d.outfits.empty()) { driver_outfit = 0; return; }
        driver_outfit = std::clamp(driver_outfit, 0, static_cast<int>(d.outfits.size()) - 1);
        if (!driver_outfit_unlock(d, driver_outfit).unlocked) driver_outfit = 0;
    }

    void clamp_blade_outfit_unlocked() {
        if (visible_blades.empty()) return;
        const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
        if (b.outfits.empty()) { blade_outfit = 0; return; }
        blade_outfit = std::clamp(blade_outfit, 0, static_cast<int>(b.outfits.size()) - 1);
        if (!blade_outfit_unlock(b, blade_outfit).unlocked) blade_outfit = 0;
    }

    int count_unlocked_driver_outfits(const world::DriverEntry &d) const {
        int c = 0;
        for (int i = 0; i < static_cast<int>(d.outfits.size()); ++i)
            if (driver_outfit_unlock(d, i).unlocked) ++c;
        return c;
    }

    int count_unlocked_blade_outfits(const world::BladeEntry &b) const {
        int c = 0;
        for (int i = 0; i < static_cast<int>(b.outfits.size()); ++i)
            if (blade_outfit_unlock(b, i).unlocked) ++c;
        return c;
    }

    bool step_driver_outfit(const world::DriverEntry &d, int dir) {
        const int no = static_cast<int>(d.outfits.size());
        if (no <= 1) return false;
        for (int step = 1; step <= no; ++step) {
            const int cand = (driver_outfit + dir * step + no * 4) % no;
            if (driver_outfit_unlock(d, cand).unlocked) {
                if (cand == driver_outfit) return false;
                driver_outfit = cand;
                return true;
            }
        }
        return false;
    }

    bool step_blade_outfit(const world::BladeEntry &b, int dir) {
        const int no = static_cast<int>(b.outfits.size());
        if (no <= 1) return false;
        for (int step = 1; step <= no; ++step) {
            const int cand = (blade_outfit + dir * step + no * 4) % no;
            if (blade_outfit_unlock(b, cand).unlocked) {
                if (cand == blade_outfit) return false;
                blade_outfit = cand;
                return true;
            }
        }
        return false;
    }

    bool selected_entry_unlocked() const {
        if (!loaded) return false;
        if (mode == 3) {
            if (visible_drivers.empty()) return false;
            const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
            return driver_unlock(d).unlocked;
        }
        if (mode == 4) {
            if (visible_blades.empty()) return false;
            const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
            return blade_unlock(b).unlocked;
        }
        if (mode == 5) {
            if (visible_weapons.empty()) return false;
            const auto &we = index.showcase.weapons[visible_weapons[std::clamp(weapon_selected, 0, static_cast<int>(visible_weapons.size()) - 1)]];
            return weapon_unlock(we).unlocked;
        }
        if (mode == 0) {
            if (!count()) return false;
            return monster_unlock(entry(selected)).unlocked;
        }
        return true;
    }

    void filter_drivers() {
        const uint32_t keep = !visible_drivers.empty() && driver_selected < static_cast<int>(visible_drivers.size())
                                  ? index.showcase.drivers[visible_drivers[driver_selected]].id
                                  : 0u;
        visible_drivers.clear();
        int match = 0;
        for (size_t i = 0; i < index.showcase.drivers.size(); ++i) {
            const auto &d = index.showcase.drivers[i];
            if (driver_scope == 1 && d.torna) continue;
            if (driver_scope == 2 && !d.torna) continue;
            if (d.id == keep) match = static_cast<int>(visible_drivers.size());
            visible_drivers.push_back(i);
        }
        driver_selected = visible_drivers.empty() ? 0 : std::clamp(match, 0, static_cast<int>(visible_drivers.size()) - 1);
        driver_outfit = 0;
    }

    void filter_blades() {
        const uint32_t keep = !visible_blades.empty() && blade_selected < static_cast<int>(visible_blades.size())
                                  ? index.showcase.blades[visible_blades[blade_selected]].id
                                  : 0u;
        visible_blades.clear();
        int match = 0;
        const uint8_t want_role = (blade_role_filter == 1) ? 2u : (blade_role_filter == 2) ? 1u : (blade_role_filter == 3) ? 3u : 0u;
        for (size_t i = 0; i < index.showcase.blades.size(); ++i) {
            const auto &b = index.showcase.blades[i];
            if (want_role && b.role != want_role) continue;
            if (blade_group_filter >= 0 && static_cast<int>(b.group) != blade_group_filter) continue;
            if (b.id == keep) match = static_cast<int>(visible_blades.size());
            visible_blades.push_back(i);
        }
        blade_selected = visible_blades.empty() ? 0 : std::clamp(match, 0, static_cast<int>(visible_blades.size()) - 1);
        blade_outfit = 0;
    }

    void filter_weapons() {
        const uint32_t keep_key = (!visible_weapons.empty() && weapon_selected < static_cast<int>(visible_weapons.size()))
                                      ? ((uint32_t(index.showcase.weapons[visible_weapons[weapon_selected]].wpn_type) << 16) |
                                         uint32_t(index.showcase.weapons[visible_weapons[weapon_selected]].rsc_r))
                                      : 0u;
        visible_weapons.clear();
        const world::WeaponOwnerRef *active_owner =
            (weapon_browse_mode == 1 && weapon_owner_filter >= 0 &&
             weapon_owner_filter < static_cast<int>(index.showcase.weapon_owners.size()))
                ? &index.showcase.weapon_owners[weapon_owner_filter]
                : nullptr;
        const uint8_t want_wt = (weapon_browse_mode == 0 && weapon_type_filter >= 0 &&
                                 weapon_type_filter < static_cast<int>(index.showcase.weapon_types.size()))
                                    ? index.showcase.weapon_types[weapon_type_filter].id
                                    : 0u;
        for (size_t i = 0; i < index.showcase.weapons.size(); ++i) {
            const auto &we = index.showcase.weapons[i];
            if (weapon_kind_filter == 1 && !we.is_exclusive) continue;
            if (weapon_kind_filter == 2 && we.is_exclusive) continue;
            if (active_owner) {
                if (!world::weapon_matches_owner(we, *active_owner)) continue;
            } else if (want_wt && we.wpn_type != want_wt) {
                continue;
            }
            visible_weapons.push_back(i);
        }
        if (active_owner) {
            // Pin this Blade's signature weapon first, followed by Core Chip variants (matching transmog)
            std::stable_sort(visible_weapons.begin(), visible_weapons.end(), [&](size_t a, size_t b) {
                const bool sa = world::weapon_is_owner_signature(index.showcase.weapons[a], *active_owner);
                const bool sb = world::weapon_is_owner_signature(index.showcase.weapons[b], *active_owner);
                return sa > sb;
            });
        }
        int match = 0;
        if (keep_key) {
            for (size_t vi = 0; vi < visible_weapons.size(); ++vi) {
                const auto &we = index.showcase.weapons[visible_weapons[vi]];
                const uint32_t k = (uint32_t(we.wpn_type) << 16) | uint32_t(we.rsc_r);
                if (k == keep_key) {
                    match = static_cast<int>(vi);
                    break;
                }
            }
        }
        weapon_selected = visible_weapons.empty() ? 0 : std::clamp(match, 0, static_cast<int>(visible_weapons.size()) - 1);
    }

    const world::WeaponOwnerRef *resolve_weapon_jump_owner(const world::WeaponEntry &we) const {
        if (weapon_browse_mode == 1 && weapon_owner_filter >= 0 &&
            weapon_owner_filter < static_cast<int>(index.showcase.weapon_owners.size())) {
            return &index.showcase.weapon_owners[weapon_owner_filter];
        }
        if (we.exclusive_owner_id != 0u) {
            for (const auto &o : index.showcase.weapon_owners) {
                if (o.id == we.exclusive_owner_id && o.is_driver == we.owner_is_driver) return &o;
            }
        }
        const world::WeaponOwnerRef *sole = nullptr;
        int cnt = 0;
        for (const auto &o : index.showcase.weapon_owners) {
            if (o.wpn_type == we.wpn_type) {
                sole = &o;
                if (++cnt > 1) break;
            }
        }
        return (cnt == 1) ? sole : nullptr;
    }

    void jump_to_owner_showcase(const world::WeaponOwnerRef &owner) {
        if (owner.is_driver) {
            mode = 3;
            driver_scope = 0;
            filter_drivers();
            for (size_t i = 0; i < visible_drivers.size(); ++i) {
                if (index.showcase.drivers[visible_drivers[i]].id == owner.id) {
                    driver_selected = static_cast<int>(i);
                    driver_outfit = 0;
                    break;
                }
            }
        } else {
            mode = 4;
            blade_role_filter = 0;
            blade_group_filter = -1;
            filter_blades();
            for (size_t i = 0; i < visible_blades.size(); ++i) {
                if (index.showcase.blades[visible_blades[i]].id == owner.id) {
                    blade_selected = static_cast<int>(i);
                    blade_outfit = 0;
                    break;
                }
            }
        }
        sync_studio_selection();
    }

    void rebuild_ordered_sites() {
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

    void stop_voice_playback() {
        voice::player::stop();
        studio::set_voice_lip_sync(false, 0.f, studio::VoiceMood::None);
        voice_st.playing = false;
        voice_st.lip_envelope = 0.f;
        voice_st.elapsed_sec = 0.f;
    }

    bool current_character_voice_meta(uint16_t &out_sp, std::array<std::string, 3> &out_menu,
                                      std::string &out_name, uint32_t &out_color) const {
        out_sp = 0;
        out_menu = {};
        out_name.clear();
        out_color = cyan;
        if (!loaded) return false;
        const bool en = ui::hub_english();
        if (mode == 3 && !visible_drivers.empty()) {
            const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
            if (!driver_unlock(d).unlocked || d.voice_id == 0) return false;
            out_sp = d.voice_id;
            out_name = d.name.get(en);
            out_color = d.torna ? cyan : gold;
            return true;
        }
        if (mode == 4 && !visible_blades.empty()) {
            const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
            if (!blade_unlock(b).unlocked || b.voice_id == 0) return false;
            out_sp = b.voice_id;
            out_menu = b.menu_voices;
            out_name = b.name.get(en);
            out_color = element_color(b.element);
            return true;
        }
        return false;
    }

    const voice::VoiceDatabase &active_voice_db(bool en) const {
        if (en) {
            return (voice::ui_language() == voice::VoiceUILang::En)
                       ? voice::database()
                       : voice::database_for_lang("en");
        }
        return (voice::ui_language() == voice::VoiceUILang::Zh)
                   ? voice::database()
                   : voice::database_for_lang("zh_hans");
    }

    void sync_voice_for_current() {
        uint16_t sp = 0;
        std::array<std::string, 3> mvs{};
        std::string nm;
        uint32_t col = cyan;
        const bool en = ui::hub_english();
        const bool ok = active && current_character_voice_meta(sp, mvs, nm, col);
        if (!ok || sp == 0) {
            if (voice_st.playing || voice_cached_speaker != 0) stop_voice_playback();
            voice_drawer_open = false;
            voice_cached_speaker = 0;
            voice_cached_en = en;
            voice_cached_menu = {};
            cur_voices = {};
            voice_scroll = 0;
            return;
        }
        const bool speaker_changed = (sp != voice_cached_speaker || mvs != voice_cached_menu);
        const bool lang_changed = (en != voice_cached_en);
        if (speaker_changed || lang_changed) {
            if (speaker_changed && voice_st.playing && voice_st.speaker_id != sp) {
                stop_voice_playback();
            }
            voice_cached_speaker = sp;
            voice_cached_en = en;
            voice_cached_menu = mvs;
            if (speaker_changed) voice_scroll = 0;
            const auto &db = active_voice_db(en);
            cur_voices = voice::curate_speaker_voices(sp, db.cues(), mvs, [](const std::string &) { return true; });
            if (cur_voices.empty() && voice::player::has_any_pack()) {
                // Graceful audio-only fallback when no voice_subtitles/*.json pack is installed.
                cur_voices = voice::build_pack_only_voices(sp, mvs, en, [](const std::string &ev) {
                    return voice::player::has_event(ev);
                });
            }
            if (cur_voices.empty()) {
                voice_drawer_open = false;
            }
            // Live-switch the active floating subtitle bar text & speaker name without interrupting audio!
            if (lang_changed && voice_st.playing && voice_st.speaker_id == sp) {
                std::string new_sub;
                if (const auto *cue = db.find_cue(voice_st.event_name.c_str(), 0)) {
                    new_sub = !cue->text_full.empty() ? cue->text_full : cue->text_compact;
                } else {
                    for (const auto &ln : cur_voices.all) {
                        if (ln.event_name == voice_st.event_name) {
                            new_sub = ln.text;
                            break;
                        }
                    }
                }
                voice::player::update_display_text(nm, new_sub);
                voice_st = voice::player::status();
            }
        }
    }

    bool voice_available_for_current() const {
        return (mode == 3 || mode == 4) && voice_cached_speaker != 0 && !cur_voices.empty() && selected_entry_unlocked();
    }

    void play_voice_line(const voice::CuratedVoiceLine &line) {
        uint16_t sp = 0;
        std::array<std::string, 3> mvs{};
        std::string nm;
        uint32_t col = cyan;
        if (!current_character_voice_meta(sp, mvs, nm, col)) return;

        voice::player::ensure_indexed();
        voice::player::PlayRequest req{};
        req.event_name    = line.event_name;
        req.speaker_id    = sp;
        req.speaker_name  = nm;
        req.speaker_color = col;
        req.subtitle      = line.text;
        req.duration_hint = line.duration_sec;
        req.mood          = line.mood;
        voice::player::play(req);
        voice_st = voice::player::status();
        studio::set_voice_lip_sync(voice_st.playing, voice_st.lip_envelope, to_studio_mood(voice_st.mood));

        // Optional combat/special pose sync toggle (only triggers if user enabled it & clip category exists).
        if (voice_pose_sync && line.pose_hint != voice::VoicePoseHint::None) {
            studio::AnimCategory target_cat = studio::AnimCategory::BattleIdle;
            switch (line.pose_hint) {
            case voice::VoicePoseHint::Special:    target_cat = studio::AnimCategory::Special; break;
            case voice::VoicePoseHint::Art:        target_cat = studio::AnimCategory::Art; break;
            case voice::VoicePoseHint::Hit:        target_cat = studio::AnimCategory::Hit; break;
            case voice::VoicePoseHint::BattleIdle:
            default:                               target_cat = studio::AnimCategory::BattleIdle; break;
            }
            const auto st_now = studio::status();
            if (st_now.has_model && (st_now.avail_cats & (1u << static_cast<uint8_t>(target_cat))) != 0) {
                studio::select_anim_category(target_cat);
                studio::set_anim_playing(true);
            }
        }
    }

    const auto& fit_blade() const { return index.showcase.blades[visible_blades[blade_selected]]; }
    const auto& fit_driver() const { return index.showcase.drivers[visible_drivers[driver_selected]]; }
    const auto& fit_looks() const { return mode == 3 ? fit_driver().outfits : fit_blade().outfits; }
    int fit_index() const { return mode == 3 ? driver_outfit : blade_outfit; }
    bool weapon_capable() const {
        return mode == 4 && fit_blade().wpn_type &&
               fitting::slot_for(fit_blade().id) < fitting::wt::kBladeSlotCount;
    }
    std::string row_key(wardrobe::Kind kind, uint32_t id) const {
        const int i = wardrobe::find_character(kind, id);
        if (i >= 0) return wardrobe::kCharacters[i].key;
        for (const auto& m : mod_looks) if (m.kind == kind && m.id == id) return m.key;
        return {};
    }
    void add_mod_looks() {
        if (mods_added || !loaded || !wardrobe::published_looks(mod_looks)) return;
        mods_added = true;
        for (const auto& m : mod_looks) {
            const auto path = "/model/" + m.model + ".wimdo";
            if (!nxrt::services::mounted_romfs_file(path, nullptr) && !nav::archive_file_exists(path)) continue;
            auto append = [&](auto& rows) {
                for (auto& row : rows) if (row.id == m.id)
                    row.outfits.push_back({m.model, {}, {m.zh, m.en}, false, false, m.value});
            };
            if (m.kind == wardrobe::Kind::Driver) append(index.showcase.drivers);
            else append(index.showcase.blades);
        }
    }

    fitting::Options fit_options(bool natural = false) const {
        fitting::Options options;
        for (auto& ch : wardrobe::kCharacters) options[ch.key].insert("game");
        for (auto& m : mod_looks) options[m.key].insert("game");
        auto add = [&](wardrobe::Kind kind, const auto& row, bool unlocked) {
            const auto key = row_key(kind, row.id);
            if (key.empty() || !unlocked) return;
            for (const auto& o : row.outfits) {
                auto v = fitting::value(o);
                if (v.empty() || (o.is_default && wardrobe::find_character(kind, row.id) < 0)) continue;
                bool ok = kind == wardrobe::Kind::Driver
                    ? codex::evaluate_driver_outfit_unlock(row.id, o.model, live_prog, !natural && free_view).unlocked
                    : codex::evaluate_blade_outfit_unlock(row.id, o.model, live_prog, !natural && free_view).unlocked;
                if (ok) options[key].insert(v);
            }
        };
        for (auto& d : index.showcase.drivers)
            add(wardrobe::Kind::Driver, d, codex::evaluate_driver_unlock(d.id, d.torna, live_prog, !natural && free_view).unlocked);
        for (auto& b : index.showcase.blades)
            add(wardrobe::Kind::Blade, b, codex::evaluate_blade_unlock(b.id, b.group, live_prog, !natural && free_view).unlocked);
        return options;
    }
    int find_weapon(fitting::wt::TransmogSlot slot) const {
        for (size_t i = 0; i < index.showcase.weapons.size(); ++i) {
            const auto& we = index.showcase.weapons[i];
            if (we.rsc_r == slot.r && we.rsc_l == slot.l && weapon_unlock(we).unlocked) return int(i);
        }
        return -1;
    }
    bool valid_team(const codex::TeamLook& look) const {
        return fitting::validate(look, fit_options(), [&](uint32_t id, auto slot) {
            const auto& sc = index.showcase;
            if (!sc.weapon_users.contains(id)) return false;
            // A default assigned by F1's "lock unique" is safe even for an unseen Blade.
            auto def = sc.default_weapons.find(id);
            if (def != sc.default_weapons.end() && def->second == fitting::wt::pack_slot(slot)) return true;
            if (find_weapon(slot) < 0) return false;
            for (const auto& b : sc.blades)
                if (fitting::wt::canonical_blade_id(b.id) == id) return blade_unlock(b).unlocked;
            return free_view || live_prog.owns_blade(id);
        });
    }
    codex::TeamLook capture_team() const {
        codex::TeamLook look;
        look["name"] = "";
        for (auto key : {fitting::clothes_on, fitting::weapon_on})
            look[key] = nxrt::config_get_bool("xc2", key, false) ? "true" : "false";
        look[fitting::weapons] = fitting::encode(fitting::decode(nxrt::config_get_str("xc2", fitting::weapons, "")));
        for (const auto& [key, _] : fit_options())
            look[key] = nxrt::config_get_str("xc2", key.c_str(), "game");
        return look;
    }
    bool save_book(const codex::LookBook& book) {
        auto unlocks = sidecar_prog.wardrobe_unlocks;
        for (const auto& [key, values] : fit_options(true)) for (const auto& v : values) {
            const auto id = key + "=" + v;
            if (v != "game" && std::find(unlocks.begin(), unlocks.end(), id) == unlocks.end())
                unlocks.push_back(id);
        }
        if (!codex_tracker::save_wardrobe(book, unlocks)) {
            fit_notice = tr("进度文件写入失败", "Progress save failed");
            return false;
        }
        sidecar_prog.wardrobe_presets = book;
        sidecar_prog.wardrobe_unlocks = std::move(unlocks);
        return true;
    }
    void preview_team(const codex::TeamLook& look, bool from_slot = false) {
        const auto v = !fit_key.empty() && look.at(fitting::clothes_on) == "true" ? look.at(fit_key) : "game";
        int i = fitting::find_pick(fit_looks(), v);
        bool available = i >= 0 && (mode == 3 ? driver_outfit_unlock(fit_driver(), i) : blade_outfit_unlock(fit_blade(), i)).unlocked;
        fit_game = !available || v == "game";
        (mode == 3 ? driver_outfit : blade_outfit) = available ? i : 0;
        fit_weapon = -1;
        outfit_changed = from_slot && available && !fit_key.empty();
        weapon_changed = from_slot && weapon_capable();
        if (weapon_capable() && look.at(fitting::weapon_on) == "true") {
            const auto slot = fitting::decode(look.at(fitting::weapons))[fitting::slot_for(fit_blade().id)];
            if (slot.r || slot.l) {
                fit_weapon = find_weapon(slot);
                if (fit_weapon < 0) { available = false; weapon_changed = false; }
                else blade_stance = studio::WeaponStance::Drawn;
            }
        }
        if (!available) fit_notice = tr("部分外观不可预览，显示基础造型", "Unavailable look · base preview");
        sync_studio_selection();
    }

    void close_fit() {
        dragging = fit_open = editing_name = false;
        pending = -1;
        (mode == 3 ? driver_outfit : blade_outfit) = old_outfit;
        (mode == 3 ? driver_stance : blade_stance) = old_stance;
        sync_studio_selection();
    }
    void open_fit() {
        add_mod_looks();
        voice_drawer_open = dragging = panning = false;
        stop_voice_playback();
        fit_open = true;
        fit_focus = 0;
        pending = -1;
        fit_notice.clear();
        old_outfit = fit_index();
        old_stance = mode == 3 ? driver_stance : blade_stance;
        fit_key = mode == 3 ? row_key(wardrobe::Kind::Driver, fit_driver().id)
                            : row_key(wardrobe::Kind::Blade, fit_blade().id);
        preview_team(capture_team());
        save_book(sidecar_prog.wardrobe_presets);
    }
    void step_fit(int dir) {
        const auto& looks = fit_looks();
        const int n = int(looks.size()) + 1;
        int pos = fit_game ? 0 : fit_index() + 1;
        const auto options = fit_options();
        for (int k = 0; k < n; ++k) {
            pos = (pos + dir + n) % n;
            if (pos && (fit_key.empty() || !options.at(fit_key).contains(fitting::value(looks[pos - 1])))) continue;
            outfit_changed = !fit_key.empty();
            fit_game = pos == 0;
            (mode == 3 ? driver_outfit : blade_outfit) = std::max(0, pos - 1);
            break;
        }
    }
    void step_weapon(int dir) {
        if (!weapon_capable()) return;
        int n = int(index.showcase.weapons.size()) + 1;
        for (int k = 0; k < n; ++k) {
            fit_weapon = (fit_weapon + 1 + dir + n) % n - 1;
            if (fit_weapon < 0) break;
            const auto& we = index.showcase.weapons[fit_weapon];
            if (we.wpn_type == fit_blade().wpn_type && weapon_unlock(we).unlocked) break;
        }
        blade_stance = studio::WeaponStance::Drawn;
        weapon_changed = true;
    }
    void write_fit(bool team) {
        const auto& saved = sidecar_prog.wardrobe_presets[fit_slot];
        std::vector<std::pair<std::string, std::string>> changes;
        if (team) {
            if (!valid_team(saved)) {
                fit_notice = tr("方案有锁定或缺失项，未应用", "Locked or missing items · unchanged");
                return;
            }
            for (auto& kv : saved) if (kv.first != "name") changes.emplace_back(kv);
        } else {
            if (outfit_changed && !fit_key.empty()) {
                const std::string v = fit_game ? "game" : fitting::value(fit_looks()[fit_index()]);
                if (!fit_options().at(fit_key).contains(v)) return;
                changes.emplace_back(fit_key, v);
                if (!fit_game) changes.emplace_back(fitting::clothes_on, "true");
            }
            if (weapon_changed && weapon_capable()) {
                auto slots = fitting::decode(nxrt::config_get_str("xc2", fitting::weapons, ""));
                auto& slot = slots[fitting::slot_for(fit_blade().id)];
                slot = {};
                if (fit_weapon >= 0) {
                    const auto& we = index.showcase.weapons[fit_weapon];
                    if (!weapon_unlock(we).unlocked) return;
                    slot = {we.rsc_r, we.rsc_l};
                    changes.emplace_back(fitting::weapon_on, "true");
                }
                changes.emplace_back(fitting::weapons, fitting::encode(slots));
            }
        }
        if (changes.empty()) { fit_notice = tr("没有可应用的外观", "No applicable changes"); return; }
        std::string err;
        if (!nxrt::config_write_keys("xc2", changes, &err)) {
            fit_notice = tr("配置写入失败", "Could not write settings");
            return;
        }
        weapon_transmog::sync_config(true);
        fit_notice = tr("已写入 F1 · 场景允许时刷新", "Saved to F1 · reload when safe");
        preview_team(capture_team());
    }

    static constexpr const char* letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    Rect fit_button(const WorldLayout& w, int id) const {
        if (id <= 1) return w.fit_cell(id + 1);
        if (id <= 3) return w.fit_cell(3, id - 2, 2);
        if (id == 4) return w.fit_cell(4);
        if (id <= 6) return w.fit_cell(6, id - 5, 2);
        return w.fit_cell(7, id - 7, 3);
    }
    void fit_action(int id, int dir) {
        fit_notice.clear();
        if (pending != id) pending = -1;
        auto book = sidecar_prog.wardrobe_presets;
        auto& slot = book[fit_slot];
        if (id >= 5 && id != 7 && slot.empty()) {
            fit_notice = tr("空槽位 · 请先保存", "Empty slot · save first");
            return;
        }
        if ((id == 2 || id == 6 || id == 9 || (id == 7 && !slot.empty())) && pending != id) {
            pending = id;
            fit_notice = id == 2 ? tr("再次确认 · 自动开启所需总开关", "Confirm · enables needed F1 switches")
                                  : tr("再次点击确认 · 返回取消", "Press again to confirm · Back cancels");
            return;
        }
        pending = -1;
        if (id == 0 || id == 1) {
            if (id == 0) step_fit(dir); else step_weapon(dir);
            sync_studio_selection();
        } else if (id == 2 || id == 6) write_fit(id == 6);
        else if (id == 3) preview_team(capture_team());
        else if (id == 4) fit_slot = (fit_slot + dir + int(book.size())) % int(book.size());
        else if (id == 5) {
            if (valid_team(slot)) {
                fit_notice = tr("仅预览此角色 · 未应用", "Character preview only");
                preview_team(slot, true);
            } else fit_notice = tr("方案有锁定或缺失项", "Locked or missing items");
        } else if (id == 8) {
            edit_name.clear();
            editing_name = true;
            letter = 0;
        } else {
            if (id == 7) {
                auto now = capture_team();
                if (!mods_added || !valid_team(now)) {
                    fit_notice = tr("F1 有锁定或不可用项，未保存", "Locked or missing F1 items · not saved");
                    return;
                }
                if (slot.contains("name")) now["name"] = slot.at("name");
                slot = std::move(now);
            } else slot.clear();
            if (save_book(book)) fit_notice = id == 7 ? tr("已保存全队 F1 配置", "F1 team saved") : tr("方案已删除", "Deleted");
        }
    }
    bool fit_input(const Event& e, const WorldLayout& w) {
        auto hit = [&](Rect a) {
            return e.mouse_click && e.mouse_in_safe && e.mouse_x >= a.x && e.mouse_x < a.x + a.w &&
                   e.mouse_y >= a.y && e.mouse_y < a.y + a.h;
        };
        if (e.cancel || e.action_y || hit(w.fitting_btn) || hit(w.fit_cell(0))) {
            if (editing_name) editing_name = false;
            else if (pending >= 0) { pending = -1; fit_notice.clear(); }
            else close_fit();
            return true;
        }
        if (editing_name) {
            letter = (letter + 42 + e.right - e.left + 6 * (e.down - e.up)) % 42;
            for (int i = 0; i < 42; ++i) {
                if (!(e.confirm && i == letter) && !hit(w.fit_cell(2 + i / 6, i % 6, 6))) continue;
                letter = i;
                if (i < 36) { if (edit_name.size() < 16) edit_name += letters[i]; }
                else if (i == 36) { if (!edit_name.empty()) edit_name.pop_back(); }
                else if (i == 37) edit_name.clear();
                else if (i < 41) { if (edit_name.size() < 16) edit_name += " -_"[i - 38]; }
                else {
                    auto book = sidecar_prog.wardrobe_presets;
                    book[fit_slot]["name"] = edit_name;
                    if (save_book(book)) fit_notice = tr("已更名", "Renamed");
                    editing_name = false;
                }
                break;
            }
            return false;
        }
        if (e.up || e.down) {
            fit_focus = (fit_focus + 10 + e.down - e.up) % 10;
            pending = -1;
            fit_notice.clear();
        }
        for (int i = 0; i < 10; ++i) {
            Rect a = fit_button(w, i);
            const bool step = i == 0 || i == 1 || i == 4;
            const bool click = hit(a);
            if (!click && !(fit_focus == i && (e.confirm || (step && (e.left || e.right))))) continue;
            if (fit_focus != i) pending = -1;
            fit_focus = i;
            fit_action(i, (click ? e.mouse_x < a.x + a.w * .5f : e.left) ? -1 : 1);
            return false;
        }
        // Keep orbit/zoom available outside the drawer without changing the selected character.
        const bool outside = e.mouse_in_safe && e.mouse_x < w.fitting_box.x;
        if (outside && e.mouse_click) { dragging = true; drag_x = e.mouse_x; drag_y = e.mouse_y; }
        if (!e.mouse_down) dragging = false;
        if (e.stick_rx || e.stick_ry) studio::orbit(-e.stick_rx * e.dt_sec * 2.f, e.stick_ry * e.dt_sec * 2.f);
        if (e.zoom_in != e.zoom_out) studio::zoom((e.zoom_in ? 1.f : -1.f) * e.dt_sec * 5.f);
        if (outside && e.mouse_wheel_y) studio::zoom(e.mouse_wheel_y > 0 ? 1.f : -1.f);
        if (dragging) {
            studio::orbit((e.mouse_x - drag_x) * -.0085f, (e.mouse_y - drag_y) * .01f);
            drag_x = e.mouse_x; drag_y = e.mouse_y;
        }
        return false;
    }

    void sync_studio_selection() {
        sync_voice_for_current();
        if (!active || mode == 1 || mode == 2) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        if (mode == 3) {
            if (!loaded || visible_drivers.empty()) {
                pure_view = false;
                studio::set_active(false);
                return;
            }
            const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
            if (!driver_unlock(d).unlocked) {
                pure_view = false;
                studio::set_active(false);
                return;
            }
            clamp_driver_outfit_unlocked();
            auto req = build_driver_request(d, driver_outfit, driver_stance);
            if (req.model_path.empty()) { studio::set_active(false); return; }
            studio::set_active(true);
            studio::request_model(req);
            return;
        }
        if (mode == 4) {
            if (!loaded || visible_blades.empty()) {
                pure_view = false;
                studio::set_active(false);
                return;
            }
            const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
            if (!blade_unlock(b).unlocked) {
                pure_view = false;
                studio::set_active(false);
                return;
            }
            clamp_blade_outfit_unlocked();
            auto req = build_blade_request(b, blade_outfit, blade_stance);
            if (fit_open && fit_weapon >= 0 && weapon_unlock(index.showcase.weapons[fit_weapon]).unlocked) {
                auto dressed = b;
                const auto& we = index.showcase.weapons[fit_weapon];
                if (we.rsc_r) { dressed.wpn_r_model = we.model_r; dressed.wpn_r_motion = we.motion_r; }
                if (we.rsc_l) { dressed.wpn_l_model = we.model_l; dressed.wpn_l_motion = we.motion_l; }
                req = build_blade_request(dressed, blade_outfit, blade_stance);
            }
            if (req.model_path.empty()) { studio::set_active(false); return; }
            studio::set_active(true);
            studio::request_model(req);
            return;
        }
        if (mode == 5) {
            if (!loaded || visible_weapons.empty()) {
                pure_view = false;
                studio::set_active(false);
                return;
            }
            const auto &we = index.showcase.weapons[visible_weapons[std::clamp(weapon_selected, 0, static_cast<int>(visible_weapons.size()) - 1)]];
            if (!weapon_unlock(we).unlocked) {
                pure_view = false;
                studio::set_active(false);
                return;
            }
            auto req = build_weapon_request(we);
            if (req.model_path.empty()) { studio::set_active(false); return; }
            studio::set_active(true);
            studio::request_model(req);
            return;
        }
        if (!loaded || !count()) {
            pure_view = false;
            studio::set_active(false);
            return;
        }
        const auto &e = entry(selected);
        if (!monster_unlock(e).unlocked || e.model.empty()) {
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
        if (!scope) {
            if (!local(e)) return false;
            return !e.story || free_view || monster_unlock(e).unlocked;
        }
        return e.torna == (scope == 2);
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

    void opened(bool value) {
        std::lock_guard guard(mu);
        if (fit_open) close_fit();
        active = value;
        dragging = false;
        panning = false;
        pure_view = false;
        if (mode == 2)
            gathering.opened(false);
        mode = 0;
        detail_tab = 0;
        load_free_view_cfg();
        refresh_progress(true);
        field = {};
        map = 0;
        located = false;
        tracking.clear();
        visible.clear();
        visible_drops.clear();
        visible_sources.clear();
        filter(0);
        if (!value) {
            stop_voice_playback();
            voice_drawer_open = false;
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
        if ((mode == 3 || mode == 4) && voice_cached_speaker != 0 && ui::hub_english() != voice_cached_en) {
            sync_voice_for_current();
        }
        voice::player::tick();
        voice_st = voice::player::status();
        studio::set_voice_lip_sync(voice_st.playing, voice_st.lip_envelope, to_studio_mood(voice_st.mood));
        studio::tick(dt_sec);
        studio::pump_portraits();
        refresh_progress(false);
        if (field.token != live.token) {
            field = live;
            map = live.map();
            located = false;
            visible.clear();
            filter(0);
        }
        if (job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                index = job.get();
                loaded = !index.entries.empty();
                size_t uniq = 0, norm = 0;
                for (const auto &e : index.entries) (e.isUnique ? uniq : norm)++;
                NXLOG_I("guide",
                        "world codex: %zu unique, %zu normal, %zu drops, %zu drivers, %zu blades, %zu weapons",
                        uniq, norm, index.drops.size(), index.showcase.drivers.size(),
                        index.showcase.blades.size(), index.showcase.weapons.size());
            } catch (const std::exception &e) {
                NXLOG_W("guide", "codex read failed: %s", e.what());
            }
            failed = !loaded;
            filter_drivers();
            filter_blades();
            filter_weapons();
            filter(scope);
        }
        if (mode == 2) {
            gathering.tick(dt_sec);
            return;
        }
        if (mode == 3) {
            const int total = static_cast<int>(visible_drivers.size());
            const int base = list_first(driver_selected, total, 8);
            for (int j = base; j < std::min(total, base + 12); ++j) {
                const auto &d = index.showcase.drivers[visible_drivers[j]];
                if (d.outfits.empty() || !driver_unlock(d).unlocked) continue;
                studio::ModelRequest preq{};
                preq.model_path = d.outfits[0].model;
                preq.motion_path = d.base_motion;
                preq.clip_suffix = "idle";
                preq.head_bone = d.head_bone;
                preq.center_bone = d.center_bone;
                preq.key = studio::make_key(preq.model_path);
                studio::queue_portrait_bake(preq);
            }
            return;
        }
        if (mode == 4) {
            const int total = static_cast<int>(visible_blades.size());
            const int base = list_first(blade_selected, total, 8);
            for (int j = base; j < std::min(total, base + 12); ++j) {
                const auto &b = index.showcase.blades[visible_blades[j]];
                if (b.outfits.empty() || !blade_unlock(b).unlocked) continue;
                studio::ModelRequest preq{};
                preq.model_path = b.outfits[0].model;
                preq.motion_path = b.base_motion;
                preq.clip_suffix = "idle";
                preq.head_bone = b.head_bone;
                preq.center_bone = b.center_bone;
                preq.key = studio::make_key(preq.model_path);
                studio::queue_portrait_bake(preq);
            }
            return;
        }
        if (mode == 5) {
            const int total = static_cast<int>(visible_weapons.size());
            const int base = list_first(weapon_selected, total, 8);
            for (int j = base; j < std::min(total, base + 12); ++j) {
                const auto &we = index.showcase.weapons[visible_weapons[j]];
                if (!weapon_unlock(we).unlocked) continue;
                auto preq = build_weapon_request(we);
                if (!preq.model_path.empty()) studio::queue_portrait_bake(preq);
            }
            return;
        }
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

        const bool studio_visible =
            ((mode == 3 && loaded && !visible_drivers.empty()) ||
             (mode == 4 && loaded && !visible_blades.empty()) ||
             (mode == 5 && loaded && !visible_weapons.empty()) ||
             (mode == 0 && loaded && count() > 0)) &&
            selected_entry_unlocked();
        if (!studio_visible) pure_view = false;

        if (fit_open) {
            w.layout_view_controls(w.showcase_view(l, s), s);
            return fit_input(e, w);
        }
        if (pure_view && e.cancel) {
            pure_view = false;
            return true;
        }
        if (voice_drawer_open && e.cancel) {
            voice_drawer_open = false;
            return true;
        }

        if (!pure_view) {
            if (e.action_l) {
                switch_mode((mode + 1) % 6);
                return false;
            }
            if (mode != 2 && clicked(w.free_view_btn)) {
                set_free_view(!free_view);
                return false;
            }
            if (clicked(w.monsters))  { switch_mode(0); return false; }
            if (clicked(w.drops))     { switch_mode(1); return false; }
            if (clicked(w.gathering)) { switch_mode(2); return false; }
            if (clicked(w.drivers))   { switch_mode(3); return false; }
            if (clicked(w.blades))    { switch_mode(4); return false; }
            if (clicked(w.weapons))   { switch_mode(5); return false; }
        }

        if (mode == 2) {
            if (saves::codex_field().token != field.token) return false;
            return gathering.input(e, w.body, s);
        }

        // Shared 3D viewport camera + .mot animation controls (Monsters / Drivers / Blades / Weapons).
        const Rect active_view = pure_view
                                     ? Rect{r.x + 2 * s, r.y + 2 * s, r.w - 4 * s, r.h - 4 * s}
                                     : ((mode >= 3) ? w.showcase_view(l, s) : w.view);
        w.layout_view_controls(active_view, s);
        const bool has_facial_now = studio::status().has_facial;
        w.layout_voice_overlay(active_view, s, has_facial_now, voice_st.playing, cur_voices.subtitle_pack_missing);
        const bool voice_avail = voice_available_for_current();
        if (studio_visible) {
            if (active_view.h > 10.f) {
                studio::set_viewport_aspect(active_view.w / active_view.h);
            }
            if (!pure_view && (mode == 3 || mode == 4) && (e.action_y || clicked(w.fitting_btn))) {
                open_fit();
                return false;
            }
            if (e.toggle_pure_view || clicked(w.btn_pure)) {
                pure_view = !pure_view;
                if (pure_view) voice_drawer_open = false;
                dragging = false;
                panning = false;
                return false;
            }
            if (voice_avail && (e.toggle_voice_drawer || ((mode == 3 || mode == 4) && !pure_view && e.action_x) ||
                                clicked(w.btn_voice))) {
                voice_drawer_open = !voice_drawer_open;
                if (voice_drawer_open) {
                    voice::player::ensure_indexed();
                    voice_st = voice::player::status();
                }
                dragging = false;
                panning = false;
                return false;
            }
            if (voice_st.playing && clicked(w.voice_sub_stop)) {
                stop_voice_playback();
                return false;
            }
            if (voice_drawer_open && voice_avail) {
                if (clicked(w.voice_close)) {
                    voice_drawer_open = false;
                    return false;
                }
                if (clicked(w.voice_stop)) {
                    stop_voice_playback();
                    return false;
                }
                if (clicked(w.voice_pose_sync)) {
                    voice_pose_sync = !voice_pose_sync;
                    return false;
                }
                auto switch_voice_lang = [&](voice::player::AudioLang target_lang) {
                    voice::player::ensure_indexed();
                    const auto prev_st = voice::player::status();
                    voice::player::set_audio_lang(target_lang);
                    voice_st = voice::player::status();
                    // If currently speaking and lang actually switched, seamlessly replay the same line in the new voice!
                    if (prev_st.playing && voice_st.audio_lang == target_lang && prev_st.audio_lang != target_lang) {
                        for (const auto &ln : cur_voices.all) {
                            if (ln.event_name == prev_st.event_name) {
                                play_voice_line(ln);
                                break;
                            }
                        }
                    }
                };
                if (clicked(w.voice_lang_jp)) {
                    switch_voice_lang(voice::player::AudioLang::Jp);
                    return false;
                }
                if (clicked(w.voice_lang_en)) {
                    switch_voice_lang(voice::player::AudioLang::En);
                    return false;
                }
                if (clicked(w.voice_vol_down)) {
                    voice::player::set_volume(voice::player::volume() - 0.15f);
                    voice_st = voice::player::status();
                    return false;
                }
                if (clicked(w.voice_vol_up)) {
                    voice::player::set_volume(voice::player::volume() + 0.15f);
                    voice_st = voice::player::status();
                    return false;
                }
                for (int fi = 0; fi < 4; ++fi) {
                    if (clicked(w.voice_tab[fi])) {
                        voice_filter = static_cast<voice::VoiceFilter>(fi);
                        voice_scroll = 0;
                        return false;
                    }
                }
                const auto &vlist = cur_voices.indices_for(voice_filter);
                const int vmax = std::max(0, static_cast<int>(vlist.size()) - w.voice_visible);
                voice_scroll = std::clamp(voice_scroll, 0, vmax);
                if (std::fabs(e.mouse_wheel_y) > 0.001f && in_rect(w.voice_drawer)) {
                    const int step = (e.mouse_wheel_y < 0.f) ? 2 : -2;
                    voice_scroll = std::clamp(voice_scroll + step, 0, vmax);
                    return false;
                }
                if (e.mouse_click && in_rect(w.voice_list)) {
                    for (int j = 0; j < w.voice_visible && voice_scroll + j < static_cast<int>(vlist.size()); ++j) {
                        if (in_rect(w.voice_row(j))) {
                            play_voice_line(cur_voices.all[vlist[static_cast<size_t>(voice_scroll + j)]]);
                            return false;
                        }
                    }
                    return false;
                }
                if (e.mouse_click && in_rect(w.voice_drawer)) {
                    return false;
                }
            }
            if (clicked(w.btn_full))  { studio::set_camera_preset(studio::CameraPreset::Full); return false; }
            if (clicked(w.btn_head))  { studio::set_camera_preset(studio::CameraPreset::Head); return false; }
            if (clicked(w.btn_reset) || e.reset_view) { studio::reset_camera(); return false; }
            for (int mi = 0; mi < 3; ++mi) {
                if (clicked(w.btn_cam_mode[mi])) {
                    studio::set_camera_mode(static_cast<studio::CameraMode>(mi));
                    return false;
                }
            }
            if (clicked(w.btn_root_lock)) {
                studio::toggle_root_lock();
                return false;
            }
            if (clicked(w.btn_theme)) {
                studio::cycle_studio_theme(1);
                return false;
            }
            if (std::fabs(e.mouse_wheel_y) > 0.001f && in_rect(w.btn_theme)) {
                studio::cycle_studio_theme(e.mouse_wheel_y < 0.f ? 1 : -1);
                return false;
            }
            const bool has_facial = studio::status().has_facial;
            if (has_facial) {
                if (clicked(w.btn_expr)) {
                    studio::cycle_expression_mode(1);
                    return false;
                }
                if (e.mouse_pan_click && in_rect(w.btn_expr)) {
                    studio::set_expression_mode(studio::ExpressionMode::Auto);
                    return false;
                }
                if (std::fabs(e.mouse_wheel_y) > 0.001f && in_rect(w.btn_expr)) {
                    studio::cycle_expression_mode(e.mouse_wheel_y < 0.f ? 1 : -1);
                    return false;
                }
            }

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
                                     in_rect(w.btn_reset) || in_rect(w.btn_pure) ||
                                     in_rect(w.btn_cam_mode[0]) || in_rect(w.btn_cam_mode[1]) ||
                                     in_rect(w.btn_cam_mode[2]) || in_rect(w.btn_root_lock) ||
                                     in_rect(w.btn_theme) || (has_facial && in_rect(w.btn_expr)) ||
                                     (voice_avail && in_rect(w.btn_voice)) ||
                                     (voice_drawer_open && voice_avail && in_rect(w.voice_drawer)) ||
                                     (voice_st.playing && in_rect(w.voice_sub_bar));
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
            if (e.mouse_pan_click && in_rect(active_view) && !on_controls) {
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
                if ((mode == 3 || mode == 4) && (e.up || e.down)) {
                    auto &st_ref = (mode == 3) ? driver_stance : blade_stance;
                    st_ref = static_cast<studio::WeaponStance>((static_cast<int>(st_ref) + (e.down ? 1 : 2)) % 3);
                    sync_studio_selection();
                }
                return false;
            }
        } else {
            dragging = false;
            panning = false;
        }

        const int list_wheel = (e.mouse_wheel_y < 0) - (e.mouse_wheel_y > 0);
        const bool in_detail_col = e.mouse_in_safe && e.mouse_x >= l.detail.x;

        // Mode 3: Drivers Showcase (Main + Torna, Outfits, 3 Weapon Stances)
        if (mode == 3) {
            if (!loaded) return false;
            for (int i = 0; i < 3; ++i) {
                if (clicked(w.roster[i])) {
                    if (driver_scope != i) {
                        driver_scope = i;
                        filter_drivers();
                        sync_studio_selection();
                    }
                    return false;
                }
            }
            if (visible_drivers.empty()) return false;
            const int n = static_cast<int>(visible_drivers.size());
            int next_d = std::clamp(driver_selected + int(e.down) - int(e.up) + (in_detail_col ? 0 : list_wheel), 0, n - 1);
            const int base = list_first(driver_selected, n, w.monster_visible);
            for (int j = 0; j < w.monster_visible && base + j < n; ++j)
                if (clicked(w.monster_row(j))) next_d = base + j;
            if (next_d != driver_selected) {
                driver_selected = next_d;
                driver_outfit = 0;
                sync_studio_selection();
                return false;
            }
            const auto &cur = index.showcase.drivers[visible_drivers[driver_selected]];
            if (!driver_unlock(cur).unlocked) {
                if (clicked(w.locked_free_btn) || e.confirm) {
                    set_free_view(true);
                }
                return false;
            }
            for (int si = 0; si < 3; ++si) {
                if (clicked(w.stance_btns[si])) {
                    const auto next_st = static_cast<studio::WeaponStance>(si);
                    if (next_st != driver_stance) {
                        driver_stance = next_st;
                        sync_studio_selection();
                    }
                    return false;
                }
            }
            const int unlocked_no = count_unlocked_driver_outfits(cur);
            if (unlocked_no > 1 && (clicked(w.outfit_prev) || clicked(w.outfit_next) || clicked(w.outfit_box) || e.left || e.right)) {
                const int dir = (clicked(w.outfit_prev) || e.left) ? -1 : 1;
                if (step_driver_outfit(cur, dir)) sync_studio_selection();
                return false;
            }
            if (e.confirm || (unlocked_no <= 1 && (e.left || e.right))) {
                const int dir = e.left ? 2 : 1;
                driver_stance = static_cast<studio::WeaponStance>((static_cast<int>(driver_stance) + dir) % 3);
                sync_studio_selection();
            }
            return false;
        }

        // Mode 4: Full Blades Showcase (65 Blades, 6 Groups, Role Filter, Outfits, 3 Weapon Stances)
        if (mode == 4) {
            if (!loaded) return false;
            for (int i = 0; i < 4; ++i) {
                if (clicked(w.role_btns[i])) {
                    if (blade_role_filter != i) {
                        blade_role_filter = i;
                        filter_blades();
                        sync_studio_selection();
                    }
                    return false;
                }
            }
            if (clicked(w.cat_prev) || clicked(w.cat_next) || clicked(w.cat_box)) {
                const int dir = clicked(w.cat_prev) ? -1 : 1;
                blade_group_filter = ((blade_group_filter + 1 + dir + 7) % 7) - 1;
                filter_blades();
                sync_studio_selection();
                return false;
            }
            if (visible_blades.empty()) return false;
            const int n = static_cast<int>(visible_blades.size());
            int next_b = std::clamp(blade_selected + int(e.down) - int(e.up) + (in_detail_col ? 0 : list_wheel), 0, n - 1);
            const int base = list_first(blade_selected, n, w.monster_visible);
            for (int j = 0; j < w.monster_visible && base + j < n; ++j)
                if (clicked(w.monster_row(j))) next_b = base + j;
            if (next_b != blade_selected) {
                blade_selected = next_b;
                blade_outfit = 0;
                sync_studio_selection();
                return false;
            }
            const auto &cur = index.showcase.blades[visible_blades[blade_selected]];
            if (!blade_unlock(cur).unlocked) {
                if (clicked(w.locked_free_btn) || e.confirm) {
                    set_free_view(true);
                }
                return false;
            }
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
            const int unlocked_no = count_unlocked_blade_outfits(cur);
            if (unlocked_no > 1 && (clicked(w.outfit_prev) || clicked(w.outfit_next) || clicked(w.outfit_box) || e.left || e.right)) {
                const int dir = (clicked(w.outfit_prev) || e.left) ? -1 : 1;
                if (step_blade_outfit(cur, dir)) sync_studio_selection();
                return false;
            }
            if (e.confirm || (unlocked_no <= 1 && (e.left || e.right))) {
                const int dir = e.left ? 2 : 1;
                blade_stance = static_cast<studio::WeaponStance>((static_cast<int>(blade_stance) + dir) % 3);
                sync_studio_selection();
            }
            return false;
        }

        // Mode 5: Full Weapons Showcase (2B Dual-View: By Weapon Type / By Owner Blade + Signature/Chip filters)
        if (mode == 5) {
            if (!loaded) return false;
            if (clicked(w.role_btns[0])) {
                if (weapon_browse_mode != 0) {
                    weapon_browse_mode = 0;
                    filter_weapons();
                    sync_studio_selection();
                }
                return false;
            }
            if (clicked(w.role_btns[1])) {
                if (weapon_browse_mode != 1) {
                    weapon_browse_mode = 1;
                    if (weapon_owner_filter < 0 && !index.showcase.weapon_owners.empty())
                        weapon_owner_filter = 0;
                    filter_weapons();
                    sync_studio_selection();
                }
                return false;
            }
            if (clicked(w.role_btns[2])) {
                weapon_kind_filter = (weapon_kind_filter == 1) ? 0 : 1;
                filter_weapons();
                sync_studio_selection();
                return false;
            }
            if (clicked(w.role_btns[3])) {
                weapon_kind_filter = (weapon_kind_filter == 2) ? 0 : 2;
                filter_weapons();
                sync_studio_selection();
                return false;
            }

            const bool on_cat_row = in_rect(w.cat_prev) || in_rect(w.cat_box) || in_rect(w.cat_next);
            const int cat_wheel = (on_cat_row && std::fabs(e.mouse_wheel_y) > 0.001f)
                                      ? ((e.mouse_wheel_y < 0.f) ? 1 : -1)
                                      : 0;
            const int cat_dir = clicked(w.cat_prev) ? -1
                              : (clicked(w.cat_next) || clicked(w.cat_box)) ? 1
                              : cat_wheel;
            if (cat_dir != 0) {
                if (weapon_browse_mode == 0) {
                    const int nwt = static_cast<int>(index.showcase.weapon_types.size());
                    if (nwt > 0) {
                        weapon_type_filter = ((weapon_type_filter + 1 + cat_dir + (nwt + 1)) % (nwt + 1)) - 1;
                        filter_weapons();
                        sync_studio_selection();
                    }
                } else {
                    const int now = static_cast<int>(index.showcase.weapon_owners.size());
                    if (now > 0) {
                        weapon_owner_filter = ((weapon_owner_filter + 1 + cat_dir + (now + 1)) % (now + 1)) - 1;
                        filter_weapons();
                        sync_studio_selection();
                    }
                }
                return false;
            }
            if (visible_weapons.empty()) return false;
            const auto &cur = index.showcase.weapons[visible_weapons[weapon_selected]];
            const bool cur_w_unlocked = weapon_unlock(cur).unlocked;
            const Rect jump_owner_btn{l.detail.x + l.detail.w - 178 * s, w.stance_btns[0].y, 168 * s, 28 * s};
            if (cur_w_unlocked) {
                if (const auto *jowner = resolve_weapon_jump_owner(cur); jowner && clicked(jump_owner_btn)) {
                    jump_to_owner_showcase(*jowner);
                    return false;
                }
            } else if (clicked(w.locked_free_btn) || e.confirm) {
                set_free_view(true);
                return false;
            }
            const int n = static_cast<int>(visible_weapons.size());
            int next_w = std::clamp(weapon_selected + int(e.down) - int(e.up) + (in_detail_col ? 0 : list_wheel), 0, n - 1);
            const int base = list_first(weapon_selected, n, w.monster_visible);
            for (int j = 0; j < w.monster_visible && base + j < n; ++j)
                if (clicked(w.monster_row(j))) next_w = base + j;
            if (next_w != weapon_selected) {
                weapon_selected = next_w;
                sync_studio_selection();
                return false;
            }
            if (cur_w_unlocked && (e.left || e.right)) {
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
        w.layout_voice_overlay(vr, s, st.has_facial, voice_st.playing, cur_voices.subtitle_pack_missing);
        const bool voice_avail = voice_available_for_current();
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
        const float row2_left_x = voice_avail ? w.btn_voice.x : (st.has_facial ? w.btn_expr.x : w.btn_cam_mode[0].x);
        const bool can_fit = !pure_view && (mode == 3 || mode == 4);
        const float right_ctrl_x = std::min(can_fit ? w.fitting_btn.x : w.btn_full.x, row2_left_x);
        const float title_maxw = std::max(120 * s, right_ctrl_x - vr.x - 24 * s);
        c.text_outlined(vr.x + 14 * s, vr.y + 8 * s, 12.5f * s, cyan, 0x040B14E0u, header_top.c_str());
        label(c, vr.x + 14 * s, vr.y + 24 * s, pure_view ? 22 : 19, gold, header_title, title_maxw);

        auto mini_pill = [&](Rect a, const std::string &str, bool focus, bool enabled = true) {
            pill(c, a, focus, alpha * (enabled ? 0.94f : 0.42f));
            const float pad = std::max(4 * s, (a.w - width(c, 11.5f * s, str)) / 2);
            label(c, a.x + pad, a.y + (a.h - 13.5f * s) / 2, 11.5f,
                  !enabled ? dim : (focus ? gold : cyan), str, a.w - 2 * pad + 1);
        };
        if (can_fit) mini_pill(w.fitting_btn, tr("试衣 Del/Y", "Fit Del/Y"), fit_open);
        mini_pill(w.btn_full,  tr("全身", "Full"),  st.camera_mode == studio::CameraMode::Studio && st.preset == studio::CameraPreset::Full);
        mini_pill(w.btn_head,  tr("特写", "Head"),  st.camera_mode == studio::CameraMode::Studio && st.preset == studio::CameraPreset::Head);
        mini_pill(w.btn_reset, tr("复位", "Reset"), false);
        mini_pill(w.btn_pure,  pure_view ? tr("退出 H", "Exit H") : tr("纯享 H", "Pure H"), pure_view);

        // Row 2: Voice Studio (Drivers/Blades) + Micro-Expression (characters only) + Camera Mode + Follow/Root-Lock + Theme
        if (voice_avail) {
            const char *vlbl = voice_st.playing ? tr("语音·播", "Playing")
                             : voice_drawer_open ? tr("语音·开", "Voice*")
                                                 : tr("语音 V", "Voice V");
            mini_pill(w.btn_voice, vlbl, voice_drawer_open || voice_st.playing);
        }
        if (st.has_facial) {
            const char *expr_lbl =
                (st.expression_mode == studio::ExpressionMode::Smile)    ? tr("神态·微笑", "Smile")
              : (st.expression_mode == studio::ExpressionMode::Fierce)   ? tr("神态·凌厉", "Fierce")
              : (st.expression_mode == studio::ExpressionMode::Shout)    ? tr("神态·呐喊", "Shout")
              : (st.expression_mode == studio::ExpressionMode::Wince)    ? tr("神态·皱眉", "Wince")
              : (st.expression_mode == studio::ExpressionMode::Surprise) ? tr("神态·惊讶", "Surpr")
              : (st.expression_mode == studio::ExpressionMode::Closed)   ? tr("神态·闭目", "Closed")
              : (st.expression_mode == studio::ExpressionMode::Neutral)  ? tr("神态·原貌", "Base")
                                                                         : tr("神态·自动", "Auto");
            mini_pill(w.btn_expr, expr_lbl, st.expression_mode != studio::ExpressionMode::Auto);
        }
        mini_pill(w.btn_cam_mode[0], tr("审视", "Std"), st.camera_mode == studio::CameraMode::Studio);
        mini_pill(w.btn_cam_mode[1], tr("对峙", "Vs"),  st.camera_mode == studio::CameraMode::Confront);
        mini_pill(w.btn_cam_mode[2], tr("同调", "Res"), st.camera_mode == studio::CameraMode::Resonance);
        mini_pill(w.btn_root_lock,
                  st.root_lock ? tr("锁根", "Lock") : tr("跟拍", "Track"),
                  st.root_lock && st.can_root_lock,
                  st.can_root_lock);
        const char *theme_lbl =
            (st.theme == studio::StudioTheme::Resonance) ? tr("同调星渊", "Abyss")
          : (st.theme == studio::StudioTheme::CloudSea)  ? tr("云海自然", "Clouds")
          : (st.theme == studio::StudioTheme::Obsidian)  ? tr("黑曜灯箱", "Obsid")
                                                         : tr("以太光环", "Aether");
        mini_pill(w.btn_theme, theme_lbl, st.theme != studio::StudioTheme::Obsidian);

        // Subtle camera control hint floating above bottom capsule (or above subtitle bar when speaking) in Pure-View
        if (pure_view) {
            const char *hint = tr(
                "左键/右摇杆: 旋转   ·   右/中键/左摇杆: 平移   ·   滚轮/ZL·ZR: 缩放   ·   双击/R/RS: 复位   ·   [V] 语音   ·   [H/B] 退出纯享",
                "LMB/R-Stick: Orbit  ·  RMB/MMB/L-Stick: Pan  ·  Wheel/ZL·ZR: Zoom  ·  DblClick/R/RS: Reset  ·  [V] Voice  ·  [H/B] Exit");
            const float hy = (voice_st.playing ? w.voice_sub_bar.y : w.anim_bar.y) - 22 * s;
            pill(c, {vr.x + 10 * s, hy, vr.w - 20 * s, 19 * s}, false, alpha * 0.72f);
            label(c, vr.x + 18 * s, hy + 3 * s, 11, dim, hint, vr.w - 36 * s);
        }

        if (fit_open && can_fit) {
            const bool en = ui::hub_english();
            const auto& box = w.fitting_box;
            nxrt::gfx::SdfDrawParams bg{};
            bg.mode = nxrt::gfx::SdfMode::ChamferBox;
            bg.x = box.x; bg.y = box.y; bg.w = box.w; bg.h = box.h;
            bg.bevel_px = 8 * s; bg.border_px = s; bg.alpha = alpha;
            bg.fill_rgba0 = 0x102535F8u; bg.fill_rgba1 = 0x07121BF8u; bg.border_rgba = 0x63CDE899u;
            c.emit_sdf(bg);
            auto line = [&](int n, const std::string& text, uint32_t col) {
                auto a = w.fit_cell(n);
                label(c, a.x + 4*s, a.y + (a.h - 14*s)/2, 12, col, text, a.w - 8*s);
            };
            line(0, std::string(tr("试衣间   /   已记录 ", "FITTING ROOM   /   Logged ")) +
                    std::to_string(sidecar_prog.wardrobe_unlocks.size()) + tr(" 套", " looks"), gold);
            label(c, box.x + box.w - 22*s, box.y + box.h/20 - 8*s, 14, cyan, "×", 20*s);
            if (editing_name) {
                line(1, edit_name + "_", white);
                const char* symbols[] = {"‹", "CLR", "␣", "-", "_", "OK"};
                for (int i = 0; i < 42; ++i)
                    mini_pill(w.fit_cell(2+i/6, i%6, 6), i < 36 ? std::string(1, letters[i]) : symbols[i-36], i == letter);
                line(9, tr("最多 16 字符 · 返回取消", "16 characters · Back cancels"), dim);
            } else {
                const auto& slot = sidecar_prog.wardrobe_presets[fit_slot];
                const auto& o = fit_looks()[fit_index()];
                std::string outfit = fit_key.empty() ? tr("仅供鉴赏", "Gallery only") :
                    fit_game ? tr("跟随游戏 · 基础模型", "Game · base preview") : o.name.get(en);
                std::string weapon = !weapon_capable() ? tr("无武器选项", "No weapon options") :
                    fit_weapon < 0 ? tr("原武器", "Original weapon") : index.showcase.weapons[fit_weapon].name.get(en);
                std::string title = std::to_string(fit_slot + 1) + "/8   ";
                if (slot.empty()) title += tr("空槽位", "Empty");
                else if (slot.contains("name") && !slot.at("name").empty()) title += slot.at("name");
                else title += tr("全队方案", "Team preset");
                std::string buttons[] = {"‹  " + outfit + "  ›", "‹  " + weapon + "  ›",
                    tr("应用到 F1", "Apply to F1"), tr("重读 F1", "Reload F1"), "‹  " + title + "  ›",
                    tr("试穿方案", "Preview"), tr("全队应用", "Apply team"),
                    slot.empty() ? tr("保存 F1", "Save F1") : tr("覆盖快照", "Overwrite"),
                    tr("更名", "Rename"), tr("删除", "Delete")};
                for (int i = 0; i < 10; ++i) {
                    bool enabled = !(i == 0 && fit_key.empty()) && !(i == 1 && !weapon_capable()) &&
                                   !(slot.empty() && i >= 5 && i != 7);
                    mini_pill(fit_button(w, i), pending == i ? tr("确认？", "Confirm?") : buttons[i], fit_focus == i, enabled);
                }
                if (slot.empty()) line(5, tr("保存 F1 当前全队配置与开关", "Save current F1 team and switches"), dim);
                else {
                    auto on = [&](const char* key) { return slot.contains(key) && slot.at(key) == "true"; };
                    line(5, std::string(on(fitting::clothes_on) ? tr("衣柜开", "Outfits on") : tr("衣柜关", "Outfits off")) +
                        "    ·    " + (on(fitting::weapon_on) ? tr("武器幻化开", "Weapons on") : tr("武器幻化关", "Weapons off")), cyan);
                }
                line(8, fit_notice.empty() ? tr("试穿不写入 · 先应用再保存", "Preview only · apply before saving") : fit_notice, gold);
                line(9, tr("↑↓ 选择   ←→ 切换   A 确认   B 返回", "↑↓ Select   ←→ Cycle   A OK   B Back"), dim);
            }
        }

        // Collapsible translucent Voice Studio Drawer (right side of 3D viewport)
        if (voice_drawer_open && voice_avail) {
            const bool en = ui::hub_english();
            nxrt::gfx::SdfDrawParams dp{};
            dp.mode = nxrt::gfx::SdfMode::ChamferBox;
            dp.x = w.voice_drawer.x; dp.y = w.voice_drawer.y;
            dp.w = w.voice_drawer.w; dp.h = w.voice_drawer.h;
            dp.bevel_px = 8 * s;
            dp.border_px = 1.0f * s;
            dp.alpha = alpha * 0.94f;
            dp.fill_rgba0 = 0x0A1A28E8u;
            dp.fill_rgba1 = 0x06111CEEu;
            dp.border_rgba = 0x5EA8C488u;
            c.emit_sdf(dp);

            const bool jp_on = (voice_st.audio_lang == voice::player::AudioLang::Jp);
            const bool jp_ok = !voice_st.indexed || voice_st.jp_available;
            const bool en_ok = !voice_st.indexed || voice_st.en_available;
            mini_pill(w.voice_lang_jp, tr("日配", "JP"), jp_on && jp_ok, jp_ok);
            mini_pill(w.voice_lang_en, tr("英配", "EN"), !jp_on && en_ok, en_ok);
            mini_pill(w.voice_pose_sync,
                      voice_pose_sync ? tr("联动动作", "Pose On") : tr("保持姿态", "Pose Off"),
                      voice_pose_sync);
            mini_pill(w.voice_vol_down, "-", false, voice_st.volume > 0.05f);
            mini_pill(w.voice_vol_up,   "+", false, voice_st.volume < 0.99f);
            mini_pill(w.voice_stop,     "■", voice_st.playing, voice_st.playing);
            mini_pill(w.voice_close,    "×", false);

            static constexpr const char *kTabCN[4] = {"精选", "日常", "战斗", "全部"};
            static constexpr const char *kTabEN[4] = {"Best", "Daily", "Btl", "All"};
            for (int fi = 0; fi < 4; ++fi) {
                const auto f = static_cast<voice::VoiceFilter>(fi);
                const size_t cnt = cur_voices.indices_for(f).size();
                std::string tlbl = std::string(en ? kTabEN[fi] : kTabCN[fi]);
                if (fi == static_cast<int>(voice_filter)) {
                    tlbl += " " + std::to_string(cnt);
                }
                mini_pill(w.voice_tab[fi], tlbl, fi == static_cast<int>(voice_filter), cnt > 0);
            }

            if (cur_voices.subtitle_pack_missing) {
                const float by = w.voice_tab[0].y + w.voice_tab[0].h + 4 * s;
                label(c, w.voice_list.x + 2 * s, by, 10.f, dim,
                      tr("未检测到字幕包 · 纯语音试听（启动器可导入字幕）",
                         "No subtitle pack · Audio-only (import via Launcher)"),
                      w.voice_list.w - 4 * s);
            }

            const auto &vlist = cur_voices.indices_for(voice_filter);
            const int total_v = static_cast<int>(vlist.size());
            const int vbase = std::clamp(voice_scroll, 0, std::max(0, total_v - w.voice_visible));
            if (total_v == 0) {
                label(c, w.voice_list.x + 8 * s, w.voice_list.y + 14 * s, 12, dim,
                      tr("当前分类暂无台词。", "No lines in this category."), w.voice_list.w - 16 * s);
            } else {
                for (int j = 0; j < w.voice_visible && vbase + j < total_v; ++j) {
                    const auto &ln = cur_voices.all[vlist[static_cast<size_t>(vbase + j)]];
                    const bool is_play = voice_st.playing && voice_st.event_name == ln.event_name;
                    const Rect rr = w.voice_row(j);

                    nxrt::gfx::SdfDrawParams rp{};
                    rp.mode = nxrt::gfx::SdfMode::ChamferBox;
                    rp.x = rr.x; rp.y = rr.y; rp.w = rr.w; rp.h = rr.h;
                    rp.bevel_px = 5 * s;
                    rp.border_px = is_play ? 1.2f * s : 0.8f * s;
                    rp.alpha = alpha * 0.92f;
                    rp.fill_rgba0 = is_play ? 0x1E455CEEu : 0x0F2435D4u;
                    rp.fill_rgba1 = is_play ? 0x133044F0u : 0x0A1A28DCu;
                    rp.border_rgba = is_play ? gold : (ln.is_official_menu ? 0xF5D27A66u : 0x45738C55u);
                    c.emit_sdf(rp);

                    // Top micro header: tag badge + duration + playing equalizer pulse
                    const char *tag_s = voice::kk_tag_label(ln.kk, ln.is_official_menu, en);
                    const uint32_t tag_col = ln.is_official_menu ? gold
                                           : (ln.primary_group == voice::VoiceFilter::Combat ? 0xFF9682FFu : cyan);
                    label(c, rr.x + 7 * s, rr.y + 3 * s, 10.f, tag_col, tag_s, rr.w * 0.55f);

                    char dur_buf[32]{};
                    if (ln.duration_sec > 0.05f) {
                        std::snprintf(dur_buf, sizeof dur_buf, "%s%.1fs", is_play ? "▶ " : "", ln.duration_sec);
                    } else {
                        std::snprintf(dur_buf, sizeof dur_buf, "%s", is_play ? "▶" : "");
                    }
                    const float dw_txt = width(c, 10.f * s, dur_buf);
                    label(c, rr.x + rr.w - dw_txt - 8 * s, rr.y + 3 * s, 10.f, is_play ? gold : dim, dur_buf, dw_txt + 4 * s);

                    // 2-line wrapped dialogue text
                    auto [l1, l2] = wrap_two_lines(c, 11.0f, ln.text, rr.w - 14 * s);
                    c.text(rr.x + 7 * s, rr.y + 15.f * s, 11.0f * s, is_play ? gold : white, l1.c_str());
                    if (!l2.empty()) {
                        c.text(rr.x + 7 * s, rr.y + 26.5f * s, 11.0f * s, is_play ? 0xFBE5A6FFu : 0xC6DCEEFFu, l2.c_str());
                    }
                }
                // Slim scrollbar indicator on right edge of voice list
                auto fill_bar = [&](float x0, float y0, float w0, float h0, uint32_t col, float rad = 1.f) {
                    if (w0 <= 0.5f || h0 <= 0.5f) return;
                    nxrt::gfx::SdfDrawParams bp{};
                    bp.mode = nxrt::gfx::SdfMode::ChamferBox;
                    bp.x = x0; bp.y = y0; bp.w = w0; bp.h = h0;
                    bp.bevel_px = rad * s;
                    bp.border_px = 0.f;
                    bp.alpha = alpha;
                    bp.fill_rgba0 = col;
                    bp.fill_rgba1 = col;
                    bp.border_rgba = 0u;
                    c.emit_sdf(bp);
                };
                if (total_v > w.voice_visible) {
                    const float sx = w.voice_list.x + w.voice_list.w - 3.5f * s;
                    const float sh = w.voice_list.h;
                    const float frac = static_cast<float>(w.voice_visible) / static_cast<float>(total_v);
                    const float thumb_h = std::max(20 * s, sh * frac);
                    const float pos_frac = static_cast<float>(vbase) / static_cast<float>(std::max(1, total_v - w.voice_visible));
                    const float thumb_y = w.voice_list.y + (sh - thumb_h) * pos_frac;
                    fill_bar(sx, w.voice_list.y, 2.5f * s, sh, 0x26445866u);
                    fill_bar(sx, thumb_y, 2.5f * s, thumb_h, 0x70DEEDBBu);
                }
            }
        }

        // Cinematic floating subtitle bar (persists even when drawer is collapsed or in [H] Pure View)
        if (voice_st.playing) {
            const Rect sb = w.voice_sub_bar;
            const uint32_t acc = voice_st.speaker_color ? voice_st.speaker_color : cyan;
            nxrt::gfx::SdfDrawParams sp{};
            sp.mode = nxrt::gfx::SdfMode::ChamferBox;
            sp.x = sb.x; sp.y = sb.y; sp.w = sb.w; sp.h = sb.h;
            sp.bevel_px = 7 * s;
            sp.border_px = 1.0f * s;
            sp.alpha = alpha * 0.94f;
            sp.fill_rgba0 = 0x091624ECu;
            sp.fill_rgba1 = 0x050E18F2u;
            sp.border_rgba = (acc & 0xFFFFFF00u) | 0x88u;
            c.emit_sdf(sp);

            auto fill_bar = [&](float x0, float y0, float w0, float h0, uint32_t col, float rad = 1.f) {
                if (w0 <= 0.5f || h0 <= 0.5f) return;
                nxrt::gfx::SdfDrawParams bp{};
                bp.mode = nxrt::gfx::SdfMode::ChamferBox;
                bp.x = x0; bp.y = y0; bp.w = w0; bp.h = h0;
                bp.bevel_px = rad * s;
                bp.border_px = 0.f;
                bp.alpha = alpha;
                bp.fill_rgba0 = col;
                bp.fill_rgba1 = col;
                bp.border_rgba = 0u;
                c.emit_sdf(bp);
            };

            // Left speaker accent stripe
            fill_bar(sb.x + 5 * s, sb.y + 6 * s, 3.5f * s, sb.h - 14 * s, acc, 1.5f);

            // Header: speaker name + [JP/EN] + live RMS equalizer bars + timer + stop button
            const char *albl = (voice_st.audio_lang == voice::player::AudioLang::En) ? "[EN]" : "[JP]";
            const std::string hdr = voice_st.speaker_name + "  " + albl;
            const float hdr_x = sb.x + 15 * s;
            c.text_outlined(hdr_x, sb.y + 4 * s, 11.5f * s, acc, 0x040B14E0u, hdr.c_str());

            // 3 animated equalizer bars driven by live lip_envelope
            const float eq_x = hdr_x + width(c, 11.5f * s, hdr) + 10 * s;
            const float env = std::clamp(voice_st.lip_envelope, 0.f, 1.f);
            const float eq_base_y = sb.y + 16 * s;
            const float bars[3] = {
                std::max(2.5f, (3.f + 10.f * env * 0.85f)) * s,
                std::max(2.5f, (3.f + 11.f * env)) * s,
                std::max(2.5f, (3.f + 9.f * env * 0.72f)) * s,
            };
            for (int bi = 0; bi < 3; ++bi) {
                const float bx = eq_x + bi * 4.5f * s;
                fill_bar(bx, eq_base_y - bars[bi], 2.6f * s, bars[bi], gold);
            }

            char tbuf[48]{};
            std::snprintf(tbuf, sizeof tbuf, "%.1f / %.1fs  ·  %d%%",
                          voice_st.elapsed_sec, voice_st.duration_sec,
                          static_cast<int>(voice_st.volume * 100.f + 0.5f));
            const float tw_t = width(c, 10.5f * s, tbuf);
            label(c, w.voice_sub_stop.x - tw_t - 8 * s, sb.y + 5.5f * s, 10.5f, dim, tbuf, tw_t + 4 * s);
            mini_pill(w.voice_sub_stop, "■", true);

            // Subtitle text (up to 2 crisp wrapped lines)
            const float sub_maxw = sb.w - 28 * s;
            std::string sub_disp = voice_st.subtitle;
            if (cur_voices.subtitle_pack_missing) {
                sub_disp += tr("  ·  未检测到字幕包（可于启动器导入 voice_subtitles/）",
                               "  ·  No subtitle pack (import voice_subtitles/ for text)");
            }
            auto [sl1, sl2] = wrap_two_lines(c, 12.8f, sub_disp, sub_maxw);
            if (sl2.empty()) {
                c.text_outlined(hdr_x, sb.y + 22 * s, 13.f * s, white, 0x040B14E0u, sl1.c_str());
            } else {
                c.text_outlined(hdr_x, sb.y + 18.5f * s, 11.5f * s, white, 0x040B14E0u, sl1.c_str());
                c.text_outlined(hdr_x, sb.y + 31.5f * s, 11.5f * s, 0xD8ECF8FFu, 0x040B14E0u, sl2.c_str());
            }

            // Thin bottom playback progress bar
            const float prog = (voice_st.duration_sec > 0.05f)
                                   ? std::clamp(voice_st.elapsed_sec / voice_st.duration_sec, 0.f, 1.f)
                                   : 0.f;
            const float px0 = sb.x + 8 * s;
            const float pw = sb.w - 16 * s;
            const float py0 = sb.y + sb.h - 4.5f * s;
            fill_bar(px0, py0, pw, 2.2f * s, 0x26445866u);
            if (prog > 0.002f) {
                fill_bar(px0, py0, pw * prog, 2.2f * s, gold);
            }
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
        const char *const *cat_lbls = (mode == 3 || mode == 4) ? (en ? kBladeCatEN : kBladeCatCN)
                                                               : (en ? kMonCatEN : kMonCatCN);
        for (int ci = 0; ci < 5; ++ci) {
            const bool avail = has_clips && ((st.avail_cats & (1u << ci)) != 0);
            const bool is_cur = avail && (st.active_cat == ci);
            mini_pill(w.anim_cat[ci], cat_lbls[ci], is_cur, avail);
        }
    }

    void draw_portrait_badge(const Canvas &c, Rect cell, studio::PortraitTex tex, float s, float alpha,
                             bool is_unique = false) const {
        nxrt::gfx::SdfDrawParams p{};
        p.x = cell.x; p.y = cell.y; p.w = cell.w; p.h = cell.h;
        p.bevel_px = 6 * s;
        p.border_px = s;
        p.alpha = alpha;
        if (tex.handle) {
            p.mode = nxrt::gfx::SdfMode::ChamferTex;
            p.fill_rgba0 = 0xFFFFFFFFu;
            p.fill_rgba1 = 0xFFFFFFFFu;
            p.border_rgba = is_unique ? 0xF5D27ACCu : 0x70DEEDAAu;
            p.u0 = tex.u0; p.v0 = tex.v0; p.u1 = tex.u1; p.v1 = tex.v1;
            c.emit_sdf(p, tex.handle);
        } else {
            p.mode = nxrt::gfx::SdfMode::ChamferBox;
            p.fill_rgba0 = 0x1D3B47E0u;
            p.fill_rgba1 = 0x0C1D28E0u;
            p.border_rgba = is_unique ? 0xF5D27A88u : 0x47749377u;
            c.emit_sdf(p);
        }
    }

    void draw_locked_badge(const Canvas &c, Rect cell, float s, float alpha) const {
        nxrt::gfx::SdfDrawParams p{};
        p.mode = nxrt::gfx::SdfMode::ChamferBox;
        p.x = cell.x; p.y = cell.y; p.w = cell.w; p.h = cell.h;
        p.bevel_px = 6 * s;
        p.border_px = 1.1f * s;
        p.alpha = alpha;
        p.fill_rgba0 = 0x182534E8u;
        p.fill_rgba1 = 0x0B131DEEu;
        p.border_rgba = 0x627D98AAu;
        c.emit_sdf(p);
        // Inner subtle shield/lock accent bar + crisp "?"
        nxrt::gfx::SdfDrawParams inr{};
        inr.mode = nxrt::gfx::SdfMode::RoundBox;
        inr.x = cell.x + cell.w * 0.24f;
        inr.y = cell.y + cell.h * 0.20f;
        inr.w = cell.w * 0.52f;
        inr.h = cell.h * 0.60f;
        inr.radius_px = 5 * s;
        inr.border_px = 1.0f * s;
        inr.alpha = alpha * 0.85f;
        inr.fill_rgba0 = 0x0F1C2AE0u;
        inr.fill_rgba1 = 0x0A121CE0u;
        inr.border_rgba = 0x94A3B888u;
        c.emit_sdf(inr);
        const float fsz = std::max(12.f, cell.h * 0.44f / s);
        const float tw = width(c, fsz * s, "?");
        label(c, cell.x + (cell.w - tw) * 0.5f, cell.y + (cell.h - (fsz + 2.f) * s) * 0.5f,
              fsz, 0xA8C0D6FFu, "?", cell.w);
    }

    void draw_locked_detail(const Canvas &c, const Layout &l, const WorldLayout &w, float s, float alpha,
                            const codex::UnlockResult &ur, const std::string &kind_label) const {
        const bool en = ui::hub_english();
        flat_panel(c, l.detail, alpha);
        const float cx = l.detail.x + l.detail.w * 0.5f;
        const float cy = l.detail.y + l.detail.h * 0.5f;

        // Centered shield emblem
        const float em_sz = 72 * s;
        draw_locked_badge(c, {cx - em_sz * 0.5f, cy - 118 * s, em_sz, em_sz}, s, alpha);

        const std::string heading = std::string(tr("防剧透锁定  ·  ", "Spoiler Lock  ·  ")) + kind_label;
        const float hw = width(c, 22 * s, heading);
        label(c, cx - std::min(hw, l.detail.w - 48 * s) * 0.5f, cy - 34 * s, 22, gold, heading, l.detail.w - 48 * s);

        const std::string reason = ur.reason(en).empty()
                                       ? std::string(tr("推进游戏进度后自动解锁", "Unlocks automatically as you progress"))
                                       : ur.reason(en);
        const float rw = width(c, 16 * s, reason);
        label(c, cx - std::min(rw, l.detail.w - 56 * s) * 0.5f, cy + 4 * s, 16, white, reason, l.detail.w - 56 * s);

        std::string prog_line;
        if (live_prog.valid) {
            if (live_prog.is_torna) {
                prog_line = tr("当前存档进度：黄金之国伊拉", "Current progress: Torna DLC");
            } else {
                prog_line = std::string(tr("当前存档进度：本篇 第 ", "Current progress: Main Story Ch. ")) +
                            std::to_string(live_prog.chapter) + tr(" 章", "");
                if (live_prog.ng_plus) prog_line += " · NG+";
            }
            if (!live_prog.in_game) prog_line += tr("（读自本地存档）", " (from local save)");
        } else {
            prog_line = tr("尚未检测到本地存档（默认按第 1 章进度防剧透）",
                           "No local save detected (defaulting to Chapter 1 spoiler lock)");
        }
        const float pw = width(c, 13 * s, prog_line);
        label(c, cx - std::min(pw, l.detail.w - 56 * s) * 0.5f, cy + 30 * s, 13, dim, prog_line, l.detail.w - 56 * s);

        pill(c, w.locked_free_btn, true, alpha, gold);
        const std::string blbl = tr("开启自由鉴赏（全解锁） ›", "Enable Free View (Unlock All) ›");
        const float bw = width(c, 14 * s, blbl);
        label(c, w.locked_free_btn.x + std::max(10 * s, (w.locked_free_btn.w - bw) * 0.5f),
              w.locked_free_btn.y + (w.locked_free_btn.h - 17 * s) * 0.5f,
              14, gold, blbl, w.locked_free_btn.w - 20 * s);
    }

    void draw_free_view_toggle(const Canvas &c, const WorldLayout &w, float s, float alpha) const {
        const uint32_t acc = free_view ? gold : cyan;
        pill(c, w.free_view_btn, free_view, alpha, acc);
        const std::string lbl = free_view ? tr("自由鉴赏 · 全解锁", "Free View · All")
                                          : tr("防剧透 · 按进度", "Spoiler Lock");
        const float fsz = 12.5f;
        const float tw = width(c, fsz * s, lbl);
        label(c, w.free_view_btn.x + std::max(8 * s, (w.free_view_btn.w - tw) * 0.5f),
              w.free_view_btn.y + (w.free_view_btn.h - (fsz + 2.5f) * s) * 0.5f,
              fsz, free_view ? gold : cyan, lbl, w.free_view_btn.w - 16 * s);
    }

    void draw(const Canvas &c, Rect r, float alpha) const {
        if (!active)
            return;
        const auto s = c.scale;
        const bool en = ui::hub_english();
        WorldLayout w(r, s);
        Layout l(w.body, s);

        // Pure-View showcase mode ([H] / L3 tap): full-canvas unobstructed 3D studio stage!
        const bool pure_ok = pure_view && selected_entry_unlocked() &&
                             ((mode == 3 && loaded && !visible_drivers.empty()) ||
                              (mode == 4 && loaded && !visible_blades.empty()) ||
                              (mode == 5 && loaded && !visible_weapons.empty()) ||
                              (mode == 0 && loaded && count() > 0));
        if (pure_ok) {
            const Rect full_vr{r.x + 2 * s, r.y + 2 * s, r.w - 4 * s, r.h - 4 * s};
            std::string hdr_top, hdr_title;
            auto stance_lbl = [&](studio::WeaponStance st) {
                return st == studio::WeaponStance::Drawn    ? tr("拔刀持握", "Drawn")
                     : st == studio::WeaponStance::Sheathed ? tr("收刀背负", "Sheathed")
                                                            : tr("纯人物", "Unarmed");
            };
            if (mode == 3) {
                const auto &d = index.showcase.drivers[visible_drivers[driver_selected]];
                const auto &ov = d.outfits[std::clamp(driver_outfit, 0, static_cast<int>(d.outfits.size()) - 1)];
                hdr_top = std::string(tr("纯享鉴赏  ·  御刃者  ·  ", "Pure Showcase  ·  Driver  ·  ")) +
                          ov.name.get(en) + "  ·  " + stance_lbl(driver_stance);
                hdr_title = d.name.get(en);
            } else if (mode == 4) {
                const auto &b = index.showcase.blades[visible_blades[blade_selected]];
                const auto &ov = b.outfits[std::clamp(blade_outfit, 0, static_cast<int>(b.outfits.size()) - 1)];
                hdr_top = std::string(tr("纯享鉴赏  ·  异刃  ·  ", "Pure Showcase  ·  Blade  ·  ")) +
                          ov.name.get(en) + "  ·  " + stance_lbl(blade_stance);
                hdr_title = b.name.get(en);
            } else if (mode == 5) {
                const auto &we = index.showcase.weapons[visible_weapons[weapon_selected]];
                hdr_top = std::string(tr("纯享鉴赏  ·  武器  ·  ", "Pure Showcase  ·  Weapon  ·  ")) +
                          we.wpn_type_name.get(en) + (we.is_dual ? tr(" · 双持", " · Dual") : "");
                hdr_title = we.name.get(en);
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
        button(w.monsters,  tr("怪物",   "Monsters"), mode == 0, 13.f);
        button(w.drops,     tr("掉落",   "Drops"),    mode == 1, 13.f);
        button(w.gathering, tr("采集",   "Gather"),   mode == 2, 13.f);
        button(w.drivers,   tr("御刃者", "Drivers"),  mode == 3, 13.f);
        button(w.blades,    tr("异刃",   "Blades"),   mode == 4, 13.f);
        button(w.weapons,   tr("武器",   "Weapons"),  mode == 5, 13.f);

        if (mode == 2 && field.torna()) {
            box(c, w.body, false, alpha);
            label(c, r.x + 32 * s, w.body.y + 56 * s, 20, white,
                  tr("采集物图鉴目前支持本篇地图。", "Collectibles are available on main story maps."),
                  r.w - 64 * s);
            return;
        }
        if (mode == 2) {
            label(c, r.x + 480 * s, r.y + 7 * s, 14, dim,
                  tr("当前地图  /  选择物品后切换采集点", "Local area  /  Pick an item, then choose a spot."),
                  r.w - 488 * s);
            gathering.draw(c, w.body, alpha);
            return;
        }

        // ================= Mode 3 / 4 / 5: Drivers / Full Blades / Full Weapons Showcase =================
        if (mode >= 3) {
            draw_free_view_toggle(c, w, s, alpha);
            const char *mode_banner =
                (mode == 3) ? tr("全御刃者展柜  ·  本篇 + 伊拉 · 服装切换 · 持武三态",
                                 "Driver Showcase  ·  Main + Torna · Outfits · 3 Stances")
              : (mode == 4) ? tr("全异刃展柜  ·  65 异刃 · 服装/NS2新造型 · 声优与画师",
                                 "Blade Showcase  ·  65 Blades · Outfits & NS2 Style · Cast & Art")
                            : tr("全武器展柜  ·  36 武器类别 · 专属与核心晶片外观 · 双持同屏",
                                 "Weapon Showcase  ·  36 Types · Signature & Core Chips · Dual Pairs");
            const float banner_x = r.x + 454 * s;
            const float banner_maxw = std::max(80 * s, w.free_view_btn.x - banner_x - 10 * s);
            label(c, banner_x, r.y + 8 * s, 13.f, cyan, mode_banner, banner_maxw);

            if (!loaded) {
                box(c, w.body, false, alpha);
                label(c, r.x + 32 * s, w.body.y + 56 * s, 22, gold,
                      failed ? tr("未能读取展柜数据", "Showcase data unavailable")
                             : tr("正在整理御刃者 / 异刃 / 武器名录…", "Loading Drivers, Blades & Weapons…"),
                      r.w - 64 * s);
                return;
            }

            const Rect vr = w.showcase_view(l, s);
            const float meta_y1 = vr.y + vr.h + 7 * s;
            const float meta_y2 = meta_y1 + 27 * s;
            const float dx = l.detail.x + 12 * s;
            const float dw = l.detail.w - 24 * s;
            const auto st = studio::status();

            auto draw_badge_pill = [&](float &px, float py, const std::string &txt, uint32_t col) {
                const float pw = std::clamp(width(c, 11.5f * s, txt) + 18 * s, 54 * s, 180 * s);
                pill(c, {px, py, pw, 21 * s}, false, alpha, (col & 0xFFFFFF00u) | 0xA8u);
                label(c, px + 9 * s, py + 3.5f * s, 11.5f, col, txt, pw - 14 * s);
                px += pw + 6 * s;
            };

            if (mode == 3) {
                button(w.roster[0], tr("全部", "All"),   driver_scope == 0, 12.5f);
                button(w.roster[1], tr("本篇", "Main"),  driver_scope == 1, 12.5f);
                button(w.roster[2], tr("伊拉", "Torna"), driver_scope == 2, 12.5f);
                box(c, {w.cat_prev.x, w.cat_prev.y, l.list.w, w.cat_prev.h}, false, alpha);
                char cnt_buf[64]{};
                std::snprintf(cnt_buf, sizeof cnt_buf, "%s   %zu / %zu",
                              tr("御刃者名录", "Drivers"),
                              visible_drivers.empty() ? 0 : static_cast<size_t>(driver_selected + 1),
                              visible_drivers.size());
                label(c, w.cat_prev.x + 10 * s, w.cat_prev.y + 6 * s, 13, cyan, cnt_buf, l.list.w - 20 * s);

                if (visible_drivers.empty()) {
                    flat_panel(c, l.detail, alpha);
                    return;
                }
                const int n = static_cast<int>(visible_drivers.size());
                const int base = list_first(driver_selected, n, w.monster_visible);
                for (int j = 0; j < w.monster_visible && base + j < n; ++j) {
                    const int i = base + j;
                    const auto &d = index.showcase.drivers[visible_drivers[i]];
                    const bool unlocked = driver_unlock(d).unlocked;
                    auto a = w.monster_row(j);
                    box(c, a, i == driver_selected, alpha);
                    const float psz = a.h - 8 * s;
                    const float tx = a.x + psz + 12 * s;
                    if (!unlocked) {
                        draw_locked_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, s, alpha);
                        label(c, tx, a.y + 5 * s, 14.5f, i == driver_selected ? gold : dim, "???", a.w - (tx - a.x) - 8 * s);
                        label(c, tx, a.y + 25 * s, 12, dim,
                              std::string(d.torna ? tr("伊拉", "Torna") : tr("本篇", "Main")) + tr(" · 进度未解锁", " · Locked"),
                              a.w - (tx - a.x) - 8 * s);
                    } else {
                        const studio::PortraitTex ptex = d.outfits.empty() ? studio::PortraitTex{} : studio::portrait_texture(studio::make_key(d.outfits[0].model));
                        draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, !d.torna);
                        label(c, tx, a.y + 5 * s, 14.5f, i == driver_selected ? gold : white, d.name.get(en), a.w - (tx - a.x) - 8 * s);
                        std::string sub = std::string(d.torna ? tr("伊拉", "Torna") : tr("本篇", "Main")) + " · " +
                                          d.wpn_type_name.get(en);
                        if (d.outfits.size() > 1)
                            sub += " · " + std::to_string(d.outfits.size()) + tr("套外观", " looks");
                        label(c, tx, a.y + 25 * s, 12, d.torna ? cyan : amber, sub, a.w - (tx - a.x) - 8 * s);
                    }
                }

                const auto &cur = index.showcase.drivers[visible_drivers[driver_selected]];
                const auto cur_ur = driver_unlock(cur);
                if (!cur_ur.unlocked) {
                    draw_locked_detail(c, l, w, s, alpha, cur_ur, tr("御刃者", "Driver"));
                    return;
                }
                flat_panel(c, l.detail, alpha);
                const auto &ov = cur.outfits[std::clamp(driver_outfit, 0, static_cast<int>(cur.outfits.size()) - 1)];
                char meta[192]{};
                if (st.has_model) {
                    std::snprintf(meta, sizeof meta, "%s  ·  %ux MSAA  ·  %u verts  ·  %u clips",
                                  ov.model.c_str(), st.msaa_samples, st.vert_count, st.clip_count);
                } else {
                    std::snprintf(meta, sizeof meta, "%s", ov.model.c_str());
                }
                draw_studio_viewport(c, vr, w, s, alpha, meta, cur.name.get(en));

                float px = dx;
                draw_badge_pill(px, meta_y1, cur.torna ? tr("伊拉篇", "Torna") : tr("本篇", "Main"), cur.torna ? cyan : gold);
                if (cur.role) draw_badge_pill(px, meta_y1, role_name(cur.role, en), role_color(cur.role));
                if (!cur.wpn_type_name.get(en).empty()) draw_badge_pill(px, meta_y1, cur.wpn_type_name.get(en), white);

                char stat_buf[180]{};
                std::snprintf(stat_buf, sizeof stat_buf,
                              "Lv99  HP %u · %s %u · %s %u · %s %u · %s %u · %s %u",
                              cur.hp99, tr("力", "Str"), cur.str99, tr("以", "Eth"), cur.eth99,
                              tr("巧", "Dex"), cur.dex99, tr("敏", "Agi"), cur.agi99, tr("运", "Lck"), cur.lck99);
                label(c, dx, meta_y2, 12.5f, dim, stat_buf, dw);

                pill_btn(w.stance_btns[0], tr("拔刀持握", "Drawn"),    driver_stance == studio::WeaponStance::Drawn,    12.f);
                pill_btn(w.stance_btns[1], tr("收刀背负", "Sheathed"), driver_stance == studio::WeaponStance::Sheathed, 12.f);
                pill_btn(w.stance_btns[2], tr("纯人物",   "Unarmed"),  driver_stance == studio::WeaponStance::Unarmed,  12.f);
                const int unlocked_no = count_unlocked_driver_outfits(cur);
                if (unlocked_no > 1) {
                    pill_btn(w.outfit_prev, "‹", false, 13.f);
                    pill_btn(w.outfit_next, "›", false, 13.f);
                    pill(c, w.outfit_box, driver_outfit > 0, alpha, ov.is_ns2 ? gold : 0u);
                    std::string olbl = std::string(tr("外观 ", "Look ")) + std::to_string(driver_outfit + 1) + "/" +
                                       std::to_string(cur.outfits.size()) + ": " + ov.name.get(en);
                    if (unlocked_no < static_cast<int>(cur.outfits.size()))
                        olbl += tr(" (含锁定)", " (some locked)");
                    label(c, w.outfit_box.x + 8 * s, w.outfit_box.y + 6.5f * s, 12,
                          driver_outfit > 0 ? gold : white, olbl, w.outfit_box.w - 16 * s);
                } else {
                    label(c, w.outfit_prev.x, w.outfit_prev.y + 6 * s, 12, dim,
                          cur.outfits.size() > 1
                              ? tr("部分剧透外观待进度解锁  ·  [H] 纯享", "Spoiler outfits locked  ·  [H] Pure View")
                              : tr("[A/←→] 持武三态   [H] 纯享模式", "[A/←→] Stance   [H] Pure View"),
                          l.detail.x + l.detail.w - w.outfit_prev.x - 10 * s);
                }
                return;
            }

            if (mode == 4) {
                button(w.role_btns[0], tr("全部", "All"), blade_role_filter == 0, 12.f);
                button(w.role_btns[1], tr("攻击", "ATK"), blade_role_filter == 1, 12.f);
                button(w.role_btns[2], tr("防御", "TNK"), blade_role_filter == 2, 12.f);
                button(w.role_btns[3], tr("回复", "HLR"), blade_role_filter == 3, 12.f);

                button(w.cat_prev, "‹", false, 14.f);
                button(w.cat_next, "›", false, 14.f);
                std::string glbl = blade_group_filter < 0
                                       ? (std::string(tr("分类：全部  ", "Group: All  ")) + std::to_string(visible_blades.size()))
                                       : (std::string(blade_group_name(static_cast<world::BladeGroup>(blade_group_filter), en)) +
                                          "  (" + std::to_string(visible_blades.size()) + ")");
                box(c, w.cat_box, blade_group_filter >= 0, alpha);
                label(c, w.cat_box.x + 8 * s, w.cat_box.y + 6 * s, 12.5f,
                      blade_group_filter >= 0 ? gold : cyan, glbl, w.cat_box.w - 16 * s);

                if (visible_blades.empty()) {
                    flat_panel(c, l.detail, alpha);
                    label(c, dx, l.detail.y + 48 * s, 18, gold, tr("当前筛选下暂无异刃", "No blades match this filter"), dw);
                    return;
                }
                const int n = static_cast<int>(visible_blades.size());
                const int base = list_first(blade_selected, n, w.monster_visible);
                for (int j = 0; j < w.monster_visible && base + j < n; ++j) {
                    const int i = base + j;
                    const auto &b = index.showcase.blades[visible_blades[i]];
                    const bool unlocked = blade_unlock(b).unlocked;
                    auto a = w.monster_row(j);
                    box(c, a, i == blade_selected, alpha);
                    const float psz = a.h - 8 * s;
                    const float tx = a.x + psz + 12 * s;
                    if (!unlocked) {
                        draw_locked_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, s, alpha);
                        label(c, tx, a.y + 5 * s, 14.5f, i == blade_selected ? gold : dim, "???", a.w - (tx - a.x) - 8 * s);
                        label(c, tx, a.y + 25 * s, 12, dim,
                              std::string(blade_group_name(b.group, en)) + tr(" · 进度未解锁", " · Locked"),
                              a.w - (tx - a.x) - 8 * s);
                    } else {
                        const studio::PortraitTex ptex = b.outfits.empty() ? studio::PortraitTex{} : studio::portrait_texture(studio::make_key(b.outfits[0].model));
                        draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, b.group == world::BladeGroup::Story);
                        label(c, tx, a.y + 5 * s, 14.5f, i == blade_selected ? gold : white, b.name.get(en), a.w - (tx - a.x) - 8 * s);
                        std::string sub = std::string(element_name(b.element, en)) + " · " + role_name(b.role, en) +
                                          " · " + b.wpn_type_name.get(en);
                        if (b.outfits.size() > 1) sub += " +" + std::to_string(b.outfits.size() - 1);
                        label(c, tx, a.y + 25 * s, 12, element_color(b.element), sub, a.w - (tx - a.x) - 8 * s);
                    }
                }

                const auto &cur = index.showcase.blades[visible_blades[blade_selected]];
                const auto cur_ur = blade_unlock(cur);
                if (!cur_ur.unlocked) {
                    draw_locked_detail(c, l, w, s, alpha, cur_ur, tr("异刃", "Blade"));
                    return;
                }
                flat_panel(c, l.detail, alpha);
                const auto &ov = cur.outfits[std::clamp(blade_outfit, 0, static_cast<int>(cur.outfits.size()) - 1)];
                char meta[192]{};
                if (st.has_model) {
                    std::snprintf(meta, sizeof meta, "%s  ·  %ux MSAA  ·  %u verts  ·  %u clips",
                                  ov.model.c_str(), st.msaa_samples, st.vert_count, st.clip_count);
                } else {
                    std::snprintf(meta, sizeof meta, "%s", ov.model.c_str());
                }
                draw_studio_viewport(c, vr, w, s, alpha, meta, cur.name.get(en));

                float px = dx;
                draw_badge_pill(px, meta_y1, std::string(tr("属性 ", "")) + element_name(cur.element, en), element_color(cur.element));
                if (cur.role) draw_badge_pill(px, meta_y1, role_name(cur.role, en), role_color(cur.role));
                if (!cur.wpn_type_name.get(en).empty()) draw_badge_pill(px, meta_y1, cur.wpn_type_name.get(en), white);
                draw_badge_pill(px, meta_y1, blade_group_name(cur.group, en), cyan);
                char def_buf[96]{};
                std::snprintf(def_buf, sizeof def_buf, "%s %u · %s %d%% · %s %d%%",
                              tr("核心槽", "Aux"), static_cast<unsigned>(cur.orb_num),
                              tr("物防", "Phys"), int(cur.p_armor), tr("以防", "Eth"), int(cur.e_armor));
                if (px + 60 * s < dx + dw) {
                    label(c, px + 4 * s, meta_y1 + 3.5f * s, 11.5f, dim, def_buf, dx + dw - px - 4 * s);
                }

                std::string credit;
                if (!cur.cast.get(en).empty()) credit += std::string("CV: ") + cur.cast.get(en);
                if (!cur.illustrator.get(en).empty()) {
                    if (!credit.empty()) credit += "     ·     ";
                    credit += std::string(tr("画师: ", "Art: ")) + cur.illustrator.get(en);
                }
                if (credit.empty()) {
                    credit = std::string(tr("左键/右摇杆旋转 · 右中键平移 · 滚轮缩放 · [H] 纯享",
                                            "LMB/R-Stick Orbit · RMB/MMB Pan · Wheel Zoom · [H] Pure"));
                }
                label(c, dx, meta_y2, 12.5f, cur.cast.get(en).empty() ? dim : white, credit, dw);

                pill_btn(w.stance_btns[0], tr("拔刀持握", "Drawn"),    blade_stance == studio::WeaponStance::Drawn,    12.f);
                pill_btn(w.stance_btns[1], tr("收刀背负", "Sheathed"), blade_stance == studio::WeaponStance::Sheathed, 12.f);
                pill_btn(w.stance_btns[2], tr("纯人物",   "Unarmed"),  blade_stance == studio::WeaponStance::Unarmed,  12.f);
                const int unlocked_no = count_unlocked_blade_outfits(cur);
                if (unlocked_no > 1) {
                    pill_btn(w.outfit_prev, "‹", false, 13.f);
                    pill_btn(w.outfit_next, "›", false, 13.f);
                    pill(c, w.outfit_box, blade_outfit > 0, alpha, ov.is_ns2 ? gold : 0u);
                    std::string olbl = std::string(tr("外观 ", "Look ")) + std::to_string(blade_outfit + 1) + "/" +
                                       std::to_string(cur.outfits.size()) + ": " + ov.name.get(en);
                    if (unlocked_no < static_cast<int>(cur.outfits.size()))
                        olbl += tr(" (含锁定)", " (some locked)");
                    label(c, w.outfit_box.x + 8 * s, w.outfit_box.y + 6.5f * s, 12,
                          ov.is_ns2 ? gold : (blade_outfit > 0 ? cyan : white), olbl, w.outfit_box.w - 16 * s);
                } else {
                    label(c, w.outfit_prev.x, w.outfit_prev.y + 6 * s, 12, dim,
                          cur.outfits.size() > 1
                              ? tr("部分剧透外观待进度解锁  ·  [H] 纯享", "Spoiler outfits locked  ·  [H] Pure View")
                              : tr("[A/←→] 持武三态   [H] 纯享模式", "[A/←→] Stance   [H] Pure View"),
                          l.detail.x + l.detail.w - w.outfit_prev.x - 10 * s);
                }
                return;
            }

            // Mode 5: Full Weapons Showcase (2B Dual-View: By Weapon Type / By Owner Blade)
            button(w.role_btns[0], tr("按类型", "Type"),  weapon_browse_mode == 0, 12.f);
            button(w.role_btns[1], tr("按异刃", "Blade"), weapon_browse_mode == 1, 12.f);
            button(w.role_btns[2], tr("仅专属", "Sign."), weapon_kind_filter == 1, 12.f);
            button(w.role_btns[3], tr("仅晶片", "Chip"),  weapon_kind_filter == 2, 12.f);

            button(w.cat_prev, "‹", false, 14.f);
            button(w.cat_next, "›", false, 14.f);
            std::string wtlbl;
            bool cat_active = false;
            uint32_t cat_col = cyan;
            if (weapon_browse_mode == 0) {
                if (weapon_type_filter < 0 || weapon_type_filter >= static_cast<int>(index.showcase.weapon_types.size())) {
                    wtlbl = std::string(tr("武器类型：全部  ", "Type: All  ")) + std::to_string(visible_weapons.size());
                } else {
                    const auto &wt = index.showcase.weapon_types[weapon_type_filter];
                    wtlbl = "[" + std::string(role_name(wt.role, en)) + "] " + wt.name.get(en) +
                            " (" + std::to_string(visible_weapons.size()) + ")";
                    cat_active = true;
                    cat_col = role_color(wt.role);
                }
            } else {
                if (weapon_owner_filter < 0 || weapon_owner_filter >= static_cast<int>(index.showcase.weapon_owners.size())) {
                    wtlbl = std::string(tr("归属异刃：全部  ", "Blade: All  ")) + std::to_string(visible_weapons.size());
                } else {
                    const auto &ow = index.showcase.weapon_owners[weapon_owner_filter];
                    wtlbl = ow.name.get(en) + " · " + ow.wpn_type_name.get(en) +
                            " (" + std::to_string(visible_weapons.size()) + ")";
                    cat_active = true;
                    cat_col = ow.element ? element_color(ow.element) : gold;
                }
            }
            box(c, w.cat_box, cat_active, alpha);
            label(c, w.cat_box.x + 8 * s, w.cat_box.y + 6 * s, 12.5f, cat_col, wtlbl, w.cat_box.w - 16 * s);

            if (visible_weapons.empty()) {
                flat_panel(c, l.detail, alpha);
                label(c, dx, l.detail.y + 48 * s, 18, gold, tr("当前筛选下暂无武器", "No weapons match this filter"), dw);
                return;
            }
            const world::WeaponOwnerRef *cur_filter_owner =
                (weapon_browse_mode == 1 && weapon_owner_filter >= 0 &&
                 weapon_owner_filter < static_cast<int>(index.showcase.weapon_owners.size()))
                    ? &index.showcase.weapon_owners[weapon_owner_filter]
                    : nullptr;

            const int n = static_cast<int>(visible_weapons.size());
            const int base = list_first(weapon_selected, n, w.monster_visible);
            for (int j = 0; j < w.monster_visible && base + j < n; ++j) {
                const int i = base + j;
                const auto &we = index.showcase.weapons[visible_weapons[i]];
                const bool unlocked = weapon_unlock(we).unlocked;
                auto a = w.monster_row(j);
                box(c, a, i == weapon_selected, alpha);
                const float psz = a.h - 8 * s;
                const float tx = a.x + psz + 12 * s;
                if (!unlocked) {
                    draw_locked_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, s, alpha);
                    label(c, tx, a.y + 5 * s, 14, i == weapon_selected ? gold : dim, "???", a.w - (tx - a.x) - 8 * s);
                    label(c, tx, a.y + 25 * s, 12, dim,
                          std::string(tr("专属武器 · 未解锁", "Signature · Locked")) + " · " + we.wpn_type_name.get(en),
                          a.w - (tx - a.x) - 8 * s);
                } else {
                    const auto pkey = we.is_dual ? studio::make_key(we.model_r, we.model_l + "#pair")
                                                 : studio::make_key(!we.model_r.empty() ? we.model_r : we.model_l);
                    const studio::PortraitTex ptex = studio::portrait_texture(pkey);
                    const bool is_sig = cur_filter_owner ? world::weapon_is_owner_signature(we, *cur_filter_owner) : we.is_exclusive;
                    draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, is_sig);
                    label(c, tx, a.y + 5 * s, 14, i == weapon_selected ? gold : white, we.name.get(en), a.w - (tx - a.x) - 8 * s);
                    std::string sub;
                    if (is_sig) {
                        const std::string &oname = !we.owner_name.get(en).empty()
                                                       ? we.owner_name.get(en)
                                                       : (cur_filter_owner ? cur_filter_owner->name.get(en) : std::string{});
                        sub = std::string(tr("★ 归属 ", "★ ")) + (!oname.empty() ? oname : std::string(tr("专属", "Sign."))) +
                              " · " + we.wpn_type_name.get(en);
                        if (we.is_dual) sub += tr(" · 双持", " · Dual");
                    } else {
                        sub = "[" + we.wpn_type_name.get(en) + "]";
                        if (we.is_dual) sub += tr(" 双持", " Dual");
                        if (!we.source_tag.get(en).empty()) sub += " · " + we.source_tag.get(en);
                    }
                    label(c, tx, a.y + 25 * s, 12, is_sig ? amber : cyan, sub, a.w - (tx - a.x) - 8 * s);
                }
            }

            const auto &cur = index.showcase.weapons[visible_weapons[weapon_selected]];
            const auto cur_ur = weapon_unlock(cur);
            if (!cur_ur.unlocked) {
                draw_locked_detail(c, l, w, s, alpha, cur_ur, tr("专属武器", "Signature Weapon"));
                return;
            }
            flat_panel(c, l.detail, alpha);
            const std::string &primary_m = !cur.model_r.empty() ? cur.model_r : cur.model_l;
            char meta[192]{};
            if (st.has_model) {
                std::snprintf(meta, sizeof meta, "%s%s  ·  %ux MSAA  ·  %u verts  ·  %u clips",
                              primary_m.c_str(), cur.is_dual ? " + L" : "",
                              st.msaa_samples, st.vert_count, st.clip_count);
            } else {
                std::snprintf(meta, sizeof meta, "%s", primary_m.c_str());
            }
            draw_studio_viewport(c, vr, w, s, alpha, meta, cur.name.get(en));

            float px = dx;
            if (cur.role) draw_badge_pill(px, meta_y1, role_name(cur.role, en), role_color(cur.role));
            draw_badge_pill(px, meta_y1, cur.wpn_type_name.get(en), white);
            if (cur.is_exclusive && !cur.owner_name.get(en).empty()) {
                draw_badge_pill(px, meta_y1, std::string(tr("归属：", "Blade: ")) + cur.owner_name.get(en), gold);
            } else {
                std::vector<std::string> compat;
                for (const auto &o : index.showcase.weapon_owners) {
                    if (o.wpn_type == cur.wpn_type) compat.push_back(o.name.get(en));
                }
                if (compat.size() == 1) {
                    draw_badge_pill(px, meta_y1, std::string(tr("归属：", "Blade: ")) + compat[0], gold);
                } else if (compat.size() > 1) {
                    std::string clbl = std::string(tr("适用：", "For: ")) + compat[0] + " / " + compat[1];
                    if (compat.size() > 2) {
                        clbl += en ? (" +" + std::to_string(compat.size() - 2))
                                   : (" 等" + std::to_string(compat.size()) + "位");
                    }
                    draw_badge_pill(px, meta_y1, clbl, cyan);
                }
            }
            if (cur.is_dual) draw_badge_pill(px, meta_y1, tr("双持", "Dual"), cyan);
            if (!cur.is_exclusive && !cur.source_tag.get(en).empty() && px + 70 * s < dx + dw) {
                draw_badge_pill(px, meta_y1, cur.source_tag.get(en), mint);
            }

            char wstat[180]{};
            std::snprintf(wstat, sizeof wstat, "%s %u   ·   %s %u%%   ·   %s %u%%   ·   Rsc #%u%s",
                          tr("自动攻击", "Auto-Atk"), cur.damage,
                          tr("会心", "Crit"), cur.crit_rate,
                          tr("格挡", "Block"), cur.guard_rate,
                          cur.rsc_r ? cur.rsc_r : cur.rsc_l,
                          cur.is_dual ? ("/" + std::to_string(cur.rsc_l)).c_str() : "");
            label(c, dx, meta_y2, 12.5f, gold, wstat, dw);

            const auto *jowner = resolve_weapon_jump_owner(cur);
            const Rect jump_owner_btn{l.detail.x + l.detail.w - 178 * s, w.stance_btns[0].y, 168 * s, 28 * s};
            const float hint_w = jowner ? (jump_owner_btn.x - dx - 10 * s) : dw;
            label(c, dx, w.stance_btns[0].y + 6 * s, 12, dim,
                  tr("[←→] 姿态   [左键/右摇杆] 旋转   [滚轮] 筛选/缩放   [H] 纯享",
                     "[←→] Clips   [LMB/R-Stick] Orbit   [Wheel] Filter/Zoom   [H] Pure"),
                  hint_w);
            if (jowner) {
                std::string jlbl = std::string(jowner->is_driver ? tr("御刃者：", "Driver: ") : tr("查看异刃：", "Blade: ")) +
                                   jowner->name.get(en) + " ›";
                pill_btn(jump_owner_btn, jlbl, false, 12.f);
            }
            return;
        }

        // Scope buttons + Free View toggle + optional Clear Pin (shared by Mode 0 Monsters and Mode 1 Drop Lookup)
        button(w.scope[0], tr("当前区域", "Nearby"), scope == 0, 13.f);
        button(w.scope[1], tr("本篇全览", "Main"),   scope == 1, 13.f);
        button(w.scope[2], tr("伊拉全览", "Torna"),  scope == 2, 13.f);
        draw_free_view_toggle(c, w, s, alpha);
        if (!tracking.empty())
            button(w.clear, tr("取消追踪", "Clear pin"), false, 12.5f);

        if (!loaded) {
            box(c, w.body, false, alpha);
            std::string title, hint;
            if (failed) {
                title = tr("未能读取怪物图鉴数据", "Codex data unavailable");
                hint = tr("请检查本机游戏资源，重新打开图鉴。", "Check local game files and reopen the codex.");
            } else {
                title = tr("正在整理世界图鉴（冠名 / 普通怪 / 掉落表）…", "Loading World Codex (Monsters & Drops)…");
                hint = tr("可先浏览采集物或异刃展柜。", "You can browse collectibles or Blade Studio while this loads.");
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
                const bool unlocked = monster_unlock(me).unlocked;
                auto a = w.drop_source_row(l, j, s);
                box(c, a, si == source_selected, alpha);
                const float psz = a.h - 8 * s;
                const float tx = a.x + psz + 12 * s;
                if (!unlocked) {
                    draw_locked_badge(c, {a.x + 5 * s, a.y + 4 * s, psz, psz}, s, alpha);
                    label(c, tx, a.y + 5 * s, 14, si == source_selected ? gold : dim,
                          me.isUnique ? (en ? "[U] ???" : "[冠] ???") : "???", a.w - psz - 135 * s);
                    label(c, tx, a.y + 23 * s, 12, dim, tr("剧情未解锁", "Locked · Progress"), a.w - psz - 135 * s);
                } else {
                    const studio::PortraitTex ptex = me.model.empty() ? studio::PortraitTex{} : studio::portrait_texture(studio::make_key(me.model));
                    draw_portrait_badge(c, {a.x + 5 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, me.isUnique);
                    std::string title = (me.isUnique ? (en ? "[U] " : "[冠] ") : "") + me.name.get(en);
                    label(c, tx, a.y + 5 * s, 14, si == source_selected ? gold : white, title, a.w - psz - 135 * s);
                    std::string sub = "Lv " + std::to_string(me.level) + " · " + me.area.get(en);
                    if (local(me)) sub += tr("  [当前区域]", "  [Here]");
                    label(c, tx, a.y + 23 * s, 12, local(me) ? mint : cyan, sub, a.w - psz - 135 * s);
                }

                std::string prob = format_prob(src.prob);
                if (src.firstNamed) prob += tr(" 首杀", " 1st");
                if (src.isQuest) prob += tr(" 任务", " Qst");
                else if (src.isBonus) prob += tr(" 追加", " +");
                label(c, a.x + a.w - 116 * s, a.y + 12 * s, 13, src.firstNamed ? gold : amber, prob, 110 * s);
            }

            if (!visible_sources.empty()) {
                const auto &src = de.sources[visible_sources[source_selected]];
                const auto &me = index.entries[src.entryIndex];
                const bool unlocked = monster_unlock(me).unlocked;
                button(w.drop_inspect,
                       unlocked ? tr("查看3D与详情  ›", "Inspect Monster  ›")
                                : tr("查看解锁条件  ›", "Unlock Condition  ›"),
                       false, 13.f);
                if (unlocked && local(me)) {
                    button(w.drop_pin, tr("一键钉选导航  ›", "Pin & Navigate  ›"), true, 13.f);
                } else if (unlocked) {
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
        pill(c, w.monster_prog_bar, false, alpha * 0.9f, defeated_species > 0 ? 0x34D39988u : 0x47749366u);
        char prog_buf[128]{};
        std::snprintf(prog_buf, sizeof prog_buf,
                      tr("已讨伐 %u / %zu  ·  累计 %llu", "Defeated %u / %zu  ·  Total %llu"),
                      defeated_species, visible.size(), static_cast<unsigned long long>(total_kills));
        label(c, w.monster_prog_bar.x + 10 * s, w.monster_prog_bar.y + 3 * s, 11.5f,
              defeated_species > 0 ? mint : dim, prog_buf, w.monster_prog_bar.w - 20 * s);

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

        const int base = first(w.mon_visible);
        for (int j = 0; j < w.mon_visible && base + j < count(); ++j) {
            const auto i = base + j;
            const auto &row = entry(i);
            const bool unlocked = monster_unlock(row).unlocked;
            auto a = w.mon_row(j);
            box(c, a, i == selected, alpha);
            const float psz = a.h - 8 * s;
            const float tx = a.x + psz + 12 * s;
            if (!unlocked) {
                draw_locked_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, s, alpha);
                const std::string ltitle = row.isUnique ? (en ? "[U] ???" : "[冠] ???") : "???";
                label(c, tx, a.y + 5 * s, 14, i == selected ? gold : dim, ltitle, a.w - (tx - a.x) - 8 * s);
                label(c, tx, a.y + 25 * s, 12, dim,
                      std::string(tr("进度未解锁", "Locked")) + " · " + row.area.get(en),
                      a.w - (tx - a.x) - 8 * s);
            } else {
                const studio::PortraitTex ptex = row.model.empty() ? studio::PortraitTex{} : studio::portrait_texture(studio::make_key(row.model));
                draw_portrait_badge(c, {a.x + 6 * s, a.y + 4 * s, psz, psz}, ptex, s, alpha, row.isUnique);
                const uint32_t k = monster_kills(row);
                const bool seen = monster_seen(row);
                float badge_w = 0.f;
                if (k > 0u) {
                    char kb[24]{};
                    std::snprintf(kb, sizeof kb, "×%u", k);
                    badge_w = std::max(34 * s, width(c, 12 * s, kb) + 12 * s);
                    const Rect kr{a.x + a.w - badge_w - 6 * s, a.y + 6 * s, badge_w, 19 * s};
                    pill(c, kr, false, alpha, row.isUnique ? 0xF5D27AAAu : 0x7CE8B5AAu);
                    const float ktw = width(c, 11.5f * s, kb);
                    label(c, kr.x + (kr.w - ktw) * 0.5f, kr.y + 2.5f * s, 11.5f,
                          row.isUnique ? gold : mint, kb, kr.w - 4 * s);
                } else if (seen) {
                    const char *sl = tr("已遇", "Seen");
                    badge_w = std::max(34 * s, width(c, 11 * s, sl) + 10 * s);
                    label(c, a.x + a.w - badge_w - 4 * s, a.y + 7 * s, 11, dim, sl, badge_w);
                }
                const std::string title = (row.isUnique ? (en ? "[U] " : "[冠] ") : "") + row.name.get(en);
                label(c, tx, a.y + 5 * s, 14, i == selected ? gold : white, title,
                      a.w - (tx - a.x) - badge_w - 12 * s);
                std::string sub = "Lv " + std::to_string(row.level);
                if (!row.stats.genusName.get(en).empty()) sub += " · " + row.stats.genusName.get(en);
                sub += " · " + row.area.get(en);
                label(c, tx, a.y + 25 * s, 12, row.isUnique ? amber : cyan, sub, a.w - (tx - a.x) - 8 * s);
            }
        }

        const auto &e = entry(selected);
        const auto e_ur = monster_unlock(e);
        if (!e_ur.unlocked) {
            draw_locked_detail(c, l, w, s, alpha, e_ur, e.isUnique ? tr("冠名怪", "Unique Monster") : tr("怪物", "Monster"));
            return;
        }
        flat_panel(c, l.detail, alpha);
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
    d.subtitle = "怪物、掉落、采集与御刃者 / 异刃 / 武器全展柜";
    d.footer_hint = "[-/L] 分类  [左键/右摇杆] 旋转  [右中键/L3+左摇杆] 平移  [滚轮/ZL·ZR] 缩放  [R/RS] 复位  [V] 语音  [H/L3] 纯享";
    d.title_en = "World Codex";
    d.subtitle_en = "Monsters, Drops, Gather & Drivers / Blades / Weapons";
    d.footer_en =
        "[-/L] Mode  [LMB/R-Stick] Orbit  [RMB/L3+L-Stick] Pan  [Wheel/ZL·ZR] Zoom  [R/RS] Reset  [V] Voice  [H/L3] Pure";
    d.order = 30;
    bind_panel(d, std::make_shared<WorldPanel>());
}
} // namespace xc2::guide
