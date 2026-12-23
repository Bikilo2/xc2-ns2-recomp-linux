// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for the Win32-on-POSIX layer (src/os/posix): behaviour the runtime gets from Windows and needs from the emulation.
// Cases that can crash or hang run in a child process (NXTEST_CHILD), so a failure does not take the test run with it.
#include "test_framework.h"

#ifdef NXRT_LINUX
#include <windows.h>
#include <tlhelp32.h>

#include "../src/os/posix/win32_shim.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

NXTEST_GROUP(posix_shim)

namespace {

constexpr size_t kPg = 4096;
using Clock = std::chrono::steady_clock;

// Runs `nxrt_tests --child name`; returns the exit code, 1000 + signal when killed, or -1 when it did not end in time.
int run_child(const char* name, int timeout_ms = 8000) {
    char exe[] = "/proc/self/exe", flag[] = "--child";
    std::vector<char> n(name, name + strlen(name) + 1);
    char* argv[] = {exe, flag, n.data(), nullptr};
    pid_t pid = 0;
    // A core limit of 1 byte tells the kernel to start no crash handler either (0 does not, where core_pattern is a pipe): Fedora's abrt took
    // 22 GB over the endless stack of a child that crashed inside its signal handler.
    rlimit had = {};
    getrlimit(RLIMIT_CORE, &had);
    const rlimit none = {had.rlim_max < 1 ? had.rlim_max : 1, had.rlim_max};
    setrlimit(RLIMIT_CORE, &none);
    const int spawned = posix_spawn(&pid, exe, nullptr, nullptr, argv, environ);
    setrlimit(RLIMIT_CORE, &had);
    if (spawned != 0) return -2;
    const auto limit = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        int st = 0;
        if (waitpid(pid, &st, WNOHANG) == pid) return WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + WTERMSIG(st);
        if (Clock::now() > limit) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            return -1;
        }
        usleep(2000);
    }
}

// Runs `body` with the write record kept by the kernel (where it can) and by write faults.
template <class Fn>
void both_watches(Fn&& body) {
    if (nxrt::posix::vm_use_kernel_watch(true)) body("kernel");
    else std::printf("    the kernel's write record is not available here\n");
    nxrt::posix::vm_use_kernel_watch(false);
    body("faults");
    nxrt::posix::vm_use_kernel_watch(true);
}

uint8_t* ww_alloc(size_t pages) {
    return static_cast<uint8_t*>(VirtualAlloc(nullptr, pages * kPg, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE));
}

// The written pages of [p, p + pages) as indices; reset when asked.
std::vector<size_t> written(uint8_t* p, size_t pages, bool reset) {
    std::vector<PVOID> a(pages);
    ULONG_PTR n = pages;
    DWORD gran = 0;
    std::vector<size_t> out;
    if (GetWriteWatch(reset ? WRITE_WATCH_FLAG_RESET : 0, p, pages * kPg, a.data(), &n, &gran) != 0) return out;
    for (ULONG_PTR i = 0; i < n; ++i) out.push_back((static_cast<uint8_t*>(a[i]) - p) / kPg);
    return out;
}

// The runtime always has handlers installed; this installs the dispatcher for the cases that are about something else.
void install_dispatch() {
    static PVOID h = AddVectoredExceptionHandler(0, [](EXCEPTION_POINTERS*) -> LONG { return EXCEPTION_CONTINUE_SEARCH; });
    (void)h;
}

