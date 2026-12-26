// SPDX-License-Identifier: GPL-3.0-or-later
// Shared 3D Studio Viewport, Voice Studio drawer & floating subtitle bar, Quick Fitting drawer,
// and portrait/spoiler-lock badges for World Codex.
#include "ui/xc2_guide_internal.h"
#include "xc2_game_actions.h"
#include "xc2_nav_overlay.h"
#include "nxrt/config.h"
#include "nxrt/services.h"

#include <cmath>
#include <cstdio>

namespace xc2::guide::detail {

void WorldPanel::stop_voice_playback() {
    voice::player::stop();
    studio::set_voice_lip_sync(false, 0.f, studio::VoiceMood::None);
    voice_st.playing = false;
    voice_st.lip_envelope = 0.f;
    voice_st.elapsed_sec = 0.f;
}

bool WorldPanel::current_character_voice_meta(uint16_t &out_sp, std::array<std::string, 3> &out_menu,
                                              std::string &out_name, uint32_t &out_color) const {
    out_sp = 0;
    out_menu = {};
    out_name.clear();
    out_color = kCyan;
    if (!loaded) return false;
    const bool en = ui::hub_english();
    if (mode == 3 && !visible_drivers.empty()) {
        const auto &d = index.showcase.drivers[visible_drivers[std::clamp(driver_selected, 0, static_cast<int>(visible_drivers.size()) - 1)]];
        if (!driver_unlock(d).unlocked || d.voice_id == 0) return false;
        out_sp = d.voice_id;
        out_name = d.name.get(en);
        out_color = d.torna ? kCyan : kGold;
        return true;
    }
    if (mode == 4 && !visible_blades.empty()) {
        const auto &b = index.showcase.blades[visible_blades[std::clamp(blade_selected, 0, static_cast<int>(visible_blades.size()) - 1)]];
        if (!blade_unlock(b).unlocked || b.voice_id == 0) return false;
        out_sp = b.voice_id;
        out_menu = b.menu_voices;
        out_name = b.name.get(en);
        out_color = element_color(b.element);
        return true;
    }
    return false;
}

const voice::VoiceDatabase &WorldPanel::active_voice_db(bool en) const {
    if (en) {
        return (voice::ui_language() == voice::VoiceUILang::En)
                   ? voice::database()
                   : voice::database_for_lang("en");
    }
    return (voice::ui_language() == voice::VoiceUILang::Zh)
               ? voice::database()
               : voice::database_for_lang("zh_hans");
}

void WorldPanel::sync_voice_for_current() {
    uint16_t sp = 0;
    std::array<std::string, 3> mvs{};
    std::string nm;
    uint32_t col = kCyan;
    const bool en = ui::hub_english();
    const bool ok = active && current_character_voice_meta(sp, mvs, nm, col);
    if (!ok || sp == 0) {
        if (voice_st.playing || voice_cached_speaker != 0) stop_voice_playback();
        voice_drawer_open = false;
        voice_cached_speaker = 0;
        voice_cached_en = en;
        voice_cached_menu = {};
        cur_voices = {};
        voice_scroll = 0;
        return;
    }
    const bool speaker_changed = (sp != voice_cached_speaker || mvs != voice_cached_menu);
    const bool lang_changed = (en != voice_cached_en);
    if (speaker_changed || lang_changed) {
        if (speaker_changed && voice_st.playing && voice_st.speaker_id != sp) {
            stop_voice_playback();
        }
        voice_cached_speaker = sp;
        voice_cached_en = en;
        voice_cached_menu = mvs;
        if (speaker_changed) voice_scroll = 0;
        const auto &db = active_voice_db(en);
        cur_voices = voice::curate_speaker_voices(sp, db.cues(), mvs, [](const std::string &) { return true; });
        if (cur_voices.empty() && voice::player::has_any_pack()) {
            // Graceful audio-only fallback when no voice_subtitles/*.json pack is installed.
            cur_voices = voice::build_pack_only_voices(sp, mvs, en, [](const std::string &ev) {
                return voice::player::has_event(ev);
            });
        }
        if (cur_voices.empty()) {
            voice_drawer_open = false;
        }
        // Live-switch the active floating subtitle bar text & speaker name without interrupting audio!
        if (lang_changed && voice_st.playing && voice_st.speaker_id == sp) {
            std::string new_sub;
            if (const auto *cue = db.find_cue(voice_st.event_name.c_str(), 0)) {
                new_sub = !cue->text_full.empty() ? cue->text_full : cue->text_compact;
            } else {
                for (const auto &ln : cur_voices.all) {
                    if (ln.event_name == voice_st.event_name) {
                        new_sub = ln.text;
                        break;
                    }
                }
            }
            voice::player::update_display_text(nm, new_sub);
            voice_st = voice::player::status();
        }
    }
}

bool WorldPanel::voice_available_for_current() const {
    return (mode == 3 || mode == 4) && voice_cached_speaker != 0 && !cur_voices.empty() && selected_entry_unlocked();
}

void WorldPanel::play_voice_line(const voice::CuratedVoiceLine &line) {
    uint16_t sp = 0;
    std::array<std::string, 3> mvs{};
    std::string nm;
    uint32_t col = kCyan;
    if (!current_character_voice_meta(sp, mvs, nm, col)) return;

    voice::player::ensure_indexed();
    voice::player::PlayRequest req{};
    req.event_name    = line.event_name;
    req.speaker_id    = sp;
    req.speaker_name  = nm;
    req.speaker_color = col;
    req.subtitle      = line.text;
    req.duration_hint = line.duration_sec;
    req.mood          = line.mood;
    voice::player::play(req);
    voice_st = voice::player::status();
    studio::set_voice_lip_sync(voice_st.playing, voice_st.lip_envelope, to_studio_mood(voice_st.mood));

    // Optional combat/special pose sync toggle (only triggers if user enabled it & clip category exists).
    if (voice_pose_sync && line.pose_hint != voice::VoicePoseHint::None) {
        studio::AnimCategory target_cat = studio::AnimCategory::BattleIdle;
        switch (line.pose_hint) {
        case voice::VoicePoseHint::Special:    target_cat = studio::AnimCategory::Special; break;
        case voice::VoicePoseHint::Art:        target_cat = studio::AnimCategory::Art; break;
        case voice::VoicePoseHint::Hit:        target_cat = studio::AnimCategory::Hit; break;
        case voice::VoicePoseHint::BattleIdle:
        default:                               target_cat = studio::AnimCategory::BattleIdle; break;
        }
        const auto st_now = studio::status();
        if (st_now.has_model && (st_now.avail_cats & (1u << static_cast<uint8_t>(target_cat))) != 0) {
            studio::select_anim_category(target_cat);
            studio::set_anim_playing(true);
        }
    }
}

bool WorldPanel::weapon_capable() const {
    return mode == 4 && fit_blade().wpn_type &&
           fitting::slot_for(fit_blade().id) < fitting::wt::kBladeSlotCount;
}

std::string WorldPanel::row_key(wardrobe::Kind kind, uint32_t id) const {
    const int i = wardrobe::find_character(kind, id);
    if (i >= 0) return wardrobe::kCharacters[i].key;
    for (const auto &m : mod_looks) if (m.kind == kind && m.id == id) return m.key;
    return {};
}

void WorldPanel::add_mod_looks() {
    if (mods_added || !loaded || !wardrobe::published_looks(mod_looks)) return;
    mods_added = true;
    for (const auto &m : mod_looks) {
        const auto path = "/model/" + m.model + ".wimdo";
        if (!nxrt::services::mounted_romfs_file(path, nullptr) && !nav::archive_file_exists(path)) continue;
        auto append = [&](auto &rows) {
            for (auto &row : rows) if (row.id == m.id)
                row.outfits.push_back({m.model, {}, {m.zh, m.en}, false, false, m.value});
        };
        if (m.kind == wardrobe::Kind::Driver) append(index.showcase.drivers);
        else append(index.showcase.blades);
    }
}

fitting::Options WorldPanel::fit_options(bool natural) const {
    fitting::Options options;
    for (auto &ch : wardrobe::kCharacters) options[ch.key].insert("game");
    for (auto &m : mod_looks) options[m.key].insert("game");
    auto add = [&](wardrobe::Kind kind, const auto &row, bool unlocked) {
        const auto key = row_key(kind, row.id);
        if (key.empty() || !unlocked) return;
        for (const auto &o : row.outfits) {
            auto v = fitting::value(o);
            if (v.empty() || (o.is_default && wardrobe::find_character(kind, row.id) < 0)) continue;
            bool ok = kind == wardrobe::Kind::Driver
                ? codex::evaluate_driver_outfit_unlock(row.id, o.model, live_prog, !natural && free_view).unlocked
                : codex::evaluate_blade_outfit_unlock(row.id, o.model, live_prog, !natural && free_view).unlocked;
            if (ok) options[key].insert(v);
        }
    };
    for (auto &d : index.showcase.drivers)
        add(wardrobe::Kind::Driver, d, codex::evaluate_driver_unlock(d.id, d.torna, live_prog, !natural && free_view).unlocked);
    for (auto &b : index.showcase.blades)
        add(wardrobe::Kind::Blade, b, codex::evaluate_blade_unlock(b.id, b.group, live_prog, !natural && free_view).unlocked);
    return options;
}

int WorldPanel::find_weapon(fitting::wt::TransmogSlot slot) const {
    for (size_t i = 0; i < index.showcase.weapons.size(); ++i) {
        const auto &we = index.showcase.weapons[i];
        if (we.rsc_r == slot.r && we.rsc_l == slot.l && weapon_unlock(we).unlocked) return int(i);
    }
    return -1;
}

bool WorldPanel::valid_team(const codex::TeamLook &look) const {
    return fitting::validate(look, fit_options(), [&](uint32_t id, auto slot) {
        const auto &sc = index.showcase;
        if (!sc.weapon_users.contains(id)) return false;
        // A default assigned by F1's "lock unique" is safe even for an unseen Blade.
        auto def = sc.default_weapons.find(id);
        if (def != sc.default_weapons.end() && def->second == fitting::wt::pack_slot(slot)) return true;
        if (find_weapon(slot) < 0) return false;
        for (const auto &b : sc.blades)
            if (fitting::wt::canonical_blade_id(b.id) == id) return blade_unlock(b).unlocked;
        return free_view || live_prog.owns_blade(id);
    });
}

codex::TeamLook WorldPanel::capture_team() const {
    codex::TeamLook look;
    look["name"] = "";
    for (auto key : {fitting::clothes_on, fitting::weapon_on})
        look[key] = nxrt::config_get_bool("xc2", key, false) ? "true" : "false";
    look[fitting::weapons] = fitting::encode(fitting::decode(nxrt::config_get_str("xc2", fitting::weapons, "")));
    for (const auto &[key, _] : fit_options())
        look[key] = nxrt::config_get_str("xc2", key.c_str(), "game");
    return look;
}

bool WorldPanel::save_book(const codex::LookBook &book) {
    auto unlocks = sidecar_prog.wardrobe_unlocks;
    for (const auto &[key, values] : fit_options(true)) for (const auto &v : values) {
        const auto id = key + "=" + v;
        if (v != "game" && std::find(unlocks.begin(), unlocks.end(), id) == unlocks.end())
            unlocks.push_back(id);
    }
    if (!codex_tracker::save_wardrobe(book, unlocks)) {
        fit_notice = tr("进度文件写入失败", "Progress save failed");
        return false;
    }
    sidecar_prog.wardrobe_presets = book;
    sidecar_prog.wardrobe_unlocks = std::move(unlocks);
    return true;
}

void WorldPanel::preview_team(const codex::TeamLook &look, bool from_slot) {
    const auto v = !fit_key.empty() && look.at(fitting::clothes_on) == "true" ? look.at(fit_key) : "game";
    int i = fitting::find_pick(fit_looks(), v);
    bool available = i >= 0 && (mode == 3 ? driver_outfit_unlock(fit_driver(), i) : blade_outfit_unlock(fit_blade(), i)).unlocked;
    fit_game = !available || v == "game";
    (mode == 3 ? driver_outfit : blade_outfit) = available ? i : 0;
    fit_weapon = -1;
    outfit_changed = from_slot && available && !fit_key.empty();
    weapon_changed = from_slot && weapon_capable();
    if (weapon_capable() && look.at(fitting::weapon_on) == "true") {
        const auto slot = fitting::decode(look.at(fitting::weapons))[fitting::slot_for(fit_blade().id)];
        if (slot.r || slot.l) {
            fit_weapon = find_weapon(slot);
            if (fit_weapon < 0) { available = false; weapon_changed = false; }
            else blade_stance = studio::WeaponStance::Drawn;
        }
    }
    if (!available) fit_notice = tr("部分外观不可预览，显示基础造型", "Unavailable look · base preview");
    sync_studio_selection();
}

void WorldPanel::close_fit() {
    dragging = fit_open = editing_name = false;
    pending = -1;
    (mode == 3 ? driver_outfit : blade_outfit) = old_outfit;
    (mode == 3 ? driver_stance : blade_stance) = old_stance;
    sync_studio_selection();
}

void WorldPanel::open_fit() {
    add_mod_looks();
    voice_drawer_open = dragging = panning = false;
    stop_voice_playback();
    fit_open = true;
    fit_focus = 0;
    pending = -1;
    fit_notice.clear();
    old_outfit = fit_index();
    old_stance = mode == 3 ? driver_stance : blade_stance;
    fit_key = mode == 3 ? row_key(wardrobe::Kind::Driver, fit_driver().id)
                        : row_key(wardrobe::Kind::Blade, fit_blade().id);
    preview_team(capture_team());
    save_book(sidecar_prog.wardrobe_presets);
}

void WorldPanel::step_fit(int dir) {
    const auto &looks = fit_looks();
    const int n = int(looks.size()) + 1;
    int pos = fit_game ? 0 : fit_index() + 1;
    const auto options = fit_options();
    for (int k = 0; k < n; ++k) {
        pos = (pos + dir + n) % n;
        if (pos && (fit_key.empty() || !options.at(fit_key).contains(fitting::value(looks[pos - 1])))) continue;
        outfit_changed = !fit_key.empty();
        fit_game = pos == 0;
        (mode == 3 ? driver_outfit : blade_outfit) = std::max(0, pos - 1);
        break;
    }
}

void WorldPanel::step_weapon(int dir) {
    if (!weapon_capable()) return;
    int n = int(index.showcase.weapons.size()) + 1;
    for (int k = 0; k < n; ++k) {
        fit_weapon = (fit_weapon + 1 + dir + n) % n - 1;
        if (fit_weapon < 0) break;
        const auto &we = index.showcase.weapons[fit_weapon];
        if (we.wpn_type == fit_blade().wpn_type && weapon_unlock(we).unlocked) break;
    }
    blade_stance = studio::WeaponStance::Drawn;
    weapon_changed = true;
}

void WorldPanel::write_fit(bool team) {
    const auto &saved = sidecar_prog.wardrobe_presets[fit_slot];
    std::vector<std::pair<std::string, std::string>> changes;
    if (team) {
        if (!valid_team(saved)) {
            fit_notice = tr("方案有锁定或缺失项，未应用", "Locked or missing items · unchanged");
            return;
        }
        for (auto &kv : saved) if (kv.first != "name") changes.emplace_back(kv);
    } else {
        if (outfit_changed && !fit_key.empty()) {
            const std::string v = fit_game ? "game" : fitting::value(fit_looks()[fit_index()]);
            if (!fit_options().at(fit_key).contains(v)) return;
            changes.emplace_back(fit_key, v);
            if (!fit_game) changes.emplace_back(fitting::clothes_on, "true");
        }
        if (weapon_changed && weapon_capable()) {
            auto slots = fitting::decode(nxrt::config_get_str("xc2", fitting::weapons, ""));
            auto &slot = slots[fitting::slot_for(fit_blade().id)];
            slot = {};
            if (fit_weapon >= 0) {
                const auto &we = index.showcase.weapons[fit_weapon];
                if (!weapon_unlock(we).unlocked) return;
                slot = {we.rsc_r, we.rsc_l};
                changes.emplace_back(fitting::weapon_on, "true");
            }
            changes.emplace_back(fitting::weapons, fitting::encode(slots));
        }
    }
    if (changes.empty()) { fit_notice = tr("没有可应用的外观", "No applicable changes"); return; }
    std::string err;
    if (!actions::apply_appearance(changes, &err)) {
        fit_notice = tr("配置写入失败", "Could not write settings");
        return;
    }
    fit_notice = tr("已写入 F1 · 场景允许时刷新", "Saved to F1 · reload when safe");
    preview_team(capture_team());
}

Rect WorldPanel::fit_button(const WorldLayout &w, int id) const {
    if (id <= 1) return w.fit_cell(id + 1);
    if (id <= 3) return w.fit_cell(3, id - 2, 2);
    if (id == 4) return w.fit_cell(4);
    if (id <= 6) return w.fit_cell(6, id - 5, 2);
    return w.fit_cell(7, id - 7, 3);
}

void WorldPanel::fit_action(int id, int dir) {
    fit_notice.clear();
    if (pending != id) pending = -1;
    auto book = sidecar_prog.wardrobe_presets;
    auto &slot = book[fit_slot];
    if (id >= 5 && id != 7 && slot.empty()) {
        fit_notice = tr("空槽位 · 请先保存", "Empty slot · save first");
        return;
    }
    if ((id == 2 || id == 6 || id == 9 || (id == 7 && !slot.empty())) && pending != id) {
        pending = id;
        fit_notice = id == 2 ? tr("再次确认 · 自动开启所需总开关", "Confirm · enables needed F1 switches")
                              : tr("再次点击确认 · 返回取消", "Press again to confirm · Back cancels");
        return;
    }
    pending = -1;
    if (id == 0 || id == 1) {
        if (id == 0) step_fit(dir); else step_weapon(dir);
        sync_studio_selection();
    } else if (id == 2 || id == 6) write_fit(id == 6);
    else if (id == 3) preview_team(capture_team());
    else if (id == 4) fit_slot = (fit_slot + dir + int(book.size())) % int(book.size());
    else if (id == 5) {
        if (valid_team(slot)) {
            fit_notice = tr("仅预览此角色 · 未应用", "Character preview only");
            preview_team(slot, true);
        } else fit_notice = tr("方案有锁定或缺失项", "Locked or missing items");
    } else if (id == 8) {
        edit_name.clear();
        editing_name = true;
        letter = 0;
    } else {
        if (id == 7) {
            auto now = capture_team();
            if (!mods_added || !valid_team(now)) {
                fit_notice = tr("F1 有锁定或不可用项，未保存", "Locked or missing F1 items · not saved");
                return;
            }
            if (slot.contains("name")) now["name"] = slot.at("name");
            slot = std::move(now);
        } else slot.clear();
        if (save_book(book)) fit_notice = id == 7 ? tr("已保存全队 F1 配置", "F1 team saved") : tr("方案已删除", "Deleted");
    }
}

bool WorldPanel::fit_input(const Event &e, const WorldLayout &w) {
    auto hit = [&](Rect a) {
        return e.mouse_click && e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, a);
    };
    if (e.cancel || e.action_y || hit(w.fitting_btn) || hit(w.fit_cell(0))) {
        if (editing_name) editing_name = false;
        else if (pending >= 0) { pending = -1; fit_notice.clear(); }
        else close_fit();
        return true;
    }
    if (editing_name) {
        letter = (letter + 42 + e.right - e.left + 6 * (e.down - e.up)) % 42;
        for (int i = 0; i < 42; ++i) {
            if (!(e.confirm && i == letter) && !hit(w.fit_cell(2 + i / 6, i % 6, 6))) continue;
            letter = i;
            if (i < 36) { if (edit_name.size() < 16) edit_name += letters[i]; }
            else if (i == 36) { if (!edit_name.empty()) edit_name.pop_back(); }
            else if (i == 37) edit_name.clear();
            else if (i < 41) { if (edit_name.size() < 16) edit_name += " -_"[i - 38]; }
            else {
                auto book = sidecar_prog.wardrobe_presets;
                book[fit_slot]["name"] = edit_name;
                if (save_book(book)) fit_notice = tr("已更名", "Renamed");
                editing_name = false;
            }
            break;
        }
        return false;
    }
    if (e.up || e.down) {
        fit_focus = (fit_focus + 10 + e.down - e.up) % 10;
        pending = -1;
        fit_notice.clear();
    }
    for (int i = 0; i < 10; ++i) {
        Rect a = fit_button(w, i);
        const bool step = i == 0 || i == 1 || i == 4;
        const bool click = hit(a);
        if (!click && !(fit_focus == i && (e.confirm || (step && (e.left || e.right))))) continue;
        if (fit_focus != i) pending = -1;
        fit_focus = i;
        fit_action(i, (click ? e.mouse_x < a.x + a.w * .5f : e.left) ? -1 : 1);
        return false;
    }
    // Keep orbit/zoom available outside the drawer without changing the selected character.
    const bool outside = e.mouse_in_safe && e.mouse_x < w.fitting_box.x;
    if (outside && e.mouse_click) { dragging = true; drag_x = e.mouse_x; drag_y = e.mouse_y; }
    if (!e.mouse_down) dragging = false;
    if (e.stick_rx || e.stick_ry) studio::orbit(-e.stick_rx * e.dt_sec * 2.f, e.stick_ry * e.dt_sec * 2.f);
    if (e.zoom_in != e.zoom_out) studio::zoom((e.zoom_in ? 1.f : -1.f) * e.dt_sec * 5.f);
    if (outside && e.mouse_wheel_y) studio::zoom(e.mouse_wheel_y > 0 ? 1.f : -1.f);
    if (dragging) {
        studio::orbit((e.mouse_x - drag_x) * -.0085f, (e.mouse_y - drag_y) * .01f);
        drag_x = e.mouse_x; drag_y = e.mouse_y;
    }
    return false;
}

