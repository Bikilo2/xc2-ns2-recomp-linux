// SPDX-License-Identifier: GPL-3.0-or-later
#include "xc2_guide.h"
#include "xc2_guide_data.h"
#include "xc2_quick_hub.h"
#include "../saves/xc2_save_slots.h"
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
            if (ch == "\n" || (!line.empty() && width(c, font, line + ch) > r.w)) {
                lines.push_back(line);
                line.clear();
            }
            if (ch != "\n")
                line += ch;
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
    bool active = false, reveal = false, ready = false, resort = false;
    std::string key, pending, map_name, res, tracking;
    uint32_t map = 0;
    Point player{};
    bool located = false;
    std::future<Book> job;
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
            const auto id = saves::guide_field_map();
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
                NXLOG_I("guide", "browse map=%u resource=%s position=%d", id,
                        resource[0] ? resource : "archive", int(located));
                map_name = name[0] ? name : "地图 " + std::to_string(id);
                res = resource;
                selected = page = 0;
                resort = true;
            }
        }
        const auto lang = language(), wanted = lang + "/" + res + (collection ? "/" + std::to_string(map) : "");
        if (job.valid()) {
            if (job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return;
            Book result;
            try {
                result = job.get();
            } catch (const std::exception &error) {
                NXLOG_W("guide", "archive task failed: %s", error.what());
            }
            if (pending == wanted) {
                book = std::move(result);
                key = pending;
                selected = page = 0;
                resort = collection;
                NXLOG_I("guide", "loaded %s (%d entries)", key.c_str(), count());
            }
        }
        if (key != wanted) {
            pending = wanted;
            try {
                job = std::async(std::launch::async, [lang, resource = res, id = map] { return load(lang, resource, id); });
            } catch (const std::exception &error) {
                NXLOG_W("guide", "cannot start worker: %s", error.what());
                book = {};
                key = wanted;
            }
            return;
        }
        if (resort) {
            for (auto &item : book.items)
                std::stable_sort(item.spots.begin(), item.spots.end(), [&](const Spot &a, const Spot &b) {
                    return located ? distance(player, a.pos) < distance(player, b.pos) : a.row < b.row;
                });
            resort = false;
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
                ui::push_toast("已取消采集导航", "已恢复任务追踪");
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
                nav::pin_collection(map, p.x, p.y, p.z, item.name)) {
                ui::push_toast("已设为采集目标", item.name + "   ·   F4 可取消追踪");
                ui::close_quick_hub();
            } else
                ui::push_toast("暂时无法导航", "请回到当前地图的探索状态");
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
                message("当前地图不可用", "正在等待本篇地图编号。标题、读档期间及伊拉模式不可用。");
            else if (!ready)
                message("正在整理资料…", "从本机游戏资源读取，请稍候。");
            else if (!count())
                message(collection ? "当前区域没有可定位的采集点" : "未找到本篇教学",
                        "请检查游戏数据或切换区域后重试。");
            else {
                message("本篇战斗教学回顾", "包含后期战斗机制和剧情提示。尚未按存档筛选，展开将显示全部课程。");
                button(l.action, "查看全部课程  ›", true);
            }
            if (collection && !tracking.empty())
                button(l.clear, "取消追踪");
            return;
        }
        const float x = l.detail.x + 24 * s, y = r.y, w = l.detail.w - 48 * s;
        box(c, l.detail, false, alpha);
        label(c, r.x, y + 6 * s, 17, cyan,
              (collection ? "本区采集物   " : "战斗教学   ") + std::to_string(selected + 1) + " / " +
                  std::to_string(count()),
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
            label(c, x, y + 20 * s, 16, cyan, map_name + "   /   采集点 " + counter, w - 142 * s);
            if (!tracking.empty())
                button(l.clear, "取消追踪");
            label(c, x, y + 72 * s, 26, gold, item.name, w);
            char buf[180];
            std::snprintf(buf, sizeof buf, "直线距离  %.1f m      高差  %+.1f m", distance(player, spot.pos),
                          spot.pos.y - player.y);
            label(c, x, y + 138 * s, 21, white, located ? buf : "定位中 · 可先钉选目标", w);
            std::snprintf(buf, sizeof buf, "#%u     X %.1f     Y %.1f     Z %.1f", spot.row, spot.pos.x,
                          spot.pos.y, spot.pos.z);
            label(c, x, y + 181 * s, 16, dim, buf, w);
            label(c, x, y + 241 * s, 16, cyan,
                  spot.conditional ? "此点有出现条件，可能受时间、天气或进度限制。"
                                   : "此处可能采集到该物品，实际产出随机。",
                  w);
            label(c, x, y + 277 * s, 15, dim, "距离和高差为估算值，实际路线可能更远。", w);
            if (!tracking.empty())
                label(c, x, y + 327 * s, 16, gold, "正在追踪   " + tracking, w);
            button(l.action, "钉选并导航  ›", true);
        } else {
            const auto &lesson = book.lessons[selected];
            label(c, x, y + 22 * s, 16, cyan, "本篇战斗教学     /     第 " + counter + " 页", w);
            label(c, x, y + 64 * s, 23, gold, lesson.title, w);
            prose(c, {x, y + 116 * s, w, r.h - 188 * s}, lesson.pages[page]);
            button(l.action, page + 1 == pages() ? "从头回顾" : "下一页  ›", true);
        }
        button(l.prev, "‹  上一");
        button(l.next, "下一  ›");
    }
};
} // namespace

void init() {
    for (bool collect : {false, true}) {
        auto p = std::make_shared<Panel>(collect);
        ui::HubModuleDesc d{};
        d.id = collect ? "gathering" : "battle_lessons";
        d.title = collect ? "采集物图鉴" : "战斗教学";
        d.subtitle = collect ? "当前地图 · 采集点导航" : "本篇 · 战斗教学回顾";
        d.footer_hint = collect ? "[↑↓] 物品   [←→] 点位   [A/Enter] 钉选导航   [X/N] 取消采集追踪   [滚轮] 浏览"
                                : "[↑↓] 课程   [←→] 翻页   [A/Enter] 查看   [B/Esc] 收起   [滚轮] 浏览";
        d.order = collect ? 30 : 20;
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
}
} // namespace xc2::guide
