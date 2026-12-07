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
#include "stage_previews.h"
#include "vs_offline_hooks.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <vector>

#define REQUIRE(cond)                                                                                                  \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond);                                  \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (0)

namespace {

using namespace offline_battle;
using namespace offline_battle::ai;

void test_weapons_and_roster() {
    const auto& cat = weapon_catalog();
    REQUIRE(cat.size() >= 20);
    std::set<WeaponClass> classes_seen;
    for (const auto& wp : cat) {
        REQUIRE(wp.weapon_set_id >= 1000);
        REQUIRE(wp.special != SpecialWeaponKind::Inkstrike);
        REQUIRE(wp.effective_range > 4.0f);
        REQUIRE(wp.projectile_speed > 10.0f);
        classes_seen.insert(wp.wclass);
    }
    REQUIRE(classes_seen.count(WeaponClass::Shooter) > 0);
    REQUIRE(classes_seen.count(WeaponClass::Roller) > 0);
    REQUIRE(classes_seen.count(WeaponClass::Charger) > 0);
    REQUIRE(classes_seen.count(WeaponClass::Slosher) > 0);
    REQUIRE(classes_seen.count(WeaponClass::Splatling) > 0);

    const auto roster = generate_bot_roster(12345u);
    int alpha_cnt = 0;
    int bravo_cnt = 0;
    for (const auto& b : roster) {
        REQUIRE(b.slot >= 1 && b.slot <= 7);
        REQUIRE(b.head_id >= 1000 && b.clothes_id >= 1000 && b.shoes_id >= 1000);
        if (b.team == 0)
            ++alpha_cnt;
        else
            ++bravo_cnt;
    }
    REQUIRE(alpha_cnt == 3);
    REQUIRE(bravo_cnt == 4);

    // Verify 100+ unique bot names and independent multi-seed randomization
    REQUIRE(bot_name_pool_size() >= 100u);
    std::set<std::string> all_names;
    for (size_t i = 0; i < bot_name_pool_size(); ++i) {
        const char* nm = bot_name_at(i);
        REQUIRE(nm && std::strlen(nm) > 0 && std::strlen(nm) <= 15);
        all_names.insert(nm);
    }
    REQUIRE(all_names.size() >= 100u);

    const auto r1 = generate_bot_roster(0x11112222u);
    const auto r2 = generate_bot_roster(0x88889999u);
    std::set<std::string> r1_names;
    int diffs = 0;
    for (size_t i = 0; i < 7; ++i) {
        REQUIRE(r1[i].model_type <= 2u);
        REQUIRE(r1[i].skin_col <= 6u);
        REQUIRE(r1[i].eye_col <= 7u);
        r1_names.insert(r1[i].name);
        if (std::string(r1[i].name) != r2[i].name || r1[i].weapon_set_id != r2[i].weapon_set_id ||
            r1[i].head_id != r2[i].head_id || r1[i].model_type != r2[i].model_type) {
            ++diffs;
        }
    }
    REQUIRE(r1_names.size() == 7u);
    REQUIRE(diffs >= 5);

    // Verify exact Cmn::PlayerInfo & PlayerVirtualInput ABI offsets
    static_assert(addr::kPlayerInfoSize == 0xECu);
    static_assert(addr::kPlayerInfoTeam == 0x30u);
    static_assert(addr::kPlayerInfoModelType == 0x34u);
    static_assert(addr::kPlayerInfoSkinCol == 0x38u);
    static_assert(addr::kPlayerInfoEyeCol == 0x3Cu);
    static_assert(addr::kPlayerInfoRankU16 == 0xD8u);
    static_assert(addr::kVirtTargetPosOff == 0x04u);
    static_assert(addr::kVirtStopRadiusOff == 0x10u);
    static_assert(addr::kVirtMoveSpeedOff == 0x14u);
}

void test_all_16_stage_graphs_and_astar() {
    for (int stage_id = 0; stage_id < 16; ++stage_id) {
        StageNavigator nav;
        nav.init_for_stage(stage_id, BattleRule::TurfWar);
        nav.calibrate_from_spawns({-52.0f, 1.0f, 75.0f}, {52.0f, 1.5f, -75.0f});
        REQUIRE(nav.is_calibrated());
        REQUIRE(nav.nodes().size() >= 16);

        const std::vector<float> zero_crowd(nav.nodes().size(), 0.0f);
        const auto path = nav.find_path_astar(0, 18, 0, zero_crowd);
        REQUIRE(path.size() >= 3);
        REQUIRE(path.front() == 0);
        REQUIRE(path.back() == 18);

        // Verify crowd penalty spreads a second teammate across an alternate route
        std::vector<float> heavy_mid_crowd(nav.nodes().size(), 0.0f);
        for (size_t i = 0; i < nav.nodes().size(); ++i) {
            if (nav.nodes()[i].lane == 0) heavy_mid_crowd[i] = 150.0f;
        }
        const auto spread_path = nav.find_path_astar(0, 18, 0, heavy_mid_crowd);
        bool used_flank = false;
        for (int nid : spread_path) {
            if (nav.nodes()[static_cast<size_t>(nid)].lane != 0) used_flank = true;
        }
        REQUIRE(used_flank);

        // Hazard detection & clamping
        REQUIRE(nav.is_hazard_pos({0.0f, kOfficialStages[static_cast<size_t>(stage_id)].abnormal_y - 1.0f, 0.0f}));
        const Vec3 clamped = nav.clamp_safe_pos({500.0f, -100.0f, -500.0f});
        REQUIRE(clamped.y > nav.abnormal_y());
    }
}

void test_perception_stealth_and_reaction_latency() {
    StageNavigator nav;
    nav.init_for_stage(1, BattleRule::TurfWar);
    PerceptionEngine perc;

    PlayerObservation me{};
    me.valid = true;
    me.slot = 1;
    me.team = 0;
    me.alive = true;
    me.pos = {0.0f, 0.0f, 0.0f};
    me.forward = {0.0f, 0.0f, -1.0f};
    perc.set_observation(1, me);

    // Submerged motionless enemy at mid range (18u) should stay stealth-hidden!
    PlayerObservation stealth_enemy{};
    stealth_enemy.valid = true;
    stealth_enemy.slot = 4;
    stealth_enemy.team = 1;
    stealth_enemy.alive = true;
    stealth_enemy.submerged = true;
    stealth_enemy.pos = {0.0f, 0.0f, -18.0f};
    stealth_enemy.vel = {0.0f, 0.0f, 0.0f};
    perc.set_observation(4, stealth_enemy);

    const DifficultyProfile hard_p = profile_for(Difficulty::Hard);
    const auto snap_stealth = perc.evaluate_for_bot(1, nav, hard_p, 100);
    REQUIRE(snap_stealth.visible_enemy_slot == -1);

    // Once un-submerged & visible: Hard reacts around ~15 frames whereas Easy waits longer (~40 frames)
    stealth_enemy.submerged = false;
    perc.set_observation(4, stealth_enemy);
    const DifficultyProfile easy_p = profile_for(Difficulty::Easy);

    const auto early_easy = perc.evaluate_for_bot(1, nav, easy_p, 105);
    REQUIRE(early_easy.visible_enemy_slot == -1);

    PerceptionEngine perc_hard;
    perc_hard.set_observation(1, me);
    perc_hard.set_observation(4, stealth_enemy);
    perc_hard.evaluate_for_bot(1, nav, hard_p, 100);
    const auto reacted_hard = perc_hard.evaluate_for_bot(1, nav, hard_p, 120);
    REQUIRE(reacted_hard.visible_enemy_slot == 4);
}

void test_director_anti_clumping_and_assist() {
    StageNavigator nav;
    nav.init_for_stage(0, BattleRule::SplatZones);
    std::array<PlayerObservation, 8> obs{};
    for (int i = 0; i < 4; ++i) {
        obs[i].valid = true;
        obs[i].slot = i;
        obs[i].team = 0;
        obs[i].alive = true;
        obs[i].weapon_id = (i == 3) ? 4010 : 1040;
        obs[i].pos = {static_cast<float>(i - 1) * 4.0f, 0.0f, 60.0f};
    }
    obs[2].damage = 65.0f; // Ally 2 is in danger!
    obs[4].valid = true;
    obs[4].slot = 4;
    obs[4].team = 1;
    obs[4].alive = true;
    obs[4].pos = {4.0f, 0.0f, 45.0f};
    obs[4].last_seen_frame[2] = 95u;

    TeamDirector dir;
    dir.update(0, BattleRule::SplatZones, Difficulty::Hard, 0.45f, obs, nav, 100u);

    std::set<int> lanes;
    bool assist_issued = false;
    for (int i = 0; i < 4; ++i) {
        lanes.insert(dir.directive_for(i).assigned_lane);
        if (dir.directive_for(i).assist_ally_slot == 2) assist_issued = true;
    }
    REQUIRE(lanes.size() >= 2);
    REQUIRE(assist_issued);
}

struct SimStats {
    int swim_ticks = 0;
    int retreat_ticks = 0;
    int special_uses = 0;
    int sub_uses = 0;
    int unstuck_events = 0;
};

SimStats run_diff_sim(Difficulty diff) {
    StageNavigator nav;
    nav.init_for_stage(0, BattleRule::TurfWar);
    PerceptionEngine perc;
    TeamDirector dir;
    BotBrain bot;
    bot.init(1, 0, 1040, diff);

    std::array<PlayerObservation, 8> obs{};
    obs[1].valid = true;
    obs[1].slot = 1;
    obs[1].team = 0;
    obs[1].alive = true;
    obs[1].pos = {0.0f, 0.0f, 55.0f};
    obs[1].forward = {0.0f, 0.0f, -1.0f};
    obs[1].ink_norm = 0.85f;
    obs[1].special_ready = true;

    obs[4].valid = true;
    obs[4].slot = 4;
    obs[4].team = 1;
    obs[4].alive = true;
    obs[4].pos = {2.0f, 0.0f, 44.0f};
    obs[4].vel = {0.2f, 0.0f, 0.0f};

    SimStats st{};
    const DifficultyProfile prof = profile_for(diff);
    for (uint32_t f = 1; f <= 300u; ++f) {
        // At frames 150..210 damage the bot to 65 HP to compare retreat threshold Easy (88) vs Hard (44)
        obs[1].damage = (f >= 150u && f <= 210u) ? 65.0f : 10.0f;
        obs[1].firing = false;
        perc.set_observation(1, obs[1]);
        perc.set_observation(4, obs[4]);
        dir.update(0, BattleRule::TurfWar, diff, 0.35f, obs, nav, f);
        const auto sense = perc.evaluate_for_bot(1, nav, prof, f);
        const auto out = bot.tick(obs, sense, dir.directive_for(1), nav, dir.node_crowd_penalties(), 1.0f / 60.0f, f);

        // NaN guard & bounded turn speed check
        REQUIRE(std::isfinite(out.aim_dir.x) && std::isfinite(out.aim_dir.y) && std::isfinite(out.aim_dir.z));
        REQUIRE(std::isfinite(out.move_dir.x) && std::isfinite(out.move_dir.z));

        obs[1].pos = obs[1].pos + out.move_dir * (out.squid ? 0.55f : 0.30f);
        obs[1].forward = out.aim_dir;
        obs[1].firing = out.shoot;
        if (out.squid) ++st.swim_ticks;
        if (bot.state() == BotState::RetreatHeal) ++st.retreat_ticks;
        if (out.special) {
            ++st.special_uses;
            obs[1].special_ready = false;
        }
        if (out.sub) ++st.sub_uses;
    }
    st.unstuck_events = bot.unstuck_count();
    return st;
}

void test_difficulty_differentiation_and_unstuck() {
    const SimStats easy_st = run_diff_sim(Difficulty::Easy);
    const SimStats hard_st = run_diff_sim(Difficulty::Hard);

    // Hard difficulty genuinely swims more, retreats when injured (65 dmg < Easy 88 thresh), uses kits
    REQUIRE(hard_st.retreat_ticks > easy_st.retreat_ticks);
    REQUIRE(hard_st.swim_ticks >= easy_st.swim_ticks);
    REQUIRE(hard_st.special_uses >= 1);

    // Also confirm unstuck recovery triggers when bot position is pinned against a wall
    StageNavigator nav;
    nav.init_for_stage(1, BattleRule::TurfWar);
    BotBrain pinned_bot;
    pinned_bot.init(2, 0, 1040, Difficulty::Normal);
    std::array<PlayerObservation, 8> obs{};
    obs[2].valid = true;
    obs[2].slot = 2;
    obs[2].team = 0;
    obs[2].alive = true;
    obs[2].pos = {0.0f, 0.0f, 30.0f};
    obs[2].ink_norm = 0.9f;
    TeamDirective td{};
    td.objective_pos = {0.0f, 0.0f, 0.0f};
    td.goal_node = 8;
    BotSenseSnapshot empty_sense{};
    for (uint32_t f = 1; f <= 80u; ++f) {
        pinned_bot.tick(obs, empty_sense, td, nav, {}, 1.0f / 60.0f, f);
    }
    REQUIRE(pinned_bot.unstuck_count() >= 1);
}

std::vector<uint8_t>* g_gameinfo_arena = nullptr;

bool mock_gi_mem_ok(const uint8_t* mem, uint32_t addr, uint64_t size) {
    return g_gameinfo_arena && mem == g_gameinfo_arena->data() && (uint64_t(addr) + size) <= g_gameinfo_arena->size();
}

void mock_gi_write(uint8_t* mem, uint32_t addr, const void* bytes, uint32_t size) {
    if (mock_gi_mem_ok(mem, addr, size)) {
        std::memcpy(mem + addr, bytes, size);
    }
}

bool mock_gi_call(CPUState* /*cpu*/, uint32_t /*addr*/, const uint32_t* /*args*/, uint32_t /*n*/, uint32_t* out_r3) {
    if (out_r3) *out_r3 = 0u;
    return true;
}

void test_prepare_offline_game_info_layout() {
    std::vector<uint8_t> arena(0x10500000u, 0u);
    g_gameinfo_arena = &arena;

    SplatModHost host{};
    host.abi_version = SPLATMOD_ABI_VERSION;
    host.struct_size = sizeof(SplatModHost);
    host.memory_accessible = &mock_gi_mem_ok;
    host.write_memory = &mock_gi_write;
    host.call_guest = &mock_gi_call;
    guest::g_host = &host;

    constexpr uint32_t kGInfo = 0x10200000u;
    constexpr uint32_t kAry = 0x10210000u;
    constexpr uint32_t kStageBuf = 0x10220000u;
    constexpr uint32_t kSlotBase = 0x10230000u;
    guest::write32(arena.data(), addr::kGameInfoPtr, kGInfo);
    guest::write32(arena.data(), kGInfo + addr::kGameInfoPlayerInfoAryOff, kAry);
    guest::write32(arena.data(), kGInfo + addr::kGameInfoStageNameOff, kStageBuf);
    guest::write32(arena.data(), kGInfo + addr::kGameInfoStageNameOff + 8u, 64u);
    for (uint32_t s = 0; s < 8u; ++s) {
        guest::write32(arena.data(), kAry + s * 4u, kSlotBase + s * 0x200u);
    }

    CPUState cpu{};
    cpu.mem = arena.data();
    cpu.r[1] = 0x10400000u;

    const int res = vs_offline::prepare_offline_game_info(&cpu, arena.data(), 1, BattleRule::SplatZones, 777u);
    REQUIRE(res == 1);
    REQUIRE(guest::read_cstr(arena.data(), kStageBuf, 64u) == "Warehouse00");
    REQUIRE(guest::read32(arena.data(), kGInfo + addr::kGameInfoPlayerInfoAryOff, 0u) == kAry);
    REQUIRE(guest::read32(arena.data(), kGInfo + addr::kGameInfoSubModeOffset, 99u) == 0u);
    REQUIRE(guest::read32(arena.data(), kGInfo + addr::kGameInfoModeOffset, 99u) == 1u);
    REQUIRE(guest::read32(arena.data(), kGInfo + addr::kGameInfoRuleOffset, 99u) ==
            native_game_info_rule(BattleRule::SplatZones));
    REQUIRE(native_game_info_rule(BattleRule::TurfWar) == 0u);
    REQUIRE(native_game_info_rule(BattleRule::Rainmaker) == 1u);
    REQUIRE(native_game_info_rule(BattleRule::SplatZones) == 2u);
    REQUIRE(native_game_info_rule(BattleRule::TowerControl) == 3u);

    int alpha = 0;
    int bravo = 0;
    for (uint32_t s = 0; s < 8u; ++s) {
        const uint32_t p = kSlotBase + s * 0x200u;
        REQUIRE(guest::read32(arena.data(), kAry + s * 4u, 0u) == p);
        REQUIRE(guest::read32(arena.data(), p + addr::kPlayerInfoIndex, 99u) == s);
        REQUIRE(guest::read8(arena.data(), p + addr::kPlayerInfoValid, 0u) == 1u);
        const uint32_t tm = guest::read32(arena.data(), p + addr::kPlayerInfoTeam, 99u);
        if (tm == 0u) ++alpha;
        if (tm == 1u) ++bravo;
    }
    REQUIRE(alpha == 4);
    REQUIRE(bravo == 4);

    guest::g_host = nullptr;
    g_gameinfo_arena = nullptr;
}

void test_ranked_objectives_and_floor_ink() {
    StageNavigator nav;
    nav.init_for_stage(5, BattleRule::TowerControl);
    nav.calibrate_from_spawns({-48.0f, 1.0f, 70.0f}, {48.0f, 1.0f, -70.0f});

    PerceptionEngine perc;
    PlayerObservation me{};
    me.valid = true;
    me.slot = 1;
    me.team = 0;
    me.alive = true;
    me.weapon_id = 1040;
    me.pos = {0.0f, 1.0f, 5.0f};
    me.forward = {0.0f, 0.0f, -1.0f};
    perc.set_observation(1, me);
    perc.set_floor_ink(1, InkSample::Friendly);

    const DifficultyProfile prof = profile_for(Difficulty::Hard);
    const auto sense = perc.evaluate_for_bot(1, nav, prof, 100u);
    REQUIRE(sense.underfoot == InkSample::Friendly);

    // Elevation overhang LOS occlusion: enemy directly overhead on tall ledge (>9u * ws up, <10u * ws XZ)
    const float ws = nav.world_scale();
    PlayerObservation overhead_en{};
    overhead_en.valid = true;
    overhead_en.slot = 4;
    overhead_en.team = 1;
    overhead_en.alive = true;
    overhead_en.pos = {2.0f * ws, 1.0f + 12.0f * ws, 5.0f};
    REQUIRE(!PerceptionEngine::can_perceive_enemy(me, overhead_en, prof, nullptr, ws));

    // Tower Control live objective tracking
    RankedObjectiveState tower_obj{};
    tower_obj.valid = true;
    tower_obj.rule = BattleRule::TowerControl;
    tower_obj.primary_pos = {12.0f, 2.0f, -8.0f};
    tower_obj.has_primary_pos = true;
    TeamDirector dir;
    dir.update(0, BattleRule::TowerControl, Difficulty::Normal, 0.30f, perc.observations(), nav, 120u, &tower_obj);
    REQUIRE(dir.directive_for(1).has_live_objective_pos);
    REQUIRE(dir.directive_for(1).objective_pos.dist_xz(tower_obj.primary_pos) < 1.0f);

    // Splat Zones 2-zone tracking
    RankedObjectiveState zones_obj{};
    zones_obj.valid = true;
    zones_obj.rule = BattleRule::SplatZones;
    zones_obj.zone_count = 2;
    zones_obj.zone_centers[0] = {-15.0f, 0.0f, 0.0f};
    zones_obj.zone_centers[1] = {15.0f, 0.0f, 0.0f};
    dir.reset(0);
    dir.update(0, BattleRule::SplatZones, Difficulty::Hard, 0.40f, perc.observations(), nav, 130u, &zones_obj);
    REQUIRE(dir.directive_for(1).protect_zone);
    REQUIRE(dir.directive_for(1).has_live_objective_pos);

    // Rainmaker carrier push vs neutral convergence
    RankedObjectiveState hoko_obj{};
    hoko_obj.valid = true;
    hoko_obj.rule = BattleRule::Rainmaker;
    hoko_obj.has_primary_pos = true;
    hoko_obj.primary_pos = me.pos;
    hoko_obj.carrier_slot = 1;
    hoko_obj.owner_team = 0;
    dir.reset(0);
    dir.update(0, BattleRule::Rainmaker, Difficulty::Hard, 0.50f, perc.observations(), nav, 140u, &hoko_obj);
    REQUIRE(dir.directive_for(1).push_aggressively);
    REQUIRE(dir.directive_for(1).goal_node == 15);
}

void test_custom_formats_and_weapon_pools() {
    REQUIRE(slot_active_for_format(TeamFormat::Standard4v4, 3));
    REQUIRE(slot_active_for_format(TeamFormat::Standard4v4, 7));
    REQUIRE(!slot_active_for_format(TeamFormat::Skirmish3v3, 3));
    REQUIRE(slot_active_for_format(TeamFormat::Skirmish3v3, 2));
    REQUIRE(slot_active_for_format(TeamFormat::Skirmish3v3, 6));
    REQUIRE(!slot_active_for_format(TeamFormat::Skirmish3v3, 7));
    REQUIRE(!slot_active_for_format(TeamFormat::Duel1v1, 1));
    REQUIRE(slot_active_for_format(TeamFormat::Duel1v1, 4));
    REQUIRE(!slot_active_for_format(TeamFormat::Duel1v1, 5));
    REQUIRE(!slot_active_for_format(TeamFormat::Challenge1v4, 1));
    REQUIRE(slot_active_for_format(TeamFormat::Challenge1v4, 7));

    const auto chargers = generate_bot_roster(42u, WeaponPool::Chargers, 1040);
    for (const auto& b : chargers) {
        REQUIRE(get_weapon_profile(b.weapon_set_id).wclass == WeaponClass::Charger);
    }
    const auto rollers = generate_bot_roster(42u, WeaponPool::RollersBrushes, 1040);
    for (const auto& b : rollers) {
        const auto wc = get_weapon_profile(b.weapon_set_id).wclass;
        REQUIRE(wc == WeaponClass::Roller || wc == WeaponClass::Brush);
    }
    const auto mirrored = generate_bot_roster(42u, WeaponPool::MirrorPlayer, 1050);
    for (const auto& b : mirrored) {
        REQUIRE(b.weapon_set_id == 1050);
    }

    // Verify variable-size prepare_offline_game_info sets inactive slots' PlayerInfoValid = 0
    std::vector<uint8_t> arena(0x10500000u, 0u);
    g_gameinfo_arena = &arena;
    SplatModHost host{};
    host.abi_version = SPLATMOD_ABI_VERSION;
    host.struct_size = sizeof(SplatModHost);
    host.memory_accessible = &mock_gi_mem_ok;
    host.write_memory = &mock_gi_write;
    host.call_guest = &mock_gi_call;
    guest::g_host = &host;

    constexpr uint32_t kGInfo = 0x10200000u;
    constexpr uint32_t kAry = 0x10210000u;
    constexpr uint32_t kStageBuf = 0x10220000u;
    constexpr uint32_t kSlotBase = 0x10230000u;
    guest::write32(arena.data(), addr::kGameInfoPtr, kGInfo);
    guest::write32(arena.data(), kGInfo + addr::kGameInfoPlayerInfoAryOff, kAry);
    guest::write32(arena.data(), kGInfo + addr::kGameInfoStageNameOff, kStageBuf);
    guest::write32(arena.data(), kGInfo + addr::kGameInfoStageNameOff + 8u, 64u);
    for (uint32_t s = 0; s < 8u; ++s) {
        guest::write32(arena.data(), kAry + s * 4u, kSlotBase + s * 0x200u);
    }
    guest::write32(arena.data(), kSlotBase + addr::kPlayerInfoWeaponBlock, 1090u);

    CPUState cpu{};
    cpu.mem = arena.data();
    cpu.r[1] = 0x10400000u;
    const int sid = vs_offline::prepare_offline_game_info(&cpu, arena.data(), 8, BattleRule::TowerControl, 999u,
                                                          TeamFormat::Duo2v2, WeaponPool::MirrorPlayer);
    REQUIRE(sid == 8);
    int valid_cnt = 0;
    int alpha_cnt = 0;
    int bravo_cnt = 0;
    for (uint32_t s = 0; s < 8u; ++s) {
        const uint32_t p = kSlotBase + s * 0x200u;
        const bool is_valid = guest::read8(arena.data(), p + addr::kPlayerInfoValid, 0u) != 0u;
        REQUIRE(is_valid == (s < 4u));
        if (is_valid) {
            REQUIRE(guest::read32(arena.data(), p + addr::kPlayerInfoIndex, 99u) == s);
            const uint32_t tm = guest::read32(arena.data(), p + addr::kPlayerInfoTeam, 99u);
            if (tm == 0u) ++alpha_cnt;
            if (tm == 1u) ++bravo_cnt;
            ++valid_cnt;
        }
    }
    REQUIRE(valid_cnt == 4);
    REQUIRE(alpha_cnt == 2);
    REQUIRE(bravo_cnt == 2);
    guest::g_host = nullptr;
    g_gameinfo_arena = nullptr;
}

void test_obstacle_avoidance_and_committed_swim() {
    // 1. Verify normalized 0..1 PlayerDamage (+0x2C) scales to 0..100 HP range
    std::vector<uint8_t> arena(0x10500000u, 0u);
    g_gameinfo_arena = &arena;
    SplatModHost host{};
    host.abi_version = SPLATMOD_ABI_VERSION;
    host.struct_size = sizeof(SplatModHost);
    host.memory_accessible = &mock_gi_mem_ok;
    host.write_memory = &mock_gi_write;
    host.call_guest = &mock_gi_call;
    guest::g_host = &host;

    constexpr uint32_t kPlayerPtr = 0x10240000u;
    constexpr uint32_t kDmgPtr = 0x10250000u;
    guest::write32(arena.data(), kPlayerPtr + addr::kPlayerSlotIdxOff, 1u);
    guest::write32(arena.data(), kPlayerPtr + addr::kPlayerTeamOff, 0u);
    guest::write32(arena.data(), kPlayerPtr + addr::kPlayerDeadFlagOff, 0u);
    guest::write32(arena.data(), kPlayerPtr + addr::kPlayerCtrlStateOff, 5u);
    guest::write32(arena.data(), kPlayerPtr + addr::kPlayerDamagePtrOff, kDmgPtr);
    guest::write_f32(arena.data(), kDmgPtr + addr::kPlayerDamageValOff, 0.65f);

    PerceptionEngine dmg_perc;
    REQUIRE(dmg_perc.ingest_live_player(arena.data(), kPlayerPtr, 10u));
    REQUIRE(dmg_perc.observations()[1].damage > 64.5f && dmg_perc.observations()[1].damage < 65.5f);

    guest::g_host = nullptr;
    g_gameinfo_arena = nullptr;

    // 2. Verify a bot blocked by a finite wall records obstacles, detours laterally around |x| > 12, and passes it
    StageNavigator nav;
    nav.init_for_stage(1, BattleRule::TurfWar);
    BotBrain wall_bot;
    wall_bot.init(1, 0, 1040, Difficulty::Normal, 77u);
    std::array<PlayerObservation, 8> obs{};
    obs[1].valid = true;
    obs[1].slot = 1;
    obs[1].team = 0;
    obs[1].alive = true;
    obs[1].ink_norm = 0.9f;
    obs[1].pos = {0.0f, 0.0f, 35.0f};
    obs[1].forward = {0.0f, 0.0f, -1.0f};

    TeamDirective td{};
    td.role = TeamRole::MidSkirmisher;
    td.goal_node = 8;
    td.objective_pos = {0.0f, 0.0f, 0.0f};
    BotSenseSnapshot clear_sense{};
    for (uint32_t f = 1; f <= 300u; ++f) {
        const auto out = wall_bot.tick(obs, clear_sense, td, nav, {}, 1.0f / 60.0f, f);
        Vec3 next_pos = obs[1].pos + out.move_dir * 0.45f;
        // Solid wall across x in [-10, 10], z in [20, 26]
        if (std::abs(next_pos.x) <= 10.0f && next_pos.z <= 26.0f && next_pos.z >= 20.0f) {
            next_pos = obs[1].pos;
        }
        obs[1].pos = next_pos;
        obs[1].forward = out.aim_dir;
    }
    REQUIRE(wall_bot.unstuck_count() >= 1);
    REQUIRE(nav.obstacle_penalty({0.0f, 0.0f, 25.0f}) > 0.0f);
    REQUIRE(obs[1].pos.z < 20.0f);

    // 3. Verify committed squid swimming stays continuous on friendly ink without 30Hz single-frame flickering
    BotBrain swim_bot;
    swim_bot.init(2, 0, 1040, Difficulty::Normal, 99u);
    obs[2].valid = true;
    obs[2].slot = 2;
    obs[2].team = 0;
    obs[2].alive = true;
    obs[2].ink_norm = 0.9f;
    obs[2].pos = {0.0f, 0.0f, 60.0f};
    BotSenseSnapshot friendly_sense{};
    friendly_sense.underfoot = InkSample::Friendly;
    friendly_sense.ahead_short = InkSample::Friendly;
    friendly_sense.ahead_mid = InkSample::Friendly;
    int max_swim_streak = 0;
    int cur_streak = 0;
    for (uint32_t f = 1; f <= 90u; ++f) {
        const auto out = swim_bot.tick(obs, friendly_sense, td, nav, {}, 1.0f / 60.0f, f);
        if (out.squid) {
            ++cur_streak;
            if (cur_streak > max_swim_streak) max_swim_streak = cur_streak;
        } else {
            cur_streak = 0;
        }
    }
    REQUIRE(max_swim_streak >= 12);
}

void test_kcl_los_cover_water_and_grates() {
    // 1. Solid tall wall between bot (z=40) and enemy (z=-40) at world scale ~1 (wall x in [-30,30], z in [-5,5], y in [0,40])
    StageCollisionMesh wall_kcl;
    wall_kcl.add_floor_quad({-200.0f, 0.0f, -200.0f}, {200.0f, 0.0f, 200.0f}, 0.0f, 0x0045u);
    wall_kcl.add_box({-20.0f, 0.0f, -4.0f}, {20.0f, 40.0f, 4.0f}, 0x0088u);
    wall_kcl.finalize_index();
    REQUIRE(wall_kcl.is_loaded());

    StageNavigator nav;
    nav.init_for_stage(1, BattleRule::TurfWar);
    nav.attach_collision_mesh(&wall_kcl);

    PlayerObservation me{};
    me.valid = true;
    me.slot = 1;
    me.team = 0;
    me.alive = true;
    me.weapon_id = 1040;
    me.ink_norm = 0.90f;
    me.pos = {0.0f, 0.0f, 12.0f};
    me.forward = {0.0f, 0.0f, -1.0f};

    PlayerObservation enemy{};
    enemy.valid = true;
    enemy.slot = 4;
    enemy.team = 1;
    enemy.alive = true;
    enemy.firing = true;
    enemy.pos = {0.0f, 0.0f, -12.0f};
    enemy.forward = {0.0f, 0.0f, 1.0f};

    KclRayHit hit{};
    REQUIRE(wall_kcl.raycast_solid({0.0f, 1.5f, 12.0f}, {0.0f, 1.5f, -12.0f}, &hit));
    const DifficultyProfile hard_p = profile_for(Difficulty::Hard);
    bool direct_los = true;
    // Far behind tall wall -> zero-wallhack occlusion
    enemy.pos = {0.0f, 0.0f, -18.0f};
    REQUIRE(!PerceptionEngine::can_perceive_enemy(me, enemy, hard_p, nullptr, 1.0f, &wall_kcl, &direct_los));
    REQUIRE(!direct_los);

    // 2. Low waist-high cover (y in [0, 2.2]) -> chest ray blocked, high arc ray clear -> Slosher lobs over cover!
    StageCollisionMesh low_kcl;
    low_kcl.add_floor_quad({-200.0f, 0.0f, -200.0f}, {200.0f, 0.0f, 200.0f}, 0.0f, 0x0045u);
    low_kcl.add_box({-8.0f, 0.0f, -2.0f}, {8.0f, 2.2f, 2.0f}, 0x0008u);
    low_kcl.finalize_index();
    nav.attach_collision_mesh(&low_kcl);

    PerceptionEngine perc;
    me.pos = {0.0f, 0.0f, 5.5f};
    me.weapon_id = 3001; // Slosher Deco
    enemy.pos = {0.0f, 0.0f, -4.5f};
    enemy.firing = true; // audible at close 10u behind low cover
    perc.set_observation(1, me);
    perc.set_observation(4, enemy);
    for (uint32_t f = 1; f <= 20u; ++f) perc.evaluate_for_bot(1, nav, hard_p, f);
    const auto slosh_sense = perc.evaluate_for_bot(1, nav, hard_p, 25u);
    REQUIRE(slosh_sense.visible_enemy_slot == 4);
    REQUIRE(!slosh_sense.has_direct_los);
    REQUIRE(slosh_sense.target_behind_low_cover);

    BotBrain slosher_bot;
    slosher_bot.init(1, 0, 3001, Difficulty::Hard, 123u);
    TeamDirective td{};
    td.objective_pos = {0.0f, 0.0f, 0.0f};
    bool slosher_fired_over_cover = false;
    float max_pitch = -1.0f;
    for (uint32_t f = 26; f <= 45u; ++f) {
        const auto out = slosher_bot.tick(perc.observations(), slosh_sense, td, nav, {}, 1.0f / 60.0f, f);
        if (out.shoot) slosher_fired_over_cover = true;
        if (out.aim_pitch > max_pitch) max_pitch = out.aim_pitch;
    }
    REQUIRE(slosher_fired_over_cover);
    REQUIRE(max_pitch > 0.12f);

    // Same blocked-LOS scenario with Shooter (no low-cover lob!) should NOT shoot into the wall
    BotBrain shooter_bot;
    me.weapon_id = 1040;
    perc.set_observation(1, me);
    shooter_bot.init(1, 0, 1040, Difficulty::Hard, 123u);
    BotSenseSnapshot blocked_shooter_sense = slosh_sense;
    blocked_shooter_sense.target_behind_low_cover = false;
    blocked_shooter_sense.target_near_corner = false;
    for (uint32_t f = 26; f <= 45u; ++f) {
        const auto out = shooter_bot.tick(perc.observations(), blocked_shooter_sense, td, nav, {}, 1.0f / 60.0f, f);
        REQUIRE(!out.shoot);
    }

    // 3. Water ledge + wiremesh grate safety
    StageCollisionMesh water_kcl;
    // Causeway bridge at z in [-10, 10], x in [-40, 40], y=120; surrounded by water at y=35
    water_kcl.add_floor_quad({-40.0f, 0.0f, -10.0f}, {40.0f, 0.0f, 10.0f}, 120.0f, 0x0045u);
    water_kcl.add_floor_quad({-200.0f, 0.0f, -200.0f}, {200.0f, 0.0f, 200.0f}, 35.0f, 0x000Cu);
    // Grate patch on bridge at x in [-5, 5], z in [-5, 5] at y=120.5
    water_kcl.add_floor_quad({-5.0f, 0.0f, -5.0f}, {5.0f, 0.0f, 5.0f}, 120.5f, 0x000Au);
    water_kcl.finalize_index();

    const KclFloorProbe on_grate = water_kcl.probe_floor(0.0f, 121.0f, 0.0f);
    REQUIRE(on_grate.has_walkable_floor);
    REQUIRE(on_grate.is_grate);

    const KclFloorProbe over_water = water_kcl.probe_floor(0.0f, 121.0f, 28.0f);
    REQUIRE(!over_water.has_walkable_floor);
    REQUIRE(over_water.is_water_or_void);

    StageNavigator water_nav;
    water_nav.init_for_stage(5, BattleRule::TurfWar);
    water_nav.calibrate_from_spawns({-350.0f, 120.0f, 0.0f}, {350.0f, 120.0f, 0.0f});
    water_nav.attach_collision_mesh(&water_kcl);
    const Vec3 steered = water_nav.steer_around_obstacles({0.0f, 120.0f, 2.0f}, {0.0f, 0.0f, 1.0f});
    // Should steer away from z+ water drop
    REQUIRE(steered.z < 0.65f);

    // Standing on grate must forbid squid form even when surrounded by friendly ink!
    BotBrain grate_bot;
    grate_bot.init(1, 0, 1040, Difficulty::Hard, 55u);
    std::array<PlayerObservation, 8> gobs{};
    gobs[1].valid = true;
    gobs[1].slot = 1;
    gobs[1].team = 0;
    gobs[1].alive = true;
    gobs[1].ink_norm = 0.90f;
    gobs[1].pos = {0.0f, 120.5f, 0.0f};
    BotSenseSnapshot grate_sense{};
    grate_sense.underfoot = InkSample::Friendly;
    grate_sense.ahead_short = InkSample::Friendly;
    grate_sense.standing_on_grate = true;
    for (uint32_t f = 1; f <= 40u; ++f) {
        const auto out = grate_bot.tick(gobs, grate_sense, td, water_nav, {}, 1.0f / 60.0f, f);
        REQUIRE(!out.squid);
    }
}

void test_weapon_classes_ink_gating_and_ranked_playbooks() {
    StageNavigator nav;
    nav.init_for_stage(1, BattleRule::TurfWar);

    // 1. Pre-engagement ink gating: Charger with 18% ink (< 30% min_engage_ink) must RefillInk instead of pushing
    BotBrain low_ink_charger;
    low_ink_charger.init(1, 0, 4010, Difficulty::Hard, 10u);
    std::array<PlayerObservation, 8> obs{};
    obs[1].valid = true;
    obs[1].slot = 1;
    obs[1].team = 0;
    obs[1].alive = true;
    obs[1].weapon_id = 4010;
    obs[1].ink_norm = 0.18f;
    obs[1].pos = {0.0f, 0.0f, 20.0f};
    obs[4].valid = true;
    obs[4].slot = 4;
    obs[4].team = 1;
    obs[4].alive = true;
    obs[4].pos = {0.0f, 0.0f, 2.0f};

    BotSenseSnapshot sense{};
    sense.underfoot = InkSample::Friendly;
    sense.visible_enemy_slot = 4;
    sense.threat_dist = 18.0f;
    sense.has_direct_los = true;
    TeamDirective td{};
    td.objective_pos = {0.0f, 0.0f, 0.0f};
    const auto out_low = low_ink_charger.tick(obs, sense, td, nav, {}, 1.0f / 60.0f, 10u);
    REQUIRE(low_ink_charger.state() == BotState::RefillInk);
    REQUIRE(out_low.squid);
    REQUIRE(!out_low.shoot);

    // 2. Outnumbered 1v2+ survival trigger -> RetreatHeal
    BotBrain outnumbered_bot;
    outnumbered_bot.init(1, 0, 1040, Difficulty::Hard, 12u);
    obs[1].weapon_id = 1040;
    obs[1].ink_norm = 0.85f;
    obs[1].damage = 32.0f;
    sense.nearby_enemies_count = 2;
    sense.nearby_allies_count = 0;
    outnumbered_bot.tick(obs, sense, td, nav, {}, 1.0f / 60.0f, 10u);
    REQUIRE(outnumbered_bot.state() == BotState::RetreatHeal);

    // 3. Roller ambush sharking when enemy is approaching unaware in friendly ink
    BotBrain roller_bot;
    roller_bot.init(2, 0, 2010, Difficulty::Hard, 14u);
    obs[2].valid = true;
    obs[2].slot = 2;
    obs[2].team = 0;
    obs[2].alive = true;
    obs[2].weapon_id = 2010;
    obs[2].ink_norm = 0.90f;
    obs[2].pos = {0.0f, 0.0f, 15.0f};
    BotSenseSnapshot ambush_sense{};
    ambush_sense.underfoot = InkSample::Friendly;
    ambush_sense.visible_enemy_slot = 4;
    ambush_sense.threat_dist = 12.0f;
    ambush_sense.enemy_aiming_at_me = false;
    ambush_sense.has_direct_los = true;
    const auto ambush_out = roller_bot.tick(obs, ambush_sense, td, nav, {}, 1.0f / 60.0f, 20u);
    REQUIRE(roller_bot.state() == BotState::AmbushHide);
    REQUIRE(ambush_out.squid);
    REQUIRE(!ambush_out.shoot);

    // 4. Rainmaker barrier pop (gachihoko_state == 0) + Splat Zones capture-then-choke
    TeamDirector dir;
    RankedObjectiveState rm{};
    rm.valid = true;
    rm.rule = BattleRule::Rainmaker;
    rm.has_primary_pos = true;
    rm.primary_pos = {0.0f, 0.0f, 0.0f};
    rm.gachihoko_state = 0;
    rm.carrier_slot = -1;
    obs[1].damage = 0.0f;
    obs[2].pos = {0.0f, 0.0f, 10.0f};
    dir.update(0, BattleRule::Rainmaker, Difficulty::Hard, 0.25f, obs, nav, 50u, &rm);
    REQUIRE(dir.directive_for(1).pop_rainmaker_barrier);

    BotBrain rm_shooter;
    rm_shooter.init(1, 0, 1040, Difficulty::Hard, 99u);
    obs[1].pos = {0.0f, 0.0f, 12.0f};
    BotSenseSnapshot barrier_sense{};
    barrier_sense.underfoot = InkSample::Friendly;
    const auto rm_out = rm_shooter.tick(obs, barrier_sense, dir.directive_for(1), nav, {}, 1.0f / 60.0f, 55u);
    REQUIRE(rm_out.shoot);

    // Splat Zones: zone owned by team 0 -> frontline (slot 1, bot_ordinal 0) holds choke ahead while Anchor (slot 2,
    // bot_ordinal 1) protects zone!
    RankedObjectiveState sz{};
    sz.valid = true;
    sz.rule = BattleRule::SplatZones;
    sz.zone_count = 1;
    sz.zone_centers[0] = {0.0f, 0.0f, 0.0f};
    sz.zone_half_x[0] = 12.0f;
    sz.zone_half_z[0] = 12.0f;
    sz.zone_owner[0] = 0; // Owned by Alpha!
    dir.reset(0);
    dir.update(0, BattleRule::SplatZones, Difficulty::Hard, 0.45f, obs, nav, 60u, &sz);
    REQUIRE(dir.directive_for(1).hold_choke_ahead);
    REQUIRE(!dir.directive_for(1).paint_zone_interior);
    REQUIRE(dir.directive_for(2).protect_zone);

    // Once zone turns neutral/enemy -> bots prioritize painting zone interior
    sz.zone_owner[0] = 1;
    dir.update(0, BattleRule::SplatZones, Difficulty::Hard, 0.45f, obs, nav, 70u, &sz);
    REQUIRE(dir.directive_for(1).paint_zone_interior);
    REQUIRE(dir.directive_for(2).paint_zone_interior);
}

void test_real_stage_kcl_smoke_if_present() {
    namespace fs = std::filesystem;
    const std::string candidates[2] = {"../../Game/content/Model/Fld_Athletic00.szs",
                                       "../Game/content/Model/Fld_Athletic00.szs"};
    std::string found;
    for (const auto& c : candidates) {
        if (fs::exists(c)) {
            found = c;
            break;
        }
    }
    if (found.empty()) return;

    StageCollisionMesh kcl;
    REQUIRE(kcl.load_from_szs(found));
    REQUIRE(kcl.triangle_count() > 5000u);
    // Also verify Fld_<Name>_Vss suffix normalization resolves Fld_Athletic00.szs cleanly
    const std::string game_dir = fs::path(found).parent_path().parent_path().parent_path().string();
    const std::string fake_mods = (fs::path(game_dir) / "mods").string();
    StageCollisionMesh kcl_vss;
    REQUIRE(kcl_vss.load_for_stage(fake_mods, "Fld_Athletic00_Vss"));
    REQUIRE(kcl_vss.triangle_count() == kcl.triangle_count());
    const KclFloorProbe center_water = kcl.probe_floor(0.0f, 140.0f, 0.0f);
    REQUIRE(center_water.is_water_or_void);
    const KclFloorProbe dry_causeway = kcl.probe_floor(270.0f, 140.0f, 0.0f);
    REQUIRE(dry_causeway.has_walkable_floor);
}

std::string g_test_mods_dir_str;
const char* test_mods_dir_cb() {
    return g_test_mods_dir_str.c_str();
}

void test_timer_presets_config_overrides_and_summary() {
    REQUIRE(match_timer_frames(MatchTimerPreset::Default) == 0u);
    REQUIRE(match_timer_frames(MatchTimerPreset::Blitz1m30) == 5400u);
    REQUIRE(match_timer_frames(MatchTimerPreset::Short2m) == 7200u);
    REQUIRE(match_timer_frames(MatchTimerPreset::Standard3m) == 10800u);
    REQUIRE(match_timer_frames(MatchTimerPreset::Extended5m) == 18000u);
    REQUIRE(std::string(match_timer_short_name(MatchTimerPreset::Blitz1m30)) == "1:30");

    namespace fs = std::filesystem;
    const fs::path tmp_dir = fs::temp_directory_path() / "splatpc_offline_battle_cfg_test";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);
    g_test_mods_dir_str = tmp_dir.string();

