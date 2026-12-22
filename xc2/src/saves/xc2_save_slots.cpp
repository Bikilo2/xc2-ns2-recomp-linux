// SPDX-License-Identifier: GPL-3.0-or-later
#include "saves/xc2_save_slots.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/gfx.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/overlay_canvas.h"
#include "nxrt/play.h"
#include "nxrt/services.h"
#include "saves/xc2_save_slots_logic.h"
#include "ui/xc2_atlas_cache.h"
#include "ui/xc2_quick_hub.h"
#include "xc2_game_state.h"
#include "xc2_party_logic.h"

namespace xc2::saves {
namespace {

namespace stdfs = std::filesystem;
constexpr const char* kTag = "xc2.saves";

// Verified Retail 3.0.1 RVAs (zero sites-main.txt changes: both hooks are vtable entries).
constexpr uint64_t kRvaGameAppletUpdate        = 0x149250ull;  // GameApplet::update(this, ctx)
constexpr uint64_t kRvaTitleMainScreenUpdate   = 0x1521f0ull;  // TitleStateMainScreen::onUpdate(state, title_ctx)
constexpr uint64_t kRvaTitleReloadSaveFromDisk = 0x14eea0ull;  // TitleStateMainScreen save reload from save:/
constexpr uint64_t kRvaReturnToTitle           = 0x38b5b0ull;  // System Menu return-to-title trigger(u16* flag)
constexpr uint64_t kRvaSyncBeforeSave          = 0x52f8b0ull;  // System Menu pre-save sync flag (called before 0x63cbc0)
constexpr uint64_t kRvaNativeSaveAsync         = 0x63cbc0ull;  // System Menu async save launcher(save_type = 0x16)
constexpr uint64_t kRvaSaveTaskManagerBusy     = 0x641520ull;  // TaskManager::isBusy(0) -> bit 0

constexpr uint64_t kRvaSaveBusyLockU32         = 0x11a9800ull; // u32 != 0 while engine save mutex/phase is busy
constexpr uint64_t kRvaReturnTitleGuardU64     = 0x11a9858ull; // u64 == 0 required by f_710038b5b0
constexpr uint64_t kRvaMapIdSingleton          = 0x1070f88ull; // ptr -> +0x0C u32 currentMapBdatId
constexpr uint64_t kRvaGameTypeSingleton       = 0x0f26a78ull; // ptr -> +0x08 u32 == 1 when Torna (isIra() f_7100305bc0)
constexpr uint64_t kRvaGfDataSingleton         = 0x0f2d2c0ull; // GfData::s_instance (f_7100272ca0 / f_7100272ce0)

constexpr uint64_t kGfDataOffBaseSave          = 0x000020ull;  // base_save_data inside GfData
constexpr uint64_t kGfDataOffIraSave           = 0x126e28ull;  // ira_save_data inside GfData (1204224 + 3624)
constexpr uint64_t kBaseOffPartyVanguard       = 0x0e9884ull;  // f_7100298f10(slot, 0): active party Vanguard (u16, stride 6)
constexpr uint64_t kBaseOffScenarioFlag        = 0x104bc6ull;  // f_7100278020 / f_71003504e0: u16 scenario flag (file +0x104bd6)
constexpr uint64_t kBaseOffPlayTimeSec         = 0x1067d4ull;  // base_save_data playtime seconds
constexpr uint64_t kBaseOffNgPlus              = 0x10ae81ull;  // base_save_data NG+ flag
constexpr uint64_t kIraOffPartyRear1           = 0x010d04ull;  // f_7100298f10(slot, 1): Torna Rear Guard 1 (u16, stride 6)
constexpr uint64_t kIraOffPartyRear2           = 0x010d40ull;  // f_7100298f10(slot, 2): Torna Rear Guard 2 (u16, stride 6)
constexpr uint64_t kIraOffDriverStride         = 0x000dacull;  // Torna CHR_Dr (17..25) struct stride inside ira_save_data
constexpr uint64_t kIraOffDriverLevel          = 0x000094ull;  // +148 (matches base +44 +148 = 0xC0 -> file 0xD0)

constexpr uint32_t kNativeSaveTypeMain         = 0x16u;
constexpr uint32_t kTitleActionContinue        = 2u;
constexpr uint32_t kTitleActionChangeGameType  = 7u;
constexpr uint32_t kTitleStatePlayGame         = 6u;
constexpr uint32_t kTitleStateChangeGameType   = 10u;
constexpr int      kVisibleCards               = 4;
constexpr uint32_t kFaceAtlasCellPx            = 256u;

enum class SubPane : int {
    Manual = 0,
    AutoSave = 1,
    Backups = 2,
};

enum class ConfirmKind : int {
    None = 0,
    OverwriteManual = 1,
    LoadSlot = 2,
    DeleteSlot = 3,
};

enum class NativeSavePhase : int {
    Idle = 0,
    Requested = 1,
    WaitingGuestTask = 2,
    GuestDone = 3,
    Failed = 4,
};

enum class HotLoadPhase : int {
    Idle = 0,
    TriggerReturnTitle = 1,
    TriggerTitleReload = 2,
    WaitingTitleIntercept = 3,
    Completed = 4,
    Failed = 5,
};

struct LiveTornaSnapshot {
    bool valid = false;
    uint32_t gold = 0;
    uint32_t map_id = 0;
    uint32_t chapter = 0;
    uint32_t playtime_sec = 0;
    uint16_t lead_level = 0;
    bool ng_plus = false;
    std::array<logic::PartyGroup, 3> party_groups{};
};

struct GuestBridge {
    std::atomic<uint64_t> main_base{0};
    std::atomic<bool> armed{false};

    // Original chained HLE/lifted handlers.
    nxrt::HleFn orig_applet_update = nullptr;
    nxrt::HleFn orig_title_update = nullptr;

    // Live guest state published every frame by GameApplet::update.
    std::atomic<bool> field_ready{false};
    std::atomic<bool> in_battle{false};
    std::atomic<bool> in_event{false};
    std::atomic<bool> merc_assault{false};
    std::atomic<bool> save_task_busy{false};
    std::atomic<bool> is_ira{false};
    std::atomic<uint32_t> live_map_id{0};

    std::mutex live_mu;
    LiveTornaSnapshot live_torna{};

    // Title screen state tracked by wrap_title_main_screen_update.
    std::atomic<bool> in_title_screen{false};
    std::atomic<uint64_t> title_ctx{0};

