#pragma once

#include "gambit_addrs.h"
#include "splat_mod_api.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace offline_battle {

struct DecodedImageRgba {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

struct NativeUiAssets {
    DecodedImageRgba bg_wave;
    DecodedImageRgba header_tape;
    DecodedImageRgba cursor_squid;
    DecodedImageRgba row_plate;
    std::array<DecodedImageRgba, 4> rule_pics{}; // 0=TurfWar, 1=SplatZones, 2=TowerControl, 3=Rainmaker
};

using DetileGx2Fn = bool (*)(uint32_t w_elem, uint32_t h_elem, uint32_t pitch_elem, uint32_t bpe, uint32_t tile_mode,
                             uint32_t swizzle, const uint8_t* tiled, size_t tiled_size, uint8_t* out);

/**
 * Loads all 16 official stage preview thumbnails (00..15), Random Stage badge,
 * and native Splatoon UI textures from Layout.pack (Yaz0 -> SARC -> BFLIM -> GX2 detile)
 * and manages their GPU texture handles cleanly for the UI renderer.
 */
class StagePreviewCache {
public:
    static StagePreviewCache& instance();

    void set_mods_dir(const std::string& mods_dir);
    void ensure_uploaded(const SplatModUi* ui);
    void shutdown();

    uint64_t stage_texture(int stage_id) const;
    uint64_t random_texture() const { return random_tex_; }
    uint64_t bg_wave_texture() const { return bg_wave_tex_; }
    uint64_t header_tape_texture() const { return header_tape_tex_; }
    uint64_t cursor_squid_texture() const { return cursor_squid_tex_; }
    uint64_t row_plate_texture() const { return row_plate_tex_; }
    uint64_t rule_texture(BattleRule rule) const;
    bool is_loaded() const { return loaded_; }

    /**
     * Standalone CPU decode test helper: extracts and decodes all 16 official stage
     * previews + Random icon from the specified Layout.pack file without requiring Vulkan.
     */
    static bool extract_all_from_pack(const std::string& layout_pack_path, DetileGx2Fn detile_fn,
                                      std::array<DecodedImageRgba, 16>& out_stages, DecodedImageRgba& out_random);

    /**
     * Standalone CPU decode test helper: extracts and decodes native Splatoon UI
     * background wave, header banner, squid cursor, row plate, and mode illustrations.
     */
    static bool extract_ui_assets_from_pack(const std::string& layout_pack_path, DetileGx2Fn detile_fn,
                                            NativeUiAssets& out_assets);

private:
    StagePreviewCache() = default;

    std::string mods_dir_;
    std::string pack_path_;
    bool cpu_decoded_ = false;
    bool loaded_ = false;
    uint64_t last_epoch_ = 0;

    std::array<DecodedImageRgba, 16> decoded_stages_{};
    DecodedImageRgba decoded_random_{};
    NativeUiAssets decoded_ui_{};

    std::array<uint64_t, 16> stage_tex_{};
    uint64_t random_tex_ = 0;
    uint64_t bg_wave_tex_ = 0;
    uint64_t header_tape_tex_ = 0;
    uint64_t cursor_squid_tex_ = 0;
    uint64_t row_plate_tex_ = 0;
    std::array<uint64_t, 4> rule_tex_{};

    const SplatModUiEx* last_ex_ = nullptr;
    void* last_ui_user_ = nullptr;
};

} // namespace offline_battle
