#pragma once

#include "ai_types.h"

#include <array>
#include <cstdint>

namespace offline_battle::ai {

/**
 * Combat and ink characteristics for a curated Splatoon 1 WeaponSet ID.
 */
struct WeaponProfile {
    int weapon_set_id;
    const char* code_name;
    WeaponClass wclass;
    SubWeaponKind sub;
    SpecialWeaponKind special;
    float effective_range;    // Max lethal/combat engagement range
    float paint_range;        // Preferred turf painting reach
    float preferred_min_dist; // Backline weapons try to maintain >= min_dist
    float preferred_max_dist; // Ideal combat spacing cap
    float projectile_speed;   // Used for target velocity leading (units/s)
    float ink_per_shot;       // Approx normalized tank cost per burst/shot
    int burst_hold_frames;    // Continuous hold or charge duration in frames
    int burst_release_frames; // Pause between bursts / post-charge release frames
    float damage_per_hit;     // Damage per direct projectile/flick/blast hit (HP scale)
    float spread_deg;         // Native projectile shot spread degrees
    float sub_ink_cost;       // Sub-weapon ink tank consumption (0..1)
    float min_engage_ink;     // Minimum tank level required to engage safely (0..1)
    float gravity_arc;        // Vertical ballistic arc lift coefficient
    float splash_radius;      // Detonation/lob splash radius for corner/cover combat
    bool can_arc_over_cover;  // True for Sloshers and Rollers
    bool prefers_ambush;      // True for sharking Rollers, Brushes & short-range flankers
};

/**
 * Identity, weapon, gear, and appearance assigned to an offline AI bot slot.
 */
struct BotIdentitySpec {
    int slot = 1;
    int team = 0; // 0 = Alpha, 1 = Bravo
    const char* name = "Inkling";
    uint32_t model_type = 0; // 0 = Girl, 1 = Boy, 2 = Octoling
    uint32_t skin_col = 1;
    uint32_t eye_col = 0;
    uint32_t head_id = 1000;
    uint32_t clothes_id = 1000;
    uint32_t shoes_id = 1000;
    int weapon_set_id = 1040;
    uint32_t level = 20;
};

/** Returns all curated bot-compatible weapon kits (excludes TouchPad-only Inkstrike). */
const std::array<WeaponProfile, 26>& weapon_catalog();

/** Looks up profile for weapon_set_id, falling back safely to Splattershot (1040). */
const WeaponProfile& get_weapon_profile(int weapon_set_id);

/** True if the kit uses a charge-and-release firing mechanic (Charger/Splatling). */
bool weapon_needs_charge(const WeaponProfile& wp);

/** Returns exact Splatoon 1 ink tank cost fraction for a sub weapon. */
float sub_weapon_ink_cost(SubWeaponKind sub);

/** True for backline anchor weapons (Chargers, Heavy Splatlings, Jet Squelcher). */
bool is_long_range_anchor(const WeaponProfile& wp);

/** Returns Splatoon 1 turf-coverage rating in [0..1] for role assignment and painting gating. */
float weapon_paint_rating(const WeaponProfile& wp);

/** True for high-mobility objective runners (Brushes, Carbon Roller, Jr., Splash, N-ZAP). */
bool is_fast_objective_runner(const WeaponProfile& wp);

/** Returns the number of curated pop-culture/Nintendo/Sony/music bot names in the pool. */
size_t bot_name_pool_size();

/** Returns the i-th curated bot name in the pool. */
const char* bot_name_at(size_t index);

/** Generates an independently randomized, role-balanced 7-bot roster (Slots 1..3 Alpha, 4..7 Bravo). */
std::array<BotIdentitySpec, 7> generate_bot_roster(uint32_t seed);

/** Generates a 7-bot roster constrained to a custom WeaponPool (with optional MirrorPlayer weapon ID). */
std::array<BotIdentitySpec, 7> generate_bot_roster(uint32_t seed, WeaponPool pool, int mirror_weapon_id = 1040);

} // namespace offline_battle::ai