    // Cross-thread state machines (present thread <-> guest thread).
    std::atomic<int> native_save_phase{static_cast<int>(NativeSavePhase::Idle)};
    std::atomic<int> hotload_phase{static_cast<int>(HotLoadPhase::Idle)};
    std::atomic<bool> hotload_want_torna{false};
    std::atomic<bool> hotload_did_switch{false};
    uint32_t guest_save_wait_frames = 0;
};

GuestBridge& bridge() {
    static GuestBridge g;
    return g;
}

bool read_is_ira(uint64_t mb) {
    if (!mb) return false;
    const uint64_t obj = xc2::game::deref_ptr(mb + kRvaGameTypeSingleton);
    uint32_t v = 0;
    return obj && xc2::game::read_guest(obj + 8ull, v) && v == 1u;
}

bool capture_live_torna_snapshot_guest(uint64_t mb, LiveTornaSnapshot& out) {
    out = {};
    if (!mb) return false;
    const uint64_t gf = xc2::game::deref_ptr(mb + kRvaGfDataSingleton);
    if (!gf) return false;
    const uint64_t base_sd = gf + kGfDataOffBaseSave;
    const uint64_t ira_sd = gf + kGfDataOffIraSave;
    if (!nxrt::mem::is_mapped(base_sd, 0x10B000u) || !nxrt::mem::is_mapped(ira_sd, 0x10D80u)) return false;

    auto is_torna_hero = [](uint16_t id) { return id >= 17u && id <= 25u; };
    bool any_member = false;
    for (size_t s = 0; s < 3u; ++s) {
        uint16_t v = 0, r1 = 0, r2 = 0;
        xc2::game::read_guest(base_sd + kBaseOffPartyVanguard + s * 6ull, v);
        xc2::game::read_guest(ira_sd + kIraOffPartyRear1 + s * 6ull, r1);
        xc2::game::read_guest(ira_sd + kIraOffPartyRear2 + s * 6ull, r2);
        if (!is_torna_hero(v)) continue;
        out.party_groups[s].driver_id = v;
        size_t bi = 0;
        if (is_torna_hero(r1) && r1 != v) out.party_groups[s].blades[bi++] = r1;
        if (is_torna_hero(r2) && r2 != v && r2 != r1) out.party_groups[s].blades[bi++] = r2;
        any_member = true;
    }
    if (!any_member) return false;

    uint32_t gold = 0, map_id = 0, pt = 0;
    uint16_t scen = 0;
    uint8_t ng = 0;
    if (xc2::game::read_guest(base_sd + 0x00ull, gold) && gold <= 999999999u) out.gold = gold;
    if (xc2::game::read_guest(base_sd + 0x04ull, map_id)) out.map_id = map_id;
    if (xc2::game::read_guest(base_sd + kBaseOffScenarioFlag, scen)) {
        out.chapter = logic::chapter_from_scenario_flag(scen);
    }
    if (xc2::game::read_guest(base_sd + kBaseOffPlayTimeSec, pt) && pt <= 36000000u) out.playtime_sec = pt;
    if (xc2::game::read_guest(base_sd + kBaseOffNgPlus, ng)) out.ng_plus = (ng != 0u);

    const uint16_t lead_id = out.party_groups[0].driver_id;
    if (is_torna_hero(lead_id)) {
        uint16_t lv = 0;
        const uint64_t lv_addr = ira_sd + static_cast<uint64_t>(lead_id - 17u) * kIraOffDriverStride + kIraOffDriverLevel;
        if (xc2::game::read_guest(lv_addr, lv) && lv >= 1u && lv <= 99u) {
            out.lead_level = lv;
        }
    }
    out.valid = true;
    return true;
}

bool query_save_task_busy_guest(::Ctx* c, uint64_t mb) {
    if (!c || !mb) return false;
    const ::Ctx saved = *c;
    c->x[0] = 0;
    nxrt::dispatch_call(c, mb + kRvaSaveTaskManagerBusy);
    const bool busy = (c->x[0] & 1ull) != 0;
    *c = saved;
    return busy;
}

void wrap_game_applet_update(::Ctx* c) {
    auto& g = bridge();
    const uint64_t mb = g.main_base.load(std::memory_order_relaxed);
    if (mb && c) {
        uint32_t save_lock = 0;
        xc2::game::read_guest(mb + kRvaSaveBusyLockU32, save_lock);
        const xc2::game::FieldState fs = xc2::game::field_state();
        const bool in_battle = xc2::game::game_mode_bit(0) || xc2::game::game_mode_bit(1);
        const bool in_event = xc2::game::is_event_active();
        const bool merc = xc2::game::game_mode_bit(xc2::game::kModeBitMercAssault);
        uint32_t map_id = 0;
        if (const uint64_t mp = xc2::game::deref_ptr(mb + kRvaMapIdSingleton)) {
            xc2::game::read_guest(mp + 0x0Cull, map_id);
        }

        const bool on_title = g.in_title_screen.load(std::memory_order_acquire);
        const int save_ph = g.native_save_phase.load(std::memory_order_acquire);
        const int load_ph = g.hotload_phase.load(std::memory_order_acquire);

        bool busy = (save_lock != 0u);
        if (save_ph == static_cast<int>(NativeSavePhase::Requested) ||
            save_ph == static_cast<int>(NativeSavePhase::WaitingGuestTask) ||
            xc2::ui::quick_hub_open()) {
            busy = busy || query_save_task_busy_guest(c, mb);
        }

        const bool cur_ira = read_is_ira(mb);
        g.field_ready.store(fs.block == xc2::game::FieldBlock::None, std::memory_order_relaxed);
        g.in_battle.store(in_battle, std::memory_order_relaxed);
        g.in_event.store(in_event, std::memory_order_relaxed);
        g.merc_assault.store(merc, std::memory_order_relaxed);
        g.live_map_id.store(map_id, std::memory_order_relaxed);
        g.save_task_busy.store(busy, std::memory_order_relaxed);
        g.is_ira.store(cur_ira, std::memory_order_relaxed);

        // Snapshot live Torna party & stats when Hub is open or saving in Torna (read-only).
        if (cur_ira && !on_title &&
            (xc2::ui::quick_hub_open() ||
             save_ph == static_cast<int>(NativeSavePhase::Requested) ||
             save_ph == static_cast<int>(NativeSavePhase::WaitingGuestTask))) {
            LiveTornaSnapshot snap{};
            if (capture_live_torna_snapshot_guest(mb, snap)) {
                std::lock_guard<std::mutex> llk(g.live_mu);
                g.live_torna = snap;
            }
        }

        // 1. Native async save state machine (matches System Menu Save: f_710052f8b0 + f_710063cbc0(0x16)).
        if (save_ph == static_cast<int>(NativeSavePhase::Requested)) {
            if (!on_title && map_id != 0u && fs.block == xc2::game::FieldBlock::None &&
                !in_battle && !in_event && !merc && !busy) {
                const ::Ctx saved = *c;
                nxrt::dispatch_call(c, mb + kRvaSyncBeforeSave);
                c->x[0] = kNativeSaveTypeMain;
                nxrt::dispatch_call(c, mb + kRvaNativeSaveAsync);
                *c = saved;
                g.guest_save_wait_frames = 0;
                g.native_save_phase.store(static_cast<int>(NativeSavePhase::WaitingGuestTask),
                                          std::memory_order_release);
                NXLOG_I(kTag, "dispatched native async save (type=0x%x, map=%u)", kNativeSaveTypeMain, map_id);
            } else {
                g.native_save_phase.store(static_cast<int>(NativeSavePhase::Failed), std::memory_order_release);
                NXLOG_W(kTag, "native save rejected on guest thread (title=%d map=%u block=%d battle=%d event=%d busy=%d)",
                        on_title ? 1 : 0, map_id, static_cast<int>(fs.block), in_battle ? 1 : 0, in_event ? 1 : 0, busy ? 1 : 0);
            }
        } else if (save_ph == static_cast<int>(NativeSavePhase::WaitingGuestTask)) {
            ++g.guest_save_wait_frames;
            if (g.guest_save_wait_frames >= 4u && !busy) {
                g.native_save_phase.store(static_cast<int>(NativeSavePhase::GuestDone), std::memory_order_release);
                NXLOG_I(kTag, "native async save finished on guest (%u frames)", g.guest_save_wait_frames);
            } else if (g.guest_save_wait_frames > 900u) {
                g.native_save_phase.store(static_cast<int>(NativeSavePhase::Failed), std::memory_order_release);
                NXLOG_W(kTag, "native async save timed out after %u frames", g.guest_save_wait_frames);
            }
        }

        // 2. Seamless Hot-Load trigger (in-game returnTitle OR Title-Screen soft reload).
        if (load_ph == static_cast<int>(HotLoadPhase::TriggerReturnTitle)) {
            uint64_t guard = 1;
            const bool guard_ok = xc2::game::read_guest(mb + kRvaReturnTitleGuardU64, guard) && guard == 0;
            const uint64_t flag_addr = (c->x[31] & ~0xfull) - 0x40ull;
            if (guard_ok && !busy && nxrt::mem::is_mapped(flag_addr, 16)) {
                const uint16_t zero = 0;
                xc2::game::write_guest(flag_addr, zero);
                const ::Ctx saved = *c;
                c->x[0] = flag_addr;
                nxrt::dispatch_call(c, mb + kRvaReturnToTitle);
                *c = saved;
                g.hotload_phase.store(static_cast<int>(HotLoadPhase::WaitingTitleIntercept),
                                      std::memory_order_release);
                NXLOG_I(kTag, "hot-load: triggered native returnToTitle (f_710038b5b0)");
            } else {
                g.hotload_phase.store(static_cast<int>(HotLoadPhase::Failed), std::memory_order_release);
                NXLOG_W(kTag, "hot-load: returnToTitle guard blocked (guard=0x%llx busy=%d)",
                        static_cast<unsigned long long>(guard), busy ? 1 : 0);
            }
        } else if (load_ph == static_cast<int>(HotLoadPhase::TriggerTitleReload)) {
            const uint64_t tctx = g.title_ctx.load(std::memory_order_acquire);
            if (on_title && tctx && nxrt::mem::is_mapped(tctx, 544)) {
                const uint8_t one = 1;
                xc2::game::write_guest(tctx + 141ull, one);
                g.hotload_phase.store(static_cast<int>(HotLoadPhase::WaitingTitleIntercept),
                                      std::memory_order_release);
                NXLOG_I(kTag, "hot-load: triggered TitleScreen soft reload (ctx=0x%llx +141=1)",
                        static_cast<unsigned long long>(tctx));
            } else {
                g.hotload_phase.store(static_cast<int>(HotLoadPhase::Failed), std::memory_order_release);
                NXLOG_W(kTag, "hot-load: TitleScreen reload unavailable (on_title=%d ctx=0x%llx)",
                        on_title ? 1 : 0, static_cast<unsigned long long>(tctx));
            }
        }
    }

    if (g.orig_applet_update) g.orig_applet_update(c);
}

void wrap_title_main_screen_update(::Ctx* c) {
    auto& g = bridge();
    const uint64_t mb = g.main_base.load(std::memory_order_relaxed);
    const uint64_t state = c ? c->x[0] : 0;
    const uint64_t tctx = c ? c->x[1] : 0;

    if (mb && c && state && tctx &&
        g.hotload_phase.load(std::memory_order_acquire) == static_cast<int>(HotLoadPhase::WaitingTitleIntercept)) {
        const bool cur_ira = read_is_ira(mb);
        const bool want_torna = g.hotload_want_torna.load(std::memory_order_acquire);
        g.is_ira.store(cur_ira, std::memory_order_relaxed);

        if (nxrt::mem::is_mapped(tctx, 544) && nxrt::mem::is_mapped(state, 32)) {
            const uint32_t zero32 = 0;
            const uint16_t zero16 = 0;
            xc2::game::write_guest(tctx + 408ull, zero32);
            xc2::game::write_guest(tctx + 141ull, zero16);

            // Cross-mode Base <-> Torna load: first hop through TitleStateChangeGameType (state 10),
            // which switches game type & archives and re-enters TitleStateMainScreen (state 2).
            if (cur_ira != want_torna) {
                if (!g.hotload_did_switch.exchange(true, std::memory_order_acq_rel)) {
                    const uint32_t sw_action = kTitleActionChangeGameType;
                    const uint32_t sw_state = kTitleStateChangeGameType;
                    xc2::game::write_guest(tctx + 408ull, sw_action);
                    xc2::game::write_guest(state + 12ull, sw_state);
                    c->x[0] = 1ull;
                    NXLOG_I(kTag, "hot-load: switching game mode (%s -> %s) via TitleStateChangeGameType (state=10)",
                            cur_ira ? "Torna" : "Base", want_torna ? "Torna" : "Base");
                    return;
                }
                // Guard against infinite loop if switching failed (e.g. DLC unavailable).
                g.hotload_phase.store(static_cast<int>(HotLoadPhase::Failed), std::memory_order_release);
                NXLOG_W(kTag, "hot-load: game mode did not switch to %s; falling back to TitleScreen",
                        want_torna ? "Torna" : "Base");
            } else {
                // Reload active save file from save:/ via f_710014eea0, then jump directly to PlayGame (Continue).
                g.hotload_phase.store(static_cast<int>(HotLoadPhase::Completed), std::memory_order_release);
                const ::Ctx saved = *c;
                c->x[0] = state;
                c->x[1] = tctx;
                nxrt::dispatch_call(c, mb + kRvaTitleReloadSaveFromDisk);
                *c = saved;

                const uint32_t cont_action = kTitleActionContinue;
                const uint32_t play_state = kTitleStatePlayGame;
                xc2::game::write_guest(tctx + 408ull, cont_action);
                xc2::game::write_guest(state + 12ull, play_state);
                c->x[0] = 1ull;
                NXLOG_I(kTag, "hot-load: intercepted TitleStateMainScreen (%s) -> disk reloaded -> auto-Continue (state=6)",
                        cur_ira ? "Torna" : "Base");
                return;
            }
        } else {
            g.hotload_phase.store(static_cast<int>(HotLoadPhase::Failed), std::memory_order_release);
        }
    }

    g.title_ctx.store(tctx, std::memory_order_release);
    g.in_title_screen.store(true, std::memory_order_release);
    if (g.orig_title_update) g.orig_title_update(c);
    g.in_title_screen.store(false, std::memory_order_release);
    g.title_ctx.store(0, std::memory_order_release);
}

// ---- Host-side timestamps & UI layout ----

std::string now_pretty_stamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

std::string now_folder_stamp() {
    std::string s = now_pretty_stamp();
    if (s.size() >= 19) {
        s[10] = '_';
        s[13] = '-';
        s[16] = '-';
    }
    return s;
}

std::string format_gold(uint32_t g) {
    char raw[32];
    std::snprintf(raw, sizeof raw, "%u", g);
    std::string in(raw);
    std::string out;
    const size_t n = in.size();
    for (size_t i = 0; i < n; ++i) {
        if (i > 0 && (n - i) % 3 == 0) out.push_back(',');
        out.push_back(in[i]);
    }
    out += " G";
    return out;
}

struct ThumbCacheEntry {
    uint64_t tex = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    bool tried = false;
};

struct PendingSaveJob {
    bool active = false;
    bool is_autosave = false;
    bool native_dispatched = false;
    std::string slot_id;
    std::string label;
    std::string trigger_reason;
    float elapsed_sec = 0.f;
    // Captured clean thumbnail (downsampled 320x180 RGBA8) if grabbed before save started.
    std::vector<uint8_t> thumb_rgba;
    uint64_t want_thumb_gen = 0;
    bool thumb_ready = false;
};

struct ModuleLayout {
    nxrt::gfx::RectF pane_btn[3]{};
    nxrt::gfx::RectF status_bar{};
    nxrt::gfx::RectF list_area{};
    nxrt::gfx::RectF scrollbar_hit_rect{};
    nxrt::gfx::RectF card_rects[kVisibleCards]{};
    nxrt::gfx::RectF action_btn[4]{};
    nxrt::gfx::RectF dialog_box{};
    nxrt::gfx::RectF dialog_confirm_btn{};
    nxrt::gfx::RectF dialog_cancel_btn{};
};

ModuleLayout compute_layout(const nxrt::gfx::RectF& body, float sc) {
    ModuleLayout L{};
    const float pad = 12.f * sc;
    const float x0 = body.x + pad;
    const float w = body.w - pad * 2.f;

    // 1. Sub-pane selector pills (Manual / AutoSave / Backups) with comfortable top clearance below divider.
    const float pill_h = 34.f * sc;
    const float pill_gap = 10.f * sc;
    const float pill_w = (w - pill_gap * 2.f) / 3.f;
    for (int i = 0; i < 3; ++i) {
        L.pane_btn[i] = {x0 + i * (pill_w + pill_gap), body.y + 8.f * sc, pill_w, pill_h};
    }

    // 2. Full-width status & live gate bar.
    L.status_bar = {x0, L.pane_btn[0].y + pill_h + 8.f * sc, w, 28.f * sc};

    // 3. Bottom action bar (4 buttons).
    const float act_h = 40.f * sc;
    const float act_y = body.y + body.h - act_h - 6.f * sc;
    const float act_gap = 10.f * sc;
    const float act_w = (w - act_gap * 3.f) / 4.f;
    for (int i = 0; i < 4; ++i) {
        L.action_btn[i] = {x0 + i * (act_w + act_gap), act_y, act_w, act_h};
    }

    // 4. Scrollable list area holding 4 tall modern cards + right scrollbar rail.
    const float list_y = L.status_bar.y + L.status_bar.h + 8.f * sc;
    const float list_h = (std::max)(80.f * sc, act_y - list_y - 10.f * sc);
    L.list_area = {x0, list_y, w, list_h};
    L.scrollbar_hit_rect = {x0 + w - 14.f * sc, list_y, 16.f * sc, list_h};

    const float gap = 8.f * sc;
    const float card_h = (list_h - gap * (kVisibleCards - 1)) / static_cast<float>(kVisibleCards);
    const float card_w = w - 14.f * sc;  // reserve right rail for interactive scrollbar
    for (int i = 0; i < kVisibleCards; ++i) {
        L.card_rects[i] = {x0, list_y + i * (card_h + gap), card_w, card_h};
    }

    // 5. Confirmation dialog centered in body.
    const float dw = (std::min)(w * 0.72f, 560.f * sc);
    const float dh = 196.f * sc;
    L.dialog_box = {body.x + (body.w - dw) * 0.5f, body.y + (body.h - dh) * 0.5f, dw, dh};
    const float dbtn_w = 154.f * sc;
    const float dbtn_h = 38.f * sc;
    const float dbtn_y = L.dialog_box.y + dh - dbtn_h - 18.f * sc;
    const float dbtn_gap = 22.f * sc;
    const float dbtn_x0 = L.dialog_box.x + (dw - dbtn_w * 2.f - dbtn_gap) * 0.5f;
    L.dialog_confirm_btn = {dbtn_x0, dbtn_y, dbtn_w, dbtn_h};
    L.dialog_cancel_btn = {dbtn_x0 + dbtn_w + dbtn_gap, dbtn_y, dbtn_w, dbtn_h};
    return L;
}

struct SaveSlotsState {
    std::mutex mu;
    SaveInitDeps deps{};
    bool registered = false;

    stdfs::path save_root;
    stdfs::path slots_root;
    stdfs::path backups_root;

    SubPane pane = SubPane::Manual;
    std::vector<logic::SlotEntry> manual_slots;
    std::vector<logic::SlotEntry> auto_slots;
    std::vector<logic::SlotEntry> backup_slots;

    int selected_idx[3] = {0, 0, 0};
    int scroll_top[3] = {0, 0, 0};
    float wheel_accum = 0.f;
    bool dragging_scrollbar = false;
    bool hovered_scrollbar = false;
    int hovered_card = -1;
    int hovered_action = -1;
    int hovered_dialog_btn = -1;

    ConfirmKind confirm = ConfirmKind::None;
    std::string confirm_target_id;
    std::string confirm_target_label;

    logic::RestoreEnv env{};
    logic::RestoreGateResult load_gate{};
    logic::NativeSaveEnv save_env{};
    logic::NativeSaveGateResult save_gate{};
    logic::AutoSaveScheduler autosave_sched{};
    logic::DoubleClickTracker dbl_click{};

    PendingSaveJob pending_save{};
    float hotload_wait_sec = 0.f;
    float env_probe_accum = 0.f;

