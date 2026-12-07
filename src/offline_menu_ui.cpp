#include "offline_menu_ui.h"

#include "ai_imitation.h"
#include "ai_weapons.h"
#include "gambit_addrs.h"
#include "mod_config.h"
#include "stage_previews.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace offline_battle::offline_menu_ui {

namespace {

enum class MenuScreen {
    Main = 0,
    BattleMode = 1,
    BotDifficulty = 2,
    StageSelect = 3,
    Confirm = 4,
    MatchOptions = 5,
    MatchStats = 6,
    AiTraining = 7,
};

struct Color3 {
    float r;
    float g;
    float b;
};

// Authentic Splatoon 1 menu palette (matte charcoal ground, orange cursor/selection, lime confirm, Alpha/Bravo inks)
constexpr Color3 kSplatLime{0.64f, 0.88f, 0.05f};
constexpr Color3 kSplatOrange{0.96f, 0.42f, 0.04f};
constexpr Color3 kSplatBlue{0.20f, 0.56f, 0.98f};
constexpr Color3 kSplatPink{0.96f, 0.22f, 0.54f};
constexpr Color3 kWhite{0.96f, 0.97f, 0.98f};
constexpr Color3 kMuted{0.66f, 0.68f, 0.74f};

MenuScreen s_screen = MenuScreen::Main;
bool s_focus_needed = true;
double s_last_draw_time = -10.0;
std::array<std::array<char, 24>, 7> s_bot_name_inputs{};
bool s_name_inputs_synced = false;
std::string s_train_status_msg;

void sync_name_inputs_from_config(const OfflineBattleConfig& cfg) {
    for (size_t i = 0; i < 7u; ++i) {
        const std::string& src = cfg.custom_bot_names[i];
        const size_t n = std::min<size_t>(src.size(), s_bot_name_inputs[i].size() - 1u);
        std::fill(s_bot_name_inputs[i].begin(), s_bot_name_inputs[i].end(), '\0');
        if (n > 0u) std::memcpy(s_bot_name_inputs[i].data(), src.data(), n);
    }
    s_name_inputs_synced = true;
}

void switch_screen(MenuScreen next) {
    s_screen = next;
    s_focus_needed = true;
    if (next == MenuScreen::MatchOptions) {
        s_name_inputs_synced = false;
    }
    if (ModConfigManager::instance().telemetry_log_enabled()) {
        std::fprintf(stderr, "[offline_battle] UI switch_screen -> %d\n", static_cast<int>(next));
        std::fflush(stderr);
    }
}

const char* stage_label_for(int stage_id) {
    if (stage_id >= 0 && stage_id < 16) {
        return kOfficialStages[static_cast<size_t>(stage_id)].display_name;
    }
    return "Random Stage";
}

const char* model_type_label(uint32_t m) {
    switch (m) {
    case 0u: return "Girl";
    case 1u: return "Boy";
    case 2u: return "Octo";
    }
    return "Girl";
}

std::string effective_weapon_label(const OfflineBattleConfig& cfg) {
    if (cfg.forced_bot_weapon_id != 0) {
        return ai::get_weapon_profile(cfg.forced_bot_weapon_id).code_name;
    }
    return weapon_pool_name(cfg.weapon_pool);
}

void draw_splat_background(const SplatModUi* ui, const SplatModUiEx* ex, float avail_w, float avail_h) {
    ex->draw_rect_filled(ui->user, 0.0f, 0.0f, avail_w + 48.0f, avail_h + 40.0f, 0.07f, 0.07f, 0.09f, 1.0f, 0.0f);
    const float x0 = ex->get_cursor_x(ui->user);
    const float y0 = ex->get_cursor_y(ui->user);
    const uint64_t wave_tex = StagePreviewCache::instance().bg_wave_texture();
    if (wave_tex != 0) {
        ex->image_rounded(ui->user, wave_tex, std::max(64.0f, avail_w - 4.0f), std::max(64.0f, avail_h - 4.0f), 4.0f,
                          0.0f, 0.0f, 0.0f, 0.0f);
    }
    ex->set_cursor_x(ui->user, x0);
    ex->set_cursor_y(ui->user, y0);
}

void draw_splat_header(const SplatModUi* ui, const SplatModUiEx* ex, float avail_w, const char* title) {
    const float x0 = ex->get_cursor_x(ui->user);
    const float y0 = ex->get_cursor_y(ui->user);
    ex->draw_rect_filled(ui->user, x0, y0, avail_w, 42.0f, 0.05f, 0.05f, 0.07f, 0.94f, 2.0f);

    const uint64_t squid = StagePreviewCache::instance().cursor_squid_texture();
    if (squid != 0) {
        ex->set_cursor_x(ui->user, x0 + 10.0f);
        ex->set_cursor_y(ui->user, y0 + 7.0f);
        ex->image_rounded(ui->user, squid, 28.0f, 28.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    }

    ex->set_cursor_x(ui->user, x0 + (squid ? 46.0f : 16.0f));
    ex->set_cursor_y(ui->user, y0 + 8.0f);
    ex->set_font_scale(ui->user, 1.22f);
    ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, title);
    ex->set_font_scale(ui->user, 1.0f);

    ex->set_cursor_x(ui->user, x0);
    ex->set_cursor_y(ui->user, y0 + 54.0f);
}

bool splat_menu_row(const SplatModUi* ui, const SplatModUiEx* ex, const char* id, const char* label, const char* value,
                    bool selected, float w, float h, bool focus_here = false) {
    const float x0 = ex->get_cursor_x(ui->user);
    const float y0 = ex->get_cursor_y(ui->user);

    if (selected) {
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON, 0.22f, 0.23f, 0.27f, 0.98f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_HOVERED, 0.28f, 0.29f, 0.34f, 1.0f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_ACTIVE, kSplatOrange.r, kSplatOrange.g, kSplatOrange.b,
                             1.0f);
        ex->push_style_color(ui->user, SPLATMOD_COL_TEXT, kWhite.r, kWhite.g, kWhite.b, 1.0f);
    } else {
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON, 0.13f, 0.13f, 0.16f, 0.94f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_HOVERED, 0.22f, 0.23f, 0.28f, 0.98f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_ACTIVE, kSplatOrange.r, kSplatOrange.g, kSplatOrange.b,
                             1.0f);
        ex->push_style_color(ui->user, SPLATMOD_COL_TEXT, kWhite.r, kWhite.g, kWhite.b, 1.0f);
    }

    char btn_lbl[192];
    if (value && *value) {
        std::snprintf(btn_lbl, sizeof(btn_lbl), "%s:  %s##%s", label, value, id);
    } else {
        std::snprintf(btn_lbl, sizeof(btn_lbl), "%s##%s", label, id);
    }
    if (focus_here) ex->set_focus_here(ui->user);
    const bool clicked = ex->button_ex(ui->user, btn_lbl, w, h);
    ex->pop_style_color(ui->user, 4);

    if (selected) {
        const uint64_t squid = StagePreviewCache::instance().cursor_squid_texture();
        if (squid != 0) {
            const float cur_x = ex->get_cursor_x(ui->user);
            const float cur_y = ex->get_cursor_y(ui->user);
            const float icon_sz = std::clamp(h - 10.0f, 18.0f, 28.0f);
            ex->set_cursor_x(ui->user, x0 + 10.0f);
            ex->set_cursor_y(ui->user, y0 + (h - icon_sz) * 0.5f);
            ex->image_rounded(ui->user, squid, icon_sz, icon_sz, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
            ex->set_cursor_x(ui->user, cur_x);
            ex->set_cursor_y(ui->user, cur_y);
        }
    }
    return clicked;
}

