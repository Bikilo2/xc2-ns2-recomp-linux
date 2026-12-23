// SPDX-License-Identifier: GPL-3.0-or-later
// Included before every source file of third_party/ffx_fsr3 (cmake/gfx.cmake): what AMD's files take from Microsoft's compiler and C library, and
// the Vulkan entry points through volk as everywhere else in the runtime. Three lines of the files themselves are changed (its README.txt).
#pragma once
#include <volk.h>

#include <bit>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <locale>

#ifndef FFX_UNUSED
#define FFX_UNUSED(x) ((void)(x))
#endif

template <class T, size_t N>
constexpr size_t fsr3_countof(const T (&)[N]) { return N; }
#ifndef _countof
#define _countof(a) fsr3_countof(a)
#endif

// The copies cut a string that does not fit; it always ends with a zero.
inline int fsr3_wcscpy(wchar_t* dst, size_t n, const wchar_t* src) {
    if (!dst || !n) return 22;
    const size_t len = src ? wcsnlen(src, n - 1) : 0;
    if (len) std::wmemcpy(dst, src, len);
    dst[len] = L'\0';
    return 0;
}
inline int fsr3_strcpy(char* dst, size_t n, const char* src) {
    if (!dst || !n) return 22;
    const size_t len = src ? strnlen(src, n - 1) : 0;
    if (len) std::memcpy(dst, src, len);
    dst[len] = '\0';
    return 0;
}
template <size_t N>
inline int wcscpy_s(wchar_t (&dst)[N], const wchar_t* src) { return fsr3_wcscpy(dst, N, src); }
inline int wcscpy_s(wchar_t* dst, size_t n, const wchar_t* src) { return fsr3_wcscpy(dst, n, src); }
inline int strcpy_s(char* dst, size_t n, const char* src) { return fsr3_strcpy(dst, n, src); }
__attribute__((format(printf, 3, 4))) inline int sprintf_s(char* dst, size_t n, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const int len = std::vsnprintf(dst, n, format, args);
    va_end(args);
    return len < 0 ? 0 : len < static_cast<int>(n) ? len : static_cast<int>(n) - 1;
}
// Resource names, for debug labels. They are ASCII; the C library's wcstombs would depend on the process locale.
inline int wcstombs_s(size_t* converted, char* dst, size_t n, const wchar_t* src, size_t count) {
    if (!dst || !n) return 22;
    size_t i = 0;
    if (src)
        for (; i + 1 < n && i < count && src[i]; ++i) dst[i] = src[i] > 0 && src[i] < 128 ? static_cast<char>(src[i]) : '?';
    dst[i] = '\0';
    if (converted) *converted = i + 1;
    return 0;
}
