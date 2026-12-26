// SPDX-License-Identifier: GPL-3.0-or-later
// Shared Fitting Room core + Peer Standalone Fitting Room Quick Hub module ("wardrobe", order 30).
#include "ui/xc2_fitting_room.h"
#include "ui/xc2_hub_language.h"
#include "ui/xc2_sdf_widgets.h"
#include "xc2_game_actions.h"
#include "nxrt/config.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <vector>

namespace xc2::guide {
namespace {

using Rect = nxrt::gfx::RectF;
using Canvas = nxrt::gfx::CanvasBuildCtx;
using Event = ui::HubInputEvent;
using ui::tr;

constexpr uint32_t kGold  = ui::sdf::kGold;
constexpr uint32_t kCyan  = ui::sdf::kCyan;
constexpr uint32_t kWhite = ui::sdf::kWhite;
constexpr uint32_t kDim   = ui::sdf::kDim;
constexpr uint32_t kMint  = ui::sdf::kMint;

Rect drawer_cell(Rect box, float s, int row, int col = 0, int cols = 1) {
    const float pitch = box.h / 10.f;
    const float width = (box.w - 12.f * s) / static_cast<float>(cols);
    return {box.x + 6.f * s + col * width, box.y + row * pitch + 2.f * s,
            width - 3.f * s, pitch - 4.f * s};
}

Rect drawer_button(Rect box, float s, int id) {
    if (id <= 1) return drawer_cell(box, s, id + 1);
    if (id <= 3) return drawer_cell(box, s, 3, id - 2, 2);
    if (id == 4) return drawer_cell(box, s, 4);
    if (id <= 6) return drawer_cell(box, s, 6, id - 5, 2);
    return drawer_cell(box, s, 7, id - 7, 3);
}

bool hit_click(const Event &e, Rect a) {
    return e.mouse_click && e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, a);
}

}  // namespace

// ============================================================================
// Shared FittingSession implementation (Codex Quick Fit + Standalone Fitting Room)
// ============================================================================

bool FittingSession::weapon_capable(const CodexStore &store) const {
    if (!target.valid || target.is_driver || target.entry_index >= store.index.showcase.blades.size()) return false;
    const auto &b = store.index.showcase.blades[target.entry_index];
    return b.wpn_type != 0 && fitting::slot_for(b.id) < fitting::wt::kBladeSlotCount;
}

const std::vector<world::OutfitVariant> &FittingSession::looks(const CodexStore &store) const {
    static const std::vector<world::OutfitVariant> kEmpty{};
    if (!target.valid) return kEmpty;
    if (target.is_driver) {
        if (target.entry_index >= store.index.showcase.drivers.size()) return kEmpty;
        return store.index.showcase.drivers[target.entry_index].outfits;
    }
    if (target.entry_index >= store.index.showcase.blades.size()) return kEmpty;
    return store.index.showcase.blades[target.entry_index].outfits;
}

fitting::Options FittingSession::options(const CodexStore &store, bool natural) const {
    fitting::Options opts;
    for (auto &ch : wardrobe::kCharacters) opts[ch.key].insert("game");
    for (auto &m : store.mod_looks) opts[m.key].insert("game");
    auto add = [&](wardrobe::Kind kind, const auto &row, bool unlocked) {
        const auto key = store.row_key(kind, row.id);
        if (key.empty() || !unlocked) return;
        for (const auto &o : row.outfits) {
            auto v = fitting::value(o);
            if (v.empty() || (o.is_default && wardrobe::find_character(kind, row.id) < 0)) continue;
            const bool fv = !natural && store.free_view;
            const bool ok = (kind == wardrobe::Kind::Driver)
                ? codex::evaluate_driver_outfit_unlock(row.id, o.model, store.live_prog, fv).unlocked
                : codex::evaluate_blade_outfit_unlock(row.id, o.model, store.live_prog, fv).unlocked;
            if (ok) opts[key].insert(v);
        }
    };
    for (const auto &d : store.index.showcase.drivers) {
        add(wardrobe::Kind::Driver, d,
            codex::evaluate_driver_unlock(d.id, d.torna, store.live_prog, !natural && store.free_view).unlocked);
    }
    for (const auto &b : store.index.showcase.blades) {
        add(wardrobe::Kind::Blade, b,
            codex::evaluate_blade_unlock(b.id, b.group, store.live_prog, !natural && store.free_view).unlocked);
    }
    return opts;
}

int FittingSession::find_weapon(const CodexStore &store, fitting::wt::TransmogSlot s) const {
    for (size_t i = 0; i < store.index.showcase.weapons.size(); ++i) {
        const auto &we = store.index.showcase.weapons[i];
        if (we.rsc_r == s.r && we.rsc_l == s.l && store.weapon_unlock(we).unlocked) return static_cast<int>(i);
    }
    return -1;
}

bool FittingSession::valid_team(const CodexStore &store, const codex::TeamLook &look) const {
    return fitting::validate(look, options(store), [&](uint32_t id, auto sl) {
        const auto &sc = store.index.showcase;
        if (!sc.weapon_users.contains(id)) return false;
        auto def = sc.default_weapons.find(id);
        if (def != sc.default_weapons.end() && def->second == fitting::wt::pack_slot(sl)) return true;
        if (find_weapon(store, sl) < 0) return false;
        for (const auto &b : sc.blades) {
            if (fitting::wt::canonical_blade_id(b.id) == id) return store.blade_unlock(b).unlocked;
        }
        return store.free_view || store.live_prog.owns_blade(id);
    });
}

codex::TeamLook FittingSession::capture_team(const CodexStore &store) const {
    codex::TeamLook look;
    look["name"] = "";
    for (auto key : {fitting::clothes_on, fitting::weapon_on})
        look[key] = nxrt::config_get_bool("xc2", key, false) ? "true" : "false";
    look[fitting::weapons] = fitting::encode(fitting::decode(nxrt::config_get_str("xc2", fitting::weapons, "")));
    for (const auto &[key, _] : options(store))
        look[key] = nxrt::config_get_str("xc2", key.c_str(), "game");
    return look;
}

bool FittingSession::save_book(CodexStore &store, const codex::LookBook &book) {
    auto unlocks = store.sidecar_prog.wardrobe_unlocks;
    // Record natural progress unlocks ONLY (never write free-view unlocks into wardrobe_unlocks).
    for (const auto &[key, values] : options(store, true)) {
        for (const auto &v : values) {
            const auto id = key + "=" + v;
            if (v != "game" && std::find(unlocks.begin(), unlocks.end(), id) == unlocks.end()) {
                unlocks.push_back(id);
            }
        }
    }
    if (!store.save_wardrobe_book(book, unlocks)) {
        notice = tr("进度文件写入失败", "Progress save failed");
        return false;
    }
    return true;
}

void FittingSession::begin_for(CodexStore &store, FittingTarget tgt, int initial_outfit,
                               studio::WeaponStance initial_stance) {
    store.ensure_mod_looks();
    target = tgt;
    stance = saved_stance = initial_stance;
    focus = 0;
    pending = -1;
    editing_name = false;
    notice.clear();
    fit_key.clear();
    if (tgt.valid) {
        if (tgt.is_driver && tgt.entry_index < store.index.showcase.drivers.size()) {
            fit_key = store.row_key(wardrobe::Kind::Driver, store.index.showcase.drivers[tgt.entry_index].id);
        } else if (!tgt.is_driver && tgt.entry_index < store.index.showcase.blades.size()) {
            fit_key = store.row_key(wardrobe::Kind::Blade, store.index.showcase.blades[tgt.entry_index].id);
        }
    }
    draft.snapshot_baseline(initial_outfit, true, -1);
    preview_team(store, capture_team(store), false);
    draft.saved_outfit_idx = initial_outfit;
    save_book(store, store.sidecar_prog.wardrobe_presets);
}

