#include "ai_director.h"

#include <algorithm>
#include <cmath>

namespace offline_battle::ai {

void TeamDirector::reset(int team) {
    team_ = team;
    last_update_frame_ = 0;
    crowd_penalties_.clear();
    node_last_visited_frame_.clear();
    for (int s = 0; s < 8; ++s) {
        directives_[static_cast<size_t>(s)] = TeamDirective{};
    }
}

void TeamDirector::update(int team, BattleRule rule, Difficulty difficulty, float match_progress,
                          const std::array<PlayerObservation, 8>& obs, const StageNavigator& nav, uint32_t frame_num,
                          const RankedObjectiveState* ranked_obj, const PerceptionEngine* perception,
                          const LearnedPlaystyleModel* learned, float imitation_strength, bool human_in_slot0,
                          bool human_rally_active) {
    team_ = team;
    const DifficultyProfile profile = profile_for(difficulty);
    const int n_nodes = static_cast<int>(nav.nodes().size());
    if (n_nodes == 0) return;

    // Throttle full team re-coordination smoothly by difficulty scan interval
    if (last_update_frame_ != 0 &&
        (frame_num - last_update_frame_) < static_cast<uint32_t>(profile.scan_interval_frames)) {
        return;
    }
    last_update_frame_ = frame_num;
    crowd_penalties_.assign(static_cast<size_t>(n_nodes), 0.0f);
    if (static_cast<int>(node_last_visited_frame_.size()) != n_nodes) {
        node_last_visited_frame_.assign(static_cast<size_t>(n_nodes), 0u);
    }
    const float ws = std::max(1.0f, nav.world_scale());

    // Gather team slots and team-spotted enemy slots (strictly no omniscient peeking)
    std::vector<int> alive_allies;
    std::vector<int> all_team_slots;
    int enemies_alive_known = 0;
    for (int s = 0; s < 8; ++s) {
        const auto& p = obs[static_cast<size_t>(s)];
        if (!p.valid) continue;
        if (p.team == team) {
            all_team_slots.push_back(s);
            if (p.alive) {
                alive_allies.push_back(s);
                const int near_n = nav.find_nearest_node(p.pos);
                crowd_penalties_[static_cast<size_t>(near_n)] += 2.8f * (0.35f + profile.teamwork_weight);
                // Stamp human + teammate visitation across nodes within 10*ws
                for (int ni = 0; ni < n_nodes; ++ni) {
                    if (nav.nodes()[static_cast<size_t>(ni)].pos.dist_xz(p.pos) < 10.0f * ws) {
                        node_last_visited_frame_[static_cast<size_t>(ni)] = frame_num;
                    }
                }
            }
        } else if (p.alive) {
            ++enemies_alive_known;
        }
    }

    // Mild node dispersion around Slot 0 so non-wingman teammates spread out without fleeing the player
    if (team == 0 && obs[0].valid && obs[0].alive) {
        const int human_node = nav.find_nearest_node(obs[0].pos);
        crowd_penalties_[static_cast<size_t>(human_node)] += human_in_slot0 ? 2.2f : 5.5f;
    }

    // Build per-node exploration bonus: unpainted area density + unvisited frontier age + learned human heatmap
    const bool use_imit = (learned && learned->total_samples >= 200u && imitation_strength > 0.01f);
    const float imit_w = use_imit ? std::clamp(imitation_strength, 0.0f, 1.0f) : 0.0f;
    std::vector<float> exploration_bonus(static_cast<size_t>(n_nodes), 0.0f);
    const float unpainted_w = (rule == BattleRule::TurfWar) ? 5.2f : 2.3f;
    for (int ni = 0; ni < n_nodes; ++ni) {
        const auto& nd = nav.nodes()[static_cast<size_t>(ni)];
        if (nd.tactical_value < 0.0f) continue;
        float bonus = 0.0f;
        if (perception) {
            const float f_frac = perception->friendly_ink_fraction_near(nd.pos, nav, team, 2);
            bonus += unpainted_w * (1.0f - f_frac);
        }
        const uint32_t last_v = node_last_visited_frame_[static_cast<size_t>(ni)];
        if (last_v == 0u) {
            bonus += 4.5f;
        } else {
            const float age = static_cast<float>(frame_num >= last_v ? (frame_num - last_v) : 0u);
            bonus += 2.8f * std::clamp(age / 1200.0f, 0.0f, 1.0f);
        }
        if (use_imit) {
            float ru = 0.0f;
            float rv = 0.0f;
            float ry = 0.0f;
            world_to_team_uv(nd.pos, nav, team, ru, rv, ry);
            const float heat = query_model_heatmap(*learned, nav.stage_id(), ru, rv);
            bonus += 1.1f * imit_w * heat;
            if (nd.lane != 0) {
                bonus += 1.1f * imit_w * learned->learned_flank_width;
            }
        }
        exploration_bonus[static_cast<size_t>(ni)] = bonus;
    }

    // Find endangered teammate & team-spotted enemies
    int endangered_ally = -1;
    float worst_distress = 0.0f;
    int shared_focus_enemy = -1;
    float best_focus_score = -1e6f;
    std::vector<int> team_spotted_enemies;

    for (int e_slot = 0; e_slot < 8; ++e_slot) {
        const auto& e = obs[static_cast<size_t>(e_slot)];
        if (!e.valid || e.team == team || !e.alive) continue;
        bool team_spotted = false;
        for (int t_slot : alive_allies) {
            if (e.last_seen_frame[t_slot] != 0 && frame_num >= e.last_seen_frame[t_slot] &&
                (frame_num - e.last_seen_frame[t_slot]) <= 240u) {
                team_spotted = true;
                break;
            }
        }
        if (team_spotted) {
            team_spotted_enemies.push_back(e_slot);
            const int en_node = nav.find_nearest_node(e.pos);
            crowd_penalties_[static_cast<size_t>(en_node)] += 1.2f; // slight node cost awareness for flanked routes
        }
    }

    for (int a_slot : alive_allies) {
        const auto& ally = obs[static_cast<size_t>(a_slot)];
        float near_enemy_dist = 1e6f;
        int near_enemy = -1;
        for (int e_slot : team_spotted_enemies) {
            const auto& e = obs[static_cast<size_t>(e_slot)];
            const float d = ally.pos.dist(e.pos);
            if (d < near_enemy_dist) {
                near_enemy_dist = d;
                near_enemy = e_slot;
            }
            const float center_d = e.pos.dist_xz(nav.stage_center()) / ws;
            const float f_score = 40.0f - center_d + (e.damage * 0.25f);
            if (f_score > best_focus_score) {
                best_focus_score = f_score;
                shared_focus_enemy = e_slot;
            }
        }

        if (near_enemy >= 0 && near_enemy_dist < 24.0f * ws) {
            const float distress = ally.damage + (24.0f - (near_enemy_dist / ws)) * 1.6f;
            if (distress > worst_distress && distress > 32.0f) {
                worst_distress = distress;
                endangered_ally = a_slot;
            }
        }
    }

    // Choose safest flank lane when carrying Rainmaker (away from spotted enemy concentrations)
    const int team_sign_int = (team == 0) ? 1 : -1;
    const Vec3 forward_adv = nav.alpha_to_bravo_dir() * static_cast<float>(team_sign_int);
    const Vec3 team_right{-forward_adv.z, 0.0f, forward_adv.x};
    int safest_lane = -1;
    {
        float left_threat = 0.0f;
        float right_threat = 0.0f;
        for (int e_slot : team_spotted_enemies) {
            const float side = dot_xz(obs[static_cast<size_t>(e_slot)].pos - nav.stage_center(), team_right);
            if (side < 0.0f)
                left_threat += 1.0f;
            else
                right_threat += 1.0f;
        }
        safest_lane = (left_threat <= right_threat) ? -1 : 1;
    }

    // Determine best candidate to pick up dropped Rainmaker or ride Tower
    int best_pickup_slot = -1;
    if (ranked_obj && ranked_obj->valid && ranked_obj->has_primary_pos) {
        float best_d = 1e9f;
        for (int a_slot : alive_allies) {
            const auto& p = obs[static_cast<size_t>(a_slot)];
            const auto& awp = get_weapon_profile(p.weapon_id);
            float d = p.pos.dist_xz(ranked_obj->primary_pos);
            if (is_long_range_anchor(awp)) {
                d += 12.0f * ws;
            } else if (rule == BattleRule::Rainmaker && is_fast_objective_runner(awp)) {
                d -= (awp.wclass == WeaponClass::Brush) ? (8.0f * ws) : (5.5f * ws);
            }
            if (d < best_d) {
                best_d = d;
                best_pickup_slot = a_slot;
            }
        }
    }

    // Regroup detection: avoid staggering 1v4 when 2+ teammates are dead
    const bool team_down_numbers =
        (all_team_slots.size() >= 3u && alive_allies.size() <= 1u && enemies_alive_known >= 3 &&
         match_progress < 0.85f && profile.teamwork_weight >= 0.50f);

    // Pick at most ONE closest healthy ally to assist endangered_ally so the whole team doesn't collapse on one spot
    int best_assist_slot = -1;
    if (endangered_ally >= 0) {
        float best_assist_dist = 32.0f * ws;
        const Vec3& epos = obs[static_cast<size_t>(endangered_ally)].pos;
        for (int a_slot : alive_allies) {
            if (a_slot == endangered_ally || a_slot == 0) continue;
            const auto& ally = obs[static_cast<size_t>(a_slot)];
            if (ally.damage >= 55.0f) continue;
            const float d = ally.pos.dist(epos);
            if (d < best_assist_dist) {
                best_assist_dist = d;
                best_assist_slot = a_slot;
            }
        }
    }

    // Identify highest-paint teammates (excluding human slot 0 so the 3 AI bots keep real team roles)
    int best_painter_slot = -1;
    float best_painter_rating = -1.0f;
    int second_painter_slot = -1;
    float second_painter_rating = -1.0f;
    for (int s : all_team_slots) {
        if (team == 0 && human_in_slot0 && s == 0) continue;
        const auto& wp_cand = get_weapon_profile(obs[static_cast<size_t>(s)].weapon_id);
        const float r = weapon_paint_rating(wp_cand);
        const float eff_r = (wp_cand.wclass == WeaponClass::Charger || wp_cand.wclass == WeaponClass::Blaster)
                                ? (r - 1.0f)
                                : r;
        if (eff_r > best_painter_rating) {
            second_painter_slot = best_painter_slot;
            second_painter_rating = best_painter_rating;
            best_painter_slot = s;
            best_painter_rating = eff_r;
        } else if (eff_r > second_painter_rating) {
            second_painter_slot = s;
            second_painter_rating = eff_r;
        }
    }
    if (best_painter_rating < 0.0f && best_painter_slot >= 0) {
        best_painter_rating = weapon_paint_rating(get_weapon_profile(obs[static_cast<size_t>(best_painter_slot)].weapon_id));
    }

    // Pick a dedicated Mid Slayer (MidSkirmisher) distinct from best_painter_slot (and human slot 0)
    int best_mid_slayer_slot = -1;
    float best_slayer_score = -1e6f;
    for (int s : all_team_slots) {
        if (team == 0 && human_in_slot0 && s == 0) continue;
        if (all_team_slots.size() >= (human_in_slot0 ? 3u : 2u) && s == best_painter_slot) continue;
        const auto& wp_cand = get_weapon_profile(obs[static_cast<size_t>(s)].weapon_id);
        float sc = 0.0f;
        switch (wp_cand.wclass) {
        case WeaponClass::Blaster: sc = 3.0f; break;
        case WeaponClass::Slosher: sc = 2.2f; break;
        case WeaponClass::Shooter:
            sc = (wp_cand.weapon_set_id == 1040 || wp_cand.weapon_set_id == 1041 ||
                  wp_cand.weapon_set_id == 1050 || wp_cand.weapon_set_id == 1071 ||
                  wp_cand.weapon_set_id == 1080)
                     ? 2.0f
                     : 1.0f;
            break;
        case WeaponClass::Roller: sc = 1.6f; break;
        case WeaponClass::Brush: sc = 1.1f; break;
        case WeaponClass::Splatling: sc = 0.6f; break;
        case WeaponClass::Charger: sc = -3.0f; break;
        }
        if (sc > best_slayer_score) {
            best_slayer_score = sc;
            best_mid_slayer_slot = s;
        }
    }

    // Assign complementary roles & lanes across bots on this team with hard goal reservation
    const int phase_flip = ((frame_num / 900u) & 1u) != 0u ? 1 : -1;
    const std::array<int, 4> kLaneOrder = {-1, 1, 0, phase_flip};
    int bot_ordinal = 0;
    for (int s : all_team_slots) {
        TeamDirective dir{};
        const auto& p = obs[static_cast<size_t>(s)];
        const auto& wp = get_weapon_profile(p.weapon_id);
        const float paint_r = weapon_paint_rating(wp);

        if ((human_in_slot0 ? (all_team_slots.size() >= 3u) : (all_team_slots.size() >= 2u)) &&
            s == best_mid_slayer_slot && wp.wclass != WeaponClass::Charger) {
            // Mid Slayer: heads to center immediately to control mid and hunt kills
            dir.role = TeamRole::MidSkirmisher;
        } else if (s == best_painter_slot && wp.wclass != WeaponClass::Charger &&
                   (wp.wclass != WeaponClass::Blaster || best_painter_rating < 0.45f)) {
            // Base Inker -> Mid Defender: covers home base early, then rotates to defend mid
            dir.role = TeamRole::TurfPainter;
        } else if (wp.wclass == WeaponClass::Charger) {
            dir.role = TeamRole::ObjectiveAnchor;
            dir.protect_zone = (rule != BattleRule::TurfWar);
        } else if (wp.wclass == WeaponClass::Splatling) {
            if (rule == BattleRule::TurfWar && s == second_painter_slot) {
                dir.role = TeamRole::TurfPainter;
            } else {
                dir.role = TeamRole::ObjectiveAnchor;
                dir.protect_zone = (rule != BattleRule::TurfWar);
            }
        } else if (wp.wclass == WeaponClass::Blaster) {
            dir.role = TeamRole::MidSkirmisher;
        } else if (wp.wclass == WeaponClass::Roller) {
            if (rule == BattleRule::TurfWar) {
                dir.role = TeamRole::TurfPainter;
            } else {
                dir.role = TeamRole::Flanker;
            }
        } else if (wp.wclass == WeaponClass::Brush) {
            if (rule == BattleRule::TurfWar && s == second_painter_slot) {
                dir.role = TeamRole::TurfPainter;
            } else {
                dir.role = TeamRole::Flanker;
            }
        } else if (rule == BattleRule::TurfWar &&
                   (s == second_painter_slot || (match_progress > 0.68f && paint_r >= 0.50f))) {
            dir.role = TeamRole::TurfPainter;
        } else if (is_long_range_anchor(wp)) {
            dir.role = TeamRole::ObjectiveAnchor;
        } else if (rule != BattleRule::TurfWar && bot_ordinal == 1) {
            dir.role = TeamRole::ObjectiveAnchor;
            dir.protect_zone = true;
        } else if (bot_ordinal == 2 && match_progress >= 0.18f) {
            dir.role = TeamRole::Flanker;
        } else {
            dir.role = TeamRole::MidSkirmisher;
        }

        dir.assigned_lane = kLaneOrder[static_cast<size_t>(bot_ordinal % 4)];

        dir.push_aggressively = (match_progress > 0.74f);
        dir.should_regroup =
            team_down_numbers && (dir.role == TeamRole::Flanker || dir.role == TeamRole::MidSkirmisher);

        if (endangered_ally >= 0 && s == best_assist_slot && profile.teamwork_weight >= 0.45f) {
            dir.assist_ally_slot = endangered_ally;
        }
        if (profile.teamwork_weight >= 0.55f) {
            dir.focus_enemy_slot = shared_focus_enemy;
        }
        if (shared_focus_enemy >= 0 &&
            (dir.role == TeamRole::MidSkirmisher || dir.role == TeamRole::Flanker ||
             (dir.role == TeamRole::TurfPainter && match_progress >= 0.35f))) {
            dir.has_hunt_target = true;
            dir.hunt_target_pos = obs[static_cast<size_t>(shared_focus_enemy)].pos;
        }

        const uint32_t rng_mix = static_cast<uint32_t>((s + 1) * 97u) ^ (frame_num / 45u);
        dir.goal_node = nav.pick_goal_node(dir.role, team, dir.assigned_lane, match_progress, profile, crowd_penalties_,
                                           rng_mix, &exploration_bonus);
        if (dir.goal_node >= 0 && dir.goal_node < n_nodes) {
            dir.objective_pos = nav.nodes()[static_cast<size_t>(dir.goal_node)].pos;
            crowd_penalties_[static_cast<size_t>(dir.goal_node)] += 14.0f;
            for (int ni = 0; ni < n_nodes; ++ni) {
                if (ni != dir.goal_node &&
                    nav.nodes()[static_cast<size_t>(ni)].pos.dist_xz(dir.objective_pos) < 22.0f * ws) {
                    crowd_penalties_[static_cast<size_t>(ni)] += 6.5f;
                }
            }
        }

        // Override strategic goal with real live Ranked objective state when active
        if (ranked_obj && ranked_obj->valid && rule != BattleRule::TurfWar) {
            const float team_sign = (team == 0) ? 1.0f : -1.0f;
            const Vec3 advance_dir = nav.alpha_to_bravo_dir() * team_sign;
            if (rule == BattleRule::SplatZones && ranked_obj->zone_count > 0) {
                // Collect uncaptured zones so 2-zone stages split teammates cleanly; 1-zone stages converge all 4
                std::vector<int> uncaptured;
                for (int zi = 0; zi < ranked_obj->zone_count; ++zi) {
                    if (ranked_obj->zone_owner[static_cast<size_t>(zi)] != team) {
                        uncaptured.push_back(zi);
                    }
                }
                const int z_idx = !uncaptured.empty() ? uncaptured[static_cast<size_t>(bot_ordinal) % uncaptured.size()]
                                                      : ((ranked_obj->zone_count >= 2) ? (bot_ordinal % 2) : 0);
                const Vec3 z_center = nav.clamp_safe_pos(ranked_obj->zone_centers[static_cast<size_t>(z_idx)]);
                const float hx = ranked_obj->zone_half_x[static_cast<size_t>(z_idx)];
                const float hz = ranked_obj->zone_half_z[static_cast<size_t>(z_idx)];
                dir.zone_half_extents = {hx, 0.0f, hz};

                if (!uncaptured.empty()) {
                    // Spread bots across distinct zone quadrants to cover the entire zone quickly
                    const float qx = ((bot_ordinal & 1) != 0) ? 0.45f : -0.45f;
                    const float qz = ((bot_ordinal & 2) != 0) ? 0.45f : -0.45f;
                    const Vec3 spread_pos = nav.clamp_safe_pos(z_center + Vec3{qx * hx, 0.0f, qz * hz});
                    dir.objective_pos = spread_pos;
                    dir.goal_node = nav.find_nearest_node(z_center);
                    dir.protect_zone = true;
                    dir.paint_zone_interior = true;
                    dir.has_live_objective_pos = true;
                } else {
                    // We own the zone(s): Anchor patrols/repaints perimeter while frontline holds forward chokes
                    if (dir.role == TeamRole::ObjectiveAnchor || bot_ordinal == 1) {
                        dir.objective_pos = nav.clamp_safe_pos(z_center - advance_dir * (3.5f * ws));
                        dir.goal_node = nav.find_nearest_node(dir.objective_pos);
                        dir.protect_zone = true;
                        dir.has_live_objective_pos = true;
                    } else {
                        const Vec3 lane_off = team_right * (static_cast<float>(dir.assigned_lane) * 5.0f * ws);
                        const Vec3 choke = nav.clamp_safe_pos(z_center + advance_dir * (11.5f * ws) + lane_off);
                        dir.choke_pos = choke;
                        dir.objective_pos = choke;
                        dir.goal_node = nav.find_nearest_node(choke);
                        dir.hold_choke_ahead = true;
                        dir.protect_zone = false;
                        dir.has_live_objective_pos = true;
                    }
                }
            } else if (rule == BattleRule::TowerControl && ranked_obj->has_primary_pos) {
                const bool need_contest = (ranked_obj->owner_team != team && bot_ordinal <= 1);
                const bool is_rider = (s == best_pickup_slot || need_contest || dir.role == TeamRole::ObjectiveAnchor);
                if (ranked_obj->owner_team != team || is_rider) {
                    dir.objective_pos = nav.clamp_safe_pos(ranked_obj->primary_pos);
                    dir.goal_node = nav.find_nearest_node(dir.objective_pos);
                    dir.ride_or_escort_objective = is_rider || (ranked_obj->owner_team != team);
                    dir.has_live_objective_pos = true;
                } else {
                    const Vec3 lane_off = team_right * (static_cast<float>(dir.assigned_lane) * 4.5f * ws);
                    dir.objective_pos =
                        nav.clamp_safe_pos(ranked_obj->primary_pos + advance_dir * (10.5f * ws) + lane_off);
                    dir.goal_node = nav.find_nearest_node(dir.objective_pos);
                    dir.has_live_objective_pos = true;
                    dir.push_aggressively = true;
                }
            } else if (rule == BattleRule::Rainmaker && ranked_obj->has_primary_pos) {
                if (ranked_obj->carrier_slot == s) {
                    // Bot carries the Rainmaker -> push enemy podium along safest lane
                    const int enemy_goal_node = (team == 0) ? 15 : 3;
                    dir.goal_node = std::min(enemy_goal_node, n_nodes - 1);
                    dir.objective_pos = nav.nodes()[static_cast<size_t>(dir.goal_node)].pos;
                    dir.assigned_lane = safest_lane;
                    dir.is_rainmaker_carrier = true;
                    dir.push_aggressively = true;
                    dir.has_live_objective_pos = true;
                } else if (ranked_obj->owner_team == team || ranked_obj->carrier_slot >= 0) {
                    if (ranked_obj->owner_team == team) {
                        // Friendly team holds Rainmaker -> escort ahead & clear path
                        const Vec3 flank_off = team_right * (static_cast<float>(dir.assigned_lane) * 5.0f * ws);
                        dir.objective_pos =
                            nav.clamp_safe_pos(ranked_obj->primary_pos + advance_dir * (8.5f * ws) + flank_off);
                        dir.goal_node = nav.find_nearest_node(dir.objective_pos);
                        dir.ride_or_escort_objective = true;
                        dir.has_live_objective_pos = true;
                    } else {
                        // Enemy holds Rainmaker -> intercept slightly toward our home side
                        dir.objective_pos = nav.clamp_safe_pos(ranked_obj->primary_pos - advance_dir * (4.0f * ws));
                        dir.goal_node = nav.find_nearest_node(dir.objective_pos);
                        dir.ride_or_escort_objective = true;
                        dir.push_aggressively = true;
                        dir.has_live_objective_pos = true;
                    }
                } else if (ranked_obj->gachihoko_state == 0) {
                    // Barrier is UP: shoot and pop shield from standoff range
                    dir.objective_pos = nav.clamp_safe_pos(ranked_obj->primary_pos);
                    dir.goal_node = nav.find_nearest_node(dir.objective_pos);
                    dir.pop_rainmaker_barrier = true;
                    dir.has_live_objective_pos = true;
                } else if (ranked_obj->gachihoko_state == 1) {
                    // Barrier popped, Rainmaker on ground: closest healthy ally grabs, others cover
                    dir.objective_pos = nav.clamp_safe_pos(ranked_obj->primary_pos);
                    dir.goal_node = nav.find_nearest_node(dir.objective_pos);
                    dir.pickup_rainmaker = (s == best_pickup_slot);
                    dir.ride_or_escort_objective = true;
                    dir.has_live_objective_pos = true;
                } else {
                    dir.objective_pos = nav.clamp_safe_pos(ranked_obj->primary_pos);
                    dir.goal_node = nav.find_nearest_node(dir.objective_pos);
                    dir.ride_or_escort_objective = true;
                    dir.has_live_objective_pos = true;
                }
            }
        }

        directives_[static_cast<size_t>(s)] = dir;
        ++bot_ordinal;
    }

    // Assign human Wingman (1 bot advances alongside human) or D-pad Up "C'mon!" Rally (up to 2 bots)
    if (team == 0 && human_in_slot0 && obs[0].valid && obs[0].alive) {
        const float human_rel_u =
            dot_xz(obs[0].pos - nav.stage_center(), forward_adv) / std::max(1.0f, nav.half_len());
        const bool want_rally = human_rally_active;
        const bool want_wingman = !want_rally && (human_rel_u > -0.58f);
        if (want_rally || want_wingman) {
            const int max_followers = want_rally ? 2 : 1;
            std::vector<std::pair<float, int>> candidates;
            for (int a_slot : alive_allies) {
                if (a_slot == 0) continue;
                const auto& cand_dir = directives_[static_cast<size_t>(a_slot)];
                if (cand_dir.is_rainmaker_carrier) continue;
                if (rule == BattleRule::TowerControl && cand_dir.ride_or_escort_objective &&
                    a_slot == best_pickup_slot) {
                    continue;
                }
                if (!want_rally && cand_dir.role == TeamRole::TurfPainter && match_progress < 0.35f) {
                    continue;
                }
                float d = obs[static_cast<size_t>(a_slot)].pos.dist_xz(obs[0].pos);
                if (!want_rally && cand_dir.role == TeamRole::MidSkirmisher) {
                    d -= 12.0f * ws;
                } else if (!want_rally && cand_dir.role == TeamRole::ObjectiveAnchor) {
                    d += 14.0f * ws;
                }
                candidates.push_back({d, a_slot});
            }
            std::sort(candidates.begin(), candidates.end());
            const int take = std::min<int>(max_followers, static_cast<int>(candidates.size()));
            for (int fi = 0; fi < take; ++fi) {
                auto& fdir = directives_[static_cast<size_t>(candidates[static_cast<size_t>(fi)].second)];
                fdir.follow_ally_slot = 0;
                fdir.rally_to_ally = want_rally;
            }
        }
    }
}

} // namespace offline_battle::ai