bool splat_lime_button(const SplatModUi* ui, const SplatModUiEx* ex, const char* label, float w, float h,
                       bool focus_here = false) {
    ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON, kSplatLime.r, kSplatLime.g, kSplatLime.b, 1.0f);
    ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_HOVERED, 0.74f, 0.96f, 0.14f, 1.0f);
    ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_ACTIVE, 0.82f, 1.0f, 0.24f, 1.0f);
    ex->push_style_color(ui->user, SPLATMOD_COL_TEXT, 0.05f, 0.06f, 0.07f, 1.0f);
    if (focus_here) ex->set_focus_here(ui->user);
    const bool clicked = ex->button_ex(ui->user, label, w, h);
    ex->pop_style_color(ui->user, 4);
    return clicked;
}

bool splat_secondary_button(const SplatModUi* ui, const SplatModUiEx* ex, const char* label, float w, float h,
                            bool active = false) {
    if (active) {
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON, kSplatOrange.r, kSplatOrange.g, kSplatOrange.b, 0.95f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_HOVERED, 1.0f, 0.52f, 0.14f, 1.0f);
        ex->push_style_color(ui->user, SPLATMOD_COL_TEXT, 0.06f, 0.06f, 0.08f, 1.0f);
    } else {
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON, 0.14f, 0.14f, 0.18f, 0.95f);
        ex->push_style_color(ui->user, SPLATMOD_COL_BUTTON_HOVERED, 0.23f, 0.24f, 0.29f, 0.98f);
        ex->push_style_color(ui->user, SPLATMOD_COL_TEXT, kWhite.r, kWhite.g, kWhite.b, 1.0f);
    }
    const bool clicked = ex->button_ex(ui->user, label, w, h);
    ex->pop_style_color(ui->user, 3);
    return clicked;
}

int draw_main_screen(const SplatModUi* ui, const SplatModUiEx* ex, ModConfigManager* mgr,
                     const OfflineBattleConfig& cfg, float avail_w, float avail_h) {
    draw_splat_header(ui, ex, avail_w, "Offline Battle");

    const float body_h = std::max(300.0f, avail_h - 68.0f);
    const float left_w = std::floor(avail_w * 0.50f);
    const float gap = 24.0f;
    const float right_w = std::max(260.0f, avail_w - left_w - gap);
    const float start_y = ex->get_cursor_y(ui->user);
    const bool in_match = mgr->is_match_active();
    const MatchSummarySnapshot last_sum = mgr->get_last_match_summary();

    // Left: clean stage photograph + stage name + quiet single summary line
    ex->begin_child(ui->user, "##main_left", left_w, body_h, false);
    const float pv_w = left_w - 4.0f;
    const float pv_h = std::min(pv_w * (9.0f / 16.0f), body_h - 86.0f);
    ex->image_rounded(ui->user, StagePreviewCache::instance().stage_texture(cfg.stage_id), pv_w, pv_h, 4.0f, 0.25f,
                      0.26f, 0.30f, 0.50f);

    ex->dummy(ui->user, 1.0f, 10.0f);
    ex->set_font_scale(ui->user, 1.15f);
    ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, stage_label_for(cfg.stage_id));
    ex->set_font_scale(ui->user, 1.0f);

    char meta[160];
    std::snprintf(meta, sizeof(meta), "%s  -  %s  -  %s", rule_name(cfg.rule), team_format_short_name(cfg.team_format),
                  difficulty_name(cfg.difficulty));
    ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, meta);
    ex->end_child(ui->user);

    // Right: clean Splatoon menu list
    ex->same_line_ex(ui->user, 0.0f, gap);
    ex->set_cursor_y(ui->user, start_y);
    ex->begin_child(ui->user, "##main_right", right_w, body_h, false);

    const int row_count = in_match ? 8 : 7;
    const float row_h = std::clamp((body_h - 46.0f) / static_cast<float>(row_count), 38.0f, 48.0f);

    if (s_focus_needed) {
        ex->set_focus_here(ui->user);
        s_focus_needed = false;
    }

    if (in_match) {
        if (splat_menu_row(ui, ex, "live_stats", "Match Stats", nullptr, false, right_w, row_h)) {
            switch_screen(MenuScreen::MatchStats);
        }
        ex->dummy(ui->user, 1.0f, 4.0f);
        if (splat_menu_row(ui, ex, "quit_match", "Quit Match", nullptr, false, right_w, row_h)) {
            mgr->request_quit_match();
            ex->end_child(ui->user);
            return SPLATMOD_MENU_CLOSE;
        }
        ex->dummy(ui->user, 1.0f, 6.0f);
    }

    if (splat_menu_row(ui, ex, "mode", "Mode", rule_name(cfg.rule), false, right_w, row_h)) {
        switch_screen(MenuScreen::BattleMode);
    }
    ex->dummy(ui->user, 1.0f, 4.0f);

    if (splat_menu_row(ui, ex, "diff", "Difficulty", difficulty_name(cfg.difficulty), false, right_w, row_h)) {
        switch_screen(MenuScreen::BotDifficulty);
    }
    ex->dummy(ui->user, 1.0f, 4.0f);

    if (splat_menu_row(ui, ex, "stage", "Stage", stage_label_for(cfg.stage_id), false, right_w, row_h)) {
        switch_screen(MenuScreen::StageSelect);
    }
    ex->dummy(ui->user, 1.0f, 4.0f);

    char opts_val[96];
    std::snprintf(opts_val, sizeof(opts_val), "%s / %s", team_format_short_name(cfg.team_format),
                  match_timer_short_name(cfg.timer_preset));
    if (splat_menu_row(ui, ex, "opts", "Match Settings", opts_val, false, right_w, row_h)) {
        switch_screen(MenuScreen::MatchOptions);
    }
    ex->dummy(ui->user, 1.0f, 4.0f);

    char train_val[48];
    if (cfg.use_learned_ai) {
        std::snprintf(train_val, sizeof(train_val), "%d%%", cfg.imitation_strength);
    } else {
        std::snprintf(train_val, sizeof(train_val), "Off");
    }
    if (splat_menu_row(ui, ex, "train", "AI Training", train_val, false, right_w, row_h)) {
        s_train_status_msg.clear();
        switch_screen(MenuScreen::AiTraining);
    }

    if (!in_match) {
        ex->dummy(ui->user, 1.0f, 10.0f);
        if (splat_lime_button(ui, ex, "Start Battle", right_w, row_h + 4.0f)) {
            switch_screen(MenuScreen::Confirm);
        }
    }

    ex->dummy(ui->user, 1.0f, 8.0f);
    bool stats_clicked = false;
    const float btn_w = (!in_match && last_sum.valid) ? std::floor((right_w - 8.0f) * 0.5f) : right_w;
    const bool close_clicked = splat_secondary_button(ui, ex, "Back", btn_w, 38.0f);
    if (!in_match && last_sum.valid) {
        ex->same_line_ex(ui->user, 0.0f, 8.0f);
        stats_clicked = splat_secondary_button(ui, ex, "Last Match", btn_w, 38.0f);
    }
    ex->end_child(ui->user);

    if (stats_clicked) {
        switch_screen(MenuScreen::MatchStats);
        return SPLATMOD_MENU_STAY;
    }
    if (close_clicked) return SPLATMOD_MENU_CLOSE;
    return SPLATMOD_MENU_STAY;
}

