#include "ai_bot.h"
#include "ai_director.h"
#include "ai_imitation.h"
#include "ai_map_nav.h"
#include "ai_perception.h"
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

void test_native_splatoon_ui_assets_if_present() {
    std::error_code ec;
    static constexpr const char* kPackCandidates[] = {
        "../Game/content/Pack/Layout.pack",
        "../../Game/content/Pack/Layout.pack",
        "Game/content/Pack/Layout.pack",
        "c:/Users/sbenj/Desktop/Splatt/Game/content/Pack/Layout.pack",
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
    test_native_splatoon_ui_assets_if_present();
    std::printf("All AI behavior unit tests passed!\n");
    return 0;
}
