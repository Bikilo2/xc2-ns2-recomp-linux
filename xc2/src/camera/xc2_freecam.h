// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace xc2::freecam {

// Initializes the 3.0.1 Camera Adapter (Freecam MVP). Always boots in Native mode.
void arm_301(uint64_t main_base);

// Refreshes [xc2] freecam toolkit enable state from nxrt.ini.
void sync_config();

// Called at entry of ml::ScnObjCam::updateViewMatrix (0x7100bbb0c0).
// Captures native main camera pose and, when Freecam is active, injects the 6DoF View matrix
// + FOV before the engine builds projMat and the 6 world-space CPU frustum culling planes.
void on_scn_obj_cam_update(uint64_t cam_ptr);

// Polls keyboard hotkeys (Insert toggle + WASD/Space/Ctrl/Q/E/Z/C/R/FOV/speed) from LiveInput.
void poll_input(bool focused, bool menu_blocked, bool cursor_wanted);

// Feeds relative mouse deltas while Freecam owns mouse look.
void on_mouse_delta(double dx, double dy);

// True when [xc2] freecam toolkit is enabled in F1 > Gameplay.
bool enabled();

// True when Freecam is actively overriding the main 3D camera.
bool is_active();

// True when Freecam needs relative mouse capture (active + focused + no menu/cursor).
bool wants_mouse_capture();

// True when Freecam should suppress game keyboard/stick input (active + lock_game_input).
bool blocks_game_input();

// Renders the Freecam controls, presets, and live telemetry inside F1 > Gameplay.
void draw_f1_ui(bool lang_zh);

}  // namespace xc2::freecam
