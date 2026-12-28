// SPDX-License-Identifier: GPL-3.0-or-later
// Pure data-driven voice curation, KK semantic classification, mood/pose inference,
// and Wwise AKPK / BKHD-HIRC / WEM-Opus binary header parsers (header-only, unit-testable).
#pragma once

#include "ui/xc2_hub_language.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "xc2_voice_types.h"

namespace xc2::voice {

enum class VoiceFilter : uint8_t {
    Featured = 0, // Curated 15-24 signature long lines (official MnuVoice + balanced buckets)
    Daily    = 1, // Banter, bond/chart growth, favorite pouch, daily/weather/exploration
    Combat   = 2, // Battle start, Arts, Specials, Chain, Guard/Danger
    All      = 3, // Every available voiced cue for this speaker (including grunts & short calls)
};

enum class VoiceMood : uint8_t {
    Neutral = 0,
    Warm    = 1,
    Fierce  = 2,
    Shout   = 3,
    Wince   = 4,
};

enum class VoicePoseHint : uint8_t {
    None       = 0,
    BattleIdle = 1,
    Art        = 2,
    Special    = 3,
    Hit        = 4,
};

struct CuratedVoiceLine {
    std::string   event_name;
    uint16_t      speaker_id       = 0;
    uint8_t       kk               = 0;
    uint16_t      nn               = 0;
    uint8_t       priority         = 2;
    float         duration_sec     = 0.f;
    std::string   text;
    VoiceFilter   primary_group    = VoiceFilter::All; // Daily, Combat, or All (grunt/micro)
    VoiceMood     mood             = VoiceMood::Neutral;
    VoicePoseHint pose_hint        = VoicePoseHint::None;
    bool          is_official_menu = false;
    bool          is_featured      = false;
    float         score            = 0.f;
};

struct CuratedSpeakerVoices {
    uint16_t speaker_id = 0;
    bool subtitle_pack_missing = false;
    std::vector<CuratedVoiceLine> all;
    std::vector<size_t> featured_idx;
    std::vector<size_t> daily_idx;
    std::vector<size_t> combat_idx;
    std::vector<size_t> all_idx;

    const std::vector<size_t>& indices_for(VoiceFilter f) const {
        switch (f) {
        case VoiceFilter::Featured: return featured_idx;
        case VoiceFilter::Daily:    return daily_idx;
        case VoiceFilter::Combat:   return combat_idx;
        case VoiceFilter::All:
        default:                    return all_idx;
        }
    }
    bool empty() const { return all.empty(); }
};

// Standard Wwise 32-bit FNV-1 hash over ASCII-lowercased string.
inline uint32_t fnv1_32(std::string_view s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        h = (h * 16777619u) ^ static_cast<uint32_t>(c);
    }
    return h;
}

// Parse canonical XC2 Wwise voice event name:
//   "voice_01440101_Play"   -> sp=1,   kk=44, nn=1
//   "voice_701440101_Play"  -> sp=701, kk=44, nn=1
//   "voice_15530101a_Play"  -> sp=15,  kk=53, nn=1
inline bool parse_voice_event_meta(std::string_view ev, uint16_t& out_sp, uint8_t& out_kk, uint16_t& out_nn) {
    if (ev.size() < 15) return false;
    if (ev.substr(0, 6) != "voice_") return false;
    const size_t play_pos = ev.rfind("_Play");
    if (play_pos == std::string_view::npos || play_pos <= 6) return false;

    std::string_view body = ev.substr(6, play_pos - 6);
    // Strip optional trailing take suffix (e.g. 'a'/'b'/'c' on Poppi alpha / MOMO).
    while (!body.empty() && !std::isdigit(static_cast<unsigned char>(body.back()))) {
        body.remove_suffix(1);
    }
    if (body.size() < 8 || body.size() > 9) return false;
    for (char ch : body) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) return false;
    }

    const size_t sp_len = body.size() - 6;
    uint32_t sp = 0;
    for (size_t i = 0; i < sp_len; ++i) sp = sp * 10u + static_cast<uint32_t>(body[i] - '0');
    const uint32_t kk = static_cast<uint32_t>(body[sp_len] - '0') * 10u +
                        static_cast<uint32_t>(body[sp_len + 1] - '0');
    const uint32_t nn = static_cast<uint32_t>(body[sp_len + 2] - '0') * 10u +
                        static_cast<uint32_t>(body[sp_len + 3] - '0');
    if (sp == 0 || sp >= 1000u) return false;
    out_sp = static_cast<uint16_t>(sp);
    out_kk = static_cast<uint8_t>(kk);
    out_nn = static_cast<uint16_t>(nn);
    return true;
}

