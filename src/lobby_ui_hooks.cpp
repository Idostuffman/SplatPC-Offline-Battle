#include "lobby_ui_hooks.h"

#include "ai_selfplay.h"
#include "ai_weapons.h"
#include "gambit_addrs.h"
#include "guest_mem.h"
#include "mod_config.h"
#include "vs_offline_hooks.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <random>
#include <string>

namespace offline_battle::lobby_ui {

namespace {

uint32_t s_last_lobby_ptr = 0;
bool s_redirected_this_lobby = false;

// Native MainTV CRT card caches discovered dynamically per Lobby instance
uint32_t s_cached_lobby_for_panes = 0;
uint32_t s_maintv_root = 0;
uint32_t s_offline_card_inner = 0;
uint32_t s_offline_card_part_root = 0;
uint32_t s_offline_card_slot = 99u;
uint32_t s_offline_mode_id = 99u;
uint32_t s_logged_card_mask = 0u;
bool s_logged_sidebar_stamp = false;
int s_last_sp_scene = -999;
int s_last_sp_scene_id = -999;
uint32_t s_sp_idle_frames = 0u;
bool s_sp_lobby_requested = false;
bool s_sp_has_staged_setup = false;
int s_sp_staged_stage = 0;
BattleRule s_sp_staged_rule = BattleRule::TurfWar;
uint32_t s_sp_staged_seed = 0x51A7BEEFu;

void reset_lobby_caches() {
    s_last_lobby_ptr = 0;
    s_redirected_this_lobby = false;
    s_cached_lobby_for_panes = 0;
    s_maintv_root = 0;
    s_offline_card_inner = 0;
    s_offline_card_part_root = 0;
    s_offline_card_slot = 99u;
    s_offline_mode_id = 99u;
    s_logged_card_mask = 0u;
    s_logged_sidebar_stamp = false;
    s_last_sp_scene = -999;
    s_last_sp_scene_id = -999;
    s_sp_idle_frames = 0u;
    s_sp_lobby_requested = false;
}

void force_offline_enl_local(uint8_t* mem) {
    const uint32_t enl = guest::read32(mem, addr::kEnlMgrPtr, 0u);
    if (guest::mem_ok(mem, enl, 0x50u)) {
        guest::write8(mem, enl + addr::kEnlOfflineFlagOff, 1u);
    }
}

bool is_offline_enl(const uint8_t* mem) {
    const uint32_t enl = guest::read32(mem, addr::kEnlMgrPtr, 0u);
    if (!guest::mem_ok(mem, enl, 0x50u)) return true;
    return guest::read8(mem, enl + addr::kEnlOfflineFlagOff, 1u) != 0u;
}

uint32_t try_root_from_layout(const uint8_t* mem, uint32_t lyt) {
    if (!guest::mem_ok(mem, lyt, 0x24u)) return 0;
    const uint32_t root = guest::read32(mem, lyt + addr::kLytRootPaneOff, 0u);
    if (guest::pane_named(mem, root, "RootPane")) return root;
    return 0;
}

// Safely locates nw::lyt "RootPane" from any UI controller or sub-part object.
uint32_t resolve_root_pane(const uint8_t* mem, uint32_t ctrl) {
    if (!guest::mem_ok(mem, ctrl, 0x120u)) return 0;

    if (const uint32_t p = try_root_from_layout(mem, guest::read32(mem, ctrl + addr::kLytLayoutPtrOff, 0u))) {
        return p;
    }

    const uint32_t inner = guest::read32(mem, ctrl + 0x3Cu, 0u);
    if (guest::mem_ok(mem, inner, 0x120u)) {
        if (const uint32_t p = try_root_from_layout(mem, guest::read32(mem, inner + addr::kLytLayoutPtrOff, 0u))) {
            return p;
        }
        const uint32_t holder = guest::read32(mem, inner + addr::kUiWindowLayoutHolderOff, 0u);
        if (guest::mem_ok(mem, holder, 0x40u)) {
            for (uint32_t off = 0u; off <= 0x38u; off += 4u) {
                if (const uint32_t p = try_root_from_layout(mem, guest::read32(mem, holder + off, 0u))) return p;
            }
        }
    }

    const uint32_t holder = guest::read32(mem, ctrl + addr::kUiWindowLayoutHolderOff, 0u);
    if (guest::mem_ok(mem, holder, 0x40u)) {
        for (uint32_t off = 0u; off <= 0x38u; off += 4u) {
            if (const uint32_t p = try_root_from_layout(mem, guest::read32(mem, holder + off, 0u))) return p;
        }
    }

    for (uint32_t off = 0u; off <= 0x60u; off += 4u) {
        if (const uint32_t p = try_root_from_layout(mem, guest::read32(mem, ctrl + off, 0u))) return p;
    }
    return 0;
}

uint32_t find_lobby_pane_recursive(const uint8_t* mem, uint32_t ctrl, uint32_t root_pane, const char* name) {
    if (root_pane) {
        if (const uint32_t direct = guest::find_pane(mem, root_pane, name)) return direct;
    }
    if (!guest::mem_ok(mem, ctrl, 0x1B0u)) return 0;

    const uint32_t list_ptr = guest::read32(mem, ctrl + 0x1A8u, 0u);
    if (guest::mem_ok(mem, list_ptr, 0x10u)) {
        uint32_t node = guest::read32(mem, list_ptr + 0x04u, 0u);
        for (int guard = 0; guard < 48 && guest::mem_ok(mem, node, 0x10u) && node != list_ptr; ++guard) {
            const uint32_t entry = guest::read32(mem, node + 0x08u, 0u);
            if (guest::mem_ok(mem, entry, 0x40u)) {
                const uint32_t part_layout = guest::read32(mem, entry + addr::kLytLayoutPtrOff, 0u);
                const uint32_t part_root = try_root_from_layout(mem, part_layout);
                if (part_root) {
                    if (const uint32_t found = guest::find_pane(mem, part_root, name)) return found;
                }
            }
            node = guest::read32(mem, node + 0x00u, 0u);
        }
    }
    return 0;
}

uint32_t find_child_part_root(const uint8_t* mem, uint32_t ctrl, const char* part_name) {
    if (!guest::mem_ok(mem, ctrl, 0x1B0u)) return 0;
    const uint32_t list_ptr = guest::read32(mem, ctrl + 0x1A8u, 0u);
    if (!guest::mem_ok(mem, list_ptr, 0x10u)) return 0;

    uint32_t node = guest::read32(mem, list_ptr + 0x04u, 0u);
    for (int guard = 0; guard < 48 && guest::mem_ok(mem, node, 0x10u) && node != list_ptr; ++guard) {
        const uint32_t entry = guest::read32(mem, node + 0x08u, 0u);
        if (guest::mem_ok(mem, entry, 0x40u)) {
            const uint32_t s_top = guest::read32(mem, entry + 0x24u, 0u);
            if (guest::read_cstr(mem, s_top, 48u) == part_name) {
                const uint32_t part_layout = guest::read32(mem, entry + addr::kLytLayoutPtrOff, 0u);
                return try_root_from_layout(mem, part_layout);
            }
        }
        node = guest::read32(mem, node + 0x00u, 0u);
    }
    return 0;
}

void set_text_in(uint8_t* mem, uint32_t ctrl, uint32_t root, const char* pane_name, const std::string& text) {
    const uint32_t pane = find_lobby_pane_recursive(mem, ctrl, root, pane_name);
    if (pane) {
        guest::set_textbox_ascii(mem, pane, text);
    }
}

void set_part_child_text(uint8_t* mem, uint32_t part_root, const char* child_pane_name, const std::string& text) {
    if (!part_root) return;
    const uint32_t p = guest::find_pane(mem, part_root, child_pane_name);
    if (p) {
        guest::set_textbox_ascii(mem, p, text);
    }
}

std::string read_utf16_be_ascii(const uint8_t* mem, uint32_t addr, uint16_t max_chars) {
    if (!mem || !addr || max_chars == 0u || !guest::mem_ok(mem, addr, uint64_t(max_chars) * 2u)) return {};
    std::string out;
    out.reserve(std::min<uint16_t>(max_chars, 128u));
    for (uint16_t i = 0; i < max_chars; ++i) {
        const uint16_t ch = splatmod_read16(mem, addr + uint32_t(i) * 2u);
        if (ch == 0u) break;
        if (ch == '\n') {
            out.push_back('\n');
        } else {
            out.push_back((ch >= 0x20u && ch < 0x7Fu) ? static_cast<char>(ch) : ' ');
        }
    }
    return out;
}

bool is_pane_visible(const uint8_t* mem, uint32_t pane) {
    return pane && guest::mem_ok(mem, pane + addr::kLytPaneFlagsOff, 1u) &&
           (splatmod_read8(mem, pane + addr::kLytPaneFlagsOff) & 1u) != 0u;
}

bool is_friend_card_text(const std::string& title, const std::string& desc) {
    return title.find("Friend") != std::string::npos || desc.find("friend") != std::string::npos ||
           desc.find("Friend") != std::string::npos || desc.find("Come back later") != std::string::npos;
}

bool looks_like_nw_textbox(const uint8_t* mem, uint32_t ptr) {
    if (!ptr || !guest::mem_ok(mem, ptr, 0xD4u)) return false;
    const uint32_t buf = splatmod_read32(mem, ptr + 0xA4u);
    const uint16_t cap = splatmod_read16(mem, ptr + 0xCCu);
    if (!buf || cap < 2u || cap > 4096u || !guest::mem_ok(mem, buf, uint64_t(cap) * 2u)) return false;
    const uint8_t first_name_ch = splatmod_read8(mem, ptr + 0x80u);
    return first_name_ch >= 0x20u && first_name_ch < 0x7Fu;
}

uint32_t resolve_textbox_ptr(const uint8_t* mem, uint32_t elem) {
    if (!elem || !guest::mem_ok(mem, elem, 0x30u)) return 0;
    if (looks_like_nw_textbox(mem, elem)) return elem;
    static constexpr std::array<uint32_t, 7> kWrapOffsets = {0x04u, 0x08u, 0x0Cu, 0x10u, 0x14u, 0x18u, 0x00u};
    for (uint32_t off : kWrapOffsets) {
        const uint32_t cand = guest::read32(mem, elem + off, 0u);
        if (looks_like_nw_textbox(mem, cand)) return cand;
    }
    return 0;
}

std::string read_tb_text(const uint8_t* mem, uint32_t elem) {
    const uint32_t tb = resolve_textbox_ptr(mem, elem);
    if (!tb) return {};
    const uint32_t buf = splatmod_read32(mem, tb + 0xA4u);
    const uint16_t cap = splatmod_read16(mem, tb + 0xCCu);
    const uint16_t len = splatmod_read16(mem, tb + 0xCEu);
    const uint16_t n = (len > 0u && len < cap) ? len : std::min<uint16_t>(cap, 256u);
    return read_utf16_be_ascii(mem, buf, n);
}

bool set_tb_text(uint8_t* mem, uint32_t elem, const std::string& text) {
    const uint32_t tb = resolve_textbox_ptr(mem, elem);
    return tb ? guest::set_textbox_ascii(mem, tb, text) : false;
}

uint32_t read_ptr_array_elem(const uint8_t* mem, uint32_t base, uint32_t count_off, uint32_t buf_off, uint32_t idx) {
    const uint32_t need = std::max(count_off, buf_off) + 4u;
    if (!guest::mem_ok(mem, base, need)) return 0;
    const uint32_t count = guest::read32(mem, base + count_off, 0u);
    if (idx >= count || count > 64u) return 0;
    const uint32_t arr = guest::read32(mem, base + buf_off, 0u);
    return arr ? guest::read32(mem, arr + idx * 4u, 0u) : 0u;
}

void set_crt_card_text(uint8_t* mem, uint32_t inner, uint32_t slot, const std::string& title, const std::string& desc,
                       bool hide_friend) {
    if (!inner || slot >= 8u) return;
    set_tb_text(mem, read_ptr_array_elem(mem, inner, 0x240u, 0x244u, slot), title);
    set_tb_text(mem, read_ptr_array_elem(mem, inner, 0x248u, 0x24Cu, slot), desc);

    for (const uint32_t ctrl_off : {0x214u, 0x21Cu}) {
        const uint32_t btn_ctrl = read_ptr_array_elem(mem, inner, ctrl_off, ctrl_off + 4u, slot);
        if (!btn_ctrl) continue;
        const uint32_t part_root = resolve_root_pane(mem, btn_ctrl);
        if (!part_root) continue;
        set_part_child_text(mem, part_root, "T_ModeName_00", title);
        set_part_child_text(mem, part_root, "T_ModeName_01", title);
        set_part_child_text(mem, part_root, "T_Exp_00", desc);
        if (hide_friend) {
            if (const uint32_t fr = guest::find_pane(mem, part_root, "N_Friend_00")) {
                guest::set_pane_visible(mem, fr, false);
            }
        }
    }
}

void ensure_maintv_cached(const uint8_t* mem, uint32_t lobby) {
    if (!lobby || s_cached_lobby_for_panes == lobby) return;
    s_cached_lobby_for_panes = lobby;
    s_maintv_root = 0;

    const uint32_t main_tv = guest::read32(mem, lobby + addr::kLobbyMainTvPtrOff, 0u);
    if (main_tv) {
        const uint32_t root = resolve_root_pane(mem, main_tv);
        if (root && (guest::find_pane(mem, root, "L_ModeButton_00") || guest::find_pane(mem, root, "T_Stage_00"))) {
            s_maintv_root = root;
        }
    }
}

uint32_t find_regular_battle_card_root(const uint8_t* mem, uint32_t main_tv) {
    if (!main_tv) return 0;
    for (int i = 0; i < 6; ++i) {
        char pname[24];
        std::snprintf(pname, sizeof(pname), "L_ModeButton_%02d", i);
        const uint32_t part_root = find_child_part_root(mem, main_tv, pname);
        if (!part_root) continue;
        const std::string title = read_tb_text(mem, guest::find_pane(mem, part_root, "T_ModeName_00"));
        const std::string desc = read_tb_text(mem, guest::find_pane(mem, part_root, "T_Exp_00"));
        const uint32_t fr = guest::find_pane(mem, part_root, "N_Friend_00");
        if (is_pane_visible(mem, fr) || is_friend_card_text(title, desc)) continue;
        if (title.find("Regular") != std::string::npos || title.find("Offline") != std::string::npos) {
            return part_root;
        }
    }
    return 0;
}

void set_offline_card_display(uint8_t* mem, uint32_t main_tv, uint32_t inner, const std::string& title,
                              const std::string& desc) {
    if (!s_offline_card_part_root) {
        s_offline_card_part_root = find_regular_battle_card_root(mem, main_tv);
    }
    if (s_offline_card_part_root) {
        set_part_child_text(mem, s_offline_card_part_root, "T_ModeName_00", title);
        set_part_child_text(mem, s_offline_card_part_root, "T_ModeName_01", title);
        set_part_child_text(mem, s_offline_card_part_root, "T_Exp_00", desc);
        if (const uint32_t fr = guest::find_pane(mem, s_offline_card_part_root, "N_Friend_00")) {
            guest::set_pane_visible(mem, fr, false);
        }
    }
    if (inner && s_offline_card_slot < 8u) {
        set_crt_card_text(mem, inner, s_offline_card_slot, title, desc, true);
    }
}

void update_maintv_sidebar(uint8_t* mem, uint32_t inner) {
    if (!mem || !inner || !guest::mem_ok(mem, inner, 0x270u)) return;

    const auto cfg = ModConfigManager::instance().get_config();
    const std::string stage_str = (cfg.stage_id >= 0 && cfg.stage_id < 16)
                                      ? kOfficialStages[static_cast<size_t>(cfg.stage_id)].display_name
                                      : "Random Stage";
    std::string meta_str =
        std::string(team_format_short_name(cfg.team_format)) + "  " + difficulty_name(cfg.difficulty);
    if (cfg.timer_preset != MatchTimerPreset::Default) {
        meta_str += std::string("  ") + match_timer_short_name(cfg.timer_preset);
    }
    const std::string wpn_str = (cfg.forced_bot_weapon_id != 0)
                                    ? ai::get_weapon_profile(cfg.forced_bot_weapon_id).code_name
                                    : weapon_pool_name(cfg.weapon_pool);

    set_tb_text(mem, guest::read32(mem, inner + 0x260u, 0u), rule_name(cfg.rule));
    set_tb_text(mem, read_ptr_array_elem(mem, inner, 0x250u, 0x254u, 0u), stage_str);
    set_tb_text(mem, read_ptr_array_elem(mem, inner, 0x250u, 0x254u, 1u), meta_str);
    set_tb_text(mem, read_ptr_array_elem(mem, inner, 0x250u, 0x254u, 2u), wpn_str);

    if (ModConfigManager::instance().telemetry_log_enabled() && !s_logged_sidebar_stamp) {
        s_logged_sidebar_stamp = true;
        std::fprintf(stderr, "[offline_battle] Stamped Lobby sidebar: rule='%s' stage='%s' info='%s'\n",
                     rule_name(cfg.rule), stage_str.c_str(), meta_str.c_str());
        std::fflush(stderr);
    }
}

void update_maintv_offline_card(uint8_t* mem, uint32_t lobby) {
    ensure_maintv_cached(mem, lobby);
    const uint32_t main_tv = guest::read32(mem, lobby + addr::kLobbyMainTvPtrOff, 0u);
    const uint32_t inner = guest::mem_ok(mem, main_tv, 0x40u) ? guest::read32(mem, main_tv + 0x3Cu, 0u) : 0u;

    if (inner && s_offline_card_slot >= 8u) {
        for (uint32_t slot = 0; slot < 8u; ++slot) {
            const std::string t = read_tb_text(mem, read_ptr_array_elem(mem, inner, 0x240u, 0x244u, slot));
            const std::string d = read_tb_text(mem, read_ptr_array_elem(mem, inner, 0x248u, 0x24Cu, slot));
            bool badge_visible = false;
            for (const uint32_t ctrl_off : {0x214u, 0x21Cu}) {
                const uint32_t btn_ctrl = read_ptr_array_elem(mem, inner, ctrl_off, ctrl_off + 4u, slot);
                if (const uint32_t pr = resolve_root_pane(mem, btn_ctrl)) {
                    if (is_pane_visible(mem, guest::find_pane(mem, pr, "N_Friend_00"))) {
                        badge_visible = true;
                        break;
                    }
                }
            }
            if (!badge_visible && !is_friend_card_text(t, d) && t.find("Regular") != std::string::npos) {
                s_offline_card_inner = inner;
                s_offline_card_slot = slot;
                break;
            }
        }
    }

    const auto cfg = ModConfigManager::instance().get_config();
    char desc_buf[64];
    std::snprintf(desc_buf, sizeof(desc_buf), "Local %s\nAI battle", team_format_short_name(cfg.team_format));
    set_offline_card_display(mem, main_tv, inner, "Offline\nBattle", desc_buf);
    update_maintv_sidebar(mem, inner);
}

void launch_offline_battle_scene(CPUState* cpu, uint8_t* mem, uint32_t lobby) {
    auto& mgr = ModConfigManager::instance();
    const auto cfg = mgr.get_config();
    const uint32_t seed = mgr.get_preview_seed();
    const int resolved =
        vs_offline::prepare_offline_game_info(cpu, mem, cfg.stage_id, cfg.rule, seed, cfg.team_format, cfg.weapon_pool);
    if (resolved < 0) {
        return;
    }
    mgr.reroll_roster_seed();

    mgr.set_can_start_here(false);

    // Launch native Scene("VSGame") via sead::SafeString on temporary aligned guest stack
    const uint32_t old_r1 = cpu->r[1];
    const uint32_t scratch = (old_r1 - 0x20u) & ~0xFu;
    const uint32_t frame_sp = (old_r1 - 0x40u) & ~0xFu;
    if (guest::mem_ok(mem, frame_sp, 0x40u)) {
        guest::write32(mem, frame_sp, old_r1);
        guest::write32(mem, scratch + 0x00u, addr::kSceneStrVSGame);
        guest::write32(mem, scratch + 0x04u, addr::kSafeStringVtable);
        cpu->r[1] = frame_sp;
        uint32_t ret = 0u;
        guest::call_guest_with_frame(cpu, addr::kSceneMgrChangeSceneStr, {scratch}, &ret);
        if (ret == 0u) {
            guest::call_guest_with_frame(cpu, addr::kSceneMgrChangeSceneDirect, {scratch});
            ret = 2u;
        }
        cpu->r[1] = old_r1;
        if (mgr.telemetry_log_enabled()) {
            std::fprintf(stderr, "[offline_battle] Scene change -> VSGame (ret=%u)\n", ret);
            std::fflush(stderr);
        }
        if (lobby != 0u) {
            guest::call_guest_with_frame(
                cpu, addr::kLobbyChangeState,
                {lobby + addr::kLobbyStateMachineOff, static_cast<uint32_t>(addr::LobbyStateId::NextScene)});
        }
        const uint32_t ui_mgr = guest::read32(mem, addr::kUiMgrGlobalPtr, 0u);
        const uint32_t ui_sub = guest::mem_ok(mem, ui_mgr, 0x254u) ? guest::read32(mem, ui_mgr + 0x250u, 0u) : 0u;
        if (ui_sub) {
            guest::call_guest_with_frame(cpu, addr::kUiMgrOnSceneChange, {ui_sub});
        }
    }
    reset_lobby_caches();
}

bool is_scene_change_pending(const uint8_t* mem, uint8_t* out_req = nullptr, uint8_t* out_chg = nullptr,
                             uint32_t* out_next = nullptr) {
    uint8_t req = 0u;
    uint8_t chg = 0u;
    uint32_t next_id = 0xFFFFFFFFu;
    const uint32_t scene_mgr = guest::read32(mem, 0x101E6770u, 0u);
    if (guest::mem_ok(mem, scene_mgr, 0x170u)) {
        req = guest::read8(mem, scene_mgr + 0x168u, 0u);
        chg = guest::read8(mem, scene_mgr + 0x16Au, 0u);
        next_id = guest::read32(mem, scene_mgr + 0x160u, 0xFFFFFFFFu);
    }
    if (out_req) *out_req = req;
    if (out_chg) *out_chg = chg;
    if (out_next) *out_next = next_id;
    return req != 0u || chg != 0u;
}

bool request_lobby_scene(CPUState* cpu, uint8_t* mem) {
    if (!cpu || !mem) return false;
    static uint32_t s_lobby_try_count = 0u;
    ++s_lobby_try_count;
    const uint32_t old_r1 = cpu->r[1];
    const uint32_t scratch = (old_r1 - 0x20u) & ~0xFu;
    const uint32_t frame_sp = (old_r1 - 0x40u) & ~0xFu;
    uint32_t ret = 0u;
    if (guest::mem_ok(mem, frame_sp, 0x40u)) {
        guest::write32(mem, frame_sp, old_r1);
        guest::write32(mem, scratch + 0x00u, addr::kSceneStrLobby);
        guest::write32(mem, scratch + 0x04u, addr::kSafeStringVtable);
        cpu->r[1] = frame_sp;
        guest::call_guest_with_frame(cpu, addr::kSceneMgrChangeSceneStr, {scratch}, &ret);
        if (ret == 0u) {
            guest::call_guest_with_frame(cpu, addr::kSceneMgrChangeSceneDirect, {scratch});
            ret = 2u;
        }
        cpu->r[1] = old_r1;
    }
    uint8_t req = 0u;
    uint8_t chg = 0u;
    uint32_t next_id = 0xFFFFFFFFu;
    const bool accepted = is_scene_change_pending(mem, &req, &chg, &next_id);
    if (accepted) {
        const uint32_t ui_mgr = guest::read32(mem, addr::kUiMgrGlobalPtr, 0u);
        const uint32_t ui_sub = guest::mem_ok(mem, ui_mgr, 0x254u) ? guest::read32(mem, ui_mgr + 0x250u, 0u) : 0u;
        if (ui_sub) {
            guest::call_guest_with_frame(cpu, addr::kUiMgrOnSceneChange, {ui_sub});
        }
    }
    if (ModConfigManager::instance().telemetry_log_enabled() && (accepted || (s_lobby_try_count % 30u) == 1u)) {
        std::fprintf(stderr, "[selfplay] Scene change -> Lobby (ret=%u req=%u chg=%u next_id=%u)\n", ret, req, chg,
                     next_id);
        std::fflush(stderr);
    }
    return accepted;
}

bool maybe_auto_launch_selfplay(CPUState* cpu, uint32_t lobby) {
    auto& sp = ai::SelfPlayTrainer::instance();
    if (!sp.enabled() || !cpu || !cpu->mem) return false;
    auto& mgr = ModConfigManager::instance();
    if (mgr.is_match_active() || mgr.is_pending_offline_launch()) return false;
    if (is_scene_change_pending(cpu->mem)) return false;
    if (sp.target_matches() > 0u && sp.completed_matches() >= sp.target_matches()) {
        if (guest::g_host && guest::g_host->request_quit) {
            guest::g_host->request_quit();
        }
        return true;
    }
    if (!s_sp_has_staged_setup) {
        sp.pick_next_match_setup(s_sp_staged_stage, s_sp_staged_rule, s_sp_staged_seed);
        s_sp_has_staged_setup = true;
    }
    mgr.set_runtime_match_setup(s_sp_staged_stage, s_sp_staged_rule, s_sp_staged_seed);
    launch_offline_battle_scene(cpu, cpu->mem, lobby);
    if (!is_scene_change_pending(cpu->mem)) {
        mgr.set_pending_offline_launch(false);
        if (mgr.telemetry_log_enabled()) {
            std::fprintf(stderr, "[selfplay] VSGame change deferred (fader busy), will retry\n");
            std::fflush(stderr);
        }
        return false;
    }
    s_sp_has_staged_setup = false;
    return true;
}

void reset_maintv_decision_and_open_menu(CPUState* cpu, uint32_t lobby, uint32_t main_tv, uint32_t inner) {
    if (guest::mem_ok(cpu->mem, inner, 0x280u)) {
        guest::write32(cpu->mem, inner + 0x278u, 0xFFFFFFFFu);
    }
    if (main_tv) {
        guest::call_guest_with_frame(cpu, addr::kLbyMainTvResetDecide, {main_tv});
    }
    guest::call_guest_with_frame(
        cpu, addr::kLobbyChangeState,
        {lobby + addr::kLobbyStateMachineOff, static_cast<uint32_t>(addr::LobbyStateId::MainMenu)});
    ModConfigManager::instance().set_can_start_here(true);
    ModConfigManager::instance().open_setup_menu();
}

// ---- Guest Hooks ----
SPLAT_DEFINE_GUEST_HOOK(PlazaDoorCalcHook)
SPLAT_DEFINE_GUEST_HOOK(LobbyPlazaOfflineHook)
SPLAT_DEFINE_GUEST_HOOK(LobbyLogInHook)
SPLAT_DEFINE_GUEST_HOOK(LobbyMainMenuHook)
SPLAT_DEFINE_GUEST_HOOK(LobbyMainMenuDecideHook)
SPLAT_DEFINE_GUEST_HOOK(LobbyWalkSelectHook)
SPLAT_DEFINE_GUEST_HOOK(LobbyWalkStartMatchHook)
SPLAT_DEFINE_GUEST_HOOK(LbyMainTvSetCardHook)
SPLAT_DEFINE_GUEST_HOOK(LbyMainTvUpdateStageInfoHook)
SPLAT_DEFINE_GUEST_HOOK(LbyMainTvUpdateHook)
SPLAT_DEFINE_GUEST_HOOK(SelfPlayBootVpadHook)

void SelfPlayBootVpadHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t vpad_buf = cpu ? cpu->r[4] : 0u;
    Orig(cpu);
    if (!cpu || !cpu->mem || !ai::SelfPlayTrainer::instance().enabled()) return;

