#include "ai_bot.h"

#include <algorithm>
#include <cmath>

namespace offline_battle::ai {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kDegToRad = kPi / 180.0f;

InkSample effective_underfoot(const BotSenseSnapshot& sense) {
    return sense.has_live_floor_ink ? sense.live_underfoot : sense.underfoot;
}

bool is_in_splat_zone_box(const Vec3& pos, const TeamDirective& directive, float ws, float margin_ws) {
    if (!directive.paint_zone_interior) return false;
    const float hx = std::max(directive.zone_half_extents.x, 3.0f * ws);
    const float hz = std::max(directive.zone_half_extents.z, 3.0f * ws);
    return std::abs(pos.x - directive.objective_pos.x) < (hx + margin_ws * ws) &&
           std::abs(pos.z - directive.objective_pos.z) < (hz + margin_ws * ws);
}

Vec3 rotate_direction_toward(const Vec3& current, const Vec3& target, float max_angle_rad) {
    const Vec3 a = current.normalized();
    const Vec3 b = target.normalized();
    const float cos_theta = std::clamp(dot(a, b), -1.0f, 1.0f);
    const float theta = std::acos(cos_theta);
    if (theta <= 1e-4f || theta <= max_angle_rad) {
        return b;
    }
    const float t = max_angle_rad / theta;
    return lerp(a, b, t).normalized();
}

} // namespace

void BotBrain::init(int slot, int team, int weapon_set_id, Difficulty difficulty, uint32_t match_seed) {
    slot_ = slot;
    team_ = team;
    difficulty_ = difficulty;
    wp_ = get_weapon_profile(weapon_set_id);
    state_ = BotState::PaintTurf;
    role_ = TeamRole::TurfPainter;
    current_aim_ = (team == 0) ? Vec3{0.0f, 0.0f, -1.0f} : Vec3{0.0f, 0.0f, 1.0f};
    smooth_move_ = {0.0f, 0.0f, 0.0f};
    path_.clear();
    path_idx_ = 0;
    cached_goal_node_ = -1;
    last_path_frame_ = 0;
    fire_phase_frames_ = 0;
    sub_cooldown_frames_ = 90 + (slot * 23);
    special_cooldown_frames_ = 45;
    sweep_phase_ = slot * 19;
    strafe_sign_ = (slot % 2 == 0) ? 1 : -1;
    strafe_flip_frames_ = 55;
    jump_cooldown_frames_ = 0;
    prev_alive_ = false;
    has_entered_match_ = false;
    spawn_superjump_check_frames_ = 0;
    wall_climb_frames_ = 0;
    swim_commit_frames_ = 0;
    ink_swim_cycle_ = slot * 11;
    ambush_frames_ = 0;
    puddle_paint_frames_ = 0;
    last_death_pos_ = {};
    death_avoid_frames_ = 0;
    has_progress_pos_ = false;
    stalled_frames_ = 0;
    anchor_frames_ = 0;
    unstuck_frames_ = 0;
    detour_frames_ = 0;
    blacklisted_node_ = -1;
    blacklist_frames_ = 0;
    unstuck_tier_ = 0;
    unstuck_count_ = 0;
    rng_ = 0x9E3779B9u ^ match_seed ^ static_cast<uint32_t>(slot * 0x45D9F3Bu + weapon_set_id * 17u);
    if (rng_ == 0u) rng_ = 0x51A79E37u;

    aggression_bias_ = 0.88f + static_cast<float>(next_rng() % 28u) * 0.01f;
    caution_bias_ = 0.88f + static_cast<float>(next_rng() % 28u) * 0.01f;
    world_path_.clear();
    world_path_idx_ = 0;
    cached_world_goal_ = {};
    last_world_path_frame_ = 0;
    prev_damage_ = 0.0f;
    hit_alert_frames_ = 0;
    has_hit_alert_dir_ = false;
    hit_alert_dir_ = {0.0f, 0.0f, 1.0f};
}

void BotBrain::set_difficulty(Difficulty diff) {
    difficulty_ = diff;
}

uint32_t BotBrain::next_rng() {
    rng_ ^= rng_ << 13u;
    rng_ ^= rng_ >> 17u;
    rng_ ^= rng_ << 5u;
    return rng_;
}

Vec3 BotBrain::choose_detour_direction(const PlayerObservation& me, const StageNavigator& nav,
                                       const Vec3& blocked_dir) const {
    const Vec3 fwd = (blocked_dir.length_xz() > 0.05f) ? blocked_dir.normalized_xz() : current_aim_.normalized_xz();
    const float ws = std::max(1.0f, nav.world_scale());
    const Vec3 to_clear =
        (me.pos.dist_xz(last_clear_pos_) > 1.5f * ws)
            ? (last_clear_pos_ - me.pos).normalized_xz()
            : Vec3{-fwd.z * static_cast<float>(strafe_sign_), 0.0f, fwd.x * static_cast<float>(strafe_sign_)};
    const Vec3 to_arena = (nav.stage_center() - me.pos).normalized_xz(fwd);
    const StageCollisionMesh* kcl = nav.collision_mesh();
    const bool has_kcl = (kcl && kcl->is_loaded());
    const float step1 = has_kcl ? ((ws > 2.5f) ? 20.0f : 2.5f) : (2.5f * ws);
    const float step2 = has_kcl ? ((ws > 2.5f) ? 38.0f : 5.0f) : (5.0f * ws);

    constexpr float kAnglesDeg[6] = {85.0f, -85.0f, 125.0f, -125.0f, 155.0f, -155.0f};
    Vec3 best_dir{-fwd.z * static_cast<float>(strafe_sign_), 0.0f, fwd.x * static_cast<float>(strafe_sign_)};
    float best_score = -1e9f;
    for (float deg : kAnglesDeg) {
        const float rad = deg * kDegToRad;
        const float cs = std::cos(rad);
        const float sn = std::sin(rad);
        const Vec3 cand{fwd.x * cs - fwd.z * sn, 0.0f, fwd.x * sn + fwd.z * cs};
        const Vec3 p1 = me.pos + cand * step1;
        const Vec3 p2 = me.pos + cand * step2;
        float score = -nav.obstacle_penalty(p1) * 3.0f - nav.obstacle_penalty(p2) * 2.0f;
        if (!nav.is_safe_step(me.pos, p1) || nav.is_hazard_pos(p1)) score -= 8.0f;
        if (!nav.is_safe_step(me.pos, p2) || nav.is_hazard_pos(p2)) score -= 4.0f;
        if (has_kcl && kcl->probe_wall(me.pos, cand, step1)) {
            score -= 5.0f;
        }
        score += dot_xz(cand, to_clear) * 0.85f + dot_xz(cand, to_arena) * 0.25f;
        if (score > best_score) {
            best_score = score;
            best_dir = cand;
        }
    }
    return best_dir.normalized_xz();
}

void BotBrain::update_unstuck_detector(const PlayerObservation& me, const BotSenseSnapshot& /*sense*/,
                                       const TeamDirective& directive, StageNavigator& nav, float /*dt*/) {
    if (!me.alive || me.superjumping) {
        stalled_frames_ = 0;
        unstuck_frames_ = 0;
        detour_frames_ = 0;
        has_progress_pos_ = false;
        return;
    }

    if (!has_progress_pos_) {
        last_progress_pos_ = me.pos;
        anchor_progress_pos_ = me.pos;
        last_clear_pos_ = me.pos;
        anchor_frames_ = 0;
        has_progress_pos_ = true;
        return;
    }

    const float ws = std::max(1.0f, nav.world_scale());
    const float obj_d = me.pos.dist_xz(directive.objective_pos);
    const bool near_zone_sweep = is_in_splat_zone_box(me.pos, directive, ws, 2.5f);
    const bool near_tower_ride =
        (nav.rule() == BattleRule::TowerControl && directive.ride_or_escort_objective && obj_d < 5.0f * ws);
    const bool near_barrier_pop = directive.pop_rainmaker_barrier && obj_d < 15.0f * ws;
    const bool active_wall_climb = (wall_climb_frames_ > 0 && wall_climb_frames_ < 95);
    const bool intentional_local =
        (state_ == BotState::EngageEnemy || state_ == BotState::RefillInk || state_ == BotState::AmbushHide ||
         near_zone_sweep || near_tower_ride || near_barrier_pop || active_wall_climb);

    bool trigger_detour = false;
    if (!intentional_local && state_ != BotState::SuperJump) {
        const float min_progress = 0.35f * ws;
        if (me.pos.dist_xz(last_progress_pos_) > min_progress ||
            std::abs(me.pos.y - last_progress_pos_.y) > min_progress) {
            last_progress_pos_ = me.pos;
            stalled_frames_ = 0;
            if (unstuck_frames_ == 0 && detour_frames_ == 0) {
                last_clear_pos_ = me.pos;
            }
        } else if (smooth_move_.length_xz() > 0.15f) {
            ++stalled_frames_;
        }

        if (++anchor_frames_ >= 105) {
            const float net_disp = me.pos.dist_xz(anchor_progress_pos_);
            anchor_progress_pos_ = me.pos;
            anchor_frames_ = 0;
            if (net_disp < 1.4f * ws && unstuck_frames_ == 0) {
                trigger_detour = true;
            }
        }
    } else {
        stalled_frames_ = 0;
        anchor_frames_ = 0;
        last_progress_pos_ = me.pos;
        anchor_progress_pos_ = me.pos;
    }

    if (nav.is_hazard_pos(me.pos)) {
        trigger_detour = (unstuck_frames_ == 0);
    } else if (stalled_frames_ >= 38 && unstuck_frames_ == 0 && !intentional_local) {
        trigger_detour = true;
    }

    if (trigger_detour) {
        const Vec3 blocked_fwd =
            (smooth_move_.length_xz() > 0.1f) ? smooth_move_.normalized_xz() : current_aim_.normalized_xz();
        nav.record_obstacle(me.pos + blocked_fwd * (1.8f * ws));
        detour_dir_ = choose_detour_direction(me, nav, blocked_fwd);
        unstuck_tier_ = (unstuck_tier_ + 1) % 3;
        detour_frames_ = (ws > 2.5f) ? (42 + unstuck_tier_ * 14) : (26 + unstuck_tier_ * 6);
        unstuck_frames_ = detour_frames_;
        stalled_frames_ = 0;
        last_progress_pos_ = me.pos;
        ++unstuck_count_;
        strafe_sign_ = -strafe_sign_;
        const bool keep_live_ranked_goal = (nav.rule() != BattleRule::TurfWar && directive.has_live_objective_pos);
        if (cached_goal_node_ >= 0 && !keep_live_ranked_goal) {
            blacklisted_node_ = cached_goal_node_;
            blacklist_frames_ = 180;
            cached_goal_node_ = -1;
        }
        path_.clear();
        world_path_.clear();
        world_path_idx_ = 0;
    } else if (unstuck_frames_ > 0) {
        --unstuck_frames_;
        if (detour_frames_ > 0) --detour_frames_;
    }
}

