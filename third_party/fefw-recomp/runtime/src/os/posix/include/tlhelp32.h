// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <tlhelp32.h>: thread snapshots of the own process, read from /proc/self/task.
#pragma once
#include <windows.h>
#define TH32CS_SNAPTHREAD 4
typedef struct tagTHREADENTRY32 { DWORD dwSize, cntUsage, th32ThreadID, th32OwnerProcessID; LONG tpBasePri, tpDeltaPri; DWORD dwFlags; } THREADENTRY32;
extern "C++" {
HANDLE CreateToolhelp32Snapshot(DWORD flags, DWORD pid);
BOOL Thread32First(HANDLE, THREADENTRY32*);
BOOL Thread32Next(HANDLE, THREADENTRY32*);
}
