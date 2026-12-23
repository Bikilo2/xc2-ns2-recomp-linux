// SPDX-License-Identifier: GPL-3.0-or-later
// Linux implementation of the Win32 subset declared in include/windows.h: handles and waits, SRW locks, condition variables, files,
// strings, virtual memory primitives, processor topology and a signal-backed model of vectored exception handling.
#ifndef NXRT_LINUX
#error "win32_shim.cpp is part of the Linux build only"
#endif
#include "win32_shim.h"

#include <windows.h>
#include <psapi.h>
#include "nxrt/seh.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits>
#include <linux/futex.h>
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <spawn.h>
#include <ucontext.h>
#include <unistd.h>
#include <vector>

using namespace nxrt::posix;

// ---------------------------------------------------------------------------------------------------------------------
// last error
// ---------------------------------------------------------------------------------------------------------------------
static thread_local DWORD t_last_error = 0;
DWORD GetLastError() { return t_last_error; }
void SetLastError(DWORD e) { t_last_error = e; }

static DWORD errno_to_win(int e) {
    switch (e) {
    case 0: return ERROR_SUCCESS;
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES: case EPERM: case EROFS: return ERROR_ACCESS_DENIED;
    case EEXIST: return ERROR_ALREADY_EXISTS;
    case ENOMEM: return ERROR_NOT_ENOUGH_MEMORY;
    case EINVAL: return ERROR_INVALID_PARAMETER;
    case EBADF: return ERROR_INVALID_HANDLE;
    default: return ERROR_ACCESS_DENIED;
    }
}
static BOOL fail_errno() { t_last_error = errno_to_win(errno); return FALSE; }

int64_t nxrt::posix::monotonic_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000000ll + ts.tv_nsec;
}

// ---------------------------------------------------------------------------------------------------------------------
// strings and paths
// ---------------------------------------------------------------------------------------------------------------------
std::string nxrt::posix::to_utf8(const wchar_t* w, int n) {
    std::string out;
    if (!w) return out;
    if (n < 0) n = static_cast<int>(wcslen(w));
    for (int i = 0; i < n; ++i) {
        uint32_t c = static_cast<uint32_t>(w[i]);
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) { out += static_cast<char>(0xC0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += static_cast<char>(0xE0 | (c >> 12)); out += static_cast<char>(0x80 | ((c >> 6) & 0x3F)); out += static_cast<char>(0x80 | (c & 0x3F)); }
        else { out += static_cast<char>(0xF0 | (c >> 18)); out += static_cast<char>(0x80 | ((c >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((c >> 6) & 0x3F)); out += static_cast<char>(0x80 | (c & 0x3F)); }
    }
    return out;
}
std::wstring nxrt::posix::to_wide(const char* s, int n) {
    std::wstring out;
    if (!s) return out;
    if (n < 0) n = static_cast<int>(strlen(s));
    for (int i = 0; i < n;) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp; int len;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c >> 5) == 6) { cp = c & 0x1F; len = 2; }
        else if ((c >> 4) == 14) { cp = c & 0x0F; len = 3; }
        else if ((c >> 3) == 30) { cp = c & 0x07; len = 4; }
        else { cp = 0xFFFD; len = 1; }
        for (int k = 1; k < len && i + k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        out += static_cast<wchar_t>(cp);
        i += len;
    }
    return out;
}

int WideCharToMultiByte(UINT, DWORD, LPCWSTR w, int nw, LPSTR out, int nout, LPCSTR, BOOL* used) {
    if (used) *used = FALSE;
    if (!w) return 0;
    const bool z = nw < 0;
    const std::string s = to_utf8(w, z ? -1 : nw);
    const int need = static_cast<int>(s.size()) + (z ? 1 : 0);
    if (nout == 0) return need;
    if (nout < need) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    memcpy(out, s.data(), s.size());
    if (z) out[s.size()] = 0;
    return need;
}
int MultiByteToWideChar(UINT, DWORD, LPCSTR s, int ns, LPWSTR out, int nout) {
    if (!s) return 0;
    const bool z = ns < 0;
    const std::wstring w = to_wide(s, z ? -1 : ns);
    const int need = static_cast<int>(w.size()) + (z ? 1 : 0);
    if (nout == 0) return need;
    if (nout < need) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    memcpy(out, w.data(), w.size() * sizeof(wchar_t));
    if (z) out[w.size()] = 0;
    return need;
}

std::string nxrt::posix::host_path(const std::string& in, bool for_create) {
    std::string p = in;
    for (char& c : p) if (c == '\\') c = '/';
    if (p.rfind("//?/", 0) == 0) p.erase(0, 4);
    if (p.size() >= 2 && p[1] == ':' && ((p[0] | 0x20) >= 'a' && (p[0] | 0x20) <= 'z')) p.erase(0, 2);   // "C:" has no meaning here
    if (p.empty()) return p;
    struct stat st;
    if (lstat(p.c_str(), &st) == 0) return p;
    // Case-insensitive walk: resolve each component against the directory listing when the exact name is absent.
    std::string out = p[0] == '/' ? "/" : "";
    size_t i = 0;
    while (i < p.size()) {
        while (i < p.size() && p[i] == '/') ++i;
        if (i >= p.size()) break;
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        const std::string comp = p.substr(i, j - i);
        const bool last = j >= p.size();
        std::string cand = out + (out.empty() || out.back() == '/' ? "" : "/") + comp;
        if (comp == "." || comp == ".." || lstat(cand.c_str(), &st) == 0 || (for_create && last)) { out = cand; i = j; continue; }
        bool found = false;
        if (DIR* d = opendir(out.empty() ? "." : out.c_str())) {
            while (dirent* e = readdir(d)) {
                if (strcasecmp(e->d_name, comp.c_str()) == 0) {
                    out += (out.empty() || out.back() == '/' ? "" : "/");
                    out += e->d_name;
                    found = true;
                    break;
                }
            }
            closedir(d);
        }
        if (!found) { out = cand; }   // nothing matches; the caller gets ENOENT from the original spelling
        i = j;
    }
    return out;
}
static std::string hp(LPCSTR p, bool create = false) { return host_path(p ? p : "", create); }
static std::string hpw(LPCWSTR p, bool create = false) { return host_path(to_utf8(p), create); }

FILE* nxrt_posix_wfopen(const wchar_t* path, const wchar_t* mode) {
    return fopen(host_path(to_utf8(path), true).c_str(), to_utf8(mode).c_str());
}

// ---------------------------------------------------------------------------------------------------------------------
// handle objects and waits. All waitable state shares one mutex and one condition variable: the waits here are rare and
// short (timers, events, thread joins), never the hot guest synchronisation path (that is os/sync.cpp on SRW locks).
// ---------------------------------------------------------------------------------------------------------------------
namespace {
enum class Kind { Event, Semaphore, Mutex, Timer, Thread, File, Find, Mapping, Process, Snapshot };
struct Obj {
    Kind kind;
    std::atomic<int> refs{1};
    // Event / Semaphore / Mutex / Timer
    bool manual = false, signaled = false;
    LONG count = 0, max = 0;
    pid_t owner = 0; int depth = 0;
    int64_t due_ns = 0; LONG period_ms = 0; bool armed = false;
    // Thread
    pthread_t th{}; pid_t tid = 0; bool done = false; DWORD exit_code = STILL_ACTIVE; bool detached_self = false;
    LPTHREAD_START_ROUTINE entry = nullptr; LPVOID arg = nullptr; std::atomic<bool> suspended{false}; bool tid_ready = false; int prio = 0;
    // Process (a child started by CreateProcessA)
    pid_t pid = 0; bool reaped = false;
    // File / Mapping
    int fd = -1; bool owns_fd = true; std::shared_ptr<nxrt::posix::Section> sec;
    // Find
    std::vector<WIN32_FIND_DATAA> found; size_t next = 0;
    // Snapshot (next is its read position too)
    std::vector<uint32_t> ids;
    explicit Obj(Kind k) : kind(k) {}
};
std::mutex g_wait_mu;
std::condition_variable& g_wait_cv = *new std::condition_variable;   // never destroyed: a detached waiter would block exit()
Obj* O(HANDLE h) { return (h == nullptr || h == INVALID_HANDLE_VALUE || (intptr_t)h < 0) ? nullptr : static_cast<Obj*>(h); }
pid_t gettid_() { return static_cast<pid_t>(syscall(SYS_gettid)); }
constexpr intptr_t kPseudoProcess = -1, kPseudoThread = -2;

void timer_roll(Obj* o, int64_t now) {   // call under g_wait_mu
    if (o->armed && !o->signaled && now >= o->due_ns) {
        o->signaled = true;
        if (o->period_ms > 0) { o->due_ns += int64_t(o->period_ms) * 1000000ll; o->signaled = true; }
        else o->armed = false;
    }
}
// Try to take ownership of o; true when the wait on it is satisfied. Under g_wait_mu.
bool try_acquire(Obj* o, pid_t me, int64_t now) {
    switch (o->kind) {
    case Kind::Event: if (!o->signaled) return false; if (!o->manual) o->signaled = false; return true;
    case Kind::Semaphore: if (o->count <= 0) return false; --o->count; return true;
    case Kind::Mutex: if (o->depth > 0 && o->owner != me) return false; o->owner = me; ++o->depth; return true;
    case Kind::Timer: timer_roll(o, now); if (!o->signaled) return false; if (!o->manual) o->signaled = false; return true;
    case Kind::Thread: return o->done;
    case Kind::Process: {
        if (!o->pid) return false;
        if (!o->reaped) {
            int st = 0;
            const pid_t w = waitpid(o->pid, &st, WNOHANG);
            if (w == -1 && errno == ECHILD) {   // not our child (OpenProcess): signalled once the pid is gone
                if (kill(o->pid, 0) == 0 || errno != ESRCH) return false;
                o->reaped = true; o->exit_code = 0;
                return true;
            }
            if (w != o->pid) return false;
            o->reaped = true;
            o->exit_code = WIFEXITED(st) ? static_cast<DWORD>(WEXITSTATUS(st))
                         : WIFSIGNALED(st) ? (WTERMSIG(st) == SIGSEGV || WTERMSIG(st) == SIGBUS ? EXCEPTION_ACCESS_VIOLATION : 0xC0000000u | static_cast<DWORD>(WTERMSIG(st)))
                         : 1;
        }
        return true;
    }
    default: return false;
    }
}
DWORD wait_many(DWORD n, const HANDLE* hs, BOOL all, DWORD ms) {
    std::vector<Obj*> objs(n);
    for (DWORD i = 0; i < n; ++i) { objs[i] = O(hs[i]); if (!objs[i]) { SetLastError(ERROR_INVALID_HANDLE); return WAIT_FAILED; } }
    const pid_t me = gettid_();
    const int64_t deadline = ms == INFINITE ? INT64_MAX : monotonic_ns() + int64_t(ms) * 1000000ll;
    std::unique_lock<std::mutex> lk(g_wait_mu);
    for (;;) {
        const int64_t now = monotonic_ns();
        if (!all) {
            for (DWORD i = 0; i < n; ++i) if (try_acquire(objs[i], me, now)) return WAIT_OBJECT_0 + i;
        } else {
            // all-or-nothing: only probe signalled state without consuming, then consume
            bool ready = true;
            for (Obj* o : objs) {
                if (o->kind == Kind::Timer) timer_roll(o, now);
                const bool sig = o->kind == Kind::Event || o->kind == Kind::Timer ? o->signaled
                               : o->kind == Kind::Semaphore ? o->count > 0
                               : o->kind == Kind::Mutex ? (o->depth == 0 || o->owner == me)
                               : o->kind == Kind::Thread ? o->done : false;
                if (!sig) { ready = false; break; }
            }
            if (ready) { for (Obj* o : objs) try_acquire(o, me, now); return WAIT_OBJECT_0; }
        }
        if (now >= deadline) return WAIT_TIMEOUT;
        int64_t wake = deadline;
        for (Obj* o : objs) {
            if (o->kind == Kind::Timer && o->armed && o->due_ns < wake) wake = o->due_ns;
            if (o->kind == Kind::Process && o->pid && !o->reaped && now + 2000000 < wake) wake = now + 2000000;   // children are polled: no futex for SIGCHLD here
        }
        if (wake == INT64_MAX) g_wait_cv.wait(lk);
        else g_wait_cv.wait_for(lk, std::chrono::nanoseconds(std::max<int64_t>(wake - now, 1000)));
    }
}
} // namespace

