// SPDX-License-Identifier: GPL-3.0-or-later
// Internal helpers of the POSIX platform layer (src/os/posix). Not part of the stand-in Win32 headers.
#pragma once
#include <memory>
#include <string>
#include <vector>
#include <cstdint>
#include <ctime>

namespace nxrt::posix {

// Windows path text to a host path: '\' to '/', "C:" and "\\?\" prefixes dropped, and, when an exact match does not exist, a
// case-insensitive match of each existing component. 'for_create' leaves the last component as written.
std::string host_path(const std::string& win_path, bool for_create);
std::string to_utf8(const wchar_t* w, int n = -1);
std::wstring to_wide(const char* s, int n = -1);

// Installs the SIGSEGV/SIGBUS/SIGILL/SIGFPE dispatcher and a sigaltstack on the calling thread (idempotent).
void install_signal_dispatch();
void install_thread_altstack();

// Reads len bytes at p without faulting; returns the number of bytes actually readable/copied.
size_t safe_read(const void* p, void* dst, size_t len);

int64_t monotonic_ns();

// A section (file-mapping object): the memory file behind every view of it. On Windows the pages of a section are committed once for
// all views; the section keeps that state (one bit per page) and vm_posix.cpp applies it to each view's protection.
struct Section {
    int fd = -1;                         // owned (a dup of the file for file-backed sections)
    uint64_t size = 0;
    bool reserve = false;                // SEC_RESERVE: pages start uncommitted; otherwise all committed
    std::vector<uint64_t> committed;     // one bit per 4 KiB page
    std::vector<uintptr_t> views;        // base addresses of the live views (vm_posix.cpp, under its lock)
    ~Section();
};
std::shared_ptr<Section> mapping_section(void* handle);
// Thread snapshots (win32_shim2.cpp) are handles like any other, so CloseHandle frees them: the list of thread ids and the read position.
void* make_snapshot(std::vector<uint32_t> ids);
bool snapshot_next(void* handle, bool first, uint32_t* id);
void set_last_error_errno();

// Software write watch (MEM_WRITE_WATCH): called by the signal dispatcher before any vectored handler. True when the fault was a first write to
// a tracked clean page; the page is writable again and marked written, and the instruction may run again.
bool vm_write_watch_fault(uintptr_t addr, bool is_write);
// An operating-system write or device pin over [addr, addr + n): every watched page in it becomes dirty and writable (as a Windows kernel write would).
void vm_make_dirty(uintptr_t addr, size_t n);
// The same for as long as a write runs: between the two calls a write-watch reset leaves the range writable.
void vm_pin_write(uintptr_t addr, size_t n);
void vm_unpin_write(uintptr_t addr, size_t n);
// Whether new MEM_WRITE_WATCH allocations let the kernel record the written pages (the default where it can). Returns whether they will; the tests
// use it to cover both ways. Allocations that exist keep the way they were made with.
bool vm_use_kernel_watch(bool on);
// A mapping the registry does not manage appeared (a thread stack): VirtualQuery refreshes its view of foreign mappings.
void vm_note_foreign_mapping();

} // namespace nxrt::posix