void FittingSession::preview_team(const CodexStore &store, const codex::TeamLook &look, bool from_slot) {
    if (!target.valid) return;
    const auto &lks = looks(store);
    const std::string v = (!fit_key.empty() && look.contains(fitting::clothes_on) &&
                           look.at(fitting::clothes_on) == "true" && look.contains(fit_key))
                              ? look.at(fit_key)
                              : "game";
    const int i = fitting::find_pick(lks, v);
    bool available = false;
    if (i >= 0) {
        available = target.is_driver
            ? store.driver_outfit_unlock(store.index.showcase.drivers[target.entry_index], i).unlocked
            : store.blade_outfit_unlock(store.index.showcase.blades[target.entry_index], i).unlocked;
    }
    draft.fit_game = !available || v == "game";
    draft.outfit_idx = available ? i : 0;
    draft.weapon_idx = -1;
    draft.outfit_changed = from_slot && available && !fit_key.empty();
    draft.weapon_changed = from_slot && weapon_capable(store);
    if (weapon_capable(store) && look.contains(fitting::weapon_on) && look.at(fitting::weapon_on) == "true" &&
        look.contains(fitting::weapons)) {
        const auto &b = store.index.showcase.blades[target.entry_index];
        const auto sl = fitting::decode(look.at(fitting::weapons))[fitting::slot_for(b.id)];
        if (sl.r || sl.l) {
            draft.weapon_idx = find_weapon(store, sl);
            if (draft.weapon_idx < 0) {
                available = false;
                draft.weapon_changed = false;
            } else {
                stance = studio::WeaponStance::Drawn;
            }
        }
    }
    if (!available) notice = tr("部分外观不可预览，显示基础造型", "Unavailable look · base preview");
}

void FittingSession::cancel_preview() {
    editing_name = false;
    pending = -1;
    draft.cancel();
    stance = saved_stance;
}

void FittingSession::step_outfit(const CodexStore &store, int dir) {
    if (!target.valid) return;
    const auto &lks = looks(store);
    const int n = static_cast<int>(lks.size()) + 1;
    int pos = draft.fit_game ? 0 : draft.outfit_idx + 1;
    const auto opts = options(store);
    for (int k = 0; k < n; ++k) {
        pos = (pos + dir + n) % n;
        if (pos && (fit_key.empty() || !opts.contains(fit_key) || !opts.at(fit_key).contains(fitting::value(lks[pos - 1])))) {
            continue;
        }
        draft.preview_outfit(std::max(0, pos - 1), pos == 0);
        if (fit_key.empty()) draft.outfit_changed = false;
        break;
    }
}

void FittingSession::step_weapon(const CodexStore &store, int dir) {
    if (!weapon_capable(store)) return;
    const auto &b = store.index.showcase.blades[target.entry_index];
    const int n = static_cast<int>(store.index.showcase.weapons.size()) + 1;
    int widx = draft.weapon_idx;
    for (int k = 0; k < n; ++k) {
        widx = (widx + 1 + dir + n) % n - 1;
        if (widx < 0) break;
        const auto &we = store.index.showcase.weapons[static_cast<size_t>(widx)];
        if (we.wpn_type == b.wpn_type && store.weapon_unlock(we).unlocked) break;
    }
    draft.preview_weapon(widx);
    stance = studio::WeaponStance::Drawn;
}

void FittingSession::cycle_stance(int dir) {
    stance = static_cast<studio::WeaponStance>((static_cast<int>(stance) + (dir > 0 ? 1 : 2)) % 3);
}

void FittingSession::apply(CodexStore &store, bool team) {
    const auto &saved = store.sidecar_prog.wardrobe_presets[static_cast<size_t>(slot)];
    std::vector<std::pair<std::string, std::string>> changes;
    if (team) {
        if (!valid_team(store, saved)) {
            notice = tr("方案有锁定或缺失项，未应用", "Locked or missing items · unchanged");
            return;
        }
        for (const auto &kv : saved) {
            if (kv.first != "name") changes.emplace_back(kv);
        }
    } else {
        if (draft.outfit_changed && !fit_key.empty()) {
            const auto &lks = looks(store);
            const std::string v = draft.fit_game ? "game" : fitting::value(lks[static_cast<size_t>(draft.outfit_idx)]);
            const auto opts = options(store);
            if (!opts.contains(fit_key) || !opts.at(fit_key).contains(v)) return;
            changes.emplace_back(fit_key, v);
            if (!draft.fit_game) changes.emplace_back(fitting::clothes_on, "true");
        }
        if (draft.weapon_changed && weapon_capable(store)) {
            const auto &b = store.index.showcase.blades[target.entry_index];
            auto slots = fitting::decode(nxrt::config_get_str("xc2", fitting::weapons, ""));
            auto &sl = slots[fitting::slot_for(b.id)];
            sl = {};
            if (draft.weapon_idx >= 0) {
                const auto &we = store.index.showcase.weapons[static_cast<size_t>(draft.weapon_idx)];
                if (!store.weapon_unlock(we).unlocked) return;
                sl = {we.rsc_r, we.rsc_l};
                changes.emplace_back(fitting::weapon_on, "true");
            }
            changes.emplace_back(fitting::weapons, fitting::encode(slots));
        }
    }
    if (changes.empty()) {
        notice = tr("没有可应用的外观", "No applicable changes");
        return;
    }
    std::string err;
    if (!actions::apply_appearance(changes, &err)) {
        notice = tr("配置写入失败", "Could not write settings");
        return;
    }
    notice = tr("已写入 F1 · 场景允许时刷新", "Saved to F1 · reload when safe");
    preview_team(store, capture_team(store), false);
    draft.saved_outfit_idx = draft.outfit_idx;
    draft.saved_fit_game = draft.fit_game;
    draft.saved_weapon_idx = draft.weapon_idx;
    saved_stance = stance;
}

bool FittingSession::perform_action(CodexStore &store, int id, int dir) {
    notice.clear();
    if (pending != id) pending = -1;
    auto book = store.sidecar_prog.wardrobe_presets;
    auto &cur_slot = book[static_cast<size_t>(slot)];
    if (id >= 5 && id != 7 && cur_slot.empty()) {
        notice = tr("空槽位 · 请先保存", "Empty slot · save first");
        return false;
    }
    if ((id == 2 || id == 6 || id == 9 || (id == 7 && !cur_slot.empty())) && pending != id) {
        pending = id;
        notice = (id == 2) ? tr("再次确认 · 自动开启所需总开关", "Confirm · enables needed F1 switches")
                           : tr("再次点击确认 · 返回取消", "Press again to confirm · Back cancels");
        return false;
    }
    pending = -1;
    if (id == 0) {
        step_outfit(store, dir);
        return true;
    }
    if (id == 1) {
        step_weapon(store, dir);
        return true;
    }
    if (id == 2 || id == 6) {
        apply(store, id == 6);
        return true;
    }
    if (id == 3) {
        preview_team(store, capture_team(store), false);
        notice = tr("已还原当前 F1 外观", "Reloaded current F1 look");
        return true;
    }
    if (id == 4) {
        slot = (slot + dir + static_cast<int>(book.size())) % static_cast<int>(book.size());
        return false;
    }
    if (id == 5) {
        if (valid_team(store, cur_slot)) {
            notice = tr("仅预览此角色 · 未应用", "Character preview only");
            preview_team(store, cur_slot, true);
            return true;
        }
        notice = tr("方案有锁定或缺失项", "Locked or missing items");
        return false;
    }
    if (id == 8) {
        edit_name.clear();
        editing_name = true;
        letter = 0;
        return false;
    }
    if (id == 7) {
        auto now = capture_team(store);
        if (!store.mods_added || !valid_team(store, now)) {
            notice = tr("F1 有锁定或不可用项，未保存", "Locked or missing F1 items · not saved");
            return false;
        }
        if (cur_slot.contains("name")) now["name"] = cur_slot.at("name");
        cur_slot = std::move(now);
    } else {
        cur_slot.clear();
    }
    if (save_book(store, book)) {
        notice = (id == 7) ? tr("已保存全队 F1 配置", "F1 team saved") : tr("方案已删除", "Deleted");
    }
    return false;
}