void* nxrt::posix::make_snapshot(std::vector<uint32_t> ids) {
    auto* o = new Obj(Kind::Snapshot);
    o->ids = std::move(ids);
    return o;
}
bool nxrt::posix::snapshot_next(void* h, bool first, uint32_t* id) {
    Obj* o = O(h);
    if (!o || o->kind != Kind::Snapshot) return false;
    if (first) o->next = 0;
    if (o->next >= o->ids.size()) return false;
    *id = o->ids[o->next++];
    return true;
}

DWORD WaitForSingleObject(HANDLE h, DWORD ms) { return wait_many(1, &h, FALSE, ms); }
DWORD WaitForMultipleObjects(DWORD n, const HANDLE* h, BOOL all, DWORD ms) { return wait_many(n, h, all, ms); }

BOOL CloseHandle(HANDLE h) {
    Obj* o = O(h);
    if (!o) { return (intptr_t)h == kPseudoProcess || (intptr_t)h == kPseudoThread ? TRUE : (SetLastError(ERROR_INVALID_HANDLE), FALSE); }
    if (o->refs.fetch_sub(1) == 1) {
        if (o->fd >= 0 && o->owns_fd) close(o->fd);
        delete o;
    }
    return TRUE;
}
// The object of the calling thread, the one that is signalled when it ends. A thread CreateThread made has it already; any other thread
// (the main thread, a std::thread) gets one on first use, finished by a thread-local destructor.
static void thread_finish(Obj* o, DWORD rc);
static thread_local Obj* t_thread_obj = nullptr;
static Obj* current_thread_obj() {
    if (t_thread_obj) return t_thread_obj;
    struct Adopted {
        Obj* o = nullptr;
        ~Adopted() { if (o) thread_finish(o, 0); }
    };
    static thread_local Adopted adopted;
    if (!adopted.o) {
        adopted.o = new Obj(Kind::Thread);
        adopted.o->th = pthread_self(); adopted.o->tid = gettid_();
    }
    return adopted.o;
}
BOOL DuplicateHandle(HANDLE, HANDLE src, HANDLE, HANDLE* dst, DWORD, BOOL, DWORD) {
    if ((intptr_t)src == kPseudoThread) {          // a real handle to the calling thread
        Obj* o = current_thread_obj();
        o->refs.fetch_add(1);
        *dst = o;
        return TRUE;
    }
    if ((intptr_t)src == kPseudoProcess) { *dst = new Obj(Kind::Process); return TRUE; }
    Obj* o = O(src);
    if (!o) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    o->refs.fetch_add(1);
    *dst = o;
    return TRUE;
}

HANDLE CreateEventA(LPSECURITY_ATTRIBUTES, BOOL manual, BOOL initial, LPCSTR) { SetLastError(ERROR_SUCCESS); auto* o = new Obj(Kind::Event); o->manual = manual; o->signaled = initial; return o; }
HANDLE CreateEventW(LPSECURITY_ATTRIBUTES a, BOOL m, BOOL i, LPCWSTR) { return CreateEventA(a, m, i, nullptr); }
HANDLE CreateSemaphoreA(LPSECURITY_ATTRIBUTES, LONG initial, LONG max, LPCSTR) { SetLastError(ERROR_SUCCESS); auto* o = new Obj(Kind::Semaphore); o->count = initial; o->max = max; return o; }
HANDLE CreateSemaphoreW(LPSECURITY_ATTRIBUTES a, LONG i, LONG m, LPCWSTR) { return CreateSemaphoreA(a, i, m, nullptr); }
HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES, BOOL owned, LPCSTR) { SetLastError(ERROR_SUCCESS); auto* o = new Obj(Kind::Mutex); if (owned) { o->owner = gettid_(); o->depth = 1; } return o; }
HANDLE CreateMutexW(LPSECURITY_ATTRIBUTES a, BOOL b, LPCWSTR) { return CreateMutexA(a, b, nullptr); }
BOOL SetEvent(HANDLE h) { Obj* o = O(h); if (!o) return FALSE; { std::lock_guard<std::mutex> lk(g_wait_mu); o->signaled = true; } g_wait_cv.notify_all(); return TRUE; }
BOOL ResetEvent(HANDLE h) { Obj* o = O(h); if (!o) return FALSE; std::lock_guard<std::mutex> lk(g_wait_mu); o->signaled = false; return TRUE; }
BOOL ReleaseSemaphore(HANDLE h, LONG n, LONG* prev) {
    Obj* o = O(h); if (!o) return FALSE;
    { std::lock_guard<std::mutex> lk(g_wait_mu); if (prev) *prev = o->count; if (o->count + n > o->max) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; } o->count += n; }
    g_wait_cv.notify_all();
    return TRUE;
}
BOOL ReleaseMutex(HANDLE h) {
    Obj* o = O(h); if (!o) return FALSE;
    { std::lock_guard<std::mutex> lk(g_wait_mu); if (o->depth == 0 || o->owner != gettid_()) { SetLastError(ERROR_NOT_SUPPORTED); return FALSE; } if (--o->depth == 0) o->owner = 0; }
    g_wait_cv.notify_all();
    return TRUE;
}
HANDLE CreateWaitableTimerExW(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD flags, DWORD) { SetLastError(ERROR_SUCCESS); auto* o = new Obj(Kind::Timer); o->manual = (flags & CREATE_WAITABLE_TIMER_MANUAL_RESET) != 0; return o; }
BOOL SetWaitableTimer(HANDLE h, const LARGE_INTEGER* due, LONG period, void*, LPVOID, BOOL) {
    Obj* o = O(h); if (!o || o->kind != Kind::Timer) return FALSE;
    { std::lock_guard<std::mutex> lk(g_wait_mu);
      const int64_t now = monotonic_ns();
      o->signaled = false;
      // negative = relative, in 100 ns units; positive = absolute FILETIME (treated as "now": the runtime uses relative only)
      o->due_ns = due->QuadPart < 0 ? now + (-due->QuadPart) * 100 : now;
      o->period_ms = period; o->armed = true; }
    g_wait_cv.notify_all();
    return TRUE;
}
BOOL CancelWaitableTimer(HANDLE h) { Obj* o = O(h); if (!o) return FALSE; std::lock_guard<std::mutex> lk(g_wait_mu); o->armed = false; o->signaled = false; return TRUE; }

// ---------------------------------------------------------------------------------------------------------------------
// time
// ---------------------------------------------------------------------------------------------------------------------
BOOL QueryPerformanceCounter(LARGE_INTEGER* v) { v->QuadPart = monotonic_ns(); return TRUE; }
BOOL QueryPerformanceFrequency(LARGE_INTEGER* v) { v->QuadPart = 1000000000ll; return TRUE; }
ULONGLONG GetTickCount64() { return static_cast<ULONGLONG>(monotonic_ns() / 1000000); }
DWORD GetTickCount() { return static_cast<DWORD>(GetTickCount64()); }
static void to_filetime(const timespec& ts, FILETIME* ft) {
    const uint64_t t = (uint64_t(ts.tv_sec) + 11644473600ull) * 10000000ull + ts.tv_nsec / 100;
    ft->dwLowDateTime = static_cast<DWORD>(t); ft->dwHighDateTime = static_cast<DWORD>(t >> 32);
}
void GetSystemTimeAsFileTime(FILETIME* ft) { timespec ts; clock_gettime(CLOCK_REALTIME, &ts); to_filetime(ts, ft); }
void GetSystemTimePreciseAsFileTime(FILETIME* ft) { GetSystemTimeAsFileTime(ft); }
static void to_systemtime(const struct tm& t, long ms, SYSTEMTIME* s) {
    s->wYear = t.tm_year + 1900; s->wMonth = t.tm_mon + 1; s->wDayOfWeek = t.tm_wday; s->wDay = t.tm_mday;
    s->wHour = t.tm_hour; s->wMinute = t.tm_min; s->wSecond = t.tm_sec; s->wMilliseconds = static_cast<WORD>(ms);
}
void GetLocalTime(SYSTEMTIME* s) { timespec ts; clock_gettime(CLOCK_REALTIME, &ts); struct tm t; localtime_r(&ts.tv_sec, &t); to_systemtime(t, ts.tv_nsec / 1000000, s); }
void GetSystemTime(SYSTEMTIME* s) { timespec ts; clock_gettime(CLOCK_REALTIME, &ts); struct tm t; gmtime_r(&ts.tv_sec, &t); to_systemtime(t, ts.tv_nsec / 1000000, s); }
BOOL FileTimeToSystemTime(const FILETIME* ft, SYSTEMTIME* s) {
    const uint64_t t = (uint64_t(ft->dwHighDateTime) << 32) | ft->dwLowDateTime;
    const time_t sec = static_cast<time_t>(t / 10000000ull) - 11644473600ll;
    struct tm tm; gmtime_r(&sec, &tm); to_systemtime(tm, (t / 10000) % 1000, s); return TRUE;
}
BOOL SystemTimeToTzSpecificLocalTime(const TIME_ZONE_INFORMATION*, const SYSTEMTIME* u, SYSTEMTIME* l) {
    struct tm t{}; t.tm_year = u->wYear - 1900; t.tm_mon = u->wMonth - 1; t.tm_mday = u->wDay; t.tm_hour = u->wHour; t.tm_min = u->wMinute; t.tm_sec = u->wSecond;
    const time_t sec = timegm(&t); struct tm lt; localtime_r(&sec, &lt); to_systemtime(lt, u->wMilliseconds, l); return TRUE;
}
static void cpu_times(clockid_t id, FILETIME* kernel, FILETIME* user) {
    timespec ts{}; clock_gettime(id, &ts);
    const uint64_t t = uint64_t(ts.tv_sec) * 10000000ull + ts.tv_nsec / 100;
    if (user) { user->dwLowDateTime = static_cast<DWORD>(t); user->dwHighDateTime = static_cast<DWORD>(t >> 32); }
    if (kernel) *kernel = FILETIME{0, 0};
}
BOOL GetThreadTimes(HANDLE h, FILETIME* c, FILETIME* e, FILETIME* k, FILETIME* u) {
    if (c) *c = FILETIME{0, 0}; if (e) *e = FILETIME{0, 0};
    Obj* o = O(h);
    if (o && o->kind == Kind::Thread && o->tid != gettid_()) { clockid_t id; if (pthread_getcpuclockid(o->th, &id) == 0) { cpu_times(id, k, u); return TRUE; } }
    cpu_times(CLOCK_THREAD_CPUTIME_ID, k, u); return TRUE;
}
BOOL GetProcessTimes(HANDLE, FILETIME* c, FILETIME* e, FILETIME* k, FILETIME* u) { if (c) *c = FILETIME{0, 0}; if (e) *e = FILETIME{0, 0}; cpu_times(CLOCK_PROCESS_CPUTIME_ID, k, u); return TRUE; }
BOOL QueryThreadCycleTime(HANDLE, ULONG64* c) { *c = __rdtsc(); return TRUE; }
BOOL QueryProcessCycleTime(HANDLE, ULONG64* c) { *c = __rdtsc(); return TRUE; }
void Sleep(DWORD ms) {
    if (ms == 0) { sched_yield(); return; }
    timespec ts{static_cast<time_t>(ms / 1000), static_cast<long>(ms % 1000) * 1000000l};
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}
BOOL SwitchToThread() { return sched_yield() == 0; }

