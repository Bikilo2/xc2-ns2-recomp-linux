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
} // namespace xc2::guide::fitting
