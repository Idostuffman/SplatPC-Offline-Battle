#include "ai_selfplay.h"

#include "ai_map_nav.h"
#include "ai_weapons.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace offline_battle::ai {

namespace {

uint64_t xorshift64(uint64_t& state) {
    if (state == 0ULL) state = 0x9E3779B97F4A7C15ULL;
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545F4914F6CDD1DULL;
}

float rand_uniform01(uint64_t& state) {
    const uint32_t bits = static_cast<uint32_t>(xorshift64(state) >> 40);
    return (static_cast<float>(bits) + 0.5f) / 16777216.0f;
}

float rand_gaussian(uint64_t& state) {
    const float u1 = std::max(1e-6f, rand_uniform01(state));
    const float u2 = rand_uniform01(state);
    return std::sqrt(-2.0f * std::log(u1)) * std::cos(6.2831853f * u2);
}

std::string lower_ascii(const char* s) {
    if (!s) return {};
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

int parse_rule_env(const char* s) {
    const std::string v = lower_ascii(s);
    if (v.empty() || v == "all") return -1;
    if (v == "turf" || v == "turf_war" || v == "0") return static_cast<int>(BattleRule::TurfWar);
    if (v == "zones" || v == "splat_zones" || v == "1") return static_cast<int>(BattleRule::SplatZones);
    if (v == "tower" || v == "tower_control" || v == "2") return static_cast<int>(BattleRule::TowerControl);
    if (v == "rainmaker" || v == "3") return static_cast<int>(BattleRule::Rainmaker);
    return -1;
}

int parse_stage_env(const char* s) {
    const std::string v = lower_ascii(s);
    if (v.empty() || v == "all" || v == "-1") return -1;
    char* end = nullptr;
    const long val = std::strtol(v.c_str(), &end, 10);
    if (end != v.c_str() && val >= 0 && val < 16) return static_cast<int>(val);
    return -1;
}

int uv_cell(float uv) {
    const float n = std::clamp((uv + 1.0f) * 0.5f, 0.0f, 0.9999f);
    return std::clamp(static_cast<int>(n * kImitHeatmapDim), 0, kImitHeatmapDim - 1);
}

void init_baseline_champion(LearnedPlaystyleModel& m) {
    m = LearnedPlaystyleModel{};
    uint64_t seed = 0x51A7BEEFCAFE1234ULL;
    const float s1 = std::sqrt(2.0f / static_cast<float>(kImitFeatureDim)) * 0.45f;
    const float s2 = std::sqrt(2.0f / static_cast<float>(kImitHiddenDim)) * 0.35f;
    for (int i = 0; i < kImitHiddenDim; ++i) {
        m.b1[i] = 0.0f;
        for (int j = 0; j < kImitFeatureDim; ++j) {
            m.w1[i][j] = rand_gaussian(seed) * s1;
        }
    }
    for (int a = 0; a < kImitActionDim; ++a) {
        m.b2[a] = (a == 0) ? 0.3f : (a == 1 ? 0.1f : -1.4f);
        for (int i = 0; i < kImitHiddenDim; ++i) {
            m.w2[a][i] = rand_gaussian(seed) * s2;
        }
    }
    m.learned_swim_rate = 0.65f;
    m.learned_paint_on_friendly_rate = 0.12f;
    m.learned_refill_ink_thresh = 0.24f;
    m.learned_retreat_damage_thresh = 52.0f;
    m.learned_flank_width = 0.55f;
    m.learned_paint_pitch = -0.24f;
    m.learned_aggression = 1.0f;
    m.learned_jump_combat_rate = 0.08f;
    m.total_samples = 200u;
}

void clamp_model_params(LearnedPlaystyleModel& m) {
    for (int i = 0; i < kImitHiddenDim; ++i) {
        m.b1[i] = std::clamp(m.b1[i], -4.0f, 4.0f);
        for (int j = 0; j < kImitFeatureDim; ++j) {
            m.w1[i][j] = std::clamp(m.w1[i][j], -4.0f, 4.0f);
        }
    }
    for (int a = 0; a < kImitActionDim; ++a) {
        m.b2[a] = std::clamp(m.b2[a], -4.0f, 4.0f);
        for (int i = 0; i < kImitHiddenDim; ++i) {
            m.w2[a][i] = std::clamp(m.w2[a][i], -4.0f, 4.0f);
        }
    }
    m.learned_swim_rate = std::clamp(m.learned_swim_rate, 0.15f, 0.98f);
    m.learned_paint_on_friendly_rate = std::clamp(m.learned_paint_on_friendly_rate, 0.02f, 0.50f);
    m.learned_refill_ink_thresh = std::clamp(m.learned_refill_ink_thresh, 0.10f, 0.45f);
    m.learned_retreat_damage_thresh = std::clamp(m.learned_retreat_damage_thresh, 25.0f, 85.0f);
    m.learned_flank_width = std::clamp(m.learned_flank_width, 0.15f, 0.95f);
    m.learned_paint_pitch = std::clamp(m.learned_paint_pitch, -0.55f, -0.05f);
    m.learned_aggression = std::clamp(m.learned_aggression, 0.55f, 1.50f);
    m.learned_jump_combat_rate = std::clamp(m.learned_jump_combat_rate, 0.0f, 0.45f);
    if (m.total_samples < 200u) m.total_samples = 200u;
}

// Visits every trainable parameter in fixed order together with its physical step scale.
template <typename Fn> void visit_model_params(LearnedPlaystyleModel& m, Fn&& fn) {
    size_t idx = 0;
    for (int i = 0; i < kImitHiddenDim; ++i) {
        for (int j = 0; j < kImitFeatureDim; ++j) {
            fn(idx++, m.w1[i][j], 1.0f);
        }
    }
    for (int i = 0; i < kImitHiddenDim; ++i) {
        fn(idx++, m.b1[i], 1.0f);
    }
    for (int a = 0; a < kImitActionDim; ++a) {
        for (int i = 0; i < kImitHiddenDim; ++i) {
            fn(idx++, m.w2[a][i], 1.0f);
        }
    }
    for (int a = 0; a < kImitActionDim; ++a) {
        fn(idx++, m.b2[a], 1.0f);
    }
    fn(idx++, m.learned_swim_rate, 0.5f);
    fn(idx++, m.learned_paint_on_friendly_rate, 0.3f);
    fn(idx++, m.learned_refill_ink_thresh, 0.25f);
    fn(idx++, m.learned_retreat_damage_thresh, 12.0f);
    fn(idx++, m.learned_flank_width, 0.5f);
    fn(idx++, m.learned_paint_pitch, 0.25f);
    fn(idx++, m.learned_aggression, 0.5f);
    fn(idx++, m.learned_jump_combat_rate, 0.3f);
}

void blend_winning_heatmap(LearnedPlaystyleModel& champion, int stage_id,
                           const std::vector<Vec3>& uv_samples) {
    if (stage_id < 0 || stage_id >= 16 || uv_samples.empty()) return;

    std::array<float, kImitHeatmapDim * kImitHeatmapDim> raw{};
    std::array<float, kImitHeatmapDim * kImitHeatmapDim> sum_y{};
    std::array<int, kImitHeatmapDim * kImitHeatmapDim> cnt_y{};
    for (const auto& s : uv_samples) {
        const int cx = uv_cell(s.x);
        const int cz = uv_cell(s.z);
        const int idx = cz * kImitHeatmapDim + cx;
        raw[static_cast<size_t>(idx)] += 1.0f;
        sum_y[static_cast<size_t>(idx)] += s.y;
        ++cnt_y[static_cast<size_t>(idx)];
    }

    std::array<float, kImitHeatmapDim * kImitHeatmapDim> smooth{};
    std::array<float, kImitHeatmapDim * kImitHeatmapDim> mean_y{};
    float max_v = 1e-4f;
    for (int z = 0; z < kImitHeatmapDim; ++z) {
        for (int x = 0; x < kImitHeatmapDim; ++x) {
            float acc = 0.0f;
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = std::clamp(x + dx, 0, kImitHeatmapDim - 1);
                    const int nz = std::clamp(z + dz, 0, kImitHeatmapDim - 1);
                    const float w = (dx == 0 && dz == 0) ? 0.40f : 0.075f;
                    acc += raw[static_cast<size_t>(nz * kImitHeatmapDim + nx)] * w;
                }
            }
            const int idx = z * kImitHeatmapDim + x;
            smooth[static_cast<size_t>(idx)] = acc;
            if (acc > max_v) max_v = acc;
            if (cnt_y[static_cast<size_t>(idx)] > 0) {
                mean_y[static_cast<size_t>(idx)] =
                    sum_y[static_cast<size_t>(idx)] / static_cast<float>(cnt_y[static_cast<size_t>(idx)]);
            }
        }
    }