int draw_mode_screen(const SplatModUi* ui, const SplatModUiEx* ex, ModConfigManager* mgr,
                     const OfflineBattleConfig& cfg, float avail_w, float avail_h) {
    draw_splat_header(ui, ex, avail_w, "Battle Mode");

    const float gap = 16.0f;
    const float card_w = std::floor((avail_w - gap) * 0.5f);
    const float card_h = std::clamp((avail_h - 132.0f) * 0.5f, 120.0f, 200.0f);

    for (int i = 0; i < 4; ++i) {
        if ((i % 2) == 1) ex->same_line_ex(ui->user, 0.0f, gap);
        const BattleRule r = static_cast<BattleRule>(i);
        const bool sel = (cfg.rule == r);
        const uint64_t rtex = StagePreviewCache::instance().rule_texture(r);
        char cid[32];
        std::snprintf(cid, sizeof(cid), "##mode_%d", i);
        if (s_focus_needed && sel) {
            ex->set_focus_here(ui->user);
            s_focus_needed = false;
        }
        bool clicked = false;
        if (rtex != 0) {
            clicked = ex->stage_card(ui->user, cid, rtex, rule_name(r), nullptr, sel, card_w, card_h, kSplatOrange.r,
                                     kSplatOrange.g, kSplatOrange.b);
        } else {
            clicked = splat_menu_row(ui, ex, cid, rule_name(r), nullptr, sel, card_w, card_h);
        }
        if (clicked) {
            mgr->set_rule(r);
            mgr->save_ini();
            switch_screen(MenuScreen::Main);
        }
        if ((i % 2) == 1) ex->dummy(ui->user, 1.0f, 10.0f);
    }

    ex->dummy(ui->user, 1.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Back", 150.0f, 40.0f)) {
        switch_screen(MenuScreen::Main);
    }
    return SPLATMOD_MENU_STAY;
}

int draw_difficulty_screen(const SplatModUi* ui, const SplatModUiEx* ex, ModConfigManager* mgr,
                           const OfflineBattleConfig& cfg, float avail_w, float avail_h) {
    draw_splat_header(ui, ex, avail_w, "Difficulty");

    const float list_w = std::min(480.0f, avail_w);
    const float x_pad = std::floor((avail_w - list_w) * 0.5f);
    ex->dummy(ui->user, 1.0f, std::max(16.0f, (avail_h - 320.0f) * 0.25f));

    for (int i = 0; i < 3; ++i) {
        const Difficulty d = static_cast<Difficulty>(i);
        const bool sel = (cfg.difficulty == d);
        char cid[32];
        std::snprintf(cid, sizeof(cid), "diff_%d", i);
        ex->set_cursor_x(ui->user, ex->get_cursor_x(ui->user) + x_pad);
        if (splat_menu_row(ui, ex, cid, difficulty_name(d), nullptr, sel, list_w, 54.0f, s_focus_needed && sel)) {
            s_focus_needed = false;
            mgr->set_difficulty(d);
            mgr->save_ini();
            switch_screen(MenuScreen::Main);
        }
        ex->dummy(ui->user, 1.0f, 10.0f);
    }
    s_focus_needed = false;

    ex->dummy(ui->user, 1.0f, 12.0f);
    ex->set_cursor_x(ui->user, ex->get_cursor_x(ui->user) + x_pad);
    if (splat_secondary_button(ui, ex, "Back", 150.0f, 40.0f)) {
        switch_screen(MenuScreen::Main);
    }
    return SPLATMOD_MENU_STAY;
}