// ---------------------------------------------------------------------------------------------------------------------
// SRW locks and condition variables on futexes
// ---------------------------------------------------------------------------------------------------------------------
static long futex(volatile uint32_t* a, int op, uint32_t v, const timespec* to = nullptr) {
    return syscall(SYS_futex, a, op | FUTEX_PRIVATE_FLAG, v, to, nullptr, 0);
}
static constexpr uint32_t kWriter = 0x80000000u;
// A writer is asleep: new readers wait, or overlapping ones would keep it out for good (Windows holds them back the same way). Like the
// Windows lock, a shared acquisition must therefore not be repeated by a thread that already holds one.
static constexpr uint32_t kPending = 0x40000000u;
void InitializeSRWLock(SRWLOCK* l) { l->state = 0; l->waiters = 0; }
void AcquireSRWLockExclusive(SRWLOCK* l) {
    for (int spin = 0;; ++spin) {
        if (TryAcquireSRWLockExclusive(l)) return;
        if (spin < 64) { _mm_pause(); continue; }
        __atomic_add_fetch(&l->waiters, 1, __ATOMIC_SEQ_CST);
        const uint32_t s = __atomic_or_fetch(&l->state, kPending, __ATOMIC_SEQ_CST);
        if (s != kPending) futex(&l->state, FUTEX_WAIT, s);
        __atomic_sub_fetch(&l->waiters, 1, __ATOMIC_SEQ_CST);
    }
}
BOOLEAN TryAcquireSRWLockExclusive(SRWLOCK* l) {
    uint32_t s = __atomic_load_n(&l->state, __ATOMIC_RELAXED);
    return !(s & ~kPending) && __atomic_compare_exchange_n(&l->state, &s, kWriter, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
void ReleaseSRWLockExclusive(SRWLOCK* l) {
    __atomic_store_n(&l->state, 0, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&l->waiters, __ATOMIC_SEQ_CST)) futex(&l->state, FUTEX_WAKE, INT_MAX);
}
void AcquireSRWLockShared(SRWLOCK* l) {
    for (int spin = 0;; ++spin) {
        uint32_t s = __atomic_load_n(&l->state, __ATOMIC_RELAXED);
        if (!(s & (kWriter | kPending)) && __atomic_compare_exchange_n(&l->state, &s, s + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        if (spin < 64) { _mm_pause(); continue; }
        __atomic_add_fetch(&l->waiters, 1, __ATOMIC_SEQ_CST);
        s = __atomic_load_n(&l->state, __ATOMIC_SEQ_CST);
        if (s & (kWriter | kPending)) futex(&l->state, FUTEX_WAIT, s);
        __atomic_sub_fetch(&l->waiters, 1, __ATOMIC_SEQ_CST);
    }
}
BOOLEAN TryAcquireSRWLockShared(SRWLOCK* l) { uint32_t s = __atomic_load_n(&l->state, __ATOMIC_RELAXED); return !(s & (kWriter | kPending)) && __atomic_compare_exchange_n(&l->state, &s, s + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED); }
void ReleaseSRWLockShared(SRWLOCK* l) {
    if (!(__atomic_sub_fetch(&l->state, 1, __ATOMIC_SEQ_CST) & ~kPending) && __atomic_load_n(&l->waiters, __ATOMIC_SEQ_CST)) futex(&l->state, FUTEX_WAKE, INT_MAX);
}
void InitializeConditionVariable(CONDITION_VARIABLE* c) { c->seq = 0; }
BOOL SleepConditionVariableSRW(CONDITION_VARIABLE* c, SRWLOCK* l, DWORD ms, ULONG flags) {
    const uint32_t seq = __atomic_load_n(&c->seq, __ATOMIC_SEQ_CST);
    const bool shared = (flags & CONDITION_VARIABLE_LOCKMODE_SHARED) != 0;
    if (shared) ReleaseSRWLockShared(l); else ReleaseSRWLockExclusive(l);
    bool timed_out = false;
    if (ms == INFINITE) futex(&c->seq, FUTEX_WAIT, seq);
    else {
        timespec to{static_cast<time_t>(ms / 1000), static_cast<long>(ms % 1000) * 1000000l};
        if (futex(&c->seq, FUTEX_WAIT, seq, &to) == -1 && errno == ETIMEDOUT) timed_out = true;
    }
    if (shared) AcquireSRWLockShared(l); else AcquireSRWLockExclusive(l);
    if (timed_out) { SetLastError(ERROR_TIMEOUT); return FALSE; }
    return TRUE;
}
void WakeConditionVariable(CONDITION_VARIABLE* c) { __atomic_add_fetch(&c->seq, 1, __ATOMIC_SEQ_CST); futex(&c->seq, FUTEX_WAKE, 1); }
void WakeAllConditionVariable(CONDITION_VARIABLE* c) { __atomic_add_fetch(&c->seq, 1, __ATOMIC_SEQ_CST); futex(&c->seq, FUTEX_WAKE, INT_MAX); }

// ---------------------------------------------------------------------------------------------------------------------
// threads and process
// ---------------------------------------------------------------------------------------------------------------------
static void thread_finish(Obj* o, DWORD rc) {
    { std::lock_guard<std::mutex> lk(g_wait_mu); o->exit_code = rc; o->done = true; }
    g_wait_cv.notify_all();
    if (o->refs.fetch_sub(1) == 1) delete o;   // the thread's own reference
}
static void* thread_main(void* p) {
    auto* o = static_cast<Obj*>(p);
    nxrt::posix::vm_note_foreign_mapping();   // this thread's stack is a mapping the registry does not know
    nxrt::posix::install_thread_altstack();
    t_thread_obj = o;
    {
        std::unique_lock<std::mutex> lk(g_wait_mu);
        o->tid = gettid_();
        o->tid_ready = true;
        g_wait_cv.notify_all();
        g_wait_cv.wait(lk, [o] { return !o->suspended; });   // CREATE_SUSPENDED: wait for ResumeThread
    }
    thread_finish(o, o->entry(o->arg));
    return nullptr;
}
HANDLE CreateThread(LPSECURITY_ATTRIBUTES, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID arg, DWORD flags, DWORD* id) {
    nxrt::posix::install_signal_dispatch();
    auto* o = new Obj(Kind::Thread);
    o->refs = 2;   // the caller's handle and the running thread
    o->entry = fn; o->arg = arg;
    pthread_attr_t at; pthread_attr_init(&at);
    if (stack) pthread_attr_setstacksize(&at, std::max<SIZE_T>(stack, PTHREAD_STACK_MIN));
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    o->suspended = (flags & CREATE_SUSPENDED) != 0;
    if (pthread_create(&o->th, &at, thread_main, o) != 0) { pthread_attr_destroy(&at); delete o; SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
    pthread_attr_destroy(&at);
    {   // the id is known once the thread has started (it parks there when suspended)
        std::unique_lock<std::mutex> lk(g_wait_mu);
        g_wait_cv.wait(lk, [o] { return o->tid_ready; });
        if (id) *id = static_cast<DWORD>(o->tid);
    }
    return o;
}
HANDLE GetCurrentProcess() { return (HANDLE)kPseudoProcess; }
HANDLE GetCurrentThread() { return (HANDLE)kPseudoThread; }
DWORD GetCurrentProcessId() { return static_cast<DWORD>(getpid()); }
DWORD GetCurrentThreadId() { static thread_local pid_t t = 0; if (!t) t = gettid_(); return static_cast<DWORD>(t); }
DWORD GetThreadId(HANDLE h) { Obj* o = O(h); return o ? static_cast<DWORD>(o->tid) : GetCurrentThreadId(); }
DWORD GetProcessId(HANDLE) { return GetCurrentProcessId(); }
HANDLE OpenThread(DWORD, BOOL, DWORD) { SetLastError(ERROR_ACCESS_DENIED); return nullptr; }
HANDLE OpenProcess(DWORD, BOOL, DWORD id) {
    if (id == GetCurrentProcessId()) return new Obj(Kind::Process);
    if (id == 0 || id > static_cast<DWORD>(INT32_MAX) || (kill(static_cast<pid_t>(id), 0) != 0 && errno == ESRCH)) { SetLastError(ERROR_INVALID_PARAMETER); return nullptr; }
    auto* o = new Obj(Kind::Process); o->pid = static_cast<pid_t>(id);
    return o;
}
// Priorities are not raised on Linux (it needs privileges); the calls succeed so callers do not fall into error paths.
// The host scheduler is not touched (a raise needs privileges); the value is kept so a reader sees what was set.
static thread_local int t_self_prio = 0;
BOOL SetThreadPriority(HANDLE h, int p) { Obj* o = O(h); if (o && o->kind == Kind::Thread) o->prio = p; else t_self_prio = p; return TRUE; }
int GetThreadPriority(HANDLE h) { Obj* o = O(h); return (o && o->kind == Kind::Thread) ? o->prio : t_self_prio; }
BOOL SetThreadPriorityBoost(HANDLE, BOOL) { return TRUE; }
BOOL SetPriorityClass(HANDLE, DWORD) { return TRUE; }
DWORD GetPriorityClass(HANDLE) { return NORMAL_PRIORITY_CLASS; }
static pid_t tid_of(HANDLE h) { Obj* o = O(h); return o ? o->tid : 0; }
DWORD_PTR SetThreadAffinityMask(HANDLE h, DWORD_PTR mask) {
    cpu_set_t set; CPU_ZERO(&set);
    for (int i = 0; i < 64; ++i) if (mask >> i & 1) CPU_SET(i, &set);
    cpu_set_t old; CPU_ZERO(&old);
    sched_getaffinity(tid_of(h), sizeof old, &old);
    if (sched_setaffinity(tid_of(h), sizeof set, &set) != 0) return 0;
    DWORD_PTR prev = 0; for (int i = 0; i < 64; ++i) if (CPU_ISSET(i, &old)) prev |= DWORD_PTR(1) << i;
    return prev ? prev : 1;
}
BOOL SetThreadGroupAffinity(HANDLE h, const GROUP_AFFINITY* g, GROUP_AFFINITY* prev) {
    if (prev) { prev->Mask = 0; prev->Group = 0; cpu_set_t old; CPU_ZERO(&old); if (sched_getaffinity(tid_of(h), sizeof old, &old) == 0) for (int i = 0; i < 64; ++i) if (CPU_ISSET(i, &old)) prev->Mask |= ULONG_PTR(1) << i; }
    return SetThreadAffinityMask(h, g->Mask) != 0;
}
BOOL GetThreadGroupAffinity(HANDLE h, GROUP_AFFINITY* g) {
    g->Mask = 0; g->Group = 0; cpu_set_t s; CPU_ZERO(&s);
    if (sched_getaffinity(tid_of(h), sizeof s, &s) != 0) return FALSE;
    for (int i = 0; i < 64; ++i) if (CPU_ISSET(i, &s)) g->Mask |= ULONG_PTR(1) << i;
    return TRUE;
}
BOOL GetProcessAffinityMask(HANDLE, DWORD_PTR* proc, DWORD_PTR* sys) {
    cpu_set_t s; CPU_ZERO(&s); sched_getaffinity(0, sizeof s, &s);
    DWORD_PTR m = 0; for (int i = 0; i < 64; ++i) if (CPU_ISSET(i, &s)) m |= DWORD_PTR(1) << i;
    if (proc) *proc = m; if (sys) *sys = m; return TRUE;
}
HRESULT SetThreadDescription(HANDLE, PCWSTR name) { std::string n = to_utf8(name); n.resize(std::min<size_t>(n.size(), 15)); pthread_setname_np(pthread_self(), n.c_str()); return S_OK; }
// SuspendThread / ResumeThread / GetThreadContext: see the signal handshake after the exception section (end of this file).
DWORD ResumeThread(HANDLE h);
DWORD SuspendThread(HANDLE h);
BOOL GetThreadContext(HANDLE h, CONTEXT* c);
BOOL SetThreadContext(HANDLE, const CONTEXT*) { SetLastError(ERROR_NOT_SUPPORTED); return FALSE; }
BOOL TerminateProcess(HANDLE h, UINT code) {
    Obj* o = O(h);
    if (o && o->kind == Kind::Process && o->pid) { kill(o->pid, SIGKILL); return TRUE; }
    _exit(static_cast<int>(code));
}
BOOL TerminateThread(HANDLE, DWORD) { SetLastError(ERROR_NOT_SUPPORTED); return FALSE; }
BOOL GetExitCodeProcess(HANDLE h, DWORD* c) {
    Obj* o = O(h);
    if (o && o->kind == Kind::Process && o->pid) { std::lock_guard<std::mutex> lk(g_wait_mu); *c = try_acquire(o, 0, 0) ? o->exit_code : STILL_ACTIVE; return TRUE; }
    *c = STILL_ACTIVE; return TRUE;
}
// The command line is split like the Windows C runtime does it for the cases the runtime uses: spaces separate, double quotes group.
BOOL CreateProcessA(LPCSTR app, LPSTR cmdline, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID, LPCSTR dir, LPSTARTUPINFOA, LPPROCESS_INFORMATION pi) {
    std::vector<std::string> args; std::string cur; bool inq = false, have = false;
    for (const char* p = cmdline ? cmdline : ""; *p; ++p) {
        if (*p == '"') { inq = !inq; have = true; }
        else if (*p == ' ' && !inq) { if (have) { args.push_back(cur); cur.clear(); have = false; } }
        else { cur += *p; have = true; }
    }
    if (have) args.push_back(cur);
    if (args.empty() && app) args.push_back(app);
    if (args.empty()) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    for (auto& a : args) for (char& c : a) if (c == '\\') c = '/';
    std::string exe = host_path(app ? app : args[0], false);
    std::vector<char*> argv; for (auto& a : args) argv.push_back(a.data()); argv.push_back(nullptr);
    posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa);
    if (dir) posix_spawn_file_actions_addchdir_np(&fa, host_path(dir, false).c_str());
    pid_t pid = 0;
    extern char** environ;
    const int rc = posix_spawn(&pid, exe.c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) { SetLastError(errno_to_win(rc)); return FALSE; }
    auto* o = new Obj(Kind::Process); o->pid = pid;
    pi->hProcess = o; pi->hThread = new Obj(Kind::Thread); pi->dwProcessId = static_cast<DWORD>(pid); pi->dwThreadId = static_cast<DWORD>(pid);
    return TRUE;
}
BOOL GetExitCodeThread(HANDLE h, DWORD* c) { Obj* o = O(h); if (!o) return FALSE; std::lock_guard<std::mutex> lk(g_wait_mu); *c = o->done ? o->exit_code : STILL_ACTIVE; return TRUE; }
void ExitProcess(UINT c) { exit(static_cast<int>(c)); }
void ExitThread(DWORD rc) { if (t_thread_obj) { Obj* o = t_thread_obj; t_thread_obj = nullptr; thread_finish(o, rc); } pthread_exit(nullptr); }
DWORD GetCurrentProcessorNumber() { const int c = sched_getcpu(); return c < 0 ? 0 : static_cast<DWORD>(c); }
void GetCurrentProcessorNumberEx(PROCESSOR_NUMBER* p) { const DWORD c = GetCurrentProcessorNumber(); p->Group = static_cast<WORD>(c / 64); p->Number = static_cast<BYTE>(c % 64); p->Reserved = 0; }
DWORD GetActiveProcessorCount(WORD) { return static_cast<DWORD>(sysconf(_SC_NPROCESSORS_ONLN)); }
void GetSystemInfo(SYSTEM_INFO* si) {
    memset(si, 0, sizeof *si);
    si->wProcessorArchitecture = PROCESSOR_ARCHITECTURE_AMD64;
    si->dwPageSize = static_cast<DWORD>(sysconf(_SC_PAGESIZE));
    si->lpMinimumApplicationAddress = reinterpret_cast<LPVOID>(0x10000);
    si->lpMaximumApplicationAddress = reinterpret_cast<LPVOID>((uintptr_t(1) << 47) - 0x10000);
    si->dwNumberOfProcessors = static_cast<DWORD>(sysconf(_SC_NPROCESSORS_ONLN));
    si->dwAllocationGranularity = 0x10000;   // the Windows value; guest-memory arithmetic assumes it
    si->dwActiveProcessorMask = si->dwNumberOfProcessors >= 64 ? ~DWORD_PTR(0) : (DWORD_PTR(1) << si->dwNumberOfProcessors) - 1;
}
void GetNativeSystemInfo(SYSTEM_INFO* si) { GetSystemInfo(si); }
BOOL GlobalMemoryStatusEx(MEMORYSTATUSEX* m) {
    struct sysinfo si; if (sysinfo(&si) != 0) return FALSE;
    const uint64_t unit = si.mem_unit ? si.mem_unit : 1;
    m->ullTotalPhys = si.totalram * unit; m->ullAvailPhys = (si.freeram + si.bufferram) * unit;
    m->ullTotalPageFile = m->ullTotalPhys + si.totalswap * unit; m->ullAvailPageFile = m->ullAvailPhys + si.freeswap * unit;
    m->ullTotalVirtual = uint64_t(1) << 47; m->ullAvailVirtual = m->ullTotalVirtual; m->ullAvailExtendedVirtual = 0;
    m->dwMemoryLoad = m->ullTotalPhys ? static_cast<DWORD>(100 - m->ullAvailPhys * 100 / m->ullTotalPhys) : 0;
    return TRUE;
}
BOOL GetProcessHandleCount(HANDLE, DWORD* n) {
    DWORD c = 0; if (DIR* d = opendir("/proc/self/fd")) { while (readdir(d)) ++c; closedir(d); }
    *n = c > 2 ? c - 2 : 0; return TRUE;
}
void GetCurrentThreadStackLimits(PULONG_PTR low, PULONG_PTR high) {
    pthread_attr_t at; void* addr = nullptr; size_t sz = 0;
    if (pthread_getattr_np(pthread_self(), &at) == 0) { pthread_attr_getstack(&at, &addr, &sz); pthread_attr_destroy(&at); }
    *low = reinterpret_cast<ULONG_PTR>(addr); *high = *low + sz;
}
BOOL IsDebuggerPresent() {
    FILE* f = fopen("/proc/self/status", "r"); if (!f) return FALSE;
    char line[256]; int pid = 0;
    while (fgets(line, sizeof line, f)) if (sscanf(line, "TracerPid: %d", &pid) == 1) break;
    fclose(f); return pid != 0;
}
void OutputDebugStringA(LPCSTR) {}
void OutputDebugStringW(LPCWSTR) {}
UINT SetErrorMode(UINT) { return 0; }

BOOL GetProcessMemoryInfo(HANDLE, PROCESS_MEMORY_COUNTERS* pm, DWORD cb) {
    memset(pm, 0, cb); pm->cb = cb;
    FILE* f = fopen("/proc/self/status", "r"); if (!f) return FALSE;
    char line[256]; unsigned long long kb;
    SIZE_T rss = 0, hwm = 0, vm = 0, vmpeak = 0, anon = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "VmRSS: %llu", &kb) == 1) rss = kb << 10;
        else if (sscanf(line, "VmHWM: %llu", &kb) == 1) hwm = kb << 10;
        else if (sscanf(line, "VmSize: %llu", &kb) == 1) vm = kb << 10;
        else if (sscanf(line, "VmPeak: %llu", &kb) == 1) vmpeak = kb << 10;
        else if (sscanf(line, "RssAnon: %llu", &kb) == 1) anon = kb << 10;
    }
    fclose(f);
    pm->WorkingSetSize = rss; pm->PeakWorkingSetSize = hwm; pm->PagefileUsage = anon; pm->PeakPagefileUsage = std::max(anon, vmpeak ? vmpeak : vm);
    if (cb >= sizeof(PROCESS_MEMORY_COUNTERS_EX)) reinterpret_cast<PROCESS_MEMORY_COUNTERS_EX*>(pm)->PrivateUsage = anon;
    return TRUE;
}

