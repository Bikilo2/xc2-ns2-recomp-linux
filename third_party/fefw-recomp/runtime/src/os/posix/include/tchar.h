// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <tchar.h>: the narrow-character mapping is enough for the headers that include it.
#pragma once
#include <windows.h>
typedef char TCHAR;
#define _T(x) x
#define TEXT(x) x
