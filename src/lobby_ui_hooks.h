#pragma once

#include "splat_mod_api.h"

namespace offline_battle::lobby_ui {

/** Installs Plaza offline entry & native Lobby Offline Battle menu hooks. */
void install(const SplatModHost* host);

/** Uninstalls Plaza & Lobby UI hooks cleanly. */
void uninstall(const SplatModHost* host);

} // namespace offline_battle::lobby_ui