    SplatModHost host{};
    host.abi_version = SPLATMOD_ABI_VERSION;
    host.struct_size = sizeof(SplatModHost);
    host.mods_dir = &test_mods_dir_cb;

    auto& mgr = ModConfigManager::instance();
    mgr.init(&host);

    mgr.set_difficulty(Difficulty::Hard);
    mgr.set_stage_id(5);
    mgr.set_rule(BattleRule::SplatZones);
    mgr.set_team_format(TeamFormat::Skirmish3v3);
    mgr.set_weapon_pool(WeaponPool::Chargers);
    mgr.set_timer_preset(MatchTimerPreset::Blitz1m30);
    mgr.set_forced_bot_weapon_id(999999);
    REQUIRE(mgr.get_config().forced_bot_weapon_id == 0);
    mgr.set_forced_bot_weapon_id(1040);
    mgr.set_custom_bot_name(0, "  RivalAlpha  ");
    mgr.set_custom_bot_name(6, "VeryLongBotNameOverSixteen");

    const auto roster = mgr.resolve_roster(0x12345u, 2010);
    REQUIRE(roster[0].name == "RivalAlpha");
    REQUIRE(roster[6].name == "VeryLongBotNameO");
    for (const auto& entry : roster) {
        REQUIRE(entry.spec.weapon_set_id == 1040);
    }