    std::unordered_map<std::string, ThumbCacheEntry> thumb_cache;
    // Snapshot of resolved texture handles for pure read-only draw (key = slot_id).
    std::unordered_map<std::string, uint64_t> draw_thumbs;
};

SaveSlotsState& mod() {
    static SaveSlotsState s;
    return s;
}

std::string resolve_area_name_locked(const SaveSlotsState& s, uint32_t mapjump_id, bool slot_is_torna,
                                     const std::string& cached) {
    const bool cur_ira = bridge().is_ira.load(std::memory_order_relaxed);
    if (slot_is_torna) {
        return !cached.empty() ? cached : "黄金之国伊拉";
    }
    // Base Game slot: bf2savefile.sav+0x14 is a SYS_MapJumpList / SYS_MapJumpEvList row ID.
    if (!cur_ira && mapjump_id != 0u && s.deps.resolve_mapjump_name) {
        std::string resolved = s.deps.resolve_mapjump_name(mapjump_id);
        if (!resolved.empty()) return resolved;
    }
    if (!cached.empty()) return cached;
    if (mapjump_id != 0u) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "区域 #%u", mapjump_id);
        return buf;
    }
    return {};
}

std::vector<logic::SlotEntry>& active_list_locked(SaveSlotsState& s) {
    if (s.pane == SubPane::Manual) return s.manual_slots;
    if (s.pane == SubPane::AutoSave) return s.auto_slots;
    return s.backup_slots;
}

const std::vector<logic::SlotEntry>& active_list_const(const SaveSlotsState& s) {
    if (s.pane == SubPane::Manual) return s.manual_slots;
    if (s.pane == SubPane::AutoSave) return s.auto_slots;
    return s.backup_slots;
}

void clamp_selection_locked(SaveSlotsState& s, int pane_i) {
    const auto& vec = (pane_i == 0) ? s.manual_slots : (pane_i == 1 ? s.auto_slots : s.backup_slots);
    const int n = static_cast<int>(vec.size());
    if (n <= 0) {
        s.selected_idx[pane_i] = 0;
        s.scroll_top[pane_i] = 0;
        return;
    }
    s.selected_idx[pane_i] = std::clamp(s.selected_idx[pane_i], 0, n - 1);
    const int max_top = (std::max)(0, n - kVisibleCards);
    if (s.selected_idx[pane_i] < s.scroll_top[pane_i]) {
        s.scroll_top[pane_i] = s.selected_idx[pane_i];
    } else if (s.selected_idx[pane_i] >= s.scroll_top[pane_i] + kVisibleCards) {
        s.scroll_top[pane_i] = s.selected_idx[pane_i] - kVisibleCards + 1;
    }
    s.scroll_top[pane_i] = std::clamp(s.scroll_top[pane_i], 0, max_top);
}

void invalidate_thumb_locked(SaveSlotsState& s, const std::string& slot_id) {
    auto it = s.thumb_cache.find(slot_id);
    if (it != s.thumb_cache.end()) {
        if (it->second.tex != 0) {
            nxrt::play::destroy_hud_texture(it->second.tex);
        }
        s.thumb_cache.erase(it);
    }
    s.draw_thumbs.erase(slot_id);
}

void destroy_all_thumbs_locked(SaveSlotsState& s) {
    for (auto& kv : s.thumb_cache) {
        if (kv.second.tex != 0) {
            nxrt::play::destroy_hud_texture(kv.second.tex);
        }
    }
    s.thumb_cache.clear();
    s.draw_thumbs.clear();
}

void refresh_paths_locked(SaveSlotsState& s) {
    std::string sr = nxrt::services::save_dir();
    if (sr.empty()) sr = nxrt::config_get_str("fs", "save_dir", "work/save");
    s.save_root = logic::u8_to_path(sr);
    s.slots_root = logic::slots_root_for(s.save_root);
    s.backups_root = logic::backups_root_for(s.save_root);
}

bool write_slots_index_locked(const SaveSlotsState& s, std::string* out_err = nullptr) {
    std::error_code ec;
    stdfs::create_directories(s.slots_root, ec);
    if (ec) {
        if (out_err) *out_err = ec.message();
        return false;
    }
    std::vector<logic::SlotEntry> all;
    all.reserve(s.manual_slots.size() + s.auto_slots.size());
    for (const auto& e : s.manual_slots) all.push_back(e);
    for (const auto& e : s.auto_slots) all.push_back(e);

    const stdfs::path idx = s.slots_root / "slots.json";
    const stdfs::path tmp = s.slots_root / "slots.json.tmp";
    const std::string body = logic::serialize_slots_index_json(all);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (out_err) *out_err = "无法写入 slots.json.tmp";
            return false;
        }
        out.write(body.data(), static_cast<std::streamsize>(body.size()));
        if (!out) {
            if (out_err) *out_err = "写入 slots.json.tmp 失败";
            return false;
        }
    }
    if (!logic::atomic_replace_file(tmp, idx, out_err)) {
        stdfs::remove(tmp, ec);
        return false;
    }
    stdfs::remove(tmp, ec);
    return true;
}

void apply_live_torna_to_preview(const LiveTornaSnapshot& snap, logic::SavePreview& dst) {
    if (!snap.valid) return;
    dst.party_groups = snap.party_groups;
    for (size_t i = 0; i < 3u; ++i) dst.party_drivers[i] = snap.party_groups[i].driver_id;
    dst.gold = snap.gold;
    dst.playtime_sec = snap.playtime_sec;
    dst.lead_level = snap.lead_level;
    dst.ng_plus = snap.ng_plus;
    if (snap.chapter > 0u) dst.chapter = snap.chapter;
    if (snap.map_id > 0u) dst.map_id = snap.map_id;
}

void refresh_slots_locked(SaveSlotsState& s) {
    refresh_paths_locked(s);

    std::unordered_map<std::string, logic::ParsedSlotMeta> meta_map;
    {
        std::ifstream in(s.slots_root / "slots.json", std::ios::binary);
        if (in) {
            std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            for (auto& m : logic::parse_slots_index_json(json)) {
                meta_map[m.id] = std::move(m);
            }
        }
    }

    const bool cur_ira = bridge().is_ira.load(std::memory_order_relaxed);
    LiveTornaSnapshot live_torna{};
    if (cur_ira) {
        std::lock_guard<std::mutex> llk(bridge().live_mu);
        live_torna = bridge().live_torna;
    }
    const stdfs::path active_ira_file =
        (cur_ira && live_torna.valid) ? logic::find_save_file_in_tree(s.save_root, "irasavefile.sav") : stdfs::path{};
    bool index_dirty = false;

    auto populate_slot = [&](logic::SlotEntry& e, bool is_auto, int idx_1based) {
        std::error_code ec;
        const stdfs::path dir = s.slots_root / logic::u8_to_path(e.id);
        e.is_autosave = is_auto;
        e.is_backup = false;
        if (stdfs::is_directory(dir, ec)) {
            e.preview = logic::inspect_save_tree(dir);
            e.occupied = (e.preview.total_bytes > 0);
            e.has_thumb = stdfs::is_regular_file(dir / "thumb.png", ec);
        }
        auto it = meta_map.find(e.id);
        if (it != meta_map.end()) {
            if (!it->second.label.empty()) e.label = it->second.label;
            e.is_torna = it->second.is_torna || (!e.preview.has_base && e.preview.has_torna);
            e.area_name = resolve_area_name_locked(s, e.preview.map_id, e.is_torna, it->second.area_name);
            e.trigger_reason = it->second.trigger_reason;
            e.updated_at = it->second.updated_at;
            e.locked = it->second.locked;

            if (e.is_torna) {
                // Restore cached Torna party & stats (irasavefile.sav is compressed on disk).
                if (it->second.has_party) {
                    e.preview.party_groups = it->second.party_groups;
                    for (size_t k = 0; k < 3u; ++k) e.preview.party_drivers[k] = e.preview.party_groups[k].driver_id;
                }
                if (it->second.playtime_sec > 0u || it->second.lead_level > 0u || it->second.gold > 0u) {
                    e.preview.playtime_sec = it->second.playtime_sec;
                    e.preview.lead_level = it->second.lead_level;
                    e.preview.gold = it->second.gold;
                    e.preview.ng_plus = it->second.ng_plus;
                    e.preview.chapter = it->second.chapter;
                }
                // Backfill older Torna slots created before party/chapter capture if their irasavefile.sav matches active save.
                if (e.occupied && (!it->second.has_party || it->second.chapter < 11u) &&
                    cur_ira && live_torna.valid && !active_ira_file.empty()) {
                    const stdfs::path slot_ira = logic::find_save_file_in_tree(dir, "irasavefile.sav");
                    if (!slot_ira.empty() && logic::files_byte_equal(slot_ira, active_ira_file)) {
                        apply_live_torna_to_preview(live_torna, e.preview);
                        index_dirty = true;
                    }
                }
            } else if (e.occupied && !cur_ira) {
                // Persist refreshed Base Game localized mapjump area_name, verified chapter & 3-group party back to slots.json.
                if (!e.area_name.empty() && e.area_name != it->second.area_name) {
                    index_dirty = true;
                }
                if (e.preview.chapter != it->second.chapter) {
                    index_dirty = true;
                }
                if (!it->second.has_party && e.preview.party_groups[0].driver_id != 0u) {
                    index_dirty = true;
                }
            }
        } else {
            e.is_torna = (!e.preview.has_base && e.preview.has_torna);
            e.area_name = resolve_area_name_locked(s, e.preview.map_id, e.is_torna, "");
            if (e.occupied) index_dirty = true;
        }
        if (e.label.empty()) {
            char buf[32];
            std::snprintf(buf, sizeof buf, is_auto ? "自动保存 %02d" : "存档槽位 %02d", idx_1based);
            e.label = buf;
        }
        if (e.occupied && e.updated_at.empty()) {
            e.updated_at = "本地快照";
        }
    };

    s.manual_slots.clear();
    s.manual_slots.reserve(logic::kMaxManualSlots);
    for (int i = 1; i <= logic::kMaxManualSlots; ++i) {
        logic::SlotEntry e{};
        char id[24];
        std::snprintf(id, sizeof id, "slot_%02d", i);
        e.id = id;
        populate_slot(e, false, i);
        s.manual_slots.push_back(std::move(e));
    }

    s.auto_slots.clear();
    s.auto_slots.reserve(logic::kMaxAutoSlots);
    for (int i = 1; i <= logic::kMaxAutoSlots; ++i) {
        logic::SlotEntry e{};
        char id[24];
        std::snprintf(id, sizeof id, "autosave_%02d", i);
        e.id = id;
        populate_slot(e, true, i);
        s.auto_slots.push_back(std::move(e));
    }
    // Sort autosaves: occupied newest-first at top, empty slots below.
    std::stable_sort(s.auto_slots.begin(), s.auto_slots.end(), [](const logic::SlotEntry& a, const logic::SlotEntry& b) {
        if (a.occupied != b.occupied) return a.occupied > b.occupied;
        if (a.occupied && b.occupied && a.updated_at != b.updated_at) return a.updated_at > b.updated_at;
        return a.id < b.id;
    });

    s.backup_slots.clear();
    {
        std::error_code ec;
        if (stdfs::is_directory(s.backups_root, ec)) {
            for (const auto& ent : stdfs::directory_iterator(s.backups_root, ec)) {
                std::error_code e2;
                if (!ent.is_directory(e2)) continue;
                const std::string name = logic::path_to_u8(ent.path().filename());
                if (!logic::is_backup_folder_name(name)) continue;
                logic::SlotEntry b{};
                b.id = name;
                b.label = logic::format_stamp_pretty(name);
                b.updated_at = name.substr(0, (std::min)(name.size(), size_t{19}));
                if (b.updated_at.size() == 19) {
                    b.updated_at[10] = ' ';
                    b.updated_at[13] = ':';
                    b.updated_at[16] = ':';
                }
                b.is_backup = true;
                b.preview = logic::inspect_save_tree(ent.path());
                b.is_torna = (!b.preview.has_base && b.preview.has_torna);
                b.occupied = (b.preview.total_bytes > 0);
                b.area_name = resolve_area_name_locked(s, b.preview.map_id, b.is_torna, "");
                if (b.occupied) s.backup_slots.push_back(std::move(b));
            }
            std::sort(s.backup_slots.begin(), s.backup_slots.end(),
                      [](const logic::SlotEntry& a, const logic::SlotEntry& b) { return a.id > b.id; });
        }
    }

    for (int i = 0; i < 3; ++i) clamp_selection_locked(s, i);
    if (index_dirty) {
        write_slots_index_locked(s);
    }
}

void refresh_env_locked(SaveSlotsState& s) {
    const auto& g = bridge();
    bool commit_busy = false, dirty_work = false;
    logic::probe_save_dir_activity(s.save_root, &commit_busy, &dirty_work);

    s.env.in_battle = g.in_battle.load(std::memory_order_relaxed);
    s.env.in_event = g.in_event.load(std::memory_order_relaxed);
    s.env.merc_assault = g.merc_assault.load(std::memory_order_relaxed);
    s.env.on_title_screen = g.in_title_screen.load(std::memory_order_acquire);
    s.env.save_task_busy = g.save_task_busy.load(std::memory_order_relaxed) || s.pending_save.active;
    s.env.has_commit_or_journal = commit_busy;
    s.env.has_dirty_work_files = dirty_work;
    s.load_gate = logic::evaluate_restore_gate(s.env);

    s.save_env.field_ready = g.field_ready.load(std::memory_order_relaxed);
    s.save_env.has_map = (g.live_map_id.load(std::memory_order_relaxed) != 0u);
    s.save_env.in_battle = s.env.in_battle;
    s.save_env.in_event = s.env.in_event;
    s.save_env.on_title_screen = s.env.on_title_screen;
    s.save_env.save_task_busy = s.env.save_task_busy;
    s.save_gate = logic::evaluate_native_save_gate(s.save_env);
}

