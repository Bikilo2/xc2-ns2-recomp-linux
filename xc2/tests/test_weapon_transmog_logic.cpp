// Host C++20 unit tests for xc2_weapon_transmog_logic.h.
#include <cassert>
#include <cstring>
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

void test_pack_unpack_roundtrip() {
    const TransmogSlot s{383u, 382u};
    const uint32_t packed = pack_slot(s);
    const TransmogSlot out = unpack_slot(packed);
    assert(out.r == 383u && out.l == 382u);

    const TransmogSlot z = unpack_slot(pack_slot(TransmogSlot{0, 0}));
    assert(z.r == 0 && z.l == 0);
}

void test_resolve_override_bounds() {
    std::vector<TransmogSlot> slots(kBladeSlotCount, TransmogSlot{0, 0});
    slots[0] = TransmogSlot{11, 22};                      // Blade 1001
    slots[kBladeSlotCount - 1] = TransmogSlot{33, 44};    // Blade 1256

    assert(resolve_override_rsc(false, 1001, false, slots.data(), slots.size()) == 0);
    assert(resolve_override_rsc(true, 1001, false, slots.data(), slots.size()) == 11);
    assert(resolve_override_rsc(true, 1001, true, slots.data(), slots.size()) == 22);
    assert(resolve_override_rsc(true, 1000, false, slots.data(), slots.size()) == 0);
    assert(resolve_override_rsc(true, 1256, true, slots.data(), slots.size()) == 44);
    assert(resolve_override_rsc(true, 1257, false, slots.data(), slots.size()) == 0);
    assert(resolve_override_rsc(true, 1001, false, nullptr, 0) == 0);
}

void test_blade_id_aliases() {
    assert(canonical_blade_id(1074u) == 1003u);  // Pneuma event row
    assert(canonical_blade_id(1075u) == 1001u);  // Pyra event row
    assert(canonical_blade_id(1050u) == 1022u);  // Dagas post-quest strong row
    assert(canonical_blade_id(1042u) == 1049u);  // Sever enemy row -> playable NG+ ally row
    assert(canonical_blade_id(1112u) == 1108u);  // Corvin Flag=1 placeholder row
    assert(canonical_blade_id(1001u) == 1001u);
    assert(canonical_blade_id(1003u) == 1003u);
    assert(canonical_blade_id(1022u) == 1022u);
    assert(canonical_blade_id(1049u) == 1049u);
    assert(canonical_blade_id(1108u) == 1108u);
    assert(canonical_blade_id(1076u) == 1076u);

    std::vector<TransmogSlot> slots(kBladeSlotCount, TransmogSlot{0, 0});
    slots[1001u - kBladeIdMin] = TransmogSlot{33, 44};
    slots[1003u - kBladeIdMin] = TransmogSlot{11, 22};
    slots[1022u - kBladeIdMin] = TransmogSlot{219, 0};
    slots[1049u - kBladeIdMin] = TransmogSlot{367, 0};
    slots[1108u - kBladeIdMin] = TransmogSlot{384, 0};
    // A stale direct slot at the duplicate id must not shadow the canonical slot.
    slots[1074u - kBladeIdMin] = TransmogSlot{55, 66};
    slots[1075u - kBladeIdMin] = TransmogSlot{77, 88};
    slots[1050u - kBladeIdMin] = TransmogSlot{99, 100};
    slots[1042u - kBladeIdMin] = TransmogSlot{101, 102};
    slots[1112u - kBladeIdMin] = TransmogSlot{103, 104};
    assert(resolve_override_rsc(true, 1074u, false, slots.data(), slots.size()) == 11);
    assert(resolve_override_rsc(true, 1074u, true, slots.data(), slots.size()) == 22);
    assert(resolve_override_rsc(true, 1075u, false, slots.data(), slots.size()) == 33);
    assert(resolve_override_rsc(true, 1075u, true, slots.data(), slots.size()) == 44);
    assert(resolve_override_rsc(true, 1050u, false, slots.data(), slots.size()) == 219);
    assert(resolve_override_rsc(true, 1042u, false, slots.data(), slots.size()) == 367);
    assert(resolve_override_rsc(true, 1112u, false, slots.data(), slots.size()) == 384);
}

void test_compute_blade_default_rsc() {
    uint16_t r = 99, l = 99;
    // Prefer PrivateWpnR/L over DefWeapon R/L when present (matches Pyra / KOS-MOS / etc.)
    assert(compute_blade_default_rsc(1, 0, 50, 0, r, l) && r == 1 && l == 0);
    assert(compute_blade_default_rsc(383, 382, 0, 0, r, l) && r == 383 && l == 382);
    // Fall back to DefWeapon R/L when PrivateWpnR/L are zero (matches Dromarch / Poppi / Brighid)
    assert(compute_blade_default_rsc(0, 0, 121, 120, r, l) && r == 121 && l == 120);
    // Neither present
    assert(!compute_blade_default_rsc(0, 0, 0, 0, r, l) && r == 0 && l == 0);
}

