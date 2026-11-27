#include "stage_previews.h"

#include "gambit_addrs.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace offline_battle {

namespace {

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8u) | static_cast<uint16_t>(p[1]));
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24u) | (static_cast<uint32_t>(p[1]) << 16u) |
           (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
}

uint16_t read_le16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u));
}

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) | (static_cast<uint32_t>(p[2]) << 16u) |
           (static_cast<uint32_t>(p[3]) << 24u);
}

uint32_t align_up_u32(uint32_t v, uint32_t a) {
    return ((v + a - 1u) / a) * a;
}

bool read_file_bytes(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    const auto sz = f.tellg();
    if (sz <= 0 || sz > 512 * 1024 * 1024) return false;
    out.resize(static_cast<size_t>(sz));
    f.seekg(0, std::ios::beg);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

bool decompress_yaz0(const uint8_t* src, size_t len, std::vector<uint8_t>& out) {
    if (!src || len < 16u || std::memcmp(src, "Yaz0", 4) != 0) return false;
    const uint32_t uncomp_size = read_be32(src + 4u);
    if (uncomp_size == 0u || uncomp_size > 128u * 1024u * 1024u) return false;

    out.clear();
    out.reserve(uncomp_size);
    size_t pos = 16u;
    while (out.size() < uncomp_size && pos < len) {
        const uint8_t flags = src[pos++];
        for (int bit = 7; bit >= 0 && out.size() < uncomp_size && pos < len; --bit) {
            if ((flags >> bit) & 1u) {
                out.push_back(src[pos++]);
            } else {
                if (pos + 2u > len) return false;
                const uint8_t b1 = src[pos++];
                const uint8_t b2 = src[pos++];
                const uint32_t dist = (static_cast<uint32_t>(b1 & 0x0Fu) << 8u) | b2;
                if (dist + 1u > out.size()) return false;
                size_t copy_pos = out.size() - (dist + 1u);
                uint32_t count = (static_cast<uint32_t>(b1) >> 4u) + 2u;
                if ((b1 >> 4u) == 0u) {
                    if (pos >= len) return false;
                    count = static_cast<uint32_t>(src[pos++]) + 0x12u;
                }
                for (uint32_t c = 0; c < count && out.size() < uncomp_size; ++c) {
                    out.push_back(out[copy_pos++]);
                }
            }
        }
    }
    return out.size() == uncomp_size;
}

struct SarcSpan {
    std::string name;
    const uint8_t* data = nullptr;
    size_t size = 0;
};

bool parse_sarc(const uint8_t* buf, size_t len, std::vector<SarcSpan>& out) {
    out.clear();
    if (!buf || len < 0x20u || std::memcmp(buf, "SARC", 4) != 0) return false;
    if (read_be16(buf + 0x06u) != 0xFEFFu) return false;
    const uint32_t data_off = read_be32(buf + 0x0Cu);
    if (data_off > len || std::memcmp(buf + 0x14u, "SFAT", 4) != 0) return false;
    const uint16_t node_count = read_be16(buf + 0x1Au);
    const size_t sfnt_off = 0x20u + static_cast<size_t>(node_count) * 16u;
    if (sfnt_off + 8u > len || std::memcmp(buf + sfnt_off, "SFNT", 4) != 0) return false;
    const size_t str_base = sfnt_off + 8u;

    out.reserve(node_count);
    for (uint16_t i = 0; i < node_count; ++i) {
        const uint8_t* e = buf + 0x20u + static_cast<size_t>(i) * 16u;
        const uint32_t attrs = read_be32(e + 4u);
        const uint32_t sstart = read_be32(e + 8u);
        const uint32_t send = read_be32(e + 12u);
        if (send < sstart || static_cast<size_t>(data_off) + send > len) continue;
        const size_t noff = str_base + static_cast<size_t>(attrs & 0x00FFFFFFu) * 4u;
        if (noff >= len) continue;
        size_t nend = noff;
        while (nend < len && buf[nend] != 0u) ++nend;
        SarcSpan sp{};
        sp.name.assign(reinterpret_cast<const char*>(buf + noff), nend - noff);
        sp.data = buf + data_off + sstart;
        sp.size = static_cast<size_t>(send - sstart);
        out.push_back(std::move(sp));
    }
    return !out.empty();
}

void unpack_rgb565(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b) {
    const uint32_t r5 = (c >> 11u) & 0x1Fu;
    const uint32_t g6 = (c >> 5u) & 0x3Fu;
    const uint32_t b5 = c & 0x1Fu;
    r = static_cast<uint8_t>((r5 << 3u) | (r5 >> 2u));
    g = static_cast<uint8_t>((g6 << 2u) | (g6 >> 4u));
    b = static_cast<uint8_t>((b5 << 3u) | (b5 >> 2u));
}

void decode_bc4_block(const uint8_t* blk, uint8_t out16[16]) {
    const uint8_t a0 = blk[0];
    const uint8_t a1 = blk[1];
    uint64_t bits = 0;
    for (int k = 0; k < 6; ++k) {
        bits |= static_cast<uint64_t>(blk[2 + k]) << (8u * k);
    }
    uint8_t pal[8]{};
    pal[0] = a0;
    pal[1] = a1;
    if (a0 > a1) {
        for (int i = 1; i <= 6; ++i) {
            pal[1 + i] = static_cast<uint8_t>(((7 - i) * a0 + i * a1 + 3) / 7);
        }
    } else {
        for (int i = 1; i <= 4; ++i) {
            pal[1 + i] = static_cast<uint8_t>(((5 - i) * a0 + i * a1 + 2) / 5);
        }
        pal[6] = 0u;
        pal[7] = 255u;
    }
    for (int i = 0; i < 16; ++i) {
        out16[i] = pal[(bits >> (3u * i)) & 7u];
    }
}

void decode_bc1_block_rgba(const uint8_t* blk, uint8_t out_rgba[16][4]) {
    const uint16_t c0 = read_le16(blk + 0u);
    const uint16_t c1 = read_le16(blk + 2u);
    const uint32_t bits = read_le32(blk + 4u);

    uint8_t pal[4][4]{};
    unpack_rgb565(c0, pal[0][0], pal[0][1], pal[0][2]);
    pal[0][3] = 255u;
    unpack_rgb565(c1, pal[1][0], pal[1][1], pal[1][2]);
    pal[1][3] = 255u;

    if (c0 > c1) {
        for (int ch = 0; ch < 3; ++ch) {
            pal[2][ch] = static_cast<uint8_t>((2u * pal[0][ch] + pal[1][ch] + 1u) / 3u);
            pal[3][ch] = static_cast<uint8_t>((pal[0][ch] + 2u * pal[1][ch] + 1u) / 3u);
        }
        pal[2][3] = 255u;
        pal[3][3] = 255u;
    } else {
        for (int ch = 0; ch < 3; ++ch) {
            pal[2][ch] = static_cast<uint8_t>((pal[0][ch] + pal[1][ch]) / 2u);
            pal[3][ch] = 0u;
        }
        pal[2][3] = 255u;
        pal[3][3] = 0u;
    }

    for (int i = 0; i < 16; ++i) {
        const uint32_t idx = (bits >> (2u * i)) & 3u;
        out_rgba[i][0] = pal[idx][0];
        out_rgba[i][1] = pal[idx][1];
        out_rgba[i][2] = pal[idx][2];
        out_rgba[i][3] = pal[idx][3];
    }
}

void decode_bc1_to_rgba(const uint8_t* linear_bc1, uint32_t w, uint32_t h, std::vector<uint8_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(w) * h * 4u, 255u);
    const uint32_t bw = (w + 3u) / 4u;
    const uint32_t bh = (h + 3u) / 4u;

    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t* blk = linear_bc1 + (static_cast<size_t>(by) * bw + bx) * 8u;
            uint8_t texels[16][4]{};
            decode_bc1_block_rgba(blk, texels);
            for (uint32_t py = 0; py < 4u; ++py) {
                const uint32_t y = by * 4u + py;
                if (y >= h) continue;
                for (uint32_t px = 0; px < 4u; ++px) {
                    const uint32_t x = bx * 4u + px;
                    if (x >= w) continue;
                    const size_t ti = static_cast<size_t>(py * 4u + px);
                    uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * w + x) * 4u;
                    dst[0] = texels[ti][0];
                    dst[1] = texels[ti][1];
                    dst[2] = texels[ti][2];
                    dst[3] = texels[ti][3];
                }
            }
        }
    }
}

