// SPDX-License-Identifier: GPL-3.0-or-later
// Host unit tests for xc2/src/xc2_gfx_enhance_logic.h (no game data or runtime required).

#include <cmath>
#include <thread>
#include "../../third_party/fefw-recomp/runtime/src/gfx/extras/live_snapshot.h"
#include "../../third_party/fefw-recomp/runtime/src/gfx/extras/pbr_preset.h"
#include <cstdio>
#include <cstdint>
#include <limits>

#include "../src/xc2_gfx_enhance_logic.h"

namespace {

using namespace xc2::gfx_enhance;

int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                                \
    do {                                                                                                 \
        if (!(cond)) {                                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: expected true: %s\n", __FILE__, __LINE__, #cond);          \
            ++g_failures;                                                                                \
        }                                                                                                \
    } while (0)

#define EXPECT_EQ(actual, expected)                                                                      \
    do {                                                                                                 \
        const auto _a = (actual);                                                                        \
        const auto _e = (expected);                                                                      \
        if (!(_a == _e)) {                                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s != %s (%lld vs %lld)\n", __FILE__, __LINE__, #actual,   \
                         #expected, static_cast<long long>(_a), static_cast<long long>(_e));             \
            ++g_failures;                                                                                \
        }                                                                                                \
    } while (0)

#define EXPECT_NEAR(actual, expected, eps)                                                               \
    do {                                                                                                 \
        const float _a = (actual);                                                                       \
        const float _e = (expected);                                                                     \
        if (std::fabs(_a - _e) > (eps)) {                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s != %s (%.6f vs %.6f)\n", __FILE__, __LINE__, #actual,   \
                         #expected, static_cast<double>(_a), static_cast<double>(_e));                   \
            ++g_failures;                                                                                \
        }                                                                                                \
    } while (0)

void test_defaults_are_stock_no_ops() {
    const Config cfg;
    EXPECT_TRUE(!cfg.draw_distance);
    EXPECT_NEAR(effective_lod_mult(cfg), 1.0f, 1e-6f);
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Named), 1.0f, 1e-6f);
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Crowd), 1.0f, 1e-6f);
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Other), 1.0f, 1e-6f);
}

void test_sanitize_bounds_and_nan() {
    Config dirty;
    dirty.lod_dist_mult = std::numeric_limits<float>::quiet_NaN();
    dirty.npc_dist_mult = 0.2f;

    const Config clean = sanitize_config(dirty);
    EXPECT_NEAR(clean.lod_dist_mult, 3.0f, 1e-6f);
    EXPECT_NEAR(clean.npc_dist_mult, 1.0f, 1e-6f);
}

void test_smart_lod_capping() {
    // Mid-range objects scale up cleanly until 360 m cap when smart_cap is on.
    EXPECT_NEAR(scale_map_lod_dist(57.0f, 5.0f, true), 285.0f, 1e-4f);
    EXPECT_NEAR(scale_map_lod_dist(150.0f, 5.0f, true), 360.0f, 1e-4f);
    EXPECT_NEAR(scale_map_lod_dist(150.0f, 5.0f, false), 750.0f, 1e-4f);

    // Already >360 m horizon chunks stay unshrunk at their vanilla distance under smart_cap.
    EXPECT_NEAR(scale_map_lod_dist(600.0f, 5.0f, true), 600.0f, 1e-4f);

    // Zero, negative, and 1e15 sentinel distances never distort.
    EXPECT_NEAR(scale_map_lod_dist(0.0f, 5.0f, true), 0.0f, 1e-6f);
    EXPECT_NEAR(scale_map_lod_dist(-10.0f, 5.0f, true), -10.0f, 1e-6f);
    EXPECT_NEAR(scale_map_lod_dist(1e20f, 5.0f, true), 1e20f, 1e14f);

    // BVH squared cap (360^2 = 129600).
    EXPECT_NEAR(scale_map_lod_dist_sq(10000.0f, 5.0f, true), 129600.0f, 1e-2f);
    EXPECT_NEAR(scale_map_lod_dist_sq(200000.0f, 5.0f, true), 200000.0f, 1e-2f);
}

void test_grass_scaling() {
    EXPECT_NEAR(compute_grass_ring_inner(180.0f, 3.0f), 90.0f, 1e-4f);
    EXPECT_NEAR(compute_grass_ring_inner(100.0f, 3.0f), 75.0f, 1e-4f);
    EXPECT_NEAR(compute_grass_ring_inner(300.0f, 6.0f), 150.0f, 1e-4f);

    EXPECT_NEAR(combined_grass_dist_scale(false, 2.5f, false, 3.0f), 1.0f, 1e-6f);
    EXPECT_NEAR(combined_grass_dist_scale(true, 0.7f, false, 3.0f), 0.7f, 1e-6f);
    EXPECT_NEAR(combined_grass_dist_scale(false, 1.6f, true, 2.5f), 2.5f, 1e-6f);
    EXPECT_NEAR(combined_grass_dist_scale(true, 1.6f, true, 2.5f), 2.5f, 1e-6f);
    EXPECT_NEAR(combined_grass_dist_scale(true, 3.2f, true, 2.0f), 3.2f, 1e-6f);
    EXPECT_NEAR(combined_grass_dist_scale(false, 1.6f, true, std::numeric_limits<float>::quiet_NaN()), 2.0f, 1e-6f);
}

void test_npc_classification_and_pool_guard() {
    EXPECT_EQ(static_cast<int>(classify_npc_pop_rva(0x67ea20ULL)), static_cast<int>(NpcPopKind::Named));
    EXPECT_EQ(static_cast<int>(classify_npc_pop_rva(0x67edd8ULL)), static_cast<int>(NpcPopKind::Named));
    EXPECT_EQ(static_cast<int>(classify_npc_pop_rva(0x687d28ULL)), static_cast<int>(NpcPopKind::Crowd));
    EXPECT_EQ(static_cast<int>(classify_npc_pop_rva(0x687f58ULL)), static_cast<int>(NpcPopKind::Crowd));
    EXPECT_EQ(static_cast<int>(classify_npc_pop_rva(0x6a1454ULL)), static_cast<int>(NpcPopKind::Other));

    Config cfg;
    cfg.draw_distance = true;
    // Default npc_dist_mult is stock 1.0x so enabling draw_distance never starves quest NPCs, UMs, or enemy waves.
    EXPECT_NEAR(cfg.npc_dist_mult, 1.0f, 1e-6f);
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Named), 1.0f, 1e-6f);
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Crowd), 1.0f, 1e-6f);
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Other), 1.0f, 1e-6f);

    // Explicit opt-in npc_dist_mult with npc_pool_guard protects field entities/enemies (1.0x) and caps crowd (1.25x).
    cfg.npc_dist_mult = 4.0f;
    cfg.npc_pool_guard = true;

    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Named), 4.0f, 1e-6f);
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Crowd), 1.25f, 1e-6f);
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Other), 1.0f, 1e-6f);

    cfg.npc_pool_guard = false;
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Crowd), 4.0f, 1e-6f);
    EXPECT_NEAR(effective_npc_mult(cfg, NpcPopKind::Other), 4.0f, 1e-6f);
}