void test_sanitize_bdat_name_and_icase() {
    assert(sanitize_bdat_name("  [ML:HomuriName ]  圣杯\n之剑  ") == "圣杯 之剑");
    assert(sanitize_bdat_name("[ML:Unclosed") == "");
    assert(sanitize_bdat_name("Primitive\tSword") == "Primitive Sword");
    assert(sanitize_bdat_name("") == "");

    assert(contains_icase("Monado REX", "monado"));
    assert(contains_icase("圣杯之剑", "圣杯"));
    assert(!contains_icase("Aegis", "Monado"));
    assert(contains_icase("", ""));
    assert(!contains_icase("", "a"));
}

void test_japanese_kana_detection() {
    assert(!contains_japanese_kana(""));
    assert(!contains_japanese_kana("Aegis Sword"));
    assert(!contains_japanese_kana("圣杯之剑 / 初始之剑"));
    assert(!contains_japanese_kana("岩融"));
    assert(contains_japanese_kana("ウツロ"));
    assert(contains_japanese_kana("男・トマホーク"));
    assert(contains_japanese_kana("あいうえお"));
    assert(contains_japanese_kana("ｱｲｳｴｵ"));  // halfwidth katakana
}

void test_classify_blade_row_and_weapon_filter() {
    // Normal Unique Blade (sortCN/GB > 0, no Japanese kana)
    assert(classify_blade_row(true, 1, false, 1, false, false, true) == BladeClass::Unique);
    // Torna dummy Utsuro (sortCN > 0, raw_zh has Japanese kana) -> Skip
    assert(classify_blade_row(true, 12, false, 1, true, false, true) == BladeClass::Skip);
    // Pneuma (sort == 0, [ML:HomuriName ], Flag == 3) -> Unique
    assert(classify_blade_row(false, 3, true, 3, false, false, true) == BladeClass::Unique);
    // Hooded / Event duplicate (sort == 0, [ML:] or normal name, Flag == 1) -> Skip
    assert(classify_blade_row(false, 3, true, 1, false, false, true) == BladeClass::Skip);
    assert(classify_blade_row(false, 1, false, 1, false, false, true) == BladeClass::Skip);
    // Common Blade unnamed template (1082..1101)
    assert(classify_blade_row(false, 0, false, 0, false, false, false) == BladeClass::Common);
    // Common Blade Japanese template (1051..1072, no private weapon, both kana)
    assert(classify_blade_row(false, 80, false, 0, true, true, false) == BladeClass::Common);
    // Unused Utsuro dummy without private weapon (sort == 0, kana only in ZH, EN == "Utsuro") -> Skip
    assert(classify_blade_row(false, 12, false, 0, true, false, false) == BladeClass::Skip);

    // Weapon row usability filter
    assert(is_usable_weapon_row(1, 1, 0, 1, true, "初始之剑", "Primitive Sword"));
    assert(!is_usable_weapon_row(0, 1, 0, 1, true, "初始之剑", "Primitive Sword"));
    assert(!is_usable_weapon_row(1, 0, 0, 1, true, "初始之剑", "Primitive Sword"));
    assert(!is_usable_weapon_row(1, 392, 0, 0, true, "", ""));
    assert(!is_usable_weapon_row(1, 1, 0, 1, false, "初始之剑", "Primitive Sword"));
    assert(!is_usable_weapon_row(1, 1, 0, 1, true, "ダミー武器", "Dummy Weapon"));
    assert(!is_usable_weapon_row(1, 1, 0, 1, true, "占位", "テスト"));
}

