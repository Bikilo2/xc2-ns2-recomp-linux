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
enum class ItemKind : uint8_t {
    Accessory = 0,
    Chip = 1,
    AuxCore = 2,
    Crystal = 3,
    Collectible = 4,
    KeyItem = 5,
};
struct Landmark {
    Point pos;
    Text name;
};
struct Stats {
    uint8_t category{}; // 0..8 -> menu_enemy_category (1..9)
    uint16_t genus{};   // RSC_En.TypeGenus -> RSC_EnGenus -> btl_engenus_ms
    Text categoryName, genusName;
    uint8_t element{};  // 0=None, 1=Fire, 2=Water, 3=Wind, 4=Earth, 5=Electric, 6=Ice, 7=Light, 8=Dark
    uint8_t lvMin{}, lvMax{}, lvRand{};
    uint32_t hp{}, strength{}, ether{}, dex{}, agility{}, luck{};
    uint16_t critRate{}, guardRate{};
    int8_t rstPhys{}, rstEther{}; // signed % from RstPower / RstEther
    uint16_t rstCombo{}, ivdCombo{}; // bits 0..5 -> Knockback, Blowdown, Break, Topple, Launch, Smash
    uint16_t expRev{}, goldRev{}, wpRev{}, spRev{};
};
struct Drop {
    uint32_t itemId{};
    ItemKind kind{};
    Text name;
    uint16_t prob{}; // per-mille (e.g. 140 = 14.0%, 1000 = 100%)
    bool firstNamed{};
    bool isQuest{};
    bool isBonus{};
};
struct Site {
    uint32_t pop{};
    bool patrol{}, conditional{}, story{};
    uint32_t weather{}, time{}, scenarioMin{}, scenarioMax{}, condition{}, quest{};
    Evidence evidence{};
    uint32_t hash{};
    std::string key;
    std::optional<Point> spawn;
    std::vector<Point> route;
};
struct Entry {
    uint32_t config{}, book{}, level{}, map{}, pop{}, grave{};
    bool isUnique = true;
    bool torna{}, conditional{}, story{};
    uint32_t weather{}, time{}, scenarioMin{}, scenarioMax{}, condition{}, quest{};
    Text name, area;
    Stats stats;
    std::vector<Drop> drops;
    std::vector<Site> sites;
    Evidence fieldEvidence{}, graveEvidence{};
    bool patrol{};
    uint32_t fieldHash{}, graveHash{};
    std::string fieldKey, graveKey;
    std::string resource;
    std::string model, motion, headBone, centerBone;
    std::optional<Point> spawn, tomb;
    std::vector<Point> route;
};
struct DropSource {
    size_t entryIndex{};
    uint16_t prob{};
    bool firstNamed{};
    bool isQuest{};
    bool isBonus{};
};
struct DropEntry {
    uint32_t itemId{};
    ItemKind kind{};
    Text name;
    std::vector<DropSource> sources;
};
struct Index {
    std::vector<Entry> entries;
    std::vector<DropEntry> drops;
    std::array<Text, 9> categories;
    std::map<uint32_t, std::vector<Landmark>> landmarks;
    std::map<uint32_t, std::string> resources;
};

inline int8_t signed_i8(uint32_t v) {
    return static_cast<int8_t>(v & 0xFFu);
}

inline uint32_t scale_stat(uint32_t base, uint32_t param_rev, uint32_t arrange_rev) {
    const double p = param_rev ? (static_cast<double>(param_rev) / 1000.0) : 1.0;
    const double a = arrange_rev ? (static_cast<double>(arrange_rev) / 1000.0) : 1.0;
    const double val = static_cast<double>(base) * p * a;
    return val > 0.5 ? static_cast<uint32_t>(std::llround(val)) : 0u;
}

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

inline std::string site_identity(const Entry &e, uint32_t pop_id) {
    return std::to_string(e.map) + "/" + e.resource + (e.torna ? "/T/" : "/M/") + std::to_string(e.config) +
           "/" + std::to_string(pop_id);
}