void ensure_visible_thumbs_loaded_locked(SaveSlotsState& s) {
    if (s.pane == SubPane::Backups) return;
    const auto& vec = active_list_const(s);
    const int pi = static_cast<int>(s.pane);
    const int start = (std::max)(0, s.scroll_top[pi]);
    const int end = (std::min)(static_cast<int>(vec.size()), start + kVisibleCards + 1);

    for (int i = start; i < end; ++i) {
        const auto& slot = vec[static_cast<size_t>(i)];
        if (!slot.occupied || !slot.has_thumb) continue;
        auto& entry = s.thumb_cache[slot.id];
        if (entry.tried) continue;
        entry.tried = true;

        const stdfs::path p = s.slots_root / logic::u8_to_path(slot.id) / "thumb.png";
        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        if (nxrt::gfx::load_png_rgba(logic::path_to_u8(p), &rgba, &w, &h) && w > 0 && h > 0 &&
            rgba.size() == static_cast<size_t>(w) * h * 4u) {
            const uint64_t hnd = nxrt::play::create_hud_texture_rgba8(w, h, rgba.data(), rgba.size());
            if (hnd != 0) {
                entry.tex = hnd;
                entry.w = w;
                entry.h = h;
                s.draw_thumbs[slot.id] = hnd;
            }
        }
    }
}

void capture_thumb_into_job(PendingSaveJob& job) {
    if (job.thumb_ready) return;
    std::vector<uint8_t> clean;
    uint32_t cw = 0, ch = 0;
    uint64_t gen = 0;
    if (xc2::ui::copy_latest_clean_frame(&clean, &cw, &ch, &gen) &&
        gen >= job.want_thumb_gen && cw >= 16 && ch >= 16) {
        if (logic::downsample_rgba8_16x9(clean.data(), cw, ch, logic::kThumbW, logic::kThumbH, &job.thumb_rgba)) {
            job.thumb_ready = true;
        }
    }
}

// Writes the finalized snapshot + thumbnail + slots.json from <save_dir> into `slot_id`.
bool finalize_slot_snapshot_locked(SaveSlotsState& s, const std::string& slot_id, const std::string& label,
                                   bool is_autosave, const std::string& trigger_reason,
                                   const std::vector<uint8_t>* opt_thumb, std::string* out_err) {
    if (!logic::is_valid_slot_id(slot_id)) {
        if (out_err) *out_err = "无效槽位 ID";
        return false;
    }
    const stdfs::path dst = s.slots_root / logic::u8_to_path(slot_id);
    if (!logic::snapshot_save_tree_atomic(s.save_root, dst, out_err)) {
        return false;
    }

    bool wrote_thumb = false;
    if (opt_thumb && opt_thumb->size() == static_cast<size_t>(logic::kThumbW) * logic::kThumbH * 4u) {
        const stdfs::path tp = dst / "thumb.png";
        wrote_thumb = nxrt::gfx::save_png_rgba(logic::path_to_u8(tp), opt_thumb->data(),
                                               logic::kThumbW, logic::kThumbH);
    }

    const bool cur_ira = bridge().is_ira.load(std::memory_order_relaxed);
    const uint32_t live_map = bridge().live_map_id.load(std::memory_order_relaxed);
    LiveTornaSnapshot live_torna{};
    if (cur_ira) {
        std::lock_guard<std::mutex> llk(bridge().live_mu);
        live_torna = bridge().live_torna;
    }
    std::string live_area;
    if (live_map != 0u && s.deps.resolve_map_name) {
        live_area = s.deps.resolve_map_name(live_map);
    }

    auto& vec = is_autosave ? s.auto_slots : s.manual_slots;
    for (auto& e : vec) {
        if (e.id == slot_id) {
            e.label = label.empty() ? e.label : label;
            e.updated_at = now_pretty_stamp();
            e.trigger_reason = trigger_reason;
            e.is_autosave = is_autosave;
            e.is_torna = cur_ira;
            e.occupied = true;
            e.has_thumb = wrote_thumb;
            e.preview = logic::inspect_save_tree(dst);
            if (cur_ira && live_torna.valid) {
                apply_live_torna_to_preview(live_torna, e.preview);
            }
            e.area_name = !live_area.empty()
                ? live_area
                : resolve_area_name_locked(s, e.preview.map_id, e.is_torna, "");
            break;
        }
    }

    std::string jerr;
    write_slots_index_locked(s, &jerr);
    invalidate_thumb_locked(s, slot_id);
    refresh_slots_locked(s);
    s.autosave_sched.notify_saved();
    NXLOG_I(kTag, "saved slot '%s' (auto=%d, thumb=%d, map=%u)", slot_id.c_str(), is_autosave ? 1 : 0,
            wrote_thumb ? 1 : 0, s.deps.main_base ? bridge().live_map_id.load(std::memory_order_relaxed) : 0u);
    return true;
}

// Starts a native async save (or disk-snapshot fallback when on Title Screen).
void start_save_to_slot_locked(SaveSlotsState& s, const std::string& slot_id, const std::string& label,
                               bool is_autosave, const std::string& trigger_reason) {
    if (s.pending_save.active) {
        xc2::ui::push_toast("正在保存中", "请等待当前保存任务完成", 0xF5B942FFu, 2.5f);
        return;
    }
    refresh_env_locked(s);

    // On Title Screen (manual save only): directly snapshot the existing disk <save_dir> as a backup copy.
    if (!is_autosave && s.save_env.on_title_screen) {
        if (s.env.has_commit_or_journal || s.env.has_dirty_work_files) {
            xc2::ui::push_toast("无法备份", "检测到存档目录正在写入，请稍候", 0xF5B942FFu, 3.0f);
            return;
        }
        std::string err;
        if (finalize_slot_snapshot_locked(s, slot_id, label, false, "标题备份", nullptr, &err)) {
            xc2::ui::push_toast("已备份磁盘存档", label + "（标题画面快照）", 0x5CE1E6FFu, 3.0f);
        } else {
            xc2::ui::push_toast("备份失败", err, 0xFF6B6BFFu, 4.0f);
        }
        return;
    }

    if (!s.save_gate.allowed) {
        if (!is_autosave) {
            xc2::ui::push_toast("当前无法保存", s.save_gate.reason, 0xF5B942FFu, 3.2f);
        }
        return;
    }

    PendingSaveJob job{};
    job.active = true;
    job.is_autosave = is_autosave;
    job.slot_id = slot_id;
    job.label = label;
    job.trigger_reason = trigger_reason;
    job.elapsed_sec = 0.f;

    if (is_autosave) {
        // Ask Quick Hub to grab a brand-new clean frame (generation >= want_thumb_gen) while native save runs.
        job.want_thumb_gen = xc2::ui::request_clean_frame_capture();
    } else {
        // Manual save while Quick Hub is open: clean frame was ALREADY captured right before F2 drew!
        job.want_thumb_gen = 0;
        capture_thumb_into_job(job);
    }

    s.pending_save = std::move(job);
    s.pending_save.native_dispatched = true;
    bridge().native_save_phase.store(static_cast<int>(NativeSavePhase::Requested), std::memory_order_release);

    if (!is_autosave) {
        xc2::ui::push_toast("正在保存...", label + "（写入原生存档与缩略图）", 0x62E2F5FFu, 2.2f);
    }
}

void execute_hot_load_locked(SaveSlotsState& s, const std::string& id, const std::string& label,
                             bool is_backup, bool slot_is_torna) {
    refresh_env_locked(s);
    if (!s.load_gate.allowed) {
        xc2::ui::push_toast("当前无法载入", s.load_gate.reason, 0xF5B942FFu, 3.5f);
        return;
    }
    if (bridge().hotload_phase.load(std::memory_order_acquire) != static_cast<int>(HotLoadPhase::Idle)) {
        xc2::ui::push_toast("载入进行中", "请等待当前读档流程完成", 0xF5B942FFu, 2.5f);
        return;
    }

    const stdfs::path src = (is_backup ? s.backups_root : s.slots_root) / logic::u8_to_path(id);
    const logic::SavePreview prev = logic::inspect_save_tree(src);
    if (prev.total_bytes == 0) {
        xc2::ui::push_toast("载入失败", "目标槽位中未找到有效存档文件", 0xFF6B6BFFu, 3.5f);
        return;
    }

    const bool cur_ira = bridge().is_ira.load(std::memory_order_relaxed);
    const bool want_torna = is_backup
        ? ((!prev.has_base && prev.has_torna) ? true : (cur_ira && prev.has_torna))
        : slot_is_torna;
    if (want_torna && !prev.has_torna) {
        xc2::ui::push_toast("无法载入黄金之国存档", "该槽位不包含 irasavefile.sav", 0xFF6B6BFFu, 3.5f);
        return;
    }
    if (!want_torna && !prev.has_base) {
        xc2::ui::push_toast("无法载入本篇存档", "该槽位不包含 bf2savefile.sav", 0xFF6B6BFFu, 3.5f);
        return;
    }

    std::string safety_name;
    std::string err;
    if (!logic::restore_save_tree_safe(src, s.save_root, s.backups_root, now_folder_stamp(), &safety_name, &err)) {
        xc2::ui::push_toast("载入失败", err, 0xFF6B6BFFu, 4.0f);
        NXLOG_W(kTag, "restore_save_tree_safe failed for '%s': %s", id.c_str(), err.c_str());
        return;
    }

    refresh_slots_locked(s);
    const bool on_title = s.env.on_title_screen;
    const bool armed = bridge().armed.load(std::memory_order_acquire);

    if (!armed) {
        xc2::ui::push_toast("存档已恢复至磁盘", label + "（请返回标题界面点击继续）", 0x5CE1E6FFu, 4.5f);
        return;
    }

    bridge().hotload_want_torna.store(want_torna, std::memory_order_release);
    bridge().hotload_did_switch.store(false, std::memory_order_release);
    bridge().hotload_phase.store(
        static_cast<int>(on_title ? HotLoadPhase::TriggerTitleReload : HotLoadPhase::TriggerReturnTitle),
        std::memory_order_release);
    s.hotload_wait_sec = 0.f;

    // Close Quick Hub immediately so the player sees the clean fade & reload transition.
    xc2::ui::close_quick_hub();
    const bool cross_mode = (cur_ira != want_torna);
    const std::string sub = cross_mode
        ? (label + (want_torna ? "（自动切换至黄金之国并载入）" : "（自动切换至本篇并载入）"))
        : (label + "（已备份原进度，正在自动载入）");
    xc2::ui::push_toast("正在载入存档...", sub, want_torna ? 0xF5B942FFu : 0x5CE1E6FFu, 3.8f);
    NXLOG_I(kTag, "hot-load started for '%s' (on_title=%d, cur_ira=%d, want_torna=%d, safety=%s)",
            id.c_str(), on_title ? 1 : 0, cur_ira ? 1 : 0, want_torna ? 1 : 0, safety_name.c_str());
}

void delete_slot_locked(SaveSlotsState& s, const std::string& slot_id, bool is_autosave) {
    auto& vec = is_autosave ? s.auto_slots : s.manual_slots;
    for (const auto& e : vec) {
        if (e.id == slot_id && e.locked) {
            xc2::ui::push_toast("槽位已锁定", "请先按 [L] 解锁后再删除", 0xF5B942FFu, 3.0f);
            return;
        }
    }
    if (!logic::is_valid_slot_id(slot_id)) return;
    const stdfs::path target = s.slots_root / logic::u8_to_path(slot_id);
    if (logic::paths_overlap(target, s.save_root)) return;
    std::error_code ec;
    stdfs::remove_all(target, ec);
    if (ec) {
        xc2::ui::push_toast("删除失败", ec.message(), 0xFF6B6BFFu, 3.5f);
        return;
    }
    for (auto& e : vec) {
        if (e.id == slot_id) {
            e.occupied = false;
            e.has_thumb = false;
            e.locked = false;
            e.updated_at.clear();
            e.area_name.clear();
            e.trigger_reason.clear();
            e.preview = {};
            break;
        }
    }
    write_slots_index_locked(s);
    invalidate_thumb_locked(s, slot_id);
    refresh_slots_locked(s);
    xc2::ui::push_toast("已删除存档槽位", slot_id, 0x94A3B8FFu, 2.5f);
}

void toggle_lock_locked(SaveSlotsState& s) {
    if (s.pane == SubPane::Backups) return;
    auto& vec = active_list_locked(s);
    const int idx = s.selected_idx[static_cast<int>(s.pane)];
    if (idx < 0 || idx >= static_cast<int>(vec.size())) return;
    auto& e = vec[static_cast<size_t>(idx)];
    if (!e.occupied) return;
    e.locked = !e.locked;
    write_slots_index_locked(s);
    xc2::ui::push_toast(e.locked ? "已锁定存档槽位" : "已解锁存档槽位",
                        e.label + (e.locked ? "（防止误覆盖或删除）" : "（可重新覆盖或删除）"),
                        e.locked ? 0xF5B942FFu : 0x5CE1E6FFu, 2.4f);
}

std::string pick_next_autosave_slot_locked(const SaveSlotsState& s) {
    // 1. Prefer the first unoccupied autosave slot (autosave_01..05).
    for (int i = 1; i <= logic::kMaxAutoSlots; ++i) {
        char id[24];
        std::snprintf(id, sizeof id, "autosave_%02d", i);
        bool occupied = false;
        for (const auto& e : s.auto_slots) {
            if (e.id == id) {
                occupied = e.occupied;
                break;
            }
        }
        if (!occupied) return id;
    }
    // 2. Otherwise overwrite the oldest UNLOCKED autosave slot.
    const logic::SlotEntry* oldest = nullptr;
    for (const auto& e : s.auto_slots) {
        if (e.locked) continue;
        if (!oldest || e.updated_at < oldest->updated_at) {
            oldest = &e;
        }
    }
    return oldest ? oldest->id : std::string{};
}

