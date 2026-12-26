// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "xc2_codex_progress.h"
#include "../xc2_weapon_transmog_logic.h"

namespace xc2::guide::fitting {
namespace wt = xc2::weapon_transmog;
using Slots = std::array<wt::TransmogSlot, wt::kBladeSlotCount>;
using Options = std::map<std::string, std::set<std::string>>;
inline constexpr char weapons[] = "weapon_transmog_slots";
inline constexpr char weapon_on[] = "weapon_transmog";
inline constexpr char clothes_on[] = "wardrobe";

inline size_t slot_for(uint32_t id) {
    return size_t(wt::canonical_blade_id(id)) - wt::kBladeIdMin;
}

inline Slots decode(const std::string& text) {
    Slots slots{};
    wt::parse_slots(text, slots.data(), slots.size());
    return slots;
}

inline std::string encode(const Slots& slots) {
    return wt::format_slots(slots.data(), slots.size());
}

inline std::string value(const world::OutfitVariant& o) {
    return o.is_default ? wardrobe::kValueClassic : o.f1_value;
}

inline int find_pick(const std::vector<world::OutfitVariant>& looks, const std::string& pick) {
    if (pick == wardrobe::kValueGame) return 0;
    for (size_t i = 0; i < looks.size(); ++i)
        if (!pick.empty() && value(looks[i]) == pick) return int(i);
    return -1;
}

// Never replay arbitrary JSON keys as INI settings. A changed mod roster, missing
// model or unavailable weapon invalidates the whole transaction, not just one row.
template<class AcceptWeapon>
inline bool validate(const codex::TeamLook& look, const Options& options, AcceptWeapon accept) {
    if (look.size() != options.size() + 4 || !look.contains("name") || !look.contains(weapons)) return false;
    for (auto key : {weapon_on, clothes_on})
        if (!look.contains(key) || (look.at(key) != "true" && look.at(key) != "false")) return false;
    for (const auto& [key, values] : options) {
        if (!look.contains(key) || !values.contains(look.at(key))) return false;
    }
    const auto& text = look.at(weapons);
    const auto slots = decode(text);
    if (encode(slots) != text) return false;
    for (size_t i = 0; i < slots.size(); ++i)
        if ((slots[i].r || slots[i].l) && !accept(uint32_t(i + wt::kBladeIdMin), slots[i])) return false;
    return true;
}

inline bool is_cross_type_weapon(uint8_t target_wpn_type, uint8_t skin_wpn_type) {
    return target_wpn_type != 0u && skin_wpn_type != 0u && target_wpn_type != skin_wpn_type;
}

inline bool is_outfit_key(const std::string& key) {
    return key != "name" && key != weapons && key != weapon_on && key != clothes_on;
}

inline bool bool_flag(const codex::TeamLook& lk, const char* key) {
    auto it = lk.find(key);
    return it != lk.end() && it->second == "true";
}

inline std::string effective_outfit(const codex::TeamLook& lk, const std::string& key) {
    if (key.empty() || !bool_flag(lk, clothes_on)) return wardrobe::kValueGame;
    auto it = lk.find(key);
    if (it == lk.end() || it->second.empty()) return wardrobe::kValueGame;
    return it->second;
}

inline wt::TransmogSlot effective_weapon(const codex::TeamLook& lk, uint32_t blade_id) {
    if (blade_id < wt::kBladeIdMin || !bool_flag(lk, weapon_on)) return {};
    const size_t idx = slot_for(blade_id);
    if (idx >= wt::kBladeSlotCount) return {};
    auto it = lk.find(weapons);
    if (it == lk.end() || it->second.empty()) return {};
    return decode(it->second)[idx];
}

// Validate and save the visible look without rewriting dormant F1 settings.
inline codex::TeamLook active_look(codex::TeamLook look) {
    if (!bool_flag(look, clothes_on))
        for (auto& [key, val] : look)
            if (is_outfit_key(key)) val = wardrobe::kValueGame;
    if (!bool_flag(look, weapon_on) && look.contains(weapons)) look[weapons].clear();
    return look;
}

struct PresetSummary {
    bool empty = true;
    bool clothes_enabled = false;
    bool weapon_enabled = false;
    size_t outfit_count = 0;
    size_t weapon_count = 0;
};

inline PresetSummary summarize_team_look(const codex::TeamLook& lk) {
    PresetSummary out{};
    if (lk.empty()) return out;
    out.empty = false;
    out.clothes_enabled = bool_flag(lk, clothes_on);
    out.weapon_enabled = bool_flag(lk, weapon_on);
    if (out.clothes_enabled) {
        for (const auto& [k, v] : lk) {
            if (is_outfit_key(k) && !v.empty() && v != wardrobe::kValueGame) ++out.outfit_count;
        }
    }
    if (out.weapon_enabled) {
        auto it = lk.find(weapons);
        if (it != lk.end()) {
            const Slots sl = decode(it->second);
            for (const auto& s : sl) {
                if (s.r != 0u || s.l != 0u) ++out.weapon_count;
            }
        }
    }
    return out;
}

struct PendingSummary {
    size_t outfit_changes = 0;
    size_t weapon_changes = 0;
    bool switch_changes = false;

