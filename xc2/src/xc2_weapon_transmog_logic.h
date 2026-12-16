// SPDX-License-Identifier: GPL-3.0-or-later
// Pure decision/serialization helpers for XC2 weapon transmog (header-only, zero runtime dependencies).
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace xc2::weapon_transmog {

inline constexpr uint32_t kBladeIdMin = 1001u;
inline constexpr size_t kBladeSlotCount = 256u;
inline constexpr uint32_t kPyraBladeId = 1001u;
inline constexpr uint32_t kMythraBladeId = 1002u;
inline constexpr uint32_t kPneumaBladeId = 1003u;

// Duplicate CHR_Bl rows alias the canonical playable Blade so the F1 catalog lists each Blade once and
// hook/party lookups always hit the same override slot:
// - 1074 -> 1003 (Flag=1 Pneuma event row), 1075 -> 1001 (Flag=1 Pyra event row)
// - 1050 -> 1022 (Dagas post-quest strong row "クビラ2・強"; identical weapon to pre-quest 1022 "クビラ1・弱")
// - 1042 -> 1049 (Sever enemy/story row "ザンテツ" -> playable NG+ ally row "ザンテツ（仲間）", WeaponType=26)
// - 1112 -> 1108 (Corvin Flag=1 unused placeholder row bl400202 -> playable DLC Corvin 1108 bl400201)
inline constexpr uint32_t canonical_blade_id(uint32_t blade_id) {
    switch (blade_id) {
        case 1074u: return kPneumaBladeId;
        case 1075u: return kPyraBladeId;
        case 1050u: return 1022u;
        case 1042u: return 1049u;
        case 1112u: return 1108u;
        default: return blade_id;
    }
}

inline constexpr uint64_t kRvaBladeMainR = 0x578ba0ull;
inline constexpr uint64_t kRvaDriverMainR = 0x578ca4ull;
inline constexpr uint64_t kRvaBladeOffL = 0x578da0ull;
inline constexpr uint64_t kRvaDriverOffL = 0x578e20ull;

struct TransmogSlot {
    uint16_t r = 0;
    uint16_t l = 0;
};

struct BladeEntry {
    uint16_t id = 0;
    uint8_t is_unique = 0;
    uint8_t wpn_type = 0;
    uint16_t def_r = 0;
    uint16_t def_l = 0;
    std::string name_zh;
    std::string name_en;
    std::string wpn_type_zh;
    std::string wpn_type_en;
    std::string def_wpn_zh;
    std::string def_wpn_en;
};

struct SkinEntry {
    uint16_t rsc_r = 0;
    uint16_t rsc_l = 0;
    uint8_t wpn_type = 0;
    uint8_t is_exclusive = 0;
    std::string label_zh;
    std::string label_en;
    std::string label_cross_zh;
    std::string label_cross_en;
};

enum class BladeClass : uint8_t {
    Skip = 0,
    Common = 1,
    Unique = 2,
};

inline constexpr bool is_offhand_rva(uint64_t rva) {
    return rva == kRvaBladeOffL || rva == kRvaDriverOffL;
}

inline constexpr uint32_t pack_slot(TransmogSlot slot) {
    return static_cast<uint32_t>(slot.r) | (static_cast<uint32_t>(slot.l) << 16);
}

inline constexpr TransmogSlot unpack_slot(uint32_t packed) {
    return TransmogSlot{
        static_cast<uint16_t>(packed & 0xFFFFu),
        static_cast<uint16_t>((packed >> 16) & 0xFFFFu),
    };
}

inline uint16_t resolve_override_rsc(bool enabled, uint32_t blade_id, bool is_left,
                                     const TransmogSlot* slots, size_t slot_count) {
    if (!enabled || !slots || blade_id < kBladeIdMin) return 0;
    blade_id = canonical_blade_id(blade_id);
    const size_t idx = static_cast<size_t>(blade_id - kBladeIdMin);
    if (idx >= slot_count) return 0;
    return is_left ? slots[idx].l : slots[idx].r;
}

inline bool compute_blade_default_rsc(uint16_t priv_r, uint16_t priv_l,
                                      uint16_t wpn_r, uint16_t wpn_l,
                                      uint16_t& out_r, uint16_t& out_l) {
    if (priv_r != 0 || priv_l != 0) {
        out_r = priv_r;
        out_l = priv_l;
        return true;
    }
    if (wpn_r != 0 || wpn_l != 0) {
        out_r = wpn_r;
        out_l = wpn_l;
        return true;
    }
    out_r = 0;
    out_l = 0;
    return false;
}

inline std::string sanitize_bdat_name(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool prev_space = true;  // trims leading whitespace
    for (size_t i = 0; i < raw.size(); ++i) {
        if (i + 4 <= raw.size() && raw.substr(i, 4) == "[ML:") {
            const size_t close = raw.find(']', i + 4);
            if (close == std::string_view::npos) break;
            i = close;
            continue;
        }
        const unsigned char ch = static_cast<unsigned char>(raw[i]);
        if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
            continue;
        }
        out.push_back(static_cast<char>(ch));
        prev_space = false;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

inline bool contains_japanese_kana(std::string_view s) {
    for (size_t i = 0; i + 2 < s.size(); ++i) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        if ((b0 & 0xF0u) != 0xE0u) continue;
        const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
        const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) continue;
        const uint32_t cp =
            (static_cast<uint32_t>(b0 & 0x0Fu) << 12) |
            (static_cast<uint32_t>(b1 & 0x3Fu) << 6) |
            static_cast<uint32_t>(b2 & 0x3Fu);
        if ((cp >= 0x3040u && cp <= 0x309Fu) ||  // Hiragana
            (cp >= 0x30A0u && cp <= 0x30FFu) ||  // Katakana
            (cp >= 0xFF65u && cp <= 0xFF9Fu)) {  // Halfwidth Katakana
            return true;
        }
        i += 2;
    }
    return false;
}

