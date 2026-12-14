// SPDX-License-Identifier: GPL-3.0-or-later
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "../src/xc2_weapon_transmog_logic.h"

namespace {

using namespace xc2::weapon_transmog;

void test_offhand_rvas() {
    assert(!is_offhand_rva(kRvaBladeMainR));
    assert(!is_offhand_rva(kRvaDriverMainR));
    assert(is_offhand_rva(kRvaBladeOffL));
    assert(is_offhand_rva(kRvaDriverOffL));
    assert(!is_offhand_rva(0x123456ull));
}

void test_pack_unpack_and_resolve() {
    const TransmogSlot s{373u, 372u};
    const TransmogSlot u = unpack_slot(pack_slot(s));
    assert(u.r == 373u && u.l == 372u);

    TransmogSlot slots[kBladeSlotCount]{};
    slots[0] = {1u, 0u};      // 1001
    slots[3] = {21u, 20u};    // 1004
    slots[45] = {373u, 372u}; // 1046

    assert(resolve_override_rsc(false, 1001u, false, slots, kBladeSlotCount) == 0u);
    assert(resolve_override_rsc(true, 1000u, false, slots, kBladeSlotCount) == 0u);
    assert(resolve_override_rsc(true, 1001u + kBladeSlotCount, false, slots, kBladeSlotCount) == 0u);
    assert(resolve_override_rsc(true, 1001u, false, nullptr, kBladeSlotCount) == 0u);

    assert(resolve_override_rsc(true, 1001u, false, slots, kBladeSlotCount) == 1u);
    assert(resolve_override_rsc(true, 1001u, true, slots, kBladeSlotCount) == 0u);
    assert(resolve_override_rsc(true, 1004u, false, slots, kBladeSlotCount) == 21u);
    assert(resolve_override_rsc(true, 1004u, true, slots, kBladeSlotCount) == 20u);
    assert(resolve_override_rsc(true, 1046u, false, slots, kBladeSlotCount) == 373u);
    assert(resolve_override_rsc(true, 1046u, true, slots, kBladeSlotCount) == 372u);
}

void test_default_rsc_priority() {
    uint16_t r = 0, l = 0;
    assert(compute_blade_default_rsc(2u, 0u, 1u, 0u, r, l));
    assert(r == 2u && l == 0u);

    assert(compute_blade_default_rsc(0u, 0u, 73u, 72u, r, l));
    assert(r == 73u && l == 72u);

    assert(!compute_blade_default_rsc(0u, 0u, 0u, 0u, r, l));
    assert(r == 0u && l == 0u);
}

void test_sanitize_and_search() {
    assert(sanitize_bdat_name("  [ML:HomuriName ]  ") == "");
    assert(sanitize_bdat_name("Mythra\r\n  [ML:Ruby]Style") == "Mythra Style");
    assert(sanitize_bdat_name("KOS-MOS Re:") == "KOS-MOS Re:");
    assert(sanitize_bdat_name("Unclosed [ML:tag") == "Unclosed");

    assert(contains_icase("KOS-MOS Re:", ""));
    assert(contains_icase("KOS-MOS Re:", "kos-mos"));
    assert(contains_icase("Holy Grail Sword", "GRAIL"));
    assert(!contains_icase("Pyra", "Mythra"));
    assert(contains_icase("\xE7\x84\xB0", "\xE7\x84\xB0"));
}

void test_parse_and_format_slots() {
    TransmogSlot slots[kBladeSlotCount]{};
    const size_t n = parse_slots("bad;1000:1,2;1001:0,0; 1001 : 3, 0 ;1004:21,20;1300:9,9;1046:373,372;1004:99,98",
                                 slots, kBladeSlotCount);
    assert(n == 3u);
    assert(slots[0].r == 3u && slots[0].l == 0u);
    assert(slots[3].r == 99u && slots[3].l == 98u);
    assert(slots[45].r == 373u && slots[45].l == 372u);

    assert(format_slots(slots, kBladeSlotCount) == "1001:3,0;1004:99,98;1046:373,372");

    TransmogSlot empty_slots[kBladeSlotCount]{};
    assert(parse_slots("", empty_slots, kBladeSlotCount) == 0u);
    assert(format_slots(empty_slots, kBladeSlotCount).empty());
}

void test_lock_unique_defaults() {
    std::vector<BladeEntry> blades;
    blades.push_back(BladeEntry{1001u, 1u, 1u, 1u, 0u, "Pyra", "Aegis", "Aegis Sword"});
    blades.push_back(BladeEntry{1004u, 1u, 3u, 21u, 20u, "Dromarch", "Twin Rings", "Default Rings"});
    blades.push_back(BladeEntry{1100u, 0u, 14u, 290u, 0u, "Common #1100", "Katana", "Mech Katana"});
    blades.push_back(BladeEntry{1045u, 1u, 22u, 0u, 0u, "ZeroDefault", "Fan", ""});

    TransmogSlot slots[kBladeSlotCount]{};
    slots[1100u - kBladeIdMin] = TransmogSlot{77u, 0u};

    const size_t updated = apply_lock_unique_defaults(blades, slots, kBladeSlotCount);
    assert(updated == 2u);
    assert(slots[1001u - kBladeIdMin].r == 1u && slots[1001u - kBladeIdMin].l == 0u);
    assert(slots[1004u - kBladeIdMin].r == 21u && slots[1004u - kBladeIdMin].l == 20u);
    assert(slots[1100u - kBladeIdMin].r == 77u);  // untouched
    assert(slots[1045u - kBladeIdMin].r == 0u && slots[1045u - kBladeIdMin].l == 0u);
}

}  // namespace

int main() {
    test_offhand_rvas();
    test_pack_unpack_and_resolve();
    test_default_rsc_priority();
    test_sanitize_and_search();
    test_parse_and_format_slots();
    test_lock_unique_defaults();
    std::printf("ok: xc2_weapon_transmog_logic tests passed\n");
    return 0;
}