    size_t total_items() const { return outfit_changes + weapon_changes; }
    bool any() const { return outfit_changes > 0 || weapon_changes > 0 || switch_changes; }
};

// Multi-character pending team plan separating:
//   1. Applied live F1 configuration (`applied`)
//   2. Staged in-memory try-on draft (`desired`)
//   3. Persistent 8-slot snapshots (`wardrobe_presets`, external)
struct TeamDraft {
    codex::TeamLook applied{};
    codex::TeamLook desired{};
    int loaded_preset_slot = -1;  // 0..7 when seeded from a persistent snapshot, -1 otherwise

    void reset_from_applied(const codex::TeamLook& live) {
        applied = live;
        desired = live;
        loaded_preset_slot = -1;
    }

    void discard() {
        desired = applied;
        loaded_preset_slot = -1;
    }

    void load_preset(const codex::TeamLook& preset, int slot_idx) {
        // Seed desired from preset while keeping every known key from applied.
        desired = applied;
        for (const auto& [k, v] : preset) {
            if (k == "name") continue;
            // A disabled preset channel only changes its switch. Preserve
            // the player's dormant choices for a later explicit re-enable.
            if (k == weapons && !bool_flag(preset, weapon_on)) continue;
            if (is_outfit_key(k) && !bool_flag(preset, clothes_on)) continue;
            desired[k] = v;
        }
        if (desired.contains(weapons)) {
            desired[weapons] = encode(decode(desired[weapons]));
        }
        loaded_preset_slot = slot_idx;
    }

    std::string applied_outfit(const std::string& key) const { return effective_outfit(applied, key); }
    std::string desired_outfit(const std::string& key) const { return effective_outfit(desired, key); }

    wt::TransmogSlot applied_weapon(uint32_t blade_id) const { return effective_weapon(applied, blade_id); }
    wt::TransmogSlot desired_weapon(uint32_t blade_id) const { return effective_weapon(desired, blade_id); }

    bool outfit_is_applied(const std::string& key) const {
        return !key.empty() && applied_outfit(key) != wardrobe::kValueGame;
    }
    bool weapon_is_applied(uint32_t blade_id) const {
        const auto s = applied_weapon(blade_id);
        return s.r != 0u || s.l != 0u;
    }
    bool outfit_is_dirty(const std::string& key) const {
        return !key.empty() && desired_outfit(key) != applied_outfit(key);
    }
    bool weapon_is_dirty(uint32_t blade_id) const {
        if (blade_id < wt::kBladeIdMin) return false;
        const auto a = applied_weapon(blade_id);
        const auto d = desired_weapon(blade_id);
        return a.r != d.r || a.l != d.l;
    }

    void set_outfit(const std::string& key, const std::string& val) {
        if (key.empty() || !is_outfit_key(key)) return;
        if (!bool_flag(desired, clothes_on) && (val.empty() || val == wardrobe::kValueGame)) return;
        const std::string norm = val.empty() ? std::string(wardrobe::kValueGame) : val;
        if (norm != wardrobe::kValueGame && !bool_flag(desired, clothes_on)) {
            // Activating wardrobe from OFF: zero dormant keys so only explicitly edited characters change.
            for (auto& [k, v] : desired) {
                if (is_outfit_key(k)) v = wardrobe::kValueGame;
            }
            desired[clothes_on] = "true";
        }
        desired[key] = norm;
        // If wardrobe was originally OFF and all desired outfits returned to "game", restore original OFF state.
        if (!bool_flag(applied, clothes_on) && bool_flag(desired, clothes_on)) {
            bool any_active = false;
            for (const auto& [k, v] : desired) {
                if (is_outfit_key(k) && v != wardrobe::kValueGame) {
                    any_active = true;
                    break;
                }
            }
            if (!any_active) {
                desired[clothes_on] = "false";
                for (const auto& [k, v] : applied) {
                    if (is_outfit_key(k)) desired[k] = v;
                }
            }
        }
    }