    mgr.save_ini();
    mgr.set_timer_preset(MatchTimerPreset::Default);
    mgr.set_forced_bot_weapon_id(0);
    mgr.clear_custom_bot_names();
    mgr.load_ini();

    const auto reloaded = mgr.get_config();
    REQUIRE(reloaded.difficulty == Difficulty::Hard);
    REQUIRE(reloaded.stage_id == 5);
    REQUIRE(reloaded.rule == BattleRule::SplatZones);
    REQUIRE(reloaded.team_format == TeamFormat::Skirmish3v3);
    REQUIRE(reloaded.weapon_pool == WeaponPool::Chargers);
    REQUIRE(reloaded.timer_preset == MatchTimerPreset::Blitz1m30);
    REQUIRE(reloaded.forced_bot_weapon_id == 1040);
    REQUIRE(reloaded.custom_bot_names[0] == "RivalAlpha");
    REQUIRE(reloaded.custom_bot_names[6] == "VeryLongBotNameO");

    mgr.request_quit_match();
    REQUIRE(mgr.consume_quit_match_request());
    REQUIRE(!mgr.consume_quit_match_request());

    MatchSummarySnapshot sum{};
    sum.valid = true;
    sum.stage_id = 5;
    sum.rule = BattleRule::SplatZones;
    sum.elapsed_sec = 47.5f;
    sum.ended_early = true;
    sum.slots[0].active = true;
    std::snprintf(sum.slots[0].name, sizeof(sum.slots[0].name), "You");
    sum.slots[0].paint_ticks = 321;
    mgr.save_match_summary(sum);
    const auto got_sum = mgr.get_last_match_summary();
    REQUIRE(got_sum.valid);
    REQUIRE(got_sum.ended_early);
    REQUIRE(got_sum.elapsed_sec > 47.0f);
    REQUIRE(std::string(got_sum.slots[0].name) == "You");
    REQUIRE(got_sum.slots[0].paint_ticks == 321);

