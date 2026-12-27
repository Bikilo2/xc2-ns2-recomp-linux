// SPDX-License-Identifier: GPL-3.0-or-later
// Thin shared Uber-SDF UI primitives and pure UTF-8/scrollbar layout helpers for F2 Quick Hub modules.
// Keep this header strictly read-only and free of game-specific symbols so host unit tests can include it directly.
#pragma once

#include "nxrt/overlay_canvas.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xc2::ui::sdf {

inline constexpr uint32_t kGold  = 0xF5D27AFFu;
inline constexpr uint32_t kCyan  = 0x70DEEDFFu;
inline constexpr uint32_t kWhite = 0xEDF7FFFFu;
inline constexpr uint32_t kDim   = 0x9AB7CEFFu;
inline constexpr uint32_t kAmber = 0xF5A855FFu;
inline constexpr uint32_t kMint  = 0x7CE8B5FFu;
inline constexpr uint32_t kCoral = 0xFF7B6BFFu;

inline bool rect_contains(float x, float y, nxrt::gfx::RectF r) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

// ---------------------------------------------------------------------------
// Pure UTF-8 truncation, two-line wrapping, and vertical scrollbar geometry
// (independently unit-testable without ImGui / Vulkan).
// ---------------------------------------------------------------------------

template <class MeasureFn>
inline std::string truncate_text(std::string s, float max_w, MeasureFn&& measure) {
    if (measure(s) <= max_w) return s;
    const float tail = measure(std::string("\xE2\x80\xA6"));  // U+2026 "…"
    while (!s.empty() && measure(s) + tail > max_w) {
        size_t i = s.size() - 1;
        while (i && (static_cast<unsigned char>(s[i]) & 0xC0u) == 0x80u) --i;
        s.resize(i);
    }
    s += "\xE2\x80\xA6";
    return s;
}

template <class MeasureFn>
inline std::pair<std::string, std::string> wrap_two_lines_measured(
    std::string_view src, float max_w, bool word_break, MeasureFn&& measure) {
    std::string full(src);
    if (max_w <= 16.f || (src.find('\n') == std::string_view::npos && measure(full) <= max_w)) {
        return {std::move(full), {}};
    }
    std::string l1, l2;
    size_t i = 0;
    size_t last_space_pos = std::string::npos;
    while (i < src.size()) {
        size_t end = i + 1;
        while (end < src.size() && (static_cast<unsigned char>(src[end]) & 0xC0u) == 0x80u) ++end;
        const std::string ch(src.substr(i, end - i));
        if (ch == "\n") {
            i = end;
            break;
        }
        if (!l1.empty() && measure(l1 + ch) > max_w) {
            if (word_break && last_space_pos != std::string::npos && last_space_pos > l1.size() / 2) {
                const size_t cut = last_space_pos;
                l2 = l1.substr(cut + 1);
                l1.resize(cut);
            }
            break;
        }
        if (ch == " ") last_space_pos = l1.size();
        l1 += ch;
        i = end;
    }
    if (i < src.size()) {
        l2 += src.substr(i);
        for (char& ch : l2) {
            if (ch == '\n' || ch == '\r') ch = ' ';
        }
        while (!l2.empty() && l2.front() == ' ') l2.erase(l2.begin());
    }
    if (!l2.empty() && measure(l2) > max_w) {
        l2 = truncate_text(std::move(l2), max_w, measure);
    }
    return {std::move(l1), std::move(l2)};
}

struct ScrollbarThumb {
    bool visible = false;
    float y = 0.f;
    float h = 0.f;
};

inline ScrollbarThumb compute_scrollbar_thumb(float track_y, float track_h,
                                              int visible_count, int total_count,
                                              int scroll_top, float min_thumb_h,
                                              float max_thumb_ratio = 1.0f) {
    if (total_count <= visible_count || visible_count <= 0 || track_h <= 0.f) {
        return {};
    }
    const float frac = static_cast<float>(visible_count) / static_cast<float>(total_count);
    const float max_h = track_h * std::clamp(max_thumb_ratio, 0.1f, 1.0f);
    const float thumb_h = std::min(max_h, std::max(min_thumb_h, track_h * frac));
    const int max_top = std::max(1, total_count - visible_count);
    const int clamped_top = std::clamp(scroll_top, 0, max_top);
    const float pos_frac = static_cast<float>(clamped_top) / static_cast<float>(max_top);
    return {true, track_y + (track_h - thumb_h) * pos_frac, thumb_h};
}