studio::ModelRequest FittingSession::build_request(const CodexStore &store) const {
    if (!target.valid) return {};
    if (target.is_driver) {
        if (target.entry_index >= store.index.showcase.drivers.size()) return {};
        const auto &d = store.index.showcase.drivers[target.entry_index];
        return build_driver_request(d, draft.outfit_idx, stance);
    }
    if (target.entry_index >= store.index.showcase.blades.size()) return {};
    auto dressed = store.index.showcase.blades[target.entry_index];
    if (draft.weapon_idx >= 0 && static_cast<size_t>(draft.weapon_idx) < store.index.showcase.weapons.size()) {
        const auto &we = store.index.showcase.weapons[static_cast<size_t>(draft.weapon_idx)];
        if (store.weapon_unlock(we).unlocked) {
            if (we.rsc_r) { dressed.wpn_r_model = we.model_r; dressed.wpn_r_motion = we.motion_r; }
            if (we.rsc_l) { dressed.wpn_l_model = we.model_l; dressed.wpn_l_motion = we.motion_l; }
        }
    }
    return build_blade_request(dressed, draft.outfit_idx, stance);
}

bool FittingSession::input_quick_drawer(CodexStore &store, const Event &e, Rect box, Rect fit_btn,
                                        float s, bool &out_request_model_sync) {
    out_request_model_sync = false;
    if (e.cancel || e.action_y || hit_click(e, fit_btn) || hit_click(e, drawer_cell(box, s, 0))) {
        if (editing_name) {
            editing_name = false;
            return false;
        }
        if (pending >= 0) {
            pending = -1;
            notice.clear();
            return false;
        }
        return true;  // signal caller to close quick fitting drawer
    }
    if (editing_name) {
        letter = (letter + 42 + e.right - e.left + 6 * (e.down - e.up)) % 42;
        for (int i = 0; i < 42; ++i) {
            if (!(e.confirm && i == letter) && !hit_click(e, drawer_cell(box, s, 2 + i / 6, i % 6, 6))) continue;
            letter = i;
            if (i < 36) { if (edit_name.size() < 16) edit_name += kLetters[i]; }
            else if (i == 36) { if (!edit_name.empty()) edit_name.pop_back(); }
            else if (i == 37) edit_name.clear();
            else if (i < 41) { if (edit_name.size() < 16) edit_name += " -_"[i - 38]; }
            else {
                auto book = store.sidecar_prog.wardrobe_presets;
                book[static_cast<size_t>(slot)]["name"] = edit_name;
                if (save_book(store, book)) notice = tr("已更名", "Renamed");
                editing_name = false;
            }
            break;
        }
        return false;
    }
    if (e.up || e.down) {
        focus = (focus + 10 + e.down - e.up) % 10;
        pending = -1;
        notice.clear();
    }
    for (int i = 0; i < 10; ++i) {
        const Rect a = drawer_button(box, s, i);
        const bool step = (i == 0 || i == 1 || i == 4);
        const bool click = hit_click(e, a);
        if (!click && !(focus == i && (e.confirm || (step && (e.left || e.right))))) continue;
        if (focus != i) pending = -1;
        focus = i;
        const int dir = (click ? (e.mouse_x < a.x + a.w * 0.5f) : e.left) ? -1 : 1;
        out_request_model_sync = perform_action(store, i, dir);
        return false;
    }
    return false;
}

void FittingSession::draw_quick_drawer(const CodexStore &store, const Canvas &c, Rect box,
                                       float s, float alpha) const {
    const bool en = ui::hub_english();
    nxrt::gfx::SdfDrawParams bg{};
    bg.mode = nxrt::gfx::SdfMode::ChamferBox;
    bg.x = box.x; bg.y = box.y; bg.w = box.w; bg.h = box.h;
    bg.bevel_px = 8.f * s; bg.border_px = s; bg.alpha = alpha;
    bg.fill_rgba0 = 0x102535F8u; bg.fill_rgba1 = 0x07121BF8u; bg.border_rgba = 0x63CDE899u;
    c.emit_sdf(bg);

    auto line = [&](int n, const std::string &text, uint32_t col) {
        const auto a = drawer_cell(box, s, n);
        ui::sdf::label(c, a.x + 4.f * s, a.y + (a.h - 14.f * s) / 2.f, 12.f, col, text, a.w - 8.f * s);
    };
    line(0, std::string(tr("试衣间   /   已记录 ", "FITTING ROOM   /   Logged ")) +
            std::to_string(store.sidecar_prog.wardrobe_unlocks.size()) + tr(" 套", " looks"), kGold);
    ui::sdf::label(c, box.x + box.w - 22.f * s, box.y + box.h / 20.f - 8.f * s, 14.f, kCyan, "×", 20.f * s);

    if (editing_name) {
        line(1, edit_name + "_", kWhite);
        const char *symbols[] = {"‹", "CLR", "␣", "-", "_", "OK"};
        for (int i = 0; i < 42; ++i) {
            ui::sdf::mini_pill(c, drawer_cell(box, s, 2 + i / 6, i % 6, 6),
                               i < 36 ? std::string(1, kLetters[i]) : symbols[i - 36], i == letter, alpha);
        }
        line(9, tr("最多 16 字符 · 返回取消", "16 characters · Back cancels"), kDim);
        return;
    }

    const auto &cur_slot = store.sidecar_prog.wardrobe_presets[static_cast<size_t>(slot)];
    const auto &lks = looks(store);
    const std::string outfit_name = (fit_key.empty() || lks.empty())
        ? tr("仅供鉴赏", "Gallery only")
        : (draft.fit_game ? tr("跟随游戏 · 基础模型", "Game · base preview")
                          : lks[std::clamp(draft.outfit_idx, 0, static_cast<int>(lks.size()) - 1)].name.get(en));
    const bool wcap = weapon_capable(store);
    const std::string weapon_name = !wcap
        ? tr("无武器选项", "No weapon options")
        : (draft.weapon_idx < 0 ? tr("原武器", "Original weapon")
                                : store.index.showcase.weapons[static_cast<size_t>(draft.weapon_idx)].name.get(en));
    std::string title = std::to_string(slot + 1) + "/8   ";
    if (cur_slot.empty()) title += tr("空槽位", "Empty");
    else if (cur_slot.contains("name") && !cur_slot.at("name").empty()) title += cur_slot.at("name");
    else title += tr("全队方案", "Team preset");

    const std::string buttons[10] = {
        "‹  " + outfit_name + "  ›",
        "‹  " + weapon_name + "  ›",
        tr("应用到 F1", "Apply to F1"),
        tr("重读 F1", "Reload F1"),
        "‹  " + title + "  ›",
        tr("试穿方案", "Preview"),
        tr("全队应用", "Apply team"),
        cur_slot.empty() ? tr("保存 F1", "Save F1") : tr("覆盖快照", "Overwrite"),
        tr("更名", "Rename"),
        tr("删除", "Delete"),
    };
    for (int i = 0; i < 10; ++i) {
        const bool enabled = !(i == 0 && fit_key.empty()) && !(i == 1 && !wcap) &&
                             !(cur_slot.empty() && i >= 5 && i != 7);
        ui::sdf::mini_pill(c, drawer_button(box, s, i),
                           pending == i ? tr("确认？", "Confirm?") : buttons[i],
                           focus == i, alpha, enabled);
    }
    if (cur_slot.empty()) {
        line(5, tr("保存 F1 当前全队配置与开关", "Save current F1 team and switches"), kDim);
    } else {
        auto on = [&](const char *key) { return cur_slot.contains(key) && cur_slot.at(key) == "true"; };
        line(5, std::string(on(fitting::clothes_on) ? tr("衣柜开", "Outfits on") : tr("衣柜关", "Outfits off")) +
                "    ·    " +
                (on(fitting::weapon_on) ? tr("武器幻化开", "Weapons on") : tr("武器幻化关", "Weapons off")), kCyan);
    }
    line(8, notice.empty() ? tr("试穿不写入 · 先应用再保存", "Preview only · apply before saving") : notice, kGold);
    line(9, tr("↑↓ 选择   ←→ 切换   A 确认   B 返回", "↑↓ Select   ←→ Cycle   A OK   B Back"), kDim);
}

