// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/input_arbiter.h"

#include <cstdlib>

namespace nxrt::input {
namespace {

inline bool outside_deadzone(int16_t x, int16_t y) {
    const int ax = std::abs(static_cast<int>(x));
    const int ay = std::abs(static_cast<int>(y));
    return ax > InputArbiter::kDefaultDeadzone || ay > InputArbiter::kDefaultDeadzone;
}

inline uint32_t extract_close_epoch(uint64_t word) {
    return static_cast<uint32_t>(word >> 32);
}

inline uint32_t extract_active_bits(uint64_t word) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < 5u; ++i) {
        if ((word >> (i * 5u)) & 1ull) mask |= (1u << i);
    }
    return mask;
}

inline InputLayerId highest_owner_from(uint64_t word) {
    for (uint32_t i = 0; i < 5u; ++i) {
        if ((word >> (i * 5u)) & 1ull) return static_cast<InputLayerId>(i);
    }
    return InputLayerId::Game;
}

inline bool any_layer_captures(uint64_t word, uint64_t flag_bit) {
    for (uint32_t i = 0; i < 5u; ++i) {
        const uint64_t bits = (word >> (i * 5u)) & 0x1Full;
        if ((bits & 1ull) && (bits & flag_bit)) return true;
    }
    return false;
}

}  // namespace

