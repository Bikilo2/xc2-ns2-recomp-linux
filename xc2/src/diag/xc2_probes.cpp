// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "diag/xc2_probes.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "display/xc2_native_res.h"
#include "nxrt/config.h"
#include "nxrt/fiber.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/svc.h"

namespace {

// Model-spawn probe (XC2_MODEL_PROBE=1): log the engine's model creation and resource loading with their raw arguments, and
// for every argument that points into the guest's memory the first bytes as hex text. A model that never appears in the
// frame is either never created (this probe stays silent for it) or created and culled (it shows up here). Answers the
// "did the game even ask for it?" half of HANDOVER 19.9 before anything in the renderer is touched.
static void model_probe_dump(const char *what, int n, Ctx *c) {
    std::fprintf(stderr, "model probe %s #%d:", what, n);
    for (int i = 0; i < 4; ++i) {
        const uint64_t v = c->x[i];
        std::fprintf(stderr, " x%d=0x%llx", i, static_cast<unsigned long long>(v));
        if (v > 0x7000000000ull && v < 0x8000000000ull) {   // a guest pointer: show what it points at
            const uint8_t *p = reinterpret_cast<const uint8_t *>(v);
            char txt[33];
            for (int k = 0; k < 32; ++k) {
                const uint8_t ch = p[k];
                txt[k] = (ch >= 32 && ch < 127) ? static_cast<char>(ch) : '.';
            }
            txt[32] = 0;
            std::fprintf(stderr, " [%s]", txt);
        }
    }
    std::fprintf(stderr, "\n");
}

// Arms the probe: hits the site hooks for ml::Scn::createMdl and the launcher's resource loader, both of which are already
// in build\sites-main.txt (so no re-lift is needed), and prints a running count every second so the log shows WHEN a scene
// created its models.
static void arm_model_probe(uint64_t main_base) {
    static std::atomic<int> n_mdl{0}, n_res{0}, n_alloc{0};
    nxrt::hook_add_entry(main_base + 0x7409ac, [](Ctx *c, uint64_t, void *) -> int {   // ml::Scn::createMdl
        const int n = n_mdl.fetch_add(1) + 1;
        if (n <= 120) model_probe_dump("createMdl", n, c);
        return 0;
    });
    nxrt::hook_add_entry(main_base + 0x1254, [](Ctx *c, uint64_t, void *) -> int {     // apps::FrameworkLauncher::mlthFnLoadResource
        const int n = n_res.fetch_add(1) + 1;
        if (n <= 120) model_probe_dump("loadResource", n, c);
        return 0;
    });
    std::fprintf(stderr, "model probe armed (createMdl 0x7409ac, loadResource 0x1254)\n");
    std::thread([&] {
        for (int t = 1; t <= 600; ++t) {
            Sleep(1000);
            std::fprintf(stderr, "model probe t=%ds: createMdl=%d loadResource=%d\n", t, n_mdl.load(), n_res.load());
        }
    }).detach();
}

// ---- delta scan (diagnostic, HANDOVER 57) -----------------------------------------------------------------------------------
// [xc2] delta_scan_at = N (seconds, 0 = off): N seconds after boot, scan the main module's data and bss for floats that look like a frame
// delta (1/60 or 1/30) and log them. Run once at 60 fps and once at 30: an address that holds 0.0167 in one and 0.0333 in the other is a
// per-frame delta the game updates itself - the candidate for the animation clock that still runs at 30 Hz steps at 60 fps.
static void arm_delta_scan(uint64_t main_base) {
    const int64_t at = nxrt::config_get_int("xc2", "delta_scan_at", 0);
    if (at <= 0) return;
    std::thread([main_base, at] {
        std::this_thread::sleep_for(std::chrono::seconds(at));
        const uint64_t data_beg = main_base + 0x1171000, data_end = data_beg + 0x578e8;
        const uint64_t bss_beg = data_end, bss_end = bss_beg + 0x29af8750ull;
        int hits = 0;
        const uint64_t kStep = 0x10000;   // bss pages are committed on use: check every 64 KiB before reading it
        for (uint64_t base = data_beg; base < bss_end && hits < 120; base += kStep) {
            const uint64_t len = (std::min)(kStep, bss_end - base);
            if (!nxrt::mem::is_mapped(base, len)) continue;
            const uint8_t* q = reinterpret_cast<const uint8_t*>(base);
            for (uint64_t i = 0; i + 4 <= len; i += 4) {
                float f;
                std::memcpy(&f, q + i, 4);
                if (!(f > 0.0149f && f < 0.0182f) && !(f > 0.0320f && f < 0.0352f)) continue;
                NXLOG_I("xc2", "delta scan: %s 0x%llx = %.6f", base + i < data_end ? "data" : "bss",
                        static_cast<unsigned long long>(base + i), static_cast<double>(f));
                if (++hits >= 120) break;
            }
        }
        NXLOG_I("xc2", "delta scan done: %d hits", hits);
    }).detach();
}

// ---- period getter probe (diagnostic, HANDOVER 57) ---------------------------------------------------------------------------
// [xc2] period_probe = 1: log who calls the vsync period virtual (main+0x73a8f4) and how often. The callers are the frame-time getter
// (the step) and, through it, everything that consumes the frame delta; the return address names the lifted function to read.
static void arm_period_probe(uint64_t main_base) {
    if (!nxrt::config_get_bool("xc2", "period_probe", false)) return;
    static std::atomic<uint64_t> n{0};
    static std::atomic<uint64_t> seen[64];
    static std::atomic<int> nseen{0};
    nxrt::hook_add_entry(main_base + 0x73a8f4, [](Ctx *c, uint64_t, void *) -> int {
        const uint64_t k = n.fetch_add(1, std::memory_order_relaxed) + 1;
        const uint64_t lr = c->x[30];
        bool known = false;
        for (int i = 0; i < nseen.load(std::memory_order_relaxed); ++i) if (seen[i].load(std::memory_order_relaxed) == lr) { known = true; break; }
        if (!known) {
            const int i = nseen.fetch_add(1, std::memory_order_relaxed);
            if (i < 64) {
                seen[i].store(lr, std::memory_order_relaxed);
                NXLOG_I("xc2", "period getter: new caller lr=0x%llx (call #%llu)", static_cast<unsigned long long>(lr), static_cast<unsigned long long>(k));
            }
        }
        return 0;   // let the lifted function run: this only observes
    });
    std::thread([] {
        uint64_t last = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            const uint64_t c = n.load();
            NXLOG_I("xc2", "period getter: %.1f calls/s, %d distinct callers", static_cast<double>(c - last) / 2.0, nseen.load());
            last = c;
        }
    }).detach();
}

// ---- graphics object scan (diagnostic, HANDOVER 57) ---------------------------------------------------------------------------
// [xc2] obj_scan_at = N (seconds, 0 = off): N seconds after boot, follow [main+0x11c5888] (the object whose vtable slot +0x208 is the vsync
// period virtual) and log the floats that are exactly 1.0 in its first 0x4000 bytes - NS1's "graphics step" is a pair of 1.0 floats
// (+0x1c84 x +0x1c88) in that object, and its product is what still runs per frame at 30 Hz steps.
static void arm_obj_scan(uint64_t main_base) {
    const int64_t at = nxrt::config_get_int("xc2", "obj_scan_at", 0);
    if (at <= 0) return;
    std::thread([main_base, at] {
        std::this_thread::sleep_for(std::chrono::seconds(at));
        const uint64_t slot = main_base + 0x11c5000 + 888;
        uint64_t obj = 0;
        std::memcpy(&obj, reinterpret_cast<const void*>(slot), 8);
        NXLOG_I("xc2", "obj scan: [0x%llx] = 0x%llx", static_cast<unsigned long long>(slot), static_cast<unsigned long long>(obj));
        if (!obj || !nxrt::mem::is_mapped(obj, 0x4000)) return;
        const uint8_t* q = reinterpret_cast<const uint8_t*>(obj);
        for (uint32_t off = 0; off + 8 <= 0x4000; off += 4) {
            float a, b;
            std::memcpy(&a, q + off, 4);
            std::memcpy(&b, q + off + 4, 4);
            if (a == 1.0f && b == 1.0f)
                NXLOG_I("xc2", "obj scan: two 1.0 floats at +0x%x and +0x%x", off, off + 4);
        }
        NXLOG_I("xc2", "obj scan done");
    }).detach();
}

// ---- NS1 3.0.0 guest probes (diagnostic, HANDOVER 86) ------------------------------------------------------------------------
// The 2026 NS1 3.0.0 exefs (lift-ns1, HANDOVER 85) dies in DevFileThread once the menu resources have been read:
//   f_71006b3358 -> (indirect, vtable slot 2 of [x19+48]) f_710032d4bc -> f_71006e9f44 -> f_71006e927c -> svcBreak,
// and the guest log shows mlStackTrace 1..12 right before the break. Measured here: f_71006e927c(out, size, align, flag, name,
// line) is the region allocator every mtl::MemManager allocation goes through (f_71006e8f18 = create calls it with the region's
// size and name, f_71006e9f44 = allocate calls it with the request), so the 12-frame trace is printed by the allocator when the
// request does not fit: the last line this hook writes before svcBreak is the request that failed. The addresses are NS1-only: on
// the NS2 build no lifted function carries a site at those offsets, so the hooks never fire. Needs build\sites-main-ns1.txt and a
// lift that passed --sites (see HANDOVER 86).
static void ns1_read_str(uint64_t p, char* out, size_t cap) {
    out[0] = 0;
    if (!p || !nxrt::mem::is_mapped(p, 1)) return;
    const char* s = reinterpret_cast<const char*>(p);
    size_t i = 0;
    for (; i + 1 < cap; ++i) {
        const char ch = s[i];
        if (!ch) break;
        out[i] = (ch >= 0x20 && ch < 0x7f) ? ch : '.';
    }
    out[i] = 0;
}

struct Ns1Site {
    const char* tag;
    uint64_t off;
    int cap = 6;
    std::atomic<int> seen{0};
};


