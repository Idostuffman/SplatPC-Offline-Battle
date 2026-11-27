#pragma once

#include "gambit_addrs.h"

#include <array>
#include <cmath>
#include <cstdint>

namespace offline_battle::ai {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }

    float length_sq() const { return x * x + y * y + z * z; }
    float length() const { return std::sqrt(length_sq()); }
    float length_xz_sq() const { return x * x + z * z; }
    float length_xz() const { return std::sqrt(length_xz_sq()); }

    float dist(const Vec3& o) const { return (*this - o).length(); }
    float dist_xz(const Vec3& o) const { return (*this - o).length_xz(); }

    Vec3 normalized(const Vec3& fallback = {0.0f, 0.0f, 1.0f}) const {
        const float l = length();
        return (l > 1e-4f) ? Vec3{x / l, y / l, z / l} : fallback;
    }

    Vec3 normalized_xz(const Vec3& fallback = {0.0f, 0.0f, 1.0f}) const {
        const float l = length_xz();
        return (l > 1e-4f) ? Vec3{x / l, 0.0f, z / l} : fallback;
    }
};

inline float dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline float dot_xz(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.z * b.z;
}

inline Vec3 lerp(const Vec3& a, const Vec3& b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

enum class WeaponClass : uint8_t {
    Shooter = 0,
    Roller = 1,
    Brush = 2,
    Charger = 3,
    Blaster = 4,
    Slosher = 5,
    Splatling = 6,
};

enum class SubWeaponKind : uint8_t {
    SplatBomb = 0,
    SuctionBomb = 1,
    BurstBomb = 2,
    Seeker = 3,
    PointSensor = 4,
    SplashWall = 5,
    Sprinkler = 6,
    Beakon = 7,
    Disruptor = 8,
    TimerTrap = 9,
};

enum class SpecialWeaponKind : uint8_t {
    Bubbler = 0,
    Kraken = 1,
    BombRush = 2,
    Echolocator = 3,
    Inkzooka = 4,
    KillerWail = 5,
    Inkstrike = 6,
};

enum class TeamRole : uint8_t {
    TurfPainter = 0,
    MidSkirmisher = 1,
    Flanker = 2,
    ObjectiveAnchor = 3,
};

inline const char* role_name(TeamRole r) {
    switch (r) {
    case TeamRole::TurfPainter: return "TurfPainter";
    case TeamRole::MidSkirmisher: return "MidSkirmisher";
    case TeamRole::Flanker: return "Flanker";
    case TeamRole::ObjectiveAnchor: return "Anchor";
    }
    return "Unknown";
}

enum class BotState : uint8_t {
    PaintTurf = 0,
    AdvanceObjective = 1,
    EngageEnemy = 2,
    FlankEnemy = 3,
    AssistTeammate = 4,
    RetreatHeal = 5,
    RefillInk = 6,
    ClimbWall = 7,
    UseSpecial = 8,
    SuperJump = 9,
    Unstuck = 10,
    AmbushHide = 11,
};

inline const char* state_name(BotState s) {
    switch (s) {
    case BotState::PaintTurf: return "PaintTurf";
    case BotState::AdvanceObjective: return "AdvanceObj";
    case BotState::EngageEnemy: return "Engage";
    case BotState::FlankEnemy: return "Flank";
    case BotState::AssistTeammate: return "Assist";
    case BotState::RetreatHeal: return "Retreat";
    case BotState::RefillInk: return "RefillInk";
    case BotState::ClimbWall: return "ClimbWall";
    case BotState::UseSpecial: return "UseSpecial";
    case BotState::SuperJump: return "SuperJump";
    case BotState::Unstuck: return "Unstuck";
    case BotState::AmbushHide: return "Ambush";
    }
    return "Idle";
}

struct DifficultyProfile {
    float reaction_time_sec;     // Delay before reacting cleanly to newly sighted threat
    int scan_interval_frames;    // Enemy/ink tactical re-evaluation interval
    float aim_slew_deg_per_sec;  // Max organic rotational tracking speed
    float aim_jitter_deg;        // Realistic spread/imperfection
    float target_lead_factor;    // Velocity leading accuracy (0.2 Easy .. 0.96 Hard)
    float swim_usage_rate;       // How frequently bot uses squid swim for mobility
    float retreat_damage_thresh; // Damage threshold (0..100+) at which bot retreats
    float cover_strafe_skill;    // Evasive strafing, squid-submerge peeking, spacing
    float sub_usage_skill;       // Tactical bomb/sub timing
    float special_timing_skill;  // Context-aware special timing (save for fight/push)
    float teamwork_weight;       // Willingness to assist teammates / spread across lanes
    float superjump_skill;       // Checks safe landing vs feeding
    float turf_priority;         // Focus on painting uncovered/enemy zones vs blind fighting
};

inline DifficultyProfile profile_for(Difficulty diff) {
    switch (diff) {
    case Difficulty::Easy:
        return DifficultyProfile{
            0.65f,  // reaction_time_sec (650ms)
            18,     // scan_interval_frames
            145.0f, // aim_slew_deg_per_sec
            8.2f,   // aim_jitter_deg
            0.20f,  // target_lead_factor
            0.25f,  // swim_usage_rate
            88.0f,  // retreat_damage_thresh (seldom retreats)
            0.18f,  // cover_strafe_skill
            0.20f,  // sub_usage_skill
            0.25f,  // special_timing_skill
            0.25f,  // teamwork_weight
            0.10f,  // superjump_skill
            0.45f,  // turf_priority
        };
    case Difficulty::Normal:
        return DifficultyProfile{
            0.36f,  // reaction_time_sec (360ms)
            10,     // scan_interval_frames
            250.0f, // aim_slew_deg_per_sec
            3.6f,   // aim_jitter_deg
            0.65f,  // target_lead_factor
            0.65f,  // swim_usage_rate
            58.0f,  // retreat_damage_thresh
            0.55f,  // cover_strafe_skill
            0.55f,  // sub_usage_skill
            0.65f,  // special_timing_skill
            0.65f,  // teamwork_weight
            0.50f,  // superjump_skill
            0.72f,  // turf_priority
        };
    case Difficulty::Hard:
        return DifficultyProfile{
            0.21f,  // reaction_time_sec (210ms - crisp human reaction, no 0ms aimbot)
            4,      // scan_interval_frames
            375.0f, // aim_slew_deg_per_sec
            1.5f,   // aim_jitter_deg
            0.95f,  // target_lead_factor
            0.92f,  // swim_usage_rate
            44.0f,  // retreat_damage_thresh (proactively backs off + heals!)
            0.92f,  // cover_strafe_skill
            0.88f,  // sub_usage_skill
            0.95f,  // special_timing_skill
            0.95f,  // teamwork_weight
            0.85f,  // superjump_skill
            0.92f,  // turf_priority
        };
    }
    return profile_for(Difficulty::Normal);
}

enum class InkSample : uint8_t {
    Neutral = 0,
    Friendly = 1,
    Enemy = 2,
};

struct PlayerObservation {
    bool valid = false;
    int slot = -1;
    int team = 0;
    int weapon_id = 0;
    bool alive = false;
    bool respawning = false;
    bool superjumping = false;
    bool submerged = false;
    bool firing = false;
    bool special_ready = false;
    bool special_active = false;
    bool grounded = true;
    bool touching_wall = false;
    bool wall_climbable = false;
    float ink_norm = 1.0f; // normalized 0..1
    float damage = 0.0f;   // 0..100+
    Vec3 pos{};
    Vec3 vel{};
    Vec3 forward{0.0f, 0.0f, 1.0f};
    Vec3 wall_normal{0.0f, 0.0f, 0.0f};
    uint32_t player_ptr = 0;
    uint32_t last_seen_frame[8]{}; // per-observer slot last spotted frame
    Vec3 last_known_pos[8]{};
};

struct BotControlOutput {
    Vec3 move_dir{};                // World-space desired movement vector (magnitude 0..1)
    Vec3 aim_dir{0.0f, 0.0f, 1.0f}; // World-space normalized look/shoot direction
    float aim_pitch = 0.0f;
    bool shoot = false;   // Main weapon fire / roller swing / charger hold
    bool sub = false;     // Sub-weapon throw/deploy
    bool squid = false;   // ZL squid form / swim
    bool jump = false;    // X jump
    bool special = false; // R3 / activate ready special
    bool wall_swim = false;
    int superjump_target_slot = -1; // >= 0 triggers native Player::startSuperJump
};

struct RankedObjectiveState {
    bool valid = false;
    BattleRule rule = BattleRule::TurfWar;
    Vec3 primary_pos{};
    bool has_primary_pos = false;
    int owner_team = -1;      // -1 neutral/contested, 0 Alpha, 1 Bravo
    int carrier_slot = -1;    // Rainmaker carrier slot if detected, else -1
    int gachihoko_state = -1; // 0=cBarrier (shield up), 1=cNoBarrier (popped), 2=cNoGachihoko (carried)
    int zone_count = 0;
    std::array<Vec3, 2> zone_centers{};
    std::array<float, 2> zone_radii{};
    std::array<float, 2> zone_half_x{{8.0f, 8.0f}};
    std::array<float, 2> zone_half_z{{8.0f, 8.0f}};
    std::array<int, 2> zone_owner{{-1, -1}};
};

} // namespace offline_battle::ai