// ============================================================================
// Peer Standalone Fitting Room Quick Hub Module ("wardrobe", order 30)
// ============================================================================
namespace {

struct RosterItem {
    bool is_driver = false;
    size_t index = 0;
    uint32_t id = 0;
    bool unlocked = false;
    bool prioritized = false;  // joined driver or owned blade
};

struct WardrobeLayout {
    std::array<Rect, 3> filter_tabs{};  // All / Drivers / Blades
    Rect free_view_btn{};
    Rect list_panel{};
    Rect detail_panel{};
    Rect view_rect{};
    Rect dock_panel{};
    // Dock Row 1: outfit selector, weapon selector, 3 stance pills
    Rect outfit_btn{};
    Rect weapon_btn{};
    std::array<Rect, 3> stance_btn{};
    // Dock Row 2: Apply char, Reload F1 | Slot selector, Preview, Apply Team, Save F1, Rename, Delete
    Rect apply_char_btn{};
    Rect reload_f1_btn{};
    Rect slot_btn{};
    Rect preview_slot_btn{};
    Rect apply_team_btn{};
    Rect save_f1_btn{};
    Rect rename_btn{};
    Rect delete_btn{};
    // Dock Row 3: status line
    Rect status_line{};
    // Locked state button
    Rect locked_free_btn{};
    // Rename modal box (centered over dock/viewport)
    Rect rename_box{};

    float row_pitch = 52.f;
    int visible_rows = 8;
    float s_cached = 1.f;

    WardrobeLayout(Rect r, float s) : s_cached(s) {
        const float top_h = 34.f * s;
        const float lw = r.w * 0.31f;
        const float fw = (lw - 10.f * s) / 3.f;
        for (int i = 0; i < 3; ++i) {
            filter_tabs[static_cast<size_t>(i)] = {r.x + i * (fw + 5.f * s), r.y, fw, top_h};
        }
        free_view_btn = {r.x + r.w - 158.f * s, r.y, 158.f * s, top_h};

        const float body_y = r.y + top_h + 10.f * s;
        const float body_h = r.h - top_h - 10.f * s;
        list_panel = {r.x, body_y, lw, body_h};
        row_pitch = 52.f * s;
        visible_rows = std::max(1, static_cast<int>((list_panel.h - 8.f * s) / row_pitch));

        const float dx = r.x + lw + 14.f * s;
        const float dw = r.w - lw - 14.f * s;
        detail_panel = {dx, body_y, dw, body_h};

        const float dock_h = 104.f * s;
        view_rect = {dx + 6.f * s, body_y + 6.f * s, dw - 12.f * s, std::max(180.f * s, body_h - dock_h - 16.f * s)};
        dock_panel = {dx + 6.f * s, view_rect.y + view_rect.h + 6.f * s, dw - 12.f * s, dock_h};

        const float pad = 8.f * s;
        const float iw = dock_panel.w - 2.f * pad;
        const float r1y = dock_panel.y + 7.f * s;
        const float rh = 26.f * s;
        const float stance_w = 68.f * s;
        const float stance_total = stance_w * 3.f + 8.f * s;
        const float sel_w = (iw - stance_total - 16.f * s) * 0.5f;
        outfit_btn = {dock_panel.x + pad, r1y, sel_w, rh};
        weapon_btn = {outfit_btn.x + outfit_btn.w + 6.f * s, r1y, sel_w, rh};
        const float sx0 = weapon_btn.x + weapon_btn.w + 10.f * s;
        for (int i = 0; i < 3; ++i) {
            stance_btn[static_cast<size_t>(i)] = {sx0 + i * (stance_w + 4.f * s), r1y, stance_w, rh};
        }

        const float r2y = r1y + rh + 6.f * s;
        const auto row2 = ui::studio_logic::compute_wardrobe_dock_row2(dock_panel.x + pad, iw, s);
        auto span_rect = [&](size_t idx) { return Rect{row2[idx].x, r2y, row2[idx].w, rh}; };
        apply_char_btn   = span_rect(0);
        reload_f1_btn    = span_rect(1);
        slot_btn         = span_rect(2);
        preview_slot_btn = span_rect(3);
        apply_team_btn   = span_rect(4);
        save_f1_btn      = span_rect(5);
        rename_btn       = span_rect(6);
        delete_btn       = span_rect(7);

        status_line = {dock_panel.x + pad, r2y + rh + 5.f * s, iw, 22.f * s};

        const float lbw = std::min(256.f * s, detail_panel.w - 48.f * s);
        locked_free_btn = {detail_panel.x + (detail_panel.w - lbw) * 0.5f,
                           detail_panel.y + detail_panel.h * 0.5f + 56.f * s, lbw, 38.f * s};

        const float rbw = std::min(340.f * s, view_rect.w * 0.62f);
        const float rbh = 290.f * s;
        rename_box = {view_rect.x + (view_rect.w - rbw) * 0.5f,
                      view_rect.y + (view_rect.h - rbh) * 0.5f, rbw, rbh};
    }

    Rect list_row(int j) const {
        return {list_panel.x + 4.f * s_cached, list_panel.y + 4.f * s_cached + row_pitch * j,
                list_panel.w - 14.f * s_cached, row_pitch * 0.90f};
    }
};

struct StandaloneWardrobePanel {
    std::mutex mu;
    bool active = false;
    int filter_tab = 0;  // 0 = All, 1 = Drivers, 2 = Blades
    int selected = 0;
    std::vector<RosterItem> roster;
    uint64_t seen_data_rev = ~0ull;
    uint64_t seen_state_rev = ~0ull;
    FittingSession session{};

    void rebuild_roster() {
        auto &store = shared_codex_store();
        if (!store.loaded) {
            roster.clear();
            selected = 0;
            return;
        }
        bool keep_driver = false;
        uint32_t keep_id = 0;
        if (!roster.empty() && selected >= 0 && selected < static_cast<int>(roster.size())) {
            keep_driver = roster[static_cast<size_t>(selected)].is_driver;
            keep_id = roster[static_cast<size_t>(selected)].id;
        }

        roster.clear();
        auto push_drivers = [&]() {
            for (size_t i = 0; i < store.index.showcase.drivers.size(); ++i) {
                const auto &d = store.index.showcase.drivers[i];
                const bool unl = store.driver_unlock(d).unlocked;
                const bool joined = store.live_prog.driver_joined(d.id);
                roster.push_back({true, i, d.id, unl, joined});
            }
        };
        auto push_blades = [&]() {
            for (size_t i = 0; i < store.index.showcase.blades.size(); ++i) {
                const auto &b = store.index.showcase.blades[i];
                const bool unl = store.blade_unlock(b).unlocked;
                const bool owned = store.live_prog.owns_blade(b.id);
                roster.push_back({false, i, b.id, unl, owned});
            }
        };
        if (filter_tab == 0 || filter_tab == 1) push_drivers();
        if (filter_tab == 0 || filter_tab == 2) push_blades();

        // Sort: joined/owned party members first -> unlocked -> locked (stable within each tier)
        std::stable_sort(roster.begin(), roster.end(), [](const RosterItem &a, const RosterItem &b) {
            const int ta = a.prioritized ? 0 : (a.unlocked ? 1 : 2);
            const int tb = b.prioritized ? 0 : (b.unlocked ? 1 : 2);
            return ta < tb;
        });

        int match = 0;
        if (keep_id != 0) {
            for (size_t i = 0; i < roster.size(); ++i) {
                if (roster[i].is_driver == keep_driver && roster[i].id == keep_id) {
                    match = static_cast<int>(i);
                    break;
                }
            }
        }
        selected = roster.empty() ? 0 : std::clamp(match, 0, static_cast<int>(roster.size()) - 1);
    }