inline void record_site_link(const Entry &e, Site &s) {
    if (s.spawn && valid(*s.spawn) &&
        (!s.patrol || (s.route.size() >= 2 && std::all_of(s.route.begin(), s.route.end(), valid) &&
                       !std::memcmp(&*s.spawn, &s.route.front(), sizeof(Point))))) {
        s.evidence = Evidence::Static;
        s.key = site_identity(e, s.pop);
        s.hash = s.patrol ? fingerprint(s.route) : fingerprint({&*s.spawn, 1});
    }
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

inline std::optional<Point> site_destination(const Entry &e, size_t site_idx, uint32_t live, bool torna,
                                             std::optional<RoutePick> pick = {}) {
    if (!live || live != e.map || e.torna != torna || !e.config || e.resource.empty() ||
        site_idx >= e.sites.size())
        return {};
    const auto &s = e.sites[site_idx];
    if (s.evidence < Evidence::Static || !s.pop || !s.spawn || !valid(*s.spawn) ||
        s.key != site_identity(e, s.pop))
        return {};
    if (!s.patrol) {
        if (!s.route.empty() || fingerprint({&*s.spawn, 1}) != s.hash)
            return {};
        return s.spawn;
    }
    if (!pick || s.route.size() < 2 || pick->segment >= s.route.size() - 1 ||
        !(pick->fraction >= 0 && pick->fraction <= 1) || fingerprint(s.route) != s.hash ||
        std::memcmp(&*s.spawn, &s.route.front(), sizeof(Point)))
        return {};
    return along(s.route[pick->segment], s.route[pick->segment + 1], pick->fraction);
}

inline void build_drop_index(Index &index) {
    std::map<uint32_t, DropEntry> by_item;
    for (size_t ei = 0; ei < index.entries.size(); ++ei) {
        const auto &e = index.entries[ei];
        for (const auto &d : e.drops) {
            if (!d.itemId)
                continue;
            auto &de = by_item[d.itemId];
            if (!de.itemId) {
                de.itemId = d.itemId;
                de.kind = d.kind;
                de.name = d.name;
            }
            // Merge duplicate slots of the same item on the same monster by keeping highest prob / flags.
            auto it = std::find_if(de.sources.begin(), de.sources.end(),
                                   [&](const DropSource &s) { return s.entryIndex == ei; });
            if (it != de.sources.end()) {
                it->prob = std::max(it->prob, d.prob);
                it->firstNamed = it->firstNamed || d.firstNamed;
                it->isQuest = it->isQuest || d.isQuest;
                it->isBonus = it->isBonus || d.isBonus;
            } else {
                de.sources.push_back({ei, d.prob, d.firstNamed, d.isQuest, d.isBonus});
            }
        }
    }
    index.drops.clear();
    index.drops.reserve(by_item.size());
    for (auto &[id, de] : by_item) {
        std::stable_sort(de.sources.begin(), de.sources.end(), [&](const DropSource &a, const DropSource &b) {
            if (a.prob != b.prob)
                return a.prob > b.prob;
            const auto &ea = index.entries[a.entryIndex];
            const auto &eb = index.entries[b.entryIndex];
            if (ea.isUnique != eb.isUnique)
                return ea.isUnique > eb.isUnique;
            return ea.level < eb.level;
        });
        index.drops.push_back(std::move(de));
    }
    std::stable_sort(index.drops.begin(), index.drops.end(), [](const DropEntry &a, const DropEntry &b) {
        if (a.kind != b.kind)
            return static_cast<uint8_t>(a.kind) < static_cast<uint8_t>(b.kind);
        return a.itemId < b.itemId;
    });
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
    Bytes common, gmk, ms_cn, ms_gb, blob;
    Table configs, params, param_tbl, param_rev, rsc_en, rsc_genus, maps, graves;
    Table drop_item, drop_quest;
    Table cn, en, areas_cn, areas_en, lm_cn, lm_en, cat_cn, cat_en, gen_cn, gen_en;
    if (!nav::read_archive_file("/bdat/common.bdat", common) ||
        !nav::read_archive_file("/bdat/common_gmk.bdat", gmk) || !configs.load(common, "CHR_EnArrange") ||
        !maps.load(common, "FLD_maplist") || !graves.load(gmk, "FLD_GravePopList") ||
        !nav::read_archive_file("/bdat/cn/common_ms.bdat", ms_cn) || !cn.load(ms_cn, "fld_enemyname") ||
        !areas_cn.load(ms_cn, "fld_mapinfo") ||
        !nav::read_archive_file("/bdat/gb/common_ms.bdat", ms_gb) || !en.load(ms_gb, "fld_enemyname") ||
        !areas_en.load(ms_gb, "fld_mapinfo"))
        return {};

    params.load(common, "CHR_EnParam");
    param_tbl.load(common, "CHR_EnParamTable");
    param_rev.load(common, "CHR_EnParam_Rev");
    rsc_en.load(common, "RSC_En");
    rsc_genus.load(common, "RSC_EnGenus");
    drop_item.load(common, "BTL_EnDropItem");
    drop_quest.load(common, "BTL_EnDropQuest");

    lm_cn.load(ms_cn, "fld_landmark");
    lm_en.load(ms_gb, "fld_landmark");
    cat_cn.load(ms_cn, "menu_enemy_category");
    cat_en.load(ms_gb, "menu_enemy_category");
    gen_cn.load(ms_cn, "btl_engenus_ms");
    gen_en.load(ms_gb, "btl_engenus_ms");

    for (uint32_t i = 0; i < 9; ++i) {
        if (i < cat_cn.count)
            index.categories[i].cn = plain(cat_cn.text(i, "name"));
        if (i < cat_en.count)
            index.categories[i].en = plain(cat_en.text(i, "name"));
    }

    // 7 audited item tables covering 100% of BTL_EnDropItem & BTL_EnDropQuest IDs (handover 330).
    struct ItemLookup {
        Table data, msg_cn, msg_gb;
        ItemKind kind{};
    };
    std::array<ItemLookup, 7> item_tables{};
    auto init_item = [&](size_t idx, const char *dt, const char *mt, ItemKind kind) {
        item_tables[idx].kind = kind;
        item_tables[idx].data.load(common, dt);
        item_tables[idx].msg_cn.load(ms_cn, mt);
        item_tables[idx].msg_gb.load(ms_gb, mt);
    };
    init_item(0, "ITM_PcEquip",        "itm_pcequip",      ItemKind::Accessory);
    init_item(1, "ITM_PcWpnChip",      "itm_pcwpnchip_ms", ItemKind::Chip);
    init_item(2, "ITM_Orb",            "itm_orb",          ItemKind::AuxCore);
    init_item(3, "ITM_OrbEquip",       "itm_orb",          ItemKind::AuxCore);
    init_item(4, "ITM_CrystalList",    "itm_crystal",      ItemKind::Crystal);
    init_item(5, "ITM_CollectionList", "itm_collection",   ItemKind::Collectible);
    init_item(6, "ITM_PreciousList",   "itm_precious",     ItemKind::KeyItem);

    auto resolve_item = [&](uint32_t iid, ItemKind &out_kind, Text &out_name) -> bool {
        if (!iid)
            return false;
        for (const auto &it : item_tables) {
            if (!it.data.count || iid < it.data.first || iid - it.data.first >= it.data.count)
                continue;
            const auto msg = it.data.number(iid - it.data.first, "Name");
            if (!msg)
                return false;
            out_kind = it.kind;
            out_name.cn = (msg >= it.msg_cn.first && msg - it.msg_cn.first < it.msg_cn.count)
                              ? plain(it.msg_cn.text(msg - it.msg_cn.first, "name"))
                              : std::string{};
            out_name.en = (msg >= it.msg_gb.first && msg - it.msg_gb.first < it.msg_gb.count)
                              ? plain(it.msg_gb.text(msg - it.msg_gb.first, "name"))
                              : std::string{};
            if (out_name.cn.empty())
                out_name.cn = out_name.en;
            if (out_name.en.empty())
                out_name.en = out_name.cn;
            return !out_name.cn.empty();
        }
        return false;
    };

    auto populate_meta = [&](Entry &e, uint32_t row) {
        e.level = configs.number(row, "Lv");
        e.book = configs.number(row, "BookID");
        e.stats.lvMin = static_cast<uint8_t>(configs.number(row, "LvMin"));
        e.stats.lvMax = static_cast<uint8_t>(configs.number(row, "LvMax"));
        e.stats.lvRand = static_cast<uint8_t>(configs.number(row, "LvRand"));
        e.stats.expRev = static_cast<uint16_t>(configs.number(row, "ExpRev"));
        e.stats.goldRev = static_cast<uint16_t>(configs.number(row, "GoldRev"));
        e.stats.wpRev = static_cast<uint16_t>(configs.number(row, "WPRev"));
        e.stats.spRev = static_cast<uint16_t>(configs.number(row, "SPRev"));

        const auto pid = configs.number(row, "ParamID");
        if (params.count && pid >= params.first && pid - params.first < params.count) {
            const auto prow = pid - params.first;
            e.stats.element = static_cast<uint8_t>(params.number(prow, "Atr"));
            e.stats.critRate = static_cast<uint16_t>(params.number(prow, "CriticalRate"));
            e.stats.guardRate = static_cast<uint16_t>(params.number(prow, "GuardRate"));
            e.stats.rstPhys = signed_i8(params.number(prow, "RstPower"));
            e.stats.rstEther = signed_i8(params.number(prow, "RstEther"));
            e.stats.rstCombo = static_cast<uint16_t>(params.number(prow, "RstFiCombo"));
            e.stats.ivdCombo = static_cast<uint16_t>(params.number(prow, "IvdFiCombo"));

            // Base stats from CHR_EnParamTable[Lv] * CHR_EnParam.*Rev * CHR_EnParam_Rev[ParamRev].*Rev
            if (param_tbl.count && e.level >= param_tbl.first && e.level - param_tbl.first < param_tbl.count) {
                const auto lrow = e.level - param_tbl.first;
                const auto prev_id = configs.number(row, "ParamRev");
                const bool has_rev =
                    param_rev.count && prev_id >= param_rev.first && prev_id - param_rev.first < param_rev.count;
                const auto rev_row = has_rev ? (prev_id - param_rev.first) : 0u;
                auto rev = [&](const char *col) -> uint32_t {
                    return has_rev ? param_rev.number(rev_row, col) : 1000u;
                };
                e.stats.hp = scale_stat(param_tbl.number(lrow, "HpMaxBase"),
                                        params.number(prow, "HpMaxRev"), rev("HpMaxRev"));
                e.stats.strength = scale_stat(param_tbl.number(lrow, "StrengthBase"),
                                              params.number(prow, "StrengthRev"), rev("StrengthRev"));
                e.stats.ether = scale_stat(param_tbl.number(lrow, "PowEtherBase"),
                                           params.number(prow, "PowEtherRev"), rev("PowEtherRev"));
                e.stats.dex = scale_stat(param_tbl.number(lrow, "DexBase"),
                                         params.number(prow, "DexRev"), rev("DexRev"));
                e.stats.agility = scale_stat(param_tbl.number(lrow, "AgilityBase"),
                                             params.number(prow, "AgilityRev"), rev("AgilityRev"));
                e.stats.luck = scale_stat(param_tbl.number(lrow, "LuckBase"),
                                          params.number(prow, "LuckRev"), rev("LuckRev"));
            }

            const auto rid = params.number(prow, "ResourceID");
            if (rsc_en.count && rid >= rsc_en.first && rid - rsc_en.first < rsc_en.count) {
                const auto rrow = rid - rsc_en.first;
                e.model = rsc_en.text(rrow, "Model");
                e.motion = rsc_en.text(rrow, "Motion");
                e.headBone = rsc_en.text(rrow, "SearchBaseBone");
                e.centerBone = rsc_en.text(rrow, "CenterBone");
                const auto tf = rsc_en.number(rrow, "TypeFamily");
                if (tf < 9) {
                    e.stats.category = static_cast<uint8_t>(tf);
                    e.stats.categoryName = index.categories[tf];
                }
                const auto tg = rsc_en.number(rrow, "TypeGenus");
                e.stats.genus = static_cast<uint16_t>(tg);
                if (rsc_genus.count && tg >= rsc_genus.first && tg - rsc_genus.first < rsc_genus.count) {
                    const auto gn = rsc_genus.number(tg - rsc_genus.first, "NAME");
                    if (gn >= gen_cn.first && gn - gen_cn.first < gen_cn.count)
                        e.stats.genusName.cn = plain(gen_cn.text(gn - gen_cn.first, "name"));
                    if (gn >= gen_en.first && gn - gen_en.first < gen_en.count)
                        e.stats.genusName.en = plain(gen_en.text(gn - gen_en.first, "name"));
                }
            }
        }

        // Audited drop tables (DropTableID, DropTableID3 -> BTL_EnDropItem; DropTableID2 -> BTL_EnDropQuest).
        auto add_drop_item_table = [&](uint32_t tid, bool bonus) {
            if (!drop_item.count || !tid || tid < drop_item.first || tid - drop_item.first >= drop_item.count)
                return;
            const auto drow = tid - drop_item.first;
            static constexpr const char *kItemCols[8] = {"ItemID1", "ItemID2", "ItemID3", "ItemID4",
                                                         "ItemID5", "ItemID6", "ItemID7", "ItemID8"};
            static constexpr const char *kProbCols[8] = {"DropProb1", "DropProb2", "DropProb3", "DropProb4",
                                                         "DropProb5", "DropProb6", "DropProb7", "DropProb8"};
            static constexpr const char *kFirstCols[8] = {"FirstNamed1", "FirstNamed2", "FirstNamed3", "FirstNamed4",
                                                          "FirstNamed5", "FirstNamed6", "FirstNamed7", "FirstNamed8"};
            for (int k = 0; k < 8; ++k) {
                const auto iid = drop_item.number(drow, kItemCols[k]);
                if (!iid)
                    continue;
                Drop d{};
                d.itemId = iid;
                d.prob = static_cast<uint16_t>(drop_item.number(drow, kProbCols[k]));
                d.firstNamed = drop_item.number(drow, kFirstCols[k]) != 0;
                d.isBonus = bonus;
                if (resolve_item(iid, d.kind, d.name))
                    e.drops.push_back(std::move(d));
            }
        };
        add_drop_item_table(configs.number(row, "DropTableID"), false);
        add_drop_item_table(configs.number(row, "DropTableID3"), true);
        const auto dt2 = configs.number(row, "DropTableID2");
        if (drop_quest.count && dt2 >= drop_quest.first && dt2 - drop_quest.first < drop_quest.count) {
            const auto drow = dt2 - drop_quest.first;
            static constexpr const char *kQItemCols[4] = {"ItemID1", "ItemID2", "ItemID3", "ItemID4"};
            static constexpr const char *kQProbCols[4] = {"DropProb1", "DropProb2", "DropProb3", "DropProb4"};
            for (int k = 0; k < 4; ++k) {
                const auto iid = drop_quest.number(drow, kQItemCols[k]);
                if (!iid)
                    continue;
                Drop d{};
                d.itemId = iid;
                d.prob = static_cast<uint16_t>(drop_quest.number(drow, kQProbCols[k]));
                d.isQuest = true;
                if (resolve_item(iid, d.kind, d.name))
                    e.drops.push_back(std::move(d));
            }
        }
    };

    std::map<uint32_t, Text> map_areas;
    for (uint32_t i = 0; i < maps.count; ++i) {
        auto res = maps.text(i, "resource");
        if (!res.empty() && res == maps.text(i, "select")) {
            const uint32_t mid = maps.first + i;
            index.resources.emplace(mid, res);
            const auto area_id = maps.number(i, "nameID");
            if (area_id) {
                Text a{
                    (area_id >= areas_cn.first && area_id - areas_cn.first < areas_cn.count)
                        ? plain(areas_cn.text(area_id - areas_cn.first, "name"))
                        : std::string{},
                    (area_id >= areas_en.first && area_id - areas_en.first < areas_en.count)
                        ? plain(areas_en.text(area_id - areas_en.first, "name"))
                        : std::string{},
                };
                if (!a.cn.empty() && !a.en.empty())
                    map_areas.emplace(mid, std::move(a));
            }
        }
    }

    std::map<uint32_t, std::vector<Entry>> zones;
    std::set<uint32_t> seen, repeated, torna_maps{52u, 53u};
    for (bool torna : {false, true}) {
        Table roster;
        if (!roster.load(common, torna ? "BTL_NamedListIra" : "BTL_NamedList"))
            return {};
        for (uint32_t i = 0; i < roster.count; ++i) {
            Entry e;
            e.isUnique = true;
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
            if (torna)
                torna_maps.insert(e.map);
            e.resource = index.resources.at(e.map);
            populate_meta(e, row);
            const auto msg = configs.number(row, "Name"), area = maps.number(e.map - maps.first, "nameID");
            e.name = {plain(cn.text(msg - cn.first, "name")), plain(en.text(msg - en.first, "name"))};
            e.area = {plain(areas_cn.text(area - areas_cn.first, "name")),
                      plain(areas_en.text(area - areas_en.first, "name"))};
            if (!e.name.cn.empty() && !e.name.en.empty())
                zones[e.map].push_back(std::move(e));
        }
    }

    // Ensure every regular named field map is also scanned for Normal Monsters & landmarks.
    for (const auto &[mid, area_name] : map_areas) {
        if (!zones.contains(mid))
            zones[mid];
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
        std::map<uint32_t, std::vector<uint32_t>> normal_rows;
        if (loaded) {
            for (uint32_t i = 0; i < pop.count; ++i) {
                std::set<uint32_t> row_seen;
                for (auto field : {"ene1ID", "ene2ID", "ene3ID", "ene4ID"}) {
                    const auto c = pop.number(i, field);
                    if (!c)
                        continue;
                    if (seen.contains(c)) {
                        rows[c].push_back(i);
                    } else if (row_seen.insert(c).second && c >= configs.first && c - configs.first < configs.count) {
                        normal_rows[c].push_back(i);
                    }
                }
            }
        }

        // 1. Unique Monsters (2A.2C, exact existing verification rules preserved).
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

        // 2. Normal Monsters (2A.2D: BookID > 0, ZoneID == map, bilingual name, >= 1 verified static LVLB site).
        const auto area_it = map_areas.find(id);
        if (loaded && area_it != map_areas.end()) {
            const bool is_torna = torna_maps.contains(id);
            for (const auto &[cfg_id, pop_indices] : normal_rows) {
                const auto row = cfg_id - configs.first;
                if ((configs.number(row, "Flag") & 1u) || configs.number(row, "BladeID"))
                    continue;
                if (!configs.number(row, "BookID") || configs.number(row, "ZoneID") != id)
                    continue;
                const auto msg = configs.number(row, "Name");
                if (!msg || msg < cn.first || msg - cn.first >= cn.count || msg < en.first ||
                    msg - en.first >= en.count)
                    continue;
                Text ename{plain(cn.text(msg - cn.first, "name")), plain(en.text(msg - en.first, "name"))};
                if (ename.cn.empty() || ename.en.empty())
                    continue;

                Entry e;
                e.isUnique = false;
                e.torna = is_torna;
                e.config = cfg_id;
                e.map = id;
                e.resource = res;
                e.name = std::move(ename);
                e.area = area_it->second;

                bool all_story = true;
                for (uint32_t pi : pop_indices) {
                    const auto key = pop.text(pi, "name");
                    auto oit = enemy.find(key);
                    if (oit == enemy.end())
                        continue;
                    Site s{};
                    s.pop = pop.first + pi;
                    s.scenarioMin = pop.number(pi, "ScenarioFlagMin");
                    s.scenarioMax = pop.number(pi, "ScenarioFlagMax");
                    s.condition = pop.number(pi, "Condition");
                    s.quest = pop.number(pi, "QuestFlag");
                    s.time = pop.number(pi, "POP_TIME");
                    s.weather = pop.number(pi, "popWeather");
                    s.story = s.scenarioMin || s.scenarioMax || s.condition || s.quest;
                    s.conditional = s.story || s.weather != 255 || s.time != 256;
                    s.spawn = oit->second.origin;
                    s.route = oit->second.route;
                    s.patrol = !s.route.empty();
                    record_site_link(e, s);
                    if (s.evidence >= Evidence::Static) {
                        if (!s.story)
                            all_story = false;
                        e.sites.push_back(std::move(s));
                    }
                }
                if (e.sites.empty())
                    continue;

                // Keep unconditional sites before story-gated ones so default site 0 is immediately accessible.
                std::stable_sort(e.sites.begin(), e.sites.end(), [](const Site &a, const Site &b) {
                    if (a.story != b.story)
                        return !a.story;
                    return a.pop < b.pop;
                });

                populate_meta(e, row);
                const auto &s0 = e.sites.front();
                e.pop = s0.pop;
                e.spawn = s0.spawn;
                e.route = s0.route;
                e.patrol = s0.patrol;
                e.time = s0.time;
                e.weather = s0.weather;
                e.scenarioMin = s0.scenarioMin;
                e.scenarioMax = s0.scenarioMax;
                e.condition = s0.condition;
                e.quest = s0.quest;
                e.story = all_story;
                e.conditional = s0.conditional;
                record_links(e);
                index.entries.push_back(std::move(e));
            }
        }
    }
    std::stable_sort(index.entries.begin(), index.entries.end(), [](const Entry &a, const Entry &b) {
        if (a.level != b.level)
            return a.level < b.level;
        if (a.isUnique != b.isUnique)
            return a.isUnique > b.isUnique;
        return a.config < b.config;
    });
    build_drop_index(index);
    return index;
}
} // namespace xc2::guide::world