int BotBrain::choose_superjump_slot(const PlayerObservation& me, const std::array<PlayerObservation, 8>& obs,
                                    const StageNavigator& nav, const DifficultyProfile& profile,
                                    const TeamDirective& directive) {
    if (profile.superjump_skill < 0.25f) {
        return -1; // Easy bots walk and paint out of spawn rather than coordinated jumps
    }

    const float ws = std::max(1.0f, nav.world_scale());
    const bool has_panic_special =
        me.special_ready && (wp_.special == SpecialWeaponKind::Bubbler || wp_.special == SpecialWeaponKind::Kraken);
    const float danger_radius = (profile.superjump_skill > 0.65f) ? (has_panic_special ? 9.0f : 14.0f) : 9.0f;

    int best_slot = -1;
    float best_score = 0.25f;
    for (int s = 0; s < 8; ++s) {
        const auto& ally = obs[static_cast<size_t>(s)];
        if (!ally.valid || ally.team != team_ || s == slot_ || !ally.alive || ally.superjumping) continue;
        const float dist_from_me = me.pos.dist_xz(ally.pos);
        if (dist_from_me < 24.0f * ws) continue;
        if (ally.damage > 42.0f && profile.superjump_skill > 0.55f) continue;

        float nearest_enemy = 1e6f;
        for (int e = 0; e < 8; ++e) {
            const auto& en = obs[static_cast<size_t>(e)];
            if (!en.valid || en.team == team_ || !en.alive) continue;
            nearest_enemy = std::min(nearest_enemy, ally.pos.dist(en.pos));
        }

        if (nearest_enemy < danger_radius * ws && profile.superjump_skill > 0.60f) {
            continue; // Unsafe campable landing spot
        }
        if (ally.firing && nearest_enemy < 15.0f * ws && profile.superjump_skill > 0.65f) {
            continue; // Ally actively under fire
        }

        const float safety = std::min(nearest_enemy / (20.0f * ws), 1.6f);
        float obj_bonus = 0.0f;
        if (directive.has_live_objective_pos && ally.pos.dist_xz(directive.objective_pos) < 16.0f * ws) {
            obj_bonus = 0.45f;
        }
        const float score =
            ((dist_from_me / ws) * 0.03f) + safety * profile.superjump_skill + obj_bonus - (ally.damage * 0.012f);
        if (score > best_score) {
            best_score = score;
            best_slot = s;
        }
    }
    return best_slot;
}

BotState BotBrain::choose_state(const PlayerObservation& me, const std::array<PlayerObservation, 8>& obs,
                                const BotSenseSnapshot& sense, const TeamDirective& directive,
                                const StageNavigator& nav, const DifficultyProfile& profile) {
    const float ws = std::max(1.0f, nav.world_scale());
    if (unstuck_frames_ > 0) {
        return BotState::Unstuck;
    }

    // Consider Super Jump briefly right after spawning/respawning
    if (spawn_superjump_check_frames_ > 0) {
        if (choose_superjump_slot(me, obs, nav, profile, directive) >= 0 &&
            (next_rng() % 100u) < static_cast<uint32_t>(profile.superjump_skill * 70.0f)) {
            return BotState::SuperJump;
        }
    }

    // Pre-engagement and critical low-ink gating: refill in ink rather than pushing dry (never stall active specials)!
    if (!me.special_active) {
        const float refill_resume_target = weapon_needs_charge(wp_) ? 0.80f : 0.78f;
        const float low_ink_trig =
            (cur_learned_ && cur_imit_w_ > 0.01f)
                ? std::clamp(0.22f * (1.0f - cur_imit_w_) + cur_learned_->learned_refill_ink_thresh * cur_imit_w_, 0.16f,
                             0.42f)
                : 0.22f;
        if (state_ == BotState::RefillInk && me.ink_norm < refill_resume_target) {
            return BotState::RefillInk;
        }
        if (me.ink_norm < low_ink_trig &&
            !(sense.visible_enemy_slot >= 0 && sense.threat_dist < 4.5f * ws && me.ink_norm >= 0.08f)) {
            return BotState::RefillInk;
        }
        if (me.ink_norm < wp_.min_engage_ink && state_ != BotState::EngageEnemy &&
            !(sense.visible_enemy_slot >= 0 && sense.threat_dist < 5.0f * ws && me.ink_norm >= 0.08f)) {
            return BotState::RefillInk;
        }
    }

    // Critical damage OR outnumbered 1v2+ disengage -> tactical retreat & ink swim heal
    // Chargers play tighter backline survival to avoid dropping anchor presence.
    const float class_retreat_mult = (wp_.wclass == WeaponClass::Charger) ? 0.82f : 1.0f;
    const float retreat_cap = profile.retreat_damage_thresh * caution_bias_ * class_retreat_mult;
    const bool outnumbered_danger = (sense.nearby_enemies_count >= 2 && sense.nearby_allies_count == 0 &&
                                     me.damage >= 28.0f && profile.cover_strafe_skill >= 0.50f);
    if ((me.damage >= retreat_cap || outnumbered_danger) && !me.special_active) {
        return BotState::RetreatHeal;
    }

    // Kit-aware special trigger
    if (me.special_ready && !me.special_active && special_cooldown_frames_ <= 0 &&
        should_use_special(
            me, (sense.visible_enemy_slot >= 0) ? &obs[static_cast<size_t>(sense.visible_enemy_slot)] : nullptr, sense,
            directive, nav, profile)) {
        return BotState::UseSpecial;
    }

    // Rainmaker carrier ignores minor distractions and pushes the pedestal cleanly unless forced into close self-defense
    if (directive.is_rainmaker_carrier) {
        return BotState::AdvanceObjective;
    }

    const InkSample eff_foot = effective_underfoot(sense);

    // Shark / Ambush wait in friendly ink for Rollers/Brushes/short-range flankers
    if (wp_.prefers_ambush && difficulty_ != Difficulty::Easy && !sense.standing_on_grate &&
        eff_foot == InkSample::Friendly && me.damage < 20.0f && sense.visible_enemy_slot >= 0 &&
        !sense.enemy_aiming_at_me && sense.threat_dist > 7.5f * ws && sense.threat_dist < 17.5f * ws &&
        ambush_frames_ < 90) {
        return BotState::AmbushHide;
    }

    // Teammate distress assist or Wingman / Rally follow
    if (directive.assist_ally_slot >= 0 && sense.visible_enemy_slot < 0 && profile.teamwork_weight >= 0.45f) {
        return BotState::AssistTeammate;
    }
    if (directive.follow_ally_slot >= 0 && directive.follow_ally_slot < 8 && sense.visible_enemy_slot < 0) {
        const auto& follow_ally = obs[static_cast<size_t>(directive.follow_ally_slot)];
        if (follow_ally.valid && follow_ally.alive) {
            const float follow_d = me.pos.dist_xz(follow_ally.pos);
            const float min_follow_d = directive.rally_to_ally ? (6.5f * ws) : (11.0f * ws);
            if (directive.rally_to_ally || follow_d > min_follow_d) {
                return BotState::AssistTeammate;
            }
        }
    }

    // Engage visible enemy inside weapon tactical reach (floor imit_agg at 0.95 so bots stay assertive in mid)
    float imit_agg = (cur_learned_ && cur_imit_w_ > 0.01f)
                         ? std::clamp(1.0f * (1.0f - cur_imit_w_) + cur_learned_->learned_aggression * cur_imit_w_,
                                      0.95f, 1.45f)
                         : 1.0f;
    if (wp_.wclass == WeaponClass::Charger) {
        imit_agg *= 0.90f;
    }
    if (sense.visible_enemy_slot >= 0) {
        const auto& enemy = obs[static_cast<size_t>(sense.visible_enemy_slot)];
        const float role_agg = (role_ == TeamRole::MidSkirmisher) ? 1.15f : 1.0f;
        const bool hunt_kill =
            (enemy.damage >= 35.0f) || (directive.focus_enemy_slot == sense.visible_enemy_slot);
        const float hunt_mult = hunt_kill ? 1.20f : 1.0f;
        float engage_cap = wp_.effective_range * ws * (1.24f + 0.18f * profile.cover_strafe_skill) *
                           aggression_bias_ * imit_agg * role_agg * hunt_mult;
        if (me.special_active && wp_.special == SpecialWeaponKind::Inkzooka) {
            engage_cap = std::max(engage_cap, 42.0f * ws);
        }
        if (sense.threat_dist <= engage_cap) {
            if (role_ == TeamRole::Flanker && sense.threat_dist > wp_.preferred_max_dist * ws * 1.05f &&
                (wp_.wclass == WeaponClass::Roller || wp_.wclass == WeaponClass::Brush) &&
                eff_foot == InkSample::Friendly && !(me.special_active && wp_.special == SpecialWeaponKind::Kraken)) {
                return BotState::FlankEnemy;
            }
            return BotState::EngageEnemy;
        }
    }

    // Corner-peek / follow up on recently spotted enemy who ducked behind cover
    if (sense.last_known_enemy_slot >= 0 && (sense.has_peek_pos || sense.target_behind_low_cover) &&
        me.ink_norm >= wp_.min_engage_ink) {
        return BotState::EngageEnemy;
    }

    // Leave enclosed spawn pad cleanly via forward exit before fanning out
    const int spawn_idx = (team_ == 0) ? 0 : 18;
    const bool near_spawn_pad =
        (!nav.nodes().empty() && spawn_idx < static_cast<int>(nav.nodes().size()) &&
         me.pos.dist_xz(nav.nodes()[static_cast<size_t>(spawn_idx)].pos) < 0.24f * nav.half_len());

    // Keep MidSkirmisher & Flanker committed to their roles instead of hijacking everyone into PaintTurf!
    const float paint_r = weapon_paint_rating(wp_);
    if (!near_spawn_pad && nav.rule() == BattleRule::TurfWar &&
        (role_ == TeamRole::TurfPainter ||
         (cur_match_progress_ > 0.75f && paint_r >= 0.85f && role_ != TeamRole::MidSkirmisher &&
          role_ != TeamRole::Flanker))) {
        return BotState::PaintTurf;
    }
    return BotState::AdvanceObjective;
}

