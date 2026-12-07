#include "ai_imitation.h"

#include "ai_director.h"
#include "ai_map_nav.h"
#include "ai_perception.h"
#include "builtin_learned_model.h"
#include "gambit_addrs.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <unordered_set>

namespace offline_battle::ai {

namespace {

constexpr uint32_t kDemoMagic = 0x53504C44u; // 'SPLD'
constexpr uint32_t kDemoVersion = 1u;

struct DemoFileHeader {
    uint32_t magic = kDemoMagic;
    uint32_t version = kDemoVersion;
    uint32_t matches_recorded = 0;
    uint32_t sample_count = 0;
};

inline float sigmoidf_safe(float z) {
    z = std::clamp(z, -16.0f, 16.0f);
    return 1.0f / (1.0f + std::exp(-z));
}

inline int uv_to_cell(float uv) {
    const float n = std::clamp((uv + 1.0f) * 0.5f, 0.0f, 0.9999f);
    return std::clamp(static_cast<int>(n * kImitHeatmapDim), 0, kImitHeatmapDim - 1);
}

inline float cell_to_uv(int c) {
    return (static_cast<float>(c) + 0.5f) / static_cast<float>(kImitHeatmapDim) * 2.0f - 1.0f;
}

uint32_t lcg_next(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

uint64_t fnv1a_append(uint64_t h, const void* data, size_t len) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 0x100000001B3ULL;
    }
    return h;
}

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool is_demo_extension(const std::filesystem::path& p) {
    const std::string fname = to_lower_ascii(p.filename().string());
    if (fname == "offline_battle_learned.bin") return false;
    const std::string ext = to_lower_ascii(p.extension().string());
    return (ext == ".bin" || ext == ".splatdemo");
}

std::string json_escape(const char* src) {
    std::string out;
    if (!src) return out;
    for (const unsigned char ch : std::string(src)) {
        if (ch == '"' || ch == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(ch));
        } else if (ch >= 0x20u) {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

std::string format_timestamp_now() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t_now = std::chrono::system_clock::to_time_t(now);
    std::tm tm_now{};
#ifdef _WIN32
    localtime_s(&tm_now, &t_now);
#else
    localtime_r(&t_now, &tm_now);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d", tm_now.tm_year + 1900, tm_now.tm_mon + 1,
                  tm_now.tm_mday, tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    return buf;
}

uint32_t count_bits16(uint32_t mask) {
    uint32_t c = 0;
    for (int i = 0; i < 16; ++i) {
        if ((mask & (1u << static_cast<uint32_t>(i))) != 0u) ++c;
    }
    return c;
}

} // namespace

void world_to_team_uv(const Vec3& pos, const StageNavigator& nav, int team, float& rel_u, float& rel_v, float& rel_y) {
    const float u_sign = (team == 0) ? 1.0f : -1.0f;
    // Saltspray Rig has an asymmetric north-south deck (+v is north for both teams)
    const float v_sign = (nav.stage_id() == 2) ? 1.0f : u_sign;
    const Vec3 fwd = nav.alpha_to_bravo_dir();
    const Vec3 right{-fwd.z, 0.0f, fwd.x};
    const Vec3 delta = pos - nav.stage_center();

    const float u_world = dot_xz(delta, fwd * u_sign);
    const float v_world = dot_xz(delta, right * v_sign);
    rel_u = std::clamp(u_world / std::max(1.0f, nav.half_len()), -1.2f, 1.2f);
    rel_v = std::clamp(v_world / std::max(1.0f, nav.half_width()), -1.2f, 1.2f);
    rel_y = (pos.y - nav.base_y()) / std::max(1.0f, nav.world_scale());
}

Vec3 team_uv_to_world(float rel_u, float rel_v, float rel_y, const StageNavigator& nav, int team) {
    const float u_sign = (team == 0) ? 1.0f : -1.0f;
    const float v_sign = (nav.stage_id() == 2) ? 1.0f : u_sign;
    const Vec3 fwd = nav.alpha_to_bravo_dir();
    const Vec3 right{-fwd.z, 0.0f, fwd.x};
    Vec3 out =
        nav.stage_center() + (fwd * u_sign) * (rel_u * nav.half_len()) + (right * v_sign) * (rel_v * nav.half_width());
    out.y = nav.base_y() + rel_y * std::max(1.0f, nav.world_scale());
    return out;
}

void extract_imitation_features(const PlayerObservation& me, const BotSenseSnapshot& sense,
                                const TeamDirective& /*directive*/, const StageNavigator& nav, float match_progress,
                                float out[kImitFeatureDim]) {
    const float ws = std::max(1.0f, nav.world_scale());
    const auto& wp = get_weapon_profile(me.weapon_id);
    const InkSample foot = sense.has_live_floor_ink ? sense.live_underfoot : sense.underfoot;

    out[0] = (foot == InkSample::Friendly) ? 1.0f : 0.0f;
    out[1] = (foot == InkSample::Enemy) ? 1.0f : 0.0f;
    out[2] = (sense.ahead_short == InkSample::Friendly) ? 1.0f : 0.0f;
    out[3] = (sense.ahead_short == InkSample::Enemy) ? 1.0f : 0.0f;
    out[4] = (sense.ahead_mid == InkSample::Friendly) ? 1.0f : 0.0f;
    out[5] =
        (sense.has_unpainted_target && sense.unpainted_target_dist <= wp.effective_range * ws * 1.15f) ? 1.0f : 0.0f;
    out[6] = std::clamp(me.ink_norm, 0.0f, 1.0f);
    out[7] = std::clamp(me.damage / 100.0f, 0.0f, 1.0f);
    out[8] = (sense.visible_enemy_slot >= 0) ? 1.0f : 0.0f;
    out[9] = (sense.visible_enemy_slot >= 0) ? std::clamp(1.0f - sense.threat_dist / (35.0f * ws), 0.0f, 1.0f) : 0.0f;
    out[10] = (sense.visible_enemy_slot >= 0 && sense.has_direct_los) ? 1.0f : 0.0f;
    out[11] = std::clamp(static_cast<float>(sense.nearby_allies_count) / 3.0f, 0.0f, 1.0f);
    out[12] = std::clamp(static_cast<float>(sense.nearby_enemies_count) / 3.0f, 0.0f, 1.0f);
    out[13] = me.touching_wall ? 1.0f : 0.0f;
    out[14] = std::clamp(me.vel.length_xz() / (2.5f * ws), 0.0f, 1.0f);
    out[15] = std::clamp(match_progress, 0.0f, 1.0f);
}

ImitationPrediction evaluate_mlp(const LearnedPlaystyleModel& model, const float features[kImitFeatureDim]) {
    ImitationPrediction pred{};
    if (model.total_samples < 30u) {
        pred.valid = false;
        return pred;
    }

    float h[kImitHiddenDim]{};
    for (int i = 0; i < kImitHiddenDim; ++i) {
        float acc = model.b1[i];
        for (int j = 0; j < kImitFeatureDim; ++j) {
            acc += model.w1[i][j] * features[j];
        }
        h[i] = (acc > 0.0f) ? acc : 0.0f;
    }

    float probs[kImitActionDim]{};
    for (int a = 0; a < kImitActionDim; ++a) {
        float acc = model.b2[a];
        for (int i = 0; i < kImitHiddenDim; ++i) {
            acc += model.w2[a][i] * h[i];
        }
        probs[a] = sigmoidf_safe(acc);
    }

    pred.valid = true;
    pred.shoot_prob = probs[0];
    pred.squid_prob = probs[1];
    pred.jump_prob = probs[2];
    pred.sub_prob = probs[3];
    return pred;
}

float query_model_heatmap(const LearnedPlaystyleModel& model, int stage_id, float rel_u, float rel_v) {
    if (stage_id < 0 || stage_id >= 16) return 0.0f;
    if ((model.stages_covered_mask & (1u << static_cast<uint32_t>(stage_id))) == 0u) return 0.0f;
    const int cx = uv_to_cell(rel_u);
    const int cz = uv_to_cell(rel_v);
    return model.stage_heatmap[stage_id][cz * kImitHeatmapDim + cx];
}

bool read_demo_file(const std::string& path, uint32_t& out_matches, std::vector<DemoSample>& out_samples,
                    uint64_t* out_fingerprint) {
    out_matches = 0;
    out_samples.clear();
    if (out_fingerprint) *out_fingerprint = 0;
    if (path.empty()) return false;

    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;

    DemoFileHeader hdr{};
    in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!in || hdr.magic != kDemoMagic || hdr.version != kDemoVersion ||
        hdr.sample_count > static_cast<uint32_t>(kImitMaxStoredSamples)) {
        return false;
    }
    out_matches = hdr.matches_recorded;
    out_samples.resize(hdr.sample_count);
    if (hdr.sample_count > 0u) {
        in.read(reinterpret_cast<char*>(out_samples.data()),
                static_cast<std::streamsize>(hdr.sample_count * sizeof(DemoSample)));
        if (!in) {
            out_samples.clear();
            return false;
        }
    }
    if (out_fingerprint) {
        uint64_t h = 0xCBF29CE484222325ULL;
        h = fnv1a_append(h, &hdr.matches_recorded, sizeof(hdr.matches_recorded));
        h = fnv1a_append(h, &hdr.sample_count, sizeof(hdr.sample_count));
        if (!out_samples.empty()) {
            h = fnv1a_append(h, out_samples.data(), out_samples.size() * sizeof(DemoSample));
        }
        *out_fingerprint = h;
    }
    return true;
}

