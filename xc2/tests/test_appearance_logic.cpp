// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/xc2_appearance_logic.h"
#include "../src/xc2_field_position.h"
#include "../src/xc2_wardrobe_logic.h"
#include <cassert>
#include <limits>
#include <cstdio>

int main() {
    using namespace xc2::actions;
    using namespace xc2::wardrobe;
    // Native request is 1001 for either form. The other form counts only while spawned.
    assert(resolve_display_blade_id(1, 1001, false) == 1001);
    assert(resolve_companion_blade_id(1, 1001, 1002) == 1002);
    assert(resolve_display_blade_id(1, 1001, true) == 1002);
    assert(resolve_companion_blade_id(1, 1001, 1001) == 1001);
    assert(!resolve_companion_blade_id(1, 1001, 0));
    assert(!resolve_companion_blade_id(2, 1001, 1002));
    assert(!resolve_companion_blade_id(1, 1004, 1002));
    // Historical field trace: outfits=0x40, active Pyra, companion Mythra.
    const auto match = [](uint64_t mask, bool mythra, uint16_t companion) {
        for (auto id : {resolve_display_blade_id(1, 1001, mythra),
                        resolve_companion_blade_id(1, 1001, companion)}) {
            const int index = find_character(Kind::Blade, id);
            if (index >= 0 && (mask & (1ull << index))) return true;
        }
        return false;
    };
    assert(match(0x40, false, 1002) && !match(0x40, false, 0));
    assert(match(0x20, true, 1001) && !match(0x20, true, 0));
    assert(!match(0x10, false, 1002));
    WeaponBaseline baseline;
    WeaponSlots slots{};
    wt::parse_slots("1075:41,2;1002:9,0", slots.data(), slots.size());
    assert(!baseline.sample(false, slots).any());
    assert(baseline.sample(true, slots).blades.count() == 2);
    wt::parse_slots("1002:9,0;1001:41,2", slots.data(), slots.size());
    assert(!baseline.sample(true, slots).any()); // same effective aliases, different order
    slots[0].l = 7;
    auto changed = baseline.sample(true, slots);
    assert(changed.blades.count() == 1 && changed.affects(1075) && !changed.affects(0));
    assert(changed.matches(1, 1001, 1002) && !changed.matches(2, 1004, 1004));
    AppearanceBatch batch;
    batch.merge(1ull << 5, changed);
    assert(batch.any() && batch.outfits && batch.weapons.affects(1001));
    batch.merge(0, baseline.sample(true, slots));
    assert(batch.weapons.affects(1001)); // blocked ticks cannot lose a pending edit
    batch = {};
    batch.merge(0, baseline.sample(true, slots));
    assert(!batch.any());
    slots[2].r = 1;
    assert(baseline.sample(true, slots).matches(1, 1001, 1001));
    assert(baseline.sample(false, slots).blades.count() == 3);
    assert(!baseline.sample(false, slots).any());
    assert(!xc2::wardrobe::needs_refresh(true, 3, true, 3));
    assert(xc2::wardrobe::needs_refresh(true, 3, true, 4));

    using namespace xc2::game;
    const Position p{100.f, -4.f, 5.f};
    assert(navigation_position(false, {}, {}).source == PositionSource::Unknown);
    assert(navigation_position(false, {}, p).source == PositionSource::CameraTarget);
    assert(navigation_position(true, p, {}).source == PositionSource::ControlMover);
    assert(valid_leader(true, p, p));
    assert(!valid_leader(false, p, p));
    assert(!valid_leader(true, {}, {}));
    assert(!valid_leader(true, {200.f, -4.f, 5.f}, p));
    assert(!valid_leader(true, p, {std::numeric_limits<float>::quiet_NaN(), 0, 0}));
    ReloadFence fence;
    for (int i = 0; i < 29; ++i) assert(!fence.settled(true));
    assert(!fence.settled(false));
    assert(!fence.settled(true));
    assert(!fence.settled(true));
    assert(fence.settled(true));
    std::puts("test_appearance_logic: ALL PASS");
}
