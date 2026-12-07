#pragma once

#include <array>
#include <cstdint>

namespace offline_battle {

// All addresses below target Splatoon v288 (USA / EUR / JPN static-recompiled Gambit).
namespace addr {

// ---- Global Singletons (big-endian pointer slots in .data) ----
constexpr uint32_t kGameInfoPtr = 0x101DD330u;       // Cmn::GameInfo*
constexpr uint32_t kMushDataHolderPtr = 0x101DD31Cu; // Cmn::MushDataHolder*
constexpr uint32_t kControllerMgrPtr = 0x101DDF64u;  // Cmn::ControllerMgr*
constexpr uint32_t kEnlMgrPtr = 0x101E22ACu;         // enl network singleton (+0x44: 1=offline/local, 0=online)
constexpr uint32_t kMainMgrPtr = 0x101E2814u;        // Game::MainMgr* (+0x2C8 local player count)
constexpr uint32_t kPaintMgrPtr = 0x101E2948u;       // Game::PaintMgr*

// ---- Cmn::GameInfo / Cmn::PlayerInfo offsets ----
constexpr uint32_t kGameInfoPlayerInfoAryOff = 0x10u; // Cmn::PlayerInfoAry* -> PlayerInfo*[8] (NOT inline!)
constexpr uint32_t kGameInfoSlotsOffset = kGameInfoPlayerInfoAryOff;
constexpr uint32_t kGameInfoStageNameOff = 0x1Cu;   // sead::BufferedSafeString mStageName (+0x00 buf, +0x08 cap)
constexpr uint32_t kGameInfoSubModeOffset = 0x234u; // 0 = VS battle, 1 = WalkThrough/Recon
constexpr uint32_t kGameInfoModeOffset = 0x238u;    // 0 = Regular, 1 = Ranked, 2 = Squad, 3 = Private
constexpr uint32_t kGameInfoRuleOffset =
    0x23Cu; // 0=Pnt (Turf), 1=Vgl (Rainmaker), 2=Var (Splat Zones), 3=Vlf (Tower Control)
constexpr uint32_t kPlayerSlotCount = 8u;
constexpr uint32_t kPlayerInfoSize = 0xECu;

constexpr uint32_t kPlayerInfoIndex = 0x00u;        // u32 (0..7)
constexpr uint32_t kPlayerInfoValid = 0x04u;        // u8
constexpr uint32_t kPlayerInfoName = 0x06u;         // UTF-16BE wchar[17] (up to 16 chars + null)
constexpr uint32_t kPlayerInfoNameTerm = 0x26u;     // u16 null term
constexpr uint32_t kPlayerInfoTeam = 0x30u;         // u32 (0=Alpha, 1=Bravo)
constexpr uint32_t kPlayerInfoModelType = 0x34u;    // u32 (0=Girl, 1=Boy, 2=Octoling)
constexpr uint32_t kPlayerInfoSkinCol = 0x38u;      // u32 (0..6)
constexpr uint32_t kPlayerInfoEyeCol = 0x3Cu;       // u32 (0..7)
constexpr uint32_t kPlayerInfoWeaponBlock = 0x40u;  // 5x u32 (weapon set block)
constexpr uint32_t kPlayerInfoWeaponId = 0x44u;     // main weapon ID inside block
constexpr uint32_t kPlayerInfoSubId = 0x48u;        // sub weapon ID
constexpr uint32_t kPlayerInfoSpecialId = 0x4Cu;    // special weapon ID
constexpr uint32_t kPlayerInfoShoesBlock = 0x54u;   // GearData (0x1C bytes)
constexpr uint32_t kPlayerInfoClothesBlock = 0x70u; // GearData (0x1C bytes)
constexpr uint32_t kPlayerInfoHeadBlock = 0x8Cu;    // GearData (0x1C bytes)
constexpr uint32_t kPlayerInfoRankData = 0xD4u;
constexpr uint32_t kPlayerInfoRankU16 = 0xD8u; // u16 rank/level
constexpr uint32_t kPlayerInfoLevel = kPlayerInfoRankU16;

// ---- Cmn::MushDataHolder & Stage / Scene functions ----
constexpr uint32_t kMushHolderMapInfoOff = 0x10u;
constexpr uint32_t kMushMapInfoFindById = 0x020194D4u; // (MushMapInfo*, s32 id) -> MapInfoEntry* or 0
constexpr uint32_t kMushMapInfoById = 0x020197A0u;     // (MushMapInfo*, s32 id) -> entry + 0x14
constexpr uint32_t kMushMapInfoGetName = 0x020C88F8u;  // localized stage name helper
constexpr uint32_t kSetStageIconTex = 0x020F1F38u;     // stage preview icon helper
constexpr uint32_t kLytSetText = 0x020C7604u;
constexpr uint32_t kChangeScene = 0x028C2C98u;
constexpr uint32_t kSceneMgrChangeSceneStr = 0x028C6570u;
constexpr uint32_t kSceneMgrChangeSceneDirect = 0x028C6548u;
constexpr uint32_t kSceneStrVSGame = 0x10111578u;
constexpr uint32_t kSceneStrLobby = 0x10111718u;
constexpr uint32_t kSceneStrPlaza = 0x1011181Cu;
constexpr uint32_t kSafeStringVtable = 0x10111490u;
constexpr uint32_t kPlayerInfoSetWeapon = 0x021A9998u; // (u32 dst[5], s32 weapon_id) -> ptr
constexpr uint32_t kPlayerInfoApplyWeapon = 0x021A98E0u;
constexpr uint32_t kGearDataInit = 0x021A9D10u; // (GearData* dst, s32 gear_id)
constexpr uint32_t kPlayerInfoInitDefaults = 0x023FD68Cu;
constexpr uint32_t kIsOnlineFn1 = 0x026BA8C0u;
constexpr uint32_t kIsOnlineFn2 = 0x026BA904u;

// ---- Enl / Offline Flag ----
// Verified across EnlMgr ctor (023EC2B8: writes 1) and SeqMgrVSGame (02750330/027505B8/02750C0C):
// enl + 0x44 == 1 means offline/local mode; == 0 waits for online network sync!
constexpr uint32_t kEnlOfflineFlagOff = 0x44u;
constexpr uint32_t kEnlOnlineFlagOff = kEnlOfflineFlagOff;

// ---- Game::Player & Virtual AI Input ----
constexpr uint32_t kPlayerMgrCreate =
    0x02400788u; // Game::PlayerMgr::createInstance (indirectly dispatched factory; runs countValid 0x021A7778)
constexpr uint32_t kPlayerMgrLoad = 0x026BA02Cu;
constexpr uint32_t kPlayerMgrSetupControls = 0x026BA2F0u;
constexpr uint32_t kPlayerMgrBindCtrlLoop = 0x026BA1FCu;
constexpr uint32_t kPlayerEnter = 0x0262EF90u;
constexpr uint32_t kPlayerSetCtrlType = 0x02630DBCu;
constexpr uint32_t kPlayerInitSubobjs = 0x02630E04u;
constexpr uint32_t kPlayerGetController = 0x026349A0u;
constexpr uint32_t kPlayerCalcInput = 0x026362CCu;
constexpr uint32_t kPlayerCalc = 0x02641C1Cu;
constexpr uint32_t kPlayerCalcInk = 0x02642584u;
constexpr uint32_t kPlayerCalcDamage = 0x0264F910u;
constexpr uint32_t kPlayerDie = 0x0264F048u;
constexpr uint32_t kPlayerStartSuperJump = 0x02653A44u;
constexpr uint32_t kPlayerSuperJumpExec = 0x02653C80u;    // (jumping_player, Vec3* pos, u32 param, u32 target_slot, 0)
constexpr uint32_t kPlayerSuperJumpPrepare = 0x02653EB4u; // (target_player, Vec3* out_pos, u32* out_param)
constexpr uint32_t kPlayerBindNameHook = 0x0265A730u;     // fires on every spawned Player
constexpr uint32_t kPlayerBehindCamUpdate = 0x026606BCu;
constexpr uint32_t kPaintMgrCheckPaint = 0x024554CCu; // (Game::PaintMgr*, Vec3*)
constexpr uint32_t kControllerReadHold = 0x028AAED0u;

constexpr uint32_t kMainMgrMapObjMgrOff = 0x264u; // MainMgr* -> MapObjMgr*
constexpr uint32_t kMainMgrLocalPlayerNumOff = 0x2C8u;

// MapObjMgr & Ranked Objective Layouts (verified in Gambit_part0161/0247/0441)
constexpr uint32_t kMapObjGetPos =
    0x0256CDD0u; // (Vec3* out_pos, MapObj* obj) — handles bone-attached objs like VictoryLift
constexpr uint32_t kPlayerMgrLiftPosXOff =
    0x328u; // f32[3] cached VictoryLift world pos written by PlayerMgr (0x026BA518)
constexpr uint32_t kMapObjMgrListsAryOff = 0x30u;
constexpr uint32_t kMapObjMgrTypeIdxBaseOff = 0x104u;
constexpr uint32_t kVictoryLiftClassIdAddr = 0x101E355Cu;
constexpr uint32_t kVictoryLiftAltClassIdAddr = 0x101E3548u;
constexpr uint32_t kGachihokoClassIdAddr = 0x101E2D9Cu;
constexpr uint32_t kPaintAreaClassIdAddr = 0x101E31B8u;
constexpr uint32_t kPaintAreaAltClassIdAddr = 0x101E31A4u;
constexpr uint32_t kVictoryLiftOwnerOff = 0x264u; // u32: 0=Alpha, 1=Bravo, 2=Neutral/Contested
constexpr uint32_t kGachihokoStateOff =
    0x1C8u; // s8: 0=cBarrier (shield up), 1=cNoBarrier (popped), 2=cNoGachihoko (carried)
constexpr uint32_t kGachihokoCarrierSlotOff = 0x20Cu; // s32: -1 when not carried, 0..7 carrier player slot (0x0252BB40)
constexpr uint32_t kPaintAreaActiveStateOff = 0x1Cu;  // u32: 2 or 3 = active Splat Zone (Gambit_part0023.cpp:19054)
constexpr uint32_t kPaintAreaOwnerOff = 0x2Cu;        // u32: 0=Alpha, 1=Bravo, 2=Neutral (Gambit_part0023.cpp:19086)
constexpr uint32_t kMapObjPosXOff = 0x78u;
constexpr uint32_t kMapObjPosYOff = 0x7Cu;
constexpr uint32_t kMapObjPosZOff = 0x80u;
constexpr uint32_t kPaintAreaPosXOff = 0x154u;
constexpr uint32_t kPaintAreaPosYOff = 0x158u;
constexpr uint32_t kPaintAreaPosZOff = 0x15Cu;
constexpr uint32_t kPaintAreaHalfXOff = 0x160u;
constexpr uint32_t kPaintAreaHalfZOff = 0x168u;

// Game::Player field offsets
constexpr uint32_t kPlayerTeamOff = 0x2Cu;       // u32 (0 or 1)
constexpr uint32_t kPlayerNetCtrlOff = 0x50u;    // u32 (0 = full local simulation)
constexpr uint32_t kPlayerCtrlTypeOff = 0x58u;   // u32 (0 = primary HUD/cam, 1 = non-primary)
constexpr uint32_t kPlayerSlotIdxOff = 0x9Cu;    // u32 (0..7)
constexpr uint32_t kPlayerInfoPtrOff = 0xA4u;    // Cmn::PlayerInfo*
constexpr uint32_t kPlayerMgrBackPtrOff = 0xA8u; // PlayerMgr*
constexpr uint32_t kPlayerAimVecOff = 0x19Cu;    // f32[3]
constexpr uint32_t kPlayerPosXOff = 0x248u;      // f32
constexpr uint32_t kPlayerPosYOff = 0x24Cu;      // f32
constexpr uint32_t kPlayerPosZOff = 0x250u;      // f32
constexpr uint32_t kPlayerVelXOff = 0x124u;      // f32
constexpr uint32_t kPlayerVelYOff = 0x128u;      // f32
constexpr uint32_t kPlayerVelZOff = 0x12Cu;      // f32
constexpr uint32_t kPlayerDeadFlagOff = 0x4D4u;  // u32 != 0 when dead
constexpr uint32_t kPlayerRespawnFlagOff = 0x4D8u;
constexpr uint32_t kPlayerSuperJumpOff = 0x4E0u;
constexpr uint32_t kPlayerSpecialHoldCntOff = 0x4E8u; // u32 hold counter checked by PlayerCalcInput
constexpr uint32_t kPlayerMatchStartedOff = 0x4F4u;   // u8: set to 1 on GO! (Gambit_fn_026BA80C)
constexpr uint32_t kPlayerSpecialReadyOff = 0x4F5u;   // u8
constexpr uint32_t kPlayerSpecialActiveOff = 0x4F6u;  // u8
constexpr uint32_t kPlayerSpecialReqByteOff = 0x0E3u; // u8 edge checked by PlayerCalcInput -> mSpecialReq
constexpr uint32_t kPlayerAimPitchOff = 0x1B8u;       // f32 live aim pitch
constexpr uint32_t kPlayerInkOff =
    0x378u; // deprecated unused alias (real ink is at *(Player + kPlayerInkActionPtrOff) + kInkActionInkOff)
constexpr uint32_t kPlayerInkMaxOff =
    0x5F0u; // legacy alias (do NOT read as ink max; +0x5E8..0x5F0 is floor normal Vec3)
constexpr uint32_t kPlayerFloorNormalOff = 0x5F4u;    // f32[3] native floor contact normal
constexpr uint32_t kPlayerWallNormalRawOff = 0x624u;  // f32[3] native wall contact normal raw
constexpr uint32_t kPlayerSuperJumpStateOff = 0x6F4u; // u32 (0=normal, 2/3/4=superjump; NOT floor ink)
constexpr uint32_t kPlayerVirtInputPtrOff = 0x75Cu;   // Game::PlayerVirtualInput* (0x30 bytes)
constexpr uint32_t kPlayerInkActionPtrOff = 0x760u;   // PlayerInkAction* (+0x14 == 3 or 11 -> squid/submerged)
constexpr uint32_t kPlayerGroundInkOff = kPlayerSuperJumpStateOff; // deprecated alias
constexpr uint32_t kPlayerModelPtrOff = 0x768u;
constexpr uint32_t kPlayerWeaponPtrOff = 0x76Cu;
constexpr uint32_t kPlayerMotionPtrOff = 0x784u;
constexpr uint32_t kPlayerDamagePtrOff = 0x788u; // +0x2C = f32 accumulated damage
constexpr uint32_t kPlayerInputSelOff = 0x7B0u;  // u8: 0 = hardware controller + camera, 1 = virtual AI input (+0x75C)
constexpr uint32_t kPlayerCtrlStateOff = 0x7B4u; // u32: 2=intro, 5=active play, 3=outro
constexpr uint32_t kPlayerGroundedFlagOff = 0x814u;        // u8: non-zero when grounded (0x02645514)
constexpr uint32_t kPlayerWallTouchFlagOff = 0x815u;       // u8: non-zero when touching a wall
constexpr uint32_t kPlayerWallSteepFlagOff = 0x816u;       // u8: non-zero on steep wall contact
constexpr uint32_t kPlayerWallClimbableOff = 0x817u;       // u8: non-zero when touching inkable/climbable wall
constexpr uint32_t kPlayerWallContactNormalOff = 0x81Cu;   // f32[3] exact wall surface normal
constexpr uint32_t kPlayerFloorOwnInkSmoothOff = 0x88Cu;   // f32 (0..1) native own-team floor ink weight
constexpr uint32_t kPlayerFloorOwnInkRawOff = 0x890u;      // f32 (0..1) native own-team raw floor ink weight
constexpr uint32_t kPlayerFloorEnemyInkSmoothOff = 0x898u; // f32 (0..1) native enemy-team floor ink weight
constexpr uint32_t kPlayerFloorEnemyInkRawOff = 0x89Cu;    // f32 (0..1) native enemy-team raw floor ink weight
constexpr uint32_t kPlayerCameraPtrOff = 0x8D0u;           // PlayerBehindCamera*

// Game::PlayerVirtualInput (pointed to by Player + 0x75C, size 0x30 bytes)
// Verified from Gambit_fn_026362CC, 0263E3DC, & 026CD740:
//   +0x04..+0x0C -> Vec3 mTargetPos  (world-space destination for Player::calcMove)
//   +0x10        -> f32  mStopRadius (distance threshold to stop moving)
//   +0x14        -> f32  mMoveSpeed  (0.0..1.0 movement scale)
//   +0x18..+0x20 -> Vec3 mAimDir     (unit aim direction)
//   +0x24        -> f32  mAimPitch
//   +0x28        -> r24 (bit 0x04) -> player+0xC4  (Jump / X)
//   +0x29        -> r26 (bit 0x01) -> player+0xD8  (Main Shoot / ZR)
//   +0x2A        -> r25 (bit 0x02) -> player+0xDD  (Sub Weapon / R)
//   +0x2B        -> r27 (bit 0x10) -> player+0xFD  (Squid / ZL)
//   +0x2C        -> Special activation trigger (Gambit_fn_02631E50)
//   +0x2D        -> Wall swim assist flag
constexpr uint32_t kVirtTargetPosOff = 0x04u;  // f32[3] (X, Y, Z target position)
constexpr uint32_t kVirtStopRadiusOff = 0x10u; // f32
constexpr uint32_t kVirtMoveSpeedOff = 0x14u;  // f32 (0..1)
constexpr uint32_t kVirtMoveVecOff = kVirtTargetPosOff;
constexpr uint32_t kVirtAimVecOff = 0x18u;   // f32[3] (X, Y, Z aim direction)
constexpr uint32_t kVirtAimPitchOff = 0x24u; // f32
constexpr uint32_t kVirtBtnJumpOff = 0x28u;  // u8 (X / Jump)
constexpr uint32_t kVirtBtnShootOff = 0x29u; // u8 (ZR / Main Shoot)
constexpr uint32_t kVirtBtnSubOff = 0x2Au;   // u8 (R / Sub Weapon)
constexpr uint32_t kVirtBtnSquidOff = 0x2Bu; // u8 (ZL / Squid)
constexpr uint32_t kVirtSpecialOff = 0x2Cu;  // u8 (trigger special)
constexpr uint32_t kVirtWallSwimOff = 0x2Du; // u8 (wall swim / ink swim assist)

// Backwards-compatible aliases
constexpr uint32_t kVirtBtnAOff = kVirtBtnSquidOff;
constexpr uint32_t kVirtBtnBOff = kVirtBtnJumpOff;
constexpr uint32_t kVirtBtnCOff = kVirtBtnShootOff;
constexpr uint32_t kVirtBtnDOff = kVirtBtnSubOff;

// Live player physical action flags (readable for Slot 0 telemetry & verification)
constexpr uint32_t kPlayerActJumpOff = 0xC4u;  // u8 (X / Jump)
constexpr uint32_t kPlayerActShootOff = 0xD8u; // u8 (ZR / Main Shoot)
constexpr uint32_t kPlayerActSubOff = 0xDDu;   // u8 (R / Sub Weapon)
constexpr uint32_t kPlayerActSquidOff = 0xFDu; // u8 (ZL / Squid)

// PlayerDamage sub-struct (+0x788)
constexpr uint32_t kPlayerDamageValOff = 0x2Cu; // f32 damage accumulator

// PlayerInkAction sub-struct (+0x760)
constexpr uint32_t kInkActionStateOff = 0x14u; // u32: 3 or 11 = submerged squid
constexpr uint32_t kInkActionInkOff =
    0x1Cu; // f32 (0.0..1.0) live ink tank (Gambit_fn_0268935C & DiveInkGauge 0x026909E0)
constexpr uint32_t kInkActionDisplayInkOff = 0x20u; // f32 (0.0..1.0) display ink gauge

// ---- SeqMgrVSGame ----
constexpr uint32_t kSeqVSWaitCloneCalc = 0x0275025Cu;
constexpr uint32_t kSeqVSExchangeClock = 0x02750330u;
constexpr uint32_t kSeqVSStartDemoCalc = 0x02750C0Cu; // SeqMgrVSGame intro countdown calc
constexpr uint32_t kSeqVSInGameCalc = 0x02754578u;  // SeqMgrVSGame State 4 calc (InGame)
constexpr uint32_t kSeqVSLastMinCalc = 0x02754624u; // SeqMgrVSGame State 5 calc (Last1Min)
constexpr uint32_t kSeqVSWaitFinish = 0x027546DCu;
constexpr uint32_t kSeqVSResultCalc = 0x0275522Cu; // SeqMgrVSGame::stateCalcResult
constexpr uint32_t kSeqVSExitRouter = 0x02755CD0u;
constexpr uint32_t kSeqVSStateFramesOff = 0x250u;
constexpr uint32_t kSeqVSGameFrameOff = 0x280u;      // u32 elapsed frames in match
constexpr uint32_t kSeqVSIntroCountdownOff = 0x290u; // u32 offline intro countdown frames
constexpr uint32_t kSeqVSGameLimitFrameOff = 0x2A4u; // u32 match duration limit frames
constexpr uint32_t kSeqVSExitTargetOff = 0xB68u;     // switch 5 = "Lobby"

// ---- Lobby Scene & Native Layouts ----
constexpr uint32_t kLobbyCtor = 0x027F3F58u;
constexpr uint32_t kLobbyEnter = 0x027F5250u;
constexpr uint32_t kLobbyUpdateCursor = 0x027F61C4u;
constexpr uint32_t kLobbyChangeState = 0x027F83F0u; // (Lobby* + 0x238, s32 state_id)
constexpr uint32_t kLobbyStatePlazaOffline = 0x027F632Cu;
constexpr uint32_t kLobbyStateLogIn = 0x027F6480u;
constexpr uint32_t kLobbyStateEnterEvent = 0x027F652Cu;
constexpr uint32_t kLobbyStateMainMenu = 0x027F6668u;
constexpr uint32_t kLobbyStateMainMenuDecide = 0x027F6704u;
constexpr uint32_t kLobbyStateMatchConfirm = 0x027F6850u;
constexpr uint32_t kLobbyStateWalkSelect = 0x027F6C58u;
constexpr uint32_t kLobbyStateWalkStartMatch = 0x027F6C98u;
constexpr uint32_t kLobbyStateNextScene = 0x027F7458u;
constexpr uint32_t kLobbyStateDispatch = 0x027F81E8u;

// Lobby registered state IDs from Gambit_fn_027F3F58
enum class LobbyStateId : int32_t {
    Sleep = 0,
    PlazaOffline = 1,
    LogIn = 2,
    EnterEvent = 3,
    MainMenu = 4,
    MainMenuDecide = 5,
    MatchConfirm = 6,
    MatchConfirmSub = 7,
    Guide = 8,
    LayoutMsg = 9,
    WalkSelect = 10,
    FriendListReady = 11,
    FriendList = 12,
    CheckPassword = 13,
    GotoMatch = 14,
    NextScene = 15,
};

// Lobby object member offsets (verified from 0x027F5250 & 0x027F6xxx)
constexpr uint32_t kLobbyStateMachineOff = 0x238u; // StateMgr* (+0x0C current state s8/s32)
constexpr uint32_t kLobbyOnlineStateOff = 0x240u;
constexpr uint32_t kLobbyMenuInputModeOff = 0x244u;
constexpr uint32_t kLobbySelectedModeOff = 0x274u;
constexpr uint32_t kLobbyMainTvPtrOff = 0x284u;    // Lby_MainTV_00 holder
constexpr uint32_t kLobbyMsgDialogPtrOff = 0x288u; // dialog helper
constexpr uint32_t kLobbyFadeCtrlPtrOff = 0x28Cu;
constexpr uint32_t kLobbyMatchRuleMgrOff = 0x290u;
constexpr uint32_t kLobbyLoginMgrPtrOff = 0x298u;
constexpr uint32_t kLobbyPartySelPtrOff = 0x29Cu; // Lby_PartySelect_00 holder
constexpr uint32_t kLobbyPartySelExtraOff = 0x2A0u;
constexpr uint32_t kLobbyWalkThroughPtrOff = 0x2A4u; // Lby_WalkThrough_00 holder
constexpr uint32_t kLobbyRuleExpPtrOff = 0x2A8u;     // Lby_RuleExp_00 holder
constexpr uint32_t kLobbyMatchPassPtrOff = 0x2ACu;   // Lby_MatchPassword_00 holder
constexpr uint32_t kLobbyCursorIdxOff = 0x2BCu;

// Lby_MainTV_00 & UI window helpers
constexpr uint32_t kLbyMainTvInit = 0x027F0F40u;
constexpr uint32_t kLbyMainTvFindModeIdx = 0x027F1D38u;
constexpr uint32_t kLbyMainTvCheckUnlock = 0x027F1DF8u;
constexpr uint32_t kLbyMainTvGetPane = 0x027F1E7Cu;
constexpr uint32_t kLbyMainTvSetCard = 0x027F2020u;
constexpr uint32_t kLbyMainTvUpdateStageInfo = 0x027F2470u; // LbyMainTv::updateStageInfo (sidebar stage & rule)
constexpr uint32_t kLbyMainTvUpdate = 0x027F2DF4u;
constexpr uint32_t kLbyMainTvResetDecide = 0x027EFB9Cu; // (main_tv) re-arms MainTV after cancel/back
constexpr uint32_t kUiMgrGlobalPtr = 0x101E5974u;       // UIMgr* (+0x250 passed to kUiMgrOnSceneChange)
constexpr uint32_t kUiMgrOnSceneChange = 0x028BB324u;
constexpr uint32_t kLbyPartySelEnter = 0x028009F8u;
constexpr uint32_t kLbyWalkThroughCtor = 0x02801EE0u;
constexpr uint32_t kLbyWalkThroughEnter = 0x02802610u;
constexpr uint32_t kLbyWalkThroughCalc = 0x02802654u;
constexpr uint32_t kLbyMatchPassCtor = 0x027FBE08u;
constexpr uint32_t kLbyMatchPassEnter = 0x027FDBC0u;

// UI holder -> nw::lyt::Layout* / RootPane* offsets (verified via 0x028B82D0_inl & 0x027F2E34)
constexpr uint32_t kUiWindowLayoutHolderOff = 0x108u; // Base UI window -> holder (+0x0C/etc.)
constexpr uint32_t kLytLayoutPtrOff = 0x30u;          // offset inside Lby part holder -> nw::lyt::Layout*
constexpr uint32_t kLytRootPaneOff = 0x1Cu;
constexpr uint32_t kLytPaneFlagsOff = 0x44u; // bit 0x01 = visible

// Plaza VSDoor (Main Deca Tower entry check)
constexpr uint32_t kPlzVsDoorCalc = 0x027826A4u;
constexpr uint32_t kPlzVsDoorCanEnter = 0x02782BE8u;
constexpr uint32_t kPlzVsDoorTrigger = 0x027832F8u;

// Sound effects & Sead Audio
constexpr uint32_t kAudioMgrPtr = 0x101E136Cu;
constexpr uint32_t kStartSound = 0x021ED564u;
constexpr uint32_t kVpadReadAddr = 0x02DD35C8u;

} // namespace addr

enum class Difficulty : int {
    Easy = 0,
    Normal = 1,
    Hard = 2,
};

enum class BattleRule : int {
    TurfWar = 0,      // Pnt
    SplatZones = 1,   // Var
    TowerControl = 2, // Vlf
    Rainmaker = 3,    // Vgl
};

// Native Cmn::Def::VersusRule value for GameInfo + 0x23C (verified in Gambit_part0023.cpp:18967-20160)
inline uint32_t native_game_info_rule(BattleRule rule) {
    switch (rule) {
    case BattleRule::TurfWar: return 0u;
    case BattleRule::Rainmaker: return 1u;
    case BattleRule::SplatZones: return 2u;
    case BattleRule::TowerControl: return 3u;
    }
    return 0u;
}

enum class TeamFormat : int {
    Standard4v4 = 0,
    Skirmish3v3 = 1,
    Duo2v2 = 2,
    Duel1v1 = 3,
    Challenge1v4 = 4,
};

enum class WeaponPool : int {
    All = 0,
    Shooters = 1,
    RollersBrushes = 2,
    Chargers = 3,
    SloshersBlasters = 4,
    Splatlings = 5,
    MirrorPlayer = 6,
};

inline const char* team_format_name(TeamFormat fmt) {
    switch (fmt) {
    case TeamFormat::Standard4v4: return "4v4 Standard";
    case TeamFormat::Skirmish3v3: return "3v3 Skirmish";
    case TeamFormat::Duo2v2: return "2v2 Duo";
    case TeamFormat::Duel1v1: return "1v1 Duel";
    case TeamFormat::Challenge1v4: return "1v4 Challenge";
    }
    return "4v4 Standard";
}

inline const char* team_format_short_name(TeamFormat fmt) {
    switch (fmt) {
    case TeamFormat::Standard4v4: return "4v4";
    case TeamFormat::Skirmish3v3: return "3v3";
    case TeamFormat::Duo2v2: return "2v2";
    case TeamFormat::Duel1v1: return "1v1";
    case TeamFormat::Challenge1v4: return "1v4";
    }
    return "4v4";
}

inline void team_format_counts(TeamFormat fmt, int* out_alpha_bots, int* out_bravo_bots) {
    int a = 3;
    int b = 4;
    switch (fmt) {
    case TeamFormat::Standard4v4:
        a = 3;
        b = 4;
        break;
    case TeamFormat::Skirmish3v3:
        a = 2;
        b = 3;
        break;
    case TeamFormat::Duo2v2:
        a = 1;
        b = 2;
        break;
    case TeamFormat::Duel1v1:
        a = 0;
        b = 1;
        break;
    case TeamFormat::Challenge1v4:
        a = 0;
        b = 4;
        break;
    }
    if (out_alpha_bots) *out_alpha_bots = a;
    if (out_bravo_bots) *out_bravo_bots = b;
}

inline bool slot_active_for_format(TeamFormat fmt, int slot) {
    if (slot == 0) return true; // Human player always occupies Alpha slot 0
    if (slot < 0 || slot >= 8) return false;
    int alpha_bots = 3;
    int bravo_bots = 4;
    team_format_counts(fmt, &alpha_bots, &bravo_bots);
    if (slot <= 3) return slot <= alpha_bots;
    return (slot - 4) < bravo_bots;
}

inline const char* weapon_pool_name(WeaponPool pool) {
    switch (pool) {
    case WeaponPool::All: return "All Weapons";
    case WeaponPool::Shooters: return "Shooters Only";
    case WeaponPool::RollersBrushes: return "Rollers & Brushes";
    case WeaponPool::Chargers: return "Chargers Only";
    case WeaponPool::SloshersBlasters: return "Sloshers & Blasters";
    case WeaponPool::Splatlings: return "Splatlings Only";
    case WeaponPool::MirrorPlayer: return "Mirror Player";
    }
    return "All Weapons";
}

struct StageInfo {
    int id;
    const char* internal_name;
    const char* display_name;
    const char* icon_key;
    float abnormal_y; // Out-of-bounds fall hazard height
    float half_len;   // Half length from Alpha spawn to Bravo spawn (approx world units)
    float half_width; // Half width across flank lanes
};

// All 16 official Splatoon 1 v288 multiplayer stages (Mush/MapInfo.byaml)
inline constexpr std::array<StageInfo, 16> kOfficialStages = {{
    {0, "Crank00", "Urchin Underpass", "00_Crank_S", -30.0f, 92.0f, 44.0f},
    {1, "Warehouse00", "Walleye Warehouse", "01_Warehouse_S", -20.0f, 88.0f, 40.0f},
    {2, "SeaPlant00", "Saltspray Rig", "02_SeaPlant_S", -18.0f, 96.0f, 52.0f},
    {3, "UpDown00", "Arowana Mall", "03_UpDown_S", -22.0f, 102.0f, 40.0f},
    {4, "SkatePark00", "Blackbelly Skatepark", "04_SkatePark_S", -20.0f, 78.0f, 52.0f},
    {5, "Athletic00", "Camp Triggerfish", "05_Athletic_S", -10.0f, 94.0f, 48.0f},
    {6, "Amida00", "Port Mackerel", "06_Amida_S", -16.0f, 108.0f, 38.0f},
    {7, "Maze00", "Kelp Dome", "07_Maze_S", -16.0f, 82.0f, 54.0f},
    {8, "Tuzura00", "Moray Towers", "08_Tuzura_S", -35.0f, 96.0f, 44.0f},
    {9, "Ruins00", "Bluefin Depot", "09_Ruins_S", -12.0f, 90.0f, 48.0f},
    {10, "Kaisou00", "Hammerhead Bridge", "10_Kaisou_S", -18.0f, 100.0f, 40.0f},
    {11, "Jyoheki00", "Flounder Heights", "11_Jyoheki_S", -25.0f, 86.0f, 50.0f},
    {12, "Pivot00", "Museum d'Alfonsino", "12_Pivot_S", -18.0f, 88.0f, 48.0f},
    {13, "Office00", "Ancho-V Games", "13_Office_S", -18.0f, 84.0f, 48.0f},
    {14, "Quarry00", "Piranha Pit", "14_Quarry_S", -16.0f, 92.0f, 52.0f},
    {15, "Hiagari00", "Mahi-Mahi Resort", "15_Hiagari_S", -8.0f, 86.0f, 48.0f},
}};

inline const char* difficulty_name(Difficulty d) {
    switch (d) {
    case Difficulty::Easy: return "Easy";
    case Difficulty::Normal: return "Normal";
    case Difficulty::Hard: return "Hard";
    }
    return "Normal";
}

inline const char* rule_name(BattleRule r) {
    switch (r) {
    case BattleRule::TurfWar: return "Turf War";
    case BattleRule::SplatZones: return "Splat Zones";
    case BattleRule::TowerControl: return "Tower Control";
    case BattleRule::Rainmaker: return "Rainmaker";
    }
    return "Turf War";
}

enum class MatchTimerPreset : int {
    Default = 0,
    Blitz1m30 = 1,
    Short2m = 2,
    Standard3m = 3,
    Extended5m = 4,
};

inline const char* match_timer_name(MatchTimerPreset preset) {
    switch (preset) {
    case MatchTimerPreset::Default: return "Default (3m/5m)";
    case MatchTimerPreset::Blitz1m30: return "1:30 Blitz";
    case MatchTimerPreset::Short2m: return "2:00 Short";
    case MatchTimerPreset::Standard3m: return "3:00 Standard";
    case MatchTimerPreset::Extended5m: return "5:00 Extended";
    }
    return "Default (3m/5m)";
}

inline const char* match_timer_short_name(MatchTimerPreset preset) {
    switch (preset) {
    case MatchTimerPreset::Default: return "Default";
    case MatchTimerPreset::Blitz1m30: return "1:30";
    case MatchTimerPreset::Short2m: return "2:00";
    case MatchTimerPreset::Standard3m: return "3:00";
    case MatchTimerPreset::Extended5m: return "5:00";
    }
    return "Default";
}

inline uint32_t match_timer_frames(MatchTimerPreset preset) {
    switch (preset) {
    case MatchTimerPreset::Default: return 0u;
    case MatchTimerPreset::Blitz1m30: return 5400u;
    case MatchTimerPreset::Short2m: return 7200u;
    case MatchTimerPreset::Standard3m: return 10800u;
    case MatchTimerPreset::Extended5m: return 18000u;
    }
    return 0u;
}

} // namespace offline_battle