void decode_bc4_alpha_to_rgba(const uint8_t* linear_bc4, uint32_t w, uint32_t h, std::vector<uint8_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(w) * h * 4u, 255u);
    const uint32_t bw = (w + 3u) / 4u;
    const uint32_t bh = (h + 3u) / 4u;
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t* blk = linear_bc4 + (static_cast<size_t>(by) * bw + bx) * 8u;
            uint8_t vals[16]{};
            decode_bc4_block(blk, vals);
            for (uint32_t py = 0; py < 4u; ++py) {
                const uint32_t y = by * 4u + py;
                if (y >= h) continue;
                for (uint32_t px = 0; px < 4u; ++px) {
                    const uint32_t x = bx * 4u + px;
                    if (x >= w) continue;
                    uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * w + x) * 4u;
                    dst[0] = 255u;
                    dst[1] = 255u;
                    dst[2] = 255u;
                    dst[3] = vals[py * 4u + px];
                }
            }
        }
    }
}

void decode_bc5_la_to_rgba(const uint8_t* linear_bc5, uint32_t w, uint32_t h, std::vector<uint8_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(w) * h * 4u, 255u);
    const uint32_t bw = (w + 3u) / 4u;
    const uint32_t bh = (h + 3u) / 4u;
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t* blk = linear_bc5 + (static_cast<size_t>(by) * bw + bx) * 16u;
            uint8_t lum[16]{};
            uint8_t alp[16]{};
            decode_bc4_block(blk + 0u, lum);
            decode_bc4_block(blk + 8u, alp);
            for (uint32_t py = 0; py < 4u; ++py) {
                const uint32_t y = by * 4u + py;
                if (y >= h) continue;
                for (uint32_t px = 0; px < 4u; ++px) {
                    const uint32_t x = bx * 4u + px;
                    if (x >= w) continue;
                    const uint8_t l = lum[py * 4u + px];
                    uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * w + x) * 4u;
                    dst[0] = l;
                    dst[1] = l;
                    dst[2] = l;
                    dst[3] = alp[py * 4u + px];
                }
            }
        }
    }
}