// Compute display width units (CJK/kana/hangul = 2, Latin = 1) for language-neutral length scoring.
inline size_t text_width_units(std::string_view s) {
    const std::string tmp(s);
    size_t units = 0;
    for (size_t i = 0; i < tmp.size();) {
        uint32_t cp = 0;
        const size_t step = utf8_decode(tmp, i, cp);
        units += is_wide_codepoint(cp) ? 2u : 1u;
        i += step;
    }
    return units;
}

inline bool is_grunt_or_micro_kk(uint8_t kk, uint8_t priority, size_t width_units, float dur_sec) {
    if (priority >= 3u) return true;
    if (kk == 6u || kk == 38u || kk == 50u) return true;
    // KK=25/46 are single-name partner callouts ("Pyra!", "Brighid!"); exclude short ones from curated tabs.
    if ((kk == 25u || kk == 46u) && (width_units <= 10u || dur_sec < 1.15f)) return true;
    // Extremely short vocalizations (< 0.55s and <= 4 wide units) belong in All only.
    if (width_units <= 4u && dur_sec > 0.f && dur_sec < 0.65f) return true;
    return false;
}

inline VoiceFilter classify_primary_group(uint8_t kk, uint8_t priority, size_t width_units, float dur_sec) {
    if (is_grunt_or_micro_kk(kk, priority, width_units, dur_sec)) return VoiceFilter::All;
    // Daily / Bond / Banter / World / Exploration / Pouch / Merc / Growth
    if (kk == 1u || kk == 41u || kk == 42u || kk == 44u || kk == 48u || kk == 49u ||
        (kk >= 51u && kk <= 98u)) {
        return VoiceFilter::Daily;
    }
    // Combat / Battle start / Arts / Specials / Chain / Guard / Danger
    return VoiceFilter::Combat;
}

inline VoiceMood mood_for_kk(uint8_t kk) {
    switch (kk) {
    case 34: case 35: case 37: case 39: case 40:
        return VoiceMood::Shout;
    case 2: case 4: case 5: case 19: case 20: case 21: case 22: case 23:
    case 24: case 26: case 27: case 28: case 31: case 33: case 45:
        return VoiceMood::Fierce;
    case 7: case 8: case 11: case 14: case 32: case 41: case 81: case 82: case 83:
        return VoiceMood::Wince;
    case 1: case 44: case 49: case 56: case 57: case 58: case 59: case 61: case 62:
    case 66: case 68: case 69: case 74: case 84: case 85: case 86: case 87: case 88:
    case 90: case 93: case 96:
        return VoiceMood::Warm;
    default:
        return VoiceMood::Neutral;
    }
}

inline VoicePoseHint pose_hint_for_kk(uint8_t kk) {
    switch (kk) {
    case 34: case 35: case 40:
        return VoicePoseHint::Special;
    case 39:
        return VoicePoseHint::Art;
    case 7: case 8: case 11: case 12: case 14:
        return VoicePoseHint::Hit;
    case 2: case 4: case 5: case 19: case 20: case 21: case 22: case 23:
    case 24: case 26: case 27: case 28: case 31: case 33: case 45:
        return VoicePoseHint::BattleIdle;
    default:
        return VoicePoseHint::None;
    }
}