bool write_demo_file(const std::string& path, uint32_t matches, const std::vector<DemoSample>& samples) {
    if (path.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;

    DemoFileHeader hdr{};
    hdr.matches_recorded = matches;
    hdr.sample_count = static_cast<uint32_t>(samples.size());
    out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    if (!samples.empty()) {
        out.write(reinterpret_cast<const char*>(samples.data()),
                  static_cast<std::streamsize>(samples.size() * sizeof(DemoSample)));
    }
    return static_cast<bool>(out);
}

bool read_learned_model_file(const std::string& path, LearnedPlaystyleModel& out_model) {
    if (path.empty()) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    LearnedPlaystyleModel tmp{};
    in.read(reinterpret_cast<char*>(&tmp), sizeof(tmp));
    if (!in || tmp.magic != 0x53504C4Du || tmp.version != 1u || tmp.total_samples > 10000000u) {
        return false;
    }
    out_model = tmp;
    return true;
}

bool write_learned_model_file(const std::string& path, const LearnedPlaystyleModel& model) {
    if (path.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out.write(reinterpret_cast<const char*>(&model), sizeof(model));
    return static_cast<bool>(out);
}

DemoCollectionStats load_all_demo_files_from_paths(const std::vector<std::string>& paths, uint32_t& out_matches,
                                                   std::vector<DemoSample>& out_samples) {
    DemoCollectionStats stats{};
    out_matches = 0;
    out_samples.clear();

    std::vector<std::filesystem::path> candidate_files;
    std::error_code ec;
    for (const auto& p_str : paths) {
        if (p_str.empty()) continue;
        const std::filesystem::path p(p_str);
        if (!std::filesystem::exists(p, ec)) continue;
        if (std::filesystem::is_directory(p, ec)) {
            std::vector<std::filesystem::path> dir_files;
            for (const auto& entry : std::filesystem::directory_iterator(p, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                if (is_demo_extension(entry.path())) {
                    dir_files.push_back(entry.path());
                }
            }
            std::sort(dir_files.begin(), dir_files.end(),
                      [](const std::filesystem::path& a, const std::filesystem::path& b) {
                          const std::string fa = to_lower_ascii(a.filename().string());
                          const std::string fb = to_lower_ascii(b.filename().string());
                          if ((fa == "human_demos.bin") != (fb == "human_demos.bin")) {
                              return fa == "human_demos.bin";
                          }
                          return fa < fb;
                      });
            candidate_files.insert(candidate_files.end(), dir_files.begin(), dir_files.end());
        } else if (std::filesystem::is_regular_file(p, ec)) {
            candidate_files.push_back(p);
        }
    }

    std::unordered_set<uint64_t> seen_hashes;
    for (const auto& fp : candidate_files) {
        uint32_t f_matches = 0;
        std::vector<DemoSample> f_samples;
        uint64_t hash = 0;
        if (!read_demo_file(fp.string(), f_matches, f_samples, &hash) || f_samples.empty()) continue;
        if (!seen_hashes.insert(hash).second) {
            ++stats.duplicate_files_skipped;
            continue;
        }
        ++stats.files_loaded;
        stats.total_matches += f_matches;
        out_samples.insert(out_samples.end(), f_samples.begin(), f_samples.end());
    }

    if (out_samples.size() > static_cast<size_t>(kImitMaxStoredSamples)) {
        std::vector<DemoSample> kept;
        kept.reserve(static_cast<size_t>(kImitMaxStoredSamples));
        const size_t total = out_samples.size();
        for (size_t i = 0; i < static_cast<size_t>(kImitMaxStoredSamples); ++i) {
            const size_t idx = (i * total) / static_cast<size_t>(kImitMaxStoredSamples);
            kept.push_back(out_samples[idx]);
        }
        out_samples.swap(kept);
    }

    for (const auto& s : out_samples) {
        const uint8_t st = (s.stage_id < 16u) ? s.stage_id : 0u;
        stats.stages_mask |= (1u << st);
        ++stats.stage_samples[st];
        if (s.rule < 4u) ++stats.rule_samples[s.rule];
        if (s.weapon_class < 7u) ++stats.weapon_class_samples[s.weapon_class];
    }
    stats.total_samples = static_cast<uint32_t>(out_samples.size());
    out_matches = stats.total_matches;
    return stats;
}

bool write_dataset_json_report(const std::string& out_json_path, const DemoCollectionStats& stats,
                               const LearnedPlaystyleModel& model, const std::vector<DemoSample>& samples) {
    if (out_json_path.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(out_json_path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);

    std::FILE* f = std::fopen(out_json_path.c_str(), "wb");
    if (!f) return false;

    static constexpr const char* kRuleNames[4] = {"Turf War", "Rainmaker", "Splat Zones", "Tower Control"};
    static constexpr const char* kWeaponClassNames[7] = {"Shooter", "Roller",    "Charger", "Slosher",
                                                         "Blaster", "Splatling", "Brush"};

    struct GroupAccum {
        uint32_t count = 0;
        uint32_t shoot = 0;
        uint32_t squid = 0;
        uint32_t jump = 0;
        uint32_t sub = 0;
        double abs_v_sum = 0.0;
    };
    std::array<GroupAccum, 16> st_acc{};
    std::array<GroupAccum, 4> rule_acc{};
    std::array<GroupAccum, 7> wpn_acc{};

    for (const auto& s : samples) {
        const uint32_t sh = (s.action_flags & 0x01u) ? 1u : 0u;
        const uint32_t sq = (s.action_flags & 0x02u) ? 1u : 0u;
        const uint32_t jp = (s.action_flags & 0x04u) ? 1u : 0u;
        const uint32_t sb = (s.action_flags & 0x08u) ? 1u : 0u;

        auto add = [&](GroupAccum& g) {
            ++g.count;
            g.shoot += sh;
            g.squid += sq;
            g.jump += jp;
            g.sub += sb;
            g.abs_v_sum += std::abs(static_cast<double>(s.rel_v));
        };
        if (s.stage_id < 16u) add(st_acc[s.stage_id]);
        if (s.rule < 4u) add(rule_acc[s.rule]);
        if (s.weapon_class < 7u) add(wpn_acc[s.weapon_class]);
    }

    auto rate = [](uint32_t num, uint32_t den) -> double {
        return (den > 0u) ? (static_cast<double>(num) / static_cast<double>(den)) : 0.0;
    };

    std::fprintf(f, "{\n");
    std::fprintf(f, "  \"format_version\": 1,\n");
    std::fprintf(f, "  \"summary\": {\n");
    std::fprintf(f, "    \"files_loaded\": %u,\n", stats.files_loaded);
    std::fprintf(f, "    \"duplicate_files_skipped\": %u,\n", stats.duplicate_files_skipped);
    std::fprintf(f, "    \"total_matches\": %u,\n", stats.total_matches);
    std::fprintf(f, "    \"total_samples\": %u,\n", static_cast<unsigned>(samples.size()));
    std::fprintf(f, "    \"stages_covered\": %u,\n", count_bits16(model.stages_covered_mask));
    std::fprintf(f, "    \"model_accuracy\": %.4f,\n", static_cast<double>(model.train_accuracy));
    std::fprintf(f, "    \"model_bce_loss\": %.4f\n", static_cast<double>(model.train_loss));
    std::fprintf(f, "  },\n");

    std::fprintf(f, "  \"priors\": {\n");
    std::fprintf(f, "    \"swim_rate\": %.4f,\n", static_cast<double>(model.learned_swim_rate));
    std::fprintf(f, "    \"paint_on_friendly_rate\": %.4f,\n",
                 static_cast<double>(model.learned_paint_on_friendly_rate));
    std::fprintf(f, "    \"refill_ink_thresh\": %.4f,\n", static_cast<double>(model.learned_refill_ink_thresh));
    std::fprintf(f, "    \"retreat_damage_thresh\": %.2f,\n", static_cast<double>(model.learned_retreat_damage_thresh));
    std::fprintf(f, "    \"flank_width\": %.4f,\n", static_cast<double>(model.learned_flank_width));
    std::fprintf(f, "    \"paint_pitch\": %.4f,\n", static_cast<double>(model.learned_paint_pitch));
    std::fprintf(f, "    \"aggression\": %.4f,\n", static_cast<double>(model.learned_aggression));
    std::fprintf(f, "    \"jump_combat_rate\": %.4f\n", static_cast<double>(model.learned_jump_combat_rate));
    std::fprintf(f, "  },\n");

    std::fprintf(f, "  \"by_rule\": [\n");
    for (int r = 0; r < 4; ++r) {
        const auto& g = rule_acc[static_cast<size_t>(r)];
        std::fprintf(
            f,
            "    {\"rule_id\": %d, \"name\": \"%s\", \"samples\": %u, \"shoot_rate\": %.4f, \"squid_rate\": %.4f, "
            "\"jump_rate\": %.4f, \"sub_rate\": %.4f}%s\n",
            r, kRuleNames[r], g.count, rate(g.shoot, g.count), rate(g.squid, g.count), rate(g.jump, g.count),
            rate(g.sub, g.count), (r < 3) ? "," : "");
    }
    std::fprintf(f, "  ],\n");

    std::fprintf(f, "  \"by_weapon_class\": [\n");
    for (int w = 0; w < 7; ++w) {
        const auto& g = wpn_acc[static_cast<size_t>(w)];
        std::fprintf(f,
                     "    {\"weapon_class\": %d, \"name\": \"%s\", \"samples\": %u, \"shoot_rate\": %.4f, "
                     "\"squid_rate\": %.4f, \"jump_rate\": %.4f, \"sub_rate\": %.4f}%s\n",
                     w, kWeaponClassNames[w], g.count, rate(g.shoot, g.count), rate(g.squid, g.count),
                     rate(g.jump, g.count), rate(g.sub, g.count), (w < 6) ? "," : "");
    }
    std::fprintf(f, "  ],\n");

    std::vector<int> active_stages;
    for (int s = 0; s < 16; ++s) {
        if ((model.stages_covered_mask & (1u << static_cast<uint32_t>(s))) != 0u ||
            st_acc[static_cast<size_t>(s)].count > 0u) {
            active_stages.push_back(s);
        }
    }

    std::fprintf(f, "  \"by_stage\": [\n");
    for (size_t idx_s = 0; idx_s < active_stages.size(); ++idx_s) {
        const int s = active_stages[idx_s];
        const auto& g = st_acc[static_cast<size_t>(s)];
        const std::string st_name = json_escape(kOfficialStages[static_cast<size_t>(s)].display_name);
        const float avg_v = (g.count > 0u) ? static_cast<float>(g.abs_v_sum / static_cast<double>(g.count)) : 0.0f;

        struct Hotspot {
            float u;
            float v;
            float val;
        };
        std::vector<Hotspot> spots;
        spots.reserve(kImitHeatmapDim * kImitHeatmapDim);
        for (int z = 0; z < kImitHeatmapDim; ++z) {
            for (int x = 0; x < kImitHeatmapDim; ++x) {
                const float val = model.stage_heatmap[s][z * kImitHeatmapDim + x];
                if (val > 0.05f) {
                    spots.push_back({cell_to_uv(x), cell_to_uv(z), val});
                }
            }
        }
        std::sort(spots.begin(), spots.end(), [](const Hotspot& a, const Hotspot& b) { return a.val > b.val; });
        if (spots.size() > 8u) spots.resize(8u);

        std::fprintf(f, "    {\n");
        std::fprintf(f, "      \"stage_id\": %d,\n", s);
        std::fprintf(f, "      \"name\": \"%s\",\n", st_name.c_str());
        std::fprintf(f, "      \"samples\": %u,\n", g.count);
        std::fprintf(f, "      \"shoot_rate\": %.4f,\n", rate(g.shoot, g.count));
        std::fprintf(f, "      \"squid_rate\": %.4f,\n", rate(g.squid, g.count));
        std::fprintf(f, "      \"avg_abs_flank_v\": %.4f,\n", static_cast<double>(avg_v));
        std::fprintf(f, "      \"waypoint_count\": %u,\n", static_cast<unsigned>(model.stage_waypoint_count[s]));

        std::fprintf(f, "      \"waypoints_uv\": [");
        const int wpn = std::min<int>(model.stage_waypoint_count[s], kImitMaxStageWaypoints);
        for (int wi = 0; wi < wpn; ++wi) {
            const Vec3& wp = model.stage_waypoints[s][wi];
            std::fprintf(f, "[%.3f, %.3f, %.3f]%s", static_cast<double>(wp.x), static_cast<double>(wp.y),
                         static_cast<double>(wp.z), (wi + 1 < wpn) ? ", " : "");
        }
        std::fprintf(f, "],\n");

        std::fprintf(f, "      \"top_hotspots_uv\": [");
        for (size_t hi = 0; hi < spots.size(); ++hi) {
            std::fprintf(f, "[%.3f, %.3f, %.3f]%s", static_cast<double>(spots[hi].u), static_cast<double>(spots[hi].v),
                         static_cast<double>(spots[hi].val), (hi + 1 < spots.size()) ? ", " : "");
        }
        std::fprintf(f, "]\n");
        std::fprintf(f, "    }%s\n", (idx_s + 1 < active_stages.size()) ? "," : "");
    }
    std::fprintf(f, "  ]\n");
    std::fprintf(f, "}\n");
    std::fclose(f);
    return true;
}

ImitationManager& ImitationManager::instance() {
    static ImitationManager inst;
    return inst;
}

void ImitationManager::set_data_dir(const std::string& mods_dir) {
    std::lock_guard lock(mutex_);
    std::filesystem::path base = mods_dir.empty() ? std::filesystem::current_path() : std::filesystem::path(mods_dir);
    data_dir_ = (base / "offline_battle_demos").string();
    demo_file_path_ = (base / "offline_battle_demos" / "human_demos.bin").string();
    model_file_path_ = (base / "offline_battle_learned.bin").string();
    export_dir_ = (base / "offline_battle_exports").string();
    model_ = LearnedPlaystyleModel{};
    loaded_demo_files_ = 0;
    local_recorded_matches_ = 0;
    using_builtin_model_ = false;
    load_model_locked();

    std::error_code ec;
    if (std::filesystem::exists(demo_file_path_, ec)) {
        std::ifstream din(demo_file_path_, std::ios::binary);
        DemoFileHeader dhdr{};
        if (din.is_open() && din.read(reinterpret_cast<char*>(&dhdr), sizeof(dhdr)) && dhdr.magic == kDemoMagic &&
            dhdr.version == kDemoVersion) {
            local_recorded_matches_ = dhdr.matches_recorded;
        }
    }
    if (std::filesystem::exists(data_dir_, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(data_dir_, ec)) {
            if (entry.is_regular_file(ec) && is_demo_extension(entry.path())) {
                ++loaded_demo_files_;
            }
        }
    }
}

void ImitationManager::begin_match(int stage_id, BattleRule rule) {
    std::lock_guard lock(mutex_);
    cur_stage_id_ = std::clamp(stage_id, 0, 15);
    cur_rule_ = rule;
    match_buffer_.clear();
    match_buffer_.reserve(4096);
}

void ImitationManager::record_sample(const DemoSample& sample) {
    std::lock_guard lock(mutex_);
    if (match_buffer_.size() < 6000u) {
        match_buffer_.push_back(sample);
    }
}

uint32_t ImitationManager::current_match_samples() const {
    std::lock_guard lock(mutex_);
    return static_cast<uint32_t>(match_buffer_.size());
}

uint32_t ImitationManager::loaded_demo_file_count() const {
    std::lock_guard lock(mutex_);
    return loaded_demo_files_;
}

uint32_t ImitationManager::local_recorded_matches() const {
    std::lock_guard lock(mutex_);
    return local_recorded_matches_;
}

bool ImitationManager::using_builtin_model() const {
    std::lock_guard lock(mutex_);
    return using_builtin_model_;
}

std::string ImitationManager::export_dir() const {
    std::lock_guard lock(mutex_);
    return export_dir_;
}

bool ImitationManager::finish_match_and_train(bool auto_train) {
    std::lock_guard lock(mutex_);
    if (match_buffer_.size() < 30u || demo_file_path_.empty()) {
        return false;
    }

    uint32_t local_matches = 0;
    std::vector<DemoSample> local_samples;
    read_demo_file(demo_file_path_, local_matches, local_samples);

    ++local_matches;
    local_samples.insert(local_samples.end(), match_buffer_.begin(), match_buffer_.end());
    match_buffer_.clear();

    if (local_samples.size() > static_cast<size_t>(kImitMaxStoredSamples)) {
        const size_t trim = local_samples.size() - static_cast<size_t>(kImitMaxStoredSamples);
        local_samples.erase(local_samples.begin(), local_samples.begin() + static_cast<std::ptrdiff_t>(trim));
    }

    if (!write_demo_file(demo_file_path_, local_matches, local_samples)) {
        return false;
    }
    local_recorded_matches_ = local_matches;
    if (loaded_demo_files_ == 0u) {
        loaded_demo_files_ = 1u;
    }

    if (auto_train) {
        uint32_t comb_matches = 0;
        std::vector<DemoSample> comb_samples;
        const DemoCollectionStats stats = load_all_demo_files_from_paths({data_dir_}, comb_matches, comb_samples);
        loaded_demo_files_ = stats.files_loaded;
        if (comb_samples.size() >= 30u) {
            model_ = train_model_from_samples(comb_matches, comb_samples);
            using_builtin_model_ = false;
            save_model_locked();
        }
    }
    return true;
}

bool ImitationManager::train_from_saved_demos() {
    std::lock_guard lock(mutex_);
    uint32_t matches = 0;
    std::vector<DemoSample> samples;
    const DemoCollectionStats stats = load_all_demo_files_from_paths({data_dir_}, matches, samples);
    if (samples.size() < 30u) {
        return false;
    }
    loaded_demo_files_ = stats.files_loaded;
    model_ = train_model_from_samples(matches, samples);
    using_builtin_model_ = false;
    return save_model_locked();
}

bool ImitationManager::export_shareable_pack(bool local_only, std::string& out_demo_path,
                                             std::string& out_json_path) const {
    out_demo_path.clear();
    out_json_path.clear();

    std::string src_path;
    std::string exp_dir;
    {
        std::lock_guard lock(mutex_);
        src_path = local_only ? demo_file_path_ : data_dir_;
        exp_dir = export_dir_;
    }
    if (src_path.empty() || exp_dir.empty()) return false;

    uint32_t matches = 0;
    std::vector<DemoSample> samples;
    const DemoCollectionStats stats = load_all_demo_files_from_paths({src_path}, matches, samples);
    if (samples.size() < 30u) return false;

    const LearnedPlaystyleModel pack_model = train_model_from_samples(matches, samples);
    const uint32_t stage_cnt = count_bits16(pack_model.stages_covered_mask);
    const std::string stamp = format_timestamp_now();

    char base_name[128];
    std::snprintf(base_name, sizeof(base_name), "splat_ai_%s_%s_%um_%ust", local_only ? "my" : "pack", stamp.c_str(),
                  matches, stage_cnt);

    const std::filesystem::path exp_base(exp_dir);
    const std::string demo_out = (exp_base / (std::string(base_name) + ".splatdemo")).string();
    const std::string json_out = (exp_base / (std::string(base_name) + ".json")).string();

    if (!write_demo_file(demo_out, matches, samples)) return false;
    if (!write_dataset_json_report(json_out, stats, pack_model, samples)) return false;

    out_demo_path = demo_out;
    out_json_path = json_out;
    return true;
}

void ImitationManager::reset_all_data() {
    std::lock_guard lock(mutex_);
    match_buffer_.clear();
    model_ = LearnedPlaystyleModel{};
    loaded_demo_files_ = 0;
    local_recorded_matches_ = 0;
    using_builtin_model_ = false;
    std::error_code ec;
    if (!demo_file_path_.empty()) std::filesystem::remove(demo_file_path_, ec);
    if (!model_file_path_.empty()) std::filesystem::remove(model_file_path_, ec);
}

bool ImitationManager::apply_selfplay_model(const LearnedPlaystyleModel& model) {
    std::lock_guard lock(mutex_);
    model_ = model;
    using_builtin_model_ = false;
    if (model_file_path_.empty()) return false;
    return save_model_locked();
}

bool ImitationManager::restore_builtin_model() {
    std::lock_guard lock(mutex_);
    LearnedPlaystyleModel builtin{};
    if (!load_builtin_learned_model(builtin)) {
        return false;
    }
    model_ = builtin;
    using_builtin_model_ = true;
    if (!model_file_path_.empty()) {
        save_model_locked();
    }
    return true;
}

void rebuild_stage_waypoints_from_heatmap(LearnedPlaystyleModel& model, int stage_id, const float* mean_rel_y_grid) {
    if (stage_id < 0 || stage_id >= 16) return;
    struct CellCand {
        int cx;
        int cz;
        float score;
    };
    std::vector<CellCand> cands;
    for (int z = 0; z < kImitHeatmapDim; ++z) {
        for (int x = 0; x < kImitHeatmapDim; ++x) {
            const int idx = z * kImitHeatmapDim + x;
            const float sc = model.stage_heatmap[stage_id][idx];
            if (sc <= 0.05f) continue;
            const float ru = cell_to_uv(x);
            if (ru < -0.78f || ru > 0.85f) continue;
            cands.push_back({x, z, sc});
        }
    }
    std::sort(cands.begin(), cands.end(), [](const CellCand& a, const CellCand& b) { return a.score > b.score; });

    int wp_count = 0;
    for (const auto& c : cands) {
        if (wp_count >= kImitMaxStageWaypoints) break;
        const float ru = cell_to_uv(c.cx);
        const float rv = cell_to_uv(c.cz);
        bool too_close = false;
        for (int k = 0; k < wp_count; ++k) {
            const float du = ru - model.stage_waypoints[stage_id][k].x;
            const float dv = rv - model.stage_waypoints[stage_id][k].z;
            if (std::sqrt(du * du + dv * dv) < 0.24f) {
                too_close = true;
                break;
            }
        }
        if (too_close) continue;
        const int idx = c.cz * kImitHeatmapDim + c.cx;
        const float ry = mean_rel_y_grid ? mean_rel_y_grid[idx] : 0.0f;
        model.stage_waypoints[stage_id][wp_count++] = Vec3{ru, ry, rv};
    }
    model.stage_waypoint_count[stage_id] = static_cast<uint8_t>(wp_count);
}

ImitationPrediction ImitationManager::predict(const float features[kImitFeatureDim]) const {
    std::lock_guard lock(mutex_);
    return evaluate_mlp(model_, features);
}

float ImitationManager::query_stage_heatmap(int stage_id, float rel_u, float rel_v) const {
    std::lock_guard lock(mutex_);
    return query_model_heatmap(model_, stage_id, rel_u, rel_v);
}

std::vector<Vec3> ImitationManager::get_stage_waypoints_uv(int stage_id) const {
    std::lock_guard lock(mutex_);
    std::vector<Vec3> out;
    if (stage_id < 0 || stage_id >= 16) return out;
    const int n = std::min<int>(model_.stage_waypoint_count[stage_id], kImitMaxStageWaypoints);
    out.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        out.push_back(model_.stage_waypoints[stage_id][i]);
    }
    return out;
}

LearnedPlaystyleModel ImitationManager::snapshot_model() const {
    std::lock_guard lock(mutex_);
    return model_;
}

bool load_builtin_learned_model(LearnedPlaystyleModel& out_model) {
    if (kBuiltinLearnedModelSize != sizeof(LearnedPlaystyleModel)) {
        return false;
    }
    LearnedPlaystyleModel tmp{};
    std::memcpy(&tmp, kBuiltinLearnedModelBytes, sizeof(LearnedPlaystyleModel));
    if (tmp.magic != 0x53504C4Du || tmp.version != 1u || tmp.total_samples == 0u) {
        return false;
    }
    out_model = tmp;
    return true;
}

bool ImitationManager::load_model_locked() {
    if (read_learned_model_file(model_file_path_, model_)) {
        using_builtin_model_ = false;
        return true;
    }
    if (load_builtin_learned_model(model_)) {
        using_builtin_model_ = true;
        return true;
    }
    using_builtin_model_ = false;
    return false;
}

bool ImitationManager::save_model_locked() const {
    return write_learned_model_file(model_file_path_, model_);
}

LearnedPlaystyleModel train_model_from_samples(uint32_t matches, const std::vector<DemoSample>& samples) {
    LearnedPlaystyleModel next{};
    next.matches_recorded = matches;
    next.total_samples = static_cast<uint32_t>(samples.size());
    if (samples.empty()) {
        return next;
    }

    // 1. Build per-stage spatial visitation heatmaps, height averages, & tactical priors
    std::array<std::array<float, kImitHeatmapDim * kImitHeatmapDim>, 16> raw_heat{};
    std::array<std::array<float, kImitHeatmapDim * kImitHeatmapDim>, 16> sum_y{};
    std::array<std::array<int, kImitHeatmapDim * kImitHeatmapDim>, 16> cnt_y{};

    int squid_cnt = 0;
    int on_friendly_cnt = 0;
    int paint_on_friendly_cnt = 0;
    float refill_ink_sum = 0.0f;
    int refill_ink_cnt = 0;
    float retreat_dmg_sum = 0.0f;
    int retreat_dmg_cnt = 0;
    float flank_v_sum = 0.0f;
    int flank_v_cnt = 0;
    float paint_pitch_sum = 0.0f;
    int paint_pitch_cnt = 0;
    int combat_cnt = 0;
    int combat_shoot_cnt = 0;
    int combat_jump_cnt = 0;

    std::array<int, kImitActionDim> pos_counts{};
    const int n_samples = static_cast<int>(samples.size());

    for (const auto& s : samples) {
        const uint8_t st = (s.stage_id < 16u) ? s.stage_id : 0u;
        next.stages_covered_mask |= (1u << st);
        const int cx = uv_to_cell(s.rel_u);
        const int cz = uv_to_cell(s.rel_v);
        const int idx = cz * kImitHeatmapDim + cx;
        raw_heat[st][static_cast<size_t>(idx)] += 1.0f;
        sum_y[st][static_cast<size_t>(idx)] += s.rel_y;
        ++cnt_y[st][static_cast<size_t>(idx)];

        const bool shoot = (s.action_flags & 0x01u) != 0u;
        const bool squid = (s.action_flags & 0x02u) != 0u;
        const bool jump = (s.action_flags & 0x04u) != 0u;
        const bool sub = (s.action_flags & 0x08u) != 0u;

        if (shoot) ++pos_counts[0];
        if (squid) {
            ++pos_counts[1];
            ++squid_cnt;
        }
        if (jump) ++pos_counts[2];
        if (sub) ++pos_counts[3];

        const bool underfoot_friendly = (s.features[0] > 0.5f);
        const bool enemy_vis = (s.features[8] > 0.5f);
        if (underfoot_friendly && !enemy_vis) {
            ++on_friendly_cnt;
            if (shoot) ++paint_on_friendly_cnt;
        }
        if (underfoot_friendly && squid && !shoot && s.features[6] < 0.45f) {
            refill_ink_sum += s.features[6];
            ++refill_ink_cnt;
        }
        if (squid && !shoot && s.features[7] > 0.22f) {
            retreat_dmg_sum += s.features[7] * 100.0f;
            ++retreat_dmg_cnt;
        }
        if (std::abs(s.rel_u) < 0.65f) {
            flank_v_sum += std::abs(s.rel_v);
            ++flank_v_cnt;
        }
        if (shoot && !enemy_vis) {
            paint_pitch_sum += s.aim_pitch;
            ++paint_pitch_cnt;
        }
        if (enemy_vis) {
            ++combat_cnt;
            if (shoot) ++combat_shoot_cnt;
            if (jump) ++combat_jump_cnt;
        }
    }

    // Smooth per-stage heatmap (3x3 kernel) & extract top well-separated human waypoints per stage
    for (int st = 0; st < 16; ++st) {
        if ((next.stages_covered_mask & (1u << static_cast<uint32_t>(st))) == 0u) continue;
        float max_v = 1e-4f;
        for (int z = 0; z < kImitHeatmapDim; ++z) {
            for (int x = 0; x < kImitHeatmapDim; ++x) {
                float acc = 0.0f;
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = std::clamp(x + dx, 0, kImitHeatmapDim - 1);
                        const int nz = std::clamp(z + dz, 0, kImitHeatmapDim - 1);
                        const float w = (dx == 0 && dz == 0) ? 0.40f : 0.075f;
                        acc += raw_heat[st][static_cast<size_t>(nz * kImitHeatmapDim + nx)] * w;
                    }
                }
                next.stage_heatmap[st][z * kImitHeatmapDim + x] = acc;
                if (acc > max_v) max_v = acc;
            }
        }
        for (int i = 0; i < kImitHeatmapDim * kImitHeatmapDim; ++i) {
            next.stage_heatmap[st][i] = std::clamp(next.stage_heatmap[st][i] / max_v, 0.0f, 1.0f);
        }

        // Rank cells with direct human hits and pick up to 16 spaced waypoints outside home pad (rel_u > -0.78)
        struct CellCand {
            int cx;
            int cz;
            float score;
        };
        std::vector<CellCand> cands;
        for (int z = 0; z < kImitHeatmapDim; ++z) {
            for (int x = 0; x < kImitHeatmapDim; ++x) {
                const int idx = z * kImitHeatmapDim + x;
                if (cnt_y[st][static_cast<size_t>(idx)] <= 0) continue;
                const float ru = cell_to_uv(x);
                if (ru < -0.78f || ru > 0.85f) continue;
                cands.push_back({x, z, next.stage_heatmap[st][idx]});
            }
        }
        std::sort(cands.begin(), cands.end(), [](const CellCand& a, const CellCand& b) { return a.score > b.score; });

        int wp_count = 0;
        for (const auto& c : cands) {
            if (wp_count >= kImitMaxStageWaypoints) break;
            const float ru = cell_to_uv(c.cx);
            const float rv = cell_to_uv(c.cz);
            bool too_close = false;
            for (int k = 0; k < wp_count; ++k) {
                const float du = ru - next.stage_waypoints[st][k].x;
                const float dv = rv - next.stage_waypoints[st][k].z;
                if (std::sqrt(du * du + dv * dv) < 0.24f) {
                    too_close = true;
                    break;
                }
            }
            if (too_close) continue;
            const int idx = c.cz * kImitHeatmapDim + c.cx;
            const float ry =
                sum_y[st][static_cast<size_t>(idx)] / static_cast<float>(cnt_y[st][static_cast<size_t>(idx)]);
            next.stage_waypoints[st][wp_count++] = Vec3{ru, ry, rv};
        }
        next.stage_waypoint_count[st] = static_cast<uint8_t>(wp_count);
    }

    // Populate tactical priors from observed human behavior
    next.learned_swim_rate = std::clamp(static_cast<float>(squid_cnt) / static_cast<float>(n_samples), 0.15f, 0.95f);
    next.learned_paint_on_friendly_rate =
        (on_friendly_cnt >= 10)
            ? std::clamp(static_cast<float>(paint_on_friendly_cnt) / static_cast<float>(on_friendly_cnt), 0.0f, 0.65f)
            : 0.12f;
    next.learned_refill_ink_thresh =
        (refill_ink_cnt >= 5) ? std::clamp(refill_ink_sum / static_cast<float>(refill_ink_cnt), 0.16f, 0.42f) : 0.24f;
    next.learned_retreat_damage_thresh =
        (retreat_dmg_cnt >= 5) ? std::clamp(retreat_dmg_sum / static_cast<float>(retreat_dmg_cnt), 32.0f, 78.0f)
                               : 52.0f;
    next.learned_flank_width =
        (flank_v_cnt >= 10) ? std::clamp((flank_v_sum / static_cast<float>(flank_v_cnt)) * 1.45f, 0.25f, 1.0f) : 0.55f;
    next.learned_paint_pitch = (paint_pitch_cnt >= 10)
                                   ? std::clamp(paint_pitch_sum / static_cast<float>(paint_pitch_cnt), -0.45f, -0.10f)
                                   : -0.24f;
    if (combat_cnt >= 10) {
        const float shoot_ratio = static_cast<float>(combat_shoot_cnt) / static_cast<float>(combat_cnt);
        next.learned_aggression = std::clamp(0.78f + shoot_ratio * 0.45f, 0.78f, 1.25f);
        next.learned_jump_combat_rate =
            std::clamp(static_cast<float>(combat_jump_cnt) / static_cast<float>(combat_cnt), 0.02f, 0.45f);
    }

    // 2. Initialize & train 16 -> 16 (ReLU) -> 4 (Sigmoid) MLP via Adam
    uint32_t rng = 0x51A7A101u;
    auto rand_signed = [&rng]() -> float { return (static_cast<float>(lcg_next(rng) & 0xFFFFu) / 32767.5f) - 1.0f; };
    const float scale1 = std::sqrt(2.0f / static_cast<float>(kImitFeatureDim));
    const float scale2 = std::sqrt(2.0f / static_cast<float>(kImitHiddenDim));
    for (int i = 0; i < kImitHiddenDim; ++i) {
        next.b1[i] = 0.0f;
        for (int j = 0; j < kImitFeatureDim; ++j) {
            next.w1[i][j] = rand_signed() * scale1 * 0.5f;
        }
    }
    for (int a = 0; a < kImitActionDim; ++a) {
        const float p = std::clamp(static_cast<float>(pos_counts[a]) / static_cast<float>(n_samples), 0.02f, 0.98f);
        next.b2[a] = std::log(p / (1.0f - p));
        for (int i = 0; i < kImitHiddenDim; ++i) {
            next.w2[a][i] = rand_signed() * scale2 * 0.4f;
        }
    }

    // Light class-balance weighting so jump/sub stay learnable without drowning shoot/squid
    float pos_w[kImitActionDim]{};
    for (int a = 0; a < kImitActionDim; ++a) {
        const int pos = std::max(1, pos_counts[a]);
        const int neg = std::max(1, n_samples - pos_counts[a]);
        pos_w[a] = std::clamp(static_cast<float>(neg) / static_cast<float>(pos), 1.0f, 3.5f);
    }

    // Adam moment buffers
    float m_w1[kImitHiddenDim][kImitFeatureDim]{}, v_w1[kImitHiddenDim][kImitFeatureDim]{};
    float m_b1[kImitHiddenDim]{}, v_b1[kImitHiddenDim]{};
    float m_w2[kImitActionDim][kImitHiddenDim]{}, v_w2[kImitActionDim][kImitHiddenDim]{};
    float m_b2[kImitActionDim]{}, v_b2[kImitActionDim]{};

    float gw1[kImitHiddenDim][kImitFeatureDim]{};
    float gb1[kImitHiddenDim]{};
    float gw2[kImitActionDim][kImitHiddenDim]{};
    float gb2[kImitActionDim]{};

    const int train_n = std::min(n_samples, 40000);
    std::vector<int> order(static_cast<size_t>(train_n));
    for (int i = 0; i < train_n; ++i) {
        order[static_cast<size_t>(i)] = static_cast<int>((static_cast<uint64_t>(i) * static_cast<uint64_t>(n_samples)) /
                                                         static_cast<uint64_t>(train_n));
    }

    constexpr int kEpochs = 24;
    constexpr int kBatch = 64;
    constexpr float kLr = 0.015f;
    constexpr float kBeta1 = 0.9f;
    constexpr float kBeta2 = 0.999f;
    constexpr float kEps = 1e-6f;
    constexpr float kL2 = 1e-4f;
    float b1_pow = 1.0f;
    float b2_pow = 1.0f;

    auto adam_step = [&](float& w, float& m, float& v, float g) {
        g += kL2 * w;
        m = kBeta1 * m + (1.0f - kBeta1) * g;
        v = kBeta2 * v + (1.0f - kBeta2) * (g * g);
        const float mh = m / (1.0f - b1_pow);
        const float vh = v / (1.0f - b2_pow);
        w -= kLr * mh / (std::sqrt(vh) + kEps);
    };

    for (int ep = 0; ep < kEpochs; ++ep) {
        for (int i = train_n - 1; i > 0; --i) {
            const int j = static_cast<int>(lcg_next(rng) % static_cast<uint32_t>(i + 1));
            std::swap(order[static_cast<size_t>(i)], order[static_cast<size_t>(j)]);
        }

        for (int start = 0; start < train_n; start += kBatch) {
            const int end = std::min(start + kBatch, train_n);
            const float inv_bs = 1.0f / static_cast<float>(std::max(1, end - start));

            std::memset(gw1, 0, sizeof(gw1));
            std::memset(gb1, 0, sizeof(gb1));
            std::memset(gw2, 0, sizeof(gw2));
            std::memset(gb2, 0, sizeof(gb2));

            for (int k = start; k < end; ++k) {
                const DemoSample& s = samples[static_cast<size_t>(order[static_cast<size_t>(k)])];

                float z1[kImitHiddenDim]{};
                float h[kImitHiddenDim]{};
                for (int i = 0; i < kImitHiddenDim; ++i) {
                    float acc = next.b1[i];
                    for (int j = 0; j < kImitFeatureDim; ++j) {
                        acc += next.w1[i][j] * s.features[j];
                    }
                    z1[i] = acc;
                    h[i] = (acc > 0.0f) ? acc : 0.0f;
                }

                float d_out[kImitActionDim]{};
                for (int a = 0; a < kImitActionDim; ++a) {
                    float acc = next.b2[a];
                    for (int i = 0; i < kImitHiddenDim; ++i) {
                        acc += next.w2[a][i] * h[i];
                    }
                    const float p = sigmoidf_safe(acc);
                    const float y = ((s.action_flags & (1u << a)) != 0u) ? 1.0f : 0.0f;
                    const float wt = (y > 0.5f) ? pos_w[a] : 1.0f;
                    const float d = (p - y) * wt * inv_bs;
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
                        dh += d_out[a] * next.w2[a][i];
                    }
                    gb1[i] += dh;
                    for (int j = 0; j < kImitFeatureDim; ++j) {
                        gw1[i][j] += dh * s.features[j];
                    }
                }
            }

            b1_pow *= kBeta1;
            b2_pow *= kBeta2;
            for (int i = 0; i < kImitHiddenDim; ++i) {
                adam_step(next.b1[i], m_b1[i], v_b1[i], gb1[i]);
                for (int j = 0; j < kImitFeatureDim; ++j) {
                    adam_step(next.w1[i][j], m_w1[i][j], v_w1[i][j], gw1[i][j]);
                }
            }
            for (int a = 0; a < kImitActionDim; ++a) {
                adam_step(next.b2[a], m_b2[a], v_b2[a], gb2[a]);
                for (int i = 0; i < kImitHiddenDim; ++i) {
                    adam_step(next.w2[a][i], m_w2[a][i], v_w2[a][i], gw2[a][i]);
                }
            }
        }
    }

    // 3. Evaluate final binary cross-entropy loss & accuracy
    double loss_sum = 0.0;
    int correct = 0;
    int eval_cnt = 0;
    const int eval_step = std::max(1, n_samples / 20000);
    for (int idx = 0; idx < n_samples; idx += eval_step) {
        const auto& s = samples[static_cast<size_t>(idx)];
        const ImitationPrediction pred = evaluate_mlp(next, s.features);
        const float ps[kImitActionDim] = {pred.shoot_prob, pred.squid_prob, pred.jump_prob, pred.sub_prob};
        for (int a = 0; a < kImitActionDim; ++a) {
            const float y = ((s.action_flags & (1u << a)) != 0u) ? 1.0f : 0.0f;
            const float pc = std::clamp(ps[a], 1e-5f, 1.0f - 1e-5f);
            loss_sum -= static_cast<double>(y) * std::log(pc) + static_cast<double>(1.0f - y) * std::log(1.0f - pc);
            if ((pc >= 0.5f) == (y >= 0.5f)) ++correct;
            ++eval_cnt;
        }
    }
    if (eval_cnt > 0) {
        next.train_loss = static_cast<float>(loss_sum / static_cast<double>(eval_cnt));
        next.train_accuracy = static_cast<float>(correct) / static_cast<float>(eval_cnt);
    }
    return next;
}

