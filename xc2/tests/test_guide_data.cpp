// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic host tests, no game archive required.
#include "../src/ui/xc2_world_codex.h"
#include <cassert>
#include <cstdio>
#include <limits>

using namespace xc2::guide;

static void set(Bytes &b, size_t at, uint32_t value) {
    std::memcpy(b.data() + at, &value, 4);
}

static void test_world() {
    Bytes b(32);
    std::memcpy(b.data(), "LVLB", 4);
    auto chunk = [&](const char *tag, uint32_t count, uint32_t stride, uint32_t first, uint32_t bytes) {
        const size_t at = b.size();
        b.resize(at + 32 + bytes);
        std::memcpy(b.data() + at, tag, 4);
        set(b, at + 4, 32 + bytes);
        set(b, at + 12, count);
        set(b, at + 16, stride);
        set(b, at + 20, first);
        return at + 32;
    };
    const Point start{1, 2, 3}, end{7, 8, 9};
    const auto xf = chunk("XFRM", 2, 64, 0, 128);
    std::memcpy(b.data() + xf, &start, sizeof start);
    const auto info = chunk("INFO", 4, 16, 0, 64);
    set(b, info, 3);
    set(b, info + 8, 1);
    set(b, info + 16, 1);
    const auto other = chunk("BTLC", 1, 2, 0, 2);
    const auto route = chunk("RENM", 1, 24, 1, 24);
    set(b, route + 4, 2);
    const auto pts = chunk("ENRP", 2, 48, 2, 96);
    std::memcpy(b.data() + pts, &start, sizeof start);
    std::memcpy(b.data() + pts + 48, &end, sizeof end);
    const auto strings = chunk("STRG", 3, 0, 0, 5);
    b[strings + 1] = 'r';
    b[strings + 3] = 'g';
    auto enemies = world::objects(b, false);
    assert(enemies.size() == 1 && enemies.at("r").route.size() == 2);
    assert(enemies.at("r").route[1].z == 9);
    assert(world::objects(b, true).empty());
    std::memcpy(b.data() + other - 32, "GRAV", 4);
    assert(world::objects(b, true).contains("g"));
    set(b, route + 4, 3);
    assert(world::objects(b, false).empty());
    set(b, route + 4, 2);
    set(b, info, 1);
    assert(world::objects(b, false).empty());
    set(b, info, 3);
    set(b, info + 24, 1);
    assert(world::objects(b, false).empty());
    set(b, info + 24, 0);
    set(b, route - 12, 0);
    assert(world::objects(b, false).empty());
    set(b, route - 12, 1);
    b.resize(strings - 32);
    assert(world::objects(b, false).empty());

    world::Entry unverified{};
    unverified.map = 6;
    unverified.resource = "ma05a";
    unverified.config = 707;
    unverified.pop = 5170;
    unverified.grave = 78;
    unverified.route.assign(13, start);
    unverified.tomb = end;
    for (auto type : {world::Target::Spawn, world::Target::Patrol, world::Target::Grave}) {
        assert(!world::destination(unverified, type, 6, false));
        assert(!world::destination(unverified, type, 7, false));
    }
    using namespace world;
    auto e = unverified;
    e.spawn = start;
    e.route.clear();
    record_links(e);
    assert(destination(e, Target::Spawn, 6, false));
    assert(destination(e, Target::Grave, 6, false));
    assert(!destination(e, Target::Spawn, 6, true));
    assert(!destination(e, Target::Patrol, 6, false, RoutePick{}));
    e.tomb->y += 1;
    assert(!destination(e, Target::Grave, 6, false));
    assert(destination(e, Target::Spawn, 6, false));
    e.pop++;
    assert(!destination(e, Target::Spawn, 6, false));

    e.patrol = true;
    e.torna = true;
    e.route = {start, {51,2,3}, {51,2,53}, {51,30,53}};
    record_links(e);
    auto picks = choices(e.route, {52,2,40});
    assert(!picks.empty() && picks.front().segment == 1);
    auto point = destination(e, Target::Patrol, 6, true, picks.front());
    assert(point && std::abs(point->z - 40) < .01f);
    assert(!destination(e, Target::Spawn, 6, true));
    assert(!destination(e, Target::Patrol, 6, false, picks.front()));
    assert(!destination(e, Target::Patrol, 6, true));
    assert(!destination(e, Target::Patrol, 6, true, RoutePick{3,0}));
    assert(!destination(e, Target::Patrol, 6, true, RoutePick{0,1.5f}));
    assert(!destination(e, Target::Patrol, 6, true, RoutePick{0,std::numeric_limits<float>::quiet_NaN()}));
    e.route[2].x = std::numeric_limits<float>::infinity();
    assert(!destination(e, Target::Patrol, 6, true, picks.front()));
    assert(choices(e.route, start).empty());
    assert(destination(e, Target::Grave, 6, true));

    // Phase 2: stats scaling, signed resistances, multi-site normal monster navigation & reverse drop index
    assert(signed_i8(0) == 0);
    assert(signed_i8(15) == 15);
    assert(signed_i8(246) == -10);
    assert(signed_i8(206) == -50);
    assert(scale_stat(241400, 2520, 5000) == 3041640u);
    assert(scale_stat(2500, 200, 1000) == 500u);
    assert(scale_stat(10250, 2320, 2500) == 59450u);

    world::Entry norm{};
    norm.isUnique = false;
    norm.map = 6;
    norm.torna = false;
    norm.resource = "ma05a";
    norm.config = 674;
    norm.level = 4;
    world::Site s0{};
    s0.pop = 5035;
    s0.spawn = Point{10, 20, 30};
    record_site_link(norm, s0);
    world::Site s1{};
    s1.pop = 5212;
    s1.patrol = true;
    s1.spawn = Point{100, 0, 0};
    s1.route = {Point{100, 0, 0}, Point{120, 0, 0}};
    record_site_link(norm, s1);
    norm.sites = {s0, s1};
    assert(site_destination(norm, 0, 6, false).has_value());
    assert(!site_destination(norm, 0, 6, true).has_value());
    assert(!site_destination(norm, 0, 7, false).has_value());
    assert(!site_destination(norm, 2, 6, false).has_value());
    auto p_pat = site_destination(norm, 1, 6, false, RoutePick{0, 0.5f});
    assert(p_pat && std::abs(p_pat->x - 110.f) < 0.01f);
    norm.sites[0].spawn->x += 1.f;
    assert(!site_destination(norm, 0, 6, false).has_value());

    world::Index idx{};
    world::Entry m0 = norm;
    m0.isUnique = false;
    m0.level = 10;
    m0.drops = {
        {10005, ItemKind::Chip, {"晶片A", "Chip A"}, 80, false, false, false},
        {10005, ItemKind::Chip, {"晶片A", "Chip A"}, 150, false, false, true},
    };
    world::Entry m1 = norm;
    m1.isUnique = true;
    m1.config = 705;
    m1.level = 12;
    m1.drops = {
        {10005, ItemKind::Chip, {"晶片A", "Chip A"}, 300, true, false, false},
        {15010, ItemKind::AuxCore, {"核心B", "Aux B"}, 200, false, false, false},
    };
    idx.entries = {m0, m1};
    build_drop_index(idx);
    assert(idx.drops.size() == 2);
    assert(idx.drops[0].itemId == 10005 && idx.drops[0].sources.size() == 2);
    // Highest prob source (m1 @ 300) first, merged m0 keeps max prob (150)
    assert(idx.drops[0].sources[0].entryIndex == 1 && idx.drops[0].sources[0].prob == 300 && idx.drops[0].sources[0].firstNamed);
    assert(idx.drops[0].sources[1].entryIndex == 0 && idx.drops[0].sources[1].prob == 150 && idx.drops[0].sources[1].isBonus);
    assert(idx.drops[1].itemId == 15010 && idx.drops[1].sources.size() == 1);

    // Phase 3: Drivers / Blades / Weapons pure helpers
    assert(make_vanguard_motion_stem("bl/bl000101") == "bl/bl000109");
    assert(make_vanguard_motion_stem("bl/bl302501") == "bl/bl302509");
    assert(make_vanguard_motion_stem("pc/pc700101").empty());
    assert(make_driver_battle_motion_stem("pc/pc000101", 1) == "pc/pc000101_01");
    assert(make_driver_battle_motion_stem("np/np100101", 18) == "np/np100101_18");
    assert(make_driver_battle_motion_stem("pc/pc000101", 0).empty());
    assert(driver_mount_row_id(1) == 1 && driver_mount_row_id(8) == 8);
    assert(driver_mount_row_id(17) == 14 && driver_mount_row_id(25) == 22);
    assert(driver_mount_row_id(15) == 0);
    assert(clean_msg_line("Skye Bennett\n  Shino Shimoji ") == "Skye Bennett Shino Shimoji");

    // 2B Weapon Owner / Signature matching helpers
    WeaponOwnerRef pyra_owner{};
    pyra_owner.id = 1001; pyra_owner.wpn_type = 1; pyra_owner.def_rsc_r = 1;
    WeaponOwnerRef perceval_owner{};
    perceval_owner.id = 1020; perceval_owner.wpn_type = 3; perceval_owner.def_rsc_r = 350;
    WeaponOwnerRef theory_owner{};
    theory_owner.id = 1025; theory_owner.wpn_type = 3; theory_owner.def_rsc_r = 355;

    WeaponEntry pyra_sig{};
    pyra_sig.wpn_type = 1; pyra_sig.rsc_r = 1; pyra_sig.is_exclusive = true; pyra_sig.exclusive_owner_id = 1001;
    WeaponEntry pyra_chip{};
    pyra_chip.wpn_type = 1; pyra_chip.rsc_r = 12; pyra_chip.is_exclusive = false;
    WeaponEntry perceval_sig{};
    perceval_sig.wpn_type = 3; perceval_sig.rsc_r = 350; perceval_sig.is_exclusive = true; perceval_sig.exclusive_owner_id = 1020;
    WeaponEntry katana_chip{};
    katana_chip.wpn_type = 3; katana_chip.rsc_r = 90; katana_chip.is_exclusive = false;

    assert(weapon_is_owner_signature(pyra_sig, pyra_owner));
    assert(weapon_matches_owner(pyra_sig, pyra_owner));
    assert(!weapon_is_owner_signature(pyra_chip, pyra_owner));
    assert(weapon_matches_owner(pyra_chip, pyra_owner));
    assert(!weapon_matches_owner(pyra_sig, perceval_owner));
    assert(weapon_is_owner_signature(perceval_sig, perceval_owner));
    assert(!weapon_matches_owner(perceval_sig, theory_owner));
    assert(weapon_matches_owner(katana_chip, perceval_owner));
    assert(weapon_matches_owner(katana_chip, theory_owner));
}