// ---------------------------------------------------------------------------
// Thin CanvasBuildCtx SDF widgets
// ---------------------------------------------------------------------------

inline float text_width(const nxrt::gfx::CanvasBuildCtx& c, float font_px, const char* s) {
    float w = 0.f, h = 0.f;
    c.measure_text(font_px, s ? s : "", &w, &h);
    return w;
}

inline float text_width(const nxrt::gfx::CanvasBuildCtx& c, float font_px, const std::string& s) {
    return text_width(c, font_px, s.c_str());
}

inline void box(const nxrt::gfx::CanvasBuildCtx& c, nxrt::gfx::RectF r, bool focus, float alpha) {
    nxrt::gfx::SdfDrawParams p{};
    p.mode = nxrt::gfx::SdfMode::ChamferBox;
    p.x = r.x;
    p.y = r.y;
    p.w = r.w;
    p.h = r.h;
    p.bevel_px = 7.f * c.scale;
    p.border_px = c.scale;
    p.alpha = alpha;
    p.fill_rgba0 = focus ? 0x1B4863F0u : 0x0D2239E0u;
    p.fill_rgba1 = focus ? 0x12344FF0u : 0x08182DE0u;
    p.border_rgba = focus ? kGold : 0x47749399u;
    c.emit_sdf(p);
}

inline void flat_panel(const nxrt::gfx::CanvasBuildCtx& c, nxrt::gfx::RectF r, float alpha) {
    nxrt::gfx::SdfDrawParams p{};
    p.mode = nxrt::gfx::SdfMode::ChamferBox;
    p.x = r.x;
    p.y = r.y;
    p.w = r.w;
    p.h = r.h;
    p.bevel_px = 9.f * c.scale;
    p.border_px = 0.9f * c.scale;
    p.alpha = alpha;
    p.fill_rgba0 = 0x091728CCu;
    p.fill_rgba1 = 0x06101ED8u;
    p.border_rgba = 0x3A67804Cu;
    c.emit_sdf(p);
}

inline void pill(const nxrt::gfx::CanvasBuildCtx& c, nxrt::gfx::RectF r, bool focus, float alpha,
                 uint32_t accent = 0u) {
    nxrt::gfx::SdfDrawParams p{};
    p.mode = nxrt::gfx::SdfMode::RoundBox;
    p.x = r.x;
    p.y = r.y;
    p.w = r.w;
    p.h = r.h;
    p.radius_px = std::min(r.h * 0.48f, 12.f * c.scale);
    p.border_px = focus ? 1.35f * c.scale : 0.9f * c.scale;
    p.glow_softness_px = focus ? 4.f * c.scale : 0.f;
    p.focus_t = focus ? 0.30f : 0.f;
    p.alpha = alpha;
    p.fill_rgba0 = focus ? 0x164460E6u : 0x071524CCu;
    p.fill_rgba1 = focus ? 0x0E2F48E6u : 0x040E19CCu;
    p.border_rgba = accent ? accent : (focus ? kGold : 0x568FA866u);
    p.glow_rgba = accent ? ((accent & 0xFFFFFF00u) | 0x44u) : 0xF5D27A3Cu;
    c.emit_sdf(p);
}

inline void fill_bar(const nxrt::gfx::CanvasBuildCtx& c, float x, float y, float w, float h,
                     uint32_t col, float alpha, float bevel_unscaled = 1.f) {
    if (w <= 0.5f || h <= 0.5f) return;
    nxrt::gfx::SdfDrawParams bp{};
    bp.mode = nxrt::gfx::SdfMode::ChamferBox;
    bp.x = x;
    bp.y = y;
    bp.w = w;
    bp.h = h;
    bp.bevel_px = bevel_unscaled * c.scale;
    bp.border_px = 0.f;
    bp.alpha = alpha;
    bp.fill_rgba0 = col;
    bp.fill_rgba1 = col;
    bp.border_rgba = 0u;
    c.emit_sdf(bp);
}