int draw_stage_screen(const SplatModUi* ui, const SplatModUiEx* ex, ModConfigManager* mgr,
                      const OfflineBattleConfig& cfg, float avail_w, float avail_h) {
    draw_splat_header(ui, ex, avail_w, "Stage");

    const float footer_h = 52.0f;
    const float grid_h = std::max(240.0f, avail_h - 68.0f - footer_h);
    ex->begin_child(ui->user, "##stage_grid", avail_w, grid_h, false);

    constexpr int kCols = 4;
    const float gap = 12.0f;
    const float scroll_pad = 18.0f;
    const float card_w = std::floor((avail_w - scroll_pad - gap * (kCols - 1)) / static_cast<float>(kCols));
    const float card_h = std::floor(card_w * (9.0f / 16.0f));

    for (int item = 0; item < 17; ++item) {
        const int col = item % kCols;
        if (col > 0) ex->same_line_ex(ui->user, 0.0f, gap);

        const int sid = (item == 0) ? -1 : (item - 1);
        const bool sel = (sid < 0) ? (cfg.stage_id < 0 || cfg.stage_id >= 16) : (cfg.stage_id == sid);
        const char* title = (sid < 0) ? "Random Stage" : kOfficialStages[static_cast<size_t>(sid)].display_name;
        const uint64_t tex = StagePreviewCache::instance().stage_texture(sid);

        char cid[32];
        std::snprintf(cid, sizeof(cid), "##stg_%d", item);
        if (s_focus_needed && sel) {
            ex->set_focus_here(ui->user);
            s_focus_needed = false;
        }
        if (ex->stage_card(ui->user, cid, tex, title, nullptr, sel, card_w, card_h, kSplatLime.r, kSplatLime.g,
                           kSplatLime.b)) {
            mgr->set_stage_id(sid);
            mgr->save_ini();
            switch_screen(MenuScreen::Main);
        }
        if (col == kCols - 1) ex->dummy(ui->user, 1.0f, 6.0f);
    }
    ex->end_child(ui->user);

    ex->dummy(ui->user, 1.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Back", 150.0f, 40.0f)) {
        switch_screen(MenuScreen::Main);
    }
    ex->same_line_ex(ui->user, 0.0f, 12.0f);
    if (splat_lime_button(ui, ex, "Battle Lineup", 200.0f, 40.0f)) {
        switch_screen(MenuScreen::Confirm);
    }
    return SPLATMOD_MENU_STAY;
}

int draw_match_options_screen(const SplatModUi* ui, const SplatModUiEx* ex, ModConfigManager* mgr,
                              const OfflineBattleConfig& cfg, float avail_w, float avail_h) {
    draw_splat_header(ui, ex, avail_w, "Match Settings");
    if (!s_name_inputs_synced) {
        sync_name_inputs_from_config(cfg);
    }

    const float footer_h = 52.0f;
    const float body_h = std::max(260.0f, avail_h - 68.0f - footer_h);
    const float gap = 22.0f;
    const float left_w = std::floor((avail_w - gap) * 0.52f);
    const float right_w = avail_w - left_w - gap;
    const float start_y = ex->get_cursor_y(ui->user);

    ex->begin_child(ui->user, "##opts_left", left_w, body_h, false);
    if (s_focus_needed) {
        ex->set_focus_here(ui->user);
        s_focus_needed = false;
    }

    ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, "Team Format");
    ex->dummy(ui->user, 1.0f, 2.0f);
    const float fmt_w = std::floor((left_w - 24.0f) / 3.0f);
    for (int i = 0; i < 5; ++i) {
        if ((i % 3) != 0) ex->same_line_ex(ui->user, 0.0f, 6.0f);
        const TeamFormat f = static_cast<TeamFormat>(i);
        char lbl[32];
        std::snprintf(lbl, sizeof(lbl), "%s##fmt_%d", team_format_name(f), i);
        if (splat_secondary_button(ui, ex, lbl, fmt_w, 34.0f, cfg.team_format == f)) {
            mgr->set_team_format(f);
            mgr->save_ini();
        }
        if ((i % 3) == 2 || i == 4) ex->dummy(ui->user, 1.0f, 4.0f);
    }

    ex->dummy(ui->user, 1.0f, 8.0f);
    ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, "Match Timer");
    ex->dummy(ui->user, 1.0f, 2.0f);
    static constexpr std::array<const char*, 5> kTimerShort = {"Default", "1:30", "2:00", "3:00", "5:00"};
    const float tmr_w = std::floor((left_w - 30.0f) / 5.0f);
    for (int i = 0; i < 5; ++i) {
        if (i > 0) ex->same_line_ex(ui->user, 0.0f, 6.0f);
        const MatchTimerPreset t = static_cast<MatchTimerPreset>(i);
        char lbl[24];
        std::snprintf(lbl, sizeof(lbl), "%s##tmr_%d", kTimerShort[static_cast<size_t>(i)], i);
        if (splat_secondary_button(ui, ex, lbl, tmr_w, 34.0f, cfg.timer_preset == t)) {
            mgr->set_timer_preset(t);
            mgr->save_ini();
        }
    }

    ex->dummy(ui->user, 1.0f, 10.0f);
    ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, "Bot Weapon Pool");
    ex->dummy(ui->user, 1.0f, 2.0f);
    const float pool_w = std::floor((left_w - 14.0f) * 0.5f);
    for (int i = 0; i < 7; ++i) {
        if ((i % 2) == 1) ex->same_line_ex(ui->user, 0.0f, 6.0f);
        const WeaponPool p = static_cast<WeaponPool>(i);
        const bool sel = (cfg.weapon_pool == p && cfg.forced_bot_weapon_id == 0);
        char lbl[40];
        std::snprintf(lbl, sizeof(lbl), "%s##pool_%d", weapon_pool_name(p), i);
        if (splat_secondary_button(ui, ex, lbl, pool_w, 34.0f, sel)) {
            mgr->set_weapon_pool(p);
            mgr->set_forced_bot_weapon_id(0);
            mgr->save_ini();
        }
        if ((i % 2) == 1 || i == 6) ex->dummy(ui->user, 1.0f, 4.0f);
    }

    ex->dummy(ui->user, 1.0f, 8.0f);
    const auto& catalog = ai::weapon_catalog();
    int cur_cat_idx = -1;
    for (size_t idx = 0; idx < catalog.size(); ++idx) {
        if (catalog[idx].weapon_set_id == cfg.forced_bot_weapon_id) {
            cur_cat_idx = static_cast<int>(idx);
            break;
        }
    }
    char forced_line[128];
    if (cur_cat_idx >= 0) {
        std::snprintf(forced_line, sizeof(forced_line), "Forced Weapon: %s",
                      catalog[static_cast<size_t>(cur_cat_idx)].code_name);
    } else {
        std::snprintf(forced_line, sizeof(forced_line), "Forced Weapon: None");
    }
    ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, forced_line);
    if (splat_secondary_button(ui, ex, "< Prev", 110.0f, 32.0f)) {
        const int next_idx = (cur_cat_idx <= -1) ? (static_cast<int>(catalog.size()) - 1) : (cur_cat_idx - 1);
        mgr->set_forced_bot_weapon_id((next_idx < 0) ? 0 : catalog[static_cast<size_t>(next_idx)].weapon_set_id);
        mgr->save_ini();
    }
    ex->same_line_ex(ui->user, 0.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Next >", 110.0f, 32.0f)) {
        const int next_idx = (cur_cat_idx + 1 >= static_cast<int>(catalog.size())) ? -1 : (cur_cat_idx + 1);
        mgr->set_forced_bot_weapon_id((next_idx < 0) ? 0 : catalog[static_cast<size_t>(next_idx)].weapon_set_id);
        mgr->save_ini();
    }
    ex->same_line_ex(ui->user, 0.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Clear", 90.0f, 32.0f)) {
        mgr->set_forced_bot_weapon_id(0);
        mgr->save_ini();
    }
    ex->end_child(ui->user);

    // Right column: Bot custom names & log toggle
    ex->same_line_ex(ui->user, 0.0f, gap);
    ex->set_cursor_y(ui->user, start_y);
    ex->begin_child(ui->user, "##opts_right", right_w, body_h, false);
    ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, "Bot Names");
    ex->dummy(ui->user, 1.0f, 2.0f);
    for (int i = 0; i < 7; ++i) {
        char lbl[32];
        std::snprintf(lbl, sizeof(lbl), "Bot %d (%s)##name_%d", i + 1, (i < 3) ? "Alpha" : "Bravo", i + 1);
        if (ui->input_text(ui->user, lbl, "Default", s_bot_name_inputs[static_cast<size_t>(i)].data(),
                           s_bot_name_inputs[static_cast<size_t>(i)].size())) {
            mgr->set_custom_bot_name(i, s_bot_name_inputs[static_cast<size_t>(i)].data());
            mgr->save_ini();
        }
    }
    ex->dummy(ui->user, 1.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Clear Names", 150.0f, 32.0f)) {
        mgr->clear_custom_bot_names();
        sync_name_inputs_from_config(mgr->get_config());
        mgr->save_ini();
    }
    ex->dummy(ui->user, 1.0f, 12.0f);
    bool telem = cfg.debug_telemetry;
    if (ui->checkbox(ui->user, "Telemetry Log", &telem)) {
        mgr->set_debug_telemetry(telem);
        mgr->save_ini();
    }
    ex->end_child(ui->user);

    ex->dummy(ui->user, 1.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Back", 150.0f, 40.0f)) {
        switch_screen(MenuScreen::Main);
    }
    ex->same_line_ex(ui->user, 0.0f, 12.0f);
    if (splat_lime_button(ui, ex, "Battle Lineup", 200.0f, 40.0f)) {
        switch_screen(MenuScreen::Confirm);
    }
    return SPLATMOD_MENU_STAY;
}

