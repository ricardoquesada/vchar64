/****************************************************************************
Copyright 2026 Ricardo Quesada

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
****************************************************************************/

// Stateless 5-stage asset optimization planner for VChar64:
//   1. Remove Unused Tiles
//   2. Remove Duplicate Tiles
//   3. Remove Unused Chars
//   4. Remove Duplicate Chars
//   5. Sort Tiles (Color RAM, Palette Luminance, or Map Usage)
//
// Preserves VIC-II hardware semantics across Hi-Res, Multicolor (bit-3 1bpp/2bpp
// split in FOREGROUND_COLOR_PER_TILE and FOREGROUND_COLOR_PER_CHAR_DEF), Extended
// Color Mode (0..63 glyph pool, 0xC0 bank bits, and split-screen bytes 512..2047),
// Bitmap Hi-Res / Bitmap Multicolor (up to 4,096 chars/tiles and Screen RAM color
// planes), character materials, tile tags, tile names, and Formulaic/Arbitrary
// layout conversions.

#include "core/assetoptimizer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QColor>
#include <QSize>

#include "palette.h"

namespace {

constexpr unsigned int kEcmPhysMask = 0x3FU;
constexpr unsigned int kEcmBankMask = 0xC0U;
constexpr unsigned int kColorNibbleMask = 0x0FU;
constexpr unsigned int kMulticolorColorMask = 0x07U;

// Mutable scratchpad holding intermediate asset buffers, dimensions, and
// cursor indices across the five planning stages.
struct WorkingState {
    State::CharsetBuffer charset;
    State::TileColorsBuffer tile_colors;
    State::TileScreenColorsBuffer tile_screen_colors;
    State::CharColorsBuffer char_colors;
    State::CharScreenColorsBuffer char_screen_colors;
    std::vector<uint8_t> char_materials;
    std::vector<uint8_t> tile_tags;
    std::vector<QString> tile_names;
    State::TileProperties props { };
    std::vector<uint16_t> tile_table;
    std::vector<State::MapBuffer> maps;
    vchar64::FontKerningTable font_kerning;
    int tile_count = 0;
    int tile_width = 1;
    int tile_height = 1;
    int tile_area = 1;
    int char_count = 256;
    int max_allowed_tiles = State::kMaxArbitraryTiles;
    int char_index = 0;
    int tile_index = 0;
    bool is_ecm = false;
    bool is_bitmap = false;
    bool is_bitmap_hires = false;
    bool converted_to_arbitrary = false;
};

// Returns true when any of the 8 glyph bytes at `phys_slot` is non-zero.
[[nodiscard]] bool IsPhysGlyphNonZero(
    const State::CharsetBuffer& charset,
    int phys_slot) noexcept
{
    const size_t base = static_cast<size_t>(phys_slot) * 8U;
    for (size_t row = 0U; row < 8U; ++row) {
        if (charset[base + row] != 0U) {
            return true;
        }
    }
    return false;
}

// Reads the 8-byte glyph at `phys_slot` into an exact comparable 64-bit key.
[[nodiscard]] uint64_t ReadGlyphKey(
    const State::CharsetBuffer& charset,
    int phys_slot) noexcept
{
    uint64_t key = 0ULL;
    const size_t base = static_cast<size_t>(phys_slot) * 8U;
    std::memcpy(&key, charset.data() + base, sizeof(uint64_t));
    return key;
}

// Resolves the character index (`0..255`, or `-1` if out of bounds) at `(sub_x, sub_y)`
// within `tile_index` on `work`.
[[nodiscard]] int GetTileCellChar(
    const WorkingState& work,
    int tile_index,
    int sub_x,
    int sub_y) noexcept
{
    if (tile_index < 0 || tile_index >= work.tile_count
        || sub_x < 0 || sub_x >= work.tile_width
        || sub_y < 0 || sub_y >= work.tile_height) {
        return -1;
    }

    if (work.props.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        const size_t offset = (static_cast<size_t>(tile_index) * static_cast<size_t>(work.tile_height)
                                  + static_cast<size_t>(sub_y))
                * static_cast<size_t>(work.tile_width)
            + static_cast<size_t>(sub_x);
        if (offset >= work.tile_table.size()) {
            return -1;
        }
        return static_cast<int>(work.tile_table[offset]);
    }

    const int base_char = (work.props.interleaved == 1)
        ? (tile_index * work.tile_area)
        : tile_index;
    const int char_index = base_char
        + (sub_y * work.tile_width + sub_x) * work.props.interleaved;
    if (char_index < 0 || char_index >= work.char_count) {
        return -1;
    }
    return char_index;
}

// Marks physical glyph slots (`0..pool_size - 1`) that are either referenced by
// active tiles (or `_maps` in `1x1` non-ECM Formulaic), hold non-zero bytes, or
// are slot `0` pinned by `keep_index_zero`.
void MarkActivePhysSlots(
    const WorkingState& work,
    bool is_ecm,
    bool keep_index_zero,
    std::vector<bool>& out_active)
{
    const int pool_size = is_ecm ? State::ECM_CHAR_COUNT : work.char_count;
    out_active.assign(static_cast<size_t>(pool_size), false);

    const bool is_one_by_one_formula = (work.props.layoutMode == State::TILE_LAYOUT_FORMULA)
        && (work.tile_area == 1)
        && !is_ecm;

    if (is_one_by_one_formula) {
        for (const State::MapBuffer& map_buf : work.maps) {
            for (const uint16_t cell : map_buf) {
                if (static_cast<int>(cell) < pool_size) {
                    out_active[static_cast<size_t>(cell)] = true;
                }
            }
        }
    } else {
        for (int tile_index = 0; tile_index < work.tile_count; ++tile_index) {
            for (int sub_y = 0; sub_y < work.tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < work.tile_width; ++sub_x) {
                    const int char_index = GetTileCellChar(work, tile_index, sub_x, sub_y);
                    if (char_index >= 0 && char_index < work.char_count) {
                        const int phys = is_ecm
                            ? static_cast<int>(static_cast<unsigned int>(char_index) & kEcmPhysMask)
                            : char_index;
                        if (phys >= 0 && phys < pool_size) {
                            out_active[static_cast<size_t>(phys)] = true;
                        }
                    }
                }
            }
        }
    }

    for (int phys = 0; phys < pool_size; ++phys) {
        if (!out_active[static_cast<size_t>(phys)] && IsPhysGlyphNonZero(work.charset, phys)) {
            out_active[static_cast<size_t>(phys)] = true;
        }
    }

    if (keep_index_zero && !out_active.empty()) {
        out_active[0] = true;
    }
}

// Returns the number of active physical glyph slots in `0..pool_size - 1`,
// matching the active-slot definition in `MarkActivePhysSlots`.
[[nodiscard]] int CountActivePhysSlots(
    const WorkingState& work,
    bool is_ecm,
    bool keep_index_zero)
{
    std::vector<bool> active;
    MarkActivePhysSlots(work, is_ecm, keep_index_zero, active);
    int active_count = 0;
    for (const bool is_slot_active : active) {
        if (is_slot_active) {
            ++active_count;
        }
    }
    return active_count;
}

// Returns a blank (`0x00`) physical glyph slot to represent out-of-range
// Formulaic cells (`char_index < 0 || char_index >= work.char_count`) after converting to
// Arbitrary layout, preferring bank 0 (`0..63`) in ECM to preserve transparency.
[[nodiscard]] uint16_t FindBlankGlyphFallbackSlot(
    const WorkingState& work,
    bool is_ecm) noexcept
{
    const int pool_limit = is_ecm ? State::ECM_CHAR_COUNT : work.char_count;
    for (int slot = 0; slot < pool_limit; ++slot) {
        if (!IsPhysGlyphNonZero(work.charset, slot)) {
            return static_cast<uint16_t>(slot);
        }
    }
    return uint16_t { 0U };
}

// Materializes a `Formulaic` WorkingState into `TILE_LAYOUT_ARBITRARY` (`interleaved = 1`).
// Out-of-range Formulaic cells (`char_index < 0 || char_index >= work.char_count`) previously rendered
// blank, so they are seeded with a verified `0x00` slot rather than blindly writing `0U`
// (which would corrupt those cells if physical slot 0 contains non-zero pixels).
void ConvertToArbitrary(WorkingState& work)
{
    if (work.props.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        return;
    }

    const int clamped_count = std::clamp(work.tile_count, 1, work.max_allowed_tiles);
    const size_t table_size = static_cast<size_t>(clamped_count)
        * static_cast<size_t>(work.tile_area);
    const uint16_t blank_fallback = FindBlankGlyphFallbackSlot(work, work.is_ecm);
    std::vector<uint16_t> table(table_size, blank_fallback);

    for (int tile_index = 0; tile_index < clamped_count; ++tile_index) {
        for (int sub_y = 0; sub_y < work.tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < work.tile_width; ++sub_x) {
                const int char_index = GetTileCellChar(work, tile_index, sub_x, sub_y);
                if (char_index >= 0 && char_index < work.char_count) {
                    const size_t dst = (static_cast<size_t>(tile_index) * static_cast<size_t>(work.tile_height)
                                           + static_cast<size_t>(sub_y))
                            * static_cast<size_t>(work.tile_width)
                        + static_cast<size_t>(sub_x);
                    table[dst] = static_cast<uint16_t>(char_index);
                }
            }
        }
    }

    work.props.layoutMode = State::TILE_LAYOUT_ARBITRARY;
    work.props.interleaved = 1;
    work.props.tileCount = clamped_count;
    work.tile_count = clamped_count;
    work.tile_table = std::move(table);
    work.converted_to_arbitrary = true;
}

