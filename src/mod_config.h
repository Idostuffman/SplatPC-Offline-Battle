#pragma once

#include "ai_weapons.h"
#include "gambit_addrs.h"
#include "splat_mod_api.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace offline_battle {

struct BotTelemetrySnapshot {
    bool active = false;
    int slot = -1;
    int team = 0;
    int weapon_id = 0;
    char name[24] = "";
    const char* role_name = "None";
    const char* state_name = "Idle";
    float pos_x = 0.0f;
    float pos_y = 0.0f;
    float pos_z = 0.0f;
    float ink_frac = 1.0f;
    float damage = 0.0f;
    float dist_moved = 0.0f;
    float swim_frac = 0.0f;
    int paint_ticks = 0;
    int engage_ticks = 0;
    int unstuck_count = 0;
    int specials_used = 0;
    int subs_used = 0;
    int superjumps_used = 0;
    int deaths = 0;
};

struct MatchSummarySnapshot {
    bool valid = false;
    int stage_id = 0;
    BattleRule rule = BattleRule::TurfWar;
    Difficulty difficulty = Difficulty::Normal;
    TeamFormat team_format = TeamFormat::Standard4v4;
    float elapsed_sec = 0.0f;
    bool ended_early = false;
    std::array<BotTelemetrySnapshot, 8> slots{};
};

struct ResolvedBotSlot {
    ai::BotIdentitySpec spec;
    std::string name;
};

struct OfflineBattleConfig {
    Difficulty difficulty = Difficulty::Normal;
    int stage_id = -1; // -1 = Random (validates to 0..15)
    BattleRule rule = BattleRule::TurfWar;
    TeamFormat team_format = TeamFormat::Standard4v4;
    WeaponPool weapon_pool = WeaponPool::All;
    MatchTimerPreset timer_preset = MatchTimerPreset::Default;
    int forced_bot_weapon_id = 0; // 0 = use weapon_pool, else exact WeaponSet ID
    std::array<std::string, 7> custom_bot_names{};
    bool debug_telemetry = false;
    bool record_human_gameplay = true;
    bool use_learned_ai = true;
    int imitation_strength = 80; // 0..100
};

class ModConfigManager {
public:
    static ModConfigManager& instance();

    void init(const SplatModHost* host);
    void shutdown(const SplatModHost* host);

    OfflineBattleConfig get_config() const;
    void set_difficulty(Difficulty diff);
    void set_stage_id(int stage_id); // -1 for Random, 0..15 for specific
    void set_rule(BattleRule rule);
    void set_team_format(TeamFormat fmt);
    void set_weapon_pool(WeaponPool pool);
    void set_timer_preset(MatchTimerPreset preset);
    void set_forced_bot_weapon_id(int weapon_id);
    void set_custom_bot_name(int bot_idx, const std::string& name);
    void clear_custom_bot_names();
    void set_debug_telemetry(bool enabled);
    void set_record_human_gameplay(bool enabled);
    void set_use_learned_ai(bool enabled);
    void set_imitation_strength(int strength);
    /** Updates active match config in memory without persisting to offline_battle.ini. */
    void set_runtime_match_setup(int stage_id, BattleRule rule, uint32_t seed);

    uint32_t get_preview_seed() const;
    uint32_t reroll_roster_seed();

    /** Generates roster for `seed` and applies any forced weapon or custom bot names. */
    std::array<ResolvedBotSlot, 7> resolve_roster(uint32_t seed, int player_weapon_id = 1040) const;

    void save_ini() const;
    void load_ini();

    // Runtime offline battle flags shared between Lobby & VSGame
    void set_pending_offline_launch(bool pending);
    bool is_pending_offline_launch() const;

    void set_match_active(bool active);
    bool is_match_active() const;

    void set_resolved_stage_id(int stage_id);
    int get_resolved_stage_id() const;

    void update_telemetry(int slot, const BotTelemetrySnapshot& snap);
    std::array<BotTelemetrySnapshot, 8> get_telemetry() const;
    void reset_telemetry();

    void save_match_summary(const MatchSummarySnapshot& summary);
    MatchSummarySnapshot get_last_match_summary() const;

    bool telemetry_log_enabled() const;

    // Dedicated setup menu overlay + launch & early-quit handshakes
    void open_setup_menu();
    void request_start_battle();
    bool consume_start_battle_request();
    void request_quit_match();
    bool consume_quit_match_request();
    void set_can_start_here(bool can_start);
    bool can_start_here() const;

private:
    ModConfigManager() = default;

    mutable std::mutex mutex_;
    OfflineBattleConfig config_{};
    std::string ini_path_;
    SplatModHookHandle menu_handle_ = 0;
    const SplatModHost* host_ = nullptr;

    std::atomic<bool> pending_launch_{false};
    std::atomic<bool> match_active_{false};
    std::atomic<int> resolved_stage_id_{1};
    std::atomic<bool> start_battle_requested_{false};
    std::atomic<bool> quit_match_requested_{false};
    std::atomic<bool> can_start_here_{false};
    std::atomic<uint32_t> preview_seed_{0x51A7BEEFu};
    bool env_log_forced_ = false;

    std::array<BotTelemetrySnapshot, 8> telemetry_{};
    MatchSummarySnapshot last_summary_{};
};

} // namespace offline_battle
