// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "xc2_model_studio.h"
#include <cstddef>
#include <initializer_list>
#include <string_view>

namespace xc2::studio {
// Derived once during decode. No borrowed strings survive the model request.
struct ActorRigProfile {
    int32_t head = -1;
    int32_t track = -1;

    static bool character_materials(std::string_view path) {
        return path.starts_with("pc/") || path.starts_with("bl/") || path.starts_with("np/");
    }

    static bool supports_pose(bool hovering, uint32_t bones, int32_t track_index) {
        return !hovering && bones >= 4 && track_index >= 0;
    }

    template<class Lookup>
    static ActorRigProfile resolve(const ModelRequest& req, size_t matrices, Lookup lookup) {
        const auto first = [&](std::initializer_list<const char*> names) -> int32_t {
            for (const auto name : names) {
                if (!*name) continue;
                const auto id = lookup(name);
                if (id >= 0 && static_cast<size_t>(id) < matrices) return id;
            }
            return -1;
        };
        // Some BDAT centers stay pinned to the ground during jumps. Prefer
        // torso bones for tracking while honoring the explicit head for framing.
        const auto center = req.center_bone.c_str();
        return {first({req.head_bone.c_str(), "JU_head", "head", center, "JU_spB", "JU_spA"}),
                first({"JU_spB", "JU_spA", "JU_hip", "JU_spine", "JU_pelvis", center,
                       "JU_head", "head", "JU_root", "root"})};
    }
};
} // namespace xc2::studio
