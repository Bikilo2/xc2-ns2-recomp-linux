// SPDX-License-Identifier: GPL-3.0-or-later
// Asynchronous host-side XC2 NavMesh loader (.winvhe / .winvda from the player's own bf2.arh / bf2.ard)
// and A* walkable pathfinder. Runs entirely on a background worker thread so the render thread never stalls.
#pragma once
#include <cstdint>
#include <string>
#include <optional>
#include <vector>

namespace xc2::nav {

struct NavVec3 {
    float x = 0.f;
    float y = 0.f;
    float z = 0.f;
};

enum class Stage { None, Shortcut, Climb, Jump, Warp };

enum class RouteIssue { None, StartOff, StartAmbiguous, GoalOff, GoalAmbiguous, Disconnected, Corridor };

struct PathResult {
    RouteIssue issue = RouteIssue::None;
    int start_component = -1, goal_component = -1;
    NavVec3 start_snap{}, goal_snap{};
    Stage stage = Stage::None;
    std::string action_key;
    NavVec3 entry{};
    bool truncated = false;
    std::string map_res;
    NavVec3 goal{};  // Original request, also for a staged route
    std::vector<NavVec3> points;  // 3D world-space walkable path from player -> primary objective
    float path_len = 0.f;         // total walkable length in meters
    bool loaded = false;          // true once the map's NavMesh is ready
    bool reachable = false;       // true if A* found a walkable path (full or best-effort partial)
    bool partial = false;         // true for a route to a field action. Never bridges an unverified gap.
    size_t poly_count = 0;
};

struct LvbLandmark {
    NavVec3 pos;
    uint32_t hash_id = 0;
    std::string name;  // e.g. "landmark_ma17a_001"
};

struct OffMapLandmark {
    NavVec3 pos;
    uint32_t msg_id = 0;          // -> fld_landmark [443] (Level-3 bottom skip-travel landmark name)
    uint32_t menu_group = 0;      // -> MNU_MapGroup.disp_name -> fld_mapinfo [444] (Level-2 sub-area)
    uint32_t menu_map_image = 0;  // -> MNU_MapInfo.disp_name -> fld_mapinfo [444] (fallback floor/zone)
    uint8_t category = 0;         // <= 1 = Skip-Travel Landmark
};

// Initialize / shut down the background worker (safe to call multiple times).
void mesh_init(const std::string& romfs_dir);
void mesh_shutdown();

// Non-blocking: submits the latest (map_res, player_pos, goal_pos) to the background worker if moved enough,
// and copies the latest completed PathResult snapshot for the render thread.
void mesh_update_and_get(const std::string& map_res, NavVec3 player, NavVec3 goal, PathResult& out,
                         uint32_t map_id, uint64_t visit, bool codex);

// Separate, latest-only request on the mesh worker. Does not replace the HUD path.
// Prefer the shortest confirmed walk. A negative result means no connected sample.
enum class RouteKind : uint8_t { Unknown = 0, Complete = 1, Partial = 2, Viewpoint = 3 };

struct LandmarkEstimate {
    int index = -1;
    RouteKind kind = RouteKind::Unknown;
    float walk_len = 0.f;  // valid when kind != Unknown; full walk only when Complete
    Stage stage = Stage::None;
    std::string action_key;
};

uint64_t request_patrol(const std::string& map, NavVec3 player, std::vector<NavVec3> goals);
bool poll_patrol(uint64_t ticket, int& choice, std::optional<NavVec3>* observation = nullptr);
uint64_t request_landmark(const std::string& map, std::vector<NavVec3> starts,
                          std::vector<NavVec3> goals, bool patrol, uint32_t map_id = 0);
bool poll_landmarks(uint64_t ticket, std::vector<LandmarkEstimate>& out, bool* stale = nullptr);

// Cached lightweight lookup of /gmk/<map_res>_landmark.lvb from bf2.arh/bf2.ard.
bool mesh_get_map_landmarks(const std::string& map_res, std::vector<LvbLandmark>& out);

// Cached 3-level cross-map Skip-Travel helpers (reads /bdat/common_gmk.bdat + /gmk/<res>_{landmark,npc}.lvb on demand).
bool mesh_get_offmap_landmarks(const std::string& map_res, std::vector<OffMapLandmark>& out);
bool mesh_find_offmap_npc_pos(const std::string& map_res, uint32_t npc_id, NavVec3& out_pos);

// Host table access for read-only archive consumers. Row numbers are zero-based.
struct ArchiveTable {
    std::vector<uint8_t> bytes;
    uint32_t first = 0, count = 0;
    bool load(const std::vector<uint8_t>& container, const std::string& table);
    uint32_t number(uint32_t row, const char* column) const;
    std::string text(uint32_t row, const char* column) const;
};

// Read an indexed file (e.g. "/menu/image/face.wilay") from the player's own bf2.arh/bf2.ard (decompresses xbc1 if needed).
bool read_archive_file(const std::string& lower_path, std::vector<uint8_t>& out);

// Fast O(1) existence check against the loaded bf2.arh index (zero disk/decompression I/O).
bool archive_file_exists(const std::string& lower_path);


// The Latin-script message table for archive names: the game's German one for a German title, else English.
const char* latin_message_path();

}  // namespace xc2::nav