// Composite key for Stage 4 character deduplication capturing the 8-byte glyph,
// per-char colors (all 4 ECM banks in ECM mode), per-char materials (all 4 ECM
// banks in ECM mode), and Bitmap per-char Screen RAM color.
struct CharDedupKey {
    uint64_t glyph = 0ULL;
    std::array<uint8_t, 4> colors { };
    std::array<uint8_t, 4> materials { };
    uint8_t screen_color = 0U;

    [[nodiscard]] bool operator==(const CharDedupKey& other) const noexcept = default;
};

struct CharDedupKeyHash {
    [[nodiscard]] size_t operator()(const CharDedupKey& key) const noexcept
    {
        size_t h = std::hash<uint64_t> { }(key.glyph);
        uint64_t meta = static_cast<uint64_t>(key.screen_color);
        for (size_t i = 0U; i < 4U; ++i) {
            meta = (meta << 8U)
                | (static_cast<uint64_t>(key.colors[i]) << 4U)
                | static_cast<uint64_t>(key.materials[i]);
        }
        h ^= std::hash<uint64_t> { }(meta) + 0x9E3779B97F4A7C15ULL + (h << 6U) + (h >> 2U);
        return h;
    }
};

// Builds a composite deduplication key for physical glyph slot `phys`.
// In ECM, all 4 logical screen-code banks (`phys`, `phys+64`, `phys+128`, `phys+192`)
// must match in `_charColors` (when `PER_CHAR_DEF`) and `_charMaterials` to merge.
[[nodiscard]] CharDedupKey BuildCharDedupKey(
    const WorkingState& work,
    int phys,
    bool is_ecm,
    State::ForegroundColorMode fg_mode) noexcept
{
    CharDedupKey key;
    key.glyph = ReadGlyphKey(work.charset, phys);
    const bool track_char_colors = (fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF);

    if (is_ecm) {
        for (int bank = 0; bank < 4; ++bank) {
            const size_t logical_idx = static_cast<size_t>(bank * State::ECM_CHAR_COUNT + phys);
            if (track_char_colors && logical_idx < work.char_colors.size()) {
                key.colors[static_cast<size_t>(bank)] = static_cast<uint8_t>(
                    work.char_colors[logical_idx] & kColorNibbleMask);
            }
            if (logical_idx < work.char_materials.size()) {
                key.materials[static_cast<size_t>(bank)] = static_cast<uint8_t>(
                    work.char_materials[logical_idx] & State::kMaxCharMaterial);
            }
        }
        return key;
    }

    const size_t idx = static_cast<size_t>(phys);
    if (track_char_colors) {
        if (!work.is_bitmap_hires && idx < work.char_colors.size()) {
            key.colors[0] = static_cast<uint8_t>(work.char_colors[idx] & kColorNibbleMask);
        }
        if (work.is_bitmap && idx < work.char_screen_colors.size()) {
            key.screen_color = work.char_screen_colors[idx];
        }
    }
    if (idx < work.char_materials.size()) {
        key.materials[0] = static_cast<uint8_t>(work.char_materials[idx] & State::kMaxCharMaterial);
    }
    return key;
}

// Remaps char-indexed buffers (`char_colors`, `char_screen_colors`, `char_materials`)
// through `phys_remap`. In ECM, all 4 logical banks (`bank * 64 + phys`) move together.
void RemapCharIndexedBuffers(
    WorkingState& work,
    const std::vector<int>& phys_remap,
    const std::vector<bool>* is_survivor,
    bool is_ecm)
{
    const int pool_size = is_ecm ? State::ECM_CHAR_COUNT : work.char_count;
    const int bank_count = is_ecm ? 4 : 1;

    State::CharColorsBuffer new_char_colors = State::makeDefaultCharColorsBuffer(work.char_count);
    State::CharScreenColorsBuffer new_char_screen_colors;
    if (!work.char_screen_colors.empty()) {
        new_char_screen_colors = State::makeDefaultCharScreenColorsBuffer(work.char_count);
    }
    std::vector<uint8_t> new_char_materials;
    if (!work.char_materials.empty()) {
        new_char_materials.assign(static_cast<size_t>(work.char_count), uint8_t { 0U });
    }

    for (int phys = 0; phys < pool_size; ++phys) {
        const size_t slot = static_cast<size_t>(phys);
        if (is_survivor != nullptr && !(*is_survivor)[slot]) {
            continue;
        }
        const int dst_phys = phys_remap[slot];
        if (dst_phys < 0 || dst_phys >= pool_size) {
            continue;
        }
        for (int bank = 0; bank < bank_count; ++bank) {
            const size_t src_idx = static_cast<size_t>(bank * State::ECM_CHAR_COUNT + phys);
            const size_t dst_idx = static_cast<size_t>(bank * State::ECM_CHAR_COUNT + dst_phys);
            if (src_idx < work.char_colors.size() && dst_idx < new_char_colors.size()) {
                new_char_colors[dst_idx] = work.char_colors[src_idx];
            }
            if (!new_char_screen_colors.empty()
                && src_idx < work.char_screen_colors.size()
                && dst_idx < new_char_screen_colors.size()) {
                new_char_screen_colors[dst_idx] = work.char_screen_colors[src_idx];
            }
            if (!new_char_materials.empty()
                && src_idx < work.char_materials.size()
                && dst_idx < new_char_materials.size()) {
                new_char_materials[dst_idx] = work.char_materials[src_idx];
            }
        }
    }

    work.char_colors = std::move(new_char_colors);
    if (!new_char_screen_colors.empty()) {
        work.char_screen_colors = std::move(new_char_screen_colors);
    }
    if (!new_char_materials.empty()) {
        const bool any_non_zero = std::any_of(
            new_char_materials.begin(),
            new_char_materials.end(),
            [](uint8_t m) { return (m & State::kMaxCharMaterial) != 0U; });
        work.char_materials = any_non_zero ? std::move(new_char_materials) : std::vector<uint8_t> { };
    }
}

// Builds a binary canonical key capturing every sub-cell's ECM bank + 8-byte physical
// glyph + per-char colors/material and the tile's gated Color RAM, Screen RAM, and tag bytes.
// Dormant color entries in `GLOBAL`/`PER_CHAR` modes are masked to `0` so they do
// not block deduplication, whereas `PER_TILE` and `PER_CHAR_DEF` retain active color planes.
[[nodiscard]] std::string BuildTileKey(
    const WorkingState& work,
    int tile_index,
    bool is_ecm,
    State::ForegroundColorMode fg_mode)
{
    const size_t key_bytes = static_cast<size_t>(work.tile_area) * 12U + 3U;
    std::string key;
    key.resize(key_bytes, '\0');

    const bool track_per_char_def = (fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    size_t write_pos = 0U;
    for (int sub_y = 0; sub_y < work.tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < work.tile_width; ++sub_x) {
            const int char_index = GetTileCellChar(work, tile_index, sub_x, sub_y);
            if (char_index >= 0 && char_index < work.char_count) {
                const uint8_t bank = is_ecm
                    ? static_cast<uint8_t>(static_cast<unsigned int>(char_index) & kEcmBankMask)
                    : 0U;
                const int phys = is_ecm
                    ? static_cast<int>(static_cast<unsigned int>(char_index) & kEcmPhysMask)
                    : char_index;
                key[write_pos++] = static_cast<char>(bank);
                const size_t glyph_base = static_cast<size_t>(phys) * 8U;
                std::memcpy(key.data() + write_pos, work.charset.data() + glyph_base, 8U);
                write_pos += 8U;

                const size_t char_idx_sz = static_cast<size_t>(char_index);
                uint8_t sub_color = 0U;
                uint8_t sub_screen_color = 0U;
                if (track_per_char_def) {
                    if (!work.is_bitmap_hires && char_idx_sz < work.char_colors.size()) {
                        sub_color = static_cast<uint8_t>(work.char_colors[char_idx_sz] & kColorNibbleMask);
                    }
                    if (work.is_bitmap && char_idx_sz < work.char_screen_colors.size()) {
                        sub_screen_color = work.char_screen_colors[char_idx_sz];
                    }
                }
                const uint8_t sub_material = (char_idx_sz < work.char_materials.size())
                    ? static_cast<uint8_t>(work.char_materials[char_idx_sz] & State::kMaxCharMaterial)
                    : uint8_t { 0U };
                key[write_pos++] = static_cast<char>(sub_color);
                key[write_pos++] = static_cast<char>(sub_screen_color);
                key[write_pos++] = static_cast<char>(sub_material);
            } else {
                write_pos += 12U;
            }
        }
    }

    uint8_t color_key = 0U;
    uint8_t screen_color_key = 0U;
    if (fg_mode == State::FOREGROUND_COLOR_PER_TILE) {
        if (!work.is_bitmap_hires && static_cast<size_t>(tile_index) < work.tile_colors.size()) {
            color_key = static_cast<uint8_t>(
                static_cast<unsigned int>(work.tile_colors[static_cast<size_t>(tile_index)]) & kColorNibbleMask);
        }
        if (work.is_bitmap && static_cast<size_t>(tile_index) < work.tile_screen_colors.size()) {
            screen_color_key = work.tile_screen_colors[static_cast<size_t>(tile_index)];
        }
    }
    const uint8_t tile_tag_key = (static_cast<size_t>(tile_index) < work.tile_tags.size())
        ? work.tile_tags[static_cast<size_t>(tile_index)]
        : uint8_t { 0U };
    key[write_pos++] = static_cast<char>(color_key);
    key[write_pos++] = static_cast<char>(screen_color_key);
    key[write_pos] = static_cast<char>(tile_tag_key);
    return key;
}

