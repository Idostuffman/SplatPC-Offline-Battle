#include "vs_offline_hooks.h"

#include "ai_bot.h"
#include "ai_director.h"
#include "ai_imitation.h"
#include "ai_map_nav.h"
#include "ai_perception.h"
#include "ai_selfplay.h"
#include "ai_stage_kcl.h"
#include "ai_weapons.h"
#include "gambit_addrs.h"
#include "guest_mem.h"
#include "mod_config.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace offline_battle::vs_offline {

namespace {

std::atomic<uint32_t> s_latest_vpad_hold{0};
std::mutex s_ai_mutex;

ai::StageCollisionMesh s_stage_kcl;
ai::StageNavigator s_nav;
ai::PerceptionEngine s_perception;
ai::TeamDirector s_director_alpha;
ai::TeamDirector s_director_bravo;
std::array<ai::BotBrain, 8> s_bots;
std::array<bool, 8> s_slot_initialized{};
std::array<ai::Vec3, 8> s_last_pos{};
std::array<bool, 8> s_has_last_pos{};
std::array<bool, 8> s_prev_alive{};
std::array<bool, 8> s_prev_special_active{};
std::array<uint8_t, 8> s_prev_sub_pressed{};
std::array<bool, 8> s_logged_human_btns{};
std::array<std::string, 8> s_active_slot_names{};
std::array<BotTelemetrySnapshot, 8> s_telemetry{};

ai::RankedObjectiveState s_ranked_obj{};
ai::LearnedPlaystyleModel s_learned_cache{};
std::atomic<uint32_t> s_floor_ink_hits{0u};
std::atomic<uint32_t> s_expected_active_slots{addr::kPlayerSlotCount};
std::atomic<bool> s_vs_gameplay_live{false};
std::atomic<bool> s_vs_match_finished{false};
std::atomic<uint32_t> s_human_rally_until_frame{0u};
std::atomic<uint32_t> s_match_frames_atomic{0u};

bool s_ai_session_initialized = false;
bool s_spawns_calibrated = false;
bool s_has_alpha_spawn = false;
bool s_has_bravo_spawn = false;
bool s_timer_applied = false;
bool s_quit_scene_sent = false;
bool s_demo_flushed = false;
bool s_selfplay_flushed = false;
uint32_t s_logged_vs_phase = 0u;
std::array<bool, 8> s_selfplay_shooting{};
ai::Vec3 s_alpha_spawn{};
ai::Vec3 s_bravo_spawn{};
uint32_t s_match_frames = 0;
uint32_t s_test_quit_frame = 0;
uint32_t s_active_match_seed = 0x51A7BEEFu;

uint32_t read_test_quit_frame_env() {
    const char* env = std::getenv("RBREW_OFFLINE_TEST_QUIT_FRAME");
    if (!env || env[0] == '\0') return 0u;
    const unsigned long val = std::strtoul(env, nullptr, 10);
    return static_cast<uint32_t>(val);
}

void copy_slot_name(char (&dst)[24], const std::string& src) {
    const size_t n = std::min<size_t>(src.size(), sizeof(dst) - 1u);
    if (n > 0u) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

bool is_sane_world_pos_bounds(const ai::Vec3& p, const ai::Vec3& ref, float half_len) {
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
    const float bound = std::max(1200.0f, half_len * 2.5f);
    return p.dist_xz(ref) <= bound && std::abs(p.y - ref.y) <= bound;
}

bool is_sane_world_pos(const ai::Vec3& p, const ai::StageNavigator& nav) {
    const ai::Vec3 ref = nav.is_calibrated() ? nav.stage_center() : ai::Vec3{0.0f, 0.0f, 0.0f};
    return is_sane_world_pos_bounds(p, ref, nav.half_len());
}

// MUST only be called with s_ai_mutex UNLOCKED.
bool read_map_obj_world_pos(CPUState* cpu, uint8_t* mem, uint32_t obj, ai::Vec3* out_pos) {
    if (!cpu || !mem || !out_pos || !guest::mem_ok(mem, obj, 0x90u)) return false;

    const ai::Vec3 raw_pos{
        guest::read_f32(mem, obj + addr::kMapObjPosXOff, 0.0f),
        guest::read_f32(mem, obj + addr::kMapObjPosYOff, 0.0f),
        guest::read_f32(mem, obj + addr::kMapObjPosZOff, 0.0f),
    };
    const bool raw_zero = (raw_pos.x == 0.0f && raw_pos.y == 0.0f && raw_pos.z == 0.0f);

    const uint32_t old_r1 = cpu->r[1];
    const uint32_t scratch = (old_r1 - 0x40u) & ~0xFu;
    const uint32_t frame_sp = (scratch - 0x40u) & ~0xFu;
    if (guest::mem_ok(mem, frame_sp, 0x80u)) {
        guest::write32(mem, frame_sp, old_r1);
        guest::write_f32(mem, scratch + 0x00u, 0.0f);
        guest::write_f32(mem, scratch + 0x04u, 0.0f);
        guest::write_f32(mem, scratch + 0x08u, 0.0f);

        cpu->r[1] = frame_sp;
        const bool ok = guest::call_guest_with_frame(cpu, addr::kMapObjGetPos, {scratch, obj});
        cpu->r[1] = old_r1;

        if (ok) {
            const ai::Vec3 fn_pos{
                guest::read_f32(mem, scratch + 0x00u, 0.0f),
                guest::read_f32(mem, scratch + 0x04u, 0.0f),
                guest::read_f32(mem, scratch + 0x08u, 0.0f),
            };
            const bool fn_finite = std::isfinite(fn_pos.x) && std::isfinite(fn_pos.y) && std::isfinite(fn_pos.z);
            const bool fn_zero = (fn_pos.x == 0.0f && fn_pos.y == 0.0f && fn_pos.z == 0.0f);
            if (fn_finite && (!fn_zero || raw_zero)) {
                *out_pos = fn_pos;
                return true;
            }
        }
    }

    if (std::isfinite(raw_pos.x) && std::isfinite(raw_pos.y) && std::isfinite(raw_pos.z)) {
        *out_pos = raw_pos;
        return true;
    }
    return false;
}

bool try_trigger_guest_superjump(CPUState* cpu, uint8_t* mem, uint32_t jumping_player, uint32_t target_player,
                                 int target_slot) {
    if (!cpu || !mem || !jumping_player || !target_player || target_slot < 0 || target_slot >= 8) return false;
    if (!guest::mem_ok(mem, jumping_player, 0x700u) || !guest::mem_ok(mem, target_player, 0x700u)) return false;
    if (guest::read32(mem, jumping_player + addr::kPlayerDeadFlagOff, 1u) != 0u) return false;
    if (guest::read32(mem, jumping_player + addr::kPlayerSuperJumpStateOff, 1u) != 0u) return false;

    const uint32_t old_r1 = cpu->r[1];
    const uint32_t scratch = (old_r1 - 0x40u) & ~0xFu;
    const uint32_t frame_sp = (scratch - 0x40u) & ~0xFu;
    if (!guest::mem_ok(mem, frame_sp, 0x80u)) return false;

    guest::write32(mem, frame_sp, old_r1);
    guest::write_f32(mem, scratch + 0x00u, 0.0f);
    guest::write_f32(mem, scratch + 0x04u, 0.0f);
    guest::write_f32(mem, scratch + 0x08u, 0.0f);
    guest::write32(mem, scratch + 0x10u, 0u);

    cpu->r[1] = frame_sp;
    const bool ok1 =
        guest::call_guest_with_frame(cpu, addr::kPlayerSuperJumpPrepare, {target_player, scratch, scratch + 0x10u});
    const uint32_t param = guest::read32(mem, scratch + 0x10u, 0u);
    uint32_t exec_ret = 0u;
    bool ok2 = false;
    if (ok1) {
        ok2 = guest::call_guest_with_frame(cpu, addr::kPlayerSuperJumpExec,
                                           {jumping_player, scratch, param, static_cast<uint32_t>(target_slot), 0u},
                                           &exec_ret);
    }
    cpu->r[1] = old_r1;
    return ok1 && ok2 && exec_ret != 0u;
}

void force_offline_enl(uint8_t* mem) {
    const uint32_t enl = guest::read32(mem, addr::kEnlMgrPtr, 0u);
    if (guest::mem_ok(mem, enl, 0x50u)) {
        guest::write8(mem, enl + addr::kEnlOfflineFlagOff, 1u);
    }
}

uint32_t read_player_info_slot(const uint8_t* mem, uint32_t ginfo, uint32_t slot) {
    if (slot >= addr::kPlayerSlotCount) return 0u;
    const uint32_t ary = guest::read32(mem, ginfo + addr::kGameInfoPlayerInfoAryOff, 0u);
    if (!guest::mem_ok(mem, ary, addr::kPlayerSlotCount * 4u)) return 0u;
    return guest::read32(mem, ary + slot * 4u, 0u);
}

void reset_match_ai_state(const uint8_t* mem) {
    const auto cfg = ModConfigManager::instance().get_config();
    const int stage_id = ModConfigManager::instance().get_resolved_stage_id();

    s_nav.init_for_stage(stage_id, cfg.rule);

    // Resolve live stage internal name from Cmn::GameInfo (+0x1C) with fallback to kOfficialStages
    std::string stage_name = kOfficialStages[static_cast<size_t>(std::clamp(stage_id, 0, 15))].internal_name;
    const uint32_t ginfo = guest::read32(mem, addr::kGameInfoPtr, 0u);
    if (guest::mem_ok(mem, ginfo, 0x260u)) {
        const uint32_t stage_buf = guest::read32(mem, ginfo + addr::kGameInfoStageNameOff, 0u);
        const std::string live_stage = guest::read_cstr(mem, stage_buf, 64u);
        if (live_stage.size() >= 4u) {
            stage_name = live_stage;
        }
    }
    const char* mods_dir = (guest::g_host && guest::g_host->mods_dir) ? guest::g_host->mods_dir() : "";
    bool kcl_ok = s_stage_kcl.load_for_stage(mods_dir ? mods_dir : "", stage_name);
    if (!kcl_ok && stage_id >= 0 && stage_id < 16) {
        stage_name = kOfficialStages[static_cast<size_t>(stage_id)].internal_name;
        kcl_ok = s_stage_kcl.load_for_stage(mods_dir ? mods_dir : "", stage_name);
    }
    if (kcl_ok) {
        s_nav.attach_collision_mesh(&s_stage_kcl);
    } else {
        s_stage_kcl.clear();
        s_nav.attach_collision_mesh(nullptr);
    }
    if (ModConfigManager::instance().telemetry_log_enabled()) {
        std::fprintf(stderr, "[offline_battle] Native KCL load (%s): ok=%d tris=%zu\n", stage_name.c_str(),
                     kcl_ok ? 1 : 0, s_stage_kcl.triangle_count());
        std::fflush(stderr);
    }

    s_perception.reset();
    s_director_alpha.reset(0);
    s_director_bravo.reset(1);
    s_slot_initialized.fill(false);
    s_has_last_pos.fill(false);
    s_prev_alive.fill(false);
    s_prev_special_active.fill(false);
    s_prev_sub_pressed.fill(0u);
    s_logged_human_btns.fill(false);
    s_selfplay_shooting.fill(false);
    s_ranked_obj = ai::RankedObjectiveState{};
    s_ranked_obj.rule = cfg.rule;
    s_floor_ink_hits.store(0u, std::memory_order_relaxed);
    for (int i = 0; i < 8; ++i) {
        s_telemetry[static_cast<size_t>(i)] = BotTelemetrySnapshot{};
        s_telemetry[static_cast<size_t>(i)].slot = i;
    }
    ModConfigManager::instance().reset_telemetry();

    s_spawns_calibrated = false;
    s_has_alpha_spawn = false;
    s_has_bravo_spawn = false;
    s_timer_applied = false;
    s_quit_scene_sent = false;
    s_demo_flushed = false;
    s_selfplay_flushed = false;
    s_logged_vs_phase = 0u;
    s_vs_gameplay_live.store(false, std::memory_order_relaxed);
    s_vs_match_finished.store(false, std::memory_order_relaxed);
    s_human_rally_until_frame.store(0u, std::memory_order_relaxed);
    s_match_frames_atomic.store(0u, std::memory_order_relaxed);
    s_match_frames = 0;
    s_test_quit_frame = read_test_quit_frame_env();
    s_ai_session_initialized = true;
    if (ai::SelfPlayTrainer::instance().enabled()) {
        ai::SelfPlayTrainer::instance().begin_match(stage_id, cfg.rule);
        s_learned_cache = ai::SelfPlayTrainer::instance().champion_snapshot();
    } else {
        ai::ImitationManager::instance().begin_match(stage_id, cfg.rule);
        s_learned_cache = ai::ImitationManager::instance().snapshot_model();
    }

    if (guest::mem_ok(mem, ginfo, 0x260u)) {
        const uint32_t p0 = read_player_info_slot(mem, ginfo, 0u);
        if (guest::mem_ok(mem, p0, addr::kPlayerInfoSize)) {
            auto& sn0 = s_telemetry[0];
            sn0.active = true;
            sn0.slot = 0;
            sn0.team = 0;
            sn0.weapon_id = static_cast<int>(guest::read32(mem, p0 + addr::kPlayerInfoWeaponBlock, 1040u));
            copy_slot_name(sn0.name, !s_active_slot_names[0].empty() ? s_active_slot_names[0] : std::string("You"));
            sn0.role_name = "Human";
            sn0.state_name = "Active";
        }
        for (int s = 1; s < 8; ++s) {
            const uint32_t pinfo = read_player_info_slot(mem, ginfo, static_cast<uint32_t>(s));
            if (!guest::mem_ok(mem, pinfo, addr::kPlayerInfoSize)) continue;
            if (guest::read8(mem, pinfo + addr::kPlayerInfoValid, 0u) == 0u) continue;
            const int team = (guest::read32(mem, pinfo + addr::kPlayerInfoTeam, 0u) == 0u) ? 0 : 1;
            const int weapon_id = static_cast<int>(guest::read32(mem, pinfo + addr::kPlayerInfoWeaponBlock, 1040u));
            s_bots[static_cast<size_t>(s)].init(s, team, weapon_id, cfg.difficulty,
                                                s_active_match_seed ^ static_cast<uint32_t>(s * 0x9E3779B9u));
            s_slot_initialized[static_cast<size_t>(s)] = true;
            s_telemetry[static_cast<size_t>(s)].active = true;
            s_telemetry[static_cast<size_t>(s)].team = team;
            s_telemetry[static_cast<size_t>(s)].weapon_id = weapon_id;
            const std::string& nm = s_active_slot_names[static_cast<size_t>(s)];
            copy_slot_name(s_telemetry[static_cast<size_t>(s)].name,
                           !nm.empty() ? nm : (std::string("Bot ") + std::to_string(s)));
        }
    }
}

void write_virtual_input(uint8_t* mem, uint32_t player, const ai::Vec3& my_pos, const ai::BotControlOutput& out) {
    const uint32_t virt = guest::read32(mem, player + addr::kPlayerVirtInputPtrOff, 0u);
    if (!guest::mem_ok(mem, virt, 0x30u)) return;

    // Player::calcMove computes (mTargetPos - Player.pos) and moves toward mTargetPos
    // at mMoveSpeed (0..1) while horizontal distance > mStopRadius.
    const float horiz_len = std::sqrt(out.move_dir.x * out.move_dir.x + out.move_dir.z * out.move_dir.z);
    if (horiz_len > 0.02f) {
        const float dx = out.move_dir.x / horiz_len;
        const float dz = out.move_dir.z / horiz_len;
        const float dy = out.wall_swim ? std::max(out.move_dir.y, 1.35f) : out.move_dir.y;
        const float speed = std::clamp(horiz_len, 0.0f, 1.0f);
        guest::write_f32(mem, virt + addr::kVirtTargetPosOff, my_pos.x + dx * 100.0f);
        guest::write_f32(mem, virt + addr::kVirtTargetPosOff + 4u, my_pos.y + dy * 100.0f);
        guest::write_f32(mem, virt + addr::kVirtTargetPosOff + 8u, my_pos.z + dz * 100.0f);
        guest::write_f32(mem, virt + addr::kVirtStopRadiusOff, 0.5f);
        guest::write_f32(mem, virt + addr::kVirtMoveSpeedOff, speed);
    } else {
        guest::write_f32(mem, virt + addr::kVirtTargetPosOff, my_pos.x);
        guest::write_f32(mem, virt + addr::kVirtTargetPosOff + 4u, my_pos.y);
        guest::write_f32(mem, virt + addr::kVirtTargetPosOff + 8u, my_pos.z);
        guest::write_f32(mem, virt + addr::kVirtStopRadiusOff, 1.0f);
        guest::write_f32(mem, virt + addr::kVirtMoveSpeedOff, 0.0f);
    }

    guest::write_f32(mem, virt + addr::kVirtAimVecOff, out.aim_dir.x);
    guest::write_f32(mem, virt + addr::kVirtAimVecOff + 4u, out.aim_dir.y);
    guest::write_f32(mem, virt + addr::kVirtAimVecOff + 8u, out.aim_dir.z);
    guest::write_f32(mem, virt + addr::kVirtAimPitchOff, out.aim_pitch);

    guest::write8(mem, virt + addr::kVirtBtnSquidOff, out.squid ? 1u : 0u);
    guest::write8(mem, virt + addr::kVirtBtnJumpOff, out.jump ? 1u : 0u);
    guest::write8(mem, virt + addr::kVirtBtnShootOff, out.shoot ? 1u : 0u);
    guest::write8(mem, virt + addr::kVirtBtnSubOff, out.sub ? 1u : 0u);
    guest::write8(mem, virt + addr::kVirtSpecialOff, out.special ? 1u : 0u);
    guest::write8(mem, virt + addr::kVirtWallSwimOff, out.wall_swim ? 1u : 0u);

    // Keep bot virtual camera vector aligned with aim
    const uint32_t cam = guest::read32(mem, player + addr::kPlayerCameraPtrOff, 0u);
    if (guest::mem_ok(mem, cam, 0x1D0u)) {
        guest::write_f32(mem, cam + 0x1B8u, out.aim_dir.x);
        guest::write_f32(mem, cam + 0x1BCu, out.aim_dir.y);
        guest::write_f32(mem, cam + 0x1C0u, out.aim_dir.z);
        guest::write_f32(mem, cam + 0xFCu, out.aim_pitch);
    }
}

void configure_bot_player_flags(uint8_t* mem, uint32_t player, uint32_t slot) {
    if (!guest::mem_ok(mem, player, 0x8E0u)) return;
    if (slot == 0u && !ai::SelfPlayTrainer::instance().enabled()) {
        // Human Slot 0: hardware controller + behind camera (Player+0x7B0 = 0)
        guest::write32(mem, player + addr::kPlayerNetCtrlOff, 0u);
        guest::write32(mem, player + addr::kPlayerCtrlTypeOff, 0u);
        guest::write8(mem, player + addr::kPlayerInputSelOff, 0u);
    } else if (slot < 8u) {
        // AI Bots (and Slot 0 during self-play): driven by PlayerVirtualInput (Player+0x7B0 = 1)
        guest::write32(mem, player + addr::kPlayerNetCtrlOff, 0u);
        guest::write32(mem, player + addr::kPlayerCtrlTypeOff, (slot == 0u) ? 0u : 1u);
        guest::write8(mem, player + addr::kPlayerInputSelOff, 1u);
    }
}

// ---- Guest Hooks ----
SPLAT_DEFINE_GUEST_HOOK(PlayerMgrCreateHook)
SPLAT_DEFINE_GUEST_HOOK(PlayerMgrLoadHook)
SPLAT_DEFINE_GUEST_HOOK(PlayerMgrSetupCtrlsHook)
SPLAT_DEFINE_GUEST_HOOK(PlayerSetCtrlTypeHook)
SPLAT_DEFINE_GUEST_HOOK(PlayerBindNameHook)
SPLAT_DEFINE_GUEST_HOOK(PlayerCalcHook)
SPLAT_DEFINE_GUEST_HOOK(SeqVsExchangeClockHook)
SPLAT_DEFINE_GUEST_HOOK(SeqVsStartDemoCalcHook)
SPLAT_DEFINE_GUEST_HOOK(SeqVsInGameCalcHook)
SPLAT_DEFINE_GUEST_HOOK(SeqVsLastMinCalcHook)
SPLAT_DEFINE_GUEST_HOOK(SeqVsWaitFinishHook)
SPLAT_DEFINE_GUEST_HOOK(SeqVsResultCalcHook)
SPLAT_DEFINE_GUEST_HOOK(SeqVsExitHook)
SPLAT_DEFINE_GUEST_HOOK(HumanVpadCaptureHook)

MatchSummarySnapshot build_summary_locked(bool ended_early) {
    auto& mgr = ModConfigManager::instance();
    const auto cfg = mgr.get_config();
    MatchSummarySnapshot sum{};
    sum.valid = true;
    sum.stage_id = mgr.get_resolved_stage_id();
    sum.rule = cfg.rule;
    sum.difficulty = cfg.difficulty;
    sum.team_format = cfg.team_format;
    sum.elapsed_sec = static_cast<float>(s_match_frames) / 60.0f;
    sum.ended_early = ended_early;
    sum.slots = s_telemetry;
    return sum;
}

void flush_recorded_demos_once() {
    auto& sp = ai::SelfPlayTrainer::instance();
    if (sp.enabled()) {
        uint32_t frames = 0u;
        {
            std::lock_guard lock(s_ai_mutex);
            if (s_selfplay_flushed || !s_ai_session_initialized) return;
            s_selfplay_flushed = true;
            frames = s_match_frames;
        }
        const bool reached_target = sp.finish_match(frames);
        if (reached_target && guest::g_host && guest::g_host->request_quit) {
            guest::g_host->request_quit();
        }
        return;
    }
    const auto cfg = ModConfigManager::instance().get_config();
    if (!cfg.record_human_gameplay) return;
    {
        std::lock_guard lock(s_ai_mutex);
        if (s_demo_flushed) return;
        s_demo_flushed = true;
    }
    const uint32_t captured = ai::ImitationManager::instance().current_match_samples();
    // Save recorded match to human_demos.bin for sharing without overwriting the bundled 900-match AI model.
    if (captured >= 30u && ai::ImitationManager::instance().finish_match_and_train(false)) {
        if (ModConfigManager::instance().telemetry_log_enabled()) {
            std::fprintf(stderr, "[offline_battle] Recorded %u human frames -> saved for sharing (total=%u matches)\n",
                         captured, ai::ImitationManager::instance().local_recorded_matches());
            std::fflush(stderr);
        }
    }
}

void save_current_match_summary(bool ended_early) {
    MatchSummarySnapshot sum{};
    {
        std::lock_guard lock(s_ai_mutex);
        if (!s_ai_session_initialized) return;
        sum = build_summary_locked(ended_early);
    }
    ModConfigManager::instance().save_match_summary(sum);
    flush_recorded_demos_once();
}

// MUST only be called with s_ai_mutex UNLOCKED.
bool trigger_return_to_lobby_scene(CPUState* cpu, bool ended_early) {
    if (!cpu || !cpu->mem) return false;
    auto& mgr = ModConfigManager::instance();
    if (!mgr.is_match_active()) return false;

    MatchSummarySnapshot sum{};
    {
        std::lock_guard lock(s_ai_mutex);
        if (s_quit_scene_sent) return false;
        s_quit_scene_sent = true;
        sum = build_summary_locked(ended_early);
    }
    mgr.save_match_summary(sum);
    flush_recorded_demos_once();

    uint32_t ret = 0u;
    const uint32_t old_r1 = cpu->r[1];
    const uint32_t scratch = (old_r1 - 0x20u) & ~0xFu;
    const uint32_t frame_sp = (old_r1 - 0x40u) & ~0xFu;
    if (guest::mem_ok(cpu->mem, frame_sp, 0x40u)) {
        guest::write32(cpu->mem, frame_sp, old_r1);
        guest::write32(cpu->mem, scratch + 0x00u, addr::kSceneStrLobby);
        guest::write32(cpu->mem, scratch + 0x04u, addr::kSafeStringVtable);
        cpu->r[1] = frame_sp;
        guest::call_guest_with_frame(cpu, addr::kSceneMgrChangeSceneStr, {scratch}, &ret);
        if (ret == 0u) {
            guest::call_guest_with_frame(cpu, addr::kSceneMgrChangeSceneDirect, {scratch});
            ret = 2u;
        }
        cpu->r[1] = old_r1;
    }

    mgr.set_match_active(false);
    mgr.set_pending_offline_launch(false);
    s_vs_gameplay_live.store(false, std::memory_order_relaxed);
    s_vs_match_finished.store(false, std::memory_order_relaxed);
    s_human_rally_until_frame.store(0u, std::memory_order_relaxed);
    s_match_frames_atomic.store(0u, std::memory_order_relaxed);
    {
        std::lock_guard lock(s_ai_mutex);
        s_ai_session_initialized = false;
        s_timer_applied = false;
    }
    if (mgr.telemetry_log_enabled()) {
        std::fprintf(stderr, "[offline_battle] Quit match requested -> returning to Lobby (ret=%u)\n", ret);
        std::fflush(stderr);
    }
    return ret != 0u;
}

void PlayerMgrCreateHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    auto& mgr = ModConfigManager::instance();
    if (mgr.is_pending_offline_launch() && cpu && cpu->mem) {
        const uint32_t expected = s_expected_active_slots.load(std::memory_order_relaxed);
        if (expected >= 1u && expected < addr::kPlayerSlotCount) {
            const uint32_t ginfo = guest::read32(cpu->mem, addr::kGameInfoPtr, 0u);
            if (guest::mem_ok(cpu->mem, ginfo, 0x260u)) {
                for (uint32_t s = expected; s < addr::kPlayerSlotCount; ++s) {
                    const uint32_t s_info = read_player_info_slot(cpu->mem, ginfo, s);
                    if (guest::mem_ok(cpu->mem, s_info, addr::kPlayerInfoSize)) {
                        guest::write8(cpu->mem, s_info + addr::kPlayerInfoValid, 0u);
                    }
                }
                if (mgr.telemetry_log_enabled()) {
                    std::fprintf(
                        stderr,
                        "[offline_battle] PlayerMgrCreateHook: trimmed trailing dummy slots %u..7 (expected=%u)\n",
                        expected, expected);
                    std::fflush(stderr);
                }
            }
        }
    }

    Orig(cpu);
}

void PlayerMgrLoadHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    auto& mgr = ModConfigManager::instance();
    const bool was_pending = mgr.is_pending_offline_launch();
    if (was_pending && cpu && cpu->mem) {
        force_offline_enl(cpu->mem);
        mgr.set_can_start_here(false);
        mgr.set_match_active(true);
        mgr.set_pending_offline_launch(false);
        std::lock_guard lock(s_ai_mutex);
        reset_match_ai_state(cpu->mem);
    }
    if (was_pending && mgr.telemetry_log_enabled()) {
        std::fprintf(stderr, "[offline_battle] PlayerMgrLoadHook enter\n");
        std::fflush(stderr);
    }
    Orig(cpu);
    if (was_pending && mgr.telemetry_log_enabled()) {
        std::fprintf(stderr, "[offline_battle] PlayerMgrLoadHook exit\n");
        std::fflush(stderr);
    }
}

void PlayerMgrSetupCtrlsHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    auto& mgr = ModConfigManager::instance();
    if (mgr.is_match_active() && cpu && cpu->mem) {
        if (mgr.telemetry_log_enabled() && (s_logged_vs_phase & 0x01u) == 0u) {
            s_logged_vs_phase |= 0x01u;
            std::fprintf(stderr, "[offline_battle] PlayerMgrSetupCtrlsHook\n");
            std::fflush(stderr);
        }
        force_offline_enl(cpu->mem);
        const uint32_t main_mgr = guest::read32(cpu->mem, addr::kMainMgrPtr, 0u);
        if (guest::mem_ok(cpu->mem, main_mgr, 0x2D0u)) {
            guest::write32(cpu->mem, main_mgr + addr::kMainMgrLocalPlayerNumOff, 1u);
        }
    }
    Orig(cpu);
    if (mgr.is_match_active() && cpu && cpu->mem) {
        const uint32_t main_mgr = guest::read32(cpu->mem, addr::kMainMgrPtr, 0u);
        if (guest::mem_ok(cpu->mem, main_mgr, 0x2D0u)) {
            guest::write32(cpu->mem, main_mgr + addr::kMainMgrLocalPlayerNumOff, 1u);
        }
    }
}

void PlayerSetCtrlTypeHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t player = cpu ? cpu->r[3] : 0u;
    Orig(cpu);
    if (!ModConfigManager::instance().is_match_active() || !cpu || !cpu->mem) return;
    if (guest::mem_ok(cpu->mem, player, 0x8E0u)) {
        const uint32_t slot = guest::read32(cpu->mem, player + addr::kPlayerSlotIdxOff, 99u);
        if (slot < 8u) configure_bot_player_flags(cpu->mem, player, slot);
    }
}

void PlayerBindNameHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t player = cpu ? cpu->r[3] : 0u;
    Orig(cpu);
    if (!ModConfigManager::instance().is_match_active() || !cpu || !cpu->mem) return;
    if (guest::mem_ok(cpu->mem, player, 0x8E0u)) {
        const uint32_t slot = guest::read32(cpu->mem, player + addr::kPlayerSlotIdxOff, 99u);
        if (slot < 8u) {
            configure_bot_player_flags(cpu->mem, player, slot);
            std::lock_guard lock(s_ai_mutex);
            if (!s_ai_session_initialized) {
                reset_match_ai_state(cpu->mem);
            }
        }
    }
}

void record_post_calc_floor_ink(const uint8_t* mem, uint32_t player, uint32_t slot) {
    if (!mem || slot >= 8u || !guest::mem_ok(mem, player, 0x900u)) return;
    const float own_w = std::max(guest::read_f32(mem, player + addr::kPlayerFloorOwnInkSmoothOff, 0.0f),
                                 guest::read_f32(mem, player + addr::kPlayerFloorOwnInkRawOff, 0.0f));
    const float enemy_w = std::max(guest::read_f32(mem, player + addr::kPlayerFloorEnemyInkSmoothOff, 0.0f),
                                   guest::read_f32(mem, player + addr::kPlayerFloorEnemyInkRawOff, 0.0f));
    ai::InkSample samp = ai::InkSample::Neutral;
    if (own_w >= 0.45f && own_w >= enemy_w) {
        samp = ai::InkSample::Friendly;
    } else if (enemy_w > 0.15f) {
        samp = ai::InkSample::Enemy;
    }

    std::lock_guard lock(s_ai_mutex);
    if (s_ai_session_initialized) {
        s_perception.record_live_floor_ink(static_cast<int>(slot), samp, own_w, enemy_w);
        if (own_w > 0.15f || enemy_w > 0.15f) {
            s_floor_ink_hits.fetch_add(1u, std::memory_order_relaxed);
        }
    }
}

int read_map_obj_list(const uint8_t* mem, uint32_t class_id_addr, uint32_t* out_ptrs, int max_ptrs) {
    if (!mem || !out_ptrs || max_ptrs <= 0) return 0;
    const uint32_t main_mgr = guest::read32(mem, addr::kMainMgrPtr, 0u);
    if (!guest::mem_ok(mem, main_mgr, 0x270u)) return 0;
    const uint32_t map_obj_mgr = guest::read32(mem, main_mgr + addr::kMainMgrMapObjMgrOff, 0u);
    if (!guest::mem_ok(mem, map_obj_mgr, 0x200u)) return 0;

    const uint32_t class_id = guest::read32(mem, class_id_addr, 0xFFFFFFFFu);
    if (class_id > 0x4000u) return 0;
    const uint32_t type_idx_addr = map_obj_mgr + class_id + addr::kMapObjMgrTypeIdxBaseOff;
    if (!guest::mem_ok(mem, type_idx_addr, 1u)) return 0;
    const uint8_t list_idx = guest::read8(mem, type_idx_addr, 0xFFu);
    if (list_idx == 0xFFu) return 0;

    const uint32_t lists_ary = guest::read32(mem, map_obj_mgr + addr::kMapObjMgrListsAryOff, 0u);
    const uint32_t hdr_slot_addr = lists_ary + static_cast<uint32_t>(list_idx) * 4u;
    if (!guest::mem_ok(mem, hdr_slot_addr, 4u)) return 0;
    const uint32_t list_hdr = guest::read32(mem, hdr_slot_addr, 0u);
    if (!guest::mem_ok(mem, list_hdr, 8u)) return 0;

    const uint32_t count = guest::read32(mem, list_hdr + 0x00u, 0u);
    const uint32_t items_ary = guest::read32(mem, list_hdr + 0x04u, 0u);
    if (count == 0u || count > 64u || !guest::mem_ok(mem, items_ary, count * 4u)) return 0;

    int found = 0;
    for (uint32_t i = 0u; i < count && found < max_ptrs; ++i) {
        const uint32_t obj = guest::read32(mem, items_ary + i * 4u, 0u);
        if (obj != 0u) out_ptrs[found++] = obj;
    }
    return found;
}