    int scene_id = -1;
    const int scene = guest::active_scene_type(cpu->mem, &scene_id);
    if (scene != s_last_sp_scene || scene_id != s_last_sp_scene_id) {
        s_last_sp_scene = scene;
        s_last_sp_scene_id = scene_id;
        std::fprintf(stderr, "[selfplay] scene -> %d (id=%d)\n", scene, scene_id);
        std::fflush(stderr);
    }

    if (scene == 2 || scene == 3 || scene == 4 || scene == 6 || scene == 7 || scene == 11) {
        if (guest::mem_ok(cpu->mem, vpad_buf, 12u)) {
            guest::write32(cpu->mem, vpad_buf + 0x00u, 0u);
            guest::write32(cpu->mem, vpad_buf + 0x04u, 0u);
            guest::write32(cpu->mem, vpad_buf + 0x08u, 0u);
        }
    }

    if (scene != 2 || scene_id != 1) {
        s_sp_lobby_requested = false;
    }

    auto& mgr = ModConfigManager::instance();
    if (scene == 3 || scene == 4 || scene == 11) {
        if (!mgr.is_match_active() && !mgr.is_pending_offline_launch()) {
            ++s_sp_idle_frames;
            if (s_sp_idle_frames >= 120u) {
                s_sp_idle_frames = 0u;
                force_offline_enl_local(cpu->mem);
                maybe_auto_launch_selfplay(cpu, s_last_lobby_ptr);
            }
        } else {
            s_sp_idle_frames = 0u;
        }
    } else if (scene == 2 && scene_id == 1 && !mgr.is_match_active() && !mgr.is_pending_offline_launch()) {
        ++s_sp_idle_frames;
        if (!s_sp_lobby_requested) {
            if (s_sp_idle_frames >= 30u && (s_sp_idle_frames % 15u) == 0u) {
                force_offline_enl_local(cpu->mem);
                if (request_lobby_scene(cpu, cpu->mem)) {
                    s_sp_lobby_requested = true;
                    s_sp_idle_frames = 0u;
                }
            }
        } else if (s_sp_idle_frames >= 180u) {
            s_sp_lobby_requested = false;
            s_sp_idle_frames = 0u;
        }
    } else {
        s_sp_idle_frames = 0u;
    }
}

void PlazaDoorCalcHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    if (cpu && cpu->mem) {
        if (ai::SelfPlayTrainer::instance().enabled()) force_offline_enl_local(cpu->mem);
        if (is_offline_enl(cpu->mem)) {
            auto& mgr = ModConfigManager::instance();
            if (!mgr.is_match_active()) {
                mgr.set_can_start_here(true);
                if (maybe_auto_launch_selfplay(cpu, 0u)) {
                    return;
                }
                if (mgr.consume_start_battle_request()) {
                    launch_offline_battle_scene(cpu, cpu->mem, 0u);
                    return;
                }
            }
        }
    }
    Orig(cpu);
}

void LobbyPlazaOfflineHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    if (cpu && cpu->mem && ai::SelfPlayTrainer::instance().enabled()) {
        force_offline_enl_local(cpu->mem);
    }
    if (!cpu || !cpu->mem || !is_offline_enl(cpu->mem)) {
        Orig(cpu);
        return;
    }

    const uint32_t lobby = cpu->r[3];
    if (lobby != s_last_lobby_ptr) {
        reset_lobby_caches();
        s_last_lobby_ptr = lobby;
    }
    ModConfigManager::instance().set_can_start_here(true);
    if (maybe_auto_launch_selfplay(cpu, lobby)) {
        return;
    }

    // Redirect fresh offline Deca Tower entry directly into Lobby::State::cMainMenu
    if (!s_redirected_this_lobby && lobby) {
        s_redirected_this_lobby = true;
        if (ModConfigManager::instance().telemetry_log_enabled()) {
            std::fprintf(stderr, "[offline_battle] LobbyPlazaOffline -> MainMenu (lobby=0x%08X)\n", lobby);
            std::fflush(stderr);
        }
        guest::call_guest_with_frame(
            cpu, addr::kLobbyChangeState,
            {lobby + addr::kLobbyStateMachineOff, static_cast<uint32_t>(addr::LobbyStateId::MainMenu)});
        return;
    }
    Orig(cpu);
}

void LobbyLogInHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    if (cpu && cpu->mem && ai::SelfPlayTrainer::instance().enabled()) {
        force_offline_enl_local(cpu->mem);
    }
    if (!cpu || !cpu->mem || !is_offline_enl(cpu->mem)) {
        Orig(cpu);
        return;
    }
    const uint32_t lobby = cpu->r[3];
    ModConfigManager::instance().set_can_start_here(true);
    if (maybe_auto_launch_selfplay(cpu, lobby)) {
        return;
    }
    if (lobby) {
        s_last_lobby_ptr = lobby;
        s_redirected_this_lobby = true;
        if (ModConfigManager::instance().telemetry_log_enabled()) {
            std::fprintf(stderr, "[offline_battle] LobbyLogIn (offline) -> MainMenu (lobby=0x%08X)\n", lobby);
            std::fflush(stderr);
        }
        guest::call_guest_with_frame(
            cpu, addr::kLobbyChangeState,
            {lobby + addr::kLobbyStateMachineOff, static_cast<uint32_t>(addr::LobbyStateId::MainMenu)});
        return;
    }
    Orig(cpu);
}

void LobbyMainMenuHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    if (cpu && cpu->mem) {
        if (ai::SelfPlayTrainer::instance().enabled()) force_offline_enl_local(cpu->mem);
        if (is_offline_enl(cpu->mem)) {
            const uint32_t lobby = cpu->r[3];
            s_last_lobby_ptr = lobby;
            auto& mgr = ModConfigManager::instance();
            mgr.set_can_start_here(true);
            if (maybe_auto_launch_selfplay(cpu, lobby)) {
                return;
            }
            if (mgr.consume_start_battle_request()) {
                launch_offline_battle_scene(cpu, cpu->mem, lobby);
                return;
            }
            Orig(cpu);
            update_maintv_offline_card(cpu->mem, lobby);
            return;
        }
    }
    Orig(cpu);
}

void LobbyMainMenuDecideHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    if (cpu && cpu->mem && ai::SelfPlayTrainer::instance().enabled()) {
        force_offline_enl_local(cpu->mem);
    }
    if (!cpu || !cpu->mem || !is_offline_enl(cpu->mem)) {
        Orig(cpu);
        return;
    }

    const uint32_t lobby = cpu->r[3];
    s_last_lobby_ptr = lobby;
    auto& mgr = ModConfigManager::instance();
    mgr.set_can_start_here(true);
    if (maybe_auto_launch_selfplay(cpu, lobby)) {
        return;
    }
    if (mgr.consume_start_battle_request()) {
        launch_offline_battle_scene(cpu, cpu->mem, lobby);
        return;
    }

    const uint32_t main_tv = guest::read32(cpu->mem, lobby + addr::kLobbyMainTvPtrOff, 0u);
    uint32_t decided_a = 0u;
    uint32_t decided_b = 0u;
    if (main_tv) {
        guest::call_guest_with_frame(cpu, 0x027EFB74u, {main_tv}, &decided_a);
        if (decided_a != 0u) {
            guest::call_guest_with_frame(cpu, 0x027EFB88u, {main_tv}, &decided_b);
        }
    }
    if (decided_a != 0u && decided_b != 0u) {
        const uint32_t inner = guest::read32(cpu->mem, main_tv + 0x3Cu, 0u);
        const uint32_t cursor =
            guest::mem_ok(cpu->mem, inner, 0x280u) ? guest::read32(cpu->mem, inner + 0x274u, 99u) : 99u;
        const uint32_t action =
            guest::mem_ok(cpu->mem, inner, 0x280u) ? guest::read32(cpu->mem, inner + 0x278u, 0xFFFFFFFFu) : 0xFFFFFFFFu;
        if (mgr.telemetry_log_enabled()) {
            std::fprintf(stderr, "[offline_battle] Lobby MainTV action=%u cursor=%u (offline_mode=%u)\n", action,
                         cursor, s_offline_mode_id);
            std::fflush(stderr);
        }
        const bool is_offline_card = (s_offline_mode_id != 99u) ? (cursor == s_offline_mode_id) : (cursor == 2u);
        if (is_offline_card && (action == 0u || action == 1u)) {
            reset_maintv_decision_and_open_menu(cpu, lobby, main_tv, inner);
            return;
        }
    }

    Orig(cpu);
    update_maintv_offline_card(cpu->mem, lobby);
}

void LobbyWalkSelectHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    if (cpu && cpu->mem && is_offline_enl(cpu->mem) && cpu->r[3]) {
        const uint32_t lobby = cpu->r[3];
        s_last_lobby_ptr = lobby;
        const uint32_t main_tv = guest::read32(cpu->mem, lobby + addr::kLobbyMainTvPtrOff, 0u);
        const uint32_t inner =
            guest::mem_ok(cpu->mem, main_tv, 0x40u) ? guest::read32(cpu->mem, main_tv + 0x3Cu, 0u) : 0u;
        reset_maintv_decision_and_open_menu(cpu, lobby, main_tv, inner);
        return;
    }
    Orig(cpu);
}

void LobbyWalkStartMatchHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    if (cpu && cpu->mem && is_offline_enl(cpu->mem) && cpu->r[3]) {
        const uint32_t lobby = cpu->r[3];
        s_last_lobby_ptr = lobby;
        const uint32_t main_tv = guest::read32(cpu->mem, lobby + addr::kLobbyMainTvPtrOff, 0u);
        const uint32_t inner =
            guest::mem_ok(cpu->mem, main_tv, 0x40u) ? guest::read32(cpu->mem, main_tv + 0x3Cu, 0u) : 0u;
        reset_maintv_decision_and_open_menu(cpu, lobby, main_tv, inner);
        return;
    }
    Orig(cpu);
}

void LbyMainTvSetCardHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t inner = cpu ? cpu->r[3] : 0u;
    const uint32_t card_slot = cpu ? cpu->r[4] : 99u;
    const uint32_t mode_ptr = cpu ? cpu->r[5] : 0u;
    const uint32_t card_mode = (cpu && cpu->mem) ? guest::read32(cpu->mem, mode_ptr, 99u) : 99u;

    Orig(cpu);

    if (!cpu || !cpu->mem || !is_offline_enl(cpu->mem) || card_slot >= 8u) return;

    const std::string title = read_tb_text(cpu->mem, read_ptr_array_elem(cpu->mem, inner, 0x240u, 0x244u, card_slot));
    const std::string desc = read_tb_text(cpu->mem, read_ptr_array_elem(cpu->mem, inner, 0x248u, 0x24Cu, card_slot));

    const uint32_t log_bit = (card_slot < 8u) ? (1u << card_slot) : 0u;
    if (ModConfigManager::instance().telemetry_log_enabled() && (s_logged_card_mask & log_bit) == 0u) {
        s_logged_card_mask |= log_bit;
        std::fprintf(stderr, "[offline_battle] SetCard slot=%u mode=%u title='%s' desc='%s'\n", card_slot, card_mode,
                     title.c_str(), desc.c_str());
        std::fflush(stderr);
    }

    bool badge_visible = false;
    for (const uint32_t ctrl_off : {0x214u, 0x21Cu}) {
        const uint32_t btn_ctrl = read_ptr_array_elem(cpu->mem, inner, ctrl_off, ctrl_off + 4u, card_slot);
        if (const uint32_t pr = resolve_root_pane(cpu->mem, btn_ctrl)) {
            if (is_pane_visible(cpu->mem, guest::find_pane(cpu->mem, pr, "N_Friend_00"))) {
                badge_visible = true;
                break;
            }
        }
    }
    const bool is_friend_card = badge_visible || is_friend_card_text(title, desc);
    if (!is_friend_card && title.find("Regular") != std::string::npos) {
        s_offline_card_inner = inner;
        s_offline_card_slot = card_slot;
        s_offline_mode_id = card_mode;
        const auto cfg = ModConfigManager::instance().get_config();
        char desc_buf[64];
        std::snprintf(desc_buf, sizeof(desc_buf), "Local %s\nAI battle", team_format_short_name(cfg.team_format));
        set_crt_card_text(cpu->mem, inner, card_slot, "Offline\nBattle", desc_buf, true);
    }
}

void LbyMainTvUpdateStageInfoHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    const uint32_t inner = cpu ? cpu->r[3] : 0u;
    Orig(cpu);
    if (cpu && cpu->mem && is_offline_enl(cpu->mem)) {
        update_maintv_sidebar(cpu->mem, inner);
    }
}

void LbyMainTvUpdateHook::Callback(CPUState* cpu, uint32_t /*addr*/) {
    Orig(cpu);
    if (cpu && cpu->mem && is_offline_enl(cpu->mem) && s_last_lobby_ptr) {
        update_maintv_offline_card(cpu->mem, s_last_lobby_ptr);
    }
}

} // namespace

void install(const SplatModHost* host) {
    PlazaDoorCalcHook::InstallAt(host, addr::kPlzVsDoorCalc, HookPriority::HIGH);
    LobbyPlazaOfflineHook::InstallAt(host, addr::kLobbyStatePlazaOffline, HookPriority::HIGH);
    LobbyLogInHook::InstallAt(host, addr::kLobbyStateLogIn, HookPriority::HIGH);
    LobbyMainMenuHook::InstallAt(host, addr::kLobbyStateMainMenu, HookPriority::HIGH);
    LobbyMainMenuDecideHook::InstallAt(host, addr::kLobbyStateMainMenuDecide, HookPriority::HIGH);
    LobbyWalkSelectHook::InstallAt(host, addr::kLobbyStateWalkSelect, HookPriority::HIGH);
    LobbyWalkStartMatchHook::InstallAt(host, addr::kLobbyStateWalkStartMatch, HookPriority::HIGH);
    LbyMainTvSetCardHook::InstallAt(host, addr::kLbyMainTvSetCard, HookPriority::HIGH);
    LbyMainTvUpdateStageInfoHook::InstallAt(host, addr::kLbyMainTvUpdateStageInfo, HookPriority::HIGH);
    LbyMainTvUpdateHook::InstallAt(host, addr::kLbyMainTvUpdate, HookPriority::HIGH);
    if (ai::SelfPlayTrainer::instance().enabled()) {
        SelfPlayBootVpadHook::InstallAt(host, addr::kVpadReadAddr, HookPriority::HIGH);
    }
}

void uninstall(const SplatModHost* host) {
    SelfPlayBootVpadHook::Uninstall(host);
    LbyMainTvUpdateHook::Uninstall(host);
    LbyMainTvUpdateStageInfoHook::Uninstall(host);
    LbyMainTvSetCardHook::Uninstall(host);
    LobbyWalkStartMatchHook::Uninstall(host);
    LobbyWalkSelectHook::Uninstall(host);
    LobbyMainMenuDecideHook::Uninstall(host);
    LobbyMainMenuHook::Uninstall(host);
    LobbyLogInHook::Uninstall(host);
    LobbyPlazaOfflineHook::Uninstall(host);
    PlazaDoorCalcHook::Uninstall(host);
    s_sp_has_staged_setup = false;
    reset_lobby_caches();
}

} // namespace offline_battle::lobby_ui
