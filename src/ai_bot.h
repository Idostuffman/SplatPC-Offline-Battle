#pragma once

#include "ai_director.h"
#include "ai_imitation.h"
#include "ai_map_nav.h"
#include "ai_perception.h"
#include "ai_types.h"
#include "ai_weapons.h"

#include <cstdint>
#include <vector>

namespace offline_battle::ai {

/**
 * Individual intelligent Splatoon bot brain driving KCL-aware movement,
 * velocity-predicted aiming with LOS & low-cover arc gating, weapon-class
 * tactics, ink economy, squid ambush/travel, retreat/heal, sub/special usage,
 * Super Jump safety, and wall-slide / unstuck recovery.
 */
class BotBrain {
public:
    void init(int slot, int team, int weapon_set_id, Difficulty difficulty, uint32_t match_seed = 0u);

    int slot() const { return slot_; }
    int team() const { return team_; }
    int weapon_set_id() const { return wp_.weapon_set_id; }
    BotState state() const { return state_; }
    TeamRole role() const { return role_; }
    Difficulty difficulty() const { return difficulty_; }
    int unstuck_count() const { return unstuck_count_; }

    void set_difficulty(Difficulty diff);

    /**
     * Computes one simulation tick (assumed ~60 Hz dt=1/60s) of bot controls
     * from observations, sensory snapshot, team directive, stage navigator,
     * and optional learned human imitation model.
     */
    BotControlOutput tick(const std::array<PlayerObservation, 8>& obs, const BotSenseSnapshot& sense,
                          const TeamDirective& directive, StageNavigator& nav,
                          const std::vector<float>& crowd_penalties, float dt, uint32_t frame_num,
                          const LearnedPlaystyleModel* learned = nullptr, float imitation_strength = 0.0f,
                          float match_progress = 0.5f);

private:
    void update_unstuck_detector(const PlayerObservation& me, const BotSenseSnapshot& sense,
                                 const TeamDirective& directive, StageNavigator& nav, float dt);
    Vec3 choose_detour_direction(const PlayerObservation& me, const StageNavigator& nav, const Vec3& blocked_dir) const;
    BotState choose_state(const PlayerObservation& me, const std::array<PlayerObservation, 8>& obs,
                          const BotSenseSnapshot& sense, const TeamDirective& directive, const StageNavigator& nav,
                          const DifficultyProfile& profile);
    Vec3 compute_aim_direction(const PlayerObservation& me, const PlayerObservation* target, const Vec3& move_dir,
                               const BotSenseSnapshot& sense, const TeamDirective& directive, const StageNavigator& nav,
                               const DifficultyProfile& profile, float dt);
    bool should_fire_weapon(const PlayerObservation& me, const PlayerObservation* target, const BotSenseSnapshot& sense,
                            const TeamDirective& directive, const StageNavigator& nav,
                            const DifficultyProfile& profile);
    bool should_use_sub(const PlayerObservation& me, const PlayerObservation* target, const BotSenseSnapshot& sense,
                        const TeamDirective& directive, const StageNavigator& nav, const DifficultyProfile& profile);
    bool should_use_special(const PlayerObservation& me, const PlayerObservation* target, const BotSenseSnapshot& sense,
                            const TeamDirective& directive, const StageNavigator& nav,
                            const DifficultyProfile& profile);
    int choose_superjump_slot(const PlayerObservation& me, const std::array<PlayerObservation, 8>& obs,
                              const StageNavigator& nav, const DifficultyProfile& profile,
                              const TeamDirective& directive);

    uint32_t next_rng();

    int slot_ = 1;
    int team_ = 0;
    Difficulty difficulty_ = Difficulty::Normal;
    WeaponProfile wp_{};
    BotState state_ = BotState::PaintTurf;
    TeamRole role_ = TeamRole::TurfPainter;

    // Subtle per-bot personality variance
    float aggression_bias_ = 1.0f;
    float caution_bias_ = 1.0f;

    Vec3 current_aim_{0.0f, 0.0f, 1.0f};
    Vec3 smooth_move_{0.0f, 0.0f, 0.0f};
    std::vector<int> path_;
    size_t path_idx_ = 0;
    int cached_goal_node_ = -1;
    uint32_t last_path_frame_ = 0;
    std::vector<Vec3> world_path_;
    size_t world_path_idx_ = 0;
    Vec3 cached_world_goal_{};
    uint32_t last_world_path_frame_ = 0;
    float prev_damage_ = 0.0f;
    int hit_alert_frames_ = 0;
    bool has_hit_alert_dir_ = false;
    Vec3 hit_alert_dir_{0.0f, 0.0f, 1.0f};

    // Weapon cadence & cooldown timers (frames)
    int fire_phase_frames_ = 0;
    int sub_cooldown_frames_ = 0;
    int special_cooldown_frames_ = 0;
    int sweep_phase_ = 0;
    int strafe_sign_ = 1;
    int strafe_flip_frames_ = 0;
    int jump_cooldown_frames_ = 0;
    bool prev_alive_ = false;
    bool has_entered_match_ = false;
    int spawn_superjump_check_frames_ = 0;
    int wall_climb_frames_ = 0;
    int swim_commit_frames_ = 0;
    int ink_swim_cycle_ = 0;
    int ambush_frames_ = 0;
    int puddle_paint_frames_ = 0;

    // Optional per-tick learned human imitation context
    const LearnedPlaystyleModel* cur_learned_ = nullptr;
    float cur_imit_w_ = 0.0f;
    float cur_match_progress_ = 0.5f;

    // Anti-feeding memory
    Vec3 last_death_pos_{};
    int death_avoid_frames_ = 0;

    // Unstuck tracker & committed wall-following detour
    Vec3 last_progress_pos_{};
    Vec3 anchor_progress_pos_{};
    Vec3 last_clear_pos_{};
    Vec3 detour_dir_{0.0f, 0.0f, 0.0f};
    bool has_progress_pos_ = false;
    int stalled_frames_ = 0;
    int anchor_frames_ = 0;
    int unstuck_frames_ = 0;
    int detour_frames_ = 0;
    int blacklisted_node_ = -1;
    int blacklist_frames_ = 0;
    int unstuck_tier_ = 0;
    int unstuck_count_ = 0;

    uint32_t rng_ = 0x9E3779B9u;
};

} // namespace offline_battle::ai