bool WorldPanel::input_studio_viewport(const Event &e, Rect r, WorldLayout &w, const Layout &l,
                                       float s, bool studio_visible) {
    auto in_rect = [&](Rect a) {
        return e.mouse_in_safe && ui::sdf::rect_contains(e.mouse_x, e.mouse_y, a);
    };
    auto clicked = [&](Rect a) { return e.mouse_click && in_rect(a); };

    const Rect active_view = pure_view
                                 ? Rect{r.x + 2 * s, r.y + 2 * s, r.w - 4 * s, r.h - 4 * s}
                                 : ((mode >= 3) ? w.showcase_view(l, s) : w.view);
    w.layout_view_controls(active_view, s);
    const bool has_facial_now = studio::status().has_facial;
    w.layout_voice_overlay(active_view, s, has_facial_now, voice_st.playing, cur_voices.subtitle_pack_missing);
    const bool voice_avail = voice_available_for_current();

    if (!studio_visible) {
        dragging = false;
        panning = false;
        return false;
    }

    if (active_view.h > 10.f) {
        studio::set_viewport_aspect(active_view.w / active_view.h);
    }
    if (!pure_view && (mode == 3 || mode == 4) && (e.action_y || clicked(w.fitting_btn))) {
        open_fit();
        return true;
    }
    if (e.toggle_pure_view || clicked(w.btn_pure)) {
        pure_view = !pure_view;
        if (pure_view) voice_drawer_open = false;
        dragging = false;
        panning = false;
        return true;
    }
    if (voice_avail && (e.toggle_voice_drawer || ((mode == 3 || mode == 4) && !pure_view && e.action_x) ||
                        clicked(w.btn_voice))) {
        voice_drawer_open = !voice_drawer_open;
        if (voice_drawer_open) {
            voice::player::ensure_indexed();
            voice_st = voice::player::status();
        }
        dragging = false;
        panning = false;
        return true;
    }
    if (voice_st.playing && clicked(w.voice_sub_stop)) {
        stop_voice_playback();
        return true;
    }
    if (voice_drawer_open && voice_avail) {
        if (clicked(w.voice_close)) {
            voice_drawer_open = false;
            return true;
        }
        if (clicked(w.voice_stop)) {
            stop_voice_playback();
            return true;
        }
        if (clicked(w.voice_pose_sync)) {
            voice_pose_sync = !voice_pose_sync;
            return true;
        }
        auto switch_voice_lang = [&](voice::player::AudioLang target_lang) {
            voice::player::ensure_indexed();
            const auto prev_st = voice::player::status();
            voice::player::set_audio_lang(target_lang);
            voice_st = voice::player::status();
            // If currently speaking and lang actually switched, seamlessly replay the same line in the new voice!
            if (prev_st.playing && voice_st.audio_lang == target_lang && prev_st.audio_lang != target_lang) {
                for (const auto &ln : cur_voices.all) {
                    if (ln.event_name == prev_st.event_name) {
                        play_voice_line(ln);
                        break;
                    }
                }
            }
        };
        if (clicked(w.voice_lang_jp)) {
            switch_voice_lang(voice::player::AudioLang::Jp);
            return true;
        }
        if (clicked(w.voice_lang_en)) {
            switch_voice_lang(voice::player::AudioLang::En);
            return true;
        }
        if (clicked(w.voice_vol_down)) {
            voice::player::set_volume(voice::player::volume() - 0.15f);
            voice_st = voice::player::status();
            return true;
        }
        if (clicked(w.voice_vol_up)) {
            voice::player::set_volume(voice::player::volume() + 0.15f);
            voice_st = voice::player::status();
            return true;
        }
        for (int fi = 0; fi < 4; ++fi) {
            if (clicked(w.voice_tab[fi])) {
                voice_filter = static_cast<voice::VoiceFilter>(fi);
                voice_scroll = 0;
                return true;
            }
        }
        const auto &vlist = cur_voices.indices_for(voice_filter);
        const int vmax = std::max(0, static_cast<int>(vlist.size()) - w.voice_visible);
        voice_scroll = std::clamp(voice_scroll, 0, vmax);
        if (std::fabs(e.mouse_wheel_y) > 0.001f && in_rect(w.voice_drawer)) {
            const int step = (e.mouse_wheel_y < 0.f) ? 2 : -2;
            voice_scroll = std::clamp(voice_scroll + step, 0, vmax);
            return true;
        }
        if (e.mouse_click && in_rect(w.voice_list)) {
            for (int j = 0; j < w.voice_visible && voice_scroll + j < static_cast<int>(vlist.size()); ++j) {
                if (in_rect(w.voice_row(j))) {
                    play_voice_line(cur_voices.all[vlist[static_cast<size_t>(voice_scroll + j)]]);
                    return true;
                }
            }
            return true;
        }
        if (e.mouse_click && in_rect(w.voice_drawer)) {
            return true;
        }
    }
    if (clicked(w.btn_full))  { studio::set_camera_preset(studio::CameraPreset::Full); return true; }
    if (clicked(w.btn_head))  { studio::set_camera_preset(studio::CameraPreset::Head); return true; }
    if (clicked(w.btn_reset) || e.reset_view) { studio::reset_camera(); return true; }
    for (int mi = 0; mi < 3; ++mi) {
        if (clicked(w.btn_cam_mode[mi])) {
            studio::set_camera_mode(static_cast<studio::CameraMode>(mi));
            return true;
        }
    }
    if (clicked(w.btn_root_lock)) {
        studio::toggle_root_lock();
        return true;
    }
    if (clicked(w.btn_theme)) {
        studio::cycle_studio_theme(1);
        return true;
    }
    if (std::fabs(e.mouse_wheel_y) > 0.001f && in_rect(w.btn_theme)) {
        studio::cycle_studio_theme(e.mouse_wheel_y < 0.f ? 1 : -1);
        return true;
    }
    const bool has_facial = studio::status().has_facial;
    if (has_facial) {
        if (clicked(w.btn_expr)) {
            studio::cycle_expression_mode(1);
            return true;
        }
        if (e.mouse_pan_click && in_rect(w.btn_expr)) {
            studio::set_expression_mode(studio::ExpressionMode::Auto);
            return true;
        }
        if (std::fabs(e.mouse_wheel_y) > 0.001f && in_rect(w.btn_expr)) {
            studio::cycle_expression_mode(e.mouse_wheel_y < 0.f ? 1 : -1);
            return true;
        }
    }

    // .mot animation player bar clicks
    if (clicked(w.anim_play))   { studio::toggle_anim_playing(); return true; }
    if (clicked(w.anim_step_b)) { studio::step_anim(-1); return true; }
    if (clicked(w.anim_step_f)) { studio::step_anim(1); return true; }
    if (clicked(w.anim_prev))   { studio::cycle_clip(-1); return true; }
    if (clicked(w.anim_next))   { studio::cycle_clip(1); return true; }
    for (int c = 0; c < 5; ++c) {
        if (clicked(w.anim_cat[c])) {
            studio::select_anim_category(static_cast<studio::AnimCategory>(c));
            return true;
        }
    }

    // Gamepad orbit (Right Stick), pan (Pure-View: bare Left Stick; Normal: Hold L3 + Left Stick), zoom (ZL/ZR)
    if (std::fabs(e.stick_rx) > 0.001f || std::fabs(e.stick_ry) > 0.001f) {
        studio::orbit(e.stick_rx * 2.5f * e.dt_sec, -e.stick_ry * 1.9f * e.dt_sec);
    }
    if ((pure_view || e.pad_ls_held) &&
        (std::fabs(e.stick_lx) > 0.001f || std::fabs(e.stick_ly) > 0.001f)) {
        studio::pan(e.stick_lx * 1.45f * e.dt_sec, e.stick_ly * 1.45f * e.dt_sec);
    }
    if (e.zoom_in) studio::zoom(2.8f * e.dt_sec);
    if (e.zoom_out) studio::zoom(-2.8f * e.dt_sec);

    const bool on_controls = in_rect(w.anim_bar) || in_rect(w.btn_full) || in_rect(w.btn_head) ||
                             in_rect(w.btn_reset) || in_rect(w.btn_pure) ||
                             in_rect(w.btn_cam_mode[0]) || in_rect(w.btn_cam_mode[1]) ||
                             in_rect(w.btn_cam_mode[2]) || in_rect(w.btn_root_lock) ||
                             in_rect(w.btn_theme) || (has_facial && in_rect(w.btn_expr)) ||
                             (voice_avail && in_rect(w.btn_voice)) ||
                             (voice_drawer_open && voice_avail && in_rect(w.voice_drawer)) ||
                             (voice_st.playing && in_rect(w.voice_sub_bar));
    // Mouse Left Drag = Orbit (Double-click = Smooth Reset)
    if (e.mouse_click && in_rect(active_view) && !on_controls) {
        if (e.now_sec - last_view_click_sec < 0.32f) {
            studio::reset_camera();
            last_view_click_sec = -10.f;
        } else {
            last_view_click_sec = e.now_sec;
        }
        dragging = true;
        drag_x = e.mouse_x;
        drag_y = e.mouse_y;
        return true;
    }
    if (dragging) {
        if (!e.mouse_down) {
            dragging = false;
        } else if (e.mouse_in_safe) {
            const float dx = e.mouse_x - drag_x;
            const float dy = e.mouse_y - drag_y;
            drag_x = e.mouse_x;
            drag_y = e.mouse_y;
            if (std::fabs(dx) > 0.01f || std::fabs(dy) > 0.01f) {
                studio::orbit(-dx * 0.0085f, dy * 0.0075f);
            }
        }
    }

    // Mouse Right or Middle Drag = Intuitive Screen-Space Pan
    if (e.mouse_pan_click && in_rect(active_view) && !on_controls) {
        panning = true;
        pan_x = e.mouse_x;
        pan_y = e.mouse_y;
        return true;
    }
    if (panning) {
        if (!e.mouse_pan_down) {
            panning = false;
        } else if (e.mouse_in_safe && active_view.h > 10.f) {
            const float dx = e.mouse_x - pan_x;
            const float dy = e.mouse_y - pan_y;
            pan_x = e.mouse_x;
            pan_y = e.mouse_y;
            if (std::fabs(dx) > 0.01f || std::fabs(dy) > 0.01f) {
                studio::pan(-dx / active_view.h, dy / active_view.h);
            }
        }
    }

    if (std::fabs(e.mouse_wheel_y) > 0.001f && in_rect(active_view)) {
        studio::zoom(e.mouse_wheel_y > 0.f ? 1.0f : -1.0f);
        return true;
    }

    // Pure-View mode absorbs directional/confirm controls directly for showcase browsing.
    if (pure_view) {
        if (e.left)  { studio::cycle_clip(-1); return true; }
        if (e.right) { studio::cycle_clip(1);  return true; }
        if (e.confirm) { studio::toggle_anim_playing(); return true; }
        if ((mode == 3 || mode == 4) && (e.up || e.down)) {
            auto &st_ref = (mode == 3) ? driver_stance : blade_stance;
            st_ref = static_cast<studio::WeaponStance>((static_cast<int>(st_ref) + (e.down ? 1 : 2)) % 3);
            sync_studio_selection();
        }
        return true;
    }
    return false;
}

