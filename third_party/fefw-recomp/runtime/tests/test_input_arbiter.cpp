// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_framework.h"
#include "nxrt/input_arbiter.h"

NXTEST_GROUP(input_arbiter)

using nxrt::input::ArbitratedOutput;
using nxrt::input::InputArbiter;
using nxrt::input::InputLayerId;
using nxrt::input::LayerPolicy;
using nxrt::input::RawInputSample;

namespace {
constexpr uint64_t kBtnA = 1ull << 0;
constexpr uint64_t kBtnB = 1ull << 1;
constexpr uint64_t kBtnX = 1ull << 2;
}  // namespace

NXTEST(priority_stack_and_higher_layer_guard) {
    InputArbiter a;
    CHECK_EQ(a.active_owner(), InputLayerId::Game);
    CHECK(!a.has_higher_active_layer(InputLayerId::ModalOverlay));

    a.set_layer_active(InputLayerId::ModalOverlay, true, LayerPolicy::modal_all());
    CHECK_EQ(a.active_owner(), InputLayerId::ModalOverlay);
    CHECK(!a.has_higher_active_layer(InputLayerId::ModalOverlay));
    CHECK(a.has_higher_active_layer(InputLayerId::CameraTool));

    a.set_layer_active(InputLayerId::DebugMenu, true, LayerPolicy::modal_all());
    CHECK_EQ(a.active_owner(), InputLayerId::DebugMenu);
    CHECK(a.has_higher_active_layer(InputLayerId::ModalOverlay));

    a.set_layer_active(InputLayerId::SoftKeyboard, true, LayerPolicy::modal_all());
    CHECK_EQ(a.active_owner(), InputLayerId::SoftKeyboard);
    CHECK(a.has_higher_active_layer(InputLayerId::DebugMenu));

    a.set_layer_active(InputLayerId::SoftKeyboard, false);
    CHECK_EQ(a.active_owner(), InputLayerId::DebugMenu);
}

NXTEST(gamepad_close_latches_buttons_until_release) {
    InputArbiter a;
    a.set_layer_active(InputLayerId::ModalOverlay, true, LayerPolicy::modal_all());

    // Holding A inside modal (e.g. confirming a picker row)
    RawInputSample s1{1, kBtnA, 0, 0, 0, 0, true};
    ArbitratedOutput o1 = a.route(s1);
    CHECK_EQ(o1.game_pad_buttons, 0ull);
    CHECK_EQ(o1.owner, InputLayerId::ModalOverlay);

    // Modal closes on A confirm while A is still physically held
    a.set_layer_active(InputLayerId::ModalOverlay, false);
    RawInputSample s2{2, kBtnA, 0, 0, 0, 0, true};
    ArbitratedOutput o2 = a.route(s2);
    CHECK_EQ(o2.game_pad_buttons, 0ull);          // closing sample must not leak
    CHECK((a.release_mask() & kBtnA) != 0);

    // Next sample: A still held, B freshly pressed -> A still suppressed, B allowed!
    RawInputSample s3{3, kBtnA | kBtnB, 0, 0, 0, 0, true};
    ArbitratedOutput o3 = a.route(s3);
    CHECK_EQ(o3.game_pad_buttons, kBtnB);
    CHECK((o3.suppressed_buttons & kBtnA) != 0);

    // A released -> leaves release_mask
    RawInputSample s4{4, 0, 0, 0, 0, 0, true};
    ArbitratedOutput o4 = a.route(s4);
    CHECK_EQ(o4.game_pad_buttons, 0ull);
    CHECK_EQ(a.release_mask(), 0ull);

    // Fresh press of A now reaches Game
    RawInputSample s5{5, kBtnA, 0, 0, 0, 0, true};
    ArbitratedOutput o5 = a.route(s5);
    CHECK_EQ(o5.game_pad_buttons, kBtnA);
}

