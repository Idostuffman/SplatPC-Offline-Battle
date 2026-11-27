#pragma once

#include "ai_types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace offline_battle::ai {

struct KclRayHit {
    bool hit = false;
    float t = 1.0f;
    Vec3 pos{};
    Vec3 normal{};
    uint16_t flag = 0;
    bool inkable_wall = false;
    bool is_grate = false;
    bool is_water = false;
};

struct KclFloorProbe {
    bool has_walkable_floor = false;
    bool is_water_or_void = false;
    bool is_grate = false;
    bool is_inkable = false;
    float floor_y = 0.0f;
    float drop_delta = 0.0f; // ref_y - floor_y when floor exists
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

/**
 * Native Splatoon v288 stage collision mesh loader and fast 64x64 XZ grid raycaster.
 * Decodes the big-endian Wii U KCL v2 binary geometry directly from Fld_*.szs archives
 * without unpacking the ~60 MB FRES render payload.
 */
class StageCollisionMesh {
public:
    StageCollisionMesh() = default;

    void clear();

    /** Resolves content/Model/Fld_<stage>.szs from mods_dir or working directory and loads its KCL. */
    bool load_for_stage(const std::string& mods_dir, const std::string& internal_stage_name);

    /** Partial-Yaz0 + SARC extracts and indexes the .kcl collision file inside a stage .szs archive. */
    bool load_from_szs(const std::string& szs_path);

    /** Parses raw Wii U KCL v2 bytes and builds the 64x64 spatial index. */
    bool load_from_kcl_bytes(const uint8_t* data, size_t size);

    /** Synthetic geometry helpers for deterministic unit tests. */
    void add_floor_quad(const Vec3& mn, const Vec3& mx, float y, uint16_t flag = 0x0048u);
    void add_box(const Vec3& mn, const Vec3& mx, uint16_t flag = 0x0008u);
    void finalize_index();

    bool is_loaded() const { return loaded_ && !tris_.empty(); }
    size_t triangle_count() const { return tris_.size(); }
    Vec3 bounds_min() const { return bmin_; }
    Vec3 bounds_max() const { return bmax_; }

    /** Casts a 3D segment [start, end] against solid stage geometry; returns true if blocked. */
    bool raycast_solid(const Vec3& start, const Vec3& end, KclRayHit* out_hit = nullptr,
                       bool ignore_grates = true) const;

    /** Probes walkable ground, grates, water, and vertical drop-off directly at (x, z) relative to ref_y. */
    KclFloorProbe probe_floor(float x, float ref_y, float z, float max_step_up = 26.0f, float max_drop = 58.0f) const;

    /** Casts chest + shin horizontal feelers from origin along dir_xz up to dist units. */
    bool probe_wall(const Vec3& origin, const Vec3& dir_xz, float dist, KclRayHit* out_hit = nullptr,
                    float chest_h = 13.0f) const;

    /** Samples nearby walkable offsets that break direct LOS to threat_pos (returns true if cover found). */
    bool find_cover_step(const Vec3& my_pos, const Vec3& threat_pos, float step_dist, Vec3* out_cover_pos,
                         float eye_h = 13.0f) const;

    /** Samples nearby walkable lateral offsets that regain clear LOS to threat_pos (corner peeking). */
    bool find_peek_step(const Vec3& my_pos, const Vec3& threat_pos, float step_dist, Vec3* out_peek_pos,
                        float eye_h = 13.0f) const;

    static constexpr bool is_water_flag(uint16_t flag) { return (flag & 0x3Fu) == 0x0Cu; }
    static constexpr bool is_grate_flag(uint16_t flag) { return (flag & 0x3Fu) == 0x0Au; }
    static constexpr bool is_glass_flag(uint16_t flag) { return (flag & 0x3Fu) == 0x0Eu; }
    static constexpr bool is_inkable_floor_flag(uint16_t flag) { return (flag & 0x0040u) != 0u; }
    static constexpr bool is_inkable_wall_flag(uint16_t flag) { return (flag & 0x0080u) != 0u; }
    static constexpr bool is_invisible_barrier_flag(uint16_t flag) { return (flag & 0x0600u) != 0u; }
    static constexpr bool is_camera_only_flag(uint16_t flag) { return (flag & 0x8000u) != 0u; }

private:
    struct Triangle {
        Vec3 v0{};
        Vec3 v1{};
        Vec3 v2{};
        Vec3 normal{};
        uint16_t flag = 0;
        float min_x = 0.0f;
        float max_x = 0.0f;
        float min_y = 0.0f;
        float max_y = 0.0f;
        float min_z = 0.0f;
        float max_z = 0.0f;
    };

    static constexpr int kGridDim = 64;

    void add_triangle_raw(const Vec3& v0, const Vec3& v1, const Vec3& v2, const Vec3& normal, uint16_t flag);
    int world_x_to_cell(float x) const;
    int world_z_to_cell(float z) const;
    bool test_segment_cell_filter(const Triangle& tri, const Vec3& start, const Vec3& dir, float seg_len,
                                  bool wall_feeler, bool ignore_grates, float* out_t) const;

    bool loaded_ = false;
    Vec3 bmin_{};
    Vec3 bmax_{};
    float cell_w_ = 1.0f;
    float cell_h_ = 1.0f;
    std::vector<Triangle> tris_;
    std::array<std::vector<uint32_t>, kGridDim * kGridDim> grid_;
};

} // namespace offline_battle::ai
