// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../xc2_nav_mesh.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace xc2::guide {
using Bytes = std::vector<uint8_t>;
using Point = nav::NavVec3;
struct Lesson {
    std::string title;
    std::vector<std::string> pages;
};
struct Spot {
    Point pos;
    uint32_t row;
    bool conditional;
};
struct Item {
    uint32_t id = 0;
    std::string name;
    std::vector<Spot> spots;
};
struct Book {
    std::string resource, area;
    std::vector<Lesson> lessons;
    std::vector<Item> items;
};

inline uint32_t word(const Bytes &b, size_t at) {
    uint32_t v = 0;
    if (at <= b.size() && b.size() - at >= 4)
        std::memcpy(&v, b.data() + at, 4);
    return v;
}

// Only recognize the two literal-push forms preceding tutorial text calls.
// No guest code is executed, including battle setup and control flow.
inline std::vector<uint32_t> page_ids(const Bytes &b) {
    if (b.size() < 64 || std::memcmp(b.data(), "SB  ", 4) || b[4] != 2)
        return {};
    const size_t code = word(b, 8), names = word(b, 12), pool = word(b, 16);
    if (code < 64 || code + 12 > names || names >= pool || pool + 8 > b.size())
        return {};
    const size_t end = code + 12 + word(b, code + 8);
    const size_t count = word(b, pool + 4);
    if (end > names || count > (b.size() - pool - 8) / 4)
        return {};
    std::vector<uint32_t> ids;
    for (size_t i = code + 13; i + 3 < end; ++i) {
        if ((b[i] != 1 && b[i] != 2) || b[i + 1] != 3 || b[i + 2] != 0x4d)
            continue;
        const uint8_t arg = b[i - 1];
        if (i >= code + 14 && b[i - 2] == 8) {
            if (arg >= count)
                return {};
            ids.push_back(word(b, pool + 8 + arg * 4));
        } else if (arg >= 3 && arg <= 7) {
            ids.push_back(arg - 1u);
        }
    }
    return ids;
}

inline std::string plain(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '[') {
            const auto end = s.find(']', i);
            if (end != std::string::npos) {
                auto tag = s.substr(i + 1, end - i - 1);
                if (tag.starts_with("ML:icon icon=")) {
                    const auto key = tag.substr(13);
                    out += "[" + key.substr(0, key.find(' ')) + "]";
                } else if (!tag.starts_with("System:") && !tag.starts_with("/System:")) {
                    out += s.substr(i, end + 1 - i);
                }
                i = end + 1;
                continue;
            }
        }
        if (s[i] != '\r')
            out += s[i];
        ++i;
    }
    return out;
}

inline std::map<std::string, Point> anchors(const Bytes &b) {
    if (b.size() < 32 || std::memcmp(b.data(), "LVLB", 4))
        return {};
    size_t xf = 0, info = 0, strings = 0, limit = 0, nx = 0, ni = 0;
    for (size_t off = 32; off + 32 <= b.size();) {
        const size_t len = word(b, off + 4), n = word(b, off + 12);
        if (len < 32 || len > b.size() - off)
            return {};
        const auto *tag = b.data() + off;
        if (!std::memcmp(tag, "XFRM", 4)) {
            if (xf || n > (len - 32) / 64)
                return {};
            xf = off + 32;
            nx = n;
        } else if (!std::memcmp(tag, "INFO", 4)) {
            if (info || n > (len - 32) / 16)
                return {};
            info = off + 32;
            ni = n;
        } else if (!std::memcmp(tag, "STRG", 4)) {
            if (strings)
                return {};
            strings = off + 32;
            limit = off + len;
        }
        off += len;
    }
    if (!xf || !info || !strings)
        return {};
    std::map<std::string, Point> result;
    std::set<std::string> seen;
    for (size_t j = 0; j < ni; ++j) {
        const size_t key = strings + word(b, info + j * 16), index = word(b, info + j * 16 + 8);
        if (key >= limit || key == strings || b[key - 1] || !b[key])
            continue;
        const auto *start = reinterpret_cast<const char *>(b.data() + key);
        const auto *end = static_cast<const char *>(std::memchr(start, 0, limit - key));
        if (!end)
            continue;
        std::string name(start, end);
        if (!seen.insert(name).second) {
            result.erase(name);
            continue;
        }
        if (index >= nx)
            continue;
        Point p{};
        static_assert(sizeof(p) == 12);
        std::memcpy(&p, b.data() + xf + index * 64, sizeof(p));
        if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z))
            result.emplace(name, p);
    }
    return result;
}

