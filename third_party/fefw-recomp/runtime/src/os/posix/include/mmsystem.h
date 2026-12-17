// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <mmsystem.h>: the system timer needs no resolution request here.
#pragma once
#include <windows.h>
typedef UINT MMRESULT;
#define TIMERR_NOERROR 0
static inline MMRESULT timeBeginPeriod(UINT) { return TIMERR_NOERROR; }
static inline MMRESULT timeEndPeriod(UINT) { return TIMERR_NOERROR; }