inline void stat_bar(const nxrt::gfx::CanvasBuildCtx& c, float x, float y, float w, float h,
                     float frac, uint32_t col, float alpha) {
    nxrt::gfx::SdfDrawParams track{};
    track.mode = nxrt::gfx::SdfMode::RoundBox;
    track.x = x;
    track.y = y;
    track.w = w;
    track.h = h;
    track.radius_px = h * 0.5f;
    track.border_px = 0.f;
    track.alpha = alpha * 0.85f;
    track.fill_rgba0 = 0x0A1C2EE0u;
    track.fill_rgba1 = 0x0A1C2EE0u;
    c.emit_sdf(track);

    const float fw = std::clamp(frac, 0.f, 1.f) * w;
    if (fw >= 2.f) {
        nxrt::gfx::SdfDrawParams fill{};
        fill.mode = nxrt::gfx::SdfMode::RoundBox;
        fill.x = x;
        fill.y = y;
        fill.w = fw;
        fill.h = h;
        fill.radius_px = h * 0.5f;
        fill.border_px = 0.f;
        fill.alpha = alpha;
        fill.fill_rgba0 = col;
        fill.fill_rgba1 = (col & 0xFFFFFF00u) | 0xCCu;
        c.emit_sdf(fill);
    }
}

inline void label(const nxrt::gfx::CanvasBuildCtx& c, float x, float y, float size,
                  uint32_t color, std::string s, float maxw) {
    const float font = size * c.scale;
    s = truncate_text(std::move(s), maxw, [&](const std::string& t) { return text_width(c, font, t); });
    c.text(x, y, font, color, s.c_str());
}

inline std::pair<std::string, std::string> wrap_two_lines(
    const nxrt::gfx::CanvasBuildCtx& c, float size, const std::string& src, float maxw, bool word_break) {
    const float font = size * c.scale;
    return wrap_two_lines_measured(src, maxw, word_break,
                                   [&](const std::string& t) { return text_width(c, font, t); });
}

// Respect authored line breaks, shrinking font slightly to fit long translations without splitting UTF-8 code points.
inline void prose(const nxrt::gfx::CanvasBuildCtx& c, nxrt::gfx::RectF r, const std::string& text,
                  bool word_break) {
    std::vector<std::string> lines;
    float font = 22.f * c.scale;
    for (;;) {
        lines.clear();
        std::string line;
        for (size_t i = 0; i < text.size();) {
            size_t end = i + 1;
            while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) ++end;
            auto ch = text.substr(i, end - i);
            if (ch == "\n") {
                lines.push_back(line);
                line.clear();
            } else {
                if (!line.empty() && text_width(c, font, line + ch) > r.w) {
                    const auto split = word_break ? line.rfind(' ') : std::string::npos;
                    if (split != std::string::npos && split && ch != " ") {
                        lines.push_back(line.substr(0, split));
                        line.erase(0, split + 1);
                    } else {
                        lines.push_back(line);
                        line.clear();
                    }
                }
                if (!line.empty() || ch != " ") line += ch;
            }
            i = end;
        }
        if (!line.empty()) lines.push_back(line);
        if (font * 1.43f * lines.size() <= r.h || font <= 11.f * c.scale) break;
        font -= c.scale;
    }
    float y = r.y;
    for (const auto& line : lines) {
        if (y + font > r.y + r.h) break;
        c.text(r.x, y, font, kWhite, line.c_str());
        y += font * 1.43f;
    }
}

inline void button(const nxrt::gfx::CanvasBuildCtx& c, nxrt::gfx::RectF r, const std::string& str,
                   bool focus, float alpha, float fsz = 14.f) {
    const float s = c.scale;
    box(c, r, focus, alpha);
    const float pad = std::max(6.f * s, (r.w - text_width(c, fsz * s, str)) * 0.5f);
    label(c, r.x + pad, r.y + (r.h - (fsz + 3.f) * s) * 0.5f, fsz, focus ? kGold : kCyan, str,
          r.w - 2.f * pad + 1.f);
}

