#include "splat_mod_api.h"

#include <cstddef>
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
SplatModMenuPageCallback g_menu_draw = nullptr;
SplatModMenuStatusCallback g_menu_status = nullptr;
void* g_menu_user = nullptr;
int g_fallback_text_calls = 0;
int g_ex_draw_calls = 0;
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

SplatModHookHandle mock_add_menu_page(const char* /*title*/, SplatModMenuPageCallback draw,
                                      SplatModMenuStatusCallback status, void* user) {
    ++g_active_menus;
    g_menu_draw = draw;
    g_menu_status = status;
    g_menu_user = user;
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

void mock_ui_text(void* /*user*/, const char* /*text*/) {}
void mock_ui_text_colored(void* /*user*/, float /*r*/, float /*g*/, float /*b*/, float /*a*/, const char* /*text*/) {
    ++g_fallback_text_calls;
}
void mock_ui_text_wrapped(void* /*user*/, const char* /*text*/) {}
void mock_ui_separator(void* /*user*/) {}
void mock_ui_separator_text(void* /*user*/, const char* /*label*/) {}
void mock_ui_spacing(void* /*user*/) {}
void mock_ui_same_line(void* /*user*/) {}
bool mock_ui_button(void* /*user*/, const char* /*label*/, float /*width*/) {
    return false;
}
bool mock_ui_checkbox(void* /*user*/, const char* /*label*/, bool* /*value*/) {
    return false;
}
bool mock_ui_slider_int(void* /*user*/, const char* /*label*/, int* /*value*/, int /*min_val*/, int /*max_val*/,
                        const char* /*format*/) {
    return false;
}
bool mock_ui_input_text(void* /*user*/, const char* /*label*/, const char* /*hint*/, char* /*buf*/,
                        size_t /*buf_size*/) {
    return false;
}
void mock_ui_begin_disabled(void* /*user*/, bool /*disabled*/) {}
void mock_ui_end_disabled(void* /*user*/) {}
void mock_ui_set_clipboard_text(void* /*user*/, const char* /*text*/) {}

uint64_t mock_ex_texture_epoch(void* /*user*/) {
    return 1u;
}
uint64_t mock_ex_create_rgba_texture(void* /*user*/, const uint8_t* /*rgba*/, uint32_t /*w*/, uint32_t /*h*/) {
    return 0u;
}
void mock_ex_destroy_texture(void* /*user*/, uint64_t /*tex_id*/) {}
bool mock_ex_detile_gx2_mip0(void* /*user*/, uint32_t /*w_elem*/, uint32_t /*h_elem*/, uint32_t /*pitch_elem*/,
                             uint32_t /*bpe*/, uint32_t /*tile_mode*/, uint32_t /*swizzle*/,
                             const uint8_t* /*tiled*/, size_t /*tiled_size*/, uint8_t* /*out*/) {
    return false;
}
void mock_ex_get_viewport_size(void* /*user*/, float* out_w, float* out_h) {
    if (out_w) *out_w = 1280.0f;
    if (out_h) *out_h = 720.0f;
}
void mock_ex_get_avail_size(void* /*user*/, float* out_w, float* out_h) {
    if (out_w) *out_w = 1040.0f;
    if (out_h) *out_h = 640.0f;
}
double mock_ex_get_time(void* /*user*/) {
    return 100.0;
}
bool mock_ex_consume_back_pressed(void* /*user*/) {
    return false;
}
void mock_ex_set_font_scale(void* /*user*/, float /*scale*/) {}
void mock_ex_push_style_color(void* /*user*/, int /*col_id*/, float /*r*/, float /*g*/, float /*b*/, float /*a*/) {}
void mock_ex_pop_style_color(void* /*user*/, int /*count*/) {}
void mock_ex_push_style_var_f(void* /*user*/, int /*var_id*/, float /*val*/) {}
void mock_ex_push_style_var_v2(void* /*user*/, int /*var_id*/, float /*x*/, float /*y*/) {}
void mock_ex_pop_style_var(void* /*user*/, int /*count*/) {}
bool mock_ex_begin_child(void* /*user*/, const char* /*id*/, float /*w*/, float /*h*/, bool /*border*/) {
    return true;
}
void mock_ex_end_child(void* /*user*/) {}
void mock_ex_same_line_ex(void* /*user*/, float /*offset_x*/, float /*spacing*/) {}
void mock_ex_dummy(void* /*user*/, float /*w*/, float /*h*/) {}
void mock_ex_set_cursor_x(void* /*user*/, float /*x*/) {}
void mock_ex_set_cursor_y(void* /*user*/, float /*y*/) {}
float mock_ex_get_cursor_x(void* /*user*/) {
    return 0.0f;
}
float mock_ex_get_cursor_y(void* /*user*/) {
    return 0.0f;
}
void mock_ex_set_focus_here(void* /*user*/) {}
bool mock_ex_button_ex(void* /*user*/, const char* /*label*/, float /*w*/, float /*h*/) {
    return false;
}
void mock_ex_image_rounded(void* /*user*/, uint64_t /*tex_id*/, float /*w*/, float /*h*/, float /*rounding*/,
                           float /*border_r*/, float /*border_g*/, float /*border_b*/, float /*border_a*/) {}
void mock_ex_draw_rect_filled(void* /*user*/, float /*x*/, float /*y*/, float /*w*/, float /*h*/, float /*r*/,
                              float /*g*/, float /*b*/, float /*a*/, float /*rounding*/) {
    ++g_ex_draw_calls;
}
bool mock_ex_stage_card(void* /*user*/, const char* /*id*/, uint64_t /*tex_id*/, const char* /*title*/,
                        const char* /*badge*/, bool /*selected*/, float /*w*/, float /*h*/, float /*accent_r*/,
                        float /*accent_g*/, float /*accent_b*/) {
    return false;
}
bool mock_ex_option_card(void* /*user*/, const char* /*id*/, const char* /*title*/, const char* /*subtitle*/,
                         const char* /*badge*/, bool /*selected*/, float /*w*/, float /*h*/, float /*accent_r*/,
                         float /*accent_g*/, float /*accent_b*/) {
    return false;
}
void mock_ex_text_centered(void* /*user*/, float /*width*/, float /*r*/, float /*g*/, float /*b*/, float /*a*/,
                           const char* /*text*/) {}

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
    REQUIRE(g_menu_draw != nullptr);
    REQUIRE(g_menu_status != nullptr);
    REQUIRE(g_menu_status(g_menu_user) != nullptr);

    SplatModUiEx ui_ex{};
    ui_ex.struct_size = sizeof(SplatModUiEx);
    ui_ex.texture_epoch = &mock_ex_texture_epoch;
    ui_ex.create_rgba_texture = &mock_ex_create_rgba_texture;
    ui_ex.destroy_texture = &mock_ex_destroy_texture;
    ui_ex.detile_gx2_mip0 = &mock_ex_detile_gx2_mip0;
    ui_ex.get_viewport_size = &mock_ex_get_viewport_size;
    ui_ex.get_avail_size = &mock_ex_get_avail_size;
    ui_ex.get_time = &mock_ex_get_time;
    ui_ex.consume_back_pressed = &mock_ex_consume_back_pressed;
    ui_ex.set_font_scale = &mock_ex_set_font_scale;
    ui_ex.push_style_color = &mock_ex_push_style_color;
    ui_ex.pop_style_color = &mock_ex_pop_style_color;
    ui_ex.push_style_var_f = &mock_ex_push_style_var_f;
    ui_ex.push_style_var_v2 = &mock_ex_push_style_var_v2;
    ui_ex.pop_style_var = &mock_ex_pop_style_var;
    ui_ex.begin_child = &mock_ex_begin_child;
    ui_ex.end_child = &mock_ex_end_child;
    ui_ex.same_line_ex = &mock_ex_same_line_ex;
    ui_ex.dummy = &mock_ex_dummy;
    ui_ex.set_cursor_x = &mock_ex_set_cursor_x;
    ui_ex.set_cursor_y = &mock_ex_set_cursor_y;
    ui_ex.get_cursor_x = &mock_ex_get_cursor_x;
    ui_ex.get_cursor_y = &mock_ex_get_cursor_y;
    ui_ex.set_focus_here = &mock_ex_set_focus_here;
    ui_ex.button_ex = &mock_ex_button_ex;
    ui_ex.image_rounded = &mock_ex_image_rounded;
    ui_ex.draw_rect_filled = &mock_ex_draw_rect_filled;
    ui_ex.stage_card = &mock_ex_stage_card;
    ui_ex.option_card = &mock_ex_option_card;
    ui_ex.text_centered = &mock_ex_text_centered;

    SplatModUi ui{};
    ui.text = &mock_ui_text;
    ui.text_colored = &mock_ui_text_colored;
    ui.text_wrapped = &mock_ui_text_wrapped;
    ui.separator = &mock_ui_separator;
    ui.separator_text = &mock_ui_separator_text;
    ui.spacing = &mock_ui_spacing;
    ui.same_line = &mock_ui_same_line;
    ui.button = &mock_ui_button;
    ui.checkbox = &mock_ui_checkbox;
    ui.slider_int = &mock_ui_slider_int;
    ui.input_text = &mock_ui_input_text;
    ui.begin_disabled = &mock_ui_begin_disabled;
    ui.end_disabled = &mock_ui_end_disabled;
    ui.set_clipboard_text = &mock_ui_set_clipboard_text;

    // 1. Missing SplatModUiEx falls back gracefully without crashing
    g_fallback_text_calls = 0;
    g_ex_draw_calls = 0;
    ui.ex = nullptr;
    REQUIRE(g_menu_draw(&ui, g_menu_user) == SPLATMOD_MENU_STAY);
    REQUIRE(g_fallback_text_calls > 0);
    REQUIRE(g_ex_draw_calls == 0);

    // 2. Undersized SplatModUiEx (missing required stage_card callback) falls back safely
    g_fallback_text_calls = 0;
    g_ex_draw_calls = 0;
    ui_ex.struct_size = static_cast<uint32_t>(offsetof(SplatModUiEx, stage_card));
    ui.ex = &ui_ex;
    REQUIRE(g_menu_draw(&ui, g_menu_user) == SPLATMOD_MENU_STAY);
    REQUIRE(g_fallback_text_calls > 0);
    REQUIRE(g_ex_draw_calls == 0);

    // 3. Forward-compatible larger SplatModUiEx (future host callbacks appended) renders via ex path
    g_fallback_text_calls = 0;
    g_ex_draw_calls = 0;
    ui_ex.struct_size = static_cast<uint32_t>(sizeof(SplatModUiEx) + 64u);
    REQUIRE(g_menu_draw(&ui, g_menu_user) == SPLATMOD_MENU_STAY);
    REQUIRE(g_ex_draw_calls > 0);

    // Invoke registered PlayerCalcHook against safe mock CPU state (verifies non-crash when match inactive)
    CPUState cpu{};
    cpu.mem = g_fake_arena.data();
    cpu.r[1] = 0x10800000u;
    cpu.r[3] = 0x10900000u;
    bool has_wait_finish_hook = false;
    bool has_vpad_capture_hook = false;
    for (const auto& rec : g_hooks) {
        if (rec.guest_addr == 0x027546DCu && rec.active) {
            has_wait_finish_hook = true;
        }
        if (rec.guest_addr == 0x02DD35C8u && rec.active) {
            has_vpad_capture_hook = true;
        }
        if (rec.guest_addr == 0x02641C1Cu && rec.cb) {
            rec.cb(&cpu, rec.guest_addr);
        }
    }
    REQUIRE(has_wait_finish_hook);
    REQUIRE(has_vpad_capture_hook);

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
