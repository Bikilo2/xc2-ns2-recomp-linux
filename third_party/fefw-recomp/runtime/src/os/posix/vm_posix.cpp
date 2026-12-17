// SPDX-License-Identifier: GPL-3.0-or-later
// Linux implementation of the Win32 virtual-memory API the guest address space is built on (mem/memory.cpp, kernel/svc_memory.cpp):
// VirtualAlloc/Free/Protect/Query, file-mapping views (sections with alias views of the same pages) and MEM_WRITE_WATCH.
//
// Windows keeps a reserve/commit state and a protection per page. Linux has only the mapping and its protection, so this file keeps a
// registry of allocations (a reservation, or a view of a section) with one state byte per page: committed or not, and the Windows
// protection class. VirtualQuery answers from that registry; only addresses outside every allocation fall back to /proc/self/maps, to
// tell a free gap from a mapping that belongs to a library or the driver.
//
// Memory is always mapped MAP_NORESERVE: the guest asks for tens of GiB and the host commits pages only when they are touched.
//
// MEM_WRITE_WATCH is emulated with page protection: a committed writable page is mapped read-only until its first write; the fault
// marks it dirty and makes it writable (vm_write_watch_fault, called before any vectored handler). GetWriteWatch reports the dirty pages
// and, with the reset flag, makes them read-only again.
#ifndef NXRT_LINUX
#error "vm_posix.cpp is part of the Linux build only"
#endif
#include <atomic>
#include <chrono>
#include "win32_shim.h"

#include <windows.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

using namespace nxrt::posix;