// ---------------------------------------------------------------------------------------------------------------------
// processor topology: one record per physical core, grouping SMT siblings from sysfs
// ---------------------------------------------------------------------------------------------------------------------
BOOL GetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP rel, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX out, DWORD* len) {
    if (rel != RelationProcessorCore) { SetLastError(ERROR_NOT_SUPPORTED); return FALSE; }
    const long ncpu = std::min<long>(sysconf(_SC_NPROCESSORS_CONF), 64);
    std::vector<ULONG_PTR> cores; std::vector<bool> seen(ncpu, false);
    for (long c = 0; c < ncpu; ++c) {
        if (seen[c]) continue;
        ULONG_PTR mask = ULONG_PTR(1) << c;
        char path[128]; snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/topology/thread_siblings_list", c);
        if (FILE* f = fopen(path, "r")) {
            char buf[256] = {}; if (fgets(buf, sizeof buf, f)) {
                mask = 0;
                for (char* p = buf; *p && *p != '\n';) {
                    char* e; long a = strtol(p, &e, 10); long b = a;
                    if (*e == '-') { b = strtol(e + 1, &e, 10); }
                    for (long k = a; k <= b && k < 64; ++k) mask |= ULONG_PTR(1) << k;
                    p = *e == ',' ? e + 1 : e; if (e == p && *p != ',') break;
                }
                if (!mask) mask = ULONG_PTR(1) << c;
            }
            fclose(f);
        }
        for (long k = 0; k < ncpu; ++k) if (mask >> k & 1) seen[k] = true;
        cores.push_back(mask);
    }
    const DWORD rec = sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX), need = rec * static_cast<DWORD>(cores.size());
    if (!out || *len < need) { *len = need; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    for (size_t i = 0; i < cores.size(); ++i) {
        auto* e = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(reinterpret_cast<char*>(out) + i * rec);
        memset(e, 0, rec);
        e->Relationship = RelationProcessorCore; e->Size = rec;
        e->Processor.Flags = __builtin_popcountll(cores[i]) > 1 ? LTP_PC_SMT : 0;
        e->Processor.GroupCount = 1; e->Processor.GroupMask[0].Mask = cores[i]; e->Processor.GroupMask[0].Group = 0;
    }
    *len = need; return TRUE;
}

