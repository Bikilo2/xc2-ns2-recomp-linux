// SPDX-License-Identifier: GPL-3.0-or-later
// The F1 menu and the Graphics Tuner carry each text in Chinese and English at the call site. German is looked up by the English text:
// menu_de(en) gives the German text, or `en` itself when there is none.
#pragma once

namespace nxrt {

const char* menu_de(const char* en);

}  // namespace nxrt
