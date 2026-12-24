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
enum class Evidence { Missing, Ambiguous, Invalid, Static, Observed };
struct Landmark {
    Point pos;
    Text name;
};
struct Entry {
    uint32_t config{}, book{}, level{}, map{}, pop{}, grave{};
    bool torna{}, conditional{}, story{};
    uint32_t weather{}, time{}, scenarioMin{}, scenarioMax{}, condition{}, quest{};
    Text name, area;
    Evidence fieldEvidence{}, graveEvidence{};
    bool patrol{};
    uint32_t fieldHash{}, graveHash{};
    std::string fieldKey, graveKey;
    std::string resource;
    std::string model, motion, headBone, centerBone;
    std::optional<Point> spawn, tomb;
    std::vector<Point> route;
};
struct Index {
    std::vector<Entry> entries;
    std::map<uint32_t, std::vector<Landmark>> landmarks;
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

inline bool valid(Point p) {
    return std::abs(p.x) < 100000 && std::abs(p.y) < 100000 && std::abs(p.z) < 100000;
}

// Keep observation provenance separate from permission to pin. The old
// patrol observation applies to one rematch segment only, never the route.
inline bool observed_segment(const Entry &e, size_t segment) {
    return e.map == 6 && !e.torna && e.resource == "ma05a" && e.config == 707 && e.pop == 5170 &&
           e.grave == 78 && segment == 6 && e.route.size() == 13 && fingerprint(e.route) == 0x889c5c65u;
}

inline std::string identity(const Entry &e) {
    return std::to_string(e.map) + "/" + e.resource + (e.torna ? "/T/" : "/M/") + std::to_string(e.config) +
           "/" + std::to_string(e.pop);
}

inline void record_links(Entry &e) {
    if (e.spawn && valid(*e.spawn) &&
        (!e.patrol || (e.route.size() >= 2 && std::all_of(e.route.begin(), e.route.end(), valid) &&
                       !std::memcmp(&*e.spawn, &e.route.front(), sizeof(Point))))) {
        e.fieldEvidence = Evidence::Static;
        e.fieldKey = identity(e);
        e.fieldHash = e.patrol ? fingerprint(e.route) : fingerprint({&*e.spawn, 1});
    }
    if (e.grave && e.tomb && valid(*e.tomb)) {
        e.graveKey = identity(e) + "/" + std::to_string(e.grave);
        e.graveHash = fingerprint({&*e.tomb, 1});
        const bool observed =
            e.map == 6 && !e.torna && e.resource == "ma05a" &&
            ((e.config == 705 && e.pop == 5073 && e.grave == 3 && e.graveHash == 0xac098b73u) ||
             (e.config == 707 && e.pop == 5170 && e.grave == 78 && e.graveHash == 0xf7a7135au));
        e.graveEvidence = observed ? Evidence::Observed : Evidence::Static;
    }
}

struct RoutePick {
    size_t segment{};
    float fraction{};
};
inline Point along(Point a, Point b, float t) {
    return {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t), std::lerp(a.z, b.z, t)};
}
inline std::optional<Point> destination(const Entry &e, Target t, uint32_t live, bool torna,
                                        std::optional<RoutePick> pick = {}) {
    if (!live || live != e.map || e.torna != torna || !e.config || !e.pop || e.resource.empty())
        return {};
    if (t == Target::Grave) {
        if (e.graveEvidence < Evidence::Static || !e.grave || !e.tomb || !valid(*e.tomb) ||
            e.graveKey != identity(e) + "/" + std::to_string(e.grave) ||
            fingerprint({&*e.tomb, 1}) != e.graveHash)
            return {};
        return e.tomb;
    }
    if (e.fieldEvidence < Evidence::Static || !e.spawn || !valid(*e.spawn) || e.fieldKey != identity(e))
        return {};
    if (t == Target::Spawn && !e.patrol && e.route.empty() && fingerprint({&*e.spawn, 1}) == e.fieldHash)
        return e.spawn;
    if (t != Target::Patrol || !e.patrol || !pick || e.route.size() < 2 ||
        pick->segment >= e.route.size() - 1 || !(pick->fraction >= 0 && pick->fraction <= 1) ||
        fingerprint(e.route) != e.fieldHash || std::memcmp(&*e.spawn, &e.route.front(), sizeof(Point)))
        return {};
    return along(e.route[pick->segment], e.route[pick->segment + 1], pick->fraction);
}