void InputArbiter::set_layer_active(InputLayerId layer, bool active, const LayerPolicy& policy) {
    const uint32_t idx = static_cast<uint32_t>(layer);
    if (idx >= kNumTrackedLayers) return;
    const uint32_t shift = layer_shift(layer);
    const uint64_t clear_mask = kLayerMask << shift;
    const uint64_t new_bits = pack_policy(active, policy) << shift;

    uint64_t cur = state_.load(std::memory_order_relaxed);
    for (;;) {
        const bool was_active = ((cur >> shift) & 1ull) != 0;
        uint32_t epoch = extract_close_epoch(cur);
        if (was_active && !active) {
            ++epoch;
        }
        const uint64_t next = (cur & ~clear_mask & 0x00000000FFFFFFFFull)
                            | new_bits
                            | (static_cast<uint64_t>(epoch) << 32);
        if (next == cur) return;
        if (state_.compare_exchange_weak(cur, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            return;
        }
    }
}

void InputArbiter::on_focus_lost_or_device_reset() {
    reset_pending_.store(true, std::memory_order_release);
    uint64_t cur = state_.load(std::memory_order_relaxed);
    for (;;) {
        const uint32_t epoch = extract_close_epoch(cur) + 1u;
        const uint64_t next = (cur & 0x00000000FFFFFFFFull) | (static_cast<uint64_t>(epoch) << 32);
        if (state_.compare_exchange_weak(cur, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            return;
        }
    }
}

bool InputArbiter::is_layer_active(InputLayerId layer) const {
    const uint32_t idx = static_cast<uint32_t>(layer);
    if (idx >= kNumTrackedLayers) return false;
    const uint64_t word = state_.load(std::memory_order_acquire);
    return ((word >> layer_shift(layer)) & 1ull) != 0;
}

bool InputArbiter::has_higher_active_layer(InputLayerId layer) const {
    const uint32_t limit = static_cast<uint32_t>(layer);
    const uint64_t word = state_.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < limit && i < kNumTrackedLayers; ++i) {
        if ((word >> (i * kBitsPerLayer)) & 1ull) return true;
    }
    return false;
}

InputLayerId InputArbiter::active_owner() const {
    return highest_owner_from(state_.load(std::memory_order_acquire));
}

bool InputArbiter::blocks_game_keyboard() const {
    return any_layer_captures(state_.load(std::memory_order_acquire), 4ull);
}

bool InputArbiter::blocks_game_mouse() const {
    return any_layer_captures(state_.load(std::memory_order_acquire), 8ull);
}

bool InputArbiter::blocks_game_gamepad() const {
    return any_layer_captures(state_.load(std::memory_order_acquire), 2ull);
}

ArbitratedOutput InputArbiter::route(const RawInputSample& sample) {
    const uint64_t word = state_.load(std::memory_order_acquire);
    const uint32_t close_epoch = extract_close_epoch(word);
    const uint32_t active_bits = extract_active_bits(word);
    const bool did_reset = reset_pending_.exchange(false, std::memory_order_acq_rel);

    const bool cap_pad   = any_layer_captures(word, 2ull);
    const bool cap_kb    = any_layer_captures(word, 4ull);
    const bool cap_mouse = any_layer_captures(word, 8ull);
    const bool cap_axes  = any_layer_captures(word, 16ull);

    const bool layer_closed = (close_epoch != last_close_epoch_)
                           || ((last_active_bits_ & ~active_bits) != 0)
                           || (prev_cap_pad_ && !cap_pad)
                           || (prev_cap_axes_ && !cap_axes);
    const bool focus_changed = (sample.window_focused != prev_focused_);
    const bool unfocused = !sample.window_focused;

    // Cross-device close, focus loss, or device reset: latch all currently held buttons and
    // require deflected sticks to return inside deadzone before re-arming game input.
    if (layer_closed || did_reset || focus_changed || unfocused) {
        release_mask_ |= (sample.pad_buttons | prev_pad_buttons_);
        if (outside_deadzone(sample.lx, sample.ly) || prev_cap_axes_ || did_reset || unfocused) {
            left_needs_deadzone_ = true;
        }
        if (outside_deadzone(sample.rx, sample.ry) || prev_cap_axes_ || did_reset || unfocused) {
            right_needs_deadzone_ = true;
        }
    }

    // While a layer actively captures gamepad/axes, keep latching held buttons/sticks so
    // any release transition (even if triggered asynchronously between polls) cannot leak.
    if (cap_pad) {
        release_mask_ |= sample.pad_buttons;
    }
    if (cap_axes) {
        left_needs_deadzone_ = true;
        right_needs_deadzone_ = true;
    }

    // Only buttons physically released leave the release mask.
    release_mask_ &= sample.pad_buttons;

    // Re-arm sticks once they physically return inside deadzone (when not captured and focused).
    if (!cap_axes && !unfocused && !layer_closed && !did_reset) {
        if (left_needs_deadzone_ && !outside_deadzone(sample.lx, sample.ly)) {
            left_needs_deadzone_ = false;
        }
        if (right_needs_deadzone_ && !outside_deadzone(sample.rx, sample.ry)) {
            right_needs_deadzone_ = false;
        }
    }

    ArbitratedOutput out;
    out.owner = highest_owner_from(word);
    out.block_game_keyboard = cap_kb || unfocused || layer_closed;
    out.block_game_mouse = cap_mouse || unfocused || layer_closed;
    out.block_game_axes = cap_axes || unfocused || layer_closed;

    // Closing sample itself still belongs to the closing owner and never leaks to Game.
    if (cap_pad || unfocused || layer_closed || did_reset) {
        out.game_pad_buttons = 0;
        out.suppressed_buttons = sample.pad_buttons;
    } else {
        out.suppressed_buttons = sample.pad_buttons & release_mask_;
        out.game_pad_buttons = sample.pad_buttons & ~release_mask_;
    }

    if (out.block_game_axes || did_reset) {
        out.game_lx = 0;
        out.game_ly = 0;
        out.game_rx = 0;
        out.game_ry = 0;
    } else {
        out.game_lx = left_needs_deadzone_ ? 0 : sample.lx;
        out.game_ly = left_needs_deadzone_ ? 0 : sample.ly;
        out.game_rx = right_needs_deadzone_ ? 0 : sample.rx;
        out.game_ry = right_needs_deadzone_ ? 0 : sample.ry;
    }

    last_close_epoch_ = close_epoch;
    last_active_bits_ = active_bits;
    prev_focused_ = sample.window_focused;
    prev_cap_pad_ = cap_pad;
    prev_cap_axes_ = cap_axes;
    prev_pad_buttons_ = sample.pad_buttons;
    return out;
}

void InputArbiter::reset() {
    state_.store(0, std::memory_order_release);
    reset_pending_.store(false, std::memory_order_release);
    last_close_epoch_ = 0;
    last_active_bits_ = 0;
    prev_focused_ = true;
    prev_cap_pad_ = false;
    prev_cap_axes_ = false;
    prev_pad_buttons_ = 0;
    release_mask_ = 0;
    left_needs_deadzone_ = false;
    right_needs_deadzone_ = false;
}

InputArbiter& global_arbiter() {
    static InputArbiter s_arbiter;
    return s_arbiter;
}

}  // namespace nxrt::input
