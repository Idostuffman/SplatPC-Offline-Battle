#pragma once

#include "splat_mod_api.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>

namespace offline_battle::guest {

inline const SplatModHost* g_host = nullptr;

inline bool mem_ok(const uint8_t* mem, uint32_t addr, uint64_t size) {
    return mem && addr != 0 && g_host && g_host->memory_accessible && g_host->memory_accessible(mem, addr, size);
}

inline uint8_t read8(const uint8_t* mem, uint32_t addr, uint8_t fallback = 0) {
    return mem_ok(mem, addr, 1) ? splatmod_read8(mem, addr) : fallback;
}

inline uint16_t read16(const uint8_t* mem, uint32_t addr, uint16_t fallback = 0) {
    return mem_ok(mem, addr, 2) ? splatmod_read16(mem, addr) : fallback;
}

inline uint32_t read32(const uint8_t* mem, uint32_t addr, uint32_t fallback = 0) {
    return mem_ok(mem, addr, 4) ? splatmod_read32(mem, addr) : fallback;
}

inline float read_f32(const uint8_t* mem, uint32_t addr, float fallback = 0.0f) {
    return mem_ok(mem, addr, 4) ? splatmod_read_f32(mem, addr) : fallback;
}

inline bool write8(uint8_t* mem, uint32_t addr, uint8_t v) {
    if (!mem_ok(mem, addr, 1)) return false;
    splatmod_write8(mem, addr, v);
    return true;
}

inline bool write16(uint8_t* mem, uint32_t addr, uint16_t v) {
    if (!mem_ok(mem, addr, 2)) return false;
    splatmod_write16(mem, addr, v);
    return true;
}

inline bool write32(uint8_t* mem, uint32_t addr, uint32_t v) {
    if (!mem_ok(mem, addr, 4)) return false;
    splatmod_write32(mem, addr, v);
    return true;
}

inline bool write_f32(uint8_t* mem, uint32_t addr, float v) {
    if (!mem_ok(mem, addr, 4)) return false;
    splatmod_write_f32(mem, addr, v);
    return true;
}

inline std::string read_cstr(const uint8_t* mem, uint32_t addr, uint32_t max_len = 96) {
    std::string out;
    if (!addr || !mem) return out;
    for (uint32_t i = 0; i < max_len && mem_ok(mem, addr + i, 1); ++i) {
        const char c = static_cast<char>(splatmod_read8(mem, addr + i));
        if (!c) break;
        out += c;
    }
    return out;
}

inline int active_scene_type(uint8_t* mem, int* out_id = nullptr) {
    if (!g_host || !g_host->active_scene_type || !mem) return -1;
    return g_host->active_scene_type(mem, out_id);
}

inline bool call_guest_with_frame(CPUState* cpu, uint32_t fn_addr, std::initializer_list<uint32_t> args,
                                  uint32_t* out_r3 = nullptr) {
    if (!cpu || !g_host || !g_host->call_guest || !cpu->mem) return false;
    const uint32_t sp = (cpu->r[1] - 0x40u) & ~0xFu;
    if (!mem_ok(cpu->mem, sp, 0x40u)) return false;

    const CPUState saved = *cpu;
    splatmod_write32(cpu->mem, sp, saved.r[1]);
    cpu->r[1] = sp;

    uint32_t arg_buf[8]{};
    uint32_t count = 0;
    for (uint32_t a : args) {
        if (count < 8u) arg_buf[count++] = a;
    }
    uint32_t ret = 0;
    const bool ok = g_host->call_guest(cpu, fn_addr, arg_buf, count, &ret);
    *cpu = saved;
    if (ok && out_r3) *out_r3 = ret;
    return ok;
}

// Writes UTF-16BE string into fixed-capacity guest buffer (returns chars written).
inline uint16_t write_utf16_be(uint8_t* mem, uint32_t addr, uint16_t cap_u16, std::string_view ascii) {
    if (!mem || !addr || cap_u16 == 0 || !mem_ok(mem, addr, uint64_t(cap_u16) * 2u)) return 0;
    uint16_t n = 0;
    const uint16_t max_chars = static_cast<uint16_t>(cap_u16 - 1u);
    for (; n < ascii.size() && n < max_chars; ++n) {
        const uint16_t ch = static_cast<uint8_t>(ascii[n]);
        splatmod_write16(mem, addr + uint32_t(n) * 2u, ch);
    }
    splatmod_write16(mem, addr + uint32_t(n) * 2u, 0u);
    return n;
}

// Checks nw::lyt::Pane name (+0x80 ASCII, up to 24 bytes).
inline bool pane_named(const uint8_t* mem, uint32_t pane, std::string_view name) {
    if (!mem_ok(mem, pane + 0x80u, 24u) || name.size() >= 24u) return false;
    for (size_t i = 0; i <= name.size(); ++i) {
        const char expected = (i < name.size()) ? name[i] : '\0';
        const char actual = static_cast<char>(splatmod_read8(mem, pane + 0x80u + uint32_t(i)));
        if (actual != expected) return false;
    }
    return true;
}

// Searches nw::lyt::Pane hierarchy safely.
inline uint32_t find_pane(const uint8_t* mem, uint32_t pane, std::string_view name, int depth = 0) {
    if (!pane || depth > 16 || !mem_ok(mem, pane, 0xD8u)) return 0;
    if (pane_named(mem, pane, name)) return pane;
    const uint32_t end = pane + 0x14u;
    uint32_t guard = 0;
    for (uint32_t child = read32(mem, end); child && child != end && guard < 256u;
         child = read32(mem, child), ++guard) {
        if (const uint32_t found = find_pane(mem, child, name, depth + 1)) return found;
    }
    return 0;
}

inline void set_pane_visible(uint8_t* mem, uint32_t pane, bool visible) {
    if (!mem_ok(mem, pane + 0x44u, 1u)) return;
    const uint8_t flags = splatmod_read8(mem, pane + 0x44u);
    splatmod_write8(mem, pane + 0x44u, static_cast<uint8_t>((flags & ~1u) | (visible ? 1u : 0u)));
}

inline bool set_textbox_ascii(uint8_t* mem, uint32_t textbox, std::string_view text) {
    if (!textbox || !mem_ok(mem, textbox, 0xD4u)) return false;
    const uint32_t buf = splatmod_read32(mem, textbox + 0xA4u);
    const uint16_t cap = splatmod_read16(mem, textbox + 0xCCu);
    if (!buf || cap < 2u) return false;
    const uint16_t written = write_utf16_be(mem, buf, cap, text);
    splatmod_write16(mem, textbox + 0xCEu, written);
    const uint8_t d0 = splatmod_read8(mem, textbox + 0xD0u);
    splatmod_write8(mem, textbox + 0xD0u, static_cast<uint8_t>(d0 | 0x20u));
    return true;
}

} // namespace offline_battle::guest