// Rewrites all map cells across `maps` through `tile_remap`.
void RemapMaps(
    std::vector<State::MapBuffer>& maps,
    const std::vector<int>& tile_remap,
    int old_tile_count) noexcept
{
    for (State::MapBuffer& map_buf : maps) {
        for (uint16_t& cell : map_buf) {
            if (cell < static_cast<uint16_t>(old_tile_count)) {
                const int mapped = tile_remap[static_cast<size_t>(cell)];
                cell = (mapped >= 0) ? static_cast<uint16_t>(mapped) : 0U;
            } else {
                cell = 0U;
            }
        }
    }
}

// Compacts `work.tile_table`, `work.tile_colors`, `work.maps`, and `work.tile_index`
// to contain only the tile indices listed in `survivors` in order.
void CompactSurvivingTiles(
    WorkingState& work,
    const std::vector<int>& survivors,
    const std::vector<int>& tile_remap)
{
    const int old_count = work.tile_count;
    const int new_count = static_cast<int>(survivors.size());

    if (work.props.layoutMode == State::TILE_LAYOUT_FORMULA) {
        ConvertToArbitrary(work);
    }

    const size_t area_sz = static_cast<size_t>(work.tile_area);
    std::vector<uint16_t> new_table(static_cast<size_t>(new_count) * area_sz, uint16_t { 0U });
    State::TileColorsBuffer new_colors = State::makeDefaultTileColorsBuffer(work.max_allowed_tiles);
    State::TileScreenColorsBuffer new_screen_colors = State::makeDefaultTileScreenColorsBuffer(work.max_allowed_tiles);
    std::vector<uint8_t> new_tile_tags;
    if (!work.tile_tags.empty()) {
        new_tile_tags.assign(static_cast<size_t>(new_count), uint8_t { 0U });
    }
    std::vector<QString> new_tile_names;
    if (!work.tile_names.empty()) {
        new_tile_names.resize(static_cast<size_t>(new_count));
    }

    for (int new_idx = 0; new_idx < new_count; ++new_idx) {
        const int old_idx = survivors[static_cast<size_t>(new_idx)];
        const size_t src_offset = static_cast<size_t>(old_idx) * area_sz;
        const size_t dst_offset = static_cast<size_t>(new_idx) * area_sz;
        std::copy_n(work.tile_table.data() + src_offset, area_sz, new_table.data() + dst_offset);
        if (static_cast<size_t>(old_idx) < work.tile_colors.size()) {
            new_colors[static_cast<size_t>(new_idx)] = work.tile_colors[static_cast<size_t>(old_idx)];
        }
        if (static_cast<size_t>(old_idx) < work.tile_screen_colors.size()) {
            new_screen_colors[static_cast<size_t>(new_idx)] = work.tile_screen_colors[static_cast<size_t>(old_idx)];
        }
        if (!new_tile_tags.empty() && static_cast<size_t>(old_idx) < work.tile_tags.size()) {
            new_tile_tags[static_cast<size_t>(new_idx)] = work.tile_tags[static_cast<size_t>(old_idx)];
        }
        if (!new_tile_names.empty() && static_cast<size_t>(old_idx) < work.tile_names.size()) {
            new_tile_names[static_cast<size_t>(new_idx)] = work.tile_names[static_cast<size_t>(old_idx)];
        }
    }

    RemapMaps(work.maps, tile_remap, old_count);
    work.font_kerning.remapTilesFromSurvivors(survivors, new_count, work.tile_width * 8);

    if (work.tile_index >= 0 && work.tile_index < old_count
        && tile_remap[static_cast<size_t>(work.tile_index)] >= 0) {
        work.tile_index = tile_remap[static_cast<size_t>(work.tile_index)];
    } else {
        work.tile_index = 0;
    }

    work.tile_count = new_count;
    work.props.tileCount = new_count;
    work.tile_table = std::move(new_table);
    work.tile_colors = std::move(new_colors);
    work.tile_screen_colors = std::move(new_screen_colors);
    if (!new_tile_tags.empty()) {
        const bool any_tag = std::any_of(new_tile_tags.begin(), new_tile_tags.end(), [](uint8_t t) { return t != 0U; });
        work.tile_tags = any_tag ? std::move(new_tile_tags) : std::vector<uint8_t> { };
    }
    if (!new_tile_names.empty()) {
        const bool any_name = std::any_of(new_tile_names.begin(), new_tile_names.end(), [](const QString& n) { return !n.isEmpty(); });
        work.tile_names = any_name ? std::move(new_tile_names) : std::vector<QString> { };
    }
}

// Stage 1: Removes tiles never referenced in any map `_maps[0..N-1]`.
void ApplyUnusedTilesStage(
    WorkingState& work,
    bool keep_index_zero,
    vchar64::AssetOptimizationStats& stats)
{
    const int old_count = work.tile_count;
    if (old_count <= 1) {
        return;
    }

    std::vector<bool> used(static_cast<size_t>(old_count), false);
    for (const State::MapBuffer& map_buf : work.maps) {
        for (const uint16_t cell : map_buf) {
            if (cell < static_cast<uint16_t>(old_count)) {
                used[static_cast<size_t>(cell)] = true;
            }
        }
    }

    if (keep_index_zero) {
        used[0] = true;
    }

    std::vector<int> survivors;
    survivors.reserve(static_cast<size_t>(old_count));
    std::vector<int> tile_remap(static_cast<size_t>(old_count), -1);

    for (int tile_index = 0; tile_index < old_count; ++tile_index) {
        if (used[static_cast<size_t>(tile_index)]) {
            tile_remap[static_cast<size_t>(tile_index)] = static_cast<int>(survivors.size());
            survivors.push_back(tile_index);
        }
    }

    // Never allow tile count to drop to zero even if maps held out-of-range cells.
    if (survivors.empty()) {
        tile_remap[0] = 0;
        survivors.push_back(0);
    }

    const int removed = old_count - static_cast<int>(survivors.size());
    if (removed <= 0) {
        return;
    }

    stats.unusedTilesRemoved += removed;
    CompactSurvivingTiles(work, survivors, tile_remap);
}

// Stage 2: Collapses visually identical tiles into their lowest-index representative.
void ApplyDuplicateTilesStage(
    WorkingState& work,
    bool is_ecm,
    State::ForegroundColorMode fg_mode,
    vchar64::AssetOptimizationStats& stats)
{
    const int old_count = work.tile_count;
    if (old_count <= 1) {
        return;
    }

    std::unordered_map<std::string, int> seen_keys;
    seen_keys.reserve(static_cast<size_t>(old_count));
    std::vector<int> survivors;
    survivors.reserve(static_cast<size_t>(old_count));
    std::vector<int> tile_remap(static_cast<size_t>(old_count), 0);

    for (int tile_index = 0; tile_index < old_count; ++tile_index) {
        const std::string key = BuildTileKey(work, tile_index, is_ecm, fg_mode);
        const auto existing = seen_keys.find(key);
        if (existing != seen_keys.end()) {
            tile_remap[static_cast<size_t>(tile_index)] = existing->second;
        } else {
            const int new_idx = static_cast<int>(survivors.size());
            seen_keys.emplace(key, new_idx);
            survivors.push_back(tile_index);
            tile_remap[static_cast<size_t>(tile_index)] = new_idx;
        }
    }

    const int removed = old_count - static_cast<int>(survivors.size());
    if (removed <= 0) {
        return;
    }

    stats.duplicateTilesRemoved += removed;
    CompactSurvivingTiles(work, survivors, tile_remap);
}

