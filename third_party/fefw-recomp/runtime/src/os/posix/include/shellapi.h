// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <shellapi.h>: ShellExecuteW opens a URL with xdg-open.
#pragma once
#include <windows.h>
HINSTANCE ShellExecuteW(HWND, LPCWSTR verb, LPCWSTR file, LPCWSTR params, LPCWSTR dir, int show);
