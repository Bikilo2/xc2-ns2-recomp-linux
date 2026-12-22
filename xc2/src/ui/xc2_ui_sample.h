// SPDX-License-Identifier: GPL-3.0-or-later
// ConduitRT Step 1 read-only acceptance sample cards ([xc2] ui_conduit, default false).
// Registers two independent RGBA16F Linear Premultiplied canvases (Toast + ModalHub):
//   - Toast:    persistent verification card (45-deg beveled SDF, diamond-clipped shared face.wilay portrait,
//               Linear Premultiplied CJK+ASCII text, 5-step translucent grayscale swatch).
//   - ModalHub: F2-toggled Quick Hub skeleton verifying InputArbiter priority, cross-device release latch,
//               and 21:9 safe-zone centering. Strictly read-only (zero Guest writes).
#pragma once

namespace xc2::ui {

void init_conduit_sample();
void shutdown_conduit_sample();

bool conduit_sample_enabled();

// Called on the HID poll thread: handles F2 toggle / Esc / gamepad B close strictly through InputArbiter.
void poll_conduit_sample_input(bool focused, bool f2_edge, bool esc_edge, bool pad_b_edge);

// Called once per frame on the presenting thread (separated from pure read-only draw callbacks).
void tick_conduit_sample(float dt_sec);

}  // namespace xc2::ui
