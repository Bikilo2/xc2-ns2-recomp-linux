// SPDX-License-Identifier: GPL-3.0-or-later
// Zero-Relift Read-Only Monster Encounter / Kill / Unique Monster Clear-Time Tracker.
// Wraps retail 3.0.1 pure vtable async task callbacks (0x655e90 / 0x656050 / 0x656240)
// without touching guest memory or .sav files; persists atomically to <save_root>_codex/progress.json.
#pragma once

#include <cstdint>
#include "ui/xc2_codex_progress.h"

namespace xc2::codex_tracker {

// Arms retail 3.0.1 read-only vtable listeners and loads existing sidecar progress. Idempotent.
void arm_301(uint64_t main_base);

// Flushes pending sidecar progress atomically and stops the background debounce writer thread.
void shutdown();

// Thread-safe copy of the in-memory sidecar kill/encounter state.
xc2::codex::SidecarProgress snapshot();

// Monotonically increasing revision bumped on every load/encounter/kill event.
uint64_t revision();

// Explicit user edits must report disk errors and never replace pending kill records.
bool save_wardrobe(const codex::LookBook& presets, const std::vector<std::string>& unlocks);

}  // namespace xc2::codex_tracker
