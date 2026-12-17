// SPDX-License-Identifier: GPL-3.0-or-later
// Amiibo from a .bin dump on disk (the NTAG215 image that amiibo tools write). Portable: the Windows build uses it when no Bluetooth
// reader is present, the Linux build has no other source.
#include "amiibo.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"

#ifdef NXRT_LINUX
#include "../os/posix/win32_shim.h"
#endif

namespace nxrt::services::amiibo {
namespace {

constexpr wchar_t kBinSource[] = L"bin:";

std::filesystem::path host(const std::string& p) {
#ifdef NXRT_LINUX
    return std::filesystem::path(nxrt::posix::host_path(p, false));   // a dump's case and separators are not the host's
#else
    return std::filesystem::u8path(p);
#endif
}

bool is_bin(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".bin";
}

std::filesystem::path root_dir() { return host(config_get_str("amiibo", "dir", "amiibo")); }

// Every *.bin below [amiibo] dir (default "amiibo", series folders allowed), newest first.
std::vector<std::filesystem::path> bin_files() {
    std::error_code ec;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> found;
    for (std::filesystem::recursive_directory_iterator it(root_dir(), std::filesystem::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2) || e2 || !is_bin(it->path())) continue;
        const auto t = it->last_write_time(e2);
        if (!e2) found.emplace_back(t, it->path());
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::filesystem::path> out;
    for (auto& f : found) out.push_back(std::move(f.second));
    return out;
}

bool has_bin_below(const std::filesystem::path& dir) {
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_regular_file(e2) && !e2 && is_bin(it->path())) return true;
    }
    return false;
}

// The folder browser: each level lists its folders (those holding a .bin somewhere below) and its .bin files, A-Z; ".." goes up. Empty path:
// cancelled, or the stop token fired.
std::filesystem::path browse(std::stop_token stop) {
    const std::filesystem::path root = root_dir();
    std::filesystem::path cur = root;
    for (;;) {
        std::error_code ec;
        std::vector<std::filesystem::path> dirs, files;
        for (const auto& e : std::filesystem::directory_iterator(cur, ec)) {
            std::error_code e2;
            if (e.is_directory(e2) && !e2) { if (has_bin_below(e.path())) dirs.push_back(e.path()); }
            else if (e.is_regular_file(e2) && !e2 && is_bin(e.path())) files.push_back(e.path());
        }
        auto by_name = [](const std::filesystem::path& a, const std::filesystem::path& b) { return a.filename().string() < b.filename().string(); };
        std::sort(dirs.begin(), dirs.end(), by_name);
        std::sort(files.begin(), files.end(), by_name);
        services::choiceui::Request q;
        q.title = "amiibo";
        q.header = "Choose the figure to scan";
        const std::string rel = std::filesystem::relative(cur, root, ec).string();
        if (!ec && rel != ".") q.header += "\n" + rel;
        const bool up = cur != root;
        if (up) q.items.push_back("..");
        for (const auto& d : dirs) q.items.push_back("> " + d.filename().string());
        for (const auto& f : files) q.items.push_back(f.stem().string());
        const int idx = services::choiceui::ask(q, stop);
        if (idx < 0) {                       // B / Esc: one folder up, or out of the list at the top
            if (up && !stop.stop_requested()) { cur = cur.parent_path(); continue; }
            return {};
        }
        if (idx >= static_cast<int>(q.items.size())) return {};
        size_t k = static_cast<size_t>(idx);
        if (up) { if (k == 0) { cur = cur.parent_path(); continue; } --k; }
        if (k < dirs.size()) { cur = dirs[k]; continue; }
        return files[k - dirs.size()];
    }
}

// The file to present. [amiibo] bin names one; otherwise the player browses the folder when the overlay can ask ([amiibo] pick = 0 turns the
// question off), else the newest *.bin below it is used. Empty path: nothing chosen (cancelled).
std::filesystem::path chosen_file(std::stop_token stop) {
    const std::string bin = config_get_str("amiibo", "bin", "");
    if (!bin.empty()) return host(bin);
    const auto files = bin_files();
    if (files.empty()) return {};
    if (files.size() == 1 || !config_get_bool("amiibo", "pick", true) || !services::swkbdui::prompt_enabled()) return files.front();
    return browse(stop);
}

} // namespace

std::optional<Tag> parse_bin(const uint8_t* data, size_t size, std::string* why) {
    auto fail = [&](const char* m) { if (why) *why = m; return std::optional<Tag>{}; };
    // 540: the NTAG215 image. 532: without the trailing password block. 572: with a 32-byte signature appended.
    if (size != 532 && size != 540 && size != 572) return fail("not an amiibo dump (expected 532, 540 or 572 bytes)");
    Tag tag{};
    std::copy_n(data, std::min<size_t>(size, tag.size()), tag.begin());
    const uint8_t bcc0 = static_cast<uint8_t>(0x88 ^ tag[0] ^ tag[1] ^ tag[2]);
    const uint8_t bcc1 = static_cast<uint8_t>(tag[4] ^ tag[5] ^ tag[6] ^ tag[7]);
    if (tag[3] != bcc0 || tag[8] != bcc1) {
        // Dumps edited by hand often carry a stale check byte; the game reads the UID, so it is accepted with a note.
        if (why) *why = "UID check bytes do not match";
    }
    return tag;
}

std::wstring find_bin_source() {
    std::error_code ec;
    if (!config_get_str("amiibo", "bin", "").empty()) return std::filesystem::is_regular_file(host(config_get_str("amiibo", "bin", "")), ec) ? kBinSource : L"";
    return bin_files().empty() ? L"" : kBinSource;
}

bool is_bin_source(const std::wstring& path) { return path == kBinSource; }

std::optional<Tag> scan_bin(std::stop_token stop) {
    const auto f = chosen_file(stop);
    if (f.empty()) return std::nullopt;
    std::ifstream in(f, std::ios::binary);
    if (!in) {
        NXLOG_W("nfp", "amiibo file cannot be opened");
        return std::nullopt;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string why;
    auto tag = parse_bin(bytes.data(), bytes.size(), &why);
    if (!tag) NXLOG_W("nfp", "amiibo file refused: %s (%zu bytes)", why.c_str(), bytes.size());
    else {
        if (!why.empty()) NXLOG_W("nfp", "amiibo file: %s", why.c_str());
        NXLOG_I("nfp", "Presenting an amiibo from a .bin file (UID %02x%02x%02x%02x%02x%02x%02x)", (*tag)[0], (*tag)[1], (*tag)[2], (*tag)[4], (*tag)[5], (*tag)[6], (*tag)[7]);
    }
    return tag;
}

} // namespace nxrt::services::amiibo
