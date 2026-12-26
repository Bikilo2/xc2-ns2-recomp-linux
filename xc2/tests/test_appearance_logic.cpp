// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/xc2_appearance_logic.h"
#include "../src/xc2_field_position.h"
#include "../src/xc2_wardrobe_logic.h"
#include <cassert>
#include <limits>
#include <cstdio>

int main() {
    using namespace xc2::actions;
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