void decode_bc3_rgba(const uint8_t* linear_bc3, uint32_t w, uint32_t h, std::vector<uint8_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(w) * h * 4u, 255u);
    const uint32_t bw = (w + 3u) / 4u;
    const uint32_t bh = (h + 3u) / 4u;
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t* blk = linear_bc3 + (static_cast<size_t>(by) * bw + bx) * 16u;
            uint8_t alp[16]{};
            uint8_t texels[16][4]{};
            decode_bc4_block(blk + 0u, alp);
            decode_bc1_block_rgba(blk + 8u, texels);
            for (uint32_t py = 0; py < 4u; ++py) {
                const uint32_t y = by * 4u + py;
                if (y >= h) continue;
                for (uint32_t px = 0; px < 4u; ++px) {
                    const uint32_t x = bx * 4u + px;
                    if (x >= w) continue;
                    const size_t ti = static_cast<size_t>(py * 4u + px);
                    uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * w + x) * 4u;
                    dst[0] = texels[ti][0];
                    dst[1] = texels[ti][1];
                    dst[2] = texels[ti][2];
                    dst[3] = alp[ti];
                }
            }
        }
    }
}

void decode_bc4_to_random_badge(const uint8_t* linear_bc4, uint32_t w, uint32_t h, std::vector<uint8_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(w) * h * 4u, 255u);
    const uint32_t bw = (w + 3u) / 4u;
    const uint32_t bh = (h + 3u) / 4u;

    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t* blk = linear_bc4 + (static_cast<size_t>(by) * bw + bx) * 8u;
            uint8_t vals[16]{};
            decode_bc4_block(blk, vals);
            for (uint32_t py = 0; py < 4u; ++py) {
                const uint32_t y = by * 4u + py;
                if (y >= h) continue;
                for (uint32_t px = 0; px < 4u; ++px) {
                    const uint32_t x = bx * 4u + px;
                    if (x >= w) continue;
                    const float alpha = static_cast<float>(vals[py * 4u + px]) / 255.0f;
                    const bool stripe = (((x + y) / 14u) & 1u) != 0u;
                    const uint8_t bg_r = stripe ? 24u : 19u;
                    const uint8_t bg_g = stripe ? 25u : 20u;
                    const uint8_t bg_b = stripe ? 30u : 25u;
                    const uint8_t fg_r = 166u;
                    const uint8_t fg_g = 228u;
                    const uint8_t fg_b = 14u;
                    uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * w + x) * 4u;
                    dst[0] = static_cast<uint8_t>(bg_r * (1.0f - alpha) + fg_r * alpha);
                    dst[1] = static_cast<uint8_t>(bg_g * (1.0f - alpha) + fg_g * alpha);
                    dst[2] = static_cast<uint8_t>(bg_b * (1.0f - alpha) + fg_b * alpha);
                    dst[3] = 255u;
                }
            }
        }
    }
}

