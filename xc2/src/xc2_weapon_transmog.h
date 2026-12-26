// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include "xc2_appearance_logic.h"

namespace xc2::weapon_transmog {

// Registers the 3.0.1 inline weapon-resource hooks and loads saved slot overrides (default OFF).
void arm_301(uint64_t main_base);

// Game thread only. Reports effective differences, not serialization changes.
actions::WeaponChanges poll_changes();

// Renders the dual-pane Blade/weapon transmog selector inside F1 > Gameplay when enabled.
void draw_f1_ui(bool lang_zh);

bool enabled();

}  // namespace xc2::weapon_transmog
