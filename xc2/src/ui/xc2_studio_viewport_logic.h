// SPDX-License-Identifier: GPL-3.0-or-later
// Pure host-testable P2 state machines and helpers for StudioViewport ownership,
// mutually exclusive overlay drawers, decluttered controls, Codex 3+3 tab ordering,
// pure-view zero-HUD mode, PNG screenshot naming, and FP16->RGBA8 conversion.
// Zero ImGui / Vulkan / Guest dependencies.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>

namespace xc2::ui::studio_logic {

// Single active 3D StudioViewport owner across all peer Quick Hub modules.
enum class ViewportOwner : uint8_t {
    None = 0,
    WorldCodex = 1,
    FittingRoom = 2,
    PhotoStudio = 3,
};

// Mutually exclusive viewport overlay drawers (at most one open at any time).
enum class OverlayDrawer : uint8_t {
    None = 0,
    StudioSettings = 1,  // Collapsible [影棚 ▾] low-frequency controls popover
    Voice = 2,           // Voice Studio drawer
    QuickFit = 3,        // Quick Fitting drawer (Codex shortcut only)
};

// Canonical World Codex 7-tab visual order:
//   Group 1 (3D Showcase): Blades (4), Drivers (3), Weapons (5)
//   Group 2 (World & Reference): Monsters (0), Drops (1), Gather (2), Lessons (6)
inline constexpr std::array<int, 7> kCodexTabOrder = {4, 3, 5, 0, 1, 2, 6};
inline constexpr int kCodexDefaultMode = 4;  // Blades first on initial open

inline int codex_tab_position(int mode) {
    for (int i = 0; i < 7; ++i) {
        if (kCodexTabOrder[static_cast<size_t>(i)] == mode) return i;
    }
    return 0;
}

inline int next_codex_mode(int current_mode, int step = 1) {
    const int pos = codex_tab_position(current_mode);
    const int next_pos = ((pos + step) % 7 + 7) % 7;
    return kCodexTabOrder[static_cast<size_t>(next_pos)];
}

inline bool is_codex_showcase_mode(int mode) {
    return mode == 3 || mode == 4 || mode == 5;
}

// Single-owner StudioViewport session & overlay state machine.
struct ViewportSessionState {
    ViewportOwner owner = ViewportOwner::None;
    OverlayDrawer drawer = OverlayDrawer::None;
    bool pure_view = false;
    bool pure_hud_hidden = false;
    bool anim_bar_expanded = true;

    struct ClaimResult {
        bool owner_changed = false;
        ViewportOwner prev_owner = ViewportOwner::None;
        bool should_stop_voice = false;
    };

    ClaimResult claim(ViewportOwner next_owner, bool default_anim_bar_expanded) {
        ClaimResult res{};
        res.prev_owner = owner;
        if (owner != next_owner) {
            res.owner_changed = true;
            res.should_stop_voice = (owner != ViewportOwner::None);
            owner = next_owner;
            drawer = OverlayDrawer::None;
            pure_view = false;
            pure_hud_hidden = false;
            anim_bar_expanded = default_anim_bar_expanded;
        }
        return res;
    }

    bool release(ViewportOwner releasing_owner) {
        if (owner != releasing_owner || owner == ViewportOwner::None) return false;
        owner = ViewportOwner::None;
        drawer = OverlayDrawer::None;
        pure_view = false;
        pure_hud_hidden = false;
        return true;
    }

    bool is_owned_by(ViewportOwner who) const {
        return owner == who && owner != ViewportOwner::None;
    }

    void toggle_drawer(OverlayDrawer target) {
        if (target == OverlayDrawer::None) {
            drawer = OverlayDrawer::None;
            return;
        }
        if (pure_hud_hidden) pure_hud_hidden = false;
        drawer = (drawer == target) ? OverlayDrawer::None : target;
    }

    void open_drawer(OverlayDrawer target) {
        if (target != OverlayDrawer::None && pure_hud_hidden) pure_hud_hidden = false;
        drawer = target;
    }

    void close_drawers() {
        drawer = OverlayDrawer::None;
    }

    void set_pure_view(bool enabled) {
        if (pure_view == enabled) return;
        pure_view = enabled;
        pure_hud_hidden = false;
        if (enabled && (drawer == OverlayDrawer::Voice || drawer == OverlayDrawer::QuickFit)) {
            drawer = OverlayDrawer::None;
        }
    }

    void set_pure_hud_hidden(bool hidden) {
        if (!pure_view) {
            pure_hud_hidden = false;
            return;
        }
        pure_hud_hidden = hidden;
        if (hidden) drawer = OverlayDrawer::None;
    }

    // Layered cancel (B / Esc) unwinding:
    //   1. Zero-HUD -> show pure-view controls
    //   2. Any open drawer -> close drawer
    //   3. Pure View -> exit Pure View
    // Returns true if consumed internally; false if caller should handle cancel.
    bool handle_cancel() {
        if (pure_hud_hidden) {
            pure_hud_hidden = false;
            return true;
        }
        if (drawer != OverlayDrawer::None) {
            drawer = OverlayDrawer::None;
            return true;
        }
        if (pure_view) {
            pure_view = false;
            return true;
        }
        return false;
    }
};

// Frame-step (<1f / 1f>) controls are only shown while animation is paused to reduce visual clutter.
inline bool show_frame_step_buttons(bool anim_playing) {
    return !anim_playing;
}

// Merged Full/Head preset toggle: returns true if the next preset should be Head, false for Full.
inline bool toggle_head_preset_target(bool currently_studio_head) {
    return !currently_studio_head;
}

// Sanitizes a character/monster/weapon title into a safe ASCII/alphanumeric filename tag.
inline std::string sanitize_screenshot_tag(const std::string& raw, size_t max_len = 28) {
    std::string out;
    out.reserve(std::min(raw.size(), max_len));
    bool prev_us = false;
    for (unsigned char ch : raw) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
            out.push_back(static_cast<char>(ch));
            prev_us = false;
        } else if (ch == '-') {
            if (!out.empty() && out.back() != '-') {
                out.push_back('-');
                prev_us = false;
            }
        } else if (ch == '_' || ch == ' ') {
            if (!out.empty() && !prev_us) {
                out.push_back('_');
                prev_us = true;
            }
        }
        if (out.size() >= max_len) break;
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    if (out.empty()) out = "studio";
    return out;
}