uint32_t compute_gx2_pitch_blocks(uint32_t bw, uint32_t tile_mode) {
    if (tile_mode == 2u || tile_mode == 3u) return align_up_u32(bw, 8u);
    if (tile_mode >= 4u && tile_mode <= 15u) return align_up_u32(bw, 32u);
    return bw;
}

bool decode_bflim_to_rgba(const uint8_t* buf, size_t len, DetileGx2Fn detile_fn, DecodedImageRgba& out,
                          bool random_badge_style = false) {
    if (!buf || len < 44u || !detile_fn) return false;
    const uint8_t* flim = buf + (len - 40u);
    const uint8_t* imag = buf + (len - 20u);
    if (std::memcmp(flim, "FLIM", 4) != 0 || std::memcmp(imag, "imag", 4) != 0) return false;

    const uint16_t w = read_be16(imag + 8u);
    const uint16_t h = read_be16(imag + 10u);
    const uint8_t fmt = imag[14u];
    const uint8_t swiz = imag[15u];
    const uint32_t data_sz = read_be32(imag + 16u);
    if (w == 0u || h == 0u || data_sz == 0u || data_sz > len - 40u) return false;

    const uint32_t tile_mode = swiz & 0x1Fu;
    const uint32_t gx2_swizzle = static_cast<uint32_t>((swiz >> 5u) & 0x07u) << 8u;

    // 64 bpe block formats (8 bytes/block): 12=BC1_UNORM, 21=BC1_SRGB, 15=BC4L, 16=BC4A
    if (fmt == 21u || fmt == 12u || fmt == 15u || fmt == 16u) {
        const uint32_t bw = (w + 3u) / 4u;
        const uint32_t bh = (h + 3u) / 4u;
        const uint32_t pitch_elem = compute_gx2_pitch_blocks(bw, tile_mode);
        std::vector<uint8_t> linear(static_cast<size_t>(bw) * bh * 8u, 0u);
        if (!detile_fn(bw, bh, pitch_elem, 64u, tile_mode, gx2_swizzle, buf, data_sz, linear.data())) {
            return false;
        }
        out.width = w;
        out.height = h;
        if (fmt == 15u && random_badge_style) {
            decode_bc4_to_random_badge(linear.data(), w, h, out.rgba);
        } else if (fmt == 15u || fmt == 16u) {
            decode_bc4_alpha_to_rgba(linear.data(), w, h, out.rgba);
        } else {
            decode_bc1_to_rgba(linear.data(), w, h, out.rgba);
        }
        return true;
    }

    // 128 bpe block formats (16 bytes/block): 17=BC5_LA, 14/23=BC3_RGBA
    if (fmt == 17u || fmt == 14u || fmt == 23u) {
        const uint32_t bw = (w + 3u) / 4u;
        const uint32_t bh = (h + 3u) / 4u;
        const uint32_t pitch_elem = compute_gx2_pitch_blocks(bw, tile_mode);
        std::vector<uint8_t> linear(static_cast<size_t>(bw) * bh * 16u, 0u);
        if (!detile_fn(bw, bh, pitch_elem, 128u, tile_mode, gx2_swizzle, buf, data_sz, linear.data())) {
            return false;
        }
        out.width = w;
        out.height = h;
        if (fmt == 17u) {
            decode_bc5_la_to_rgba(linear.data(), w, h, out.rgba);
        } else {
            decode_bc3_rgba(linear.data(), w, h, out.rgba);
        }
        return true;
    }

    // RGBA8 fallback (fmt 9 or 20)
    if (fmt == 9u || fmt == 20u) {
        const uint32_t pitch_elem = compute_gx2_pitch_blocks(w, tile_mode);
        out.width = w;
        out.height = h;
        out.rgba.resize(static_cast<size_t>(w) * h * 4u);
        return detile_fn(w, h, pitch_elem, 32u, tile_mode, gx2_swizzle, buf, data_sz, out.rgba.data());
    }
    return false;
}