    mgr.shutdown(&host);
    fs::remove_all(tmp_dir, ec);
}

void test_no_dry_flop_paint_then_swim_refill_and_objectives() {
    StageNavigator nav;
    nav.init_for_stage(1, BattleRule::SplatZones);
    nav.calibrate_from_spawns({-50.0f, 0.0f, 70.0f}, {50.0f, 0.0f, -70.0f});

    // 1. No dry-floor squid flop even if belief grid (ahead_short) says Friendly!
    BotBrain bot;
    bot.init(1, 0, 1040, Difficulty::Normal, 333u);
    std::array<PlayerObservation, 8> obs{};
    obs[1].valid = true;
    obs[1].slot = 1;
    obs[1].team = 0;
    obs[1].alive = true;
    obs[1].ink_norm = 0.90f;
    obs[1].pos = {0.0f, 0.0f, 35.0f};
    obs[1].forward = {0.0f, 0.0f, -1.0f};

    TeamDirective td{};
    td.role = TeamRole::MidSkirmisher;
    td.objective_pos = {0.0f, 0.0f, 0.0f};
    td.goal_node = 8;
    td.has_live_objective_pos = true;

    BotSenseSnapshot dry_stale_sense{};
    dry_stale_sense.has_live_floor_ink = true;
    dry_stale_sense.live_underfoot = InkSample::Neutral;
    dry_stale_sense.underfoot = InkSample::Neutral;
    dry_stale_sense.ahead_short = InkSample::Friendly;
    int dry_shots = 0;
    for (uint32_t f = 1; f <= 35u; ++f) {
        const auto out = bot.tick(obs, dry_stale_sense, td, nav, {}, 1.0f / 60.0f, f);
        REQUIRE(!out.squid);
        if (out.shoot) ++dry_shots;
    }
    REQUIRE(dry_shots >= 25);

    // 2. Real paint-then-swim once live floor underfoot & ahead become Friendly
    BotSenseSnapshot painted_sense = dry_stale_sense;
    painted_sense.live_underfoot = InkSample::Friendly;
    painted_sense.underfoot = InkSample::Friendly;
    painted_sense.ahead_short = InkSample::Friendly;
    int swim_ticks = 0;
    for (uint32_t f = 36; f <= 70u; ++f) {
        const auto out = bot.tick(obs, painted_sense, td, nav, {}, 1.0f / 60.0f, f);
        if (out.squid) ++swim_ticks;
    }
    REQUIRE(swim_ticks >= 10);

    // 3. Real Ink Refill hysteresis & dry-floor puddle creation
    obs[1].ink_norm = 0.14f;
    BotControlOutput puddle_out{};
    for (uint32_t f = 71; f <= 76u; ++f) {
        puddle_out = bot.tick(obs, dry_stale_sense, td, nav, {}, 1.0f / 60.0f, f);
    }
    REQUIRE(bot.state() == BotState::RefillInk);
    REQUIRE(!puddle_out.squid);
    REQUIRE(puddle_out.shoot);
    REQUIRE(puddle_out.aim_pitch < -0.35f);

    obs[1].ink_norm = 0.45f; // Still < 0.78 -> stays in RefillInk & swims once on friendly ink
    const auto refill_out = bot.tick(obs, painted_sense, td, nav, {}, 1.0f / 60.0f, 85u);
    REQUIRE(bot.state() == BotState::RefillInk);
    REQUIRE(refill_out.squid);
    REQUIRE(!refill_out.shoot);

    obs[1].ink_norm = 0.85f; // Exits RefillInk cleanly
    bot.tick(obs, painted_sense, td, nav, {}, 1.0f / 60.0f, 95u);
    REQUIRE(bot.state() != BotState::RefillInk);

    // Regression guard: RefillInk at low ink (0.05) never gets hijacked into wall climb
    obs[1].ink_norm = 0.05f;
    obs[1].wall_climbable = true;
    BotSenseSnapshot climb_refill_sense = dry_stale_sense;
    climb_refill_sense.ahead_wall_climbable = true;
    for (uint32_t f = 96; f <= 116u; ++f) {
        const auto no_hijack = bot.tick(obs, climb_refill_sense, td, nav, {}, 1.0f / 60.0f, f);
        REQUIRE(bot.state() == BotState::RefillInk);
        REQUIRE(!no_hijack.shoot);
        REQUIRE(!no_hijack.jump);
        REQUIRE(!no_hijack.wall_swim);
    }
    obs[1].wall_climbable = false;
    obs[1].ink_norm = 0.90f;

    // 4. Splat Zone interior continuous sweep with ZERO false unstuck over 210 frames
    BotBrain sz_bot;
    sz_bot.init(2, 0, 1040, Difficulty::Normal, 444u);
    obs[2] = obs[1];
    obs[2].slot = 2;
    obs[2].pos = {2.0f, 0.0f, 2.0f};
    obs[2].ink_norm = 0.90f;
    TeamDirective sz_dir{};
    sz_dir.paint_zone_interior = true;
    sz_dir.protect_zone = true;
    sz_dir.has_live_objective_pos = true;
    sz_dir.objective_pos = {0.0f, 0.0f, 0.0f};
    sz_dir.zone_half_extents = {12.0f, 0.0f, 12.0f};
    int sz_shots = 0;
    for (uint32_t f = 1; f <= 210u; ++f) {
        obs[2].firing = true;
        const auto out = sz_bot.tick(obs, dry_stale_sense, sz_dir, nav, {}, 1.0f / 60.0f, f);
        if (out.shoot) ++sz_shots;
    }
    REQUIRE(sz_shots >= 180);
    REQUIRE(sz_bot.unstuck_count() == 0);

    // 5. Tower Control deck jump + Rainmaker carrier charge-release cycle
    StageNavigator tc_nav;
    tc_nav.init_for_stage(1, BattleRule::TowerControl);
    BotBrain tc_bot;
    tc_bot.init(3, 0, 1040, Difficulty::Normal, 555u);
    obs[3] = obs[1];
    obs[3].slot = 3;
    obs[3].pos = {0.0f, 0.0f, 3.0f};
    TeamDirective tc_dir{};
    tc_dir.ride_or_escort_objective = true;
    tc_dir.has_live_objective_pos = true;
    tc_dir.objective_pos = {0.0f, 2.0f, 0.0f};
    bool jumped = false;
    for (uint32_t f = 1; f <= 30u; ++f) {
        if (tc_bot.tick(obs, painted_sense, tc_dir, tc_nav, {}, 1.0f / 60.0f, f).jump) jumped = true;
    }
    REQUIRE(jumped);

    TeamDirective rm_car{};
    rm_car.is_rainmaker_carrier = true;
    rm_car.push_aggressively = true;
    rm_car.has_live_objective_pos = true;
    rm_car.objective_pos = {0.0f, 0.0f, -50.0f};
    int rm_hold = 0;
    int rm_rel = 0;
    int rm_swim = 0;
    for (uint32_t f = 1; f <= 70u; ++f) {
        const auto rm_out = tc_bot.tick(obs, painted_sense, rm_car, tc_nav, {}, 1.0f / 60.0f, f);
        if (rm_out.shoot)
            ++rm_hold;
        else {
            ++rm_rel;
            if (rm_out.squid) ++rm_swim;
        }
    }
    REQUIRE(rm_hold >= 40 && rm_rel >= 16 && rm_swim >= 8);

    // Rainmaker pedestal / tall MapObj boarding pushes straight into face, swims up, and crest-jumps
    StageNavigator rm_nav;
    rm_nav.init_for_stage(1, BattleRule::Rainmaker);
    BotBrain climb_bot;
    climb_bot.init(3, 0, 1040, Difficulty::Normal, 777u);
    obs[3].pos = {0.0f, 0.0f, 3.0f};
    TeamDirective rm_climb{};
    rm_climb.pickup_rainmaker = true;
    rm_climb.has_live_objective_pos = true;
    rm_climb.objective_pos = {0.0f, 3.0f, 0.0f};
    bool saw_wall_swim = false;
    bool crest_jumped = false;
    for (uint32_t f = 1; f <= 80u; ++f) {
        const auto cl_out = climb_bot.tick(obs, painted_sense, rm_climb, rm_nav, {}, 1.0f / 60.0f, f);
        if (f > 20u && cl_out.wall_swim && cl_out.squid && cl_out.move_dir.z < -0.8f) {
            saw_wall_swim = true;
        }
        if (cl_out.jump) crest_jumped = true;
    }
    REQUIRE(saw_wall_swim);
    REQUIRE(crest_jumped);
    REQUIRE(climb_bot.unstuck_count() == 0);

    // Once inside the Tower deck footprint, stop wall-climbing the center pole and ride the deck
    BotBrain ride_bot;
    ride_bot.init(3, 0, 1040, Difficulty::Normal, 888u);
    obs[3].pos = {0.0f, 5.0f, 0.5f};
    TeamDirective tc_ride{};
    tc_ride.ride_or_escort_objective = true;
    tc_ride.has_live_objective_pos = true;
    tc_ride.objective_pos = {0.0f, 7.53f, 0.0f};
    bool climbed_on_deck = false;
    for (uint32_t f = 1; f <= 30u; ++f) {
        if (ride_bot.tick(obs, painted_sense, tc_ride, tc_nav, {}, 1.0f / 60.0f, f).wall_swim) {
            climbed_on_deck = true;
        }
    }
    REQUIRE(!climbed_on_deck);

    // 6. Pin verified Gambit PlayerVirtualInput & live Player action flag offsets
    REQUIRE(addr::kVirtBtnJumpOff == 0x28u);
    REQUIRE(addr::kVirtBtnShootOff == 0x29u);
    REQUIRE(addr::kVirtBtnSubOff == 0x2Au);
    REQUIRE(addr::kVirtBtnSquidOff == 0x2Bu);
    REQUIRE(addr::kPlayerActJumpOff == 0xC4u);
    REQUIRE(addr::kPlayerActShootOff == 0xD8u);
    REQUIRE(addr::kPlayerActSubOff == 0xDDu);
    REQUIRE(addr::kPlayerActSquidOff == 0xFDu);
}

void test_no_overpaint_and_friendly_swim_relocate() {
    ai::StageNavigator nav;
    nav.init_for_stage(1, BattleRule::TurfWar);
    ai::PerceptionEngine pe;
    pe.reset();

    std::array<ai::PlayerObservation, 8> obs{};
    for (int s = 0; s < 8; ++s) {
        obs[static_cast<size_t>(s)].valid = true;
        obs[static_cast<size_t>(s)].slot = s;
        obs[static_cast<size_t>(s)].team = (s < 4) ? 0 : 1;
        obs[static_cast<size_t>(s)].weapon_id = 1040;
        obs[static_cast<size_t>(s)].alive = (s == 1);
        obs[static_cast<size_t>(s)].ink_norm = 1.0f;
        obs[static_cast<size_t>(s)].damage = 0.0f;
        obs[static_cast<size_t>(s)].pos = {0.0f, 0.0f, 0.0f};
        obs[static_cast<size_t>(s)].forward = {0.0f, 0.0f, 1.0f};
        pe.set_observation(s, obs[static_cast<size_t>(s)]);
    }

    const auto prof = profile_for(Difficulty::Normal);
    pe.record_live_floor_ink(1, InkSample::Friendly);
    (void)pe.evaluate_for_bot(1, nav, prof, 200u);
    REQUIRE(pe.friendly_ink_fraction_near({0.0f, 0.0f, 0.0f}, nav, 0, 1) > 0.0f);

    ai::BotSenseSnapshot painted_sense{};
    painted_sense.underfoot = InkSample::Friendly;
    painted_sense.live_underfoot = InkSample::Friendly;
    painted_sense.has_live_floor_ink = true;
    painted_sense.ahead_short = InkSample::Friendly;
    painted_sense.ahead_mid = InkSample::Friendly;
    painted_sense.has_unpainted_target = true;
    painted_sense.unpainted_target_dist = 40.0f;
    painted_sense.unpainted_ink_target = {40.0f, 0.0f, 0.0f};

    ai::BotBrain bot;
    bot.init(1, 0, 1040, Difficulty::Normal, 303u);
    ai::TeamDirective dir{};
    dir.role = ai::TeamRole::TurfPainter;
    dir.goal_node = 14;
    dir.objective_pos = {80.0f, 0.0f, 0.0f};

    int shots_on_friendly = 0;
    int squids_on_friendly = 0;
    for (uint32_t f = 1; f <= 40u; ++f) {
        const auto out = bot.tick(obs, painted_sense, dir, nav, {}, 1.0f / 60.0f, f);
        if (out.shoot) ++shots_on_friendly;
        if (out.squid) ++squids_on_friendly;
    }
    REQUIRE(shots_on_friendly == 0);
    REQUIRE(squids_on_friendly >= 25);

    // On fresh unpainted turf, the bot should resume firing to ink new territory
    ai::BotSenseSnapshot unpainted_sense = painted_sense;
    unpainted_sense.underfoot = InkSample::Neutral;
    unpainted_sense.live_underfoot = InkSample::Neutral;
    unpainted_sense.ahead_short = InkSample::Neutral;
    unpainted_sense.unpainted_target_dist = 6.0f;
    unpainted_sense.unpainted_ink_target = {6.0f, 0.0f, 0.0f};

    ai::BotBrain painter;
    painter.init(1, 0, 1040, Difficulty::Normal, 404u);
    int shots_on_unpainted = 0;
    for (uint32_t f = 1; f <= 40u; ++f) {
        const auto out = painter.tick(obs, unpainted_sense, dir, nav, {}, 1.0f / 60.0f, f);
        if (out.shoot) ++shots_on_unpainted;
    }
    REQUIRE(shots_on_unpainted >= 18);
}

