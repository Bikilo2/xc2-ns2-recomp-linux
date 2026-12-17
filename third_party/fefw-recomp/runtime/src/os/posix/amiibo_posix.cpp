// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for services/amiibo.cpp, which talks to a Switch Pro Controller's NFC reader over Windows HID. No reader is offered on
// Linux yet: find_controller reports none and scan reads no tag, so the NFP service answers "no device".
#ifndef NXRT_LINUX
#error "amiibo_posix.cpp is part of the Linux build only"
#endif
#include "../../services/amiibo.h"

namespace nxrt::services::amiibo {
std::wstring find_controller() { return {}; }
std::optional<Tag> scan(const std::wstring&, std::stop_token) { return std::nullopt; }
}  // namespace nxrt::services::amiibo
