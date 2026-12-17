// SPDX-License-Identifier: GPL-3.0-or-later
// Second part of the Linux Win32 shim: exceptions raised by the runtime itself, ini files, thread snapshots, small queries.
#ifndef NXRT_LINUX
#error "win32_shim2.cpp is part of the Linux build only"
#endif
#include "win32_shim.h"

#include <windows.h>
#include <tlhelp32.h>
#include <shellapi.h>

#include <dirent.h>
#include <dlfcn.h>
#include <sched.h>
#include <spawn.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

using namespace nxrt::posix;

// Runs the vectored handlers synchronously for an exception the runtime raises itself (guest abort paths). Handlers see the same
// EXCEPTION_RECORD a hardware fault would give them. When nobody continues, noncontinuable exceptions end the process.
void RaiseException(DWORD code, DWORD flags, DWORD nargs, const ULONG_PTR* args) {
    install_signal_dispatch();
    // Reuse the signal path: it gathers CONTEXT and walks the handler chain on the alternate stack. A user signal carries the code.
    static thread_local struct { DWORD code, flags, nargs; ULONG_PTR args[EXCEPTION_MAXIMUM_PARAMETERS]; } pending;
    pending.code = code; pending.flags = flags; pending.nargs = nargs > EXCEPTION_MAXIMUM_PARAMETERS ? EXCEPTION_MAXIMUM_PARAMETERS : nargs;
    for (DWORD i = 0; i < pending.nargs; ++i) pending.args[i] = args[i];
    extern void nxrt_posix_raise(DWORD, DWORD, DWORD, const ULONG_PTR*);
    nxrt_posix_raise(code, flags, pending.nargs, pending.args);
}
BOOL SetThreadStackGuarantee(ULONG*) { return TRUE; }

static thread_local PROCESSOR_NUMBER t_ideal{};
BOOL GetThreadIdealProcessorEx(HANDLE, PROCESSOR_NUMBER* p) { *p = t_ideal; return TRUE; }
BOOL SetThreadIdealProcessorEx(HANDLE, PROCESSOR_NUMBER* p, PROCESSOR_NUMBER* prev) { if (prev) *prev = t_ideal; t_ideal = *p; return TRUE; }   // a hint only

DWORD GetPrivateProfileStringA(LPCSTR section, LPCSTR key, LPCSTR def, LPSTR out, DWORD n, LPCSTR file) {
    std::string val = def ? def : "";
    std::ifstream in(host_path(file ? file : "", false));
    std::string line, cur;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t b = line.find_first_not_of(" \t");
        if (b == std::string::npos || line[b] == ';' || line[b] == '#') continue;
        line = line.substr(b);
        if (line[0] == '[') { const size_t e = line.find(']'); cur = e == std::string::npos ? "" : line.substr(1, e - 1); continue; }
        if (strcasecmp(cur.c_str(), section) != 0) continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        while (!k.empty() && k.back() == ' ') k.pop_back();
        if (strcasecmp(k.c_str(), key) != 0) continue;
        size_t vb = line.find_first_not_of(" \t", eq + 1);
        val = vb == std::string::npos ? "" : line.substr(vb);
        break;
    }
    if (n == 0) return 0;
    const size_t k = std::min<size_t>(val.size(), n - 1);
    memcpy(out, val.data(), k); out[k] = 0;
    return static_cast<DWORD>(k);
}
UINT GetPrivateProfileIntA(LPCSTR section, LPCSTR key, INT def, LPCSTR file) {
    char buf[64]; GetPrivateProfileStringA(section, key, "", buf, sizeof buf, file);
    return buf[0] ? static_cast<UINT>(strtol(buf, nullptr, 0)) : static_cast<UINT>(def);
}
LONG CompareFileTime(const FILETIME* a, const FILETIME* b) {
    const uint64_t x = (uint64_t(a->dwHighDateTime) << 32) | a->dwLowDateTime, y = (uint64_t(b->dwHighDateTime) << 32) | b->dwLowDateTime;
    return x < y ? -1 : x > y ? 1 : 0;
}
DWORD GetGuiResources(HANDLE, DWORD) { return 0; }
BOOL GetModuleHandleExA(DWORD flags, LPCSTR p, HMODULE* out) {
    Dl_info info{};
    if (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) {
        if (!dladdr(p, &info)) return FALSE;
        *out = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    } else *out = dlopen(p, RTLD_NOW | RTLD_NOLOAD);
    return *out != nullptr;
}

