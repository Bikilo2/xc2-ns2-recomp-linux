// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic host tests, no game archive required.
#include "../src/ui/xc2_guide_data.h"
#include <cassert>
#include <cstdio>
#include <limits>

using namespace xc2::guide;

static void set(Bytes &b, size_t at, uint32_t value) {
    std::memcpy(b.data() + at, &value, 4);
}

int main() {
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