    const uint32_t bit = 1u << static_cast<uint32_t>(stage_id);
    const bool had_stage = (champion.stages_covered_mask & bit) != 0u;
    const float alpha_ema = had_stage ? 0.15f : 1.0f;
    for (int i = 0; i < kImitHeatmapDim * kImitHeatmapDim; ++i) {
        const float norm_val = std::clamp(smooth[static_cast<size_t>(i)] / max_v, 0.0f, 1.0f);
        champion.stage_heatmap[stage_id][i] =
            champion.stage_heatmap[stage_id][i] * (1.0f - alpha_ema) + norm_val * alpha_ema;
    }
    champion.stages_covered_mask |= bit;
    rebuild_stage_waypoints_from_heatmap(champion, stage_id, mean_y.data());
}

} // namespace

SelfPlayTrainer& SelfPlayTrainer::instance() {
    static SelfPlayTrainer inst;
    return inst;
}

void SelfPlayTrainer::init(const std::string& mods_dir) {
    std::lock_guard lock(mutex_);
    const char* sp = std::getenv("OFFLINE_BATTLE_SELFPLAY");
    enabled_ = (sp && sp[0] != '\0' && std::strcmp(sp, "0") != 0);
    completed_matches_ = 0;
    match_counter_ = 0;
    if (const char* sidx = std::getenv("OFFLINE_BATTLE_SELFPLAY_START_IDX"); sidx && *sidx) {
        match_counter_ = static_cast<uint32_t>(std::strtoul(sidx, nullptr, 10));
    }
    eval_mode_ = false;
    vel_.fill(0.0f);
    eps_.fill(0.0f);
    last_alpha_score_ = 0.0f;
    last_bravo_score_ = 0.0f;

    if (!enabled_) return;

    if (const char* sd = std::getenv("OFFLINE_BATTLE_SELFPLAY_SEED"); sd && *sd) {
        rng_state_ = static_cast<uint64_t>(std::strtoull(sd, nullptr, 0));
    } else {
        rng_state_ = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
                     0x9E3779B97F4A7C15ULL;
    }
    if (rng_state_ == 0ULL) rng_state_ = 0x9E3779B97F4A7C15ULL;

    if (const char* m = std::getenv("OFFLINE_BATTLE_SELFPLAY_MATCHES"); m && *m) {
        target_matches_ = static_cast<uint32_t>(std::strtoul(m, nullptr, 10));
    } else {
        target_matches_ = 0;
    }
    if (const char* t = std::getenv("OFFLINE_BATTLE_SELFPLAY_TICKS"); t && *t) {
        const unsigned long v = std::strtoul(t, nullptr, 10);
        tick_limit_ = static_cast<uint32_t>(std::clamp<unsigned long>(v, 600ul, 18000ul));
    } else {
        tick_limit_ = 5400u;
    }
    fixed_rule_ = parse_rule_env(std::getenv("OFFLINE_BATTLE_SELFPLAY_RULE"));
    fixed_stage_ = parse_stage_env(std::getenv("OFFLINE_BATTLE_SELFPLAY_STAGE"));
    if (const char* l = std::getenv("OFFLINE_BATTLE_SELFPLAY_LR"); l && *l) {
        lr_ = std::clamp(std::strtof(l, nullptr), 0.001f, 0.5f);
    } else {
        lr_ = 0.06f;
    }
    if (const char* sg = std::getenv("OFFLINE_BATTLE_SELFPLAY_SIGMA"); sg && *sg) {
        sigma_ = std::clamp(std::strtof(sg, nullptr), 0.005f, 0.5f);
    } else {
        sigma_ = 0.08f;
    }

    if (const char* log_env = std::getenv("OFFLINE_BATTLE_SELFPLAY_LOG"); log_env && *log_env) {
        csv_path_ = log_env;
    } else {
        std::filesystem::path base = mods_dir.empty() ? std::filesystem::current_path() : std::filesystem::path(mods_dir);
        csv_path_ = (base / "offline_battle_selfplay.csv").string();
    }
    csv_header_written_ = std::filesystem::exists(csv_path_);

    champion_ = ImitationManager::instance().snapshot_model();
    if (champion_.total_samples < 200u || champion_.magic != 0x53504C4Du) {
        init_baseline_champion(champion_);
    } else {
        clamp_model_params(champion_);
    }
    if (const char* eval_vs = std::getenv("OFFLINE_BATTLE_SELFPLAY_EVAL_VS"); eval_vs && *eval_vs) {
        if (std::strcmp(eval_vs, "baseline") == 0) {
            init_baseline_champion(eval_opponent_);
            eval_mode_ = true;
        } else if (read_learned_model_file(eval_vs, eval_opponent_)) {
            clamp_model_params(eval_opponent_);
            eval_mode_ = true;
        } else {
            std::fprintf(stderr, "[selfplay] WARN: failed to load OFFLINE_BATTLE_SELFPLAY_EVAL_VS='%s'\n", eval_vs);
        }
        if (eval_mode_) {
            std::fprintf(stderr, "[selfplay] Eval mode active: Alpha(champion) vs Bravo(%s)\n", eval_vs);
        }
    }
    alpha_model_ = champion_;
    bravo_model_ = eval_mode_ ? eval_opponent_ : champion_;

    std::fprintf(stderr,
                 "[selfplay] Enabled: matches=%u ticks=%u rule=%d stage=%d lr=%.3f sigma=%.3f base_samples=%u\n",
                 target_matches_, tick_limit_, fixed_rule_, fixed_stage_, static_cast<double>(lr_),
                 static_cast<double>(sigma_), champion_.total_samples);
    std::fflush(stderr);
}