void WorldPanel::draw_studio_viewport(const Canvas &c, Rect vr, WorldLayout w, float s, float alpha,
                                      const std::string &header_top, const std::string &header_title) const {
    w.layout_view_controls(vr, s);
    const auto st = studio::status();
    w.layout_voice_overlay(vr, s, st.has_facial, voice_st.playing, cur_voices.subtitle_pack_missing);
    const bool voice_avail = voice_available_for_current();
    if (st.tex_handle && st.has_model) {
        // Edge-to-edge full-bleed 4x MSAA studio render (aspect matches vr dynamically).
        nxrt::gfx::SdfDrawParams vp{};
        vp.mode = nxrt::gfx::SdfMode::ChamferTex;
        vp.x = vr.x;
        vp.y = vr.y;
        vp.w = vr.w;
        vp.h = vr.h;
        vp.bevel_px = 9 * s;
        vp.border_px = 1.0f * s;
        vp.alpha = alpha;
        vp.fill_rgba0 = 0xFFFFFFFFu;
        vp.fill_rgba1 = 0xFFFFFFFFu;
        vp.border_rgba = 0x5892A858u;
        c.emit_sdf(vp, st.tex_handle);
    } else {
        nxrt::gfx::SdfDrawParams stage{};
        stage.mode = nxrt::gfx::SdfMode::ChamferBox;
        stage.x = vr.x; stage.y = vr.y; stage.w = vr.w; stage.h = vr.h;
        stage.bevel_px = 9 * s;
        stage.border_px = 1.0f * s;
        stage.alpha = alpha;
        stage.fill_rgba0 = 0x16323EE8u;
        stage.fill_rgba1 = 0x08161EEFu;
        stage.border_rgba = 0x568B9858u;
        c.emit_sdf(stage);
        const char *msg = st.failed
            ? tr("模型读取失败，文字与导航仍可正常使用。", "Model unavailable; text and navigation remain active.")
            : tr("正在解码原生 3D 模型…", "Loading native 3D model…");
        ui::sdf::label(c, vr.x + 24 * s, vr.y + vr.h * 0.44f, 15, kDim, msg, vr.w - 48 * s);
    }

    // Top-left floating title over clean backdrop (no heavy nested border)
    const float row2_left_x = voice_avail ? w.btn_voice.x : (st.has_facial ? w.btn_expr.x : w.btn_cam_mode[0].x);
    const bool can_fit = !pure_view && (mode == 3 || mode == 4);
    const float right_ctrl_x = std::min(can_fit ? w.fitting_btn.x : w.btn_full.x, row2_left_x);
    const float title_maxw = std::max(120 * s, right_ctrl_x - vr.x - 24 * s);
    c.text_outlined(vr.x + 14 * s, vr.y + 8 * s, 12.5f * s, kCyan, 0x040B14E0u, header_top.c_str());
    ui::sdf::label(c, vr.x + 14 * s, vr.y + 24 * s, pure_view ? 22 : 19, kGold, header_title, title_maxw);

    if (can_fit) ui::sdf::mini_pill(c, w.fitting_btn, tr("试衣 Del/Y", "Fit Del/Y"), fit_open, alpha);
    ui::sdf::mini_pill(c, w.btn_full,  tr("全身", "Full"),  st.camera_mode == studio::CameraMode::Studio && st.preset == studio::CameraPreset::Full, alpha);
    ui::sdf::mini_pill(c, w.btn_head,  tr("特写", "Head"),  st.camera_mode == studio::CameraMode::Studio && st.preset == studio::CameraPreset::Head, alpha);
    ui::sdf::mini_pill(c, w.btn_reset, tr("复位", "Reset"), false, alpha);
    ui::sdf::mini_pill(c, w.btn_pure,  pure_view ? tr("退出 H", "Exit H") : tr("纯享 H", "Pure H"), pure_view, alpha);

    // Row 2: Voice Studio (Drivers/Blades) + Micro-Expression (characters only) + Camera Mode + Follow/Root-Lock + Theme
    if (voice_avail) {
        const char *vlbl = voice_st.playing ? tr("语音·播", "Playing")
                         : voice_drawer_open ? tr("语音·开", "Voice*")
                                             : tr("语音 V", "Voice V");
        ui::sdf::mini_pill(c, w.btn_voice, vlbl, voice_drawer_open || voice_st.playing, alpha);
    }
    if (st.has_facial) {
        const char *expr_lbl =
            (st.expression_mode == studio::ExpressionMode::Smile)    ? tr("神态·微笑", "Smile")
          : (st.expression_mode == studio::ExpressionMode::Fierce)   ? tr("神态·凌厉", "Fierce")
          : (st.expression_mode == studio::ExpressionMode::Shout)    ? tr("神态·呐喊", "Shout")
          : (st.expression_mode == studio::ExpressionMode::Wince)    ? tr("神态·皱眉", "Wince")
          : (st.expression_mode == studio::ExpressionMode::Surprise) ? tr("神态·惊讶", "Surpr")
          : (st.expression_mode == studio::ExpressionMode::Closed)   ? tr("神态·闭目", "Closed")
          : (st.expression_mode == studio::ExpressionMode::Neutral)  ? tr("神态·原貌", "Base")
                                                                     : tr("神态·自动", "Auto");
        ui::sdf::mini_pill(c, w.btn_expr, expr_lbl, st.expression_mode != studio::ExpressionMode::Auto, alpha);
    }
    ui::sdf::mini_pill(c, w.btn_cam_mode[0], tr("审视", "Std"), st.camera_mode == studio::CameraMode::Studio, alpha);
    ui::sdf::mini_pill(c, w.btn_cam_mode[1], tr("对峙", "Vs"),  st.camera_mode == studio::CameraMode::Confront, alpha);
    ui::sdf::mini_pill(c, w.btn_cam_mode[2], tr("同调", "Res"), st.camera_mode == studio::CameraMode::Resonance, alpha);
    ui::sdf::mini_pill(c, w.btn_root_lock,
                       st.root_lock ? tr("锁根", "Lock") : tr("跟拍", "Track"),
                       st.root_lock && st.can_root_lock,
                       alpha, st.can_root_lock);
    const char *theme_lbl =
        (st.theme == studio::StudioTheme::Resonance) ? tr("同调星渊", "Abyss")
      : (st.theme == studio::StudioTheme::CloudSea)  ? tr("云海自然", "Clouds")
      : (st.theme == studio::StudioTheme::Obsidian)  ? tr("黑曜灯箱", "Obsid")
                                                     : tr("以太光环", "Aether");
    ui::sdf::mini_pill(c, w.btn_theme, theme_lbl, st.theme != studio::StudioTheme::Obsidian, alpha);

    if (fit_open && can_fit) {
        const bool en = ui::hub_english();
        const auto &box = w.fitting_box;
        nxrt::gfx::SdfDrawParams bg{};
        bg.mode = nxrt::gfx::SdfMode::ChamferBox;
        bg.x = box.x; bg.y = box.y; bg.w = box.w; bg.h = box.h;
        bg.bevel_px = 8 * s; bg.border_px = s; bg.alpha = alpha;
        bg.fill_rgba0 = 0x102535F8u; bg.fill_rgba1 = 0x07121BF8u; bg.border_rgba = 0x63CDE899u;
        c.emit_sdf(bg);
        auto line = [&](int n, const std::string &text, uint32_t col) {
            auto a = w.fit_cell(n);
            ui::sdf::label(c, a.x + 4 * s, a.y + (a.h - 14 * s) / 2, 12, col, text, a.w - 8 * s);
        };
        line(0, std::string(tr("试衣间   /   已记录 ", "FITTING ROOM   /   Logged ")) +
                std::to_string(sidecar_prog.wardrobe_unlocks.size()) + tr(" 套", " looks"), kGold);
        ui::sdf::label(c, box.x + box.w - 22 * s, box.y + box.h / 20 - 8 * s, 14, kCyan, "×", 20 * s);
        if (editing_name) {
            line(1, edit_name + "_", kWhite);
            const char *symbols[] = {"‹", "CLR", "␣", "-", "_", "OK"};
            for (int i = 0; i < 42; ++i)
                ui::sdf::mini_pill(c, w.fit_cell(2 + i / 6, i % 6, 6),
                                   i < 36 ? std::string(1, letters[i]) : symbols[i - 36], i == letter, alpha);
            line(9, tr("最多 16 字符 · 返回取消", "16 characters · Back cancels"), kDim);
        } else {
            const auto &slot = sidecar_prog.wardrobe_presets[fit_slot];
            const auto &o = fit_looks()[fit_index()];
            std::string outfit = fit_key.empty() ? tr("仅供鉴赏", "Gallery only") :
                fit_game ? tr("跟随游戏 · 基础模型", "Game · base preview") : o.name.get(en);
            std::string weapon = !weapon_capable() ? tr("无武器选项", "No weapon options") :
                fit_weapon < 0 ? tr("原武器", "Original weapon") : index.showcase.weapons[fit_weapon].name.get(en);
            std::string title = std::to_string(fit_slot + 1) + "/8   ";
            if (slot.empty()) title += tr("空槽位", "Empty");
            else if (slot.contains("name") && !slot.at("name").empty()) title += slot.at("name");
            else title += tr("全队方案", "Team preset");
            std::string buttons[] = {"‹  " + outfit + "  ›", "‹  " + weapon + "  ›",
                tr("应用到 F1", "Apply to F1"), tr("重读 F1", "Reload F1"), "‹  " + title + "  ›",
                tr("试穿方案", "Preview"), tr("全队应用", "Apply team"),
                slot.empty() ? tr("保存 F1", "Save F1") : tr("覆盖快照", "Overwrite"),
                tr("更名", "Rename"), tr("删除", "Delete")};
            for (int i = 0; i < 10; ++i) {
                bool enabled = !(i == 0 && fit_key.empty()) && !(i == 1 && !weapon_capable()) &&
                               !(slot.empty() && i >= 5 && i != 7);
                ui::sdf::mini_pill(c, fit_button(w, i), pending == i ? tr("确认？", "Confirm?") : buttons[i],
                                   fit_focus == i, alpha, enabled);
            }
            if (slot.empty()) line(5, tr("保存 F1 当前全队配置与开关", "Save current F1 team and switches"), kDim);
            else {
                auto on = [&](const char *key) { return slot.contains(key) && slot.at(key) == "true"; };
                line(5, std::string(on(fitting::clothes_on) ? tr("衣柜开", "Outfits on") : tr("衣柜关", "Outfits off")) +
                    "    ·    " + (on(fitting::weapon_on) ? tr("武器幻化开", "Weapons on") : tr("武器幻化关", "Weapons off")), kCyan);
            }
            line(8, fit_notice.empty() ? tr("试穿不写入 · 先应用再保存", "Preview only · apply before saving") : fit_notice, kGold);
            line(9, tr("↑↓ 选择   ←→ 切换   A 确认   B 返回", "↑↓ Select   ←→ Cycle   A OK   B Back"), kDim);
        }
    }

    // Collapsible translucent Voice Studio Drawer (right side of 3D viewport)
    if (voice_drawer_open && voice_avail) {
        const bool en = ui::hub_english();
        nxrt::gfx::SdfDrawParams dp{};
        dp.mode = nxrt::gfx::SdfMode::ChamferBox;
        dp.x = w.voice_drawer.x; dp.y = w.voice_drawer.y;
        dp.w = w.voice_drawer.w; dp.h = w.voice_drawer.h;
        dp.bevel_px = 8 * s;
        dp.border_px = 1.0f * s;
        dp.alpha = alpha * 0.94f;
        dp.fill_rgba0 = 0x0A1A28E8u;
        dp.fill_rgba1 = 0x06111CEEu;
        dp.border_rgba = 0x5EA8C488u;
        c.emit_sdf(dp);

        const bool jp_on = (voice_st.audio_lang == voice::player::AudioLang::Jp);
        const bool jp_ok = !voice_st.indexed || voice_st.jp_available;
        const bool en_ok = !voice_st.indexed || voice_st.en_available;
        ui::sdf::mini_pill(c, w.voice_lang_jp, tr("日配", "JP"), jp_on && jp_ok, alpha, jp_ok);
        ui::sdf::mini_pill(c, w.voice_lang_en, tr("英配", "EN"), !jp_on && en_ok, alpha, en_ok);
        ui::sdf::mini_pill(c, w.voice_pose_sync,
                           voice_pose_sync ? tr("联动动作", "Pose On") : tr("保持姿态", "Pose Off"),
                           voice_pose_sync, alpha);
        ui::sdf::mini_pill(c, w.voice_vol_down, "-", false, alpha, voice_st.volume > 0.05f);
        ui::sdf::mini_pill(c, w.voice_vol_up,   "+", false, alpha, voice_st.volume < 0.99f);
        ui::sdf::mini_pill(c, w.voice_stop,     "■", voice_st.playing, alpha, voice_st.playing);
        ui::sdf::mini_pill(c, w.voice_close,    "×", false, alpha);

        static constexpr const char *kTabCN[4] = {"精选", "日常", "战斗", "全部"};
        static constexpr const char *kTabEN[4] = {"Best", "Daily", "Btl", "All"};
        for (int fi = 0; fi < 4; ++fi) {
            const auto f = static_cast<voice::VoiceFilter>(fi);
            const size_t cnt = cur_voices.indices_for(f).size();
            std::string tlbl = std::string(en ? kTabEN[fi] : kTabCN[fi]);
            if (fi == static_cast<int>(voice_filter)) {
                tlbl += " " + std::to_string(cnt);
            }
            ui::sdf::mini_pill(c, w.voice_tab[fi], tlbl, fi == static_cast<int>(voice_filter), alpha, cnt > 0);
        }

        if (cur_voices.subtitle_pack_missing) {
            const float by = w.voice_tab[0].y + w.voice_tab[0].h + 4 * s;
            ui::sdf::label(c, w.voice_list.x + 2 * s, by, 10.f, kDim,
                           tr("未检测到字幕包 · 纯语音试听（启动器可导入字幕）",
                              "No subtitle pack · Audio-only (import via Launcher)"),
                           w.voice_list.w - 4 * s);
        }

        const auto &vlist = cur_voices.indices_for(voice_filter);
        const int total_v = static_cast<int>(vlist.size());
        const int vbase = std::clamp(voice_scroll, 0, std::max(0, total_v - w.voice_visible));
        if (total_v == 0) {
            ui::sdf::label(c, w.voice_list.x + 8 * s, w.voice_list.y + 14 * s, 12, kDim,
                           tr("当前分类暂无台词。", "No lines in this category."), w.voice_list.w - 16 * s);
        } else {
            for (int j = 0; j < w.voice_visible && vbase + j < total_v; ++j) {
                const auto &ln = cur_voices.all[vlist[static_cast<size_t>(vbase + j)]];
                const bool is_play = voice_st.playing && voice_st.event_name == ln.event_name;
                const Rect rr = w.voice_row(j);

                nxrt::gfx::SdfDrawParams rp{};
                rp.mode = nxrt::gfx::SdfMode::ChamferBox;
                rp.x = rr.x; rp.y = rr.y; rp.w = rr.w; rp.h = rr.h;
                rp.bevel_px = 5 * s;
                rp.border_px = is_play ? 1.2f * s : 0.8f * s;
                rp.alpha = alpha * 0.92f;
                rp.fill_rgba0 = is_play ? 0x1E455CEEu : 0x0F2435D4u;
                rp.fill_rgba1 = is_play ? 0x133044F0u : 0x0A1A28DCu;
                rp.border_rgba = is_play ? kGold : (ln.is_official_menu ? 0xF5D27A66u : 0x45738C55u);
                c.emit_sdf(rp);

                // Top micro header: tag badge + duration + playing equalizer pulse
                const char *tag_s = voice::kk_tag_label(ln.kk, ln.is_official_menu, en);
                const uint32_t tag_col = ln.is_official_menu ? kGold
                                       : (ln.primary_group == voice::VoiceFilter::Combat ? 0xFF9682FFu : kCyan);
                ui::sdf::label(c, rr.x + 7 * s, rr.y + 3 * s, 10.f, tag_col, tag_s, rr.w * 0.55f);

                char dur_buf[32]{};
                if (ln.duration_sec > 0.05f) {
                    std::snprintf(dur_buf, sizeof dur_buf, "%s%.1fs", is_play ? "▶ " : "", ln.duration_sec);
                } else {
                    std::snprintf(dur_buf, sizeof dur_buf, "%s", is_play ? "▶" : "");
                }
                const float dw_txt = ui::sdf::text_width(c, 10.f * s, dur_buf);
                ui::sdf::label(c, rr.x + rr.w - dw_txt - 8 * s, rr.y + 3 * s, 10.f, is_play ? kGold : kDim, dur_buf,
                               dw_txt + 4 * s);

                // 2-line wrapped dialogue text
                auto [l1, l2] = ui::sdf::wrap_two_lines(c, 11.0f, ln.text, rr.w - 14 * s, en);
                c.text(rr.x + 7 * s, rr.y + 15.f * s, 11.0f * s, is_play ? kGold : kWhite, l1.c_str());
                if (!l2.empty()) {
                    c.text(rr.x + 7 * s, rr.y + 26.5f * s, 11.0f * s, is_play ? 0xFBE5A6FFu : 0xC6DCEEFFu, l2.c_str());
                }
            }
            // Slim scrollbar indicator on right edge of voice list
            ui::sdf::ScrollbarStyle sb_style{};
            sb_style.mode = nxrt::gfx::SdfMode::ChamferBox;
            sb_style.corner_px = 1.f * s;
            sb_style.min_thumb_h = 20.f * s;
            sb_style.max_thumb_ratio = 1.f;
            sb_style.track_rgba = 0x26445866u;
            sb_style.thumb_rgba0 = 0x70DEEDBBu;
            sb_style.thumb_rgba1 = 0x70DEEDBBu;
            ui::sdf::scrollbar(c, {w.voice_list.x + w.voice_list.w - 3.5f * s, w.voice_list.y, 2.5f * s, w.voice_list.h},
                               w.voice_visible, total_v, vbase, alpha, sb_style);
        }
    }

    // Cinematic floating subtitle bar (persists even when drawer is collapsed or in [H] Pure View)
    if (voice_st.playing) {
        const Rect sb = w.voice_sub_bar;
        const uint32_t acc = voice_st.speaker_color ? voice_st.speaker_color : kCyan;
        nxrt::gfx::SdfDrawParams sp{};
        sp.mode = nxrt::gfx::SdfMode::ChamferBox;
        sp.x = sb.x; sp.y = sb.y; sp.w = sb.w; sp.h = sb.h;
        sp.bevel_px = 7 * s;
        sp.border_px = 1.0f * s;
        sp.alpha = alpha * 0.94f;
        sp.fill_rgba0 = 0x091624ECu;
        sp.fill_rgba1 = 0x050E18F2u;
        sp.border_rgba = (acc & 0xFFFFFF00u) | 0x88u;
        c.emit_sdf(sp);

        // Left speaker accent stripe
        ui::sdf::fill_bar(c, sb.x + 5 * s, sb.y + 6 * s, 3.5f * s, sb.h - 14 * s, acc, alpha, 1.5f);

        // Header: speaker name + [JP/EN] + live RMS equalizer bars + timer + stop button
        const char *albl = (voice_st.audio_lang == voice::player::AudioLang::En) ? "[EN]" : "[JP]";
        const std::string hdr = voice_st.speaker_name + "  " + albl;
        const float hdr_x = sb.x + 15 * s;
        c.text_outlined(hdr_x, sb.y + 4 * s, 11.5f * s, acc, 0x040B14E0u, hdr.c_str());

        // 3 animated equalizer bars driven by live lip_envelope
        const float eq_x = hdr_x + ui::sdf::text_width(c, 11.5f * s, hdr) + 10 * s;
        const float env = std::clamp(voice_st.lip_envelope, 0.f, 1.f);
        const float eq_base_y = sb.y + 16 * s;
        const float bars[3] = {
            std::max(2.5f, (3.f + 10.f * env * 0.85f)) * s,
            std::max(2.5f, (3.f + 11.f * env)) * s,
            std::max(2.5f, (3.f + 9.f * env * 0.72f)) * s,
        };
        for (int bi = 0; bi < 3; ++bi) {
            const float bx = eq_x + bi * 4.5f * s;
            ui::sdf::fill_bar(c, bx, eq_base_y - bars[bi], 2.6f * s, bars[bi], kGold, alpha);
        }

        char tbuf[48]{};
        std::snprintf(tbuf, sizeof tbuf, "%.1f / %.1fs  ·  %d%%",
                      voice_st.elapsed_sec, voice_st.duration_sec,
                      static_cast<int>(voice_st.volume * 100.f + 0.5f));
        const float tw_t = ui::sdf::text_width(c, 10.5f * s, tbuf);
        ui::sdf::label(c, w.voice_sub_stop.x - tw_t - 8 * s, sb.y + 5.5f * s, 10.5f, kDim, tbuf, tw_t + 4 * s);
        ui::sdf::mini_pill(c, w.voice_sub_stop, "■", true, alpha);

        // Subtitle text (up to 2 crisp wrapped lines)
        const float sub_maxw = sb.w - 28 * s;
        std::string sub_disp = voice_st.subtitle;
        if (cur_voices.subtitle_pack_missing) {
            sub_disp += tr("  ·  未检测到字幕包（可于启动器导入 voice_subtitles/）",
                           "  ·  No subtitle pack (import voice_subtitles/ for text)");
        }
        auto [sl1, sl2] = ui::sdf::wrap_two_lines(c, 12.8f, sub_disp, sub_maxw, ui::hub_english());
        if (sl2.empty()) {
            c.text_outlined(hdr_x, sb.y + 22 * s, 13.f * s, kWhite, 0x040B14E0u, sl1.c_str());
        } else {
            c.text_outlined(hdr_x, sb.y + 18.5f * s, 11.5f * s, kWhite, 0x040B14E0u, sl1.c_str());
            c.text_outlined(hdr_x, sb.y + 31.5f * s, 11.5f * s, 0xD8ECF8FFu, 0x040B14E0u, sl2.c_str());
        }

        // Thin bottom playback progress bar
        const float prog = (voice_st.duration_sec > 0.05f)
                               ? std::clamp(voice_st.elapsed_sec / voice_st.duration_sec, 0.f, 1.f)
                               : 0.f;
        const float px0 = sb.x + 8 * s;
        const float pw = sb.w - 16 * s;
        const float py0 = sb.y + sb.h - 4.5f * s;
        ui::sdf::fill_bar(c, px0, py0, pw, 2.2f * s, 0x26445866u, alpha);
        if (prog > 0.002f) {
            ui::sdf::fill_bar(c, px0, py0, pw * prog, 2.2f * s, kGold, alpha);
        }
    }

    // Bottom floating translucent .mot capsule
    ui::sdf::pill(c, w.anim_bar, false, alpha * 0.88f);

    const bool has_clips = st.has_model && st.clip_count > 0;
    ui::sdf::mini_pill(c, w.anim_play,   st.anim_playing ? "||" : ">", st.anim_playing, alpha, has_clips);
    ui::sdf::mini_pill(c, w.anim_step_b, "<1f", false, alpha, has_clips);
    ui::sdf::mini_pill(c, w.anim_step_f, "1f>", false, alpha, has_clips);
    ui::sdf::mini_pill(c, w.anim_prev,   "<",   false, alpha, has_clips);
    ui::sdf::mini_pill(c, w.anim_next,   ">",   false, alpha, has_clips);

    char clip_lbl[120]{};
    if (has_clips && st.clip_index >= 0) {
        if (st.clip_stages > 1) {
            std::snprintf(clip_lbl, sizeof clip_lbl, "%s [%u/%u] %.1f/%.1fs",
                          st.clip_name.empty() ? "clip" : st.clip_name.c_str(),
                          static_cast<unsigned>(st.clip_stage_cur + 1u),
                          static_cast<unsigned>(st.clip_stages),
                          st.clip_time, st.clip_duration);
        } else {
            std::snprintf(clip_lbl, sizeof clip_lbl, "%s  %.1f/%.1fs",
                          st.clip_name.empty() ? "clip" : st.clip_name.c_str(),
                          st.clip_time, st.clip_duration);
        }
    } else {
        std::snprintf(clip_lbl, sizeof clip_lbl, "%s", tr("静态姿态", "Static pose"));
    }
    ui::sdf::label(c, w.anim_clip.x + 4 * s, w.anim_clip.y + 5 * s, 11,
                   st.anim_playing ? kGold : kWhite, clip_lbl, w.anim_clip.w - 8 * s);

    static constexpr const char *kBladeCatCN[5] = {"待机", "战斗", "战技", "必杀", "防/受"};
    static constexpr const char *kBladeCatEN[5] = {"Idle", "Btl",  "Art",  "Spec", "Grd"};
    static constexpr const char *kMonCatCN[5]   = {"待机", "战斗", "战技", "生态", "受击"};
    static constexpr const char *kMonCatEN[5]   = {"Idle", "Btl",  "Art",  "Eco",  "Hit"};
    const bool en = ui::hub_english();
    const char *const *cat_lbls = (mode == 3 || mode == 4) ? (en ? kBladeCatEN : kBladeCatCN)
                                                           : (en ? kMonCatEN : kMonCatCN);
    for (int ci = 0; ci < 5; ++ci) {
        const bool avail = has_clips && ((st.avail_cats & (1u << ci)) != 0);
        const bool is_cur = avail && (st.active_cat == ci);
        ui::sdf::mini_pill(c, w.anim_cat[ci], cat_lbls[ci], is_cur, alpha, avail);
    }
}