// Remaps physical character indices across `tile_table` via `phys_remap`.
// In Extended Color Mode, bits 7..6 (`0xC0`) select the per-cell background color register
// (`$D021..$D024`) while bits 5..0 (`0x3F`) index the 64-glyph pool; preserving `0xC0` keeps
// each cell's ECM background bank intact when physical glyphs move.
void RemapTileTablePhysChars(
    std::vector<uint16_t>& tile_table,
    const std::vector<int>& phys_remap,
    bool is_ecm) noexcept
{
    for (uint16_t& ch : tile_table) {
        const int old_phys = is_ecm
            ? static_cast<int>(static_cast<unsigned int>(ch) & kEcmPhysMask)
            : static_cast<int>(ch);
        if (old_phys < 0 || static_cast<size_t>(old_phys) >= phys_remap.size()) {
            continue;
        }
        const int new_phys = phys_remap[static_cast<size_t>(old_phys)];
        if (new_phys < 0) {
            continue;
        }
        if (is_ecm) {
            const unsigned int bank = static_cast<unsigned int>(ch) & kEcmBankMask;
            ch = static_cast<uint16_t>(bank | (static_cast<unsigned int>(new_phys) & kEcmPhysMask));
        } else {
            ch = static_cast<uint16_t>(new_phys);
        }
    }
}

// Updates `work.char_index` across a physical-char remap (`phys_remap`), preserving
// ECM bank bits when the slot survived and resetting to `0` if stripped.
void RemapCursorCharIndex(
    WorkingState& work,
    const std::vector<int>& phys_remap,
    bool is_ecm) noexcept
{
    const int old_phys = is_ecm
        ? static_cast<int>(static_cast<unsigned int>(work.char_index) & kEcmPhysMask)
        : std::clamp(work.char_index, 0, work.char_count - 1);
    const int new_phys = phys_remap[static_cast<size_t>(old_phys)];
    if (new_phys < 0) {
        work.char_index = 0;
        return;
    }
    if (is_ecm) {
        const unsigned int bank = static_cast<unsigned int>(work.char_index) & kEcmBankMask;
        work.char_index = static_cast<int>(bank | (static_cast<unsigned int>(new_phys) & kEcmPhysMask));
    } else {
        work.char_index = new_phys;
    }
}

// Stage 3: Strips physical glyphs not referenced by active tiles (or `_maps` in
// `1x1` non-ECM Formulaic) and packs surviving physical glyphs contiguously.
// In `1x1` non-ECM Formulaic, `_tileTable` is empty and tile `i` maps directly to char `i`,
// so inspecting `_maps` lets us compact `_charset`, `_tileColors`, `_tileScreenColors`,
// and `_maps` in place while preserving `TILE_LAYOUT_FORMULA`.
void ApplyUnusedCharsStage(
    WorkingState& work,
    bool is_ecm,
    bool keep_index_zero,
    vchar64::AssetOptimizationStats& stats)
{
    const int pool_size = is_ecm ? State::ECM_CHAR_COUNT : work.char_count;
    const bool is_one_by_one_formula = (work.props.layoutMode == State::TILE_LAYOUT_FORMULA)
        && (work.tile_area == 1)
        && !is_ecm;

    std::vector<bool> referenced(static_cast<size_t>(pool_size), false);
    if (is_one_by_one_formula) {
        for (const State::MapBuffer& map_buf : work.maps) {
            for (const uint16_t cell : map_buf) {
                if (static_cast<int>(cell) < pool_size) {
                    referenced[static_cast<size_t>(cell)] = true;
                }
            }
        }
    } else {
        for (const uint16_t ch : work.tile_table) {
            const int phys = is_ecm
                ? static_cast<int>(static_cast<unsigned int>(ch) & kEcmPhysMask)
                : static_cast<int>(ch);
            if (phys >= 0 && phys < pool_size) {
                referenced[static_cast<size_t>(phys)] = true;
            }
        }
    }

    std::vector<bool> before_active(static_cast<size_t>(pool_size), false);
    std::vector<bool> survive(static_cast<size_t>(pool_size), false);
    bool any_survive = false;
    for (int phys = 0; phys < pool_size; ++phys) {
        const size_t slot = static_cast<size_t>(phys);
        before_active[slot] = referenced[slot] || IsPhysGlyphNonZero(work.charset, phys);
        survive[slot] = referenced[slot] || (keep_index_zero && phys == 0);
        if (survive[slot]) {
            any_survive = true;
        }
    }

    if (!any_survive && !survive.empty()) {
        survive[0] = true;
    }

    std::vector<int> phys_remap(static_cast<size_t>(pool_size), -1);
    int next_slot = 0;
    const int loop_start = keep_index_zero ? 1 : 0;
    if (keep_index_zero) {
        phys_remap[0] = 0;
        next_slot = 1;
    }
    for (int phys = loop_start; phys < pool_size; ++phys) {
        if (survive[static_cast<size_t>(phys)]) {
            phys_remap[static_cast<size_t>(phys)] = next_slot++;
        }
    }

    int removed_active = 0;
    bool any_moved = false;
    for (int phys = 0; phys < pool_size; ++phys) {
        const size_t slot = static_cast<size_t>(phys);
        if (before_active[slot] && !survive[slot]) {
            ++removed_active;
        }
        if (survive[slot] && phys_remap[slot] != phys) {
            any_moved = true;
        }
    }

    if (removed_active == 0 && !any_moved) {
        return;
    }

    stats.unusedCharsRemoved += removed_active;

    // Preserve ECM split-screen bytes [512..2047] by starting from a copy of `work.charset`
    // and zeroing only the active pool [0 .. pool_size * 8 - 1].
    State::CharsetBuffer new_charset = work.charset;
    std::fill_n(new_charset.begin(), static_cast<size_t>(pool_size) * 8U, uint8_t { 0U });
    for (int phys = 0; phys < pool_size; ++phys) {
        const int dst_phys = phys_remap[static_cast<size_t>(phys)];
        if (dst_phys >= 0) {
            std::copy_n(
                work.charset.data() + static_cast<size_t>(phys) * 8U,
                8U,
                new_charset.data() + static_cast<size_t>(dst_phys) * 8U);
        }
    }
    work.charset = std::move(new_charset);
    RemapCharIndexedBuffers(work, phys_remap, nullptr, is_ecm);

    if (is_one_by_one_formula) {
        State::TileColorsBuffer new_colors = work.tile_colors;
        const size_t fill_limit = std::min(static_cast<size_t>(pool_size), new_colors.size());
        std::fill_n(new_colors.begin(), fill_limit, State::TILE_COLORS_DEFAULT);
        for (int ch = 0; ch < pool_size; ++ch) {
            const int dst = phys_remap[static_cast<size_t>(ch)];
            if (dst >= 0 && static_cast<size_t>(dst) < new_colors.size()
                && static_cast<size_t>(ch) < work.tile_colors.size()) {
                new_colors[static_cast<size_t>(dst)] = work.tile_colors[static_cast<size_t>(ch)];
            }
        }
        work.tile_colors = std::move(new_colors);

        State::TileScreenColorsBuffer new_screen_colors = work.tile_screen_colors;
        const size_t screen_fill_limit = std::min(static_cast<size_t>(pool_size), new_screen_colors.size());
        std::fill_n(new_screen_colors.begin(), screen_fill_limit, State::kDefaultScreenColor);
        for (int ch = 0; ch < pool_size; ++ch) {
            const int dst = phys_remap[static_cast<size_t>(ch)];
            if (dst >= 0 && static_cast<size_t>(dst) < new_screen_colors.size()
                && static_cast<size_t>(ch) < work.tile_screen_colors.size()) {
                new_screen_colors[static_cast<size_t>(dst)] = work.tile_screen_colors[static_cast<size_t>(ch)];
            }
        }
        work.tile_screen_colors = std::move(new_screen_colors);

        if (!work.tile_tags.empty()) {
            std::vector<uint8_t> new_tags(static_cast<size_t>(work.tile_count), uint8_t { 0U });
            for (int ch = 0; ch < pool_size; ++ch) {
                const int dst = phys_remap[static_cast<size_t>(ch)];
                if (dst >= 0 && static_cast<size_t>(dst) < new_tags.size()
                    && static_cast<size_t>(ch) < work.tile_tags.size()) {
                    new_tags[static_cast<size_t>(dst)] = work.tile_tags[static_cast<size_t>(ch)];
                }
            }
            const bool any_tag = std::any_of(new_tags.begin(), new_tags.end(), [](uint8_t t) { return t != 0U; });
            work.tile_tags = any_tag ? std::move(new_tags) : std::vector<uint8_t> { };
        }
        if (!work.tile_names.empty()) {
            std::vector<QString> new_names(static_cast<size_t>(work.tile_count));
            for (int ch = 0; ch < pool_size; ++ch) {
                const int dst = phys_remap[static_cast<size_t>(ch)];
                if (dst >= 0 && static_cast<size_t>(dst) < new_names.size()
                    && static_cast<size_t>(ch) < work.tile_names.size()) {
                    new_names[static_cast<size_t>(dst)] = work.tile_names[static_cast<size_t>(ch)];
                }
            }
            const bool any_name = std::any_of(new_names.begin(), new_names.end(), [](const QString& n) { return !n.isEmpty(); });
            work.tile_names = any_name ? std::move(new_names) : std::vector<QString> { };
        }

        RemapMaps(work.maps, phys_remap, pool_size);

        // Remap 1x1 Formulaic kerning metrics to the compacted character slots.
        std::vector<int> new_to_old(static_cast<size_t>(work.tile_count), -1);
        for (int ch = 0; ch < pool_size; ++ch) {
            const int dst = phys_remap[static_cast<size_t>(ch)];
            if (dst >= 0 && dst < work.tile_count) {
                new_to_old[static_cast<size_t>(dst)] = ch;
            }
        }
        work.font_kerning.remapTilesFromSurvivors(new_to_old, work.tile_count, work.tile_width * 8);

        if (work.tile_index >= 0 && work.tile_index < pool_size
            && phys_remap[static_cast<size_t>(work.tile_index)] >= 0) {
            work.tile_index = phys_remap[static_cast<size_t>(work.tile_index)];
        } else {
            work.tile_index = 0;
        }
        work.char_index = work.tile_index;
        return;
    }

    RemapTileTablePhysChars(work.tile_table, phys_remap, is_ecm);

    RemapCursorCharIndex(work, phys_remap, is_ecm);
}

