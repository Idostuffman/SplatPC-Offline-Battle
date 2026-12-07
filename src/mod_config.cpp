#include "mod_config.h"

#include "ai_imitation.h"
#include "ai_selfplay.h"
#include "offline_menu_ui.h"
#include "stage_previews.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>

namespace offline_battle {

namespace {

uint32_t make_fresh_seed(uint32_t salt) {
    std::random_device rd;
    const uint64_t ticks = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    uint32_t s = static_cast<uint32_t>(rd()) ^ static_cast<uint32_t>(ticks ^ (ticks >> 32u)) ^ salt;
    if (s == 0u) s = 0x51A7BEEFu;
    return s;
}

std::string sanitize_bot_name(const std::string& raw) {
    std::string out;
    out.reserve(16);
    for (unsigned char ch : raw) {
        if (ch == '\r' || ch == '\n') continue;
        if (ch >= 0x20u && ch < 0x7Fu) {
            out.push_back(static_cast<char>(ch));
        }
    }
    const size_t first = out.find_first_not_of(" \t");
    if (first == std::string::npos) return {};
    const size_t last = out.find_last_not_of(" \t");
    out = out.substr(first, last - first + 1u);
    if (out.size() > 16u) out.resize(16u);
    return out;
}

int validate_forced_weapon_id(int weapon_id) {
    if (weapon_id == 0) return 0;
    for (const auto& wp : ai::weapon_catalog()) {
        if (wp.weapon_set_id == weapon_id) return weapon_id;
    }
    return 0;
}

} // namespace

ModConfigManager& ModConfigManager::instance() {
    static ModConfigManager inst;
    return inst;
}

void ModConfigManager::init(const SplatModHost* host) {
    std::lock_guard lock(mutex_);
    host_ = host;
    preview_seed_.store(make_fresh_seed(0xA51A7B0Fu), std::memory_order_relaxed);
    const char* env_log = std::getenv("RBREW_OFFLINE_LOG");
    const char* env_log_alt = std::getenv("OFFLINE_BATTLE_LOG_AI");
    env_log_forced_ = ((env_log && env_log[0] != '\0' && std::strcmp(env_log, "0") != 0) ||
                       (env_log_alt && env_log_alt[0] != '\0' && std::strcmp(env_log_alt, "0") != 0));

    std::string mods_dir_str;
    if (host && host->mods_dir) {
        const char* dir = host->mods_dir();
        if (dir && dir[0] != '\0') {
            mods_dir_str = dir;
            ini_path_ = std::string(dir);
            if (ini_path_.back() != '/' && ini_path_.back() != '\\') ini_path_ += '/';
            ini_path_ += "offline_battle.ini";
        }
    }
    if (ini_path_.empty()) {
        ini_path_ = "offline_battle.ini";
    }

    // Unlock mutex while calling load_ini / host registration
    mutex_.unlock();
    StagePreviewCache::instance().set_mods_dir(mods_dir_str);
    ai::ImitationManager::instance().set_data_dir(mods_dir_str);
    load_ini();
    ai::SelfPlayTrainer::instance().init(mods_dir_str);
    if (host && host->add_menu_page && !menu_handle_) {
        menu_handle_ =
            host->add_menu_page("Offline Battle", &offline_menu_ui::draw_page, &offline_menu_ui::status_text, this);
    }
    mutex_.lock();
}

void ModConfigManager::shutdown(const SplatModHost* host) {
    StagePreviewCache::instance().shutdown();
    if (host && host->unhook_extension && menu_handle_) {
        host->unhook_extension(menu_handle_);
    }
    std::lock_guard lock(mutex_);
    menu_handle_ = 0;
    host_ = nullptr;
    pending_launch_.store(false, std::memory_order_relaxed);
    match_active_.store(false, std::memory_order_relaxed);
    start_battle_requested_.store(false, std::memory_order_relaxed);
    quit_match_requested_.store(false, std::memory_order_relaxed);
    can_start_here_.store(false, std::memory_order_relaxed);
}

void ModConfigManager::open_setup_menu() {
    const SplatModHost* h = nullptr;
    SplatModHookHandle mh = 0;
    {
        std::lock_guard lock(mutex_);
        h = host_;
        mh = menu_handle_;
    }
    if (h && mh && h->struct_size >= offsetof(SplatModHost, close_menu) + sizeof(h->close_menu) && h->open_menu_page) {
        h->open_menu_page(mh);
    }
}

void ModConfigManager::request_start_battle() {
    quit_match_requested_.store(false, std::memory_order_relaxed);
    start_battle_requested_.store(true, std::memory_order_release);
}

bool ModConfigManager::consume_start_battle_request() {
    return start_battle_requested_.exchange(false, std::memory_order_acq_rel);
}

void ModConfigManager::request_quit_match() {
    quit_match_requested_.store(true, std::memory_order_release);
}

bool ModConfigManager::consume_quit_match_request() {
    return quit_match_requested_.exchange(false, std::memory_order_acq_rel);
}

void ModConfigManager::set_can_start_here(bool can_start) {
    can_start_here_.store(can_start, std::memory_order_relaxed);
}

bool ModConfigManager::can_start_here() const {
    return can_start_here_.load(std::memory_order_relaxed);
}

OfflineBattleConfig ModConfigManager::get_config() const {
    std::lock_guard lock(mutex_);
    return config_;
}

void ModConfigManager::set_difficulty(Difficulty diff) {
    std::lock_guard lock(mutex_);
    config_.difficulty = diff;
}

void ModConfigManager::set_stage_id(int stage_id) {
    std::lock_guard lock(mutex_);
    config_.stage_id = (stage_id >= 0 && stage_id < 16) ? stage_id : -1;
}

void ModConfigManager::set_rule(BattleRule rule) {
    std::lock_guard lock(mutex_);
    const int r = static_cast<int>(rule);
    config_.rule = static_cast<BattleRule>(std::clamp(r, 0, 3));
}

void ModConfigManager::set_team_format(TeamFormat fmt) {
    std::lock_guard lock(mutex_);
    const int f = static_cast<int>(fmt);
    config_.team_format = static_cast<TeamFormat>(std::clamp(f, 0, 4));
}

void ModConfigManager::set_weapon_pool(WeaponPool pool) {
    std::lock_guard lock(mutex_);
    const int p = static_cast<int>(pool);
    config_.weapon_pool = static_cast<WeaponPool>(std::clamp(p, 0, 6));
}

void ModConfigManager::set_timer_preset(MatchTimerPreset preset) {
    std::lock_guard lock(mutex_);
    const int t = static_cast<int>(preset);
    config_.timer_preset = static_cast<MatchTimerPreset>(std::clamp(t, 0, 4));
}

void ModConfigManager::set_forced_bot_weapon_id(int weapon_id) {
    std::lock_guard lock(mutex_);
    config_.forced_bot_weapon_id = validate_forced_weapon_id(weapon_id);
}

void ModConfigManager::set_custom_bot_name(int bot_idx, const std::string& name) {
    if (bot_idx < 0 || bot_idx >= 7) return;
    std::lock_guard lock(mutex_);
    config_.custom_bot_names[static_cast<size_t>(bot_idx)] = sanitize_bot_name(name);
}

void ModConfigManager::clear_custom_bot_names() {
    std::lock_guard lock(mutex_);
    for (auto& n : config_.custom_bot_names) {
        n.clear();
    }
}

void ModConfigManager::set_debug_telemetry(bool enabled) {
    std::lock_guard lock(mutex_);
    config_.debug_telemetry = enabled;
}

void ModConfigManager::set_record_human_gameplay(bool enabled) {
    std::lock_guard lock(mutex_);
    config_.record_human_gameplay = enabled;
}

void ModConfigManager::set_use_learned_ai(bool enabled) {
    std::lock_guard lock(mutex_);
    config_.use_learned_ai = enabled;
}

void ModConfigManager::set_imitation_strength(int strength) {
    std::lock_guard lock(mutex_);
    config_.imitation_strength = std::clamp(strength, 0, 100);
}

void ModConfigManager::set_runtime_match_setup(int stage_id, BattleRule rule, uint32_t seed) {
    std::lock_guard lock(mutex_);
    config_.stage_id = (stage_id >= 0 && stage_id < 16) ? stage_id : -1;
    config_.rule = rule;
    config_.team_format = TeamFormat::Standard4v4;
    config_.difficulty = Difficulty::Hard;
    config_.use_learned_ai = true;
    if (seed != 0u) preview_seed_.store(seed, std::memory_order_relaxed);
}

uint32_t ModConfigManager::get_preview_seed() const {
    return preview_seed_.load(std::memory_order_relaxed);
}

uint32_t ModConfigManager::reroll_roster_seed() {
    static std::atomic<uint32_t> s_seq{1u};
    const uint32_t prev = preview_seed_.load(std::memory_order_relaxed);
    const uint32_t seq = s_seq.fetch_add(1u, std::memory_order_relaxed);
    uint32_t next = make_fresh_seed(prev ^ (seq * 0x9E3779B9u));
    if (next == prev) next ^= 0x85EBCA6Bu;
    preview_seed_.store(next, std::memory_order_relaxed);
    return next;
}

std::array<ResolvedBotSlot, 7> ModConfigManager::resolve_roster(uint32_t seed, int player_weapon_id) const {
    const OfflineBattleConfig cfg = get_config();
    const auto base = ai::generate_bot_roster(seed, cfg.weapon_pool, player_weapon_id);
    const int forced = validate_forced_weapon_id(cfg.forced_bot_weapon_id);

    std::array<ResolvedBotSlot, 7> out{};
    for (size_t i = 0; i < 7u; ++i) {
        out[i].spec = base[i];
        if (forced != 0) {
            out[i].spec.weapon_set_id = forced;
        }
        const std::string& custom = cfg.custom_bot_names[i];
        out[i].name = !custom.empty() ? custom : std::string(base[i].name);
    }
    return out;
}

void ModConfigManager::save_ini() const {
    OfflineBattleConfig cfg;
    std::string path;
    {
        std::lock_guard lock(mutex_);
        cfg = config_;
        path = ini_path_;
    }
    if (path.empty()) return;
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) return;
    out << "difficulty=" << static_cast<int>(cfg.difficulty) << "\n";
    out << "stage_id=" << cfg.stage_id << "\n";
    out << "rule=" << static_cast<int>(cfg.rule) << "\n";
    out << "team_format=" << static_cast<int>(cfg.team_format) << "\n";
    out << "weapon_pool=" << static_cast<int>(cfg.weapon_pool) << "\n";
    out << "timer_preset=" << static_cast<int>(cfg.timer_preset) << "\n";
    out << "forced_bot_weapon_id=" << cfg.forced_bot_weapon_id << "\n";
    out << "debug_telemetry=" << (cfg.debug_telemetry ? 1 : 0) << "\n";
    out << "record_human_gameplay=" << (cfg.record_human_gameplay ? 1 : 0) << "\n";
    out << "use_learned_ai=" << (cfg.use_learned_ai ? 1 : 0) << "\n";
    out << "imitation_strength=" << cfg.imitation_strength << "\n";
    for (size_t i = 0; i < cfg.custom_bot_names.size(); ++i) {
        if (!cfg.custom_bot_names[i].empty()) {
            out << "bot_name_" << (i + 1u) << "=" << cfg.custom_bot_names[i] << "\n";
        }
    }
}

