// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime-BDAT Weapon Transmog for Xenoblade Chronicles 2 (Switch 2 Edition 3.0.1).
//
// Hooks the four weapon resource-ID load sites inside f_7100578a50 (0x578ba0 blade R,
// 0x578ca4 driver R, 0x578da0 blade L, 0x578e20 driver L). Purely visual: modifies no
// equipped chips, RomFS files, or saves, and defaults to OFF. Blade/weapon names and
// model IDs are read dynamically from the game's decrypted in-memory BDAT tables.

#include "xc2_weapon_transmog.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "xc2_game_state.h"
#include "xc2_weapon_transmog_logic.h"

namespace xc2::weapon_transmog {
namespace {

using game::deref_ptr;
using game::read_guest;

constexpr uint64_t kDataBdatSingleton = 0x0f2d290ull;

std::atomic<uint64_t> g_main_base{0};
std::atomic<bool> g_enabled{false};
std::array<std::atomic<uint32_t>, kBladeSlotCount> g_atomic_slots{};

struct UiState {
    std::mutex mu;
    bool loaded = false;
    bool load_attempted = false;
    std::vector<BladeEntry> blades;
    std::vector<SkinEntry> skins;
    std::array<TransmogSlot, kBladeSlotCount> shadow{};
    std::string last_ini_slots;
    int selected_blade_idx = -1;
    bool unique_only = true;
    bool cross_type = false;
    char search[128]{};
    char skin_search[128]{};
    std::string notice;
    bool notice_err = false;
};

UiState& ui() {
    static UiState s;
    return s;
}

bool read_bytes(uint64_t addr, void* dst, size_t n) {
    if (!addr || !dst || n == 0 || !nxrt::mem::is_mapped(addr, n)) return false;
    std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
    return true;
}

// ---- Minimal read-only BDAT v2 reader on decrypted in-memory guest tables ----

struct BdatCol {
    uint16_t voff = 0;
    uint8_t typ = 0;
    bool valid = false;
};

struct BdatView {
    uint64_t tbl = 0;
    uint16_t row_sz = 0;
    uint16_t bucket_off = 0;
    uint16_t bucket_n = 0;
    uint16_t row_off = 0;
    uint16_t row_cnt = 0;
    uint16_t id_top = 0;
    uint64_t tbl_end = 0;
    bool valid = false;
};

BdatView open_bdat_view(uint64_t tbl) {
    BdatView v;
    if (tbl < 0x10000ull) return v;
    uint32_t magic = 0;
    uint16_t flags = 0;
    if (!read_guest(tbl, magic) || magic != 0x54414442u) return v;
    if (!read_guest(tbl + 0x04, flags) || (flags & 2u) != 0u) return v;  // must be decrypted
    if (!read_guest(tbl + 0x08, v.row_sz) || !read_guest(tbl + 0x0A, v.bucket_off) ||
        !read_guest(tbl + 0x0C, v.bucket_n) || !read_guest(tbl + 0x0E, v.row_off) ||
        !read_guest(tbl + 0x10, v.row_cnt) || !read_guest(tbl + 0x12, v.id_top)) {
        return v;
    }
    if (v.row_sz == 0 || v.bucket_n == 0 || v.bucket_n > 256) return v;
    uint32_t str_off = 0, str_sz = 0;
    if (read_guest(tbl + 0x18, str_off) && read_guest(tbl + 0x1C, str_sz)) {
        const uint64_t end = static_cast<uint64_t>(str_off) + static_cast<uint64_t>(str_sz);
        if (end >= 0x20ull && end <= 64ull * 1024ull * 1024ull) v.tbl_end = end;
    }
    v.tbl = tbl;
    v.valid = true;
    return v;
}

uint64_t find_bdat_table(uint64_t main_base, const char* target_name) {
    if (!main_base || !target_name) return 0;
    const uint64_t mgr = deref_ptr(main_base + kDataBdatSingleton);
    if (mgr < 0x10000ull) return 0;
    for (uint32_t i = 0; i < 1024u; ++i) {
        const uint64_t tbl = deref_ptr(mgr + 0x10ull + static_cast<uint64_t>(i) * 8ull);
        if (tbl < 0x10000ull) continue;
        uint32_t magic = 0;
        uint16_t name_off = 0;
        if (!read_guest(tbl, magic) || magic != 0x54414442u ||
            !read_guest(tbl + 0x06, name_off) || name_off < 0x18u) {
            continue;
        }
        char buf[64]{};
        if (read_bytes(tbl + name_off, buf, sizeof(buf) - 1)) {
            buf[sizeof(buf) - 1] = '\0';
            if (std::strcmp(buf, target_name) == 0) return tbl;
        }
    }
    return 0;
}

BdatCol find_bdat_col(const BdatView& v, const char* col_name) {
    BdatCol out;
    if (!v.valid || !col_name) return out;
    for (uint16_t b = 0; b < v.bucket_n; ++b) {
        uint16_t e = 0;
        if (!read_guest(v.tbl + v.bucket_off + static_cast<uint64_t>(b) * 2ull, e)) continue;
        for (int guard = 0; guard < 64 && e != 0; ++guard) {
            uint16_t desc = 0, nxt = 0, noff = 0;
            if (!read_guest(v.tbl + e, desc) || !read_guest(v.tbl + e + 2, nxt) ||
                !read_guest(v.tbl + e + 4, noff)) {
                break;
            }
            char buf[64]{};
            if (read_bytes(v.tbl + noff, buf, sizeof(buf) - 1)) {
                buf[sizeof(buf) - 1] = '\0';
                if (std::strcmp(buf, col_name) == 0) {
                    if (read_guest(v.tbl + desc + 1, out.typ) &&
                        read_guest(v.tbl + desc + 2, out.voff)) {
                        out.valid = true;
                    }
                    return out;
                }
            }
            e = nxt;
        }
    }
    return out;
}

uint32_t read_bdat_uint(const BdatView& v, const BdatCol& col, uint32_t row_id, uint32_t def = 0) {
    if (!v.valid || !col.valid || row_id < v.id_top ||
        row_id >= static_cast<uint32_t>(v.id_top) + v.row_cnt) {
        return def;
    }
    const uint64_t row = v.tbl + v.row_off + static_cast<uint64_t>(row_id - v.id_top) * v.row_sz;
    if (col.typ == 1 || col.typ == 4) {
        uint8_t val = 0;
        return read_guest(row + col.voff, val) ? static_cast<uint32_t>(val) : def;
    }
    if (col.typ == 2 || col.typ == 5) {
        uint16_t val = 0;
        return read_guest(row + col.voff, val) ? static_cast<uint32_t>(val) : def;
    }
    if (col.typ == 3 || col.typ == 6) {
        uint32_t val = 0;
        return read_guest(row + col.voff, val) ? val : def;
    }
    return def;
}

std::string read_bdat_str(const BdatView& v, const BdatCol& col, uint32_t row_id) {
    if (!v.valid || !col.valid || col.typ != 7 || v.tbl_end == 0 ||
        row_id < v.id_top || row_id >= static_cast<uint32_t>(v.id_top) + v.row_cnt) {
        return {};
    }
    const uint64_t row = v.tbl + v.row_off + static_cast<uint64_t>(row_id - v.id_top) * v.row_sz;
    uint32_t off = 0;
    if (!read_guest(row + col.voff, off) || off == 0 || off >= v.tbl_end) return {};
    char buf[256]{};
    const size_t n = static_cast<size_t>(std::min<uint64_t>(sizeof(buf) - 1, v.tbl_end - off));
    if (n == 0 || !read_bytes(v.tbl + off, buf, n)) return {};
    buf[n] = '\0';
    return sanitize_bdat_name(buf);
}

// Caller holds ui().mu.
void publish_slots_atomic_locked() {
    const auto& sh = ui().shadow;
    for (size_t i = 0; i < kBladeSlotCount; ++i) {
        g_atomic_slots[i].store(pack_slot(sh[i]), std::memory_order_relaxed);
    }
}

// Caller holds ui().mu.
void persist_slots_locked(bool lang_zh) {
    publish_slots_atomic_locked();
    const std::string encoded = format_slots(ui().shadow.data(), kBladeSlotCount);
    ui().last_ini_slots = encoded;
    std::string err;
    if (!nxrt::config_write("xc2", "weapon_transmog_slots", encoded, &err)) {
        ui().notice = (lang_zh ? "写入 nxrt.ini 失败: " : "Save failed: ") + err;
        ui().notice_err = true;
    } else {
        ui().notice.clear();
        ui().notice_err = false;
    }
}

bool load_catalog_from_guest_bdat(uint64_t main_base, bool lang_zh,
                                  std::vector<BladeEntry>& out_blades,
                                  std::vector<SkinEntry>& out_skins) {
    out_blades.clear();
    out_skins.clear();

    const BdatView chr_bl = open_bdat_view(find_bdat_table(main_base, "CHR_Bl"));
    const BdatView itm_wpn = open_bdat_view(find_bdat_table(main_base, "ITM_PcWpn"));
    const BdatView itm_wt = open_bdat_view(find_bdat_table(main_base, "ITM_PcWpnType"));
    if (!chr_bl.valid || !itm_wpn.valid || !itm_wt.valid) return false;

    const BdatView chr_bl_ms = open_bdat_view(find_bdat_table(main_base, "chr_bl_ms"));
    const BdatView itm_wpn_ms = open_bdat_view(find_bdat_table(main_base, "itm_pcwpn_ms"));
    const BdatView itm_wt_ms = open_bdat_view(find_bdat_table(main_base, "itm_pcwpntype_ms"));

    const BdatCol ms_bl_name = find_bdat_col(chr_bl_ms, "name");
    const BdatCol ms_wpn_name = find_bdat_col(itm_wpn_ms, "name");
    const BdatCol ms_wt_name = find_bdat_col(itm_wt_ms, "name");

    const BdatCol wt_name_col = find_bdat_col(itm_wt, "Name");
    auto lookup_wt_name = [&](uint32_t wt) -> std::string {
        const uint32_t mid = read_bdat_uint(itm_wt, wt_name_col, wt);
        std::string s = mid ? read_bdat_str(itm_wt_ms, ms_wt_name, mid) : std::string{};
        if (s.empty()) s = "Type #" + std::to_string(wt);
        return s;
    };

    const BdatCol wpn_wt = find_bdat_col(itm_wpn, "WpnType");
    const BdatCol wpn_rr = find_bdat_col(itm_wpn, "RscR");
    const BdatCol wpn_rl = find_bdat_col(itm_wpn, "RscL");
    const BdatCol wpn_nm = find_bdat_col(itm_wpn, "Name");
    if (!wpn_wt.valid || !wpn_rr.valid || !wpn_rl.valid) return false;

    auto lookup_wpn_name = [&](uint32_t wpn_id) -> std::string {
        if (!wpn_id) return {};
        const uint32_t mid = read_bdat_uint(itm_wpn, wpn_nm, wpn_id);
        return mid ? read_bdat_str(itm_wpn_ms, ms_wpn_name, mid) : std::string{};
    };

    // Key: (wpn_type, rsc_r, rsc_l) -> raw localized skin label
    using SkinKey = std::tuple<uint8_t, uint16_t, uint16_t>;
    struct SkinRec {
        uint8_t is_exclusive = 0;
        std::string base_name;
    };
    std::map<SkinKey, SkinRec> skin_map;

    for (uint32_t i = 0; i < itm_wpn.row_cnt; ++i) {
        const uint32_t rid = static_cast<uint32_t>(itm_wpn.id_top) + i;
        const uint32_t wt = read_bdat_uint(itm_wpn, wpn_wt, rid);
        const uint32_t rr = read_bdat_uint(itm_wpn, wpn_rr, rid);
        const uint32_t rl = read_bdat_uint(itm_wpn, wpn_rl, rid);
        if (wt == 0 || wt > 255u || (rr == 0 && rl == 0) || rr > 0xFFFFu || rl > 0xFFFFu) continue;
        const SkinKey key{static_cast<uint8_t>(wt), static_cast<uint16_t>(rr), static_cast<uint16_t>(rl)};
        auto it = skin_map.find(key);
        std::string wname = lookup_wpn_name(rid);
        if (it == skin_map.end()) {
            skin_map.emplace(key, SkinRec{0, std::move(wname)});
        } else if (it->second.base_name.empty() && !wname.empty()) {
            it->second.base_name = std::move(wname);
        }
    }

    const BdatCol bl_nm = find_bdat_col(chr_bl, "Name");
    const BdatCol bl_wt = find_bdat_col(chr_bl, "WeaponType");
    const BdatCol bl_dw = find_bdat_col(chr_bl, "DefWeapon");
    const BdatCol bl_pr = find_bdat_col(chr_bl, "PrivateWpnR");
    const BdatCol bl_pl = find_bdat_col(chr_bl, "PrivateWpnL");
    if (!bl_nm.valid || !bl_wt.valid || !bl_dw.valid) return false;

    for (uint32_t i = 0; i < chr_bl.row_cnt; ++i) {
        const uint32_t bid = static_cast<uint32_t>(chr_bl.id_top) + i;
        if (bid < kBladeIdMin || (bid - kBladeIdMin) >= kBladeSlotCount) continue;
        const uint32_t wt = read_bdat_uint(chr_bl, bl_wt, bid);
        if (wt == 0 || wt > 255u) continue;

        const uint32_t nm_id = read_bdat_uint(chr_bl, bl_nm, bid);
        const uint32_t dw_id = read_bdat_uint(chr_bl, bl_dw, bid);
        const uint32_t pr = read_bdat_uint(chr_bl, bl_pr, bid);
        const uint32_t pl = read_bdat_uint(chr_bl, bl_pl, bid);
        const uint32_t wr = dw_id ? read_bdat_uint(itm_wpn, wpn_rr, dw_id) : 0u;
        const uint32_t wl = dw_id ? read_bdat_uint(itm_wpn, wpn_rl, dw_id) : 0u;

        uint16_t def_r = 0, def_l = 0;
        compute_blade_default_rsc(
            static_cast<uint16_t>(std::min<uint32_t>(pr, 0xFFFFu)),
            static_cast<uint16_t>(std::min<uint32_t>(pl, 0xFFFFu)),
            static_cast<uint16_t>(std::min<uint32_t>(wr, 0xFFFFu)),
            static_cast<uint16_t>(std::min<uint32_t>(wl, 0xFFFFu)),
            def_r, def_l);

        std::string wpn_type_name = lookup_wt_name(wt);
        std::string def_wpn_name = lookup_wpn_name(dw_id);
        std::string bname = nm_id ? read_bdat_str(chr_bl_ms, ms_bl_name, nm_id) : std::string{};
        const uint8_t is_uniq = (nm_id != 0) ? 1u : 0u;

        if (bname.empty()) {
            if (is_uniq) {
                bname = "#" + std::to_string(bid);
                if (!def_wpn_name.empty()) bname += " (" + def_wpn_name + ")";
            } else {
                bname = std::string(lang_zh ? "普通异刃 #" : "Common #") + std::to_string(bid);
            }
        }
        if (def_wpn_name.empty()) {
            def_wpn_name = lang_zh ? "默认武器" : "Default Weapon";
        }

        if (pr != 0 || pl != 0) {
            const SkinKey pk{
                static_cast<uint8_t>(wt),
                static_cast<uint16_t>(std::min<uint32_t>(pr, 0xFFFFu)),
                static_cast<uint16_t>(std::min<uint32_t>(pl, 0xFFFFu)),
            };
            auto pit = skin_map.find(pk);
            std::string priv_lbl = bname + " (" + def_wpn_name + ")";
            if (pit == skin_map.end()) {
                skin_map.emplace(pk, SkinRec{1, std::move(priv_lbl)});
            } else {
                pit->second.is_exclusive = 1;
                if (pit->second.base_name.empty()) pit->second.base_name = std::move(priv_lbl);
            }
        }

        BladeEntry entry;
        entry.id = static_cast<uint16_t>(bid);
        entry.is_unique = is_uniq;
        entry.wpn_type = static_cast<uint8_t>(wt);
        entry.def_r = def_r;
        entry.def_l = def_l;
        entry.name = std::move(bname);
        entry.wpn_type_name = std::move(wpn_type_name);
        entry.def_wpn_name = std::move(def_wpn_name);
        out_blades.push_back(std::move(entry));
    }

    // Disambiguate identical display names inside the same weapon type.
    std::map<std::pair<uint8_t, std::string>, int> label_counts;
    std::map<uint8_t, std::string> wt_names;
    for (const auto& kv : skin_map) {
        const uint8_t wt = std::get<0>(kv.first);
        if (wt_names.find(wt) == wt_names.end()) wt_names.emplace(wt, lookup_wt_name(wt));
        if (!kv.second.base_name.empty()) {
            ++label_counts[{wt, kv.second.base_name}];
        }
    }

    out_skins.reserve(skin_map.size());
    for (const auto& kv : skin_map) {
        const uint8_t wt = std::get<0>(kv.first);
        const uint16_t rr = std::get<1>(kv.first);
        const uint16_t rl = std::get<2>(kv.first);
        const SkinRec& rec = kv.second;

        std::string lbl = rec.base_name;
        if (lbl.empty()) {
            lbl = "Rsc (" + std::to_string(rr) + (rl ? ("," + std::to_string(rl)) : "") + ")";
        } else if (label_counts[{wt, rec.base_name}] > 1) {
            lbl += " (#" + std::to_string(rr) + (rl ? ("," + std::to_string(rl)) : "") + ")";
        }

        SkinEntry sk;
        sk.rsc_r = rr;
        sk.rsc_l = rl;
        sk.wpn_type = wt;
        sk.is_exclusive = rec.is_exclusive;
        sk.label_cross = "[" + wt_names[wt] + "] " + lbl;
        sk.label = std::move(lbl);
        out_skins.push_back(std::move(sk));
    }

    std::sort(out_blades.begin(), out_blades.end(), [](const BladeEntry& a, const BladeEntry& b) {
        if (a.is_unique != b.is_unique) return a.is_unique > b.is_unique;
        return a.id < b.id;
    });
    std::sort(out_skins.begin(), out_skins.end(), [](const SkinEntry& a, const SkinEntry& b) {
        if (a.wpn_type != b.wpn_type) return a.wpn_type < b.wpn_type;
        if (a.is_exclusive != b.is_exclusive) return a.is_exclusive > b.is_exclusive;
        if (a.rsc_r != b.rsc_r) return a.rsc_r < b.rsc_r;
        return a.rsc_l < b.rsc_l;
    });

    NXLOG_I("wpn_transmog", "loaded %zu blade(s) and %zu weapon skin(s) from guest BDAT",
            out_blades.size(), out_skins.size());
    return !out_blades.empty() && !out_skins.empty();
}

void hook_weapon_rsc(::Ctx* c, uint64_t, void* user) {
    if (!c || !g_enabled.load(std::memory_order_relaxed)) return;
    const uint32_t bid = static_cast<uint32_t>(c->x[20]);
    if (bid < kBladeIdMin) return;
    const size_t idx = static_cast<size_t>(bid - kBladeIdMin);
    if (idx >= kBladeSlotCount) return;
    const TransmogSlot slot = unpack_slot(g_atomic_slots[idx].load(std::memory_order_relaxed));
    const bool is_left = (user != nullptr);
    const uint16_t ov = is_left ? slot.l : slot.r;
    if (ov != 0) c->x[1] = static_cast<uint64_t>(ov);
}

}  // namespace

void arm_301(uint64_t main_base) {
    g_main_base.store(main_base, std::memory_order_relaxed);
    sync_config();

    nxrt::hook_add_inline(main_base + kRvaBladeMainR, hook_weapon_rsc, nullptr);
    nxrt::hook_add_inline(main_base + kRvaDriverMainR, hook_weapon_rsc, nullptr);
    nxrt::hook_add_inline(main_base + kRvaBladeOffL, hook_weapon_rsc, reinterpret_cast<void*>(1));
    nxrt::hook_add_inline(main_base + kRvaDriverOffL, hook_weapon_rsc, reinterpret_cast<void*>(1));

    NXLOG_I("wpn_transmog", "armed 4 weapon resource hooks (0x578ba0/8ca4 R, 0x578da0/8e20 L; default OFF)");
}

void sync_config() {
    const bool en = nxrt::config_get_bool("xc2", "weapon_transmog", false);
    g_enabled.store(en, std::memory_order_relaxed);

    const std::string ini_slots = nxrt::config_get_str("xc2", "weapon_transmog_slots", "");
    std::lock_guard<std::mutex> lk(ui().mu);
    if (!ui().load_attempted || ini_slots != ui().last_ini_slots) {
        ui().load_attempted = true;
        ui().last_ini_slots = ini_slots;
        parse_slots(ini_slots, ui().shadow.data(), kBladeSlotCount);
        publish_slots_atomic_locked();
    }
}

bool enabled() {
    return g_enabled.load(std::memory_order_relaxed);
}

void draw_f1_ui(bool lang_zh) {
    UiState& s = ui();
    std::lock_guard<std::mutex> lk(s.mu);

    auto tr = [lang_zh](const char* zh, const char* en) -> const char* { return lang_zh ? zh : en; };

    const uint64_t mb = g_main_base.load(std::memory_order_relaxed);
    if (!s.loaded && mb != 0) {
        s.loaded = load_catalog_from_guest_bdat(mb, lang_zh, s.blades, s.skins);
        if (s.loaded && s.selected_blade_idx < 0 && !s.blades.empty()) {
            s.selected_blade_idx = 0;
        }
    }

    if (!s.loaded) {
        ImGui::TextDisabled("%s", tr("等待游戏 BDAT 数据就绪（进入主菜单或存档读图后点击刷新）...",
                                      "Waiting for game BDAT tables (load into the menu/field, then click Refresh)..."));
        if (ImGui::Button(tr("刷新游戏武器表##wtm_retry", "Refresh catalog##wtm_retry"))) {
            if (mb != 0) {
                s.loaded = load_catalog_from_guest_bdat(mb, lang_zh, s.blades, s.skins);
                if (s.loaded && s.selected_blade_idx < 0 && !s.blades.empty()) s.selected_blade_idx = 0;
            }
        }
        return;
    }

    bool changed = false;

    if (ImGui::Button(tr("一键：全部稀有/剧情异刃锁定初始外观##wtm_lock_all",
                         "Lock all Rare/Story Blades to default##wtm_lock_all"))) {
        apply_lock_unique_defaults(s.blades, s.shadow.data(), kBladeSlotCount);
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("全部恢复跟随芯片##wtm_reset_all", "Reset all to chip##wtm_reset_all"))) {
        s.shadow.fill(TransmogSlot{0, 0});
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("重载表##wtm_reload", "Reload##wtm_reload"))) {
        if (mb != 0) load_catalog_from_guest_bdat(mb, lang_zh, s.blades, s.skins);
    }

    ImGui::SetNextItemWidth(std::min(260.0f, ImGui::GetContentRegionAvail().x * 0.45f));
    ImGui::InputTextWithHint("##wtm_search",
                             tr("搜索异刃 / 武器类型 / 外观名称...", "Search Blade / type / weapon..."),
                             s.search, sizeof(s.search));
    ImGui::SameLine();
    ImGui::Checkbox(tr("仅稀有/剧情/DLC异刃##wtm_uniq", "Rare/Story/DLC only##wtm_uniq"), &s.unique_only);
    ImGui::SameLine();
    ImGui::Checkbox(tr("跨大类（可能穿模）##wtm_cross", "Cross-type (may clip)##wtm_cross"), &s.cross_type);

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float pane_h = std::max(240.0f, ImGui::GetFrameHeight() * 13.5f);
    const float left_w = std::max(180.0f, avail_w * 0.38f);

    if (ImGui::BeginChild("##wtm_blades", ImVec2(left_w, pane_h), ImGuiChildFlags_Borders)) {
        for (int i = 0; i < static_cast<int>(s.blades.size()); ++i) {
            const BladeEntry& b = s.blades[static_cast<size_t>(i)];
            if (s.unique_only && !b.is_unique) continue;
            if (!contains_icase(b.name, s.search) && !contains_icase(b.wpn_type_name, s.search)) continue;

            const size_t idx = static_cast<size_t>(b.id - kBladeIdMin);
            const bool has_ov = (idx < kBladeSlotCount) && (s.shadow[idx].r != 0 || s.shadow[idx].l != 0);
            char row[224];
            std::snprintf(row, sizeof(row), "%s[%s] %s##wtm_b%u",
                          has_ov ? "* " : "", b.wpn_type_name.c_str(), b.name.c_str(), static_cast<unsigned>(b.id));
            if (ImGui::Selectable(row, s.selected_blade_idx == i)) {
                s.selected_blade_idx = i;
            }
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();

    if (ImGui::BeginChild("##wtm_skins", ImVec2(0.0f, pane_h), ImGuiChildFlags_Borders)) {
        if (s.selected_blade_idx >= 0 && s.selected_blade_idx < static_cast<int>(s.blades.size())) {
            const BladeEntry& b = s.blades[static_cast<size_t>(s.selected_blade_idx)];
            const size_t idx = static_cast<size_t>(b.id - kBladeIdMin);
            const TransmogSlot cur = (idx < kBladeSlotCount) ? s.shadow[idx] : TransmogSlot{0, 0};

            ImGui::Text("%s  (%s | ID:%u)", b.name.c_str(), b.wpn_type_name.c_str(), static_cast<unsigned>(b.id));
            if (cur.r == 0 && cur.l == 0) {
                ImGui::TextColored(ImVec4(0.65f, 0.72f, 0.82f, 1.0f),
                                   tr("当前：跟随核心芯片（原版） | 本刃初始：%s (%u,%u)",
                                      "Current: Follow Core Chip (Stock) | Default: %s (%u,%u)"),
                                   b.def_wpn_name.c_str(), static_cast<unsigned>(b.def_r), static_cast<unsigned>(b.def_l));
            } else {
                ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.55f, 1.0f),
                                   tr("当前幻化 ID：(%u, %u) | 本刃初始：%s (%u,%u)",
                                      "Active Transmog ID: (%u, %u) | Default: %s (%u,%u)"),
                                   static_cast<unsigned>(cur.r), static_cast<unsigned>(cur.l),
                                   b.def_wpn_name.c_str(), static_cast<unsigned>(b.def_r), static_cast<unsigned>(b.def_l));
            }

            if ((b.def_r != 0 || b.def_l != 0) &&
                ImGui::Button(tr("锁定为本刃初始外观##wtm_one_def", "Set own default##wtm_one_def"))) {
                if (idx < kBladeSlotCount) {
                    s.shadow[idx] = TransmogSlot{b.def_r, b.def_l};
                    changed = true;
                }
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("恢复跟随芯片##wtm_one_rst", "Reset to chip##wtm_one_rst"))) {
                if (idx < kBladeSlotCount) {
                    s.shadow[idx] = TransmogSlot{0, 0};
                    changed = true;
                }
            }
            ImGui::Separator();

            ImGui::SetNextItemWidth(std::min(240.0f, ImGui::GetContentRegionAvail().x));
            ImGui::InputTextWithHint("##wtm_skin_search",
                                     tr("筛选武器外观...", "Filter weapon skins..."),
                                     s.skin_search, sizeof(s.skin_search));

            if (ImGui::Selectable(tr("跟随当前核心芯片外观（原版）##wtm_stock",
                                     "Follow equipped Core Chip (Stock)##wtm_stock"),
                                  cur.r == 0 && cur.l == 0)) {
                if (idx < kBladeSlotCount) {
                    s.shadow[idx] = TransmogSlot{0, 0};
                    changed = true;
                }
            }

            for (int j = 0; j < static_cast<int>(s.skins.size()); ++j) {
                const SkinEntry& sk = s.skins[static_cast<size_t>(j)];
                if (!s.cross_type && sk.wpn_type != b.wpn_type) continue;
                const std::string& lbl = s.cross_type ? sk.label_cross : sk.label;
                if (s.skin_search[0] != '\0' && !contains_icase(lbl, s.skin_search)) continue;
                const bool sel = (cur.r == sk.rsc_r && cur.l == sk.rsc_l);
                const bool is_own = (sk.rsc_r == b.def_r && sk.rsc_l == b.def_l);
                char item[320];
                std::snprintf(item, sizeof(item), "%s%s##wtm_s%d",
                              is_own ? tr("[本刃默认] ", "[Default] ") : "", lbl.c_str(), j);
                if (ImGui::Selectable(item, sel) && idx < kBladeSlotCount) {
                    s.shadow[idx] = TransmogSlot{sk.rsc_r, sk.rsc_l};
                    changed = true;
                }
            }
        } else {
            ImGui::TextDisabled("%s", tr("请在左侧选择一位异刃", "Select a Blade on the left"));
        }
    }
    ImGui::EndChild();

    ImGui::TextDisabled("%s", tr("提示：修改即时保存；在游戏中切换异刃或进出异刃/装备菜单即可刷新 3D 武器外观。",
                                  "Tip: Changes save live. Swap Blades or open/close the Blade menu in-game to refresh the 3D weapon."));
    if (!s.notice.empty()) {
        ImGui::TextColored(s.notice_err ? ImVec4(0.95f, 0.35f, 0.35f, 1.0f) : ImVec4(0.35f, 0.85f, 0.55f, 1.0f),
                           "%s", s.notice.c_str());
    }

    if (changed) persist_slots_locked(lang_zh);
}

}  // namespace xc2::weapon_transmog