Vec3 BotBrain::compute_aim_direction(const PlayerObservation& me, const PlayerObservation* target, const Vec3& move_dir,
                                     const BotSenseSnapshot& sense, const TeamDirective& directive,
                                     const StageNavigator& nav, const DifficultyProfile& profile, float dt) {
    Vec3 desired = current_aim_;
    const float ws = std::max(1.0f, nav.world_scale());
    const InkSample eff_foot = effective_underfoot(sense);
    const bool near_zone_sweep = is_in_splat_zone_box(me.pos, directive, ws, 2.5f);

    if (state_ == BotState::RefillInk && eff_foot != InkSample::Friendly && !sense.standing_on_grate) {
        // Ink feet directly downward so the bot creates a friendly puddle to submerge and refill in
        const Vec3 fwd = (move_dir.length_xz() > 0.10f) ? move_dir.normalized_xz() : current_aim_.normalized_xz();
        desired = Vec3{fwd.x * 0.45f, -0.88f, fwd.z * 0.45f}.normalized();
    } else if (directive.pop_rainmaker_barrier && state_ == BotState::AdvanceObjective && !target &&
               me.pos.dist_xz(directive.objective_pos) < wp_.effective_range * ws * 1.25f) {
        const Vec3 barrier_center{directive.objective_pos.x, directive.objective_pos.y + ((ws > 2.5f) ? 12.0f : 1.5f),
                                  directive.objective_pos.z};
        desired = (barrier_center - me.pos).normalized(current_aim_);
    } else if (target && (state_ == BotState::EngageEnemy || state_ == BotState::AssistTeammate ||
                          state_ == BotState::UseSpecial || state_ == BotState::AmbushHide)) {
        const Vec3 to_t = target->pos - me.pos;
        const float dist = to_t.length();
        const float travel_time = dist / std::max(wp_.projectile_speed * ws, 18.0f * ws);
        Vec3 predicted = target->pos + target->vel * (travel_time * profile.target_lead_factor);

        // Chest-height target + ballistic gravity arc compensation (+ extra loft when Sloshing over cover/high ground!)
        float chest_lift = (wp_.wclass == WeaponClass::Charger) ? (0.45f * ws) : (0.75f * ws);
        float arc_lift = dist * wp_.gravity_arc + chest_lift;
        if (!sense.has_direct_los && wp_.can_arc_over_cover && sense.target_behind_low_cover) {
            arc_lift += (ws > 2.5f) ? 24.0f : 2.8f;
        } else if (wp_.wclass == WeaponClass::Slosher && sense.threat_has_height_adv) {
            arc_lift += (ws > 2.5f) ? 16.0f : 1.8f;
        }
        predicted.y += arc_lift;

        // Blaster splash corner-aim: aim beside the corner edge to detonate near hidden foe
        if (!sense.has_direct_los && wp_.splash_radius > 2.0f && sense.target_near_corner && sense.has_peek_pos) {
            const Vec3 corner_splash = lerp(predicted, sense.peek_pos, 0.55f);
            desired = (corner_splash - me.pos).normalized(current_aim_);
        } else {
            desired = (predicted - me.pos).normalized(current_aim_);
        }

        // Chargers on Hard briefly hide their laser off-target during the first 60% of charge
        if (wp_.wclass == WeaponClass::Charger && profile.cover_strafe_skill >= 0.75f &&
            state_ == BotState::EngageEnemy) {
            const int cycle = std::max(1, wp_.burst_hold_frames + wp_.burst_release_frames);
            const int ph = fire_phase_frames_ % cycle;
            if (ph < (wp_.burst_hold_frames * 3) / 5) {
                const float side_ang = 0.42f * static_cast<float>(strafe_sign_);
                const float cs = std::cos(side_ang);
                const float sn = std::sin(side_ang);
                desired = Vec3{desired.x * cs - desired.z * sn, desired.y - 0.12f, desired.x * sn + desired.z * cs}
                              .normalized();
            }
        }
    } else if (!target && state_ == BotState::EngageEnemy && sense.last_known_enemy_slot >= 0) {
        const Vec3 look_pt = (wp_.can_arc_over_cover && sense.target_behind_low_cover)
                                 ? (sense.last_known_enemy_pos + Vec3{0.0f, (ws > 2.5f) ? 24.0f : 2.8f, 0.0f})
                                 : (sense.last_known_enemy_pos + Vec3{0.0f, 0.75f * ws, 0.0f});
        desired = (look_pt - me.pos).normalized(current_aim_);
    } else if (!target && hit_alert_frames_ > 0 && has_hit_alert_dir_ && state_ != BotState::RetreatHeal) {
        desired = hit_alert_dir_;
    } else if (state_ == BotState::PaintTurf || near_zone_sweep) {
        Vec3 fwd = (move_dir.length_xz() > 0.15f) ? move_dir.normalized_xz()
                                                  : nav.alpha_to_bravo_dir() * (team_ == 0 ? 1.0f : -1.0f);
        float sweep_amp = 0.72f;
        if (state_ == BotState::PaintTurf && sense.has_unpainted_target &&
            sense.unpainted_target_dist <= wp_.effective_range * ws * 1.35f) {
            fwd = (sense.unpainted_ink_target - me.pos).normalized_xz(fwd);
            sweep_amp = 0.32f;
        }
        const float sweep = std::sin(static_cast<float>(sweep_phase_) * 0.085f) * sweep_amp;
        const Vec3 right{-fwd.z, 0.0f, fwd.x};
        float pitch_down = (wp_.wclass == WeaponClass::Roller || wp_.wclass == WeaponClass::Brush) ? -0.34f : -0.26f;
        if (cur_learned_ && cur_imit_w_ > 0.01f && wp_.wclass != WeaponClass::Roller &&
            wp_.wclass != WeaponClass::Brush) {
            pitch_down = pitch_down * (1.0f - cur_imit_w_) + cur_learned_->learned_paint_pitch * cur_imit_w_;
        }
        desired = (fwd + right * sweep + Vec3{0.0f, pitch_down, 0.0f}).normalized();
    } else if ((state_ == BotState::AdvanceObjective || state_ == BotState::FlankEnemy) &&
               (eff_foot != InkSample::Friendly || sense.ahead_short != InkSample::Friendly)) {
        Vec3 fwd = (move_dir.length_xz() > 0.15f) ? move_dir.normalized_xz() : current_aim_.normalized_xz();
        const float trail_sweep = std::sin(static_cast<float>(sweep_phase_) * 0.11f) * 0.28f;
        const Vec3 right{-fwd.z, 0.0f, fwd.x};
        desired = (fwd + right * trail_sweep + Vec3{0.0f, -0.25f, 0.0f}).normalized();
    } else {
        Vec3 fwd = (move_dir.length_xz() > 0.15f) ? move_dir.normalized_xz() : current_aim_.normalized_xz();
        desired = (fwd + Vec3{0.0f, -0.14f, 0.0f}).normalized();
    }

    // Organic jitter (reduced slightly while locking onto an enemy target or pouring feet puddle)
    if (profile.aim_jitter_deg > 0.05f && state_ != BotState::RefillInk) {
        const float jitter_scale = (target && state_ == BotState::EngageEnemy) ? 0.38f : 0.65f;
        const float jitter_rad = profile.aim_jitter_deg * kDegToRad;
        const float s1 = std::sin(static_cast<float>(sweep_phase_) * 0.17f + static_cast<float>(slot_));
        const float yaw_off = s1 * jitter_rad * jitter_scale;
        const float cs = std::cos(yaw_off);
        const float sn = std::sin(yaw_off);
        desired = Vec3{desired.x * cs - desired.z * sn, desired.y, desired.x * sn + desired.z * cs}.normalized();
    }

    const float max_slew_rad = profile.aim_slew_deg_per_sec * 1.18f * kDegToRad * std::max(dt, 1.0f / 120.0f);
    current_aim_ = rotate_direction_toward(current_aim_, desired, max_slew_rad);
    return current_aim_;
}