// Sort projections and endpoints together. A disconnected projection should
// not hide an accessible endpoint on the same segment.
inline std::vector<RoutePick> choices(const std::vector<Point> &route, Point player) {
    std::vector<std::pair<float, RoutePick>> ranked;
    if (!valid(player))
        return {};
    for (size_t i = 0; i + 1 < route.size(); ++i) {
        const auto a = route[i], b = route[i + 1];
        if (!valid(a) || !valid(b))
            return {};
        const float dx = b.x - a.x, dz = b.z - a.z, dy = b.y - a.y;
        const float len = dx * dx + dz * dz;
        const float t = len > .0001f ? ((player.x - a.x) * dx + (player.z - a.z) * dz) / len
                                     : (std::abs(dy) > .001f ? (player.y - a.y) / dy : 0.f);
        auto add = [&](float f) {
            auto p = along(a, b, f);
            const float h = p.y - player.y;
            ranked.push_back({std::hypot(p.x - player.x, p.z - player.z) + 2 * std::abs(h), {i, f}});
        };
        if (!i)
            add(0);
        if (t > 0 && t < 1)
            add(t);
        // A long span can cross a walkable strip even when both ends and
        // the closest projection are out over water or on another floor.
        const int steps = std::clamp(int(std::ceil(std::sqrt(len) / 10.f)), 1, 64);
        for (int j = 1; j < steps; ++j)
            add(float(j) / steps);
        add(1);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](auto &a, auto &b) { return a.first < b.first; });
    std::vector<RoutePick> out;
    for (auto &v : ranked)
        out.push_back(v.second);
    return out;
}

struct Object {
    Point origin;
    std::vector<Point> route;
};
using Objects = std::map<std::string, Object>;

