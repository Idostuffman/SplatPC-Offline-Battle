#pragma once

#include "ai_map_nav.h"
#include "ai_types.h"

#include <array>
#include <vector>

struct CPUState;

namespace offline_battle::ai {

/** Per-bot sensed battlefield snapshot (ink, nearest threats, teammates, cover). */
struct BotSenseSnapshot {
    InkSample underfoot = InkSample::Neutral;
    InkSample live_underfoot = InkSample::Neutral;
    bool has_live_floor_ink = false;
    InkSample ahead_short = InkSample::Neutral;
    InkSample ahead_mid = InkSample::Neutral;
    InkSample left_flank = InkSample::Neutral;
    InkSample right_flank = InkSample::Neutral;
    InkSample behind = InkSample::Neutral;

    int visible_enemy_slot = -1;
    int primary_threat_slot = -1;
    float threat_dist = 1e6f;
    bool threat_has_height_adv = false;
    bool threat_is_firing = false;
    bool enemy_aiming_at_me = false;
    bool has_direct_los = false;
    bool target_behind_low_cover = false;
    bool target_near_corner = false;

    int nearby_enemies_count = 0;
    int nearby_allies_count = 0;
    int closest_alive_ally = -1;
    int endangered_ally_slot = -1;
    int allies_alive = 0;
    int enemies_alive = 0;

    bool standing_on_grate = false;
    bool ahead_is_hazard = false;
    bool ahead_wall_climbable = false;
    Vec3 ahead_wall_normal{};

    bool has_cover_pos = false;
    Vec3 cover_pos{};
    bool has_peek_pos = false;
    Vec3 peek_pos{};

    int last_known_enemy_slot = -1;
    Vec3 last_known_enemy_pos{};

    Vec3 unpainted_ink_target{};
    bool has_unpainted_target = false;
    float unpainted_target_dist = 1e6f;
};

/**
 * Battlefield perception & world-query subsystem.
 * Reads live guest Game::Player structs and PaintMgr ink states (capped to stay fast),
 * while providing pure-C++ sensory evaluation for headless unit testing.
 */
class PerceptionEngine {
public:
    PerceptionEngine() = default;

    void reset();

    /** Reads live state of a Game::Player into observations_[slot] from guest RAM. */
    bool ingest_live_player(const uint8_t* mem, uint32_t player_ptr, uint32_t frame_num);

    /** Polls a single PaintMgr point around world pos (returns -1 unknown, 0 Alpha, 1 Bravo). */
    static InkSample query_guest_ink(CPUState* cpu, uint8_t* mem, const Vec3& pos, int my_team);

    /** Throttled PaintMgr ring scan for one bot per frame (<=2 calls/bot/frame). */
    void update_live_ink_ring(CPUState* cpu, uint8_t* mem, int bot_slot, const Vec3& aim_dir, uint32_t frame_num);

    /** Records native floor ink result from Player::checkFloorInk (0x026390D8). */
    void record_live_floor_ink(int bot_slot, InkSample sample, float own_weight = 0.0f, float enemy_weight = 0.0f);

    /** Sets floor ink sample directly (used in deterministic unit tests). */
    void set_floor_ink(int bot_slot, InkSample sample);

    /** Sets an observation directly (used in deterministic C++ behavior tests). */
    void set_observation(int slot, const PlayerObservation& obs);

    const std::array<PlayerObservation, 8>& observations() const { return observations_; }
    const PlayerObservation& player(int slot) const { return observations_[static_cast<size_t>(slot)]; }
    InkSample live_floor_ink(int bot_slot) const {
        if (bot_slot < 0 || bot_slot >= 8 || !live_floor_ink_valid_[static_cast<size_t>(bot_slot)]) {
            return InkSample::Neutral;
        }
        return ink_rings_[static_cast<size_t>(bot_slot)][0];
    }

    /** Returns fraction [0..1] of ink-grid cells near `pos` belonging to `my_team`. */
    float friendly_ink_fraction_near(const Vec3& pos, const StageNavigator& nav, int my_team,
                                     int cell_radius = 2) const;

    /**
     * Evaluates threats, true KCL LOS, cover/peek geometry, stealth/visibility, and local paint targets
     * for bot_slot taking DifficultyProfile reaction latency & scan frequency into account.
     */
    BotSenseSnapshot evaluate_for_bot(int bot_slot, const StageNavigator& nav, const DifficultyProfile& profile,
                                      uint32_t frame_num, const RankedObjectiveState* ranked_obj = nullptr) const;

    /** Checks whether observer can currently spot target (handles KCL LOS occlusion, stealth & range). */
    static bool can_perceive_enemy(const PlayerObservation& observer, const PlayerObservation& target,
                                   const DifficultyProfile& profile, float* out_score = nullptr,
                                   float world_scale = 1.0f, const StageCollisionMesh* kcl = nullptr,
                                   bool* out_direct_los = nullptr);

private:
    std::array<PlayerObservation, 8> observations_{};
    // Cached sampled ink around each bot slot (6 samples: feet, ahead1, ahead2, left, right, back)
    std::array<std::array<InkSample, 6>, 8> ink_rings_{};
    std::array<bool, 8> live_floor_ink_valid_{};
    std::array<uint32_t, 8> ink_cursor_{};
    // Reaction delay gate: stores first frame a threat slot became newly visible to observer
    std::array<std::array<uint32_t, 8>, 8> first_spotted_frame_{};
};

} // namespace offline_battle::ai