struct Pair { int left = 0, right = 0; };
Pair pair_state;
std::mutex pair_mu;
std::atomic<uint64_t> pair_seq{0};

void test_snapshot_and_gpu_gates() {
    using namespace nxrt::extras;
    std::atomic<bool> failed{false};
    auto write = [] {
        for (int i = 0; i < 10000; ++i) {
            std::lock_guard lock(pair_mu);
            ++pair_state.left;
            ++pair_state.right;
            pair_seq.fetch_add(1, std::memory_order_release);
        }
    };
    auto read = [&] {
        for (int i = 0; i < 20000; ++i) {
            auto copy = live_snapshot<pair_state, pair_mu, pair_seq>();
            if (copy.left != copy.right) failed = true;
        }
    };
    std::thread a(write), b(write), c(read), d(read);
    a.join(); b.join(); c.join(); d.join();
    EXPECT_TRUE(!failed && pair_state.left == 20000);

    CaptureStatus capture;
    EXPECT_TRUE(capture.begin());
    EXPECT_TRUE(!capture.valid && !capture.begin());
    capture = {};
    EXPECT_TRUE(capture.begin());
    capture.valid = true;
    capture = {};
    EXPECT_TRUE(!capture.valid && !capture.attempted);
    PendingReadback pending{77};
    for (int i = 0; i < 12; ++i) EXPECT_TRUE(!pending.retire(76));
    EXPECT_TRUE(pending.retire(77));
    EXPECT_TRUE(!pending.retire(78));
}

void test_preset_io() {
    using namespace nxrt::extras;
    namespace fs = std::filesystem;
    const fs::path dir = fs::current_path() / "preset-fixture";
    const auto path = dir / "test.json";
    PbrLookDevLive src{}, dst{};
    src.enabled = true;
    dst.enabled = false;
    src.gtao_strength = 1.25f;
    bool portable = false;
    EXPECT_TRUE(write_preset_file(path, src, true));
    EXPECT_TRUE(read_preset_file(path, dst, &portable));
    EXPECT_TRUE(portable && !dst.enabled && dst.gtao_strength == 1.25f);
    EXPECT_TRUE(write_preset_file(path, src));
    EXPECT_TRUE(read_preset_file(path, dst, &portable));
    EXPECT_TRUE(!portable && dst.enabled);
    std::ifstream in(path);
    std::string text((std::istreambuf_iterator<char>(in)), {});
    in.close();
    dst.enabled = false;
    EXPECT_TRUE(!parse_preset(text.substr(0, text.size()/2), dst));
    EXPECT_TRUE(!parse_preset("{\"enabled\":true}", dst));
    EXPECT_TRUE(!parse_preset("{\"enabled\":false," + text.substr(1), dst));
    auto pos = text.find("1.25");
    EXPECT_TRUE(pos != text.npos);
    if (pos != text.npos) {
        for (auto bad : {"null", "true", "1e999", "nan", "99", "01", "1.", "\"1\""}) {
            auto corrupt = text;
            corrupt.replace(pos, 4, bad);
            EXPECT_TRUE(!parse_preset(corrupt, dst));
        }
    }
    EXPECT_TRUE(!dst.enabled);
    if (fs::create_directory(dir / "test.json.tmp")) {
        EXPECT_TRUE(!write_preset_file(path, dst));
        EXPECT_TRUE(read_preset_file(path, dst) && dst.enabled);
        fs::remove(dir / "test.json.tmp");
    }
    fs::create_directory(dir / "occupied");
    EXPECT_TRUE(!write_preset_file(dir / "occupied", src));
    EXPECT_TRUE(fs::is_directory(dir / "occupied"));
}

}  // namespace

int main() {
    test_snapshot_and_gpu_gates();
    test_preset_io();
    test_defaults_are_stock_no_ops();
    test_sanitize_bounds_and_nan();
    test_smart_lod_capping();
    test_grass_scaling();
    test_npc_classification_and_pool_guard();
    if (g_failures == 0) {
        std::printf("ALL xc2_gfx_enhance_logic tests passed.\n");
        return 0;
    }
    std::fprintf(stderr, "%d test failure(s).\n", g_failures);
    return 1;
}