int draw_confirm_screen(const SplatModUi* ui, const SplatModUiEx* ex, ModConfigManager* mgr,
                        const OfflineBattleConfig& cfg, float avail_w, float avail_h) {
    draw_splat_header(ui, ex, avail_w, "Battle Lineup");

    const float footer_h = 56.0f;
    const float body_h = std::max(280.0f, avail_h - 68.0f - footer_h);
    const float left_w = std::floor(avail_w * 0.44f);
    const float gap = 24.0f;
    const float right_w = std::max(300.0f, avail_w - left_w - gap);
    const float start_y = ex->get_cursor_y(ui->user);

    ex->begin_child(ui->user, "##confirm_left", left_w, body_h, false);
    const float pv_w = left_w - 4.0f;
    const float pv_h = std::min(pv_w * (9.0f / 16.0f), std::max(140.0f, body_h - 170.0f));
    ex->image_rounded(ui->user, StagePreviewCache::instance().stage_texture(cfg.stage_id), pv_w, pv_h, 4.0f, 0.25f,
                      0.26f, 0.30f, 0.50f);

    auto row = [&](const char* k, const char* v) {
        ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, k);
        ex->same_line_ex(ui->user, 118.0f, 0.0f);
        ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, v);
    };

    ex->dummy(ui->user, 1.0f, 8.0f);
    row("Mode", rule_name(cfg.rule));
    row("Stage", stage_label_for(cfg.stage_id));
    row("Difficulty", difficulty_name(cfg.difficulty));
    row("Format", team_format_name(cfg.team_format));
    row("Timer", match_timer_name(cfg.timer_preset));
    row("Weapons", effective_weapon_label(cfg).c_str());
    ex->end_child(ui->user);

    ex->same_line_ex(ui->user, 0.0f, gap);
    ex->set_cursor_y(ui->user, start_y);
    ex->begin_child(ui->user, "##confirm_right", right_w, body_h, false);

    const uint32_t seed = mgr->get_preview_seed();
    const auto roster = mgr->resolve_roster(seed, 1040);

    ui->text_colored(ui->user, kSplatBlue.r, kSplatBlue.g, kSplatBlue.b, 1.0f, "Alpha Team");
    ex->dummy(ui->user, 1.0f, 2.0f);
    ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, "Player  (Your Weapon)");
    for (const auto& entry : roster) {
        const auto& bot = entry.spec;
        if (bot.team != 0 || !slot_active_for_format(cfg.team_format, bot.slot)) continue;
        const auto& wp = ai::get_weapon_profile(bot.weapon_set_id);
        const bool show_mirror = (cfg.forced_bot_weapon_id == 0 && cfg.weapon_pool == WeaponPool::MirrorPlayer);
        char line[140];
        std::snprintf(line, sizeof(line), "%-14s (%s)  -  %s", entry.name.c_str(), model_type_label(bot.model_type),
                      show_mirror ? "Your Weapon" : wp.code_name);
        ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 0.90f, line);
    }

    ex->dummy(ui->user, 1.0f, 14.0f);
    ui->separator(ui->user);
    ex->dummy(ui->user, 1.0f, 8.0f);

    ui->text_colored(ui->user, kSplatPink.r, kSplatPink.g, kSplatPink.b, 1.0f, "Bravo Team");
    ex->dummy(ui->user, 1.0f, 2.0f);
    for (const auto& entry : roster) {
        const auto& bot = entry.spec;
        if (bot.team != 1 || !slot_active_for_format(cfg.team_format, bot.slot)) continue;
        const auto& wp = ai::get_weapon_profile(bot.weapon_set_id);
        const bool show_mirror = (cfg.forced_bot_weapon_id == 0 && cfg.weapon_pool == WeaponPool::MirrorPlayer);
        char line[140];
        std::snprintf(line, sizeof(line), "%-14s (%s)  -  %s", entry.name.c_str(), model_type_label(bot.model_type),
                      show_mirror ? "Your Weapon" : wp.code_name);
        ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 0.90f, line);
    }
    ex->end_child(ui->user);

    ex->dummy(ui->user, 1.0f, 6.0f);
    const bool can_start = mgr->can_start_here() && !mgr->is_match_active();
    const bool go_back = splat_secondary_button(ui, ex, "Back", 140.0f, 42.0f);

    ex->same_line_ex(ui->user, 0.0f, 12.0f);
    if (splat_secondary_button(ui, ex, "Shuffle Bots", 160.0f, 42.0f)) {
        mgr->reroll_roster_seed();
    }

    ex->same_line_ex(ui->user, 0.0f, 14.0f);
    ui->begin_disabled(ui->user, !can_start);
    const bool start_clicked = splat_lime_button(ui, ex, "Start Battle", 220.0f, 42.0f, s_focus_needed && can_start);
    s_focus_needed = false;
    ui->end_disabled(ui->user);

    if (!can_start) {
        ex->same_line_ex(ui->user, 0.0f, 14.0f);
        ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, "Available in Lobby or Plaza");
    }

    if ((go_back || start_clicked) && mgr->telemetry_log_enabled()) {
        std::fprintf(stderr, "[offline_battle] UI Confirm action: start=%d can_start=%d back=%d\n",
                     start_clicked ? 1 : 0, can_start ? 1 : 0, go_back ? 1 : 0);
        std::fflush(stderr);
    }
    if (go_back) {
        switch_screen(MenuScreen::Main);
        return SPLATMOD_MENU_STAY;
    }
    if (start_clicked && can_start) {
        mgr->save_ini();
        mgr->request_start_battle();
        switch_screen(MenuScreen::Main);
        return SPLATMOD_MENU_CLOSE;
    }
    return SPLATMOD_MENU_STAY;
}