inline constexpr BladeClass classify_blade_row(bool has_sort_order, uint32_t name_id,
                                               bool has_ml_tag, uint32_t flag,
                                               bool has_kana_zh, bool has_kana_en,
                                               bool has_private_wpn) {
    if (has_sort_order) {
        return has_kana_zh ? BladeClass::Skip : BladeClass::Unique;
    }
    if (has_ml_tag && flag == 3u) return BladeClass::Unique;
    if (!has_private_wpn && (name_id == 0u || (has_kana_zh && has_kana_en))) return BladeClass::Common;
    return BladeClass::Skip;
}

inline bool is_usable_weapon_row(uint32_t wpn_type, uint32_t rsc_r, uint32_t rsc_l,
                                 uint32_t name_id, bool referenced_by_blade_or_chip,
                                 std::string_view name_zh, std::string_view name_en) {
    if (wpn_type == 0u || wpn_type > 255u) return false;
    if ((rsc_r == 0u && rsc_l == 0u) || rsc_r > 0xFFFFu || rsc_l > 0xFFFFu) return false;
    if (name_id == 0u || !referenced_by_blade_or_chip) return false;
    if (name_zh.empty() && name_en.empty()) return false;
    if (contains_japanese_kana(name_zh) || contains_japanese_kana(name_en)) return false;
    return true;
}

inline std::string def_wpn_display_name(const BladeEntry& b, bool lang_zh) {
    const std::string_view primary = lang_zh ? std::string_view(b.def_wpn_zh) : std::string_view(b.def_wpn_en);
    if (!primary.empty()) return std::string(primary);
    const std::string_view fallback = lang_zh ? std::string_view(b.def_wpn_en) : std::string_view(b.def_wpn_zh);
    if (!fallback.empty()) return std::string(fallback);
    return lang_zh ? "默认武器" : "Default Weapon";
}

inline std::string wpn_type_display_name(const BladeEntry& b, bool lang_zh) {
    const std::string_view primary = lang_zh ? std::string_view(b.wpn_type_zh) : std::string_view(b.wpn_type_en);
    if (!primary.empty()) return std::string(primary);
    const std::string_view fallback = lang_zh ? std::string_view(b.wpn_type_en) : std::string_view(b.wpn_type_zh);
    if (!fallback.empty()) return std::string(fallback);
    return std::string(lang_zh ? "类型 #" : "Type #") + std::to_string(b.wpn_type);
}

inline std::string blade_display_name(const BladeEntry& b, bool lang_zh) {
    const std::string_view primary = lang_zh ? std::string_view(b.name_zh) : std::string_view(b.name_en);
    if (!primary.empty()) return std::string(primary);
    const std::string_view fallback = lang_zh ? std::string_view(b.name_en) : std::string_view(b.name_zh);
    if (!fallback.empty()) return std::string(fallback);
    // CHR_Bl Name=3 is the [ML:HomuriName ] macro; the game substitutes Pneuma's display name at runtime. Keep
    // the project's existing naming (xc2_wardrobe_logic.h) instead of falling back to the default weapon name.
    if (b.id == kPneumaBladeId) return lang_zh ? "灵" : "Pneuma";
    if (b.is_unique) {
        return (lang_zh ? "异刃 #" : "Blade #") + std::to_string(b.id);
    }
    return std::string(lang_zh ? "普通异刃 #" : "Common Blade #") + std::to_string(b.id);
}

inline std::string skin_display_label(const SkinEntry& sk, bool lang_zh, bool cross_type) {
    const std::string_view primary = cross_type
        ? (lang_zh ? std::string_view(sk.label_cross_zh) : std::string_view(sk.label_cross_en))
        : (lang_zh ? std::string_view(sk.label_zh) : std::string_view(sk.label_en));
    if (!primary.empty()) return std::string(primary);
    const std::string_view fallback = cross_type
        ? (lang_zh ? std::string_view(sk.label_cross_en) : std::string_view(sk.label_cross_zh))
        : (lang_zh ? std::string_view(sk.label_en) : std::string_view(sk.label_zh));
    return std::string(fallback);
}