// Thread snapshot: the handle carries the list of task ids read when it was made.
namespace { struct Snap { std::vector<DWORD> ids; size_t next = 0; }; }
HANDLE CreateToolhelp32Snapshot(DWORD, DWORD) {
    auto* s = new Snap;
    if (DIR* d = opendir("/proc/self/task")) { while (dirent* e = readdir(d)) if (e->d_name[0] != '.') s->ids.push_back(static_cast<DWORD>(atoi(e->d_name))); closedir(d); }
    return s;
}
static BOOL snap_next(HANDLE h, THREADENTRY32* te) {
    auto* s = static_cast<Snap*>(h);
    if (!s || s->next >= s->ids.size()) return FALSE;
    te->th32ThreadID = s->ids[s->next++]; te->th32OwnerProcessID = GetCurrentProcessId(); return TRUE;
}
BOOL Thread32First(HANDLE h, THREADENTRY32* te) { static_cast<Snap*>(h)->next = 0; return snap_next(h, te); }
BOOL Thread32Next(HANDLE h, THREADENTRY32* te) { return snap_next(h, te); }

HINSTANCE ShellExecuteW(HWND, LPCWSTR, LPCWSTR file, LPCWSTR, LPCWSTR, int) {
    const std::string url = to_utf8(file);
    const char* argv[] = {"xdg-open", url.c_str(), nullptr};
    pid_t pid;
    extern char** environ;
    return posix_spawnp(&pid, "xdg-open", nullptr, nullptr, const_cast<char* const*>(argv), environ) == 0 ? reinterpret_cast<HINSTANCE>(33) : reinterpret_cast<HINSTANCE>(2);
}

// ---------------------------------------------------------------------------------------------------------------------
// fibers on ucontext. A fiber never migrates between threads (the runtime keeps each guest thread's fibers on that thread), so the
// "current fiber" is a thread-local pointer that SwitchToFiber moves.
// ---------------------------------------------------------------------------------------------------------------------
#include <sys/mman.h>
#include <ucontext.h>
namespace {
struct Fiber {
    ucontext_t uc;
    void* stack = nullptr;
    size_t stack_size = 0;
    LPFIBER_START_ROUTINE fn = nullptr;
    LPVOID arg = nullptr;
    bool thread_fiber = false;
};
thread_local Fiber* t_cur_fiber = nullptr;
constexpr size_t kFiberStack = 1u << 20;   // the Windows default reserve

void fiber_trampoline(unsigned lo, unsigned hi) {
    auto* f = reinterpret_cast<Fiber*>((static_cast<uintptr_t>(hi) << 32) | lo);
    f->fn(f->arg);
    // A fiber function that returns ends the thread on Windows; the runtime's entries never return.
    fprintf(stderr, "fatal: a fiber function returned\n");
    abort();
}
}  // namespace

