#include "ai_stage_kcl.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

namespace offline_battle::ai {

namespace {

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8u) | static_cast<uint16_t>(p[1]));
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24u) | (static_cast<uint32_t>(p[1]) << 16u) |
           (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
}

float read_be_f32(const uint8_t* p) {
    const uint32_t bits = read_be32(p);
    float val = 0.0f;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

Vec3 cross_v3(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// Partially decompresses a Yaz0-compressed SARC stream just enough to extract the leading .kcl file,
// avoiding allocating or decompressing the ~60 MB Output.bfres that follows it.
bool extract_kcl_from_yaz0_sarc(const std::string& szs_path, std::vector<uint8_t>& out_kcl) {
    out_kcl.clear();
    std::ifstream f(szs_path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    const auto sz = f.tellg();
    if (sz < 32 || sz > 256 * 1024 * 1024) return false;
    std::vector<uint8_t> comp(static_cast<size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(comp.data()), sz)) return false;

    if (std::memcmp(comp.data(), "Yaz0", 4) == 0) {
        const uint32_t uncomp_size = read_be32(comp.data() + 4u);
        if (uncomp_size < 0x40u || uncomp_size > 256u * 1024u * 1024u) return false;

        // First decompress up to 256 KB (or full archive if smaller) to inspect the SARC directory.
        constexpr size_t kMaxKclLimit = 12u * 1024u * 1024u;
        size_t target_limit = std::min<size_t>(uncomp_size, 256u * 1024u);
        std::vector<uint8_t> sarc;
        sarc.reserve(std::min<size_t>(uncomp_size, 2u * 1024u * 1024u));

        size_t src = 16u;
        uint8_t flags = 0;
        int bits_left = 0;
        bool sarc_parsed = false;
        size_t kcl_start = 0;
        size_t kcl_end = 0;

        while (sarc.size() < target_limit && src < comp.size()) {
            if (bits_left == 0) {
                flags = comp[src++];
                bits_left = 8;
            }
            if ((flags & 0x80u) != 0u) {
                sarc.push_back(comp[src++]);
            } else {
                if (src + 2u > comp.size()) break;
                const uint8_t b1 = comp[src++];
                const uint8_t b2 = comp[src++];
                const size_t dist = (static_cast<size_t>(b1 & 0x0Fu) << 8u) | b2;
                if (dist + 1u > sarc.size()) return false;
                size_t copy_pos = sarc.size() - (dist + 1u);
                uint32_t count = static_cast<uint32_t>(b1 >> 4u) + 2u;
                if ((b1 >> 4u) == 0u) {
                    if (src >= comp.size()) break;
                    count = static_cast<uint32_t>(comp[src++]) + 0x12u;
                }
                for (uint32_t c = 0; c < count && sarc.size() < target_limit; ++c) {
                    sarc.push_back(sarc[copy_pos++]);
                }
            }
            flags = static_cast<uint8_t>(flags << 1u);
            --bits_left;

            if (!sarc_parsed && sarc.size() >= 0x4000u) {
                if (std::memcmp(sarc.data(), "SARC", 4) != 0 || read_be16(sarc.data() + 6u) != 0xFEFFu) {
                    return false;
                }
                const uint32_t data_off = read_be32(sarc.data() + 0x0Cu);
                const uint16_t node_cnt = read_be16(sarc.data() + 0x1Au);
                const size_t sfnt_off = 0x20u + static_cast<size_t>(node_cnt) * 16u + 8u;
                if (data_off < sarc.size() && sfnt_off < sarc.size()) {
                    sarc_parsed = true;
                    size_t best_kcl_size = 0;
                    for (uint16_t i = 0; i < node_cnt; ++i) {
                        const uint8_t* node = sarc.data() + 0x20u + static_cast<size_t>(i) * 16u;
                        const uint32_t attrs = read_be32(node + 4u);
                        const uint32_t sb = read_be32(node + 8u);
                        const uint32_t se = read_be32(node + 12u);
                        const size_t noff = sfnt_off + static_cast<size_t>(attrs & 0x00FFFFFFu) * 4u;
                        if (noff >= data_off) continue;
                        size_t nend = noff;
                        while (nend < data_off && sarc[nend] != 0u) ++nend;
                        const std::string name(reinterpret_cast<const char*>(sarc.data() + noff), nend - noff);
                        if (name.ends_with(".kcl") && se > sb) {
                            const size_t cand_start = static_cast<size_t>(data_off) + sb;
                            const size_t cand_end = static_cast<size_t>(data_off) + se;
                            const size_t cand_size = cand_end - cand_start;
                            if (cand_end <= kMaxKclLimit && cand_size > best_kcl_size) {
                                best_kcl_size = cand_size;
                                kcl_start = cand_start;
                                kcl_end = cand_end;
                            }
                        }
                    }
                    if (kcl_end == 0u || kcl_end <= kcl_start || kcl_end > kMaxKclLimit) {
                        return false;
                    }
                    target_limit = kcl_end;
                }
            }
        }

        if (kcl_end > kcl_start && sarc.size() >= kcl_end) {
            out_kcl.assign(sarc.begin() + static_cast<ptrdiff_t>(kcl_start),
                           sarc.begin() + static_cast<ptrdiff_t>(kcl_end));
            return true;
        }
        return false;
    }

    // Also support uncompressed SARC directly.
    if (comp.size() >= 0x20u && std::memcmp(comp.data(), "SARC", 4) == 0 && read_be16(comp.data() + 6u) == 0xFEFFu) {
        const uint32_t data_off = read_be32(comp.data() + 0x0Cu);
        const uint16_t node_cnt = read_be16(comp.data() + 0x1Au);
        const size_t sfnt_off = 0x20u + static_cast<size_t>(node_cnt) * 16u + 8u;
        for (uint16_t i = 0; i < node_cnt; ++i) {
            const uint8_t* node = comp.data() + 0x20u + static_cast<size_t>(i) * 16u;
            const uint32_t attrs = read_be32(node + 4u);
            const uint32_t sb = read_be32(node + 8u);
            const uint32_t se = read_be32(node + 12u);
            const size_t noff = sfnt_off + static_cast<size_t>(attrs & 0x00FFFFFFu) * 4u;
            if (noff >= comp.size()) continue;
            size_t nend = noff;
            while (nend < comp.size() && comp[nend] != 0u) ++nend;
            const std::string name(reinterpret_cast<const char*>(comp.data() + noff), nend - noff);
            if (name.ends_with(".kcl") && static_cast<size_t>(data_off) + se <= comp.size()) {
                out_kcl.assign(comp.begin() + static_cast<ptrdiff_t>(data_off + sb),
                               comp.begin() + static_cast<ptrdiff_t>(data_off + se));
                return true;
            }
        }
    }
    return false;
}

std::string resolve_stage_szs_path(const std::string& mods_dir, const std::string& internal_stage_name) {
    namespace fs = std::filesystem;
    if (internal_stage_name.empty()) return {};

    std::string normalized = internal_stage_name;
    if (normalized.ends_with(".szs")) {
        normalized.resize(normalized.size() - 4u);
    }
    // Strip mode suffixes appended by MushMapInfo (e.g., Fld_Warehouse00_Vss -> Fld_Warehouse00)
    for (const char* suffix : {"_Vss", "_Vgl", "_Var", "_Vlf", "_Pnt"}) {
        if (normalized.ends_with(suffix)) {
            normalized.resize(normalized.size() - 4u);
            break;
        }
    }
    if (!normalized.starts_with("Fld_")) {
        normalized = "Fld_" + normalized;
    }
    const std::string fname = normalized + ".szs";

    std::vector<fs::path> candidates;
    if (!mods_dir.empty()) {
        fs::path md(mods_dir);
        candidates.push_back(md.parent_path() / "content" / "Model" / fname);
        candidates.push_back(md / ".." / "content" / "Model" / fname);
        candidates.push_back(md / ".." / ".." / "content" / "Model" / fname);
    }
    candidates.push_back(fs::path("content") / "Model" / fname);
    candidates.push_back(fs::path("Game") / "content" / "Model" / fname);
    candidates.push_back(fs::path("..") / "Game" / "content" / "Model" / fname);

    for (const auto& p : candidates) {
        std::error_code ec;
        if (fs::exists(p, ec) && fs::is_regular_file(p, ec)) {
            return p.string();
        }
    }
    return {};
}

} // namespace

void StageCollisionMesh::clear() {
    loaded_ = false;
    bmin_ = {};
    bmax_ = {};
    cell_w_ = 1.0f;
    cell_h_ = 1.0f;
    tris_.clear();
    for (auto& cell : grid_) {
        cell.clear();
    }
}

void StageCollisionMesh::add_triangle_raw(const Vec3& v0, const Vec3& v1, const Vec3& v2, const Vec3& normal,
                                          uint16_t flag) {
    Triangle t{};
    t.v0 = v0;
    t.v1 = v1;
    t.v2 = v2;
    t.normal = normal.normalized({0.0f, 1.0f, 0.0f});
    t.flag = flag;
    t.min_x = std::min({v0.x, v1.x, v2.x});
    t.max_x = std::max({v0.x, v1.x, v2.x});
    t.min_y = std::min({v0.y, v1.y, v2.y});
    t.max_y = std::max({v0.y, v1.y, v2.y});
    t.min_z = std::min({v0.z, v1.z, v2.z});
    t.max_z = std::max({v0.z, v1.z, v2.z});
    if (tris_.empty()) {
        bmin_ = {t.min_x, t.min_y, t.min_z};
        bmax_ = {t.max_x, t.max_y, t.max_z};
    } else {
        bmin_.x = std::min(bmin_.x, t.min_x);
        bmin_.y = std::min(bmin_.y, t.min_y);
        bmin_.z = std::min(bmin_.z, t.min_z);
        bmax_.x = std::max(bmax_.x, t.max_x);
        bmax_.y = std::max(bmax_.y, t.max_y);
        bmax_.z = std::max(bmax_.z, t.max_z);
    }
    tris_.push_back(t);
}

void StageCollisionMesh::add_floor_quad(const Vec3& mn, const Vec3& mx, float y, uint16_t flag) {
    const Vec3 p00{mn.x, y, mn.z};
    const Vec3 p10{mx.x, y, mn.z};
    const Vec3 p11{mx.x, y, mx.z};
    const Vec3 p01{mn.x, y, mx.z};
    const Vec3 up{0.0f, 1.0f, 0.0f};
    add_triangle_raw(p00, p01, p11, up, flag);
    add_triangle_raw(p00, p11, p10, up, flag);
}

void StageCollisionMesh::add_box(const Vec3& mn, const Vec3& mx, uint16_t flag) {
    // Top face (+Y)
    add_floor_quad(mn, mx, mx.y, flag);
    // -Z face
    add_triangle_raw({mn.x, mn.y, mn.z}, {mx.x, mn.y, mn.z}, {mx.x, mx.y, mn.z}, {0.0f, 0.0f, -1.0f}, flag);
    add_triangle_raw({mn.x, mn.y, mn.z}, {mx.x, mx.y, mn.z}, {mn.x, mx.y, mn.z}, {0.0f, 0.0f, -1.0f}, flag);
    // +Z face
    add_triangle_raw({mn.x, mn.y, mx.z}, {mx.x, mx.y, mx.z}, {mx.x, mn.y, mx.z}, {0.0f, 0.0f, 1.0f}, flag);
    add_triangle_raw({mn.x, mn.y, mx.z}, {mn.x, mx.y, mx.z}, {mx.x, mx.y, mx.z}, {0.0f, 0.0f, 1.0f}, flag);
    // -X face
    add_triangle_raw({mn.x, mn.y, mn.z}, {mn.x, mx.y, mx.z}, {mn.x, mn.y, mx.z}, {-1.0f, 0.0f, 0.0f}, flag);
    add_triangle_raw({mn.x, mn.y, mn.z}, {mn.x, mx.y, mn.z}, {mn.x, mx.y, mx.z}, {-1.0f, 0.0f, 0.0f}, flag);
    // +X face
    add_triangle_raw({mx.x, mn.y, mn.z}, {mx.x, mn.y, mx.z}, {mx.x, mx.y, mx.z}, {1.0f, 0.0f, 0.0f}, flag);
    add_triangle_raw({mx.x, mn.y, mn.z}, {mx.x, mx.y, mx.z}, {mx.x, mx.y, mn.z}, {1.0f, 0.0f, 0.0f}, flag);
}

int StageCollisionMesh::world_x_to_cell(float x) const {
    const int cx = static_cast<int>((x - bmin_.x) / cell_w_);
    return std::clamp(cx, 0, kGridDim - 1);
}

int StageCollisionMesh::world_z_to_cell(float z) const {
    const int cz = static_cast<int>((z - bmin_.z) / cell_h_);
    return std::clamp(cz, 0, kGridDim - 1);
}

void StageCollisionMesh::finalize_index() {
    for (auto& cell : grid_) {
        cell.clear();
    }
    if (tris_.empty()) {
        loaded_ = false;
        return;
    }

    bmin_.x -= 1.0f;
    bmin_.z -= 1.0f;
    bmax_.x += 1.0f;
    bmax_.z += 1.0f;
    cell_w_ = std::max(1.0f, (bmax_.x - bmin_.x) / static_cast<float>(kGridDim));
    cell_h_ = std::max(1.0f, (bmax_.z - bmin_.z) / static_cast<float>(kGridDim));

    for (size_t i = 0; i < tris_.size(); ++i) {
        const auto& t = tris_[i];
        const int x0 = world_x_to_cell(t.min_x);
        const int x1 = world_x_to_cell(t.max_x);
        const int z0 = world_z_to_cell(t.min_z);
        const int z1 = world_z_to_cell(t.max_z);
        for (int cz = z0; cz <= z1; ++cz) {
            for (int cx = x0; cx <= x1; ++cx) {
                grid_[static_cast<size_t>(cz * kGridDim + cx)].push_back(static_cast<uint32_t>(i));
            }
        }
    }
    loaded_ = true;
}

bool StageCollisionMesh::load_for_stage(const std::string& mods_dir, const std::string& internal_stage_name) {
    clear();
    const std::string path = resolve_stage_szs_path(mods_dir, internal_stage_name);
    if (path.empty()) return false;
    return load_from_szs(path);
}

bool StageCollisionMesh::load_from_szs(const std::string& szs_path) {
    clear();
    std::vector<uint8_t> kcl_bytes;
    if (!extract_kcl_from_yaz0_sarc(szs_path, kcl_bytes)) return false;
    return load_from_kcl_bytes(kcl_bytes.data(), kcl_bytes.size());
}

bool StageCollisionMesh::load_from_kcl_bytes(const uint8_t* data, size_t size) {
    clear();
    if (!data || size < 0x38u) return false;

    const uint32_t version = read_be32(data + 0x00u);
    if (version != 0x02020000u) return false;

    const uint32_t mdl_arr_off = read_be32(data + 0x08u);
    const uint32_t mdl_cnt = read_be32(data + 0x0Cu);
    if (mdl_cnt == 0u || mdl_cnt > 256u) return false;
    if (static_cast<size_t>(mdl_arr_off) + static_cast<size_t>(mdl_cnt) * 4u > size) return false;

    for (uint32_t mi = 0u; mi < mdl_cnt; ++mi) {
        const uint32_t moff = read_be32(data + mdl_arr_off + mi * 4u);
        if (static_cast<size_t>(moff) + 20u > size) continue;

        const uint32_t pos_off = read_be32(data + moff + 0x00u);
        const uint32_t nrm_off = read_be32(data + moff + 0x04u);
        const uint32_t tri_off = read_be32(data + moff + 0x08u);
        const uint32_t blk_off = read_be32(data + moff + 0x0Cu);
        if (nrm_off < pos_off || tri_off < nrm_off || blk_off < tri_off) continue;

        const size_t pos_abs = static_cast<size_t>(moff) + pos_off;
        const size_t nrm_abs = static_cast<size_t>(moff) + nrm_off;
        const size_t tri_abs = static_cast<size_t>(moff) + tri_off;
        const size_t blk_abs = static_cast<size_t>(moff) + blk_off;
        if (blk_abs > size) continue;

        const uint32_t n_pos = (nrm_off - pos_off) / 12u;
        const uint32_t n_nrm = (tri_off - nrm_off) / 12u;
        const uint32_t n_tri = (blk_off - tri_off) / 20u;

        std::vector<Vec3> positions(n_pos);
        for (uint32_t i = 0u; i < n_pos; ++i) {
            const uint8_t* p = data + pos_abs + static_cast<size_t>(i) * 12u;
            positions[i] = {read_be_f32(p), read_be_f32(p + 4u), read_be_f32(p + 8u)};
        }

        std::vector<Vec3> normals(n_nrm);
        for (uint32_t i = 0u; i < n_nrm; ++i) {
            const uint8_t* p = data + nrm_abs + static_cast<size_t>(i) * 12u;
            normals[i] = {read_be_f32(p), read_be_f32(p + 4u), read_be_f32(p + 8u)};
        }

        tris_.reserve(tris_.size() + n_tri);
        for (uint32_t ti = 0u; ti < n_tri; ++ti) {
            const uint8_t* tp = data + tri_abs + static_cast<size_t>(ti) * 20u;
            const float length = read_be_f32(tp + 0x00u);
            const uint16_t pi = read_be16(tp + 0x04u);
            const uint16_t dn = read_be16(tp + 0x06u);
            const uint16_t na = read_be16(tp + 0x08u);
            const uint16_t nb = read_be16(tp + 0x0Au);
            const uint16_t nc = read_be16(tp + 0x0Cu);
            const uint16_t flag = read_be16(tp + 0x0Eu);

            if (pi >= n_pos || dn >= n_nrm || na >= n_nrm || nb >= n_nrm || nc >= n_nrm) continue;
            if (!std::isfinite(length) || length <= 0.0f) continue;

            const Vec3& v0 = positions[pi];
            const Vec3& d = normals[dn];
            const Vec3 ea = cross_v3(normals[na], d);
            const Vec3 eb = cross_v3(d, normals[nb]);
            const float da = dot(ea, normals[nc]);
            const float db = dot(eb, normals[nc]);
            if (std::abs(da) < 1e-5f || std::abs(db) < 1e-5f) continue;

            const float ta = length / da;
            const float tb = length / db;
            const Vec3 v1 = v0 + ea * ta;
            const Vec3 v2 = v0 + eb * tb;
            if (!std::isfinite(v1.x) || !std::isfinite(v2.x)) continue;

            add_triangle_raw(v0, v1, v2, d, flag);
        }
    }

    finalize_index();
    return is_loaded();
}

bool StageCollisionMesh::test_segment_cell_filter(const Triangle& tri, const Vec3& start, const Vec3& dir,
                                                  float seg_len, bool wall_feeler, bool ignore_grates,
                                                  float* out_t) const {
    if (is_camera_only_flag(tri.flag) || is_water_flag(tri.flag)) return false;
    if (wall_feeler) {
        if (std::abs(tri.normal.y) >= 0.50f) return false;
        if (tri.flag == 0x0400u) return false; // skip horizontal water/void death plane
    } else {
        if (is_invisible_barrier_flag(tri.flag)) return false;
        if (ignore_grates && is_grate_flag(tri.flag)) return false;
    }

    const float ray_min_y = std::min(start.y, start.y + dir.y * seg_len);
    const float ray_max_y = std::max(start.y, start.y + dir.y * seg_len);
    if (tri.max_y < ray_min_y - 0.5f || tri.min_y > ray_max_y + 0.5f) return false;

    // Two-sided Moller-Trumbore ray-triangle intersection
    const Vec3 e1 = tri.v1 - tri.v0;
    const Vec3 e2 = tri.v2 - tri.v0;
    const Vec3 pvec = cross_v3(dir, e2);
    const float det = dot(e1, pvec);
    if (std::abs(det) < 1e-6f) return false;
    const float inv_det = 1.0f / det;

    const Vec3 tvec = start - tri.v0;
    const float u = dot(tvec, pvec) * inv_det;
    if (u < -1e-3f || u > 1.001f) return false;

    const Vec3 qvec = cross_v3(tvec, e1);
    const float v = dot(dir, qvec) * inv_det;
    if (v < -1e-3f || u + v > 1.001f) return false;

    const float dist_t = dot(e2, qvec) * inv_det;
    if (dist_t < 0.0f || dist_t > seg_len) return false;
    *out_t = dist_t / std::max(seg_len, 1e-5f);
    return true;
}

bool StageCollisionMesh::raycast_solid(const Vec3& start, const Vec3& end, KclRayHit* out_hit,
                                       bool ignore_grates) const {
    if (!is_loaded()) return false;
    const Vec3 delta = end - start;
    const float seg_len = delta.length();
    if (seg_len < 1e-4f) return false;
    const Vec3 dir = delta * (1.0f / seg_len);

    // 2D Amanatides-Woo DDA traversal across the 64x64 XZ grid
    int cx = world_x_to_cell(start.x);
    int cz = world_z_to_cell(start.z);
    const int end_cx = world_x_to_cell(end.x);
    const int end_cz = world_z_to_cell(end.z);

    const int step_x = (delta.x > 1e-5f) ? 1 : ((delta.x < -1e-5f) ? -1 : 0);
    const int step_z = (delta.z > 1e-5f) ? 1 : ((delta.z < -1e-5f) ? -1 : 0);

    const float t_delta_x = (step_x != 0) ? (cell_w_ / std::abs(delta.x)) : 1e9f;
    const float t_delta_z = (step_z != 0) ? (cell_h_ / std::abs(delta.z)) : 1e9f;

    float t_max_x = 1e9f;
    if (step_x > 0) {
        const float next_bx = bmin_.x + static_cast<float>(cx + 1) * cell_w_;
        t_max_x = (next_bx - start.x) / delta.x;
    } else if (step_x < 0) {
        const float next_bx = bmin_.x + static_cast<float>(cx) * cell_w_;
        t_max_x = (next_bx - start.x) / delta.x;
    }

    float t_max_z = 1e9f;
    if (step_z > 0) {
        const float next_bz = bmin_.z + static_cast<float>(cz + 1) * cell_h_;
        t_max_z = (next_bz - start.z) / delta.z;
    } else if (step_z < 0) {
        const float next_bz = bmin_.z + static_cast<float>(cz) * cell_h_;
        t_max_z = (next_bz - start.z) / delta.z;
    }

    float best_t = 2.0f;
    int best_idx = -1;

    // Step along grid cells; early-out once DDA t exceeds best_t
    for (int iter = 0; iter < kGridDim * 2 + 4; ++iter) {
        const auto& bucket = grid_[static_cast<size_t>(cz * kGridDim + cx)];
        for (uint32_t ti : bucket) {
            float t_hit = 1.0f;
            if (test_segment_cell_filter(tris_[ti], start, dir, seg_len, false, ignore_grates, &t_hit)) {
                if (t_hit < best_t) {
                    best_t = t_hit;
                    best_idx = static_cast<int>(ti);
                }
            }
        }

        if (cx == end_cx && cz == end_cz) break;
        const float next_cell_t = std::min(t_max_x, t_max_z);
        if (best_idx >= 0 && next_cell_t > best_t) break;

        if (t_max_x <= t_max_z) {
            cx += step_x;
            t_max_x += t_delta_x;
        } else {
            cz += step_z;
            t_max_z += t_delta_z;
        }
        if (cx < 0 || cx >= kGridDim || cz < 0 || cz >= kGridDim) break;
    }

    if (best_idx < 0) return false;
    if (out_hit) {
        const auto& tri = tris_[static_cast<size_t>(best_idx)];
        out_hit->hit = true;
        out_hit->t = best_t;
        out_hit->pos = start + delta * best_t;
        out_hit->normal = tri.normal;
        out_hit->flag = tri.flag;
        out_hit->inkable_wall = is_inkable_wall_flag(tri.flag);
        out_hit->is_grate = is_grate_flag(tri.flag);
        out_hit->is_water = is_water_flag(tri.flag);
    }
    return true;
}

KclFloorProbe StageCollisionMesh::probe_floor(float x, float ref_y, float z, float max_step_up, float max_drop) const {
    KclFloorProbe out{};
    if (!is_loaded()) return out;
    if (x < bmin_.x || x > bmax_.x || z < bmin_.z || z > bmax_.z) {
        out.is_water_or_void = true;
        return out;
    }

    const int cx = world_x_to_cell(x);
    const int cz = world_z_to_cell(z);
    const auto& bucket = grid_[static_cast<size_t>(cz * kGridDim + cx)];

    float best_walkable_y = -std::numeric_limits<float>::infinity();
    int best_walkable_idx = -1;
    float best_any_below_y = -std::numeric_limits<float>::infinity();
    float highest_water_y = -std::numeric_limits<float>::infinity();

    for (uint32_t ti : bucket) {
        const auto& t = tris_[ti];
        if (is_camera_only_flag(t.flag)) continue;
        if (x < t.min_x - 0.1f || x > t.max_x + 0.1f || z < t.min_z - 0.1f || z > t.max_z + 0.1f) continue;

        const float x0 = t.v0.x, z0 = t.v0.z;
        const float x1 = t.v1.x, z1 = t.v1.z;
        const float x2 = t.v2.x, z2 = t.v2.z;
        const float denom = (z1 - z2) * (x0 - x2) + (x2 - x1) * (z0 - z2);
        if (std::abs(denom) < 1e-5f) continue;

        const float a = ((z1 - z2) * (x - x2) + (x2 - x1) * (z - z2)) / denom;
        const float b = ((z2 - z0) * (x - x2) + (x0 - x2) * (z - z2)) / denom;
        const float c = 1.0f - a - b;
        if (a < -1e-3f || b < -1e-3f || c < -1e-3f) continue;

        const float hy = a * t.v0.y + b * t.v1.y + c * t.v2.y;
        const bool water_or_death = is_water_flag(t.flag) || (t.flag == 0x0400u);
        if (water_or_death) {
            if (hy <= ref_y + max_step_up && hy > highest_water_y) {
                highest_water_y = hy;
            }
            continue;
        }

        if (is_invisible_barrier_flag(t.flag)) continue;
        if (t.normal.y <= 0.55f) continue;

        if (hy <= ref_y + max_step_up) {
            if (hy > best_any_below_y) best_any_below_y = hy;
            if (hy >= ref_y - max_drop && hy > best_walkable_y) {
                best_walkable_y = hy;
                best_walkable_idx = static_cast<int>(ti);
            }
        }
    }

    const bool has_water = std::isfinite(highest_water_y);
    if (best_walkable_idx >= 0 && (!has_water || best_walkable_y > highest_water_y + 2.0f)) {
        const auto& wt = tris_[static_cast<size_t>(best_walkable_idx)];
        out.has_walkable_floor = true;
        out.is_water_or_void = false;
        out.is_grate = is_grate_flag(wt.flag);
        out.is_inkable = is_inkable_floor_flag(wt.flag);
        out.floor_y = best_walkable_y;
        out.drop_delta = ref_y - best_walkable_y;
        out.normal = wt.normal;
        return out;
    }

    out.has_walkable_floor = false;
    out.is_water_or_void = true;
    out.floor_y = std::isfinite(best_any_below_y) ? best_any_below_y : highest_water_y;
    out.drop_delta = std::isfinite(out.floor_y) ? (ref_y - out.floor_y) : max_drop * 2.0f;
    return out;
}

bool StageCollisionMesh::probe_wall(const Vec3& origin, const Vec3& dir_xz, float dist, KclRayHit* out_hit,
                                    float chest_h) const {
    if (!is_loaded() || dist <= 0.1f) return false;
    const Vec3 d = dir_xz.normalized_xz();
    if (d.length_xz() < 0.05f) return false;

    auto cast_at_height = [&](float h_off, KclRayHit& hit_res) -> bool {
        const Vec3 start{origin.x, origin.y + h_off, origin.z};
        const Vec3 end{origin.x + d.x * dist, origin.y + h_off, origin.z + d.z * dist};
        const Vec3 delta = end - start;
        const float seg_len = delta.length();
        const Vec3 rdir = delta * (1.0f / std::max(seg_len, 1e-4f));

        int cx = world_x_to_cell(start.x);
        int cz = world_z_to_cell(start.z);
        const int end_cx = world_x_to_cell(end.x);
        const int end_cz = world_z_to_cell(end.z);

        const int sx = (delta.x > 1e-5f) ? 1 : ((delta.x < -1e-5f) ? -1 : 0);
        const int sz = (delta.z > 1e-5f) ? 1 : ((delta.z < -1e-5f) ? -1 : 0);
        const float dx = (sx != 0) ? (cell_w_ / std::abs(delta.x)) : 1e9f;
        const float dz = (sz != 0) ? (cell_h_ / std::abs(delta.z)) : 1e9f;
        float tx = (sx > 0) ? ((bmin_.x + static_cast<float>(cx + 1) * cell_w_ - start.x) / delta.x)
                            : ((sx < 0) ? ((bmin_.x + static_cast<float>(cx) * cell_w_ - start.x) / delta.x) : 1e9f);
        float tz = (sz > 0) ? ((bmin_.z + static_cast<float>(cz + 1) * cell_h_ - start.z) / delta.z)
                            : ((sz < 0) ? ((bmin_.z + static_cast<float>(cz) * cell_h_ - start.z) / delta.z) : 1e9f);

        float best_t = 2.0f;
        int best_idx = -1;
        for (int iter = 0; iter < 16; ++iter) {
            for (uint32_t ti : grid_[static_cast<size_t>(cz * kGridDim + cx)]) {
                float th = 1.0f;
                if (test_segment_cell_filter(tris_[ti], start, rdir, seg_len, true, true, &th)) {
                    if (th < best_t) {
                        best_t = th;
                        best_idx = static_cast<int>(ti);
                    }
                }
            }
            if (cx == end_cx && cz == end_cz) break;
            if (best_idx >= 0 && std::min(tx, tz) > best_t) break;
            if (tx <= tz) {
                cx += sx;
                tx += dx;
            } else {
                cz += sz;
                tz += dz;
            }
            if (cx < 0 || cx >= kGridDim || cz < 0 || cz >= kGridDim) break;
        }
        if (best_idx < 0) return false;
        const auto& tri = tris_[static_cast<size_t>(best_idx)];
        hit_res.hit = true;
        hit_res.t = best_t;
        hit_res.pos = start + delta * best_t;
        hit_res.normal = tri.normal;
        hit_res.flag = tri.flag;
        hit_res.inkable_wall = is_inkable_wall_flag(tri.flag);
        hit_res.is_grate = is_grate_flag(tri.flag);
        hit_res.is_water = is_water_flag(tri.flag);
        return true;
    };

    KclRayHit h_chest{};
    KclRayHit h_shin{};
    const bool got_chest = cast_at_height(chest_h, h_chest);
    const bool got_shin = cast_at_height(chest_h * 0.45f, h_shin);
    if (!got_chest && !got_shin) return false;

    const KclRayHit& chosen = (got_chest && (!got_shin || h_chest.t <= h_shin.t)) ? h_chest : h_shin;
    if (out_hit) *out_hit = chosen;
    return true;
}

bool StageCollisionMesh::find_cover_step(const Vec3& my_pos, const Vec3& threat_pos, float step_dist,
                                         Vec3* out_cover_pos, float eye_h) const {
    if (!is_loaded() || !out_cover_pos) return false;
    const Vec3 to_threat = (threat_pos - my_pos).normalized_xz();
    const Vec3 right{-to_threat.z, 0.0f, to_threat.x};
    const Vec3 threat_eye{threat_pos.x, threat_pos.y + eye_h, threat_pos.z};
    const float max_up = std::max(2.5f, eye_h * 1.7f);
    const float max_drop = std::max(5.5f, eye_h * 3.5f);

    const Vec3 dirs[6] = {
        right,
        right * -1.0f,
        (right - to_threat).normalized_xz(),
        (right * -1.0f - to_threat).normalized_xz(),
        to_threat * -1.0f,
        (to_threat * -0.5f + right).normalized_xz(),
    };

    float best_score = -1e9f;
    bool found = false;
    for (int i = 0; i < 6; ++i) {
        const Vec3 cand{my_pos.x + dirs[i].x * step_dist, my_pos.y, my_pos.z + dirs[i].z * step_dist};
        const KclFloorProbe fp = probe_floor(cand.x, my_pos.y + 1.0f, cand.z, max_up, max_drop);
        if (!fp.has_walkable_floor || fp.is_water_or_void) continue;
        if (probe_wall(my_pos, dirs[i], step_dist, nullptr, eye_h)) continue;

        const Vec3 cand_eye{cand.x, fp.floor_y + eye_h, cand.z};
        if (raycast_solid(cand_eye, threat_eye)) {
            const float away_bonus = std::max(0.0f, -dot_xz(dirs[i], to_threat)) * 0.5f;
            const float score = 10.0f + away_bonus + (fp.is_inkable ? 0.5f : 0.0f);
            if (score > best_score) {
                best_score = score;
                *out_cover_pos = {cand.x, fp.floor_y, cand.z};
                found = true;
            }
        }
    }
    return found;
}

bool StageCollisionMesh::find_peek_step(const Vec3& my_pos, const Vec3& threat_pos, float step_dist, Vec3* out_peek_pos,
                                        float eye_h) const {
    if (!is_loaded() || !out_peek_pos) return false;
    const Vec3 to_threat = (threat_pos - my_pos).normalized_xz();
    const Vec3 right{-to_threat.z, 0.0f, to_threat.x};
    const Vec3 threat_eye{threat_pos.x, threat_pos.y + eye_h, threat_pos.z};
    const float max_up = std::max(2.5f, eye_h * 1.7f);
    const float max_drop = std::max(5.5f, eye_h * 3.5f);

    const float mults[4] = {1.0f, -1.0f, 1.8f, -1.8f};
    for (float m : mults) {
        const Vec3 dir = (m > 0.0f) ? right : (right * -1.0f);
        const float d = std::abs(m) * step_dist;
        const Vec3 cand{my_pos.x + dir.x * d, my_pos.y, my_pos.z + dir.z * d};
        const KclFloorProbe fp = probe_floor(cand.x, my_pos.y + 1.0f, cand.z, max_up, max_drop);
        if (!fp.has_walkable_floor || fp.is_water_or_void) continue;
        if (probe_wall(my_pos, dir, d, nullptr, eye_h)) continue;

        const Vec3 cand_eye{cand.x, fp.floor_y + eye_h, cand.z};
        if (!raycast_solid(cand_eye, threat_eye)) {
            *out_peek_pos = {cand.x, fp.floor_y, cand.z};
            return true;
        }
    }
    return false;
}

} // namespace offline_battle::ai
