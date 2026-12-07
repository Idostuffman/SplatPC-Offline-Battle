#include "ai_perception.h"

#include "ai_weapons.h"
#include "gambit_addrs.h"
#include "guest_mem.h"

#include <algorithm>
#include <cmath>

namespace offline_battle::ai {

namespace {

// 64x64 spatial ink belief grid updated strictly from native floor-ink reads (no 3x3 over-stamping).
struct InkBeliefGrid {
    static constexpr int kDim = 64;
    std::array<uint8_t, kDim * kDim> cells{}; // 0 = neutral, 1 = Alpha, 2 = Bravo
    bool initialized = false;

    void reset() {
        cells.fill(0);
        initialized = false;
    }

    static bool world_to_cell(const Vec3& pos, const StageNavigator& nav, int& cx, int& cz) {
        const Vec3 delta = pos - nav.stage_center();
        const Vec3 fwd = nav.alpha_to_bravo_dir();
        const Vec3 right{-fwd.z, 0.0f, fwd.x};
        const float u = dot_xz(delta, fwd);
        const float v = dot_xz(delta, right);
        const float span = std::max(120.0f, nav.half_len() * 1.15f);
        const float nu = (u / span + 1.0f) * 0.5f;
        const float nv = (v / span + 1.0f) * 0.5f;
        cx = std::clamp(static_cast<int>(nu * kDim), 0, kDim - 1);
        cz = std::clamp(static_cast<int>(nv * kDim), 0, kDim - 1);
        return nu >= 0.0f && nu <= 1.0f && nv >= 0.0f && nv <= 1.0f;
    }

    static Vec3 cell_to_world(int cx, int cz, const StageNavigator& nav) {
        const float nu = (static_cast<float>(cx) + 0.5f) / kDim * 2.0f - 1.0f;
        const float nv = (static_cast<float>(cz) + 0.5f) / kDim * 2.0f - 1.0f;
        const float span = std::max(120.0f, nav.half_len() * 1.15f);
        const Vec3 fwd = nav.alpha_to_bravo_dir();
        const Vec3 right{-fwd.z, 0.0f, fwd.x};
        Vec3 out = nav.stage_center() + fwd * (nu * span) + right * (nv * span);
        return out;
    }

    void stamp_team(const Vec3& pos, const StageNavigator& nav, uint8_t team_val, int radius_cells = 0) {
        int cx = 0;
        int cz = 0;
        if (!world_to_cell(pos, nav, cx, cz)) return;
        for (int dz = -radius_cells; dz <= radius_cells; ++dz) {
            for (int dx = -radius_cells; dx <= radius_cells; ++dx) {
                const int nx = std::clamp(cx + dx, 0, kDim - 1);
                const int nz = std::clamp(cz + dz, 0, kDim - 1);
                cells[static_cast<size_t>(nz * kDim + nx)] = team_val;
            }
        }
    }

    InkSample sample(const Vec3& pos, const StageNavigator& nav, int my_team) const {
        int cx = 0;
        int cz = 0;
        if (!world_to_cell(pos, nav, cx, cz)) return InkSample::Neutral;
        const uint8_t c = cells[static_cast<size_t>(cz * kDim + cx)];
        if (c == 0) return InkSample::Neutral;
        const uint8_t friendly_val = (my_team == 0) ? 1u : 2u;
        return (c == friendly_val) ? InkSample::Friendly : InkSample::Enemy;
    }