// Uses up the process's mappings: every other page of a large reservation gets its own protection. 0, or the child's exit code.
int exhaust_mappings() {
    long limit = 0;
    if (FILE* f = fopen("/proc/sys/vm/max_map_count", "r")) { if (fscanf(f, "%ld", &limit) != 1) limit = 0; fclose(f); }
    if (limit <= 0 || limit > 2000000) return 77;
    const size_t pages = static_cast<size_t>(limit) * 2;
    auto* big = static_cast<uint8_t*>(mmap(nullptr, pages * kPg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
    if (big == MAP_FAILED) return 3;
    size_t i = 1;
    while (i < pages && mprotect(big + i * kPg, kPg, PROT_READ) == 0) i += 2;
    return i < pages ? 0 : 4;
}

}  // namespace

// ---- virtual memory and write watch ---------------------------------------------------------------------------------------

NXTEST_CHILD(posix_ww_no_handler) {
    uint8_t* p = ww_alloc(2);
    if (!p) return 2;
    p[0] = 1;   // on Windows the kernel tracks the write; no handler has to exist
    return written(p, 2, false).size() == 1 ? 0 : 3;
}
NXTEST(write_watch_needs_no_handler_from_the_caller) { CHECK_EQ(run_child("posix_ww_no_handler"), 0); }

NXTEST(ww_recommit_keeps_the_written_state) {
    install_dispatch();
    both_watches([](const char*) {
        uint8_t* p = ww_alloc(8);
        REQUIRE(p != nullptr);
        p[3 * kPg] = 1;
        CHECK(VirtualAlloc(p, 8 * kPg, MEM_COMMIT, PAGE_READWRITE) == p);   // already committed: Windows leaves the record alone
        const auto w = written(p, 8, true);
        CHECK(w.size() == 1 && w[0] == 3);
        VirtualFree(p, 0, MEM_RELEASE);
    });
}

// What write_watch.cpp asks of the record, over adjacent 64 KiB reservations as MapPhysicalMemory makes them.
NXTEST(ww_reports_written_pages_and_nothing_else) {
    install_dispatch();
    using V = std::vector<size_t>;
    both_watches([](const char* how) {
        std::printf("    %s\n", how);
        constexpr size_t kGranules = 4, kPages = kGranules * 16;
        auto* p = static_cast<uint8_t*>(mmap(nullptr, (kGranules + 1) << 16, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        REQUIRE(p != MAP_FAILED);
        munmap(p, (kGranules + 1) << 16);
        p = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(p) + 0xffff) & ~uintptr_t{0xffff});
        for (size_t g : {size_t{0}, size_t{2}, size_t{3}, size_t{1}}) {   // the last one joins two runs
            REQUIRE(VirtualAlloc(p + (g << 16), 1 << 16, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE) == p + (g << 16));
            REQUIRE(VirtualAlloc(p + (g << 16), 1 << 16, MEM_COMMIT, PAGE_READWRITE) != nullptr);
        }
        CHECK(written(p, kPages, false).empty());                       // committed pages start clean
        volatile uint8_t sink = p[7 * kPg];
        (void)sink;
        CHECK(written(p, kPages, false).empty());                       // a read is not a write
        for (size_t q : {5, 15, 16, 40, 63}) p[q * kPg + 9] = 1;
        CHECK(written(p, kPages, false) == (V{5, 15, 16, 40, 63}));     // over the seams, without a reset
        CHECK(written(p, kPages, true) == (V{5, 15, 16, 40, 63}));
        CHECK(written(p, kPages, true).empty());
        p[16 * kPg] = 2;
        CHECK(written(p + 17 * kPg, 8, true).empty());                  // a query elsewhere neither reports nor forgets it
        CHECK(written(p + 10 * kPg, 8, true) == (V{6}));

        for (size_t q : {1, 2, 3, 50}) p[q * kPg] = 3;                  // a result list that fills up
        PVOID two[2];
        ULONG_PTR n = 2;
        DWORD gran = 0;
        CHECK_EQ(GetWriteWatch(WRITE_WATCH_FLAG_RESET, p, kPages * kPg, two, &n, &gran), 0u);
        CHECK(n == 2 && two[0] == p + kPg && two[1] == p + 2 * kPg);
        CHECK(written(p, kPages, true) == (V{3, 50}));

        p[20 * kPg] = 4;
        CHECK_EQ(ResetWriteWatch(p, kPages * kPg), 0u);
        CHECK(written(p, kPages, false).empty());
        p[20 * kPg] = 5;                                                // written again after the reset
        DWORD old = 0;                                                  // a protection change leaves the record alone
        CHECK(VirtualProtect(p + 20 * kPg, 2 * kPg, PAGE_READONLY, &old) && VirtualProtect(p + 20 * kPg, 2 * kPg, PAGE_READWRITE, &old));
        CHECK(written(p, kPages, true) == (V{20}));

        p[33 * kPg] = 6;                                                // decommitted and committed again: clean and zero
        CHECK(VirtualFree(p + 32 * kPg, 4 * kPg, MEM_DECOMMIT));
        CHECK(written(p, kPages, false).empty());
        CHECK(VirtualAlloc(p + 32 * kPg, 4 * kPg, MEM_COMMIT, PAGE_READWRITE) != nullptr);
        CHECK_EQ(p[33 * kPg], 0);
        CHECK(written(p, kPages, false).empty());
        p[34 * kPg] = 7;
        CHECK(written(p, kPages, true) == (V{34}));

        CHECK(VirtualFree(p + (1 << 16), 0, MEM_RELEASE));               // a hole: the query fails and the neighbours keep their record
        p[3 * kPg] = 8;
        p[60 * kPg] = 8;
        n = 2;
        CHECK(GetWriteWatch(WRITE_WATCH_FLAG_RESET, p, kPages * kPg, two, &n, &gran) != 0);
        CHECK(written(p, 16, true) == (V{3}));
        CHECK(written(p + (2 << 16), 32, true) == (V{28}));
        for (size_t g : {0, 2, 3}) VirtualFree(p + (g << 16), 0, MEM_RELEASE);
    });
}

// Writers on every page while another thread collects: each write is reported by a collection that starts after it.
NXTEST(ww_concurrent_collection_loses_no_write) {
    install_dispatch();
    both_watches([](const char* how) {
        constexpr size_t kPages = 1024;
        constexpr int kThreads = 4;
        uint8_t* p = ww_alloc(kPages);
        REQUIRE(p != nullptr);
        std::vector<uint32_t> copy(kPages, 0);   // what an owner that copies the reported pages holds
        std::atomic<int> running{kThreads};
        std::vector<std::thread> t;
        for (int k = 0; k < kThreads; ++k)
            t.emplace_back([&, k] {
                for (uint32_t r = 1; r <= 60; ++r)
                    for (size_t q = static_cast<size_t>(k); q < kPages; q += kThreads)
                        __atomic_store_n(reinterpret_cast<uint32_t*>(p + q * kPg), r, __ATOMIC_RELEASE);
                --running;
            });
        size_t reports = 0;
        auto collect = [&] {
            for (size_t q : written(p, kPages, true)) {
                copy[q] = __atomic_load_n(reinterpret_cast<uint32_t*>(p + q * kPg), __ATOMIC_ACQUIRE);
                ++reports;
            }
        };
        while (running) collect();
        for (auto& x : t) x.join();
        collect();
        size_t stale = 0;
        for (uint32_t v : copy) stale += v != 60;
        std::printf("    %s: %zu pages reported\n", how, reports);
        CHECK_EQ(stale, 0u);
        VirtualFree(p, 0, MEM_RELEASE);
    });
}

NXTEST(ww_zero_capacity_query_resets_nothing) {
    install_dispatch();
    both_watches([](const char*) {
        uint8_t* p = ww_alloc(4);
        REQUIRE(p != nullptr);
        p[kPg] = 1;
        PVOID dummy[1];
        ULONG_PTR n = 0;
        DWORD gran = 0;
        CHECK_EQ(GetWriteWatch(WRITE_WATCH_FLAG_RESET, p, 4 * kPg, dummy, &n, &gran), 0u);
        CHECK_EQ(written(p, 4, true).size(), 1u);
        VirtualFree(p, 0, MEM_RELEASE);
    });
}

// A Windows kernel write into watched memory succeeds while another thread polls with reset.
NXTEST(ww_reset_during_a_file_read_does_not_cut_the_read) {
    install_dispatch();
    constexpr size_t kBytes = 32u << 20;
    char path[] = "/tmp/nxrt_posix_shim_XXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    std::vector<uint8_t> src(kBytes, 0x5a);
    REQUIRE(write(fd, src.data(), kBytes) == static_cast<ssize_t>(kBytes));
    close(fd);
    HANDLE f = CreateFileA(path, GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(f != INVALID_HANDLE_VALUE);
    both_watches([&](const char*) {
        uint8_t* p = ww_alloc(kBytes / kPg);
        REQUIRE(p != nullptr);
        std::atomic<bool> stop{false};
        std::thread poll([&] {
            while (!stop) written(p, kBytes / kPg, true);
        });
        int bad = 0;
        for (int i = 0; i < 20; ++i) {
            OVERLAPPED ov{};
            DWORD got = 0;
            const BOOL ok = ReadFile(f, p, kBytes, &got, &ov);
            if (!ok || got != kBytes) ++bad;
        }
        stop = true;
        poll.join();
        CHECK_EQ(bad, 0);
        CHECK_EQ(memcmp(p, src.data(), kBytes), 0);
        VirtualFree(p, 0, MEM_RELEASE);
    });
    CloseHandle(f);
    unlink(path);
}

NXTEST_CHILD(posix_ww_map_limit) {
    install_dispatch();
    nxrt::posix::vm_use_kernel_watch(false);   // only the emulation splits mappings
    uint8_t* p = ww_alloc(64);
    if (!p) return 2;
    if (const int rc = exhaust_mappings()) return rc;
    p[10 * kPg] = 7;                      // the first write of a watched page must still go through
    p[20 * kPg] = 8;
    PVOID a[64];
    ULONG_PTR n = 64;
    DWORD gran = 0;
    if (GetWriteWatch(0, p, 64 * kPg, a, &n, &gran) != 0) return 5;
    bool has10 = false, has20 = false;
    for (ULONG_PTR k = 0; k < n; ++k) { has10 |= a[k] == p + 10 * kPg; has20 |= a[k] == p + 20 * kPg; }
    return has10 && has20 ? 0 : 6;
}
NXTEST(ww_write_fault_survives_the_map_count_limit) {
    const int rc = run_child("posix_ww_map_limit");
    if (rc == 77) { nxtest::skip("vm.max_map_count is too large to exhaust"); return; }
    CHECK_EQ(rc, 0);
}

NXTEST_CHILD(posix_ww_reset_map_limit) {
    install_dispatch();
    nxrt::posix::vm_use_kernel_watch(false);   // only the emulation splits mappings
    uint8_t* p = ww_alloc(64);
    if (!p) return 2;
    for (size_t i = 0; i < 64; ++i) p[i * kPg] = 1;   // one writable mapping
    if (const int rc = exhaust_mappings()) return rc;
    PVOID a[1];
    ULONG_PTR n = 1;
    DWORD gran = 0;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, p + 31 * kPg, kPg, a, &n, &gran) != 0 || n != 1) return 5;
    p[31 * kPg] = 2;   // after the reset: the next query has to report it, whether or not the page could be protected again
    PVOID b[64];
    n = 64;
    if (GetWriteWatch(0, p, 64 * kPg, b, &n, &gran) != 0) return 6;
    for (ULONG_PTR k = 0; k < n; ++k)
        if (b[k] == p + 31 * kPg) return 0;
    return 7;
}
NXTEST(ww_reset_at_the_map_count_limit_loses_no_write) {
    const int rc = run_child("posix_ww_reset_map_limit");
    if (rc == 77) { nxtest::skip("vm.max_map_count is too large to exhaust"); return; }
    CHECK_EQ(rc, 0);
}