    const RosterItem *current_item() const {
        if (roster.empty()) return nullptr;
        return &roster[static_cast<size_t>(std::clamp(selected, 0, static_cast<int>(roster.size()) - 1))];
    }

    ui::StudioVoiceMeta current_voice_meta() const {
        ui::StudioVoiceMeta meta{};
        auto &store = shared_codex_store();
        const auto *it = current_item();
        if (!store.loaded || !it || !it->unlocked) return meta;
        const bool en = ui::hub_english();
        if (it->is_driver) {
            const auto &d = store.index.showcase.drivers[it->index];
            if (d.voice_id == 0) return meta;
            meta.valid = true;
            meta.speaker_id = d.voice_id;
            meta.speaker_name = d.name.get(en);
            meta.speaker_color = d.torna ? kCyan : kGold;
        } else {
            const auto &b = store.index.showcase.blades[it->index];
            if (b.voice_id == 0) return meta;
            meta.valid = true;
            meta.speaker_id = b.voice_id;
            meta.menu_voices = b.menu_voices;
            meta.speaker_name = b.name.get(en);
            meta.speaker_color = element_color(b.element);
        }
        return meta;
    }

    ui::StudioViewportViewConfig view_config() const {
        ui::StudioViewportViewConfig cfg{};
        cfg.is_character = true;
        cfg.allow_quick_fit = false;  // Already inside Standalone Fitting Room!
        cfg.can_cycle_stance = true;
        auto &store = shared_codex_store();
        const auto *it = current_item();
        if (!store.loaded || !it) return cfg;
        const bool en = ui::hub_english();
        const char *stance_lbl = (session.stance == studio::WeaponStance::Drawn) ? tr("拔刀持握", "Drawn")
                               : (session.stance == studio::WeaponStance::Sheathed) ? tr("收刀背负", "Sheathed")
                                                                                    : tr("隐武", "Unarmed");
        if (it->is_driver) {
            const auto &d = store.index.showcase.drivers[it->index];
            const auto &lks = session.looks(store);
            const std::string ov_nm = session.draft.fit_game || lks.empty()
                ? tr("游戏默认", "Game Default")
                : lks[std::clamp(session.draft.outfit_idx, 0, static_cast<int>(lks.size()) - 1)].name.get(en);
            cfg.header_top = std::string(tr("试衣间 · 御刃者 · ", "Fitting Room · Driver · ")) + ov_nm + " · " + stance_lbl;
            cfg.header_title = d.name.get(en);
            cfg.screenshot_tag = d.name.get(true);
        } else {
            const auto &b = store.index.showcase.blades[it->index];
            const auto &lks = session.looks(store);
            const std::string ov_nm = session.draft.fit_game || lks.empty()
                ? tr("游戏默认", "Game Default")
                : lks[std::clamp(session.draft.outfit_idx, 0, static_cast<int>(lks.size()) - 1)].name.get(en);
            cfg.header_top = std::string(tr("试衣间 · 异刃 · ", "Fitting Room · Blade · ")) + ov_nm + " · " + stance_lbl;
            cfg.header_title = b.name.get(en);
            cfg.screenshot_tag = b.name.get(true);
        }
        return cfg;
    }

    void select_current_for_fitting(bool reset_session) {
        auto &store = shared_codex_store();
        auto &vp = ui::shared_studio_viewport();
        vp.sync_voice(current_voice_meta(), active);
        const auto *it = current_item();
        if (!active || !store.loaded || !it || !it->unlocked) {
            vp.set_pure_view(false);
            studio::set_active(false);
            return;
        }
        if (reset_session) {
            session.begin_for(store, {it->is_driver, it->index, true}, 0, studio::WeaponStance::Drawn);
        }
        const auto req = session.build_request(store);
        if (req.model_path.empty()) {
            studio::set_active(false);
            return;
        }
        studio::set_active(true);
        studio::request_model(req);
    }

    void sync_model_only() {
        auto &store = shared_codex_store();
        const auto *it = current_item();
        if (!active || !store.loaded || !it || !it->unlocked) {
            studio::set_active(false);
            return;
        }
        const auto req = session.build_request(store);
        if (req.model_path.empty()) {
            studio::set_active(false);
            return;
        }
        studio::set_active(true);
        studio::request_model(req);
    }

    void opened(bool value) {
        std::lock_guard guard(mu);
        auto &store = shared_codex_store();
        auto &vp = ui::shared_studio_viewport();
        active = value;
        if (!value) {
            // Unconditionally cancel unapplied preview draft & release single StudioViewport owner!
            session.cancel_preview();
            vp.release(ui::studio_logic::ViewportOwner::FittingRoom);
            return;
        }
        // Claim single StudioViewport owner with .mot animation bar COLLAPSED by default!
        vp.acquire(ui::studio_logic::ViewportOwner::FittingRoom, /*default_anim_bar_expanded=*/false);
        store.ensure_loading();
        store.poll_and_refresh(true);
        seen_data_rev = store.data_rev;
        seen_state_rev = store.state_rev;
        rebuild_roster();
        select_current_for_fitting(true);
    }

    void tick(float dt_sec) {
        std::lock_guard guard(mu);
        auto &store = shared_codex_store();
        auto &vp = ui::shared_studio_viewport();
        if (!active) return;

        store.poll_and_refresh(false);
        const bool data_changed = (seen_data_rev != store.data_rev);
        const bool state_changed = (seen_state_rev != store.state_rev);
        if (data_changed || state_changed) {
            seen_data_rev = store.data_rev;
            seen_state_rev = store.state_rev;
            rebuild_roster();
            select_current_for_fitting(data_changed);
        }

        vp.tick(ui::studio_logic::ViewportOwner::FittingRoom, dt_sec, current_voice_meta());

        // Preload / bake visible portraits through the single shared Portrait Atlas
        if (store.loaded && !roster.empty()) {
            const int n = static_cast<int>(roster.size());
            const int base = std::clamp(selected - 4, 0, std::max(0, n - 10));
            for (int j = 0; j < 10 && base + j < n; ++j) {
                const auto &ri = roster[static_cast<size_t>(base + j)];
                if (!ri.unlocked) continue;
                if (ri.is_driver) {
                    const auto &d = store.index.showcase.drivers[ri.index];
                    if (d.outfits.empty()) continue;
                    const std::string key = studio::make_key(d.outfits[0].model);
                    studio::preload_portrait(key);
                    if (!studio::portrait_texture(key)) {
                        auto req = build_driver_request(d, 0, studio::WeaponStance::Unarmed);
                        req.key = key;
                        studio::queue_portrait_bake(req);
                    }
                } else {
                    const auto &b = store.index.showcase.blades[ri.index];
                    if (b.outfits.empty()) continue;
                    const std::string key = studio::make_key(b.outfits[0].model);
                    studio::preload_portrait(key);
                    if (!studio::portrait_texture(key)) {
                        auto req = build_blade_request(b, 0, studio::WeaponStance::Unarmed);
                        req.key = key;
                        studio::queue_portrait_bake(req);
                    }
                }
            }
        }
    }