inline const char* kk_tag_label(uint8_t kk, bool is_official_menu, bool en) {
    if (is_official_menu) return en ? xc2::ui::loc("Featured") : "精选";
    if (kk == 44u) return en ? xc2::ui::loc("Banter") : "闲聊";
    if (kk == 84u || kk == 85u || kk == 86u || kk == 93u) return en ? xc2::ui::loc("Bond") : "羁绊";
    if (kk == 90u || kk == 73u) return en ? xc2::ui::loc("Resonance") : "同调";
    if (kk == 88u) return en ? xc2::ui::loc("Pouch") : "喜爱";
    if (kk == 34u || kk == 35u || kk == 40u) return en ? xc2::ui::loc("Special") : "必杀";
    if (kk == 39u) return en ? xc2::ui::loc("Art") : "武技";
    if (kk == 5u || kk == 4u || kk == 2u) return en ? xc2::ui::loc("Engage") : "开战";
    if (kk == 31u || kk == 33u || kk == 21u || kk == 26u) return en ? xc2::ui::loc("Tactical") : "战意";
    if (kk == 45u || kk == 14u || kk == 7u || kk == 8u) return en ? xc2::ui::loc("Alert") : "警戒";
    if (kk == 57u || kk == 58u || kk == 59u || kk == 61u || kk == 62u) return en ? xc2::ui::loc("World") : "旅途";
    if (kk == 94u || kk == 95u || kk == 96u || kk == 97u) return en ? xc2::ui::loc("Time") : "时辰";
    if (kk == 66u || kk == 67u || kk == 69u || kk == 71u) return en ? xc2::ui::loc("Merc") : "佣兵";
    if (kk == 74u || kk == 68u) return en ? xc2::ui::loc("Skill") : "特技";
    if (kk == 1u || kk == 48u || kk == 49u) return en ? xc2::ui::loc("Growth") : "成长";
    if (kk == 6u || kk == 38u || kk == 50u) return en ? xc2::ui::loc("Vocal") : "声效";
    return en ? xc2::ui::loc("Daily") : "日常";
}

