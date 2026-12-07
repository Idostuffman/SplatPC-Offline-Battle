#include "ai_imitation.h"
#include "gambit_addrs.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace offline_battle;
using namespace offline_battle::ai;

void print_usage() {
    std::printf(
        "Offline Battle AI Dataset Tool\n"
        "Usage:\n"
        "  offline_battle_ai_tool inspect      <demo_or_dir...> [--json <report.json>]\n"
        "  offline_battle_ai_tool merge        <demo_or_dir...> -o <out.splatdemo> [--json <report.json>]\n"
        "  offline_battle_ai_tool train        <demo_or_dir...> -o <out_learned.bin> [--json <report.json>]\n"
        "  offline_battle_ai_tool merge-models <model1.bin> [model2.bin ...] -o <out_learned.bin> "
        "[--base <base_learned.bin>] [--es-batch]\n");
}

void print_model_report(const DemoCollectionStats* stats, const LearnedPlaystyleModel& model,
                        const std::vector<DemoSample>* samples) {
    if (stats) {
        std::printf("Files loaded: %u (duplicates skipped: %u)\n", stats->files_loaded, stats->duplicate_files_skipped);
    }
    std::printf("Matches: %u  |  Samples: %u  |  Model acc: %.1f%%  |  BCE loss: %.4f\n", model.matches_recorded,
                model.total_samples, static_cast<double>(model.train_accuracy) * 100.0,
                static_cast<double>(model.train_loss));

    std::printf("\nExtracted Tactical Priors:\n");
    std::printf("  swim_rate              = %.3f\n", static_cast<double>(model.learned_swim_rate));
    std::printf("  paint_on_friendly_rate = %.3f\n", static_cast<double>(model.learned_paint_on_friendly_rate));
    std::printf("  refill_ink_thresh      = %.3f\n", static_cast<double>(model.learned_refill_ink_thresh));
    std::printf("  retreat_damage_thresh  = %.1f\n", static_cast<double>(model.learned_retreat_damage_thresh));
    std::printf("  flank_width            = %.3f\n", static_cast<double>(model.learned_flank_width));
    std::printf("  paint_pitch            = %+.3f\n", static_cast<double>(model.learned_paint_pitch));
    std::printf("  aggression             = %.3f\n", static_cast<double>(model.learned_aggression));
    std::printf("  jump_combat_rate       = %.3f\n", static_cast<double>(model.learned_jump_combat_rate));

    std::printf("\nPer-Stage Breakdown:\n");
    for (int s = 0; s < 16; ++s) {
        const uint32_t sc = stats ? stats->stage_samples[static_cast<size_t>(s)] : 0u;
        const bool covered = ((model.stages_covered_mask & (1u << static_cast<uint32_t>(s))) != 0u) || (sc > 0u);
        if (!covered) continue;
        std::printf("  [%2d] %-22s samples=%6u  waypoints=%2u\n", s,
                    kOfficialStages[static_cast<size_t>(s)].display_name, sc,
                    static_cast<unsigned>(model.stage_waypoint_count[s]));
    }

    if (stats && samples && !samples->empty()) {
        static constexpr const char* kRuleNames[4] = {"Turf War", "Rainmaker", "Splat Zones", "Tower Control"};
        static constexpr const char* kWpnNames[7] = {"Shooter", "Roller",    "Charger", "Slosher",
                                                     "Blaster", "Splatling", "Brush"};
        std::printf("\nBy Rule:\n");
        for (int r = 0; r < 4; ++r) {
            if (stats->rule_samples[static_cast<size_t>(r)] > 0u) {
                std::printf("  %-16s %u\n", kRuleNames[r], stats->rule_samples[static_cast<size_t>(r)]);
            }
        }
        std::printf("\nBy Weapon Class:\n");
        for (int w = 0; w < 7; ++w) {
            if (stats->weapon_class_samples[static_cast<size_t>(w)] > 0u) {
                std::printf("  %-16s %u\n", kWpnNames[w], stats->weapon_class_samples[static_cast<size_t>(w)]);
            }
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        print_usage();
        return 1;
    }

    const std::string cmd = argv[1];
    std::vector<std::string> inputs;
    std::string out_path;
    std::string json_path;
    std::string base_model_path;
    bool es_batch_scale = false;

    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if ((arg == "-o" || arg == "--out") && i + 1 < argc) {
            out_path = argv[++i];
        } else if (arg == "--json" && i + 1 < argc) {
            json_path = argv[++i];
        } else if (arg == "--base" && i + 1 < argc) {
            base_model_path = argv[++i];
        } else if (arg == "--es-batch") {
            es_batch_scale = true;
        } else {
            inputs.push_back(arg);
        }
    }

    if (inputs.empty()) {
        print_usage();
        return 1;
    }

    if (cmd == "merge-models") {
        if (out_path.empty()) {
            std::fprintf(stderr, "Error: 'merge-models' requires -o <out_learned.bin>\n");
            return 1;
        }
        std::vector<LearnedPlaystyleModel> models;
        models.reserve(inputs.size());
        for (const auto& p : inputs) {
            LearnedPlaystyleModel m{};
            if (!read_learned_model_file(p, m)) {
                std::fprintf(stderr, "Error: failed to read model '%s'\n", p.c_str());
                return 2;
            }
            models.push_back(m);
        }
        LearnedPlaystyleModel base_model{};
        bool has_base = false;
        if (!base_model_path.empty()) {
            if (!read_learned_model_file(base_model_path, base_model)) {
                std::fprintf(stderr, "Error: failed to read base model '%s'\n", base_model_path.c_str());
                return 2;
            }
            has_base = true;
        }
        LearnedPlaystyleModel merged{};
        if (!merge_learned_models(models, has_base ? &base_model : nullptr, merged, es_batch_scale)) {
            std::fprintf(stderr, "Error: failed to merge models.\n");
            return 3;
        }
        if (!write_learned_model_file(out_path, merged)) {
            std::fprintf(stderr, "Error: failed to write %s\n", out_path.c_str());
            return 3;
        }
        print_model_report(nullptr, merged, nullptr);
        std::printf("\nWrote merged model: %s (%zu inputs)\n", out_path.c_str(), models.size());
        return 0;
    }

    // Allow `inspect path/to/offline_battle_learned.bin` as a single trained-model inspection
    if (cmd == "inspect" && inputs.size() == 1u) {
        LearnedPlaystyleModel direct_model{};
        if (read_learned_model_file(inputs[0], direct_model)) {
            print_model_report(nullptr, direct_model, nullptr);
            if (!json_path.empty()) {
                DemoCollectionStats empty_stats{};
                empty_stats.total_matches = direct_model.matches_recorded;
                empty_stats.total_samples = direct_model.total_samples;
                empty_stats.stages_mask = direct_model.stages_covered_mask;
                write_dataset_json_report(json_path, empty_stats, direct_model, {});
                std::printf("\nWrote JSON report: %s\n", json_path.c_str());
            }
            return 0;
        }
    }

    uint32_t matches = 0;
    std::vector<DemoSample> samples;
    const DemoCollectionStats stats = load_all_demo_files_from_paths(inputs, matches, samples);
    if (samples.empty()) {
        std::fprintf(stderr, "Error: no valid demo samples found in the given path(s).\n");
        return 2;
    }

    const LearnedPlaystyleModel model = train_model_from_samples(matches, samples);

    if (cmd == "inspect") {
        print_model_report(&stats, model, &samples);
    } else if (cmd == "merge") {
        if (out_path.empty()) {
            std::fprintf(stderr, "Error: 'merge' requires -o <out.splatdemo>\n");
            return 1;
        }
        if (!write_demo_file(out_path, matches, samples)) {
            std::fprintf(stderr, "Error: failed to write %s\n", out_path.c_str());
            return 3;
        }
        print_model_report(&stats, model, &samples);
        std::printf("\nWrote merged demo pack: %s (%u samples, %u matches)\n", out_path.c_str(), stats.total_samples,
                    matches);
    } else if (cmd == "train") {
        if (out_path.empty()) {
            std::fprintf(stderr, "Error: 'train' requires -o <out_learned.bin>\n");
            return 1;
        }
        if (!write_learned_model_file(out_path, model)) {
            std::fprintf(stderr, "Error: failed to write %s\n", out_path.c_str());
            return 3;
        }
        print_model_report(&stats, model, &samples);
        std::printf("\nWrote trained model: %s\n", out_path.c_str());
    } else {
        std::fprintf(stderr, "Error: unknown command '%s'\n", cmd.c_str());
        print_usage();
        return 1;
    }

    if (!json_path.empty()) {
        if (!write_dataset_json_report(json_path, stats, model, samples)) {
            std::fprintf(stderr, "Error: failed to write JSON report %s\n", json_path.c_str());
            return 4;
        }
        std::printf("Wrote JSON report: %s\n", json_path.c_str());
    }
    return 0;
}
