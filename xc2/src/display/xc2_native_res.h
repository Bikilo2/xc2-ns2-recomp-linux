// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace xc2::display {

struct RenderIntent {
    int64_t mode = 0;
    int64_t rcls = 0;
    int32_t w = 2560;
    int32_t h = 1440;
    bool ultrawide = false;
    int32_t uw_base_w = 0;
    int32_t uw_base_h = 0;
    bool from_quality = false;
    const char* quality_key = "";
};

void set_boot_window_size(int32_t w, int32_t h);
RenderIntent resolve_render_intent();
bool lock_render_size();
bool live_res_query(int out_w, int out_h, const char* quality_key, bool ultrawide_auto);
bool live_res_apply(int out_w, int out_h, const char* quality_key, bool ultrawide_auto);
void arm_301(uint64_t main_base);

}  // namespace xc2::display
