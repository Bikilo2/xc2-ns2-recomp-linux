// SPDX-License-Identifier: GPL-3.0-or-later
// Lightweight on-demand F2 Voice Studio audio player:
//   - Lazily indexes <romfs>/sound/{jp,en}.pck (Wwise AKPK + Voice_voice / Voice_voice_ira)
//   - Decodes single Wwise Opus (0x3041) WEM clips via libavcodec into 48 kHz stereo PCM
//   - Computes 20 ms RMS loudness envelope for real-time lip-sync in StudioViewport
//   - Plays via shared-mode Windows waveOut (zero interference with game XAudio2, zero handles when idle)
#pragma once

#include <cstdint>
#include <string>

#include "xc2_voice_curation.h"

namespace xc2::voice::player {

enum class AudioLang : uint8_t {
    Jp = 0,
    En = 1,
};

struct PlayRequest {
    std::string event_name;
    uint16_t    speaker_id    = 0;
    std::string speaker_name;
    uint32_t    speaker_color = 0x38BDF8FFu;
    std::string subtitle;
    float       duration_hint = 0.f;
    VoiceMood   mood          = VoiceMood::Neutral;
};

struct PlayStatus {
    bool        playing       = false;
    bool        indexed       = false;
    bool        jp_available  = false;
    bool        en_available  = false;
    AudioLang   audio_lang    = AudioLang::Jp;
    float       volume        = 0.85f;
    std::string event_name;
    uint16_t    speaker_id    = 0;
    std::string speaker_name;
    uint32_t    speaker_color = 0x38BDF8FFu;
    std::string subtitle;
    float       elapsed_sec   = 0.f;
    float       duration_sec  = 0.f;
    float       lip_envelope  = 0.f; // Real-time 0..1 smoothed RMS mouth openness
    VoiceMood   mood          = VoiceMood::Neutral;
};

// Lazily indexes jp.pck / en.pck once (safe to call repeatedly; no-op once indexed).
void ensure_indexed();

// Returns true if the given event resolves to a playable WEM in the active or any language pack.
bool has_event(const std::string& event_name);
bool has_any_pack();

// Immediately begins playback of `req` (interrupts any currently playing clip cleanly).
bool play(const PlayRequest& req);

// Immediately stops playback and releases the waveOut device handle (0 idle overhead).
void stop();

// Clean shutdown on process exit.
void shutdown();

// Audio language & volume controls (independent of game master audio stream, scaled by master volume).
void set_audio_lang(AudioLang lang);
AudioLang audio_lang();
void set_volume(float vol_01);
float volume();

// Live-updates speaker name & subtitle text of the currently playing clip (e.g. on F2 CN/EN switch).
void update_display_text(const std::string& speaker_name, const std::string& subtitle);

// Called from F2 on_tick() while F2 is open to advance playback clock & release device on completion.
void tick();

// Thread-safe snapshot for F2 UI rendering and StudioViewport lip-sync driving.
PlayStatus status();

}  // namespace xc2::voice::player
