// SPDX-License-Identifier: GPL-3.0-or-later
// Shared immutable read-only .wilay (single-tail LBIM, Tegra Block Linear BC3/BC7) texture cache for XC2.
// Deduplicates VRAM uploads across party_overlay, voice_renderer, and ConduitRT UI panels (~16.4 MiB saved).
#pragma once

#include <cstdint>
#include <string_view>

namespace xc2::ui {

struct WilayAtlas {
    uint64_t tex_handle = 0;   // nxrt::play HUD texture handle (ImTextureID / VkDescriptorSet)
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t format = 0;       // 68 = BC3_UNORM, 77 = BC7_UNORM
    uint32_t generation = 0;
};

struct AtlasCellUV {
    uint64_t tex_handle = 0;
    float u0 = 0.f, v0 = 0.f, u1 = 1.f, v1 = 1.f;
};

// Thread-safe lazy read-only lookup/upload by normalized archive path (e.g. "/menu/image/face.wilay").
// Retries automatically if the HUD texture backend was not ready yet; rejects multi-MIBL or malformed blobs.
const WilayAtlas* acquire_wilay(std::string_view vpath);

// Computes inset UVs for a cell in a regular grid atlas (prevents cross-cell bleed under linear filtering).
bool compute_cell_uv(const WilayAtlas* atlas, uint32_t cell_px, uint32_t cell_index,
                     float inset_frac, AtlasCellUV& out);

// Diagnostic counters for verification (e.g. proving face.wilay was uploaded once across all consumers).
uint32_t atlas_upload_count();
void reset_atlas_cache();

}  // namespace xc2::ui