// ---------------------------------------------------------------------------------------------------------------------
// modules
// ---------------------------------------------------------------------------------------------------------------------
HMODULE LoadLibraryA(LPCSTR n) { return n ? dlopen(n, RTLD_NOW | RTLD_LOCAL) : nullptr; }
HMODULE LoadLibraryW(LPCWSTR n) { return LoadLibraryA(to_utf8(n).c_str()); }
HMODULE LoadLibraryExA(LPCSTR n, HANDLE, DWORD) { return LoadLibraryA(n); }
HMODULE LoadLibraryExW(LPCWSTR n, HANDLE, DWORD) { return LoadLibraryW(n); }
BOOL FreeLibrary(HMODULE m) { return m && dlclose(m) == 0; }
FARPROC GetProcAddress(HMODULE m, LPCSTR n) { return reinterpret_cast<FARPROC>(dlsym(m ? m : RTLD_DEFAULT, n)); }
HMODULE GetModuleHandleA(LPCSTR n) { return n ? dlopen(n, RTLD_NOW | RTLD_NOLOAD) : dlopen(nullptr, RTLD_NOW); }
HMODULE GetModuleHandleW(LPCWSTR n) { return n ? GetModuleHandleA(to_utf8(n).c_str()) : GetModuleHandleA(nullptr); }
DWORD GetModuleFileNameA(HMODULE, LPSTR buf, DWORD n) {
    char tmp[PATH_MAX]; const ssize_t r = readlink("/proc/self/exe", tmp, sizeof tmp - 1);
    if (r <= 0) return 0;
    tmp[r] = 0; const DWORD len = static_cast<DWORD>(r);
    if (len >= n) { if (n) { memcpy(buf, tmp, n - 1); buf[n - 1] = 0; } SetLastError(ERROR_INSUFFICIENT_BUFFER); return n; }
    memcpy(buf, tmp, len + 1); return len;
}
DWORD GetModuleFileNameW(HMODULE m, LPWSTR buf, DWORD n) {
    char tmp[PATH_MAX]; const DWORD r = GetModuleFileNameA(m, tmp, sizeof tmp);
    if (!r) return 0;
    const std::wstring w = to_wide(tmp, static_cast<int>(r));
    if (w.size() >= n) { if (n) { wmemcpy(buf, w.data(), n - 1); buf[n - 1] = 0; } SetLastError(ERROR_INSUFFICIENT_BUFFER); return n; }
    wmemcpy(buf, w.c_str(), w.size() + 1); return static_cast<DWORD>(w.size());
}
LANGID GetUserDefaultUILanguage() {
    const char* l = nullptr;   // the order the C library reads them in
    for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) if ((l = getenv(name)) && *l) break;
    if (!l) return 0x0409;
    struct M { const char* p; LANGID id; };
    static const M m[] = {{"ja", 0x0411}, {"fr_CA", 0x0c0c}, {"fr", 0x040c}, {"de", 0x0407}, {"it", 0x0410}, {"es_ES", 0x0c0a}, {"es", 0x080a}, {"ko", 0x0412},
                          {"nl", 0x0413}, {"pt_BR", 0x0416}, {"pt", 0x0816}, {"ru", 0x0419}, {"zh_TW", 0x0404}, {"zh_HK", 0x0c04}, {"zh", 0x0804},
                          {"en_GB", 0x0809}, {"en_CA", 0x1009}, {"en", 0x0409}};
    for (const M& e : m) if (strncmp(l, e.p, strlen(e.p)) == 0) return e.id;
    return 0x0409;
}
LANGID GetUserDefaultLangID() { return GetUserDefaultUILanguage(); }
LONG RegGetValueA(HKEY, LPCSTR, LPCSTR, DWORD, DWORD*, PVOID, DWORD*) { return ERROR_FILE_NOT_FOUND; }

// ---------------------------------------------------------------------------------------------------------------------
// file mappings (sections). The views and the rest of virtual memory are in vm_posix.cpp.
// ---------------------------------------------------------------------------------------------------------------------
HANDLE CreateFileMappingA(HANDLE file, LPSECURITY_ATTRIBUTES, DWORD prot, DWORD hi, DWORD lo, LPCSTR) {
    auto* o = new Obj(Kind::Mapping);
    auto sec = std::make_shared<nxrt::posix::Section>();
    sec->size = (uint64_t(hi) << 32) | lo;
    sec->reserve = (prot & SEC_RESERVE) != 0;
    if (file == INVALID_HANDLE_VALUE) {   // pagefile-backed: an anonymous memory file, sparse until pages are touched
        sec->fd = memfd_create("nxrt-section", MFD_CLOEXEC);
        if (sec->fd < 0 || ftruncate(sec->fd, static_cast<off_t>(sec->size)) != 0) { fail_errno(); delete o; return nullptr; }
    } else {
        Obj* f = O(file); if (!f) { delete o; SetLastError(ERROR_INVALID_HANDLE); return nullptr; }
        sec->fd = dup(f->fd);
        if (!sec->size) { struct stat st; fstat(sec->fd, &st); sec->size = st.st_size; }
    }
    sec->committed.assign((sec->size / 4096 + 63) / 64, sec->reserve ? 0 : ~uint64_t{0});
    o->sec = std::move(sec);
    return o;
}
HANDLE CreateFileMappingW(HANDLE f, LPSECURITY_ATTRIBUTES a, DWORD p, DWORD hi, DWORD lo, LPCWSTR) { return CreateFileMappingA(f, a, p, hi, lo, nullptr); }
std::shared_ptr<nxrt::posix::Section> nxrt::posix::mapping_section(HANDLE h) {
    Obj* o = O(h);
    return o && o->kind == Kind::Mapping ? o->sec : nullptr;
}
nxrt::posix::Section::~Section() { if (fd >= 0) close(fd); }
BOOL FlushFileBuffers(HANDLE h) { Obj* o = O(h); return o && fsync(o->fd) == 0; }
void nxrt::posix::set_last_error_errno() { t_last_error = errno_to_win(errno); }