namespace {

constexpr size_t kPage = 4096;
constexpr uint8_t kCommitted = 0x80;
// protection classes (low bits of the state byte)
enum : uint8_t { kNoAccess = 0, kR = 1, kRW = 2, kX = 3, kRX = 4, kRWX = 5 };

uint8_t class_of(DWORD protect) {
    switch (protect & 0xFF) {
    case PAGE_NOACCESS: return kNoAccess;
    case PAGE_READONLY: return kR;
    case PAGE_READWRITE: case PAGE_WRITECOPY: return kRW;
    case PAGE_EXECUTE: return kX;
    case PAGE_EXECUTE_READ: return kRX;
    case PAGE_EXECUTE_READWRITE: case PAGE_EXECUTE_WRITECOPY: return kRWX;
    default: return kNoAccess;
    }
}
DWORD protect_of(uint8_t cls) {
    switch (cls & 7) {
    case kR: return PAGE_READONLY;
    case kRW: return PAGE_READWRITE;
    case kX: return PAGE_EXECUTE;
    case kRX: return PAGE_EXECUTE_READ;
    case kRWX: return PAGE_EXECUTE_READWRITE;
    default: return PAGE_NOACCESS;
    }
}
int mprot_of(uint8_t cls, bool allow_write) {
    switch (cls & 7) {
    case kR: return PROT_READ;
    case kRW: return allow_write ? PROT_READ | PROT_WRITE : PROT_READ;
    case kX: return PROT_EXEC;
    case kRX: return PROT_READ | PROT_EXEC;
    case kRWX: return allow_write ? PROT_READ | PROT_WRITE | PROT_EXEC : PROT_READ | PROT_EXEC;
    default: return PROT_NONE;
    }
}
bool writable(uint8_t cls) { return (cls & 7) == kRW || (cls & 7) == kRWX; }

struct Alloc {
    uintptr_t base = 0;
    size_t size = 0;
    bool view = false;        // a view of a section rather than private memory
    bool shared = true;       // view: MAP_SHARED (false: copy-on-write view)
    std::shared_ptr<Section> sec;   // view: the section whose pages these are
    uint64_t sec_page0 = 0;         // view: section page index of the view's first page
    bool ww = false;          // MEM_WRITE_WATCH
    std::vector<uint8_t> st;  // per page: kCommitted | class
    std::vector<uint64_t> dirty;   // ww: one bit per page
    size_t pages() const { return size / kPage; }
    bool is_dirty(size_t p) const { return (dirty[p >> 6] >> (p & 63)) & 1; }
    void set_dirty(size_t p, bool v) { if (v) dirty[p >> 6] |= uint64_t{1} << (p & 63); else dirty[p >> 6] &= ~(uint64_t{1} << (p & 63)); }
};

std::mutex g_mu;
std::map<uintptr_t, Alloc> g_allocs;

Alloc* find(uintptr_t a) {
    auto it = g_allocs.upper_bound(a);
    if (it == g_allocs.begin()) return nullptr;
    --it;
    return a < it->second.base + it->second.size ? &it->second : nullptr;
}
size_t round_up(size_t v) { return (v + kPage - 1) & ~(kPage - 1); }

// The hardware protection of page p: a tracked page that has not been written stays read-only.
int hw_prot(const Alloc& a, size_t p) {
    const uint8_t s = a.st[p];
    if (!(s & kCommitted)) return PROT_NONE;
    return mprot_of(s, !a.ww || a.is_dirty(p));
}
// Applies the hardware protection of pages [p0, p1) in runs of equal protection.
bool apply(Alloc& a, size_t p0, size_t p1) {
    for (size_t p = p0; p < p1;) {
        const int pr = hw_prot(a, p);
        size_t q = p + 1;
        while (q < p1 && hw_prot(a, q) == pr) ++q;
        if (mprotect(reinterpret_cast<void*>(a.base + p * kPage), (q - p) * kPage, pr) != 0) { set_last_error_errno(); return false; }
        p = q;
    }
    return true;
}


bool sec_test(const Section& S, uint64_t page) { return (S.committed[page >> 6] >> (page & 63)) & 1; }
void sec_set(Section& S, uint64_t page, bool on) {
    if (on) S.committed[page >> 6] |= uint64_t{1} << (page & 63); else S.committed[page >> 6] &= ~(uint64_t{1} << (page & 63));
}

Alloc* find_exact(uintptr_t base) { auto it = g_allocs.find(base); return it == g_allocs.end() ? nullptr : &it->second; }

// Commit or decommit pages [p0, p1) of a view: the section's pages change state for every view of it. `cls` is the protection the calling
// view gets (the other views keep theirs, the default read-write until someone sets it).
bool section_change(Alloc& origin, size_t p0, size_t p1, bool commit, uint8_t cls) {
    Section& S = *origin.sec;
    const uint64_t s0 = origin.sec_page0 + p0, s1 = origin.sec_page0 + p1;
    for (uint64_t sp = s0; sp < s1; ++sp) sec_set(S, sp, commit);
    bool ok = true;
    for (uintptr_t vb : S.views) {
        Alloc* v = find_exact(vb);
        if (!v) continue;
        const uint64_t lo = std::max<uint64_t>(s0, v->sec_page0), hi = std::min<uint64_t>(s1, v->sec_page0 + v->pages());
        if (lo >= hi) continue;
        const size_t q0 = lo - v->sec_page0, q1 = hi - v->sec_page0;
        for (size_t q = q0; q < q1; ++q) {
            if (commit) v->st[q] = static_cast<uint8_t>(kCommitted | (v == &origin ? cls : (v->st[q] & 7)));
            else v->st[q] = kRW;   // uncommitted again: the view's default protection waits for the next commit
        }
        ok = apply(*v, q0, q1) && ok;
    }
    return ok;
}

Alloc* make_alloc(void* p, size_t size, bool view, std::shared_ptr<Section> sec, uint64_t off, bool shared, bool ww, uint8_t init) {
    Alloc a;
    a.base = reinterpret_cast<uintptr_t>(p); a.size = size; a.view = view; a.sec = std::move(sec); a.sec_page0 = off / kPage; a.shared = shared; a.ww = ww;
    a.st.assign(size / kPage, init);
    if (ww) a.dirty.assign((size / kPage + 63) / 64, 0);
    return &(g_allocs[a.base] = std::move(a));
}

}  // namespace