int draw_match_stats_screen(const SplatModUi* ui, const SplatModUiEx* ex, ModConfigManager* mgr,
                            const OfflineBattleConfig& cfg, float avail_w, float avail_h) {
    const bool live = mgr->is_match_active();
    const MatchSummarySnapshot saved = mgr->get_last_match_summary();
    const auto live_slots = mgr->get_telemetry();

    draw_splat_header(ui, ex, avail_w, live ? "Match Stats" : "Last Match");

    if (!live && !saved.valid) {
        ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, "No match stats yet.");
        ex->dummy(ui->user, 1.0f, 8.0f);
        if (splat_secondary_button(ui, ex, "Back", 150.0f, 40.0f)) {
            switch_screen(MenuScreen::Main);
        }
        return SPLATMOD_MENU_STAY;
    }

    const int stage_id = live ? mgr->get_resolved_stage_id() : saved.stage_id;
    const BattleRule rule = live ? cfg.rule : saved.rule;
    const Difficulty diff = live ? cfg.difficulty : saved.difficulty;
    const auto& slots = live ? live_slots : saved.slots;

    char summary_hdr[192];
    std::snprintf(summary_hdr, sizeof(summary_hdr), "%s  -  %s  -  %s", stage_label_for(stage_id), rule_name(rule),
                  difficulty_name(diff));
    ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, summary_hdr);
    ex->dummy(ui->user, 1.0f, 8.0f);

    const float gap = 22.0f;
    const float col_w = std::floor((avail_w - gap) * 0.5f);
    const float panel_h = std::max(220.0f, avail_h - 150.0f);
    const float top_y = ex->get_cursor_y(ui->user);

    auto draw_team_panel = [&](const char* child_id, const char* hdr, Color3 col, int team) {
        ex->begin_child(ui->user, child_id, col_w, panel_h, false);
        ui->text_colored(ui->user, col.r, col.g, col.b, 1.0f, hdr);
        ui->separator(ui->user);
        ex->dummy(ui->user, 1.0f, 4.0f);
        for (int s = 0; s < 8; ++s) {
            const auto& t = slots[static_cast<size_t>(s)];
            if (!t.active || t.team != team) continue;
            char name_line[128];
            std::snprintf(name_line, sizeof(name_line), "%s  -  %s", t.name,
                          ai::get_weapon_profile(t.weapon_id).code_name);
            ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, name_line);

            char stat_line[160];
            if (s == 0) {
                std::snprintf(stat_line, sizeof(stat_line), "  Ink %.0f%%  Paint %d  Deaths %d",
                              static_cast<double>(t.ink_frac) * 100.0, t.paint_ticks, t.deaths);
            } else {
                std::snprintf(stat_line, sizeof(stat_line), "  %s  Paint %d  Specials %d  Deaths %d",
                              t.role_name ? t.role_name : "Bot", t.paint_ticks, t.specials_used, t.deaths);
            }
            ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, stat_line);
            ex->dummy(ui->user, 1.0f, 4.0f);
        }
        ex->end_child(ui->user);
    };

    draw_team_panel("##stats_alpha", "Alpha Team", kSplatBlue, 0);
    ex->same_line_ex(ui->user, 0.0f, gap);
    ex->set_cursor_y(ui->user, top_y);
    draw_team_panel("##stats_bravo", "Bravo Team", kSplatPink, 1);

    ex->dummy(ui->user, 1.0f, 8.0f);
    if (splat_secondary_button(ui, ex, "Back", 150.0f, 40.0f)) {
        switch_screen(MenuScreen::Main);
    }

    if (live) {
        ex->same_line_ex(ui->user, 0.0f, 12.0f);
        if (splat_secondary_button(ui, ex, "Quit Match", 170.0f, 40.0f, true)) {
            mgr->request_quit_match();
            return SPLATMOD_MENU_CLOSE;
        }
    }
    return SPLATMOD_MENU_STAY;
}

