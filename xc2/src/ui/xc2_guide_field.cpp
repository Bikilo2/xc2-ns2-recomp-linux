// SPDX-License-Identifier: GPL-3.0-or-later
// Battle Lessons and Gathering Spots panel (FieldGuidePanel).
#include "ui/xc2_guide_internal.h"
#include "xc2_nav_overlay.h"
#include "nxrt/log.h"
#include "nxrt/services.h"

#include <chrono>
#include <cstdio>

namespace xc2::guide::detail {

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

void FieldGuidePanel::opened(bool value) {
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

void FieldGuidePanel::tick(float) {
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

bool FieldGuidePanel::input(const Event &e, Rect r, float s) {
    std::lock_guard guard(mu);
    if (!active)
        return false;
    Layout l(r, s);
    auto clicked = [&](Rect a) {
        return e.mouse_click && e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, a);
    };
    if (collection && (e.action_x || (!tracking.empty() && clicked(l.clear)))) {
        if (nav::clear_collection_pin())
            ui::push_toast(ui::tr("已取消图鉴导航", "Codex pin cleared"),
                           ui::tr("已恢复任务追踪", "Quest tracking restored"));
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

void FieldGuidePanel::draw(const Canvas &c, Rect r, float alpha) const {
    if (!active)
        return;
    const float s = c.scale;
    Layout l(r, s);
    auto button = [&](Rect a, const std::string &text, bool focus = false) {
        ui::sdf::box(c, a, focus, alpha);
        ui::sdf::label(c, a.x + 12 * s, a.y + 7 * s, 15, focus ? kGold : kCyan, text, a.w - 20 * s);
    };
    auto message = [&](const std::string &title, const std::string &hint) {
        ui::sdf::box(c, r, false, alpha);
        ui::sdf::label(c, r.x + 32 * s, r.y + 58 * s, 24, kGold, title, r.w - 64 * s);
        ui::sdf::label(c, r.x + 32 * s, r.y + 110 * s, 17, kWhite, hint, r.w - 64 * s);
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
    ui::sdf::box(c, l.detail, false, alpha);
    ui::sdf::label(c, r.x, y + 6 * s, 17, kCyan,
                   (collection ? xc2::ui::tr("本区采集物   ", "Collectibles   ")
                               : xc2::ui::tr("战斗教学   ", "Lessons   ")) +
                       std::to_string(selected + 1) + " / " + std::to_string(count()),
                   l.list.w);
    for (int j = 0; j < l.visible && first(l) + j < count(); ++j) {
        const int i = first(l) + j;
        const auto a = l.row(j);
        ui::sdf::box(c, a, i == selected, alpha);
        ui::sdf::label(c, a.x + 14 * s, a.y + 8 * s, 16, i == selected ? kGold : kWhite,
                       collection ? book.items[i].name : book.lessons[i].title, a.w - 28 * s);
    }
    const auto counter = std::to_string(page + 1) + " / " + std::to_string(pages());
    if (collection) {
        const auto &item = book.items[selected];
        const auto &spot = item.spots[page];
        ui::sdf::label(c, x, y + 20 * s, 16, kCyan,
                       (book.area.empty() ? map_name : book.area) + xc2::ui::tr("   /   采集点 ", "   /   Spot ") +
                           counter,
                       w - 142 * s);
        if (!tracking.empty())
            button(l.clear, xc2::ui::tr("取消追踪", "Clear pin"));
        ui::sdf::label(c, x, y + 72 * s, 26, kGold, item.name, w);
        char buf[180];
        std::snprintf(
            buf, sizeof buf,
            xc2::ui::tr("直线距离  %.1f m      高差  %+.1f m", "Distance  %.1f m     Height  %+.1f m"),
            distance(player, spot.pos), spot.pos.y - player.y);
        ui::sdf::label(c, x, y + 138 * s, 21, kWhite,
                       located ? buf : xc2::ui::tr("定位中 · 可先钉选目标", "Locating… You can still pin a spot."), w);
        std::snprintf(buf, sizeof buf, "#%u     X %.1f     Y %.1f     Z %.1f", spot.row, spot.pos.x,
                      spot.pos.y, spot.pos.z);
        ui::sdf::label(c, x, y + 181 * s, 16, kDim, buf, w);
        ui::sdf::label(c, x, y + 241 * s, 16, kCyan,
                       spot.conditional ? xc2::ui::tr("此点有出现条件，可能受时间、天气或进度限制。",
                                                      "May depend on time, weather or story progress.")
                                        : xc2::ui::tr("此处可能采集到该物品，实际产出随机。",
                                                      "You may find this item here. Drops vary."),
                       w);
        ui::sdf::label(c, x, y + 277 * s, 15, kDim,
                       xc2::ui::tr("距离和高差为估算值，实际路线可能更远。",
                                   "Distances are estimates. The route may be longer."),
                       w);
        if (!tracking.empty())
            ui::sdf::label(c, x, y + 327 * s, 16, kGold, xc2::ui::tr("正在追踪   ", "Tracking   ") + tracking, w);
        button(l.action, xc2::ui::tr("钉选并导航  ›", "Pin and navigate  ›"), true);
    } else {
        const auto &lesson = book.lessons[selected];
        ui::sdf::label(c, x, y + 22 * s, 16, kCyan,
                       xc2::ui::tr("本篇战斗教学     /     第 ", "Battle lessons     /     Page ") + counter +
                           xc2::ui::tr(" 页", ""),
                       w);
        ui::sdf::label(c, x, y + 64 * s, 23, kGold, lesson.title, w);
        ui::sdf::prose(c, {x, y + 116 * s, w, r.h - 188 * s}, lesson.pages[page], ui::hub_english());
        button(l.action,
               page + 1 == pages() ? xc2::ui::tr("从头回顾", "Start over")
                                   : xc2::ui::tr("下一页  ›", "Next page  ›"),
               true);
    }
    button(l.prev, xc2::ui::tr("‹  上一", "‹ Prev"));
    button(l.next, xc2::ui::tr("下一  ›", "Next ›"));
}

}  // namespace xc2::guide::detail