// Returns true when `1x1` non-ECM Formulaic has two active duplicate glyphs
// with differing per-tile colors (`PER_TILE`) or tile tags, requiring conversion
// to Arbitrary layout so each tile keeps its own color/tag entries.
[[nodiscard]] bool HasPerTileDuplicateColorConflict(
    const WorkingState& work,
    const std::vector<bool>& active,
    State::ForegroundColorMode fg_mode)
{
    std::unordered_map<CharDedupKey, uint32_t, CharDedupKeyHash> seen_tile_meta;
    seen_tile_meta.reserve(static_cast<size_t>(work.char_count));
    for (int ch = 0; ch < work.char_count; ++ch) {
        if (!active[static_cast<size_t>(ch)]) {
            continue;
        }
        const CharDedupKey key = BuildCharDedupKey(work, ch, false, fg_mode);
        uint32_t meta_sig = 0U;
        if (fg_mode == State::FOREGROUND_COLOR_PER_TILE) {
            if (!work.is_bitmap_hires && static_cast<size_t>(ch) < work.tile_colors.size()) {
                meta_sig = static_cast<uint32_t>(
                    static_cast<unsigned int>(work.tile_colors[static_cast<size_t>(ch)]) & kColorNibbleMask);
            }
            if (work.is_bitmap && static_cast<size_t>(ch) < work.tile_screen_colors.size()) {
                meta_sig |= static_cast<uint32_t>(work.tile_screen_colors[static_cast<size_t>(ch)]) << 8U;
            }
        }
        if (static_cast<size_t>(ch) < work.tile_tags.size()) {
            meta_sig |= static_cast<uint32_t>(work.tile_tags[static_cast<size_t>(ch)]) << 16U;
        }
        const auto existing = seen_tile_meta.find(key);
        if (existing != seen_tile_meta.end()) {
            if (existing->second != meta_sig) {
                return true;
            }
        } else {
            seen_tile_meta.emplace(key, meta_sig);
        }
    }
    return false;
}