void trigger_action_for_selected_locked(SaveSlotsState& s, int act_idx) {
    const int pi = static_cast<int>(s.pane);
    const auto& vec = active_list_const(s);
    const bool has_sel = (!vec.empty() && s.selected_idx[pi] >= 0 &&
                          s.selected_idx[pi] < static_cast<int>(vec.size()));
    const logic::SlotEntry* sel = has_sel ? &vec[static_cast<size_t>(s.selected_idx[pi])] : nullptr;

    if (s.pane == SubPane::Manual) {
        if (act_idx == 0 && sel) {
            // New / Overwrite manual slot.
            if (sel->occupied && sel->locked) {
                xc2::ui::push_toast("槽位已锁定", "请先按 [L] 解锁后再覆盖", 0xF5B942FFu, 3.0f);
                return;
            }
            if (!sel->occupied) {
                start_save_to_slot_locked(s, sel->id, sel->label, false, "");
            } else {
                s.confirm = ConfirmKind::OverwriteManual;
                s.confirm_target_id = sel->id;
                s.confirm_target_label = sel->label;
            }
        } else if (act_idx == 1 && sel && sel->occupied) {
            s.confirm = ConfirmKind::LoadSlot;
            s.confirm_target_id = sel->id;
            s.confirm_target_label = sel->label;
        } else if (act_idx == 2 && sel && sel->occupied) {
            toggle_lock_locked(s);
        } else if (act_idx == 3 && sel && sel->occupied) {
            if (sel->locked) {
                xc2::ui::push_toast("槽位已锁定", "请先按 [L] 解锁后再删除", 0xF5B942FFu, 3.0f);
                return;
            }
            s.confirm = ConfirmKind::DeleteSlot;
            s.confirm_target_id = sel->id;
            s.confirm_target_label = sel->label;
        }
    } else if (s.pane == SubPane::AutoSave) {
        if (act_idx == 0 && sel && sel->occupied) {
            s.confirm = ConfirmKind::LoadSlot;
            s.confirm_target_id = sel->id;
            s.confirm_target_label = sel->label;
        } else if (act_idx == 1 && sel && sel->occupied) {
            toggle_lock_locked(s);
        } else if (act_idx == 2 && sel && sel->occupied) {
            if (sel->locked) {
                xc2::ui::push_toast("槽位已锁定", "请先按 [L] 解锁后再删除", 0xF5B942FFu, 3.0f);
                return;
            }
            s.confirm = ConfirmKind::DeleteSlot;
            s.confirm_target_id = sel->id;
            s.confirm_target_label = sel->label;
        }
    } else {
        // Backups pane: Load backup OR create quick backup of current disk save into first free manual slot.
        if (act_idx == 0 && sel && sel->occupied) {
            s.confirm = ConfirmKind::LoadSlot;
            s.confirm_target_id = sel->id;
            s.confirm_target_label = sel->label;
        } else if (act_idx == 1) {
            refresh_slots_locked(s);
            xc2::ui::push_toast("已刷新历史备份", "共 " + std::to_string(s.backup_slots.size()) + " 份记录",
                                0x5CE1E6FFu, 2.0f);
        }
    }
}

void on_open_module() {
    auto& s = mod();
    std::lock_guard<std::mutex> lk(s.mu);
    s.confirm = ConfirmKind::None;
    s.wheel_accum = 0.f;
    s.dragging_scrollbar = false;
    s.hovered_scrollbar = false;
    s.hovered_dialog_btn = -1;
    s.dbl_click.reset();
    refresh_slots_locked(s);
    refresh_env_locked(s);
    ensure_visible_thumbs_loaded_locked(s);
}

void on_close_module() {
    auto& s = mod();
    std::lock_guard<std::mutex> lk(s.mu);
    s.confirm = ConfirmKind::None;
    s.wheel_accum = 0.f;
    s.dragging_scrollbar = false;
    s.hovered_scrollbar = false;
    s.hovered_dialog_btn = -1;
    s.dbl_click.reset();
}

void on_tick_module(float dt_sec, bool hub_open) {
    auto& s = mod();
    std::lock_guard<std::mutex> lk(s.mu);
    const float dt = std::clamp(dt_sec, 0.f, 0.25f);

    if (s.save_root.empty()) {
        refresh_paths_locked(s);
        refresh_slots_locked(s);
    }

    // 1. Poll pending native async save finalization.
    if (s.pending_save.active) {
        s.pending_save.elapsed_sec += dt;
        // For autosave, capture the clean frame once ready.
        if (!s.pending_save.thumb_ready) {
            capture_thumb_into_job(s.pending_save);
        }
        const int ph = bridge().native_save_phase.load(std::memory_order_acquire);
        if (ph == static_cast<int>(NativeSavePhase::GuestDone)) {
            bool commit_busy = false, dirty_work = false;
            logic::probe_save_dir_activity(s.save_root, &commit_busy, &dirty_work);
            if (!commit_busy && !dirty_work) {
                std::string err;
                const bool ok = finalize_slot_snapshot_locked(
                    s, s.pending_save.slot_id, s.pending_save.label, s.pending_save.is_autosave,
                    s.pending_save.trigger_reason,
                    s.pending_save.thumb_ready ? &s.pending_save.thumb_rgba : nullptr, &err);
                const std::string lbl = s.pending_save.label;
                const std::string reason = s.pending_save.trigger_reason;
                const bool was_auto = s.pending_save.is_autosave;
                s.pending_save = {};
                bridge().native_save_phase.store(static_cast<int>(NativeSavePhase::Idle), std::memory_order_release);
                if (ok) {
                    if (was_auto) {
                        xc2::ui::push_toast("自动保存完成", reason + " · " + lbl, 0x38BDF8FFu, 2.8f);
                    } else {
                        xc2::ui::push_toast("保存成功", lbl + "（原生存档 + 场景缩略图）", 0x34D399FFu, 3.0f);
                    }
                } else {
                    xc2::ui::push_toast("快照写入失败", err, 0xFF6B6BFFu, 4.0f);
                }
            }
        } else if (ph == static_cast<int>(NativeSavePhase::Failed) || s.pending_save.elapsed_sec > 15.0f) {
            const bool was_auto = s.pending_save.is_autosave;
            s.pending_save = {};
            bridge().native_save_phase.store(static_cast<int>(NativeSavePhase::Idle), std::memory_order_release);
            if (!was_auto) {
                xc2::ui::push_toast("原生保存失败", "当前游戏状态拒绝存盘或等待超时", 0xFF6B6BFFu, 3.8f);
            }
        }
    }

    // 2. Poll Hot-Load completion / failure feedback.
    const int lph = bridge().hotload_phase.load(std::memory_order_acquire);
    if (lph == static_cast<int>(HotLoadPhase::Completed)) {
        bridge().hotload_phase.store(static_cast<int>(HotLoadPhase::Idle), std::memory_order_release);
        s.hotload_wait_sec = 0.f;
        s.autosave_sched.notify_saved();  // avoid triggering autosave immediately after loading
    } else if (lph == static_cast<int>(HotLoadPhase::Failed)) {
        bridge().hotload_phase.store(static_cast<int>(HotLoadPhase::Idle), std::memory_order_release);
        s.hotload_wait_sec = 0.f;
        xc2::ui::push_toast("存档已写回磁盘", "未能自动跳转，请手动返回标题界面点击「继续」", 0xF5B942FFu, 5.0f);
    } else if (lph != static_cast<int>(HotLoadPhase::Idle)) {
        s.hotload_wait_sec += dt;
        if (s.hotload_wait_sec > 25.0f) {
            bridge().hotload_phase.store(static_cast<int>(HotLoadPhase::Idle), std::memory_order_release);
            s.hotload_wait_sec = 0.f;
            xc2::ui::push_toast("读档等待超时", "目标存档已写入磁盘，返回标题后即可继续", 0xF5B942FFu, 4.5f);
        }
    }

    // 3. Background Auto-Save scheduler (only while Hub closed, game idle & armed).
    if (!hub_open && !s.pending_save.active &&
        lph == static_cast<int>(HotLoadPhase::Idle) &&
        bridge().armed.load(std::memory_order_acquire)) {
        const auto& g = bridge();
        const uint32_t map_id = g.live_map_id.load(std::memory_order_relaxed);
        logic::NativeSaveEnv nenv{};
        nenv.field_ready = g.field_ready.load(std::memory_order_relaxed);
        nenv.has_map = (map_id != 0u);
        nenv.in_battle = g.in_battle.load(std::memory_order_relaxed);
        nenv.in_event = g.in_event.load(std::memory_order_relaxed);
        nenv.on_title_screen = g.in_title_screen.load(std::memory_order_acquire);
        nenv.save_task_busy = g.save_task_busy.load(std::memory_order_relaxed);
        const bool safe_now = logic::evaluate_native_save_gate(nenv).allowed;

        const logic::AutoSaveReason reason = s.autosave_sched.update(safe_now, nenv.in_battle, map_id, dt);
        if (reason != logic::AutoSaveReason::None) {
            const std::string slot_id = pick_next_autosave_slot_locked(s);
            if (!slot_id.empty()) {
                std::string label = "自动保存";
                for (const auto& e : s.auto_slots) {
                    if (e.id == slot_id) {
                        label = e.label;
                        break;
                    }
                }
                start_save_to_slot_locked(s, slot_id, label, true, logic::autosave_reason_label(reason));
            }
        }
    }

    // 4. While Hub is open: periodically re-probe gate & lazy-load visible thumbnails.
    if (hub_open) {
        s.env_probe_accum += dt;
        if (s.env_probe_accum >= 0.35f) {
            s.env_probe_accum = 0.f;
            refresh_env_locked(s);
        }
        ensure_visible_thumbs_loaded_locked(s);
    }
}

