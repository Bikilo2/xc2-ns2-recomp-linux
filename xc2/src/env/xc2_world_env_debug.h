// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace xc2::env_debug {

// One coherent sample from GameApplet::update. Zero masks and tide mean unknown.
struct FieldEnvironment {
    uint32_t map{}, time_mask{}, weather_mask{}, weather_id{}, tide{};
    int hour{}, minute{};
};
FieldEnvironment field_environment();

void arm_301(uint64_t main_base);

}  // namespace xc2::env_debug