void SelfPlayTrainer::configure_for_test(const std::string& mods_dir, int target_matches, uint32_t tick_limit, float lr,
                                         float sigma) {
    std::lock_guard lock(mutex_);
    enabled_ = true;
    eval_mode_ = false;
    target_matches_ = static_cast<uint32_t>(std::max(0, target_matches));
    completed_matches_ = 0;
    match_counter_ = 0;
    tick_limit_ = std::clamp(tick_limit, 600u, 18000u);
    fixed_rule_ = -1;
    fixed_stage_ = -1;
    lr_ = lr;
    sigma_ = sigma;
    rng_state_ = 0x9E3779B97F4A7C15ULL;
    vel_.fill(0.0f);
    eps_.fill(0.0f);
    last_alpha_score_ = 0.0f;
    last_bravo_score_ = 0.0f;

    std::filesystem::path base = mods_dir.empty() ? std::filesystem::current_path() : std::filesystem::path(mods_dir);
    csv_path_ = (base / "offline_battle_selfplay.csv").string();
    csv_header_written_ = false;

    champion_ = ImitationManager::instance().snapshot_model();
    if (champion_.total_samples < 200u || champion_.magic != 0x53504C4Du) {
        init_baseline_champion(champion_);
    } else {
        clamp_model_params(champion_);
    }
    alpha_model_ = champion_;
    bravo_model_ = champion_;
}