// Build curated & grouped voice catalog for a single speaker from read-only VoiceDatabase cues.
// `menu_voices` holds optional official showcase event names (CHR_Bl MnuVoice1/2/3).
// `has_audio_fn` (optional) can filter or rank lines that actually exist in the active audio pack.
template <typename HasAudioFn>
inline CuratedSpeakerVoices curate_speaker_voices(
    uint16_t speaker_id,
    const std::unordered_map<std::string, CueEntry>& all_cues,
    const std::array<std::string, 3>& menu_voices,
    HasAudioFn&& has_audio_fn) {
    CuratedSpeakerVoices out{};
    out.speaker_id = speaker_id;
    if (speaker_id == 0) return out;

    std::unordered_set<std::string> menu_set;
    for (const auto& mv : menu_voices) {
        if (!mv.empty()) menu_set.insert(mv);
    }

    for (const auto& [key, cue] : all_cues) {
        if (key.rfind("voice_", 0) != 0) continue;
        uint16_t parsed_sp = 0;
        uint8_t kk = 0;
        uint16_t nn = 0;
        if (!parse_voice_event_meta(key, parsed_sp, kk, nn)) continue;
        const uint16_t eff_sp = cue.speaker_id ? cue.speaker_id : parsed_sp;
        if (eff_sp != speaker_id) continue;
        if (!has_audio_fn(key)) continue;

        const std::string& txt = !cue.text_full.empty() ? cue.text_full : cue.text_compact;
        if (txt.empty()) continue;

        CuratedVoiceLine line{};
        line.event_name       = key;
        line.speaker_id       = speaker_id;
        line.kk               = kk;
        line.nn               = nn;
        line.priority         = static_cast<uint8_t>(cue.priority);
        line.duration_sec     = cue.duration_sec;
        line.text             = txt;
        line.is_official_menu = (menu_set.find(key) != menu_set.end());

        const size_t wunits = text_width_units(txt);
        line.primary_group  = classify_primary_group(kk, line.priority, wunits, cue.duration_sec);
        line.mood           = mood_for_kk(kk);
        line.pose_hint      = pose_hint_for_kk(kk);

        // Iconic expressiveness score: rewards full sentences (1.8s..7.5s) and characterful KKs.
        const float dur_clamped = std::clamp(cue.duration_sec > 0.f ? cue.duration_sec : (wunits * 0.11f), 0.2f, 8.0f);
        float len_bonus = (std::min)(static_cast<float>(wunits), 54.f) * 0.55f + dur_clamped * 3.8f;
        if (dur_clamped < 1.1f) len_bonus *= 0.45f;
        float kk_bonus = 0.f;
        if (kk == 44u) kk_bonus = 18.f;
        else if (kk == 88u || kk == 90u || kk == 93u || kk == 86u || kk == 84u) kk_bonus = 20.f;
        else if (kk == 57u || kk == 58u || kk == 59u || kk == 62u || kk == 66u || kk == 73u || kk == 74u) kk_bonus = 16.f;
        else if (kk == 5u || kk == 26u || kk == 31u || kk == 34u || kk == 35u || kk == 40u || kk == 45u) kk_bonus = 12.f;
        else if (kk == 39u) kk_bonus = 9.f;
        else if (kk == 1u || kk == 48u || kk == 49u || kk == 61u || kk == 94u || kk == 96u || kk == 97u) kk_bonus = 11.f;
        if (line.is_official_menu) kk_bonus += 80.f;
        line.score = len_bonus + kk_bonus;

        out.all.push_back(std::move(line));
    }

    if (out.all.empty()) return out;

    // Sort master array deterministically: higher score first, then event_name for stability.
    std::sort(out.all.begin(), out.all.end(), [](const CuratedVoiceLine& a, const CuratedVoiceLine& b) {
        if (a.is_official_menu != b.is_official_menu) return a.is_official_menu > b.is_official_menu;
        if (std::fabs(a.score - b.score) > 0.01f) return a.score > b.score;
        return a.event_name < b.event_name;
    });

    // Populate All / Daily / Combat indices.
    out.all_idx.reserve(out.all.size());
    for (size_t i = 0; i < out.all.size(); ++i) {
        out.all_idx.push_back(i);
        if (out.all[i].primary_group == VoiceFilter::Daily) {
            out.daily_idx.push_back(i);
        } else if (out.all[i].primary_group == VoiceFilter::Combat) {
            out.combat_idx.push_back(i);
        }
    }

    // Build Featured (~16-24 diverse, iconic long lines):
    // 1) Pin official MnuVoice1/2/3 first.
    // 2) Pull balanced quotas across 5 personality buckets, deduplicating by (kk, nn) take group.
    std::vector<bool> picked(out.all.size(), false);
    std::unordered_set<uint32_t> seen_group; // (kk << 16) | nn
    std::unordered_map<uint8_t, int> kk_counts;

    auto try_pick = [&](size_t idx, int max_per_kk, bool ignore_group_dedup = false) -> bool {
        if (picked[idx]) return false;
        const auto& l = out.all[idx];
        if (!ignore_group_dedup && l.primary_group == VoiceFilter::All) return false;
        const uint32_t gk = (static_cast<uint32_t>(l.kk) << 16) | static_cast<uint32_t>(l.nn);
        if (!ignore_group_dedup && seen_group.count(gk)) return false;
        if (kk_counts[l.kk] >= max_per_kk) return false;
        picked[idx] = true;
        seen_group.insert(gk);
        kk_counts[l.kk]++;
        out.all[idx].is_featured = true;
        out.featured_idx.push_back(idx);
        return true;
    };

    // Pin official showcase lines in MnuVoice1 -> 2 -> 3 order.
    for (const auto& mv : menu_voices) {
        if (mv.empty()) continue;
        for (size_t i = 0; i < out.all.size(); ++i) {
            if (out.all[i].event_name == mv) {
                try_pick(i, 3, /*ignore_group_dedup=*/true);
                break;
            }
        }
    }

    auto pick_bucket = [&](auto pred, int quota, int max_per_kk, float min_dur) {
        int added = 0;
        for (size_t i = 0; i < out.all.size() && added < quota; ++i) {
            const auto& l = out.all[i];
            if (l.primary_group == VoiceFilter::All) continue;
            if (l.duration_sec > 0.f && l.duration_sec < min_dur) continue;
            if (!pred(l.kk)) continue;
            if (try_pick(i, max_per_kk)) ++added;
        }
    };

    // Bucket 1: Bond / Resonance / Awakening / Chart MAX
    pick_bucket([](uint8_t kk) { return kk == 90u || kk == 93u || kk == 86u || kk == 85u || kk == 84u || kk == 73u; }, 4, 2, 1.4f);
    // Bucket 2: Favorite Pouch / Personality / Scenery / Merc leader
    pick_bucket([](uint8_t kk) { return kk == 88u || kk == 57u || kk == 58u || kk == 59u || kk == 62u || kk == 66u || kk == 74u; }, 4, 1, 1.5f);
    // Bucket 3: Post-battle Banter / Party Long Chatter
    pick_bucket([](uint8_t kk) { return kk == 44u; }, 5, 5, 2.0f);
    // Bucket 4: Daily flavor / Weather / Time / Growth
    pick_bucket([](uint8_t kk) { return kk == 1u || kk == 48u || kk == 49u || kk == 61u || kk == 68u || kk == 69u || kk == 94u || kk == 95u || kk == 96u || kk == 97u; }, 3, 1, 1.3f);
    // Bucket 5: Signature Combat / Special Declarations
    pick_bucket([](uint8_t kk) { return kk == 5u || kk == 26u || kk == 31u || kk == 34u || kk == 35u || kk == 39u || kk == 40u || kk == 45u; }, 5, 2, 1.2f);

    // Fill up to 20 featured lines if character has fewer buckets (e.g., guest/DLC characters).
    for (size_t i = 0; i < out.all.size() && out.featured_idx.size() < 20u; ++i) {
        if (out.all[i].primary_group != VoiceFilter::All) {
            try_pick(i, 3);
        }
    }
    // Ultimate fallback if a speaker only had short lines: include top lines from all.
    if (out.featured_idx.empty()) {
        for (size_t i = 0; i < out.all.size() && out.featured_idx.size() < 12u; ++i) {
            try_pick(i, 4, true);
        }
    }

    // Sort Daily & Combat tabs nicely by KK group then score; sort All by KK then event_name.
    auto sort_by_score = [&](std::vector<size_t>& v) {
        std::sort(v.begin(), v.end(), [&](size_t a, size_t b) {
            const auto& la = out.all[a];
            const auto& lb = out.all[b];
            if (la.is_official_menu != lb.is_official_menu) return la.is_official_menu > lb.is_official_menu;
            if (std::fabs(la.score - lb.score) > 0.01f) return la.score > lb.score;
            return la.event_name < lb.event_name;
        });
    };
    sort_by_score(out.daily_idx);
    sort_by_score(out.combat_idx);
    std::sort(out.all_idx.begin(), out.all_idx.end(), [&](size_t a, size_t b) {
        const auto& la = out.all[a];
        const auto& lb = out.all[b];
        if (la.kk != lb.kk) return la.kk < lb.kk;
        return la.event_name < lb.event_name;
    });

    return out;
}