DecodedImageRgba tile_and_composite_bg_wave(const DecodedImageRgba& mask) {
    if (mask.width == 0u || mask.height == 0u || mask.rgba.empty()) return {};
    const uint32_t out_w = mask.width * 2u;
    const uint32_t out_h = mask.height * 2u;
    DecodedImageRgba out{};
    out.width = out_w;
    out.height = out_h;
    out.rgba.resize(static_cast<size_t>(out_w) * out_h * 4u);
    for (uint32_t y = 0; y < out_h; ++y) {
        const uint32_t sy = y % mask.height;
        for (uint32_t x = 0; x < out_w; ++x) {
            const uint32_t sx = x % mask.width;
            const uint8_t m = mask.rgba[(static_cast<size_t>(sy) * mask.width + sx) * 4u + 3u];
            const float a = (static_cast<float>(m) / 255.0f) * 0.14f;
            // Splatoon charcoal ink backdrop (#121216) with restrained olive/turf wave accent
            uint8_t* dst = out.rgba.data() + (static_cast<size_t>(y) * out_w + x) * 4u;
            dst[0] = static_cast<uint8_t>(18.0f * (1.0f - a) + 128.0f * a);
            dst[1] = static_cast<uint8_t>(18.0f * (1.0f - a) + 178.0f * a);
            dst[2] = static_cast<uint8_t>(22.0f * (1.0f - a) + 22.0f * a);
            dst[3] = 255u;
        }
    }
    return out;
}

DecodedImageRgba tint_la_or_alpha_image(const DecodedImageRgba& src, uint8_t tr, uint8_t tg, uint8_t tb,
                                        bool modulate_lum) {
    DecodedImageRgba out = src;
    for (size_t i = 0; i + 3u < out.rgba.size(); i += 4u) {
        const float l = modulate_lum ? (0.45f + 0.55f * (static_cast<float>(out.rgba[i]) / 255.0f)) : 1.0f;
        out.rgba[i + 0u] = static_cast<uint8_t>(std::clamp(static_cast<float>(tr) * l, 0.0f, 255.0f));
        out.rgba[i + 1u] = static_cast<uint8_t>(std::clamp(static_cast<float>(tg) * l, 0.0f, 255.0f));
        out.rgba[i + 2u] = static_cast<uint8_t>(std::clamp(static_cast<float>(tb) * l, 0.0f, 255.0f));
    }
    return out;
}

std::string find_layout_pack_path(const std::string& mods_dir) {
    namespace fs = std::filesystem;
    std::vector<fs::path> candidates;
    if (!mods_dir.empty()) {
        fs::path md(mods_dir);
        candidates.push_back(md.parent_path() / "content" / "Pack" / "Layout.pack");
        candidates.push_back(md / ".." / "content" / "Pack" / "Layout.pack");
    }
    candidates.push_back(fs::path("content") / "Pack" / "Layout.pack");
    candidates.push_back(fs::path("Game") / "content" / "Pack" / "Layout.pack");
    for (const auto& p : candidates) {
        std::error_code ec;
        if (fs::exists(p, ec) && fs::is_regular_file(p, ec)) {
            return p.string();
        }
    }
    return {};
}

bool unpack_szs_inner_arc(const SarcSpan* szs_span, std::vector<uint8_t>& arc_buf, std::vector<SarcSpan>& out_files) {
    if (!szs_span) return false;
    std::vector<uint8_t> outer_buf;
    if (!decompress_yaz0(szs_span->data, szs_span->size, outer_buf)) return false;
    std::vector<SarcSpan> outer_entries;
    if (!parse_sarc(outer_buf.data(), outer_buf.size(), outer_entries)) return false;
    for (const auto& oe : outer_entries) {
        if (oe.name.ends_with(".arc")) {
            arc_buf.assign(oe.data, oe.data + oe.size);
            return parse_sarc(arc_buf.data(), arc_buf.size(), out_files);
        }
    }
    arc_buf = std::move(outer_buf);
    return parse_sarc(arc_buf.data(), arc_buf.size(), out_files);
}

std::string stage_codename_from_internal(const char* internal_name) {
    std::string s = internal_name ? internal_name : "";
    if (s.ends_with("00")) s.resize(s.size() - 2u);
    if (s == "Tuzura") return "Tuzuraori";
    return s;
}

} // namespace

StagePreviewCache& StagePreviewCache::instance() {
    static StagePreviewCache inst;
    return inst;
}

void StagePreviewCache::set_mods_dir(const std::string& mods_dir) {
    mods_dir_ = mods_dir;
    pack_path_.clear();
}

