#pragma once

#include "ai_imitation.h"
#include "ai_types.h"
#include "gambit_addrs.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace offline_battle::ai {

class StageNavigator;

/**
 * Antithetic Evolution Strategies (OpenAI-ES) 4v4 self-play trainer.
 * Pits Alpha (champion + sigma * eps) against Bravo (champion - sigma * eps)
 * with mirrored weapon kits, scoring real in-game Splatoon mechanics (territory
 * claimed, enemy damage/splats, ink economy, retreat-heals, unstuck avoidance,
 * and ranked objective control) and updating `offline_battle_learned.bin`.
 */
class SelfPlayTrainer {
public:
    static SelfPlayTrainer& instance();

    /** Reads `OFFLINE_BATTLE_SELFPLAY*` env vars and seeds champion from ImitationManager. */
    void init(const std::string& mods_dir);

    /** Explicit programmatic configuration for deterministic unit tests. */
    void configure_for_test(const std::string& mods_dir, int target_matches, uint32_t tick_limit, float lr = 0.06f,
                            float sigma = 0.08f);

    bool enabled() const;
    uint32_t match_tick_limit() const;
    uint32_t completed_matches() const;
    uint32_t target_matches() const;

    /** Chooses the next `(stage_id, rule, roster_seed)` for continuous rotation. */
    void pick_next_match_setup(int& out_stage_id, BattleRule& out_rule, uint32_t& out_seed);

    /** Returns 4 balanced weapon IDs mirrored identically across Alpha and Bravo. */
    std::array<int, 4> pick_mirrored_team_weapons(uint32_t match_seed) const;

    /** Generates antithetic perturbation pair `(champion + sigma*eps, champion - sigma*eps)`. */
    void begin_match(int stage_id, BattleRule rule);

    /** Returns team policy (`0` = Alpha +eps, `1` = Bravo -eps). */
    const LearnedPlaystyleModel* model_for_team(int team) const;
    float imitation_weight() const;

    /** Accumulates real in-game mechanics rewards & spatial samples for one 60 Hz frame. */
    void record_tick(uint32_t match_frame, const std::array<PlayerObservation, 8>& obs,
                     const std::array<InkSample, 8>& foot_ink, const std::array<int, 8>& unstuck_counts,
                     const std::array<bool, 8>& shooting_flags, const RankedObjectiveState& ranked_obj,
                     const StageNavigator& nav);

    /** Records sampled per-bot state+action pairs for winning-team supervised MLP updates. */
    void record_bot_action(uint32_t match_frame, int team, const float features[kImitFeatureDim],
                           const BotControlOutput& out);

    /**
     * Applies momentum ES gradient step from `(alpha_score - bravo_score)`, fine-tunes
     * the MLP toward the winning team's actions, blends winning spatial heatmap + waypoints,
     * saves `offline_battle_learned.bin` + CSV log, and returns true if `target_matches`
     * has been reached.
     */
    bool finish_match(uint32_t total_frames);

    LearnedPlaystyleModel champion_snapshot() const;
    float last_alpha_score() const;
    float last_bravo_score() const;

private:
    SelfPlayTrainer() = default;

    static constexpr size_t kParamCount =
        static_cast<size_t>(kImitHiddenDim) * kImitFeatureDim + kImitHiddenDim +
        static_cast<size_t>(kImitActionDim) * kImitHiddenDim + kImitActionDim + 8u;

    struct SpatialSample {
        float rel_u = 0.0f;
        float rel_v = 0.0f;
        float rel_y = 0.0f;
    };
    struct ActionSample {
        float features[kImitFeatureDim]{};
        uint8_t action_flags = 0;
    };

    mutable std::mutex mutex_;
    bool enabled_ = false;
    uint32_t target_matches_ = 0;
    uint32_t completed_matches_ = 0;
    uint32_t tick_limit_ = 5400u;
    int fixed_rule_ = -1;  // -1 = cycle all 4 rules
    int fixed_stage_ = -1; // -1 = cycle all 16 stages
    float lr_ = 0.06f;
    float sigma_ = 0.08f;
    std::string csv_path_;
    bool csv_header_written_ = false;

    uint64_t rng_state_ = 0x9E3779B97F4A7C15ULL;
    uint32_t match_counter_ = 0;
    int cur_stage_id_ = 0;
    BattleRule cur_rule_ = BattleRule::TurfWar;
    std::chrono::steady_clock::time_point match_start_tp_{};

    LearnedPlaystyleModel champion_{};
    LearnedPlaystyleModel alpha_model_{};
    LearnedPlaystyleModel bravo_model_{};
    LearnedPlaystyleModel eval_opponent_{};
    bool eval_mode_ = false;
    std::array<float, kParamCount> eps_{};
    std::array<float, kParamCount> vel_{};

    // Per-match mechanics reward state
    float alpha_score_ = 0.0f;
    float bravo_score_ = 0.0f;
    float last_alpha_score_ = 0.0f;
    float last_bravo_score_ = 0.0f;
    std::array<uint8_t, kImitHeatmapDim * kImitHeatmapDim> cell_owner_{}; // 0=neutral, 1=Alpha, 2=Bravo
    std::array<std::array<uint8_t, kImitHeatmapDim * kImitHeatmapDim>, 8> bot_visited_{};
    std::array<float, 8> prev_damage_{};
    std::array<bool, 8> prev_alive_{};
    std::array<bool, 8> was_hurt_{};
    std::array<int, 8> prev_unstuck_{};
    std::array<uint32_t, 8> ticks_since_paint_gain_{};
    std::vector<SpatialSample> alpha_positions_;
    std::vector<SpatialSample> bravo_positions_;
    std::vector<ActionSample> alpha_actions_;
    std::vector<ActionSample> bravo_actions_;
};

} // namespace offline_battle::ai