int draw_ai_training_screen(const SplatModUi* ui, const SplatModUiEx* ex, ModConfigManager* mgr,
                            const OfflineBattleConfig& cfg, float avail_w, float avail_h) {
    draw_splat_header(ui, ex, avail_w, "AI Training");

    auto& imit = ai::ImitationManager::instance();
    const ai::LearnedPlaystyleModel snap = imit.snapshot_model();
    int stages_covered = 0;
    for (int s = 0; s < 16; ++s) {
        if ((snap.stages_covered_mask & (1u << s)) != 0u) ++stages_covered;
    }

    const float body_h = std::max(280.0f, avail_h - 122.0f);
    const float gap = 24.0f;
    const float left_w = std::floor((avail_w - gap) * 0.50f);
    const float right_w = avail_w - left_w - gap;
    const float start_y = ex->get_cursor_y(ui->user);

    ex->begin_child(ui->user, "##train_left", left_w, body_h, false);
    if (s_focus_needed) {
        ex->set_focus_here(ui->user);
        s_focus_needed = false;
    }

    bool rec = cfg.record_human_gameplay;
    if (ui->checkbox(ui->user, "Record My Gameplay", &rec)) {
        mgr->set_record_human_gameplay(rec);
    }

    bool use_learned = cfg.use_learned_ai;
    if (ui->checkbox(ui->user, "Use Learned AI", &use_learned)) {
        mgr->set_use_learned_ai(use_learned);
    }

    ex->dummy(ui->user, 1.0f, 10.0f);
    char strength_hdr[64];
    std::snprintf(strength_hdr, sizeof(strength_hdr), "Imitation Strength: %d%%", cfg.imitation_strength);
    ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, strength_hdr);
    ex->dummy(ui->user, 1.0f, 2.0f);

    constexpr int kPresets[5] = {25, 50, 65, 85, 100};
    const float pbtn_w = std::max(54.0f, std::floor((left_w - 28.0f) / 5.0f));
    for (int i = 0; i < 5; ++i) {
        if (i > 0) ex->same_line_ex(ui->user, 0.0f, 6.0f);
        char lbl[24];
        std::snprintf(lbl, sizeof(lbl), "%d%%##imit_%d", kPresets[i], kPresets[i]);
        if (splat_secondary_button(ui, ex, lbl, pbtn_w, 34.0f, cfg.imitation_strength == kPresets[i])) {
            mgr->set_imitation_strength(kPresets[i]);
        }
    }

    ex->dummy(ui->user, 1.0f, 12.0f);
    if (splat_lime_button(ui, ex, "Import & Train All Demos", left_w - 4.0f, 40.0f)) {
        if (imit.train_from_saved_demos()) {
            const auto after = imit.snapshot_model();
            char msg[160];
            std::snprintf(msg, sizeof(msg), "Trained on %u samples (%u files, %u matches, acc=%.1f%%)",
                          after.total_samples, imit.loaded_demo_file_count(), after.matches_recorded,
                          after.train_accuracy * 100.0f);
            s_train_status_msg = msg;
        } else {
            s_train_status_msg = "Need at least 30 recorded samples first.";
        }
    }

    ex->dummy(ui->user, 1.0f, 6.0f);
    const float exp_w = std::floor((left_w - 10.0f) * 0.5f);
    if (splat_secondary_button(ui, ex, "Export My Demos", exp_w, 36.0f)) {
        std::string out_demo;
        std::string out_json;
        if (imit.export_shareable_pack(true, out_demo, out_json)) {
            if (ui->set_clipboard_text) {
                ui->set_clipboard_text(ui->user, out_demo.c_str());
            }
            s_train_status_msg = "Exported! Path copied: " + std::filesystem::path(out_demo).filename().string();
        } else {
            s_train_status_msg = "No local demos recorded yet (play 1 match first).";
        }
    }
    ex->same_line_ex(ui->user, 0.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Export Combined Pack", exp_w, 36.0f)) {
        std::string out_demo;
        std::string out_json;
        if (imit.export_shareable_pack(false, out_demo, out_json)) {
            if (ui->set_clipboard_text) {
                ui->set_clipboard_text(ui->user, out_demo.c_str());
            }
            s_train_status_msg = "Exported! Path copied: " + std::filesystem::path(out_demo).filename().string();
        } else {
            s_train_status_msg = "Not enough samples to export.";
        }
    }

    ex->dummy(ui->user, 1.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Open Exports Folder", exp_w, 34.0f)) {
        const std::string exp_dir = imit.export_dir();
        if (!exp_dir.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(exp_dir, ec);
#ifdef _WIN32
            ShellExecuteA(nullptr, "open", exp_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            s_train_status_msg = "Opened mods/offline_battle_exports/";
#else
            if (ui->set_clipboard_text) {
                ui->set_clipboard_text(ui->user, exp_dir.c_str());
            }
            s_train_status_msg = "Copied folder path: " + exp_dir;
#endif
        }
    }
    ex->same_line_ex(ui->user, 0.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Restore Bundled AI", exp_w, 34.0f)) {
        if (imit.restore_builtin_model()) {
            s_train_status_msg = "Restored official bundled AI model!";
        } else {
            s_train_status_msg = "Bundled AI model unavailable in this build.";
        }
    }

    if (!s_train_status_msg.empty()) {
        ex->dummy(ui->user, 1.0f, 8.0f);
        ui->text_colored(ui->user, kSplatLime.r, kSplatLime.g, kSplatLime.b, 1.0f, s_train_status_msg.c_str());
    }
    ex->dummy(ui->user, 1.0f, 6.0f);
    ui->text_wrapped(ui->user,
                     "Tip: Matches auto-save for sharing without overwriting the official AI. Click 'Export My "
                     "Demos' and share the .splatdemo file, or drop friends' .splatdemo files into "
                     "mods/offline_battle_demos/ and click 'Import & Train All Demos'.");
    ex->end_child(ui->user);

    ex->same_line_ex(ui->user, 0.0f, gap);
    ex->set_cursor_y(ui->user, start_y);
    ex->begin_child(ui->user, "##train_right", right_w, body_h, false);

    auto stat_row = [&](const char* label, const char* value) {
        ui->text_colored(ui->user, kMuted.r, kMuted.g, kMuted.b, 1.0f, label);
        ex->same_line_ex(ui->user, 175.0f, 0.0f);
        ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, value);
    };

    ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, "Model Summary");
    ui->separator(ui->user);
    ex->dummy(ui->user, 1.0f, 4.0f);

    char val[96];
    stat_row("Active AI Source", imit.using_builtin_model() ? "Bundled Official" : "Custom Local");
    std::snprintf(val, sizeof(val), "%u", imit.local_recorded_matches());
    stat_row("Your Recorded Games", val);
    std::snprintf(val, sizeof(val), "%u", snap.matches_recorded);
    stat_row("Model Matches", val);
    std::snprintf(val, sizeof(val), "%u", snap.total_samples);
    stat_row("Total Samples", val);
    std::snprintf(val, sizeof(val), "%u", imit.loaded_demo_file_count());
    stat_row("Demo Files", val);
    std::snprintf(val, sizeof(val), "%d / 16", stages_covered);
    stat_row("Stages Covered", val);
    std::snprintf(val, sizeof(val), "%.1f%%", static_cast<double>(snap.train_accuracy) * 100.0);
    stat_row("Policy Accuracy", val);

    ex->dummy(ui->user, 1.0f, 12.0f);
    ui->text_colored(ui->user, kWhite.r, kWhite.g, kWhite.b, 1.0f, "Learned Playstyle");
    ui->separator(ui->user);
    ex->dummy(ui->user, 1.0f, 4.0f);

    std::snprintf(val, sizeof(val), "%.0f%%", static_cast<double>(snap.learned_swim_rate) * 100.0);
    stat_row("Squid Swim Rate", val);
    std::snprintf(val, sizeof(val), "%.0f%%", static_cast<double>(snap.learned_paint_on_friendly_rate) * 100.0);
    stat_row("Overpaint Rate", val);
    std::snprintf(val, sizeof(val), "%.0f%%", static_cast<double>(snap.learned_refill_ink_thresh) * 100.0);
    stat_row("Ink Refill", val);
    std::snprintf(val, sizeof(val), "%.0f dmg", static_cast<double>(snap.learned_retreat_damage_thresh));
    stat_row("Retreat Cutoff", val);
    std::snprintf(val, sizeof(val), "%.2f", static_cast<double>(snap.learned_flank_width));
    stat_row("Flank Width", val);
    std::snprintf(val, sizeof(val), "%.2fx", static_cast<double>(snap.learned_aggression));
    stat_row("Aggression", val);

    ex->end_child(ui->user);

    ex->dummy(ui->user, 1.0f, 6.0f);
    if (splat_secondary_button(ui, ex, "Back", 150.0f, 40.0f)) {
        switch_screen(MenuScreen::Main);
    }
    return SPLATMOD_MENU_STAY;
}

} // namespace