bool StagePreviewCache::extract_all_from_pack(const std::string& layout_pack_path, DetileGx2Fn detile_fn,
                                              std::array<DecodedImageRgba, 16>& out_stages,
                                              DecodedImageRgba& out_random) {
    if (layout_pack_path.empty() || !detile_fn) return false;
    std::vector<uint8_t> pack_bytes;
    if (!read_file_bytes(layout_pack_path, pack_bytes)) return false;

    std::vector<SarcSpan> pack_entries;
    if (!parse_sarc(pack_bytes.data(), pack_bytes.size(), pack_entries)) return false;

    auto find_entry = [&](const std::string& target) -> const SarcSpan* {
        for (const auto& e : pack_entries) {
            if (e.name == target) return &e;
        }
        return nullptr;
    };

    bool any_ok = false;

    // 640x360 crisp stage previews live inside Layout/StageIcon_01.szs
    std::vector<uint8_t> arc1_buf;
    std::vector<SarcSpan> arc1_files;
    if (unpack_szs_inner_arc(find_entry("Layout/StageIcon_01.szs"), arc1_buf, arc1_files)) {
        for (size_t i = 0; i < kOfficialStages.size(); ++i) {
            const std::string codename = stage_codename_from_internal(kOfficialStages[i].internal_name);
            const std::string suffix = "_" + codename + "^o.bflim";
            for (const auto& f : arc1_files) {
                if (f.name.find(suffix) != std::string::npos) {
                    if (decode_bflim_to_rgba(f.data, f.size, detile_fn, out_stages[i])) {
                        any_ok = true;
                    }
                    break;
                }
            }
        }
    }

    // 50_Random^r.bflim lives inside Layout/StageIcon_00.szs
    std::vector<uint8_t> arc0_buf;
    std::vector<SarcSpan> arc0_files;
    if (unpack_szs_inner_arc(find_entry("Layout/StageIcon_00.szs"), arc0_buf, arc0_files)) {
        for (const auto& f : arc0_files) {
            if (f.name.find("50_Random^r.bflim") != std::string::npos) {
                decode_bflim_to_rgba(f.data, f.size, detile_fn, out_random, true);
                break;
            }
        }
    }

    return any_ok;
}

bool StagePreviewCache::extract_ui_assets_from_pack(const std::string& layout_pack_path, DetileGx2Fn detile_fn,
                                                    NativeUiAssets& out_assets) {
    if (layout_pack_path.empty() || !detile_fn) return false;
    std::vector<uint8_t> pack_bytes;
    if (!read_file_bytes(layout_pack_path, pack_bytes)) return false;

    std::vector<SarcSpan> pack_entries;
    if (!parse_sarc(pack_bytes.data(), pack_bytes.size(), pack_entries)) return false;

    auto find_entry = [&](const std::string& target) -> const SarcSpan* {
        for (const auto& e : pack_entries) {
            if (e.name == target) return &e;
        }
        return nullptr;
    };

    auto decode_from_szs = [&](const char* szs_name, const char* bflim_sub, DecodedImageRgba& out_img) -> bool {
        std::vector<uint8_t> arc_buf;
        std::vector<SarcSpan> arc_files;
        if (!unpack_szs_inner_arc(find_entry(szs_name), arc_buf, arc_files)) return false;
        for (const auto& f : arc_files) {
            if (f.name.find(bflim_sub) != std::string::npos) {
                return decode_bflim_to_rgba(f.data, f.size, detile_fn, out_img);
            }
        }
        return false;
    };

    bool any_ok = false;

    DecodedImageRgba wave_mask{};
    if (decode_from_szs("Layout/Cmn_BG_00.szs", "GambitWavePatternA^s.bflim", wave_mask)) {
        out_assets.bg_wave = tile_and_composite_bg_wave(wave_mask);
        any_ok = true;
    }

    DecodedImageRgba hdr_raw{};
    if (decode_from_szs("Layout/Cmn_Header_00.szs", "Header_00^t.bflim", hdr_raw)) {
        out_assets.header_tape = tint_la_or_alpha_image(hdr_raw, 13u, 13u, 17u, false);
        any_ok = true;
    }

    DecodedImageRgba cursor_raw{};
    if (decode_from_szs("Layout/Cmn_Cursor_00.szs", "IkaYajiAnime_00^s.bflim", cursor_raw)) {
        out_assets.cursor_squid = tint_la_or_alpha_image(cursor_raw, 255u, 106u, 0u, false);
        any_ok = true;
    }

    DecodedImageRgba plate_raw{};
    if (decode_from_szs("Layout/Lby_PartySelect_00.szs", "CustomizeBaseL_00^t.bflim", plate_raw)) {
        out_assets.row_plate = tint_la_or_alpha_image(plate_raw, 34u, 35u, 42u, true);
        any_ok = true;
    }

    // Mode artwork illustrations from Layout/Lby_RuleExp_00.szs
    static constexpr std::array<const char*, 4> kRulePics = {
        "VSRuleExpPic_00^o.bflim", // Turf War
        "VSRuleExpPic_02^o.bflim", // Splat Zones
        "VSRuleExpPic_03^o.bflim", // Tower Control
        "VSRuleExpPic_04^o.bflim", // Rainmaker
    };
    std::vector<uint8_t> rule_arc;
    std::vector<SarcSpan> rule_files;
    if (unpack_szs_inner_arc(find_entry("Layout/Lby_RuleExp_00.szs"), rule_arc, rule_files)) {
        for (size_t i = 0; i < 4u; ++i) {
            for (const auto& f : rule_files) {
                if (f.name.find(kRulePics[i]) != std::string::npos) {
                    if (decode_bflim_to_rgba(f.data, f.size, detile_fn, out_assets.rule_pics[i])) {
                        any_ok = true;
                    }
                    break;
                }
            }
        }
    }

    return any_ok;
}