void test_team_dispersion_and_full_map_exploration() {
    ai::StageNavigator nav;
    nav.init_for_stage(1, BattleRule::TurfWar);
    REQUIRE(nav.nodes().size() >= 25u);

    std::array<ai::PlayerObservation, 8> obs{};
    for (int s = 0; s < 8; ++s) {
        obs[static_cast<size_t>(s)].valid = true;
        obs[static_cast<size_t>(s)].slot = s;
        obs[static_cast<size_t>(s)].team = (s < 4) ? 0 : 1;
        obs[static_cast<size_t>(s)].weapon_id = 1040;
        obs[static_cast<size_t>(s)].alive = true;
        obs[static_cast<size_t>(s)].ink_norm = 1.0f;
        obs[static_cast<size_t>(s)].damage = 0.0f;
        obs[static_cast<size_t>(s)].forward = {0.0f, 0.0f, 1.0f};
        obs[static_cast<size_t>(s)].pos =
            (s < 4) ? ai::Vec3{static_cast<float>(s) * 2.0f, 0.0f, -60.0f} : ai::Vec3{0.0f, 0.0f, 120.0f};
    }

    ai::PerceptionEngine pe;
    pe.reset();
    for (size_t i = 0; i < 8u; ++i) pe.set_observation(static_cast<int>(i), obs[i]);

    ai::TeamDirector dir;
    dir.reset(0);
    dir.update(0, BattleRule::TurfWar, Difficulty::Normal, 0.35f, obs, nav, 180u, nullptr, &pe);

    const int g1 = dir.directive_for(1).goal_node;
    const int g2 = dir.directive_for(2).goal_node;
    const int g3 = dir.directive_for(3).goal_node;
    REQUIRE(g1 >= 0 && g2 >= 0 && g3 >= 0);
    REQUIRE(g1 != g2);
    REQUIRE(g1 != g3);
    REQUIRE(g2 != g3);

    const ai::Vec3 p1 = nav.nodes()[static_cast<size_t>(g1)].pos;
    const ai::Vec3 p2 = nav.nodes()[static_cast<size_t>(g2)].pos;
    const ai::Vec3 p3 = nav.nodes()[static_cast<size_t>(g3)].pos;
    auto dist_xz = [](const ai::Vec3& a, const ai::Vec3& b) { return std::hypot(a.x - b.x, a.z - b.z); };
    REQUIRE(dist_xz(p1, p2) > 20.0f);
    REQUIRE(dist_xz(p1, p3) > 20.0f);
    REQUIRE(dist_xz(p2, p3) > 20.0f);
}

void test_human_demo_recording_and_imitation_training() {
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec) / "offline_battle_imitation_test";
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    auto& imit = ai::ImitationManager::instance();
    imit.set_data_dir(tmp_dir.string());
    imit.reset_all_data();

    ai::StageNavigator nav;
    nav.init_for_stage(1, BattleRule::TurfWar);
    ai::PerceptionEngine pe;
    pe.reset();

    std::array<ai::PlayerObservation, 8> obs{};
    for (int s = 0; s < 8; ++s) {
        obs[static_cast<size_t>(s)].valid = true;
        obs[static_cast<size_t>(s)].slot = s;
        obs[static_cast<size_t>(s)].team = (s < 4) ? 0 : 1;
        obs[static_cast<size_t>(s)].weapon_id = 1040;
        obs[static_cast<size_t>(s)].alive = true;
        obs[static_cast<size_t>(s)].ink_norm = 0.85f;
        obs[static_cast<size_t>(s)].damage = 0.0f;
        obs[static_cast<size_t>(s)].forward = {0.0f, 0.0f, 1.0f};
        obs[static_cast<size_t>(s)].pos = (s == 0) ? ai::Vec3{65.0f, 0.0f, 10.0f} : ai::Vec3{0.0f, 0.0f, 120.0f};
        pe.set_observation(s, obs[static_cast<size_t>(s)]);
    }

    imit.begin_match(1, BattleRule::TurfWar);
    ai::TeamDirective dummy_dir{};
    dummy_dir.objective_pos = {65.0f, 0.0f, 20.0f};
    const auto prof = profile_for(Difficulty::Normal);

    float target_u = 0.0f;
    float target_v = 0.0f;
    float target_y = 0.0f;
    for (int i = 0; i < 160; ++i) {
        const float t = static_cast<float>(i) / 159.0f;
        obs[0].pos = {30.0f + 55.0f * t, 0.0f, -60.0f + 85.0f * t};
        obs[0].submerged = (i % 3 != 0);
        obs[0].firing = (i % 3 == 0);
        obs[0].vel = {2.0f, 0.0f, 5.0f};
        pe.set_observation(0, obs[0]);
        pe.set_floor_ink(0, obs[0].submerged ? InkSample::Friendly : InkSample::Neutral);

        ai::DemoSample sample{};
        sample.stage_id = 1u;
        sample.rule = 0u;
        sample.weapon_class = 0u;
        sample.action_flags = static_cast<uint8_t>((obs[0].firing ? 1u : 0u) | (obs[0].submerged ? 2u : 0u));
        ai::world_to_team_uv(obs[0].pos, nav, 0, sample.rel_u, sample.rel_v, sample.rel_y);
        sample.aim_pitch = -0.18f;
        const auto sense = pe.evaluate_for_bot(0, nav, prof, static_cast<uint32_t>(i + 10));
        ai::extract_imitation_features(obs[0], sense, dummy_dir, nav, t, sample.features);
        imit.record_sample(sample);
        if (i == 120) {
            target_u = sample.rel_u;
            target_v = sample.rel_v;
            target_y = sample.rel_y;
        }
    }
    REQUIRE(imit.current_match_samples() == 160u);
    REQUIRE(imit.finish_match_and_train(true));

    const auto model = imit.snapshot_model();
    REQUIRE(model.matches_recorded == 1u);
    REQUIRE(model.total_samples == 160u);
    REQUIRE((model.stages_covered_mask & (1u << 1)) != 0u);
    REQUIRE(model.stage_waypoint_count[1] >= 1u);
    REQUIRE(std::isfinite(model.train_loss));
    REQUIRE(model.learned_swim_rate > 0.45f);
    REQUIRE(model.learned_flank_width > 0.15f);

    const float visited_heat = ai::query_model_heatmap(model, 1, target_u, target_v);
    const float opposite_heat = ai::query_model_heatmap(model, 1, target_u, -target_v);
    REQUIRE(visited_heat > opposite_heat);
    (void)target_y;

    REQUIRE(imit.train_from_saved_demos());
    float probe_feats[ai::kImitFeatureDim]{};
    probe_feats[0] = 0.8f;
    probe_feats[5] = 1.0f;
    const auto pred = imit.predict(probe_feats);
    REQUIRE(pred.valid);
    REQUIRE(pred.shoot_prob >= 0.0f && pred.shoot_prob <= 1.0f);
    REQUIRE(pred.squid_prob >= 0.0f && pred.squid_prob <= 1.0f);

    const size_t before_nodes = nav.nodes().size();
    nav.inject_learned_waypoints(imit.get_stage_waypoints_uv(1), 0);
    REQUIRE(nav.nodes().size() >= before_nodes);

    imit.reset_all_data();
    std::filesystem::remove_all(tmp_dir, ec);
}

void test_shareable_demo_packs_merge_dedup_and_json_report() {
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec) / "offline_battle_share_pack_test";
    std::filesystem::remove_all(tmp_dir, ec);
    const auto demos_dir = tmp_dir / "offline_battle_demos";
    std::filesystem::create_directories(demos_dir, ec);

    ai::StageNavigator nav1;
    nav1.init_for_stage(1, BattleRule::TurfWar);
    ai::StageNavigator nav5;
    nav5.init_for_stage(5, BattleRule::TurfWar);
    ai::PerceptionEngine pe;
    pe.reset();

    auto build_samples = [&](int stage_id, const ai::StageNavigator& nav, float v_bias) {
        std::vector<ai::DemoSample> out;
        out.reserve(60);
        ai::PlayerObservation me{};
        me.valid = true;
        me.slot = 0;
        me.team = 0;
        me.weapon_id = 1040;
        me.alive = true;
        me.ink_norm = 0.85f;
        me.forward = {0.0f, 0.0f, 1.0f};
        pe.set_observation(0, me);
        const auto prof = profile_for(Difficulty::Normal);
        ai::TeamDirective dir{};
        for (int i = 0; i < 60; ++i) {
            const float t = static_cast<float>(i) / 59.0f;
            me.pos = {v_bias * 40.0f, 0.0f, -50.0f + 90.0f * t};
            me.submerged = (i % 2 == 0);
            me.firing = (i % 2 != 0);
            pe.set_observation(0, me);
            pe.set_floor_ink(0, me.submerged ? InkSample::Friendly : InkSample::Neutral);

            ai::DemoSample s{};
            s.stage_id = static_cast<uint8_t>(stage_id);
            s.rule = 0u;
            s.weapon_class = 0u;
            s.action_flags = static_cast<uint8_t>((me.firing ? 1u : 0u) | (me.submerged ? 2u : 0u));
            ai::world_to_team_uv(me.pos, nav, 0, s.rel_u, s.rel_v, s.rel_y);
            s.aim_pitch = -0.20f;
            const auto sense = pe.evaluate_for_bot(0, nav, prof, static_cast<uint32_t>(i + 1));
            ai::extract_imitation_features(me, sense, dir, nav, t, s.features);
            out.push_back(s);
        }
        return out;
    };

    const auto samples_a = build_samples(1, nav1, 0.8f);
    const auto samples_b = build_samples(5, nav5, -0.7f);
    REQUIRE(ai::write_demo_file((demos_dir / "tester_a.splatdemo").string(), 1u, samples_a));
    REQUIRE(ai::write_demo_file((demos_dir / "tester_b.splatdemo").string(), 1u, samples_b));
    REQUIRE(ai::write_demo_file((demos_dir / "tester_a_copy.splatdemo").string(), 1u, samples_a));

    uint32_t merged_matches = 0;
    std::vector<ai::DemoSample> merged_samples;
    const auto stats = ai::load_all_demo_files_from_paths({demos_dir.string()}, merged_matches, merged_samples);
    REQUIRE(stats.files_loaded == 2u);
    REQUIRE(stats.duplicate_files_skipped == 1u);
    REQUIRE(stats.total_matches == 2u);
    REQUIRE(stats.total_samples == 120u);
    REQUIRE((stats.stages_mask & (1u << 1)) != 0u);
    REQUIRE((stats.stages_mask & (1u << 5)) != 0u);

    auto& imit = ai::ImitationManager::instance();
    imit.set_data_dir(tmp_dir.string());
    REQUIRE(imit.train_from_saved_demos());
    REQUIRE(imit.loaded_demo_file_count() == 2u);
    const auto snap = imit.snapshot_model();
    REQUIRE(snap.total_samples == 120u);
    REQUIRE((snap.stages_covered_mask & (1u << 1)) != 0u);
    REQUIRE((snap.stages_covered_mask & (1u << 5)) != 0u);

    std::string out_demo;
    std::string out_json;
    REQUIRE(imit.export_shareable_pack(false, out_demo, out_json));
    REQUIRE(std::filesystem::exists(out_demo));
    REQUIRE(std::filesystem::exists(out_json));

    uint32_t check_matches = 0;
    std::vector<ai::DemoSample> check_samples;
    REQUIRE(ai::read_demo_file(out_demo, check_matches, check_samples));
    REQUIRE(check_matches == 2u);
    REQUIRE(check_samples.size() == 120u);

    std::ifstream jf(out_json, std::ios::binary);
    REQUIRE(jf.is_open());
    const std::string json_text((std::istreambuf_iterator<char>(jf)), std::istreambuf_iterator<char>());
    REQUIRE(json_text.find("\"priors\"") != std::string::npos);
    REQUIRE(json_text.find("Walleye Warehouse") != std::string::npos);
    REQUIRE(json_text.find("Camp Triggerfish") != std::string::npos);

    imit.reset_all_data();
    std::filesystem::remove_all(tmp_dir, ec);
}

void test_selfplay_evolution_and_persistence() {
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path() / "offline_battle_selfplay_unit_test";
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    auto& imit = ImitationManager::instance();
    imit.set_data_dir(tmp_dir.string());
    imit.reset_all_data();

    auto& sp = SelfPlayTrainer::instance();
    sp.configure_for_test(tmp_dir.string(), 2, 1200u, 0.08f, 0.05f);
    REQUIRE(sp.enabled());
    REQUIRE(sp.match_tick_limit() == 1200u);

    const LearnedPlaystyleModel base_champ = sp.champion_snapshot();
    REQUIRE(base_champ.total_samples >= 200u);

    const auto mirrored = sp.pick_mirrored_team_weapons(0x12345678u);
    for (int wid : mirrored) {
        REQUIRE(get_weapon_profile(wid).weapon_set_id == wid);
    }

    StageNavigator nav;
    nav.init_for_stage(3, BattleRule::SplatZones);
    nav.calibrate_from_spawns({-40.0f, 0.0f, 60.0f}, {40.0f, 0.0f, -60.0f});

    sp.begin_match(3, BattleRule::SplatZones);
    const LearnedPlaystyleModel* alpha_m = sp.model_for_team(0);
    const LearnedPlaystyleModel* bravo_m = sp.model_for_team(1);
    REQUIRE(alpha_m != nullptr && bravo_m != nullptr);
    // Antithetic symmetry around interior MLP weights
    REQUIRE(std::abs((alpha_m->w1[0][0] + bravo_m->w1[0][0]) - 2.0f * base_champ.w1[0][0]) < 1e-4f);
    const float eps_sign = alpha_m->w1[0][0] - base_champ.w1[0][0];

    std::array<PlayerObservation, 8> obs{};
    for (int s = 0; s < 8; ++s) {
        obs[static_cast<size_t>(s)].valid = true;
        obs[static_cast<size_t>(s)].slot = s;
        obs[static_cast<size_t>(s)].team = (s < 4) ? 0 : 1;
        obs[static_cast<size_t>(s)].alive = true;
        obs[static_cast<size_t>(s)].ink_norm = 0.8f;
        obs[static_cast<size_t>(s)].pos = (s < 4) ? Vec3{-5.0f * s, 0.0f, 10.0f} : Vec3{15.0f, 0.0f, -20.0f};
    }
    std::array<InkSample, 8> foot_ink{
        InkSample::Friendly, InkSample::Friendly, InkSample::Friendly, InkSample::Friendly,
        InkSample::Neutral,  InkSample::Neutral,  InkSample::Neutral,  InkSample::Neutral,
    };
    std::array<int, 8> unstucks{};
    std::array<bool, 8> shooting{true, true, false, false, false, false, false, false};
    RankedObjectiveState obj{};
    obj.valid = true;
    obj.rule = BattleRule::SplatZones;
    obj.zone_count = 1;
    obj.zone_owner[0] = 0;

    for (uint32_t f = 1u; f <= 30u; ++f) {
        // Alpha explores distinct cells and splats a Bravo bot on tick 15
        obs[0].pos = {-20.0f + static_cast<float>(f) * 1.5f, 0.0f, 15.0f - static_cast<float>(f)};
        obs[4].alive = (f != 15u);
        obs[5].damage = static_cast<float>(f) * 2.0f;
        sp.record_tick(f, obs, foot_ink, unstucks, shooting, obj, nav);
    }

    const bool done1 = sp.finish_match(30u);
    REQUIRE(!done1);
    REQUIRE(sp.last_alpha_score() > sp.last_bravo_score());

    const LearnedPlaystyleModel updated = sp.champion_snapshot();
    REQUIRE(updated.matches_recorded == base_champ.matches_recorded + 1u);
    REQUIRE((updated.stages_covered_mask & (1u << 3u)) != 0u);
    // Gradient step moved w1[0][0] in the winning Alpha (+eps) direction
    if (std::abs(eps_sign) > 1e-6f) {
        REQUIRE((updated.w1[0][0] - base_champ.w1[0][0]) * eps_sign > 0.0f);
    }

    LearnedPlaystyleModel loaded{};
    REQUIRE(read_learned_model_file((tmp_dir / "offline_battle_learned.bin").string(), loaded));
    REQUIRE(loaded.magic == 0x53504C4Du);
    REQUIRE(loaded.version == 1u);
    REQUIRE(loaded.matches_recorded == updated.matches_recorded);
    REQUIRE(std::filesystem::exists(tmp_dir / "offline_battle_selfplay.csv", ec));

    sp.begin_match(3, BattleRule::SplatZones);
    // Test interleaved rule & stage rotation across consecutive match setups
    int st0 = -1, st1 = -1, st2 = -1, st3 = -1;
    BattleRule r0{}, r1{}, r2{}, r3{};
    uint32_t seed0 = 0, seed1 = 0, seed2 = 0, seed3 = 0;
    sp.pick_next_match_setup(st0, r0, seed0);
    sp.pick_next_match_setup(st1, r1, seed1);
    sp.pick_next_match_setup(st2, r2, seed2);
    sp.pick_next_match_setup(st3, r3, seed3);
    REQUIRE(st1 == (st0 + 1) % 16);
    REQUIRE(st2 == (st0 + 2) % 16);
    REQUIRE(st3 == (st0 + 3) % 16);
    REQUIRE(r0 != r1);
    REQUIRE(r1 != r2);
    REQUIRE(r2 != r3);
    REQUIRE(r0 != r2);

    // Record strongly biased winning-team actions (Alpha) and verify supervised MLP step shifts shoot_prob up
    LearnedPlaystyleModel before_sup = sp.champion_snapshot();
    float probe_feat[kImitFeatureDim]{0.2f, 0.8f, 0.5f, 0.1f, 0.9f, 0.7f, 0.85f, 0.1f,
                                       1.0f, 0.5f, 0.2f, 0.4f, 0.6f, 0.3f, 0.5f, 0.0f};
    const float shoot_before = evaluate_mlp(before_sup, probe_feat).shoot_prob;
    BotControlOutput win_act{};
    win_act.shoot = true;
    win_act.squid = false;
    win_act.jump = false;
    win_act.sub = false;
    for (uint32_t f = 12u; f <= 360u; f += 12u) {
        sp.record_bot_action(f, 0, probe_feat, win_act);
    }
    for (uint32_t f = 1u; f <= 30u; ++f) {
        obs[0].pos = {-20.0f + static_cast<float>(f) * 1.5f, 0.0f, 15.0f - static_cast<float>(f)};
        obs[4].alive = (f != 15u);
        obs[5].damage = static_cast<float>(f) * 2.0f;
        sp.record_tick(f, obs, foot_ink, unstucks, shooting, obj, nav);
    }
    const bool done2 = sp.finish_match(30u);
    REQUIRE(done2);
    const LearnedPlaystyleModel after_sup = sp.champion_snapshot();
    const float shoot_after = evaluate_mlp(after_sup, probe_feat).shoot_prob;
    REQUIRE(shoot_after > shoot_before - 0.01f);

    imit.reset_all_data();
    std::filesystem::remove_all(tmp_dir, ec);
}