    void set_weapon(uint32_t blade_id, wt::TransmogSlot slot) {
        if (blade_id < wt::kBladeIdMin) return;
        if (!bool_flag(desired, weapon_on) && !slot.r && !slot.l) return;
        const size_t idx = slot_for(blade_id);
        if (idx >= wt::kBladeSlotCount) return;

        Slots sl{};
        if (bool_flag(desired, weapon_on) && desired.contains(weapons)) {
            sl = decode(desired[weapons]);
        }
        if (slot.r != 0u || slot.l != 0u) {
            desired[weapon_on] = "true";
        }
        sl[idx] = slot;
        const std::string enc = encode(sl);
        desired[weapons] = enc;

        if (!bool_flag(applied, weapon_on) && bool_flag(desired, weapon_on) && enc.empty()) {
            desired[weapon_on] = "false";
            auto it = applied.find(weapons);
            desired[weapons] = (it != applied.end()) ? it->second : std::string{};
        }
    }

    size_t lock_all_unique_weapons(const std::vector<std::pair<uint32_t, uint32_t>>& unique_defaults) {
        if (unique_defaults.empty()) return 0;
        Slots sl{};
        if (bool_flag(desired, weapon_on) && desired.contains(weapons)) {
            sl = decode(desired[weapons]);
        }
        size_t updated = 0;
        for (const auto& [raw_id, packed] : unique_defaults) {
            if (raw_id < wt::kBladeIdMin) continue;
            const size_t idx = slot_for(raw_id);
            if (idx >= wt::kBladeSlotCount) continue;
            const auto def = wt::unpack_slot(packed);
            if (def.r == 0u && def.l == 0u) continue;
            sl[idx] = def;
            ++updated;
        }
        if (updated > 0) {
            desired[weapon_on] = "true";
            desired[weapons] = encode(sl);
        }
        return updated;
    }

    void restore_character_stock(const std::string& outfit_key, uint32_t blade_id) {
        if (!outfit_key.empty()) set_outfit(outfit_key, wardrobe::kValueGame);
        if (blade_id >= wt::kBladeIdMin) set_weapon(blade_id, wt::TransmogSlot{0, 0});
    }

    void restore_all_stock() {
        desired[clothes_on] = "false";
        for (auto& [k, v] : desired) {
            if (is_outfit_key(k)) v = wardrobe::kValueGame;
        }
        desired[weapon_on] = "false";
        desired[weapons] = "";
        loaded_preset_slot = -1;
    }

    PendingSummary summary() const {
        PendingSummary s{};
        for (const auto& [k, _] : desired) {
            if (is_outfit_key(k) && effective_outfit(desired, k) != effective_outfit(applied, k)) {
                ++s.outfit_changes;
            }
        }
        for (const auto& [k, _] : applied) {
            if (is_outfit_key(k) && !desired.contains(k) &&
                effective_outfit(desired, k) != effective_outfit(applied, k)) {
                ++s.outfit_changes;
            }
        }
        const Slots sa = bool_flag(applied, weapon_on) && applied.contains(weapons) ? decode(applied.at(weapons)) : Slots{};
        const Slots sd = bool_flag(desired, weapon_on) && desired.contains(weapons) ? decode(desired.at(weapons)) : Slots{};
        for (size_t i = 0; i < wt::kBladeSlotCount; ++i) {
            if (sa[i].r != sd[i].r || sa[i].l != sd[i].l) ++s.weapon_changes;
        }
        if (bool_flag(applied, clothes_on) != bool_flag(desired, clothes_on) ||
            bool_flag(applied, weapon_on) != bool_flag(desired, weapon_on)) {
            s.switch_changes = true;
        }
        return s;
    }

    bool dirty() const { return summary().any(); }

    std::vector<std::pair<std::string, std::string>> build_apply_changes() const {
        std::vector<std::pair<std::string, std::string>> out;
        if (!dirty()) return out;
        auto diff_key = [&](const std::string& k, const std::string& v) {
            auto it = applied.find(k);
            if (it == applied.end() || it->second != v) {
                out.emplace_back(k, v);
            }
        };
        if (desired.contains(clothes_on)) diff_key(clothes_on, desired.at(clothes_on));
        if (desired.contains(weapon_on)) diff_key(weapon_on, desired.at(weapon_on));
        if (desired.contains(weapons)) diff_key(weapons, desired.at(weapons));
        for (const auto& [k, v] : desired) {
            if (is_outfit_key(k)) diff_key(k, v);
        }
        return out;
    }
};
} // namespace xc2::guide::fitting
