// SPDX-License-Identifier: GPL-3.0-or-later
// Linux host-code symbolisation. The Windows build reads MSVC linker maps (diag/symbols.cpp); here the dynamic symbol table answers through
// dladdr (build with -rdynamic to name functions of the executable itself). Guest symbol names work the same as on Windows.
#ifndef NXRT_LINUX
#error "symbols_posix.cpp is part of the Linux build only"
#endif
#include "nxrt/symbols.h"

#include <cxxabi.h>
#include <cstring>
#include <dlfcn.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace nxrt {
namespace {

std::mutex g_mu;
struct GuestEntry { uint64_t addr; std::string module, name; };
std::vector<GuestEntry> g_guest;

std::string demangle(const char* n) {
    int st = 0;
    char* d = abi::__cxa_demangle(n, nullptr, nullptr, &st);
    std::string out = st == 0 && d ? d : n;
    std::free(d);
    return out;
}
std::string base_name(const char* p) { const char* s = p ? std::strrchr(p, '/') : nullptr; return s ? s + 1 : (p ? p : "?"); }

}  // namespace

size_t symbols_load_map(const char*) { return 1; }   // dladdr is always available: report it as loaded
std::string symbols_map_path() { return {}; }
size_t symbols_load_map_text(const std::string&) { return 0; }
size_t symbols_count() { return 1; }
size_t symbols_load_image_map(void*, const char*) { return 0; }
size_t symbols_load_image_map_text(void*, const std::string&) { return 0; }
size_t symbols_image_count() { return 0; }
std::string symbols_maps_report() { return "host symbols: dladdr (no linker map on Linux)\n"; }
std::string symbols_self_check() { return "ok (dladdr)"; }

SymbolInfo symbols_lookup(uint64_t host_addr) {
    SymbolInfo si;
    si.module = "?";
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(host_addr), &info) && info.dli_fbase) {
        si.module = base_name(info.dli_fname);
        si.offset = host_addr - reinterpret_cast<uint64_t>(info.dli_fbase);
        if (info.dli_sname) {
            si.symbol = demangle(info.dli_sname);
            si.sym_offset = host_addr - reinterpret_cast<uint64_t>(info.dli_saddr);
            si.from_map = true;
        }
    }
    return si;
}
std::string symbols_describe(uint64_t host_addr) {   // same shape as the Windows one: module+0xOFF (name+0xOFF)
    const SymbolInfo si = symbols_lookup(host_addr);
    char b[40];
    if (si.module == "?") { std::snprintf(b, sizeof b, "0x%016llx", static_cast<unsigned long long>(host_addr)); return b; }
    std::snprintf(b, sizeof b, "+0x%016llx", static_cast<unsigned long long>(si.offset));
    std::string out = si.module + b;
    if (!si.symbol.empty()) {
        std::snprintf(b, sizeof b, "+0x%016llx)", static_cast<unsigned long long>(si.sym_offset));
        out += " (" + si.symbol.substr(0, 120) + b;
    }
    return out;
}

// One line per symbol, ascending address: 0x<guest VA> TAB <module> TAB <name>. '#' starts a comment line (same file as on Windows).
size_t symbols_load_guest_names_text(const std::string& text) {
    std::vector<GuestEntry> v;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        char* end = nullptr;
        const unsigned long long va = std::strtoull(line.c_str(), &end, 16);
        if (end == line.c_str()) continue;
        std::string name = line.substr(t2 + 1);
        if (name.empty()) continue;
        v.push_back({va, line.substr(t1 + 1, t2 - t1 - 1), std::move(name)});
    }
    std::sort(v.begin(), v.end(), [](const GuestEntry& a, const GuestEntry& b) { return a.addr < b.addr; });
    std::lock_guard<std::mutex> lk(g_mu);
    g_guest = std::move(v);
    return g_guest.size();
}
size_t symbols_load_guest_names(const char* names_path) {
    if (!names_path || !*names_path) return 0;
    std::ifstream in(names_path);
    if (!in) { std::lock_guard<std::mutex> lk(g_mu); g_guest.clear(); return 0; }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return symbols_load_guest_names_text(text);
}
size_t symbols_guest_count() { std::lock_guard<std::mutex> lk(g_mu); return g_guest.size(); }
// Exact match only: an unexported function keeps the map's own f_<VA>, which is true.
std::string symbols_describe_guest(uint64_t addr) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = std::lower_bound(g_guest.begin(), g_guest.end(), addr, [](const GuestEntry& e, uint64_t a) { return e.addr < a; });
    if (it != g_guest.end() && it->addr == addr) return it->module + "!" + it->name;
    char b[40];
    std::snprintf(b, sizeof b, "f_%llx", static_cast<unsigned long long>(addr));
    return b;
}

}  // namespace nxrt
