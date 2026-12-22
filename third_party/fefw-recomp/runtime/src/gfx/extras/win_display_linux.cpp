// SPDX-License-Identifier: GPL-3.0-or-later
// Linux version of win_display.cpp (HDR state and luminance of the monitor under the window), answered from SDL. On Wayland SDL
// gets both from the compositor's colour management protocol. X11 has no such query: the display then counts as SDR, and [hdr] mode = on
// still forces HDR where the driver offers it (gamescope).
//
// SDL reports the peak as a multiple of the reference white, not in nits. In a PQ picture the compositor takes 203 nits (ITU-R BT.2408) as
// that reference and shows it at the desktop's own SDR brightness, so 203 is the paper white to draw with, whatever the slider says, and
// 203 times the multiple is the brightest value the monitor can still show.
#ifndef NXRT_LINUX
#error "win_display_linux.cpp is part of the Linux build only"
#endif
#include <SDL3/SDL.h>

#include <cstdio>

#include "extras/win_display.h"

namespace nxrt::extras {
bool query_display_hdr(void* hwnd, DisplayHdrInfo* out) {
    if (!out) return false;
    *out = DisplayHdrInfo{};
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver) {
        std::snprintf(out->how, sizeof out->how, "SDL: no video driver is running");
        return false;
    }
    auto* window = static_cast<SDL_Window*>(hwnd);   // platform::native_hwnd() is the SDL window on Linux
    const SDL_DisplayID display = window ? SDL_GetDisplayForWindow(window) : SDL_GetPrimaryDisplay();
    if (!display) {
        std::snprintf(out->how, sizeof out->how, "SDL (%s): no display: %.48s", driver, SDL_GetError());
        return false;
    }
    if (const char* name = SDL_GetDisplayName(display)) std::snprintf(out->monitor, sizeof out->monitor, "%s", name);
    constexpr float kReferenceWhiteNits = 203.0f;
    const bool display_hdr = SDL_GetBooleanProperty(SDL_GetDisplayProperties(display), SDL_PROP_DISPLAY_HDR_ENABLED_BOOLEAN, false);
    // The window's own state follows a move to another monitor; right after its creation only the display's may have arrived.
    const SDL_PropertiesID wp = window ? SDL_GetWindowProperties(window) : 0;
    const bool window_hdr = wp && SDL_GetBooleanProperty(wp, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
    const float headroom = wp ? SDL_GetFloatProperty(wp, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f) : 1.0f;
    out->valid = true;
    out->hdr_enabled = window_hdr || display_hdr;
    out->sdr_white_nits = kReferenceWhiteNits;
    if (out->hdr_enabled && headroom > 1.0f) out->max_nits = kReferenceWhiteNits * headroom;   // else 0: unknown
    std::snprintf(out->how, sizeof out->how, "SDL (%s): window hdr=%d display hdr=%d headroom %.2f", driver, window_hdr ? 1 : 0, display_hdr ? 1 : 0,
                  static_cast<double>(headroom));
    return true;
}
}  // namespace nxrt::extras