inline constexpr uint16_t resolve_party_display_blade_id(uint32_t driver_id, uint16_t blade_id,
                                                         bool mythra_active_on_rex) {
    blade_id = static_cast<uint16_t>(canonical_blade_id(blade_id));
    if (driver_id == 1u && blade_id == 1001u && mythra_active_on_rex) return 1002u;
    return blade_id;
}

inline constexpr int clamp_blade_selection(int selected_idx, size_t blade_count) {
    if (blade_count == 0) return -1;
    if (selected_idx < 0) return 0;
    const size_t max_idx = blade_count - 1u;
    return (static_cast<size_t>(selected_idx) > max_idx) ? static_cast<int>(max_idx) : selected_idx;
}

inline bool contains_icase(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    if (haystack.size() < needle.size()) return false;
    auto fold = [](unsigned char c) -> unsigned char {
        return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + 32) : c;
    };
    const size_t limit = haystack.size() - needle.size();
    for (size_t i = 0; i <= limit; ++i) {
        size_t j = 0;
        while (j < needle.size() &&
               fold(static_cast<unsigned char>(haystack[i + j])) ==
                   fold(static_cast<unsigned char>(needle[j]))) {
            ++j;
        }
        if (j == needle.size()) return true;
    }
    return false;
}

namespace detail {

inline bool parse_u32_token(std::string_view s, uint32_t& out) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    if (s.empty()) return false;
    uint64_t acc = 0;
    for (char ch : s) {
        if (ch < '0' || ch > '9') return false;
        acc = acc * 10u + static_cast<uint64_t>(ch - '0');
        if (acc > 0xFFFFFFFFull) return false;
    }
    out = static_cast<uint32_t>(acc);
    return true;
}

}  // namespace detail

inline size_t parse_slots(std::string_view text, TransmogSlot* slots, size_t slot_count) {
    if (!slots || slot_count == 0) return 0;
    for (size_t i = 0; i < slot_count; ++i) slots[i] = TransmogSlot{0, 0};

    size_t count = 0;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t sep = text.find(';', pos);
        if (sep == std::string_view::npos) sep = text.size();
        std::string_view item = text.substr(pos, sep - pos);
        pos = (sep < text.size()) ? (sep + 1) : text.size();

        const size_t colon = item.find(':');
        if (colon == std::string_view::npos) continue;
        const size_t comma = item.find(',', colon + 1);
        if (comma == std::string_view::npos) continue;

        uint32_t id = 0, r = 0, l = 0;
        if (!detail::parse_u32_token(item.substr(0, colon), id) ||
            !detail::parse_u32_token(item.substr(colon + 1, comma - (colon + 1)), r) ||
            !detail::parse_u32_token(item.substr(comma + 1), l)) {
            continue;
        }
        if (id < kBladeIdMin || r > 0xFFFFu || l > 0xFFFFu) continue;
        if (r == 0 && l == 0) continue;
        id = canonical_blade_id(id);
        const size_t idx = static_cast<size_t>(id - kBladeIdMin);
        if (idx >= slot_count) continue;
        if (slots[idx].r == 0 && slots[idx].l == 0) ++count;
        slots[idx] = TransmogSlot{static_cast<uint16_t>(r), static_cast<uint16_t>(l)};
    }
    return count;
}

inline std::string format_slots(const TransmogSlot* slots, size_t slot_count) {
    if (!slots || slot_count == 0) return {};
    std::string out;
    for (size_t i = 0; i < slot_count; ++i) {
        if (slots[i].r == 0 && slots[i].l == 0) continue;
        if (!out.empty()) out.push_back(';');
        out += std::to_string(kBladeIdMin + static_cast<uint32_t>(i));
        out.push_back(':');
        out += std::to_string(slots[i].r);
        out.push_back(',');
        out += std::to_string(slots[i].l);
    }
    return out;
}

inline size_t apply_lock_unique_defaults(const std::vector<BladeEntry>& blades,
                                         TransmogSlot* slots, size_t slot_count) {
    if (!slots || slot_count == 0) return 0;
    size_t updated = 0;
    for (const BladeEntry& b : blades) {
        if (!b.is_unique || (b.def_r == 0 && b.def_l == 0) || b.id < kBladeIdMin) continue;
        const size_t idx = static_cast<size_t>(b.id - kBladeIdMin);
        if (idx >= slot_count) continue;
        slots[idx] = TransmogSlot{b.def_r, b.def_l};
        ++updated;
    }
    return updated;
}

}  // namespace xc2::weapon_transmog