    bool input(const Event &e, Rect r, float s) {
        std::lock_guard guard(mu);
        if (!active) return false;
        auto &store = shared_codex_store();
        auto &vp = ui::shared_studio_viewport();
        WardrobeLayout w(r, s);

        // Handle inline preset rename modal first
        if (session.editing_name) {
            if (e.cancel) {
                session.editing_name = false;
                return true;
            }
            session.letter = (session.letter + 42 + e.right - e.left + 6 * (e.down - e.up)) % 42;
            for (int i = 0; i < 42; ++i) {
                if (!(e.confirm && i == session.letter) &&
                    !hit_click(e, drawer_cell(w.rename_box, s, 2 + i / 6, i % 6, 6))) continue;
                session.letter = i;
                if (i < 36) { if (session.edit_name.size() < 16) session.edit_name += FittingSession::kLetters[i]; }
                else if (i == 36) { if (!session.edit_name.empty()) session.edit_name.pop_back(); }
                else if (i == 37) session.edit_name.clear();
                else if (i < 41) { if (session.edit_name.size() < 16) session.edit_name += " -_"[i - 38]; }
                else {
                    auto book = store.sidecar_prog.wardrobe_presets;
                    book[static_cast<size_t>(session.slot)]["name"] = session.edit_name;
                    if (session.save_book(store, book)) session.notice = tr("已更名", "Renamed");
                    session.editing_name = false;
                }
                break;
            }
            return false;
        }

        const auto *cur = current_item();
        const bool studio_visible = store.loaded && cur && cur->unlocked;
        const Rect active_vr = vp.pure_view()
            ? Rect{r.x + 2.f * s, r.y + 2.f * s, r.w - 4.f * s, r.h - 4.f * s}
            : w.view_rect;

        const auto vres = vp.handle_input(ui::studio_logic::ViewportOwner::FittingRoom, e, active_vr, s,
                                          studio_visible, view_config());
        if (vres.cycle_stance_dir != 0) {
            session.cycle_stance(vres.cycle_stance_dir);
            sync_model_only();
        }
        if (vres.handled_cancel) return true;
        if (vres.consumed) return false;

        if (e.cancel && session.pending >= 0) {
            session.pending = -1;
            session.notice.clear();
            return true;
        }

        // Top filter tabs & Free View toggle
        if (hit_click(e, w.free_view_btn)) {
            store.set_free_view(!store.free_view);
            seen_state_rev = store.state_rev;
            rebuild_roster();
            select_current_for_fitting(true);
            return false;
        }
        for (int ti = 0; ti < 3; ++ti) {
            if (hit_click(e, w.filter_tabs[static_cast<size_t>(ti)]) ||
                (e.action_l && ti == ((filter_tab + 1) % 3))) {
                if (filter_tab != ti) {
                    filter_tab = ti;
                    rebuild_roster();
                    select_current_for_fitting(true);
                }
                return false;
            }
        }

        if (!store.loaded || roster.empty()) return false;

        // Left character roster navigation (mouse + wheel + keyboard/gamepad Up/Down)
        const int n = static_cast<int>(roster.size());
        const bool in_list = e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, w.list_panel);
        const int wheel_step = (in_list && std::fabs(e.mouse_wheel_y) > 0.001f)
            ? (e.mouse_wheel_y < 0.f ? 2 : -2) : 0;
        int next_sel = std::clamp(selected + int(e.down) - int(e.up) + wheel_step, 0, n - 1);
        const int base = std::clamp(selected - w.visible_rows / 2, 0, std::max(0, n - w.visible_rows));
        for (int j = 0; j < w.visible_rows && base + j < n; ++j) {
            if (hit_click(e, w.list_row(j))) next_sel = base + j;
        }
        if (next_sel != selected) {
            selected = next_sel;
            select_current_for_fitting(true);
            return false;
        }

        // Locked entry -> allow unlocking Free View directly
        if (!cur->unlocked) {
            if (hit_click(e, w.locked_free_btn) || e.confirm) {
                store.set_free_view(true);
                seen_state_rev = store.state_rev;
                rebuild_roster();
                select_current_for_fitting(true);
            }
            return false;
        }

        // Quick Left/Right steps outfit when not in Pure View
        if (e.left || e.right) {
            if (session.perform_action(store, 0, e.right ? 1 : -1)) sync_model_only();
            return false;
        }
        if (e.action_x) {
            if (session.perform_action(store, 1, 1)) sync_model_only();
            return false;
        }
        if (e.action_y) {
            if (session.perform_action(store, 2, 1)) sync_model_only();
            return false;
        }

        // Fitting Dock clicks
        auto click_step = [&](Rect btn, int act_id) -> bool {
            if (!hit_click(e, btn)) return false;
            const int dir = (e.mouse_x < btn.x + btn.w * 0.5f) ? -1 : 1;
            if (session.perform_action(store, act_id, dir)) sync_model_only();
            return true;
        };
        if (click_step(w.outfit_btn, 0)) return false;
        if (click_step(w.weapon_btn, 1)) return false;
        if (click_step(w.slot_btn, 4))   return false;

        for (int si = 0; si < 3; ++si) {
            if (hit_click(e, w.stance_btn[static_cast<size_t>(si)])) {
                session.stance = static_cast<studio::WeaponStance>(si);
                sync_model_only();
                return false;
            }
        }
        if (hit_click(e, w.apply_char_btn))   { if (session.perform_action(store, 2, 1)) sync_model_only(); return false; }
        if (hit_click(e, w.reload_f1_btn))    { if (session.perform_action(store, 3, 1)) sync_model_only(); return false; }
        if (hit_click(e, w.preview_slot_btn)) { if (session.perform_action(store, 5, 1)) sync_model_only(); return false; }
        if (hit_click(e, w.apply_team_btn))   { if (session.perform_action(store, 6, 1)) sync_model_only(); return false; }
        if (hit_click(e, w.save_f1_btn))      { session.perform_action(store, 7, 1); return false; }
        if (hit_click(e, w.rename_btn))       { session.perform_action(store, 8, 1); return false; }
        if (hit_click(e, w.delete_btn))       { session.perform_action(store, 9, 1); return false; }

        return false;
    }