NXTEST_CHILD(posix_out_params_watched) {
    install_dispatch();
    uint8_t* w = ww_alloc(4);
    void* p = VirtualAlloc(nullptr, kPg, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!w || !p) return 2;
    if (!VirtualProtect(p, kPg, PAGE_READONLY, reinterpret_cast<DWORD*>(w))) return 3;
    if (*reinterpret_cast<DWORD*>(w) != PAGE_READWRITE) return 4;
    *w = 1;
    PVOID* list = reinterpret_cast<PVOID*>(w + 2 * kPg);   // a clean watched page receives the result
    ULONG_PTR n = 4;
    DWORD gran = 0;
    if (GetWriteWatch(0, w, 4 * kPg, list, &n, &gran) != 0 || n < 1) return 5;
    return 0;
}
NXTEST(results_may_be_stored_into_watched_memory) { CHECK_EQ(run_child("posix_out_params_watched", 5000), 0); }

NXTEST(virtual_query_reports_the_protection_of_foreign_mappings) {
    auto* p = static_cast<uint8_t*>(mmap(nullptr, 3 * kPg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    REQUIRE(p != MAP_FAILED);
    REQUIRE(mprotect(p + kPg, kPg, PROT_READ) == 0);
    MEMORY_BASIC_INFORMATION mbi{};
    REQUIRE(VirtualQuery(p, &mbi, sizeof mbi) == sizeof mbi);
    CHECK_EQ(mbi.Protect, static_cast<DWORD>(PAGE_NOACCESS));
    REQUIRE(VirtualQuery(p + kPg, &mbi, sizeof mbi) == sizeof mbi);
    CHECK_EQ(mbi.Protect, static_cast<DWORD>(PAGE_READONLY));
    munmap(p, 3 * kPg);
}

// ---- exceptions -----------------------------------------------------------------------------------------------------------

namespace {
uint8_t* g_fault_page = nullptr;
LONG CALLBACK errno_clobbering_handler(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionInformation[1] != reinterpret_cast<ULONG_PTR>(g_fault_page)) return EXCEPTION_CONTINUE_SEARCH;
    close(-1);   // any handler that makes a failing system call
    DWORD old = 0;
    VirtualProtect(g_fault_page, kPg, PAGE_READWRITE, &old);
    return EXCEPTION_CONTINUE_EXECUTION;
}
}  // namespace

NXTEST(a_resumed_fault_leaves_errno_alone) {
    g_fault_page = static_cast<uint8_t*>(VirtualAlloc(nullptr, kPg, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY));
    REQUIRE(g_fault_page != nullptr);
    PVOID h = AddVectoredExceptionHandler(1, errno_clobbering_handler);
    errno = 1234;
    *static_cast<volatile uint8_t*>(g_fault_page) = 1;
    const int after = errno;
    CHECK_EQ(after, 1234);
    RemoveVectoredExceptionHandler(h);
    VirtualFree(g_fault_page, 0, MEM_RELEASE);
}

NXTEST_CHILD(posix_exec_fault) {
    AddVectoredExceptionHandler(1, [](EXCEPTION_POINTERS* ep) -> LONG { _exit(static_cast<int>(ep->ExceptionRecord->ExceptionInformation[0])); });
    void* p = VirtualAlloc(nullptr, kPg, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) return 2;
    *static_cast<uint8_t*>(p) = 0xC3;   // ret
    reinterpret_cast<void (*)()>(p)();
    return 3;
}
NXTEST(an_execute_fault_is_reported_as_kind_8) { CHECK_EQ(run_child("posix_exec_fault"), 8); }

NXTEST_CHILD(posix_deep_handler) {
    static uint8_t* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, kPg, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY));
    AddVectoredExceptionHandler(1, [](EXCEPTION_POINTERS*) -> LONG {
        volatile uint8_t deep[768 * 1024];   // a handler that waits for the GPU or writes a report uses real stack
        for (size_t i = sizeof deep; i >= kPg; i -= kPg) deep[i - 1] = 1;
        DWORD old = 0;
        VirtualProtect(page, kPg, PAGE_READWRITE, &old);
        return EXCEPTION_CONTINUE_EXECUTION;
    });
    HANDLE t = CreateThread(nullptr, 0, [](LPVOID) -> DWORD { *static_cast<volatile uint8_t*>(page) = 1; return 0; }, nullptr, 0, nullptr);
    if (!t) return 2;
    return WaitForSingleObject(t, 5000) == WAIT_OBJECT_0 && *page == 1 ? 0 : 3;
}
NXTEST(a_handler_has_room_on_the_stack) { CHECK_EQ(run_child("posix_deep_handler"), 0); }