void test_merge_learned_models() {
    LearnedPlaystyleModel base{};
    base.magic = 0x53504C4Du;
    base.version = 1u;
    base.matches_recorded = 10u;
    base.total_samples = 1000u;
    base.stages_covered_mask = (1u << 1u);
    base.stage_heatmap[1][5 * kImitHeatmapDim + 5] = 0.6f;

    LearnedPlaystyleModel w1 = base;
    w1.matches_recorded = 13u; // +3 delta
    w1.total_samples = 1400u;   // +400 delta
    w1.stages_covered_mask |= (1u << 2u);
    w1.learned_swim_rate = 0.50f;
    w1.learned_aggression = 0.90f;
    w1.w1[0][0] = 0.40f;
    w1.b2[1] = -0.20f;
    w1.stage_heatmap[2][14 * kImitHeatmapDim + 12] = 0.90f;
    w1.stage_heatmap[1][5 * kImitHeatmapDim + 5] = 0.80f;

    LearnedPlaystyleModel w2 = base;
    w2.matches_recorded = 15u; // +5 delta
    w2.total_samples = 1600u;   // +600 delta
    w2.stages_covered_mask |= (1u << 4u);
    w2.learned_swim_rate = 0.70f;
    w2.learned_aggression = 1.10f;
    w2.w1[0][0] = 0.80f;
    w2.b2[1] = 0.60f;
    w2.stage_heatmap[4][10 * kImitHeatmapDim + 18] = 0.95f;
    w2.stage_heatmap[1][5 * kImitHeatmapDim + 5] = 0.40f;

    LearnedPlaystyleModel merged{};
    REQUIRE(merge_learned_models({w1, w2}, &base, merged));
    REQUIRE(merged.magic == 0x53504C4Du);
    REQUIRE(merged.version == 1u);
    REQUIRE(merged.matches_recorded == 18u); // 10 + 3 + 5
    REQUIRE(merged.total_samples == 2000u);  // 1000 + 400 + 600
    REQUIRE((merged.stages_covered_mask & (1u << 1u)) != 0u);
    REQUIRE((merged.stages_covered_mask & (1u << 2u)) != 0u);
    REQUIRE((merged.stages_covered_mask & (1u << 4u)) != 0u);
    REQUIRE(std::abs(merged.learned_swim_rate - 0.60f) < 1e-4f);
    REQUIRE(std::abs(merged.learned_aggression - 1.00f) < 1e-4f);
    REQUIRE(std::abs(merged.w1[0][0] - 0.60f) < 1e-4f);
    REQUIRE(std::abs(merged.b2[1] - 0.20f) < 1e-4f);
    REQUIRE(std::abs(merged.stage_heatmap[1][5 * kImitHeatmapDim + 5] - 0.60f) < 1e-4f);
    REQUIRE(std::abs(merged.stage_heatmap[2][14 * kImitHeatmapDim + 12] - 0.90f) < 1e-4f);
    REQUIRE(std::abs(merged.stage_heatmap[4][10 * kImitHeatmapDim + 18] - 0.95f) < 1e-4f);
    REQUIRE(merged.stage_waypoint_count[2] >= 1u);
    REQUIRE(merged.stage_waypoint_count[4] >= 1u);

    // Variance-preserving batched ES scaling (sqrt(N) relative to base)
    LearnedPlaystyleModel merged_es{};
    w1.learned_aggression = 1.10f; // +0.10 from base 1.00
    w2.learned_aggression = 1.10f; // +0.10 from base 1.00
    base.learned_aggression = 1.00f;
    w1.w1[0][0] = 0.20f;
    w2.w1[0][0] = 0.20f;
    base.w1[0][0] = 0.00f;
    REQUIRE(merge_learned_models({w1, w2}, &base, merged_es, true));
    const float expected_aggr = 1.00f + std::sqrt(2.0f) * 0.10f;
    const float expected_w = std::sqrt(2.0f) * 0.20f;
    REQUIRE(std::abs(merged_es.learned_aggression - expected_aggr) < 1e-4f);
    REQUIRE(std::abs(merged_es.w1[0][0] - expected_w) < 1e-4f);
}

void set_test_env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value && *value) {
        setenv(name, value, 1);
    } else {
        unsetenv(name);
    }
#endif
}

void test_selfplay_env_rule_mapping() {
    struct RuleCase {
        const char* env_val;
        BattleRule expected;
    };
    const RuleCase cases[] = {
        {"turf", BattleRule::TurfWar},
        {"zones", BattleRule::SplatZones},
        {"tower", BattleRule::TowerControl},
        {"rainmaker", BattleRule::Rainmaker},
    };
    set_test_env("OFFLINE_BATTLE_SELFPLAY", "1");
    set_test_env("OFFLINE_BATTLE_SELFPLAY_STAGE", "0");
    auto& trainer = SelfPlayTrainer::instance();
    for (const auto& c : cases) {
        set_test_env("OFFLINE_BATTLE_SELFPLAY_RULE", c.env_val);
        trainer.init("");
        int stage = -1;
        BattleRule rule = BattleRule::TurfWar;
        uint32_t seed = 0u;
        trainer.pick_next_match_setup(stage, rule, seed);
        REQUIRE(stage == 0);
        REQUIRE(rule == c.expected);
    }
    set_test_env("OFFLINE_BATTLE_SELFPLAY_RULE", "");
    set_test_env("OFFLINE_BATTLE_SELFPLAY_STAGE", "");
    set_test_env("OFFLINE_BATTLE_SELFPLAY", "");
    trainer.init("");
    REQUIRE(!trainer.enabled());
}

void test_continuous_overpaint_gate_and_selfplay_wasted_ink_penalty() {
    // Part 1: Verify continuous overpaint suppression threshold above old 0.25 dead zone
    StageNavigator nav;
    nav.init_for_stage(1, BattleRule::TurfWar);

    std::array<PlayerObservation, 8> obs{};
    for (int s = 0; s < 8; ++s) {
        obs[static_cast<size_t>(s)].valid = true;
        obs[static_cast<size_t>(s)].slot = s;
        obs[static_cast<size_t>(s)].team = (s < 4) ? 0 : 1;
        obs[static_cast<size_t>(s)].weapon_id = 1040;
        obs[static_cast<size_t>(s)].alive = (s == 1);
        obs[static_cast<size_t>(s)].ink_norm = 0.90f;
        obs[static_cast<size_t>(s)].pos = {0.0f, 0.0f, 0.0f};
        obs[static_cast<size_t>(s)].forward = {1.0f, 0.0f, 0.0f};
    }

    BotSenseSnapshot friendly_sense{};
    friendly_sense.underfoot = InkSample::Friendly;
    friendly_sense.live_underfoot = InkSample::Friendly;
    friendly_sense.has_live_floor_ink = true;
    friendly_sense.ahead_short = InkSample::Friendly;
    friendly_sense.ahead_mid = InkSample::Neutral;
    friendly_sense.has_unpainted_target = true;
    friendly_sense.unpainted_target_dist = 6.0f;
    friendly_sense.unpainted_ink_target = {6.0f, 0.0f, 0.0f};

    TeamDirective turf_dir{};
    turf_dir.role = TeamRole::TurfPainter;
    turf_dir.goal_node = 14;
    turf_dir.has_live_objective_pos = true;
    turf_dir.objective_pos = {6.0f, 0.0f, 0.0f};

    // b2[0] = -0.20 => shoot_prob ~= 0.450; b2[1] = 0.0 => squid_prob = 0.500
    LearnedPlaystyleModel low_overpaint{};
    low_overpaint.magic = 0x53504C4Du;
    low_overpaint.version = 1u;
    low_overpaint.total_samples = 500u;
    low_overpaint.b2[0] = -0.20f;
    low_overpaint.b2[1] = 0.0f;
    low_overpaint.learned_paint_on_friendly_rate = 0.30f; // Above old 0.25 cutoff; thresh ~= 0.571 > 0.450

    BotBrain bot_low;
    bot_low.init(1, 0, 1040, Difficulty::Hard, 606u);
    const auto out_low = bot_low.tick(obs, friendly_sense, turf_dir, nav, {}, 1.0f / 60.0f, 1u, &low_overpaint, 0.85f);
    REQUIRE(bot_low.state() == BotState::PaintTurf);
    REQUIRE(!out_low.shoot);
    REQUIRE(out_low.squid);

    LearnedPlaystyleModel high_overpaint = low_overpaint;
    high_overpaint.learned_paint_on_friendly_rate = 0.49f; // thresh ~= 0.361 < 0.450
    BotBrain bot_high;
    bot_high.init(1, 0, 1040, Difficulty::Hard, 606u);
    const auto out_high =
        bot_high.tick(obs, friendly_sense, turf_dir, nav, {}, 1.0f / 60.0f, 1u, &high_overpaint, 0.85f);
    REQUIRE(bot_high.state() == BotState::PaintTurf);
    REQUIRE(out_high.shoot);

    // Part 2 & Part 3: Smart wasted-ink escalation (>20 ticks dry) + stronger friendly-ink swim reward
    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path() / "splatpc_overpaint_penalty_test";
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    auto& imit = ImitationManager::instance();
    imit.set_data_dir(tmp_dir.string());
    imit.reset_all_data();

    auto& sp = SelfPlayTrainer::instance();
    sp.configure_for_test(tmp_dir.string(), 2, 1200u, 0.06f, 0.05f);

    auto run_overpaint_vs_swim = [&](uint32_t ticks) -> std::pair<float, float> {
        sp.begin_match(1, BattleRule::TurfWar);
        std::array<PlayerObservation, 8> sp_obs{};
        sp_obs[0].valid = true;
        sp_obs[0].slot = 0;
        sp_obs[0].team = 0;
        sp_obs[0].alive = true;
        sp_obs[0].ink_norm = 0.9f;
        sp_obs[0].pos = {-40.0f, 0.0f, 40.0f};
        sp_obs[0].submerged = false;

        sp_obs[4].valid = true;
        sp_obs[4].slot = 4;
        sp_obs[4].team = 1;
        sp_obs[4].alive = true;
        sp_obs[4].ink_norm = 0.9f;
        sp_obs[4].pos = {40.0f, 0.0f, -40.0f};
        sp_obs[4].submerged = true;
        sp_obs[4].vel = {5.0f, 0.0f, 0.0f};

        std::array<InkSample, 8> foot{};
        foot[0] = InkSample::Friendly;
        foot[4] = InkSample::Friendly;
        std::array<int, 8> unstucks{};
        std::array<bool, 8> shooting{};
        shooting[0] = true;
        RankedObjectiveState obj{};
        for (uint32_t f = 1u; f <= ticks; ++f) {
            sp.record_tick(f, sp_obs, foot, unstucks, shooting, obj, nav);
        }
        (void)sp.finish_match(ticks);
        return {sp.last_alpha_score(), sp.last_bravo_score()};
    };

    const auto [alpha_60, bravo_60] = run_overpaint_vs_swim(60u);
    REQUIRE(bravo_60 > alpha_60 + 4.5f);

    const auto [alpha_10, bravo_10] = run_overpaint_vs_swim(10u);
    (void)bravo_10;
    REQUIRE(alpha_60 < alpha_10 - 2.0f);

    imit.reset_all_data();
    set_test_env("OFFLINE_BATTLE_SELFPLAY", "");
    sp.init("");
    REQUIRE(!sp.enabled());
    std::filesystem::remove_all(tmp_dir, ec);
}