// Graceful fallback when no external voice_subtitles/*.json pack is installed:
// probes menu_voices (CHR_Bl MnuVoice1..3) + representative Daily/Combat KK event names directly
// against the indexed local Wwise PCK hash table (zero disk reads, zero hardcoded game text).
template <typename HasEventFn>
inline CuratedSpeakerVoices build_pack_only_voices(
    uint16_t speaker_id,
    const std::array<std::string, 3>& menu_voices,
    bool en,
    HasEventFn&& has_event_fn) {
    CuratedSpeakerVoices out{};
    out.speaker_id = speaker_id;
    out.subtitle_pack_missing = true;
    if (speaker_id == 0) return out;

    std::unordered_set<std::string> seen;
    std::unordered_map<uint8_t, int> tag_seq;

    auto format_ev = [&](uint16_t sp, uint8_t kk, int nn, int vv, const char* suffix) -> std::string {
        char buf[40]{};
        if (sp < 100u) {
            std::snprintf(buf, sizeof(buf), "voice_%02u%02u%02d%02d%s_Play",
                          static_cast<unsigned>(sp), static_cast<unsigned>(kk), nn, vv, suffix);
        } else {
            std::snprintf(buf, sizeof(buf), "voice_%03u%02u%02d%02d%s_Play",
                          static_cast<unsigned>(sp), static_cast<unsigned>(kk), nn, vv, suffix);
        }
        return std::string(buf);
    };

    auto add_event = [&](const std::string& ev, bool is_menu) -> bool {
        if (ev.empty() || seen.count(ev)) return false;
        if (!has_event_fn(ev)) return false;
        uint16_t psp = 0, nn = 0;
        uint8_t kk = 0;
        if (!parse_voice_event_meta(ev, psp, kk, nn)) return false;
        seen.insert(ev);

        const int seq = ++tag_seq[is_menu ? 255u : kk];
        const char* tlbl = kk_tag_label(kk, is_menu, en);
        std::string fallback_title = std::string(tlbl) + (en ? xc2::ui::loc(" Voice #") : "语音 #") + std::to_string(seq);

        CuratedVoiceLine line{};
        line.event_name       = ev;
        line.speaker_id       = speaker_id;
        line.kk               = kk;
        line.nn               = nn;
        line.priority         = (kk == 44u || kk >= 51u || kk == 1u) ? 0u : 1u;
        line.duration_sec     = 0.f;
        line.text             = std::move(fallback_title);
        line.primary_group    = classify_primary_group(kk, line.priority, 16u, 2.5f);
        line.mood             = mood_for_kk(kk);
        line.pose_hint        = pose_hint_for_kk(kk);
        line.is_official_menu = is_menu;
        line.score            = is_menu ? 120.f : 40.f;

        const size_t idx = out.all.size();
        out.all.push_back(std::move(line));
        out.all_idx.push_back(idx);
        if (out.all[idx].primary_group == VoiceFilter::Daily) {
            out.daily_idx.push_back(idx);
        } else if (out.all[idx].primary_group == VoiceFilter::Combat) {
            out.combat_idx.push_back(idx);
        }
        if (is_menu || out.featured_idx.size() < 20u) {
            out.all[idx].is_featured = true;
            out.featured_idx.push_back(idx);
        }
        return true;
    };

    // 1) Pin CHR_Bl MnuVoice1..3 first.
    for (const auto& mv : menu_voices) {
        add_event(mv, true);
    }

    // 2) Probe representative Daily & Combat KKs (handling bare + 'a'/'b' take suffixes).
    static constexpr uint8_t kProbeKks[] = {
        90, 93, 86, 84, 88, 44, 57, 58, 59, 62, 66, 74, 49, 1, 96, 97,
        5, 31, 34, 35, 40, 39, 26, 45, 8
    };
    static const char* const kSuf[] = {"", "a", "b"};
    for (uint8_t kk : kProbeKks) {
        const int max_hits = (kk == 44u || kk == 39u || kk == 5u) ? 3 : 2;
        int hits = 0;
        for (int nn = 1; nn <= 6 && hits < max_hits; ++nn) {
            bool found_nn = false;
            for (int vv = 1; vv <= 2 && !found_nn; ++vv) {
                for (const char* sf : kSuf) {
                    if (add_event(format_ev(speaker_id, kk, nn, vv, sf), false)) {
                        ++hits;
                        found_nn = true;
                        break;
                    }
                }
            }
        }
    }
    return out;
}

