// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace xc2::saves::sequence {
// Retail 3.0.1 uses two intrusive sequence lists. Inspect only newly
// allocated slots, while still in the same game-thread callback as enqueue.
// The free stack is popped without erasing the index (38f4dc / 38e950).
template<class Read>
uint64_t new_travel_task(Read read_guest, uint64_t mb, uint64_t mgr, bool menu, uint32_t before) {
    uint32_t after = 0, top = 0;
    const uint32_t capacity = menu ? 128 : 256;
    if (!mgr || !read_guest(mgr + (menu ? 0x20e8 : 0x1220), after) ||
        after <= before || after > capacity ||
        !read_guest(mgr + (menu ? 0x20e4 : 0x121c), top) ||
        top >= capacity || after - before > capacity - top) return 0;
    for (uint32_t k = top + 1; k <= top + after - before; ++k) {
        uint16_t slot = 0;
        if (menu) {
            uint8_t id = 0;
            if (!read_guest(mgr + 0x2060 + k, id)) continue;
            slot = id;
        } else if (!read_guest(mgr + 0x1018 + 2 * k, slot)) continue;
        if (!slot || slot > capacity) continue;
        uint64_t task = 0, vt = 0;
        if (!read_guest(mgr + (menu ? 0x1850 : 8) + 16 * slot, task) || !task) continue;
        if (menu) {
            uint32_t kind = 0, id = 0;
            if (read_guest(task + 12, kind) && kind == 1 && read_guest(task + 16, id) && id == 0x59)
                return task;
        } else if (read_guest(task, vt) && vt == mb + 0xe2f898) return task; // map jump ctor 383540
    }
    return 0;
}

// A missing or malformed list is not evidence of completion.
template<class Read>
bool jump_retired(Read read_guest, uint64_t mgr, uint64_t task) {
    uint16_t slot = 0;
    uint32_t count = 0;
    if (!mgr || !read_guest(mgr + 0x1220, count) || count > 256) return false;
    for (uint32_t i = 0; i <= count; ++i) {
        if (!read_guest(mgr + 0x14 + 16 * slot, slot) || slot > 256) return false;
        if (!slot) return i == count;
        uint64_t current = 0;
        if (!read_guest(mgr + 8 + 16 * slot, current) || current == task) return false;
    }
    return false;
}

} // namespace xc2::saves::sequence