namespace {
long vm_size_kb() {
    long kb = 0;
    if (FILE* f = fopen("/proc/self/status", "r")) {
        char line[256];
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "VmSize: %ld", &kb) == 1) break;
        fclose(f);
    }
    return kb;
}
void run_threads(int n) {
    for (int i = 0; i < n; ++i) {
        HANDLE t = CreateThread(nullptr, 256 * 1024, [](LPVOID) -> DWORD { return 0; }, nullptr, 0, nullptr);
        if (!t) return;
        WaitForSingleObject(t, 5000);
        CloseHandle(t);
        usleep(200);   // the handle is signalled a moment before the host thread is gone
    }
}
}  // namespace

NXTEST(exited_threads_give_their_signal_stack_back) {
    run_threads(50);
    const long before = vm_size_kb();
    run_threads(400);
    const long grown = vm_size_kb() - before;
    CHECK_MSG(grown < 8 * 1024, "VmSize grew by " + std::to_string(grown) + " KiB over 400 threads");
}

NXTEST_CHILD(posix_sent_segv) {
    AddVectoredExceptionHandler(1, [](EXCEPTION_POINTERS*) -> LONG { return EXCEPTION_CONTINUE_SEARCH; });
    raise(SIGSEGV);
    return 0;
}
NXTEST(a_sent_segv_that_nobody_handles_still_kills) { CHECK_EQ(run_child("posix_sent_segv"), 1000 + SIGSEGV); }

