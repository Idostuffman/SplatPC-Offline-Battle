#include "gambit_addrs.h"
#include "guest_mem.h"
#include "lobby_ui_hooks.h"
#include "mod_config.h"
#include "splat_mod_api.h"
#include "vs_offline_hooks.h"

#include <cstdio>

namespace {

SplatModHookHandle g_vpad_hook = 0;

constexpr SplatModInfo kModInfo = {
    SPLATMOD_ABI_VERSION, "offline_battle", "Offline Battle (AI 4v4)", "1.0.0", "SplatPC Community",
};

void vpad_callback(uint8_t* mem, void* /*user*/) {
    offline_battle::vs_offline::on_human_vpad_frame(mem);
}

} // namespace

SPLATMOD_EXPORT const SplatModInfo* splatmod_info(void) {
    return &kModInfo;
}

SPLATMOD_EXPORT bool splatmod_init(const SplatModHost* host) {
    if (!host || host->abi_version != SPLATMOD_ABI_VERSION) {
        return false;
    }

    offline_battle::guest::g_host = host;
    offline_battle::ModConfigManager::instance().init(host);
    offline_battle::lobby_ui::install(host);
    offline_battle::vs_offline::install(host);

    if (host->add_vpad_hook) {
        g_vpad_hook = host->add_vpad_hook(&vpad_callback, nullptr);
    }

    if (host->log) {
        host->log(SPLATMOD_LOG_INFO, "offline_battle", "Initialized Offline Battle v1.0.0 (rev=%u)\n",
                  host->game_revision);
    }
    if (offline_battle::ModConfigManager::instance().telemetry_log_enabled()) {
        std::fprintf(stderr, "[offline_battle] Initialized Offline Battle v1.0.0 (rev=%u)\n", host->game_revision);
        std::fflush(stderr);
    }
    return true;
}

SPLATMOD_EXPORT void splatmod_shutdown(void) {
    const SplatModHost* host = offline_battle::guest::g_host;
    if (host) {
        if (g_vpad_hook && host->unhook_extension) {
            host->unhook_extension(g_vpad_hook);
            g_vpad_hook = 0;
        }
        offline_battle::vs_offline::uninstall(host);
        offline_battle::lobby_ui::uninstall(host);
        offline_battle::ModConfigManager::instance().shutdown(host);
    }
    offline_battle::guest::g_host = nullptr;
}