// ---- Pure Binary Parsers for Wwise AKPK / BKHD-HIRC / WEM-Opus (0x3041) ----

inline uint16_t rd_u16le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t rd_u32le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

struct AkpkEntry {
    uint64_t offset = 0;
    uint32_t size   = 0;
    uint32_t lang   = 0;
};

struct AkpkIndex {
    std::unordered_map<uint32_t, AkpkEntry> banks;
    std::unordered_map<uint32_t, AkpkEntry> wems;
};

// Parse AKPK header buffer (must cover at least `8 + hdr_len` bytes).
inline bool parse_akpk_header(const uint8_t* data, size_t len, AkpkIndex& out) {
    out.banks.clear();
    out.wems.clear();
    if (!data || len < 0x1C) return false;
    if (std::memcmp(data, "AKPK", 4) != 0) return false;
    const uint32_t hdr_len = rd_u32le(data + 4);
    const uint32_t lang_sz = rd_u32le(data + 12);
    const uint32_t bnk_sz  = rd_u32le(data + 16);
    const uint32_t stm_sz  = rd_u32le(data + 20);
    if (static_cast<uint64_t>(0x1C) + lang_sz + bnk_sz + stm_sz > len || 8ull + hdr_len > len) {
        return false;
    }

    const size_t bnk_off = 0x1Cu + lang_sz;
    if (bnk_sz >= 4u) {
        const uint32_t cnt = rd_u32le(data + bnk_off);
        const uint32_t max_cnt = (bnk_sz - 4u) / 20u;
        const uint32_t n = (std::min)(cnt, max_cnt);
        out.banks.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t* e = data + bnk_off + 4u + static_cast<size_t>(i) * 20u;
            const uint32_t bid  = rd_u32le(e + 0);
            const uint32_t mult = rd_u32le(e + 4);
            const uint32_t sz   = rd_u32le(e + 8);
            const uint32_t off  = rd_u32le(e + 12);
            const uint32_t lang = rd_u32le(e + 16);
            out.banks[bid] = {static_cast<uint64_t>(off) * static_cast<uint64_t>(mult), sz, lang};
        }
    }

    const size_t stm_off = bnk_off + bnk_sz;
    if (stm_sz >= 4u) {
        const uint32_t cnt = rd_u32le(data + stm_off);
        const uint32_t max_cnt = (stm_sz - 4u) / 20u;
        const uint32_t n = (std::min)(cnt, max_cnt);
        out.wems.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t* e = data + stm_off + 4u + static_cast<size_t>(i) * 20u;
            const uint32_t wid  = rd_u32le(e + 0);
            const uint32_t mult = rd_u32le(e + 4);
            const uint32_t sz   = rd_u32le(e + 8);
            const uint32_t off  = rd_u32le(e + 12);
            const uint32_t lang = rd_u32le(e + 16);
            out.wems[wid] = {static_cast<uint64_t>(off) * static_cast<uint64_t>(mult), sz, lang};
        }
    }
    return true;
}