// ---- handles, threads, locks ----------------------------------------------------------------------------------------------

NXTEST(creating_a_sync_object_clears_the_last_error) {
    SetLastError(ERROR_ALREADY_EXISTS);   // left by an earlier CreateDirectory
    HANDLE m = CreateMutexA(nullptr, FALSE, "nxrt_posix_shim_test");
    CHECK_EQ(GetLastError(), 0u);
    SetLastError(ERROR_ALREADY_EXISTS);
    HANDLE e = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CHECK_EQ(GetLastError(), 0u);
    SetLastError(ERROR_ALREADY_EXISTS);
    HANDLE s = CreateSemaphoreA(nullptr, 0, 1, nullptr);
    CHECK_EQ(GetLastError(), 0u);
    CloseHandle(m);
    CloseHandle(e);
    CloseHandle(s);
}

NXTEST(a_duplicated_thread_handle_is_signalled_at_exit) {
    HANDLE foreign = nullptr, made = nullptr;
    std::thread([&] { DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &foreign, 0, FALSE, 0); }).join();
    REQUIRE(foreign != nullptr);
    CHECK_EQ(WaitForSingleObject(foreign, 1000), WAIT_OBJECT_0);
    HANDLE t = CreateThread(nullptr, 0, [](LPVOID out) -> DWORD {
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), static_cast<HANDLE*>(out), 0, FALSE, 0);
        return 5;
    }, &made, 0, nullptr);
    REQUIRE(t != nullptr);
    CHECK_EQ(WaitForSingleObject(t, 2000), WAIT_OBJECT_0);
    REQUIRE(made != nullptr);
    CHECK_EQ(WaitForSingleObject(made, 1000), WAIT_OBJECT_0);
    DWORD code = 0;
    CHECK(GetExitCodeThread(made, &code));
    CHECK_EQ(code, 5u);
    CloseHandle(foreign);
    CloseHandle(made);
    CloseHandle(t);
}

