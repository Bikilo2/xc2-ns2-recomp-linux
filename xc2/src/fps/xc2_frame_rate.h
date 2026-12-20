// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace nxrt { class FrameLimiter; }

namespace xc2::fps {

// Must be queried BEFORE arm_frame_rate() because on 3.0.0 arm_frame_rate overwrites main+0xf65a44.
bool is_retail_301(uint64_t main_base);
void arm_frame_rate(uint64_t main_base, nxrt::FrameLimiter* limiter);
void arm_frame_boundary(uint64_t main_base);

}  // namespace xc2::fps
