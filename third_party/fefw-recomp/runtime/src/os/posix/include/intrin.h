// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <intrin.h>: the few MSVC intrinsics and CRT extensions the runtime uses.
#pragma once
#include <x86intrin.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <cpuid.h>

#define YieldProcessor() _mm_pause()
#define MemoryBarrier() __sync_synchronize()
#define _ReadWriteBarrier() __asm__ __volatile__("" ::: "memory")
#define __debugbreak() __builtin_trap()

#undef __cpuid
#undef __cpuidex
#define __cpuid(info, leaf) __nxrt_cpuidex((info), (leaf), 0)
#define __cpuidex(info, leaf, sub) __nxrt_cpuidex((info), (leaf), (sub))
static inline void __nxrt_cpuidex(int info[4], int leaf, int sub) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    __cpuid_count((unsigned)leaf, (unsigned)sub, a, b, c, d);
    info[0] = (int)a; info[1] = (int)b; info[2] = (int)c; info[3] = (int)d;
}

#include "nxrt_crt_compat.h"
