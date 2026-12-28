// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "xc2_weapon_transmog_logic.h"
#include <array>
#include <bitset>

namespace xc2::actions {
namespace wt = xc2::weapon_transmog;
struct WeaponChanges {
    std::bitset<wt::kBladeSlotCount> blades;
    bool manual = false;
    bool any() const { return manual || blades.any(); }
    bool affects(uint32_t id) const {
        const size_t i = size_t(wt::canonical_blade_id(id)) - wt::kBladeIdMin;
        return i < blades.size() && blades[i];
    }
    bool matches(uint32_t driver, uint16_t raw, uint16_t displayed) const {
        // Rex's request stores Pyra even for the other two forms.
        return affects(raw) || affects(displayed) ||
               (driver == 1 && raw == wt::kPyraBladeId &&
                (affects(wt::kMythraBladeId) || affects(wt::kPneumaBladeId)));
    }
};

using WeaponSlots = std::array<wt::TransmogSlot, wt::kBladeSlotCount>;
struct WeaponBaseline {
    std::array<uint32_t, wt::kBladeSlotCount> previous{};
    WeaponChanges sample(bool enabled, const WeaponSlots& current) {
        WeaponChanges changes;
        for (size_t i = 0; i < previous.size(); ++i) {
            const uint32_t next = enabled ? wt::pack_slot(current[i]) : 0;
            changes.blades[i] = previous[i] != next;
            previous[i] = next;
        }
        return changes;
    }
};

struct AppearanceBatch {
    uint64_t outfits = 0;
    WeaponChanges weapons;
    bool any() const { return outfits || weapons.any(); }
    void merge(uint64_t clothes, const WeaponChanges& w) {
        outfits |= clothes;
        weapons.manual |= w.manual;
        weapons.blades |= w.blades;
    }
};

// Queue depth can hit zero before replacement actors have usable transforms.
struct ReloadFence {
    unsigned age = 0, ready = 0;
    bool settled(bool available) {
        ++age;
        ready = available ? ready + 1 : 0;
        return ready >= 3 && age >= 30;
    }
};
} // namespace xc2::actions
