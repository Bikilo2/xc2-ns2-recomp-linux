// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

namespace nxrt::ipc { class Service; }

namespace nxrt::services::amiibo {

using Tag = std::array<uint8_t, 540>;
using FindController = std::function<std::wstring()>;
using ScanTag = std::function<std::optional<Tag>(const std::wstring&, std::stop_token)>;

// Finds a single Switch Pro Controller on Bluetooth HID. The report mode is
// changed only while scanning, then restored before scan() returns.
std::wstring find_controller();
std::optional<Tag> scan(const std::wstring& path, std::stop_token stop);

// An amiibo from a .bin dump: [amiibo] bin = <file>, or the *.bin files of [amiibo] dir (default "amiibo"), from which the player chooses
// at each scan (the newest when there is no overlay or [amiibo] pick = 0). The file is read at every scan. find_bin_source returns a marker path when a file is configured and present, empty otherwise.
std::wstring find_bin_source();
bool is_bin_source(const std::wstring& path);
// May ask the player to choose (nxrt::services::choiceui); the stop token withdraws the question. Empty when cancelled or unreadable.
std::optional<Tag> scan_bin(std::stop_token stop = {});
// Parses a dump of 532, 540 or 572 bytes. Null with *why set when the size is wrong; *why is also set (tag kept) for bad UID check bytes.
std::optional<Tag> parse_bin(const uint8_t* data, size_t size, std::string* why = nullptr);

// Construct the guest service with its host discovery and scan functions.
std::shared_ptr<ipc::Service> make_nfp_user(FindController find, ScanTag scan);

} // namespace nxrt::services::amiibo