NXTEST(cross_device_esc_close_latches_held_gamepad_button) {
    InputArbiter a;
    a.set_layer_active(InputLayerId::ModalOverlay, true, LayerPolicy::modal_all());

    // Main thread closes modal via keyboard Esc BEFORE HID thread sees A pressed inside modal,
    // while player's finger is already holding gamepad A.
    a.set_layer_active(InputLayerId::ModalOverlay, false);

    RawInputSample s1{1, kBtnA, 25000, 0, 0, 0, true};
    ArbitratedOutput o1 = a.route(s1);
    CHECK_EQ(o1.game_pad_buttons, 0ull);
    CHECK_EQ(o1.game_lx, 0);
    CHECK((a.release_mask() & kBtnA) != 0);
    CHECK(a.left_stick_latched());

    // Stick still deflected and A still held -> both stay suppressed
    RawInputSample s2{2, kBtnA, 20000, 0, 0, 0, true};
    ArbitratedOutput o2 = a.route(s2);
    CHECK_EQ(o2.game_pad_buttons, 0ull);
    CHECK_EQ(o2.game_lx, 0);

    // Release A and return stick to deadzone -> re-arms
    RawInputSample s3{3, 0, 1000, -500, 0, 0, true};
    ArbitratedOutput o3 = a.route(s3);
    CHECK_EQ(o3.game_pad_buttons, 0ull);
    CHECK(!a.left_stick_latched());

    // New input reaches Game cleanly
    RawInputSample s4{4, kBtnX, 18000, 0, 0, 0, true};
    ArbitratedOutput o4 = a.route(s4);
    CHECK_EQ(o4.game_pad_buttons, kBtnX);
    CHECK_EQ(o4.game_lx, 18000);
}

NXTEST(camera_tool_blocks_gamepad_and_axes_and_rearms_cleanly) {
    InputArbiter a;
    a.set_layer_active(InputLayerId::CameraTool, true, LayerPolicy::modal_all());

    RawInputSample s1{1, kBtnA | kBtnB, 30000, -25000, 15000, 12000, true};
    ArbitratedOutput o1 = a.route(s1);
    CHECK_EQ(o1.owner, InputLayerId::CameraTool);
    CHECK_EQ(o1.game_pad_buttons, 0ull);
    CHECK_EQ(o1.game_lx, 0);
    CHECK_EQ(o1.game_ly, 0);
    CHECK_EQ(o1.game_rx, 0);
    CHECK_EQ(o1.game_ry, 0);
    CHECK(o1.block_game_keyboard);
    CHECK(o1.block_game_mouse);

    // Exiting CameraTool while holding buttons and sticks deflected
    a.set_layer_active(InputLayerId::CameraTool, false);
    RawInputSample s2{2, kBtnA, 30000, 0, 15000, 0, true};
    ArbitratedOutput o2 = a.route(s2);
    CHECK_EQ(o2.game_pad_buttons, 0ull);
    CHECK_EQ(o2.game_lx, 0);
    CHECK_EQ(o2.game_rx, 0);

    // Left stick returns to deadzone, right still deflected -> only left re-arms
    RawInputSample s3{3, 0, 0, 0, 15000, 0, true};
    a.route(s3);
    CHECK(!a.left_stick_latched());
    CHECK(a.right_stick_latched());

    RawInputSample s4{4, 0, 12000, 0, 15000, 0, true};
    ArbitratedOutput o4 = a.route(s4);
    CHECK_EQ(o4.game_lx, 12000);
    CHECK_EQ(o4.game_rx, 0);
}

NXTEST(focus_loss_and_device_reset_latch_neutral_baseline) {
    InputArbiter a;
    RawInputSample s1{1, kBtnA, 20000, 0, 0, 0, false};  // unfocused
    ArbitratedOutput o1 = a.route(s1);
    CHECK_EQ(o1.game_pad_buttons, 0ull);
    CHECK_EQ(o1.game_lx, 0);

    // Regaining focus while A and stick still held -> suppressed until released/centered
    RawInputSample s2{2, kBtnA, 20000, 0, 0, 0, true};
    ArbitratedOutput o2 = a.route(s2);
    CHECK_EQ(o2.game_pad_buttons, 0ull);
    CHECK_EQ(o2.game_lx, 0);

    // Explicit device reset also latches
    a.route(RawInputSample{3, 0, 0, 0, 0, 0, true});
    a.on_focus_lost_or_device_reset();
    ArbitratedOutput o4 = a.route(RawInputSample{4, kBtnB, 0, 0, 0, 0, true});
    CHECK_EQ(o4.game_pad_buttons, 0ull);
}