// ---------------------------------------------------------------------------------------------------------------------
// files
// ---------------------------------------------------------------------------------------------------------------------
HANDLE CreateFileA(LPCSTR name, DWORD access, DWORD, LPSECURITY_ATTRIBUTES, DWORD disp, DWORD flags, HANDLE) {
    const std::string path = hp(name, disp != OPEN_EXISTING && disp != TRUNCATE_EXISTING);
    int of = (access & GENERIC_WRITE) ? ((access & GENERIC_READ) ? O_RDWR : O_WRONLY) : O_RDONLY;
    switch (disp) {
    case CREATE_NEW: of |= O_CREAT | O_EXCL; break;
    case CREATE_ALWAYS: of |= O_CREAT | O_TRUNC; break;
    case OPEN_ALWAYS: of |= O_CREAT; break;
    case TRUNCATE_EXISTING: of |= O_TRUNC; break;
    default: break;
    }
    struct stat st;
    if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) of = O_RDONLY;   // FILE_FLAG_BACKUP_SEMANTICS directory open
    const int fd = open(path.c_str(), of | O_CLOEXEC, 0644);
    if (fd < 0) { t_last_error = errno == EEXIST ? ERROR_ALREADY_EXISTS : errno_to_win(errno); return INVALID_HANDLE_VALUE; }
    if (disp == OPEN_ALWAYS || disp == CREATE_ALWAYS) t_last_error = ERROR_SUCCESS;
    (void)flags;
    auto* o = new Obj(Kind::File); o->fd = fd; return o;
}
HANDLE CreateFileW(LPCWSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD d, DWORD f, HANDLE t) { return CreateFileA(to_utf8(n).c_str(), a, s, sa, d, f, t); }
BOOL ReadFile(HANDLE h, LPVOID buf, DWORD n, DWORD* got, LPOVERLAPPED ov) {
    Obj* o = O(h); if (!o || o->fd < 0) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    // A Windows kernel write into write-watched memory succeeds and marks the pages dirty; Linux's read() would stop at a clean (read-only) page.
    // Pinned for the length of the call: another thread's write-watch reset must not protect the buffer again under the kernel.
    nxrt::posix::vm_pin_write(reinterpret_cast<uintptr_t>(buf), n);
    ssize_t r;
    if (ov) { r = pread(o->fd, buf, n, static_cast<off_t>((uint64_t(ov->OffsetHigh) << 32) | ov->Offset)); }
    else r = read(o->fd, buf, n);
    const int read_errno = errno;
    nxrt::posix::vm_unpin_write(reinterpret_cast<uintptr_t>(buf), n);
    errno = read_errno;
    if (r < 0) { if (got) *got = 0; return fail_errno(); }
    if (got) *got = static_cast<DWORD>(r);
    if (ov) { ov->InternalHigh = static_cast<ULONG_PTR>(r); if (r == 0 && n) { SetLastError(ERROR_HANDLE_EOF); return FALSE; } }
    return TRUE;
}
BOOL WriteFile(HANDLE h, LPCVOID buf, DWORD n, DWORD* put, LPOVERLAPPED ov) {
    Obj* o = O(h); if (!o || o->fd < 0) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    const ssize_t r = ov ? pwrite(o->fd, buf, n, static_cast<off_t>((uint64_t(ov->OffsetHigh) << 32) | ov->Offset)) : write(o->fd, buf, n);
    if (r < 0) { if (put) *put = 0; return fail_errno(); }
    if (put) *put = static_cast<DWORD>(r);
    return TRUE;
}
BOOL GetOverlappedResult(HANDLE, LPOVERLAPPED ov, DWORD* n, BOOL) { *n = static_cast<DWORD>(ov->InternalHigh); return TRUE; }   // I/O here is synchronous
BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER d, LARGE_INTEGER* np, DWORD m) {
    Obj* o = O(h); if (!o) return FALSE;
    const off_t r = lseek(o->fd, static_cast<off_t>(d.QuadPart), m == FILE_BEGIN ? SEEK_SET : m == FILE_CURRENT ? SEEK_CUR : SEEK_END);
    if (r < 0) return fail_errno();
    if (np) np->QuadPart = r; return TRUE;
}
DWORD SetFilePointer(HANDLE h, LONG lo, LONG* hi, DWORD m) {
    LARGE_INTEGER d, np; d.QuadPart = hi ? (int64_t(*hi) << 32) | uint32_t(lo) : lo;
    if (!SetFilePointerEx(h, d, &np, m)) return INVALID_SET_FILE_POINTER;
    if (hi) *hi = static_cast<LONG>(np.QuadPart >> 32);
    return static_cast<DWORD>(np.QuadPart);
}
BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER* s) { Obj* o = O(h); struct stat st; if (!o || fstat(o->fd, &st) != 0) return FALSE; s->QuadPart = st.st_size; return TRUE; }
DWORD GetFileSize(HANDLE h, DWORD* hi) { LARGE_INTEGER s; if (!GetFileSizeEx(h, &s)) return INVALID_FILE_ATTRIBUTES; if (hi) *hi = static_cast<DWORD>(s.QuadPart >> 32); return static_cast<DWORD>(s.QuadPart); }
BOOL SetEndOfFile(HANDLE h) { Obj* o = O(h); if (!o) return FALSE; const off_t pos = lseek(o->fd, 0, SEEK_CUR); return ftruncate(o->fd, pos) == 0; }
static void stat_times(const struct stat& st, FILETIME* c, FILETIME* a, FILETIME* w) {
    if (c) to_filetime(st.st_ctim, c); if (a) to_filetime(st.st_atim, a); if (w) to_filetime(st.st_mtim, w);
}
BOOL GetFileTime(HANDLE h, FILETIME* c, FILETIME* a, FILETIME* w) { Obj* o = O(h); struct stat st; if (!o || fstat(o->fd, &st) != 0) return FALSE; stat_times(st, c, a, w); return TRUE; }
static DWORD attrs_of(const struct stat& st) { return (S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL) | ((st.st_mode & 0200) ? 0 : FILE_ATTRIBUTE_READONLY); }
BOOL GetFileInformationByHandle(HANDLE h, BY_HANDLE_FILE_INFORMATION* i) {
    Obj* o = O(h); struct stat st; if (!o || fstat(o->fd, &st) != 0) return FALSE;
    memset(i, 0, sizeof *i); i->dwFileAttributes = attrs_of(st); stat_times(st, &i->ftCreationTime, &i->ftLastAccessTime, &i->ftLastWriteTime);
    i->dwVolumeSerialNumber = static_cast<DWORD>(st.st_dev); i->nFileSizeHigh = static_cast<DWORD>(uint64_t(st.st_size) >> 32); i->nFileSizeLow = static_cast<DWORD>(st.st_size);
    i->nNumberOfLinks = static_cast<DWORD>(st.st_nlink); i->nFileIndexHigh = static_cast<DWORD>(uint64_t(st.st_ino) >> 32); i->nFileIndexLow = static_cast<DWORD>(st.st_ino);
    return TRUE;
}
DWORD GetFileType(HANDLE) { return FILE_TYPE_DISK; }
DWORD GetFileAttributesA(LPCSTR p) { struct stat st; if (stat(hp(p).c_str(), &st) != 0) { fail_errno(); return INVALID_FILE_ATTRIBUTES; } return attrs_of(st); }
DWORD GetFileAttributesW(LPCWSTR p) { return GetFileAttributesA(to_utf8(p).c_str()); }
BOOL GetFileAttributesExA(LPCSTR p, GET_FILEEX_INFO_LEVELS, LPVOID out) {
    struct stat st; if (stat(hp(p).c_str(), &st) != 0) return fail_errno();
    auto* d = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(out);
    d->dwFileAttributes = attrs_of(st); stat_times(st, &d->ftCreationTime, &d->ftLastAccessTime, &d->ftLastWriteTime);
    d->nFileSizeHigh = static_cast<DWORD>(uint64_t(st.st_size) >> 32); d->nFileSizeLow = static_cast<DWORD>(st.st_size); return TRUE;
}
BOOL GetFileAttributesExW(LPCWSTR p, GET_FILEEX_INFO_LEVELS l, LPVOID out) { return GetFileAttributesExA(to_utf8(p).c_str(), l, out); }
BOOL DeleteFileA(LPCSTR p) { return unlink(hp(p).c_str()) == 0 ? TRUE : fail_errno(); }
BOOL DeleteFileW(LPCWSTR p) { return DeleteFileA(to_utf8(p).c_str()); }
BOOL MoveFileExA(LPCSTR a, LPCSTR b, DWORD flags) {
    const std::string src = hp(a), dst = hp(b, true);
    if (!(flags & MOVEFILE_REPLACE_EXISTING)) { struct stat st; if (stat(dst.c_str(), &st) == 0) { SetLastError(ERROR_ALREADY_EXISTS); return FALSE; } }
    return rename(src.c_str(), dst.c_str()) == 0 ? TRUE : fail_errno();
}
BOOL MoveFileExW(LPCWSTR a, LPCWSTR b, DWORD f) { return MoveFileExA(to_utf8(a).c_str(), to_utf8(b).c_str(), f); }
BOOL CopyFileA(LPCSTR a, LPCSTR b, BOOL failIfExists) {
    const std::string src = hp(a), dst = hp(b, true);
    const int in = open(src.c_str(), O_RDONLY | O_CLOEXEC); if (in < 0) return fail_errno();
    const int out = open(dst.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | (failIfExists ? O_EXCL : O_TRUNC), 0644);
    if (out < 0) { const int e = errno; close(in); errno = e; return e == EEXIST ? (SetLastError(ERROR_ALREADY_EXISTS), FALSE) : fail_errno(); }
    char buf[1 << 16]; ssize_t r; bool ok = true;
    while ((r = read(in, buf, sizeof buf)) > 0) { if (write(out, buf, r) != r) { ok = false; break; } }
    if (r < 0) ok = false;
    close(in); close(out);
    return ok ? TRUE : fail_errno();
}
BOOL CopyFileW(LPCWSTR a, LPCWSTR b, BOOL f) { return CopyFileA(to_utf8(a).c_str(), to_utf8(b).c_str(), f); }
BOOL CreateDirectoryA(LPCSTR p, LPSECURITY_ATTRIBUTES) { if (mkdir(hp(p, true).c_str(), 0755) == 0) return TRUE; return fail_errno(); }
BOOL CreateDirectoryW(LPCWSTR p, LPSECURITY_ATTRIBUTES a) { return CreateDirectoryA(to_utf8(p).c_str(), a); }
BOOL RemoveDirectoryA(LPCSTR p) { return rmdir(hp(p).c_str()) == 0 ? TRUE : fail_errno(); }
BOOL RemoveDirectoryW(LPCWSTR p) { return RemoveDirectoryA(to_utf8(p).c_str()); }

