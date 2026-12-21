// SPDX-License-Identifier: GPL-3.0-or-later
// R1: Data-driven Map x Weather x Time art-direction profile engine.
// Evaluates 6 orthogonal multipliers/offsets (aerial_scale, froxel_density_scale, night_floor_offset,
// ibl_cap_scale, bloom_thresh_scale, wetness_base) with smooth damping across transitions.
#pragma once

#include "../../../include/nxrt/extras.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>

namespace nxrt::extras {

struct WorldProfileRule {
    float aerial_scale = 1.0f;          // 0.0..2.0
    float froxel_density_scale = 1.0f;  // 0.0..2.0
    float night_floor_offset = 0.0f;    // -0.25..+0.25
    float ibl_cap_scale = 1.0f;         // 0.25..1.75
    float bloom_thresh_scale = 1.0f;    // 0.50..2.00
    float wetness_base = 0.0f;          // 0.0..0.60
    const char* label = "Default";
};

inline WorldProfileRule clamp_world_profile_rule(WorldProfileRule r) {
    r.aerial_scale = std::clamp(r.aerial_scale, 0.0f, 2.0f);
    r.froxel_density_scale = std::clamp(r.froxel_density_scale, 0.0f, 2.0f);
    r.night_floor_offset = std::clamp(r.night_floor_offset, -0.25f, 0.25f);
    r.ibl_cap_scale = std::clamp(r.ibl_cap_scale, 0.25f, 1.75f);
    r.bloom_thresh_scale = std::clamp(r.bloom_thresh_scale, 0.50f, 2.00f);
    r.wetness_base = std::clamp(r.wetness_base, 0.0f, 0.60f);
    return r;
}

class WorldProfileEngine {
public:
    WorldProfileEngine() {
        load_builtin_defaults();
        try_load_external_json();
    }

    bool reload() {
        rules_.clear();
        load_builtin_defaults();
        return try_load_external_json();
    }

    // Evaluates target profile for current live map/weather/time and advances damped state.
    PbrWorldProfileSnapshot tick(const WorldEnvDebugSnapshot& env, bool enabled, bool advance_smooth) {
        WorldProfileRule target{};
        const char* matched_key = "default";
        const char* time_band = "day";
        bool matched_map = false;

        if (enabled && env.valid && env.map_res[0] != '\0') {
            std::string key(env.map_res);
            for (char& ch : key) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            auto it = rules_.find(key);
            if (it != rules_.end()) {
                target = it->second;
                matched_key = it->first.c_str();
                matched_map = true;
            }
            // Subtle time-of-day modulation (smooth, monotone across dawn/day/dusk/night)
            const float hour_f = static_cast<float>(std::clamp(env.hour, 0, 23)) +
                                 static_cast<float>(std::clamp(env.minute, 0, 59)) / 60.0f;
            if (hour_f >= 5.0f && hour_f < 7.5f) {
                time_band = "dawn";
                target.aerial_scale *= 1.06f;
                target.froxel_density_scale *= 1.08f;
            } else if (hour_f >= 7.5f && hour_f < 16.5f) {
                time_band = "day";
            } else if (hour_f >= 16.5f && hour_f < 19.0f) {
                time_band = "dusk";
                target.aerial_scale *= 1.05f;
                target.froxel_density_scale *= 1.06f;
            } else {
                time_band = "night";
                target.aerial_scale *= 0.85f;
                target.ibl_cap_scale *= 0.92f;
            }
            // Subtle weather modulation (rain/storm/fog softly lowers IBL cap & enriches froxel)
            if (env.current_slot != 5u) {
                switch (env.current_weather_id) {
                    case 3u:  // rain
                    case 4u:  // heavy rain
                    case 5u:  // thunderstorm
                        target.ibl_cap_scale *= 0.88f;
                        target.froxel_density_scale *= 1.12f;
                        break;
                    case 6u:  // fog / mist
                    case 14u: // cloud / haze
                        target.aerial_scale *= 1.10f;
                        target.froxel_density_scale *= 1.15f;
                        break;
                    default:
                        break;
                }
            }
            target = clamp_world_profile_rule(target);
        }

        if (!enabled) {
            cur_ = WorldProfileRule{};
        } else if (!initialized_) {
            cur_ = target;
            initialized_ = true;
        } else if (advance_smooth) {
            constexpr float kAlpha = 0.04f;
            auto damp = [](float& c, float t) {
                c += (t - c) * kAlpha;
                if (std::fabs(t - c) < 0.001f) c = t;
            };
            damp(cur_.aerial_scale, target.aerial_scale);
            damp(cur_.froxel_density_scale, target.froxel_density_scale);
            damp(cur_.night_floor_offset, target.night_floor_offset);
            damp(cur_.ibl_cap_scale, target.ibl_cap_scale);
            damp(cur_.bloom_thresh_scale, target.bloom_thresh_scale);
            damp(cur_.wetness_base, target.wetness_base);
        }

        PbrWorldProfileSnapshot snap{};
        snap.enabled = enabled;
        snap.matched_map = matched_map;
        snap.external_loaded = external_loaded_;
        snap.map_id = env.valid ? env.map_id : 0u;
        snap.weather_id = env.valid ? env.current_weather_id : 0u;
        std::snprintf(snap.map_res, sizeof snap.map_res, "%s", (env.valid && env.map_res[0]) ? env.map_res : "-");
        std::snprintf(snap.profile_key, sizeof snap.profile_key, "%s", enabled ? matched_key : "bypass");
        std::snprintf(snap.time_band, sizeof snap.time_band, "%s", time_band);
        snap.aerial_scale = cur_.aerial_scale;
        snap.froxel_density_scale = cur_.froxel_density_scale;
        snap.night_floor_offset = cur_.night_floor_offset;
        snap.ibl_cap_scale = cur_.ibl_cap_scale;
        snap.bloom_thresh_scale = cur_.bloom_thresh_scale;
        snap.wetness_base = cur_.wetness_base;
        return snap;
    }

private:
    void load_builtin_defaults() {
        // 5 benchmark Titans calibrated to cure map-specific lighting pathologies while anchoring native intent:
        // ma01a: Argentum Trade Guild (open cloud sea)
        rules_["ma01a"] = clamp_world_profile_rule({0.90f, 0.90f, 0.00f, 1.00f, 1.05f, 0.00f, "Argentum"});
        // ma05a: Gormott Province / Torigoth (bright meadow + warm town night)
        rules_["ma05a"] = clamp_world_profile_rule({0.95f, 0.95f, 0.03f, 1.00f, 1.05f, 0.00f, "Gormott"});
        // ma07a: Kingdom of Uraya (humid luminous cavern: protect dark mood & glowing blue flora without over-darkening)
        rules_["ma07a"] = clamp_world_profile_rule({0.75f, 0.85f, 0.02f, 0.90f, 0.88f, 0.10f, "Uraya"});
        // ma08a: Empire of Mor Ardain (warm industrial dusk: keep clean contrast without muddy haze)
        rules_["ma08a"] = clamp_world_profile_rule({1.05f, 0.90f, 0.02f, 0.95f, 1.08f, 0.00f, "Mor Ardain"});
        // ma13a: Kingdom of Tantal (high-albedo snowfields: cap IBL & raise bloom threshold to prevent white-out)
        rules_["ma13a"] = clamp_world_profile_rule({0.85f, 0.85f, 0.02f, 0.78f, 1.35f, 0.00f, "Tantal"});
    }

