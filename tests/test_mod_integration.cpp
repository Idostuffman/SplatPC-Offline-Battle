#include "splat_mod_api.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define REQUIRE(cond)                                                                                                  \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond);                                  \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (0)

namespace {

struct HookRecord {
    uint64_t handle = 0;
    uint32_t guest_addr = 0;
    SplatModGuestHook cb = nullptr;
    SplatModGuestOrig* out_orig = nullptr;
    bool active = false;
};

std::vector<HookRecord> g_hooks;
uint64_t g_next_handle = 1;
uint64_t g_active_menus = 0;
uint64_t g_active_vpad = 0;
uint64_t g_opened_menu_page = 0;
std::vector<uint8_t> g_fake_arena; // Initialized in main() as a 512 MiB dummy guest buffer

void mock_log(SplatModLogLevel /*level*/, const char* /*tag*/, const char* /*fmt*/, ...) {}

const char* mock_mods_dir() {
    return ".";
}

SplatModHookHandle mock_hook_guest(uint32_t guest_addr, SplatModGuestHook hook, SplatModGuestOrig* out_orig,
                                   unsigned int /*priority*/) {
    const uint64_t h = g_next_handle++;
    if (out_orig) *out_orig = nullptr;
    g_hooks.push_back({h, guest_addr, hook, out_orig, true});
    return h;
}

bool mock_unhook_guest(SplatModHookHandle handle) {
    for (auto& rec : g_hooks) {
        if (rec.handle == handle && rec.active) {
            rec.active = false;
            return true;
        }
    }
    return false;
}

bool mock_call_guest(CPUState* /*cpu*/, uint32_t /*guest_addr*/, const uint32_t* /*args*/, uint32_t /*arg_count*/,
                     uint32_t* out_r3) {
    if (out_r3) *out_r3 = 0u;
    return true;
}

int mock_active_scene_type(uint8_t* /*mem*/, int* out_scene_id) {
    if (out_scene_id) *out_scene_id = 0;
    return 3;
}

bool mock_memory_accessible(const uint8_t* mem, uint32_t addr, uint64_t size) {
    return mem == g_fake_arena.data() && (uint64_t(addr) + size) <= g_fake_arena.size();
}

void mock_write_memory(uint8_t* mem, uint32_t addr, const void* bytes, uint32_t size) {
    if (mock_memory_accessible(mem, addr, size)) {
        std::memcpy(mem + addr, bytes, size);
    }
}

SplatModHookHandle mock_add_menu_page(const char* /*title*/, SplatModMenuPageCallback /*draw*/,
                                      SplatModMenuStatusCallback /*status*/, void* /*user*/) {
    ++g_active_menus;
    return 10000u + g_next_handle++;
}

SplatModHookHandle mock_add_vpad_hook(SplatModVpadCallback /*cb*/, void* /*user*/) {
    ++g_active_vpad;
    return 20000u + g_next_handle++;
}

bool mock_unhook_extension(SplatModHookHandle handle) {
    if (handle >= 20000u) {
        if (g_active_vpad > 0) --g_active_vpad;
        return true;
    }
    if (handle >= 10000u) {
        if (g_active_menus > 0) --g_active_menus;
        return true;
    }
    return false;
}

void mock_open_menu_page(SplatModHookHandle page_handle) {
    g_opened_menu_page = page_handle;
}

void mock_close_menu() {
    g_opened_menu_page = 0;
}

} // namespace

int main(int argc, char** argv) {
    REQUIRE(argc >= 2);
    g_fake_arena.assign(0x20000000u, 0u);
    const char* dll_path = argv[1];

#if defined(_WIN32)
    HMODULE mod = LoadLibraryA(dll_path);
    REQUIRE(mod != nullptr);
    auto fn_info = reinterpret_cast<SplatModInfoFn>(GetProcAddress(mod, "splatmod_info"));
    auto fn_init = reinterpret_cast<SplatModInitFn>(GetProcAddress(mod, "splatmod_init"));
    auto fn_shutdown = reinterpret_cast<SplatModShutdownFn>(GetProcAddress(mod, "splatmod_shutdown"));
#else
    void* mod = dlopen(dll_path, RTLD_NOW);
    REQUIRE(mod != nullptr);
    auto fn_info = reinterpret_cast<SplatModInfoFn>(dlsym(mod, "splatmod_info"));
    auto fn_init = reinterpret_cast<SplatModInitFn>(dlsym(mod, "splatmod_init"));
    auto fn_shutdown = reinterpret_cast<SplatModShutdownFn>(dlsym(mod, "splatmod_shutdown"));
#endif

    REQUIRE(fn_info != nullptr);
    REQUIRE(fn_init != nullptr);
    REQUIRE(fn_shutdown != nullptr);

    const SplatModInfo* info = fn_info();
    REQUIRE(info != nullptr);
    REQUIRE(info->abi_version == SPLATMOD_ABI_VERSION);
    REQUIRE(std::string(info->id) == "offline_battle");

    SplatModHost host{};
    host.abi_version = SPLATMOD_ABI_VERSION;
    host.struct_size = sizeof(SplatModHost);
    host.game_revision = 288u;
    host.log = &mock_log;
    host.mods_dir = &mock_mods_dir;
    host.hook_guest = &mock_hook_guest;
    host.unhook_guest = &mock_unhook_guest;
    host.call_guest = &mock_call_guest;
    host.active_scene_type = &mock_active_scene_type;
    host.memory_accessible = &mock_memory_accessible;
    host.write_memory = &mock_write_memory;
    host.add_menu_page = &mock_add_menu_page;
    host.add_vpad_hook = &mock_add_vpad_hook;
    host.unhook_extension = &mock_unhook_extension;
    host.open_menu_page = &mock_open_menu_page;
    host.close_menu = &mock_close_menu;

    REQUIRE(fn_init(&host));
    REQUIRE(g_hooks.size() >= 10);
    REQUIRE(g_active_vpad == 1);

    // Invoke registered PlayerCalcHook against safe mock CPU state (verifies non-crash when match inactive)
    CPUState cpu{};
    cpu.mem = g_fake_arena.data();
    cpu.r[1] = 0x10800000u;
    cpu.r[3] = 0x10900000u;
    for (const auto& rec : g_hooks) {
        if (rec.guest_addr == 0x02641C1Cu && rec.cb) {
            rec.cb(&cpu, rec.guest_addr);
        }
    }

    fn_shutdown();

    int active_remaining = 0;
    for (const auto& rec : g_hooks) {
        if (rec.active) ++active_remaining;
    }
    REQUIRE(active_remaining == 0);
    REQUIRE(g_active_vpad == 0);
    REQUIRE(g_active_menus == 0);

#if defined(_WIN32)
    FreeLibrary(mod);
#else
    dlclose(mod);
#endif

    std::printf("Mod integration test passed (%zu hooks cleanly installed and unhooked)!\n", g_hooks.size());
    return 0;
}
