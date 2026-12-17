// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for gfx/extras/win_display.cpp (DXGI output description: HDR state and luminance). Compositor HDR is not queried here yet,
// so the HDR extras treat the display as SDR.
#ifndef NXRT_LINUX
#error "win_display_posix.cpp is part of the Linux build only"
#endif
#include "../../gfx/extras/win_display.h"

#include <cstdio>

namespace nxrt::extras {
bool query_display_hdr(void*, DisplayHdrInfo* out) {
    if (out) {
        *out = DisplayHdrInfo{};
        std::snprintf(out->how, sizeof out->how, "not queried on Linux");
    }
    return false;
}
}  // namespace nxrt::extras
