// SPDX-License-Identifier: GPL-3.0-or-later
#include "xc2_game_actions.h"
#include "xc2_game_state.h"
#include "aegis/xc2_dual_aegis.h"
#include "xc2_wardrobe.h"
#include "xc2_weapon_transmog.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/log.h"

#include <mutex>

namespace xc2::actions {
namespace {
using game::Position;
constexpr char tag[] = "appearance";
nxrt::GuestFn original = nullptr;
std::mutex config_mutex;
bool manual_requested = false;
bool resample = true; // protected by config_mutex

// All other state is owned exclusively by GameApplet::update.
AppearanceBatch pending;
int poll_in = 0;
struct Observation {
    uint32_t task, map;
    Position before;
    ReloadFence fence;
};
Observation last{};
bool observing = false;

bool field_ready() {
    return game::field_state().block == game::FieldBlock::None && !game::queued_party_tasks();
}

void observe(::Ctx* c) {
    uint32_t map = 0;
    Position after{};
    const auto saved = *c;
    const bool available = field_ready() && game::read_current_map_id(game::main_base(), map) &&
                           !game::query_game_mode(c).in_battle &&
                           game::party_leader_position(c, after) && distance_squared(after, {}) > 1.e-6f;
    *c = saved;
    if (!last.fence.settled(available)) return;
    NXLOG_I(tag, "after task=%u ticks=%u map=%u->%u xyz=(%.3f,%.3f,%.3f) delta=%.3f",
            last.task, last.fence.age, last.map, map, after.x, after.y, after.z,
            std::sqrt(distance_squared(after, last.before)));
    observing = false;
}

bool affects_party(::Ctx* c, uint64_t req, bool torna) {
    // Torna may return an empty formation even for a live party.
    if (torna) return pending.weapons.any();
    if (pending.weapons.manual) return true;
    const auto companion = aegis::companion_blade_id();
    for (int i = 0; i < 3; ++i) {
        const uint64_t slot = req + 20ull * i;
        uint32_t driver = 0;
        if (!game::read_guest(slot, driver) || !driver) break;
        if (wardrobe::affects(pending.outfits, wardrobe::Kind::Driver, driver)) return true;
        const bool mythra = driver == wardrobe::kRexDriverId && game::is_mythra_active_on_rex(c);
        for (int b = 0; b < 3; ++b) {
            uint16_t blade = 0;
            game::read_guest(slot + 8 + 2*b, blade);
            const auto shown = wardrobe::resolve_display_blade_id(driver, blade, mythra);
            const auto extra = wardrobe::resolve_companion_blade_id(driver, blade, companion);
            if (extra && wardrobe::affects(pending.outfits, wardrobe::Kind::Blade, extra)) {
                NXLOG_I(tag, "dual outfit match driver=%u shown=%u companion=%u", driver, shown, extra);
                return true;
            }
            if (wardrobe::affects(pending.outfits, wardrobe::Kind::Blade, shown) ||
                pending.weapons.matches(driver, blade, shown)) return true;
        }
    }
    return false;
}

void submit_if_safe(::Ctx* c) {
    if (!field_ready()) return;
    const auto mb = game::main_base();
    uint32_t map = 0;
    Position control{};
    if (!game::read_current_map_id(mb, map)) return;
    const auto req = game::request_buffer_below_sp(c);
    if (!req) return;
    c->x[31] = req;
    const auto mode = game::query_game_mode(c);
    if (mode.in_battle) return;
    game::fill_party_request(c, req);
    uint32_t first = 0;
    if (!mode.ira && (!game::read_guest(req, first) || !first)) return;
    if (!affects_party(c, req, mode.ira)) {
        NXLOG_I(tag, "no active party changes, skipping reload");
        pending = {};
        return;
    }

    if (!game::party_leader_position(c, control)) {
        static unsigned missing = 0;
        if (missing++ % 30 == 0) NXLOG_I(tag, "deferred map=%u party leader unavailable", map);
        return;
    }
    // Retail 3.0.1 captures order 1 first, then the other actors at stride 32.
    // +0x14 is the success bit from the native transform lookup. Never enqueue
    // a default position while the controlled actor is missing or being rebuilt.
    const auto positions = req + 0x120;
    c->x[0] = positions;
    nxrt::dispatch_call(c, mb + 0x31c420ull);
    Position leader{};
    uint8_t valid = 0;
    game::read_guest(positions, leader);
    game::read_guest(positions + 0x14, valid);
    if (!valid_leader(valid == 1, leader, control)) {
        static unsigned failures = 0;
        if (failures++ % 30 == 0)
            NXLOG_W(tag, "deferred map=%u valid=%u captured=(%.3f,%.3f,%.3f) control=(%.3f,%.3f,%.3f)",
                    map, unsigned(valid), leader.x, leader.y, leader.z, control.x, control.y, control.z);
        return;
    }
    c->x[0] = req;
    nxrt::dispatch_call(c, mb + 0x63ddb0ull);
    last = {static_cast<uint32_t>(c->x[0]), map, control, {}};
    observing = true;
    NXLOG_I(tag, "queued task=%u map=%u xyz=(%.3f,%.3f,%.3f) captured=(%.3f,%.3f,%.3f) outfits=0x%llx weapons=%zu manual=%d torna=%d",
            last.task, map, control.x, control.y, control.z, leader.x, leader.y, leader.z,
            static_cast<unsigned long long>(pending.outfits), pending.weapons.blades.count(),
            int(pending.weapons.manual), int(mode.ira));
    pending = {};
}

void tick(::Ctx* c) {
    if (observing) observe(c);
    {
        // Never stall the game on F2's disk write or see a partially published preset.
        std::unique_lock lock(config_mutex, std::try_to_lock);
        if (!lock || (--poll_in > 0 && !resample)) return;
        poll_in = 10;
        const auto outfits = wardrobe::poll_changes(c);
        auto weapons = wt::poll_changes();
        weapons.manual |= manual_requested;
        manual_requested = false;
        pending.merge(outfits, weapons);
        if (resample || outfits || weapons.any())
            NXLOG_I(tag, "sample outfits=0x%llx weapons=%zu manual=%d pending=%d",
                    static_cast<unsigned long long>(outfits), weapons.blades.count(),
                    int(weapons.manual), int(pending.any()));
        resample = false;
    }
    if (!pending.any() || observing) return;
    const auto saved = *c;
    submit_if_safe(c);
    *c = saved;
}

void update(::Ctx* c) {
    if (c) tick(c);
    original(c);
}
} // namespace

void request_appearance_refresh() {
    std::lock_guard lock(config_mutex);
    manual_requested = true;
    resample = true;
}

bool apply_appearance(const std::vector<std::pair<std::string, std::string>>& changes, std::string* error) {
    std::lock_guard lock(config_mutex);
    if (!nxrt::config_write_keys("xc2", changes, error)) return false;
    resample = true;
    return true;
}

void arm_301(uint64_t mb) {
    const auto va = mb + 0x149250ull;
    original = nxrt::fn_lookup(va);
    if (!original) {
        NXLOG_W(tag, "GameApplet::update unavailable; live appearance reload disabled");
        return;
    }
    nxrt::fn_register(va, update);
    NXLOG_I(tag, "shared wardrobe and weapon refresh armed (party order probe)");
}
} // namespace xc2::actions