int main() {
    test_world();
    assert(plain("[System:Color name=x ]Test[/System:Color]\r\n[ML:icon icon=ZR ]") == "Test\n[ZR]");
    assert(plain("[other] or [") == "[other] or [");
    Bytes b(164);
    std::memcpy(b.data(), "SB  ", 4);
    b[4] = 2;
    set(b, 8, 64);
    set(b, 12, 96);
    set(b, 16, 144);
    set(b, 72, 11);
    const uint8_t ops[] = {4, 1, 3, 0x4d, 1, 8, 1, 2, 3, 0x4d, 2};
    std::memcpy(b.data() + 76, ops, sizeof ops);
    set(b, 148, 2);
    set(b, 156, 501);
    assert((page_ids(b) == std::vector<uint32_t>{3, 501}));
    b[82] = 3;
    assert(page_ids(b).empty());
    b[82] = 1;
    set(b, 72, 1000);
    assert(page_ids(b).empty());
    for (size_t i = 0; i < 64; ++i)
        assert(page_ids(Bytes(i)).empty());

    Bytes lv(32 + 160 + 64 + 40);
    std::memcpy(lv.data(), "LVLB", 4);
    std::memcpy(lv.data() + 32, "XFRM", 4);
    set(lv, 36, 160);
    set(lv, 44, 2);
    const Point p{12, 34, 56};
    std::memcpy(lv.data() + 128, &p, 12);
    std::memcpy(lv.data() + 192, "INFO", 4);
    set(lv, 196, 64);
    set(lv, 204, 2);
    set(lv, 224, 1);
    set(lv, 232, 1);
    set(lv, 240, 3);
    set(lv, 248, 0);
    std::memcpy(lv.data() + 256, "STRG", 4);
    set(lv, 260, 40);
    lv[289] = 'a';
    lv[291] = 'b';
    auto points = anchors(lv);
    assert(points.size() == 2 && points.at("a").z == 56 && points.at("b").z == 0);
    set(lv, 240, 1);
    assert(anchors(lv).empty());
    set(lv, 240, 3);
    set(lv, 232, 2);
    assert(!anchors(lv).contains("a"));
    set(lv, 232, 1);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(lv.data() + 128, &nan, 4);
    assert(!anchors(lv).contains("a"));
    set(lv, 196, 0xffffffff);
    assert(anchors(lv).empty());
    std::puts("test_guide_data: ALL PASS");
}
