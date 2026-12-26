// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/xc2_codex_tracker.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/services.h"
#include "ui/xc2_quick_hub.h"
#include "xc2_game_state.h"

namespace xc2::codex_tracker {
namespace {

constexpr const char* kTag = "xc2.codex.trk";

// Verified Retail 3.0.1 pure vtable task callbacks (0 direct call sites across main; zero relift).
constexpr uint64_t kRvaEnemySeenTask  = 0x655e90ull;  // vtable 0xe455b8[+16]: ev+28 = enemy_id
constexpr uint64_t kRvaNamedKillTask  = 0x656050ull;  // vtable 0xe455e8[+16]: ev+28 = enemy_id, ev+32 = clear_time
constexpr uint64_t kRvaEnemyKillTask  = 0x656240ull;  // vtable 0xe45618[+16]: ev+28 = enemy_id

constexpr auto kFlushDebounce = std::chrono::milliseconds(2000);

struct TrackerState {
    std::atomic<bool> armed{false};
    nxrt::HleFn orig_seen = nullptr;
    nxrt::HleFn orig_named_kill = nullptr;
    nxrt::HleFn orig_enemy_kill = nullptr;

    std::mutex mu;
    std::mutex disk_mu;
    bool unreadable = false;
    std::condition_variable cv;
    xc2::codex::SidecarProgress data{};
    bool loaded_from_disk = false;
    bool dirty = false;
    bool stop_writer = false;
    std::chrono::steady_clock::time_point dirty_since{};
    std::atomic<uint64_t> rev{0};
    std::thread writer_thread;
};

TrackerState& state() {
    static TrackerState s;
    return s;
}

std::filesystem::path resolve_sidecar_path() {
    std::string sr = nxrt::services::save_dir();
    if (sr.empty()) sr = nxrt::config_get_str("fs", "save_dir", "work/save");
    return xc2::codex::codex_progress_path_for(xc2::codex::u8_to_path(sr));
}

void ensure_loaded_locked(TrackerState& s) {
    if (s.loaded_from_disk) return;
    s.loaded_from_disk = true;
    const auto p = resolve_sidecar_path();
    xc2::codex::SidecarProgress disk{};
    if (xc2::codex::load_sidecar_file(p, disk)) {
        // Merge any pre-existing in-memory events with loaded disk state cleanly.
        for (const auto& [id, rec] : s.data.monsters) {
            auto& dst = disk.monsters[id];
            dst.kills += rec.kills;
            dst.named_kills += rec.named_kills;
            dst.seen = std::max(dst.seen, rec.seen);
            if (rec.best_clear_time > 0u &&
                (dst.best_clear_time == 0u || rec.best_clear_time < dst.best_clear_time)) {
                dst.best_clear_time = rec.best_clear_time;
            }
        }
        s.data = std::move(disk);
        s.rev.fetch_add(1, std::memory_order_release);
        NXLOG_I(kTag, "loaded codex sidecar progress (%zu monsters) from %s",
                s.data.monsters.size(), xc2::codex::path_to_u8(p).c_str());
    } else {
        std::error_code ec;
        s.unreadable = std::filesystem::exists(p, ec) || bool(ec);
        if (s.unreadable) NXLOG_W(kTag, "Unreadable sidecar, preserving original file");
    }
}

void writer_loop() {
    auto& s = state();
    std::unique_lock<std::mutex> lk(s.mu);
    for (;;) {
        if (!s.dirty) {
            if (s.stop_writer) break;
            s.cv.wait(lk, [&] { return s.dirty || s.stop_writer; });
            if (!s.dirty && s.stop_writer) break;
        }
        if (s.dirty && !s.stop_writer) {
            const auto target = s.dirty_since + kFlushDebounce;
            s.cv.wait_until(lk, target, [&] { return s.stop_writer; });
        }
        if (!s.dirty) {
            if (s.stop_writer) break;
            continue;
        }
        if (!s.stop_writer && std::chrono::steady_clock::now() < s.dirty_since + kFlushDebounce) {
            continue;
        }
        ensure_loaded_locked(s);
        const xc2::codex::SidecarProgress snap = s.data;
        s.dirty = false;
        if (s.unreadable) continue;
        std::unique_lock disk(s.disk_mu);
        lk.unlock();

        const auto p = resolve_sidecar_path();
        if (!xc2::codex::save_sidecar_atomic(p, snap)) {
            NXLOG_W(kTag, "failed to write codex sidecar progress to %s", xc2::codex::path_to_u8(p).c_str());
        }

        disk.unlock();
        lk.lock();
        if (s.stop_writer && !s.dirty) break;
    }
}

void mark_dirty_locked(TrackerState& s) {
    s.dirty = true;
    s.dirty_since = std::chrono::steady_clock::now();
    s.rev.fetch_add(1, std::memory_order_release);
    s.cv.notify_one();
}

void wrap_enemy_seen(::Ctx* c) {
    auto& s = state();
    uint32_t enemy_id = 0;
    if (c && c->x[0] && nxrt::mem::is_mapped(c->x[0], 36)) {
        xc2::game::read_guest(c->x[0] + 28ull, enemy_id);
    }
    if (s.orig_seen) s.orig_seen(c);
    if (enemy_id > 0u && enemy_id < 100000u) {
        std::lock_guard<std::mutex> lk(s.mu);
        ensure_loaded_locked(s);
        const bool was_seen = s.data.seen_for(enemy_id);
        s.data.record_seen(enemy_id);
        if (!was_seen) {
            mark_dirty_locked(s);
        }
    }
}

void wrap_named_kill(::Ctx* c) {
    auto& s = state();
    uint32_t enemy_id = 0, clear_time = 0;
    if (c && c->x[0] && nxrt::mem::is_mapped(c->x[0], 40)) {
        xc2::game::read_guest(c->x[0] + 28ull, enemy_id);
        xc2::game::read_guest(c->x[0] + 32ull, clear_time);
    }
    if (s.orig_named_kill) s.orig_named_kill(c);
    if (enemy_id > 0u && enemy_id < 100000u) {
        std::lock_guard<std::mutex> lk(s.mu);
        ensure_loaded_locked(s);
        s.data.record_named_kill(enemy_id, clear_time);
        mark_dirty_locked(s);
        NXLOG_I(kTag, "recorded unique monster defeat: config=%u clear_time=%u", enemy_id, clear_time);
    }
}

void wrap_enemy_kill(::Ctx* c) {
    auto& s = state();
    uint32_t enemy_id = 0;
    if (c && c->x[0] && nxrt::mem::is_mapped(c->x[0], 36)) {
        xc2::game::read_guest(c->x[0] + 28ull, enemy_id);
    }
    if (s.orig_enemy_kill) s.orig_enemy_kill(c);
    if (enemy_id > 0u && enemy_id < 100000u) {
        std::lock_guard<std::mutex> lk(s.mu);
        ensure_loaded_locked(s);
        s.data.record_kill(enemy_id);
        mark_dirty_locked(s);
    }
}

}  // namespace

void arm_301(uint64_t main_base) {
    if (!main_base || !xc2::ui::quick_hub_enabled()) return;
    auto& s = state();
    if (s.armed.exchange(true, std::memory_order_acq_rel)) return;

    {
        std::lock_guard<std::mutex> lk(s.mu);
        ensure_loaded_locked(s);
        s.stop_writer = false;
        if (!s.writer_thread.joinable()) {
            s.writer_thread = std::thread(writer_loop);
        }
    }

    int hooks_installed = 0;
    auto install = [&](uint64_t rva, nxrt::HleFn& orig_slot, nxrt::HleFn wrapper) {
        const uint64_t addr = main_base + rva;
        orig_slot = nxrt::fn_lookup(addr);
        if (orig_slot) {
            nxrt::fn_register(addr, wrapper);
            ++hooks_installed;
        }
    };
    install(kRvaEnemySeenTask, s.orig_seen, wrap_enemy_seen);
    install(kRvaNamedKillTask, s.orig_named_kill, wrap_named_kill);
    install(kRvaEnemyKillTask, s.orig_enemy_kill, wrap_enemy_kill);

    NXLOG_I(kTag, "armed %d/3 read-only monster encounter/kill listeners (0x655e90 / 0x656050 / 0x656240, zero relift)",
            hooks_installed);
}

void shutdown() {
    auto& s = state();
    std::thread t;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.stop_writer = true;
        s.cv.notify_all();
        t = std::move(s.writer_thread);
    }
    if (t.joinable()) t.join();
}

xc2::codex::SidecarProgress snapshot() {
    auto& s = state();
    std::lock_guard<std::mutex> lk(s.mu);
    ensure_loaded_locked(s);
    return s.data;
}

bool save_wardrobe(const codex::LookBook& presets, const std::vector<std::string>& unlocks) {
    auto& s = state();
    std::lock_guard guard(s.mu);
    ensure_loaded_locked(s);
    if (s.unreadable || s.stop_writer) return false;
    if (presets == s.data.wardrobe_presets && unlocks == s.data.wardrobe_unlocks) return true;
    auto next = s.data;
    next.wardrobe_presets = presets;
    next.wardrobe_unlocks = unlocks;
    std::lock_guard disk(s.disk_mu);
    if (!codex::save_sidecar_atomic(resolve_sidecar_path(), next)) return false;
    s.data = std::move(next);
    s.dirty = false;
    s.rev.fetch_add(1, std::memory_order_release);
    return true;
}

uint64_t revision() {
    return state().rev.load(std::memory_order_acquire);
}

}  // namespace xc2::codex_tracker
