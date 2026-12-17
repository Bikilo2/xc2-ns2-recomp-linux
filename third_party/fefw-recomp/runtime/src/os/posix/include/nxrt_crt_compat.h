// SPDX-License-Identifier: GPL-3.0-or-later
// MSVC CRT extensions the runtime and its tests use without including a Windows header. Force-included on Linux (CMakeLists.txt).
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#ifdef __cplusplus
static inline int _putenv_s(const char* name, const char* value) { return (!value || !*value) ? unsetenv(name) : setenv(name, value, 1); }   // an empty value removes the variable, as on Windows
static inline unsigned long long _strtoui64(const char* s, char** end, int base) { return strtoull(s, end, base); }
static inline long long _strtoi64(const char* s, char** end, int base) { return strtoll(s, end, base); }
static inline int nxrt_localtime_s(struct tm* out, const time_t* t) { return localtime_r(t, out) ? 0 : -1; }
static inline int nxrt_gmtime_s(struct tm* out, const time_t* t) { return gmtime_r(t, out) ? 0 : -1; }
#define localtime_s nxrt_localtime_s
#define gmtime_s nxrt_gmtime_s
static inline void* _aligned_malloc(size_t size, size_t align) {
    void* p = nullptr;
    if (align < sizeof(void*)) align = sizeof(void*);
    return posix_memalign(&p, align, size) == 0 ? p : nullptr;
}
static inline void _aligned_free(void* p) { free(p); }
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#define _wcsicmp wcscasecmp
#define _snprintf snprintf
#define _vsnprintf vsnprintf
#endif
