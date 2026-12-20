// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for the amiibo .bin loader (services/amiibo_file.cpp): accepted sizes, the UID check bytes, and the [amiibo] bin / dir sources.
#include "test_framework.h"

#include "../src/services/amiibo.h"
#include "nxrt/config.h"
#include "nxrt/services_api.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

NXTEST_GROUP(amiibo_file)

namespace amiibo = nxrt::services::amiibo;
namespace fs = std::filesystem;

namespace {
std::vector<uint8_t> dump(size_t size, bool good_bcc = true) {
    std::vector<uint8_t> d(size, 0);
    const uint8_t uid[7] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    d[0] = uid[0]; d[1] = uid[1]; d[2] = uid[2];
    d[3] = static_cast<uint8_t>(0x88 ^ uid[0] ^ uid[1] ^ uid[2]);
    for (int i = 0; i < 4; ++i) d[4 + i] = uid[3 + i];
    d[8] = static_cast<uint8_t>(uid[3] ^ uid[4] ^ uid[5] ^ uid[6]);
    if (!good_bcc) d[3] ^= 0xff;
    for (size_t i = 0x54; i < 0x5c && i < size; ++i) d[i] = static_cast<uint8_t>(i);
    return d;
}
void write_file(const fs::path& p, const std::vector<uint8_t>& d) {
    std::ofstream o(p, std::ios::binary);
    o.write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
}
struct TempDir {
    fs::path p = fs::temp_directory_path() / ("nxrt_amiibo_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    TempDir() { fs::create_directories(p); }
    ~TempDir() { std::error_code ec; fs::remove_all(p, ec); }
};
}  // namespace

NXTEST(amiibo_file_sizes) {
    for (size_t n : {532u, 540u, 572u}) {
        const auto d = dump(n);
        std::string why;
        const auto t = amiibo::parse_bin(d.data(), d.size(), &why);
        REQUIRE(t.has_value());
        CHECK((*t)[0] == 0x04);
        CHECK((*t)[0x54] == 0x54);
        CHECK(why.empty());
    }
    for (size_t n : {0u, 100u, 539u, 541u, 1000u}) {
        const auto d = dump((std::max<size_t>)(n, 16));   // the helper writes the UID bytes: it needs room even for a 0-byte case
        CHECK(!amiibo::parse_bin(n ? d.data() : nullptr, n).has_value());
    }
}

NXTEST(amiibo_file_bad_check_byte_is_kept) {
    const auto d = dump(540, false);
    std::string why;
    const auto t = amiibo::parse_bin(d.data(), d.size(), &why);
    REQUIRE(t.has_value());
    CHECK(!why.empty());
}

NXTEST(amiibo_file_sources) {
    nxrt::services::swkbdui::enable_prompt(false);
    TempDir dir;
    nxrt::config_set("amiibo", "bin", "");
    nxrt::config_set("amiibo", "dir", "");
    CHECK(amiibo::find_bin_source().empty());

    const fs::path one = dir.p / "figure.bin";
    write_file(one, dump(540));
    nxrt::config_set("amiibo", "bin", one.string().c_str());
    const auto src = amiibo::find_bin_source();
    REQUIRE(!src.empty());
    CHECK(amiibo::is_bin_source(src));
    CHECK(!amiibo::is_bin_source(L"controller"));
    REQUIRE(amiibo::scan_bin().has_value());

    write_file(one, std::vector<uint8_t>(10, 1));      // a truncated file is refused, not presented
    CHECK(!amiibo::scan_bin().has_value());

    nxrt::config_set("amiibo", "bin", "");
    nxrt::config_set("amiibo", "dir", dir.p.string().c_str());
    write_file(dir.p / "old.bin", dump(540));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    auto newer = dump(540);
    newer[0x54] = 0x99;
    write_file(dir.p / "NEW.BIN", newer);              // the newest *.bin wins, extension case ignored
    const auto t = amiibo::scan_bin();
    REQUIRE(t.has_value());
    CHECK((*t)[0x54] == 0x99);

    nxrt::config_set("amiibo", "dir", "");
}

namespace {
// Plays the overlay: answers each open choice question with the next index, once it is posted.
std::thread answer_when_posted(std::vector<int> indexes) {
    return std::thread([indexes] {
        namespace cu = nxrt::services::choiceui;
        for (int index : indexes) {
            for (int i = 0; i < 5000; ++i) {
                if (const uint64_t id = cu::pending(nullptr)) { cu::answer(id, index); break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
}
}  // namespace

NXTEST(amiibo_file_player_chooses) {
    TempDir dir;
    nxrt::config_set("amiibo", "bin", "");
    nxrt::config_set("amiibo", "dir", dir.p.string().c_str());
    auto a = dump(540), b = dump(540), c = dump(540);
    a[0x54] = 0x01;
    b[0x54] = 0x02;
    c[0x54] = 0x03;
    fs::create_directories(dir.p / "Series One");
    write_file(dir.p / "a.bin", a);
    write_file(dir.p / "b.bin", b);
    write_file(dir.p / "Series One" / "c.bin", c);
    fs::create_directories(dir.p / "Empty Series");   // no .bin below: not listed
    nxrt::services::swkbdui::enable_prompt(true);

    // Root lists "> Series One", "a", "b" (folders first, A-Z).
    std::thread t = answer_when_posted({2});
    auto tag = amiibo::scan_bin(std::stop_token{});
    t.join();
    REQUIRE(tag.has_value());
    CHECK((*tag)[0x54] == 0x02);

    t = answer_when_posted({0, 1});       // into the folder, then past ".." to c
    tag = amiibo::scan_bin(std::stop_token{});
    t.join();
    REQUIRE(tag.has_value());
    CHECK((*tag)[0x54] == 0x03);

    t = answer_when_posted({0, 0, 1});    // into the folder, back up with "..", then a
    tag = amiibo::scan_bin(std::stop_token{});
    t.join();
    REQUIRE(tag.has_value());
    CHECK((*tag)[0x54] == 0x01);

    t = answer_when_posted({0, -1, 2});   // into the folder, B goes one folder up, then b
    tag = amiibo::scan_bin(std::stop_token{});
    t.join();
    REQUIRE(tag.has_value());
    CHECK((*tag)[0x54] == 0x02);

    t = answer_when_posted({-1});         // cancelled at the top: nothing is presented: nothing is presented
    CHECK(!amiibo::scan_bin(std::stop_token{}).has_value());
    t.join();

    std::stop_source src;                 // the game stops detection while the list is open: the question is withdrawn
    std::thread stopper([&] {
        for (int i = 0; i < 5000 && !nxrt::services::choiceui::pending(nullptr); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        src.request_stop();
    });
    CHECK(!amiibo::scan_bin(src.get_token()).has_value());
    stopper.join();
    CHECK_EQ(nxrt::services::choiceui::pending(nullptr), 0u);

    nxrt::services::swkbdui::enable_prompt(false);   // no overlay: the newest file below the folder, no question
    write_file(dir.p / "Series One" / "c.bin", c);
    tag = amiibo::scan_bin(std::stop_token{});
    REQUIRE(tag.has_value());
    CHECK((*tag)[0x54] == 0x03);
    nxrt::config_set("amiibo", "dir", "");
}
