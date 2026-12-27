// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Included after the archive and affinity types in xc2_world_codex.h.
namespace xc2::guide::world {
struct InnBranch {
    uint32_t event{}, completed{};
    std::vector<uint32_t> checks;
};

// Read only the short, straight-line judge -> mark -> completed? -> event
// pattern in retail inn scripts. Never run scripts or infer from an event suffix.
inline std::vector<InnBranch> inn_branches(const Bytes &b) {
    if (b.size() < 64 || std::memcmp(b.data(), "SB  ", 4) || b[4] != 2)
        return {};
    const size_t code = word(b, 8), names = word(b, 12), pool = word(b, 16), funcs = word(b, 28);
    if (code < 64 || code + 12 > names || names > pool || pool + 8 > funcs || funcs + 12 > b.size())
        return {};
    const size_t start = code + 12, length = word(b, code + 8);
    const size_t count = word(b, pool + 4), n = word(b, funcs + 4);
    if (length > names - start || count > (funcs - pool - 8) / 4 || word(b, funcs + 8) != 20 || n < 4 ||
        n > (b.size() - funcs - 12) / 20)
        return {};
    auto number = [&](uint8_t i) { return i < count ? word(b, pool + 8 + 4 * i) : 0u; };
    struct Node {
        uint32_t next{}, fail{}, event{};
        std::vector<uint32_t> checks;
    };
    std::vector<Node> nodes(n);
    // Main, setup and node init precede the one-based numbered nodes.
    for (size_t i = 1; i + 2 < n; ++i) {
        const size_t row = funcs + 12 + 20 * (i + 2);
        const size_t lo = start + word(b, row + 12), hi = start + word(b, row + 16);
        if (hi >= start + length || hi < lo + 8 || b[hi] != 0x4b)
            continue;
        auto &node = nodes[i];
        if (b[hi - 8] == 8 && b[hi - 6] == 8 && number(b[hi - 5]) == 32 && b[hi - 4] == 3 && b[hi - 3] == 0x4d)
            node.event = number(b[hi - 7]);
        auto target = [&](size_t &p) -> uint32_t {
            if (p >= lo + 2 && b[p - 2] == 8) {
                p -= 2;
                return number(b[p + 1]);
            }
            if (p > lo && b[p - 1] >= 2 && b[p - 1] <= 7)
                return b[--p] - 1;
            return 0;
        };
        size_t p = hi;
        node.next = target(p);
        if (p > lo && b[p - 1] == 0x4b) {
            --p;
            node.fail = target(p);
        }
        for (size_t j = lo; j + 8 < hi; ++j) {
            if (b[j] == 8 && b[j + 2] == 8 && number(b[j + 3]) == 26 && b[j + 4] == 7 && b[j + 5] == 1 &&
                b[j + 6] == 2 && b[j + 7] == 0x4d)
                node.checks.push_back(number(b[j + 1]));
        }
    }
    std::vector<InnBranch> out;
    for (const auto &judge : nodes) {
        if (judge.checks.empty() || !judge.next || judge.next >= n)
            continue;
        const auto &mark = nodes[judge.next];
        if (!mark.next || mark.next >= n || !mark.checks.empty())
            continue;
        const auto &guard = nodes[mark.next];
        if (guard.checks.size() != 1 || !guard.fail || guard.fail >= n)
            continue;
        if (const auto event = nodes[guard.fail].event)
            out.push_back({event, guard.checks.front(), judge.checks});
    }
    return out;
}

inline void load_talks(Index &index, const Bytes &common, const Bytes &gmk, const Bytes &cn, const Bytes &en,
                       const std::map<uint32_t, Text> &areas) {
    Table talks, events, titles[2], lists, flags, story, party, chart, quest, shops, scripts, inns[2];
    if (!talks.load(gmk, "FLD_KizunaTalk") || !events.load(common, "EVT_listFev01") ||
        !lists.load(common, "FLD_ConditionList") || !flags.load(common, "FLD_ConditionFlag"))
        return;
    titles[0].load(cn, "fld_kizunatalktitle");
    titles[1].load(en, "fld_kizunatalktitle");
    story.load(common, "FLD_ConditionScenario");
    party.load(common, "FLD_ConditionPT");
    chart.load(common, "FLD_ConditionAchievement");
    quest.load(common, "FLD_ConditionQuest");
    shops.load(common, "MNU_ShopList");
    scripts.load(common, "EVT_listTlk01");
    inns[0].load(cn, "fld_shopname");
    inns[1].load(en, "fld_shopname");
    auto has = [](const Table &t, uint32_t id) { return id && id >= t.first && id - t.first < t.count; };
    auto num = [&](const Table &t, uint32_t id, const std::string &key) {
        return has(t, id) ? t.number(id - t.first, key.c_str()) : 0u;
    };
    auto text = [&](const Table &t, uint32_t id, const char *key) {
        return has(t, id) ? t.text(id - t.first, key) : std::string{};
    };
    auto label = [&](const Table *t, uint32_t id) {
        return Text{clean_msg_line(text(t[0], id, "name")), clean_msg_line(text(t[1], id, "name"))};
    };
    auto area = [&](uint32_t map) { return areas.contains(map) ? areas.at(map) : Text{}; };
    // Match the first directed field action selected by the route worker.
    Table settings, skills, skill_names[2], places[2];
    settings.load(common, "FLD_FieldSkillSetting");
    skills.load(common, "FLD_FieldSkillList");
    skill_names[0].load(cn, "fld_fieldskilltxt");
    skill_names[1].load(en, "fld_fieldskilltxt");
    places[0].load(cn, "fld_fieldskillplace");
    places[1].load(en, "fld_fieldskillplace");
    for (auto db : {"FLD_WarpGimmick", "FLD_JumpGimmick"}) {
        Table actions;
        if (!actions.load(gmk, db) && !actions.load(common, db))
            continue;
        for (unsigned i = 0; i < actions.count; ++i) {
            const auto id = actions.number(i, "FSID");
            auto desc = label(places, num(settings, id, "Name"));
            for (std::string slot : {"1", "2"}) {
                auto skill = num(settings, id, "FieldSkillID" + slot);
                auto level = num(settings, id, "FieldSkillLevel" + slot);
                auto name = label(skill_names, num(skills, skill, "Name"));
                if (!level || name.cn.empty() || name.en.empty())
                    continue;
                auto suffix = " Lv." + std::to_string(level);
                desc.cn += "  ·  " + name.cn + suffix;
                desc.en += "  ·  " + name.en + suffix;
            }
            if (!desc.cn.empty() && !desc.en.empty())
                index.talk_actions.emplace(actions.text(i, "name"), std::move(desc));
        }
    }
    Table normal, blade, normal_names[2], blade_names[2];
    normal.load(common, "FLD_QuestListNormal");
    blade.load(common, "FLD_QuestListBlade");
    normal_names[0].load(cn, "fld_quest_normal");
    normal_names[1].load(en, "fld_quest_normal");
    blade_names[0].load(cn, "fld_quest_blade");
    blade_names[1].load(en, "fld_quest_blade");
    std::map<uint32_t, Objects> points;
    Bytes blob;
    for (uint32_t i = 0; i < talks.count; ++i) {
        Talk t{};
        t.id = talks.first + i;
        t.event = talks.number(i, "EventID");
        const auto list = talks.number(i, "ConditionID");
        const auto key = talks.text(i, "name");
        if (!list || !t.event || !talks.number(i, "Title") || !key.starts_with("kizuna_") ||
            text(events, t.event, "evtName") != "kizunatalk" + key.substr(7))
            continue;
        t.name = label(titles, talks.number(i, "Title"));
        for (auto *s : {&t.name.cn, &t.name.en})
            if (auto p = s->find("[ML:Dash ]"); p != std::string::npos)
                s->replace(p, 10, "—");
        const auto map = num(events, t.event, "zoneID");
        if (index.resources.contains(map)) {
            if (!points.contains(map)) {
                auto &set = points[map];
                if (nav::read_archive_file("/gmk/" + index.resources.at(map) + "_kizuna_talk.lvb", blob))
                    set = objects(blob, false, nullptr, "KZNT");
            }
            if (points[map].contains(key))
                t.final = {map, points[map].at(key).origin, area(map)};
        }
        index.talks.push_back(std::move(t));
    }
    auto gates = [&](Talk &t, uint32_t list, std::vector<TalkGate> &out) {
        if (!list)
            return;
        if (!has(lists, list) || num(lists, list, "Premise"))
            out.push_back({});
        for (int j = 1; j <= 8; ++j) {
            const auto suffix = std::to_string(j);
            auto type = num(lists, list, "ConditionType" + suffix), ref = num(lists, list, "Condition" + suffix);
            if (!type && !ref)
                continue;
            TalkGate g{type, ref};
            if (type == 4 && num(flags, ref, "FlagType") == 2 && num(flags, ref, "FlagID") == t.id &&
                num(flags, ref, "FlagMax") == 1 && num(flags, ref, "FlagMin") <= 1 && &out == &t.appearance) {
                t.checked = true;
                t.staged = num(flags, ref, "FlagMin") == 1;
                continue;
            }
            if (type == 1) {
                g.low = num(story, ref, "ScenarioMin");
                g.high = num(story, ref, "ScenarioMax");
                g.except_low = num(story, ref, "NotScenarioMin");
                g.except_high = num(story, ref, "NotScenarioMax");
            } else if (type == 6) {
                g.id = num(party, ref, "PCID1");
                g.low = num(party, ref, "Category");
                if (g.id)
                    t.people.insert(g.id);
            } else if (type == 9) {
                g.id = num(chart, ref, "AchievementSetID");
                g.low = num(chart, ref, "Value");
            } else if (type == 2) {
                g.id = num(quest, ref, "QuestFlag1");
                g.low = num(quest, ref, "QuestFlagMin1");
                g.high = num(quest, ref, "QuestFlagMax1");
                const bool special = has(blade, g.id);
                g.name =
                    label(special ? blade_names : normal_names, num(special ? blade : normal, g.id, "QuestTitle"));
                g.quest_flag = num(special ? blade : normal, g.id, "FlagPRT");
            }
            out.push_back(g);
        }
    };
    for (auto &t : index.talks) {
        gates(t, num(talks, t.id, "ConditionID"), t.appearance);
        gates(t, num(talks, t.id, "EVCondition"), t.interaction);
        for (size_t j = 0; j < index.affinity.rows.size(); ++j) {
            const auto &row = index.affinity.rows[j];
            if (std::any_of(row.gates.begin(), row.gates.end(), [&](const auto &g) { return g.talk == t.id; }))
                t.nodes.push_back(j);
        }
    }
    std::set<uint32_t> seen;
    for (const auto &[map, res] : index.resources) {
        Table npc;
        if (!npc.load(gmk, res + "_FLD_NpcPop"))
            continue;
        Objects actors;
        for (uint32_t i = 0; i < npc.count; ++i) {
            const auto shop = npc.number(i, "ShopID"), script = npc.number(i, "EventID");
            if (!script || num(shops, shop, "ShopType") != 2 || seen.contains(script))
                continue;
            const auto file = text(scripts, script, "evtName");
            if (!file.starts_with("tlk") || file.find_first_not_of("0123456789", 3) != std::string::npos ||
                !nav::read_archive_file("/script/jp/" + file + ".sb", blob))
                continue;
            const auto branches = inn_branches(blob);
            if (branches.empty())
                continue;
            if (actors.empty() && nav::read_archive_file("/gmk/" + res + "_npc.lvb", blob))
                actors = objects(blob, false, nullptr, std::string_view("NPC\0", 4));
            const auto actor = actors.find(npc.text(i, "name"));
            if (actor == actors.end())
                continue;
            seen.insert(script);
            for (const auto &b : branches) {
                const auto f = num(lists, b.completed, "Condition1");
                if (num(lists, b.completed, "ConditionType1") != 4 || num(flags, f, "FlagType") != 2 ||
                    num(flags, f, "FlagMin") != 2 || num(flags, f, "FlagMax") != 2 ||
                    num(events, b.event, "zoneID") != map)
                    continue;
                for (auto &t : index.talks) {
                    if (num(flags, f, "FlagID") != t.id)
                        continue;
                    const TalkSite site{map, actor->second.origin, area(map),
                                        label(inns, num(shops, shop, "Name"))};
                    if (t.staged &&
                        text(events, b.event, "evtName") == "kizunainn" + text(talks, t.id, "name").substr(7))
                        t.first = site;
                    else if (!t.final.map && t.event == b.event)
                        t.final = site;
                    else
                        continue;
                    for (auto id : b.checks)
                        gates(t, id, t.before);
                }
            }
        }
    }
}
} // namespace xc2::guide::world