// ---- write watch on the dynamic-resolution record (HANDOVER 172, 189) --------------------------------------------------
// The live 3D size is a pair of int32 at [*(this+8)+0x5E0] + 24/+28. The read-point pin (XC2_RENDER_SIZE_PIN) writes that
// pair back just before the frame reads it, so the game's own switch bookkeeping never ran with the new value and the scene
// came out black (HANDOVER 189). This watches the store instead: the page holding the record is made read-only, the first
// write faults, the handler logs the store's host instruction pointer and single-steps the store, and - when a pin is
// configured - clamps what landed in the record. The game's handlers then run with the value the experiment asked for,
// which is exactly the case 189 could not test.
namespace rswatch {

struct Entry {
    uint64_t rip = 0;            // the host instruction that stored (x2_boot.exe + offset; the map file names it)
    uint64_t addr = 0;           // the address the store targeted
    uint32_t before[2] = {0, 0};
    uint32_t after[2] = {0, 0};
};

struct State {
    std::atomic<uint64_t> record{0};    // p: the struct that holds +24/+28
    uint64_t page[2] = {0, 0};
    int pages = 0;
    std::atomic<bool> armed{false};
    std::atomic<uint32_t> arms{0};
    std::atomic<uint32_t> other{0};     // faults on the page that were not the record
    bool pin = false;
    bool pin_checked = false;
    uint32_t pin_w = 0, pin_h = 0;
    std::atomic<uint32_t> head{0};
    Entry ring[32]{};
    bool started = false;
};

State& state() { static State s; return s; }

thread_local bool stepping = false;
thread_local Entry pending{};

bool watched(const State& st, uint64_t addr) {
    for (int i = 0; i < st.pages; ++i)
        if (addr >= st.page[i] && addr < st.page[i] + 0x1000) return true;
    return false;
}

void set_protect(const State& st, DWORD prot) {
    for (int i = 0; i < st.pages; ++i) {
        DWORD old = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(st.page[i]), 0x1000, prot, &old)) {
            MEMORY_BASIC_INFORMATION mbi{};
            VirtualQuery(reinterpret_cast<void*>(st.page[i]), &mbi, sizeof mbi);
            NXLOG_W("rsize", "protect %llx -> %lx failed (state %lx protect %lx, error %lu)",
                    static_cast<unsigned long long>(st.page[i]), prot, mbi.State, mbi.Protect, GetLastError());
        }
    }
}

void push(const Entry& e) {
    State& st = state();
    const uint32_t i = st.head.fetch_add(1) % 32;
    st.ring[i] = e;
}

LONG CALLBACK veh(EXCEPTION_POINTERS* ep) {
    State& st = state();
    if (!st.started) return EXCEPTION_CONTINUE_SEARCH;
    EXCEPTION_RECORD* er = ep->ExceptionRecord;
    if (er->ExceptionCode == EXCEPTION_SINGLE_STEP) {
        if (!stepping) return EXCEPTION_CONTINUE_SEARCH;
        stepping = false;
        ep->ContextRecord->ContextFlags |= CONTEXT_CONTROL;
        ep->ContextRecord->EFlags &= ~0x100u;
        const uint64_t p = st.record.load();
        const void* q = reinterpret_cast<const void*>(p + 24);
        std::memcpy(pending.after, q, 8);
        if (st.pin && pending.after[0] <= 1920 && pending.after[1] <= 1080 &&
            (pending.after[0] < st.pin_w || pending.after[1] < st.pin_h)) {
            const uint32_t clamped[2] = {st.pin_w, st.pin_h};
            std::memcpy(reinterpret_cast<void*>(p + 24), clamped, 8);
            pending.after[0] = st.pin_w;
            pending.after[1] = st.pin_h;
        }
        push(pending);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->NumberParameters < 2 || er->ExceptionInformation[0] != 1)
        return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t addr = er->ExceptionInformation[1];
    if (!watched(st, addr)) return EXCEPTION_CONTINUE_SEARCH;
    st.armed.store(false);
    set_protect(st, PAGE_READWRITE);
    const uint64_t p = st.record.load();
    if (addr >= p + 24 && addr < p + 32) {
        pending = Entry{};
        pending.rip = reinterpret_cast<uint64_t>(er->ExceptionAddress);
        pending.addr = addr;
        std::memcpy(pending.before, reinterpret_cast<const void*>(p + 24), 8);
        stepping = true;
        ep->ContextRecord->ContextFlags |= CONTEXT_CONTROL;
        ep->ContextRecord->EFlags |= 0x100u;    // trap flag: the store completes, then SINGLE_STEP fires
    } else {
        st.other.fetch_add(1);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Called from the frame hook once per frame: arm the page again after the previous frame's fault, and print what the last
// writes did. Logging here (not in the handler) keeps the vectored handler out of the logger's locks.
void frame(uint64_t p) {
    State& st = state();
    if (!st.started) {
        st.started = true;
        st.record.store(p);
        for (int i = 0; i < 2; ++i) {
            const uint64_t pg = (p + 24 + i * 4) & ~0xFFFULL;
            if (st.pages == 0 || st.page[st.pages - 1] != pg) {
                if (st.pages < 2) st.page[st.pages++] = pg;
            }
        }
        if (const char* s = std::getenv("XC2_RENDER_SIZE_WRITE_PIN")) {
            unsigned a = 0, b = 0;
            if (std::sscanf(s, "%ux%u", &a, &b) == 2 && a && b) { st.pin = true; st.pin_w = a; st.pin_h = b; }
        }
        AddVectoredExceptionHandler(1, veh);
        NXLOG_I("rsize", "write watch: record %llx, %d page(s), pin %s",
                static_cast<unsigned long long>(p), st.pages,
                st.pin ? "on" : "off");
    }
    static uint32_t printed = 0;
    const uint32_t head = st.head.load();
    while (printed != head) {
        const Entry& e = st.ring[printed % 32];
        ++printed;
        NXLOG_I("rsize", "write %llx at %llx+%llx: %u x %u -> %u x %u%s", static_cast<unsigned long long>(e.addr),
                static_cast<unsigned long long>(reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr))),
                static_cast<unsigned long long>(e.rip), e.before[0], e.before[1], e.after[0], e.after[1],
                st.pin ? " (clamped)" : "");
    }
    // Re-arm every frame, not only after our own fault: something else in the runtime protects heap pages as it needs
    // them (the GPU back end before a texture upload, memory.cpp's page bookkeeping), and a single VirtualProtect there
    // silently undoes ours. Asking on every frame tells us which it is.
    if (st.arms.load() < 20000) {
        MEMORY_BASIC_INFORMATION mbi{};
        VirtualQuery(reinterpret_cast<void*>(st.page[0]), &mbi, sizeof mbi);
        if (!st.armed.load() || mbi.Protect != PAGE_READONLY) {
            if (st.armed.load() && st.other.load() == 0 && !st.pin_checked) {
                st.pin_checked = true;
                NXLOG_I("rsize", "page %llx was %lx, not read-only: something else re-protected it",
                        static_cast<unsigned long long>(st.page[0]), mbi.Protect);
            }
            st.arms.fetch_add(1);
            set_protect(st, PAGE_READONLY);
            st.armed.store(true);
        }
        if (st.arms.load() == 1) {
            MEMORY_BASIC_INFORMATION mbi{};
            VirtualQuery(reinterpret_cast<void*>(st.page[0]), &mbi, sizeof mbi);
            NXLOG_I("rsize", "armed page %llx: state %lx protect %lx", static_cast<unsigned long long>(st.page[0]), mbi.State,
                    mbi.Protect);
            if (std::getenv("XC2_RENDER_SIZE_WATCH_SELFTEST")) {   // does a write we make fault at all?
                const uint64_t q = st.record.load() + 24;
                uint32_t v[2] = {0, 0};
                std::memcpy(v, reinterpret_cast<const void*>(q), 8);
                NXLOG_I("rsize", "selftest: writing %u x %u to %llx", v[0], v[1], static_cast<unsigned long long>(q));
                std::memcpy(reinterpret_cast<void*>(q), v, 8);
                NXLOG_I("rsize", "selftest: write returned");
            }
        }
    }
}


}  // namespace rswatch