// Parse BKHD v154 HIRC Event(4) -> Action(3) -> Sound(2) -> WEM ID, populating event_hash -> AkpkEntry.
inline size_t parse_bnk_events(const uint8_t* bnk, size_t len,
                               const std::unordered_map<uint32_t, AkpkEntry>& wems,
                               std::unordered_map<uint32_t, AkpkEntry>& out_event_map) {
    if (!bnk || len < 16) return 0;
    uint32_t ver = 0;
    size_t hirc_off = 0, hirc_sz = 0;
    size_t pos = 0;
    while (pos + 8 <= len) {
        const uint32_t csz = rd_u32le(bnk + pos + 4);
        if (pos + 8 + csz > len) break;
        if (std::memcmp(bnk + pos, "BKHD", 4) == 0 && csz >= 4) {
            ver = rd_u32le(bnk + pos + 8);
        } else if (std::memcmp(bnk + pos, "HIRC", 4) == 0) {
            hirc_off = pos + 8;
            hirc_sz = csz;
        }
        pos += 8 + csz;
    }
    if (!hirc_off || hirc_sz < 4) return 0;

    const uint32_t cnt = rd_u32le(bnk + hirc_off);
    size_t p = hirc_off + 4;
    const size_t hirc_end = hirc_off + hirc_sz;

    std::unordered_map<uint32_t, std::vector<uint32_t>> events;
    std::unordered_map<uint32_t, uint32_t> actions;
    std::unordered_map<uint32_t, uint32_t> sounds;

    for (uint32_t i = 0; i < cnt && p + 9 <= hirc_end; ++i) {
        const uint8_t otype = bnk[p];
        const uint32_t osz  = rd_u32le(bnk + p + 1);
        if (osz < 4 || p + 5 + osz > hirc_end) break;
        const uint32_t oid  = rd_u32le(bnk + p + 5);
        const uint8_t* body = bnk + p + 9;
        const size_t blen   = osz - 4;

        if (otype == 4u && blen >= 1u) {
            const uint32_t acnt = (ver >= 122u) ? body[0] : (blen >= 4u ? rd_u32le(body) : 0u);
            const size_t aoff   = (ver >= 122u) ? 1u : 4u;
            const uint32_t n    = std::min<uint32_t>(acnt, 8u);
            if (aoff + static_cast<size_t>(n) * 4u <= blen) {
                auto& vec = events[oid];
                vec.reserve(n);
                for (uint32_t k = 0; k < n; ++k) {
                    vec.push_back(rd_u32le(body + aoff + static_cast<size_t>(k) * 4u));
                }
            }
        } else if (otype == 3u && blen >= 6u) {
            actions[oid] = rd_u32le(body + 2);
        } else if (otype == 2u && blen >= 9u) {
            uint32_t src_id = rd_u32le(body + 5);
            if (wems.find(src_id) == wems.end() && blen >= 13u) {
                const size_t scan_lim = std::min<size_t>(20u, blen - 4u);
                for (size_t s = 0; s < scan_lim; ++s) {
                    const uint32_t cand = rd_u32le(body + s);
                    if (wems.find(cand) != wems.end()) {
                        src_id = cand;
                        break;
                    }
                }
            }
            sounds[oid] = src_id;
        }
        p += 5 + osz;
    }

    size_t added = 0;
    for (const auto& [eid, aids] : events) {
        for (uint32_t aid : aids) {
            auto ait = actions.find(aid);
            if (ait == actions.end()) continue;
            auto sit = sounds.find(ait->second);
            if (sit == sounds.end()) continue;
            auto wit = wems.find(sit->second);
            if (wit == wems.end()) continue;
            out_event_map[eid] = wit->second;
            ++added;
            break;
        }
    }
    return added;
}