// LVLB chunk +20 is the first INFO row, not an offset into STRG.
// Non-enemy objects can share the file and string order is unrelated.
inline Objects objects(const Bytes &b, bool graves, std::map<std::string, Evidence> *issues = nullptr) {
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
    std::set<std::string> names;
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
            const size_t key = strings.data + word(b, info.data + 16 * row);
            if (key <= strings.data || key >= strings.end || b[key - 1] || !b[key])
                continue;
            auto start = reinterpret_cast<const char *>(b.data() + key);
            auto end = static_cast<const char *>(std::memchr(start, 0, strings.end - key));
            if (!end || end == start)
                continue;
            std::string name(start, end);
            if (!names.insert(name).second) {
                out.erase(name);
                if (issues)
                    (*issues)[name] = Evidence::Ambiguous;
                continue;
            }
            if (issues)
                (*issues)[name] = Evidence::Invalid;
            if (graves ? tag != "GRAV" : (tag != "ENEM" && tag != "RENM"))
                continue;
            const size_t transform = word(b, info.data + 16 * row + 8);
            if (transform >= xf.count)
                continue;
            Object obj{};
            std::memcpy(&obj.origin, b.data() + xf.data + 64 * transform, sizeof(Point));
            if (!valid(obj.origin))
                continue;
            if (tag == "RENM") {
                if (block.stride != 24 || paths.stride != 48)
                    continue;
                const auto lo = word(b, block.data + j * 24), hi = word(b, block.data + j * 24 + 4);
                if (lo >= hi || hi > paths.count || hi - lo < 2)
                    continue;
                for (size_t i = lo; i < hi; ++i) {
                    Point p{};
                    std::memcpy(&p, b.data() + paths.data + 48 * i, sizeof p);
                    if (!valid(p))
                        break;
                    obj.route.push_back(p);
                }
                if (obj.route.size() != hi - lo ||
                    std::memcmp(&obj.origin, &obj.route.front(), sizeof(Point)))
                    continue;
            }
            if (issues)
                issues->erase(name);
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
    Table configs, params, rsc_en, maps, graves, cn, en, areas_cn, areas_en, lm_cn, lm_en;
    if (!nav::read_archive_file("/bdat/common.bdat", common) ||
        !nav::read_archive_file("/bdat/common_gmk.bdat", gmk) || !configs.load(common, "CHR_EnArrange") ||
        !maps.load(common, "FLD_maplist") || !graves.load(gmk, "FLD_GravePopList") ||
        !nav::read_archive_file("/bdat/cn/common_ms.bdat", blob) || !cn.load(blob, "fld_enemyname") ||
        !areas_cn.load(blob, "fld_mapinfo"))
        return {};
    params.load(common, "CHR_EnParam");
    rsc_en.load(common, "RSC_En");
    lm_cn.load(blob, "fld_landmark");
    if (!nav::read_archive_file("/bdat/gb/common_ms.bdat", blob) || !en.load(blob, "fld_enemyname") ||
        !areas_en.load(blob, "fld_mapinfo"))
        return {};
    lm_en.load(blob, "fld_landmark");
    for (uint32_t i = 0; i < maps.count; ++i) {
        auto res = maps.text(i, "resource");
        if (!res.empty() && res == maps.text(i, "select"))
            index.resources.emplace(maps.first + i, res);
    }

    std::map<uint32_t, std::vector<Entry>> zones;
    std::set<uint32_t> seen, repeated;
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
            if (!seen.insert(e.config).second) {
                repeated.insert(e.config);
                continue;
            }
            e.map = configs.number(row, "ZoneID");
            if (!index.resources.contains(e.map))
                continue;
            e.resource = index.resources.at(e.map);
            e.level = configs.number(row, "Lv");
            e.book = configs.number(row, "BookID");
            if (params.count && rsc_en.count) {
                const auto pid = configs.number(row, "ParamID");
                if (pid >= params.first && pid - params.first < params.count) {
                    const auto rid = params.number(pid - params.first, "ResourceID");
                    if (rid >= rsc_en.first && rid - rsc_en.first < rsc_en.count) {
                        const auto rrow = rid - rsc_en.first;
                        e.model = rsc_en.text(rrow, "Model");
                        e.motion = rsc_en.text(rrow, "Motion");
                        e.headBone = rsc_en.text(rrow, "SearchBaseBone");
                        e.centerBone = rsc_en.text(rrow, "CenterBone");
                    }
                }
            }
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
        Table lm;
        if (lm.load(gmk, res + "_FLD_LandmarkPop") &&
            nav::read_archive_file("/gmk/" + res + "_landmark.lvb", blob)) {
            const auto points = anchors(blob);
            for (uint32_t i = 0; i < lm.count; ++i) {
                const auto msg = lm.number(i, "MSGID");
                auto it = points.find(lm.text(i, "name"));
                if (!msg || lm.number(i, "category") > 1 || it == points.end() || !valid(it->second))
                    continue;
                Text label{plain(lm_cn.text(msg - lm_cn.first, "name")),
                           plain(lm_en.text(msg - lm_en.first, "name"))};
                if (!label.cn.empty() && !label.en.empty())
                    index.landmarks[id].push_back({it->second, std::move(label)});
            }
        }
        Table pop;
        std::map<std::string, Evidence> fieldIssues, graveIssues;
        const bool loaded = pop.load(gmk, res + "_FLD_EnemyPop");
        Objects enemy, tombs;
        if (loaded && nav::read_archive_file("/gmk/" + res + "_enemy.lvb", blob))
            enemy = objects(blob, false, &fieldIssues);
        if (loaded && nav::read_archive_file("/gmk/" + res + "_grave.lvb", blob))
            tombs = objects(blob, true, &graveIssues);
        std::map<uint32_t, std::vector<uint32_t>> rows;
        if (loaded)
            for (uint32_t i = 0; i < pop.count; ++i)
                for (auto field : {"ene1ID", "ene2ID", "ene3ID", "ene4ID"})
                    if (auto c = pop.number(i, field); seen.contains(c))
                        rows[c].push_back(i);
        for (auto &e : entries) {
            e.story = true;
            if (repeated.contains(e.config) || rows[e.config].size() > 1) {
                e.fieldEvidence = e.graveEvidence = Evidence::Ambiguous;
            } else if (rows[e.config].size() == 1) {
                const auto i = rows[e.config].front();
                e.pop = pop.first + i;
                e.scenarioMin = pop.number(i, "ScenarioFlagMin");
                e.scenarioMax = pop.number(i, "ScenarioFlagMax");
                e.condition = pop.number(i, "Condition");
                e.quest = pop.number(i, "QuestFlag");
                e.time = pop.number(i, "POP_TIME");
                e.weather = pop.number(i, "popWeather");
                e.story = e.scenarioMin || e.scenarioMax || e.condition || e.quest;
                e.conditional = e.story || e.weather != 255 || e.time != 256;
                const auto key = pop.text(i, "name");
                e.fieldEvidence = fieldIssues[key];
                if (auto it = enemy.find(key); it != enemy.end()) {
                    e.spawn = it->second.origin;
                    e.route = it->second.route;
                    e.patrol = !e.route.empty();
                }
                unsigned matches = 0;
                for (uint32_t j = 0; j < graves.count; ++j) {
                    if (graves.number(j, "en_popID") != e.pop)
                        continue;
                    auto keyName = graves.text(j, "name");
                    auto it = tombs.find(keyName);
                    if (it == tombs.end() && !graveIssues.contains(keyName))
                        continue;
                    if (++matches > 1) {
                        e.graveEvidence = Evidence::Ambiguous;
                        e.grave = 0;
                        e.tomb.reset();
                        break;
                    }
                    if (it == tombs.end()) {
                        e.graveEvidence = graveIssues.at(keyName);
                        continue;
                    }
                    e.grave = graves.first + j;
                    e.tomb = it->second.origin;
                }
                record_links(e);
            }
            index.entries.push_back(std::move(e));
        }
    }
    std::stable_sort(index.entries.begin(), index.entries.end(),
                     [](const Entry &a, const Entry &b) { return a.level < b.level; });
    return index;
}
} // namespace xc2::guide::world