void log_ranked_obj_diag(CPUState* cpu, uint8_t* mem, uint32_t player, BattleRule rule, uint32_t frame) {
    uint32_t class_id_addr = 0u;
    switch (rule) {
    case BattleRule::SplatZones: class_id_addr = addr::kPaintAreaClassIdAddr; break;
    case BattleRule::TowerControl: class_id_addr = addr::kVictoryLiftClassIdAddr; break;
    case BattleRule::Rainmaker: class_id_addr = addr::kGachihokoClassIdAddr; break;
    default: return;
    }

    const uint32_t main_mgr = guest::read32(mem, addr::kMainMgrPtr, 0u);
    const uint32_t map_obj_mgr =
        guest::mem_ok(mem, main_mgr, 0x270u) ? guest::read32(mem, main_mgr + addr::kMainMgrMapObjMgrOff, 0u) : 0u;
    const uint32_t class_id = guest::read32(mem, class_id_addr, 0xFFFFFFFFu);
    uint8_t list_idx = 0xFFu;
    uint32_t lists_ary = 0u;
    uint32_t list_hdr = 0u;
    uint32_t hdr_count = 0u;
    uint32_t items_ary = 0u;
    uint32_t obj0 = 0u;

    if (guest::mem_ok(mem, map_obj_mgr, 0x200u) && class_id <= 0x4000u) {
        list_idx = guest::read8(mem, map_obj_mgr + class_id + addr::kMapObjMgrTypeIdxBaseOff, 0xFFu);
        lists_ary = guest::read32(mem, map_obj_mgr + addr::kMapObjMgrListsAryOff, 0u);
        if (list_idx != 0xFFu) {
            list_hdr = guest::read32(mem, lists_ary + static_cast<uint32_t>(list_idx) * 4u, 0u);
            if (guest::mem_ok(mem, list_hdr, 8u)) {
                hdr_count = guest::read32(mem, list_hdr + 0x00u, 0u);
                items_ary = guest::read32(mem, list_hdr + 0x04u, 0u);
                if (guest::mem_ok(mem, items_ary, 4u)) {
                    obj0 = guest::read32(mem, items_ary, 0u);
                }
            }
        }
    }

    ai::Vec3 raw_pos{};
    ai::Vec3 fn_pos{};
    if (obj0 && guest::mem_ok(mem, obj0, 0x90u)) {
        raw_pos = {
            guest::read_f32(mem, obj0 + addr::kMapObjPosXOff, 0.0f),
            guest::read_f32(mem, obj0 + addr::kMapObjPosYOff, 0.0f),
            guest::read_f32(mem, obj0 + addr::kMapObjPosZOff, 0.0f),
        };
        read_map_obj_world_pos(cpu, mem, obj0, &fn_pos);
    }

    ai::Vec3 pmgr_lift_pos{};
    const uint32_t pmgr =
        guest::mem_ok(mem, player, 0xB0u) ? guest::read32(mem, player + addr::kPlayerMgrBackPtrOff, 0u) : 0u;
    if (guest::mem_ok(mem, pmgr, 0x338u)) {
        pmgr_lift_pos = {
            guest::read_f32(mem, pmgr + addr::kPlayerMgrLiftPosXOff, 0.0f),
            guest::read_f32(mem, pmgr + addr::kPlayerMgrLiftPosXOff + 4u, 0.0f),
            guest::read_f32(mem, pmgr + addr::kPlayerMgrLiftPosXOff + 8u, 0.0f),
        };
    }

    std::fprintf(stderr,
                 "[offline_battle] [obj-diag] f=%u rule=%d main=0x%08X mom=0x%08X cid=0x%X idx=%u lists=0x%08X "
                 "hdr=0x%08X cnt=%u items=0x%08X obj0=0x%08X raw=(%.1f,%.1f,%.1f) fn=(%.1f,%.1f,%.1f) "
                 "pmgr=(%.1f,%.1f,%.1f)\n",
                 frame, static_cast<int>(rule), main_mgr, map_obj_mgr, class_id, static_cast<unsigned>(list_idx),
                 lists_ary, list_hdr, hdr_count, items_ary, obj0, raw_pos.x, raw_pos.y, raw_pos.z, fn_pos.x, fn_pos.y,
                 fn_pos.z, pmgr_lift_pos.x, pmgr_lift_pos.y, pmgr_lift_pos.z);
    std::fflush(stderr);
}

// MUST only be called with s_ai_mutex UNLOCKED.
bool poll_ranked_objective(CPUState* cpu, uint8_t* mem, uint32_t player, BattleRule rule, const ai::Vec3& nav_ref,
                           float nav_half_len, float nav_world_scale,
                           const std::array<ai::PlayerObservation, 8>& obs_all, ai::RankedObjectiveState* out_state) {
    if (!mem || !out_state) return false;
    *out_state = ai::RankedObjectiveState{};
    out_state->rule = rule;

    if (rule == BattleRule::TowerControl) {
        uint32_t lift = 0u;
        int n = read_map_obj_list(mem, addr::kVictoryLiftClassIdAddr, &lift, 1);
        if (n == 0) n = read_map_obj_list(mem, addr::kVictoryLiftAltClassIdAddr, &lift, 1);

        ai::Vec3 pos{};
        bool pos_ok = false;
        if (n > 0 && lift != 0u && read_map_obj_world_pos(cpu, mem, lift, &pos) &&
            is_sane_world_pos_bounds(pos, nav_ref, nav_half_len)) {
            pos_ok = true;
        } else {
            const uint32_t pmgr =
                guest::mem_ok(mem, player, 0xB0u) ? guest::read32(mem, player + addr::kPlayerMgrBackPtrOff, 0u) : 0u;
            if (guest::mem_ok(mem, pmgr, 0x338u)) {
                const ai::Vec3 pmgr_pos{
                    guest::read_f32(mem, pmgr + addr::kPlayerMgrLiftPosXOff, 0.0f),
                    guest::read_f32(mem, pmgr + addr::kPlayerMgrLiftPosXOff + 4u, 0.0f),
                    guest::read_f32(mem, pmgr + addr::kPlayerMgrLiftPosXOff + 8u, 0.0f),
                };
                const bool non_zero = (pmgr_pos.x != 0.0f || pmgr_pos.y != 0.0f || pmgr_pos.z != 0.0f);
                if (non_zero && is_sane_world_pos_bounds(pmgr_pos, nav_ref, nav_half_len)) {
                    pos = pmgr_pos;
                    pos_ok = true;
                }
            }
        }

        if (pos_ok) {
            out_state->valid = true;
            out_state->rule = BattleRule::TowerControl;
            out_state->primary_pos = pos;
            out_state->has_primary_pos = true;
            if (lift != 0u && guest::mem_ok(mem, lift, 0x268u)) {
                const uint32_t raw_owner = guest::read32(mem, lift + addr::kVictoryLiftOwnerOff, 2u);
                out_state->owner_team = (raw_owner <= 1u) ? static_cast<int>(raw_owner) : -1;
            }
            return true;
        }
        return false;
    } else if (rule == BattleRule::Rainmaker) {
        uint32_t hoko = 0u;
        if (read_map_obj_list(mem, addr::kGachihokoClassIdAddr, &hoko, 1) > 0 && guest::mem_ok(mem, hoko, 0x220u)) {
            ai::Vec3 pos{};
            if (read_map_obj_world_pos(cpu, mem, hoko, &pos) && is_sane_world_pos_bounds(pos, nav_ref, nav_half_len)) {
                out_state->valid = true;
                out_state->rule = BattleRule::Rainmaker;
                out_state->primary_pos = pos;
                out_state->has_primary_pos = true;

                // Read exact native Rainmaker barrier/pickup state (+0x1C8) and carrier slot (+0x20C)
                const int8_t raw_hoko_state =
                    static_cast<int8_t>(guest::read8(mem, hoko + addr::kGachihokoStateOff, 0xFFu));
                out_state->gachihoko_state =
                    (raw_hoko_state >= 0 && raw_hoko_state <= 2) ? static_cast<int>(raw_hoko_state) : -1;

                const int32_t native_carrier =
                    static_cast<int32_t>(guest::read32(mem, hoko + addr::kGachihokoCarrierSlotOff, 0xFFFFFFFFu));
                int resolved_carrier = -1;
                if (native_carrier >= 0 && native_carrier < 8 && obs_all[static_cast<size_t>(native_carrier)].valid &&
                    obs_all[static_cast<size_t>(native_carrier)].alive) {
                    resolved_carrier = native_carrier;
                } else if (out_state->gachihoko_state == 2) {
                    const float ws = std::max(1.0f, nav_world_scale);
                    float best_d = 2.8f * ws;
                    for (const auto& p : obs_all) {
                        if (!p.valid || !p.alive) continue;
                        const float d = p.pos.dist(pos);
                        if (d < best_d) {
                            best_d = d;
                            resolved_carrier = p.slot;
                        }
                    }
                }
                out_state->carrier_slot = resolved_carrier;
                out_state->owner_team = (resolved_carrier >= 0 && resolved_carrier < 8)
                                            ? obs_all[static_cast<size_t>(resolved_carrier)].team
                                            : -1;
                return true;
            }
        }
        return false;
    } else if (rule == BattleRule::SplatZones) {
        std::array<uint32_t, 2> zones{};
        int n = read_map_obj_list(mem, addr::kPaintAreaClassIdAddr, zones.data(), 2);
        if (n == 0) n = read_map_obj_list(mem, addr::kPaintAreaAltClassIdAddr, zones.data(), 2);
        int valid_zones = 0;
        for (int i = 0; i < n; ++i) {
            const uint32_t pa = zones[static_cast<size_t>(i)];
            if (!guest::mem_ok(mem, pa, 0x170u)) continue;
            ai::Vec3 pos{
                guest::read_f32(mem, pa + addr::kPaintAreaPosXOff),
                guest::read_f32(mem, pa + addr::kPaintAreaPosYOff),
                guest::read_f32(mem, pa + addr::kPaintAreaPosZOff),
            };
            if (!is_sane_world_pos_bounds(pos, nav_ref, nav_half_len)) {
                if (!read_map_obj_world_pos(cpu, mem, pa, &pos) ||
                    !is_sane_world_pos_bounds(pos, nav_ref, nav_half_len)) {
                    continue;
                }
            }
            const float hx =
                std::clamp(std::abs(guest::read_f32(mem, pa + addr::kPaintAreaHalfXOff, 8.0f)), 2.5f, 200.0f);
            const float hz =
                std::clamp(std::abs(guest::read_f32(mem, pa + addr::kPaintAreaHalfZOff, 8.0f)), 2.5f, 200.0f);
            const uint32_t raw_owner = guest::read32(mem, pa + addr::kPaintAreaOwnerOff, 2u);
            out_state->zone_centers[static_cast<size_t>(valid_zones)] = pos;
            out_state->zone_half_x[static_cast<size_t>(valid_zones)] = hx;
            out_state->zone_half_z[static_cast<size_t>(valid_zones)] = hz;
            out_state->zone_radii[static_cast<size_t>(valid_zones)] = std::max(hx, hz);
            out_state->zone_owner[static_cast<size_t>(valid_zones)] =
                (raw_owner <= 1u) ? static_cast<int>(raw_owner) : -1;
            ++valid_zones;
        }
        if (valid_zones > 0) {
            out_state->valid = true;
            out_state->rule = BattleRule::SplatZones;
            out_state->zone_count = valid_zones;
            out_state->primary_pos = (valid_zones == 2)
                                         ? ai::lerp(out_state->zone_centers[0], out_state->zone_centers[1], 0.5f)
                                         : out_state->zone_centers[0];
            out_state->has_primary_pos = true;
            return true;
        }
        return false;
    }
    return false;
}

void PlayerCalcHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    auto& mgr = ModConfigManager::instance();
    if (!mgr.is_match_active() || !cpu || !cpu->mem) {
        Orig(cpu);
        return;
    }

    uint8_t* mem = cpu->mem;
    const uint32_t player = cpu->r[3];
    if (!guest::mem_ok(mem, player, 0x900u)) {
        Orig(cpu);
        return;
    }

    const uint32_t slot = guest::read32(mem, player + addr::kPlayerSlotIdxOff, 99u);
    if (mgr.telemetry_log_enabled() && (s_logged_vs_phase & 0x02u) == 0u) {
        s_logged_vs_phase |= 0x02u;
        std::fprintf(stderr, "[offline_battle] PlayerCalcHook first entry slot=%u\n", slot);
        std::fflush(stderr);
    }
    if (slot == 0u && mgr.consume_quit_match_request()) {
        if (trigger_return_to_lobby_scene(cpu, true)) {
            return;
        }
    }
    if (slot < 8u) {
        std::unique_lock<std::mutex> lock(s_ai_mutex);
        if (!s_ai_session_initialized) {
            reset_match_ai_state(mem);
        }

        // Keep local flags locked safely so bots never turn into controller-less puppets
        configure_bot_player_flags(mem, player, slot);
        s_perception.ingest_live_player(mem, player, s_match_frames);

        const auto& obs_all = s_perception.observations();
        const auto& me = obs_all[slot];

        // Live stage spawn calibration on frame 1..10 once Alpha & Bravo coordinates are seen
        if (!s_spawns_calibrated && me.valid) {
            if (me.team == 0 && !s_has_alpha_spawn) {
                s_alpha_spawn = me.pos;
                s_has_alpha_spawn = true;
            } else if (me.team == 1 && !s_has_bravo_spawn) {
                s_bravo_spawn = me.pos;
                s_has_bravo_spawn = true;
            }
            if (s_has_alpha_spawn && s_has_bravo_spawn) {
                s_nav.calibrate_from_spawns(s_alpha_spawn, s_bravo_spawn);
                s_spawns_calibrated = true;
                if (ModConfigManager::instance().get_config().use_learned_ai) {
                    const auto wps = ai::ImitationManager::instance().get_stage_waypoints_uv(s_nav.stage_id());
                    if (!wps.empty()) {
                        s_nav.inject_learned_waypoints(wps, 0);
                    }
                }
                if (mgr.telemetry_log_enabled()) {
                    std::fprintf(stderr,
                                 "[offline_battle] Stage %d calibrated spawns: Alpha=(%.1f,%.1f,%.1f) "
                                 "Bravo=(%.1f,%.1f,%.1f) kclNavCells=%d\n",
                                 s_nav.stage_id(), s_alpha_spawn.x, s_alpha_spawn.y, s_alpha_spawn.z, s_bravo_spawn.x,
                                 s_bravo_spawn.y, s_bravo_spawn.z, s_nav.kcl_nav_walkable_count());
                }
            }
        }

        const auto cfg = mgr.get_config();
        if (slot == 0u) {
            ++s_match_frames;
            s_match_frames_atomic.store(s_match_frames, std::memory_order_relaxed);
            if (s_test_quit_frame > 0u && s_match_frames == s_test_quit_frame) {
                if (mgr.telemetry_log_enabled()) {
                    std::fprintf(stderr, "[offline_battle] Test quit frame %u reached -> requesting early quit\n",
                                 s_test_quit_frame);
                    std::fflush(stderr);
                }
                mgr.request_quit_match();
            }
            if (cfg.rule != BattleRule::TurfWar && (!s_ranked_obj.valid || (s_match_frames % 4u) == 1u)) {
                const ai::Vec3 nav_ref = s_nav.is_calibrated() ? s_nav.stage_center() : ai::Vec3{};
                const float nav_half_len = s_nav.half_len();
                const float nav_world_scale = s_nav.world_scale();
                const std::array<ai::PlayerObservation, 8> obs_copy = obs_all;
                const uint32_t frame_now = s_match_frames;
                const bool want_diag = mgr.telemetry_log_enabled() && (frame_now == 121u || frame_now == 721u);

                lock.unlock();
                ai::RankedObjectiveState polled{};
                const bool got = poll_ranked_objective(cpu, mem, player, cfg.rule, nav_ref, nav_half_len,
                                                       nav_world_scale, obs_copy, &polled);
                if (!got && want_diag) {
                    log_ranked_obj_diag(cpu, mem, player, cfg.rule, frame_now);
                }
                lock.lock();
                if (got) {
                    s_ranked_obj = polled;
                }
            }
            const uint32_t custom_frames = ai::SelfPlayTrainer::instance().enabled()
                                               ? ai::SelfPlayTrainer::instance().match_tick_limit()
                                               : match_timer_frames(cfg.timer_preset);
            const float total_frames = (custom_frames > 0u)
                                           ? static_cast<float>(custom_frames)
                                           : ((cfg.rule == BattleRule::TurfWar) ? (180.0f * 60.0f) : (300.0f * 60.0f));
            const float progress = std::clamp(static_cast<float>(s_match_frames) / total_frames, 0.0f, 1.0f);
            const bool selfplay = ai::SelfPlayTrainer::instance().enabled();
            if (!selfplay && (s_match_frames % 120u) == 1u) {
                s_learned_cache = ai::ImitationManager::instance().snapshot_model();
            }
            const ai::LearnedPlaystyleModel* lm_alpha =
                selfplay ? ai::SelfPlayTrainer::instance().model_for_team(0)
                         : ((cfg.use_learned_ai && s_learned_cache.total_samples >= 200u) ? &s_learned_cache : nullptr);
            const ai::LearnedPlaystyleModel* lm_bravo =
                selfplay ? ai::SelfPlayTrainer::instance().model_for_team(1) : lm_alpha;
            const float imit_w =
                selfplay ? ai::SelfPlayTrainer::instance().imitation_weight()
                         : (cfg.use_learned_ai ? (static_cast<float>(std::clamp(cfg.imitation_strength, 0, 100)) / 100.0f)
                                               : 0.0f);

            const auto& obs_now = s_perception.observations();
            const bool human_in_slot0 = !selfplay;
            const bool human_rally_active =
                human_in_slot0 && (s_match_frames < s_human_rally_until_frame.load(std::memory_order_relaxed));
            s_director_alpha.update(0, cfg.rule, cfg.difficulty, progress, obs_now, s_nav, s_match_frames,
                                    &s_ranked_obj, &s_perception, lm_alpha, imit_w, human_in_slot0,
                                    human_rally_active);
            s_director_bravo.update(1, cfg.rule, cfg.difficulty, progress, obs_now, s_nav, s_match_frames,
                                    &s_ranked_obj, &s_perception, lm_bravo, imit_w, false, false);

            // Populate Slot 0 human scoreboard/telemetry snapshot & record human gameplay demo samples
            const uint8_t act_sq = guest::read8(mem, player + addr::kPlayerActSquidOff, 0u);
            const uint8_t act_jp = guest::read8(mem, player + addr::kPlayerActJumpOff, 0u);
            const uint8_t act_sh = guest::read8(mem, player + addr::kPlayerActShootOff, 0u);
            const uint8_t act_sb = guest::read8(mem, player + addr::kPlayerActSubOff, 0u);
            const bool human_match_started = guest::read8(mem, player + addr::kPlayerMatchStartedOff, 0u) != 0u;
            const bool human_gameplay_active =
                human_match_started && s_vs_gameplay_live.load(std::memory_order_relaxed) &&
                !s_vs_match_finished.load(std::memory_order_relaxed);
            if (!selfplay && cfg.record_human_gameplay && human_gameplay_active && me.alive && s_spawns_calibrated &&
                (s_match_frames % 4u) == 0u) {
                const ai::BotSenseSnapshot h_sense = s_perception.evaluate_for_bot(
                    0, s_nav, ai::profile_for(Difficulty::Hard), s_match_frames, &s_ranked_obj);
                ai::DemoSample ds{};
                ds.stage_id = static_cast<uint8_t>(std::clamp(s_nav.stage_id(), 0, 15));
                ds.rule = static_cast<uint8_t>(cfg.rule);
                ds.weapon_class = static_cast<uint8_t>(ai::get_weapon_profile(me.weapon_id).wclass);
                uint8_t af = 0u;
                if (act_sh != 0u) af |= 0x01u;
                if (act_sq != 0u || me.submerged) af |= 0x02u;
                if (act_jp != 0u) af |= 0x04u;
                if (act_sb != 0u) af |= 0x08u;
                if (me.special_active) af |= 0x10u;
                ds.action_flags = af;
                ai::world_to_team_uv(me.pos, s_nav, me.team, ds.rel_u, ds.rel_v, ds.rel_y);
                ds.aim_pitch = std::asin(std::clamp(me.forward.y, -0.95f, 0.95f));
                ai::extract_imitation_features(me, h_sense, s_director_alpha.directive_for(0), s_nav, progress,
                                               ds.features);
                ai::ImitationManager::instance().record_sample(ds);
            }
            if (!selfplay) {
                auto& sn0 = s_telemetry[0];
                sn0.active = true;
                sn0.slot = 0;
                sn0.team = 0;
                sn0.weapon_id = me.weapon_id;
                copy_slot_name(sn0.name, !s_active_slot_names[0].empty() ? s_active_slot_names[0] : std::string("You"));
                sn0.role_name = "Human";
                sn0.state_name = me.alive ? (me.submerged ? "Squid" : "Active") : "Respawning";
                sn0.pos_x = me.pos.x;
                sn0.pos_y = me.pos.y;
                sn0.pos_z = me.pos.z;
                sn0.ink_frac = me.ink_norm;
                sn0.damage = me.damage;
                if (s_has_last_pos[0] && me.alive && s_prev_alive[0]) {
                    const float d = me.pos.dist_xz(s_last_pos[0]);
                    const float max_step = 6.0f * s_nav.world_scale();
                    if (d < max_step) sn0.dist_moved += d;
                }
                s_last_pos[0] = me.pos;
                s_has_last_pos[0] = true;
                if (s_prev_alive[0] && !me.alive) ++sn0.deaths;
                s_prev_alive[0] = me.alive;
                if (act_sh) ++sn0.paint_ticks;
                if (act_sb && !s_prev_sub_pressed[0]) ++sn0.subs_used;
                s_prev_sub_pressed[0] = act_sb ? 1u : 0u;
                if (me.special_active && !s_prev_special_active[0]) ++sn0.specials_used;
                s_prev_special_active[0] = me.special_active;
                if (me.alive) {
                    const float sample = (me.submerged || act_sq) ? 1.0f : 0.0f;
                    sn0.swim_frac = sn0.swim_frac * 0.985f + sample * 0.015f;
                }
                mgr.update_telemetry(0, sn0);
            }

            if (mgr.telemetry_log_enabled()) {
                // Verify live Slot 0 action offsets on human inputs if pressed
                if (act_sq && !s_logged_human_btns[0]) {
                    s_logged_human_btns[0] = true;
                    std::fprintf(stderr, "[offline_battle] Human verified act +0xFD (Squid)=%u\n", act_sq);
                }
                if (act_jp && !s_logged_human_btns[1]) {
                    s_logged_human_btns[1] = true;
                    std::fprintf(stderr, "[offline_battle] Human verified act +0xC4 (Jump)=%u\n", act_jp);
                }
                if (act_sh && !s_logged_human_btns[2]) {
                    s_logged_human_btns[2] = true;
                    std::fprintf(stderr, "[offline_battle] Human verified act +0xD8 (Shoot)=%u\n", act_sh);
                }
                if (act_sb && !s_logged_human_btns[3]) {
                    s_logged_human_btns[3] = true;
                    std::fprintf(stderr, "[offline_battle] Human verified act +0xDD (Sub)=%u\n", act_sb);
                }

                if ((s_match_frames % 120u) == 1u) {
                    std::fprintf(
                        stderr,
                        "[offline_battle] t=%.1fs Diff=%s Stage=%s Fmt=%s kclTris=%zu floorInkHits=%u BotsActive:\n",
                        static_cast<float>(s_match_frames) / 60.0f, difficulty_name(cfg.difficulty),
                        kOfficialStages[static_cast<size_t>(s_nav.stage_id())].display_name,
                        team_format_name(cfg.team_format), s_stage_kcl.triangle_count(),
                        s_floor_ink_hits.load(std::memory_order_relaxed));
                    if (cfg.rule != BattleRule::TurfWar && s_ranked_obj.valid) {
                        std::fprintf(stderr,
                                     "  [obj] rule=%s primary=(%.1f,%.1f,%.1f) owner=%d carrier=%d hokoState=%d "
                                     "zones=%d zoneOwners=(%d,%d) zone0=(%.1f,%.1f,%.1f) half=(%.1f,%.1f)\n",
                                     rule_name(cfg.rule), s_ranked_obj.primary_pos.x, s_ranked_obj.primary_pos.y,
                                     s_ranked_obj.primary_pos.z, s_ranked_obj.owner_team, s_ranked_obj.carrier_slot,
                                     s_ranked_obj.gachihoko_state, s_ranked_obj.zone_count, s_ranked_obj.zone_owner[0],
                                     s_ranked_obj.zone_owner[1], s_ranked_obj.zone_centers[0].x,
                                     s_ranked_obj.zone_centers[0].y, s_ranked_obj.zone_centers[0].z,
                                     s_ranked_obj.zone_half_x[0], s_ranked_obj.zone_half_z[0]);
                    }
                    for (int b = 1; b < 8; ++b) {
                        const auto& sn = s_telemetry[static_cast<size_t>(b)];
                        if (!sn.active) continue;
                        std::fprintf(stderr,
                                     "  slot=%d team=%d wpn=%d role=%s state=%s pos=(%.1f,%.1f,%.1f) "
                                     "dist=%.1f ink=%.2f dmg=%.1f shoot=%d swim=%.2f sub=%d sp=%d sj=%d unstk=%d\n",
                                     sn.slot, sn.team, sn.weapon_id, sn.role_name, sn.state_name, sn.pos_x, sn.pos_y,
                                     sn.pos_z, sn.dist_moved, sn.ink_frac, sn.damage, sn.paint_ticks, sn.swim_frac,
                                     sn.subs_used, sn.specials_used, sn.superjumps_used, sn.unstuck_count);
                    }
                    std::fflush(stderr);
                }
            }
        }
        if (slot > 0u || ai::SelfPlayTrainer::instance().enabled()) {
            const bool selfplay = ai::SelfPlayTrainer::instance().enabled();
            auto& brain = s_bots[slot];
            if (!s_slot_initialized[slot]) {
                brain.init(static_cast<int>(slot), me.team, me.weapon_id, cfg.difficulty,
                           s_active_match_seed ^ static_cast<uint32_t>(slot * 0x9E3779B9u));
                s_slot_initialized[slot] = true;
            }
            brain.set_difficulty(cfg.difficulty);

            const bool match_started = guest::read8(mem, player + addr::kPlayerMatchStartedOff, 0u) != 0u;
            bool slot0_started = match_started;
            if (slot != 0u && obs_all[0].valid && obs_all[0].player_ptr != 0u &&
                guest::mem_ok(mem, obs_all[0].player_ptr, 0x500u)) {
                slot0_started = guest::read8(mem, obs_all[0].player_ptr + addr::kPlayerMatchStartedOff, 0u) != 0u;
            }
            const bool gameplay_active =
                match_started && slot0_started && s_vs_gameplay_live.load(std::memory_order_relaxed) &&
                !s_vs_match_finished.load(std::memory_order_relaxed);
            if (!gameplay_active) {
                ai::BotControlOutput idle_out{};
                idle_out.aim_dir = me.forward.normalized_xz({0.0f, 0.0f, (me.team == 0) ? -1.0f : 1.0f});
                write_virtual_input(mem, player, me.pos, idle_out);
                guest::write8(mem, player + addr::kPlayerSpecialReqByteOff, 0u);
                guest::write32(mem, player + addr::kPlayerSpecialHoldCntOff, 0u);
                s_selfplay_shooting[slot] = false;
            } else {
                const ai::DifficultyProfile prof = ai::profile_for(cfg.difficulty);
                const ai::BotSenseSnapshot sense =
                    s_perception.evaluate_for_bot(static_cast<int>(slot), s_nav, prof, s_match_frames, &s_ranked_obj);
                const auto& dir_mgr = (me.team == 0) ? s_director_alpha : s_director_bravo;
                const auto& dir = dir_mgr.directive_for(static_cast<int>(slot));

                const uint32_t custom_frames = selfplay ? ai::SelfPlayTrainer::instance().match_tick_limit()
                                                        : match_timer_frames(cfg.timer_preset);
                const float total_frames =
                    (custom_frames > 0u) ? static_cast<float>(custom_frames)
                                         : ((cfg.rule == BattleRule::TurfWar) ? (180.0f * 60.0f) : (300.0f * 60.0f));
                const float bot_progress = std::clamp(static_cast<float>(s_match_frames) / total_frames, 0.0f, 1.0f);
                const ai::LearnedPlaystyleModel* lm_ptr =
                    selfplay
                        ? ai::SelfPlayTrainer::instance().model_for_team(me.team)
                        : ((cfg.use_learned_ai && s_learned_cache.total_samples >= 200u) ? &s_learned_cache : nullptr);
                const float imit_w =
                    selfplay
                        ? ai::SelfPlayTrainer::instance().imitation_weight()
                        : (cfg.use_learned_ai
                               ? (static_cast<float>(std::clamp(cfg.imitation_strength, 0, 100)) / 100.0f)
                               : 0.0f);

                const ai::BotControlOutput out = brain.tick(obs_all, sense, dir, s_nav, dir_mgr.node_crowd_penalties(),
                                                            1.0f / 60.0f, s_match_frames, lm_ptr, imit_w, bot_progress);
                write_virtual_input(mem, player, me.pos, out);
                s_selfplay_shooting[slot] = out.shoot;
                if (selfplay && me.alive && s_spawns_calibrated && (s_match_frames % 12u) == 0u) {
                    float sp_feat[ai::kImitFeatureDim]{};
                    ai::extract_imitation_features(me, sense, dir, s_nav, bot_progress, sp_feat);
                    ai::SelfPlayTrainer::instance().record_bot_action(s_match_frames, me.team, sp_feat, out);
                }

                // Wire Special activation via native PlayerCalcInput bytes (+0x0E3 / +0x4E8)
                if (out.special && me.special_ready && !me.special_active) {
                    guest::write8(mem, player + addr::kPlayerSpecialReqByteOff, 1u);
                    guest::write32(mem, player + addr::kPlayerSpecialHoldCntOff, 1u);
                }
                if (!s_prev_special_active[slot] && me.special_active && mgr.telemetry_log_enabled()) {
                    std::fprintf(stderr, "[offline_battle] Bot slot=%u activated Special natively!\n", slot);
                    std::fflush(stderr);
                }
                s_prev_special_active[slot] = me.special_active;

                // Queue Super Jump guest invocation outside s_ai_mutex
                uint32_t sj_target_ptr = 0u;
                const int sj_slot = out.superjump_target_slot;
                if (sj_slot >= 0 && sj_slot < 8 && obs_all[static_cast<size_t>(sj_slot)].valid &&
                    obs_all[static_cast<size_t>(sj_slot)].alive) {
                    sj_target_ptr = obs_all[static_cast<size_t>(sj_slot)].player_ptr;
                }

                // Telemetry tracking
                auto& snap = s_telemetry[slot];
                snap.active = true;
                snap.slot = static_cast<int>(slot);
                snap.team = me.team;
                snap.weapon_id = brain.weapon_set_id();
                if (snap.name[0] == '\0') {
                    const std::string& nm = s_active_slot_names[slot];
                    copy_slot_name(snap.name, !nm.empty() ? nm : (std::string("Bot ") + std::to_string(slot)));
                }
                snap.role_name = ai::role_name(brain.role());
                snap.state_name = ai::state_name(brain.state());
                snap.pos_x = me.pos.x;
                snap.pos_y = me.pos.y;
                snap.pos_z = me.pos.z;
                snap.ink_frac = me.ink_norm;
                snap.damage = me.damage;
                snap.unstuck_count = brain.unstuck_count();
                if (s_has_last_pos[slot] && me.alive && s_prev_alive[slot]) {
                    const float d = me.pos.dist_xz(s_last_pos[slot]);
                    const float max_step = 6.0f * s_nav.world_scale();
                    if (d < max_step) snap.dist_moved += d;
                }
                s_last_pos[slot] = me.pos;
                s_has_last_pos[slot] = true;
                if (s_prev_alive[slot] && !me.alive) {
                    ++snap.deaths;
                }
                s_prev_alive[slot] = me.alive;

                if (out.shoot) ++snap.paint_ticks;
                if (brain.state() == ai::BotState::EngageEnemy) ++snap.engage_ticks;
                if (out.sub) ++snap.subs_used;
                if (out.special) ++snap.specials_used;
                if (me.alive) {
                    const float sample = out.squid ? 1.0f : 0.0f;
                    snap.swim_frac = snap.swim_frac * 0.985f + sample * 0.015f;
                }
                mgr.update_telemetry(static_cast<int>(slot), snap);

                if (selfplay && slot == 0u && s_spawns_calibrated) {
                    std::array<ai::InkSample, 8> foot_ink{};
                    std::array<int, 8> unstucks{};
                    for (int b = 0; b < 8; ++b) {
                        foot_ink[static_cast<size_t>(b)] = s_perception.live_floor_ink(b);
                        unstucks[static_cast<size_t>(b)] = s_bots[static_cast<size_t>(b)].unstuck_count();
                    }
                    ai::SelfPlayTrainer::instance().record_tick(s_match_frames, obs_all, foot_ink, unstucks,
                                                                s_selfplay_shooting, s_ranked_obj, s_nav);
                }

                if (sj_slot >= 0 && sj_target_ptr != 0u) {
                    lock.unlock();
                    const bool sj_ok = try_trigger_guest_superjump(cpu, mem, player, sj_target_ptr, sj_slot);
                    if (sj_ok) {
                        lock.lock();
                        ++s_telemetry[slot].superjumps_used;
                        mgr.update_telemetry(static_cast<int>(slot), s_telemetry[slot]);
                        lock.unlock();
                    }
                    Orig(cpu);
                    record_post_calc_floor_ink(mem, player, slot);
                    return;
                }
            }
        }
    }

    Orig(cpu);
    if (slot < 8u) {
        record_post_calc_floor_ink(mem, player, slot);
    }
}