static void fill_find(WIN32_FIND_DATAA& d, const std::string& dir, const char* name) {
    memset(&d, 0, sizeof d);
    struct stat st{}; stat((dir + "/" + name).c_str(), &st);
    d.dwFileAttributes = attrs_of(st); stat_times(st, &d.ftCreationTime, &d.ftLastAccessTime, &d.ftLastWriteTime);
    d.nFileSizeHigh = static_cast<DWORD>(uint64_t(st.st_size) >> 32); d.nFileSizeLow = static_cast<DWORD>(st.st_size);
    strncpy(d.cFileName, name, MAX_PATH - 1);
}
HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA* out) {
    std::string pat = hp(pattern, true);
    const size_t slash = pat.rfind('/');
    const std::string dir = slash == std::string::npos ? "." : pat.substr(0, slash), mask = slash == std::string::npos ? pat : pat.substr(slash + 1);
    DIR* d = opendir(dir.c_str()); if (!d) { fail_errno(); return INVALID_HANDLE_VALUE; }
    auto* o = new Obj(Kind::Find);
    while (dirent* e = readdir(d)) {
        if (fnmatch(mask.c_str(), e->d_name, FNM_CASEFOLD) != 0) continue;
        WIN32_FIND_DATAA fd; fill_find(fd, dir, e->d_name); o->found.push_back(fd);
    }
    closedir(d);
    if (o->found.empty()) { delete o; SetLastError(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    *out = o->found[0]; o->next = 1; return o;
}
HANDLE FindFirstFileW(LPCWSTR pattern, WIN32_FIND_DATAW* out) {
    WIN32_FIND_DATAA a; HANDLE h = FindFirstFileA(to_utf8(pattern).c_str(), &a); if (h == INVALID_HANDLE_VALUE) return h;
    memset(out, 0, sizeof *out); out->dwFileAttributes = a.dwFileAttributes; out->ftCreationTime = a.ftCreationTime; out->ftLastAccessTime = a.ftLastAccessTime; out->ftLastWriteTime = a.ftLastWriteTime;
    out->nFileSizeHigh = a.nFileSizeHigh; out->nFileSizeLow = a.nFileSizeLow;
    const std::wstring w = to_wide(a.cFileName); wcsncpy(out->cFileName, w.c_str(), MAX_PATH - 1); return h;
}
BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA* out) { Obj* o = O(h); if (!o || o->next >= o->found.size()) { SetLastError(18 /*ERROR_NO_MORE_FILES*/); return FALSE; } *out = o->found[o->next++]; return TRUE; }
BOOL FindNextFileW(HANDLE h, WIN32_FIND_DATAW* out) {
    WIN32_FIND_DATAA a; if (!FindNextFileA(h, &a)) return FALSE;
    memset(out, 0, sizeof *out); out->dwFileAttributes = a.dwFileAttributes; out->ftLastWriteTime = a.ftLastWriteTime; out->nFileSizeHigh = a.nFileSizeHigh; out->nFileSizeLow = a.nFileSizeLow;
    const std::wstring w = to_wide(a.cFileName); wcsncpy(out->cFileName, w.c_str(), MAX_PATH - 1); return TRUE;
}
BOOL FindClose(HANDLE h) { return CloseHandle(h); }
static DWORD put_str(const std::string& s, LPSTR buf, DWORD n) { if (s.size() + 1 > n) return static_cast<DWORD>(s.size() + 1); memcpy(buf, s.c_str(), s.size() + 1); return static_cast<DWORD>(s.size()); }
static DWORD put_wstr(const std::string& s, LPWSTR buf, DWORD n) { const std::wstring w = to_wide(s.c_str()); if (w.size() + 1 > n) return static_cast<DWORD>(w.size() + 1); memcpy(buf, w.c_str(), (w.size() + 1) * sizeof(wchar_t)); return static_cast<DWORD>(w.size()); }
static std::string temp_dir() { const char* t = getenv("TMPDIR"); std::string s = t && *t ? t : "/tmp"; if (s.back() != '/') s += '/'; return s; }
DWORD GetTempPathA(DWORD n, LPSTR buf) { return put_str(temp_dir(), buf, n); }
DWORD GetTempPathW(DWORD n, LPWSTR buf) { return put_wstr(temp_dir(), buf, n); }
DWORD GetCurrentDirectoryA(DWORD n, LPSTR buf) { char t[PATH_MAX]; return getcwd(t, sizeof t) ? put_str(t, buf, n) : 0; }
DWORD GetCurrentDirectoryW(DWORD n, LPWSTR buf) { char t[PATH_MAX]; return getcwd(t, sizeof t) ? put_wstr(t, buf, n) : 0; }
BOOL SetCurrentDirectoryA(LPCSTR p) { return chdir(hp(p).c_str()) == 0 ? TRUE : fail_errno(); }
BOOL SetCurrentDirectoryW(LPCWSTR p) { return SetCurrentDirectoryA(to_utf8(p).c_str()); }
static std::string full_path(const std::string& in) {
    std::string p = host_path(in, true);
    if (p.empty() || p[0] != '/') { char t[PATH_MAX]; if (getcwd(t, sizeof t)) p = std::string(t) + "/" + p; }
    std::vector<std::string> parts; size_t i = 0;
    while (i <= p.size()) { size_t j = p.find('/', i); if (j == std::string::npos) j = p.size(); const std::string c = p.substr(i, j - i); if (c == "..") { if (!parts.empty()) parts.pop_back(); } else if (!c.empty() && c != ".") parts.push_back(c); i = j + 1; }
    std::string out; for (const auto& c : parts) out += "/" + c; return out.empty() ? "/" : out;
}
DWORD GetFullPathNameA(LPCSTR p, DWORD n, LPSTR buf, LPSTR* part) {
    const std::string s = full_path(p); const DWORD r = put_str(s, buf, n);
    if (part) { *part = nullptr; if (r < n) { const size_t k = s.rfind('/'); if (k != std::string::npos) *part = buf + k + 1; } }
    return r;
}
DWORD GetFullPathNameW(LPCWSTR p, DWORD n, LPWSTR buf, LPWSTR* part) {
    const std::string s = full_path(to_utf8(p)); const DWORD r = put_wstr(s, buf, n);
    if (part) { *part = nullptr; if (r < n) { const std::wstring w = to_wide(s.c_str()); const size_t k = w.rfind(L'/'); if (k != std::wstring::npos) *part = buf + k + 1; } }
    return r;
}
DWORD GetEnvironmentVariableA(LPCSTR n, LPSTR buf, DWORD sz) { const char* v = getenv(n); if (!v) { SetLastError(203 /*ERROR_ENVVAR_NOT_FOUND*/); return 0; } return put_str(v, buf, sz); }
DWORD GetEnvironmentVariableW(LPCWSTR n, LPWSTR buf, DWORD sz) { const char* v = getenv(to_utf8(n).c_str()); if (!v) { SetLastError(203); return 0; } return put_wstr(v, buf, sz); }
BOOL SetEnvironmentVariableA(LPCSTR n, LPCSTR v) { return (v ? setenv(n, v, 1) : unsetenv(n)) == 0; }
BOOL SetEnvironmentVariableW(LPCWSTR n, LPCWSTR v) { return SetEnvironmentVariableA(to_utf8(n).c_str(), v ? to_utf8(v).c_str() : nullptr); }
BOOL GetDiskFreeSpaceExA(LPCSTR p, ULARGE_INTEGER* a, ULARGE_INTEGER* t, ULARGE_INTEGER* f) {
    struct statvfs s; if (statvfs(p && *p ? hp(p).c_str() : ".", &s) != 0) return fail_errno();
    if (a) a->QuadPart = uint64_t(s.f_bavail) * s.f_frsize; if (t) t->QuadPart = uint64_t(s.f_blocks) * s.f_frsize; if (f) f->QuadPart = uint64_t(s.f_bfree) * s.f_frsize; return TRUE;
}
BOOL GetDiskFreeSpaceExW(LPCWSTR p, ULARGE_INTEGER* a, ULARGE_INTEGER* t, ULARGE_INTEGER* f) { return GetDiskFreeSpaceExA(to_utf8(p).c_str(), a, t, f); }

// ---------------------------------------------------------------------------------------------------------------------
// safe reads
// ---------------------------------------------------------------------------------------------------------------------
size_t nxrt::posix::safe_read(const void* p, void* dst, size_t len) {
    iovec l{dst, len}, r{const_cast<void*>(p), len};
    const ssize_t n = process_vm_readv(getpid(), &l, 1, &r, 1, 0);
    return n < 0 ? 0 : static_cast<size_t>(n);
}
BOOL IsBadReadPtr(const void* p, UINT_PTR n) {
    char buf[256]; const char* c = static_cast<const char*>(p);
    while (n) { const size_t k = std::min<size_t>(n, sizeof buf); if (safe_read(c, buf, k) != k) return TRUE; c += k; n -= k; }
    return FALSE;
}
BOOL IsBadWritePtr(void* p, UINT_PTR n) { return IsBadReadPtr(p, n); }
BOOL ReadProcessMemory(HANDLE, LPCVOID p, LPVOID dst, SIZE_T n, SIZE_T* got) { const size_t r = safe_read(p, dst, n); if (got) *got = r; return r == n; }
BOOL WriteProcessMemory(HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T* got) { if (got) *got = 0; SetLastError(ERROR_NOT_SUPPORTED); return FALSE; }

void RtlCaptureContext(CONTEXT* c) { memset(c, 0, sizeof *c); c->ContextFlags = CONTEXT_FULL; }
USHORT RtlCaptureStackBackTrace(ULONG, ULONG, PVOID*, ULONG*) { return 0; }

// ---------------------------------------------------------------------------------------------------------------------
// exceptions: vectored handlers over one signal dispatcher with a per-thread alternate stack
// ---------------------------------------------------------------------------------------------------------------------
namespace {
struct Veh { PVECTORED_EXCEPTION_HANDLER fn; };
std::mutex g_veh_mu;
std::vector<Veh*> g_veh;
LPTOP_LEVEL_EXCEPTION_FILTER g_unhandled = nullptr;
std::atomic<bool> g_dispatch_installed{false};
struct sigaction g_old[NSIG];
// Handlers run here: a crash report, or a guard handler that waits for the GPU. Only the touched pages cost memory.
constexpr size_t kAltStack = 1u << 20;

void ctx_from(const ucontext_t* uc, CONTEXT* c) {
    const auto& g = uc->uc_mcontext.gregs;
    memset(c, 0, sizeof *c); c->ContextFlags = CONTEXT_FULL;
    c->Rax = g[REG_RAX]; c->Rcx = g[REG_RCX]; c->Rdx = g[REG_RDX]; c->Rbx = g[REG_RBX]; c->Rsp = g[REG_RSP]; c->Rbp = g[REG_RBP]; c->Rsi = g[REG_RSI]; c->Rdi = g[REG_RDI];
    c->R8 = g[REG_R8]; c->R9 = g[REG_R9]; c->R10 = g[REG_R10]; c->R11 = g[REG_R11]; c->R12 = g[REG_R12]; c->R13 = g[REG_R13]; c->R14 = g[REG_R14]; c->R15 = g[REG_R15];
    c->Rip = g[REG_RIP]; c->EFlags = static_cast<DWORD>(g[REG_EFL]);
}
void ctx_to(const CONTEXT* c, ucontext_t* uc) {
    auto& g = uc->uc_mcontext.gregs;
    g[REG_RAX] = c->Rax; g[REG_RCX] = c->Rcx; g[REG_RDX] = c->Rdx; g[REG_RBX] = c->Rbx; g[REG_RSP] = c->Rsp; g[REG_RBP] = c->Rbp; g[REG_RSI] = c->Rsi; g[REG_RDI] = c->Rdi;
    g[REG_R8] = c->R8; g[REG_R9] = c->R9; g[REG_R10] = c->R10; g[REG_R11] = c->R11; g[REG_R12] = c->R12; g[REG_R13] = c->R13; g[REG_R14] = c->R14; g[REG_R15] = c->R15;
    g[REG_RIP] = c->Rip; g[REG_EFL] = c->EFlags;
}
thread_local nxrt::posix::GuardFrame* t_guard_top = nullptr;
thread_local EXCEPTION_RECORD t_guard_rec;
thread_local CONTEXT t_guard_ctx;
thread_local EXCEPTION_POINTERS t_guard_ep{&t_guard_rec, &t_guard_ctx};
void dispatch_fault(int sig, siginfo_t* si, void* uctx) {
    auto* uc = static_cast<ucontext_t*>(uctx);
    if ((sig == SIGSEGV || sig == SIGBUS) && nxrt::posix::vm_write_watch_fault(reinterpret_cast<uintptr_t>(si->si_addr), (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0)) return;
    EXCEPTION_RECORD rec{}; CONTEXT ctx;
    ctx_from(uc, &ctx);
    switch (sig) {
    case SIGSEGV: case SIGBUS:
        rec.ExceptionCode = EXCEPTION_ACCESS_VIOLATION; rec.NumberParameters = 2;
        // x86 page-fault error code: bit 4 an instruction fetch (8 to Windows), bit 1 a write
        rec.ExceptionInformation[0] = (uc->uc_mcontext.gregs[REG_ERR] & 16) ? 8 : (uc->uc_mcontext.gregs[REG_ERR] & 2) ? 1 : 0;
        rec.ExceptionInformation[1] = reinterpret_cast<ULONG_PTR>(si->si_addr);
        {   // a fault just below the stack pointer is the thread running off its stack (the guard page)
            const uintptr_t fa = reinterpret_cast<uintptr_t>(si->si_addr), sp = static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RSP]);
            if (fa < sp + 4096 && fa + (1u << 20) >= sp) { rec.ExceptionCode = EXCEPTION_STACK_OVERFLOW; rec.NumberParameters = 0; }
        }
        break;
    case SIGILL: rec.ExceptionCode = EXCEPTION_ILLEGAL_INSTRUCTION; break;
    case SIGFPE: rec.ExceptionCode = si->si_code == FPE_INTDIV ? EXCEPTION_INT_DIVIDE_BY_ZERO : EXCEPTION_FLT_DIVIDE_BY_ZERO; break;
    case SIGTRAP: rec.ExceptionCode = EXCEPTION_BREAKPOINT; break;
    default: rec.ExceptionCode = 0xC0000005; break;
    }
    rec.ExceptionAddress = reinterpret_cast<PVOID>(ctx.Rip);
    EXCEPTION_POINTERS ep{&rec, &ctx};
    std::vector<Veh*> handlers;
    { std::lock_guard<std::mutex> lk(g_veh_mu); handlers = g_veh; }
    for (Veh* v : handlers) {
        if (v->fn(&ep) == EXCEPTION_CONTINUE_EXECUTION) { ctx_to(&ctx, uc); return; }
    }
    if (t_guard_top && (sig == SIGSEGV || sig == SIGBUS || sig == SIGFPE || sig == SIGILL)) {   // a __try frame on this thread catches it
        t_guard_rec = rec; t_guard_ctx = ctx;
        siglongjmp(t_guard_top->jb, 1);
    }
    if (g_unhandled) {
        const LONG r = g_unhandled(&ep);
        if (r == EXCEPTION_CONTINUE_EXECUTION) { ctx_to(&ctx, uc); return; }
        if (r == EXCEPTION_EXECUTE_HANDLER) _exit(static_cast<int>(rec.ExceptionCode));
    }
    // Nobody handled it: hand the signal to whatever was installed before us, or die with the default action.
    struct sigaction& old = g_old[sig];
    if ((old.sa_flags & SA_SIGINFO) && old.sa_sigaction) { old.sa_sigaction(sig, si, uctx); return; }
    if (!(old.sa_flags & SA_SIGINFO) && old.sa_handler && old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN) { old.sa_handler(sig); return; }
    signal(sig, SIG_DFL);   // re-executing the faulting instruction raises it again with the default action
    if (si->si_code <= 0) raise(sig);   // sent by kill or raise: there is no instruction that would raise it again
}
// The interrupted code resumes with the errno it had, whatever the handlers called.
void dispatch(int sig, siginfo_t* si, void* uctx) {
    const int saved_errno = errno;
    dispatch_fault(sig, si, uctx);
    errno = saved_errno;
}
} // namespace

