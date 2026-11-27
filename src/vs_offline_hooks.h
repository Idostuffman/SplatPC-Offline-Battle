#pragma once

#include "gambit_addrs.h"
#include "splat_mod_api.h"

#include <cstdint>

namespace offline_battle::vs_offline {

/**
 * Populates Cmn::GameInfo and all 8 Cmn::PlayerInfo slots for a 4v4 Offline Battle
 * (Human Slot 0 + 3 Alpha bots + 4 Bravo bots), forces enl online flag = 0, and
 * invokes native kPlayerInfoApplyWeapon for each bot kit.
 * Returns validated stage ID (0..15) or -1 on invalid memory.
 */
int prepare_offline_game_info(CPUState* cpu, uint8_t* mem, int requested_stage_id, BattleRule rule,
                              uint32_t roster_seed, TeamFormat team_format = TeamFormat::Standard4v4,
                              WeaponPool weapon_pool = WeaponPool::All);

/** Records human VPAD hold flags for menu navigation and telemetry debugging. */
void on_human_vpad_frame(const uint8_t* mem);

/** Returns most recent VPAD held button bitmask (big-endian VPADStatus.hold). */
uint32_t latest_vpad_hold();

/** Installs VSGame offline hooks (PlayerMgr, Player::calc, SeqMgrVSGame exit). */
void install(const SplatModHost* host);

/** Uninstalls VSGame offline hooks cleanly. */
void uninstall(const SplatModHost* host);

} // namespace offline_battle::vs_offline
