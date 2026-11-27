#pragma once

#include "splat_mod_api.h"

namespace offline_battle {

class ModConfigManager;

namespace offline_menu_ui {

/** Renders the multi-screen Splatoon-styled Offline Battle setup, options, and scoreboard flow. */
int draw_page(const SplatModUi* ui, void* user);

/** Returns concise live status label shown next to Offline Battle in the Mods list. */
const char* status_text(void* user);

} // namespace offline_menu_ui

} // namespace offline_battle
