// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace xc2::boot {

bool run_shader_prepare(bool interactive, bool force, const std::string& programs_file, bool* cancelled = nullptr);

}  // namespace xc2::boot