bool SelfPlayTrainer::enabled() const {
    std::lock_guard lock(mutex_);
    return enabled_;
}

uint32_t SelfPlayTrainer::match_tick_limit() const {
    std::lock_guard lock(mutex_);
    return tick_limit_;
}

uint32_t SelfPlayTrainer::completed_matches() const {
    std::lock_guard lock(mutex_);
    return completed_matches_;
}

uint32_t SelfPlayTrainer::target_matches() const {
    std::lock_guard lock(mutex_);
    return target_matches_;
}

void SelfPlayTrainer::pick_next_match_setup(int& out_stage_id, BattleRule& out_rule, uint32_t& out_seed) {
    std::lock_guard lock(mutex_);
    const uint32_t idx = match_counter_++;
    out_stage_id = (fixed_stage_ >= 0 && fixed_stage_ < 16) ? fixed_stage_ : static_cast<int>(idx % 16u);
    const int rule_i =
        (fixed_rule_ >= 0 && fixed_rule_ < 4) ? fixed_rule_ : static_cast<int>((idx + (idx / 16u)) % 4u);
    out_rule = static_cast<BattleRule>(rule_i);
    out_seed = static_cast<uint32_t>(xorshift64(rng_state_) & 0xFFFFFFFFULL);
    if (out_seed == 0u) out_seed = 0x51A7BEEFu ^ (idx + 1u);
}

std::array<int, 4> SelfPlayTrainer::pick_mirrored_team_weapons(uint32_t match_seed) const {
    const auto& cat = weapon_catalog();
    std::vector<int> shooters;
    std::vector<int> rollers;
    std::vector<int> backline;
    std::vector<int> skirmishers;
    for (const auto& wp : cat) {
        switch (wp.wclass) {
        case WeaponClass::Shooter: shooters.push_back(wp.weapon_set_id); break;
        case WeaponClass::Roller:
        case WeaponClass::Brush: rollers.push_back(wp.weapon_set_id); break;
        case WeaponClass::Charger:
        case WeaponClass::Splatling: backline.push_back(wp.weapon_set_id); break;
        case WeaponClass::Slosher:
        case WeaponClass::Blaster: skirmishers.push_back(wp.weapon_set_id); break;
        }
    }
    auto pick_from = [&](const std::vector<int>& pool, uint32_t salt) -> int {
        if (pool.empty()) return 1040;
        const uint32_t h = match_seed * 1664525u + salt;
        return pool[h % pool.size()];
    };
    return {
        pick_from(shooters, 1013904223u),
        pick_from(rollers, 22695477u),
        pick_from(backline, 1103515245u),
        pick_from(skirmishers, 214013u),
    };
}