void test_splatoon1_weapon_role_playbooks() {
    // 1. Paint rating differentiates real turf painters from Blasters and Chargers
    const auto& jr = get_weapon_profile(1010);
    const auto& roller = get_weapon_profile(2010);
    const auto& brush = get_weapon_profile(2031);
    const auto& blaster = get_weapon_profile(1111);
    const auto& charger = get_weapon_profile(4010);
    REQUIRE(weapon_paint_rating(roller) >= 0.85f);
    REQUIRE(weapon_paint_rating(brush) >= 0.85f);
    REQUIRE(weapon_paint_rating(jr) >= 0.85f);
    REQUIRE(weapon_paint_rating(blaster) <= 0.30f);
    REQUIRE(weapon_paint_rating(charger) <= 0.30f);
    REQUIRE(is_fast_objective_runner(brush));
    REQUIRE(!is_fast_objective_runner(charger));

    // 2. TeamDirector assigns roles by weapon class & prioritizes Brush for dropped Rainmaker pickup
    StageNavigator nav;
    nav.init_for_stage(0, BattleRule::TurfWar);
    TeamDirector dir;
    std::array<PlayerObservation, 8> obs{};
    const int ids[4] = {1111, 4010, 2010, 2031}; // Blaster, Splat Charger, Splat Roller, Inkbrush Nouveau
    for (int s = 0; s < 4; ++s) {
        obs[static_cast<size_t>(s)].valid = true;
        obs[static_cast<size_t>(s)].slot = s;
        obs[static_cast<size_t>(s)].team = 0;
        obs[static_cast<size_t>(s)].alive = true;
        obs[static_cast<size_t>(s)].weapon_id = ids[s];
        obs[static_cast<size_t>(s)].pos = {static_cast<float>(s) * 2.0f, 0.0f, 0.0f};
        obs[static_cast<size_t>(s)].ink_norm = 0.90f;
    }
    dir.update(0, BattleRule::TurfWar, Difficulty::Hard, 0.25f, obs, nav, 120u);
    REQUIRE(dir.directive_for(0).role != TeamRole::TurfPainter);
    REQUIRE(dir.directive_for(1).role == TeamRole::ObjectiveAnchor);
    REQUIRE(dir.directive_for(2).role == TeamRole::TurfPainter);

    StageNavigator rm_nav;
    rm_nav.init_for_stage(0, BattleRule::Rainmaker);
    RankedObjectiveState rm{};
    rm.valid = true;
    rm.has_primary_pos = true;
    rm.primary_pos = {0.0f, 0.0f, 0.0f};
    rm.owner_team = -1;
    rm.carrier_slot = -1;
    rm.gachihoko_state = 1; // Shield down -> race to pick up Rainmaker
    obs[0].pos = {2.0f, 0.0f, 0.0f}; // Blaster is slightly closer than Brush
    obs[3].pos = {5.0f, 0.0f, 0.0f}; // Inkbrush Nouveau gets fast-runner pickup bonus (-8.0*ws)
    dir.update(0, BattleRule::Rainmaker, Difficulty::Hard, 0.30f, obs, rm_nav, 180u, &rm);
    REQUIRE(dir.directive_for(3).pickup_rainmaker);

    // 3. Roller rolls continuously on safe PaintTurf, flick-cycles in contested zone, and jump-flicks in EngageEnemy
    BotBrain roller_bot;
    roller_bot.init(2, 0, 2010, Difficulty::Hard);
    BotSenseSnapshot safe_paint{};
    safe_paint.underfoot = InkSample::Neutral;
    safe_paint.ahead_short = InkSample::Neutral;
    safe_paint.has_unpainted_target = true;
    safe_paint.unpainted_target_dist = 4.0f;
    safe_paint.unpainted_ink_target = {0.0f, 0.0f, -4.0f};
    TeamDirective roller_paint_dir{};
    roller_paint_dir.role = TeamRole::TurfPainter;
    roller_paint_dir.objective_pos = {0.0f, 0.0f, -15.0f};
    const std::vector<float> zero_pen(24, 0.0f);
    std::array<PlayerObservation, 8> solo_obs{};
    solo_obs[2] = obs[2];
    solo_obs[2].pos = {0.0f, 0.0f, 0.0f};
    int roll_shoot_ticks = 0;
    for (uint32_t f = 1; f <= 30u; ++f) {
        const auto out = roller_bot.tick(solo_obs, safe_paint, roller_paint_dir, nav, zero_pen, 1.0f / 60.0f, f);
        if (out.shoot) ++roll_shoot_ticks;
    }
    REQUIRE(roll_shoot_ticks == 30);

    BotBrain zone_roller;
    zone_roller.init(2, 0, 2010, Difficulty::Hard);
    TeamDirective zone_dir = roller_paint_dir;
    zone_dir.paint_zone_interior = true;
    int zone_shoot_ticks = 0;
    for (uint32_t f = 1; f <= 40u; ++f) {
        const auto out = zone_roller.tick(solo_obs, safe_paint, zone_dir, rm_nav, zero_pen, 1.0f / 60.0f, f);
        if (out.shoot) ++zone_shoot_ticks;
    }
    REQUIRE(zone_shoot_ticks > 0 && zone_shoot_ticks < 40);

    BotBrain duel_roller;
    duel_roller.init(2, 0, 2010, Difficulty::Hard);
    std::array<PlayerObservation, 8> duel_obs = solo_obs;
    duel_obs[4].valid = true;
    duel_obs[4].slot = 4;
    duel_obs[4].team = 1;
    duel_obs[4].alive = true;
    duel_obs[4].pos = {0.0f, 0.0f, -6.5f};
    BotSenseSnapshot enemy_close{};
    enemy_close.underfoot = InkSample::Neutral;
    enemy_close.ahead_short = InkSample::Neutral;
    enemy_close.visible_enemy_slot = 4;
    enemy_close.primary_threat_slot = 4;
    enemy_close.threat_dist = 6.5f;
    enemy_close.has_direct_los = true;
    int roller_jumps = 0;
    for (uint32_t f = 1; f <= 20u; ++f) {
        const auto out = duel_roller.tick(duel_obs, enemy_close, roller_paint_dir, nav, zero_pen, 1.0f / 60.0f, f);
        if (out.jump) ++roller_jumps;
    }
    REQUIRE(roller_jumps >= 1);

    // 4. Inkbrush Nouveau brush-sprints (holds ZR continuously) over enemy ink while flanking
    BotBrain brush_bot;
    brush_bot.init(3, 0, 2031, Difficulty::Hard);
    std::array<PlayerObservation, 8> brush_obs{};
    brush_obs[3].valid = true;
    brush_obs[3].slot = 3;
    brush_obs[3].team = 0;
    brush_obs[3].alive = true;
    brush_obs[3].weapon_id = 2031;
    brush_obs[3].pos = {0.0f, 0.0f, 0.0f};
    brush_obs[3].ink_norm = 0.85f;
    BotSenseSnapshot enemy_ink_sense{};
    enemy_ink_sense.underfoot = InkSample::Enemy;
    enemy_ink_sense.ahead_short = InkSample::Enemy;
    TeamDirective flank_dir{};
    flank_dir.role = TeamRole::Flanker;
    flank_dir.objective_pos = {0.0f, 0.0f, -30.0f};
    int sprint_ticks = 0;
    for (uint32_t f = 1; f <= 20u; ++f) {
        const auto out = brush_bot.tick(brush_obs, enemy_ink_sense, flank_dir, rm_nav, zero_pen, 1.0f / 60.0f, f);
        if (out.shoot && !out.squid) ++sprint_ticks;
    }
    REQUIRE(sprint_ticks == 20);

    // 5. Blaster avoids PaintTurf when not TurfPainter and backpedals inside blast_min
    BotBrain blaster_bot;
    blaster_bot.init(0, 0, 1111, Difficulty::Hard);
    std::array<PlayerObservation, 8> blaster_obs = duel_obs;
    blaster_obs[0] = obs[0];
    blaster_obs[0].pos = {0.0f, 0.0f, 0.0f};
    blaster_obs[4].pos = {0.0f, 0.0f, -5.0f};
    TeamDirective blaster_dir{};
    blaster_dir.role = TeamRole::MidSkirmisher;
    blaster_dir.objective_pos = {0.0f, 0.0f, -30.0f};
    blaster_bot.tick(blaster_obs, safe_paint, blaster_dir, nav, zero_pen, 1.0f / 60.0f, 10u);
    REQUIRE(blaster_bot.state() != BotState::PaintTurf);

    BotSenseSnapshot too_close = enemy_close;
    too_close.threat_dist = 5.0f; // < 0.68 * 14.0f (Custom Blaster blast_min = 9.52)
    const auto b_out = blaster_bot.tick(blaster_obs, too_close, blaster_dir, nav, zero_pen, 1.0f / 60.0f, 11u);
    REQUIRE(blaster_bot.state() == BotState::EngageEnemy);
    REQUIRE(b_out.move_dir.z > 0.1f); // Backpedaling away from -Z enemy toward +Z

    // 6. Charger retreats earlier (0.82 * retreat_thresh) than a Shooter across seeds under identical damage
    float charger_retreat_sum = 0.0f;
    float shooter_retreat_sum = 0.0f;
    TeamDirective anchor_dir{};
    anchor_dir.role = TeamRole::ObjectiveAnchor;
    anchor_dir.objective_pos = {0.0f, 0.0f, -20.0f};
    for (uint32_t sd = 1u; sd <= 8u; ++sd) {
        auto find_retreat_dmg = [&](int weapon_id) -> float {
            for (float dmg = 30.0f; dmg <= 60.0f; dmg += 1.0f) {
                BotBrain b;
                b.init(1, 0, weapon_id, Difficulty::Hard, sd);
                std::array<PlayerObservation, 8> o{};
                o[1].valid = true;
                o[1].slot = 1;
                o[1].team = 0;
                o[1].alive = true;
                o[1].weapon_id = weapon_id;
                o[1].ink_norm = 0.90f;
                o[1].damage = dmg;
                b.tick(o, safe_paint, anchor_dir, nav, zero_pen, 1.0f / 60.0f, 20u);
                if (b.state() == BotState::RetreatHeal) return dmg;
            }
            return 99.0f;
        };
        charger_retreat_sum += find_retreat_dmg(4010);
        shooter_retreat_sum += find_retreat_dmg(1040);
    }
    REQUIRE(charger_retreat_sum < shooter_retreat_sum * 0.90f);
}

void test_team_archetypes_and_splatoon1_kits() {
    // 1. Every full team has a dedicated Mid Slayer (MidSkirmisher) AND an early Base Inker -> Mid Defender (TurfPainter)
    StageNavigator nav;
    nav.init_for_stage(0, BattleRule::TurfWar);
    TeamDirector dir;
    std::array<PlayerObservation, 8> obs{};
    const int team_wpns[4] = {1040, 1010, 4010, 2031}; // Splattershot, Jr., Splat Charger, Inkbrush Nouveau
    for (int s = 0; s < 4; ++s) {
        obs[static_cast<size_t>(s)].valid = true;
        obs[static_cast<size_t>(s)].slot = s;
        obs[static_cast<size_t>(s)].team = 0;
        obs[static_cast<size_t>(s)].alive = true;
        obs[static_cast<size_t>(s)].weapon_id = team_wpns[s];
        obs[static_cast<size_t>(s)].pos = {static_cast<float>(s) * 2.0f, 0.0f, 0.0f};
        obs[static_cast<size_t>(s)].ink_norm = 0.90f;
    }
    dir.update(0, BattleRule::TurfWar, Difficulty::Hard, 0.10f, obs, nav, 120u);
    int mid_count = 0;
    int paint_count = 0;
    for (int s = 0; s < 4; ++s) {
        if (dir.directive_for(s).role == TeamRole::MidSkirmisher) ++mid_count;
        if (dir.directive_for(s).role == TeamRole::TurfPainter) ++paint_count;
    }
    REQUIRE(mid_count >= 1);
    REQUIRE(paint_count >= 1);

    // 2. TurfPainter targets home turf early (progress=0.10) then rotates forward to mid later (progress=0.55)
    const DifficultyProfile hard_prof = profile_for(Difficulty::Hard);
    const std::vector<float> zero_pen(24, 0.0f);
    const int early_node = nav.pick_goal_node(TeamRole::TurfPainter, 0, -1, 0.10f, hard_prof, zero_pen, 7u, nullptr);
    const int mid_node = nav.pick_goal_node(TeamRole::TurfPainter, 0, -1, 0.55f, hard_prof, zero_pen, 7u, nullptr);
    REQUIRE(early_node >= 0 && early_node < static_cast<int>(nav.nodes().size()));
    REQUIRE(mid_node >= 0 && mid_node < static_cast<int>(nav.nodes().size()));
    float early_u = 0.0f, early_v = 0.0f, early_y = 0.0f;
    float mid_u = 0.0f, mid_v = 0.0f, mid_y = 0.0f;
    world_to_team_uv(nav.nodes()[static_cast<size_t>(early_node)].pos, nav, 0, early_u, early_v, early_y);
    world_to_team_uv(nav.nodes()[static_cast<size_t>(mid_node)].pos, nav, 0, mid_u, mid_v, mid_y);
    REQUIRE(early_u < -0.10f);
    REQUIRE(mid_u > early_u);

    // 3. MidSkirmisher aggressively pursues wounded enemy beyond baseline Shooter range
    BotBrain skirmisher;
    skirmisher.init(0, 0, 1040, Difficulty::Hard, 1u);
    std::array<PlayerObservation, 8> hunt_obs{};
    hunt_obs[0].valid = true;
    hunt_obs[0].slot = 0;
    hunt_obs[0].team = 0;
    hunt_obs[0].alive = true;
    hunt_obs[0].weapon_id = 1040;
    hunt_obs[0].ink_norm = 0.90f;
    hunt_obs[4].valid = true;
    hunt_obs[4].slot = 4;
    hunt_obs[4].team = 1;
    hunt_obs[4].alive = true;
    hunt_obs[4].damage = 45.0f; // Wounded!
    const float ext_dist = get_weapon_profile(1040).effective_range * 1.48f;
    hunt_obs[4].pos = {0.0f, 0.0f, -ext_dist};
    BotSenseSnapshot hunt_sense{};
    hunt_sense.underfoot = InkSample::Neutral;
    hunt_sense.ahead_short = InkSample::Neutral;
    hunt_sense.visible_enemy_slot = 4;
    hunt_sense.primary_threat_slot = 4;
    hunt_sense.threat_dist = ext_dist;
    hunt_sense.has_direct_los = true;
    TeamDirective mid_dir{};
    mid_dir.role = TeamRole::MidSkirmisher;
    mid_dir.focus_enemy_slot = 4;
    mid_dir.objective_pos = {0.0f, 0.0f, -20.0f};
    skirmisher.tick(hunt_obs, hunt_sense, mid_dir, nav, zero_pen, 1.0f / 60.0f, 150u);
    REQUIRE(skirmisher.state() == BotState::EngageEnemy);

    // 4. Bomb Rush throws free bombs even when tank ink is low (ink_norm = 0.10)
    BotBrain rush_bot;
    rush_bot.init(0, 0, 1040, Difficulty::Hard, 2u); // Splattershot = BurstBomb + BombRush
    std::array<PlayerObservation, 8> rush_obs = hunt_obs;
    rush_obs[0].ink_norm = 0.10f;
    rush_obs[0].special_active = true;
    rush_obs[4].pos = {0.0f, 0.0f, -10.0f};
    BotSenseSnapshot rush_sense = hunt_sense;
    rush_sense.threat_dist = 10.0f;
    const auto rush_out = rush_bot.tick(rush_obs, rush_sense, mid_dir, nav, zero_pen, 1.0f / 60.0f, 120u);
    REQUIRE(rush_out.sub);
    REQUIRE(!rush_out.shoot);

    // 5. Kraken active rushes straight at enemy and presses Jump to spin-slash close targets
    BotBrain kraken_bot;
    kraken_bot.init(1, 0, 2011, Difficulty::Hard, 3u); // Krak-On Splat Roller = Kraken
    std::array<PlayerObservation, 8> kraken_obs = rush_obs;
    kraken_obs[1] = kraken_obs[0];
    kraken_obs[1].slot = 1;
    kraken_obs[1].weapon_id = 2011;
    kraken_obs[1].ink_norm = 0.90f;
    kraken_obs[1].special_active = true;
    kraken_obs[4].pos = {0.0f, 0.0f, -4.5f};
    BotSenseSnapshot kraken_sense = rush_sense;
    kraken_sense.underfoot = InkSample::Enemy;
    kraken_sense.threat_dist = 4.5f;
    const auto kraken_out = kraken_bot.tick(kraken_obs, kraken_sense, mid_dir, nav, zero_pen, 1.0f / 60.0f, 30u);
    REQUIRE(!kraken_out.shoot);
    REQUIRE(!kraken_out.squid);
    REQUIRE(kraken_out.jump);
    REQUIRE(kraken_out.move_dir.z < -0.5f);

    // 6. Killer Wail triggers against tracked targets even WITHOUT direct LOS (pierces walls!)
    BotBrain wail_bot;
    wail_bot.init(2, 0, 1050, Difficulty::Hard, 4u); // .52 Gal = KillerWail
    std::array<PlayerObservation, 8> wail_obs = rush_obs;
    wail_obs[2] = wail_obs[0];
    wail_obs[2].slot = 2;
    wail_obs[2].weapon_id = 1050;
    wail_obs[2].ink_norm = 0.90f;
    wail_obs[2].special_active = false;
    wail_obs[2].special_ready = true;
    BotSenseSnapshot hidden_sense{};
    hidden_sense.underfoot = InkSample::Neutral;
    hidden_sense.last_known_enemy_slot = 4;
    hidden_sense.last_known_enemy_pos = {0.0f, 0.0f, -18.0f};
    hidden_sense.has_direct_los = false;
    int wail_triggers = 0;
    for (uint32_t f = 1u; f <= 100u; ++f) {
        const auto wo = wail_bot.tick(wail_obs, hidden_sense, mid_dir, nav, zero_pen, 1.0f / 60.0f, f);
        if (wo.special) {
            ++wail_triggers;
            wail_obs[2].special_ready = false;
            wail_obs[2].special_active = true;
            const auto fire_wo = wail_bot.tick(wail_obs, hidden_sense, mid_dir, nav, zero_pen, 1.0f / 60.0f, f + 1u);
            REQUIRE(fire_wo.shoot);
            break;
        }
    }
    REQUIRE(wail_triggers == 1);

    // 7. Burst Bomb triggers as enemy-ink retreat escape when hurt & trapped on enemy ink
    BotBrain escape_bot;
    escape_bot.init(3, 0, 1040, Difficulty::Hard, 5u);
    std::array<PlayerObservation, 8> esc_obs{};
    esc_obs[3].valid = true;
    esc_obs[3].slot = 3;
    esc_obs[3].team = 0;
    esc_obs[3].alive = true;
    esc_obs[3].weapon_id = 1040;
    esc_obs[3].ink_norm = 0.65f;
    esc_obs[3].damage = 65.0f; // RetreatHeal
    BotSenseSnapshot enemy_foot{};
    enemy_foot.underfoot = InkSample::Enemy;
    int esc_sub_fires = 0;
    for (uint32_t f = 1u; f <= 180u; ++f) {
        const auto esc_out = escape_bot.tick(esc_obs, enemy_foot, mid_dir, nav, zero_pen, 1.0f / 60.0f, f);
        esc_obs[3].pos = esc_obs[3].pos + esc_out.move_dir * 0.35f;
        REQUIRE(escape_bot.state() == BotState::RetreatHeal);
        if (esc_out.sub) {
            REQUIRE(esc_out.aim_pitch < -0.40f);
            ++esc_sub_fires;
            break;
        }
    }
    REQUIRE(esc_sub_fires == 1);
}