NXTEST_CHILD(posix_suspend_in_wait_code) {
    static std::atomic<bool> stop{false};
    HANDLE ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    HANDLE t = CreateThread(nullptr, 0, [](LPVOID e) -> DWORD {
        while (!stop) { SetEvent(e); WaitForSingleObject(e, 0); ResetEvent(e); }
        return 0;
    }, ev, 0, nullptr);
    if (!t) return 2;
    const auto limit = Clock::now() + std::chrono::seconds(3);
    for (int i = 0; i < 20000 && Clock::now() < limit; ++i) {
        if (SuspendThread(t) == static_cast<DWORD>(-1)) return 3;
        if (ResumeThread(t) == static_cast<DWORD>(-1)) return 4;
    }
    stop = true;
    return WaitForSingleObject(t, 2000) == WAIT_OBJECT_0 ? 0 : 5;
}
NXTEST(resume_does_not_need_a_lock_the_suspended_thread_holds) { CHECK_EQ(run_child("posix_suspend_in_wait_code", 7000), 0); }

NXTEST(srw_writer_is_not_starved_by_overlapping_readers) {
    static SRWLOCK l = SRWLOCK_INIT;
    std::atomic<bool> stop{false};
    const auto end = Clock::now() + std::chrono::seconds(3);
    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r)
        readers.emplace_back([&, r] {
            usleep(500 * r);
            while (!stop && Clock::now() < end) {
                AcquireSRWLockShared(&l);
                const auto hold = Clock::now() + std::chrono::milliseconds(2);
                while (Clock::now() < hold) {}
                ReleaseSRWLockShared(&l);
            }
        });
    usleep(20000);
    const auto t0 = Clock::now();
    AcquireSRWLockExclusive(&l);
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    ReleaseSRWLockExclusive(&l);
    stop = true;
    for (auto& t : readers) t.join();
    CHECK_MSG(waited < 1000, "the writer waited " + std::to_string(waited) + " ms");
}