bool on_input_module(const xc2::ui::HubInputEvent& ev, const nxrt::gfx::RectF& body_rect, float scale) {
    auto& s = mod();
    std::lock_guard<std::mutex> lk(s.mu);
    const ModuleLayout L = compute_layout(body_rect, scale);

    // 1. Confirmation dialog modal intercepts all input first.
    if (s.confirm != ConfirmKind::None) {
        s.dragging_scrollbar = false;
        s.hovered_scrollbar = false;
        s.hovered_dialog_btn = -1;
        if (ev.mouse_in_safe) {
            if (nxrt::gfx::point_in_rect(ev.mouse_x, ev.mouse_y, L.dialog_confirm_btn)) {
                s.hovered_dialog_btn = 0;
            } else if (nxrt::gfx::point_in_rect(ev.mouse_x, ev.mouse_y, L.dialog_cancel_btn)) {
                s.hovered_dialog_btn = 1;
            }
        }
        if (ev.cancel) {
            s.confirm = ConfirmKind::None;
            s.hovered_dialog_btn = -1;
            return true;
        }
        bool do_confirm = ev.confirm;
        if (ev.mouse_click && ev.mouse_in_safe) {
            if (nxrt::gfx::point_in_rect(ev.mouse_x, ev.mouse_y, L.dialog_confirm_btn)) {
                do_confirm = true;
            } else if (nxrt::gfx::point_in_rect(ev.mouse_x, ev.mouse_y, L.dialog_cancel_btn) ||
                       !nxrt::gfx::point_in_rect(ev.mouse_x, ev.mouse_y, L.dialog_box)) {
                s.confirm = ConfirmKind::None;
                s.hovered_dialog_btn = -1;
                return true;
            }
        }
        if (do_confirm) {
            const ConfirmKind kind = s.confirm;
            const std::string tid = s.confirm_target_id;
            const std::string tlbl = s.confirm_target_label;
            const bool is_auto = (s.pane == SubPane::AutoSave);
            const bool is_bak = (s.pane == SubPane::Backups);
            s.confirm = ConfirmKind::None;
            s.hovered_dialog_btn = -1;
            if (kind == ConfirmKind::OverwriteManual) {
                start_save_to_slot_locked(s, tid, tlbl, false, "");
            } else if (kind == ConfirmKind::LoadSlot) {
                bool target_is_torna = false;
                for (const auto& e : active_list_const(s)) {
                    if (e.id == tid) { target_is_torna = e.is_torna; break; }
                }
                execute_hot_load_locked(s, tid, tlbl, is_bak, target_is_torna);
            } else if (kind == ConfirmKind::DeleteSlot) {
                delete_slot_locked(s, tid, is_auto);
            }
            return true;
        }
        return false;
    }

    // 2. Sub-pane navigation (Left / Right or mouse click on sub-pane pills).
    if (ev.left) {
        s.pane = static_cast<SubPane>((static_cast<int>(s.pane) + 2) % 3);
        s.wheel_accum = 0.f;
        s.dragging_scrollbar = false;
        s.dbl_click.reset();
        ensure_visible_thumbs_loaded_locked(s);
    } else if (ev.right) {
        s.pane = static_cast<SubPane>((static_cast<int>(s.pane) + 1) % 3);
        s.wheel_accum = 0.f;
        s.dragging_scrollbar = false;
        s.dbl_click.reset();
        ensure_visible_thumbs_loaded_locked(s);
    }

    const int pi = static_cast<int>(s.pane);
    const auto& vec = active_list_const(s);
    const int n = static_cast<int>(vec.size());
    if (ev.up && n > 0) {
        s.selected_idx[pi] = (s.selected_idx[pi] + n - 1) % n;
        clamp_selection_locked(s, pi);
        ensure_visible_thumbs_loaded_locked(s);
    } else if (ev.down && n > 0) {
        s.selected_idx[pi] = (s.selected_idx[pi] + 1) % n;
        clamp_selection_locked(s, pi);
        ensure_visible_thumbs_loaded_locked(s);
    }

    // 2b. Mouse wheel scrolling linked directly to list viewport & scrollbar thumb.
    if (std::fabs(ev.mouse_wheel_y) > 0.001f && n > kVisibleCards) {
        const int next_top = logic::apply_wheel_scroll(s.scroll_top[pi], ev.mouse_wheel_y, kVisibleCards, n, &s.wheel_accum);
        if (next_top != s.scroll_top[pi]) {
            s.scroll_top[pi] = next_top;
            ensure_visible_thumbs_loaded_locked(s);
        }
    }

    // 3. Mouse hover, scrollbar drag & click hit-testing (strictly inside 16:9 safe_rect).
    s.hovered_card = -1;
    s.hovered_action = -1;
    s.hovered_scrollbar = false;
    if (!ev.mouse_down) s.dragging_scrollbar = false;

    if (ev.mouse_in_safe) {
        if (n > kVisibleCards) {
            if (nxrt::gfx::point_in_rect(ev.mouse_x, ev.mouse_y, L.scrollbar_hit_rect)) {
                s.hovered_scrollbar = true;
                if (ev.mouse_click) {
                    s.dragging_scrollbar = true;
                }
            }
            if (s.dragging_scrollbar && ev.mouse_down) {
                const int next_top = logic::scroll_top_from_rail_y(
                    ev.mouse_y, L.list_area.y, L.list_area.h, kVisibleCards, n);
                if (next_top != s.scroll_top[pi]) {
                    s.scroll_top[pi] = next_top;
                    ensure_visible_thumbs_loaded_locked(s);
                }
                return false;
            }
        }
        for (int i = 0; i < 3; ++i) {
            if (nxrt::gfx::point_in_rect(ev.mouse_x, ev.mouse_y, L.pane_btn[i])) {
                if (ev.mouse_click && static_cast<int>(s.pane) != i) {
                    s.pane = static_cast<SubPane>(i);
                    s.wheel_accum = 0.f;
                    s.dragging_scrollbar = false;
                    s.dbl_click.reset();
                    ensure_visible_thumbs_loaded_locked(s);
                }
            }
        }
        const int top = s.scroll_top[pi];
        for (int row = 0; row < kVisibleCards; ++row) {
            const int idx = top + row;
            if (idx >= n) break;
            if (nxrt::gfx::point_in_rect(ev.mouse_x, ev.mouse_y, L.card_rects[row])) {
                s.hovered_card = idx;
                if (ev.mouse_click) {
                    s.selected_idx[pi] = idx;
                    clamp_selection_locked(s, pi);
                    if (s.dbl_click.register_click(idx, ev.now_sec)) {
                        const auto& slot = vec[static_cast<size_t>(idx)];
                        if (slot.occupied) {
                            s.confirm = ConfirmKind::LoadSlot;
                            s.confirm_target_id = slot.id;
                            s.confirm_target_label = slot.label;
                        } else if (s.pane == SubPane::Manual) {
                            // Double-click empty manual slot -> direct new save!
                            start_save_to_slot_locked(s, slot.id, slot.label, false, "");
                        }
                    }
                }
            }
        }
        const int act_count = (s.pane == SubPane::Manual) ? 4 : (s.pane == SubPane::AutoSave ? 3 : 2);
        for (int i = 0; i < act_count; ++i) {
            if (nxrt::gfx::point_in_rect(ev.mouse_x, ev.mouse_y, L.action_btn[i])) {
                s.hovered_action = i;
                if (ev.mouse_click) {
                    trigger_action_for_selected_locked(s, i);
                }
            }
        }
    }

    // 4. Keyboard / Gamepad shortcuts.
    if (ev.confirm) {
        const bool has_sel = (n > 0 && s.selected_idx[pi] >= 0 && s.selected_idx[pi] < n);
        if (has_sel) {
            const auto& slot = vec[static_cast<size_t>(s.selected_idx[pi])];
            if (slot.occupied) {
                s.confirm = ConfirmKind::LoadSlot;
                s.confirm_target_id = slot.id;
                s.confirm_target_label = slot.label;
            } else if (s.pane == SubPane::Manual) {
                start_save_to_slot_locked(s, slot.id, slot.label, false, "");
            }
        }
    } else if (ev.action_x) {
        if (s.pane == SubPane::Manual) {
            trigger_action_for_selected_locked(s, 0);
        } else if (s.pane == SubPane::Backups) {
            trigger_action_for_selected_locked(s, 1);
        }
    } else if (ev.action_l) {
        toggle_lock_locked(s);
    } else if (ev.action_y) {
        if (s.pane == SubPane::Manual) trigger_action_for_selected_locked(s, 3);
        else if (s.pane == SubPane::AutoSave) trigger_action_for_selected_locked(s, 2);
    }
    return false;
}