bool BotBrain::should_fire_weapon(const PlayerObservation& me, const PlayerObservation* target,
                                  const BotSenseSnapshot& sense, const TeamDirective& directive,
                                  const StageNavigator& nav, const DifficultyProfile& profile) {
    if (!me.alive) return false;
    if (state_ == BotState::RetreatHeal || state_ == BotState::SuperJump || state_ == BotState::AmbushHide) {
        return false;
    }

    const InkSample eff_foot = effective_underfoot(sense);
    // When refilling on dry/enemy floor, squirt a small puddle under feet first so bot can submerge and refill!
    if (state_ == BotState::RefillInk) {
        const int puddle_burst = weapon_needs_charge(wp_) ? 8 : 12;
        if (eff_foot != InkSample::Friendly && !sense.standing_on_grate && me.ink_norm >= 0.12f &&
            puddle_paint_frames_ < puddle_burst) {
            return true;
        }
        return false;
    }

    if (me.ink_norm < 0.04f) return false;

    const float ws = std::max(1.0f, nav.world_scale());
    const int cycle = std::max(1, wp_.burst_hold_frames + wp_.burst_release_frames);
    const int ph = fire_phase_frames_ % cycle;

    // Rainmaker carrier: 44f charge -> 12f clean release (fire without squid-cancel) -> 14f ink swim push
    if (directive.is_rainmaker_carrier) {
        return (fire_phase_frames_ % 70) < 44;
    }

    // Rainmaker dropped on ground: step straight onto pickup cleanly
    if (directive.pickup_rainmaker && me.pos.dist_xz(directive.objective_pos) < 2.8f * ws) {
        return false;
    }

    // Rainmaker barrier popping outside enemy engagement
    if (directive.pop_rainmaker_barrier && state_ == BotState::AdvanceObjective &&
        me.pos.dist_xz(directive.objective_pos) < wp_.effective_range * ws * 1.25f) {
        if (wp_.wclass == WeaponClass::Charger || wp_.wclass == WeaponClass::Splatling) {
            return ph < wp_.burst_hold_frames;
        }
        return (wp_.wclass == WeaponClass::Shooter) ? true : (ph < wp_.burst_hold_frames);
    }

    if (state_ == BotState::EngageEnemy) {
        const bool can_shoot_this_target =
            sense.has_direct_los || (wp_.can_arc_over_cover && sense.target_behind_low_cover) ||
            (wp_.splash_radius > 2.0f && (sense.target_near_corner || sense.target_behind_low_cover));

        // Chargers: hold trigger to charge (even while behind cover!), release (`false`) on clear aligned LOS
        if (wp_.wclass == WeaponClass::Charger) {
            if (!target) return false;
            const bool close_rush = (sense.threat_dist < wp_.preferred_min_dist * ws * 0.72f);
            const int eff_hold = close_rush ? std::min(14, wp_.burst_hold_frames) : wp_.burst_hold_frames;
            const int eff_ph = fire_phase_frames_ % std::max(1, eff_hold + wp_.burst_release_frames);
            if (eff_ph < eff_hold) return true;
            const Vec3 to_t = (target->pos - me.pos).normalized_xz();
            const bool aligned =
                dot_xz(current_aim_.normalized_xz(), to_t) > (0.94f - (1.0f - profile.target_lead_factor) * 0.12f);
            if (sense.has_direct_los && aligned) {
                return false; // Snap shot!
            }
            return true; // Hold charge while peeking/aligning
        }

        // Splatlings: spin up behind cover (`ph < burst_hold_frames`), release triggers barrage during open LOS
        if (wp_.wclass == WeaponClass::Splatling) {
            return ph < wp_.burst_hold_frames;
        }

        // Strict anti-wall-shoot gate for direct-fire & flick weapons
        if (!can_shoot_this_target) {
            return false;
        }
        if (wp_.wclass == WeaponClass::Shooter) return true;
        return ph < wp_.burst_hold_frames;
    }

    // Painting Splat Zones or Turf War ground: never waste ink spraying already-painted friendly areas
    const bool near_zone_sweep = is_in_splat_zone_box(me.pos, directive, ws, 2.5f);
    const bool unpainted_in_reach =
        (eff_foot != InkSample::Friendly) || (sense.ahead_short != InkSample::Friendly) ||
        (sense.has_unpainted_target && sense.unpainted_target_dist <= wp_.effective_range * ws * 1.15f);
    if (state_ == BotState::PaintTurf || near_zone_sweep) {
        if (state_ == BotState::PaintTurf && !directive.paint_zone_interior && !unpainted_in_reach) {
            return false;
        }
        if (near_zone_sweep && !directive.paint_zone_interior && !unpainted_in_reach) {
            return false;
        }
        if (wp_.wclass == WeaponClass::Charger || wp_.wclass == WeaponClass::Splatling) {
            return (fire_phase_frames_ % 28) < 22;
        }
        if (wp_.wclass == WeaponClass::Shooter) return true;
        if (wp_.wclass == WeaponClass::Roller) {
            // Safe open turf: hold ZR to roll wide paths; contested zones/nearby threats: horizontal flick cycles!
            if (!near_zone_sweep && !directive.paint_zone_interior && sense.nearby_enemies_count == 0) {
                return true;
            }
            return ph < wp_.burst_hold_frames;
        }
        return ph < wp_.burst_hold_frames;
    }

    if (state_ == BotState::AdvanceObjective || state_ == BotState::FlankEnemy || state_ == BotState::Unstuck ||
        state_ == BotState::RetreatHeal) {
        // Brushes hold ZR to brush-sprint across non-friendly ink when flanking, pushing, or escaping enemy ink
        const bool need_escape_sprint = (state_ == BotState::RetreatHeal) ? (eff_foot != InkSample::Friendly) :
                                        (eff_foot != InkSample::Friendly || sense.ahead_short != InkSample::Friendly);
        if (wp_.wclass == WeaponClass::Brush && state_ != BotState::Unstuck && need_escape_sprint &&
            me.ink_norm >= 0.20f) {
            return true;
        }
        if (state_ == BotState::RetreatHeal) {
            return false;
        }
        // Real paint-then-swim: never silently walk over unpainted or enemy ground!
        if (eff_foot != InkSample::Friendly) {
            if (wp_.wclass == WeaponClass::Charger || wp_.wclass == WeaponClass::Splatling) {
                return (fire_phase_frames_ % 26) < 20;
            }
            return (wp_.wclass == WeaponClass::Shooter) ? true : (ph < wp_.burst_hold_frames);
        }
        if (swim_commit_frames_ > 0 && state_ != BotState::Unstuck) {
            return false;
        }
        if (sense.ahead_short != InkSample::Friendly) {
            if (state_ == BotState::Unstuck) {
                return ph < wp_.burst_hold_frames;
            }
            return (wp_.wclass == WeaponClass::Roller) ? (ph < wp_.burst_hold_frames) : ((ink_swim_cycle_ % 30) < 22);
        }
        return false;
    }
    return false;
}

bool BotBrain::should_use_sub(const PlayerObservation& me, const PlayerObservation* target,
                              const BotSenseSnapshot& sense, const TeamDirective& directive, const StageNavigator& nav,
                              const DifficultyProfile& profile) {
    if (!me.alive || sub_cooldown_frames_ > 0) return false;
    if (state_ == BotState::RefillInk || state_ == BotState::AmbushHide) return false;
    if (me.special_active && wp_.special != SpecialWeaponKind::BombRush) return false;

    const float ws = std::max(1.0f, nav.world_scale());
    const InkSample eff_foot = effective_underfoot(sense);
    const bool near_zone = is_in_splat_zone_box(me.pos, directive, ws, 2.5f);

    // Bomb Rush grants unlimited zero-ink sub throws while active
    if (me.special_active && wp_.special == SpecialWeaponKind::BombRush) {
        return (target != nullptr) || directive.paint_zone_interior || directive.pop_rainmaker_barrier || near_zone ||
               (eff_foot != InkSample::Friendly);
    }

    // Burst Bomb emergency enemy-ink escape feet-splat even while retreating
    if (state_ == BotState::RetreatHeal) {
        return (wp_.sub == SubWeaponKind::BurstBomb && eff_foot == InkSample::Enemy && me.ink_norm >= 0.45f);
    }

    // Enforce exact ink cost + remaining combat reserve so a sub throw never drains the tank empty
    const float min_ink_for_sub = sub_weapon_ink_cost(wp_.sub) + wp_.min_engage_ink * 0.75f;
    if (me.ink_norm < min_ink_for_sub) return false;

    const float team_sign = (team_ == 0) ? 1.0f : -1.0f;
    const float rel_u =
        dot_xz(me.pos - nav.stage_center(), nav.alpha_to_bravo_dir()) * team_sign / std::max(1.0f, nav.half_len());

    if (wp_.sub == SubWeaponKind::Sprinkler) {
        const bool want_paint = (eff_foot == InkSample::Neutral) || directive.paint_zone_interior ||
                                (role_ == TeamRole::TurfPainter && cur_match_progress_ < 0.35f && rel_u < 0.1f);
        return want_paint && profile.sub_usage_skill >= 0.40f;
    }
    if (wp_.sub == SubWeaponKind::Beakon) {
        return !target && eff_foot == InkSample::Friendly && rel_u > -0.35f && rel_u < 0.55f &&
               profile.sub_usage_skill >= 0.45f && (next_rng() % 16u) == 0u;
    }
    if (wp_.sub == SubWeaponKind::TimerTrap) {
        const bool trap_spot = directive.paint_zone_interior || directive.protect_zone ||
                               directive.ride_or_escort_objective || (std::abs(rel_u) < 0.45f);
        return eff_foot == InkSample::Friendly && trap_spot && profile.sub_usage_skill >= 0.40f &&
               (next_rng() % 18u) == 0u;
    }
    if (wp_.sub == SubWeaponKind::SplashWall) {
        const bool block_duel = target && sense.has_direct_los && sense.enemy_aiming_at_me &&
                                sense.threat_dist >= 6.0f * ws && sense.threat_dist <= 20.0f * ws;
        const bool hold_point = (directive.hold_choke_ahead || directive.protect_zone) && target &&
                                sense.threat_dist >= 6.0f * ws && sense.threat_dist <= 22.0f * ws;
        return (block_duel || hold_point) && profile.sub_usage_skill >= 0.40f;
    }
    if (wp_.sub == SubWeaponKind::Seeker) {
        if (!target || !sense.has_direct_los) return false;
        if (sense.threat_dist < 8.0f * ws || sense.threat_dist > 24.0f * ws) return false;
        if (std::abs(target->pos.y - me.pos.y) >= 3.0f * ws) return false;
        return (next_rng() % 100u) < static_cast<uint32_t>(20.0f + profile.sub_usage_skill * 32.0f);
    }
    if (directive.pop_rainmaker_barrier && me.pos.dist_xz(directive.objective_pos) < 18.0f * ws &&
        wp_.sub != SubWeaponKind::PointSensor) {
        return profile.sub_usage_skill >= 0.40f;
    }
    if (wp_.sub == SubWeaponKind::SuctionBomb &&
        (directive.paint_zone_interior || directive.protect_zone || directive.ride_or_escort_objective) &&
        me.pos.dist_xz(directive.objective_pos) >= 7.0f * ws &&
        me.pos.dist_xz(directive.objective_pos) <= 22.0f * ws) {
        return (next_rng() % 100u) < static_cast<uint32_t>(18.0f + profile.sub_usage_skill * 30.0f);
    }
    if (wp_.sub == SubWeaponKind::PointSensor &&
        (sense.last_known_enemy_slot >= 0 || (target && !sense.has_direct_los)) && sense.threat_dist <= 26.0f * ws) {
        return (next_rng() % 100u) < static_cast<uint32_t>(22.0f + profile.sub_usage_skill * 35.0f);
    }
    if (wp_.sub == SubWeaponKind::Disruptor && target && sense.threat_dist >= 6.0f * ws &&
        sense.threat_dist <= 18.0f * ws) {
        const uint32_t chance =
            static_cast<uint32_t>((target->damage < 40.0f ? 28.0f : 14.0f) + profile.sub_usage_skill * 24.0f);
        return (next_rng() % 100u) < chance;
    }
    if (wp_.sub == SubWeaponKind::BurstBomb && target && sense.threat_dist >= 4.0f * ws &&
        sense.threat_dist <= 18.0f * ws) {
        const uint32_t chance =
            static_cast<uint32_t>((target->damage >= 30.0f ? 40.0f : 18.0f) + profile.sub_usage_skill * 28.0f);
        return (next_rng() % 100u) < chance;
    }
    if (!target && sense.last_known_enemy_slot >= 0 &&
        (wp_.sub == SubWeaponKind::SplatBomb || wp_.sub == SubWeaponKind::SuctionBomb ||
         wp_.sub == SubWeaponKind::BurstBomb)) {
        return (next_rng() % 100u) < static_cast<uint32_t>(profile.sub_usage_skill * 28.0f);
    }
    if (!target || sense.threat_dist > 22.0f * ws || sense.threat_dist < 5.0f * ws) return false;
    const uint32_t chance = static_cast<uint32_t>(profile.sub_usage_skill * 26.0f);
    return (next_rng() % 100u) < chance;
}

