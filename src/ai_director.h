#pragma once

#include "ai_imitation.h"
#include "ai_map_nav.h"
#include "ai_perception.h"
#include "ai_types.h"
#include "ai_weapons.h"

#include <array>
#include <vector>

namespace offline_battle::ai {

/** Shared tactical orders issued by a team's independent Director to one bot slot. */
struct TeamDirective {
    TeamRole role = TeamRole::TurfPainter;
    int assigned_lane = 0; // -1 left, 0 center, +1 right
    int goal_node = 8;
    Vec3 objective_pos{};
    Vec3 zone_half_extents{8.0f, 0.0f, 8.0f};
    Vec3 choke_pos{};
    int assist_ally_slot = -1;
    int focus_enemy_slot = -1;
    int follow_ally_slot = -1;
    Vec3 hunt_target_pos{};
    bool has_hunt_target = false;
    bool rally_to_ally = false;
    bool push_aggressively = false;
    bool protect_zone = false;
    bool ride_or_escort_objective = false;
    bool has_live_objective_pos = false;
    bool should_regroup = false;
    bool pop_rainmaker_barrier = false;
    bool pickup_rainmaker = false;
    bool is_rainmaker_carrier = false;
    bool hold_choke_ahead = false;
    bool paint_zone_interior = false;
};

/**
 * Independent per-team 4v4 AI Director.
 * Coordinates role assignments, anti-clumping lane spread, assist requests,
 * match-phase adaptations, and mode objectives without cross-team cheating.
 */
class TeamDirector {
public:
    TeamDirector() = default;

    void reset(int team);

    /**
     * Recomputes strategic assignments for bots on this team using only team-visible information
     * (allies' positions/weapons/distress + enemies currently spotted by teammates + live objective),
     * plus anti-clumping exploration bonuses and optional learned human spatial priors.
     */
    void update(int team, BattleRule rule, Difficulty difficulty, float match_progress,
                const std::array<PlayerObservation, 8>& obs, const StageNavigator& nav, uint32_t frame_num,
                const RankedObjectiveState* ranked_obj = nullptr, const PerceptionEngine* perception = nullptr,
                const LearnedPlaystyleModel* learned = nullptr, float imitation_strength = 0.0f,
                bool human_in_slot0 = false, bool human_rally_active = false);

    const TeamDirective& directive_for(int slot) const { return directives_[static_cast<size_t>(slot)]; }
    const std::vector<float>& node_crowd_penalties() const { return crowd_penalties_; }

private:
    int team_ = 0;
    std::array<TeamDirective, 8> directives_{};
    std::vector<float> crowd_penalties_;
    std::vector<uint32_t> node_last_visited_frame_;
    uint32_t last_update_frame_ = 0;
};

} // namespace offline_battle::ai