// Pure read-only UI renderer. ZERO guest writes, ZERO disk I/O, ZERO state mutation.
void on_draw_module(const nxrt::gfx::CanvasBuildCtx& ctx, const nxrt::gfx::RectF& body_rect, float alpha) {
    auto& s = mod();
    SubPane pane;
    std::vector<logic::SlotEntry> vec;
    int manual_occ = 0, auto_occ = 0, backup_cnt = 0;
    int sel_idx = 0, scroll_top = 0, hov_card = -1, hov_act = -1, hov_dlg_btn = -1;
    bool hov_sb = false, drag_sb = false;
    ConfirmKind confirm = ConfirmKind::None;
    std::string confirm_label;
    logic::RestoreGateResult load_gate{};
    logic::NativeSaveGateResult save_gate{};
    bool save_busy = false;
    bool on_title = false;
    std::unordered_map<std::string, uint64_t> thumbs;

    {
        std::lock_guard<std::mutex> lk(s.mu);
        pane = s.pane;
        const int pi = static_cast<int>(pane);
        vec = active_list_const(s);
        for (const auto& e : s.manual_slots) if (e.occupied) ++manual_occ;
        for (const auto& e : s.auto_slots) if (e.occupied) ++auto_occ;
        backup_cnt = static_cast<int>(s.backup_slots.size());
        sel_idx = s.selected_idx[pi];
        scroll_top = s.scroll_top[pi];
        hov_card = s.hovered_card;
        hov_act = s.hovered_action;
        hov_dlg_btn = s.hovered_dialog_btn;
        hov_sb = s.hovered_scrollbar;
        drag_sb = s.dragging_scrollbar;
        confirm = s.confirm;
        confirm_label = s.confirm_target_label;
        load_gate = s.load_gate;
        save_gate = s.save_gate;
        save_busy = s.pending_save.active;
        on_title = s.env.on_title_screen;
        thumbs = s.draw_thumbs;
    }

    const float sc = ctx.scale;
    const ModuleLayout L = compute_layout(body_rect, sc);
    const xc2::ui::WilayAtlas* face_atlas = nullptr;
    const xc2::ui::WilayAtlas* mnu_face_atlas = nullptr;
    const xc2::ui::WilayAtlas* ira_face_atlas = nullptr;

    auto resolve_portrait_uv = [&](uint16_t char_id, xc2::ui::AtlasCellUV& out_uv) -> bool {
        if (char_id == 0u) return false;
        const int ira_cell = logic::torna_face_cell_for(char_id);
        if (ira_cell >= 0) {
            if (!ira_face_atlas) ira_face_atlas = xc2::ui::acquire_wilay("/menu/image/dlc3_btl_face.wilay");
            return xc2::ui::compute_cell_uv(ira_face_atlas, kFaceAtlasCellPx,
                                            static_cast<uint32_t>(ira_cell), 0.055f, out_uv);
        }
        const xc2::party::PortraitCellRef ref = xc2::party::portrait_for_character(char_id);
        if (ref.atlas == xc2::party::PortraitAtlasKind::FaceWilay) {
            if (!face_atlas) face_atlas = xc2::ui::acquire_wilay("/menu/image/face.wilay");
            return xc2::ui::compute_cell_uv(face_atlas, kFaceAtlasCellPx,
                                            static_cast<uint32_t>(ref.cell), 0.055f, out_uv);
        }
        if (ref.atlas == xc2::party::PortraitAtlasKind::MenuFaceWilay) {
            if (!mnu_face_atlas) mnu_face_atlas = xc2::ui::acquire_wilay("/menu/image/mnu_face.wilay");
            return xc2::ui::compute_cell_uv(mnu_face_atlas, 192u,
                                            static_cast<uint32_t>(ref.cell), 0.145f, out_uv);
        }
        return false;
    };

    // 1. Sub-pane pills.
    char pill_txt[3][64];
    std::snprintf(pill_txt[0], sizeof pill_txt[0], "手动存档 (%d/%d)", manual_occ, logic::kMaxManualSlots);
    std::snprintf(pill_txt[1], sizeof pill_txt[1], "自动保存 (%d/%d)", auto_occ, logic::kMaxAutoSlots);
    std::snprintf(pill_txt[2], sizeof pill_txt[2], "历史备份 (%d)", backup_cnt);
    for (int i = 0; i < 3; ++i) {
        const bool active = (static_cast<int>(pane) == i);
        nxrt::gfx::SdfDrawParams p{};
        p.x = L.pane_btn[i].x;
        p.y = L.pane_btn[i].y;
        p.w = L.pane_btn[i].w;
        p.h = L.pane_btn[i].h;
        p.bevel_px = 7.f * sc;
        p.border_px = active ? 1.8f * sc : 1.0f * sc;
        p.glow_softness_px = active ? 7.f * sc : 0.f;
        p.focus_t = active ? 0.45f : 0.f;
        p.alpha = alpha;
        p.fill_rgba0 = active ? 0x133852EB : 0x0A1526CC;
        p.fill_rgba1 = active ? 0x0A2135EB : 0x070E1BCC;
        p.border_rgba = active ? 0x62E2F5FF : 0x334D66AA;
        p.glow_rgba = active ? 0x38BDF844 : 0x00000000;
        ctx.emit_sdf(p);

        float tw = 0.f, th = 0.f;
        const float fsz = 17.f * sc;
        ctx.measure_text(fsz, pill_txt[i], &tw, &th);
        ctx.text_outlined(p.x + (p.w - tw) * 0.5f, p.y + (p.h - th) * 0.5f, fsz,
                          active ? 0xF0FBFFFFu : 0x94A3B8EEu, 0x020610CCu, pill_txt[i]);
    }

    // 2. Status & live gate bar.
    {
        const bool ok_green = save_busy ? false : (load_gate.allowed && (save_gate.allowed || on_title));
        const uint32_t accent = save_busy ? 0x62E2F5FFu : (ok_green ? 0x34D399FFu : 0xF5B942FFu);
        nxrt::gfx::SdfDrawParams sb{};
        sb.x = L.status_bar.x;
        sb.y = L.status_bar.y;
        sb.w = L.status_bar.w;
        sb.h = L.status_bar.h;
        sb.bevel_px = 5.f * sc;
        sb.border_px = 1.0f * sc;
        sb.alpha = alpha;
        sb.fill_rgba0 = 0x081322CCu;
        sb.fill_rgba1 = 0x060D18CCu;
        sb.border_rgba = (accent & 0xFFFFFF00u) | 0x88u;
        ctx.emit_sdf(sb);

        const char* status_msg = save_busy
            ? "正在后台执行原生保存并生成缩略图，请稍候..."
            : (load_gate.allowed ? (on_title ? load_gate.reason
                                             : (save_gate.allowed ? load_gate.reason : save_gate.reason))
                                 : load_gate.reason);
        ctx.text(sb.x + 12.f * sc, sb.y + 5.f * sc, 15.f * sc, accent, status_msg);
    }

    // 3. Modern Save Cards (4 visible at once, scrollable).
    const int total = static_cast<int>(vec.size());
    if (total == 0) {
        const float fsz = 18.f * sc;
        const char* empty_msg = "暂无历史备份记录（载入或提交存档时将自动生成安全备份）";
        float tw = 0.f, th = 0.f;
        ctx.measure_text(fsz, empty_msg, &tw, &th);
        ctx.text(L.list_area.x + (L.list_area.w - tw) * 0.5f,
                 L.list_area.y + (L.list_area.h - th) * 0.5f,
                 fsz, 0x94A3B8CCu, empty_msg);
    } else {
        for (int row = 0; row < kVisibleCards; ++row) {
            const int idx = scroll_top + row;
            if (idx >= total) break;
            const auto& slot = vec[static_cast<size_t>(idx)];
            const bool selected = (idx == sel_idx);
            const bool hovered = (idx == hov_card);
            const nxrt::gfx::RectF& cr = L.card_rects[row];

            nxrt::gfx::SdfDrawParams card{};
            card.x = cr.x;
            card.y = cr.y;
            card.w = cr.w;
            card.h = cr.h;
            card.bevel_px = 9.f * sc;
            card.border_px = selected ? 2.0f * sc : (hovered ? 1.4f * sc : 1.0f * sc);
            card.glow_softness_px = selected ? 8.f * sc : 0.f;
            card.focus_t = selected ? 0.55f : (hovered ? 0.2f : 0.f);
            card.alpha = alpha;
            card.fill_rgba0 = selected ? 0x12304AE6u : (hovered ? 0x0E2236DDu : 0x091524CCu);
            card.fill_rgba1 = selected ? 0x0A1C30E6u : 0x060E1ACCu;
            card.border_rgba = selected ? 0x62E2F5FFu : (slot.locked ? 0xF5B942BBu : 0x2B425BAAu);
            card.glow_rgba = selected ? 0x38BDF844u : 0x00000000u;
            ctx.emit_sdf(card);

            // Left 16:9 thumbnail box.
            const float pad_in = 8.f * sc;
            const float th_h = cr.h - pad_in * 2.f;
            const float th_w = th_h * (16.f / 9.f);
            const float th_x = cr.x + pad_in;
            const float th_y = cr.y + pad_in;

            uint64_t thumb_tex = 0;
            if (slot.occupied && slot.has_thumb) {
                auto it = thumbs.find(slot.id);
                if (it != thumbs.end()) thumb_tex = it->second;
            }

            if (thumb_tex != 0) {
                nxrt::gfx::SdfDrawParams tp{};
                tp.x = th_x;
                tp.y = th_y;
                tp.w = th_w;
                tp.h = th_h;
                tp.bevel_px = 6.f * sc;
                tp.border_px = selected ? 1.5f * sc : 1.0f * sc;
                tp.glow_softness_px = 0.f;
                tp.fill_rgba0 = 0xFFFFFFFFu;
                tp.fill_rgba1 = 0xFFFFFFFFu;
                tp.border_rgba = selected ? 0x62E2F5FFu : 0x3B5773CCu;
                tp.glow_rgba = 0u;
                tp.alpha = alpha;
                tp.mode = nxrt::gfx::SdfMode::ChamferTex;
                tp.u0 = 0.f; tp.v0 = 0.f; tp.u1 = 1.f; tp.v1 = 1.f;
                ctx.emit_sdf(tp, thumb_tex);
            } else {
                nxrt::gfx::SdfDrawParams ph{};
                ph.x = th_x;
                ph.y = th_y;
                ph.w = th_w;
                ph.h = th_h;
                ph.bevel_px = 6.f * sc;
                ph.border_px = 1.0f * sc;
                ph.alpha = alpha;
                ph.fill_rgba0 = slot.occupied ? 0x0B1B2ECCu : 0x060D17AAu;
                ph.fill_rgba1 = 0x050A12CCu;
                ph.border_rgba = slot.occupied ? 0x34516DAAu : 0x22334688u;
                ctx.emit_sdf(ph);

                const char* ph_txt = !slot.occupied ? "+ 空槽位"
                                                    : (slot.is_backup ? "自动备份" : "无缩略图");
                float pw = 0.f, phh = 0.f;
                const float pfsz = 14.f * sc;
                ctx.measure_text(pfsz, ph_txt, &pw, &phh);
                ctx.text(th_x + (th_w - pw) * 0.5f, th_y + (th_h - phh) * 0.5f,
                         pfsz, slot.occupied ? 0x7D97B2CCu : 0x526A82AAu, ph_txt);
            }

            // Middle metadata columns.
            const float mid_x = th_x + th_w + 14.f * sc;
            const float right_edge = cr.x + cr.w - 14.f * sc;

            // Row 1: Title + Lock badge + Chapter/NG+ badge + Trigger badge.
            const float r1_y = cr.y + 9.f * sc;
            ctx.text_outlined(mid_x, r1_y, 18.f * sc,
                              selected ? 0xFFFFFFFFu : (slot.occupied ? 0xE2F1FCFFu : 0x7A90A8CCu),
                              0x020610CCu, slot.label.c_str());

            float title_w = 0.f, title_h = 0.f;
            ctx.measure_text(18.f * sc, slot.label.c_str(), &title_w, &title_h);
            float badge_x = mid_x + title_w + 10.f * sc;

            if (slot.locked) {
                const char* lk_txt = "[已锁定]";
                ctx.text(badge_x, r1_y + 2.f * sc, 14.f * sc, 0xF5B942FFu, lk_txt);
                float bw = 0.f, bh = 0.f;
                ctx.measure_text(14.f * sc, lk_txt, &bw, &bh);
                badge_x += bw + 10.f * sc;
            }
            if (slot.occupied) {
                const bool torna_slot = slot.is_torna || (slot.preview.has_torna && !slot.preview.has_base);
                const std::string ch_str = logic::format_chapter_zh(slot.preview.chapter,
                                                                    slot.preview.ng_plus, torna_slot);
                ctx.text(badge_x, r1_y + 2.5f * sc, 14.5f * sc,
                         torna_slot ? 0xF5B942FFu : 0x62E2F5FFu, ch_str.c_str());
                float bw = 0.f, bh = 0.f;
                ctx.measure_text(14.5f * sc, ch_str.c_str(), &bw, &bh);
                badge_x += bw + 10.f * sc;
                if (!slot.trigger_reason.empty()) {
                    ctx.text(badge_x, r1_y + 2.5f * sc, 14.f * sc, 0x38BDF8EEu, slot.trigger_reason.c_str());
                    float tw = 0.f, th = 0.f;
                    ctx.measure_text(14.f * sc, slot.trigger_reason.c_str(), &tw, &th);
                    badge_x += tw + 10.f * sc;
                }
            }
            const float r1_end_x = badge_x;

            // Row 2: Localized scene / area name.
            const float r2_y = cr.y + cr.h * 0.40f;
            float r2_end_x = mid_x;
            if (slot.occupied) {
                const bool torna_slot = slot.is_torna || (slot.preview.has_torna && !slot.preview.has_base);
                const std::string scene = !slot.area_name.empty()
                    ? slot.area_name
                    : (torna_slot ? "黄金之国伊拉" : "阿伐利缇亚 / 探索区域");
                ctx.text(mid_x, r2_y, 17.f * sc, 0xD7EEFCFFu, scene.c_str());
                float sw = 0.f, sh = 0.f;
                ctx.measure_text(17.f * sc, scene.c_str(), &sw, &sh);
                r2_end_x = mid_x + sw;
            } else {
                ctx.text(mid_x, r2_y, 15.f * sc, 0x647B94CCu,
                         pane == SubPane::Manual ? "双击或按 [N / X] 直接触发原生保存并写入此槽位"
                                                 : "等待脱战 / 切图 / 定时自动保存触发");
            }

            // Row 3: Play time + Lead Level + Gold (Base Game, or Torna DLC when cached).
            const float r3_y = cr.y + cr.h - 24.f * sc;
            const bool is_torna_card = slot.is_torna || (slot.preview.has_torna && !slot.preview.has_base);
            const bool has_rich_stats =
                (!is_torna_card && slot.preview.base_header_valid) ||
                (is_torna_card && (slot.preview.playtime_sec > 0u || slot.preview.lead_level > 0u || slot.preview.gold > 0u));
            if (slot.occupied && has_rich_stats) {
                char info[128];
                const std::string pt = logic::format_playtime_hm(slot.preview.playtime_sec);
                const std::string gd = format_gold(slot.preview.gold);
                if (slot.preview.lead_level > 0) {
                    std::snprintf(info, sizeof info, "游玩 %s   Lv.%u   %s",
                                  pt.c_str(), static_cast<unsigned>(slot.preview.lead_level), gd.c_str());
                } else {
                    std::snprintf(info, sizeof info, "游玩 %s   %s", pt.c_str(), gd.c_str());
                }
                ctx.text(mid_x, r3_y, 14.f * sc, is_torna_card ? 0xF5D27AE8u : 0x9BB5CCEEu, info);
            } else if (slot.occupied) {
                const std::string sz = logic::format_bytes_short(slot.preview.total_bytes);
                const std::string sub_info = is_torna_card ? ("黄金之国伊拉 DLC 存档 · " + sz) : sz;
                ctx.text(mid_x, r3_y, 14.f * sc, is_torna_card ? 0xF5D27ACCu : 0x9BB5CCEEu, sub_info.c_str());
            }

            // Right side: Plan A horizontal 3-group active party portraits (Base Game & Torna DLC) + timestamp.
            // Each group renders Leader/Vanguard (32x32 gold chamfered frame) + up to 3 Blades / 2 Rear Guards
            // (24x24 cyan chamfered frames), right-aligned with subtle vertical dividers between groups.
            if (slot.occupied) {
                struct ResolvedGroup {
                    bool has_leader = false;
                    xc2::ui::AtlasCellUV leader_uv{};
                    xc2::ui::AtlasCellUV blade_uvs[3]{};
                    int blade_cnt = 0;
                };
                ResolvedGroup groups[3]{};
                int grp_cnt = 0;

                for (size_t gi = 0; gi < 3u; ++gi) {
                    const auto& pg = slot.preview.party_groups[gi];
                    const uint16_t leader_id = pg.driver_id ? pg.driver_id : slot.preview.party_drivers[gi];
                    if (leader_id == 0u) continue;
                    ResolvedGroup rg{};
                    rg.has_leader = resolve_portrait_uv(leader_id, rg.leader_uv);
                    for (size_t bi = 0; bi < 3u; ++bi) {
                        if (pg.blades[bi] == 0u) continue;
                        xc2::ui::AtlasCellUV buv{};
                        if (resolve_portrait_uv(pg.blades[bi], buv)) {
                            rg.blade_uvs[rg.blade_cnt++] = buv;
                        }
                    }
                    if (rg.has_leader || rg.blade_cnt > 0) {
                        groups[grp_cnt++] = rg;
                    }
                }

                if (grp_cnt > 0) {
                    // Enlarged Plan A portrait sizes (96x96 / 76x76 px at 2K) with measured anti-overlap fit.
                    constexpr float kBaseDrv = 48.f;
                    constexpr float kBaseBld = 38.f;
                    constexpr float kBaseInGap = 3.5f;
                    constexpr float kBaseBldGap = 2.5f;
                    constexpr float kBaseGrpGap = 10.f;

                    float raw_w = 0.f;
                    for (int g = 0; g < grp_cnt; ++g) {
                        if (g > 0) raw_w += kBaseGrpGap;
                        if (groups[g].has_leader) raw_w += kBaseDrv;
                        if (groups[g].blade_cnt > 0) {
                            if (groups[g].has_leader) raw_w += kBaseInGap;
                            raw_w += static_cast<float>(groups[g].blade_cnt) * kBaseBld +
                                     static_cast<float>(groups[g].blade_cnt - 1) * kBaseBldGap;
                        }
                    }
                    const float text_left_bound = (std::max)(r1_end_x, r2_end_x) + 12.f * sc;
                    const float max_avail_w = (std::max)(160.f * sc, right_edge - text_left_bound);
                    const float fit_k = (raw_w * sc > max_avail_w && raw_w > 0.f)
                                            ? std::clamp(max_avail_w / (raw_w * sc), 0.68f, 1.0f)
                                            : 1.0f;
                    const float ps = sc * fit_k;
                    const float drv_sz = kBaseDrv * ps;
                    const float bld_sz = kBaseBld * ps;
                    const float in_gap = kBaseInGap * ps;
                    const float bld_gap = kBaseBldGap * ps;
                    const float grp_gap = kBaseGrpGap * ps;
                    const float total_w = raw_w * ps;

                    float px = right_edge - total_w;
                    const float band_top = cr.y + 7.f * sc;
                    const float band_bot = r3_y - 5.f * sc;
                    const float py = band_top + (std::max)(0.f, (band_bot - band_top - drv_sz) * 0.5f);
                    const float bld_y = py + (drv_sz - bld_sz);  // crisp shared bottom baseline above timestamp
                    const uint32_t drv_border = selected ? 0xFFE082FFu : (is_torna_card ? 0xF5B942EEu : 0xF5C862DDu);
                    const uint32_t bld_border = selected ? 0x6BE7F8FFu : (is_torna_card ? 0xD9A955CCu : 0x4EAAC8CCu);

                    for (int g = 0; g < grp_cnt; ++g) {
                        if (g > 0) {
                            // Subtle vertical group separator centered inside grp_gap.
                            nxrt::gfx::SdfDrawParams sep{};
                            sep.x = px + grp_gap * 0.5f - 0.6f * sc;
                            sep.y = py + 6.f * ps;
                            sep.w = 1.2f * sc;
                            sep.h = drv_sz - 12.f * ps;
                            sep.radius_px = 0.5f * sc;
                            sep.border_px = 0.f;
                            sep.alpha = alpha * 0.65f;
                            sep.fill_rgba0 = is_torna_card ? 0xF5B94277u : 0x5CE1E677u;
                            sep.fill_rgba1 = is_torna_card ? 0xF5B94222u : 0x5CE1E622u;
                            sep.mode = nxrt::gfx::SdfMode::RoundBox;
                            ctx.emit_sdf(sep);
                            px += grp_gap;
                        }
                        if (groups[g].has_leader) {
                            nxrt::gfx::SdfDrawParams dp{};
                            dp.x = px;
                            dp.y = py;
                            dp.w = drv_sz;
                            dp.h = drv_sz;
                            dp.bevel_px = 6.f * ps;
                            dp.border_px = 1.8f * sc;
                            dp.glow_softness_px = selected ? 3.5f * sc : 0.f;
                            dp.fill_rgba0 = 0xFFFFFFFFu;
                            dp.fill_rgba1 = 0xFFFFFFFFu;
                            dp.border_rgba = drv_border;
                            dp.glow_rgba = selected ? 0xF5D27A44u : 0u;
                            dp.alpha = alpha;
                            dp.mode = nxrt::gfx::SdfMode::ChamferTex;
                            dp.u0 = groups[g].leader_uv.u0;
                            dp.v0 = groups[g].leader_uv.v0;
                            dp.u1 = groups[g].leader_uv.u1;
                            dp.v1 = groups[g].leader_uv.v1;
                            ctx.emit_sdf(dp, groups[g].leader_uv.tex_handle);
                            px += drv_sz;
                            if (groups[g].blade_cnt > 0) px += in_gap;
                        }
                        for (int b = 0; b < groups[g].blade_cnt; ++b) {
                            nxrt::gfx::SdfDrawParams bp{};
                            bp.x = px;
                            bp.y = bld_y;
                            bp.w = bld_sz;
                            bp.h = bld_sz;
                            bp.bevel_px = 5.f * ps;
                            bp.border_px = 1.4f * sc;
                            bp.glow_softness_px = 0.f;
                            bp.fill_rgba0 = 0xFFFFFFFFu;
                            bp.fill_rgba1 = 0xFFFFFFFFu;
                            bp.border_rgba = bld_border;
                            bp.glow_rgba = 0u;
                            bp.alpha = alpha;
                            bp.mode = nxrt::gfx::SdfMode::ChamferTex;
                            bp.u0 = groups[g].blade_uvs[b].u0;
                            bp.v0 = groups[g].blade_uvs[b].v0;
                            bp.u1 = groups[g].blade_uvs[b].u1;
                            bp.v1 = groups[g].blade_uvs[b].v1;
                            ctx.emit_sdf(bp, groups[g].blade_uvs[b].tex_handle);
                            px += bld_sz;
                            if (b + 1 < groups[g].blade_cnt) px += bld_gap;
                        }
                    }
                }

                if (!slot.updated_at.empty()) {
                    float tw = 0.f, th = 0.f;
                    const float tfsz = 14.f * sc;
                    ctx.measure_text(tfsz, slot.updated_at.c_str(), &tw, &th);
                    ctx.text(right_edge - tw, r3_y, tfsz, 0x8BA5BECCu, slot.updated_at.c_str());
                }
            }
        }

        // Interactive scrollbar rail on right when list exceeds visible cards (linked with mouse wheel & drag).
        if (total > kVisibleCards) {
            const bool sb_active = hov_sb || drag_sb;
            const float rail_w = sb_active ? 7.f * sc : 5.5f * sc;
            const float rail_x = L.list_area.x + L.list_area.w - rail_w - 1.f * sc;
            nxrt::gfx::SdfDrawParams rail{};
            rail.x = rail_x;
            rail.y = L.list_area.y;
            rail.w = rail_w;
            rail.h = L.list_area.h;
            rail.radius_px = rail_w * 0.5f;
            rail.border_px = 0.f;
            rail.mode = nxrt::gfx::SdfMode::RoundBox;
            rail.alpha = alpha;
            rail.fill_rgba0 = sb_active ? 0x1D334ABBu : 0x16263899u;
            rail.fill_rgba1 = sb_active ? 0x1D334ABBu : 0x16263899u;
            ctx.emit_sdf(rail);

            const float frac = static_cast<float>(kVisibleCards) / static_cast<float>(total);
            const float thumb_h = (std::min)(L.list_area.h * 0.9f, (std::max)(26.f * sc, L.list_area.h * frac));
            const float t_pos = static_cast<float>(scroll_top) / static_cast<float>(total - kVisibleCards);
            nxrt::gfx::SdfDrawParams bar = rail;
            bar.y = L.list_area.y + t_pos * (L.list_area.h - thumb_h);
            bar.h = thumb_h;
            bar.fill_rgba0 = drag_sb ? 0xA8F6FFFFu : (hov_sb ? 0x8AEFFFFFu : 0x62E2F5DDu);
            bar.fill_rgba1 = drag_sb ? 0x5CE1E6FFu : (hov_sb ? 0x4CD4F5FFu : 0x38BDF8DDu);
            ctx.emit_sdf(bar);
        }
    }

    // 4. Bottom Action Bar.
    const bool has_sel = (total > 0 && sel_idx >= 0 && sel_idx < total);
    const bool sel_occ = has_sel && vec[static_cast<size_t>(sel_idx)].occupied;
    const bool sel_locked = has_sel && vec[static_cast<size_t>(sel_idx)].locked;

    struct ActBtn {
        const char* label;
        bool enabled;
        uint32_t border_rgba;
    };
    std::vector<ActBtn> acts;
    if (pane == SubPane::Manual) {
        acts.push_back({sel_occ ? "[N/X] 覆盖保存" : "[N/X] 新建存档",
                        has_sel && !sel_locked && !save_busy && (save_gate.allowed || on_title), 0x34D399FFu});
        acts.push_back({"[A/双击] 直接载入", sel_occ && load_gate.allowed, 0x62E2F5FFu});
        acts.push_back({sel_locked ? "[L] 解锁槽位" : "[L] 锁定保护", sel_occ, 0xF5B942FFu});
        acts.push_back({"[Del/Y] 删除槽位", sel_occ && !sel_locked, 0xF87171FFu});
    } else if (pane == SubPane::AutoSave) {
        acts.push_back({"[A/双击] 直接载入", sel_occ && load_gate.allowed, 0x62E2F5FFu});
        acts.push_back({sel_locked ? "[L] 解锁槽位" : "[L] 锁定保护", sel_occ, 0xF5B942FFu});
        acts.push_back({"[Del/Y] 删除槽位", sel_occ && !sel_locked, 0xF87171FFu});
    } else {
        acts.push_back({"[A/双击] 直接载入", sel_occ && load_gate.allowed, 0x62E2F5FFu});
        acts.push_back({"[N/X] 刷新列表", true, 0x5CE1E6FFu});
    }

    for (size_t i = 0; i < acts.size() && i < 4; ++i) {
        const auto& a = acts[i];
        const bool hov = (static_cast<int>(i) == hov_act);
        nxrt::gfx::SdfDrawParams bp{};
        bp.x = L.action_btn[i].x;
        bp.y = L.action_btn[i].y;
        bp.w = L.action_btn[i].w;
        bp.h = L.action_btn[i].h;
        bp.bevel_px = 7.f * sc;
        bp.border_px = (a.enabled && hov) ? 1.8f * sc : 1.1f * sc;
        bp.alpha = alpha;
        bp.fill_rgba0 = a.enabled ? (hov ? 0x163852EEu : 0x0D2236DDu) : 0x08101A99u;
        bp.fill_rgba1 = a.enabled ? 0x081726DDu : 0x060B1299u;
        bp.border_rgba = a.enabled ? a.border_rgba : 0x2A3B4D66u;
        ctx.emit_sdf(bp);

        float tw = 0.f, th = 0.f;
        const float fsz = 16.f * sc;
        ctx.measure_text(fsz, a.label, &tw, &th);
        ctx.text(bp.x + (bp.w - tw) * 0.5f, bp.y + (bp.h - th) * 0.5f,
                 fsz, a.enabled ? 0xEFF8FFFFu : 0x5A6F8588u, a.label);
    }

    // 5. Confirmation Modal Dialog (strictly layered over background cards & text via painter's-order replay).
    if (confirm != ConfirmKind::None) {
        nxrt::gfx::SdfDrawParams scrim{};
        scrim.x = body_rect.x;
        scrim.y = body_rect.y;
        scrim.w = body_rect.w;
        scrim.h = body_rect.h;
        scrim.radius_px = 10.f * sc;
        scrim.border_px = 0.f;
        scrim.mode = nxrt::gfx::SdfMode::RoundBox;
        scrim.alpha = alpha;
        scrim.fill_rgba0 = 0x030812D2u;
        scrim.fill_rgba1 = 0x02050CDCu;
        ctx.emit_sdf(scrim);

        const uint32_t modal_accent = (confirm == ConfirmKind::DeleteSlot) ? 0xF87171FFu : 0x62E2F5FFu;
        const uint32_t modal_glow = (confirm == ConfirmKind::DeleteSlot) ? 0xF8717155u : 0x38BDF855u;

        nxrt::gfx::SdfDrawParams dlg{};
        dlg.x = L.dialog_box.x;
        dlg.y = L.dialog_box.y;
        dlg.w = L.dialog_box.w;
        dlg.h = L.dialog_box.h;
        dlg.bevel_px = 14.f * sc;
        dlg.border_px = 2.0f * sc;
        dlg.glow_softness_px = 14.f * sc;
        dlg.focus_t = 0.40f;
        dlg.alpha = alpha;
        dlg.fill_rgba0 = 0x0D2238F7u;
        dlg.fill_rgba1 = 0x06111FF9u;
        dlg.border_rgba = modal_accent;
        dlg.glow_rgba = modal_glow;
        ctx.emit_sdf(dlg);

        // Subtle ConduitRT top accent bar inside modal dialog.
        nxrt::gfx::SdfDrawParams accent_bar{};
        accent_bar.x = dlg.x + 22.f * sc;
        accent_bar.y = dlg.y + 49.f * sc;
        accent_bar.w = dlg.w - 44.f * sc;
        accent_bar.h = 1.4f * sc;
        accent_bar.radius_px = 0.7f * sc;
        accent_bar.border_px = 0.f;
        accent_bar.alpha = alpha * 0.65f;
        accent_bar.fill_rgba0 = modal_accent;
        accent_bar.fill_rgba1 = (modal_accent & 0xFFFFFF00u) | 0x22u;
        accent_bar.mode = nxrt::gfx::SdfMode::RoundBox;
        ctx.emit_sdf(accent_bar);

        const char* heading = (confirm == ConfirmKind::OverwriteManual) ? "确认覆盖存档？"
                            : (confirm == ConfirmKind::LoadSlot)        ? "确认载入此存档？"
                                                                        : "确认删除此槽位？";
        const std::string detail = (confirm == ConfirmKind::OverwriteManual)
            ? ("将触发游戏原生保存并覆盖：「" + confirm_label + "」")
            : (confirm == ConfirmKind::LoadSlot)
            ? ("将自动备份当前进度，然后无缝载入：「" + confirm_label + "」")
            : ("将永久删除槽位快照及缩略图：「" + confirm_label + "」");

        ctx.text_outlined(dlg.x + 22.f * sc, dlg.y + 18.f * sc, 21.f * sc, 0xF2FBFFFFu, 0x020610DDu, heading);
        ctx.text(dlg.x + 22.f * sc, dlg.y + 66.f * sc, 16.f * sc, 0xDCEAF5F5u, detail.c_str());

        auto draw_dbtn = [&](const nxrt::gfx::RectF& r, const char* txt, uint32_t border, bool hovered) {
            nxrt::gfx::SdfDrawParams b{};
            b.x = r.x; b.y = r.y; b.w = r.w; b.h = r.h;
            b.bevel_px = 7.f * sc;
            b.border_px = hovered ? 2.0f * sc : 1.5f * sc;
            b.glow_softness_px = hovered ? 6.f * sc : 0.f;
            b.focus_t = hovered ? 0.35f : 0.f;
            b.alpha = alpha;
            b.fill_rgba0 = hovered ? 0x1A4264F5u : 0x112C45F0u;
            b.fill_rgba1 = hovered ? 0x0E2840F5u : 0x081828F0u;
            b.border_rgba = border;
            b.glow_rgba = hovered ? ((border & 0xFFFFFF00u) | 0x55u) : 0u;
            ctx.emit_sdf(b);
            float tw = 0.f, th = 0.f;
            ctx.measure_text(16.f * sc, txt, &tw, &th);
            ctx.text_outlined(r.x + (r.w - tw) * 0.5f, r.y + (r.h - th) * 0.5f,
                              16.f * sc, 0xF8FAFCFFu, 0x020610CCu, txt);
        };
        draw_dbtn(L.dialog_confirm_btn, "[A / Enter] 确认",
                  (confirm == ConfirmKind::DeleteSlot) ? 0xF87171FFu : 0x34D399FFu, hov_dlg_btn == 0);
        draw_dbtn(L.dialog_cancel_btn, "[B / Esc] 取消",
                  hov_dlg_btn == 1 ? 0x94A3B8FFu : 0x64748BDDu, hov_dlg_btn == 1);
    }
}

}  // namespace

