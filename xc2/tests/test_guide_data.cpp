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