    void draw(const Canvas &c, Rect r, float alpha) const {
        if (!active) return;
        const auto s = c.scale;
        auto &store = shared_codex_store();
        auto &vp = ui::shared_studio_viewport();
        WardrobeLayout w(r, s);
        const bool en = ui::hub_english();

        const auto *cur = current_item();
        if (vp.pure_view() && store.loaded && cur && cur->unlocked) {
            const Rect full_vr{r.x + 2.f * s, r.y + 2.f * s, r.w - 4.f * s, r.h - 4.f * s};
            vp.draw(c, full_vr, s, alpha, view_config());
            return;
        }

        // Top filter bar + Free View pill
        ui::sdf::button(c, w.filter_tabs[0], tr("全部角色", "All"),    filter_tab == 0, alpha, 13.f);
        ui::sdf::button(c, w.filter_tabs[1], tr("御刃者",   "Drivers"), filter_tab == 1, alpha, 13.f);
        ui::sdf::button(c, w.filter_tabs[2], tr("异刃",     "Blades"),  filter_tab == 2, alpha, 13.f);
        draw_free_view_pill(c, w.free_view_btn, store.free_view, s, alpha);

        if (!store.loaded) {
            ui::sdf::box(c, {r.x, w.list_panel.y, r.w, w.list_panel.h}, false, alpha);
            ui::sdf::label(c, r.x + 32.f * s, w.list_panel.y + 56.f * s, 22.f, kGold,
                           store.failed ? tr("未能读取角色与外观名录", "Character wardrobe data unavailable")
                                        : tr("正在载入御刃者 / 异刃与武器外观名录…", "Loading Drivers, Blades & Weapon skins…"),
                           r.w - 64.f * s);
            return;
        }

        // Left character roster
        ui::sdf::flat_panel(c, w.list_panel, alpha);
        const int n = static_cast<int>(roster.size());
        const int base = std::clamp(selected - w.visible_rows / 2, 0, std::max(0, n - w.visible_rows));
        for (int j = 0; j < w.visible_rows && base + j < n; ++j) {
            const int idx = base + j;
            const auto &ri = roster[static_cast<size_t>(idx)];
            const Rect row = w.list_row(j);
            const bool is_sel = (idx == selected);
            ui::sdf::box(c, row, is_sel, alpha);

            const float psz = row.h - 8.f * s;
            const Rect pcell{row.x + 5.f * s, row.y + 4.f * s, psz, psz};
            const float tx = pcell.x + pcell.w + 9.f * s;
            const float tw = row.w - (tx - row.x) - 10.f * s;

            if (!ri.unlocked) {
                draw_locked_badge(c, pcell, s, alpha);
                ui::sdf::label(c, tx, row.y + 6.f * s, 14.f, kDim, "???", tw);
                ui::sdf::label(c, tx, row.y + 25.f * s, 11.f, kDim,
                               ri.is_driver ? tr("未加入御刃者", "Locked Driver")
                                            : tr("未结缘异刃", "Locked Blade"), tw);
                continue;
            }

            if (ri.is_driver) {
                const auto &d = store.index.showcase.drivers[ri.index];
                const std::string pkey = d.outfits.empty() ? std::string{} : studio::make_key(d.outfits[0].model);
                draw_portrait_badge(c, pcell, studio::portrait_texture(pkey), s, alpha, false);
                ui::sdf::label(c, tx, row.y + 5.f * s, 14.f, is_sel ? kGold : kWhite, d.name.get(en), tw);
                const std::string sub = std::string(ri.prioritized ? tr("在队 · ", "Joined · ") : "") +
                                        (d.torna ? tr("伊拉御刃者", "Torna Driver") : tr("本篇御刃者", "Driver")) +
                                        " · " + std::to_string(d.outfits.size()) + tr(" 套", " looks");
                ui::sdf::label(c, tx, row.y + 25.f * s, 11.f, ri.prioritized ? kCyan : kDim, sub, tw);
            } else {
                const auto &b = store.index.showcase.blades[ri.index];
                const std::string pkey = b.outfits.empty() ? std::string{} : studio::make_key(b.outfits[0].model);
                draw_portrait_badge(c, pcell, studio::portrait_texture(pkey), s, alpha,
                                    b.group == world::BladeGroup::Story);
                ui::sdf::label(c, tx, row.y + 5.f * s, 14.f, is_sel ? kGold : kWhite, b.name.get(en), tw);
                const std::string sub = std::string(ri.prioritized ? tr("持有 · ", "Owned · ") : "") +
                                        element_name(b.element, en) + " · " + role_name(b.role, en) +
                                        " · " + std::to_string(b.outfits.size()) + tr(" 套", " looks");
                ui::sdf::label(c, tx, row.y + 25.f * s, 11.f, ri.prioritized ? element_color(b.element) : kDim, sub, tw);
            }
        }
        ui::sdf::ScrollbarStyle sb{};
        sb.mode = nxrt::gfx::SdfMode::ChamferBox;
        sb.corner_px = 1.5f * s;
        sb.min_thumb_h = 24.f * s;
        sb.max_thumb_ratio = 1.f;
        sb.track_rgba = 0x26445866u;
        sb.thumb_rgba0 = 0x70DEEDBBu;
        sb.thumb_rgba1 = 0x70DEEDBBu;
        ui::sdf::scrollbar(c, {w.list_panel.x + w.list_panel.w - 6.f * s, w.list_panel.y + 6.f * s,
                               3.f * s, w.list_panel.h - 12.f * s},
                           w.visible_rows, n, base, alpha, sb);

        // Right detail panel
        ui::sdf::flat_panel(c, w.detail_panel, alpha);
        if (!cur) return;

        if (!cur->unlocked) {
            const float cx = w.detail_panel.x + w.detail_panel.w * 0.5f;
            const float cy = w.detail_panel.y + w.detail_panel.h * 0.5f;
            const float em = 72.f * s;
            draw_locked_badge(c, {cx - em * 0.5f, cy - 118.f * s, em, em}, s, alpha);
            const std::string hd = cur->is_driver ? tr("防剧透锁定 · 御刃者", "Spoiler Lock · Driver")
                                                  : tr("防剧透锁定 · 异刃", "Spoiler Lock · Blade");
            const float hw = ui::sdf::text_width(c, 22.f * s, hd);
            ui::sdf::label(c, cx - std::min(hw, w.detail_panel.w - 48.f * s) * 0.5f, cy - 32.f * s,
                           22.f, kGold, hd, w.detail_panel.w - 48.f * s);
            const codex::UnlockResult ur = cur->is_driver
                ? store.driver_unlock(store.index.showcase.drivers[cur->index])
                : store.blade_unlock(store.index.showcase.blades[cur->index]);
            const std::string rs = ur.reason(en).empty()
                ? std::string(tr("推进游戏进度后自动解锁试衣", "Progress in game to unlock fitting"))
                : ur.reason(en);
            const float rw = ui::sdf::text_width(c, 15.f * s, rs);
            ui::sdf::label(c, cx - std::min(rw, w.detail_panel.w - 56.f * s) * 0.5f, cy + 6.f * s,
                           15.f, kWhite, rs, w.detail_panel.w - 56.f * s);
            ui::sdf::pill(c, w.locked_free_btn, true, alpha, kGold);
            const std::string bl = tr("开启自由鉴赏（全解锁） ›", "Enable Free View (Unlock All) ›");
            const float bw = ui::sdf::text_width(c, 14.f * s, bl);
            ui::sdf::label(c, w.locked_free_btn.x + std::max(10.f * s, (w.locked_free_btn.w - bw) * 0.5f),
                           w.locked_free_btn.y + (w.locked_free_btn.h - 17.f * s) * 0.5f,
                           14.f, kGold, bl, w.locked_free_btn.w - 20.f * s);
            return;
        }

        // Top 3D Shared Studio Viewport
        vp.draw(c, w.view_rect, s, alpha, view_config());

        // Bottom Fitting Dock
        nxrt::gfx::SdfDrawParams dk{};
        dk.mode = nxrt::gfx::SdfMode::ChamferBox;
        dk.x = w.dock_panel.x; dk.y = w.dock_panel.y; dk.w = w.dock_panel.w; dk.h = w.dock_panel.h;
        dk.bevel_px = 7.f * s; dk.border_px = 1.f * s; dk.alpha = alpha;
        dk.fill_rgba0 = 0x0D2030ECu; dk.fill_rgba1 = 0x07121DF0u; dk.border_rgba = 0x4E89A677u;
        c.emit_sdf(dk);

        const auto &lks = session.looks(store);
        const std::string outfit_lbl = (session.fit_key.empty() || lks.empty())
            ? tr("服装：仅供鉴赏", "Outfit: Gallery only")
            : std::string(tr("服装：‹ ", "Outfit: ‹ ")) +
              (session.draft.fit_game ? tr("跟随游戏", "Game Default")
                                      : lks[std::clamp(session.draft.outfit_idx, 0, static_cast<int>(lks.size()) - 1)].name.get(en)) +
              " ›";
        const bool wcap = session.weapon_capable(store);
        const std::string weapon_lbl = !wcap
            ? tr("武器：无幻化槽", "Weapon: N/A")
            : std::string(tr("武器：‹ ", "Weapon: ‹ ")) +
              (session.draft.weapon_idx < 0 ? tr("原武器", "Original")
                                            : store.index.showcase.weapons[static_cast<size_t>(session.draft.weapon_idx)].name.get(en)) +
              " ›";

        ui::sdf::mini_pill(c, w.outfit_btn, outfit_lbl, session.draft.outfit_changed, alpha, !session.fit_key.empty());
        ui::sdf::mini_pill(c, w.weapon_btn, weapon_lbl, session.draft.weapon_changed, alpha, wcap);

        const char *st_lbl[3] = {tr("拔刀", "Drawn"), tr("收刀", "Sheathed"), tr("隐武", "Unarmed")};
        for (int si = 0; si < 3; ++si) {
            ui::sdf::mini_pill(c, w.stance_btn[static_cast<size_t>(si)], st_lbl[si],
                               static_cast<int>(session.stance) == si, alpha);
        }

        const auto &cur_slot = store.sidecar_prog.wardrobe_presets[static_cast<size_t>(session.slot)];
        std::string slot_lbl = "‹ " + std::to_string(session.slot + 1) + "/8 ";
        if (cur_slot.empty()) slot_lbl += tr("空槽", "Empty");
        else if (cur_slot.contains("name") && !cur_slot.at("name").empty()) slot_lbl += cur_slot.at("name");
        else slot_lbl += tr("全队方案", "Team");
        slot_lbl += " ›";

        ui::sdf::mini_pill(c, w.apply_char_btn,
                           session.pending == 2 ? tr("确认？", "OK?") : tr("应用 Y", "Apply Y"),
                           session.draft.dirty() || session.pending == 2, alpha,
                           !session.fit_key.empty() || wcap);
        ui::sdf::mini_pill(c, w.reload_f1_btn, tr("还原", "Reset"), false, alpha);
        ui::sdf::mini_pill(c, w.slot_btn, slot_lbl, !cur_slot.empty(), alpha);
        ui::sdf::mini_pill(c, w.preview_slot_btn, tr("试穿", "Try"), false, alpha, !cur_slot.empty());
        ui::sdf::mini_pill(c, w.apply_team_btn,
                           session.pending == 6 ? tr("确认？", "OK?") : tr("全队应用", "Team"),
                           session.pending == 6, alpha, !cur_slot.empty());
        ui::sdf::mini_pill(c, w.save_f1_btn,
                           session.pending == 7 ? tr("确认？", "OK?")
                                                : (cur_slot.empty() ? tr("保存 F1", "Save") : tr("覆盖快照", "Save")),
                           session.pending == 7, alpha);
        ui::sdf::mini_pill(c, w.rename_btn, tr("更名", "Name"), false, alpha, !cur_slot.empty());
        ui::sdf::mini_pill(c, w.delete_btn,
                           session.pending == 9 ? tr("确认？", "Del?") : tr("删除", "Del"),
                           session.pending == 9, alpha, !cur_slot.empty());

        std::string status_txt;
        uint32_t status_col = kDim;
        if (!session.notice.empty()) {
            status_txt = session.notice;
            status_col = kGold;
        } else if (session.draft.dirty()) {
            status_txt = tr("● 有未应用的试穿草稿 · 点击「应用此角色」写入 F1，切页自动取消预览",
                            "● Unapplied try-on draft · Click Apply to write to F1, switching tabs cancels preview");
            status_col = kMint;
        } else if (!cur_slot.empty()) {
            auto on = [&](const char *key) { return cur_slot.contains(key) && cur_slot.at(key) == "true"; };
            status_txt = std::string(tr("当前方案：", "Slot: ")) +
                         (on(fitting::clothes_on) ? tr("衣柜开", "Outfits On") : tr("衣柜关", "Outfits Off")) +
                         " · " +
                         (on(fitting::weapon_on) ? tr("武器幻化开", "Weapons On") : tr("武器幻化关", "Weapons Off")) +
                         tr("   |   [←→] 换装  [X] 换武器  [Y] 应用  [H] 纯享  [P] 无UI截图",
                            "   |   [←→] Outfit  [X] Weapon  [Y] Apply  [H] Pure  [P] Clean PNG");
            status_col = kCyan;
        } else {
            status_txt = tr("试穿完全隔离，绝不改写原版 .sav   |   [←→] 换装  [X] 换武器  [Y] 应用  [H] 纯享  [P] 无UI截图",
                            "Safe preview, never edits .sav   |   [←→] Outfit  [X] Weapon  [Y] Apply  [H] Pure  [P] Clean PNG");
        }
        ui::sdf::label(c, w.status_line.x, w.status_line.y + 2.f * s, 11.5f, status_col, status_txt, w.status_line.w);

        // Inline rename modal overlay
        if (session.editing_name) {
            const Rect &rb = w.rename_box;
            nxrt::gfx::SdfDrawParams bg{};
            bg.mode = nxrt::gfx::SdfMode::ChamferBox;
            bg.x = rb.x; bg.y = rb.y; bg.w = rb.w; bg.h = rb.h;
            bg.bevel_px = 8.f * s; bg.border_px = 1.2f * s; bg.alpha = alpha;
            bg.fill_rgba0 = 0x102535F8u; bg.fill_rgba1 = 0x07121BF8u; bg.border_rgba = 0xF5D27ACC;
            c.emit_sdf(bg);
            auto rline = [&](int row_i, const std::string &txt, uint32_t col) {
                const auto a = drawer_cell(rb, s, row_i);
                ui::sdf::label(c, a.x + 6.f * s, a.y + (a.h - 14.f * s) * 0.5f, 12.5f, col, txt, a.w - 12.f * s);
            };
            rline(0, std::string(tr("为方案 ", "Rename Slot ")) + std::to_string(session.slot + 1) + "/8", kGold);
            rline(1, session.edit_name + "_", kWhite);
            const char *symbols[] = {"‹", "CLR", "␣", "-", "_", "OK"};
            for (int i = 0; i < 42; ++i) {
                ui::sdf::mini_pill(c, drawer_cell(rb, s, 2 + i / 6, i % 6, 6),
                                   i < 36 ? std::string(1, FittingSession::kLetters[i]) : symbols[i - 36],
                                   i == session.letter, alpha);
            }
            rline(9, tr("最多 16 字符 · [B/Esc] 取消", "Max 16 chars · [B/Esc] Cancel"), kDim);
        }
    }
};

}  // namespace