// Runs the vectored handler chain for an exception raised by the runtime (RaiseException). Same walk as the signal path.
void nxrt_posix_raise(DWORD code, DWORD flags, DWORD nargs, const ULONG_PTR* args) {
    EXCEPTION_RECORD rec{}; CONTEXT ctx; RtlCaptureContext(&ctx);
    // A context a frame-pointer walk can start from: the caller of RaiseException is the innermost frame the report should show.
    ctx.Rip = reinterpret_cast<DWORD64>(__builtin_return_address(0));
    ctx.Rbp = *static_cast<DWORD64*>(__builtin_frame_address(0));
    ctx.Rsp = reinterpret_cast<DWORD64>(__builtin_frame_address(0)) + 16;
    rec.ExceptionCode = code; rec.ExceptionFlags = flags; rec.NumberParameters = nargs;
    for (DWORD i = 0; i < nargs; ++i) rec.ExceptionInformation[i] = args[i];
    rec.ExceptionAddress = __builtin_return_address(0);
    EXCEPTION_POINTERS ep{&rec, &ctx};
    std::vector<Veh*> handlers;
    { std::lock_guard<std::mutex> lk(g_veh_mu); handlers = g_veh; }
    for (Veh* v : handlers) if (v->fn(&ep) == EXCEPTION_CONTINUE_EXECUTION) return;
    if (t_guard_top) {   // a NXRT_TRY frame on this thread catches it
        t_guard_rec = rec; t_guard_ctx = ctx;
        siglongjmp(t_guard_top->jb, 1);
    }
    if (g_unhandled && g_unhandled(&ep) == EXCEPTION_CONTINUE_EXECUTION) return;
    if (flags & EXCEPTION_NONCONTINUABLE) _exit(static_cast<int>(code & 0xFF));
}
void nxrt::posix::GuardFrame::push() { nxrt::posix::install_signal_dispatch(); if (!pushed) { prev = t_guard_top; t_guard_top = this; pushed = true; } }
void nxrt::posix::GuardFrame::pop() { if (pushed) { t_guard_top = prev; pushed = false; } }
EXCEPTION_POINTERS* nxrt::posix::guard_info() { return &t_guard_ep; }
void nxrt::posix::install_thread_altstack() {
    // Freed when the thread ends. One inaccessible page below turns an overflow into a fault.
    struct AltStack {
        char* mem = nullptr;
        ~AltStack() {
            if (!mem) return;
            stack_t cur{};
            if (sigaltstack(nullptr, &cur) == 0 && cur.ss_sp == mem + 4096) {
                stack_t off{}; off.ss_flags = SS_DISABLE;
                if (sigaltstack(&off, nullptr) != 0) return;   // exit() from a handler: still standing on it
            }
            munmap(mem, kAltStack + 4096);
        }
    };
    static thread_local AltStack alt;
    if (alt.mem) return;
    void* mem = mmap(nullptr, kAltStack + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) return;
    mprotect(mem, 4096, PROT_NONE);
    alt.mem = static_cast<char*>(mem);
    stack_t ss{}; ss.ss_sp = alt.mem + 4096; ss.ss_size = kAltStack; ss.ss_flags = 0;
    sigaltstack(&ss, nullptr);
}
void nxrt::posix::install_signal_dispatch() {
    install_thread_altstack();
    if (g_dispatch_installed.exchange(true)) return;
    struct sigaction sa{}; sa.sa_sigaction = dispatch; sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(s, &sa, &g_old[s]);
}
PVOID AddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER fn) {
    nxrt::posix::install_signal_dispatch();
    auto* v = new Veh{fn};
    std::lock_guard<std::mutex> lk(g_veh_mu);
    if (first) g_veh.insert(g_veh.begin(), v); else g_veh.push_back(v);
    return v;
}
ULONG RemoveVectoredExceptionHandler(PVOID h) {
    std::lock_guard<std::mutex> lk(g_veh_mu);
    auto it = std::find(g_veh.begin(), g_veh.end(), static_cast<Veh*>(h));
    if (it == g_veh.end()) return 0;
    g_veh.erase(it); return 1;   // the Veh itself is leaked on purpose: a handler may still be running on another thread
}
LPTOP_LEVEL_EXCEPTION_FILTER SetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER f) { nxrt::posix::install_signal_dispatch(); auto* old = g_unhandled; g_unhandled = f; return old; }

// ---------------------------------------------------------------------------------------------------------------------
// SuspendThread / GetThreadContext: a real-time signal parks the target thread in its handler, which stores the interrupted registers.
// The slot table is keyed by tid and read without locks inside the handler.
// ---------------------------------------------------------------------------------------------------------------------
namespace {
struct SuspSlot {
    std::atomic<pid_t> tid{0};
    std::atomic<int> req{0}, ack{0};
    int count = 0;           // Windows suspend count, under g_susp_mu
    CONTEXT ctx;
};
constexpr int kSuspSlots = 256;
SuspSlot g_susp[kSuspSlots];
std::mutex g_susp_mu;
std::atomic<bool> g_susp_installed{false};
int susp_signal() { return SIGRTMIN + 4; }

long susp_futex(std::atomic<int>* a, int op, int v) { return syscall(SYS_futex, reinterpret_cast<int*>(a), op, v, nullptr, nullptr, 0); }

void susp_handler(int, siginfo_t*, void* uctx) {
    const int saved_errno = errno;
    const pid_t me = static_cast<pid_t>(syscall(SYS_gettid));
    for (SuspSlot& sl : g_susp) {
        if (sl.tid.load(std::memory_order_acquire) != me || !sl.req.load(std::memory_order_acquire)) continue;
        ctx_from(static_cast<const ucontext_t*>(uctx), &sl.ctx);
        sl.ack.store(1, std::memory_order_release);
        susp_futex(&sl.ack, FUTEX_WAKE_PRIVATE, 1);
        while (sl.req.load(std::memory_order_acquire)) susp_futex(&sl.req, FUTEX_WAIT_PRIVATE, 1);
        sl.ack.store(0, std::memory_order_release);
        break;
    }
    errno = saved_errno;
}
SuspSlot* susp_slot(pid_t tid, bool create) {
    for (SuspSlot& sl : g_susp) if (sl.tid.load() == tid) return &sl;
    if (!create) return nullptr;
    for (SuspSlot& sl : g_susp) {
        pid_t z = 0;
        if (sl.tid.compare_exchange_strong(z, tid)) { sl.count = 0; return &sl; }
    }
    return nullptr;
}
pid_t tid_of_handle(HANDLE h) { Obj* o = O(h); return (o && o->kind == Kind::Thread) ? o->tid : 0; }
}  // namespace

DWORD SuspendThread(HANDLE h) {
    const pid_t tid = tid_of_handle(h);
    if (!tid || tid == static_cast<pid_t>(syscall(SYS_gettid))) { SetLastError(ERROR_INVALID_HANDLE); return (DWORD)-1; }
    std::lock_guard<std::mutex> lk(g_susp_mu);
    if (!g_susp_installed.exchange(true)) {
        struct sigaction sa{}; sa.sa_sigaction = susp_handler; sigemptyset(&sa.sa_mask); sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigaction(susp_signal(), &sa, nullptr);
    }
    SuspSlot* sl = susp_slot(tid, true);
    if (!sl) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return (DWORD)-1; }
    const DWORD prev = static_cast<DWORD>(sl->count);
    if (sl->count++ > 0) return prev;
    sl->ack.store(0); sl->req.store(1);
    if (syscall(SYS_tgkill, getpid(), tid, susp_signal()) != 0) { sl->req.store(0); sl->count = 0; sl->tid.store(0); SetLastError(ERROR_INVALID_HANDLE); return (DWORD)-1; }
    for (int i = 0; i < 2000 && !sl->ack.load(std::memory_order_acquire); ++i) {   // up to ~2 s
        timespec ts{0, 1000000};
        nanosleep(&ts, nullptr);
    }
    if (!sl->ack.load()) { sl->req.store(0); susp_futex(&sl->req, FUTEX_WAKE_PRIVATE, 1); sl->count = 0; sl->tid.store(0); SetLastError(ERROR_TIMEOUT); return (DWORD)-1; }
    return prev;
}
DWORD ResumeThread(HANDLE h) {
    Obj* o = O(h); if (!o || o->kind != Kind::Thread) return (DWORD)-1;
    // CREATE_SUSPENDED. g_wait_mu only then: a thread stopped by SuspendThread may hold it.
    if (o->suspended.load()) {
        std::lock_guard<std::mutex> lk(g_wait_mu);
        if (o->suspended) { o->suspended = false; g_wait_cv.notify_all(); return 1; }
    }
    std::lock_guard<std::mutex> lk(g_susp_mu);
    SuspSlot* sl = susp_slot(o->tid, false);
    if (!sl || sl->count == 0) return 0;
    const DWORD prev = static_cast<DWORD>(sl->count--);
    if (sl->count == 0) {
        sl->req.store(0, std::memory_order_release);
        susp_futex(&sl->req, FUTEX_WAKE_PRIVATE, 1);
        for (int i = 0; i < 2000 && sl->ack.load(std::memory_order_acquire); ++i) { timespec ts{0, 1000000}; nanosleep(&ts, nullptr); }
        sl->tid.store(0);
    }
    return prev;
}
BOOL GetThreadContext(HANDLE h, CONTEXT* c) {
    std::lock_guard<std::mutex> lk(g_susp_mu);
    SuspSlot* sl = susp_slot(tid_of_handle(h), false);
    if (!sl || sl->count == 0 || !sl->ack.load(std::memory_order_acquire)) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    *c = sl->ctx;
    return TRUE;
}