inline void pill_button(const nxrt::gfx::CanvasBuildCtx& c, nxrt::gfx::RectF r, const std::string& str,
                        bool focus, float alpha, float fsz = 12.5f) {
    const float s = c.scale;
    pill(c, r, focus, alpha);
    const float pad = std::max(6.f * s, (r.w - text_width(c, fsz * s, str)) * 0.5f);
    label(c, r.x + pad, r.y + (r.h - (fsz + 2.5f) * s) * 0.5f, fsz, focus ? kGold : kCyan, str,
          r.w - 2.f * pad + 1.f);
}

inline void mini_pill(const nxrt::gfx::CanvasBuildCtx& c, nxrt::gfx::RectF r, const std::string& str,
                      bool focus, float alpha, bool enabled = true) {
    const float s = c.scale;
    pill(c, r, focus, alpha * (enabled ? 0.94f : 0.42f));
    const float pad = std::max(4.f * s, (r.w - text_width(c, 11.5f * s, str)) * 0.5f);
    label(c, r.x + pad, r.y + (r.h - 13.5f * s) * 0.5f, 11.5f,
          !enabled ? kDim : (focus ? kGold : kCyan), str, r.w - 2.f * pad + 1.f);
}

inline void badge_pill(const nxrt::gfx::CanvasBuildCtx& c, float& px, float py,
                       const std::string& txt, uint32_t col, float alpha) {
    const float s = c.scale;
    const float pw = std::clamp(text_width(c, 11.5f * s, txt) + 18.f * s, 54.f * s, 180.f * s);
    pill(c, {px, py, pw, 21.f * s}, false, alpha, (col & 0xFFFFFF00u) | 0xA8u);
    label(c, px + 9.f * s, py + 3.5f * s, 11.5f, col, txt, pw - 14.f * s);
    px += pw + 6.f * s;
}

struct ScrollbarStyle {
    nxrt::gfx::SdfMode mode = nxrt::gfx::SdfMode::ChamferBox;
    float corner_px = 1.f;       // bevel_px for ChamferBox, radius_px for RoundBox (already scaled)
    float min_thumb_h = 20.f;    // already scaled
    float max_thumb_ratio = 1.f;
    uint32_t track_rgba = 0x26445866u;
    uint32_t thumb_rgba0 = 0x70DEEDBBu;
    uint32_t thumb_rgba1 = 0x70DEEDBBu;
};

inline void scrollbar(const nxrt::gfx::CanvasBuildCtx& c, nxrt::gfx::RectF track,
                      int visible_count, int total_count, int scroll_top, float alpha,
                      const ScrollbarStyle& style = {}) {
    const auto thumb = compute_scrollbar_thumb(track.y, track.h, visible_count, total_count,
                                               scroll_top, style.min_thumb_h, style.max_thumb_ratio);
    if (!thumb.visible) return;

    nxrt::gfx::SdfDrawParams rail{};
    rail.mode = style.mode;
    rail.x = track.x;
    rail.y = track.y;
    rail.w = track.w;
    rail.h = track.h;
    if (style.mode == nxrt::gfx::SdfMode::RoundBox) rail.radius_px = style.corner_px;
    else rail.bevel_px = style.corner_px;
    rail.border_px = 0.f;
    rail.alpha = alpha;
    rail.fill_rgba0 = style.track_rgba;
    rail.fill_rgba1 = style.track_rgba;
    rail.border_rgba = 0u;
    c.emit_sdf(rail);

    nxrt::gfx::SdfDrawParams bar = rail;
    bar.y = thumb.y;
    bar.h = thumb.h;
    bar.fill_rgba0 = style.thumb_rgba0;
    bar.fill_rgba1 = style.thumb_rgba1;
    c.emit_sdf(bar);
}

}  // namespace xc2::ui::sdf
