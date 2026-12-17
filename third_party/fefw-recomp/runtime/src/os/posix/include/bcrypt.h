// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <bcrypt.h>: system RNG only (getrandom).
#pragma once
#include <windows.h>
#include <sys/random.h>
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG 2
typedef void* BCRYPT_ALG_HANDLE;
static inline NTSTATUS BCryptGenRandom(BCRYPT_ALG_HANDLE, unsigned char* buf, ULONG n, ULONG) {
    return getrandom(buf, n, 0) == (ssize_t)n ? 0 : (NTSTATUS)0xC0000001;
}
