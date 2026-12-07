#pragma once

#include "ai_types.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace offline_battle::ai {

struct BotSenseSnapshot;
struct TeamDirective;
class StageNavigator;

constexpr int kImitFeatureDim = 16;
constexpr int kImitHiddenDim = 16;
constexpr int kImitActionDim = 4; // 0=shoot, 1=squid, 2=jump, 3=sub
constexpr int kImitHeatmapDim = 24;
constexpr int kImitMaxStageWaypoints = 16;
constexpr int kImitMaxStoredSamples = 250000;

struct DemoCollectionStats {
    uint32_t files_loaded = 0;
    uint32_t duplicate_files_skipped = 0;
    uint32_t total_matches = 0;
    uint32_t total_samples = 0;
    uint32_t stages_mask = 0;
    std::array<uint32_t, 16> stage_samples{};
    std::array<uint32_t, 4> rule_samples{};
    std::array<uint32_t, 7> weapon_class_samples{};
};

struct DemoSample {
    uint8_t stage_id = 0;
    uint8_t rule = 0;
    uint8_t weapon_class = 0;
    uint8_t action_flags = 0; // bit0=shoot, bit1=squid, bit2=jump, bit3=sub, bit4=special
    float rel_u = 0.0f;       // team-relative longitudinal position [-1.2..+1.2]
    float rel_v = 0.0f;       // team-relative lateral position [-1.2..+1.2]
    float rel_y = 0.0f;       // height relative to stage base_y
    float aim_pitch = 0.0f;
    float features[kImitFeatureDim]{};
};

struct ImitationPrediction {
    bool valid = false;
    float shoot_prob = 0.5f;
    float squid_prob = 0.5f;
    float jump_prob = 0.0f;
    float sub_prob = 0.0f;
};

struct LearnedPlaystyleModel {
    uint32_t magic = 0x53504C4Du; // 'SPLM'
    uint32_t version = 1u;
    uint32_t matches_recorded = 0;
    uint32_t total_samples = 0;
    uint32_t stages_covered_mask = 0;
    float train_loss = 0.0f;
    float train_accuracy = 0.0f;

    float stage_heatmap[16][kImitHeatmapDim * kImitHeatmapDim]{};
    uint8_t stage_waypoint_count[16]{};
    Vec3 stage_waypoints[16][kImitMaxStageWaypoints]{}; // stores {rel_u, rel_y, rel_v}

    float w1[kImitHiddenDim][kImitFeatureDim]{};
    float b1[kImitHiddenDim]{};
    float w2[kImitActionDim][kImitHiddenDim]{};
    float b2[kImitActionDim]{};

    float learned_swim_rate = 0.65f;
    float learned_paint_on_friendly_rate = 0.12f;
    float learned_refill_ink_thresh = 0.24f;
    float learned_retreat_damage_thresh = 52.0f;
    float learned_flank_width = 0.55f;
    float learned_paint_pitch = -0.24f;
    float learned_aggression = 1.0f;
    float learned_jump_combat_rate = 0.08f;
};

/** Converts world position to team-relative normalized stage coords (rel_u: -1 home..+1 enemy, rel_v: left..right). */
void world_to_team_uv(const Vec3& pos, const StageNavigator& nav, int team, float& rel_u, float& rel_v, float& rel_y);

/** Converts team-relative normalized stage coords back into world space using `nav` axes & scale. */
Vec3 team_uv_to_world(float rel_u, float rel_v, float rel_y, const StageNavigator& nav, int team);

/** Extracts the 16 normalized local-state features used both for recording human demos and bot MLP inference. */
void extract_imitation_features(const PlayerObservation& me, const BotSenseSnapshot& sense,
                                const TeamDirective& directive, const StageNavigator& nav, float match_progress,
                                float out[kImitFeatureDim]);

/** Runs forward pass of a trained LearnedPlaystyleModel's 16->16->4 MLP on `features`. */
ImitationPrediction evaluate_mlp(const LearnedPlaystyleModel& model, const float features[kImitFeatureDim]);

/** Queries smoothed visitation heatmap intensity [0..1] for `stage_id` at `(rel_u, rel_v)`. */
float query_model_heatmap(const LearnedPlaystyleModel& model, int stage_id, float rel_u, float rel_v);

