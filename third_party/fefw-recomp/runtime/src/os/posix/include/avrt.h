// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <avrt.h>: MMCSS does not exist; the calls report "no task registered".
#pragma once
#include <windows.h>
#define AVRT_PRIORITY_HIGH 1
#define AVRT_PRIORITY_NORMAL 0
static inline HANDLE AvSetMmThreadCharacteristicsW(LPCWSTR, DWORD* task) { if (task) *task = 0; return nullptr; }
static inline BOOL AvSetMmThreadPriority(HANDLE, int) { return FALSE; }
static inline BOOL AvRevertMmThreadCharacteristics(HANDLE) { return TRUE; }
