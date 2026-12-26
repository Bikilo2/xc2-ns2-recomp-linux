// SPDX-License-Identifier: GPL-3.0-or-later
// Shared XC2 3.0.1 game-state probes (moved out of xc2_party_switch.cpp unchanged).

#include "xc2_game_state.h"

#include <atomic>
#include <cmath>

#include "nxrt/dispatch.h"

namespace xc2::game {
namespace {
constexpr uint64_t kMapIdSingleton       = 0x1070f88;  // ptr -> +0x0C uint32_t currentMapBdatId
constexpr uint64_t kFormationSingleton   = 0x1070c48;  // ptr -> +0x1A8 uint64_t controlMoverHandle
constexpr uint64_t kObjManagerSingleton  = 0x11b3f70;  // ptr -> +0x420228 bitmap, +0x420230 node[4096] (stride 0x420)
template<class T>
bool safe_read(uint64_t addr, T& out) {
    return addr >= 0x10000ull && addr <= UINT64_MAX - sizeof(T) && read_guest(addr, out);
}

std::atomic<uint64_t> g_main_base{0};
}  // namespace

void set_main_base(uint64_t base) {
    g_main_base.store(base, std::memory_order_relaxed);
}

uint64_t main_base() {
    return g_main_base.load(std::memory_order_relaxed);
}

bool read_current_map_id(uint64_t mb, uint32_t& out_map_id) {
    uint64_t mgr = 0;
    if (!safe_read(mb + kMapIdSingleton, mgr) || !mgr) return false;
    uint32_t id = 0;
    if (!safe_read(mgr + 0x0C, id)) return false;
    out_map_id = id;
    return id != 0;
}

bool control_position(uint64_t mb, Position& out) {
    // GfGamePlayerFormation::s_instance -> +0x1A8 handle -> GfObjManager -> GfObj -> GfComTransform -> pos
    uint64_t form = 0;
    uint64_t handle = ~0ull;
    if (safe_read(mb + kFormationSingleton, form) && form &&
        safe_read(form + 0x1a8, handle) && handle != ~0ull) {
        uint64_t mgr = 0;
        if (safe_read(mb + kObjManagerSingleton, mgr) && mgr) {
            const uint64_t tbl = mgr + 0x420000ull;
            uint64_t bitmap_ptr = 0, nodes_ptr = 0;
            if (safe_read(tbl + 0x228, bitmap_ptr) && safe_read(tbl + 0x230, nodes_ptr) &&
                bitmap_ptr && nodes_ptr) {
                const uint32_t slot = static_cast<uint32_t>(handle & 0xFFFull);
                const uint32_t word_idx = static_cast<uint32_t>((handle >> 5) & 0x7Full);
                uint32_t bits = 0;
                if (safe_read(bitmap_ptr + static_cast<uint64_t>(word_idx) * 4ull, bits) &&
                    ((bits >> (handle & 31u)) & 1u) != 0u) {
                    const uint64_t node = nodes_ptr + static_cast<uint64_t>(slot) * 0x420ull;
                    uint64_t node_handle = 0;
                    uint64_t obj = 0;
                    if (safe_read(node + 0x08, node_handle) && node_handle == handle &&
                        safe_read(node + 0x18, obj) && obj) {
                        uint64_t com_tf = 0, tf_data = 0;
                        Position p{};
                        if (safe_read(obj + 0x38, com_tf) && com_tf &&
                            safe_read(com_tf + 0x10, tf_data) && tf_data &&
                            safe_read(tf_data + 0x40, p) && valid_position(p)) {
                            out = p;
                            return true;
                        }
                    }
                }
            }
        }
    }
    return false;
}

bool party_leader_position(::Ctx* c, Position& out) {
    // Same order -> handle -> node path as retail capture. The formation mover
    // used by the navigation overlay is not always populated in the field.
    const auto mb = main_base();
    c->x[0] = 1;
    nxrt::dispatch_call(c, mb + 0x316260ull);
    if (c->x[0] == ~0ull) return false;
    nxrt::dispatch_call(c, mb + 0x62a9b0ull);
    const uint64_t node = c->x[0];
    uint64_t obj = 0, component = 0, transform = 0;
    return node && safe_read(node + 0x18, obj) && obj &&
           safe_read(obj + 0x38, component) && component &&
           safe_read(component + 0x10, transform) && transform &&
           safe_read(transform + 0x40, out) && valid_position(out);
}

bool is_event_active() {
    const uint64_t mb = main_base();
    if (!mb) return false;
    const uint64_t ev = deref_ptr(mb + 0x11a8db8ull);  // kEventSingleton
    uint32_t flags = 0;
    return ev && read_guest(ev + 0x78ull, flags) && (flags & 2u) != 0;  // GfGameEvent::isEvent()
}

static uint32_t mode_mask() {
    const uint64_t mb = main_base();
    if (!mb) return false;
    const uint64_t mode_obj = deref_ptr(mb + 0x11a9000ull + 2968ull);
    uint8_t active = 0;
    uint32_t mask = 0;
    if (!mode_obj || !read_guest(mode_obj + 0x4000ull + 224ull, active) || active != 1u) return false;
    return read_guest(mode_obj + 0x4000ull + 200ull, mask) ? mask : 0;
}

bool battle_mode_active() { return (mode_mask() & 3u) != 0; }

// Navigation fades with the battle scene, which may outlast the mode bits.
bool battle_scene_active(uint64_t mb) {
    uint64_t obj = 0;
    uint8_t flags = 0;
    return safe_read(mb + 0x10708e8ull, obj) && obj && safe_read(obj + 0x148ull, flags) && (flags & 2u);
}

bool is_torna(uint64_t mb) {
    uint32_t mode = 0;
    const auto obj = mb ? deref_ptr(mb + 0x0f26a78ull) : 0;
    return obj && read_guest(obj + 8, mode) && mode == 1u;
}

static FieldState probe_field(uint32_t mask, bool event) {
    FieldState s;
    const uint64_t mb = main_base();
    if (mask & (1u << kModeBitMercAssault)) {
        s.block = FieldBlock::MercAssault;
        return s;
    }

    // 1. GameMain state is active and not paused/transitioning (same check as GameMain::update 0x7100399420).
    const uint64_t game_state = deref_ptr(mb + 0x11a9000ull + 2944ull);
    if (!game_state || !nxrt::mem::is_mapped(game_state, 128)) {
        s.block = FieldBlock::NoGameState;
        return s;
    }
    read_guest(game_state + 72ull, s.state_active);
    read_guest(game_state + 97ull, s.state_paused);
    if (s.state_active != 1u || (s.state_paused & 1u) != 0) {
        s.block = FieldBlock::GameStatePaused;
        return s;
    }

    // 2. Skip during cutscenes/events.
    if (event) {
        s.block = FieldBlock::Event;
        return s;
    }

    // 3. Party-change task manager is alive and unlocked (same fields as 0x7100641460).
    const uint64_t mgr = deref_ptr(mb + 0x11a9000ull + 2984ull);
    if (!mgr || !nxrt::mem::is_mapped(mgr, 6224)) {
        s.block = FieldBlock::PartyMgrMissing;
        return s;
    }
    uint8_t locked = 0;
    read_guest(mgr + 0x1840ull, locked);
    if (locked == 1u) s.block = FieldBlock::PartyMgrLocked;
    return s;
}

FieldState field_state() {
    return probe_field(mode_mask(), is_event_active());
}

FieldFrame sample_field(uint64_t mb) {
    FieldFrame frame;
    if (!mb) return frame;
    const auto mask = mode_mask();
    frame.in_event = is_event_active();
    frame.in_battle = (mask & 3u) != 0;
    frame.block = probe_field(mask, frame.in_event).block;
    frame.torna = is_torna(mb);
    read_current_map_id(mb, frame.map_id);
    return frame;
}

uint64_t queued_party_tasks() {
    const uint64_t mgr = deref_ptr(main_base() + 0x11a9000ull + 2984ull);
    uint64_t queued = 0;
    if (mgr) read_guest(mgr + 6184ull, queued);
    return queued;
}

uint64_t request_buffer_below_sp(const ::Ctx* c) {
    const uint64_t req = (c->x[31] & ~0xfull) - 0x280ull;
    return nxrt::mem::is_mapped(req, 0x280) ? req : 0;
}

void fill_party_request(::Ctx* c, uint64_t req) {
    const uint64_t mb = main_base();
    std::memset(reinterpret_cast<void*>(req), 0, kPartyRequestBytes);
    c->x[0] = req;
    nxrt::dispatch_call(c, mb + 0x2e77e0ull);  // PartyChangeRequest::ctor
    c->x[0] = req;
    nxrt::dispatch_call(c, mb + 0x319500ull);  // PartyChangeRequest::fillFromCurrentParty
}

GameMode query_game_mode(::Ctx* c) {
    GameMode m;
    const uint64_t mb = main_base();
    nxrt::dispatch_call(c, mb + 0x305bc0ull);  // isIra()
    m.ira = (c->x[0] & 1ull) != 0;
    nxrt::dispatch_call(c, mb + 0x012fe0ull);  // getBattlePcNum()
    m.in_battle = static_cast<uint32_t>(c->x[0]) != 0u;
    return m;
}

bool is_mythra_active_on_rex(::Ctx* c) {
    const uint64_t mb = main_base();
    if (!c || !mb) return false;
    nxrt::dispatch_call(c, mb + 0x27cb70ull);  // isMythraActive (save_data + 0x10ae7d)
    if ((c->x[0] & 1ull) == 0) return false;
    c->x[0] = 1002u;
    nxrt::dispatch_call(c, mb + 0x283e90ull);  // getBladeSlot(1002) -> 3 when Mythra is equipped on Rex
    return static_cast<int32_t>(c->x[0]) == 3;
}

}  // namespace xc2::game