void write_rgba_as_bmp(const std::filesystem::path& path, const DecodedImageRgba& img) {
    if (img.width == 0u || img.height == 0u || img.rgba.size() < static_cast<size_t>(img.width) * img.height * 4u) {
        return;
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) return;
    const uint32_t w = img.width;
    const uint32_t h = img.height;
    const uint32_t px_bytes = w * h * 4u;
    const uint32_t file_sz = 54u + px_bytes;
    uint8_t hdr[54]{};
    hdr[0] = 'B';
    hdr[1] = 'M';
    hdr[2] = static_cast<uint8_t>(file_sz);
    hdr[3] = static_cast<uint8_t>(file_sz >> 8u);
    hdr[4] = static_cast<uint8_t>(file_sz >> 16u);
    hdr[5] = static_cast<uint8_t>(file_sz >> 24u);
    hdr[10] = 54u;
    hdr[14] = 40u;
    hdr[18] = static_cast<uint8_t>(w);
    hdr[19] = static_cast<uint8_t>(w >> 8u);
    hdr[20] = static_cast<uint8_t>(w >> 16u);
    hdr[21] = static_cast<uint8_t>(w >> 24u);
    // Negative height = top-down BMP
    const int32_t neg_h = -static_cast<int32_t>(h);
    const uint32_t nh = static_cast<uint32_t>(neg_h);
    hdr[22] = static_cast<uint8_t>(nh);
    hdr[23] = static_cast<uint8_t>(nh >> 8u);
    hdr[24] = static_cast<uint8_t>(nh >> 16u);
    hdr[25] = static_cast<uint8_t>(nh >> 24u);
    hdr[26] = 1u;
    hdr[28] = 32u;
    f.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));

    std::vector<uint8_t> row(static_cast<size_t>(w) * 4u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t si = (static_cast<size_t>(y) * w + x) * 4u;
            const float a = static_cast<float>(img.rgba[si + 3u]) / 255.0f;
            const uint8_t r = static_cast<uint8_t>(18.0f * (1.0f - a) + static_cast<float>(img.rgba[si + 0u]) * a);
            const uint8_t g = static_cast<uint8_t>(18.0f * (1.0f - a) + static_cast<float>(img.rgba[si + 1u]) * a);
            const uint8_t b = static_cast<uint8_t>(22.0f * (1.0f - a) + static_cast<float>(img.rgba[si + 2u]) * a);
            row[static_cast<size_t>(x) * 4u + 0u] = b;
            row[static_cast<size_t>(x) * 4u + 1u] = g;
            row[static_cast<size_t>(x) * 4u + 2u] = r;
            row[static_cast<size_t>(x) * 4u + 3u] = 255u;
        }
        f.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(row.size()));
    }
}

