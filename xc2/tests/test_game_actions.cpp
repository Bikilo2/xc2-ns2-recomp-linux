// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone host test. Link xc2_game_actions.cpp with runtime and recomp include paths.
// Only the simulated GameApplet callback can enqueue a task. No game or files required.
#include "../src/xc2_game_actions.h"
#include "../src/xc2_game_state.h"
#include "../src/xc2_wardrobe.h"
#include "../src/xc2_weapon_transmog.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/log.h"
#include <cassert>
#include <cstdio>

namespace {
nxrt::GuestFn update;
uint64_t outfits;
xc2::actions::WeaponChanges weapons;
bool busy, battle, missing, stale, invalid, fail_write, torna;
unsigned tasks, originals;
alignas(16) unsigned char request[xc2::game::kPartyRequestBytes];
constexpr xc2::game::Position pos{10,20,30};
void original(Ctx* c) {
    assert(c->x[31] == 123 && c->x[0] == 42);
    ++originals;
}
void run(int ticks) {
    const auto initial = originals;
    Ctx c{};
    c.x[31] = 123;
    c.x[0] = 42;
    for (int i = 0; i < ticks; ++i) update(&c);
    assert(originals == initial + ticks);
}
void apply() {
    assert(xc2::actions::apply_appearance({{"wardrobe", "true"}}, nullptr) == !fail_write);
}
}

namespace nxrt {
bool log_enabled(LogLevel) { return false; }
void logf(LogLevel, const char*, const char*, ...) {}
bool config_write_keys(const char*, const std::vector<std::pair<std::string,std::string>>&, std::string*) {
    return !fail_write;
}
GuestFn fn_lookup(uint64_t) { return original; }
void fn_register(uint64_t, GuestFn fn) { update = fn; }
namespace mem {
bool is_mapped(uint64_t addr, uint64_t size) {
    const auto base = reinterpret_cast<uint64_t>(request);
    return addr >= base && addr + size <= base + sizeof(request);
}
}
void dispatch_call(::Ctx* c, uint64_t addr) {
    if (addr == 0x31c420) {
        const auto p = stale ? xc2::game::Position{90,20,30} : pos;
        assert(xc2::game::write_guest(c->x[0], p));
        assert(xc2::game::write_guest(c->x[0]+20, uint8_t(!invalid)));
    } else {
        assert(addr == 0x63ddb0);
        assert(!missing && !busy && !battle && !stale && !invalid);
        c->x[0] = ++tasks;
    }
}
}

namespace xc2::game {
FieldState field_state() { return {}; }
uint64_t queued_party_tasks() { return busy; }
uint64_t main_base() { return 0; }
bool party_leader_position(::Ctx* c, Position& p) { c->x[0] = 0; p = pos; return !missing; }
bool read_current_map_id(uint64_t, uint32_t& map) { map = 6; return true; }
GameMode query_game_mode(::Ctx*) { return {torna, battle}; }
uint64_t request_buffer_below_sp(const ::Ctx*) { return reinterpret_cast<uint64_t>(request); }
void fill_party_request(::Ctx*, uint64_t req) {
    std::memset(request, 0, sizeof(request));
    if (torna) return;
    assert(write_guest(req, 1u));
    assert(write_guest(req+8, uint16_t(1001)));
}
bool is_mythra_active_on_rex(::Ctx*) { return false; }
}
namespace xc2::wardrobe {
uint64_t poll_changes(::Ctx*) { return std::exchange(outfits, 0); }
bool affects(uint64_t mask, Kind kind, uint32_t id) { return mask && kind == Kind::Blade && id == 1001; }
}
namespace xc2::weapon_transmog {
actions::WeaponChanges poll_changes() { return std::exchange(weapons, {}); }
}

int main() {
    xc2::actions::arm_301(0);
    run(1);
    outfits = 32;
    weapons.blades.set(0);
    apply();
    run(1);
    assert(tasks == 1);
    missing = true;
    run(12); // the old second reload at about 188 ms must not occur
    missing = false;
    run(60);
    assert(tasks == 1);
    apply();
    run(12);
    assert(tasks == 1);
    weapons.blades.set(8); // off-party
    apply();
    run(1);
    assert(tasks == 1);
    outfits = 32;
    busy = true;
    apply();
    run(11);
    busy = false;
    battle = true;
    run(11);
    battle = false;
    stale = true;
    run(11);
    stale = false;
    invalid = true;
    run(11);
    invalid = false;
    assert(tasks == 1);
    run(10);
    assert(tasks == 2);
    weapons.blades.set(0);
    apply();
    run(10);
    assert(tasks == 2);
    run(40);
    assert(tasks == 3);
    torna = true;
    weapons.manual = true;
    apply();
    run(60);
    assert(tasks == 4);
    fail_write = true;
    apply();
    run(60);
    assert(tasks == 4);
    std::puts("test_game_actions: ALL PASS");
}