static void arm_ns1_probe(uint64_t main_base) {
    // XC2_NS1_PROBE turns on the logging sites; the two memory overrides below have their own switches and run without it.
    static const bool probe = std::getenv("XC2_NS1_PROBE") != nullptr;
    static Ns1Site s_log{"log+stacktrace", 0x6e9f44};
    static Ns1Site s_stack{"mlStackTrace", 0x6e927c};
    static Ns1Site s_virt{"failing-virtual", 0x32d4bc};
    static Ns1Site s_disp{"dispatcher", 0x6b3358};
    static Ns1Site s_caller{"caller", 0x6b1608};
    static Ns1Site s_file{"file-call", 0x6bc000};
    static Ns1Site s_create{"memmgr-create", 0x6e8f18};
    for (Ns1Site* s : {&s_log, &s_stack, &s_virt, &s_disp, &s_caller, &s_file}) {
        if (!probe) break;
        // 0x6e927c is the allocator every region goes through: log every call, so the last line before svcBreak is the request
        // that did not fit. The rest are context only.
        s->cap = (s == &s_stack || s == &s_log) ? 200000 : 6;
        nxrt::hook_add_entry(main_base + s->off, [](Ctx* c, uint64_t addr, void* user) -> int {
            Ns1Site* st = static_cast<Ns1Site*>(user);
            if (st->seen.fetch_add(1) >= st->cap) return 0;
            char s1[96] = {}, s2[96] = {}, s4[96] = {};
            ns1_read_str(c->x[1], s1, sizeof s1);
            ns1_read_str(c->x[2], s2, sizeof s2);
            ns1_read_str(c->x[4], s4, sizeof s4);
            // x0 points at the u32 the allocator reads and writes: its value on entry is the ALLOC_HANDLE (which region),
            // the value on return is the block. Logging it names the region the request went to.
            uint32_t handle = 0;
            if (nxrt::mem::is_mapped(c->x[0], 4)) std::memcpy(&handle, reinterpret_cast<const void*>(c->x[0]), 4);
            // Resolve handle -> the manager object the way the allocator does (handle table at [0x7100b8d328] + 8192/+8208),
            // then dump that object for big requests: its size/used fields are what the failure is about.
            uint64_t region = 0;
            const uint64_t tabp = 0x7100b8d328ull;
            if (nxrt::mem::is_mapped(tabp, 8)) {
                uint64_t base = 0;
                std::memcpy(&base, reinterpret_cast<const void*>(tabp), 8);
                if (base && nxrt::mem::is_mapped(base + 8192, 32)) {
                    uint32_t cnt = 0, mask = 0;
                    std::memcpy(&cnt, reinterpret_cast<const void*>(base + 8192), 4);
                    std::memcpy(&mask, reinterpret_cast<const void*>(base + 8208), 4);
                    if (cnt) {
                        const uint32_t key = handle & mask;
                        const uint64_t ent = base + static_cast<uint64_t>(key % cnt) * 16;
                        uint32_t k = 0;
                        std::memcpy(&k, reinterpret_cast<const void*>(ent + 8), 4);
                        if (k == key) std::memcpy(&region, reinterpret_cast<const void*>(ent), 8);
                    }
                }
            }
            static const uint64_t dump_min = [] {
                const char* v = std::getenv("XC2_NS1_DUMP_MIN");
                return v ? static_cast<uint64_t>(std::strtoull(v, nullptr, 0)) : 0x100000ull;
            }();
            if (region && c->x[1] >= dump_min && nxrt::mem::is_mapped(region, 0x100)) {
                const uint64_t* q = reinterpret_cast<const uint64_t*>(region);
                NXLOG_I("ns1", "  region %llx: +0=%llx +8=%llx +10=%llx +18=%llx +20=%llx +28=%llx +30=%llx +38=%llx +40=%llx +48=%llx +50=%llx +58=%llx +60=%llx +68=%llx +70=%llx +78=%llx +a8=%llx +b0=%llx",
                        static_cast<unsigned long long>(region), static_cast<unsigned long long>(q[0]), static_cast<unsigned long long>(q[1]),
                        static_cast<unsigned long long>(q[2]), static_cast<unsigned long long>(q[3]), static_cast<unsigned long long>(q[4]),
                        static_cast<unsigned long long>(q[5]), static_cast<unsigned long long>(q[6]), static_cast<unsigned long long>(q[7]),
                        static_cast<unsigned long long>(q[8]), static_cast<unsigned long long>(q[9]), static_cast<unsigned long long>(q[10]),
                        static_cast<unsigned long long>(q[11]), static_cast<unsigned long long>(q[12]), static_cast<unsigned long long>(q[13]),
                        static_cast<unsigned long long>(q[14]), static_cast<unsigned long long>(q[15]), static_cast<unsigned long long>(q[21]),
                        static_cast<unsigned long long>(q[22]));
            }
            NXLOG_I("ns1", "%s f_%llx: h=%u x0=%llx x1=%llx[%s] x2=%llx[%s] x3=%llx x4=%llx[%s] x5=%llx lr=%llx", st->tag,
                    static_cast<unsigned long long>(addr & 0xffffffffffULL), handle, static_cast<unsigned long long>(c->x[0]),
                    static_cast<unsigned long long>(c->x[1]), s1, static_cast<unsigned long long>(c->x[2]), s2,
                    static_cast<unsigned long long>(c->x[3]), static_cast<unsigned long long>(c->x[4]), s4,
                    static_cast<unsigned long long>(c->x[5]), static_cast<unsigned long long>(c->x[30]));
            return 0;   // observe only
        }, s);
    }
    // XC2_NS1_BUMP=Name=bytes[,Name=bytes]: raise a compiled-in mtl::MemManager region budget at create time. The NS1 3.0.0
    // build sizes GfFontRsc at 20 MiB (main+0x32d808, mov w1,#0x1400000) and pkg7's fonts need more than that: one 19.3 MB
    // allocation leaves ~1.4 MB, and the next 2.64 MB request is what aborts (HANDOVER 86). x1 is the size, x2 the name.
    struct Bump { std::string name; uint64_t bytes; };
    static std::vector<Bump> bumps;
    if (const char* spec = std::getenv("XC2_NS1_BUMP")) {
        const char* p = spec;
        while (*p) {
            const char* eq = std::strchr(p, '=');
            if (!eq) break;
            const char* end = std::strchr(eq + 1, ',');
            const std::string name(p, static_cast<size_t>(eq - p));
            const uint64_t bytes = std::strtoull(eq + 1, nullptr, 0);
            if (!name.empty() && bytes) bumps.push_back({name, bytes});
            if (!end) break;
            p = end + 1;
        }
    }
    // XC2_NS1_SCALE=<n>: multiply every region budget by n (diagnostic). The compiled budgets fit the NS1 asset set; pkg7's
    // menu/font data needs several times the space (HANDOVER 86). Nested regions scale with their parent, so this stays
    // self-consistent; the root arena has to be raised with XC2_NS1_ROOT_ARENA.
    static const uint64_t scale = [] {
        const char* v = std::getenv("XC2_NS1_SCALE");
        const uint64_t n = v ? std::strtoull(v, nullptr, 0) : 0;
        return n ? n : 1ull;
    }();
    s_create.cap = 200;
    nxrt::hook_add_entry(main_base + s_create.off, [](Ctx* c, uint64_t, void*) -> int {
        char nm[64];
        ns1_read_str(c->x[2], nm, sizeof nm);
        if (probe && s_create.seen.fetch_add(1) < s_create.cap)
            NXLOG_I("ns1", "memmgr-create %s: size 0x%llx = %llu KB", nm, static_cast<unsigned long long>(c->x[1]),
                    static_cast<unsigned long long>(c->x[1] >> 10));
        if (scale > 1 && c->x[1] > 0 && c->x[1] < 0x40000000ull) c->x[1] *= scale;
        for (const Bump& b : bumps) {
            if (b.name != nm) continue;
            NXLOG_W("ns1", "memmgr-create %s: budget 0x%llx -> 0x%llx (XC2_NS1_BUMP)", nm,
                    static_cast<unsigned long long>(c->x[1]), static_cast<unsigned long long>(b.bytes));
            c->x[1] = b.bytes;
            break;
        }
        return 0;   // let the lifted create run with the (possibly raised) size
    }, nullptr);
    // XC2_NS1_ROOT_ARENA=<bytes>: raise the root arena at MemManager::initialize(setup const*). The struct carries three
    // (address, size) pairs plus a u32; the 3.0.0 NS1 build asks for 0x8c400000 = 2244 MiB (main+0x6421b4) and every region is
    // carved out of it, so the compiled budgets only fit the NS1 asset set (HANDOVER 86). x0 = &struct, the root size is at +16.
    // The struct carries three arenas: +16 = 2244 MiB (MLSYSHANDLE), +32 = 216 MiB, +48 = 512 MiB (the GLIB* arena). Regions
    // are carved out of them, so both have to grow together with XC2_NS1_SCALE.
    static const uint64_t arena_scale = [] {
        const char* v = std::getenv("XC2_NS1_ARENA_SCALE");
        const uint64_t n = v ? std::strtoull(v, nullptr, 0) : 0;
        return n ? n : 1ull;
    }();
    static const uint64_t root_arena = [] {
        const char* v = std::getenv("XC2_NS1_ROOT_ARENA");
        return v ? static_cast<uint64_t>(std::strtoull(v, nullptr, 0)) : 0ull;
    }();
    if (arena_scale > 1 || root_arena) {
        nxrt::hook_add_entry(main_base + 0x6e3f34, [](Ctx* c, uint64_t, void*) -> int {
            if (!nxrt::mem::is_mapped(c->x[0], 64)) return 0;
            for (uint64_t off : {16ull, 32ull, 48ull}) {
                uint64_t old = 0;
                std::memcpy(&old, reinterpret_cast<const void*>(c->x[0] + off), 8);
                if (!old) continue;
                uint64_t want = old * arena_scale;
                if (off == 16 && root_arena) want = root_arena;
                std::memcpy(reinterpret_cast<void*>(c->x[0] + off), &want, 8);
                NXLOG_W("ns1", "MemManager::initialize: arena at +0x%llx 0x%llx -> 0x%llx", static_cast<unsigned long long>(off),
                        static_cast<unsigned long long>(old), static_cast<unsigned long long>(want));
            }
            return 0;   // let initialize run with the raised sizes
        }, nullptr);
    }
    // XC2_NS1_NPAD_PROBE=1: what the guest is handed by nn::hid::detail::GetNpadStates (sdk+0x203a4c). An entry hook has no return
    // hook, so it dumps the PREVIOUS call's out buffer; the game calls this every frame, so that is last frame's state. This is the
    // last link of the input chain: shared memory -> SDK -> guest (HANDOVER 86.16).
    if (std::getenv("XC2_NS1_NPAD_PROBE")) {
        // The game's own call: nn::hid::GetNpadState(out, &id) at sdk+0x21406c, ret at sdk+0x2140a4. arg0 is the caller's buffer,
        // so this shows exactly what the guest is handed (HANDOVER 86.17).
        static uint64_t pub_out = 0, pub_lr = 0;
        static uint32_t pub_id = 0, pub_calls = 0, pub_shown = 0;
        nxrt::hook_add_entry(0x750021406cull, [](Ctx* c, uint64_t, void*) -> int {
            pub_out = c->x[0];
            pub_lr = c->x[30];
            pub_id = nxrt::mem::is_mapped(c->x[1], 4) ? *reinterpret_cast<const uint32_t*>(c->x[1]) : 0;
            ++pub_calls;
            return 0;
        }, nullptr);
        nxrt::hook_add_mid(0x75002140a4ull, [](Ctx*, uint64_t, void*) -> int {
            if (!pub_out || !nxrt::mem::is_mapped(pub_out, 40) || pub_shown >= 60) return 0;
            const uint64_t buttons = *reinterpret_cast<const uint64_t*>(pub_out + 8);
            int32_t lx = 0, ly = 0;
            std::memcpy(&lx, reinterpret_cast<const void*>(pub_out + 16), 4);
            std::memcpy(&ly, reinterpret_cast<const void*>(pub_out + 20), 4);
            if (!buttons && !lx && !ly) return 0;
            ++pub_shown;
            NXLOG_I("ns1", "npad pub: buttons=%llx lx=%d ly=%d id=%u calls=%u lr=%llx", static_cast<unsigned long long>(buttons), lx, ly,
                    pub_id, pub_calls, static_cast<unsigned long long>(pub_lr));
            return 0;
        }, nullptr);
        // At the function's ret the out buffer holds the result; [sp+8] is where the prologue saved it.
        nxrt::hook_add_mid(0x7500203cb0ull, [](Ctx* c, uint64_t, void*) -> int {
            static uint32_t shown = 0;
            const uint64_t sp = c->x[31];
            if (!nxrt::mem::is_mapped(sp + 8, 8) || shown >= 80) return 0;
            uint64_t out = 0;
            std::memcpy(&out, reinterpret_cast<const void*>(sp + 8), 8);
            if (!out || !nxrt::mem::is_mapped(out, 40)) return 0;
            const uint64_t sampling = *reinterpret_cast<const uint64_t*>(out);
            const uint64_t buttons = *reinterpret_cast<const uint64_t*>(out + 8);
            int32_t lx = 0, ly = 0;
            std::memcpy(&lx, reinterpret_cast<const void*>(out + 16), 4);
            std::memcpy(&ly, reinterpret_cast<const void*>(out + 20), 4);
            uint32_t attr = 0;
            std::memcpy(&attr, reinterpret_cast<const void*>(out + 32), 4);
            if (!buttons && !lx && !ly) return 0;
            ++shown;
            NXLOG_I("ns1", "npad ret: buttons=%llx sampling=%llu lx=%d ly=%d attr=%x", static_cast<unsigned long long>(buttons),
                    static_cast<unsigned long long>(sampling), lx, ly, attr);
            return 0;
        }, nullptr);
        nxrt::hook_add_entry(0x7500203a4cull, [](Ctx* c, uint64_t, void*) -> int {
            static uint64_t last_out = 0;
            static uint32_t shown = 0, calls = 0;
            ++calls;
            if (last_out && nxrt::mem::is_mapped(last_out, 40) && shown < 60) {
                const uint64_t sampling = *reinterpret_cast<const uint64_t*>(last_out);
                const uint64_t buttons = *reinterpret_cast<const uint64_t*>(last_out + 8);
                int32_t lx = 0, ly = 0;
                std::memcpy(&lx, reinterpret_cast<const void*>(last_out + 16), 4);
                std::memcpy(&ly, reinterpret_cast<const void*>(last_out + 20), 4);
                uint32_t attr = 0;
                std::memcpy(&attr, reinterpret_cast<const void*>(last_out + 32), 4);
                uint32_t id = 0;
                if (nxrt::mem::is_mapped(c->x[3], 4)) std::memcpy(&id, reinterpret_cast<const void*>(c->x[3]), 4);
                if (buttons || lx || ly) {
                    ++shown;
                    NXLOG_I("ns1", "npad out: buttons=%llx sampling=%llu lx=%d ly=%d attr=%x (id %u, count %u, call %u)",
                            static_cast<unsigned long long>(buttons), static_cast<unsigned long long>(sampling), lx, ly, attr, id,
                            static_cast<unsigned>(c->x[2] & 0xffffffffu), calls);
                }
            }
            last_out = c->x[1];
            return 0;
        }, nullptr);
    }
    // XC2_RENDER_SIZE_PROBE=1: where the dynamic resolution actually lives. f_7100844120 (main+0x844120) reads four int32 at
    // [*(this+8) + 0x5E0] + 24..39, converts them to float and hands them to main+0x8442E0, which multiplies them by 1.0 or
    // 0.5 to size the twenty render targets. Those four are the live 3D size - not the lib_nx.ini settings object, which was
    // searched and came up empty (HANDOVER 95.16). Logging them (and, once they match the ladder, writing 1280x720 back) is
    // the host-side equivalent of what the NS1 quality mods do with one branch instruction.
    // Registered for the lock as well as the probe: [upscale] lock_render_size is what the launcher writes, and the hook
    // is the only place the pin can run. With the lock alone the hook stays quiet (no per-frame logging).
    static const bool rs_probe = std::getenv("XC2_RENDER_SIZE_PROBE") != nullptr;   // static: the hook is a plain fn pointer
    static const bool rs_watch = std::getenv("XC2_RENDER_SIZE_WATCH") != nullptr ||
                                 std::getenv("XC2_RENDER_SIZE_WRITE_PIN") != nullptr;
    const bool rs_lock = xc2::display::lock_render_size();
    if (rs_probe || rs_lock || rs_watch) {
        static int shown = 0;
        static uint32_t last0 = 0xFFFFFFFFu, last1 = 0xFFFFFFFFu;
        nxrt::hook_add_entry(main_base + 0x844120, [](Ctx* c, uint64_t, void*) -> int {
            const uint64_t self = c->x[0];
            if (!nxrt::mem::is_mapped(self + 8, 8)) return 0;
            uint64_t obj = 0;
            std::memcpy(&obj, reinterpret_cast<const void*>(self + 8), 8);
            if (!obj || !nxrt::mem::is_mapped(obj + 0x5E0, 8)) return 0;
            uint64_t p = 0;
            std::memcpy(&p, reinterpret_cast<const void*>(obj + 0x5E0), 8);
            if (!p || !nxrt::mem::is_mapped(p + 24, 16)) return 0;
            uint32_t v[4] = {};
            std::memcpy(v, reinterpret_cast<const void*>(p + 24), 16);
            // XC2_RENDER_SIZE_PIN=1280x720: pin the 3D render size instead of only logging it. The ladder only ever goes
            // down from 1280x720 (the console saves time, a desktop does not need to), and this record is what the twenty
            // render targets below are sized from. Pin only while the game is inside the 3D range: the first calls carry
            // the 4K output size, which must not be touched.
            static uint32_t pin_w = 0, pin_h = 0;
            static bool pin_read = false;
            if (!pin_read) {
                pin_read = true;
                if (const char* s = std::getenv("XC2_RENDER_SIZE_PIN")) {
                    unsigned a = 0, b = 0;
                    if (std::sscanf(s, "%ux%u", &a, &b) == 2 && a && b) { pin_w = a; pin_h = b; }
                }
                // The launcher's Picture page writes this: lock the ladder at its top rung (the game's fixed 1280x720).
                if (!pin_w && xc2::display::lock_render_size()) { pin_w = 1280; pin_h = 720; }
            }
            if (pin_w && v[0] <= 1920 && v[1] <= 1080 && (v[0] < pin_w || v[1] < pin_h)) {
                const uint32_t pinned[2] = {pin_w, pin_h};
                std::memcpy(reinterpret_cast<void*>(p + 24), pinned, 8);
                v[0] = pin_w;
                v[1] = pin_h;
            }
            // XC2_RENDER_SIZE_WATCH=1 (log) or XC2_RENDER_SIZE_WRITE_PIN=WxH (clamp): watch the store that sets the record
            // instead of writing the record back here, so the game's own switch handling runs with the pinned value (189).
            if (rs_watch && v[0] && v[1] && v[0] <= 1920 && v[1] <= 1080) rswatch::frame(p);
            // XC2_TAA_SHARP=2.0: the game's own per-rung TAA sharpening (tmaaSharpness_0..5, found at +0x3114 by
            // matching the lib_nx.ini defaults 0.4/0.6/0.6/0.72/0.8/0.9). Raising all six to one value answers the
            // question the values cannot: is that pass still in the chain when our FSR replaces the DLSS step? Written
            // every call, because the settings object is re-read each frame.
            static float taa_sharp = -1.0f;
            static bool taa_read = false;
            if (!taa_read) {
                taa_read = true;
                if (const char* s = std::getenv("XC2_TAA_SHARP")) taa_sharp = static_cast<float>(std::atof(s));
            }
            if (taa_sharp >= 0.0f && nxrt::mem::is_mapped(obj + 0x3114, 24)) {
                const float six[6] = {taa_sharp, taa_sharp, taa_sharp, taa_sharp, taa_sharp, taa_sharp};
                std::memcpy(reinterpret_cast<void*>(obj + 0x3114), six, sizeof six);
            }
            if (std::getenv("XC2_SETTINGS_DUMP")) {
                static bool dumped = false;
                if (!dumped) {
                    dumped = true;
                    // One contiguous window around the block the value scan pointed at (tmaa +0x3114, AA_Sharpness
                    // +0x3100), printed as offset: value so the keys can be matched by hand against lib_nx.ini order.
                    const uint32_t lo = 0x2F80, hi = 0x3180;
                    if (nxrt::mem::is_mapped(obj + lo, hi - lo)) {
                        for (uint32_t off = lo; off < hi; off += 16) {
                            float f[4];
                            std::memcpy(f, reinterpret_cast<const void*>(obj + off), 16);
                            NXLOG_I("settings", "+0x%04x  %11.6g %11.6g %11.6g %11.6g", off, static_cast<double>(f[0]),
                                    static_cast<double>(f[1]), static_cast<double>(f[2]), static_cast<double>(f[3]));
                        }
                    }
                }
            }
            if (std::getenv("XC2_SETTINGS_SCAN")) {
                static bool scanned = false;
                if (!scanned) {
                    scanned = true;
                    // The lib_nx.ini defaults are known from the archive itself (work/tmp/lib_nx.ini), so the settings
                    // object can be matched by value instead of by disassembling the parser: six consecutive sharpness
                    // rungs, the red_* block, and a few values nothing else uses. Offsets are from the object base.
                    const uint64_t base = obj;
                    const uint32_t span = 0x4000;
                    if (nxrt::mem::is_mapped(base, span)) {
                        std::vector<float> f(span / 4);
                        std::memcpy(f.data(), reinterpret_cast<const void*>(base), span);
                        auto dump = [&](uint32_t off, const char* what) {
                            NXLOG_I("settings", "%s at +0x%x (%.6g)", what, off, static_cast<double>(f[off / 4]));
                        };
                        for (uint32_t off = 0; off + 40 <= span; off += 4) {
                            const float* q = &f[off / 4];
                            if (q[0] == 0.4f && q[1] == 0.6f && q[2] == 0.6f && q[3] == 0.72f && q[4] == 0.8f && q[5] == 0.9f)
                                dump(off, "tmaaSharpness_0..5 run");
                            if (q[0] == 1.0f && q[1] == 1.0f && q[2] == 1.0f && q[3] == 1.0f && q[5] == 1.0f && q[6] == 1.0f &&
                                q[7] == 0.7f && q[8] == 0.7f && q[9] == 97.0f)
                                dump(off, "red_sclX..red_AtRate block");
                        }
                        for (uint32_t off = 0; off + 4 <= span; off += 4) {
                            const float x = f[off / 4];
                            if (x == 80000.0f) dump(off, "cam_far");
                            else if (x == 8.0f) dump(off, "AA_Sharpness");
                            else if (x == 0.75f) dump(off, "ao_blurScale");
                            else if (x == 0.35f) dump(off, "tssaoOutputAO");
                            else if (x == 0.2f) dump(off, "blurStr / godray-ish");
                        }
                    }
                }
            }
            if (rs_probe && (v[0] != last0 || v[1] != last1) && shown < 40) {
                ++shown;
                last0 = v[0];
                last1 = v[1];
                NXLOG_I("rsize", "render size: %u x %u (v2 %u v3 %u) obj %llx +5E0 %llx", v[0], v[1], v[2], v[3],
                        static_cast<unsigned long long>(obj), static_cast<unsigned long long>(p));
            }
            return 0;
        }, nullptr);
    }
    // XC2_NS1_UI_PROBE=1: the UI's own view of the input. f_7100830b18 (main+0x830b18) is a cursor widget update that reads the
    // per-player input word at [this + 160 + idx*4] (idx = *(u32*)(*(u64*)0x7100b8e000+1656)), tests the four direction bits (0xf000)
    // and moves its own cursor state at [this+168]. The pad flags carry A as 0x4 (HANDOVER 86.19), so this shows whether the UI is
    // handed that word at all: never 0x4 while A is down means the copy from the pad entries drops it; 0x4 present means the confirm
    // consumer (elsewhere) is gated.
    if (std::getenv("XC2_NS1_UI_PROBE")) {
        static uint32_t ui_last = 0xFFFFFFFFu, ui_shown = 0, ui_calls = 0;
        nxrt::hook_add_entry(main_base + 0x830b18, [](Ctx* c, uint64_t, void*) -> int {
            ++ui_calls;
            uint32_t idx = 0;
            const uint64_t gp = 0x7100b8e000ull + 1656;
            if (nxrt::mem::is_mapped(gp, 8)) {
                uint64_t p = 0;
                std::memcpy(&p, reinterpret_cast<const void*>(gp), 8);
                if (p && nxrt::mem::is_mapped(p, 4)) std::memcpy(&idx, reinterpret_cast<const void*>(p), 4);
            }
            const uint64_t thisp = c->x[0];
            const uint64_t wa = thisp + 160 + static_cast<uint64_t>(idx) * 4;
            uint32_t word = 0, st = 0;
            if (nxrt::mem::is_mapped(wa, 4)) std::memcpy(&word, reinterpret_cast<const void*>(wa), 4);
            if (nxrt::mem::is_mapped(thisp + 168, 4)) std::memcpy(&st, reinterpret_cast<const void*>(thisp + 168), 4);
            if (word != ui_last && ui_shown < 120) {
                ++ui_shown;
                ui_last = word;
                NXLOG_I("ns1", "ui word: this=%llx idx=%u word=0x%x state+168=0x%x calls=%u", static_cast<unsigned long long>(thisp),
                        idx, word, st, ui_calls);
            }
            return 0;
        }, nullptr);
        static uint32_t pad_last = 0xFFFFFFFFu, pad_shown = 0;
        nxrt::hook_add_entry(main_base + 0x6ac804, [](Ctx* c, uint64_t, void*) -> int {
            const uint64_t entry = c->x[1];
            uint32_t flags = 0;
            if (nxrt::mem::is_mapped(entry, 4)) std::memcpy(&flags, reinterpret_cast<const void*>(entry), 4);
            if (flags != pad_last && pad_shown < 80) {
                ++pad_shown;
                pad_last = flags;
                NXLOG_I("ns1", "pad flags: entry=%llx flags=0x%x", static_cast<unsigned long long>(entry), flags);
            }
            return 0;
        }, nullptr);
        NXLOG_W("ns1", "UI input probe armed at main+0x830b18 and main+0x6ac804 (XC2_NS1_UI_PROBE)");
    }
    if (probe) NXLOG_W("ns1", "NS1 guest probes armed at 6 entry sites (XC2_NS1_PROBE)");
}