/** Reads a single `.splatdemo` / `.bin` human demo file and optionally computes its 64-bit FNV-1a fingerprint. */
bool read_demo_file(const std::string& path, uint32_t& out_matches, std::vector<DemoSample>& out_samples,
                    uint64_t* out_fingerprint = nullptr);

/** Writes a portable `.splatdemo` / `.bin` demo file. */
bool write_demo_file(const std::string& path, uint32_t matches, const std::vector<DemoSample>& samples);

/** Reads a trained `offline_battle_learned.bin` model file. */
bool read_learned_model_file(const std::string& path, LearnedPlaystyleModel& out_model);

/** Writes a trained `offline_battle_learned.bin` model file. */
bool write_learned_model_file(const std::string& path, const LearnedPlaystyleModel& model);

/** Loads the official pre-trained AI model embedded directly inside the mod binary. */
bool load_builtin_learned_model(LearnedPlaystyleModel& out_model);

/**
 * Loads and merges all valid `.bin` / `.splatdemo` files across explicit files or directories,
 * deduplicating identical files by 64-bit content fingerprint.
 */
DemoCollectionStats load_all_demo_files_from_paths(const std::vector<std::string>& paths, uint32_t& out_matches,
                                                   std::vector<DemoSample>& out_samples);

/** Trains heatmaps, waypoints, tactical priors, and the 16->16->4 MLP purely from `samples`. */
LearnedPlaystyleModel train_model_from_samples(uint32_t matches, const std::vector<DemoSample>& samples);

/** Averages MLP weights, tactical priors, and per-stage heatmaps across parallel worker models. */
bool merge_learned_models(const std::vector<LearnedPlaystyleModel>& models,
                          const LearnedPlaystyleModel* base_model,
                          LearnedPlaystyleModel& out_model,
                          bool es_batch_scale = false);

/** Re-extracts up to `kImitMaxStageWaypoints` well-separated `(rel_u, rel_y, rel_v)` peaks from `model.stage_heatmap[stage_id]`. */
void rebuild_stage_waypoints_from_heatmap(LearnedPlaystyleModel& model, int stage_id,
                                          const float* mean_rel_y_grid = nullptr);

/** Exports a human-readable & machine-readable JSON analytics report of a demo pack + trained model. */
bool write_dataset_json_report(const std::string& out_json_path, const DemoCollectionStats& stats,
                               const LearnedPlaystyleModel& model, const std::vector<DemoSample>& samples);

/**
 * Thread-safe singleton managing human Slot 0 demo capture, binary persistence,
 * multi-contributor pack merging/export, neural & spatial training, and bot inference queries.
 */
class ImitationManager {
public:
    static ImitationManager& instance();

    void set_data_dir(const std::string& mods_dir);

    void begin_match(int stage_id, BattleRule rule);
    void record_sample(const DemoSample& sample);
    bool finish_match_and_train(bool auto_train = true);
    bool train_from_saved_demos();
    bool export_shareable_pack(bool local_only, std::string& out_demo_path, std::string& out_json_path) const;
    bool apply_selfplay_model(const LearnedPlaystyleModel& model);
    bool restore_builtin_model();
    void reset_all_data();

    ImitationPrediction predict(const float features[kImitFeatureDim]) const;
    float query_stage_heatmap(int stage_id, float rel_u, float rel_v) const;
    std::vector<Vec3> get_stage_waypoints_uv(int stage_id) const;
    LearnedPlaystyleModel snapshot_model() const;
    uint32_t current_match_samples() const;
    uint32_t loaded_demo_file_count() const;
    uint32_t local_recorded_matches() const;
    bool using_builtin_model() const;
    std::string export_dir() const;

private:
    ImitationManager() = default;

    bool load_model_locked();
    bool save_model_locked() const;

    mutable std::mutex mutex_;
    std::string data_dir_;
    std::string demo_file_path_;
    std::string model_file_path_;
    std::string export_dir_;

    int cur_stage_id_ = 0;
    BattleRule cur_rule_ = BattleRule::TurfWar;
    uint32_t loaded_demo_files_ = 0;
    uint32_t local_recorded_matches_ = 0;
    bool using_builtin_model_ = false;
    std::vector<DemoSample> match_buffer_;
    LearnedPlaystyleModel model_{};
};

} // namespace offline_battle::ai