// Stage 4: Deduplicates active physical `8x8` glyphs while ignoring unreferenced
// trailing `0x00` blank capacity and guarding differing per-char colors/materials.
void ApplyDuplicateCharsStage(
    WorkingState& work,
    bool is_ecm,
    State::ForegroundColorMode fg_mode,
    bool keep_index_zero,
    vchar64::AssetOptimizationStats& stats)
{
    const int pool_size = is_ecm ? State::ECM_CHAR_COUNT : work.char_count;
    std::vector<bool> active;
    MarkActivePhysSlots(work, is_ecm, keep_index_zero, active);

    const bool was_one_by_one_formula = (work.props.layoutMode == State::TILE_LAYOUT_FORMULA)
        && (work.tile_area == 1)
        && !is_ecm;
    bool converted_conflict_here = false;
    std::vector<bool> pre_conflict_active = active;

    // In `1x1` non-ECM Formulaic mode, tile `i` is locked to char `i`. If two
    // duplicate glyphs carry different tile colors or tile tags, collapsing them
    // onto one physical char requires `Arbitrary` layout so each tile keeps its own metadata.
    if (was_one_by_one_formula
        && (fg_mode == State::FOREGROUND_COLOR_PER_TILE || !work.tile_tags.empty())) {
        if (HasPerTileDuplicateColorConflict(work, active, fg_mode)) {
            ConvertToArbitrary(work);
            converted_conflict_here = true;
        }
    }

    const std::vector<bool>& dedup_active = converted_conflict_here
        ? pre_conflict_active
        : active;

    std::vector<int> phys_remap(static_cast<size_t>(pool_size), -1);
    std::vector<bool> is_survivor(static_cast<size_t>(pool_size), false);
    std::unordered_map<CharDedupKey, int, CharDedupKeyHash> seen_glyphs;
    seen_glyphs.reserve(static_cast<size_t>(pool_size));

    int dup_removed = 0;
    int next_slot = 0;
    const int loop_start = keep_index_zero ? 1 : 0;

    if (keep_index_zero) {
        phys_remap[0] = 0;
        is_survivor[0] = true;
        next_slot = 1;
        if (dedup_active[0]) {
            seen_glyphs.emplace(BuildCharDedupKey(work, 0, is_ecm, fg_mode), 0);
        }
    }

    for (int phys = loop_start; phys < pool_size; ++phys) {
        const size_t slot = static_cast<size_t>(phys);
        if (!dedup_active[slot]) {
            continue;
        }
        const CharDedupKey key = BuildCharDedupKey(work, phys, is_ecm, fg_mode);
        const auto existing = seen_glyphs.find(key);
        if (existing != seen_glyphs.end()) {
            phys_remap[slot] = existing->second;
            ++dup_removed;
        } else {
            phys_remap[slot] = next_slot;
            is_survivor[slot] = true;
            seen_glyphs.emplace(key, next_slot);
            ++next_slot;
        }
    }

    if (next_slot == 0) {
        phys_remap[0] = 0;
        is_survivor[0] = true;
        next_slot = 1;
    }

    bool any_moved = false;
    for (int phys = 0; phys < pool_size; ++phys) {
        const size_t slot = static_cast<size_t>(phys);
        if (dedup_active[slot] && phys_remap[slot] != phys) {
            any_moved = true;
            break;
        }
    }

    if (dup_removed == 0 && !any_moved && !converted_conflict_here) {
        return;
    }

    stats.duplicateCharsRemoved += dup_removed;

    // Compact surviving physical glyphs while preserving ECM split-screen bytes [512..2047].
    State::CharsetBuffer new_charset = work.charset;
    std::fill_n(new_charset.begin(), static_cast<size_t>(pool_size) * 8U, uint8_t { 0U });
    for (int phys = 0; phys < pool_size; ++phys) {
        const size_t slot = static_cast<size_t>(phys);
        if (is_survivor[slot]) {
            const int dst_phys = phys_remap[slot];
            std::copy_n(
                work.charset.data() + slot * 8U,
                8U,
                new_charset.data() + static_cast<size_t>(dst_phys) * 8U);
        }
    }
    work.charset = std::move(new_charset);
    RemapCharIndexedBuffers(work, phys_remap, &is_survivor, is_ecm);

    if (work.props.layoutMode == State::TILE_LAYOUT_FORMULA) {
        // Stay 1x1 non-ECM Formulaic when colors matched or FG mode is non-PER_TILE.
        State::TileColorsBuffer new_colors = work.tile_colors;
        const size_t fill_limit = std::min(static_cast<size_t>(pool_size), new_colors.size());
        std::fill_n(new_colors.begin(), fill_limit, State::TILE_COLORS_DEFAULT);
        for (int ch = 0; ch < pool_size; ++ch) {
            const size_t slot = static_cast<size_t>(ch);
            if (is_survivor[slot]
                && static_cast<size_t>(phys_remap[slot]) < new_colors.size()
                && slot < work.tile_colors.size()) {
                new_colors[static_cast<size_t>(phys_remap[slot])] = work.tile_colors[slot];
            }
        }
        work.tile_colors = std::move(new_colors);

        State::TileScreenColorsBuffer new_screen_colors = work.tile_screen_colors;
        const size_t screen_fill_limit = std::min(static_cast<size_t>(pool_size), new_screen_colors.size());
        std::fill_n(new_screen_colors.begin(), screen_fill_limit, State::kDefaultScreenColor);
        for (int ch = 0; ch < pool_size; ++ch) {
            const size_t slot = static_cast<size_t>(ch);
            if (is_survivor[slot]
                && static_cast<size_t>(phys_remap[slot]) < new_screen_colors.size()
                && slot < work.tile_screen_colors.size()) {
                new_screen_colors[static_cast<size_t>(phys_remap[slot])] = work.tile_screen_colors[slot];
            }
        }
        work.tile_screen_colors = std::move(new_screen_colors);

        if (!work.tile_tags.empty()) {
            std::vector<uint8_t> new_tags(static_cast<size_t>(work.tile_count), uint8_t { 0U });
            for (int ch = 0; ch < pool_size; ++ch) {
                const size_t slot = static_cast<size_t>(ch);
                if (is_survivor[slot]
                    && static_cast<size_t>(phys_remap[slot]) < new_tags.size()
                    && slot < work.tile_tags.size()) {
                    new_tags[static_cast<size_t>(phys_remap[slot])] = work.tile_tags[slot];
                }
            }
            const bool any_tag = std::any_of(new_tags.begin(), new_tags.end(), [](uint8_t t) { return t != 0U; });
            work.tile_tags = any_tag ? std::move(new_tags) : std::vector<uint8_t> { };
        }
        if (!work.tile_names.empty()) {
            std::vector<QString> new_names(static_cast<size_t>(work.tile_count));
            for (int ch = 0; ch < pool_size; ++ch) {
                const size_t slot = static_cast<size_t>(ch);
                if (is_survivor[slot]
                    && static_cast<size_t>(phys_remap[slot]) < new_names.size()
                    && slot < work.tile_names.size()) {
                    new_names[static_cast<size_t>(phys_remap[slot])] = work.tile_names[slot];
                }
            }
            const bool any_name = std::any_of(new_names.begin(), new_names.end(), [](const QString& n) { return !n.isEmpty(); });
            work.tile_names = any_name ? std::move(new_names) : std::vector<QString> { };
        }

        for (State::MapBuffer& map_buf : work.maps) {
            for (uint16_t& cell : map_buf) {
                if (static_cast<int>(cell) < pool_size && phys_remap[static_cast<size_t>(cell)] >= 0) {
                    cell = static_cast<uint16_t>(phys_remap[static_cast<size_t>(cell)]);
                } else {
                    cell = 0U;
                }
            }
        }

        // Map only surviving character slots into new_to_old so dropped duplicate
        // slots never overwrite survivor kerning metrics or pairs.
        std::vector<int> new_to_old(static_cast<size_t>(work.tile_count), -1);
        for (int ch = 0; ch < pool_size; ++ch) {
            const size_t slot = static_cast<size_t>(ch);
            if (is_survivor[slot]) {
                const int dst = phys_remap[slot];
                if (dst >= 0 && dst < work.tile_count) {
                    new_to_old[static_cast<size_t>(dst)] = ch;
                }
            }
        }
        work.font_kerning.remapTilesFromSurvivors(new_to_old, work.tile_count, work.tile_width * 8);

        if (work.tile_index >= 0 && work.tile_index < pool_size
            && phys_remap[static_cast<size_t>(work.tile_index)] >= 0) {
            work.tile_index = phys_remap[static_cast<size_t>(work.tile_index)];
        } else {
            work.tile_index = 0;
        }
        work.char_index = work.tile_index;
        return;
    }

    if (converted_conflict_here) {
        int fallback_slot = -1;
        int first_active_slot = -1;
        for (int phys = 0; phys < pool_size; ++phys) {
            const size_t slot = static_cast<size_t>(phys);
            if (!dedup_active[slot]) {
                continue;
            }
            const int mapped = phys_remap[slot];
            if (first_active_slot < 0) {
                first_active_slot = mapped;
            }
            if (ReadGlyphKey(work.charset, mapped) == 0ULL) {
                fallback_slot = mapped;
                break;
            }
        }
        if (fallback_slot < 0) {
            fallback_slot = (first_active_slot >= 0) ? first_active_slot : 0;
        }

        for (int tile_index = 0; tile_index < pool_size; ++tile_index) {
            const size_t slot = static_cast<size_t>(tile_index);
            if (dedup_active[slot]) {
                work.tile_table[slot] = static_cast<uint16_t>(phys_remap[slot]);
            } else if (keep_index_zero && tile_index == 0) {
                // Keep unplaced Tile 0 pinned to blank slot 0 when `keep_index_zero` is set;
                // otherwise `fallback_slot` (which may hold a non-blank glyph) would overwrite it.
                work.tile_table[0] = 0U;
            } else {
                work.tile_table[slot] = static_cast<uint16_t>(fallback_slot);
            }
        }
        RemapCursorCharIndex(work, phys_remap, false);
        return;
    }

    RemapTileTablePhysChars(work.tile_table, phys_remap, is_ecm);

    RemapCursorCharIndex(work, phys_remap, is_ecm);
}