void test_bilingual_display_and_helpers() {
    BladeEntry pyra;
    pyra.id = 1001;
    pyra.is_unique = 1;
    pyra.wpn_type = 1;
    pyra.def_r = 1;
    pyra.name_zh = "焰";
    pyra.name_en = "Pyra";
    pyra.wpn_type_zh = "圣杯之剑";
    pyra.wpn_type_en = "Aegis Sword";
    pyra.def_wpn_zh = "初始之剑";
    pyra.def_wpn_en = "Primitive Sword";

    assert(blade_display_name(pyra, true) == "焰");
    assert(blade_display_name(pyra, false) == "Pyra");
    assert(wpn_type_display_name(pyra, true) == "圣杯之剑");
    assert(wpn_type_display_name(pyra, false) == "Aegis Sword");
    assert(def_wpn_display_name(pyra, true) == "初始之剑");
    assert(def_wpn_display_name(pyra, false) == "Primitive Sword");

    // Pneuma dynamic fallback (name empty after stripping [ML:HomuriName ])
    BladeEntry pneuma;
    pneuma.id = 1003;
    pneuma.is_unique = 1;
    pneuma.wpn_type = 1;
    pneuma.def_r = 3;
    pneuma.def_wpn_zh = "第三之剑";
    pneuma.def_wpn_en = "Tertiary Sword";
    assert(blade_display_name(pneuma, true) == "灵");
    assert(blade_display_name(pneuma, false) == "Pneuma");

    // Any other unique row with no localized name gets a neutral id label, not its default weapon's name.
    BladeEntry unnamed;
    unnamed.id = 1099;
    unnamed.is_unique = 1;
    unnamed.def_wpn_zh = "初始战斧";
    unnamed.def_wpn_en = "Primitive Axe";
    assert(blade_display_name(unnamed, true) == "异刃 #1099");
    assert(blade_display_name(unnamed, false) == "Blade #1099");

    // Common Blade dynamic fallback
    BladeEntry common;
    common.id = 1051;
    common.is_unique = 0;
    common.wpn_type = 10;
    assert(blade_display_name(common, true) == "普通异刃 #1051");
    assert(blade_display_name(common, false) == "Common Blade #1051");
    assert(def_wpn_display_name(common, true) == "默认武器");
    assert(def_wpn_display_name(common, false) == "Default Weapon");
    assert(wpn_type_display_name(common, true) == "类型 #10");
    assert(wpn_type_display_name(common, false) == "Type #10");

    // SkinEntry bilingual display
    SkinEntry sk;
    sk.label_zh = "莫纳德";
    sk.label_en = "Monado";
    sk.label_cross_zh = "[莫纳德] 莫纳德";
    sk.label_cross_en = "[Monado] Monado";
    assert(skin_display_label(sk, true, false) == "莫纳德");
    assert(skin_display_label(sk, false, false) == "Monado");
    assert(skin_display_label(sk, true, true) == "[莫纳德] 莫纳德");
    assert(skin_display_label(sk, false, true) == "[Monado] Monado");

    // Party Mythra active resolution, alias canonicalization, and selection clamp
    assert(resolve_party_display_blade_id(1, 1001, true) == 1002);
    assert(resolve_party_display_blade_id(1, 1001, false) == 1001);
    assert(resolve_party_display_blade_id(1, 1075, true) == 1002);
    assert(resolve_party_display_blade_id(2, 1001, true) == 1001);
    assert(resolve_party_display_blade_id(2, 1050, false) == 1022);
    assert(resolve_party_display_blade_id(1, 1011, true) == 1011);

    assert(clamp_blade_selection(-1, 0) == -1);
    assert(clamp_blade_selection(5, 0) == -1);
    assert(clamp_blade_selection(-1, 10) == 0);
    assert(clamp_blade_selection(3, 10) == 3);
    assert(clamp_blade_selection(15, 10) == 9);
}

void test_parse_and_format_slots_roundtrip() {
    std::vector<TransmogSlot> slots(kBladeSlotCount);
    const size_t n = parse_slots("1001:3,0; bad; 999:1,1; 1007:65535,100; 1002:0,0; 1107:383,382",
                                 slots.data(), slots.size());
    assert(n == 3);
    assert(slots[0].r == 3 && slots[0].l == 0);
    assert(slots[6].r == 65535 && slots[6].l == 100);
    assert(slots[106].r == 383 && slots[106].l == 382);

    const std::string encoded = format_slots(slots.data(), slots.size());
    assert(encoded == "1001:3,0;1007:65535,100;1107:383,382");

    // Alias IDs saved in ini migrate onto their canonical Blade slot.
    const size_t migrated = parse_slots("1050:12,0; 1042:34,0; 1112:56,0", slots.data(), slots.size());
    assert(migrated == 3);
    assert(format_slots(slots.data(), slots.size()) == "1022:12,0;1049:34,0;1108:56,0");
}

void test_apply_lock_unique_defaults() {
    std::vector<BladeEntry> blades(3);
    blades[0].id = 1001;
    blades[0].is_unique = 1;
    blades[0].def_r = 1;
    blades[0].def_l = 0;

    blades[1].id = 1051;
    blades[1].is_unique = 0;  // Common blade skipped
    blades[1].def_r = 199;
    blades[1].def_l = 0;

    blades[2].id = 1107;
    blades[2].is_unique = 1;
    blades[2].def_r = 383;
    blades[2].def_l = 382;

    std::vector<TransmogSlot> slots(kBladeSlotCount, TransmogSlot{0, 0});
    const size_t updated = apply_lock_unique_defaults(blades, slots.data(), slots.size());
    assert(updated == 2);
    assert(slots[0].r == 1 && slots[0].l == 0);
    assert(slots[50].r == 0 && slots[50].l == 0);
    assert(slots[106].r == 383 && slots[106].l == 382);
}

}  // namespace

int main() {
    test_offhand_rvas();
    test_pack_unpack_roundtrip();
    test_resolve_override_bounds();
    test_blade_id_aliases();
    test_compute_blade_default_rsc();
    test_sanitize_bdat_name_and_icase();
    test_japanese_kana_detection();
    test_classify_blade_row_and_weapon_filter();
    test_bilingual_display_and_helpers();
    test_parse_and_format_slots_roundtrip();
    test_apply_lock_unique_defaults();
    return 0;
}
