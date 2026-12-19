// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>

#include "nxrt/input_source.h"

namespace nxrt::gfx { class Renderer; }

namespace xc2::input {

void route_set_origin();
void route_start(const std::shared_ptr<nxrt::hid::ManualInputSource>& src, const char* path);
std::shared_ptr<nxrt::hid::ManualInputSource> create_live_input(nxrt::gfx::Renderer* renderer);
void start_scripted_presses(const std::shared_ptr<nxrt::hid::ManualInputSource>& src, const char* spec);

}  // namespace xc2::input
