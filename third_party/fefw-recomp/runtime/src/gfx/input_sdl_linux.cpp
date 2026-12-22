// SPDX-License-Identifier: GPL-3.0-or-later
// Linux answers for the Win32 keyboard poll the game's input source uses (GetAsyncKeyState, GetForegroundWindow). The state is SDL's own
// keyboard and mouse state, which is current as of the last pump_events() (the input source pumps on its 5 ms rhythm).
//   - bit 0x8000: the key is down now.
//   - bit 0x0001: it went down since the previous call for this key (a tap between two polls still registers).
// GetForegroundWindow returns the SDL window when it has the keyboard focus, otherwise null; platform::native_hwnd() is the same pointer.
#ifndef NXRT_LINUX
#error "input_sdl_linux.cpp is part of the Linux build only"
#endif
#include <SDL3/SDL.h>

#include <atomic>
#include <mutex>

#include <windows.h>

#include "nxrt/platform.h"

namespace {

SDL_Scancode scancode_of(int vk) {
    if (vk >= 0x41 && vk <= 0x5A) return static_cast<SDL_Scancode>(SDL_SCANCODE_A + (vk - 0x41));
    if (vk >= 0x31 && vk <= 0x39) return static_cast<SDL_Scancode>(SDL_SCANCODE_1 + (vk - 0x31));
    if (vk == 0x30) return SDL_SCANCODE_0;
    if (vk >= 0x70 && vk <= 0x7B) return static_cast<SDL_Scancode>(SDL_SCANCODE_F1 + (vk - 0x70));
    if (vk >= 0x7C && vk <= 0x87) return static_cast<SDL_Scancode>(SDL_SCANCODE_F13 + (vk - 0x7C));
    if (vk >= 0x60 && vk <= 0x69) return vk == 0x60 ? SDL_SCANCODE_KP_0 : static_cast<SDL_Scancode>(SDL_SCANCODE_KP_1 + (vk - 0x61));
    switch (vk) {
    case VK_BACK: return SDL_SCANCODE_BACKSPACE;
    case VK_TAB: return SDL_SCANCODE_TAB;
    case VK_RETURN: return SDL_SCANCODE_RETURN;
    case VK_PAUSE: return SDL_SCANCODE_PAUSE;
    case VK_CAPITAL: return SDL_SCANCODE_CAPSLOCK;
    case VK_ESCAPE: return SDL_SCANCODE_ESCAPE;
    case VK_SPACE: return SDL_SCANCODE_SPACE;
    case VK_PRIOR: return SDL_SCANCODE_PAGEUP;
    case VK_NEXT: return SDL_SCANCODE_PAGEDOWN;
    case VK_END: return SDL_SCANCODE_END;
    case VK_HOME: return SDL_SCANCODE_HOME;
    case VK_LEFT: return SDL_SCANCODE_LEFT;
    case VK_UP: return SDL_SCANCODE_UP;
    case VK_RIGHT: return SDL_SCANCODE_RIGHT;
    case VK_DOWN: return SDL_SCANCODE_DOWN;
    case VK_INSERT: return SDL_SCANCODE_INSERT;
    case VK_DELETE: return SDL_SCANCODE_DELETE;
    case VK_ADD: return SDL_SCANCODE_KP_PLUS;
    case VK_SUBTRACT: return SDL_SCANCODE_KP_MINUS;
    case VK_LSHIFT: return SDL_SCANCODE_LSHIFT;
    case VK_RSHIFT: return SDL_SCANCODE_RSHIFT;
    case VK_LCONTROL: return SDL_SCANCODE_LCTRL;
    case VK_RCONTROL: return SDL_SCANCODE_RCTRL;
    case VK_LMENU: return SDL_SCANCODE_LALT;
    case VK_RMENU: return SDL_SCANCODE_RALT;
    case 0xBA: return SDL_SCANCODE_SEMICOLON;
    case 0xBB: return SDL_SCANCODE_EQUALS;
    case 0xBC: return SDL_SCANCODE_COMMA;
    case 0xBD: return SDL_SCANCODE_MINUS;
    case 0xBE: return SDL_SCANCODE_PERIOD;
    case 0xBF: return SDL_SCANCODE_SLASH;
    case 0xC0: return SDL_SCANCODE_GRAVE;
    case 0xDB: return SDL_SCANCODE_LEFTBRACKET;
    case 0xDC: return SDL_SCANCODE_BACKSLASH;
    case 0xDD: return SDL_SCANCODE_RIGHTBRACKET;
    case 0xDE: return SDL_SCANCODE_APOSTROPHE;
    default: return SDL_SCANCODE_UNKNOWN;
    }
}

bool key_down(const bool* kb, int n, int vk) {
    if (vk == VK_SHIFT) return key_down(kb, n, VK_LSHIFT) || key_down(kb, n, VK_RSHIFT);
    if (vk == VK_CONTROL) return key_down(kb, n, VK_LCONTROL) || key_down(kb, n, VK_RCONTROL);
    if (vk == VK_MENU) return key_down(kb, n, VK_LMENU) || key_down(kb, n, VK_RMENU);
    const SDL_Scancode sc = scancode_of(vk);
    return sc != SDL_SCANCODE_UNKNOWN && static_cast<int>(sc) < n && kb[sc];
}

std::atomic<bool> g_was_down[256];   // the "went down since last call" memory per virtual key

}  // namespace

extern "C" {

SHORT GetAsyncKeyState(int vk) {
    if (vk <= 0 || vk > 255) return 0;
    bool down = false;
    if (vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON) {
        const SDL_MouseButtonFlags f = SDL_GetMouseState(nullptr, nullptr);
        down = (f & (vk == VK_LBUTTON ? SDL_BUTTON_LMASK : vk == VK_RBUTTON ? SDL_BUTTON_RMASK : SDL_BUTTON_MMASK)) != 0;
    } else {
        int n = 0;
        const bool* kb = SDL_GetKeyboardState(&n);
        down = kb && key_down(kb, n, vk);
    }
    const bool before = g_was_down[vk].exchange(down);
    return static_cast<SHORT>((down ? 0x8000 : 0) | ((down && !before) ? 0x0001 : 0));
}

HWND GetForegroundWindow() { return nxrt::platform::focused() ? nxrt::platform::native_hwnd() : nullptr; }

}  // extern "C"
