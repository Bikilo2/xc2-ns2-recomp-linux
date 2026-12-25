// SPDX-License-Identifier: GPL-3.0-or-later
// Top-level facade for XC2 Native-Style Voice Visualization System.
#pragma once
#include <cstdint>

#include "nxrt/overlay.h"
#include "xc2_voice_db.h"

namespace xc2::voice {

// Initialize with guest main module base (0x7100000000) and read [xc2] voice_* config keys.
void init(uint64_t main_base);
void shutdown();

// Read-only access to the loaded voice subtitle database and UI language (for F2 Voice Studio).
const VoiceDatabase& database();
// Lazily loads & caches an alternate language subtitle pack (e.g. "en" or "zh_hans") on demand,
// falling back to the primary database() if that pack is not installed.
const VoiceDatabase& database_for_lang(const std::string& lang_stem);
VoiceUILang ui_language();

// Toggle voice subtitles live (F5), Voice Log history panel (Ctrl+F5), and density preset (Shift+F5).
void toggle();
void toggle_log();
void cycle_density();
bool enabled();
bool debug_enabled();

// Phase 1 mock verification helpers (F6 / F7 / F8 when voice_debug or Ctrl+key is used).
// scenario: 0 = P0 Post-Battle Banter, 1 = P1 Combat Break + Driver/Blade Merge, 2 = P1 Aggro/Heal cycle.
void trigger_mock(int scenario);
void toggle_mock_combat_mode();

// Per-frame state update (polls SoundManager and advances VoiceDirector once per frame; separated from draw()).
void tick();

// Pure read-only HUD draw callback invoked alongside xc2::nav::draw() (safe for multi-canvas / stereo).
void draw(const nxrt::gfx::HudCanvas& c);

}  // namespace xc2::voice