void WorldPanel::draw_pure_view(const Canvas &c, Rect r, const WorldLayout &w, float s, float alpha) const {
    const bool en = ui::hub_english();
    const Rect full_vr{r.x + 2 * s, r.y + 2 * s, r.w - 4 * s, r.h - 4 * s};
    std::string hdr_top, hdr_title;
    auto stance_lbl = [&](studio::WeaponStance st) {
        return st == studio::WeaponStance::Drawn    ? tr("拔刀持握", "Drawn")
             : st == studio::WeaponStance::Sheathed ? tr("收刀背负", "Sheathed")
                                                    : tr("纯人物", "Unarmed");
    };
    if (mode == 3) {
        const auto &d = index.showcase.drivers[visible_drivers[driver_selected]];
        const auto &ov = d.outfits[std::clamp(driver_outfit, 0, static_cast<int>(d.outfits.size()) - 1)];
        hdr_top = std::string(tr("纯享鉴赏  ·  御刃者  ·  ", "Pure Showcase  ·  Driver  ·  ")) +
                  ov.name.get(en) + "  ·  " + stance_lbl(driver_stance);
        hdr_title = d.name.get(en);
    } else if (mode == 4) {
        const auto &b = index.showcase.blades[visible_blades[blade_selected]];
        const auto &ov = b.outfits[std::clamp(blade_outfit, 0, static_cast<int>(b.outfits.size()) - 1)];
        hdr_top = std::string(tr("纯享鉴赏  ·  异刃  ·  ", "Pure Showcase  ·  Blade  ·  ")) +
                  ov.name.get(en) + "  ·  " + stance_lbl(blade_stance);
        hdr_title = b.name.get(en);
    } else if (mode == 5) {
        const auto &we = index.showcase.weapons[visible_weapons[weapon_selected]];
        hdr_top = std::string(tr("纯享鉴赏  ·  武器  ·  ", "Pure Showcase  ·  Weapon  ·  ")) +
                  we.wpn_type_name.get(en) + (we.is_dual ? tr(" · 双持", " · Dual") : "");
        hdr_title = we.name.get(en);
    } else {
        const auto &e = entry(selected);
        hdr_top = std::string(tr("纯享鉴赏  ·  ", "Pure Showcase  ·  ")) +
                  (e.torna ? tr("伊拉", "Torna") : tr("本篇", "Main")) +
                  " / " + e.area.get(en) + " · Lv " + std::to_string(e.level);
        hdr_title = e.name.get(en);
    }
    draw_studio_viewport(c, full_vr, w, s, alpha, hdr_top, hdr_title);
}