    float friendly_fraction(const Vec3& pos, const StageNavigator& nav, int my_team, int cell_radius) const {
        int cx = 0;
        int cz = 0;
        if (!world_to_cell(pos, nav, cx, cz)) return 0.0f;
        const uint8_t friendly_val = (my_team == 0) ? 1u : 2u;
        int friendly = 0;
        int total = 0;
        for (int dz = -cell_radius; dz <= cell_radius; ++dz) {
            for (int dx = -cell_radius; dx <= cell_radius; ++dx) {
                const int nx = cx + dx;
                const int nz = cz + dz;
                if (nx < 0 || nx >= kDim || nz < 0 || nz >= kDim) continue;
                ++total;
                if (cells[static_cast<size_t>(nz * kDim + nx)] == friendly_val) ++friendly;
            }
        }
        return (total > 0) ? (static_cast<float>(friendly) / static_cast<float>(total)) : 0.0f;
    }
};

InkBeliefGrid g_ink_grid;

} // namespace

void PerceptionEngine::reset() {
    for (auto& o : observations_) {
        o = PlayerObservation{};
    }
    for (auto& ring : ink_rings_) {
        ring.fill(InkSample::Neutral);
    }
    live_floor_ink_valid_.fill(false);
    ink_cursor_.fill(0);
    for (auto& row : first_spotted_frame_) {
        row.fill(0);
    }
    g_ink_grid.reset();
}

void PerceptionEngine::set_observation(int slot, const PlayerObservation& obs) {
    if (slot >= 0 && slot < 8) {
        observations_[static_cast<size_t>(slot)] = obs;
    }
}

void PerceptionEngine::record_live_floor_ink(int bot_slot, InkSample sample, float /*own_weight*/,
                                             float /*enemy_weight*/) {
    if (bot_slot >= 0 && bot_slot < 8) {
        ink_rings_[static_cast<size_t>(bot_slot)][0] = sample;
        live_floor_ink_valid_[static_cast<size_t>(bot_slot)] = true;
    }
}

void PerceptionEngine::set_floor_ink(int bot_slot, InkSample sample) {
    record_live_floor_ink(bot_slot, sample, sample == InkSample::Friendly ? 1.0f : 0.0f,
                          sample == InkSample::Enemy ? 1.0f : 0.0f);
}

bool PerceptionEngine::ingest_live_player(const uint8_t* mem, uint32_t player_ptr, uint32_t frame_num) {
    if (!guest::mem_ok(mem, player_ptr, 0x900u)) return false;

    const uint32_t raw_slot = guest::read32(mem, player_ptr + addr::kPlayerSlotIdxOff, 99u);
    if (raw_slot >= 8u) return false;
    const int slot = static_cast<int>(raw_slot);

    PlayerObservation& o = observations_[static_cast<size_t>(slot)];
    o.valid = true;
    o.slot = slot;
    o.player_ptr = player_ptr;
    o.team = (guest::read32(mem, player_ptr + addr::kPlayerTeamOff, 0u) == 0u) ? 0 : 1;

    const uint32_t pinfo = guest::read32(mem, player_ptr + addr::kPlayerInfoPtrOff, 0u);
    if (guest::mem_ok(mem, pinfo, addr::kPlayerInfoSize)) {
        o.weapon_id = static_cast<int>(guest::read32(mem, pinfo + addr::kPlayerInfoWeaponBlock, 1040u));
    }

    const uint32_t dead_flag = guest::read32(mem, player_ptr + addr::kPlayerDeadFlagOff, 0u);
    const uint32_t ctrl_state = guest::read32(mem, player_ptr + addr::kPlayerCtrlStateOff, 0u);
    o.respawning = guest::read32(mem, player_ptr + addr::kPlayerRespawnFlagOff, 0u) != 0u;
    o.superjumping = guest::read32(mem, player_ptr + addr::kPlayerSuperJumpOff, 0u) != 0u;
    o.alive = (dead_flag == 0u) && (ctrl_state == 5u || ctrl_state == 2u);

    o.pos = {
        guest::read_f32(mem, player_ptr + addr::kPlayerPosXOff),
        guest::read_f32(mem, player_ptr + addr::kPlayerPosYOff),
        guest::read_f32(mem, player_ptr + addr::kPlayerPosZOff),
    };
    o.vel = {
        guest::read_f32(mem, player_ptr + addr::kPlayerVelXOff),
        guest::read_f32(mem, player_ptr + addr::kPlayerVelYOff),
        guest::read_f32(mem, player_ptr + addr::kPlayerVelZOff),
    };
    o.forward =
        Vec3{
            guest::read_f32(mem, player_ptr + addr::kPlayerAimVecOff),
            guest::read_f32(mem, player_ptr + addr::kPlayerAimVecOff + 4u),
            guest::read_f32(mem, player_ptr + addr::kPlayerAimVecOff + 8u),
        }
            .normalized({0.0f, 0.0f, o.team == 0 ? -1.0f : 1.0f});

    const uint32_t dmg_ptr = guest::read32(mem, player_ptr + addr::kPlayerDamagePtrOff, 0u);
    const float raw_dmg =
        guest::mem_ok(mem, dmg_ptr, 0x34u) ? guest::read_f32(mem, dmg_ptr + addr::kPlayerDamageValOff, 0.0f) : 0.0f;
    o.damage = (raw_dmg > 0.0f && raw_dmg <= 3.5f) ? (raw_dmg * 100.0f) : raw_dmg;

    const uint32_t ink_act_ptr = guest::read32(mem, player_ptr + addr::kPlayerInkActionPtrOff, 0u);
    if (guest::mem_ok(mem, ink_act_ptr, 0x28u)) {
        const uint32_t ink_state = guest::read32(mem, ink_act_ptr + addr::kInkActionStateOff, 0u);
        o.submerged = (ink_state == 3u || ink_state == 11u);
        const float ink_cur = guest::read_f32(mem, ink_act_ptr + addr::kInkActionInkOff, 1.0f);
        if (std::isfinite(ink_cur)) {
            o.ink_norm =
                (ink_cur <= 1.05f) ? std::clamp(ink_cur, 0.0f, 1.0f) : std::clamp(ink_cur / 100.0f, 0.0f, 1.0f);
        } else {
            o.ink_norm = 1.0f;
        }
    } else {
        o.submerged = false;
        o.ink_norm = 1.0f;
    }
    o.firing = (guest::read8(mem, player_ptr + addr::kPlayerActShootOff, 0u) != 0u);
    o.special_ready = (guest::read8(mem, player_ptr + addr::kPlayerSpecialReadyOff, 0u) != 0u);
    o.special_active = (guest::read8(mem, player_ptr + addr::kPlayerSpecialActiveOff, 0u) != 0u);
    o.grounded = (guest::read8(mem, player_ptr + addr::kPlayerGroundedFlagOff, 1u) != 0u);
    o.touching_wall = (guest::read8(mem, player_ptr + addr::kPlayerWallTouchFlagOff, 0u) != 0u);
    o.wall_climbable = (guest::read8(mem, player_ptr + addr::kPlayerWallClimbableOff, 0u) != 0u);
    o.wall_normal = {
        guest::read_f32(mem, player_ptr + addr::kPlayerWallContactNormalOff),
        guest::read_f32(mem, player_ptr + addr::kPlayerWallContactNormalOff + 4u),
        guest::read_f32(mem, player_ptr + addr::kPlayerWallContactNormalOff + 8u),
    };

    // Note: floor ink is populated asynchronously by PlayerCheckFloorInkHook (0x026390D8);
    // Player+0x6F4 is SuperJump state and must never overwrite ink_rings_[slot][0].
    (void)frame_num;
    return true;
}

InkSample PerceptionEngine::query_guest_ink(CPUState* /*cpu*/, uint8_t* /*mem*/, const Vec3& /*pos*/, int /*my_team*/) {
    return InkSample::Neutral;
}

void PerceptionEngine::update_live_ink_ring(CPUState* /*cpu*/, uint8_t* /*mem*/, int /*bot_slot*/,
                                            const Vec3& /*aim_dir*/, uint32_t /*frame_num*/) {
    // Live floor ink is captured natively in PlayerCheckFloorInkHook (0x026390D8).
}

bool PerceptionEngine::can_perceive_enemy(const PlayerObservation& observer, const PlayerObservation& target,
                                          const DifficultyProfile& profile, float* out_score, float world_scale,
                                          const StageCollisionMesh* kcl, bool* out_direct_los) {
    if (out_direct_los) *out_direct_los = false;
    if (!observer.valid || !target.valid || !observer.alive || !target.alive || observer.team == target.team) {
        return false;
    }

    const float ws = std::max(1.0f, world_scale);
    const Vec3 delta = target.pos - observer.pos;
    const float dist = delta.length();
    if (dist > 44.0f * ws) return false;

    const float height_diff = std::abs(delta.y);
    if (height_diff > 22.0f * ws) return false;

    const float dist_xz = delta.length_xz();
    // Elevation / opaque overhang occlusion
    if (height_diff > 9.0f * ws && dist_xz < 10.0f * ws && !(target.firing && dist < 9.0f * ws)) {
        return false;
    }
    if (observer.pos.y < target.pos.y - 6.0f * ws && !target.firing && dist_xz > 22.0f * ws) {
        return false;
    }

    const Vec3 dir_xz = delta.normalized_xz();
    const Vec3 obs_fwd = observer.forward.normalized_xz();
    const float cos_fov = dot_xz(dir_xz, obs_fwd);

    // Submerged squid stealth: unseen at mid/long range unless actively swimming fast, firing,
    // marked by Echolocator/Point Sensor, or within close proximity (<6.5u * ws).
    const float speed = target.vel.length_xz();
    if (target.submerged && !target.firing && speed < 0.25f * ws) {
        if (dist > (4.5f + profile.cover_strafe_skill * 2.5f) * ws) {
            return false;
        }
    }

    // Visual cone check + ambient combat awareness (gunfire / close footsteps)
    const float fov_cos_limit = (profile.scan_interval_frames <= 6) ? -0.25f : 0.15f;
    const bool in_fov = cos_fov >= fov_cos_limit;
    const bool audible_close =
        (dist < 14.0f * ws) || (target.firing && dist < (22.0f + profile.teamwork_weight * 8.0f) * ws);

    if (!in_fov && !audible_close) {
        return false;
    }

    bool direct_los = true;
    if (kcl && kcl->is_loaded()) {
        const float eye_h = (ws > 2.5f) ? 13.0f : 1.5f;
        const Vec3 eye_a{observer.pos.x, observer.pos.y + eye_h, observer.pos.z};
        const Vec3 eye_b{target.pos.x, target.pos.y + eye_h * 0.9f, target.pos.z};
        direct_los = !kcl->raycast_solid(eye_a, eye_b, nullptr, true);
        // Strict anti-wallhack gate: blocked enemies are only known via very close gunfire/footsteps,
        // and even then `direct_los` stays false so bots won't fire into solid walls.
        if (!direct_los && !(target.firing && dist < 11.0f * ws) && dist > 6.5f * ws) {
            return false;
        }
    }

    if (out_direct_los) *out_direct_los = direct_los;
    if (out_score) {
        float priority = 55.0f - (dist / ws);
        priority += direct_los ? 18.0f : -22.0f;
        if (target.damage > 45.0f) priority += 12.0f;
        if (in_fov) priority += 6.0f;
        const Vec3 enemy_to_me = (observer.pos - target.pos).normalized_xz();
        if (target.firing || dot_xz(target.forward.normalized_xz(), enemy_to_me) > 0.78f) {
            priority += 10.0f;
        }
        *out_score = priority;
    }
    return true;
}

float PerceptionEngine::friendly_ink_fraction_near(const Vec3& pos, const StageNavigator& nav, int my_team,
                                                   int cell_radius) const {
    return g_ink_grid.friendly_fraction(pos, nav, my_team, cell_radius);
}

BotSenseSnapshot PerceptionEngine::evaluate_for_bot(int bot_slot, const StageNavigator& nav,
                                                    const DifficultyProfile& profile, uint32_t frame_num,
                                                    const RankedObjectiveState* ranked_obj) const {
    BotSenseSnapshot snap{};
    if (bot_slot < 0 || bot_slot >= 8) return snap;

    const PlayerObservation& me = observations_[static_cast<size_t>(bot_slot)];
    if (!me.valid) return snap;

    const float ws = std::max(1.0f, nav.world_scale());
    const StageCollisionMesh* kcl = nav.collision_mesh();
    const bool has_kcl = (kcl && kcl->is_loaded());

    // Populate global ink grid observations from native floor-ink reads & realistic shot landing spots
    if (me.alive) {
        const uint8_t my_color = (me.team == 0) ? 1u : 2u;
        const uint8_t enemy_color = (me.team == 0) ? 2u : 1u;
        const auto& ring = ink_rings_[static_cast<size_t>(bot_slot)];
        const bool has_live = live_floor_ink_valid_[static_cast<size_t>(bot_slot)];
        if (has_live) {
            if (ring[0] == InkSample::Friendly) {
                g_ink_grid.stamp_team(me.pos, nav, my_color, 0);
            } else if (ring[0] == InkSample::Enemy) {
                g_ink_grid.stamp_team(me.pos, nav, enemy_color, 0);
            } else {
                // Immediately erase stale/hallucinated friendly ink when stepping on dry floor
                g_ink_grid.stamp_team(me.pos, nav, 0u, 0);
            }
        }
        if (me.firing && !me.submerged && me.ink_norm > 0.05f && me.forward.length_xz() > 0.1f) {
            const auto& wp = get_weapon_profile(me.weapon_id);
            const Vec3 shot_fwd = me.forward.normalized_xz();
            const float eye_h = (ws > 2.5f) ? 12.0f : 1.4f;
            const Vec3 ray_a{me.pos.x, me.pos.y + eye_h, me.pos.z};
            constexpr float kStampFracs[3] = {0.28f, 0.54f, 0.78f};
            for (float frac : kStampFracs) {
                const Vec3 splash = me.pos + shot_fwd * (frac * wp.effective_range * ws);
                if (has_kcl && kcl->raycast_solid(ray_a, {splash.x, me.pos.y + eye_h, splash.z}, nullptr, true)) {
                    break;
                }
                g_ink_grid.stamp_team(splash, nav, my_color, 0);
            }
        }
    }

    const Vec3 fwd = me.forward.normalized_xz();
    const Vec3 right{-fwd.z, 0.0f, fwd.x};
    const bool has_live = live_floor_ink_valid_[static_cast<size_t>(bot_slot)];
    snap.has_live_floor_ink = has_live;
    snap.live_underfoot = has_live ? ink_rings_[static_cast<size_t>(bot_slot)][0] : InkSample::Neutral;
    snap.underfoot = has_live ? snap.live_underfoot : g_ink_grid.sample(me.pos, nav, me.team);
    snap.ahead_short = g_ink_grid.sample(me.pos + fwd * (4.0f * ws), nav, me.team);
    snap.ahead_mid = g_ink_grid.sample(me.pos + fwd * (10.0f * ws), nav, me.team);
    snap.left_flank = g_ink_grid.sample(me.pos - right * (6.0f * ws), nav, me.team);
    snap.right_flank = g_ink_grid.sample(me.pos + right * (6.0f * ws), nav, me.team);
    snap.behind = g_ink_grid.sample(me.pos - fwd * (5.0f * ws), nav, me.team);

    // KCL environmental surface probes (grate safety, ahead water/void ledge, climbable walls)
    if (me.alive && has_kcl) {
        const float step_up = (ws > 2.5f) ? 22.0f : 2.5f;
        const float max_drop = (ws > 2.5f) ? 52.0f : 5.5f;
        const KclFloorProbe cur_fp = kcl->probe_floor(me.pos.x, me.pos.y + 8.0f, me.pos.z, step_up, max_drop);
        snap.standing_on_grate = cur_fp.is_grate;

        const Vec3 ahead_probe = me.pos + fwd * ((ws > 2.5f) ? 22.0f : 2.5f);
        snap.ahead_is_hazard = !nav.is_safe_step(me.pos, ahead_probe);

        KclRayHit wall_hit{};
        const float wall_dist = (ws > 2.5f) ? 24.0f : 3.0f;
        if (kcl->probe_wall(me.pos, fwd, wall_dist, &wall_hit)) {
            snap.ahead_wall_climbable = wall_hit.inkable_wall || me.wall_climbable;
            snap.ahead_wall_normal = wall_hit.normal;
        }
    } else if (me.alive) {
        snap.ahead_wall_climbable = me.wall_climbable;
        snap.ahead_wall_normal = me.wall_normal;
        snap.ahead_is_hazard = nav.is_hazard_pos(me.pos + fwd * (2.5f * ws));
    }

    // Search forward/center-biased 360 rings (3.5*ws .. 38.5*ws, 12 angles) for walkable unpainted/enemy patches
    if (me.alive) {
        const Vec3 arena_hub = (nav.nodes().size() > 8) ? nav.nodes()[8].pos : nav.stage_center();
        const Vec3 center_dir = (arena_hub - me.pos).normalized_xz(fwd);
        const Vec3 sweep_basis = (fwd * 0.45f + center_dir * 0.55f).normalized_xz(center_dir);
        float best_paint_score = -1e6f;
        for (int s = 0; s < 12; ++s) {
            const float ang = static_cast<float>(s) * (6.2831853f / 12.0f);
            const float cs = std::cos(ang);
            const float sn = std::sin(ang);
            const Vec3 probe_dir{sweep_basis.x * cs - sweep_basis.z * sn, 0.0f,
                                 sweep_basis.x * sn + sweep_basis.z * cs};
            for (int r = 1; r <= 8; ++r) {
                const float dist_r = (3.5f + static_cast<float>(r - 1) * 5.0f) * ws;
                const Vec3 probe = nav.clamp_safe_pos(me.pos + probe_dir * dist_r);
                if (nav.obstacle_penalty(probe) > 0.5f) break;
                if (!nav.is_safe_step(me.pos, probe) || nav.is_hazard_pos(probe)) break;
                if (has_kcl) {
                    const KclFloorProbe fp = kcl->probe_floor(probe.x, me.pos.y + 30.0f, probe.z, 45.0f, 80.0f);
                    if (!fp.has_walkable_floor || fp.is_water_or_void || fp.is_grate) continue;
                    const float eye_h = (ws > 2.5f) ? 12.0f : 1.4f;
                    if (kcl->raycast_solid({me.pos.x, me.pos.y + eye_h, me.pos.z},
                                           {probe.x, fp.floor_y + eye_h, probe.z}, nullptr, true)) {
                        break;
                    }
                }
                const InkSample isamp = g_ink_grid.sample(probe, nav, me.team);
                if (isamp != InkSample::Friendly) {
                    const float base_val = (isamp == InkSample::Enemy) ? 2.0f : 1.2f;
                    const float fwd_bias = dot_xz(probe_dir, sweep_basis) * 0.65f;
                    const float dist_pen = (me.pos.dist_xz(probe) / std::max(1.0f, ws)) * 0.045f;
                    const float score = base_val + fwd_bias - dist_pen;
                    if (score > best_paint_score) {
                        best_paint_score = score;
                        snap.unpainted_ink_target = probe;
                        snap.has_unpainted_target = true;
                        snap.unpainted_target_dist = me.pos.dist_xz(probe);
                    }
                    break;
                }
            }
        }
    }

    // Evaluate teammates & threats with organic reaction delay, objective priority & true KCL LOS
    const uint32_t reaction_frames = static_cast<uint32_t>(std::max(1.0f, profile.reaction_time_sec * 60.0f));
    float best_ally_dist = 1e6f;
    float best_threat_score = -1e6f;
    uint32_t newest_recent_seen = 0;
    auto& mutable_spot_row =
        const_cast<std::array<std::array<uint32_t, 8>, 8>&>(first_spotted_frame_)[static_cast<size_t>(bot_slot)];

    for (int s = 0; s < 8; ++s) {
        const auto& other = observations_[static_cast<size_t>(s)];
        if (!other.valid || s == bot_slot) continue;

        if (other.team == me.team) {
            if (other.alive) {
                ++snap.allies_alive;
                const float d = me.pos.dist(other.pos);
                if (d < 20.0f * ws) ++snap.nearby_allies_count;
                if (d < best_ally_dist) {
                    best_ally_dist = d;
                    snap.closest_alive_ally = s;
                }
                if (other.damage > 45.0f && snap.endangered_ally_slot < 0) {
                    snap.endangered_ally_slot = s;
                }
            }
        } else {
            if (other.alive) {
                ++snap.enemies_alive;
                float score = 0.0f;
                bool direct_los = false;
                const bool perceived = can_perceive_enemy(me, other, profile, &score, ws, kcl, &direct_los);
                if (perceived) {
                    if (me.pos.dist(other.pos) < 22.0f * ws) {
                        ++snap.nearby_enemies_count;
                    }
                    if (mutable_spot_row[static_cast<size_t>(s)] == 0) {
                        mutable_spot_row[static_cast<size_t>(s)] = frame_num;
                    }
                    const_cast<PlayerObservation&>(other).last_seen_frame[bot_slot] = frame_num;
                    const_cast<PlayerObservation&>(other).last_known_pos[bot_slot] = other.pos;

                    // Ranked objective target priority (Rainmaker carrier / Tower rider / Zone defender)
                    if (ranked_obj && ranked_obj->valid) {
                        if (ranked_obj->carrier_slot == s) {
                            score += 28.0f;
                        } else if (ranked_obj->has_primary_pos &&
                                   other.pos.dist_xz(ranked_obj->primary_pos) < 12.0f * ws) {
                            score += 16.0f;
                        }
                    }

                    const uint32_t elapsed = (frame_num >= mutable_spot_row[static_cast<size_t>(s)])
                                                 ? (frame_num - mutable_spot_row[static_cast<size_t>(s)])
                                                 : reaction_frames;
                    if (elapsed >= reaction_frames && score > best_threat_score) {
                        best_threat_score = score;
                        snap.visible_enemy_slot = s;
                        snap.primary_threat_slot = s;
                        snap.threat_dist = me.pos.dist(other.pos);
                        snap.threat_has_height_adv = (other.pos.y - me.pos.y) > (2.5f * ws);
                        snap.threat_is_firing = other.firing;
                        snap.has_direct_los = direct_los;
                        const Vec3 enemy_to_me = (me.pos - other.pos).normalized_xz();
                        snap.enemy_aiming_at_me = dot_xz(other.forward.normalized_xz(), enemy_to_me) > 0.78f;
                    }
                } else {
                    mutable_spot_row[static_cast<size_t>(s)] = 0;
                    // Track recently spotted enemy (< 180 frames) for corner-peeking / Slosher cover lobs
                    if (other.last_seen_frame[bot_slot] != 0 && frame_num >= other.last_seen_frame[bot_slot] &&
                        (frame_num - other.last_seen_frame[bot_slot]) <= 180u &&
                        other.last_seen_frame[bot_slot] > newest_recent_seen &&
                        me.pos.dist(other.last_known_pos[bot_slot]) < 28.0f * ws) {
                        newest_recent_seen = other.last_seen_frame[bot_slot];
                        snap.last_known_enemy_slot = s;
                        snap.last_known_enemy_pos = other.last_known_pos[bot_slot];
                    }
                }
            } else {
                mutable_spot_row[static_cast<size_t>(s)] = 0;
            }
        }
    }

    // Cover, low-cover lob, and corner-peek geometry queries against KCL
    if (me.alive && has_kcl) {
        const float eye_h = (ws > 2.5f) ? 13.0f : 1.5f;
        const float step_d = (ws > 2.5f) ? 20.0f : 3.5f;
        const float high_h = (ws > 2.5f) ? 28.0f : 3.5f;
        const Vec3* ref_enemy_pos = nullptr;
        if (snap.visible_enemy_slot >= 0) {
            ref_enemy_pos = &observations_[static_cast<size_t>(snap.visible_enemy_slot)].pos;
        } else if (snap.last_known_enemy_slot >= 0) {
            ref_enemy_pos = &snap.last_known_enemy_pos;
        }

        if (ref_enemy_pos) {
            if (snap.visible_enemy_slot >= 0 && (snap.has_direct_los || me.damage > 25.0f)) {
                snap.has_cover_pos = kcl->find_cover_step(me.pos, *ref_enemy_pos, step_d, &snap.cover_pos, eye_h);
            }
            if (!snap.has_direct_los) {
                const Vec3 arc_a{me.pos.x, me.pos.y + high_h, me.pos.z};
                const Vec3 arc_b{ref_enemy_pos->x, ref_enemy_pos->y + high_h * 0.8f, ref_enemy_pos->z};
                snap.target_behind_low_cover = !kcl->raycast_solid(arc_a, arc_b, nullptr, true);
                snap.has_peek_pos = kcl->find_peek_step(me.pos, *ref_enemy_pos, step_d * 0.85f, &snap.peek_pos, eye_h);
                snap.target_near_corner = snap.has_peek_pos;
            }
        }
    }

    return snap;
}

} // namespace offline_battle::ai
