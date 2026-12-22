// SPDX-License-Identifier: GPL-3.0-or-later
// LB-hold party-switch diamond overlay for XC2 (3.0.1): works in both battle (E/W Drivers, N/S empty)
// and on the field (E/W Drivers, N/S Blades).
// Loads Driver & Blade portraits lazily from the player's own /menu/image/{face,mnu_face}.wilay (zero game assets in repo).

#include "xc2_party_overlay.h"
#include "xc2_party_switch.h"
#include "ui/xc2_atlas_cache.h"

#include <cstdint>

namespace xc2::party {
namespace {

bool lookup_portrait(uint16_t char_id, xc2::ui::AtlasCellUV& out) {
    const PortraitCellRef ref = portrait_for_character(char_id);
    if (ref.atlas == PortraitAtlasKind::FaceWilay) {
        const xc2::ui::WilayAtlas* a = xc2::ui::acquire_wilay("/menu/image/face.wilay");
        return xc2::ui::compute_cell_uv(a, 256u, static_cast<uint32_t>(ref.cell), 0.03f, out);
    }
    if (ref.atlas == PortraitAtlasKind::MenuFaceWilay) {
        const xc2::ui::WilayAtlas* a = xc2::ui::acquire_wilay("/menu/image/mnu_face.wilay");
        return xc2::ui::compute_cell_uv(a, 192u, static_cast<uint32_t>(ref.cell), 0.145f, out);
    }
    return false;
}

void draw_diamond(const nxrt::gfx::HudCanvas& c,
                  float cx,
                  float cy,
                  float r,
                  uint16_t char_id,
                  float scale) {
    const float shadow_r = r + 3.0f * scale;
    c.quad_filled(cx, cy - shadow_r, cx + shadow_r, cy, cx, cy + shadow_r, cx - shadow_r, cy, 0x040912B0u);

    const bool has_char = (char_id != 0u);
    const uint32_t bg = has_char ? 0x0C1C2EE4u : 0x09131FB0u;
    c.quad_filled(cx, cy - r, cx + r, cy, cx, cy + r, cx - r, cy, bg);

    if (has_char) {
        xc2::ui::AtlasCellUV uv{};
        if (lookup_portrait(char_id, uv)) {
            // Inscribed rounded square fits cleanly inside the 45-degree diamond without square corner bleed,
            // sharing the immutable face.wilay / mnu_face.wilay textures with voice_renderer & ConduitRT.
            const float hr = r * 0.68f;
            c.image_rounded(uv.tex_handle, cx - hr, cy - hr, cx + hr, cy + hr,
                            uv.u0, uv.v0, uv.u1, uv.v1, hr * 0.25f, 0xFFFFFFFFu);
        }
    }

    const uint32_t outer_col = has_char ? 0xD8F1FFFFu : 0x7A8FA490u;
    const uint32_t inner_col = has_char ? 0x5CC8E8C8u : 0x4A607460u;
    const float outer_thick = (has_char ? 2.4f : 1.8f) * scale;
    const float inner_r = r - 4.0f * scale;
    c.quad(cx, cy - r, cx + r, cy, cx, cy + r, cx - r, cy, outer_col, outer_thick);
    if (inner_r > 4.0f) {
        c.quad(cx, cy - inner_r, cx + inner_r, cy, cx, cy + inner_r, cx - inner_r, cy, inner_col, 1.2f * scale);
    }
}

}  // namespace

void draw_overlay(const nxrt::gfx::HudCanvas& c) {
    if (!c.draw_list || c.width == 0 || c.height == 0) return;
    const SwitchHudPreview preview = switch_hud_preview();
    if (!preview.active) return;

    const float w = static_cast<float>(c.width);
    const float h = static_cast<float>(c.height);
    const float scale = h / 1080.0f;

    // Anchored to XC2's native bottom-right Arts palette cross (measured on 16:9: cx=0.9155*W, cy=0.815*H).
    const float cx = w - 0.1502f * h;
    const float cy = 0.8150f * h;
    const float offset = 0.0850f * h;
    const float radius = 0.0490f * h;

    // North = Next Blade (field), South = Prev Blade (field); both empty in battle.
    draw_diamond(c, cx, cy - offset, radius, preview.north_id, scale);
    draw_diamond(c, cx, cy + offset, radius, preview.south_id, scale);

    // West = Prev active Driver, East = Next active Driver.
    draw_diamond(c, cx - offset, cy, radius, preview.west_id, scale);
    draw_diamond(c, cx + offset, cy, radius, preview.east_id, scale);
}

}  // namespace xc2::party