void WorldPanel::draw_portrait_badge(const Canvas &c, Rect cell, studio::PortraitTex tex, float s, float alpha,
                                     bool is_unique) const {
    nxrt::gfx::SdfDrawParams p{};
    p.x = cell.x; p.y = cell.y; p.w = cell.w; p.h = cell.h;
    p.bevel_px = 6 * s;
    p.border_px = s;
    p.alpha = alpha;
    if (tex.handle) {
        p.mode = nxrt::gfx::SdfMode::ChamferTex;
        p.fill_rgba0 = 0xFFFFFFFFu;
        p.fill_rgba1 = 0xFFFFFFFFu;
        p.border_rgba = is_unique ? 0xF5D27ACCu : 0x70DEEDAAu;
        p.u0 = tex.u0; p.v0 = tex.v0; p.u1 = tex.u1; p.v1 = tex.v1;
        c.emit_sdf(p, tex.handle);
    } else {
        p.mode = nxrt::gfx::SdfMode::ChamferBox;
        p.fill_rgba0 = 0x1D3B47E0u;
        p.fill_rgba1 = 0x0C1D28E0u;
        p.border_rgba = is_unique ? 0xF5D27A88u : 0x47749377u;
        c.emit_sdf(p);
    }
}

void WorldPanel::draw_locked_badge(const Canvas &c, Rect cell, float s, float alpha) const {
    nxrt::gfx::SdfDrawParams p{};
    p.mode = nxrt::gfx::SdfMode::ChamferBox;
    p.x = cell.x; p.y = cell.y; p.w = cell.w; p.h = cell.h;
    p.bevel_px = 6 * s;
    p.border_px = 1.1f * s;
    p.alpha = alpha;
    p.fill_rgba0 = 0x182534E8u;
    p.fill_rgba1 = 0x0B131DEEu;
    p.border_rgba = 0x627D98AAu;
    c.emit_sdf(p);
    // Inner subtle shield/lock accent bar + crisp "?"
    nxrt::gfx::SdfDrawParams inr{};
    inr.mode = nxrt::gfx::SdfMode::RoundBox;
    inr.x = cell.x + cell.w * 0.24f;
    inr.y = cell.y + cell.h * 0.20f;
    inr.w = cell.w * 0.52f;
    inr.h = cell.h * 0.60f;
    inr.radius_px = 5 * s;
    inr.border_px = 1.0f * s;
    inr.alpha = alpha * 0.85f;
    inr.fill_rgba0 = 0x0F1C2AE0u;
    inr.fill_rgba1 = 0x0A121CE0u;
    inr.border_rgba = 0x94A3B888u;
    c.emit_sdf(inr);
    const float fsz = std::max(12.f, cell.h * 0.44f / s);
    const float tw = ui::sdf::text_width(c, fsz * s, "?");
    ui::sdf::label(c, cell.x + (cell.w - tw) * 0.5f, cell.y + (cell.h - (fsz + 2.f) * s) * 0.5f,
                   fsz, 0xA8C0D6FFu, "?", cell.w);
}