struct WemOpusInfo {
    uint16_t channels      = 1;
    uint32_t sample_rate   = 48000;
    uint16_t frame_samples = 960;
    uint32_t total_samples = 0;
    uint16_t pre_skip      = 312;
    std::vector<uint16_t> packet_sizes;
    size_t data_offset     = 0;
    size_t data_size       = 0;
    float duration_sec     = 0.f;
};

// Parse Wwise Opus (0x3041) RIFF/WAVE WEM container header & packet size table.
inline bool parse_wem_opus(const uint8_t* wem, size_t len, WemOpusInfo& out) {
    out = {};
    if (!wem || len < 12) return false;
    if (std::memcmp(wem, "RIFF", 4) != 0 || std::memcmp(wem + 8, "WAVE", 4) != 0) return false;

    const uint8_t* fmt_ptr = nullptr;
    size_t fmt_sz = 0;
    const uint8_t* seek_ptr = nullptr;
    size_t seek_sz = 0;
    size_t pos = 12;
    while (pos + 8 <= len) {
        const uint32_t csz = rd_u32le(wem + pos + 4);
        if (pos + 8 + csz > len) break;
        if (std::memcmp(wem + pos, "fmt ", 4) == 0) {
            fmt_ptr = wem + pos + 8;
            fmt_sz = csz;
        } else if (std::memcmp(wem + pos, "seek", 4) == 0) {
            seek_ptr = wem + pos + 8;
            seek_sz = csz;
        } else if (std::memcmp(wem + pos, "data", 4) == 0) {
            out.data_offset = pos + 8;
            out.data_size = csz;
        }
        pos += 8 + csz + (csz & 1u);
    }
    if (!fmt_ptr || fmt_sz < 8 || !seek_ptr || seek_sz < 2 || !out.data_offset || !out.data_size) {
        return false;
    }
    const uint16_t wfmt = rd_u16le(fmt_ptr + 0);
    if (wfmt != 0x3041u) return false;

    out.channels      = std::clamp<uint16_t>(rd_u16le(fmt_ptr + 2), 1u, 2u);
    out.sample_rate   = rd_u32le(fmt_ptr + 4);
    if (out.sample_rate == 0) out.sample_rate = 48000u;
    out.frame_samples = (fmt_sz >= 20) ? rd_u16le(fmt_ptr + 18) : 960u;
    if (out.frame_samples == 0) out.frame_samples = 960u;
    out.total_samples = (fmt_sz >= 28) ? rd_u32le(fmt_ptr + 24) : 0u;
    out.pre_skip      = (fmt_sz >= 34) ? rd_u16le(fmt_ptr + 32) : 312u;

    const size_t n_pkts = seek_sz / 2u;
    out.packet_sizes.resize(n_pkts);
    for (size_t i = 0; i < n_pkts; ++i) {
        out.packet_sizes[i] = rd_u16le(seek_ptr + i * 2u);
    }
    out.duration_sec = (out.total_samples > 0 && out.sample_rate > 0)
                           ? static_cast<float>(out.total_samples) / static_cast<float>(out.sample_rate)
                           : static_cast<float>(n_pkts * out.frame_samples) / 48000.f;
    return true;
}

}  // namespace xc2::voice
