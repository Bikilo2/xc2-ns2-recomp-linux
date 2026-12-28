// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "xc2_nav_mesh.h"
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace xc2::lvb {
using Bytes = std::vector<uint8_t>;
using Point = nav::NavVec3;

inline uint32_t word(const Bytes &b, size_t at) {
    uint32_t v = 0;
    if (at <= b.size() && b.size() - at >= 4)
        std::memcpy(&v, b.data() + at, 4);
    return v;
}

inline std::map<std::string, Point> anchors(const Bytes &b) {
    if (b.size() < 32 || std::memcmp(b.data(), "LVLB", 4))
        return {};
    size_t xf = 0, info = 0, strings = 0, limit = 0, nx = 0, ni = 0;
    for (size_t off = 32; off + 32 <= b.size();) {
        const size_t len = word(b, off + 4), n = word(b, off + 12);
        if (len < 32 || len > b.size() - off)
            return {};
        const auto *tag = b.data() + off;
        if (!std::memcmp(tag, "XFRM", 4)) {
            if (xf || n > (len - 32) / 64)
                return {};
            xf = off + 32;
            nx = n;
        } else if (!std::memcmp(tag, "INFO", 4)) {
            if (info || n > (len - 32) / 16)
                return {};
            info = off + 32;
            ni = n;
        } else if (!std::memcmp(tag, "STRG", 4)) {
            if (strings)
                return {};
            strings = off + 32;
            limit = off + len;
        }
        off += len;
    }
    if (!xf || !info || !strings)
        return {};
    std::map<std::string, Point> result;
    std::set<std::string> seen;
    for (size_t j = 0; j < ni; ++j) {
        const size_t key = strings + word(b, info + j * 16), index = word(b, info + j * 16 + 8);
        if (key >= limit || key == strings || b[key - 1] || !b[key])
            continue;
        const auto *start = reinterpret_cast<const char *>(b.data() + key);
        const auto *end = static_cast<const char *>(std::memchr(start, 0, limit - key));
        if (!end)
            continue;
        std::string name(start, end);
        if (!seen.insert(name).second) {
            result.erase(name);
            continue;
        }
        if (index >= nx)
            continue;
        Point p{};
        static_assert(sizeof(p) == 12);
        std::memcpy(&p, b.data() + xf + index * 64, sizeof(p));
        if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z))
            result.emplace(name, p);
    }
    return result;
}

} // namespace xc2::lvb
