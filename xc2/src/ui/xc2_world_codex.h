// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "xc2_guide_data.h"
#include <array>
#include <optional>
#include <span>

namespace xc2::guide::world {
using Table = nav::ArchiveTable;
struct Text {
    std::string cn, en;
    const std::string &get(bool english) const { return english ? en : cn; }
};
enum class Target { Spawn, Patrol, Grave };
struct Entry {
    uint32_t config{}, book{}, level{}, map{}, pop{}, grave{};
    bool torna{}, conditional{}, story{};
    Text name, area;
    std::string resource;
    std::optional<Point> spawn, tomb;
    std::vector<Point> route;
};
struct Index {
    std::vector<Entry> entries;
    std::map<uint32_t, std::string> resources;
};

// FNV-1a over the local transform(s). A changed map or mod invalidates the
// observation even when its row numbers have not changed.
inline uint32_t fingerprint(std::span<const Point> points) {
    uint32_t h = 2166136261u;
    for (auto b : std::as_bytes(points))
        h = (h ^ std::to_integer<uint8_t>(b)) * 16777619u;
    return h;
}

// Only audited 3.0.1 object identities can produce destinations. Neither a
// roster entry nor a valid transform alone verifies an encounter.
inline std::optional<Point> destination(const Entry &e, Target t, uint32_t live) {
    if (live != 6 || e.map != live || e.torna || e.resource != "ma05a")
        return {};
    const bool first = e.config == 705 && e.pop == 5073 && e.grave == 3;
    const bool second = e.config == 707 && e.pop == 5170 && e.grave == 78;
    if (t == Target::Grave && (first || second) && e.tomb &&
        fingerprint({&*e.tomb, 1}) == (first ? 0xac098b73u : 0xf7a7135au))
        return e.tomb;
    if (t != Target::Patrol || !second || e.route.size() != 13 || fingerprint(e.route) != 0x889c5c65u)
        return {};
    // Observed after a rematch, on the segment between samples 7 and 8.
    // Never extrapolate the remainder of the route or infer a spawn.
    const auto a = e.route[6], b = e.route[7];
    constexpr float fraction = .35537f;
    return Point{std::lerp(a.x, b.x, fraction), std::lerp(a.y, b.y, fraction), std::lerp(a.z, b.z, fraction)};
}

struct Object {
    Point origin;
    std::vector<Point> route;
};
using Objects = std::map<std::string, Object>;

// LVLB chunk +20 is the first INFO row, not an offset into STRG.
// Non-enemy objects can share the file and string order is unrelated.
inline Objects objects(const Bytes &b, bool graves) {
    if (b.size() < 32 || std::memcmp(b.data(), "LVLB", 4))
        return {};
    struct Block {
        size_t data, count, first, stride, end;
    };
    std::map<std::string, Block> blocks;
    for (size_t off = 32; off < b.size();) {
        if (b.size() - off < 32)
            return {};
        const size_t len = word(b, off + 4), n = word(b, off + 12), stride = word(b, off + 16);
        if (len < 32 || len > b.size() - off || (stride && n > (len - 32) / stride))
            return {};
        if (!blocks
                 .emplace(std::string(reinterpret_cast<const char *>(b.data() + off), 4),
                          Block{off + 32, n, word(b, off + 20), stride, off + len})
                 .second)
            return {};
        off += len;
    }
    const auto info = blocks["INFO"], xf = blocks["XFRM"], paths = blocks["ENRP"];
    if (info.stride != 16 || xf.stride != 64 || !blocks.contains("STRG"))
        return {};
    const auto strings = blocks.at("STRG");
    auto points = anchors(b);
    Objects out;
    std::vector<bool> used(info.count);
    for (const auto &[tag, block] : blocks) {
        if (tag == "XFRM" || tag == "STRG" || tag == "INFO")
            continue;
        if (block.first > info.count || block.count > info.count - block.first)
            return {};
        for (size_t j = 0; j < block.count; ++j) {
            const size_t row = block.first + j;
            if (used[row])
                return {};
            used[row] = true;
            if (graves ? tag != "GRAV" : (tag != "ENEM" && tag != "RENM"))
                continue;
            const size_t key = strings.data + word(b, info.data + 16 * row);
            if (key <= strings.data || key >= strings.end || b[key - 1] || !b[key])
                continue;
            auto start = reinterpret_cast<const char *>(b.data() + key);
            auto end = static_cast<const char *>(std::memchr(start, 0, strings.end - key));
            if (!end || end == start)
                continue;
            std::string name(start, end);
            auto it = points.find(name);
            if (it == points.end())
                continue;
            Object obj{it->second, {}};
            if (tag == "RENM") {
                if (block.stride != 24 || paths.stride != 48)
                    return {};
                const auto lo = word(b, block.data + j * 24), hi = word(b, block.data + j * 24 + 4);
                if (lo >= hi || hi > paths.count)
                    continue;
                for (size_t i = lo; i < hi; ++i) {
                    Point p{};
                    std::memcpy(&p, b.data() + paths.data + 48 * i, sizeof p);
                    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
                        return {};
                    obj.route.push_back(p);
                }
                if (std::memcmp(&obj.origin, &obj.route.front(), sizeof(Point)))
                    continue;
            }
            out.emplace(std::move(name), std::move(obj));
        }
    }
    if (std::find(used.begin(), used.end(), false) != used.end())
        return {};
    return out;
}

inline Index load_index() {
    Index index;
    Bytes common, gmk, blob;
    Table configs, maps, graves, cn, en, areas_cn, areas_en;
    if (!nav::read_archive_file("/bdat/common.bdat", common) ||
        !nav::read_archive_file("/bdat/common_gmk.bdat", gmk) || !configs.load(common, "CHR_EnArrange") ||
        !maps.load(common, "FLD_maplist") || !graves.load(gmk, "FLD_GravePopList") ||
        !nav::read_archive_file("/bdat/cn/common_ms.bdat", blob) || !cn.load(blob, "fld_enemyname") ||
        !areas_cn.load(blob, "fld_mapinfo") || !nav::read_archive_file("/bdat/gb/common_ms.bdat", blob) ||
        !en.load(blob, "fld_enemyname") || !areas_en.load(blob, "fld_mapinfo"))
        return {};
    for (uint32_t i = 0; i < maps.count; ++i) {
        auto res = maps.text(i, "resource");
        if (!res.empty() && res == maps.text(i, "select"))
            index.resources.emplace(maps.first + i, res);
    }
    std::map<uint32_t, std::vector<Entry>> zones;
    std::set<uint32_t> seen;
    for (bool torna : {false, true}) {
        Table roster;
        if (!roster.load(common, torna ? "BTL_NamedListIra" : "BTL_NamedList"))
            return {};
        for (uint32_t i = 0; i < roster.count; ++i) {
            Entry e;
            e.torna = torna;
            e.config = roster.number(i, "EnemyID");
            const auto row = e.config - configs.first;
            if (row >= configs.count || !(configs.number(row, "Flag") & 1u) || configs.number(row, "BladeID"))
                continue;
            if (!seen.insert(e.config).second)
                return {};
            e.map = configs.number(row, "ZoneID");
            if (!index.resources.contains(e.map))
                continue;
            e.resource = index.resources.at(e.map);
            e.level = configs.number(row, "Lv");
            e.book = configs.number(row, "BookID");
            const auto msg = configs.number(row, "Name"), area = maps.number(e.map - maps.first, "nameID");
            e.name = {plain(cn.text(msg - cn.first, "name")), plain(en.text(msg - en.first, "name"))};
            e.area = {plain(areas_cn.text(area - areas_cn.first, "name")),
                      plain(areas_en.text(area - areas_en.first, "name"))};
            if (!e.name.cn.empty() && !e.name.en.empty())
                zones[e.map].push_back(std::move(e));
        }
    }
    for (auto &[id, entries] : zones) {
        const auto &res = index.resources.at(id);
        Table pop;
        const bool loaded = pop.load(gmk, res + "_FLD_EnemyPop");
        Objects enemy, tombs;
        if (loaded && nav::read_archive_file("/gmk/" + res + "_enemy.lvb", blob))
            enemy = objects(blob, false);
        if (loaded && nav::read_archive_file("/gmk/" + res + "_grave.lvb", blob))
            tombs = objects(blob, true);
        std::map<uint32_t, std::vector<uint32_t>> rows;
        if (loaded)
            for (uint32_t i = 0; i < pop.count; ++i)
                for (auto field : {"ene1ID", "ene2ID", "ene3ID", "ene4ID"})
                    if (auto c = pop.number(i, field); seen.contains(c))
                        rows[c].push_back(i);
        for (auto &e : entries) {
            e.story = true;
            if (rows[e.config].size() == 1) {
                const auto i = rows[e.config].front();
                e.pop = pop.first + i;
                e.story = pop.number(i, "ScenarioFlagMin") || pop.number(i, "ScenarioFlagMax") ||
                          pop.number(i, "Condition") || pop.number(i, "QuestFlag");
                e.conditional =
                    e.story || pop.number(i, "popWeather") != 255 || pop.number(i, "POP_TIME") != 256;
                if (auto it = enemy.find(pop.text(i, "name")); it != enemy.end()) {
                    e.spawn = it->second.origin;
                    e.route = it->second.route;
                }
                for (uint32_t j = 0; j < graves.count; ++j) {
                    if (graves.number(j, "en_popID") != e.pop)
                        continue;
                    auto it = tombs.find(graves.text(j, "name"));
                    if (it == tombs.end())
                        continue;
                    if (e.grave) {
                        e.grave = 0;
                        e.tomb.reset();
                        break;
                    }
                    e.grave = graves.first + j;
                    e.tomb = it->second.origin;
                }
            }
            index.entries.push_back(std::move(e));
        }
    }
    std::stable_sort(index.entries.begin(), index.entries.end(),
                     [](const Entry &a, const Entry &b) { return a.level < b.level; });
    return index;
}
} // namespace xc2::guide::world