inline std::string format_screenshot_filename(int year, int mon, int day, int hour, int min, int sec,
                                              const std::string& tag, uint32_t seq = 0) {
    const std::string clean = sanitize_screenshot_tag(tag);
    char buf[160]{};
    if (seq > 0) {
        std::snprintf(buf, sizeof buf, "xc2_studio_%04d%02d%02d_%02d%02d%02d_%s_%u.png",
                      year, mon, day, hour, min, sec, clean.c_str(), static_cast<unsigned>(seq));
    } else {
        std::snprintf(buf, sizeof buf, "xc2_studio_%04d%02d%02d_%02d%02d%02d_%s.png",
                      year, mon, day, hour, min, sec, clean.c_str());
    }
    return buf;
}

// Exact IEEE-754 binary16 -> float32 decoder for reading back RGBA16F StudioViewport frames.
inline float fp16_to_f32(uint16_t h) {
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    const uint32_t exp  = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            // Subnormal binary16 -> normalized float32
            float v = static_cast<float>(mant) * (1.0f / 16777216.0f);  // 2^-24
            return (sign != 0u) ? -v : v;
        }
    } else if (exp == 31u) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float out = 0.f;
    static_assert(sizeof(out) == sizeof(bits));
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

inline uint8_t fp16_srgb_to_u8(uint16_t h) {
    const float v = fp16_to_f32(h);
    if (!std::isfinite(v) || v <= 0.f) return 0u;
    if (v >= 1.f) return 255u;
    return static_cast<uint8_t>(v * 255.f + 0.5f);
}

// Pure try-on draft state helper shared by Quick Fitting and Standalone Fitting Room.
struct FittingDraft {
    int outfit_idx = 0;
    bool fit_game = true;
    int weapon_idx = -1;
    bool outfit_changed = false;
    bool weapon_changed = false;

    int saved_outfit_idx = 0;
    bool saved_fit_game = true;
    int saved_weapon_idx = -1;

    void snapshot_baseline(int o_idx, bool is_game, int w_idx) {
        outfit_idx = saved_outfit_idx = o_idx;
        fit_game = saved_fit_game = is_game;
        weapon_idx = saved_weapon_idx = w_idx;
        outfit_changed = false;
        weapon_changed = false;
    }

    void preview_outfit(int o_idx, bool is_game) {
        outfit_idx = o_idx;
        fit_game = is_game;
        outfit_changed = true;
    }

    void preview_weapon(int w_idx) {
        weapon_idx = w_idx;
        weapon_changed = true;
    }

    bool dirty() const {
        return outfit_changed || weapon_changed;
    }

    void cancel() {
        outfit_idx = saved_outfit_idx;
        fit_game = saved_fit_game;
        weapon_idx = saved_weapon_idx;
        outfit_changed = false;
        weapon_changed = false;
    }
};

struct DockSpan {
    float x = 0.f;
    float w = 0.f;
};

// Computes 8 non-overlapping horizontal spans for the Standalone Fitting Room dock row 2:
// [0:apply_char, 1:reload_f1, 2:slot_selector(elastic), 3:preview, 4:apply_team, 5:save_f1, 6:rename, 7:delete]
// Mathematically guaranteed to fit inside [x0, x0 + total_w] without right-edge overflow.
inline std::array<DockSpan, 8> compute_wardrobe_dock_row2(float x0, float total_w, float s) {
    std::array<float, 8> w = {
        72.f * s,  // apply_char
        48.f * s,  // reload_f1
        0.f,       // slot_selector (elastic)
        46.f * s,  // preview
        68.f * s,  // apply_team
        68.f * s,  // save_f1
        44.f * s,  // rename
        44.f * s,  // delete
    };
    const float gap = 4.f * s;
    const float group_extra = 4.f * s;
    const float gaps_total = 7.f * gap + group_extra;
    float fixed_sum = 0.f;
    for (int i = 0; i < 8; ++i) fixed_sum += w[static_cast<size_t>(i)];
    const float min_slot_w = 104.f * s;
    const float avail_for_btns = std::max(1.f, total_w - gaps_total);
    if (avail_for_btns >= fixed_sum + min_slot_w) {
        w[2] = avail_for_btns - fixed_sum;
    } else {
        w[2] = min_slot_w;
        const float k = avail_for_btns / (fixed_sum + min_slot_w);
        for (float& bw : w) bw *= k;
    }
    std::array<DockSpan, 8> out{};
    float x = x0;
    for (int i = 0; i < 8; ++i) {
        out[static_cast<size_t>(i)] = {x, w[static_cast<size_t>(i)]};
        x += w[static_cast<size_t>(i)] + gap;
        if (i == 1) x += group_extra;
    }
    return out;
}

}  // namespace xc2::ui::studio_logic
