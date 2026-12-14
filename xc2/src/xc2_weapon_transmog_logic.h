// SPDX-License-Identifier: GPL-3.0-or-later
// Pure decision/serialization helpers for XC2 weapon transmog (header-only, zero runtime dependencies).
#pragma once

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace xc2::weapon_transmog {

inline constexpr uint32_t kBladeIdMin = 1001u;
inline constexpr size_t kBladeSlotCount = 256u;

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
    std::string name;
    std::string wpn_type_name;
    std::string def_wpn_name;
};

struct SkinEntry {
    uint16_t rsc_r = 0;
    uint16_t rsc_l = 0;
    uint8_t wpn_type = 0;
    uint8_t is_exclusive = 0;
    std::string label;
    std::string label_cross;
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
