#pragma once

#include "ai_stage_kcl.h"
#include "ai_types.h"

#include <array>
#include <vector>

namespace offline_battle::ai {

enum class NavNodeKind : uint8_t {
    AlphaSpawn = 0,
    BravoSpawn = 1,
    HomeTurf = 2,
    FlankLeft = 3,
    MidControl = 4,
    FlankRight = 5,
    HighPerch = 6,
    Objective = 7,
    EnemyTurf = 8,
};

struct NavNode {
    int id = 0;
    Vec3 pos{};
    NavNodeKind kind = NavNodeKind::HomeTurf;
    float radius = 4.0f;
    int lane = 0; // -1 left, 0 center, +1 right
    float elevation = 0.0f;
    float tactical_value = 1.0f;
};

struct NavEdge {
    int a = 0;
    int b = 0;
    float cost = 1.0f;
    float kcl_cost_mult = 1.0f;
    bool requires_paint = false;
    bool is_climb = false;
    bool is_flank = false;
    bool crosses_hazard = false;
};

/**
 * Strategic stage waypoint graph with A* pathfinding, KCL collision snapping,
 * water/pit keep-out guards, and runtime spawn calibration.
 */
class StageNavigator {
public:
    StageNavigator() = default;

    /** Builds the initial graph for official stage ID (0..15) centered around origin. */
    void init_for_stage(int stage_id, BattleRule rule);

    /** Attaches a loaded KCL collision mesh for terrain-aware node snapping, ledge guards, and ray steering. */
    void attach_collision_mesh(const StageCollisionMesh* kcl);
    const StageCollisionMesh* collision_mesh() const { return kcl_; }

    /**
     * Re-projects normalized stage waypoints onto exact runtime world coordinates observed
     * from Alpha and Bravo spawn positions so every map aligns cleanly regardless of rotation.
     */
    void calibrate_from_spawns(const Vec3& alpha_spawn, const Vec3& bravo_spawn);

    bool is_calibrated() const { return calibrated_; }
    int stage_id() const { return stage_id_; }
    BattleRule rule() const { return rule_; }
    float abnormal_y() const { return abnormal_y_; }
    float half_len() const { return half_len_; }
    float half_width() const { return half_width_; }
    float world_scale() const { return world_scale_; }
    float base_y() const { return base_y_; }
    const Vec3& stage_center() const { return center_; }
    const Vec3& alpha_to_bravo_dir() const { return forward_dir_; }

    const std::vector<NavNode>& nodes() const { return nodes_; }
    const std::vector<NavEdge>& edges() const { return edges_; }

    /** Nearest graph node to world position, penalizing extreme vertical drops. */
    int find_nearest_node(const Vec3& pos) const;

    /** Real KCL-derived 48x48 walkable navgrid + wall-free A* pathfinding + string-pull smoothing. */
    bool has_kcl_navgrid() const { return kcl_nav_ready_ && kcl_nav_walkable_count_ >= 16; }
    int kcl_nav_walkable_count() const { return kcl_nav_walkable_count_; }
    bool is_kcl_segment_clear(const Vec3& a, const Vec3& b) const;
    std::vector<Vec3> find_kcl_path(const Vec3& start_pos, const Vec3& goal_pos, const Vec3* avoid_pos = nullptr,
                                    float avoid_radius = 0.0f) const;

    /** A* pathfinding returning ordered node IDs from start to goal (inclusive). */
    std::vector<int> find_path_astar(int start_node, int goal_node, int team,
                                     const std::vector<float>& node_crowd_penalty,
                                     const std::vector<float>* danger_penalty = nullptr) const;

    /** Selects a high-value strategic destination node matching bot role, lane, phase, and exploration bonus. */
    int pick_goal_node(TeamRole role, int team, int preferred_lane, float match_progress,
                       const DifficultyProfile& profile, const std::vector<float>& crowd_penalty, uint32_t rng_val,
                       const std::vector<float>* exploration_bonus = nullptr) const;

    /** Injects KCL-validated learned human waypoints `{rel_u, rel_y, rel_v}` and their mirrored twins. */
    void inject_learned_waypoints(const std::vector<Vec3>& rel_uv_waypoints, int team_perspective = 0);

    /** Returns true if position sits dangerously near or below map fall-out height / water pit. */
    bool is_hazard_pos(const Vec3& pos) const;

    /** Returns true if stepping horizontally from `from` to `to` stays on solid walkable ground (no water/pit drop). */
    bool is_safe_step(const Vec3& from, const Vec3& to) const;

    /** Projects an out-of-bounds or edge-adjacent target safely back toward playable stage bounds. */
    Vec3 clamp_safe_pos(const Vec3& pos) const;

    /** Shared obstacle grid + KCL wall/ledge feelers to steer bots cleanly around walls and drops. */
    void record_obstacle(const Vec3& pos);
    float obstacle_penalty(const Vec3& pos) const;
    Vec3 steer_around_obstacles(const Vec3& pos, const Vec3& desired_dir_xz) const;

private:
    struct NormNodeTemplate {
        float u; // -1 (Alpha spawn) .. +1 (Bravo spawn)
        float v; // -1 (Left flank)  .. +1 (Right flank)
        float dy;
        NavNodeKind kind;
        int lane;
        float radius;
        float value;
    };

    struct NormEdgeTemplate {
        int a;
        int b;
        bool requires_paint;
        bool is_climb;
        bool is_flank;
    };

    static constexpr int kObstacleGridDim = 48;
    static constexpr int kKclNavDim = 48;

    struct KclNavCell {
        bool walkable = false;
        bool is_grate = false;
        bool reachable = false;
        float y = 0.0f;
        uint8_t adj_mask = 0u;
    };

    void rebuild_world_positions();
    void snap_nodes_and_edges_to_kcl();
    void build_kcl_navgrid();
    bool world_to_kcl_nav_cell(const Vec3& pos, int& gx, int& gz) const;
    Vec3 kcl_nav_cell_center(int gx, int gz) const;
    int find_nearest_kcl_cell(const Vec3& pos, int max_radius = 6) const;
    bool is_stage_water_keepout(const Vec3& pos) const;
    bool world_to_obs_cell(const Vec3& pos, int& cx, int& cz) const;

    const StageCollisionMesh* kcl_ = nullptr;

    int stage_id_ = 0;
    BattleRule rule_ = BattleRule::TurfWar;
    bool calibrated_ = false;
    float abnormal_y_ = -20.0f;
    float half_len_ = 88.0f;
    float half_width_ = 44.0f;
    float world_scale_ = 1.0f;
    float base_y_ = 0.0f;

    Vec3 center_{0.0f, 0.0f, 0.0f};
    Vec3 forward_dir_{0.0f, 0.0f, -1.0f};
    Vec3 right_dir_{1.0f, 0.0f, 0.0f};

    std::vector<NormNodeTemplate> norm_nodes_;
    std::vector<NormEdgeTemplate> norm_edges_;
    std::vector<NavNode> nodes_;
    std::vector<NavEdge> edges_;
    std::vector<std::vector<int>> adj_;
    std::array<uint8_t, kObstacleGridDim * kObstacleGridDim> obstacle_grid_{};

    bool kcl_nav_ready_ = false;
    float kcl_nav_min_x_ = 0.0f;
    float kcl_nav_min_z_ = 0.0f;
    float kcl_nav_cell_w_ = 1.0f;
    float kcl_nav_cell_h_ = 1.0f;
    int kcl_nav_walkable_count_ = 0;
    std::array<KclNavCell, kKclNavDim * kKclNavDim> kcl_nav_{};
};

} // namespace offline_battle::ai