void StagePreviewCache::ensure_uploaded(const SplatModUi* ui) {
    constexpr uint32_t kMinPreviewUiExSize =
        static_cast<uint32_t>(offsetof(SplatModUiEx, detile_gx2_mip0) + sizeof(SplatModUiEx::detile_gx2_mip0));
    if (!ui || !ui->ex || ui->ex->struct_size < kMinPreviewUiExSize) return;
    if (!ui->ex->create_rgba_texture || !ui->ex->detile_gx2_mip0) return;

    last_ex_ = ui->ex;
    last_ui_user_ = ui->user;

    const uint64_t epoch = ui->ex->texture_epoch ? ui->ex->texture_epoch(ui->user) : 1u;
    if (loaded_ && epoch == last_epoch_) return;

    // Vulkan context reset/rebuilt: clear old handles (host already purged them on backend_shutdown)
    if (epoch != last_epoch_) {
        stage_tex_.fill(0u);
        random_tex_ = 0u;
        bg_wave_tex_ = 0u;
        header_tape_tex_ = 0u;
        cursor_squid_tex_ = 0u;
        row_plate_tex_ = 0u;
        rule_tex_.fill(0u);
        loaded_ = false;
        last_epoch_ = epoch;
    }

    if (!cpu_decoded_) {
        cpu_decoded_ = true;
        if (pack_path_.empty()) pack_path_ = find_layout_pack_path(mods_dir_);

        static const SplatModUiEx* s_cb_ex = nullptr;
        static void* s_cb_user = nullptr;
        s_cb_ex = ui->ex;
        s_cb_user = ui->user;
        auto detile_adapter =
            +[](uint32_t w_elem, uint32_t h_elem, uint32_t pitch_elem, uint32_t bpe, uint32_t tile_mode,
                uint32_t swizzle, const uint8_t* tiled, size_t tiled_size, uint8_t* out) -> bool {
            return s_cb_ex && s_cb_ex->detile_gx2_mip0(s_cb_user, w_elem, h_elem, pitch_elem, bpe, tile_mode, swizzle,
                                                       tiled, tiled_size, out);
        };
        extract_all_from_pack(pack_path_, detile_adapter, decoded_stages_, decoded_random_);
        extract_ui_assets_from_pack(pack_path_, detile_adapter, decoded_ui_);

        if (const char* dump_dir = std::getenv("OFFLINE_BATTLE_DUMP_UI_TEX_DIR"); dump_dir && *dump_dir) {
            std::error_code ec;
            const std::filesystem::path dpath(dump_dir);
            std::filesystem::create_directories(dpath, ec);
            write_rgba_as_bmp(dpath / "bg_wave.bmp", decoded_ui_.bg_wave);
            write_rgba_as_bmp(dpath / "header_tape.bmp", decoded_ui_.header_tape);
            write_rgba_as_bmp(dpath / "cursor_squid.bmp", decoded_ui_.cursor_squid);
            write_rgba_as_bmp(dpath / "row_plate.bmp", decoded_ui_.row_plate);
            write_rgba_as_bmp(dpath / "random.bmp", decoded_random_);
            write_rgba_as_bmp(dpath / "rule_0.bmp", decoded_ui_.rule_pics[0]);
            write_rgba_as_bmp(dpath / "rule_1.bmp", decoded_ui_.rule_pics[1]);
            write_rgba_as_bmp(dpath / "rule_2.bmp", decoded_ui_.rule_pics[2]);
            write_rgba_as_bmp(dpath / "rule_3.bmp", decoded_ui_.rule_pics[3]);
        }
    }

    auto upload = [&](const DecodedImageRgba& img, uint64_t& dst) {
        if (!dst && !img.rgba.empty() && img.width > 0u && img.height > 0u) {
            dst = ui->ex->create_rgba_texture(ui->user, img.rgba.data(), img.width, img.height);
        }
    };

    for (size_t i = 0; i < 16u; ++i) upload(decoded_stages_[i], stage_tex_[i]);
    upload(decoded_random_, random_tex_);
    upload(decoded_ui_.bg_wave, bg_wave_tex_);
    upload(decoded_ui_.header_tape, header_tape_tex_);
    upload(decoded_ui_.cursor_squid, cursor_squid_tex_);
    upload(decoded_ui_.row_plate, row_plate_tex_);
    for (size_t i = 0; i < 4u; ++i) upload(decoded_ui_.rule_pics[i], rule_tex_[i]);
    loaded_ = true;
}

void StagePreviewCache::shutdown() {
    if (last_ex_ && last_ex_->destroy_texture) {
        auto destroy_one = [&](uint64_t& t) {
            if (t) {
                last_ex_->destroy_texture(last_ui_user_, t);
                t = 0u;
            }
        };
        for (uint64_t& t : stage_tex_) destroy_one(t);
        destroy_one(random_tex_);
        destroy_one(bg_wave_tex_);
        destroy_one(header_tape_tex_);
        destroy_one(cursor_squid_tex_);
        destroy_one(row_plate_tex_);
        for (uint64_t& t : rule_tex_) destroy_one(t);
    }
    loaded_ = false;
    last_ex_ = nullptr;
    last_ui_user_ = nullptr;
}

uint64_t StagePreviewCache::stage_texture(int stage_id) const {
    if (stage_id < 0 || stage_id >= 16) return random_tex_;
    return stage_tex_[static_cast<size_t>(stage_id)];
}

uint64_t StagePreviewCache::rule_texture(BattleRule rule) const {
    const int idx = std::clamp(static_cast<int>(rule), 0, 3);
    return rule_tex_[static_cast<size_t>(idx)];
}

} // namespace offline_battle