void WorldPanel::draw_locked_detail(const Canvas &c, const Layout &l, const WorldLayout &w, float s, float alpha,
                                    const codex::UnlockResult &ur, const std::string &kind_label) const {
    const bool en = ui::hub_english();
    ui::sdf::flat_panel(c, l.detail, alpha);
    const float cx = l.detail.x + l.detail.w * 0.5f;
    const float cy = l.detail.y + l.detail.h * 0.5f;

    // Centered shield emblem
    const float em_sz = 72 * s;
    draw_locked_badge(c, {cx - em_sz * 0.5f, cy - 118 * s, em_sz, em_sz}, s, alpha);

    const std::string heading = std::string(tr("防剧透锁定  ·  ", "Spoiler Lock  ·  ")) + kind_label;
    const float hw = ui::sdf::text_width(c, 22 * s, heading);
    ui::sdf::label(c, cx - std::min(hw, l.detail.w - 48 * s) * 0.5f, cy - 34 * s, 22, kGold, heading, l.detail.w - 48 * s);

    const std::string reason = ur.reason(en).empty()
                                   ? std::string(tr("推进游戏进度后自动解锁", "Unlocks automatically as you progress"))
                                   : ur.reason(en);
    const float rw = ui::sdf::text_width(c, 16 * s, reason);
    ui::sdf::label(c, cx - std::min(rw, l.detail.w - 56 * s) * 0.5f, cy + 4 * s, 16, kWhite, reason, l.detail.w - 56 * s);

    std::string prog_line;
    if (live_prog.valid) {
        if (live_prog.is_torna) {
            prog_line = tr("当前存档进度：黄金之国伊拉", "Current progress: Torna DLC");
        } else {
            prog_line = std::string(tr("当前存档进度：本篇 第 ", "Current progress: Main Story Ch. ")) +
                        std::to_string(live_prog.chapter) + tr(" 章", "");
            if (live_prog.ng_plus) prog_line += " · NG+";
        }
        if (!live_prog.in_game) prog_line += tr("（读自本地存档）", " (from local save)");
    } else {
        prog_line = tr("尚未检测到本地存档（默认按第 1 章进度防剧透）",
                       "No local save detected (defaulting to Chapter 1 spoiler lock)");
    }
    const float pw = ui::sdf::text_width(c, 13 * s, prog_line);
    ui::sdf::label(c, cx - std::min(pw, l.detail.w - 56 * s) * 0.5f, cy + 30 * s, 13, kDim, prog_line, l.detail.w - 56 * s);

    ui::sdf::pill(c, w.locked_free_btn, true, alpha, kGold);
    const std::string blbl = tr("开启自由鉴赏（全解锁） ›", "Enable Free View (Unlock All) ›");
    const float bw = ui::sdf::text_width(c, 14 * s, blbl);
    ui::sdf::label(c, w.locked_free_btn.x + std::max(10 * s, (w.locked_free_btn.w - bw) * 0.5f),
                   w.locked_free_btn.y + (w.locked_free_btn.h - 17 * s) * 0.5f,
                   14, kGold, blbl, w.locked_free_btn.w - 20 * s);
}

void WorldPanel::draw_free_view_toggle(const Canvas &c, const WorldLayout &w, float s, float alpha) const {
    const uint32_t acc = free_view ? kGold : kCyan;
    ui::sdf::pill(c, w.free_view_btn, free_view, alpha, acc);
    const std::string lbl = free_view ? tr("自由鉴赏 · 全解锁", "Free View · All")
                                      : tr("防剧透 · 按进度", "Spoiler Lock");
    const float fsz = 12.5f;
    const float tw = ui::sdf::text_width(c, fsz * s, lbl);
    ui::sdf::label(c, w.free_view_btn.x + std::max(8 * s, (w.free_view_btn.w - tw) * 0.5f),
                   w.free_view_btn.y + (w.free_view_btn.h - (fsz + 2.5f) * s) * 0.5f,
                   fsz, free_view ? kGold : kCyan, lbl, w.free_view_btn.w - 16 * s);
}

}  // namespace xc2::guide::detail