    // Minimal zero-dependency parser for optional external overrides:
    // { "ma07a": { "aerial_scale": 0.75, "ibl_cap_scale": 0.80, ... }, ... }
    bool try_load_external_json() {
        external_loaded_ = false;
        const std::filesystem::path candidates[] = {
            std::filesystem::path("world_profiles.json"),
            std::filesystem::path("data/world_profiles.json"),
            std::filesystem::path("work/world_profiles.json"),
            std::filesystem::path("../work/world_profiles.json"),
        };
        std::string text;
        for (const auto& p : candidates) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(p, ec)) continue;
            std::ifstream f(p, std::ios::binary | std::ios::ate);
            if (!f) continue;
            const auto sz = f.tellg();
            if (sz <= 0 || sz > 262144) continue;
            text.resize(static_cast<size_t>(sz));
            f.seekg(0);
            if (f.read(text.data(), sz)) {
                external_loaded_ = true;
                break;
            }
        }
        if (!external_loaded_) return false;

        size_t pos = 0;
        auto skip_ws = [&]() {
            while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n' || text[pos] == ',')) {
                ++pos;
            }
        };
        auto read_str = [&](std::string& out) -> bool {
            skip_ws();
            if (pos >= text.size() || text[pos] != '"') return false;
            ++pos;
            out.clear();
            while (pos < text.size() && text[pos] != '"') {
                if (text[pos] == '\\' && pos + 1 < text.size()) ++pos;
                out.push_back(text[pos++]);
            }
            if (pos >= text.size() || text[pos] != '"') return false;
            ++pos;
            return true;
        };
        auto read_float = [&](float& out) -> bool {
            skip_ws();
            if (pos >= text.size()) return false;
            char* endp = nullptr;
            const float v = std::strtof(text.c_str() + pos, &endp);
            if (endp == text.c_str() + pos || !std::isfinite(v)) return false;
            pos = static_cast<size_t>(endp - text.c_str());
            out = v;
            return true;
        };

        skip_ws();
        if (pos >= text.size() || text[pos] != '{') return false;
        ++pos;
        while (pos < text.size()) {
            skip_ws();
            if (pos >= text.size() || text[pos] == '}') break;
            std::string map_key;
            if (!read_str(map_key)) break;
            skip_ws();
            if (pos >= text.size() || text[pos] != ':') break;
            ++pos;
            skip_ws();
            if (pos >= text.size() || text[pos] != '{') break;
            ++pos;
            for (char& ch : map_key) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            WorldProfileRule r = rules_.count(map_key) ? rules_[map_key] : WorldProfileRule{};
            while (pos < text.size()) {
                skip_ws();
                if (pos >= text.size() || text[pos] == '}') { ++pos; break; }
                std::string fk;
                if (!read_str(fk)) break;
                skip_ws();
                if (pos >= text.size() || text[pos] != ':') break;
                ++pos;
                float fv = 0.0f;
                if (!read_float(fv)) break;
                if (fk == "aerial_scale") r.aerial_scale = fv;
                else if (fk == "froxel_density_scale") r.froxel_density_scale = fv;
                else if (fk == "night_floor_offset") r.night_floor_offset = fv;
                else if (fk == "ibl_cap_scale") r.ibl_cap_scale = fv;
                else if (fk == "bloom_thresh_scale") r.bloom_thresh_scale = fv;
                else if (fk == "wetness_base") r.wetness_base = fv;
            }
            rules_[map_key] = clamp_world_profile_rule(r);
        }
        return true;
    }

    std::unordered_map<std::string, WorldProfileRule> rules_;
    WorldProfileRule cur_{};
    bool initialized_ = false;
    bool external_loaded_ = false;
};

}  // namespace nxrt::extras