LPVOID VirtualAlloc(LPVOID addr, SIZE_T size, DWORD type, DWORD protect) {
    if (!size) { SetLastError(ERROR_INVALID_PARAMETER); return nullptr; }
    std::lock_guard<std::mutex> lk(g_mu);
    if (type & MEM_RESERVE) {
        uintptr_t want = reinterpret_cast<uintptr_t>(addr);
        want &= ~uintptr_t(0xFFFF);   // reservations start on the 64 KiB granularity, as on Windows
        size = round_up(size + (reinterpret_cast<uintptr_t>(addr) - want));
        void* p = mmap(reinterpret_cast<void*>(want), size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | (want ? MAP_FIXED_NOREPLACE : 0), -1, 0);
        if (p == MAP_FAILED) { SetLastError(errno == EEXIST ? 487 /*ERROR_INVALID_ADDRESS*/ : ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
        if (want && p != reinterpret_cast<void*>(want)) { munmap(p, size); SetLastError(487); return nullptr; }
        Alloc* a = make_alloc(p, size, false, nullptr, 0, false, (type & MEM_WRITE_WATCH) != 0, kNoAccess);
        if (type & MEM_COMMIT) {
            std::fill(a->st.begin(), a->st.end(), static_cast<uint8_t>(kCommitted | class_of(protect)));
            if (!apply(*a, 0, a->pages())) { munmap(p, size); g_allocs.erase(a->base); return nullptr; }
        }
        return p;
    }
    if (type & MEM_COMMIT) {
        if (!addr) {   // a fresh committed allocation
            size = round_up(size);
            void* p = mmap(nullptr, size, mprot_of(class_of(protect), true), MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (p == MAP_FAILED) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
            make_alloc(p, size, false, nullptr, 0, false, false, static_cast<uint8_t>(kCommitted | class_of(protect)));
            return p;
        }
        const uintptr_t lo = reinterpret_cast<uintptr_t>(addr) & ~(kPage - 1);
        const uintptr_t hi = round_up(reinterpret_cast<uintptr_t>(addr) + size);
        Alloc* a = find(lo);
        if (!a || hi > a->base + a->size) { SetLastError(487); return nullptr; }
        const size_t p0 = (lo - a->base) / kPage, p1 = (hi - a->base) / kPage;
        if (a->view) return section_change(*a, p0, p1, true, class_of(protect)) ? addr : nullptr;
        for (size_t p = p0; p < p1; ++p) a->st[p] = static_cast<uint8_t>(kCommitted | class_of(protect));
        if (a->ww) for (size_t p = p0; p < p1; ++p) a->set_dirty(p, false);   // a committed page starts clean
        if (!apply(*a, p0, p1)) return nullptr;
        return addr;
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
}

BOOL VirtualFree(LPVOID addr, SIZE_T size, DWORD type) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (type & MEM_RELEASE) {
        auto it = g_allocs.find(reinterpret_cast<uintptr_t>(addr));
        if (size != 0 || it == g_allocs.end()) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
        if (it->second.sec) { auto& v = it->second.sec->views; v.erase(std::remove(v.begin(), v.end(), it->second.base), v.end()); }
        munmap(reinterpret_cast<void*>(it->second.base), it->second.size);
        g_allocs.erase(it);
        return TRUE;
    }
    if (type & MEM_DECOMMIT) {
        const uintptr_t lo = reinterpret_cast<uintptr_t>(addr) & ~(kPage - 1);
        const uintptr_t hi = round_up(reinterpret_cast<uintptr_t>(addr) + (size ? size : 0));
        Alloc* a = find(lo);
        if (!a) { SetLastError(487); return FALSE; }
        const uintptr_t end = size ? hi : a->base + a->size;
        if (end > a->base + a->size) { SetLastError(487); return FALSE; }
        const size_t p0 = (lo - a->base) / kPage, p1 = (end - a->base) / kPage;
        const size_t len = (p1 - p0) * kPage;
        if (a->view) {   // the section's pages go back to the system for every view of them (an alias sees them zeroed, as on Windows)
            if (!section_change(*a, p0, p1, false, kRW)) return FALSE;
            if (a->shared && a->sec->fd >= 0) fallocate(a->sec->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>((a->sec_page0 + p0) * kPage), static_cast<off_t>(len));
            else madvise(reinterpret_cast<void*>(lo), len, MADV_DONTNEED);
        } else {
            for (size_t p = p0; p < p1; ++p) { a->st[p] = kNoAccess; if (a->ww) a->set_dirty(p, false); }
            if (mmap(reinterpret_cast<void*>(lo), len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED) {
                set_last_error_errno(); return FALSE;
            }
        }
        return TRUE;
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

BOOL VirtualProtect(LPVOID addr, SIZE_T size, DWORD protect, DWORD* old) {
    const uintptr_t lo = reinterpret_cast<uintptr_t>(addr) & ~(kPage - 1);
    const uintptr_t hi = round_up(reinterpret_cast<uintptr_t>(addr) + size);
    std::lock_guard<std::mutex> lk(g_mu);
    Alloc* a = find(lo);
    if (!a || hi > a->base + a->size || hi <= lo) { SetLastError(487); return FALSE; }
    const size_t p0 = (lo - a->base) / kPage, p1 = (hi - a->base) / kPage;
    for (size_t p = p0; p < p1; ++p) if (!(a->st[p] & kCommitted)) { SetLastError(487); return FALSE; }   // only committed pages
    if (old) *old = protect_of(a->st[p0]);
    const uint8_t cls = class_of(protect);
    for (size_t p = p0; p < p1; ++p) a->st[p] = static_cast<uint8_t>(kCommitted | cls);
    return apply(*a, p0, p1) ? TRUE : FALSE;
}

static std::atomic<uint64_t> g_foreign_gen{1};
void nxrt::posix::vm_note_foreign_mapping() { g_foreign_gen.fetch_add(1, std::memory_order_release); }

SIZE_T VirtualQuery(LPCVOID addr, MEMORY_BASIC_INFORMATION* mbi, SIZE_T) {
    const uintptr_t a0 = reinterpret_cast<uintptr_t>(addr) & ~(kPage - 1);
    memset(mbi, 0, sizeof *mbi);
    mbi->BaseAddress = reinterpret_cast<PVOID>(a0);
    uintptr_t next_alloc = UINTPTR_MAX;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (Alloc* a = find(a0)) {
            const size_t p0 = (a0 - a->base) / kPage;
            const uint8_t s = a->st[p0];
            size_t p1 = p0 + 1;
            while (p1 < a->pages() && a->st[p1] == s) ++p1;
            mbi->AllocationBase = reinterpret_cast<PVOID>(a->base);
            mbi->RegionSize = (p1 - p0) * kPage;
            mbi->AllocationProtect = PAGE_READWRITE;
            mbi->Protect = (s & kCommitted) ? protect_of(s) : 0;
            mbi->State = (s & kCommitted) ? MEM_COMMIT : MEM_RESERVE;
            mbi->Type = a->view ? MEM_MAPPED : MEM_PRIVATE;
            return sizeof *mbi;
        }
        auto it = g_allocs.upper_bound(a0);
        if (it != g_allocs.end()) next_alloc = it->first;
    }
    // Outside every allocation: a gap, or a mapping of someone else (libraries, the driver, the C runtime). /proc/self/maps has thousands of
    // lines here (the write watch splits mappings page by page) and a guest memory scan asks for every region, so a snapshot is kept for a
    // short while and searched by address.
    static std::mutex snap_mu;
    static std::vector<std::pair<uintptr_t, uintptr_t>> snap;
    static std::chrono::steady_clock::time_point snap_at{};
    static uint64_t snap_gen = 0;
    uintptr_t free_end = next_alloc, foreign_lo = 0, foreign_hi = 0;
    bool foreign = false;
    {
        std::lock_guard<std::mutex> sl(snap_mu);
        // The snapshot may be a little old; one mincore() on the page says whether it is mapped right now (ENOMEM: not), which is all that
        // can go wrong. When the snapshot disagrees with it, the snapshot is rebuilt once.
        for (int attempt = 0; attempt < 2; ++attempt) {
            const auto now = std::chrono::steady_clock::now();
            const uint64_t gen = g_foreign_gen.load(std::memory_order_acquire);
            if (snap.empty() || gen != snap_gen || attempt == 1 || now - snap_at > std::chrono::milliseconds(500)) {
                snap.clear();
                snap_gen = gen;
                std::vector<std::pair<uintptr_t, uintptr_t>> all;
                if (FILE* f = fopen("/proc/self/maps", "r")) {
                    char line[512];
                    while (fgets(line, sizeof line, f)) {
                        unsigned long long lo, hi;
                        if (sscanf(line, "%llx-%llx", &lo, &hi) == 2) all.emplace_back(lo, hi);
                    }
                    fclose(f);
                }
                // Only mappings the registry does not manage belong in the snapshot: the registry is always asked first and is always
                // current, while a registry range kept here would outlive its free.
                std::lock_guard<std::mutex> lk(g_mu);
                for (const auto& m : all) {
                    auto it = g_allocs.upper_bound(m.first);
                    if (it != g_allocs.begin()) {
                        const Alloc& a = std::prev(it)->second;
                        if (m.first >= a.base && m.first < a.base + a.size) continue;
                    }
                    snap.push_back(m);
                }
                snap_at = std::chrono::steady_clock::now();
            }
            free_end = next_alloc; foreign = false;
            auto it = std::upper_bound(snap.begin(), snap.end(), a0, [](uintptr_t v, const std::pair<uintptr_t, uintptr_t>& m) { return v < m.first; });
            if (it != snap.begin() && a0 < std::prev(it)->second) {
                foreign = true; foreign_lo = std::prev(it)->first; foreign_hi = std::prev(it)->second;
            } else if (it != snap.end()) {
                free_end = std::min<uintptr_t>(free_end, it->first);
            }
            unsigned char vec;
            const bool mapped_now = mincore(reinterpret_cast<void*>(a0), kPage, &vec) == 0 || errno != ENOMEM;
            if (mapped_now == foreign) break;     // the snapshot and the kernel agree
        }
    }
    if (foreign) {   // someone else's mapping: committed, from the caller's point of view
        mbi->AllocationBase = reinterpret_cast<PVOID>(foreign_lo);
        mbi->RegionSize = std::min<uintptr_t>(foreign_hi, next_alloc) - a0;
        mbi->State = MEM_COMMIT; mbi->Protect = PAGE_READWRITE; mbi->AllocationProtect = PAGE_READWRITE; mbi->Type = MEM_PRIVATE;
        return sizeof *mbi;
    }
    if (free_end == UINTPTR_MAX) free_end = uintptr_t(1) << 47;
    mbi->RegionSize = free_end - a0;
    mbi->State = MEM_FREE; mbi->Protect = PAGE_NOACCESS;
    return sizeof *mbi;
}

LPVOID MapViewOfFileEx(HANDLE m, DWORD access, DWORD hi, DWORD lo, SIZE_T bytes, LPVOID base) {
    std::shared_ptr<Section> sec = mapping_section(m);
    if (!sec) { SetLastError(ERROR_INVALID_HANDLE); return nullptr; }
    const uint64_t off = (uint64_t(hi) << 32) | lo;
    if (off % kPage) { SetLastError(ERROR_INVALID_PARAMETER); return nullptr; }
    if (!bytes) bytes = sec->size - off;
    bytes = round_up(bytes);
    if (off + bytes > sec->size) { SetLastError(ERROR_INVALID_PARAMETER); return nullptr; }
    const bool cow = (access & FILE_MAP_COPY) != 0 && !(access & FILE_MAP_WRITE);   // FILE_MAP_ALL_ACCESS carries the COPY bit too
    const bool wr = (access & (FILE_MAP_WRITE | FILE_MAP_COPY)) != 0;
    std::lock_guard<std::mutex> lk(g_mu);
    // Mapped inaccessible; the section's commit state decides what each page may do (apply below).
    void* p = mmap(base, bytes, PROT_NONE, (cow ? MAP_PRIVATE : MAP_SHARED) | MAP_NORESERVE | (base ? MAP_FIXED_NOREPLACE : 0), sec->fd, static_cast<off_t>(off));
    if (p == MAP_FAILED || (base && p != base)) {
        const int e = errno;
        if (p != MAP_FAILED) munmap(p, bytes);
        SetLastError(e == EEXIST ? 487 : ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    Alloc* a = make_alloc(p, bytes, true, sec, off, !cow, false, static_cast<uint8_t>(wr ? kRW : kR));
    for (size_t q = 0; q < a->pages(); ++q) if (sec_test(*sec, a->sec_page0 + q)) a->st[q] |= kCommitted;
    sec->views.push_back(a->base);
    if (!apply(*a, 0, a->pages())) {
        sec->views.pop_back(); munmap(p, bytes); g_allocs.erase(a->base);
        return nullptr;
    }
    return p;
}
LPVOID MapViewOfFile(HANDLE m, DWORD a, DWORD hi, DWORD lo, SIZE_T n) { return MapViewOfFileEx(m, a, hi, lo, n, nullptr); }
BOOL UnmapViewOfFile(LPCVOID p) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_allocs.find(reinterpret_cast<uintptr_t>(p));
    if (it == g_allocs.end() || !it->second.view) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    auto& v = it->second.sec->views;
    v.erase(std::remove(v.begin(), v.end(), it->second.base), v.end());
    munmap(reinterpret_cast<void*>(it->second.base), it->second.size);
    g_allocs.erase(it);
    return TRUE;
}
BOOL FlushViewOfFile(LPCVOID p, SIZE_T n) { return msync(const_cast<void*>(p), n, MS_ASYNC) == 0; }

// ---- write watch ------------------------------------------------------------------------------------------------------------------

bool nxrt::posix::vm_write_watch_fault(uintptr_t fault, bool is_write) {
    if (!is_write) return false;
    std::lock_guard<std::mutex> lk(g_mu);
    Alloc* a = find(fault);
    if (!a || !a->ww) return false;
    const size_t p = (fault - a->base) / kPage;
    const uint8_t s = a->st[p];
    if (!(s & kCommitted) || !writable(s)) return false;     // a real fault
    if (!a->is_dirty(p)) {
        a->set_dirty(p, true);
        if (mprotect(reinterpret_cast<void*>(a->base + p * kPage), kPage, hw_prot(*a, p)) != 0) return false;
    }
    return true;   // dirty (now, or by another thread a moment ago): the write can run again
}

void nxrt::posix::vm_make_dirty(uintptr_t addr, size_t n) {
    const uintptr_t lo = addr & ~(kPage - 1);
    const uintptr_t hi = round_up(addr + n);
    std::lock_guard<std::mutex> lk(g_mu);
    for (uintptr_t cur = lo; cur < hi;) {
        Alloc* a = find(cur);
        if (!a) { cur += kPage; continue; }
        const uintptr_t end = std::min<uintptr_t>(hi, a->base + a->size);
        if (a->ww) {
            const size_t p0 = (cur - a->base) / kPage, p1 = (end - a->base) / kPage;
            bool any = false;
            for (size_t p = p0; p < p1; ++p) {
                const uint8_t s = a->st[p];
                if ((s & kCommitted) && writable(s) && !a->is_dirty(p)) { a->set_dirty(p, true); any = true; }
            }
            if (any) apply(*a, p0, p1);
        }
        cur = end;
    }
}

UINT GetWriteWatch(DWORD flags, PVOID base, SIZE_T size, PVOID* addrs, ULONG_PTR* count, DWORD* gran) {
    const uintptr_t lo = reinterpret_cast<uintptr_t>(base) & ~(kPage - 1);
    const uintptr_t hi = round_up(reinterpret_cast<uintptr_t>(base) + size);
    const size_t cap = count ? static_cast<size_t>(*count) : 0;
    size_t n = 0;
    if (gran) *gran = kPage;
    std::lock_guard<std::mutex> lk(g_mu);
    // The whole range must lie in write-watch allocations (adjacent ones are fine).
    for (uintptr_t cur = lo; cur < hi;) {
        Alloc* a = find(cur);
        if (!a || !a->ww) { SetLastError(ERROR_INVALID_PARAMETER); return 1; }
        cur = std::min<uintptr_t>(hi, a->base + a->size);
    }
    uintptr_t reset_end = hi;
    for (uintptr_t cur = lo; cur < hi && n < cap;) {
        Alloc* a = find(cur);
        const uintptr_t end = std::min<uintptr_t>(hi, a->base + a->size);
        for (size_t p = (cur - a->base) / kPage, pe = (end - a->base) / kPage; p < pe; ++p) {
            if (!a->is_dirty(p)) continue;
            if (n == cap) { reset_end = a->base + p * kPage; break; }
            addrs[n++] = reinterpret_cast<PVOID>(a->base + p * kPage);
            if (n == cap) reset_end = a->base + (p + 1) * kPage;
        }
        cur = end;
    }
    if (flags & WRITE_WATCH_FLAG_RESET) {
        for (uintptr_t cur = lo; cur < reset_end;) {
            Alloc* a = find(cur);
            const uintptr_t end = std::min<uintptr_t>(reset_end, a->base + a->size);
            const size_t p0 = (cur - a->base) / kPage, p1 = (end - a->base) / kPage;
            bool any = false;
            for (size_t p = p0; p < p1; ++p) if (a->is_dirty(p)) { a->set_dirty(p, false); any = true; }
            if (any) apply(*a, p0, p1);   // clean pages are read-only again
            cur = end;
        }
    }
    if (count) *count = n;
    return 0;
}

UINT ResetWriteWatch(LPVOID base, SIZE_T size) {
    ULONG_PTR cap = 0;
    // GetWriteWatch with a zero-sized buffer would reset nothing; reset directly.
    const uintptr_t lo = reinterpret_cast<uintptr_t>(base) & ~(kPage - 1);
    const uintptr_t hi = round_up(reinterpret_cast<uintptr_t>(base) + size);
    (void)cap;
    std::lock_guard<std::mutex> lk(g_mu);
    for (uintptr_t cur = lo; cur < hi;) {
        Alloc* a = find(cur);
        if (!a || !a->ww) { SetLastError(ERROR_INVALID_PARAMETER); return 1; }
        cur = std::min<uintptr_t>(hi, a->base + a->size);
    }
    for (uintptr_t cur = lo; cur < hi;) {
        Alloc* a = find(cur);
        const uintptr_t end = std::min<uintptr_t>(hi, a->base + a->size);
        const size_t p0 = (cur - a->base) / kPage, p1 = (end - a->base) / kPage;
        bool any = false;
        for (size_t p = p0; p < p1; ++p) if (a->is_dirty(p)) { a->set_dirty(p, false); any = true; }
        if (any) apply(*a, p0, p1);
        cur = end;
    }
    return 0;
}