void init(SaveInitDeps deps) {
    auto& s = mod();
    std::lock_guard<std::mutex> lk(s.mu);
    s.deps = std::move(deps);
    if (s.deps.main_base) {
        bridge().main_base.store(s.deps.main_base, std::memory_order_relaxed);
    }
    if (s.registered) return;
    s.registered = true;

    xc2::ui::HubModuleDesc desc{};
    desc.id = "save_slots";
    desc.title = "存档管理";
    desc.subtitle = "原生多槽位存盘 · 脱战/切图自动保存 · 双击无缝载入";
    desc.footer_hint = "[↑↓] 选槽  [←→] 切分页  [A/Enter/双击] 直接载入  [N/X] 新建/覆盖  [L] 锁定  [Del/Y] 删除";
    desc.order = 10;
    desc.on_open = on_open_module;
    desc.on_close = on_close_module;
    desc.on_input = on_input_module;
    desc.on_tick = on_tick_module;
    desc.on_draw = on_draw_module;
    xc2::ui::register_hub_module(std::move(desc));
    NXLOG_I(kTag, "modern multi-slot save manager registered (32 manual + 5 autosave)");
}

void arm_301(uint64_t main_base) {
    if (!main_base || !xc2::ui::quick_hub_enabled()) return;
    auto& g = bridge();
    if (g.armed.exchange(true, std::memory_order_acq_rel)) return;
    g.main_base.store(main_base, std::memory_order_release);

    const uint64_t addr_applet = main_base + kRvaGameAppletUpdate;
    g.orig_applet_update = nxrt::fn_lookup(addr_applet);
    nxrt::fn_register(addr_applet, wrap_game_applet_update);

    const uint64_t addr_title = main_base + kRvaTitleMainScreenUpdate;
    g.orig_title_update = nxrt::fn_lookup(addr_title);
    nxrt::fn_register(addr_title, wrap_title_main_screen_update);

    NXLOG_I(kTag, "armed 3.0.1 save/hot-load hooks at 0x%llx and 0x%llx (zero relift)",
            static_cast<unsigned long long>(addr_applet),
            static_cast<unsigned long long>(addr_title));
}

void shutdown() {
    auto& s = mod();
    std::lock_guard<std::mutex> lk(s.mu);
    destroy_all_thumbs_locked(s);
}

}  // namespace xc2::saves