bool handle_seq_vs_tick(CPUState* cpu, uint32_t seq_ptr, bool force_write_limit) {
    auto& mgr = ModConfigManager::instance();
    if ((!mgr.is_match_active() && !mgr.is_pending_offline_launch()) || !cpu || !cpu->mem ||
        !guest::mem_ok(cpu->mem, seq_ptr, 0x2B0u)) {
        return false;
    }
    if (mgr.is_match_active() && mgr.consume_quit_match_request()) {
        if (trigger_return_to_lobby_scene(cpu, true)) {
            return true;
        }
    }
    const auto cfg = mgr.get_config();
    const uint32_t custom_frames = ai::SelfPlayTrainer::instance().enabled()
                                       ? ai::SelfPlayTrainer::instance().match_tick_limit()
                                       : match_timer_frames(cfg.timer_preset);
    if (custom_frames > 0u) {
        bool write_now = force_write_limit;
        bool log_now = false;
        {
            std::lock_guard lock(s_ai_mutex);
            if (!s_timer_applied) {
                s_timer_applied = true;
                write_now = true;
                log_now = true;
            }
        }
        if (write_now) {
            guest::write32(cpu->mem, seq_ptr + addr::kSeqVSGameLimitFrameOff, custom_frames);
        }
        if (log_now && mgr.telemetry_log_enabled()) {
            std::fprintf(stderr, "[offline_battle] Applied custom match timer: %s (%u frames)\n",
                         match_timer_name(cfg.timer_preset), custom_frames);
            std::fflush(stderr);
        }
    }
    return false;
}

void SeqVsExchangeClockHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t seq_ptr = (cpu && cpu->r[3]) ? cpu->r[3] : 0u;
    s_vs_gameplay_live.store(false, std::memory_order_relaxed);
    auto& mgr = ModConfigManager::instance();
    if (mgr.is_match_active() && mgr.telemetry_log_enabled() && (s_logged_vs_phase & 0x04u) == 0u) {
        s_logged_vs_phase |= 0x04u;
        std::fprintf(stderr, "[offline_battle] SeqVsExchangeClockHook first entry\n");
        std::fflush(stderr);
    }
    if (handle_seq_vs_tick(cpu, seq_ptr, true)) {
        return;
    }
    Orig(cpu);
}

void SeqVsStartDemoCalcHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t seq_ptr = (cpu && cpu->r[3]) ? cpu->r[3] : 0u;
    s_vs_gameplay_live.store(false, std::memory_order_relaxed);
    Orig(cpu);

    auto& mgr = ModConfigManager::instance();
    if (!mgr.is_match_active() || !ai::SelfPlayTrainer::instance().enabled() || !cpu || !cpu->mem || !seq_ptr) {
        return;
    }
    static const bool fast_intro = []() {
        const char* v = std::getenv("OFFLINE_BATTLE_SELFPLAY_FAST_INTRO");
        return !(v && v[0] == '0');
    }();
    if (!fast_intro) return;

    bool calibrated = false;
    {
        std::lock_guard lock(s_ai_mutex);
        calibrated = s_spawns_calibrated;
    }
    if (calibrated && guest::mem_ok(cpu->mem, seq_ptr, 0x2A0u)) {
        const uint32_t cd = guest::read32(cpu->mem, seq_ptr + addr::kSeqVSIntroCountdownOff, 0u);
        if (cd > 240u && cd < 2000u) {
            guest::write32(cpu->mem, seq_ptr + addr::kSeqVSIntroCountdownOff, 240u);
        }
    }
}

void SeqVsInGameCalcHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t seq_ptr = (cpu && cpu->r[3]) ? cpu->r[3] : 0u;
    auto& mgr = ModConfigManager::instance();
    if (mgr.is_match_active() && mgr.telemetry_log_enabled() && (s_logged_vs_phase & 0x08u) == 0u) {
        s_logged_vs_phase |= 0x08u;
        std::fprintf(stderr, "[offline_battle] SeqVsInGameCalcHook first entry\n");
        std::fflush(stderr);
    }
    if (handle_seq_vs_tick(cpu, seq_ptr, false)) {
        return;
    }
    Orig(cpu);
    if (mgr.is_match_active() && cpu && cpu->mem && guest::mem_ok(cpu->mem, seq_ptr, 0x2B0u)) {
        const uint32_t game_frame = guest::read32(cpu->mem, seq_ptr + addr::kSeqVSGameFrameOff, 0u);
        if (!s_vs_match_finished.load(std::memory_order_relaxed) && game_frame > 0u) {
            s_vs_gameplay_live.store(true, std::memory_order_relaxed);
        }
    }
}

void SeqVsLastMinCalcHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t seq_ptr = (cpu && cpu->r[3]) ? cpu->r[3] : 0u;
    auto& mgr = ModConfigManager::instance();
    if (handle_seq_vs_tick(cpu, seq_ptr, false)) {
        return;
    }
    Orig(cpu);
    if (mgr.is_match_active() && !s_vs_match_finished.load(std::memory_order_relaxed)) {
        s_vs_gameplay_live.store(true, std::memory_order_relaxed);
    }
}

void SeqVsWaitFinishHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    auto& mgr = ModConfigManager::instance();
    if (mgr.is_match_active()) {
        s_vs_gameplay_live.store(false, std::memory_order_relaxed);
        s_vs_match_finished.store(true, std::memory_order_relaxed);
        if (mgr.telemetry_log_enabled() && (s_logged_vs_phase & 0x10u) == 0u) {
            s_logged_vs_phase |= 0x10u;
            std::fprintf(stderr, "[offline_battle] SeqVsWaitFinishHook -> locking bots\n");
            std::fflush(stderr);
        }
    }
    Orig(cpu);
}

void SeqVsResultCalcHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t seq_ptr = (cpu && cpu->r[3]) ? cpu->r[3] : 0u;
    auto& mgr = ModConfigManager::instance();
    if (mgr.is_match_active()) {
        s_vs_gameplay_live.store(false, std::memory_order_relaxed);
        s_vs_match_finished.store(true, std::memory_order_relaxed);
    }
    Orig(cpu);

    if (mgr.is_match_active() && cpu && cpu->mem && guest::mem_ok(cpu->mem, seq_ptr, 0x260u)) {
        const uint32_t state_frames = guest::read32(cpu->mem, seq_ptr + addr::kSeqVSStateFramesOff, 0u);
        const bool selfplay = ai::SelfPlayTrainer::instance().enabled();
        const uint32_t wait_frames = selfplay ? 10u : 240u;
        const uint32_t direct_frames = selfplay ? 30u : 360u;
        if (state_frames >= wait_frames) {
            save_current_match_summary(false);
            uint32_t ret = 0u;
            const uint32_t old_r1 = cpu->r[1];
            const uint32_t scratch = (old_r1 - 0x20u) & ~0xFu;
            const uint32_t frame_sp = (old_r1 - 0x40u) & ~0xFu;
            if (guest::mem_ok(cpu->mem, frame_sp, 0x40u)) {
                guest::write32(cpu->mem, frame_sp, old_r1);
                guest::write32(cpu->mem, scratch + 0x00u, addr::kSceneStrLobby);
                guest::write32(cpu->mem, scratch + 0x04u, addr::kSafeStringVtable);
                cpu->r[1] = frame_sp;
                guest::call_guest_with_frame(cpu, addr::kSceneMgrChangeSceneStr, {scratch}, &ret);
                if (ret == 0u && state_frames >= direct_frames) {
                    guest::call_guest_with_frame(cpu, addr::kSceneMgrChangeSceneDirect, {scratch});
                    ret = 2u;
                }
                cpu->r[1] = old_r1;
            }
            if (ret != 0u) {
                mgr.set_match_active(false);
                mgr.set_pending_offline_launch(false);
                s_vs_gameplay_live.store(false, std::memory_order_relaxed);
                s_vs_match_finished.store(false, std::memory_order_relaxed);
                s_human_rally_until_frame.store(0u, std::memory_order_relaxed);
                s_match_frames_atomic.store(0u, std::memory_order_relaxed);
                {
                    std::lock_guard lock(s_ai_mutex);
                    s_ai_session_initialized = false;
                    s_timer_applied = false;
                }
                if (mgr.telemetry_log_enabled()) {
                    std::fprintf(stderr,
                                 "[offline_battle] SeqVsResultCalcHook: results complete (state_frames=%u ret=%u), "
                                 "returning to Lobby\n",
                                 state_frames, ret);
                    std::fflush(stderr);
                }
            }
        }
    }
}

void SeqVsExitHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    auto& mgr = ModConfigManager::instance();
    const bool was_offline_match = mgr.is_match_active();
    const uint32_t seq_ptr = (cpu && cpu->r[3]) ? cpu->r[3] : 0u;

    if (was_offline_match && cpu && cpu->mem && guest::mem_ok(cpu->mem, seq_ptr, 0xB70u)) {
        save_current_match_summary(false);
        // Force exit router case 5 = "Lobby" before Orig(cpu) switches on seq_ptr + 0xB68
        guest::write32(cpu->mem, seq_ptr + addr::kSeqVSExitTargetOff, 5u);
    }

    Orig(cpu);

    if (was_offline_match) {
        mgr.set_match_active(false);
        mgr.set_pending_offline_launch(false);
        s_vs_gameplay_live.store(false, std::memory_order_relaxed);
        s_vs_match_finished.store(false, std::memory_order_relaxed);
        s_human_rally_until_frame.store(0u, std::memory_order_relaxed);
        s_match_frames_atomic.store(0u, std::memory_order_relaxed);
        std::lock_guard lock(s_ai_mutex);
        s_ai_session_initialized = false;
        s_timer_applied = false;
    }
}

void HumanVpadCaptureHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t vpad_buf = cpu ? cpu->r[4] : 0u;
    Orig(cpu);
    auto& mgr = ModConfigManager::instance();
    if (!mgr.is_match_active() || ai::SelfPlayTrainer::instance().enabled() || !cpu || !cpu->mem || !vpad_buf) {
        return;
    }
    if (guest::mem_ok(cpu->mem, vpad_buf, 12u)) {
        const uint32_t hold = guest::read32(cpu->mem, vpad_buf + 0x00u, 0u);
        const uint32_t trig = guest::read32(cpu->mem, vpad_buf + 0x04u, 0u);
        s_latest_vpad_hold.store(hold, std::memory_order_relaxed);
        if ((trig & 0x0200u) != 0u) { // Wii U VPAD_BUTTON_UP ("C'mon! / To Me!")
            const uint32_t now_f = s_match_frames_atomic.load(std::memory_order_relaxed);
            s_human_rally_until_frame.store(now_f + 600u, std::memory_order_relaxed);
            if (mgr.telemetry_log_enabled()) {
                std::fprintf(stderr, "[offline_battle] Human D-pad Up ('To Me!') rally active for 10s (f=%u)\n",
                             now_f);
                std::fflush(stderr);
            }
        }
    }
}

} // namespace