// Stage 5: Reorders active tiles (`[sort_start .. tile_count)`) using `std::stable_sort`.
// Color-based modes (`kColorIndex`, `kPaletteLuminance`) require `FOREGROUND_COLOR_PER_TILE`
// because `_tileColors` is dormant in `GLOBAL` and `PER_CHAR` modes.
void ApplySortTilesStage(
    WorkingState& work,
    State::CharacterMode char_mode,
    State::ForegroundColorMode fg_mode,
    vchar64::TileSortMode sort_mode,
    bool keep_index_zero,
    vchar64::AssetOptimizationStats& stats)
{
    if (sort_mode == vchar64::TileSortMode::kNone) {
        return;
    }
    if ((sort_mode == vchar64::TileSortMode::kColorIndex
            || sort_mode == vchar64::TileSortMode::kPaletteLuminance)
        && fg_mode != State::FOREGROUND_COLOR_PER_TILE) {
        return;
    }

    const int count = work.tile_count;
    const int sort_start = (keep_index_zero && count > 1) ? 1 : 0;
    if (count - sort_start <= 1) {
        return;
    }

    std::vector<uint64_t> usage;
    if (sort_mode == vchar64::TileSortMode::kMapUsageDescending) {
        usage.assign(static_cast<size_t>(count), 0ULL);
        for (const State::MapBuffer& map_buf : work.maps) {
            for (const uint16_t cell : map_buf) {
                if (cell < static_cast<uint16_t>(count)) {
                    ++usage[static_cast<size_t>(cell)];
                }
            }
        }
    }

    std::array<int, Palette::kColorCount> luma_table { };
    if (sort_mode == vchar64::TileSortMode::kPaletteLuminance) {
        for (int color_idx = 0; color_idx < Palette::kColorCount; ++color_idx) {
            const QColor& color = Palette::getColor(color_idx);
            luma_table[static_cast<size_t>(color_idx)] = 2126 * color.red()
                + 7152 * color.green()
                + 722 * color.blue();
        }
    }

    std::vector<int> order(static_cast<size_t>(count));
    std::iota(order.begin(), order.end(), 0);

    const auto read_sort_color = [&](int tile_idx) noexcept -> unsigned int {
        const size_t idx = static_cast<size_t>(tile_idx);
        if (char_mode == State::CHARACTER_MODE_BITMAP_HIRES) {
            const uint8_t screen = (idx < work.tile_screen_colors.size())
                ? work.tile_screen_colors[idx]
                : State::kDefaultScreenColor;
            return (static_cast<unsigned int>(screen) >> 4U) & kColorNibbleMask;
        }
        const uint8_t color = (idx < work.tile_colors.size())
            ? work.tile_colors[idx]
            : State::TILE_COLORS_DEFAULT;
        return static_cast<unsigned int>(color) & kColorNibbleMask;
    };

    std::stable_sort(
        order.begin() + static_cast<std::ptrdiff_t>(sort_start),
        order.end(),
        [&](int lhs, int rhs) {
            switch (sort_mode) {
            case vchar64::TileSortMode::kColorIndex: {
                return read_sort_color(lhs) < read_sort_color(rhs);
            }
            case vchar64::TileSortMode::kPaletteLuminance: {
                const unsigned int lhs_c4 = read_sort_color(lhs);
                const unsigned int rhs_c4 = read_sort_color(rhs);
                if (char_mode == State::CHARACTER_MODE_MULTICOLOR) {
                    // Group Hi-Res tiles (`0..7`) before Multicolor tiles (`8..15`); in 2bpp
                    // Multicolor mode, bits 2..0 select the palette color while bit 3 toggles 2bpp.
                    const int lhs_mc = (lhs_c4 >= 8U) ? 1 : 0;
                    const int rhs_mc = (rhs_c4 >= 8U) ? 1 : 0;
                    if (lhs_mc != rhs_mc) {
                        return lhs_mc < rhs_mc;
                    }
                    const unsigned int lhs_lookup = (lhs_mc != 0) ? (lhs_c4 & kMulticolorColorMask) : lhs_c4;
                    const unsigned int rhs_lookup = (rhs_mc != 0) ? (rhs_c4 & kMulticolorColorMask) : rhs_c4;
                    const int lhs_luma = luma_table[static_cast<size_t>(lhs_lookup)];
                    const int rhs_luma = luma_table[static_cast<size_t>(rhs_lookup)];
                    if (lhs_luma != rhs_luma) {
                        return lhs_luma < rhs_luma;
                    }
                    return lhs_c4 < rhs_c4;
                }
                const int lhs_luma = luma_table[static_cast<size_t>(lhs_c4)];
                const int rhs_luma = luma_table[static_cast<size_t>(rhs_c4)];
                if (lhs_luma != rhs_luma) {
                    return lhs_luma < rhs_luma;
                }
                return lhs_c4 < rhs_c4;
            }
            case vchar64::TileSortMode::kMapUsageDescending:
                return usage[static_cast<size_t>(lhs)] > usage[static_cast<size_t>(rhs)];
            case vchar64::TileSortMode::kNone:
                return false;
            }
            return false;
        });

    bool any_reordered = false;
    for (int tile_index = 0; tile_index < count; ++tile_index) {
        if (order[static_cast<size_t>(tile_index)] != tile_index) {
            any_reordered = true;
            break;
        }
    }
    if (!any_reordered) {
        return;
    }

    stats.tilesReordered = true;

    std::vector<int> old_to_new(static_cast<size_t>(count), 0);
    for (int new_idx = 0; new_idx < count; ++new_idx) {
        old_to_new[static_cast<size_t>(order[static_cast<size_t>(new_idx)])] = new_idx;
    }

    State::TileColorsBuffer new_colors = work.tile_colors;
    for (int new_idx = 0; new_idx < count; ++new_idx) {
        const int old_idx = order[static_cast<size_t>(new_idx)];
        if (static_cast<size_t>(new_idx) < new_colors.size()
            && static_cast<size_t>(old_idx) < work.tile_colors.size()) {
            new_colors[static_cast<size_t>(new_idx)] = work.tile_colors[static_cast<size_t>(old_idx)];
        }
    }
    work.tile_colors = std::move(new_colors);

    State::TileScreenColorsBuffer new_screen_colors = work.tile_screen_colors;
    for (int new_idx = 0; new_idx < count; ++new_idx) {
        const int old_idx = order[static_cast<size_t>(new_idx)];
        if (static_cast<size_t>(new_idx) < new_screen_colors.size()
            && static_cast<size_t>(old_idx) < work.tile_screen_colors.size()) {
            new_screen_colors[static_cast<size_t>(new_idx)] = work.tile_screen_colors[static_cast<size_t>(old_idx)];
        }
    }
    work.tile_screen_colors = std::move(new_screen_colors);

    if (!work.tile_tags.empty()) {
        std::vector<uint8_t> new_tags(static_cast<size_t>(count), uint8_t { 0U });
        for (int new_idx = 0; new_idx < count; ++new_idx) {
            const int old_idx = order[static_cast<size_t>(new_idx)];
            if (static_cast<size_t>(old_idx) < work.tile_tags.size()) {
                new_tags[static_cast<size_t>(new_idx)] = work.tile_tags[static_cast<size_t>(old_idx)];
            }
        }
        work.tile_tags = std::move(new_tags);
    }
    if (!work.tile_names.empty()) {
        std::vector<QString> new_names(static_cast<size_t>(count));
        for (int new_idx = 0; new_idx < count; ++new_idx) {
            const int old_idx = order[static_cast<size_t>(new_idx)];
            if (static_cast<size_t>(old_idx) < work.tile_names.size()) {
                new_names[static_cast<size_t>(new_idx)] = work.tile_names[static_cast<size_t>(old_idx)];
            }
        }
        work.tile_names = std::move(new_names);
    }

    if (work.props.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        const size_t area_sz = static_cast<size_t>(work.tile_area);
        std::vector<uint16_t> new_table(static_cast<size_t>(count) * area_sz, uint16_t { 0U });
        for (int new_idx = 0; new_idx < count; ++new_idx) {
            const int old_idx = order[static_cast<size_t>(new_idx)];
            std::copy_n(
                work.tile_table.data() + static_cast<size_t>(old_idx) * area_sz,
                area_sz,
                new_table.data() + static_cast<size_t>(new_idx) * area_sz);
        }
        work.tile_table = std::move(new_table);
    } else {
        // Disjoint Formulaic tiles (`interleaved == 1` or `>= maxTiles()`) own non-overlapping
        // glyph blocks, so permuting `_charset` slots alongside `_tileColors` and `_maps`
        // preserves `TILE_LAYOUT_FORMULA` without converting to `Arbitrary`.
        State::CharsetBuffer new_charset = work.charset;
        State::CharColorsBuffer new_char_colors = work.char_colors;
        State::CharScreenColorsBuffer new_char_screen_colors = work.char_screen_colors;
        std::vector<uint8_t> new_char_materials = work.char_materials;
        for (int new_idx = 0; new_idx < count; ++new_idx) {
            const int old_idx = order[static_cast<size_t>(new_idx)];
            for (int cell = 0; cell < work.tile_area; ++cell) {
                const int old_char = (work.props.interleaved == 1)
                    ? (old_idx * work.tile_area + cell)
                    : (old_idx + cell * work.props.interleaved);
                const int new_char = (work.props.interleaved == 1)
                    ? (new_idx * work.tile_area + cell)
                    : (new_idx + cell * work.props.interleaved);
                if (old_char >= 0 && old_char < work.char_count
                    && new_char >= 0 && new_char < work.char_count) {
                    const size_t old_sz = static_cast<size_t>(old_char);
                    const size_t new_sz = static_cast<size_t>(new_char);
                    std::copy_n(
                        work.charset.data() + old_sz * 8U,
                        8U,
                        new_charset.data() + new_sz * 8U);
                    if (old_sz < work.char_colors.size() && new_sz < new_char_colors.size()) {
                        new_char_colors[new_sz] = work.char_colors[old_sz];
                    }
                    if (old_sz < work.char_screen_colors.size() && new_sz < new_char_screen_colors.size()) {
                        new_char_screen_colors[new_sz] = work.char_screen_colors[old_sz];
                    }
                    if (old_sz < work.char_materials.size() && new_sz < new_char_materials.size()) {
                        new_char_materials[new_sz] = work.char_materials[old_sz];
                    }
                } else if (new_char >= 0 && new_char < work.char_count) {
                    std::fill_n(
                        new_charset.data() + static_cast<size_t>(new_char) * 8U,
                        8U,
                        uint8_t { 0U });
                }
            }
        }
        work.charset = std::move(new_charset);
        work.char_colors = std::move(new_char_colors);
        work.char_screen_colors = std::move(new_char_screen_colors);
        work.char_materials = std::move(new_char_materials);
    }

    RemapMaps(work.maps, old_to_new, count);
    work.font_kerning.remapTilesFromSurvivors(order, count, work.tile_width * 8);
    work.tile_index = old_to_new[static_cast<size_t>(work.tile_index)];

    if (work.props.layoutMode == State::TILE_LAYOUT_FORMULA) {
        const int top_left_char = (work.props.interleaved == 1)
            ? (work.tile_index * work.tile_area)
            : work.tile_index;
        work.char_index = std::clamp(top_left_char, 0, work.char_count - 1);
    }
}

} // namespace

