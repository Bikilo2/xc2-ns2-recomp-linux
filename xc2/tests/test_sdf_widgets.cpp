// SPDX-License-Identifier: GPL-3.0-or-later
// Host unit tests for xc2/src/ui/xc2_sdf_widgets.h (no game data, Vulkan, or ImGui required).
#include "../src/ui/xc2_sdf_widgets.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

using namespace xc2::ui::sdf;

namespace {

// Deterministic UTF-8 glyph width: ASCII = 10px, multi-byte codepoint = 20px, ellipsis (U+2026) = 12px.
float fake_width(const std::string& s) {
    float w = 0.f;
    for (size_t i = 0; i < s.size();) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if ((b & 0xE0u) == 0xC0u) len = 2;
        else if ((b & 0xF0u) == 0xE0u) len = 3;
        else if ((b & 0xF8u) == 0xF0u) len = 4;
        if (i + len > s.size()) len = s.size() - i;
        if (len == 3 && s.compare(i, 3, "\xE2\x80\xA6") == 0) {
            w += 12.f;
        } else if (len == 1) {
            w += 10.f;
        } else {
            w += 20.f;
        }
        i += len;
    }
    return w;
}

bool valid_utf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if ((b & 0x80u) == 0x00u) len = 1;
        else if ((b & 0xE0u) == 0xC0u) len = 2;
        else if ((b & 0xF0u) == 0xE0u) len = 3;
        else if ((b & 0xF8u) == 0xF0u) len = 4;
        else return false;
        if (i + len > s.size()) return false;
        for (size_t k = 1; k < len; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0u) != 0x80u) return false;
        }
        i += len;
    }
    return true;
}

void test_rect_contains() {
    const nxrt::gfx::RectF r{10.f, 20.f, 100.f, 40.f};
    assert(rect_contains(10.f, 20.f, r));
    assert(rect_contains(50.f, 35.f, r));
    assert(!rect_contains(9.9f, 20.f, r));
    assert(!rect_contains(110.f, 20.f, r));  // right edge exclusive
    assert(!rect_contains(10.f, 60.f, r));   // bottom edge exclusive
}

void test_truncate_utf8() {
    assert(truncate_text("Rex", 40.f, fake_width) == "Rex");
    assert(truncate_text("PyraMythra", 52.f, fake_width) == "Pyra\xE2\x80\xA6");
    // CJK truncation must never split a 3-byte UTF-8 sequence.
    const std::string cjk = "\xE5\xBC\x82\xE5\xBA\xA6\xE7\xA5\x9E\xE5\x89\x91\xE7\xBB\x88\xE6\x9E\x81\xE7\x89\x88";  // 7 CJK chars = 140px
    const std::string cut = truncate_text(cjk, 75.f, fake_width);  // 3 chars (60px) + ellipsis (12px) = 72px <= 75px
    assert(valid_utf8(cut));
    assert(fake_width(cut) <= 75.f);
    assert(cut == "\xE5\xBC\x82\xE5\xBA\xA6\xE7\xA5\x9E\xE2\x80\xA6");
}

void test_wrap_two_lines() {
    // Fits on 1 line
    {
        auto [l1, l2] = wrap_two_lines_measured("Hello", 100.f, true, fake_width);
        assert(l1 == "Hello" && l2.empty());
    }
    // English word-boundary break (space after halfway)
    {
        auto [l1, l2] = wrap_two_lines_measured("Aegis blade awakens", 130.f, true, fake_width);
        assert(l1 == "Aegis blade");
        assert(l2 == "awakens");
    }
    // Explicit newline forces line 2, and line 2 normalizes extra newlines to spaces
    {
        auto [l1, l2] = wrap_two_lines_measured("Line1\nLine2\nMore", 200.f, true, fake_width);
        assert(l1 == "Line1");
        assert(l2 == "Line2 More");
    }
    // CJK wrapping without spaces + ellipsis on overflow of line 2
    {
        // 8 CJK chars = 160px; max_w = 60px -> line 1 = 3 chars (60px), line 2 = 2 chars + ellipsis (52px)
        const std::string cjk = "\xE4\xB8\x80\xE4\xBA\x8C\xE4\xB8\x89\xE5\x9B\x9B\xE4\xBA\x94\xE5\x85\xAD\xE4\xB8\x83\xE5\x85\xAB";
        auto [l1, l2] = wrap_two_lines_measured(cjk, 60.f, false, fake_width);
        assert(valid_utf8(l1) && valid_utf8(l2));
        assert(fake_width(l1) <= 60.f);
        assert(fake_width(l2) <= 60.f);
        assert(l1 == "\xE4\xB8\x80\xE4\xBA\x8C\xE4\xB8\x89");
        assert(l2 == "\xE5\x9B\x9B\xE4\xBA\x94\xE2\x80\xA6");
    }
    // Tiny max_w guard (<= 16px returns unsplit)
    {
        auto [l1, l2] = wrap_two_lines_measured("abc", 10.f, true, fake_width);
        assert(l1 == "abc" && l2.empty());
    }
}

void test_scrollbar_thumb() {
    // Hidden when all items fit
    assert(!compute_scrollbar_thumb(100.f, 200.f, 5, 5, 0, 20.f).visible);
    assert(!compute_scrollbar_thumb(100.f, 200.f, 5, 3, 0, 20.f).visible);
    assert(!compute_scrollbar_thumb(100.f, 0.f, 5, 20, 0, 20.f).visible);

    // Top, middle, bottom scroll positions
    const auto top = compute_scrollbar_thumb(100.f, 200.f, 5, 20, 0, 20.f);
    assert(top.visible);
    assert(std::fabs(top.h - 50.f) < 0.01f);
    assert(std::fabs(top.y - 100.f) < 0.01f);

    const auto mid = compute_scrollbar_thumb(100.f, 200.f, 5, 20, 7, 20.f);
    assert(mid.visible);
    assert(std::fabs(mid.y - (100.f + 150.f * (7.f / 15.f))) < 0.01f);

    const auto bot = compute_scrollbar_thumb(100.f, 200.f, 5, 20, 15, 20.f);
    assert(bot.visible);
    assert(std::fabs((bot.y + bot.h) - 300.f) < 0.01f);

    // Out-of-bounds scroll_top clamps cleanly
    const auto over = compute_scrollbar_thumb(100.f, 200.f, 5, 20, 999, 20.f);
    assert(std::fabs(over.y - bot.y) < 0.01f);

    // Min thumb height and max_thumb_ratio cap (save slots 0.9f cap)
    const auto capped = compute_scrollbar_thumb(0.f, 100.f, 9, 10, 1, 26.f, 0.9f);
    assert(capped.visible);
    assert(std::fabs(capped.h - 90.f) < 0.01f);
    assert(std::fabs(capped.y - 10.f) < 0.01f);

    const auto min_clamped = compute_scrollbar_thumb(0.f, 100.f, 1, 100, 50, 20.f, 1.f);
    assert(min_clamped.visible);
    assert(std::fabs(min_clamped.h - 20.f) < 0.01f);
}

}  // namespace

int main() {
    test_rect_contains();
    test_truncate_utf8();
    test_wrap_two_lines();
    test_scrollbar_thumb();
    std::puts("test_sdf_widgets: ALL PASS");
    return 0;
}