bool merge_learned_models(const std::vector<LearnedPlaystyleModel>& models,
                          const LearnedPlaystyleModel* base_model,
                          LearnedPlaystyleModel& out_model,
                          bool es_batch_scale) {
    if (models.empty()) return false;
    for (const auto& m : models) {
        if (m.magic != 0x53504C4Du || m.version != 1u) {
            return false;
        }
    }

    const bool valid_base =
        (base_model != nullptr && base_model->magic == 0x53504C4Du && base_model->version == 1u);

    LearnedPlaystyleModel merged{};
    merged.magic = 0x53504C4Du;
    merged.version = 1u;

    const float inv_n = 1.0f / static_cast<float>(models.size());
    uint64_t total_matches = valid_base ? static_cast<uint64_t>(base_model->matches_recorded) : 0ULL;
    uint64_t total_samples = valid_base ? static_cast<uint64_t>(base_model->total_samples) : 0ULL;

    double sum_loss = 0.0;
    double sum_acc = 0.0;
    double sum_swim = 0.0;
    double sum_paint_friendly = 0.0;
    double sum_refill = 0.0;
    double sum_retreat = 0.0;
    double sum_flank = 0.0;
    double sum_pitch = 0.0;
    double sum_agg = 0.0;
    double sum_jump = 0.0;

    merged.stages_covered_mask = valid_base ? base_model->stages_covered_mask : 0u;
    for (const auto& m : models) {
        if (valid_base) {
            if (m.matches_recorded > base_model->matches_recorded) {
                total_matches += static_cast<uint64_t>(m.matches_recorded - base_model->matches_recorded);
            }
            if (m.total_samples > base_model->total_samples) {
                total_samples += static_cast<uint64_t>(m.total_samples - base_model->total_samples);
            }
        } else {
            total_matches += static_cast<uint64_t>(m.matches_recorded);
            total_samples += static_cast<uint64_t>(m.total_samples);
        }
        merged.stages_covered_mask |= m.stages_covered_mask;
        sum_loss += static_cast<double>(m.train_loss);
        sum_acc += static_cast<double>(m.train_accuracy);
        sum_swim += static_cast<double>(m.learned_swim_rate);
        sum_paint_friendly += static_cast<double>(m.learned_paint_on_friendly_rate);
        sum_refill += static_cast<double>(m.learned_refill_ink_thresh);
        sum_retreat += static_cast<double>(m.learned_retreat_damage_thresh);
        sum_flank += static_cast<double>(m.learned_flank_width);
        sum_pitch += static_cast<double>(m.learned_paint_pitch);
        sum_agg += static_cast<double>(m.learned_aggression);
        sum_jump += static_cast<double>(m.learned_jump_combat_rate);

        for (int i = 0; i < kImitHiddenDim; ++i) {
            merged.b1[i] += m.b1[i] * inv_n;
            for (int j = 0; j < kImitFeatureDim; ++j) {
                merged.w1[i][j] += m.w1[i][j] * inv_n;
            }
        }
        for (int a = 0; a < kImitActionDim; ++a) {
            merged.b2[a] += m.b2[a] * inv_n;
            for (int i = 0; i < kImitHiddenDim; ++i) {
                merged.w2[a][i] += m.w2[a][i] * inv_n;
            }
        }
    }

    merged.matches_recorded = static_cast<uint32_t>(std::min<uint64_t>(total_matches, 0xFFFFFFFFULL));
    merged.total_samples = static_cast<uint32_t>(std::min<uint64_t>(total_samples, 0xFFFFFFFFULL));
    merged.train_loss = static_cast<float>(sum_loss * static_cast<double>(inv_n));
    merged.train_accuracy = std::clamp(static_cast<float>(sum_acc * static_cast<double>(inv_n)), 0.0f, 1.0f);

    const bool apply_es_scale = es_batch_scale && valid_base && models.size() > 1u;
    const float es_scale = apply_es_scale ? std::sqrt(static_cast<float>(models.size())) : 1.0f;
    auto scale_from_base = [&](float mean_val, float base_val) -> float {
        return apply_es_scale ? (base_val + es_scale * (mean_val - base_val)) : mean_val;
    };

    if (apply_es_scale) {
        for (int i = 0; i < kImitHiddenDim; ++i) {
            merged.b1[i] = std::clamp(scale_from_base(merged.b1[i], base_model->b1[i]), -4.0f, 4.0f);
            for (int j = 0; j < kImitFeatureDim; ++j) {
                merged.w1[i][j] = std::clamp(scale_from_base(merged.w1[i][j], base_model->w1[i][j]), -4.0f, 4.0f);
            }
        }
        for (int a = 0; a < kImitActionDim; ++a) {
            merged.b2[a] = std::clamp(scale_from_base(merged.b2[a], base_model->b2[a]), -4.0f, 4.0f);
            for (int i = 0; i < kImitHiddenDim; ++i) {
                merged.w2[a][i] = std::clamp(scale_from_base(merged.w2[a][i], base_model->w2[a][i]), -4.0f, 4.0f);
            }
        }
    }

    merged.learned_swim_rate = std::clamp(
        scale_from_base(static_cast<float>(sum_swim * inv_n), valid_base ? base_model->learned_swim_rate : 0.65f),
        0.15f, 0.98f);
    merged.learned_paint_on_friendly_rate =
        std::clamp(scale_from_base(static_cast<float>(sum_paint_friendly * inv_n),
                                   valid_base ? base_model->learned_paint_on_friendly_rate : 0.12f),
                   0.02f, 0.65f);
    merged.learned_refill_ink_thresh =
        std::clamp(scale_from_base(static_cast<float>(sum_refill * inv_n),
                                   valid_base ? base_model->learned_refill_ink_thresh : 0.24f),
                   0.10f, 0.45f);
    merged.learned_retreat_damage_thresh =
        std::clamp(scale_from_base(static_cast<float>(sum_retreat * inv_n),
                                   valid_base ? base_model->learned_retreat_damage_thresh : 52.0f),
                   25.0f, 85.0f);
    merged.learned_flank_width = std::clamp(
        scale_from_base(static_cast<float>(sum_flank * inv_n), valid_base ? base_model->learned_flank_width : 0.55f),
        0.15f, 1.0f);
    merged.learned_paint_pitch = std::clamp(
        scale_from_base(static_cast<float>(sum_pitch * inv_n), valid_base ? base_model->learned_paint_pitch : -0.24f),
        -0.55f, -0.05f);
    merged.learned_aggression = std::clamp(
        scale_from_base(static_cast<float>(sum_agg * inv_n), valid_base ? base_model->learned_aggression : 1.0f),
        0.55f, 1.50f);
    merged.learned_jump_combat_rate = std::clamp(
        scale_from_base(static_cast<float>(sum_jump * inv_n), valid_base ? base_model->learned_jump_combat_rate : 0.08f),
        0.0f, 0.45f);

    for (int s = 0; s < 16; ++s) {
        const uint32_t bit = 1u << static_cast<uint32_t>(s);
        if ((merged.stages_covered_mask & bit) == 0u) continue;
        int cov_cnt = 0;
        for (const auto& m : models) {
            if ((m.stages_covered_mask & bit) == 0u) continue;
            ++cov_cnt;
            for (int k = 0; k < kImitHeatmapDim * kImitHeatmapDim; ++k) {
                merged.stage_heatmap[s][k] += m.stage_heatmap[s][k];
            }
        }
        if (cov_cnt > 0) {
            const float inv_cov = 1.0f / static_cast<float>(cov_cnt);
            for (int k = 0; k < kImitHeatmapDim * kImitHeatmapDim; ++k) {
                merged.stage_heatmap[s][k] = std::clamp(merged.stage_heatmap[s][k] * inv_cov, 0.0f, 1.0f);
            }
        } else if (valid_base && (base_model->stages_covered_mask & bit) != 0u) {
            std::memcpy(merged.stage_heatmap[s], base_model->stage_heatmap[s], sizeof(merged.stage_heatmap[s]));
        }
        rebuild_stage_waypoints_from_heatmap(merged, s, nullptr);
    }

    out_model = merged;
    return true;
}

} // namespace offline_battle::ai