void ModConfigManager::load_ini() {
    std::string path;
    {
        std::lock_guard lock(mutex_);
        path = ini_path_;
    }
    if (path.empty()) return;
    std::ifstream in(path);
    if (!in.is_open()) return;
    OfflineBattleConfig loaded{};
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string raw_val = line.substr(eq + 1);
        const int val = std::atoi(raw_val.c_str());
        if (key == "difficulty") {
            loaded.difficulty = static_cast<Difficulty>(std::clamp(val, 0, 2));
        } else if (key == "stage_id") {
            loaded.stage_id = (val >= 0 && val < 16) ? val : -1;
        } else if (key == "rule") {
            loaded.rule = static_cast<BattleRule>(std::clamp(val, 0, 3));
        } else if (key == "team_format") {
            loaded.team_format = static_cast<TeamFormat>(std::clamp(val, 0, 4));
        } else if (key == "weapon_pool") {
            loaded.weapon_pool = static_cast<WeaponPool>(std::clamp(val, 0, 6));
        } else if (key == "timer_preset") {
            loaded.timer_preset = static_cast<MatchTimerPreset>(std::clamp(val, 0, 4));
        } else if (key == "forced_bot_weapon_id") {
            loaded.forced_bot_weapon_id = validate_forced_weapon_id(val);
        } else if (key == "debug_telemetry") {
            loaded.debug_telemetry = (val != 0);
        } else if (key == "record_human_gameplay") {
            loaded.record_human_gameplay = (val != 0);
        } else if (key == "use_learned_ai") {
            loaded.use_learned_ai = (val != 0);
        } else if (key == "imitation_strength") {
            loaded.imitation_strength = std::clamp(val, 0, 100);
        } else if (key.rfind("bot_name_", 0) == 0 && key.size() == 10u) {
            const int idx = key[9] - '1';
            if (idx >= 0 && idx < 7) {
                loaded.custom_bot_names[static_cast<size_t>(idx)] = sanitize_bot_name(raw_val);
            }
        }
    }
    std::lock_guard lock(mutex_);
    config_ = loaded;
}

