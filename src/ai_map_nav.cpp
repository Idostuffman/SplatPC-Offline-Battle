#include "ai_map_nav.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>

namespace offline_battle::ai {

namespace {

// Per-stage shape modifiers tailoring lane width, perch elevation, and verticality across all 16 maps.
struct StageTopologyTuning {
    float mid_elevation;
    float perch_elevation;
    float flank_spread;
    bool narrow_corridor_map; // e.g., Port Mackerel / Arowana Mall / Walleye Warehouse
    bool vertical_map;        // e.g., Moray Towers / Flounder Heights
    bool asymmetric_focus;    // e.g., Saltspray Rig north deck / Camp Triggerfish side bridges
};

constexpr std::array<StageTopologyTuning, 16> kStageTuning = {{
    {0.5f, 3.5f, 0.90f, false, false, false},   // 0: Urchin Underpass
    {0.0f, 3.0f, 0.85f, true, false, false},    // 1: Walleye Warehouse
    {1.5f, 4.5f, 1.05f, false, false, true},    // 2: Saltspray Rig
    {0.0f, 4.0f, 0.78f, true, false, false},    // 3: Arowana Mall
    {4.5f, 3.0f, 1.00f, false, true, false},    // 4: Blackbelly Skatepark (high central tower)
    {0.5f, 3.5f, 1.05f, false, false, true},    // 5: Camp Triggerfish (wide side channels)
    {0.0f, 2.0f, 0.75f, true, false, false},    // 6: Port Mackerel (parallel lanes)
    {1.5f, 4.0f, 1.08f, false, false, false},   // 7: Kelp Dome (broad outer ring + catwalks)
    {-14.0f, -4.0f, 0.92f, false, true, false}, // 8: Moray Towers (deep mid valley!)
    {-2.0f, 3.0f, 0.95f, false, false, true},   // 9: Bluefin Depot (split basins)
    {2.5f, 1.0f, 0.80f, true, false, false},    // 10: Hammerhead Bridge (upper/lower bridge)
    {3.5f, 6.5f, 1.00f, false, true, false},    // 11: Flounder Heights (tall apartment blocks)
    {1.0f, 4.5f, 0.98f, false, false, false},   // 12: Museum d'Alfonsino
    {0.5f, 3.5f, 0.96f, false, false, false},   // 13: Ancho-V Games
    {0.0f, 4.0f, 1.02f, false, false, false},   // 14: Piranha Pit
    {0.5f, 2.5f, 0.92f, false, false, false},   // 15: Mahi-Mahi Resort
}};

} // namespace

void StageNavigator::init_for_stage(int stage_id, BattleRule rule) {
    stage_id_ = std::clamp(stage_id, 0, 15);
    rule_ = rule;
    calibrated_ = false;
    kcl_ = nullptr;
    obstacle_grid_.fill(0);
    kcl_nav_ready_ = false;
    kcl_nav_walkable_count_ = 0;
    kcl_nav_.fill(KclNavCell{});

    const auto& info = kOfficialStages[static_cast<size_t>(stage_id_)];
    const auto& tune = kStageTuning[static_cast<size_t>(stage_id_)];

    abnormal_y_ = info.abnormal_y;
    half_len_ = info.half_len;
    world_scale_ = 1.0f;
    half_width_ = info.half_width * tune.flank_spread;
    base_y_ = 0.0f;
    center_ = {0.0f, 0.0f, 0.0f};
    forward_dir_ = {0.0f, 0.0f, -1.0f};
    right_dir_ = {1.0f, 0.0f, 0.0f};

    const float side_u = tune.narrow_corridor_map ? 0.35f : 0.08f;
    const float ramp_dy = tune.vertical_map ? (tune.mid_elevation * 0.55f) : 0.0f;
    const float asym_v = tune.asymmetric_focus ? 0.20f : 0.0f;

    if (stage_id_ == 2) {
        // Saltspray Rig has spawns on the south wings with an open ocean pit along v=0;
        // route exits, flanks, perches, and center objective into the north arena (+v).
        norm_nodes_ = {
            {-0.96f, 0.00f, 0.0f, NavNodeKind::AlphaSpawn, 0, 5.0f, 0.1f},                // 0: Alpha Spawn
            {-0.54f, 0.18f, -4.0f, NavNodeKind::HomeTurf, -1, 5.5f, 1.2f},                // 1: Alpha South Deck
            {-0.56f, 0.56f, -5.0f, NavNodeKind::HomeTurf, 1, 5.5f, 1.3f},                 // 2: Alpha North Approach
            {-0.74f, 0.26f, -3.0f, NavNodeKind::HomeTurf, 0, 5.5f, 1.4f},                 // 3: Alpha Spawn Exit
            {-0.34f, 0.36f, -6.0f, NavNodeKind::FlankLeft, -1, 4.5f, 1.6f},               // 4: Alpha West Flank
            {-0.36f, 0.88f, -6.0f, NavNodeKind::FlankRight, 1, 4.5f, 1.7f},               // 5: Alpha North Yard
            {-0.26f, 0.62f, tune.perch_elevation, NavNodeKind::HighPerch, 0, 3.5f, 1.5f}, // 6: Alpha Perch

            {-0.08f, 0.24f, -6.0f, NavNodeKind::FlankLeft, -1, 4.5f, 1.8f}, // 7: South Connector
            {0.00f, 0.85f, -6.0f, NavNodeKind::Objective, 0, 6.0f, 2.5f},   // 8: Center Splat Zone
            {0.00f, 1.28f, -5.0f, NavNodeKind::FlankRight, 1, 5.0f, 2.1f},  // 9: North Cargo Deck
            {-0.18f, 0.72f, -6.0f, NavNodeKind::MidControl, 0, 5.0f, 2.0f}, // 10: Alpha Zone Entry
            {0.18f, 0.72f, -6.0f, NavNodeKind::MidControl, 0, 5.0f, 2.0f},  // 11: Bravo Zone Entry

            {0.26f, 0.62f, tune.perch_elevation, NavNodeKind::HighPerch, 0, 3.5f, 1.5f}, // 12: Bravo Perch
            {0.34f, 0.36f, -6.0f, NavNodeKind::FlankLeft, -1, 4.5f, 1.6f},               // 13: Bravo West Flank
            {0.36f, 0.88f, -6.0f, NavNodeKind::FlankRight, 1, 4.5f, 1.7f},               // 14: Bravo North Yard
            {0.74f, 0.26f, -3.0f, NavNodeKind::EnemyTurf, 0, 5.5f, 1.4f},                // 15: Bravo Spawn Exit
            {0.54f, 0.18f, -4.0f, NavNodeKind::EnemyTurf, -1, 5.5f, 1.2f},               // 16: Bravo South Deck
            {0.56f, 0.56f, -5.0f, NavNodeKind::EnemyTurf, 1, 5.5f, 1.3f},                // 17: Bravo North Approach
            {0.96f, 0.00f, 0.0f, NavNodeKind::BravoSpawn, 0, 5.0f, 0.1f},                // 18: Bravo Spawn
        };
    } else if (stage_id_ == 5) {
        // Camp Triggerfish splits the center with a deep floodwater channel along v=0;
        // keep mid entries & flanks safely on the outer causeways (v=+/-0.72) until gates cross at center.
        norm_nodes_ = {
            {-0.96f, 0.00f, 0.0f, NavNodeKind::AlphaSpawn, 0, 5.0f, 0.1f},
            {-0.62f, -0.58f, -0.8f, NavNodeKind::HomeTurf, -1, 5.0f, 1.3f},
            {-0.62f, 0.58f, -0.8f, NavNodeKind::HomeTurf, 1, 5.0f, 1.3f},
            {-0.68f, 0.00f, -0.4f, NavNodeKind::HomeTurf, 0, 5.0f, 1.4f},
            {-0.36f, -0.78f, -1.0f, NavNodeKind::FlankLeft, -1, 4.5f, 1.7f},
            {-0.36f, 0.78f, -1.0f, NavNodeKind::FlankRight, 1, 4.5f, 1.7f},
            {-0.32f, -0.35f, tune.perch_elevation, NavNodeKind::HighPerch, 0, 3.5f, 1.5f},

            {-0.06f, -0.82f, 0.5f, NavNodeKind::FlankLeft, -1, 4.5f, 2.0f},
            {0.00f, 0.00f, 0.8f, NavNodeKind::Objective, 0, 5.0f, 2.3f},
            {0.06f, 0.82f, 0.5f, NavNodeKind::FlankRight, 1, 4.5f, 2.0f},
            {-0.18f, -0.68f, 0.5f, NavNodeKind::MidControl, -1, 4.5f, 1.9f},
            {0.18f, 0.68f, 0.5f, NavNodeKind::MidControl, 1, 4.5f, 1.9f},

            {0.32f, 0.35f, tune.perch_elevation, NavNodeKind::HighPerch, 0, 3.5f, 1.5f},
            {0.36f, -0.78f, -1.0f, NavNodeKind::FlankLeft, -1, 4.5f, 1.7f},
            {0.36f, 0.78f, -1.0f, NavNodeKind::FlankRight, 1, 4.5f, 1.7f},
            {0.68f, 0.00f, -0.4f, NavNodeKind::EnemyTurf, 0, 5.0f, 1.4f},
            {0.62f, -0.58f, -0.8f, NavNodeKind::EnemyTurf, -1, 5.0f, 1.3f},
            {0.62f, 0.58f, -0.8f, NavNodeKind::EnemyTurf, 1, 5.0f, 1.3f},
            {0.96f, 0.00f, 0.0f, NavNodeKind::BravoSpawn, 0, 5.0f, 0.1f},
        };
    } else if (stage_id_ == 8) {
        // Moray Towers descends steeply through switchback ramps down to a -14u center pit;
        // step elevations gradually (-3 -> -7 -> -10 -> -14) along alternating flanks.
        norm_nodes_ = {
            {-0.96f, 0.00f, 0.0f, NavNodeKind::AlphaSpawn, 0, 5.0f, 0.1f},
            {-0.64f, -0.52f, -3.0f, NavNodeKind::HomeTurf, -1, 5.0f, 1.2f},
            {-0.64f, 0.52f, -3.0f, NavNodeKind::HomeTurf, 1, 5.0f, 1.2f},
            {-0.68f, 0.00f, -2.5f, NavNodeKind::HomeTurf, 0, 5.0f, 1.4f},
            {-0.40f, -0.72f, -7.5f, NavNodeKind::FlankLeft, -1, 4.5f, 1.6f},
            {-0.40f, 0.72f, -7.5f, NavNodeKind::FlankRight, 1, 4.5f, 1.6f},
            {-0.32f, -0.22f, -4.0f, NavNodeKind::HighPerch, 0, 3.5f, 1.5f},

            {-0.12f, -0.76f, -11.5f, NavNodeKind::FlankLeft, -1, 4.5f, 1.9f},
            {0.00f, 0.00f, -14.0f, NavNodeKind::Objective, 0, 6.0f, 2.5f},
            {0.12f, 0.76f, -11.5f, NavNodeKind::FlankRight, 1, 4.5f, 1.9f},
            {-0.18f, 0.00f, -11.0f, NavNodeKind::MidControl, 0, 5.0f, 2.0f},
            {0.18f, 0.00f, -11.0f, NavNodeKind::MidControl, 0, 5.0f, 2.0f},

            {0.32f, 0.22f, -4.0f, NavNodeKind::HighPerch, 0, 3.5f, 1.5f},
            {0.40f, -0.72f, -7.5f, NavNodeKind::FlankLeft, -1, 4.5f, 1.6f},
            {0.40f, 0.72f, -7.5f, NavNodeKind::FlankRight, 1, 4.5f, 1.6f},
            {0.68f, 0.00f, -2.5f, NavNodeKind::EnemyTurf, 0, 5.0f, 1.4f},
            {0.64f, -0.52f, -3.0f, NavNodeKind::EnemyTurf, -1, 5.0f, 1.2f},
            {0.64f, 0.52f, -3.0f, NavNodeKind::EnemyTurf, 1, 5.0f, 1.2f},
            {0.96f, 0.00f, 0.0f, NavNodeKind::BravoSpawn, 0, 5.0f, 0.1f},
        };
    } else if (stage_id_ == 9) {
        // Bluefin Depot has an open sea divider in the middle; bias flanks/entries around the two lower basins.
        norm_nodes_ = {
            {-0.96f, 0.00f, 0.0f, NavNodeKind::AlphaSpawn, 0, 5.0f, 0.1f},
            {-0.62f, -0.56f, -1.5f, NavNodeKind::HomeTurf, -1, 5.0f, 1.3f},
            {-0.62f, 0.56f, -1.5f, NavNodeKind::HomeTurf, 1, 5.0f, 1.3f},
            {-0.68f, 0.00f, -1.0f, NavNodeKind::HomeTurf, 0, 5.0f, 1.4f},
            {-0.36f, -0.76f, -2.0f, NavNodeKind::FlankLeft, -1, 4.5f, 1.7f},
            {-0.36f, 0.76f, -2.0f, NavNodeKind::FlankRight, 1, 4.5f, 1.7f},
            {-0.34f, -0.20f, tune.perch_elevation, NavNodeKind::HighPerch, 0, 3.5f, 1.5f},

            {0.00f, -0.72f, -2.0f, NavNodeKind::FlankLeft, -1, 4.8f, 2.1f},
            {0.00f, 0.66f, -2.0f, NavNodeKind::Objective, 1, 5.2f, 2.3f},
            {0.08f, 0.76f, -2.0f, NavNodeKind::FlankRight, 1, 4.8f, 2.0f},
            {-0.18f, -0.60f, -2.0f, NavNodeKind::MidControl, -1, 4.5f, 1.9f},
            {0.18f, 0.60f, -2.0f, NavNodeKind::MidControl, 1, 4.5f, 1.9f},

            {0.34f, 0.20f, tune.perch_elevation, NavNodeKind::HighPerch, 0, 3.5f, 1.5f},
            {0.36f, -0.76f, -2.0f, NavNodeKind::FlankLeft, -1, 4.5f, 1.7f},
            {0.36f, 0.76f, -2.0f, NavNodeKind::FlankRight, 1, 4.5f, 1.7f},
            {0.68f, 0.00f, -1.0f, NavNodeKind::EnemyTurf, 0, 5.0f, 1.4f},
            {0.62f, -0.56f, -1.5f, NavNodeKind::EnemyTurf, -1, 5.0f, 1.3f},
            {0.62f, 0.56f, -1.5f, NavNodeKind::EnemyTurf, 1, 5.0f, 1.3f},
            {0.96f, 0.00f, 0.0f, NavNodeKind::BravoSpawn, 0, 5.0f, 0.1f},
        };
    } else {
        // 19-node strategic tactical graph spanning Spawn -> Spawn Exit -> Home Turf -> Flanks/Mid -> Enemy Side.
        // Narrow corridor maps (Walleye, Arowana, Port Mackerel, Hammerhead) pull flank spread inward safely.
        const float flank_v = (stage_id_ == 1) ? 0.48f : (tune.narrow_corridor_map ? 0.62f : 0.78f);
        const float mid_flank_v = (stage_id_ == 1) ? 0.56f : (tune.narrow_corridor_map ? 0.68f : 0.85f);
        const float edge_drop_safe = (stage_id_ == 15) ? 0.74f : 1.0f; // Mahi-Mahi outer water inset
        norm_nodes_ = {
            {-0.96f, 0.00f, 0.0f, NavNodeKind::AlphaSpawn, 0, 5.0f, 0.1f},                        // 0: Alpha Spawn
            {-0.60f, -0.46f * edge_drop_safe, -0.4f, NavNodeKind::HomeTurf, -1, 5.5f, 1.2f},      // 1: Alpha Left
            {-0.60f, 0.46f * edge_drop_safe, -0.4f, NavNodeKind::HomeTurf, 1, 5.5f, 1.2f},        // 2: Alpha Right
            {-0.66f, 0.00f, ramp_dy * 0.4f, NavNodeKind::HomeTurf, 0, 5.5f, 1.4f},                // 3: Alpha Exit
            {-0.38f, -flank_v * edge_drop_safe, ramp_dy, NavNodeKind::FlankLeft, -1, 4.5f, 1.6f}, // 4: Alpha L Flank
            {-0.38f, flank_v * edge_drop_safe, ramp_dy, NavNodeKind::FlankRight, 1, 4.5f, 1.6f},  // 5: Alpha R Flank
            {-0.30f, -0.24f, tune.perch_elevation, NavNodeKind::HighPerch, 0, 3.5f, 1.5f},        // 6: Alpha Perch

            {-side_u, (-mid_flank_v + asym_v) * edge_drop_safe, tune.mid_elevation, NavNodeKind::FlankLeft, -1, 4.5f,
             1.9f},                                                                    // 7
            {0.00f, 0.00f, tune.mid_elevation, NavNodeKind::Objective, 0, 6.0f, 2.5f}, // 8: Center Objective
            {side_u, (mid_flank_v + asym_v) * edge_drop_safe, tune.mid_elevation, NavNodeKind::FlankRight, 1, 4.5f,
             1.9f},                                                                      // 9
            {-0.15f, 0.00f, tune.mid_elevation, NavNodeKind::MidControl, 0, 5.0f, 2.0f}, // 10: Alpha Mid
            {0.15f, 0.00f, tune.mid_elevation, NavNodeKind::MidControl, 0, 5.0f, 2.0f},  // 11: Bravo Mid

            {0.30f, 0.24f, tune.perch_elevation, NavNodeKind::HighPerch, 0, 3.5f, 1.5f},         // 12: Bravo Perch
            {0.38f, -flank_v * edge_drop_safe, ramp_dy, NavNodeKind::FlankLeft, -1, 4.5f, 1.6f}, // 13: Bravo L Flank
            {0.38f, flank_v * edge_drop_safe, ramp_dy, NavNodeKind::FlankRight, 1, 4.5f, 1.6f},  // 14: Bravo R Flank
            {0.66f, 0.00f, ramp_dy * 0.4f, NavNodeKind::EnemyTurf, 0, 5.5f, 1.4f},               // 15: Bravo Exit
            {0.60f, -0.46f * edge_drop_safe, -0.4f, NavNodeKind::EnemyTurf, -1, 5.5f, 1.2f},     // 16: Bravo Left
            {0.60f, 0.46f * edge_drop_safe, -0.4f, NavNodeKind::EnemyTurf, 1, 5.5f, 1.2f},       // 17: Bravo Right
            {0.96f, 0.00f, 0.0f, NavNodeKind::BravoSpawn, 0, 5.0f, 0.1f},                        // 18: Bravo Spawn
        };

        // 8 additional outer-wing / home-corner / enemy-pocket nodes (IDs 19..26) for full-map coverage
        const float wing_v = (stage_id_ == 15) ? 0.68f : (tune.narrow_corridor_map ? 0.78f : 0.86f);
        const float mid_dy = (stage_id_ == 8) ? -11.0f : tune.mid_elevation;
        norm_nodes_.push_back({-0.62f, -wing_v * 0.95f, -0.4f, NavNodeKind::HomeTurf, -1, 4.5f, 1.35f}); // 19
        norm_nodes_.push_back({-0.62f, wing_v * 0.95f, -0.4f, NavNodeKind::HomeTurf, 1, 4.5f, 1.35f});   // 20
        norm_nodes_.push_back({-0.18f, -wing_v, mid_dy, NavNodeKind::FlankLeft, -1, 4.5f, 1.85f});       // 21
        norm_nodes_.push_back({-0.18f, wing_v, mid_dy, NavNodeKind::FlankRight, 1, 4.5f, 1.85f});        // 22
        norm_nodes_.push_back({0.18f, -wing_v, mid_dy, NavNodeKind::FlankLeft, -1, 4.5f, 1.85f});        // 23
        norm_nodes_.push_back({0.18f, wing_v, mid_dy, NavNodeKind::FlankRight, 1, 4.5f, 1.85f});         // 24
        norm_nodes_.push_back({0.62f, -wing_v * 0.95f, -0.4f, NavNodeKind::EnemyTurf, -1, 4.5f, 1.35f}); // 25
        norm_nodes_.push_back({0.62f, wing_v * 0.95f, -0.4f, NavNodeKind::EnemyTurf, 1, 4.5f, 1.35f});   // 26
    }

    // Route spawn pads strictly straight ahead through Nodes 3 / 15 before branching left/right past spawn railings.
    // Camp Triggerfish (stage 5) omits diagonal floodwater shortcuts so A* stays on the outer causeways.
    const bool climb_heavy = (stage_id_ == 8 || stage_id_ == 11);
    if (stage_id_ == 5) {
        norm_edges_ = {
            {0, 3, false, false, false},   {1, 3, false, false, false},   {2, 3, false, false, false},
            {1, 4, true, false, true},     {2, 5, true, false, true},     {3, 4, true, false, false},
            {3, 5, true, false, false},    {3, 6, true, true, false},     {4, 10, true, false, true},
            {5, 9, true, false, true},     {6, 10, false, false, false},  {4, 7, true, false, true},
            {10, 7, false, false, false},  {7, 8, true, false, true},     {9, 8, true, false, true},
            {10, 8, true, false, false},   {8, 11, true, false, false},   {7, 13, true, false, true},
            {9, 14, true, false, true},    {11, 9, false, false, false},  {11, 14, true, false, true},
            {12, 11, false, false, false}, {12, 15, true, true, false},   {13, 15, true, false, false},
            {14, 15, true, false, false},  {13, 16, true, false, true},   {14, 17, true, false, true},
            {15, 16, false, false, false}, {15, 17, false, false, false}, {15, 18, false, false, false},
        };
    } else {
        norm_edges_ = {
            {0, 3, false, false, false},     {1, 3, false, false, false},     {2, 3, false, false, false},
            {1, 4, true, false, true},       {2, 5, true, false, true},       {3, 4, true, false, false},
            {3, 5, true, false, false},      {3, 6, true, true, false},       {3, 10, true, climb_heavy, false},
            {4, 7, true, climb_heavy, true}, {5, 9, true, climb_heavy, true}, {6, 10, false, false, false},
            {4, 10, false, false, false},    {5, 10, false, false, false},    {7, 8, true, false, true},
            {9, 8, true, false, true},       {10, 8, true, false, false},     {8, 11, true, false, false},
            {7, 13, true, true, true},       {9, 14, true, true, true},       {11, 12, false, false, false},
            {11, 13, false, false, false},   {11, 14, false, false, false},   {11, 15, true, climb_heavy, false},
            {12, 15, true, true, false},     {13, 15, true, false, false},    {14, 15, true, false, false},
            {13, 16, true, false, true},     {14, 17, true, false, true},     {15, 16, false, false, false},
            {15, 17, false, false, false},   {15, 18, false, false, false},   {7, 10, false, false, false},
            {9, 10, false, false, false},    {7, 11, false, false, false},    {9, 11, false, false, false},
        };
    }

    if (norm_nodes_.size() >= 27u) {
        const std::array<NormEdgeTemplate, 20> wing_edges = {{
            {1, 19, true, false, true},   {3, 19, true, false, false}, {4, 19, true, false, true},
            {2, 20, true, false, true},   {3, 20, true, false, false}, {5, 20, true, false, true},
            {4, 21, true, false, true},   {7, 21, true, false, true},  {5, 22, true, false, true},
            {9, 22, true, false, true},   {7, 23, true, false, true},  {13, 23, true, false, true},
            {9, 24, true, false, true},   {14, 24, true, false, true}, {13, 25, true, false, true},
            {15, 25, true, false, false}, {16, 25, true, false, true}, {14, 26, true, false, true},
            {15, 26, true, false, false}, {17, 26, true, false, true},
        }};
        for (const auto& we : wing_edges) {
            norm_edges_.push_back(we);
        }
    }

    rebuild_world_positions();
}

void StageNavigator::attach_collision_mesh(const StageCollisionMesh* kcl) {
    kcl_ = kcl;
    if (kcl_ && kcl_->is_loaded()) {
        snap_nodes_and_edges_to_kcl();
    }
}

void StageNavigator::calibrate_from_spawns(const Vec3& alpha_spawn, const Vec3& bravo_spawn) {
    const Vec3 diff = bravo_spawn - alpha_spawn;
    const float span = diff.length_xz();
    if (span < 10.0f) {
        return; // Invalid spawn positions; retain default frame
    }

    obstacle_grid_.fill(0);

    center_ = (alpha_spawn + bravo_spawn) * 0.5f;
    forward_dir_ = diff.normalized_xz({0.0f, 0.0f, -1.0f});
    right_dir_ = {-forward_dir_.z, 0.0f, forward_dir_.x};
    half_len_ = std::clamp(span * 0.52f, 35.0f, 2200.0f);
    const auto& info = kOfficialStages[static_cast<size_t>(stage_id_)];
    world_scale_ = std::clamp(half_len_ / std::max(1.0f, info.half_len), 1.0f, 16.0f);
    half_width_ = std::clamp(info.half_width * world_scale_ * kStageTuning[static_cast<size_t>(stage_id_)].flank_spread,
                             24.0f, half_len_ * 0.90f);
    base_y_ = (alpha_spawn.y + bravo_spawn.y) * 0.5f;
    calibrated_ = true;
    rebuild_world_positions();
}

void StageNavigator::rebuild_world_positions() {
    nodes_.clear();
    edges_.clear();
    adj_.assign(norm_nodes_.size(), {});

    for (size_t i = 0; i < norm_nodes_.size(); ++i) {
        const auto& nt = norm_nodes_[i];
        NavNode nn{};
        nn.id = static_cast<int>(i);
        nn.pos = center_ + forward_dir_ * (nt.u * half_len_) + right_dir_ * (nt.v * half_width_);
        nn.pos.y = base_y_ + nt.dy * std::min(world_scale_, 8.0f);
        nn.kind = nt.kind;
        nn.radius = nt.radius * world_scale_;
        nn.lane = nt.lane;
        nn.elevation = nt.dy * std::min(world_scale_, 8.0f);
        nn.tactical_value = nt.value;
        nodes_.push_back(nn);
    }

    for (size_t i = 0; i < norm_edges_.size(); ++i) {
        const auto& et = norm_edges_[i];
        NavEdge e{};
        e.a = et.a;
        e.b = et.b;
        e.cost = nodes_[static_cast<size_t>(e.a)].pos.dist(nodes_[static_cast<size_t>(e.b)].pos);
        e.kcl_cost_mult = 1.0f;
        e.requires_paint = et.requires_paint;
        e.is_climb = et.is_climb;
        e.is_flank = et.is_flank;
        e.crosses_hazard = false;
        const int edge_idx = static_cast<int>(edges_.size());
        edges_.push_back(e);
        adj_[static_cast<size_t>(e.a)].push_back(edge_idx);
        adj_[static_cast<size_t>(e.b)].push_back(edge_idx);
    }

    if (kcl_ && kcl_->is_loaded()) {
        snap_nodes_and_edges_to_kcl();
    }
}

bool StageNavigator::world_to_kcl_nav_cell(const Vec3& pos, int& gx, int& gz) const {
    if (!kcl_nav_ready_ || kcl_nav_cell_w_ <= 1e-4f || kcl_nav_cell_h_ <= 1e-4f) return false;
    gx = static_cast<int>(std::floor((pos.x - kcl_nav_min_x_) / kcl_nav_cell_w_));
    gz = static_cast<int>(std::floor((pos.z - kcl_nav_min_z_) / kcl_nav_cell_h_));
    if (gx < 0 || gx >= kKclNavDim || gz < 0 || gz >= kKclNavDim) return false;
    return true;
}

Vec3 StageNavigator::kcl_nav_cell_center(int gx, int gz) const {
    const size_t idx = static_cast<size_t>(gz * kKclNavDim + gx);
    return {
        kcl_nav_min_x_ + (static_cast<float>(gx) + 0.5f) * kcl_nav_cell_w_,
        kcl_nav_[idx].y,
        kcl_nav_min_z_ + (static_cast<float>(gz) + 0.5f) * kcl_nav_cell_h_,
    };
}

int StageNavigator::find_nearest_kcl_cell(const Vec3& pos, int max_radius) const {
    if (!kcl_nav_ready_) return -1;
    const int base_x =
        std::clamp(static_cast<int>(std::floor((pos.x - kcl_nav_min_x_) / kcl_nav_cell_w_)), 0, kKclNavDim - 1);
    const int base_z =
        std::clamp(static_cast<int>(std::floor((pos.z - kcl_nav_min_z_) / kcl_nav_cell_h_)), 0, kKclNavDim - 1);

    int best_idx = -1;
    float best_score = std::numeric_limits<float>::max();
    const int min_x = std::max(0, base_x - max_radius);
    const int max_x = std::min(kKclNavDim - 1, base_x + max_radius);
    const int min_z = std::max(0, base_z - max_radius);
    const int max_z = std::min(kKclNavDim - 1, base_z + max_radius);
    for (int gz = min_z; gz <= max_z; ++gz) {
        for (int gx = min_x; gx <= max_x; ++gx) {
            const int idx = gz * kKclNavDim + gx;
            const auto& cell = kcl_nav_[static_cast<size_t>(idx)];
            if (!cell.walkable || !cell.reachable) continue;
            const Vec3 cp = kcl_nav_cell_center(gx, gz);
            const float dx = cp.x - pos.x;
            const float dz = cp.z - pos.z;
            const float dy = cp.y - pos.y;
            const float score = dx * dx + dz * dz + dy * dy * 2.5f;
            if (score < best_score) {
                best_score = score;
                best_idx = idx;
            }
        }
    }
    if (best_idx >= 0) return best_idx;

    // Fallback global scan in case the query is outside local max_radius
    for (int gz = 0; gz < kKclNavDim; ++gz) {
        for (int gx = 0; gx < kKclNavDim; ++gx) {
            const int idx = gz * kKclNavDim + gx;
            const auto& cell = kcl_nav_[static_cast<size_t>(idx)];
            if (!cell.walkable || !cell.reachable) continue;
            const Vec3 cp = kcl_nav_cell_center(gx, gz);
            const float dx = cp.x - pos.x;
            const float dz = cp.z - pos.z;
            const float score = dx * dx + dz * dz;
            if (score < best_score) {
                best_score = score;
                best_idx = idx;
            }
        }
    }
    return best_idx;
}

void StageNavigator::build_kcl_navgrid() {
    kcl_nav_.fill(KclNavCell{});
    kcl_nav_ready_ = false;
    kcl_nav_walkable_count_ = 0;
    if (!kcl_ || !kcl_->is_loaded()) return;

    const Vec3 kbmin = kcl_->bounds_min();
    const Vec3 kbmax = kcl_->bounds_max();
    float min_x = kbmin.x;
    float max_x = kbmax.x;
    float min_z = kbmin.z;
    float max_z = kbmax.z;
    if (calibrated_) {
        const float span = std::max(half_len_, half_width_) * ((stage_id_ == 2) ? 1.55f : 1.25f);
        min_x = std::max(min_x, center_.x - span);
        max_x = std::min(max_x, center_.x + span);
        min_z = std::max(min_z, center_.z - span);
        max_z = std::min(max_z, center_.z + span);
    }
    if ((max_x - min_x) < 20.0f) {
        const float mx = 0.5f * (min_x + max_x);
        min_x = mx - 10.0f;
        max_x = mx + 10.0f;
    }
    if ((max_z - min_z) < 20.0f) {
        const float mz = 0.5f * (min_z + max_z);
        min_z = mz - 10.0f;
        max_z = mz + 10.0f;
    }

    kcl_nav_min_x_ = min_x;
    kcl_nav_min_z_ = min_z;
    kcl_nav_cell_w_ = (max_x - min_x) / static_cast<float>(kKclNavDim);
    kcl_nav_cell_h_ = (max_z - min_z) / static_cast<float>(kKclNavDim);

    const float ws = std::max(1.0f, world_scale_);
    const float probe_top = std::max(base_y_ + 180.0f, kbmax.y + 20.0f);
    const float probe_drop = std::max(380.0f, (kbmax.y - kbmin.y) + 60.0f);
    const float min_safe_y =
        (ws > 2.0f) ? (abnormal_y_ * std::min(ws, 3.0f) + 4.0f) : (abnormal_y_ + 4.0f);

    // Pass 1: Sample KCL floor elevation & walkability for all 48x48 cells
    for (int gz = 0; gz < kKclNavDim; ++gz) {
        const float wz = kcl_nav_min_z_ + (static_cast<float>(gz) + 0.5f) * kcl_nav_cell_h_;
        for (int gx = 0; gx < kKclNavDim; ++gx) {
            const float wx = kcl_nav_min_x_ + (static_cast<float>(gx) + 0.5f) * kcl_nav_cell_w_;
            const KclFloorProbe fp = kcl_->probe_floor(wx, probe_top, wz, 20.0f, probe_drop);
            if (!fp.has_walkable_floor || fp.is_water_or_void) continue;
            if (fp.floor_y < min_safe_y) continue;
            if (is_stage_water_keepout({wx, fp.floor_y, wz})) continue;
            auto& c = kcl_nav_[static_cast<size_t>(gz * kKclNavDim + gx)];
            c.walkable = true;
            c.is_grate = fp.is_grate;
            c.reachable = true;
            c.y = fp.floor_y;
        }
    }

    // Pass 2: Connect directed 8-neighbor edges blocked by walls, high ledges, or abyssal drops
    constexpr int kDx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    constexpr int kDz[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
    const float max_step_up = (ws > 2.5f) ? 26.0f : 3.2f;
    const float max_drop_down = (ws > 2.5f) ? 140.0f : 16.0f;
    const float chest_h = (ws > 2.5f) ? 13.0f : 1.4f;
    const float shin_h = (ws > 2.5f) ? 6.5f : 0.7f;
    const float flat_thresh = (ws > 2.5f) ? 10.0f : 1.2f;

    for (int gz = 0; gz < kKclNavDim; ++gz) {
        for (int gx = 0; gx < kKclNavDim; ++gx) {
            auto& cell_a = kcl_nav_[static_cast<size_t>(gz * kKclNavDim + gx)];
            if (!cell_a.walkable) continue;
            const float ax = kcl_nav_min_x_ + (static_cast<float>(gx) + 0.5f) * kcl_nav_cell_w_;
            const float az = kcl_nav_min_z_ + (static_cast<float>(gz) + 0.5f) * kcl_nav_cell_h_;

            for (int d = 0; d < 8; ++d) {
                const int nx = gx + kDx[d];
                const int nz = gz + kDz[d];
                if (nx < 0 || nx >= kKclNavDim || nz < 0 || nz >= kKclNavDim) continue;
                const auto& cell_b = kcl_nav_[static_cast<size_t>(nz * kKclNavDim + nx)];
                if (!cell_b.walkable) continue;

                const float dy = cell_b.y - cell_a.y;
                if (dy > max_step_up || dy < -max_drop_down) continue;

                // Prevent diagonal corner-cutting across wall corners or missing cardinal steps
                if (kDx[d] != 0 && kDz[d] != 0) {
                    const auto& c_x = kcl_nav_[static_cast<size_t>(gz * kKclNavDim + nx)];
                    const auto& c_z = kcl_nav_[static_cast<size_t>(nz * kKclNavDim + gx)];
                    if (!c_x.walkable || !c_z.walkable) continue;
                    if ((c_x.y - cell_a.y) > max_step_up || (c_z.y - cell_a.y) > max_step_up) continue;
                }

                const float bx = kcl_nav_min_x_ + (static_cast<float>(nx) + 0.5f) * kcl_nav_cell_w_;
                const float bz = kcl_nav_min_z_ + (static_cast<float>(nz) + 0.5f) * kcl_nav_cell_h_;
                const float ray_y_hi = std::max(cell_a.y, cell_b.y) + chest_h;
                if (kcl_->raycast_solid({ax, ray_y_hi, az}, {bx, ray_y_hi, bz}, nullptr, true)) {
                    continue;
                }
                if (std::abs(dy) < flat_thresh) {
                    const float ray_y_lo = std::max(cell_a.y, cell_b.y) + shin_h;
                    if (kcl_->raycast_solid({ax, ray_y_lo, az}, {bx, ray_y_lo, bz}, nullptr, true)) {
                        continue;
                    }
                }
                cell_a.adj_mask |= static_cast<uint8_t>(1u << d);
            }
        }
    }

    // Pass 3: Spawn-seeded BFS to prune disconnected decorative roofs / out-of-bounds geometry
    kcl_nav_ready_ = true;
    if (calibrated_ && nodes_.size() > 18u) {
        std::array<bool, kKclNavDim * kKclNavDim> visited{};
        std::queue<int> bfs;
        auto seed_spawn = [&](const Vec3& sp) {
            int sx = 0, sz = 0;
            if (!world_to_kcl_nav_cell(sp, sx, sz)) return;
            const int s_idx = find_nearest_kcl_cell(sp, 6);
            if (s_idx >= 0 && !visited[static_cast<size_t>(s_idx)]) {
                visited[static_cast<size_t>(s_idx)] = true;
                bfs.push(s_idx);
            }
        };
        seed_spawn(nodes_[0].pos);
        seed_spawn(nodes_[18].pos);

        int reached = 0;
        while (!bfs.empty()) {
            const int cur = bfs.front();
            bfs.pop();
            ++reached;
            const int cx = cur % kKclNavDim;
            const int cz = cur / kKclNavDim;
            const uint8_t mask = kcl_nav_[static_cast<size_t>(cur)].adj_mask;
            for (int d = 0; d < 8; ++d) {
                if ((mask & static_cast<uint8_t>(1u << d)) == 0u) continue;
                const int nx = cx + kDx[d];
                const int nz = cz + kDz[d];
                const int nidx = nz * kKclNavDim + nx;
                if (!visited[static_cast<size_t>(nidx)]) {
                    visited[static_cast<size_t>(nidx)] = true;
                    bfs.push(nidx);
                }
            }
        }
        if (reached >= 24) {
            for (size_t i = 0; i < kcl_nav_.size(); ++i) {
                kcl_nav_[i].reachable = kcl_nav_[i].walkable && visited[i];
            }
        }
    }

    int count = 0;
    for (const auto& c : kcl_nav_) {
        if (c.walkable && c.reachable) ++count;
    }
    kcl_nav_walkable_count_ = count;
    kcl_nav_ready_ = (count >= 16);
}

bool StageNavigator::is_kcl_segment_clear(const Vec3& a, const Vec3& b) const {
    if (!kcl_ || !kcl_->is_loaded()) return true;
    const float ws = std::max(1.0f, world_scale_);
    const float max_step_up = (ws > 2.5f) ? 26.0f : 3.2f;
    const float max_drop_down = (ws > 2.5f) ? 140.0f : 16.0f;
    if ((b.y - a.y) > max_step_up || (b.y - a.y) < -max_drop_down) return false;

    const float chest_h = (ws > 2.5f) ? 13.0f : 1.4f;
    const float shin_h = (ws > 2.5f) ? 6.5f : 0.7f;
    const float hi_y = std::max(a.y, b.y) + chest_h;
    if (kcl_->raycast_solid({a.x, hi_y, a.z}, {b.x, hi_y, b.z}, nullptr, true)) {
        return false;
    }
    if (std::abs(b.y - a.y) < (ws > 2.5f ? 10.0f : 1.2f)) {
        const float lo_y = std::max(a.y, b.y) + shin_h;
        if (kcl_->raycast_solid({a.x, lo_y, a.z}, {b.x, lo_y, b.z}, nullptr, true)) {
            return false;
        }
    }

    const float dist = a.dist_xz(b);
    const int steps = std::clamp(static_cast<int>(std::ceil(dist / std::max(6.0f, kcl_nav_cell_w_ * 0.75f))), 2, 8);
    float prev_y = a.y;
    for (int i = 1; i < steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const Vec3 m = lerp(a, b, t);
        const KclFloorProbe fp = kcl_->probe_floor(m.x, prev_y + max_step_up, m.z, 6.0f, max_drop_down);
        if (!fp.has_walkable_floor || fp.is_water_or_void) return false;
        if ((fp.floor_y - prev_y) > max_step_up || (prev_y - fp.floor_y) > max_drop_down) return false;
        prev_y = fp.floor_y;
    }
    return true;
}

std::vector<Vec3> StageNavigator::find_kcl_path(const Vec3& start_pos, const Vec3& goal_pos, const Vec3* avoid_pos,
                                                float avoid_radius) const {
    if (!has_kcl_navgrid()) return {goal_pos};

    const int start_idx = find_nearest_kcl_cell(start_pos, 6);
    const int goal_idx = find_nearest_kcl_cell(goal_pos, 8);
    if (start_idx < 0 || goal_idx < 0) return {goal_pos};
    if (start_idx == goal_idx) {
        return {kcl_nav_cell_center(goal_idx % kKclNavDim, goal_idx / kKclNavDim), goal_pos};
    }

    constexpr int kDx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    constexpr int kDz[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
    constexpr int kTotal = kKclNavDim * kKclNavDim;

    std::array<float, kTotal> g_score;
    std::array<int, kTotal> came_from;
    std::array<bool, kTotal> closed{};
    g_score.fill(std::numeric_limits<float>::max());
    came_from.fill(-1);

    struct QItem {
        float f;
        int idx;
        bool operator>(const QItem& o) const { return f > o.f; }
    };
    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> open;

    const Vec3 goal_center = kcl_nav_cell_center(goal_idx % kKclNavDim, goal_idx / kKclNavDim);
    const float cell_diag = std::hypot(kcl_nav_cell_w_, kcl_nav_cell_h_);

    g_score[static_cast<size_t>(start_idx)] = 0.0f;
    const Vec3 start_center = kcl_nav_cell_center(start_idx % kKclNavDim, start_idx / kKclNavDim);
    open.push({start_center.dist_xz(goal_center), start_idx});

    int closest_idx = start_idx;
    float closest_d = start_center.dist_xz(goal_center);
    bool found_goal = false;

    while (!open.empty()) {
        const int cur = open.top().idx;
        open.pop();
        if (cur == goal_idx) {
            found_goal = true;
            break;
        }
        if (closed[static_cast<size_t>(cur)]) continue;
        closed[static_cast<size_t>(cur)] = true;

        const int cx = cur % kKclNavDim;
        const int cz = cur / kKclNavDim;
        const Vec3 cur_p = kcl_nav_cell_center(cx, cz);
        const float d_goal = cur_p.dist_xz(goal_center);
        if (d_goal < closest_d) {
            closest_d = d_goal;
            closest_idx = cur;
        }

        const uint8_t mask = kcl_nav_[static_cast<size_t>(cur)].adj_mask;
        for (int d = 0; d < 8; ++d) {
            if ((mask & static_cast<uint8_t>(1u << d)) == 0u) continue;
            const int nx = cx + kDx[d];
            const int nz = cz + kDz[d];
            const int nidx = nz * kKclNavDim + nx;
            if (closed[static_cast<size_t>(nidx)]) continue;

            const auto& nc = kcl_nav_[static_cast<size_t>(nidx)];
            const Vec3 next_p = kcl_nav_cell_center(nx, nz);
            const float base_len = (kDx[d] != 0 && kDz[d] != 0) ? cell_diag : ((kDx[d] != 0) ? kcl_nav_cell_w_ : kcl_nav_cell_h_);
            float step_cost = base_len * (nc.is_grate ? 1.30f : 1.0f);
            if (next_p.y > cur_p.y + 1.0f) step_cost *= 1.15f;
            step_cost += obstacle_penalty(next_p) * base_len * 2.5f;
            if (avoid_pos && avoid_radius > 1.0f && next_p.dist_xz(*avoid_pos) < avoid_radius) {
                step_cost += base_len * 4.5f;
            }

            const float tg = g_score[static_cast<size_t>(cur)] + step_cost;
            if (tg < g_score[static_cast<size_t>(nidx)]) {
                g_score[static_cast<size_t>(nidx)] = tg;
                came_from[static_cast<size_t>(nidx)] = cur;
                open.push({tg + next_p.dist_xz(goal_center), nidx});
            }
        }
    }

    const int end_cell = found_goal ? goal_idx : closest_idx;
    std::vector<Vec3> raw_pts;
    for (int c = end_cell; c != -1; c = came_from[static_cast<size_t>(c)]) {
        raw_pts.push_back(kcl_nav_cell_center(c % kKclNavDim, c / kKclNavDim));
        if (c == start_idx) break;
    }
    std::reverse(raw_pts.begin(), raw_pts.end());
    if (raw_pts.empty()) return {goal_pos};

    // String-pull greedy smoothing through KCL-clear line segments
    std::vector<Vec3> smooth;
    smooth.reserve(raw_pts.size() + 1u);
    smooth.push_back(raw_pts.front());
    size_t anchor = 0;
    while (anchor + 1u < raw_pts.size()) {
        size_t best = anchor + 1u;
        for (size_t cand = raw_pts.size() - 1u; cand > anchor + 1u; --cand) {
            if (is_kcl_segment_clear(raw_pts[anchor], raw_pts[cand])) {
                best = cand;
                break;
            }
        }
        smooth.push_back(raw_pts[best]);
        anchor = best;
    }

    if (found_goal && is_kcl_segment_clear(smooth.back(), goal_pos)) {
        if (smooth.back().dist_xz(goal_pos) > 1.0f) {
            smooth.push_back(goal_pos);
        } else {
            smooth.back() = goal_pos;
        }
    }
    return smooth;
}

void StageNavigator::snap_nodes_and_edges_to_kcl() {
    if (!kcl_ || !kcl_->is_loaded() || nodes_.empty()) return;

    build_kcl_navgrid();

    const float ws = std::max(1.0f, world_scale_);
    const float probe_ref = base_y_ + 160.0f;
    for (size_t i = 0; i < nodes_.size(); ++i) {
        auto& nn = nodes_[i];
        if (nn.kind == NavNodeKind::AlphaSpawn || nn.kind == NavNodeKind::BravoSpawn) continue;

        KclFloorProbe fp = kcl_->probe_floor(nn.pos.x, std::max(probe_ref, nn.pos.y + 80.0f), nn.pos.z, 120.0f, 320.0f);
        if (fp.has_walkable_floor && !fp.is_water_or_void) {
            nn.pos.y = fp.floor_y;
            nn.elevation = fp.floor_y - base_y_;
        } else {
            // If a template node fell slightly over water/void, nudge toward center or perpendicular lane onto solid ground
            const Vec3 to_mid = (center_ - nn.pos).normalized_xz();
            const Vec3 perp{-to_mid.z, 0.0f, to_mid.x};
            const Vec3 dirs[4] = {to_mid, perp, perp * -1.0f, forward_dir_};
            bool snapped = false;
            for (float step = 2.0f * ws; step <= 6.5f * ws && !snapped; step += 2.0f * ws) {
                for (const Vec3& d : dirs) {
                    const Vec3 cand = nn.pos + d * step;
                    const KclFloorProbe cfp =
                        kcl_->probe_floor(cand.x, std::max(probe_ref, nn.pos.y + 80.0f), cand.z, 120.0f, 320.0f);
                    if (cfp.has_walkable_floor && !cfp.is_water_or_void) {
                        nn.pos = {cand.x, cfp.floor_y, cand.z};
                        nn.elevation = cfp.floor_y - base_y_;
                        snapped = true;
                        break;
                    }
                }
            }
            if (!snapped && i >= 19u) {
                nn.tactical_value = -10.0f;
            }
        }

        if (kcl_nav_ready_ && nn.tactical_value >= 0.0f) {
            int gx = 0, gz = 0;
            const bool in_grid = world_to_kcl_nav_cell(nn.pos, gx, gz);
            const bool cell_ok = in_grid && kcl_nav_[static_cast<size_t>(gz * kKclNavDim + gx)].walkable &&
                                 kcl_nav_[static_cast<size_t>(gz * kKclNavDim + gx)].reachable;
            if (!cell_ok) {
                const int near_cell = find_nearest_kcl_cell(nn.pos, 8);
                if (near_cell >= 0) {
                    nn.pos = kcl_nav_cell_center(near_cell % kKclNavDim, near_cell / kKclNavDim);
                    nn.elevation = nn.pos.y - base_y_;
                }
            }
        }
    }

    const float chest_h = (ws > 2.5f) ? 13.0f : 1.4f;
    for (auto& e : edges_) {
        const Vec3& pa = nodes_[static_cast<size_t>(e.a)].pos;
        const Vec3& pb = nodes_[static_cast<size_t>(e.b)].pos;
        e.cost = pa.dist(pb);
        e.crosses_hazard = false;
        e.kcl_cost_mult = 1.0f;
        int bad_samples = 0;
        for (int k = 1; k <= 3; ++k) {
            const float t = static_cast<float>(k) * 0.25f;
            const Vec3 m = lerp(pa, pb, t);
            const KclFloorProbe fp = kcl_->probe_floor(m.x, std::max(pa.y, pb.y) + 30.0f, m.z, 35.0f, 140.0f);
            if (!fp.has_walkable_floor || fp.is_water_or_void) {
                ++bad_samples;
            }
        }
        if (bad_samples > 0) {
            e.crosses_hazard = true;
            e.kcl_cost_mult = 1.0f + static_cast<float>(bad_samples) * 1.4f;
        }
        const float ray_y = std::max(pa.y, pb.y) + chest_h;
        if (kcl_->raycast_solid({pa.x, ray_y, pa.z}, {pb.x, ray_y, pb.z}, nullptr, true)) {
            e.kcl_cost_mult += 4.5f;
        }
    }
}

int StageNavigator::find_nearest_node(const Vec3& pos) const {
    if (nodes_.empty()) return 0;
    int best = 0;
    float best_score = std::numeric_limits<float>::max();
    for (size_t i = 0; i < nodes_.size(); ++i) {
        const float dx = nodes_[i].pos.x - pos.x;
        const float dz = nodes_[i].pos.z - pos.z;
        const float dy = nodes_[i].pos.y - pos.y;
        const float score = dx * dx + dz * dz + dy * dy * 4.0f;
        if (score < best_score) {
            best_score = score;
            best = static_cast<int>(i);
        }
    }
    return best;
}

std::vector<int> StageNavigator::find_path_astar(int start_node, int goal_node, int /*team*/,
                                                 const std::vector<float>& node_crowd_penalty,
                                                 const std::vector<float>* danger_penalty) const {
    const int n = static_cast<int>(nodes_.size());
    if (n == 0) return {};
    start_node = std::clamp(start_node, 0, n - 1);
    goal_node = std::clamp(goal_node, 0, n - 1);
    if (start_node == goal_node) return {goal_node};

    std::vector<float> g_score(static_cast<size_t>(n), std::numeric_limits<float>::max());
    std::vector<int> came_from(static_cast<size_t>(n), -1);
    std::vector<bool> closed(static_cast<size_t>(n), false);

    struct QItem {
        float f;
        int node;
        bool operator>(const QItem& o) const { return f > o.f; }
    };
    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> open;

    g_score[static_cast<size_t>(start_node)] = 0.0f;
    open.push(
        {nodes_[static_cast<size_t>(start_node)].pos.dist(nodes_[static_cast<size_t>(goal_node)].pos), start_node});

    while (!open.empty()) {
        const int cur = open.top().node;
        open.pop();
        if (cur == goal_node) break;
        if (closed[static_cast<size_t>(cur)]) continue;
        closed[static_cast<size_t>(cur)] = true;

        for (int eidx : adj_[static_cast<size_t>(cur)]) {
            const auto& e = edges_[static_cast<size_t>(eidx)];
            const int nxt = (e.a == cur) ? e.b : e.a;
            if (closed[static_cast<size_t>(nxt)]) continue;

            const float ws = std::max(1.0f, world_scale_);
            float step_cost = e.cost * e.kcl_cost_mult;
            if (e.is_climb) step_cost *= 1.12f;
            if (nxt != goal_node && static_cast<size_t>(nxt) < node_crowd_penalty.size()) {
                step_cost += node_crowd_penalty[static_cast<size_t>(nxt)] * ws * 6.0f;
            }
            if (nxt != goal_node && danger_penalty && static_cast<size_t>(nxt) < danger_penalty->size()) {
                step_cost += (*danger_penalty)[static_cast<size_t>(nxt)];
            }

            const float tentative_g = g_score[static_cast<size_t>(cur)] + step_cost;
            if (tentative_g < g_score[static_cast<size_t>(nxt)]) {
                g_score[static_cast<size_t>(nxt)] = tentative_g;
                came_from[static_cast<size_t>(nxt)] = cur;
                const float h = nodes_[static_cast<size_t>(nxt)].pos.dist(nodes_[static_cast<size_t>(goal_node)].pos);
                open.push({tentative_g + h, nxt});
            }
        }
    }

    if (came_from[static_cast<size_t>(goal_node)] == -1) {
        return {start_node, goal_node};
    }

    std::vector<int> path;
    for (int cur = goal_node; cur != -1; cur = came_from[static_cast<size_t>(cur)]) {
        path.push_back(cur);
    }
    std::reverse(path.begin(), path.end());
    return path;
}

int StageNavigator::pick_goal_node(TeamRole role, int team, int preferred_lane, float match_progress,
                                   const DifficultyProfile& profile, const std::vector<float>& crowd_penalty,
                                   uint32_t rng_val, const std::vector<float>* exploration_bonus) const {
    if (nodes_.empty()) return 0;

    float best_utility = -1e9f;
    int best_node = 8; // Center Objective fallback

    // Team-relative u coordinate (+1 = enemy side, -1 = home side)
    const float team_sign = (team == 0) ? 1.0f : -1.0f;

    for (size_t i = 0; i < nodes_.size(); ++i) {
        const auto& n = nodes_[i];
        if (n.tactical_value < 0.0f) continue;

        float raw_u = 0.0f;
        if (i < norm_nodes_.size()) {
            raw_u = norm_nodes_[i].u;
        } else {
            raw_u = dot_xz(n.pos - center_, forward_dir_) / std::max(1.0f, half_len_);
        }
        const float rel_u = raw_u * team_sign;

        // Avoid camping own spawn pad or suiciding directly onto enemy spawn invuln zone
        if (n.kind == NavNodeKind::AlphaSpawn || n.kind == NavNodeKind::BravoSpawn) continue;
        if (rel_u > 0.85f) continue;

        float utility = n.tactical_value;

        switch (role) {
        case TeamRole::TurfPainter: {
            // Early game: thoroughly ink home base & side wings; mid/late game: rotate forward to defend mid
            const bool early_base_phase =
                (rule_ == BattleRule::TurfWar && match_progress < 0.35f) ||
                (rule_ != BattleRule::TurfWar && match_progress < 0.22f);
            if (early_base_phase) {
                utility += (n.kind == NavNodeKind::HomeTurf || rel_u < -0.10f) ? 5.0f : 0.2f;
            } else {
                if (n.kind == NavNodeKind::MidControl || n.kind == NavNodeKind::Objective ||
                    std::abs(rel_u) <= 0.35f) {
                    utility += 4.2f;
                } else if (match_progress > 0.65f && rel_u > 0.25f) {
                    utility += 2.6f;
                } else {
                    utility += 0.8f;
                }
            }
            if (rule_ == BattleRule::TurfWar) utility += profile.turf_priority * 1.1f;
            break;
        }

        case TeamRole::MidSkirmisher:
            // Mid Slayer: push directly into the center & enemy mid to win fights and hold mid
            if (rel_u >= -0.12f && rel_u <= 0.55f) {
                utility += 4.6f;
            } else if (rel_u < -0.35f) {
                utility -= 3.0f;
            } else {
                utility += 1.2f;
            }
            if (n.kind == NavNodeKind::Objective || n.kind == NavNodeKind::MidControl) utility += 2.0f;
            if (rule_ != BattleRule::TurfWar && n.kind == NavNodeKind::Objective) utility += 2.4f;
            break;

        case TeamRole::Flanker:
            if (n.kind == NavNodeKind::FlankLeft || n.kind == NavNodeKind::FlankRight) utility += 4.0f;
            if (rel_u > 0.05f && rel_u <= 0.78f) {
                utility += 2.8f + 1.4f * (0.4f + profile.swim_usage_rate);
            } else if (rel_u < -0.25f) {
                utility -= 2.5f;
            }
            break;

        case TeamRole::ObjectiveAnchor:
            if (n.kind == NavNodeKind::HighPerch && rel_u <= 0.15f) {
                utility += 3.6f;
            } else if (n.kind == NavNodeKind::Objective) {
                utility += (rule_ == BattleRule::TurfWar) ? 1.8f : 3.8f;
            }
            break;
        }

        // Encourage strong lane dispersion across all 4 teammates
        if (n.lane == preferred_lane) {
            utility += 2.8f * (0.45f + profile.teamwork_weight * 0.65f);
        } else if (preferred_lane != 0 && n.lane == -preferred_lane && role != TeamRole::Flanker) {
            utility -= 1.2f;
        }

        // Exploration bonus (unpainted density, unvisited age, learned heatmap)
        if (exploration_bonus && i < exploration_bonus->size()) {
            utility += (*exploration_bonus)[i];
        }

        // Strong anti-clumping repulsion on occupied/reserved nodes
        if (i < crowd_penalty.size()) {
            utility -= crowd_penalty[i] * (1.05f + profile.teamwork_weight * 1.35f);
        }

        // Light deterministic tie-breaker jitter (more structured on Hard)
        const uint32_t h = (rng_val * 2654435761u) ^ static_cast<uint32_t>(i * 7919u);
        const float jitter = (static_cast<float>(h & 0xFFu) / 255.0f) * (1.35f - profile.teamwork_weight * 0.65f);
        utility += jitter;

        if (utility > best_utility) {
            best_utility = utility;
            best_node = static_cast<int>(i);
        }
    }
    return best_node;
}

void StageNavigator::inject_learned_waypoints(const std::vector<Vec3>& rel_uv_waypoints, int team_perspective) {
    if (rel_uv_waypoints.empty() || nodes_.empty()) return;

    const float ws = std::max(1.0f, world_scale_);
    const float min_sep = 8.0f * ws;
    const float u_sign_base = (team_perspective == 0) ? 1.0f : -1.0f;
    const float v_sign_base = (stage_id_ == 2) ? 1.0f : u_sign_base;

    auto try_add = [&](float u_alpha, float v_alpha, float rel_y) {
        if (nodes_.size() >= 64u) return;
        Vec3 p = center_ + forward_dir_ * (u_alpha * half_len_) + right_dir_ * (v_alpha * half_width_);
        p.y = base_y_ + rel_y * ws;
        p = clamp_safe_pos(p);
        if (is_hazard_pos(p)) return;
        if (kcl_ && kcl_->is_loaded()) {
            const KclFloorProbe fp = kcl_->probe_floor(p.x, p.y + 40.0f, p.z, 60.0f, 160.0f);
            if (!fp.has_walkable_floor || fp.is_water_or_void) return;
            p.y = fp.floor_y;
        }
        for (const auto& existing : nodes_) {
            if (existing.pos.dist_xz(p) < min_sep) return;
        }

        const int new_id = static_cast<int>(nodes_.size());
        NavNode nn{};
        nn.id = new_id;
        nn.pos = p;
        nn.kind = (std::abs(v_alpha) > 0.45f) ? ((v_alpha < 0.0f) ? NavNodeKind::FlankLeft : NavNodeKind::FlankRight)
                                              : NavNodeKind::MidControl;
        nn.radius = 4.5f * ws;
        nn.lane = (v_alpha < -0.22f) ? -1 : ((v_alpha > 0.22f) ? 1 : 0);
        nn.elevation = p.y - base_y_;
        nn.tactical_value = 2.0f;
        nodes_.push_back(nn);
        adj_.emplace_back();

        // Connect new node to its 2 nearest walkable existing nodes
        int best_n[2] = {-1, -1};
        float best_d[2] = {1e9f, 1e9f};
        for (int oi = 0; oi < new_id; ++oi) {
            if (nodes_[static_cast<size_t>(oi)].tactical_value < 0.0f) continue;
            const float d = nodes_[static_cast<size_t>(oi)].pos.dist(p);
            if (d < best_d[0]) {
                best_d[1] = best_d[0];
                best_n[1] = best_n[0];
                best_d[0] = d;
                best_n[0] = oi;
            } else if (d < best_d[1]) {
                best_d[1] = d;
                best_n[1] = oi;
            }
        }
        for (int k = 0; k < 2; ++k) {
            if (best_n[k] < 0) continue;
            NavEdge e{};
            e.a = new_id;
            e.b = best_n[k];
            e.cost = best_d[k];
            e.kcl_cost_mult = 1.0f;
            e.requires_paint = true;
            e.is_flank = (nn.lane != 0);
            const int eidx = static_cast<int>(edges_.size());
            edges_.push_back(e);
            adj_[static_cast<size_t>(new_id)].push_back(eidx);
            adj_[static_cast<size_t>(best_n[k])].push_back(eidx);
        }
    };

    for (const Vec3& uv : rel_uv_waypoints) {
        const float ua = uv.x * u_sign_base;
        const float va = uv.z * v_sign_base;
        try_add(ua, va, uv.y);
        // Mirror onto opposite half so both teams share discovered map routes cleanly
        try_add(-ua, (stage_id_ == 2) ? va : -va, uv.y);
    }
}

bool StageNavigator::is_stage_water_keepout(const Vec3& pos) const {
    const Vec3 delta = pos - center_;
    const float u = dot_xz(delta, forward_dir_);
    const float v = dot_xz(delta, right_dir_);
    const float nu = u / std::max(half_len_, 1.0f);
    const float nv = v / std::max(half_width_, 1.0f);

    if (stage_id_ == 5) {
        // Camp Triggerfish: central floodwater channel + outer causeway water drops around |x| ~ 270+
        if (std::abs(nv) > 0.88f && std::abs(nu) < 0.72f) return true;
        if (std::abs(nu) > 0.14f && std::abs(nu) < 0.52f && std::abs(nv) < 0.42f) return true;
        if (calibrated_ && pos.y < base_y_ - 102.0f) return true;
    } else if (stage_id_ == 15) {
        // Mahi-Mahi Resort outer water rim
        if (std::abs(nv) > 0.76f) return true;
        if (calibrated_ && pos.y < base_y_ - 75.0f) return true;
    } else if (stage_id_ == 9) {
        // Bluefin Depot central sea divider
        if (std::abs(nu) < 0.26f && std::abs(nv) < 0.24f) return true;
    } else if (stage_id_ == 2) {
        // Saltspray Rig south ocean pit
        if (std::abs(nu) < 0.55f && nv < -0.10f) return true;
    }
    return false;
}

bool StageNavigator::is_hazard_pos(const Vec3& pos) const {
    const Vec3 ref = (stage_id_ == 2 && nodes_.size() > 8) ? nodes_[8].pos : center_;
    const float max_dist = (stage_id_ == 2) ? std::max(half_len_, half_width_) * 1.45f : (half_len_ * 1.18f);
    const float min_safe_y =
        (world_scale_ > 2.0f) ? (abnormal_y_ * std::min(world_scale_, 3.0f) + 4.0f) : (abnormal_y_ + 4.0f);
    if (pos.y < min_safe_y || pos.dist_xz(ref) > max_dist) return true;

    if (kcl_ && kcl_->is_loaded()) {
        const float y_probe = pos.y + ((world_scale_ > 2.5f) ? 6.0f : 0.6f);
        const float max_drop = (world_scale_ > 2.5f) ? 130.0f : 12.0f;
        const float step_up = (world_scale_ > 2.5f) ? 26.0f : 3.0f;
        const KclFloorProbe fp = kcl_->probe_floor(pos.x, y_probe, pos.z, step_up, max_drop);
        return !fp.has_walkable_floor || fp.is_water_or_void;
    }
    return is_stage_water_keepout(pos);
}

bool StageNavigator::is_safe_step(const Vec3& from, const Vec3& to) const {
    if (kcl_ && kcl_->is_loaded()) {
        const float max_drop = (world_scale_ > 2.5f) ? 130.0f : 12.0f;
        const float step_up = (world_scale_ > 2.5f) ? 24.0f : 3.0f;
        const KclFloorProbe fp = kcl_->probe_floor(to.x, from.y, to.z, step_up, max_drop);
        return fp.has_walkable_floor && !fp.is_water_or_void;
    }
    return !is_stage_water_keepout(to);
}

Vec3 StageNavigator::clamp_safe_pos(const Vec3& pos) const {
    const Vec3 delta = pos - center_;
    float u = dot_xz(delta, forward_dir_);
    float v = dot_xz(delta, right_dir_);
    u = std::clamp(u, -half_len_ * 0.94f, half_len_ * 0.94f);
    if (stage_id_ == 2) {
        v = std::clamp(v, -0.05f * half_width_, 1.35f * half_width_);
    } else if (stage_id_ == 15) {
        v = std::clamp(v, -half_width_ * 0.78f, half_width_ * 0.78f);
    } else {
        v = std::clamp(v, -half_width_ * 0.94f, half_width_ * 0.94f);
    }
    Vec3 out = center_ + forward_dir_ * u + right_dir_ * v;
    out.y = std::max(pos.y, abnormal_y_ + 5.0f);
    return out;
}

bool StageNavigator::world_to_obs_cell(const Vec3& pos, int& cx, int& cz) const {
    const Vec3 delta = pos - center_;
    const float u = dot_xz(delta, forward_dir_);
    const float v = dot_xz(delta, right_dir_);
    const float span_u = std::max(80.0f, half_len_ * 1.15f);
    const float span_v = std::max(80.0f, half_width_ * 1.15f);
    const float nu = (u / span_u + 1.0f) * 0.5f;
    const float nv = (v / span_v + 1.0f) * 0.5f;
    cx = std::clamp(static_cast<int>(nu * kObstacleGridDim), 0, kObstacleGridDim - 1);
    cz = std::clamp(static_cast<int>(nv * kObstacleGridDim), 0, kObstacleGridDim - 1);
    return nu >= 0.0f && nu <= 1.0f && nv >= 0.0f && nv <= 1.0f;
}

void StageNavigator::record_obstacle(const Vec3& pos) {
    // Protect Alpha and Bravo spawn pads from ever being marked as obstacles
    const float spawn_guard = 0.15f * half_len_;
    if (nodes_.size() > 18 && (pos.dist_xz(nodes_[0].pos) < spawn_guard || pos.dist_xz(nodes_[18].pos) < spawn_guard)) {
        return;
    }

    int cx = 0;
    int cz = 0;
    if (!world_to_obs_cell(pos, cx, cz)) return;

    const size_t idx = static_cast<size_t>(cz * kObstacleGridDim + cx);
    if (obstacle_grid_[idx] < 6u) {
        obstacle_grid_[idx] = static_cast<uint8_t>(std::min<int>(6, obstacle_grid_[idx] + 2));
    }
}

float StageNavigator::obstacle_penalty(const Vec3& pos) const {
    int cx = 0;
    int cz = 0;
    if (!world_to_obs_cell(pos, cx, cz)) return 0.0f;

    const int center_val = obstacle_grid_[static_cast<size_t>(cz * kObstacleGridDim + cx)];
    int max_neighbor = 0;
    constexpr int kOffsets[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
    for (const auto& off : kOffsets) {
        const int nx = cx + off[0];
        const int nz = cz + off[1];
        if (nx >= 0 && nx < kObstacleGridDim && nz >= 0 && nz < kObstacleGridDim) {
            max_neighbor = std::max<int>(max_neighbor, obstacle_grid_[static_cast<size_t>(nz * kObstacleGridDim + nx)]);
        }
    }
    const float p = std::max(static_cast<float>(center_val) / 6.0f, (static_cast<float>(max_neighbor) / 6.0f) * 0.7f);
    return std::clamp(p, 0.0f, 1.0f);
}

Vec3 StageNavigator::steer_around_obstacles(const Vec3& pos, const Vec3& desired_dir_xz) const {
    if (desired_dir_xz.length_xz() < 0.05f) {
        return {0.0f, 0.0f, 0.0f};
    }

    const Vec3 fwd = desired_dir_xz.normalized_xz();
    const float ws = std::max(1.0f, world_scale_);
    const float kcl_wall_probe = (ws > 2.5f) ? 26.0f : 3.2f;
    const float kcl_step1 = (ws > 2.5f) ? 18.0f : 2.2f;
    const float kcl_step2 = (ws > 2.5f) ? 34.0f : 4.2f;
    const bool has_kcl = (kcl_ && kcl_->is_loaded());

    // Fast path: if KCL says forward ray is clear AND both forward floor probes are safe AND obstacle grid is clear
    if (has_kcl) {
        KclRayHit hit{};
        const bool wall_hit = kcl_->probe_wall(pos, fwd, kcl_wall_probe, &hit);
        const bool floor_ok = is_safe_step(pos, pos + fwd * kcl_step1) && is_safe_step(pos, pos + fwd * kcl_step2);
        if (!wall_hit && floor_ok && obstacle_penalty(pos + fwd * (2.0f * ws)) < 0.1f) {
            return fwd;
        }
    }

    constexpr float kDegToRad = 3.14159265f / 180.0f;
    constexpr float kAnglesDeg[9] = {0.0f, 25.0f, -25.0f, 52.0f, -52.0f, 82.0f, -82.0f, 118.0f, -118.0f};

    Vec3 best_dir = fwd;
    float best_score = -1e9f;
    for (float deg : kAnglesDeg) {
        const float rad = deg * kDegToRad;
        const float cs = std::cos(rad);
        const float sn = std::sin(rad);
        const Vec3 cand{fwd.x * cs - fwd.z * sn, 0.0f, fwd.x * sn + fwd.z * cs};
        const Vec3 p1 = pos + cand * (has_kcl ? kcl_step1 : (2.0f * ws));
        const Vec3 p2 = pos + cand * (has_kcl ? kcl_step2 : (4.0f * ws));

        float pen = obstacle_penalty(p1) * 1.2f + obstacle_penalty(p2) * 0.8f;
        if (has_kcl) {
            KclRayHit wall_hit{};
            if (kcl_->probe_wall(pos, cand, kcl_wall_probe, &wall_hit)) {
                pen += (1.15f - wall_hit.t) * 3.5f;
            }
            if (!is_safe_step(pos, p1)) {
                pen += 12.0f;
            } else if (!is_safe_step(pos, p2)) {
                pen += 4.5f;
            }
        } else if (is_hazard_pos(p1) || is_hazard_pos(p2)) {
            pen += 6.0f;
        }

        const float score = cs - pen * 1.35f;
        if (score > best_score) {
            best_score = score;
            best_dir = cand;
        }
    }
    return best_dir.normalized_xz();
}

} // namespace offline_battle::ai