// Worker only. The archive is owned by the player; cache only the selected language and map.
inline Book load(const std::string &lang, std::string res, uint32_t map_id = 0) {
    Bytes ms, common, blob;
    Book out;
    if (!nav::read_archive_file("/bdat/" + lang + "/common_ms.bdat", ms) ||
        !nav::read_archive_file("/bdat/common.bdat", common))
        return out;
    nav::ArchiveTable names, data;
    if (res.empty() && map_id) {
        // Guest language tables can be unavailable during a transition.
        if (!data.load(common, "FLD_maplist"))
            return out;
        res = data.text(map_id - data.first, "resource");
        if (res.empty())
            return out;
    }
    out.resource = res;
    if (map_id && data.load(common, "FLD_maplist") && names.load(ms, "fld_mapinfo")) {
        const auto name_id = data.number(map_id - data.first, "nameID");
        out.area = names.text(name_id - names.first, "name");
    }
    if (res.empty()) {
        if (!names.load(ms, "menu_tutorial") || !data.load(common, "MNU_Tutorial"))
            return out;
        for (uint32_t i = 0; i < data.count; ++i) {
            const auto script = data.text(i, "script_file");
            if (!script.starts_with("tut_btl") || script.size() != 9 ||
                !nav::read_archive_file("/script/jp/" + script + ".sb", blob))
                continue;
            Lesson l;
            for (auto id : page_ids(blob)) {
                auto raw = names.text(id - names.first, "name");
                auto msg = plain(raw);
                if (msg.empty()) {
                    l.pages.clear();
                    break;
                }
                if (l.title.empty()) {
                    auto begin = raw.find("[System:Color");
                    if (begin != std::string::npos)
                        begin = raw.find(']', begin);
                    if (begin != std::string::npos) {
                        const auto end = raw.find("[/System:Color]", begin);
                        if (end != std::string::npos) {
                            auto title = plain(raw.substr(begin + 1, end - begin - 1));
                            if (title.find_first_of("[\n") == std::string::npos)
                                l.title = title;
                        }
                    }
                }
                l.pages.push_back(std::move(msg));
            }
            if (l.pages.empty())
                continue;
            if (l.title.empty())
                l.title = l.pages[0].substr(0, l.pages[0].find('\n'));
            // Short editorial navigation labels, independent of localized lesson text.
            if (lang == "gb") {
                static constexpr const char *topics[] = {"Targeting and drawing weapons",
                                                         "Auto-attack rhythm",
                                                         "Charging Arts",
                                                         "HP Potions",
                                                         "Enraged enemies",
                                                         "Driver and Blade Affinity",
                                                         "Charging Specials",
                                                         "Blade Combo routes",
                                                         "Chaining Specials",
                                                         "Blade Arts and buffs",
                                                         "Weaknesses and allies",
                                                         "Fire and water",
                                                         "Special levels",
                                                         "Responding to allies",
                                                         "Managing aggro",
                                                         "Combo finishers and seals",
                                                         "Level IV Specials",
                                                         "Focus attacks",
                                                         "From Break to Topple",
                                                         "Driver Combos",
                                                         "Chain Attacks and orbs",
                                                         "Max Affinity and Party Gauge",
                                                         "Joint Specials",
                                                         "Attack cancelling",
                                                         "Combo level reminder",
                                                         "Special battle tactics"};
                const auto num = data.first + i;
                if (num && num <= sizeof(topics) / sizeof(*topics))
                    l.title = topics[num - 1];
            } else if (lang == "cn") {
                static constexpr const char *topics[] = {
                    "锁定目标与拔刀",       "自动攻击的三段节奏",     "武技与充能",         "拾取回复瓶",
                    "敌人的愤怒状态",       "御刃者与异刃的牵绊",     "积累必杀技",         "异刃连击路线",
                    "衔接下一次必杀技",     "异刃武技与增益",         "属性弱点与队友支援", "火与水的连击",
                    "连击所需的必杀技等级", "响应队友的连击请求",     "仇恨与队伍分工",     "连击终结与封印",
                    "四级必杀技",           "切换目标与集中攻击",     "破防后接倒地",       "御刃者连击",
                    "连锁攻击与属性球",     "牵绊与队伍槽满时的强化", "三人必杀技",         "取消攻击的时机",
                    "连击等级再提示",       "特殊战斗中的必杀技"};
                const auto num = data.first + i;
                if (num && num <= sizeof(topics) / sizeof(*topics))
                    l.title = topics[num - 1];
            }
            l.title = script.substr(7) + "   " + l.title;
            out.lessons.push_back(std::move(l));
        }
        return out;
    }
    nav::ArchiveTable pop;
    if (!names.load(ms, "itm_collection") || !data.load(common, "ITM_CollectionList") ||
        !nav::read_archive_file("/bdat/common_gmk.bdat", blob) ||
        !pop.load(blob, res + "_FLD_CollectionPopList") ||
        !nav::read_archive_file("/gmk/" + res + "_collection.lvb", blob))
        return out;
    const auto points = anchors(blob);
    std::map<uint32_t, Item> items;
    for (uint32_t i = 0; i < pop.count; ++i) {
        auto it = points.find(pop.text(i, "name"));
        if (it == points.end())
            continue;
        std::set<uint32_t> seen;
        for (auto key : {"itm1ID", "itm2ID", "itm3ID", "itm4ID"}) {
            const auto id = pop.number(i, key);
            if (!id || !seen.insert(id).second)
                continue;
            const auto msg = data.number(id - data.first, "Name");
            if (!msg)
                continue;
            auto label = plain(names.text(msg - names.first, "name"));
            if (label.empty())
                continue;
            auto &item = items[id];
            item.id = id;
            item.name = std::move(label);
            item.spots.push_back(
                {it->second, pop.first + i,
                 pop.number(i, "Condition") || pop.number(i, "POP_TIME") || pop.number(i, "popWeather")});
        }
    }
    for (auto &entry : items)
        out.items.push_back(std::move(entry.second));
    return out;
}
} // namespace xc2::guide
