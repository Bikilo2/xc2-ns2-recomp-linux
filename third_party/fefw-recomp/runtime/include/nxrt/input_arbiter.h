// SPDX-License-Identifier: GPL-3.0-or-later
// Game-agnostic input ownership & focus-stack arbiter (ConduitRT).
//
// Design invariants:
//   - Lock-free cross-thread publication: main/UI threads publish layer transitions via a single atomic
//     bitmask + close_epoch word; the 5 ms HID polling thread reads it once per sample in route() with
//     zero mutexes and zero jitter.
//   - Strict layer priority: SoftKeyboard > DebugMenu > ModalOverlay > CameraTool > ChordHook > Game.
//   - Cross-device release latch: whenever ANY layer closes (whether by gamepad B/A, keyboard Esc,
//     mouse click, focus loss, or programmatic close), route() latches all currently held gamepad
//     buttons into release_mask and requires deflected analog sticks to return inside the deadzone
//     before re-arming game input. The closing sample itself never leaks to lower layers.
#pragma once

#include <atomic>
#include <cstdint>

namespace nxrt::input {

enum class InputLayerId : uint8_t {
    SoftKeyboard = 0,
    DebugMenu    = 1,
    ModalOverlay = 2,
    CameraTool   = 3,
    ChordHook    = 4,
    Game         = 5,
};

struct LayerPolicy {
    bool capture_gamepad  = false;
    bool capture_keyboard = false;
    bool capture_mouse    = false;
    bool capture_axes     = false;

    static constexpr LayerPolicy modal_all() {
        return {true, true, true, true};
    }
};

struct RawInputSample {
    uint64_t seq = 0;
    uint64_t pad_buttons = 0;
    int16_t  lx = 0, ly = 0, rx = 0, ry = 0;
    bool     window_focused = true;
};

struct ArbitratedOutput {
    InputLayerId owner = InputLayerId::Game;
    uint64_t game_pad_buttons = 0;   // buttons safe to forward to Game after capture & release_mask
    uint64_t suppressed_buttons = 0; // buttons held back (active capture + release_mask)
    int16_t  game_lx = 0, game_ly = 0, game_rx = 0, game_ry = 0;
    bool     block_game_keyboard = false;
    bool     block_game_mouse = false;
    bool     block_game_axes = false;
};

class InputArbiter {
public:
    static constexpr int16_t kDefaultDeadzone = 4096;

    InputArbiter() = default;
    InputArbiter(const InputArbiter&) = delete;
    InputArbiter& operator=(const InputArbiter&) = delete;

    // Thread-safe, lock-free layer state update (callable from main/UI/HID threads).
    // Transitioning active -> inactive atomically bumps close_epoch so the next HID route()
    // latches held buttons across devices (e.g. Esc closing a modal while gamepad A is held).
    void set_layer_active(InputLayerId layer, bool active, const LayerPolicy& policy = {});

    // Thread-safe, lock-free notification of focus loss, device hotplug, or soft-keyboard exit.
    // Forces neutral-baseline re-latch on the next HID route() call.
    void on_focus_lost_or_device_reset();

    // Lock-free queries (callable from any thread).
    bool is_layer_active(InputLayerId layer) const;
    bool has_higher_active_layer(InputLayerId layer) const;
    InputLayerId active_owner() const;
    bool blocks_game_keyboard() const;
    bool blocks_game_mouse() const;
    bool blocks_game_gamepad() const;

    // Synchronous arbitration on the HID poll thread before writing Npad slots.
    // Single-consumer (HID poll thread); lock-free against set_layer_active().
    ArbitratedOutput route(const RawInputSample& sample);

    // Diagnostic / test inspection of current HID-thread latch state.
    uint64_t release_mask() const { return release_mask_; }
    bool left_stick_latched() const { return left_needs_deadzone_; }
    bool right_stick_latched() const { return right_needs_deadzone_; }

    // Resets all state (intended for unit tests and shutdown).
    void reset();

private:
    static constexpr uint32_t kNumTrackedLayers = 5;  // SoftKeyboard..ChordHook
    static constexpr uint32_t kBitsPerLayer = 5;      // active, pad, kb, mouse, axes
    static constexpr uint64_t kLayerMask = 0x1Full;

    static constexpr uint32_t layer_shift(InputLayerId layer) {
        return static_cast<uint32_t>(layer) * kBitsPerLayer;
    }
    static constexpr uint64_t pack_policy(bool active, const LayerPolicy& p) {
        if (!active) return 0ull;
        return 1ull
             | (p.capture_gamepad  ? 2ull  : 0ull)
             | (p.capture_keyboard ? 4ull  : 0ull)
             | (p.capture_mouse    ? 8ull  : 0ull)
             | (p.capture_axes     ? 16ull : 0ull);
    }

    // Lower 25 bits: 5 tracked layers * 5 bits; upper 32 bits: monotonic close_epoch.
    std::atomic<uint64_t> state_{0};
    std::atomic<bool> reset_pending_{false};

    // HID-thread-local arbitration state (single consumer: route()).
    uint32_t last_close_epoch_ = 0;
    uint32_t last_active_bits_ = 0;
    bool     prev_focused_ = true;
    bool     prev_cap_pad_ = false;
    bool     prev_cap_axes_ = false;
    uint64_t prev_pad_buttons_ = 0;
    uint64_t release_mask_ = 0;
    bool     left_needs_deadzone_ = false;
    bool     right_needs_deadzone_ = false;
};

// Process-wide ConduitRT arbiter shared by Overlay, Play, and game input sources.
InputArbiter& global_arbiter();

}  // namespace nxrt::input