bool BotBrain::should_use_special(const PlayerObservation& me, const PlayerObservation* target,
                                  const BotSenseSnapshot& sense, const TeamDirective& directive,
                                  const StageNavigator& nav, const DifficultyProfile& profile) {
    if (!me.alive || !me.special_ready || me.special_active || special_cooldown_frames_ > 0) return false;
    if (wp_.special == SpecialWeaponKind::Inkstrike) return false; // Never trigger GamePad touch lock

    const float ws = std::max(1.0f, nav.world_scale());
    const bool emergency_tank_refill =
        (me.ink_norm < 0.25f && target != nullptr && sense.threat_dist < 18.0f * ws);

    if (wp_.special == SpecialWeaponKind::Bubbler || wp_.special == SpecialWeaponKind::Kraken) {
        if (emergency_tank_refill) return true;
        if (profile.special_timing_skill < 0.40f) {
            return (next_rng() % 20u) == 0u;
        }
        if (sense.nearby_enemies_count >= 2 && sense.threat_dist < 14.0f * ws) return true;
        return (me.damage > 30.0f && sense.threat_dist < 16.0f * ws) ||
               (sense.threat_dist < 9.5f * ws && target != nullptr);
    }

    if (wp_.special == SpecialWeaponKind::Echolocator) {
        if (emergency_tank_refill) return true;
        return sense.enemies_alive >= 2 && sense.allies_alive >= 1;
    }

    if (wp_.special == SpecialWeaponKind::BombRush) {
        if (emergency_tank_refill) return true;
        const bool hot_zone = directive.pop_rainmaker_barrier || directive.paint_zone_interior ||
                              (target != nullptr && sense.threat_dist < 26.0f * ws);
        return hot_zone &&
               ((next_rng() % 100u) < static_cast<uint32_t>(35.0f + profile.special_timing_skill * 55.0f));
    }

    if (wp_.special == SpecialWeaponKind::KillerWail) {
        // Killer Wail pierces all walls across the map: fire at tracked/hidden foes, anchors, or objectives!
        const bool tracked_enemy = (target != nullptr || sense.last_known_enemy_slot >= 0);
        const bool obj_pressure = (directive.pop_rainmaker_barrier || directive.paint_zone_interior ||
                                   directive.protect_zone || directive.ride_or_escort_objective) &&
                                  me.pos.dist_xz(directive.objective_pos) < 38.0f * ws;
        return (tracked_enemy || obj_pressure) &&
               ((next_rng() % 100u) < static_cast<uint32_t>(32.0f + profile.special_timing_skill * 58.0f));
    }

    // Inkzooka: requires open sightline (avoid blasting straight into a wall) or Rainmaker barrier
    const bool clear_shot = (target != nullptr && sense.has_direct_los && sense.threat_dist < 38.0f * ws);
    const bool obj_pressure = directive.pop_rainmaker_barrier && me.pos.dist_xz(directive.objective_pos) < 28.0f * ws;
    return (clear_shot || obj_pressure) &&
           ((next_rng() % 100u) < static_cast<uint32_t>(30.0f + profile.special_timing_skill * 60.0f));
}