void SelfPlayTrainer::begin_match(int stage_id, BattleRule rule) {
    std::lock_guard lock(mutex_);
    cur_stage_id_ = std::clamp(stage_id, 0, 15);
    cur_rule_ = rule;
    match_start_tp_ = std::chrono::steady_clock::now();

    if (eval_mode_) {
        alpha_model_ = champion_;
        bravo_model_ = eval_opponent_;
        clamp_model_params(alpha_model_);
        clamp_model_params(bravo_model_);
    } else {
        for (size_t i = 0; i < kParamCount; ++i) {
            eps_[i] = rand_gaussian(rng_state_);
        }

        alpha_model_ = champion_;
        bravo_model_ = champion_;
        visit_model_params(alpha_model_,
                           [&](size_t idx, float& val, float scale) { val += sigma_ * scale * eps_[idx]; });
        visit_model_params(bravo_model_,
                           [&](size_t idx, float& val, float scale) { val -= sigma_ * scale * eps_[idx]; });
        clamp_model_params(alpha_model_);
        clamp_model_params(bravo_model_);
    }

    alpha_score_ = 0.0f;
    bravo_score_ = 0.0f;
    cell_owner_.fill(0u);
    for (auto& g : bot_visited_) g.fill(0u);
    prev_damage_.fill(0.0f);
    prev_alive_.fill(false);
    was_hurt_.fill(false);
    prev_unstuck_.fill(0);
    ticks_since_paint_gain_.fill(0u);
    alpha_positions_.clear();
    bravo_positions_.clear();
    alpha_actions_.clear();
    bravo_actions_.clear();
    alpha_positions_.reserve(1024);
    bravo_positions_.reserve(1024);
    alpha_actions_.reserve(1536);
    bravo_actions_.reserve(1536);
}

void SelfPlayTrainer::record_bot_action(uint32_t match_frame, int team, const float features[kImitFeatureDim],
                                        const BotControlOutput& out) {
    if (!features || (match_frame % 12u) != 0u) return;
    std::lock_guard lock(mutex_);
    if (!enabled_ || eval_mode_) return;
    auto& dst = (team == 0) ? alpha_actions_ : bravo_actions_;
    if (dst.size() >= 1536u) return;

    ActionSample s{};
    std::memcpy(s.features, features, sizeof(s.features));
    if (out.shoot) s.action_flags |= 0x01u;
    if (out.squid) s.action_flags |= 0x02u;
    if (out.jump) s.action_flags |= 0x04u;
    if (out.sub) s.action_flags |= 0x08u;
    dst.push_back(s);
}

const LearnedPlaystyleModel* SelfPlayTrainer::model_for_team(int team) const {
    std::lock_guard lock(mutex_);
    if (!enabled_) return nullptr;
    return (team == 0) ? &alpha_model_ : &bravo_model_;
}

float SelfPlayTrainer::imitation_weight() const {
    return 0.85f;
}