void ModConfigManager::set_pending_offline_launch(bool pending) {
    pending_launch_.store(pending, std::memory_order_relaxed);
}

bool ModConfigManager::is_pending_offline_launch() const {
    return pending_launch_.load(std::memory_order_relaxed);
}

void ModConfigManager::set_match_active(bool active) {
    match_active_.store(active, std::memory_order_relaxed);
}

bool ModConfigManager::is_match_active() const {
    return match_active_.load(std::memory_order_relaxed);
}

void ModConfigManager::set_resolved_stage_id(int stage_id) {
    resolved_stage_id_.store(std::clamp(stage_id, 0, 15), std::memory_order_relaxed);
}

int ModConfigManager::get_resolved_stage_id() const {
    return resolved_stage_id_.load(std::memory_order_relaxed);
}

void ModConfigManager::update_telemetry(int slot, const BotTelemetrySnapshot& snap) {
    if (slot < 0 || slot >= 8) return;
    std::lock_guard lock(mutex_);
    telemetry_[slot] = snap;
}

std::array<BotTelemetrySnapshot, 8> ModConfigManager::get_telemetry() const {
    std::lock_guard lock(mutex_);
    return telemetry_;
}

void ModConfigManager::reset_telemetry() {
    std::lock_guard lock(mutex_);
    telemetry_.fill(BotTelemetrySnapshot{});
}

void ModConfigManager::save_match_summary(const MatchSummarySnapshot& summary) {
    std::lock_guard lock(mutex_);
    last_summary_ = summary;
}

MatchSummarySnapshot ModConfigManager::get_last_match_summary() const {
    std::lock_guard lock(mutex_);
    return last_summary_;
}

bool ModConfigManager::telemetry_log_enabled() const {
    if (env_log_forced_) return true;
    std::lock_guard lock(mutex_);
    return config_.debug_telemetry;
}

} // namespace offline_battle
