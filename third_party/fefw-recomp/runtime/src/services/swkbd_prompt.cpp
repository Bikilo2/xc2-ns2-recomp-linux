// SPDX-License-Identifier: GPL-3.0-or-later
// The software keyboard's question to the player (am.cpp, swkbdui in services_api.h). The applet's host thread posts the request and waits;
// the overlay (gfx/overlay.cpp) draws an on-screen keyboard inside the game window and answers. No second OS window: the old native prompt
// lost its keys under Wine/Proton (issue #29), and a pop-up does not get focus in gamescope at all.
#include <condition_variable>
#include <mutex>
#include <stop_token>

#include "nxrt/services_api.h"

namespace nxrt::services::swkbdui {

namespace {
struct Question {
    std::mutex mu;
    std::condition_variable cv;
    uint64_t id = 0;          // the open question, 0 = none
    uint64_t next = 1;
    Request req;
    bool ok = false;
    std::string text;
};
Question& q() {
    static Question s;
    return s;
}
}  // namespace

bool ask(const Request& r, std::string* text) {
    Question& s = q();
    std::unique_lock<std::mutex> lk(s.mu);
    s.cv.wait(lk, [&] { return s.id == 0; });   // one question at a time
    const uint64_t id = s.next++;
    s.id = id;
    s.req = r;
    s.cv.wait(lk, [&] { return s.id != id; });
    if (s.ok) *text = s.text;
    return s.ok;
}

uint64_t pending(Request* r) {
    Question& s = q();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.id && r) *r = s.req;
    return s.id;
}

void answer(uint64_t id, bool ok, const std::string& text) {
    Question& s = q();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.id != id || id == 0) return;
        s.ok = ok;
        s.text = text;
        s.id = 0;
    }
    s.cv.notify_all();
}

}  // namespace nxrt::services::swkbdui

namespace nxrt::services::choiceui {

namespace {
struct Question {
    std::mutex mu;
    std::condition_variable_any cv;
    uint64_t id = 0;
    uint64_t next = 1;
    Request req;
    int index = -1;
};
Question& q() {
    static Question s;
    return s;
}
}  // namespace

int ask(const Request& r, std::stop_token stop) {
    if (!swkbdui::prompt_enabled() || r.items.empty()) return -1;
    Question& s = q();
    std::unique_lock<std::mutex> lk(s.mu);
    if (!s.cv.wait(lk, stop, [&] { return s.id == 0; })) return -1;
    const uint64_t id = s.next++;
    s.id = id;
    s.req = r;
    s.index = -1;
    s.cv.wait(lk, stop, [&] { return s.id != id; });
    if (s.id == id) {      // stopped before an answer: withdraw the question
        s.id = 0;
        lk.unlock();
        s.cv.notify_all();
        return -1;
    }
    return s.index;
}

uint64_t pending(Request* r) {
    Question& s = q();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.id && r) *r = s.req;
    return s.id;
}

void answer(uint64_t id, int index) {
    Question& s = q();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.id != id || id == 0) return;
        s.index = index;
        s.id = 0;
    }
    s.cv.notify_all();
}

}  // namespace nxrt::services::choiceui
