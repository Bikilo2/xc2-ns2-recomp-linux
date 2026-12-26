// SPDX-License-Identifier: GPL-3.0-or-later
// Wardrobe for XC2 3.0.1: pick each Driver's and Blade's outfit from F1 > Gameplay, applied live and purely visual.
#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "xc2_wardrobe_logic.h"
#include "nxrt/abi.h"

namespace nxrt::play {
struct GameChoice;
}

namespace xc2::wardrobe {

struct ModLook {
    Kind kind;
    uint32_t id;
    std::string key, value, model, en, zh;
};
// Copy only after game-thread publication. No Guest access on the UI thread.
bool published_looks(std::vector<ModLook>& out);

// GameActions polls on the game thread. No independent party reload here.
uint64_t poll_changes(::Ctx* c);
bool affects(uint64_t dirty, Kind kind, uint32_t id);
void arm_301(uint64_t main_base);

// The per-character rows for F1 > Gameplay, shown under the [xc2] wardrobe toggle.
const nxrt::play::GameChoice* f1_choices(unsigned* count);

// Bind the live destination slice inside play_defaults' combined_choices array so deferred mod discovery
// (publish_mod_options) updates the rows play_ui actually reads (issue #246).
void bind_f1_choices(nxrt::play::GameChoice* dst, unsigned count);

}  // namespace xc2::wardrobe