int draw_page(const SplatModUi* ui, void* user) {
    if (!ui || !user) return SPLATMOD_MENU_STAY;
    auto* mgr = static_cast<ModConfigManager*>(user);
    constexpr uint32_t kMinUiExSize =
        static_cast<uint32_t>(offsetof(SplatModUiEx, stage_card) + sizeof(SplatModUiEx::stage_card));
    const SplatModUiEx* ex = (ui->ex && ui->ex->struct_size >= kMinUiExSize) ? ui->ex : nullptr;
    if (!ex) {
        ui->text_colored(ui->user, 1.0f, 0.35f, 0.35f, 1.0f, "Host UI extension missing.");
        if (ui->button(ui->user, "Close", 220.0f)) return SPLATMOD_MENU_CLOSE;
        return SPLATMOD_MENU_STAY;
    }

    StagePreviewCache::instance().ensure_uploaded(ui);

    // If menu was closed & reopened after >= 0.25s, always land cleanly on Screen 1
    const double now = ex->get_time(ui->user);
    if (now - s_last_draw_time > 0.25) {
        switch_screen(MenuScreen::Main);
    }
    s_last_draw_time = now;

    if (ex->consume_back_pressed(ui->user)) {
        if (s_screen != MenuScreen::Main) {
            switch_screen(MenuScreen::Main);
        } else {
            return SPLATMOD_MENU_CLOSE;
        }
    }

    float avail_w = 1040.0f;
    float avail_h = 640.0f;
    ex->get_avail_size(ui->user, &avail_w, &avail_h);

    const OfflineBattleConfig cfg = mgr->get_config();
    ex->push_style_var_f(ui->user, SPLATMOD_VAR_FRAME_ROUNDING, 4.0f);
    ex->push_style_var_f(ui->user, SPLATMOD_VAR_CHILD_ROUNDING, 4.0f);
    ex->push_style_var_f(ui->user, SPLATMOD_VAR_FRAME_BORDER_SIZE, 0.0f);
    ex->push_style_color(ui->user, SPLATMOD_COL_FRAME_BG, 0.11f, 0.11f, 0.14f, 0.95f);
    ex->push_style_color(ui->user, SPLATMOD_COL_CHILD_BG, 0.0f, 0.0f, 0.0f, 0.0f);
    ex->push_style_color(ui->user, SPLATMOD_COL_BORDER, 0.22f, 0.23f, 0.27f, 0.55f);

    draw_splat_background(ui, ex, avail_w, avail_h);

    int res = SPLATMOD_MENU_STAY;
    switch (s_screen) {
    case MenuScreen::Main: res = draw_main_screen(ui, ex, mgr, cfg, avail_w, avail_h); break;
    case MenuScreen::BattleMode: res = draw_mode_screen(ui, ex, mgr, cfg, avail_w, avail_h); break;
    case MenuScreen::BotDifficulty: res = draw_difficulty_screen(ui, ex, mgr, cfg, avail_w, avail_h); break;
    case MenuScreen::StageSelect: res = draw_stage_screen(ui, ex, mgr, cfg, avail_w, avail_h); break;
    case MenuScreen::Confirm: res = draw_confirm_screen(ui, ex, mgr, cfg, avail_w, avail_h); break;
    case MenuScreen::MatchOptions: res = draw_match_options_screen(ui, ex, mgr, cfg, avail_w, avail_h); break;
    case MenuScreen::MatchStats: res = draw_match_stats_screen(ui, ex, mgr, cfg, avail_w, avail_h); break;
    case MenuScreen::AiTraining: res = draw_ai_training_screen(ui, ex, mgr, cfg, avail_w, avail_h); break;
    }

    ex->pop_style_color(ui->user, 3);
    ex->pop_style_var(ui->user, 3);
    return res;
}

const char* status_text(void* user) {
    auto* mgr = static_cast<ModConfigManager*>(user);
    if (!mgr) return "";
    static char status_buf[96];
    const auto cfg = mgr->get_config();
    if (mgr->is_match_active()) {
        std::snprintf(status_buf, sizeof(status_buf), "In Battle (%s)", difficulty_name(cfg.difficulty));
    } else {
        std::snprintf(status_buf, sizeof(status_buf), "%s  %s", rule_name(cfg.rule), difficulty_name(cfg.difficulty));
    }
    return status_buf;
}

} // namespace offline_battle::offline_menu_ui