NXTEST(closing_a_thread_snapshot_frees_it) {
    const size_t before = mallinfo2().uordblks;
    for (int i = 0; i < 2000; ++i) {
        HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te;
        te.dwSize = sizeof te;
        CHECK(Thread32First(s, &te));
        CloseHandle(s);
    }
    const long long grown = static_cast<long long>(mallinfo2().uordblks) - static_cast<long long>(before);
    CHECK_MSG(grown < 32 * 1024, "heap in use grew by " + std::to_string(grown) + " bytes");
}

// ---- fibers ---------------------------------------------------------------------------------------------------------------

namespace {
void* g_back = nullptr;
__attribute__((noinline)) size_t recurse(size_t depth);
size_t (*volatile g_recurse)(size_t) = recurse;   // through a volatile pointer: one real frame per level
size_t recurse(size_t depth) {
    uint8_t pad[16 * 1024];
    asm volatile("" : : "r"(pad) : "memory");   // the whole frame is real
    for (size_t i = sizeof pad; i >= kPg; i -= kPg) *static_cast<volatile uint8_t*>(&pad[i - 1]) = 1;   // top down: none is stepped over
    pad[0] = static_cast<uint8_t>(depth);
    const size_t below = depth ? g_recurse(depth - 1) : 0;
    asm volatile("" : : "r"(pad) : "memory");
    return below + pad[sizeof pad - 1];
}
}  // namespace

// The game executable is linked with /STACK:0x800000, which is what CreateFiber(0, ...) reserves on Windows.
NXTEST_CHILD(posix_fiber_stack) {
    g_back = ConvertThreadToFiber(nullptr);
    void* f = CreateFiber(0, [](LPVOID) {
        const size_t n = recurse(256);   // 4 MiB of frames
        SwitchToFiber(n ? g_back : nullptr);
    }, nullptr);
    if (!g_back || !f) return 2;
    SwitchToFiber(f);
    return 0;
}
NXTEST(a_default_fiber_stack_has_the_executable_reserve) { CHECK_EQ(run_child("posix_fiber_stack"), 0); }

NXTEST_CHILD(posix_fiber_migrates) {
    static void* self = nullptr;
    static bool wrong = false;
    void* a = ConvertThreadToFiber(nullptr);
    self = CreateFiber(0, [](LPVOID) {
        for (;;) {
            wrong |= GetCurrentFiber() != self;
            SwitchToFiber(g_back);
        }
    }, nullptr);
    g_back = a;
    SwitchToFiber(self);
    std::thread([&] {
        g_back = ConvertThreadToFiber(nullptr);
        SwitchToFiber(self);
        wrong |= GetCurrentFiber() != g_back;
    }).join();
    if (GetCurrentFiber() != a) return 3;   // the other thread's resume must not have written this thread's variable
    return wrong ? 4 : 0;
}
NXTEST(a_fiber_resumed_on_another_thread_keeps_both_threads_straight) { CHECK_EQ(run_child("posix_fiber_migrates"), 0); }

NXTEST_CHILD(posix_language) {
    unsetenv("LC_ALL"); unsetenv("LC_MESSAGES"); unsetenv("LANG");
    if (GetUserDefaultUILanguage() != 0x0409) return 1;
    setenv("LANG", "de_DE.UTF-8", 1);
    if (GetUserDefaultUILanguage() != 0x0407) return 2;
    setenv("LC_MESSAGES", "fr_FR.UTF-8", 1);
    if (GetUserDefaultUILanguage() != 0x040c) return 3;
    setenv("LC_ALL", "", 1);   // set but empty counts as not set
    if (GetUserDefaultUILanguage() != 0x040c) return 4;
    setenv("LC_ALL", "ja_JP.UTF-8", 1);
    return GetUserDefaultUILanguage() == 0x0411 ? 0 : 5;
}
NXTEST(the_system_language_follows_the_locale_variables) { CHECK_EQ(run_child("posix_language"), 0); }

#endif  // NXRT_LINUX