void SelfPlayTrainer::record_tick(uint32_t match_frame, const std::array<PlayerObservation, 8>& obs,
                                  const std::array<InkSample, 8>& foot_ink, const std::array<int, 8>& unstuck_counts,
                                  const std::array<bool, 8>& shooting_flags, const RankedObjectiveState& ranked_obj,
                                  const StageNavigator& nav) {
    std::lock_guard lock(mutex_);
    if (!enabled_) return;

    const float ws = std::max(1.0f, nav.world_scale());
    const bool record_pos = ((match_frame % 6u) == 0u);

    for (int slot = 0; slot < 8; ++slot) {
        const auto& me = obs[static_cast<size_t>(slot)];
        if (!me.valid) continue;

        const int team = (me.team == 0) ? 0 : 1;
        float& team_score = (team == 0) ? alpha_score_ : bravo_score_;
        float& opp_score = (team == 0) ? bravo_score_ : alpha_score_;
        const uint8_t team_tag = static_cast<uint8_t>(team + 1);

        // Helper: credit killer / heavy-damage attacker position into winning heatmap candidates
        auto record_attacker_killzone = [&](int bonus_weight) {
            int best_opp = -1;
            float best_d = 26.0f * ws;
            for (int o = 0; o < 8; ++o) {
                const auto& op = obs[static_cast<size_t>(o)];
                if (!op.valid || !op.alive || op.team == me.team) continue;
                const float d = op.pos.dist(me.pos);
                if (d < best_d) {
                    best_d = d;
                    best_opp = o;
                }
            }
            if (best_opp >= 0) {
                const auto& op = obs[static_cast<size_t>(best_opp)];
                float ou = 0.0f, ov = 0.0f, oy = 0.0f;
                world_to_team_uv(op.pos, nav, (op.team == 0) ? 0 : 1, ou, ov, oy);
                auto& dst_vec = (op.team == 0) ? alpha_positions_ : bravo_positions_;
                for (int w = 0; w < bonus_weight && dst_vec.size() < 4096u; ++w) {
                    dst_vec.push_back({ou, ov, oy});
                }
            }
        };

        // 1. Death & damage deltas (credited to opposing team)
        if (prev_alive_[static_cast<size_t>(slot)] && !me.alive) {
            team_score -= 15.0f;
            opp_score += 25.0f;
            was_hurt_[static_cast<size_t>(slot)] = false;
            record_attacker_killzone(2);
        }
        if (me.alive && prev_alive_[static_cast<size_t>(slot)]) {
            const float dmg_delta = me.damage - prev_damage_[static_cast<size_t>(slot)];
            if (dmg_delta > 0.5f && dmg_delta < 120.0f) {
                opp_score += dmg_delta * 0.12f;
                if (dmg_delta >= 12.0f) {
                    record_attacker_killzone(2);
                }
            }
            if (me.damage >= 45.0f) {
                was_hurt_[static_cast<size_t>(slot)] = true;
            } else if (was_hurt_[static_cast<size_t>(slot)] && me.damage < 15.0f) {
                team_score += 6.0f;
                was_hurt_[static_cast<size_t>(slot)] = false;
            }
        }
        prev_alive_[static_cast<size_t>(slot)] = me.alive;
        prev_damage_[static_cast<size_t>(slot)] = me.damage;

        // 2. Unstuck penalty
        const int u_now = unstuck_counts[static_cast<size_t>(slot)];
        if (u_now > prev_unstuck_[static_cast<size_t>(slot)]) {
            team_score -= 3.0f * static_cast<float>(u_now - prev_unstuck_[static_cast<size_t>(slot)]);
        }
        prev_unstuck_[static_cast<size_t>(slot)] = u_now;

        if (!me.alive) {
            ticks_since_paint_gain_[static_cast<size_t>(slot)] = 0u;
            continue;
        }

        float rel_u = 0.0f;
        float rel_v = 0.0f;
        float rel_y = 0.0f;
        world_to_team_uv(me.pos, nav, team, rel_u, rel_v, rel_y);

        // Alpha-canonical grid cell for shared territory ownership
        float alpha_u = 0.0f;
        float alpha_v = 0.0f;
        float alpha_y = 0.0f;
        world_to_team_uv(me.pos, nav, 0, alpha_u, alpha_v, alpha_y);
        const int cell_idx = uv_cell(alpha_v) * kImitHeatmapDim + uv_cell(alpha_u);

        // 3. Spatial exploration bonus
        if (bot_visited_[static_cast<size_t>(slot)][static_cast<size_t>(cell_idx)] == 0u) {
            bot_visited_[static_cast<size_t>(slot)][static_cast<size_t>(cell_idx)] = 1u;
            team_score += 1.2f;
        }

        // 4. Ink & territory mechanics
        const InkSample foot = foot_ink[static_cast<size_t>(slot)];
        const bool shooting = shooting_flags[static_cast<size_t>(slot)];
        auto& dry_paint_ticks = ticks_since_paint_gain_[static_cast<size_t>(slot)];
        ++dry_paint_ticks;
        if (foot == InkSample::Friendly) {
            const uint8_t prev_owner = cell_owner_[static_cast<size_t>(cell_idx)];
            if (prev_owner == 0u) {
                cell_owner_[static_cast<size_t>(cell_idx)] = team_tag;
                team_score += 2.0f;
                dry_paint_ticks = 0u;
            } else if (prev_owner != team_tag) {
                cell_owner_[static_cast<size_t>(cell_idx)] = team_tag;
                team_score += 3.0f;
                dry_paint_ticks = 0u;
            }
            if (me.submerged && me.vel.length_xz() > 0.35f * ws) {
                team_score += 0.035f;
            }
            if (shooting && prev_owner == team_tag) {
                bool enemy_near = false;
                for (int e = 0; e < 8; ++e) {
                    const auto& eo = obs[static_cast<size_t>(e)];
                    if (eo.valid && eo.alive && eo.team != team && me.pos.dist(eo.pos) < 18.0f * ws) {
                        enemy_near = true;
                        break;
                    }
                }
                if (!enemy_near) {
                    team_score -= (dry_paint_ticks > 20u) ? 0.07f : 0.015f;
                }
            }
        } else if (shooting) {
            dry_paint_ticks = 0u;
        }
        if (shooting && me.ink_norm < 0.05f) {
            team_score -= 0.08f;
        }

        if (record_pos) {
            auto& vec = (team == 0) ? alpha_positions_ : bravo_positions_;
            if (vec.size() < 4096u) {
                vec.push_back({rel_u, rel_v, rel_y});
            }
            if ((rel_y > 0.35f || std::abs(rel_u) < 0.45f) && me.damage < 25.0f && vec.size() < 4096u) {
                vec.push_back({rel_u, rel_v, rel_y});
            }
        }
    }

    // 5. Ranked objective control rewards
    if (ranked_obj.valid) {
        if (cur_rule_ == BattleRule::SplatZones) {
            for (int z = 0; z < std::clamp(ranked_obj.zone_count, 0, 2); ++z) {
                if (ranked_obj.zone_owner[static_cast<size_t>(z)] == 0) alpha_score_ += 0.25f;
                else if (ranked_obj.zone_owner[static_cast<size_t>(z)] == 1) bravo_score_ += 0.25f;
            }
        } else if (cur_rule_ == BattleRule::TowerControl && ranked_obj.has_primary_pos) {
            if (ranked_obj.owner_team == 0 || ranked_obj.owner_team == 1) {
                float u = 0.0f;
                float v = 0.0f;
                float y = 0.0f;
                world_to_team_uv(ranked_obj.primary_pos, nav, ranked_obj.owner_team, u, v, y);
                const float bonus = 0.35f + std::max(0.0f, u) * 0.25f;
                if (ranked_obj.owner_team == 0) alpha_score_ += bonus;
                else bravo_score_ += bonus;
            }
        } else if (cur_rule_ == BattleRule::Rainmaker && ranked_obj.carrier_slot >= 0 &&
                   ranked_obj.carrier_slot < 8) {
            const auto& co = obs[static_cast<size_t>(ranked_obj.carrier_slot)];
            if (co.valid && co.alive) {
                float u = 0.0f;
                float v = 0.0f;
                float y = 0.0f;
                world_to_team_uv(co.pos, nav, co.team, u, v, y);
                const float bonus = 0.40f + std::max(0.0f, u) * 0.35f;
                if (co.team == 0) alpha_score_ += bonus;
                else bravo_score_ += bonus;
            }
        }
    }
}