int prepare_offline_game_info(CPUState* cpu, uint8_t* mem, int requested_stage_id, BattleRule rule,
                              uint32_t roster_seed, TeamFormat team_format, WeaponPool weapon_pool) {
    if (!mem || !cpu) return -1;

    const uint32_t ginfo = guest::read32(mem, addr::kGameInfoPtr, 0u);
    if (!guest::mem_ok(mem, ginfo, 0x260u)) return -1;

    int stage_id = requested_stage_id;
    if (stage_id < 0 || stage_id > 15) {
        stage_id = static_cast<int>(roster_seed % 16u);
    }

    // Validate stage entry cleanly against MushMapInfo::findById (020194D4 returns Entry* or 0)
    std::string stage_name = kOfficialStages[static_cast<size_t>(stage_id)].internal_name;
    const uint32_t mush_holder = guest::read32(mem, addr::kMushDataHolderPtr, 0u);
    if (guest::mem_ok(mem, mush_holder, 0x20u)) {
        const uint32_t map_info_mgr = guest::read32(mem, mush_holder + addr::kMushHolderMapInfoOff, 0u);
        if (map_info_mgr) {
            uint32_t entry_ptr = 0;
            guest::call_guest_with_frame(cpu, addr::kMushMapInfoFindById,
                                         {map_info_mgr, static_cast<uint32_t>(stage_id)}, &entry_ptr);
            if (!entry_ptr) {
                stage_id = 0; // Safe fallback to Urchin Underpass
                stage_name = kOfficialStages[0].internal_name;
                guest::call_guest_with_frame(cpu, addr::kMushMapInfoFindById, {map_info_mgr, 0u}, &entry_ptr);
            }
            if (guest::mem_ok(mem, entry_ptr, 0x20u)) {
                const uint32_t name_ptr = guest::read32(mem, entry_ptr + 0x14u, 0u);
                const std::string live_name = guest::read_cstr(mem, name_ptr, 48u);
                if (live_name.size() >= 4u) {
                    stage_name = live_name;
                }
            }
        }
    }

    // Populate Cmn::GameInfo::mStageName (ginfo + 0x1C sead::BufferedSafeString) for SeqMgrVSGame::loadStage
    const uint32_t stage_buf = guest::read32(mem, ginfo + addr::kGameInfoStageNameOff, 0u);
    const uint32_t stage_cap = guest::read32(mem, ginfo + addr::kGameInfoStageNameOff + 8u, 0u);
    if (!stage_buf || stage_cap < 2u || stage_cap > 512u || !guest::mem_ok(mem, stage_buf, stage_cap)) {
        if (ModConfigManager::instance().telemetry_log_enabled()) {
            std::fprintf(stderr, "[offline_battle] ERROR: Invalid GameInfo::mStageName buf=0x%08X cap=%u\n", stage_buf,
                         stage_cap);
            std::fflush(stderr);
        }
        return -1;
    }
    const uint32_t copy_len = std::min<uint32_t>(static_cast<uint32_t>(stage_name.size()), stage_cap - 1u);
    for (uint32_t i = 0; i < copy_len; ++i) {
        guest::write8(mem, stage_buf + i, static_cast<uint8_t>(stage_name[i]));
    }
    guest::write8(mem, stage_buf + copy_len, 0u);

    force_offline_enl(mem);

    guest::write32(mem, ginfo + addr::kGameInfoSubModeOffset, 0u);
    guest::write32(mem, ginfo + addr::kGameInfoModeOffset, (rule == BattleRule::TurfWar) ? 0u : 1u);
    guest::write32(mem, ginfo + addr::kGameInfoRuleOffset, native_game_info_rule(rule));

    const uint32_t slot0_info = read_player_info_slot(mem, ginfo, 0u);
    if (!guest::mem_ok(mem, slot0_info, addr::kPlayerInfoSize)) {
        if (ModConfigManager::instance().telemetry_log_enabled()) {
            std::fprintf(stderr, "[offline_battle] ERROR: Invalid PlayerInfo slot 0 (0x%08X)\n", slot0_info);
            std::fflush(stderr);
        }
        return -1;
    }

    const bool selfplay = ai::SelfPlayTrainer::instance().enabled();
    if (selfplay) {
        team_format = TeamFormat::Standard4v4;
    }

    // Preserve Slot 0 Alpha team (human in normal mode; mirrored bot in self-play)
    guest::write32(mem, slot0_info + addr::kPlayerInfoIndex, 0u);
    guest::write8(mem, slot0_info + addr::kPlayerInfoValid, 1u);
    guest::write32(mem, slot0_info + addr::kPlayerInfoTeam, 0u);
    s_active_match_seed = roster_seed ? roster_seed : 0x51A7BEEFu;
    std::array<int, 4> mirrored_wpns{};
    if (selfplay) {
        mirrored_wpns = ai::SelfPlayTrainer::instance().pick_mirrored_team_weapons(s_active_match_seed);
        guest::call_guest_with_frame(
            cpu, addr::kPlayerInfoApplyWeapon,
            {slot0_info + addr::kPlayerInfoWeaponBlock, static_cast<uint32_t>(mirrored_wpns[0])});
    }
    const int player_weapon_id = static_cast<int>(guest::read32(mem, slot0_info + addr::kPlayerInfoWeaponBlock, 1040u));

    std::array<uint8_t, addr::kPlayerInfoSize> template_bytes{};
    for (uint32_t i = 0; i < addr::kPlayerInfoSize; ++i) {
        template_bytes[i] = guest::read8(mem, slot0_info + i, 0u);
    }

    int populated_slots = 1;
    uint32_t next_slot = 1u;
    s_active_slot_names.fill("");
    s_active_slot_names[0] = selfplay ? "Alpha-0" : "You";
    const auto roster = ModConfigManager::instance().resolve_roster(s_active_match_seed, player_weapon_id);
    for (size_t i = 0; i < roster.size(); ++i) {
        auto bot = roster[i].spec;
        if (selfplay) {
            bot.weapon_set_id = mirrored_wpns[static_cast<size_t>(bot.slot) % 4u];
        }
        const std::string& resolved_name = roster[i].name;
        if (!slot_active_for_format(team_format, bot.slot)) continue;
        if (next_slot >= addr::kPlayerSlotCount) break;

        const uint32_t target_slot = next_slot++;
        const uint32_t s_info = read_player_info_slot(mem, ginfo, target_slot);
        if (!s_info || s_info == slot0_info || !guest::mem_ok(mem, s_info, addr::kPlayerInfoSize)) continue;

        for (uint32_t b = 0; b < addr::kPlayerInfoSize; ++b) {
            guest::write8(mem, s_info + b, template_bytes[b]);
        }

        s_active_slot_names[target_slot] = resolved_name;
        guest::write32(mem, s_info + addr::kPlayerInfoIndex, target_slot);
        guest::write8(mem, s_info + addr::kPlayerInfoValid, 1u);
        guest::write_utf16_be(mem, s_info + addr::kPlayerInfoName, 16u, resolved_name.c_str());
        guest::write16(mem, s_info + addr::kPlayerInfoNameTerm, 0u);
        guest::write32(mem, s_info + addr::kPlayerInfoTeam, static_cast<uint32_t>(bot.team));
        guest::write32(mem, s_info + addr::kPlayerInfoModelType, bot.model_type);
        guest::write32(mem, s_info + addr::kPlayerInfoSkinCol, bot.skin_col);
        guest::write32(mem, s_info + addr::kPlayerInfoEyeCol, bot.eye_col);
        guest::write16(mem, s_info + addr::kPlayerInfoRankU16, static_cast<uint16_t>(bot.level));

        guest::call_guest_with_frame(cpu, addr::kGearDataInit, {s_info + addr::kPlayerInfoShoesBlock, bot.shoes_id});
        guest::call_guest_with_frame(cpu, addr::kGearDataInit,
                                     {s_info + addr::kPlayerInfoClothesBlock, bot.clothes_id});
        guest::call_guest_with_frame(cpu, addr::kGearDataInit, {s_info + addr::kPlayerInfoHeadBlock, bot.head_id});
        guest::call_guest_with_frame(cpu, addr::kPlayerInfoApplyWeapon,
                                     {s_info + addr::kPlayerInfoWeaponBlock, static_cast<uint32_t>(bot.weapon_set_id)});

        if (ModConfigManager::instance().telemetry_log_enabled()) {
            const auto& wp = ai::get_weapon_profile(bot.weapon_set_id);
            std::fprintf(stderr,
                         "  [roster] slot=%u team=%d name='%s' model=%u skin=%u eye=%u wpn=%d(%s) "
                         "gear=(H:%u C:%u S:%u) lv=%u\n",
                         target_slot, bot.team, resolved_name.c_str(), bot.model_type, bot.skin_col, bot.eye_col,
                         bot.weapon_set_id, wp.code_name, bot.head_id, bot.clothes_id, bot.shoes_id, bot.level);
        }
        ++populated_slots;
    }

    for (uint32_t s = next_slot; s < addr::kPlayerSlotCount; ++s) {
        const uint32_t s_info = read_player_info_slot(mem, ginfo, s);
        if (s_info && s_info != slot0_info && guest::mem_ok(mem, s_info, addr::kPlayerInfoSize)) {
            guest::write8(mem, s_info + addr::kPlayerInfoValid, 0u);
        }
    }

    if (ModConfigManager::instance().telemetry_log_enabled()) {
        std::fprintf(stderr,
                     "[offline_battle] Prepared GameInfo: stage_id=%d (%s) rule=%s (%u) fmt=%s pool=%s slots=%d "
                     "seed=0x%08X\n",
                     stage_id, stage_name.c_str(), rule_name(rule), static_cast<uint32_t>(rule),
                     team_format_name(team_format), weapon_pool_name(weapon_pool), populated_slots,
                     s_active_match_seed);
        std::fflush(stderr);
    }

    s_expected_active_slots.store(static_cast<uint32_t>(populated_slots), std::memory_order_relaxed);
    ModConfigManager::instance().set_resolved_stage_id(stage_id);
    ModConfigManager::instance().set_pending_offline_launch(true);
    return stage_id;
}

void on_human_vpad_frame(const uint8_t* /*mem*/) {
    // Kept lightweight; VPADRead guest hook captures VPADStatus directly into s_latest_vpad_hold
}

uint32_t latest_vpad_hold() {
    return s_latest_vpad_hold.load(std::memory_order_relaxed);
}

void install(const SplatModHost* host) {
    PlayerMgrCreateHook::InstallAt(host, addr::kPlayerMgrCreate, HookPriority::HIGH);
    PlayerMgrLoadHook::InstallAt(host, addr::kPlayerMgrLoad, HookPriority::HIGH);
    PlayerMgrSetupCtrlsHook::InstallAt(host, addr::kPlayerMgrSetupControls, HookPriority::HIGH);
    PlayerSetCtrlTypeHook::InstallAt(host, addr::kPlayerSetCtrlType, HookPriority::HIGH);
    PlayerBindNameHook::InstallAt(host, addr::kPlayerBindNameHook, HookPriority::HIGH);
    PlayerCalcHook::InstallAt(host, addr::kPlayerCalc, HookPriority::HIGH);
    SeqVsExchangeClockHook::InstallAt(host, addr::kSeqVSExchangeClock, HookPriority::HIGH);
    SeqVsStartDemoCalcHook::InstallAt(host, addr::kSeqVSStartDemoCalc, HookPriority::HIGH);
    SeqVsInGameCalcHook::InstallAt(host, addr::kSeqVSInGameCalc, HookPriority::HIGH);
    SeqVsLastMinCalcHook::InstallAt(host, addr::kSeqVSLastMinCalc, HookPriority::HIGH);
    SeqVsWaitFinishHook::InstallAt(host, addr::kSeqVSWaitFinish, HookPriority::HIGH);
    SeqVsResultCalcHook::InstallAt(host, addr::kSeqVSResultCalc, HookPriority::HIGH);
    SeqVsExitHook::InstallAt(host, addr::kSeqVSExitRouter, HookPriority::HIGH);
    HumanVpadCaptureHook::InstallAt(host, addr::kVpadReadAddr, HookPriority::LOW);
}

void uninstall(const SplatModHost* host) {
    HumanVpadCaptureHook::Uninstall(host);
    SeqVsExitHook::Uninstall(host);
    SeqVsResultCalcHook::Uninstall(host);
    SeqVsWaitFinishHook::Uninstall(host);
    SeqVsLastMinCalcHook::Uninstall(host);
    SeqVsInGameCalcHook::Uninstall(host);
    SeqVsStartDemoCalcHook::Uninstall(host);
    SeqVsExchangeClockHook::Uninstall(host);
    PlayerCalcHook::Uninstall(host);
    PlayerBindNameHook::Uninstall(host);
    PlayerSetCtrlTypeHook::Uninstall(host);
    PlayerMgrSetupCtrlsHook::Uninstall(host);
    PlayerMgrLoadHook::Uninstall(host);
    PlayerMgrCreateHook::Uninstall(host);
}

} // namespace offline_battle::vs_offline
