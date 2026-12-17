// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <objbase.h>: there is no COM; initialisation calls succeed trivially.
#pragma once
#include <windows.h>
#define COINIT_MULTITHREADED 0
static inline HRESULT CoInitializeEx(void*, DWORD) { return S_OK; }
static inline void CoUninitialize() {}