LPVOID ConvertThreadToFiberEx(LPVOID arg, DWORD) {
    if (t_cur_fiber) { SetLastError(1280 /*ERROR_ALREADY_FIBER*/); return nullptr; }
    auto* f = new Fiber();
    f->thread_fiber = true; f->arg = arg;
    t_cur_fiber = f;
    return f;
}
LPVOID ConvertThreadToFiber(LPVOID arg) { return ConvertThreadToFiberEx(arg, 0); }
BOOL ConvertFiberToThread() { if (!t_cur_fiber || !t_cur_fiber->thread_fiber) return FALSE; delete t_cur_fiber; t_cur_fiber = nullptr; return TRUE; }
LPVOID CreateFiberEx(SIZE_T commit, SIZE_T reserve, DWORD, LPFIBER_START_ROUTINE fn, LPVOID arg) {
    auto* f = new Fiber();
    size_t sz = reserve ? reserve : commit ? commit : kFiberStack;
    sz = (sz + 0xFFFF) & ~size_t(0xFFFF);
    // one inaccessible page below the stack turns an overflow into a fault instead of silent corruption
    void* mem = mmap(nullptr, sz + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
    if (mem == MAP_FAILED) { delete f; SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
    mprotect(mem, 4096, PROT_NONE);
    f->stack = mem; f->stack_size = sz + 4096; f->fn = fn; f->arg = arg;
    getcontext(&f->uc);
    f->uc.uc_stack.ss_sp = static_cast<char*>(mem) + 4096;
    f->uc.uc_stack.ss_size = sz;
    f->uc.uc_link = nullptr;
    const uintptr_t p = reinterpret_cast<uintptr_t>(f);
    makecontext(&f->uc, reinterpret_cast<void (*)()>(fiber_trampoline), 2, static_cast<unsigned>(p & 0xFFFFFFFFu), static_cast<unsigned>(p >> 32));
    return f;
}
LPVOID CreateFiber(SIZE_T stack, LPFIBER_START_ROUTINE fn, LPVOID arg) { return CreateFiberEx(0, stack, 0, fn, arg); }
void DeleteFiber(LPVOID p) {
    auto* f = static_cast<Fiber*>(p);
    if (!f || f == t_cur_fiber) return;
    if (f->stack) munmap(f->stack, f->stack_size);
    delete f;
}
void SwitchToFiber(LPVOID p) {
    auto* to = static_cast<Fiber*>(p);
    Fiber* from = t_cur_fiber;
    if (!from || !to || from == to) return;
    t_cur_fiber = to;
    swapcontext(&from->uc, &to->uc);
    t_cur_fiber = from;   // resumed: this fiber is current again
}
LPVOID GetCurrentFiber() { return t_cur_fiber; }

BOOL GetSystemTimes(FILETIME* idle, FILETIME* kernel, FILETIME* user) {
    FILE* f = fopen("/proc/stat", "r");
    if (!f) return FALSE;
    unsigned long long u = 0, n = 0, s = 0, i = 0, w = 0, irq = 0, sirq = 0;
    const int got = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu", &u, &n, &s, &i, &w, &irq, &sirq);
    fclose(f);
    if (got < 4) return FALSE;
    const uint64_t tick = 10000000ull / static_cast<uint64_t>(sysconf(_SC_CLK_TCK));   // 100 ns units per clock tick
    auto put = [tick](FILETIME* ft, unsigned long long ticks) { if (!ft) return; const uint64_t v = ticks * tick; ft->dwLowDateTime = static_cast<DWORD>(v); ft->dwHighDateTime = static_cast<DWORD>(v >> 32); };
    put(idle, i + w); put(kernel, s + irq + sirq + i + w); put(user, u + n);   // Windows counts idle inside kernel time
    return TRUE;
}
UINT GetTempFileNameA(LPCSTR dir, LPCSTR prefix, UINT unique, LPSTR out) {
    std::string tmpl = host_path(dir ? dir : "/tmp", false) + "/" + (prefix ? std::string(prefix, strnlen(prefix, 3)) : "") + "XXXXXX";
    (void)unique;
    std::vector<char> b(tmpl.begin(), tmpl.end()); b.push_back(0);
    const int fd = mkstemp(b.data());
    if (fd < 0) return 0;
    close(fd);
    strncpy(out, b.data(), MAX_PATH - 1); out[MAX_PATH - 1] = 0;
    return 1;
}

// The environment as one block of NUL-terminated "NAME=value" strings ended by an empty string, as Win32 returns it.
extern "C" LPCH GetEnvironmentStringsA() {
    extern char** environ;
    size_t n = 1;
    for (char** e = environ; e && *e; ++e) n += strlen(*e) + 1;
    char* out = static_cast<char*>(malloc(n + 1));
    if (!out) return nullptr;
    char* p = out;
    for (char** e = environ; e && *e; ++e) { const size_t l = strlen(*e) + 1; memcpy(p, *e, l); p += l; }
    *p = 0;
    return out;
}
extern "C" BOOL FreeEnvironmentStringsA(LPCH b) { free(b); return TRUE; }