void test_kcl_navgrid_roles_wingman_and_combat() {
    // 1. Synthetic KCL wall-maze NavGrid A* + string-pulling test
    StageCollisionMesh wall_kcl;
    wall_kcl.add_floor_quad({-60.0f, 0.0f, -60.0f}, {60.0f, 0.0f, 60.0f}, 0.0f, 0x0048u);
    wall_kcl.add_box({-60.0f, 0.0f, -5.0f}, {36.0f, 20.0f, 5.0f}, 0x0008u);
    wall_kcl.finalize_index();

    StageNavigator wall_nav;
    wall_nav.init_for_stage(1, BattleRule::TurfWar);
    wall_nav.attach_collision_mesh(&wall_kcl);
    REQUIRE(wall_nav.has_kcl_navgrid());
    REQUIRE(wall_nav.kcl_nav_walkable_count() >= 500);

    const std::vector<Vec3> path = wall_nav.find_kcl_path({0.0f, 0.0f, 30.0f}, {0.0f, 0.0f, -30.0f});
    REQUIRE(path.size() >= 2u);
    bool routed_around_right_door = false;
    for (const Vec3& wp : path) {
        if (wp.x > 36.0f) {
            routed_around_right_door = true;
        }
    }
    REQUIRE(routed_around_right_door);
    for (size_t i = 0; i + 1u < path.size(); ++i) {
        REQUIRE(wall_nav.is_kcl_segment_clear(path[i], path[i + 1u]));
    }

    // 2. Real stage KCL NavGrid check on Walleye Warehouse if assets are present
    static constexpr const char* kWhCandidates[] = {
        "../../Game/content/Model/Fld_Warehouse00.szs",
        "../Game/content/Model/Fld_Warehouse00.szs",
        "Game/content/Model/Fld_Warehouse00.szs",
    };
    for (const char* c : kWhCandidates) {
        if (std::filesystem::exists(c)) {
            StageCollisionMesh real_kcl;
            REQUIRE(real_kcl.load_from_szs(c));
            StageNavigator wh_nav;
            wh_nav.init_for_stage(1, BattleRule::TurfWar);
            wh_nav.calibrate_from_spawns({-8.5f, 143.9f, -863.0f}, {8.5f, 143.9f, 863.0f});
            wh_nav.attach_collision_mesh(&real_kcl);
            REQUIRE(wh_nav.has_kcl_navgrid());
            REQUIRE(wh_nav.kcl_nav_walkable_count() >= 100);
            const auto real_path = wh_nav.find_kcl_path({0.0f, 140.0f, -700.0f}, {0.0f, 140.0f, 700.0f});
            REQUIRE(real_path.size() >= 2u);
            break;
        }
    }

    // 3. Role enforcement + Wingman + D-pad Rally in TeamDirector
    StageNavigator nav;
    nav.init_for_stage(0, BattleRule::TurfWar);
    nav.calibrate_from_spawns({-80.0f, 0.0f, 0.0f}, {80.0f, 0.0f, 0.0f});

    std::array<PlayerObservation, 8> obs{};
    const int wids[4] = {1040, 1050, 2010, 4010}; // Human, .52 Gal, Splat Roller, Splat Charger
    for (int s = 0; s < 4; ++s) {
        obs[static_cast<size_t>(s)].valid = true;
        obs[static_cast<size_t>(s)].slot = s;
        obs[static_cast<size_t>(s)].team = 0;
        obs[static_cast<size_t>(s)].alive = true;
        obs[static_cast<size_t>(s)].weapon_id = wids[s];
        obs[static_cast<size_t>(s)].ink_norm = 0.90f;
        obs[static_cast<size_t>(s)].pos = (s == 0) ? Vec3{0.0f, 0.0f, 0.0f} : Vec3{-25.0f, 0.0f, 0.0f};
        obs[static_cast<size_t>(s)].forward = {1.0f, 0.0f, 0.0f};
    }

    TeamDirector dir;
    dir.update(0, BattleRule::TurfWar, Difficulty::Hard, 0.20f, obs, nav, 120u, nullptr, nullptr, nullptr, 0.0f,
               true, false);
    bool has_mid = false;
    bool has_turf = false;
    int wingman_cnt = 0;
    for (int s = 1; s <= 3; ++s) {
        const auto& d = dir.directive_for(s);
        if (d.role == TeamRole::MidSkirmisher) has_mid = true;
        if (d.role == TeamRole::TurfPainter) has_turf = true;
        if (d.follow_ally_slot == 0 && !d.rally_to_ally) ++wingman_cnt;
    }
    REQUIRE(has_mid);
    REQUIRE(has_turf);
    REQUIRE(wingman_cnt == 1);

    // D-pad Up rally assigns 2 teammates to follow Slot 0
    dir.update(0, BattleRule::TurfWar, Difficulty::Hard, 0.20f, obs, nav, 140u, nullptr, nullptr, nullptr, 0.0f,
               true, true);
    int rally_cnt = 0;
    for (int s = 1; s <= 3; ++s) {
        const auto& d = dir.directive_for(s);
        if (d.follow_ally_slot == 0 && d.rally_to_ally) ++rally_cnt;
    }
    REQUIRE(rally_cnt == 2);

    // MidSkirmisher is NOT hijacked into PaintTurf even on Hard with unpainted ground nearby; TurfPainter IS
    BotBrain mid_bot;
    mid_bot.init(1, 0, 1050, Difficulty::Hard, 101u);
    BotBrain turf_bot;
    turf_bot.init(2, 0, 2010, Difficulty::Hard, 202u);

    BotSenseSnapshot turf_sense{};
    turf_sense.underfoot = InkSample::Neutral;
    turf_sense.has_unpainted_target = true;
    turf_sense.unpainted_target_dist = 5.0f;
    turf_sense.unpainted_ink_target = {-20.0f, 0.0f, 0.0f};

    TeamDirective mid_dir{};
    mid_dir.role = TeamRole::MidSkirmisher;
    mid_dir.objective_pos = {0.0f, 0.0f, 0.0f};
    mid_bot.tick(obs, turf_sense, mid_dir, nav, {}, 1.0f / 60.0f, 200u, nullptr, 0.0f, 0.15f);
    REQUIRE(mid_bot.state() != BotState::PaintTurf);

    TeamDirective paint_dir{};
    paint_dir.role = TeamRole::TurfPainter;
    paint_dir.objective_pos = {-40.0f, 0.0f, 0.0f};
    turf_bot.tick(obs, turf_sense, paint_dir, nav, {}, 1.0f / 60.0f, 200u, nullptr, 0.0f, 0.15f);
    REQUIRE(turf_bot.state() == BotState::PaintTurf);

    // 4. Aggression floor keeps bots engaging even if learned_aggression drifted low
    obs[4].valid = true;
    obs[4].slot = 4;
    obs[4].team = 1;
    obs[4].alive = true;
    obs[4].weapon_id = 1040;
    obs[4].pos = {-12.0f, 0.0f, 0.0f};
    LearnedPlaystyleModel low_agg{};
    low_agg.magic = 0x53504C4Du;
    low_agg.version = 1u;
    low_agg.total_samples = 500u;
    low_agg.learned_aggression = 0.60f;
    low_agg.learned_retreat_damage_thresh = 55.0f;
    low_agg.learned_swim_rate = 0.50f;
    low_agg.learned_paint_on_friendly_rate = 0.25f;

    BotSenseSnapshot enemy_sense{};
    enemy_sense.visible_enemy_slot = 4;
    enemy_sense.threat_dist = get_weapon_profile(1050).effective_range * 1.12f;
    enemy_sense.has_direct_los = true;
    mid_bot.tick(obs, enemy_sense, mid_dir, nav, {}, 1.0f / 60.0f, 220u, &low_agg, 1.0f, 0.40f);
    REQUIRE(mid_bot.state() == BotState::EngageEnemy);
}

void test_native_splatoon_ui_assets_if_present() {
    std::error_code ec;
    static constexpr const char* kPackCandidates[] = {
        "../Game/content/Pack/Layout.pack",
        "../../Game/content/Pack/Layout.pack",
        "Game/content/Pack/Layout.pack",
    };
    std::string pack_path;
    for (const char* cand : kPackCandidates) {
        if (std::filesystem::exists(cand, ec)) {
            pack_path = cand;
            break;
        }
    }
    if (pack_path.empty()) return;

    auto mock_detile =
        +[](uint32_t w_elem, uint32_t h_elem, uint32_t /*pitch_elem*/, uint32_t bpe, uint32_t /*tile_mode*/,
            uint32_t /*swizzle*/, const uint8_t* tiled, size_t tiled_size, uint8_t* out) -> bool {
        if (!tiled || !out || w_elem == 0u || h_elem == 0u) return false;
        const size_t bytes_needed = static_cast<size_t>(w_elem) * h_elem * (bpe / 8u);
        const size_t n = std::min(tiled_size, bytes_needed);
        std::memcpy(out, tiled, n);
        return true;
    };

    NativeUiAssets ui_assets{};
    REQUIRE(StagePreviewCache::extract_ui_assets_from_pack(pack_path, mock_detile, ui_assets));
    REQUIRE(ui_assets.bg_wave.width == 1024u && ui_assets.bg_wave.height == 512u);
    REQUIRE(ui_assets.bg_wave.rgba.size() == 1024u * 512u * 4u);
    REQUIRE(ui_assets.header_tape.width == 121u && ui_assets.header_tape.height == 126u);
    REQUIRE(ui_assets.header_tape.rgba.size() == 121u * 126u * 4u);
    REQUIRE(ui_assets.cursor_squid.width == 64u && ui_assets.cursor_squid.height == 64u);
    REQUIRE(ui_assets.cursor_squid.rgba.size() == 64u * 64u * 4u);
    REQUIRE(ui_assets.row_plate.width == 512u && ui_assets.row_plate.height == 104u);
    REQUIRE(ui_assets.row_plate.rgba.size() == 512u * 104u * 4u);
    for (size_t i = 0; i < 4u; ++i) {
        REQUIRE(ui_assets.rule_pics[i].width == 534u && ui_assets.rule_pics[i].height == 300u);
        REQUIRE(ui_assets.rule_pics[i].rgba.size() == 534u * 300u * 4u);
    }
}

void test_builtin_bundled_model_and_restore() {
    LearnedPlaystyleModel builtin{};
    REQUIRE(load_builtin_learned_model(builtin));
    REQUIRE(builtin.magic == 0x53504C4Du);
    REQUIRE(builtin.version == 1u);
    REQUIRE(builtin.total_samples >= 200u);
    REQUIRE(builtin.stages_covered_mask != 0u);

    std::error_code ec;
    const auto tmp_dir = std::filesystem::temp_directory_path(ec) / "splatpc_builtin_model_test";
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    auto& imit = ImitationManager::instance();
    imit.set_data_dir(tmp_dir.string());
    REQUIRE(imit.using_builtin_model());
    REQUIRE(imit.snapshot_model().total_samples == builtin.total_samples);
    REQUIRE(imit.local_recorded_matches() == 0u);

    // Restoring bundled AI works cleanly even after a custom model was present
    LearnedPlaystyleModel custom = builtin;
    custom.learned_aggression = 0.77f;
    REQUIRE(imit.apply_selfplay_model(custom));
    REQUIRE(!imit.using_builtin_model());
    REQUIRE(imit.restore_builtin_model());
    REQUIRE(imit.using_builtin_model());
    REQUIRE(std::abs(imit.snapshot_model().learned_aggression - builtin.learned_aggression) < 1e-5f);

    imit.reset_all_data();
    std::filesystem::remove_all(tmp_dir, ec);
}

} // namespace

int main() {
    test_weapons_and_roster();
    test_all_16_stage_graphs_and_astar();
    test_perception_stealth_and_reaction_latency();
    test_director_anti_clumping_and_assist();
    test_difficulty_differentiation_and_unstuck();
    test_prepare_offline_game_info_layout();
    test_ranked_objectives_and_floor_ink();
    test_custom_formats_and_weapon_pools();
    test_obstacle_avoidance_and_committed_swim();
    test_kcl_los_cover_water_and_grates();
    test_weapon_classes_ink_gating_and_ranked_playbooks();
    test_real_stage_kcl_smoke_if_present();
    test_timer_presets_config_overrides_and_summary();
    test_no_dry_flop_paint_then_swim_refill_and_objectives();
    test_no_overpaint_and_friendly_swim_relocate();
    test_team_dispersion_and_full_map_exploration();
    test_human_demo_recording_and_imitation_training();
    test_shareable_demo_packs_merge_dedup_and_json_report();
    test_selfplay_evolution_and_persistence();
    test_merge_learned_models();
    test_selfplay_env_rule_mapping();
    test_continuous_overpaint_gate_and_selfplay_wasted_ink_penalty();
    test_splatoon1_weapon_role_playbooks();
    test_team_archetypes_and_splatoon1_kits();
    test_kcl_navgrid_roles_wingman_and_combat();
    test_builtin_bundled_model_and_restore();
    test_native_splatoon_ui_assets_if_present();
    std::printf("All AI behavior unit tests passed!\n");
    return 0;
}
