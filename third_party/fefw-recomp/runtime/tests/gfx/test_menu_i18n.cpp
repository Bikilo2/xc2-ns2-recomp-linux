// SPDX-License-Identifier: GPL-3.0-or-later
// German text of the F1 menu (src/gfx/menu_i18n.cpp): a lookup by the English text that falls back to it.
#include "test_framework.h"

#include <cstring>
#include <string>

#include "menu_i18n.h"
#include "play/play_hints.h"

NXTEST_GROUP(menu_i18n)

namespace {

bool german(const char* en) { return std::strcmp(nxrt::menu_de(en), en) != 0; }

}  // namespace

NXTEST(known_texts_come_back_in_german) {
    CHECK_EQ(std::string(nxrt::menu_de("Window mode")), std::string("Fenstermodus"));
    CHECK_EQ(std::string(nxrt::menu_de("Apply & Save")), std::string("\xC3\x9C" "bernehmen & Speichern"));
    // an id suffix after ## names the widget and must survive the translation
    CHECK(std::strstr(nxrt::menu_de("Refresh"), "##") == nullptr);
    CHECK(std::strstr(nxrt::menu_de("Auto##m4wa"), "##m4wa") != nullptr);
    CHECK(std::strstr(nxrt::menu_de("Save##p"), "##p") != nullptr);
}

NXTEST(unknown_text_falls_back_to_the_same_pointer) {
    const char* odd = "text that is in no table";
    CHECK(nxrt::menu_de(odd) == odd);
    CHECK(nxrt::menu_de(nullptr) == nullptr);
    CHECK(nxrt::menu_de("") != nullptr);
}

NXTEST(every_slider_hint_tag_has_german) {
    namespace play = nxrt::play;
    for (double v = 0.0; v <= 2.0; v += 0.01) {
        CHECK(german(play::hint_contrast(v).tag_en));
        CHECK(german(play::hint_saturation(v).tag_en));
        CHECK(german(play::hint_gamma(v).tag_en));
        CHECK(german(play::hint_boost(v).tag_en));
    }
    for (double v = -0.25; v <= 0.25; v += 0.01) CHECK(german(play::hint_black(v).tag_en));
    for (double n : {0.0, 300.0, 800.0, 2000.0}) {
        CHECK(german(play::hint_peak(n).tag_en));
        CHECK(german(play::hint_paper_white(n).tag_en));
    }
}
