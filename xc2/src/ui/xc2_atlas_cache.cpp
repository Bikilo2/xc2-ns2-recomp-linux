// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/xc2_atlas_cache.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "nxrt/log.h"
#include "nxrt/play.h"
#include "xc2_nav_mesh.h"

namespace xc2::ui {
namespace {

constexpr const char* kTag = "xc2.atlas";
constexpr uint32_t kMaxAtlasDim = 16384u;

struct CacheEntry {
    WilayAtlas atlas{};
    bool permanent_fail = false;
    uint32_t retry_count = 0;
};

struct CacheState {
    std::mutex mu;
    std::unordered_map<std::string, CacheEntry> entries;
    uint32_t generation = 1;
    std::atomic<uint32_t> uploads{0};
};

CacheState& cache() {
    static CacheState s;
    return s;
}

std::string normalize_vpath(std::string_view vpath) {
    std::string out;
    out.reserve(vpath.size() + 1);
    for (char ch : vpath) {
        if (ch == '\\') ch = '/';
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (!out.empty() && out[0] != '/') out.insert(out.begin(), '/');
    return out;
}

inline uint32_t rd32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

bool decode_single_lbim_wilay(const std::vector<uint8_t>& raw,
                              uint32_t& out_w, uint32_t& out_h, uint32_t& out_fmt,
                              std::vector<uint8_t>& out_linear) {
    if (raw.size() < 0x1040) return false;
    // Reject multi-MIBL containers (e.g. mnu032_button_push_main.wilay) and verify single-tail LBIM magic.
    if (std::memcmp(raw.data() + raw.size() - 4, "LBIM", 4) != 0) return false;

    const uint8_t* lb = raw.data() + raw.size() - 0x28;
    const uint32_t img_sz = rd32(lb + 0x00);
    const uint32_t w      = rd32(lb + 0x08);
    const uint32_t h      = rd32(lb + 0x0C);
    const uint32_t fmt    = rd32(lb + 0x18);
    // 68 = BC3_UNORM, 77 = BC7_UNORM. Guard dimension bounds & 4x4 block alignment.
    if ((fmt != 68u && fmt != 77u) || w < 4u || h < 4u || w > kMaxAtlasDim || h > kMaxAtlasDim || (w & 3u) || (h & 3u)) {
        return false;
    }
    if (0x1000ull + static_cast<uint64_t>(img_sz) > raw.size()) return false;

    const uint32_t bw = w / 4u;
    const uint32_t bh = h / 4u;
    const uint64_t lin_bytes_64 = static_cast<uint64_t>(bw) * static_cast<uint64_t>(bh) * 16ull;
    if (lin_bytes_64 == 0 || lin_bytes_64 > static_cast<uint64_t>(img_sz) ||
        lin_bytes_64 > static_cast<uint64_t>((std::numeric_limits<size_t>::max)())) {
        return false;
    }

    const uint32_t gobs_x = (bw * 16u + 63u) / 64u;
    uint32_t bh_gobs = 16u;
    while (bh_gobs > 1u && (bh_gobs / 2u) * 8u >= bh) bh_gobs /= 2u;
    const uint32_t gob_h = 8u * bh_gobs;
    const size_t block_bytes = 512ull * bh_gobs;

    const uint8_t* src = raw.data() + 0x1000;
    out_linear.assign(static_cast<size_t>(lin_bytes_64), 0u);
    for (uint32_t y = 0; y < bh; ++y) {
        const uint32_t by = y / gob_h;
        const uint32_t gy = (y % gob_h) / 8u;
        const uint32_t ly = y & 7u;
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint32_t x_byte = bx * 16u;
            const uint32_t gx = x_byte / 64u;
            const uint32_t lx = x_byte & 63u;
            const uint32_t gob_off =
                ((lx & 0x20u) >> 5) * 256u +
                ((ly & 0x06u) >> 1) * 64u +
                ((lx & 0x10u) >> 4) * 32u +
                (ly & 1u) * 16u +
                (lx & 0x0Fu);
            const size_t src_off = (static_cast<size_t>(by) * gobs_x + gx) * block_bytes +
                                   static_cast<size_t>(gy) * 512ull + gob_off;
            if (src_off + 16ull <= img_sz) {
                std::memcpy(out_linear.data() + (static_cast<size_t>(y) * bw + bx) * 16ull, src + src_off, 16);
            }
        }
    }

    out_w = w;
    out_h = h;
    out_fmt = fmt;
    return true;
}

}  // namespace

const WilayAtlas* acquire_wilay(std::string_view vpath) {
    const std::string key = normalize_vpath(vpath);
    if (key.empty()) return nullptr;

    auto& c = cache();
    {
        std::lock_guard<std::mutex> lk(c.mu);
        auto it = c.entries.find(key);
        if (it != c.entries.end()) {
            if (it->second.atlas.tex_handle != 0) return &it->second.atlas;
            if (it->second.permanent_fail) return nullptr;
        }
    }

    // Read & untile outside lock so we never stall other threads on archive decompression.
    std::vector<uint8_t> raw;
    if (!xc2::nav::read_archive_file(key.c_str(), raw)) {
        std::lock_guard<std::mutex> lk(c.mu);
        auto& e = c.entries[key];
        if (++e.retry_count >= 4u) e.permanent_fail = true;
        return nullptr;
    }

    uint32_t w = 0, h = 0, fmt = 0;
    std::vector<uint8_t> lin;
    if (!decode_single_lbim_wilay(raw, w, h, fmt, lin)) {
        std::lock_guard<std::mutex> lk(c.mu);
        c.entries[key].permanent_fail = true;
        NXLOG_W(kTag, "rejected non-single-LBIM or malformed atlas %s", key.c_str());
        return nullptr;
    }

    std::lock_guard<std::mutex> lk(c.mu);
    auto& e = c.entries[key];
    if (e.atlas.tex_handle != 0) return &e.atlas;

    const uint64_t tex = (fmt == 77u)
        ? nxrt::play::create_hud_texture_bc7(w, h, lin.data(), lin.size())
        : nxrt::play::create_hud_texture_bc3(w, h, lin.data(), lin.size());
    if (!tex) {
        // Backend may not be ready yet; keep retryable without permanently marking failed.
        return nullptr;
    }

    e.atlas.tex_handle = tex;
    e.atlas.width = w;
    e.atlas.height = h;
    e.atlas.format = fmt;
    e.atlas.generation = c.generation;
    const uint32_t total = c.uploads.fetch_add(1, std::memory_order_relaxed) + 1u;
    NXLOG_I(kTag, "shared atlas uploaded #%u: %s (%ux%u, %s, %zu KiB)",
            total, key.c_str(), w, h, fmt == 77u ? "BC7" : "BC3", lin.size() / 1024u);
    return &e.atlas;
}

bool compute_cell_uv(const WilayAtlas* atlas, uint32_t cell_px, uint32_t cell_index,
                     float inset_frac, AtlasCellUV& out) {
    if (!atlas || !atlas->tex_handle || cell_px == 0 || atlas->width < cell_px || atlas->height < cell_px) {
        return false;
    }
    const uint32_t cols = atlas->width / cell_px;
    const uint32_t rows = atlas->height / cell_px;
    if (cols == 0 || rows == 0) return false;
    const uint32_t col = cell_index % cols;
    const uint32_t row = cell_index / cols;
    if (row >= rows) return false;

    const float pad_u = inset_frac / static_cast<float>(cols);
    const float pad_v = inset_frac / static_cast<float>(rows);
    out.tex_handle = atlas->tex_handle;
    out.u0 = static_cast<float>(col) / static_cast<float>(cols) + pad_u;
    out.v0 = static_cast<float>(row) / static_cast<float>(rows) + pad_v;
    out.u1 = static_cast<float>(col + 1u) / static_cast<float>(cols) - pad_u;
    out.v1 = static_cast<float>(row + 1u) / static_cast<float>(rows) - pad_v;
    return true;
}

uint32_t atlas_upload_count() {
    return cache().uploads.load(std::memory_order_relaxed);
}

void reset_atlas_cache() {
    auto& c = cache();
    std::lock_guard<std::mutex> lk(c.mu);
    c.entries.clear();
    ++c.generation;
}

}  // namespace xc2::ui