namespace vchar64 {

std::vector<uint16_t> materializeArbitraryTileTable(
    const State& state,
    const State::TileProperties& new_props)
{
    if (new_props.layoutMode != State::TILE_LAYOUT_ARBITRARY) {
        return { };
    }

    const int new_width = new_props.size.width();
    const int new_height = new_props.size.height();
    if (new_width < 1 || new_height < 1) {
        return { };
    }

    const int new_count = std::clamp(new_props.tileCount, 1, state.maxAllowedTiles());
    const size_t new_table_size = static_cast<size_t>(new_count)
        * static_cast<size_t>(new_width)
        * static_cast<size_t>(new_height);
    std::vector<uint16_t> new_table(new_table_size, uint16_t { 0U });

    const State::TileProperties old_props = state.tileProperties();
    const int copy_tiles = std::min(state.maxTiles(), new_count);
    const int copy_width = std::min(old_props.size.width(), new_width);
    const int copy_height = std::min(old_props.size.height(), new_height);
    const int char_limit = state.activeCharCount();

    for (int tile_index = 0; tile_index < copy_tiles; ++tile_index) {
        for (int sub_y = 0; sub_y < copy_height; ++sub_y) {
            for (int sub_x = 0; sub_x < copy_width; ++sub_x) {
                const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);
                if (char_index >= 0 && char_index < char_limit) {
                    const size_t dst_offset = (static_cast<size_t>(tile_index) * static_cast<size_t>(new_height)
                                                  + static_cast<size_t>(sub_y))
                            * static_cast<size_t>(new_width)
                        + static_cast<size_t>(sub_x);
                    new_table[dst_offset] = static_cast<uint16_t>(char_index);
                }
            }
        }
    }

    return new_table;
}

AssetOptimizationPlan planAssetOptimization(
    const State& state,
    const AssetOptimizationOptions& options)
{
    AssetOptimizationPlan plan;

    const State::CharacterMode char_mode = state.characterMode();
    const State::ForegroundColorMode fg_mode = state.getForegroundColorMode();
    const bool is_ecm = (char_mode == State::CHARACTER_MODE_EXTENDED_COLOR);
    const bool is_bitmap = State::isBitmapMode(char_mode);
    const bool is_bitmap_hires = (char_mode == State::CHARACTER_MODE_BITMAP_HIRES);
    const State::TileProperties orig_props = state.tileProperties();
    const int tiles_before = std::max(1, state.maxTiles());
    const int char_count = state.activeCharCount();

    WorkingState work;
    work.charset = state.charset();
    work.tile_colors = state.tileColors();
    work.tile_screen_colors = state.tileScreenColors();
    work.char_colors = state.charColors();
    work.char_screen_colors = state.charScreenColors();
    work.char_materials = state.charMaterials();
    work.tile_tags = state.tileTags();
    work.tile_names = state.tileNames();
    work.props = orig_props;
    work.tile_table = state.tileTable();
    work.maps = state.maps();
    work.font_kerning = state.fontKerning();
    work.tile_count = tiles_before;
    work.tile_width = std::max(1, orig_props.size.width());
    work.tile_height = std::max(1, orig_props.size.height());
    work.tile_area = work.tile_width * work.tile_height;
    work.char_count = char_count;
    work.max_allowed_tiles = state.maxAllowedTiles();
    work.char_index = std::clamp(state.getCharIndex(), 0, char_count - 1);
    work.tile_index = std::clamp(state.getTileIndex(), 0, tiles_before - 1);
    work.is_ecm = is_ecm;
    work.is_bitmap = is_bitmap;
    work.is_bitmap_hires = is_bitmap_hires;

    const bool any_op_requested = options.removeUnusedTiles
        || options.removeDuplicateTiles
        || options.removeUnusedChars
        || options.removeDuplicateChars
        || (options.tileSortMode != TileSortMode::kNone
            && (options.tileSortMode == TileSortMode::kMapUsageDescending
                || fg_mode == State::FOREGROUND_COLOR_PER_TILE));

    // Convert Formulaic -> Arbitrary up front when required by:
    // - VIC-II ECM banks (`0..63` physical pool + `0xC0` bank bits),
    // - overlapping interleaved strides (`1 < interleaved < maxTiles()`),
    // - char-pool-overflowing interleaved strides (where trailing cells exceed `char_count - 1`), or
    // - multi-char compaction (`area > 1` with unused/duplicate char stripping).
    if (any_op_requested && work.props.layoutMode == State::TILE_LAYOUT_FORMULA) {
        const bool is_overlapping_interleave = (work.tile_area > 1)
            && (work.props.interleaved > 1)
            && (work.props.interleaved < tiles_before);
        const bool overflows_char_pool = (work.tile_area > 1)
            && (work.props.interleaved > 1)
            && ((tiles_before - 1) + (work.tile_area - 1) * work.props.interleaved >= char_count);
        const bool is_multi_char_op = (work.tile_area > 1)
            && (options.removeUnusedChars || options.removeDuplicateChars);
        if (is_ecm || is_overlapping_interleave || overflows_char_pool || is_multi_char_op) {
            ConvertToArbitrary(work);
        }
    }

    plan.stats.activeCharsBefore = CountActivePhysSlots(work, is_ecm, options.keepIndexZero);
    plan.stats.tilesBefore = tiles_before;

    if (any_op_requested) {
        if (options.removeUnusedTiles) {
            ApplyUnusedTilesStage(work, options.keepIndexZero, plan.stats);
        }
        if (options.removeDuplicateTiles) {
            ApplyDuplicateTilesStage(work, is_ecm, fg_mode, plan.stats);
        }
        if (options.removeUnusedChars) {
            ApplyUnusedCharsStage(work, is_ecm, options.keepIndexZero, plan.stats);
        }
        if (options.removeDuplicateChars) {
            ApplyDuplicateCharsStage(work, is_ecm, fg_mode, options.keepIndexZero, plan.stats);
        }
        if (options.tileSortMode != TileSortMode::kNone) {
            ApplySortTilesStage(
                work,
                char_mode,
                fg_mode,
                options.tileSortMode,
                options.keepIndexZero,
                plan.stats);
        }
    }

    plan.stats.activeCharsAfter = CountActivePhysSlots(work, is_ecm, options.keepIndexZero);
    plan.stats.tilesAfter = work.tile_count;
    plan.stats.convertedToArbitrary = work.converted_to_arbitrary;
    plan.stats.changed = plan.stats.convertedToArbitrary
        || (work.charset != state.charset())
        || (work.tile_colors != state.tileColors())
        || (work.tile_screen_colors != state.tileScreenColors())
        || (work.char_colors != state.charColors())
        || (work.char_screen_colors != state.charScreenColors())
        || (work.char_materials != state.charMaterials())
        || (work.tile_tags != state.tileTags())
        || (work.tile_names != state.tileNames())
        || (work.props != state.tileProperties())
        || (work.tile_table != state.tileTable())
        || (work.maps != state.maps())
        || (work.font_kerning != state.fontKerning());

    if (plan.stats.changed) {
        plan.afterSnapshot.charset = std::move(work.charset);
        plan.afterSnapshot.tileColors = std::move(work.tile_colors);
        plan.afterSnapshot.tileScreenColors = std::move(work.tile_screen_colors);
        plan.afterSnapshot.charColors = std::move(work.char_colors);
        plan.afterSnapshot.charScreenColors = std::move(work.char_screen_colors);
        plan.afterSnapshot.charMaterials = std::move(work.char_materials);
        plan.afterSnapshot.tileTags = std::move(work.tile_tags);
        plan.afterSnapshot.tileNames = std::move(work.tile_names);
        plan.afterSnapshot.tileProperties = work.props;
        plan.afterSnapshot.tileTable = std::move(work.tile_table);
        plan.afterSnapshot.maps = std::move(work.maps);
        plan.afterSnapshot.fontKerning = std::move(work.font_kerning);
        plan.afterSnapshot.charIndex = std::clamp(work.char_index, 0, char_count - 1);
        plan.afterSnapshot.tileIndex = std::clamp(work.tile_index, 0, std::max(1, work.tile_count) - 1);
    } else {
        plan.afterSnapshot.charset = state.charset();
        plan.afterSnapshot.tileColors = state.tileColors();
        plan.afterSnapshot.tileScreenColors = state.tileScreenColors();
        plan.afterSnapshot.charColors = state.charColors();
        plan.afterSnapshot.charScreenColors = state.charScreenColors();
        plan.afterSnapshot.charMaterials = state.charMaterials();
        plan.afterSnapshot.tileTags = state.tileTags();
        plan.afterSnapshot.tileNames = state.tileNames();
        plan.afterSnapshot.tileProperties = state.tileProperties();
        plan.afterSnapshot.tileTable = state.tileTable();
        plan.afterSnapshot.maps = state.maps();
        plan.afterSnapshot.fontKerning = state.fontKerning();
        plan.afterSnapshot.charIndex = state.getCharIndex();
        plan.afterSnapshot.tileIndex = state.getTileIndex();
    }

    return plan;
}

} // namespace vchar64
