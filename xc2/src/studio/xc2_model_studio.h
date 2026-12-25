// SPDX-License-Identifier: GPL-3.0-or-later
// Conduit Ontos / StudioViewport — Game-agnostic Vulkan offscreen 3D model showcase & portrait cache
// integrated into ConduitRT's ModalHub canvas (zero GPU cost when idle or static).
#pragma once

#include <cstdint>
#include <string>

namespace xc2::studio {

enum class CameraPreset : uint8_t {
    Full = 0,
    Head = 1,
};

struct ModelRequest {
    std::string key;                // stable cache key (e.g. "en/en010211|idle")
    std::string model_path;         // archive path stem under /model/ (e.g. "en/en010211", "bl/bl140101")
    std::string motion_path;        // optional .mot stem under /model/ (e.g. "en/en010201", "bl/bl000101")
    std::string clip_suffix;        // optional clip suffix (e.g. "idle")
    std::string head_bone;          // preferred head framing bone (e.g. "JU_head")
    std::string center_bone;        // preferred torso center bone (e.g. "JU_spA" / "JU_spB")
    // Optional mounted attachment (e.g. Aegis Sword "wp/wp010101" on "EX_wp_R").
    std::string attach_model_path;
    std::string attach_motion_path;
    std::string attach_clip_suffix;
    std::string attach_bone;
};

struct ViewportStatus {
    uint64_t tex_handle = 0;        // opaque HUD texture handle for CanvasBuildCtx::emit_sdf (0 if not ready)
    bool loading = false;
    bool failed = false;
    bool has_model = false;
    CameraPreset preset = CameraPreset::Full;
    std::string active_key;
    uint32_t vert_count = 0;
    uint32_t submesh_count = 0;
    uint32_t tex_count = 0;
    uint32_t clip_count = 0;
};

// Starts background decode worker and registers the Pre-Canvas Vulkan render hook. Idempotent.
void init();
void shutdown();

// Toggle active visibility (when false, pre-canvas hook returns immediately with 0 GPU work).
void set_active(bool active);

// Requests a model to be loaded asynchronously and displayed in the 3D viewport.
void request_model(const ModelRequest& req);

// Camera interaction (marks viewport dirty so only changed frames re-render).
void set_camera_preset(CameraPreset preset);
void reset_camera();
void orbit(float dyaw_rad, float dpitch_rad);
void zoom(float wheel_steps);

ViewportStatus status();

// Returns a cached HUD texture handle for `key`'s portrait (0 if not yet uploaded).
// Strictly read-only: safe to call inside ModalHub on_draw().
uint64_t portrait_texture(const std::string& key);

// Called from on_tick() to lazily check disk cache, queue missing visible portraits for background
// baking (lower priority than the active 3D viewport), and upload pending portraits on the present thread.
void preload_portrait(const std::string& key);
void queue_portrait_bake(const ModelRequest& req);
void pump_portraits();

// Computes a deterministic model cache key for a monster or blade entry.
std::string make_key(const std::string& model_path, const std::string& attach_model_path = {});

}  // namespace xc2::studio