bool SelfPlayTrainer::finish_match(uint32_t total_frames) {
    std::lock_guard lock(mutex_);
    if (!enabled_) return false;

    const auto now = std::chrono::steady_clock::now();
    const double wall_sec =
        std::max(0.001, std::chrono::duration<double>(now - match_start_tp_).count());
    const double tps = static_cast<double>(total_frames) / wall_sec;
    const double speedup = (static_cast<double>(total_frames) / 60.0) / wall_sec;

    last_alpha_score_ = alpha_score_;
    last_bravo_score_ = bravo_score_;

    const float denom = std::max(25.0f, std::fabs(alpha_score_) + std::fabs(bravo_score_));
    const float diff = std::clamp((alpha_score_ - bravo_score_) / denom, -1.0f, 1.0f);

    if (eval_mode_) {
        ++completed_matches_;
        std::fprintf(stderr,
                     "[selfplay-eval] match=%u/%u stage=%d rule=%s ticks=%u wall=%.2fs (%.0f tps, %.1fx) "
                     "alpha=%.1f bravo=%.1f dF=%+.3f\n",
                     completed_matches_, target_matches_, cur_stage_id_, rule_name(cur_rule_), total_frames, wall_sec,
                     tps, speedup, static_cast<double>(alpha_score_), static_cast<double>(bravo_score_),
                     static_cast<double>(diff));
        std::fflush(stderr);
    } else {
        visit_model_params(champion_, [&](size_t idx, float& val, float scale) {
            vel_[idx] = 0.65f * vel_[idx] + diff * eps_[idx];
            val += lr_ * scale * vel_[idx];
        });
        clamp_model_params(champion_);

        // Winning-team supervised imitation pass on recorded winning bot state-action pairs
        const auto& win_actions = (alpha_score_ >= bravo_score_) ? alpha_actions_ : bravo_actions_;
        if (!win_actions.empty() && std::fabs(diff) >= 0.05f) {
            const float lr_bc = 0.008f * std::fabs(diff);
            constexpr float kL2 = 1e-4f;
            constexpr size_t kBatchSize = 32u;
            const size_t n_act = win_actions.size();
            for (int epoch = 0; epoch < 3; ++epoch) {
                for (size_t start = 0; start < n_act; start += kBatchSize) {
                    const size_t end = std::min(start + kBatchSize, n_act);
                    const float inv_bs = 1.0f / static_cast<float>(end - start);
                    float gw1[kImitHiddenDim][kImitFeatureDim]{};
                    float gb1[kImitHiddenDim]{};
                    float gw2[kImitActionDim][kImitHiddenDim]{};
                    float gb2[kImitActionDim]{};

                    for (size_t k = start; k < end; ++k) {
                        const ActionSample& s = win_actions[k];
                        float z1[kImitHiddenDim]{};
                        float h[kImitHiddenDim]{};
                        for (int i = 0; i < kImitHiddenDim; ++i) {
                            float acc = champion_.b1[i];
                            for (int j = 0; j < kImitFeatureDim; ++j) {
                                acc += champion_.w1[i][j] * s.features[j];
                            }
                            z1[i] = acc;
                            h[i] = (acc > 0.0f) ? acc : 0.0f;
                        }

                        float d_out[kImitActionDim]{};
                        for (int a = 0; a < kImitActionDim; ++a) {
                            float acc = champion_.b2[a];
                            for (int i = 0; i < kImitHiddenDim; ++i) {
                                acc += champion_.w2[a][i] * h[i];
                            }
                            const float clamped = std::clamp(acc, -15.0f, 15.0f);
                            const float p = 1.0f / (1.0f + std::exp(-clamped));
                            const float y = ((s.action_flags & (1u << a)) != 0u) ? 1.0f : 0.0f;
                            const float d = (p - y) * inv_bs;
                            d_out[a] = d;
                            gb2[a] += d;
                            for (int i = 0; i < kImitHiddenDim; ++i) {
                                gw2[a][i] += d * h[i];
                            }
                        }

                        for (int i = 0; i < kImitHiddenDim; ++i) {
                            if (z1[i] <= 0.0f) continue;
                            float dh = 0.0f;
                            for (int a = 0; a < kImitActionDim; ++a) {
                                dh += d_out[a] * champion_.w2[a][i];
                            }
                            gb1[i] += dh;
                            for (int j = 0; j < kImitFeatureDim; ++j) {
                                gw1[i][j] += dh * s.features[j];
                            }
                        }
                    }

                    for (int i = 0; i < kImitHiddenDim; ++i) {
                        champion_.b1[i] -= lr_bc * (gb1[i] + kL2 * champion_.b1[i]);
                        for (int j = 0; j < kImitFeatureDim; ++j) {
                            champion_.w1[i][j] -= lr_bc * (gw1[i][j] + kL2 * champion_.w1[i][j]);
                        }
                    }
                    for (int a = 0; a < kImitActionDim; ++a) {
                        champion_.b2[a] -= lr_bc * (gb2[a] + kL2 * champion_.b2[a]);
                        for (int i = 0; i < kImitHiddenDim; ++i) {
                            champion_.w2[a][i] -= lr_bc * (gw2[a][i] + kL2 * champion_.w2[a][i]);
                        }
                    }
                }
            }
            clamp_model_params(champion_);
        }

        // Blend winning team's spatial footprint into champion stage heatmap & waypoints
        const auto& win_src = (alpha_score_ >= bravo_score_) ? alpha_positions_ : bravo_positions_;
        std::vector<Vec3> win_uv;
        win_uv.reserve(win_src.size());
        for (const auto& s : win_src) {
            win_uv.push_back(Vec3{s.rel_u, s.rel_y, s.rel_v});
        }
        blend_winning_heatmap(champion_, cur_stage_id_, win_uv);

        ++champion_.matches_recorded;
        const uint32_t added_samples = std::max<uint32_t>(1u, total_frames / 4u);
        champion_.total_samples = std::min<uint32_t>(champion_.total_samples + added_samples, 250000u);

        const bool saved = ImitationManager::instance().apply_selfplay_model(champion_);
        ++completed_matches_;

        std::fprintf(stderr,
                     "[selfplay] match=%u/%u stage=%d rule=%s ticks=%u wall=%.2fs (%.0f tps, %.1fx) "
                     "alpha=%.1f bravo=%.1f dF=%+.3f swim=%.2f aggr=%.2f saved=%d\n",
                     completed_matches_, target_matches_, cur_stage_id_, rule_name(cur_rule_), total_frames, wall_sec,
                     tps, speedup, static_cast<double>(alpha_score_), static_cast<double>(bravo_score_),
                     static_cast<double>(diff), static_cast<double>(champion_.learned_swim_rate),
                     static_cast<double>(champion_.learned_aggression), saved ? 1 : 0);
        std::fflush(stderr);
    }

    if (!csv_path_.empty()) {
        std::error_code ec;
        const auto parent = std::filesystem::path(csv_path_).parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent, ec);
        std::ofstream out(csv_path_, std::ios::app);
        if (out.is_open()) {
            if (!csv_header_written_) {
                out << "match,stage_id,rule,ticks,wall_sec,tps,speedup,alpha_score,bravo_score,df,swim_rate,"
                       "paint_friendly,refill_thresh,retreat_dmg,flank_width,paint_pitch,aggression,jump_rate\n";
                csv_header_written_ = true;
            }
            out << completed_matches_ << "," << cur_stage_id_ << "," << rule_name(cur_rule_) << "," << total_frames
                << "," << wall_sec << "," << tps << "," << speedup << "," << alpha_score_ << "," << bravo_score_ << ","
                << diff << "," << champion_.learned_swim_rate << "," << champion_.learned_paint_on_friendly_rate << ","
                << champion_.learned_refill_ink_thresh << "," << champion_.learned_retreat_damage_thresh << ","
                << champion_.learned_flank_width << "," << champion_.learned_paint_pitch << ","
                << champion_.learned_aggression << "," << champion_.learned_jump_combat_rate << "\n";
        }
    }

    return target_matches_ > 0u && completed_matches_ >= target_matches_;
}

LearnedPlaystyleModel SelfPlayTrainer::champion_snapshot() const {
    std::lock_guard lock(mutex_);
    return champion_;
}

float SelfPlayTrainer::last_alpha_score() const {
    std::lock_guard lock(mutex_);
    return last_alpha_score_;
}

float SelfPlayTrainer::last_bravo_score() const {
    std::lock_guard lock(mutex_);
    return last_bravo_score_;
}

} // namespace offline_battle::ai