// ---- NS2 dev build + pkg7: memory budgets (HANDOVER 87.12) -------------------------------------------------------------------
// The NS2 dev build creates its regions with mtl::MemManager::create(handle, size, name, bool, type, align, name2, line)
// (main+0x77ff84, already an entry site in build\sites-main.txt). HANDOVER 84 bumped ONE region through the MenuResource call
// site (midhook 0x6fa790) and the run aborted 0.6 ms later: the region bases are laid out ahead of time, so a single region that
// grows pushes into the next. Scaling EVERY region keeps that layout self-consistent - the trick HANDOVER 86 used on the NS1
// build. initialize() (main+0x77ef28) takes no argument here: the regions are carved from the game heap, so there is no separate
// arena struct to grow.
// XC2_NS2_SCALE_NAMES=GfMenu,MenuResource,... : only these regions are grown (empty: all of them).
// The name the create entry hook saw, per thread, so the return hook can pair it with the handle the call returns.
static thread_local char t_create_name[48];

static bool ns2_scale_name(const char* nm) {
    static const std::string list = [] {
        const char* v = std::getenv("XC2_NS2_SCALE_NAMES");
        return std::string(v ? v : "");
    }();
    if (list.empty()) return true;
    size_t pos = 0;
    while (pos <= list.size()) {
        const size_t comma = list.find(',', pos);
        const size_t end = comma == std::string::npos ? list.size() : comma;
        const std::string frag = list.substr(pos, end - pos);
        if (!frag.empty() && std::strcmp(frag.c_str(), nm) == 0) return true;
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return false;
}

// XC2_NS2_ROOT=MLSYSHANDLE=4096M,MLGRAHANDLE=1G : absolute sizes for the root arenas (K/M/G suffixes; 0 or absent = keep the
// size the game asks for). XC2_NS2_SIZE=<name>=<size>,... does the same for any region (AssetMain=1180M, MenuResource=600M):
// the regions the compiled budgets are too small for, one absolute number each, instead of one multiplier for a whole list.
static uint64_t ns2_env_bytes(const char* env, const char* nm) {
    static const std::string root_list = [] {
        const char* v = std::getenv("XC2_NS2_ROOT");
        return std::string(v ? v : "");
    }();
    static const std::string size_list = [] {
        const char* v = std::getenv("XC2_NS2_SIZE");
        return std::string(v ? v : "");
    }();
    const std::string& list = std::strcmp(env, "XC2_NS2_SIZE") == 0 ? size_list : root_list;
    if (list.empty() || !nm || !nm[0]) return 0;
    size_t pos = 0;
    while (pos <= list.size()) {
        const size_t comma = list.find(',', pos);
        const size_t end = comma == std::string::npos ? list.size() : comma;
        const std::string frag = list.substr(pos, end - pos);
        const size_t eq = frag.find('=');
        if (eq != std::string::npos && frag.compare(0, eq, nm) == 0) {
            const char* v = frag.c_str() + eq + 1;
            char* stop = nullptr;
            uint64_t n = std::strtoull(v, &stop, 0);
            if (stop && (*stop == 'K' || *stop == 'k')) n <<= 10;
            else if (stop && (*stop == 'M' || *stop == 'm')) n <<= 20;
            else if (stop && (*stop == 'G' || *stop == 'g')) n <<= 30;
            return n;
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return 0;
}

// A block of our own for a root arena. The four root arenas are created with
// mtl::MemManager::create(void* block, size, name, bool, type) (main+0x77fc6c) and the game hands in a block it allocated from its
// own heap. Those blocks sit back to back (measured: MLGRAHANDLE 0x780d35f000 + 512 MB = MLSYSHANDLE 0x782d35f000 + 2244 MB =
// MLDEBHANDLE 0x78b975f000 + 216 MB = sdkFileMem 0x78c6f5f000), so a region that grows in place runs into the next one - which is
// why AssetMain x2 moved the crash instead of fixing it (HANDOVER 84.3, 87.12).
//
// The block has to be HEAP memory even though the guest allocator must never hand it out: the engine maps thread stacks out of a
// region with svcMapMemory, and that call refuses a source outside the heap (svc_memory.cpp map_memory: in_heap(src, size, heap_now)).
// A block carved from the section above the guest's grant - the first thing tried - dies there: 20 MapMemory attempts at stack
// addresses, all 0xD401, then svcBreak at 0.44 s (measured). So the heap view itself is grown (nxrt::svc_heap_extend) and the block
// comes from the part above what SetHeapSize granted: heap memory as far as the SVCs are concerned, and invisible to the guest's
// allocator, which owns [kHeapBase, granted) only.
static uint64_t ns2_own_block(uint64_t size, const char* nm) {
    if (!nxrt::mem::heap_exists()) {
        NXLOG_E("ns2", "root %s: no guest heap yet, cannot place a block of our own", nm);
        return 0;
    }
    size = (size + 0xffffull) & ~0xffffull;
    const uint64_t addr = nxrt::svc_heap_extend(size);
    if (!addr) {
        NXLOG_E("ns2", "root %s: the heap cannot grow by %llu MB (heap %llu MB of the %llu MB section)", nm,
                static_cast<unsigned long long>(size >> 20), static_cast<unsigned long long>(nxrt::mem::heap_granted() >> 20),
                static_cast<unsigned long long>(nxrt::mem::heap_reserved() >> 20));
        return 0;
    }
    return addr;
}

static void arm_ns2_mem_probe(uint64_t main_base) {
    static const bool probe = std::getenv("XC2_NS2_PROBE") != nullptr;
    static const uint64_t scale = [] {
        const char* v = std::getenv("XC2_NS2_SCALE");
        const uint64_t n = v ? std::strtoull(v, nullptr, 0) : 0;
        return n ? n : 1ull;
    }();
    static const bool root_set = std::getenv("XC2_NS2_ROOT") != nullptr || std::getenv("XC2_NS2_SIZE") != nullptr ||
                                 std::getenv("XC2_NS2_QUEST_SKIP") != nullptr;
    if (!probe && scale == 1 && !root_set) return;
    static std::atomic<int> shown{0};
    nxrt::hook_add_entry(main_base + 0x77ff84, [](Ctx* c, uint64_t, void*) -> int {
        char nm[48] = {};
        if (nxrt::mem::is_mapped(c->x[2], 1)) {
            for (int i = 0; i < 40; ++i) {
                const char ch = *reinterpret_cast<const char*>(static_cast<uintptr_t>(c->x[2] + i));
                if (!ch) break;
                nm[i] = ch;
            }
        }
        const uint64_t size = c->x[1];
        if (probe) std::memcpy(t_create_name, nm, sizeof t_create_name);
        if (probe && shown.fetch_add(1) < 200)
            NXLOG_I("ns2", "memmgr create %-14s 0x%llx = %llu KB (align 0x%llx)", nm, static_cast<unsigned long long>(size),
                    static_cast<unsigned long long>(size >> 10), static_cast<unsigned long long>(c->x[5]));
        // Scaling EVERY region overflows the arenas that are fixed blocks (GLIBTOP 478 MB lives in MLGRAHANDLE, 512 MB):
        // XC2_NS2_SCALE_NAMES picks the regions to grow. The nested ones must grow together (GfMenu is the parent of
        // MenuResource, HANDOVER 86: 0x500000 + 0x5500000 = 0x5A00000 exactly), and their sum has to stay inside MLSYSHANDLE.
        const uint64_t abs = ns2_env_bytes("XC2_NS2_SIZE", nm);
        if (abs) {
            if (abs != size) NXLOG_W("ns2", "region %-14s %llu MB -> %llu MB (XC2_NS2_SIZE)", nm,
                                     static_cast<unsigned long long>(size >> 20), static_cast<unsigned long long>(abs >> 20));
            c->x[1] = abs;
        } else if (scale > 1 && size > 0 && size < 0x40000000ull && ns2_scale_name(nm)) {
            c->x[1] = size * scale;
        }
        return 0;
    }, nullptr);
    // The other two overloads: create(char const* name) and create(void* block, size, name, bool). The second one takes a fixed
    // memory block, which is how the root region is usually made; it is scaled too, so the children have room.
    nxrt::hook_add_entry(main_base + 0x77f770, [](Ctx* c, uint64_t, void*) -> int {
        char nm[48] = {};
        if (nxrt::mem::is_mapped(c->x[0], 1)) {
            for (int i = 0; i < 40; ++i) {
                const char ch = *reinterpret_cast<const char*>(static_cast<uintptr_t>(c->x[0] + i));
                if (!ch) break;
                nm[i] = ch;
            }
        }
        if (probe) NXLOG_I("ns2", "memmgr create(name) %s", nm);
        return 0;
    }, nullptr);
    nxrt::hook_add_entry(main_base + 0x77fc6c, [](Ctx* c, uint64_t, void*) -> int {
        char nm[48] = {};
        if (nxrt::mem::is_mapped(c->x[2], 1)) {
            for (int i = 0; i < 40; ++i) {
                const char ch = *reinterpret_cast<const char*>(static_cast<uintptr_t>(c->x[2] + i));
                if (!ch) break;
                nm[i] = ch;
            }
        }
        const uint64_t size = c->x[1];
        if (probe) NXLOG_I("ns2", "memmgr create(block) %-14s ptr=0x%llx size=0x%llx = %llu KB", nm,
                           static_cast<unsigned long long>(c->x[0]), static_cast<unsigned long long>(size),
                           static_cast<unsigned long long>(size >> 10));
        // Root arenas: replace (block, size) with a block of our own. Scaling the size in place cannot work here - the blocks are
        // adjacent, so a bigger one runs into its neighbour (HANDOVER 84.3). XC2_NS2_ROOT names the absolute size,
        // XC2_NS2_SCALE * SCALE_NAMES still multiplies (which is how the children are grown: AssetMain x2 needs MLSYSHANDLE x2).
        uint64_t want = ns2_env_bytes("XC2_NS2_ROOT", nm);
        if (!want && scale > 1 && ns2_scale_name(nm)) want = size * scale;
        if (want > size) {
            const uint64_t blk = ns2_own_block(want, nm);
            if (blk) {
                NXLOG_W("ns2", "root %-12s block 0x%llx (%llu MB) -> own block 0x%llx (%llu MB)", nm,
                        static_cast<unsigned long long>(c->x[0]), static_cast<unsigned long long>(size >> 20),
                        static_cast<unsigned long long>(blk), static_cast<unsigned long long>(want >> 20));
                c->x[0] = blk;
                c->x[1] = want;
            } else {
                NXLOG_W("ns2", "root %-12s keeps the game's block of %llu MB (no own block)", nm,
                        static_cast<unsigned long long>(size >> 20));
            }
        } else if (scale > 1 && size > 0 && size < 0x40000000ull && ns2_scale_name(nm)) {
            c->x[1] = size * scale;
        }
        return 0;
    }, nullptr);
    // Which region a big allocation goes to: allocate(ALLOC_HANDLE handle, size, align, bool, name, line) at main+0x781798
    // (an entry site already). Handles are handed out in creation order, so the Nth create in the log is handle N.
    static std::atomic<int> alloc_logs{0};
    nxrt::hook_add_entry(main_base + 0x781798, [](Ctx* c, uint64_t, void*) -> int {
        const uint64_t size = c->x[1];
        if (size >= 0x100000ull && alloc_logs.fetch_add(1) < 200) {
            char nm[32] = {};
            if (nxrt::mem::is_mapped(c->x[4], 1)) {
                for (int i = 0; i < 24; ++i) {
                    const char ch = *reinterpret_cast<const char*>(static_cast<uintptr_t>(c->x[4] + i));
                    if (!ch) break;
                    nm[i] = ch;
                }
            }
            NXLOG_I("ns2", "alloc h=%u size=%llu KB (%s)", static_cast<unsigned>(c->x[0]),
                    static_cast<unsigned long long>(size >> 10), nm);
        }
        return 0;
    }, nullptr);
    // The return of create (main+0x7802e4, the function's only ret): x0 is the handle the new region got. Pairing it with the name
    // the entry hook saved says which region an allocation handle belongs to (the handles are opaque tokens, not indices).
    nxrt::hook_add_mid(main_base + 0x7802e4, [](Ctx* c, uint64_t, void*) -> int {
        if (probe && t_create_name[0])
            NXLOG_I("ns2", "create ret %-14s -> handle 0x%x (%u)", t_create_name, static_cast<unsigned>(c->x[0]),
                    static_cast<unsigned>(c->x[0]));
        return 0;
    }, nullptr);
    // The NS2 dev build cannot hold 3.0.0's order-quest list: gf::GfQuestManager::reqistLinkQuest (main+0x36e594) pushes into a
    // mm::fixed_vector of capacity 16 (entries 0x48 bytes at this+0x4380000, count at this+0x8B80000) and asserts
    // "size() < capacity()" (mm_mtl/fixed_vector.h:227) on the 17th. pkg7's quest data has more than 16 that pass the filters;
    // the same program on pkg0 data never asserts (measured: 40 s clean), so this is the dev build being older than the data, the
    // same wall as HANDOVER 79 (btl WpnType) and 87.18 (sound/*.pck). XC2_NS2_QUEST_SKIP=1 skips the registration once the vector
    // is full instead of aborting - a diagnostic that lets the title applet finish so the NS2 UI/audio/input can be looked at, at
    // the cost of a truncated order-quest list. Every lifted function has an entry hook, so no re-lift is needed.
    if (std::getenv("XC2_NS2_QUEST_SKIP")) {
        static std::atomic<int> skipped{0};
        nxrt::hook_add_entry(main_base + 0x36e594, [](Ctx* c, uint64_t, void*) -> int {
            const uint64_t count_at = c->x[0] + 0x8B80000ull;   // movz 0x40000 + movk 0x8b8: movk replaces bits 31..16
            uint64_t n = 0;
            const bool mapped = nxrt::mem::is_mapped(count_at, 8);
            if (mapped) std::memcpy(&n, reinterpret_cast<const void*>(static_cast<uintptr_t>(count_at)), 8);
            static std::atomic<int> calls{0};
            const int call = calls.fetch_add(1);
            if (call < 4)
                NXLOG_I("ns2", "reqistLinkQuest #%d this=0x%llx id=0x%llx mapped=%d n=0x%llx", call,
                        static_cast<unsigned long long>(c->x[0]), static_cast<unsigned long long>(c->x[1]), mapped ? 1 : 0,
                        static_cast<unsigned long long>(n));
            // With pkg7's data the field holds 0x24924924924900ff (the 0x2492 fill pattern with 255 in the low bits); with pkg0
            // data the same address reads 0. Clearing it to 0 only moves the assert 1.7 ms later (the entry's own 16-slot inner
            // vector is uninitialised too), so the diagnostic skips the registrations outright.
            if (n < 16) return 0;                                    // room left: let the game register it
            if (skipped.fetch_add(1) == 0)
                NXLOG_W("ns2", "quest list full (%llu entries): skipping further registrations (XC2_NS2_QUEST_SKIP)", static_cast<unsigned long long>(n));
            return 1;                                                // handled: the function returns without pushing
        }, nullptr);
        NXLOG_W("ns2", "quest registration guard armed at main+0x36e594 (XC2_NS2_QUEST_SKIP)");
    }
    NXLOG_W("ns2", "memory probe armed at mtl::MemManager::create (scale %llu, probe %d, root %s)",
            static_cast<unsigned long long>(scale), probe ? 1 : 0, root_set ? std::getenv("XC2_NS2_ROOT") : "-");
}

}  // namespace

namespace xc2::diag {

void arm_all(uint64_t main_base) {
    // Model-spawn probe (XC2_MODEL_PROBE=1): "did the engine ever create this model?", logged with its arguments. Works
    // without a re-lift: both site addresses are already in build\sites-main.txt (HANDOVER 19.9, step P3).
    if (std::getenv("XC2_MODEL_PROBE")) arm_model_probe(main_base);
    // XC2_BUMP_MENU_RESOURCE=<bytes>: raise the compiled-in MenuResource budget (HANDOVER 84, DIAGNOSTIC). The 3.0.0 content
    // needs more than the 76,800 KB this build was built with, and the 64 region budgets use only 5,440 MiB of the 10,642 MiB
    // heap, so there is ~5.1 GiB of slack. The midhook sits on the bl that creates the region: x1 is the size.
    if (const char* v = std::getenv("XC2_BUMP_MENU_RESOURCE")) {
        const uint64_t bytes = std::strtoull(v, nullptr, 0);
        if (bytes) {
            nxrt::hook_add_mid(main_base + 0x6fa790, [](Ctx* c, uint64_t, void* u) -> int {
                static bool logged = false;
                const uint64_t want = reinterpret_cast<uint64_t>(u);
                if (!logged) {
                    logged = true;
                    NXLOG_W("dbg", "MenuResource budget 0x%llx -> 0x%llx (diagnostic, XC2_BUMP_MENU_RESOURCE)",
                            static_cast<unsigned long long>(c->x[1]), static_cast<unsigned long long>(want));
                }
                c->x[1] = want;
                return 0;
            }, reinterpret_cast<void*>(bytes));
        }
    }
    arm_delta_scan(main_base);
    arm_period_probe(main_base);
    arm_obj_scan(main_base);
    arm_ns1_probe(main_base);
    arm_ns2_mem_probe(main_base);

    // Bring-up probe (XC2_TRACE_LAUNCHER=1): which apps::FrameworkLauncher work function runs each frame. The engine draws a
    // frame with no geometry; this tells a standby (waiting for the applet/user) apart from a scene that failed to build.
    // An entry hook only fires where the lifter emitted nx_hook_entry, so these addresses must also be in build\sites-main.txt
    // (`entryhook 7100000658` ...) and main re-lifted; until then every counter stays 0.
    // Addresses are main-relative (tools/analysis/symat.py resolves them from .dynsym; the old
    // work/symresolve.py is archived under work/_archive/tools-20261112/ and needs lz4).
    if (std::getenv("XC2_TRACE_LAUNCHER")) {
        struct Site { const char* name; uint64_t off; unsigned* n; };
        static Site sites[] = {
            {"FW::update", 0x658, new unsigned(0)},          {"Scn::createMdl", 0x7409ac, new unsigned(0)},
            {"MT::update", 0x7570d4, new unsigned(0)},       {"MT::tail", 0x75731c, new unsigned(0)},
            {"MT::sleep", 0x756ef4, new unsigned(0)},        {"MT::switchThread", 0x756728, new unsigned(0)},
            {"MT::switchMain", 0x756720, new unsigned(0)},   {"MT::setupThread", 0x7564cc, new unsigned(0)},
            {"TLapp::initialize", 0x142c50, new unsigned(0)}, {"TLapp::update", 0x142cf0, new unsigned(0)},
            {"TLapp::execute", 0x1427b8, new unsigned(0)},   {"TLapp::nowLoading", 0x1420a0, new unsigned(0)},
            {"TLmain::create", 0x142f44, new unsigned(0)},   {"TLmain::update", 0x1439f4, new unsigned(0)},
            {"App::wkRender", 0x1fc4, new unsigned(0)},      {"App::wkUpdate", 0x1fc0, new unsigned(0)},
        };
        for (Site& s : sites) {
            nxrt::hook_add_entry(main_base + s.off, [](Ctx*, uint64_t, void* user) -> int {
                ++*static_cast<unsigned*>(user);
                return 0;
            }, s.n);
        }
        // ml::MicroThread::update(MLTHG*): which groups the frame loop actually pumps. The build microthread sleeps in a
        // group; a group that is never updated parks every microthread in it for good.
        static uint64_t g_groups[8] = {};
        static int g_group_n = 0;
        static uint64_t g_mt_this = 0, g_mt_group = 0;
        nxrt::hook_add_entry(main_base + 0x7570d4, [](Ctx* c, uint64_t, void*) -> int {
            const uint64_t g = c->x[1];
            g_mt_this = c->x[0];
            g_mt_group = g;
            for (int i = 0; i < g_group_n; i++)
                if (g_groups[i] == g) return 0;
            if (g_group_n < 8) g_groups[g_group_n++] = g;
            return 0;
        });
        // ml::MicroThread::createHandle(MLTHG*, unsigned int): the groups microthreads are actually created in.
        static uint64_t g_handles[8] = {};
        static int g_handle_n = 0;
        nxrt::hook_add_entry(main_base + 0x756908, [](Ctx* c, uint64_t, void*) -> int {
            const uint64_t g = c->x[0];
            for (int i = 0; i < g_handle_n; i++)
                if (g_handles[i] == g) return 0;
            if (g_handle_n < 8) g_handles[g_handle_n++] = g;
            return 0;
        });
        // Was the sleeping microthread ever released (removed from its group) or destroyed?
        static unsigned g_rel = 0, g_dst = 0;
        nxrt::hook_add_entry(main_base + 0x756bdc, [](Ctx*, uint64_t, void*) -> int { ++g_rel; return 0; });
        nxrt::hook_add_entry(main_base + 0x756614, [](Ctx*, uint64_t, void*) -> int { ++g_dst; return 0; });
        // XC2_TRACE_MEMMGR=1: log the big requests into mtl::MemManager (HANDOVER 80/81). pkg7 dies because
        // FileHandleTh::setReadBuffer asks a 320 KB region for up to 1.79 MB, so the interesting datum is which ALLOC_HANDLE
        // (which named region) the request goes to and how big it is. mtl::MemManager::allocate(ALLOC_HANDLE handle, size,
        // align, bool, name, line): x0 points at the handle word, x1 = size, x2 = align.
        if (std::getenv("XC2_TRACE_MEMMGR")) {
            nxrt::hook_add_entry(main_base + 0x781798, [](Ctx* c, uint64_t, void*) -> int {
                static std::atomic<int> n{0};
                const uint64_t hp = c->x[0];
                const uint64_t size = c->x[1], align = c->x[2];
                const bool okp = hp > 0x7000000000ull && hp < 0x8000000000ull;
                const uint32_t id = okp ? *reinterpret_cast<const uint32_t*>(hp) : 0u;
                if (size >= 0x100000 && n.fetch_add(1) < 2000)   // >= 1 MiB: the 512 KiB read buffers would drown it
                    NXLOG_I("dbg", "mtl::MemManager::allocate(handle %u, size 0x%llx = %llu KB, align 0x%llx, from 0x%llx)", id,
                            static_cast<unsigned long long>(size), static_cast<unsigned long long>(size >> 10),
                            static_cast<unsigned long long>(align), static_cast<unsigned long long>(c->x[30] & 0xffffffffffULL));
                return 0;
            });
            // Every region the game creates, with its name: mtl::MemManager::create(void*/HANDLE, size, char const* name, bool)
            // keeps the size in x1 and the name in x2, so base and pkg7 can be compared region by region.
            for (uint64_t a : {main_base + 0x77fc6c, main_base + 0x77ff84}) {
                nxrt::hook_add_entry(a, [](Ctx* c, uint64_t, void*) -> int {
                    const uint64_t size = c->x[1];
                    const uint64_t np = c->x[2];
                    const char* nm = (np > 0x7000000000ull && np < 0x8000000000ull) ? reinterpret_cast<const char*>(np) : "?";
                    NXLOG_I("dbg", "mtl::MemManager::create(%s) size 0x%llx = %llu KB  from 0x%llx", nm, static_cast<unsigned long long>(size),
                            static_cast<unsigned long long>(size >> 10), static_cast<unsigned long long>(c->x[30] & 0xffffffffffULL));
                    return 0;
                });
            }
        }
        // NXRT_DEBUG_ENTRY=0x71002a0000[,0x...]: log the arguments of the first calls of those entry-hooked functions.
        // Used to see what the resource manager is asked for (HANDOVER 77: pkg7 asserts on a table index of 526).
        if (const char* list = std::getenv("NXRT_DEBUG_ENTRY")) {
            for (const char* p = list; *p;) {
                char* end = nullptr;
                const unsigned long long a = std::strtoull(p, &end, 0);
                if (end == p) break;
                p = (*end == ',') ? end + 1 : end;
                if (!a) continue;
                nxrt::hook_add_entry(a, [](Ctx* c, uint64_t addr, void*) -> int {
                    static std::atomic<int> n{0};
                    if (n.fetch_add(1) < 64)
                        NXLOG_I("dbg", "entry f_%llx: x0=%llx x1=%llx x2=%llx x3=%llx lr=%llx", static_cast<unsigned long long>(addr & 0xffffffffffULL),
                                static_cast<unsigned long long>(c->x[0]), static_cast<unsigned long long>(c->x[1]),
                                static_cast<unsigned long long>(c->x[2]), static_cast<unsigned long long>(c->x[3]),
                                static_cast<unsigned long long>(c->x[30]));
                    return 0;
                });
            }
        }
        // XC2_SKIP_MT_SLEEP=1: make ml::MicroThread::sleep a no-op. Experiment only: if the launcher's build thread then
        // reaches the applet, the microthread scheduler is the blocker; it does not prove the rest of the boot is right.
        if (std::getenv("XC2_SKIP_MT_SLEEP")) {
            nxrt::hook_add_entry(main_base + 0x756ef4, [](Ctx* c, uint64_t, void*) -> int {
                c->x[0] = 0;
                return 1;   // handled: the lifted function returns at once
            });
            std::fprintf(stderr, "microthread sleep bypassed (XC2_SKIP_MT_SLEEP)\n");
        }
        // switchThread: after the "current fiber" call (x0 = its result, x19 = the target fiber) and at the bail target.
        static unsigned g_sw_bail = 0;
        static uint64_t g_sw_curfib = 0, g_sw_tgt = 0;
        nxrt::hook_add_mid(main_base + 0x75680c, [](Ctx* c, uint64_t, void*) -> int {
            g_sw_curfib = c->x[0];
            g_sw_tgt = c->x[19];
            return 0;
        });
        nxrt::hook_add_mid(main_base + 0x756824, [](Ctx*, uint64_t, void*) -> int { ++g_sw_bail; return 0; });
        // ml::MicroThreadNx::switchThread(MTHREAD* cur, MTHREAD* next): what update() picked. x1 = cur, x2 = next.
        static uint64_t g_sw_last = 0, g_sw_cur = 0;
        static unsigned g_sw_n = 0;
        nxrt::hook_add_entry(main_base + 0x756728, [](Ctx* c, uint64_t, void*) -> int {
            g_sw_cur = c->x[1];
            g_sw_last = c->x[2];
            ++g_sw_n;
            return 0;
        });
        // ml::MicroThreadNx::setupThread(MTHREAD*, entry): x1 is the MTHREAD the launcher's build thread lives in.
        // Watching its fields over time tells whether the sleep counter ever expires and whether the state changes.
        static uint64_t g_mt = 0;
        nxrt::hook_add_entry(main_base + 0x7564cc, [](Ctx* c, uint64_t, void*) -> int {
            if (!g_mt) g_mt = c->x[1];
            return 0;
        });
        // ml::MicroThread::createThread(MLTHG* group, entry, arg): the group the launcher's build thread is created in.
        static uint64_t g_cthreads[8] = {};
        static int g_cthread_n = 0;
        nxrt::hook_add_entry(main_base + 0x75749c, [](Ctx* c, uint64_t, void*) -> int {
            const uint64_t g = c->x[1];   // member function: x0 = this (the manager), x1 = the MLTHG* group
            for (int i = 0; i < g_cthread_n; i++)
                if (g_cthreads[i] == g) return 0;
            if (g_cthread_n < 8) g_cthreads[g_cthread_n++] = g;
            return 0;
        });
        // midhook inside ml::MicroThread::update (update+0x128, site `midhook 71007571fc`): x27 = the MTHREAD under
        // test, [x27+0x28] = sleep frames left, [sp+12] = elapsed time. Shows why a sleeping microthread is not picked.
        nxrt::hook_add_mid(main_base + 0x7571fc, [](Ctx* c, uint64_t, void*) -> int {
            static int n = 0;
            if (n++ < 40) {
                const uint64_t mt = c->x[27];
                const bool ok = mt > 0x7000000000ull && mt < 0x8000000000ull;
                const uint32_t frames = ok ? *reinterpret_cast<uint32_t*>(mt + 0x28) : 0;
                const float elapsed = *reinterpret_cast<float*>(c->x[31] + 12);
                std::fprintf(stderr, "mt scan #%d: mt=0x%llx frames=%u elapsed=%.6f\n", n, (unsigned long long)mt, frames,
                             static_cast<double>(elapsed));
            }
            return 0;
        });
        std::fprintf(stderr, "launcher probe armed (%zu sites)\n", sizeof(sites) / sizeof(sites[0]));
        std::thread([sites = &sites] {
            for (int t = 1; t <= 60; t++) {
                Sleep(1000);
                std::fprintf(stderr, "launcher probe t=%ds:", t);
                for (auto& s : *sites) std::fprintf(stderr, " %s=%u", s.name, *s.n);
                std::fprintf(stderr, "\n");
                if (t == 8 || t == 16) {   // where every guest fiber is suspended (LR = the guest address it resumes at)
                    std::fprintf(stderr, "group probe: %d distinct MicroThread::update group(s):", g_group_n);
                    for (int i = 0; i < g_group_n; i++) std::fprintf(stderr, " 0x%llx", (unsigned long long)g_groups[i]);
                    std::fprintf(stderr, "\n");
                    // The gate update() checks before it scans for a ready microthread: [head+8] (0 = no scan at all).
                    if (g_mt_this > 0x7000000000ull && g_mt_this < 0x8000000000ull && g_mt_group < 8) {
                        const uint64_t head = *reinterpret_cast<uint64_t*>(g_mt_this + g_mt_group * 8 + 8);
                        std::fprintf(stderr, "group probe: this=0x%llx group=%llu head=0x%llx",
                                     (unsigned long long)g_mt_this, (unsigned long long)g_mt_group, (unsigned long long)head);
                        if (head > 0x7000000000ull && head < 0x8000000000ull)
                            std::fprintf(stderr, " [head+8]=%u [head+537]=%u",
                                         *reinterpret_cast<uint32_t*>(head + 8), *reinterpret_cast<uint8_t*>(head + 537));
                        std::fprintf(stderr, "\n");
                    }
                    std::fprintf(stderr, "group probe: createHandle groups:");
                    for (int i = 0; i < g_handle_n; i++) std::fprintf(stderr, " 0x%llx", (unsigned long long)g_handles[i]);
                    std::fprintf(stderr, " | releaseThread=%u destroyThread=%u", g_rel, g_dst);
                    std::fprintf(stderr, " | createThread groups:");
                    for (int i = 0; i < g_cthread_n; i++) std::fprintf(stderr, " 0x%llx", (unsigned long long)g_cthreads[i]);
                    if (g_mt > 0x7000000000ull && g_mt < 0x8000000000ull) {
                        std::fprintf(stderr, " | mt=0x%llx state=%u sleep=%u bool=%u stamp=%llx [0x38]=%llx",
                                     (unsigned long long)g_mt, *reinterpret_cast<uint32_t*>(g_mt),
                                     *reinterpret_cast<uint32_t*>(g_mt + 0x28), *reinterpret_cast<uint8_t*>(g_mt + 0x2d),
                                     (unsigned long long)*reinterpret_cast<uint64_t*>(g_mt + 0x20),
                                     (unsigned long long)*reinterpret_cast<uint64_t*>(g_mt + 0x38));
                        std::fprintf(stderr, " fiber=[mt+0x10]=0x%llx", (unsigned long long)*reinterpret_cast<uint64_t*>(g_mt + 0x10));
                        const uint64_t fib = *reinterpret_cast<uint64_t*>(g_mt + 0x10);
                        if (fib > 0x7000000000ull && fib < 0x8000000000ull)
                            std::fprintf(stderr, " [fiber+0x60]=%u [fiber+0x64]=%u", *reinterpret_cast<uint32_t*>(fib + 0x60),
                                         *reinterpret_cast<uint32_t*>(fib + 0x64));
                    }
                    if (g_mt_this > 0x7000000000ull && g_mt_this < 0x8000000000ull) {
                        const uint64_t cur = *reinterpret_cast<uint64_t*>(g_mt_this + 704);   // current group head
                        std::fprintf(stderr, " | cur_group=0x%llx", (unsigned long long)cur);
                        std::fprintf(stderr, " | switchThread n=%u cur=0x%llx next=0x%llx", g_sw_n, (unsigned long long)g_sw_cur,
                                     (unsigned long long)g_sw_last);
                        std::fprintf(stderr, " tgt=0x%llx curfib=0x%llx bail=%u", (unsigned long long)g_sw_tgt,
                                     (unsigned long long)g_sw_curfib, g_sw_bail);
                        if (cur > 0x7000000000ull && cur < 0x8000000000ull)
                            std::fprintf(stderr, " next=[cur+1648]=0x%llx", (unsigned long long)*reinterpret_cast<uint64_t*>(cur + 1648));
                        const uint64_t vt = *reinterpret_cast<uint64_t*>(g_mt_this);
                        std::fprintf(stderr, " | manager vtable=0x%llx slots:", (unsigned long long)vt);
                        for (int i = 0; i < 6; i++)
                            std::fprintf(stderr, " [%d]=0x%llx", i, (unsigned long long)*reinterpret_cast<uint64_t*>(vt + i * 8));
                    }
                    if (g_mt_this > 0x7000000000ull && g_mt_this < 0x8000000000ull) {
                        std::fprintf(stderr, " | manager[+8..+32]:");
                        for (int i = 0; i < 4; i++)
                            std::fprintf(stderr, " 0x%llx", (unsigned long long)*reinterpret_cast<uint64_t*>(g_mt_this + 8 + i * 8));
                        std::fprintf(stderr, "\n");
                        for (int i = 0; i < 2; i++) {   // both groups: the run queue and its count
                            const uint64_t h = *reinterpret_cast<uint64_t*>(g_mt_this + 8 + i * 8);
                            if (h < 0x7000000000ull || h >= 0x8000000000ull) continue;
                            std::fprintf(stderr, "group probe:   group %d head=0x%llx [+8]=%u [+537]=%u [+528]=0x%llx",
                                         i, (unsigned long long)h, *reinterpret_cast<uint32_t*>(h + 8),
                                         *reinterpret_cast<uint8_t*>(h + 537), (unsigned long long)*reinterpret_cast<uint64_t*>(h + 528));
                            const uint64_t first = *reinterpret_cast<uint64_t*>(h + 528);
                            if (first > 0x7000000000ull && first < 0x8000000000ull)
                                std::fprintf(stderr, " first->[+0x28]=%u", *reinterpret_cast<uint32_t*>(first + 0x28));
                            std::fprintf(stderr, "\n");
                        }
                    }
                    nxrt::fiber_dump([](void*, uint64_t guest, uint64_t fn, uint64_t lr, uint64_t sp, int state) {
                        std::fprintf(stderr, "fiber probe: fiber 0x%llx entry 0x%llx state %d resume 0x%llx sp 0x%llx\n",
                                     (unsigned long long)guest, (unsigned long long)fn, state,
                                     (unsigned long long)lr, (unsigned long long)sp);
                    }, nullptr);
                }
            }
        }).detach();
    }
}

}  // namespace xc2::diag