BotControlOutput BotBrain::tick(const std::array<PlayerObservation, 8>& obs, const BotSenseSnapshot& sense,
                                const TeamDirective& directive, StageNavigator& nav,
                                const std::vector<float>& crowd_penalties, float dt, uint32_t frame_num,
                                const LearnedPlaystyleModel* learned, float imitation_strength, float match_progress) {
    BotControlOutput out{};
    const PlayerObservation& me = obs[static_cast<size_t>(slot_)];
    const bool use_imit = (learned && learned->total_samples >= 200u && imitation_strength > 0.01f);
    cur_learned_ = use_imit ? learned : nullptr;
    cur_imit_w_ = use_imit ? std::clamp(imitation_strength, 0.0f, 1.0f) : 0.0f;
    cur_match_progress_ = std::clamp(match_progress, 0.0f, 1.0f);

    DifficultyProfile profile = profile_for(difficulty_);
    if (cur_learned_ && cur_imit_w_ > 0.01f) {
        profile.swim_usage_rate =
            std::clamp(profile.swim_usage_rate * (1.0f - cur_imit_w_) + cur_learned_->learned_swim_rate * cur_imit_w_,
                       0.20f, 0.95f);
        profile.retreat_damage_thresh = std::clamp(profile.retreat_damage_thresh * (1.0f - cur_imit_w_) +
                                                       cur_learned_->learned_retreat_damage_thresh * cur_imit_w_,
                                                   32.0f, 88.0f);
    }
    role_ = directive.role;

    if (sub_cooldown_frames_ > 0) --sub_cooldown_frames_;
    if (me.special_active && wp_.special == SpecialWeaponKind::BombRush && sub_cooldown_frames_ > 14) {
        sub_cooldown_frames_ = 0;
    }
    if (special_cooldown_frames_ > 0) --special_cooldown_frames_;
    if (jump_cooldown_frames_ > 0) --jump_cooldown_frames_;
    if (spawn_superjump_check_frames_ > 0) --spawn_superjump_check_frames_;
    if (swim_commit_frames_ > 0) --swim_commit_frames_;
    if (death_avoid_frames_ > 0) --death_avoid_frames_;
    if (blacklist_frames_ > 0 && --blacklist_frames_ <= 0) blacklisted_node_ = -1;
    ++fire_phase_frames_;
    ++sweep_phase_;
    ++ink_swim_cycle_;
    if (--strafe_flip_frames_ <= 0) {
        strafe_sign_ = -strafe_sign_;
        strafe_flip_frames_ = 55 + static_cast<int>(next_rng() % 55u);
    }

    if (!me.valid || !me.alive) {
        if (prev_alive_) {
            last_death_pos_ = me.pos;
            death_avoid_frames_ = 420; // Avoid marching blindly back into same ambush for 7s
        }
        prev_alive_ = false;
        wall_climb_frames_ = 0;
        swim_commit_frames_ = 0;
        ambush_frames_ = 0;
        detour_frames_ = 0;
        unstuck_frames_ = 0;
        prev_damage_ = 0.0f;
        hit_alert_frames_ = 0;
        has_hit_alert_dir_ = false;
        path_.clear();
        world_path_.clear();
        world_path_idx_ = 0;
        return out;
    }

    if (!prev_alive_ && me.alive) {
        prev_alive_ = true;
        prev_damage_ = me.damage;
        hit_alert_frames_ = 0;
        has_hit_alert_dir_ = false;
        if (!has_entered_match_) {
            has_entered_match_ = true;
            spawn_superjump_check_frames_ = (frame_num > 300u) ? 60 : 0;
        } else {
            spawn_superjump_check_frames_ = 60;
        }
    }

    if (hit_alert_frames_ > 0) --hit_alert_frames_;
    if (me.damage > prev_damage_ + 2.0f) {
        hit_alert_frames_ = 45;
    }
    prev_damage_ = me.damage;

    update_unstuck_detector(me, sense, directive, nav, dt);
    state_ = choose_state(me, obs, sense, directive, nav, profile);
    const InkSample eff_foot = effective_underfoot(sense);
    if (state_ == BotState::RefillInk) {
        if (eff_foot != InkSample::Friendly) {
            if (++puddle_paint_frames_ >= 65) {
                puddle_paint_frames_ = 0;
            }
        }
    } else {
        puddle_paint_frames_ = 0;
    }
    if (eff_foot != InkSample::Friendly) {
        swim_commit_frames_ = 0;
    }

    if (state_ == BotState::AmbushHide) {
        ++ambush_frames_;
    } else {
        ambush_frames_ = 0;
    }

    const float ws = std::max(1.0f, nav.world_scale());

    if (state_ == BotState::SuperJump) {
        const int sj_slot = choose_superjump_slot(me, obs, nav, profile, directive);
        if (sj_slot >= 0) {
            out.superjump_target_slot = sj_slot;
            spawn_superjump_check_frames_ = 0;
            return out;
        }
        state_ = BotState::PaintTurf;
    }

    const PlayerObservation* target = (sense.visible_enemy_slot >= 0 && sense.visible_enemy_slot < 8)
                                          ? &obs[static_cast<size_t>(sense.visible_enemy_slot)]
                                          : nullptr;

    has_hit_alert_dir_ = false;
    if (hit_alert_frames_ > 0 && !target && state_ != BotState::RetreatHeal) {
        float best_ed = 28.0f * ws;
        Vec3 best_dir = nav.alpha_to_bravo_dir() * ((team_ == 0) ? 1.0f : -1.0f);
        for (int s = 0; s < 8; ++s) {
            const auto& eo = obs[static_cast<size_t>(s)];
            if (!eo.valid || eo.team == team_ || !eo.alive) continue;
            const float d = me.pos.dist(eo.pos);
            if (d < best_ed) {
                best_ed = d;
                best_dir = (eo.pos - me.pos).normalized_xz(best_dir);
            }
        }
        hit_alert_dir_ = (best_dir + Vec3{0.0f, -0.08f, 0.0f}).normalized();
        has_hit_alert_dir_ = true;
    }

    // Ambush hide: stay submerged & motionless waiting to strike
    if (state_ == BotState::AmbushHide) {
        out.move_dir = {0.0f, 0.0f, 0.0f};
        out.aim_dir = compute_aim_direction(me, target, smooth_move_, sense, directive, nav, profile, dt);
        out.aim_pitch = std::asin(std::clamp(out.aim_dir.y, -0.85f, 0.85f));
        out.squid = !sense.standing_on_grate;
        out.shoot = false;
        return out;
    }

    // Determine desired movement destination
    Vec3 dest = directive.objective_pos;
    bool using_astar_nav = false;
    bool use_world_nav = false;
    Vec3 nav_goal = directive.objective_pos;
    bool roller_rush_close = false;
    const int home_node = (team_ == 0) ? 3 : 15;
    const Vec3 home_pos = (home_node < static_cast<int>(nav.nodes().size()))
                              ? nav.nodes()[static_cast<size_t>(home_node)].pos
                              : nav.stage_center();

    if (state_ == BotState::RefillInk) {
        dest = (eff_foot == InkSample::Friendly) ? me.pos : home_pos;
    } else if (state_ == BotState::RetreatHeal) {
        // Break LOS immediately behind cover if threatened, otherwise fall back toward friendly home node
        dest = (sense.has_cover_pos && sense.has_direct_los) ? sense.cover_pos : home_pos;
    } else if (state_ == BotState::AssistTeammate &&
               (directive.assist_ally_slot >= 0 || directive.follow_ally_slot >= 0)) {
        const int ally_s = (directive.follow_ally_slot >= 0) ? directive.follow_ally_slot : directive.assist_ally_slot;
        const auto& ally = obs[static_cast<size_t>(ally_s)];
        const Vec3 team_fwd = nav.alpha_to_bravo_dir() * ((team_ == 0) ? 1.0f : -1.0f);
        const Vec3 ally_fwd = ally.forward.normalized_xz(team_fwd);
        const Vec3 ally_side{-ally_fwd.z, 0.0f, ally_fwd.x};
        const float side_sign = ((slot_ & 1) != 0) ? 1.0f : -1.0f;
        const Vec3 ally_target =
            nav.clamp_safe_pos(ally.pos + ally_fwd * (4.5f * ws) + ally_side * (side_sign * 4.5f * ws));
        if (nav.has_kcl_navgrid() &&
            (me.pos.dist_xz(ally_target) > 7.5f * ws || !nav.is_kcl_segment_clear(me.pos, ally_target))) {
            using_astar_nav = true;
            use_world_nav = true;
            nav_goal = ally_target;
        } else {
            dest = ally_target;
        }
    } else if (state_ == BotState::EngageEnemy && target) {
        const Vec3 to_t = target->pos - me.pos;
        const float d = to_t.length_xz();
        const Vec3 fwd = to_t.normalized_xz();
        Vec3 side{-fwd.z * static_cast<float>(strafe_sign_), 0.0f, fwd.x * static_cast<float>(strafe_sign_)};
        if (nav.obstacle_penalty(me.pos + side * (2.5f * ws)) > 0.35f ||
            !nav.is_safe_step(me.pos, me.pos + side * (2.5f * ws))) {
            strafe_sign_ = -strafe_sign_;
            side = {-fwd.z * static_cast<float>(strafe_sign_), 0.0f, fwd.x * static_cast<float>(strafe_sign_)};
        }

        const int cycle = std::max(1, wp_.burst_hold_frames + wp_.burst_release_frames);
        const int ph = fire_phase_frames_ % cycle;
        const bool charging_cover = weapon_needs_charge(wp_) && ph < (wp_.burst_hold_frames * 3) / 4 &&
                                    sense.has_cover_pos && profile.cover_strafe_skill >= 0.50f;

        if (charging_cover) {
            dest = sense.cover_pos;
        } else if (me.special_active && wp_.special == SpecialWeaponKind::Kraken) {
            // Kraken charges straight onto enemies without retreating or respecting normal spacing
            dest = target->pos;
        } else if (!sense.has_direct_los && !(wp_.can_arc_over_cover && sense.target_behind_low_cover) &&
                   !(wp_.splash_radius > 2.0f && (sense.target_near_corner || sense.target_behind_low_cover)) &&
                   !(me.special_active && wp_.special == SpecialWeaponKind::KillerWail) &&
                   sense.has_peek_pos) {
            // Corner-peek step out to regain LOS instead of shooting into a solid wall
            dest = sense.peek_pos;
        } else if (wp_.wclass == WeaponClass::Blaster) {
            const float blast_min = wp_.effective_range * 0.68f * ws;
            const float blast_max = wp_.effective_range * 0.96f * ws;
            if (d < blast_min) {
                dest = me.pos - fwd * (7.0f * ws) + side * (5.5f * ws * profile.cover_strafe_skill);
            } else if (d > blast_max) {
                dest = target->pos + side * (3.5f * ws * profile.cover_strafe_skill);
            } else {
                dest = me.pos + side * (6.5f * ws * (0.30f + profile.cover_strafe_skill));
            }
        } else if ((wp_.wclass == WeaponClass::Roller || wp_.wclass == WeaponClass::Brush) &&
                   d > wp_.preferred_max_dist * ws * 1.10f) {
            dest = target->pos;
            roller_rush_close = true;
        } else if (d < wp_.preferred_min_dist * ws) {
            dest = me.pos - fwd * (8.0f * ws) + side * (5.0f * ws * profile.cover_strafe_skill);
        } else if (d > wp_.preferred_max_dist * ws) {
            dest = target->pos + side * (4.0f * ws * profile.cover_strafe_skill);
        } else {
            dest = me.pos + side * (6.5f * ws * (0.25f + profile.cover_strafe_skill));
        }
    } else if (state_ == BotState::EngageEnemy && !target && sense.last_known_enemy_slot >= 0) {
        const Vec3 e_pt = sense.has_peek_pos ? sense.peek_pos : sense.last_known_enemy_pos;
        if (nav.has_kcl_navgrid() && (me.pos.dist_xz(e_pt) > 7.0f * ws || !nav.is_kcl_segment_clear(me.pos, e_pt))) {
            using_astar_nav = true;
            use_world_nav = true;
            nav_goal = e_pt;
        } else {
            dest = e_pt;
        }
    } else if (directive.pop_rainmaker_barrier && state_ == BotState::AdvanceObjective &&
               me.pos.dist_xz(directive.objective_pos) < 18.0f * ws) {
        // Hold angularly spread standoff around exploding Rainmaker shield while shooting it
        const float standoff = std::clamp(wp_.preferred_max_dist * ws * 0.72f, 7.5f * ws, 13.5f * ws);
        const float slot_ang = static_cast<float>(slot_ % 4) * 0.75f - 1.125f;
        const Vec3 home_dir = (home_pos - directive.objective_pos).normalized_xz();
        const float cs = std::cos(slot_ang);
        const float sn = std::sin(slot_ang);
        const Vec3 spread_dir{home_dir.x * cs - home_dir.z * sn, 0.0f, home_dir.x * sn + home_dir.z * cs};
        dest = directive.objective_pos + spread_dir * standoff;
    } else if (directive.should_regroup && state_ == BotState::AdvanceObjective && !directive.is_rainmaker_carrier &&
               me.pos.dist_xz(home_pos) > 14.0f * ws) {
        dest = home_pos;
    } else if (directive.has_live_objective_pos && state_ == BotState::AdvanceObjective &&
               me.pos.dist_xz(directive.objective_pos) < 24.0f * ws) {
        if (directive.paint_zone_interior && me.pos.dist_xz(directive.objective_pos) < 14.0f * ws) {
            const float ang = static_cast<float>(sweep_phase_) * 0.055f + static_cast<float>(slot_) * 1.57f;
            const float rx = std::clamp(directive.zone_half_extents.x * 0.52f, 2.5f * ws, 10.0f * ws);
            const float rz = std::clamp(directive.zone_half_extents.z * 0.52f, 2.5f * ws, 10.0f * ws);
            dest = directive.objective_pos + Vec3{std::cos(ang) * rx, 0.0f, std::sin(ang) * rz};
        } else if (directive.protect_zone && me.pos.dist_xz(directive.objective_pos) < 8.5f * ws) {
            const float ang = static_cast<float>(sweep_phase_) * 0.045f + static_cast<float>(slot_);
            dest = directive.objective_pos + Vec3{std::cos(ang) * 4.2f * ws, 0.0f, std::sin(ang) * 4.2f * ws};
        } else {
            dest = directive.objective_pos;
        }
    } else {
        using_astar_nav = true;
        std::vector<float> eff_crowd = crowd_penalties;
        if (eff_crowd.size() < nav.nodes().size()) {
            eff_crowd.resize(nav.nodes().size(), 0.0f);
        }
        if (blacklisted_node_ >= 0 && blacklisted_node_ < static_cast<int>(eff_crowd.size())) {
            eff_crowd[static_cast<size_t>(blacklisted_node_)] += 250.0f;
        }

        // Anti-feeding: penalize pathing straight through recent death position
        std::vector<float> danger_pen(nav.nodes().size(), 0.0f);
        if (death_avoid_frames_ > 0) {
            for (size_t ni = 0; ni < nav.nodes().size(); ++ni) {
                if (nav.nodes()[ni].pos.dist_xz(last_death_pos_) < 16.0f * ws) {
                    danger_pen[ni] += 90.0f;
                }
            }
        }

        const bool hunt_active =
            !directive.has_live_objective_pos && directive.has_hunt_target &&
            (role_ == TeamRole::MidSkirmisher || role_ == TeamRole::Flanker ||
             (role_ == TeamRole::TurfPainter && cur_match_progress_ >= 0.35f));

        int goal_node = hunt_active ? nav.find_nearest_node(directive.hunt_target_pos) : directive.goal_node;
        const bool goal_blacklisted = (!hunt_active && goal_node == blacklisted_node_ && nav.nodes().size() > 8);
        const bool arrived_goal = (!hunt_active && !path_.empty() && path_idx_ + 1 >= path_.size() &&
                                   me.pos.dist_xz(nav.nodes()[static_cast<size_t>(path_.back())].pos) < 6.5f * ws);
        if (goal_blacklisted || arrived_goal) {
            goal_node = nav.pick_goal_node(
                role_, team_, goal_blacklisted ? -directive.assigned_lane : directive.assigned_lane,
                cur_match_progress_, profile, eff_crowd,
                (frame_num / 45u) ^ static_cast<uint32_t>(slot_ * 131 + unstuck_count_));
            cached_goal_node_ = -1;
        }

        if (nav.has_kcl_navgrid()) {
            use_world_nav = true;
            nav_goal = hunt_active ? directive.hunt_target_pos : nav.nodes()[static_cast<size_t>(goal_node)].pos;
        } else {
            if (path_.empty() || cached_goal_node_ != goal_node || (frame_num - last_path_frame_) >= 90u) {
                const int cur_node = nav.find_nearest_node(me.pos);
                path_ = nav.find_path_astar(cur_node, goal_node, team_, eff_crowd, &danger_pen);
                path_idx_ = 0;
                if (path_.size() >= 2) {
                    const Vec3& p0 = nav.nodes()[static_cast<size_t>(path_[0])].pos;
                    const Vec3& p1 = nav.nodes()[static_cast<size_t>(path_[1])].pos;
                    if (dot_xz(p1 - p0, me.pos - p0) >= -2.0f * ws || me.pos.dist_xz(p1) <= p0.dist_xz(p1)) {
                        path_idx_ = 1;
                    }
                }
                cached_goal_node_ = goal_node;
                last_path_frame_ = frame_num;
            }
            while (path_idx_ + 1 < path_.size() &&
                   me.pos.dist_xz(nav.nodes()[static_cast<size_t>(path_[path_idx_])].pos) < 6.0f * ws) {
                ++path_idx_;
            }
            if (path_idx_ < path_.size()) {
                dest = nav.nodes()[static_cast<size_t>(path_[path_idx_])].pos;
            }
        }
    }

    if (use_world_nav && nav.has_kcl_navgrid()) {
        const Vec3* avoid_ptr = (death_avoid_frames_ > 0) ? &last_death_pos_ : nullptr;
        if (world_path_.empty() || nav_goal.dist_xz(cached_world_goal_) > 6.0f * ws ||
            (frame_num - last_world_path_frame_) >= 45u) {
            world_path_ = nav.find_kcl_path(me.pos, nav_goal, avoid_ptr, 16.0f * ws);
            world_path_idx_ = 0;
            cached_world_goal_ = nav_goal;
            last_world_path_frame_ = frame_num;
        }
        const float wp_reach = (ws > 2.5f) ? 34.0f : 3.6f;
        while (world_path_idx_ + 1 < world_path_.size() &&
               me.pos.dist_xz(world_path_[world_path_idx_]) < wp_reach) {
            ++world_path_idx_;
        }
        if (world_path_idx_ < world_path_.size()) {
            dest = world_path_[world_path_idx_];
        }
    }

    dest = nav.clamp_safe_pos(dest);
    Vec3 raw_move = dest - me.pos;
    const Vec3 raw_move_xz = raw_move.normalized_xz({0.0f, 0.0f, 0.0f});
    Vec3 desired_move_xz = raw_move_xz;

    if (using_astar_nav && state_ == BotState::PaintTurf && sense.has_unpainted_target &&
        sense.unpainted_target_dist < 22.0f * ws && nav.obstacle_penalty(sense.unpainted_ink_target) < 0.25f &&
        (!nav.has_kcl_navgrid() || nav.is_kcl_segment_clear(me.pos, sense.unpainted_ink_target))) {
        const Vec3 to_unpainted = (sense.unpainted_ink_target - me.pos).normalized_xz(desired_move_xz);
        desired_move_xz = (desired_move_xz * 0.55f + to_unpainted * 0.45f).normalized_xz(desired_move_xz);
    }

    // Wall-climb opportunity check (and Tower / Rainmaker pedestal side-wall boarding onto high MapObj decks)
    const bool wants_wall_climb =
        ((dest.y - me.pos.y) > 2.0f * ws && raw_move.length_xz() < 8.5f * ws && state_ != BotState::EngageEnemy &&
         state_ != BotState::RetreatHeal && state_ != BotState::RefillInk && state_ != BotState::Unstuck &&
         me.ink_norm >= 0.25f &&
         ((me.touching_wall && (me.wall_climbable || sense.ahead_wall_climbable)) ||
          (!nav.collision_mesh() && me.wall_climbable)));
    const bool tower_climb_elig = (nav.rule() == BattleRule::TowerControl && directive.ride_or_escort_objective &&
                                   raw_move.length_xz() > 1.4f * ws);
    const bool rm_climb_elig =
        (nav.rule() == BattleRule::Rainmaker && directive.pickup_rainmaker && raw_move.length_xz() > 0.8f * ws);
    const bool wants_obj_climb =
        ((tower_climb_elig || rm_climb_elig) && (dest.y - me.pos.y) > 2.2f * ws && raw_move.length_xz() < 7.5f * ws &&
         state_ != BotState::EngageEnemy && state_ != BotState::RetreatHeal && state_ != BotState::RefillInk &&
         state_ != BotState::Unstuck && me.ink_norm >= 0.20f);

    if (state_ == BotState::Unstuck && detour_frames_ > 0) {
        desired_move_xz =
            (detour_dir_.length_xz() > 0.05f) ? detour_dir_.normalized_xz() : current_aim_.normalized_xz();
        if (jump_cooldown_frames_ == 0 && (detour_frames_ == 34 || detour_frames_ == 52)) {
            out.jump = true;
            jump_cooldown_frames_ = 18;
        }
    } else if (wants_wall_climb || wants_obj_climb) {
        desired_move_xz = raw_move_xz;
    } else {
        desired_move_xz = nav.steer_around_obstacles(me.pos, desired_move_xz);
        // Smooth wall-tangent slide using native Player wall contact normal when grazing a solid wall
        if (!wants_wall_climb && me.touching_wall && me.wall_normal.length_xz() > 0.2f) {
            const Vec3 wn = me.wall_normal.normalized_xz();
            const float into_wall = dot_xz(desired_move_xz, wn);
            if (into_wall < 0.0f) {
                desired_move_xz = (desired_move_xz - wn * into_wall).normalized_xz(desired_move_xz);
            }
        }
    }

    // Personal-space teammate separation outside spawn exit (tighter only when sharing Tower deck)
    const int spawn_idx = (team_ == 0) ? 0 : 18;
    const bool in_spawn_exit =
        (!nav.nodes().empty() && spawn_idx < static_cast<int>(nav.nodes().size()) &&
         me.pos.dist_xz(nav.nodes()[static_cast<size_t>(spawn_idx)].pos) < 0.24f * nav.half_len());
    if (!in_spawn_exit && state_ != BotState::Unstuck && !wants_wall_climb && !wants_obj_climb) {
        const bool riding_tower_area = (nav.rule() == BattleRule::TowerControl && directive.ride_or_escort_objective &&
                                        me.pos.dist_xz(directive.objective_pos) < 3.0f * ws);
        const float sep_radius = riding_tower_area ? (2.8f * ws) : (7.5f * ws);
        for (int s = 0; s < 8; ++s) {
            if (s == slot_) continue;
            const auto& ally = obs[static_cast<size_t>(s)];
            if (!ally.valid || ally.team != team_ || !ally.alive) continue;
            const float cur_sep =
                riding_tower_area ? (2.8f * ws) : ((s == directive.follow_ally_slot) ? (4.0f * ws) : sep_radius);
            const float d = me.pos.dist_xz(ally.pos);
            if (d > 0.01f && d < cur_sep) {
                const Vec3 away = (me.pos - ally.pos).normalized_xz();
                const float w_rep = std::clamp((cur_sep - d) / cur_sep, 0.0f, 1.0f) * 0.85f;
                desired_move_xz = (desired_move_xz + away * w_rep).normalized_xz();
            }
        }
    }

    if (state_ == BotState::RefillInk) {
        desired_move_xz = (eff_foot == InkSample::Friendly || puddle_paint_frames_ < 16) ? Vec3{0.0f, 0.0f, 0.0f}
                                                                                         : (desired_move_xz * 0.45f);
    } else if (nav.rule() == BattleRule::TowerControl && directive.ride_or_escort_objective &&
               me.pos.dist_xz(directive.objective_pos) < 2.2f * ws &&
               std::abs(directive.objective_pos.y - me.pos.y) < 3.5f * ws) {
        // Hold balance cleanly on the moving Tower deck without walking off the edge
        if (me.pos.dist_xz(directive.objective_pos) < 0.75f * ws) {
            desired_move_xz = desired_move_xz * 0.15f;
        }
    }

    smooth_move_ = lerp(smooth_move_, desired_move_xz, 0.36f);
    out.move_dir = smooth_move_;

    out.aim_dir = compute_aim_direction(me, target, smooth_move_, sense, directive, nav, profile, dt);
    out.aim_pitch = std::asin(std::clamp(out.aim_dir.y, -0.88f, 0.88f));

    out.shoot = should_fire_weapon(me, target, sense, directive, nav, profile);

    if (state_ == BotState::UseSpecial) {
        out.special = true;
        special_cooldown_frames_ = 180;
        if (wp_.special == SpecialWeaponKind::BombRush) {
            sub_cooldown_frames_ = 0;
        }
    }

    auto sub_cooldown_for_kit = [&]() -> int {
        if (me.special_active && wp_.special == SpecialWeaponKind::BombRush) return 14;
        switch (wp_.sub) {
        case SubWeaponKind::BurstBomb: return 38;
        case SubWeaponKind::TimerTrap: return 480;
        case SubWeaponKind::Beakon: return 540;
        case SubWeaponKind::Sprinkler: return 420;
        default: return 140;
        }
    };

    if (!out.special && should_use_sub(me, target, sense, directive, nav, profile)) {
        out.sub = true;
        out.shoot = false;
        sub_cooldown_frames_ = sub_cooldown_for_kit();
        if (wp_.sub == SubWeaponKind::Seeker && !me.special_active) {
            swim_commit_frames_ = std::max(swim_commit_frames_, 28);
        }
        if (wp_.sub == SubWeaponKind::BurstBomb && state_ == BotState::RetreatHeal) {
            const Vec3 horiz = out.aim_dir.normalized_xz({0.0f, 0.0f, -1.0f});
            out.aim_pitch = -0.55f;
            out.aim_dir = Vec3{horiz.x * std::cos(out.aim_pitch), std::sin(out.aim_pitch),
                               horiz.z * std::cos(out.aim_pitch)}
                              .normalized();
        } else if (wp_.sub == SubWeaponKind::SplatBomb && target) {
            const Vec3 horiz = out.aim_dir.normalized_xz({0.0f, 0.0f, -1.0f});
            out.aim_pitch = (sense.threat_dist < 11.0f * ws) ? -0.18f : 0.24f;
            out.aim_dir = Vec3{horiz.x * std::cos(out.aim_pitch), std::sin(out.aim_pitch),
                               horiz.z * std::cos(out.aim_pitch)}
                              .normalized();
        } else if ((wp_.sub == SubWeaponKind::SuctionBomb || wp_.sub == SubWeaponKind::BurstBomb) &&
                   (target || directive.paint_zone_interior || directive.ride_or_escort_objective)) {
            const float d_throw = target ? sense.threat_dist : me.pos.dist_xz(directive.objective_pos);
            if (d_throw >= 10.0f * ws) {
                const Vec3 horiz = out.aim_dir.normalized_xz({0.0f, 0.0f, -1.0f});
                out.aim_pitch = 0.20f;
                out.aim_dir = Vec3{horiz.x * std::cos(out.aim_pitch), std::sin(out.aim_pitch),
                                   horiz.z * std::cos(out.aim_pitch)}
                                  .normalized();
            }
        }
    }

    // Committed squid swimming strictly gated on ACTUAL friendly ink underfoot (never flop on dry ground!)
    const bool foot_friendly = (eff_foot == InkSample::Friendly);
    const bool foot_and_ahead_friendly = foot_friendly && (sense.ahead_short == InkSample::Friendly);
    const bool brush_sprinting =
        (wp_.wclass == WeaponClass::Brush &&
         (state_ == BotState::FlankEnemy || state_ == BotState::AdvanceObjective ||
          (state_ == BotState::RetreatHeal && !foot_friendly)) &&
         (eff_foot != InkSample::Friendly || sense.ahead_short != InkSample::Friendly) && me.ink_norm >= 0.20f &&
         !out.sub && !out.special);
    const bool roller_safe_rolling =
        (wp_.wclass == WeaponClass::Roller && state_ == BotState::PaintTurf && !is_in_splat_zone_box(me.pos, directive, ws, 2.5f) &&
         !directive.paint_zone_interior && sense.nearby_enemies_count == 0 && out.shoot);
    const bool in_paint_turf_relocate =
        (state_ == BotState::PaintTurf && foot_friendly && !out.shoot && !directive.paint_zone_interior);
    const bool charge_releasing =
        (weapon_needs_charge(wp_) && !out.shoot && state_ != BotState::RefillInk && state_ != BotState::RetreatHeal);

    if (directive.is_rainmaker_carrier) {
        swim_commit_frames_ = 0;
        const int rm_ph = fire_phase_frames_ % 70;
        // Never press ZL during 0..55 (charge + clean shot release); swim only in frames 56..69 after firing
        out.squid = (!sense.standing_on_grate && foot_friendly && rm_ph >= 56 && !out.sub && !out.special);
    } else {
        if (!out.sub && !out.special && !sense.standing_on_grate && foot_friendly) {
            if (state_ == BotState::RefillInk || state_ == BotState::RetreatHeal) {
                swim_commit_frames_ = std::max(swim_commit_frames_, 12);
            } else if (state_ == BotState::EngageEnemy) {
                if (roller_rush_close && foot_and_ahead_friendly) {
                    swim_commit_frames_ = std::max(swim_commit_frames_, 8);
                } else {
                    swim_commit_frames_ = 0;
                }
            } else if ((state_ == BotState::AdvanceObjective || state_ == BotState::FlankEnemy) && !out.shoot &&
                       !charge_releasing) {
                if (foot_and_ahead_friendly && swim_commit_frames_ == 0 && profile.swim_usage_rate >= 0.25f) {
                    swim_commit_frames_ = 14 + static_cast<int>(profile.swim_usage_rate * 12.0f);
                }
            }
        } else if (!foot_friendly || state_ == BotState::EngageEnemy) {
            swim_commit_frames_ = 0;
        }

        const bool committed_swim =
            (foot_friendly && swim_commit_frames_ > 0 && (state_ != BotState::PaintTurf || in_paint_turf_relocate) &&
             (state_ != BotState::EngageEnemy || roller_rush_close) && !out.sub && !out.special);
        const bool cadence_swim =
            ((state_ == BotState::AdvanceObjective || state_ == BotState::FlankEnemy || in_paint_turf_relocate) &&
             !out.shoot && !charge_releasing && !out.sub && !out.special && foot_friendly &&
             profile.swim_usage_rate >= 0.25f);
        const bool burst_pause_peek = (state_ == BotState::EngageEnemy && !out.shoot && !roller_rush_close &&
                                       profile.cover_strafe_skill >= 0.75f && foot_friendly);

        out.squid = !sense.standing_on_grate && foot_friendly && !brush_sprinting && !roller_safe_rolling &&
                    (committed_swim || cadence_swim || burst_pause_peek);
    }

    // Active Splatoon 1 Special Overrides while me.special_active is true
    if (me.special_active) {
        if (wp_.special == SpecialWeaponKind::Kraken) {
            out.shoot = false;
            out.squid = false;
            out.sub = false;
            if (target) {
                out.move_dir = (target->pos - me.pos).normalized_xz(out.move_dir);
                if (sense.threat_dist < 5.8f * ws && jump_cooldown_frames_ == 0) {
                    out.jump = true;
                    jump_cooldown_frames_ = 16;
                }
            }
        } else if (wp_.special == SpecialWeaponKind::KillerWail) {
            const Vec3 wail_pt =
                target ? (target->pos + Vec3{0.0f, 0.75f * ws, 0.0f})
                       : ((sense.last_known_enemy_slot >= 0) ? (sense.last_known_enemy_pos + Vec3{0.0f, 0.75f * ws, 0.0f})
                                                             : directive.objective_pos);
            out.aim_dir = (wail_pt - me.pos).normalized(out.aim_dir);
            out.aim_pitch = std::asin(std::clamp(out.aim_dir.y, -0.88f, 0.88f));
            out.shoot = true;
            out.squid = false;
        } else if (wp_.special == SpecialWeaponKind::Inkzooka) {
            const bool zooka_fire =
                ((target && sense.has_direct_los) || directive.pop_rainmaker_barrier) &&
                ((fire_phase_frames_ % 26) < 12);
            if (zooka_fire) {
                out.shoot = true;
                out.squid = false;
            }
        } else if (wp_.special == SpecialWeaponKind::BombRush && out.sub) {
            out.shoot = false;
            out.squid = false;
        }
    }

    if (out.squid) {
        out.shoot = false;
    }

    // 2-phase ink-then-swim wall climbing & Tower / Rainmaker pedestal boarding
    if (wants_wall_climb || wants_obj_climb) {
        ++wall_climb_frames_;
        const int paint_frames = (wp_.wclass == WeaponClass::Charger || wp_.wclass == WeaponClass::Splatling) ? 11 : 16;
        if (wall_climb_frames_ <= paint_frames) {
            out.shoot = true;
            out.squid = false;
            out.aim_dir = Vec3{raw_move_xz.x, 0.44f, raw_move_xz.z}.normalized(out.aim_dir);
            out.aim_pitch = 0.42f;
            out.move_dir = raw_move_xz * 0.45f;
        } else {
            out.squid = !sense.standing_on_grate;
            out.shoot = false;
            out.wall_swim = true;
            out.move_dir = raw_move_xz;
            if (jump_cooldown_frames_ == 0 &&
                (wall_climb_frames_ == 56 || wall_climb_frames_ == 78 || wall_climb_frames_ == 96)) {
                out.jump = true;
                jump_cooldown_frames_ = 14;
            }
            if (wall_climb_frames_ >= 106) wall_climb_frames_ = 0;
        }
    } else {
        wall_climb_frames_ = 0;
    }

    // Jump onto low elevated Tower Control deck or Rainmaker pedestal when already adjacent
    if (!wants_obj_climb &&
        ((nav.rule() == BattleRule::TowerControl && directive.ride_or_escort_objective) ||
         (nav.rule() == BattleRule::Rainmaker && directive.pickup_rainmaker)) &&
        (dest.y - me.pos.y) > 0.35f * ws && raw_move.length_xz() < 5.5f * ws && jump_cooldown_frames_ == 0) {
        out.jump = true;
        out.squid = false;
        jump_cooldown_frames_ = 22;
    }

    if (wp_.wclass == WeaponClass::Roller && state_ == BotState::EngageEnemy && target && !out.squid && out.shoot &&
        jump_cooldown_frames_ == 0 && sense.threat_dist >= 4.5f * ws &&
        sense.threat_dist <= wp_.preferred_max_dist * ws * 1.15f) {
        // Splatoon 1 Roller jump-flick against mid-close threats
        out.jump = true;
        jump_cooldown_frames_ = 30;
    } else if (state_ == BotState::EngageEnemy && profile.cover_strafe_skill >= 0.55f && jump_cooldown_frames_ == 0 &&
               sense.threat_dist < 14.0f * ws && (next_rng() % 55u) == 0u) {
        out.jump = true;
        jump_cooldown_frames_ = 36;
    }

    // Blend trained human MLP action policy while enforcing safety, LOS & weapon-charge guardrails
    if (cur_learned_ && cur_imit_w_ > 0.01f && !me.special_active && !directive.is_rainmaker_carrier &&
        !wants_wall_climb && !wants_obj_climb && !brush_sprinting && !roller_safe_rolling &&
        state_ != BotState::RefillInk && state_ != BotState::RetreatHeal && state_ != BotState::AmbushHide) {
        float feats[kImitFeatureDim]{};
        extract_imitation_features(me, sense, directive, nav, cur_match_progress_, feats);
        const ImitationPrediction pred = evaluate_mlp(*cur_learned_, feats);
        if (pred.valid) {
            const bool can_shoot_this_target =
                sense.has_direct_los || (wp_.can_arc_over_cover && sense.target_behind_low_cover) ||
                (wp_.splash_radius > 2.0f && (sense.target_near_corner || sense.target_behind_low_cover));
            const bool charge_busy = weapon_needs_charge(wp_) && (state_ == BotState::EngageEnemy || charge_releasing);

            bool overpaint_suppressed = false;
            if (!out.sub && !out.special && !charge_busy && me.ink_norm >= 0.08f &&
                (state_ == BotState::PaintTurf || state_ == BotState::AdvanceObjective ||
                 state_ == BotState::FlankEnemy)) {
                const float pof = std::clamp(cur_learned_->learned_paint_on_friendly_rate, 0.02f, 0.50f);
                const float pof_norm = std::clamp((pof - 0.02f) / 0.48f, 0.0f, 1.0f);
                // Smooth threshold across full [0.02, 0.50] range: 0.88 at 0.02 down to 0.35 at 0.50
                const float friendly_suppress_thresh = 0.88f - 0.53f * pof_norm;
                const bool fully_friendly_ahead = foot_friendly && (sense.ahead_short == InkSample::Friendly);
                if (fully_friendly_ahead && pred.shoot_prob < friendly_suppress_thresh) {
                    out.shoot = false;
                    overpaint_suppressed = true;
                    if (!sense.standing_on_grate && !charge_releasing) {
                        out.squid = true;
                    }
                } else if (foot_friendly && pred.shoot_prob < (friendly_suppress_thresh * 0.45f)) {
                    out.shoot = false;
                    overpaint_suppressed = true;
                } else if (!foot_friendly && pred.shoot_prob > (0.68f - 0.12f * cur_imit_w_) &&
                           (state_ != BotState::EngageEnemy || can_shoot_this_target)) {
                    out.shoot = true;
                }
            }

            if (foot_friendly && !sense.standing_on_grate && !out.sub && !out.special && !charge_releasing &&
                state_ != BotState::EngageEnemy) {
                if (pred.squid_prob > (0.66f - 0.16f * cur_imit_w_)) {
                    out.squid = true;
                    out.shoot = false;
                } else if (pred.squid_prob < (0.22f - 0.06f * cur_imit_w_) && !in_paint_turf_relocate &&
                           !overpaint_suppressed) {
                    out.squid = false;
                }
            }

            if (jump_cooldown_frames_ == 0 && !out.sub && pred.jump_prob > (0.78f - 0.14f * cur_imit_w_)) {
                out.jump = true;
                jump_cooldown_frames_ = 30;
            }

            const float min_ink_for_sub = sub_weapon_ink_cost(wp_.sub) + wp_.min_engage_ink * 0.75f;
            if (sub_cooldown_frames_ == 0 && !out.special && me.ink_norm >= min_ink_for_sub &&
                (target || eff_foot != InkSample::Friendly) && pred.sub_prob > (0.82f - 0.12f * cur_imit_w_)) {
                out.sub = true;
                out.shoot = false;
                sub_cooldown_frames_ = sub_cooldown_for_kit();
            }
        }
    }

    return out;
}

} // namespace offline_battle::ai
