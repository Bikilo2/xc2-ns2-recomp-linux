// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace xc2::actions {
// Install after wardrobe and weapon hooks. Only this game-thread callback submits appearance changes.
void arm_301(uint64_t main_base);
// Request a field refresh of the active look without writing any settings.
void request_appearance_refresh();
// Serialize F2's multi-key write with sampling both sets of hooks. No Guest calls on the UI thread.
bool apply_appearance(const std::vector<std::pair<std::string, std::string>>& changes, std::string* error);
} // namespace xc2::actions