void register_fitting_room_module() {
    auto p = std::make_shared<StandaloneWardrobePanel>();
    ui::HubModuleDesc d{};
    d.id = "wardrobe";
    d.title = "试衣间";
    d.subtitle = "御刃者 / 异刃幻化试穿、武器外观与全队 8 槽方案";
    d.footer_hint = "[↑↓] 角色  [←→] 服装  [X] 武器  [Y] 应用  [V] 语音  [H] 纯享  [P] 无UI截图  [R/RS] 复位";
    d.title_en = "Fitting Room";
    d.subtitle_en = "Driver / Blade outfits, weapon skins & 8-slot team presets";
    d.footer_en = "[↑↓] Character  [←→] Outfit  [X] Weapon  [Y] Apply  [V] Voice  [H] Pure  [P] Clean PNG  [R/RS] Reset";
    d.order = 30;
    d.on_open = [p] { p->opened(true); };
    d.on_close = [p] { p->opened(false); };
    d.on_tick = [p](float dt, bool) { p->tick(dt); };
    d.on_input = [p](const Event &e, Rect r, float s) { return p->input(e, r, s); };
    d.on_draw = [p](const Canvas &c, Rect r, float a) {
        std::lock_guard guard(p->mu);
        p->draw(c, r, a);
    };
    ui::register_hub_module(std::move(d));
}

}  // namespace xc2::guide
