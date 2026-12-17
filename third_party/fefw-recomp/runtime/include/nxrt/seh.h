// SPDX-License-Identifier: GPL-3.0-or-later
// NXRT_TRY / NXRT_EXCEPT: structured exception handling for "probe memory that may have been unmapped". On Windows these are __try and
// __except. clang offers no SEH off Windows, and a macro named __try would also clash with libstdc++'s own, so the runtime spells the
// construct with these names.
//
// On POSIX a guard frame (thread-local stack of sigsetjmp buffers) takes the role: win32_shim.cpp's signal dispatcher runs the vectored
// handlers first (write watch gets its chance, as on Windows) and then jumps to the innermost frame. The filter expression is evaluated
// but treated as EXCEPTION_EXECUTE_HANDLER; GetExceptionCode/GetExceptionInformation answer from the last fault. The guarded body must
// hold no C++ objects with destructors (the same rule as __try).
#pragma once
#include <windows.h>

#ifdef NXRT_LINUX
#include <setjmp.h>
namespace nxrt::posix {
struct GuardFrame {
    sigjmp_buf jb;
    GuardFrame* prev = nullptr;
    bool pushed = false;
    void push();
    void pop();
    ~GuardFrame() { pop(); }
};
EXCEPTION_POINTERS* guard_info();
}  // namespace nxrt::posix
#define GetExceptionInformation() (nxrt::posix::guard_info())
#define GetExceptionCode() (nxrt::posix::guard_info()->ExceptionRecord->ExceptionCode)
#define NXRT_TRY if (nxrt::posix::GuardFrame _nxrt_guard; (_nxrt_guard.push(), sigsetjmp(_nxrt_guard.jb, 1) == 0))
#define NXRT_EXCEPT(...) else if (_nxrt_guard.pop(), (void)(__VA_ARGS__), true)
#else
#define NXRT_TRY __try
#define NXRT_EXCEPT(...) __except (__VA_ARGS__)
#endif
