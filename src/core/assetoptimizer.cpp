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

#include "core/assetoptimizer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <numeric>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QColor>
#include <QPoint>
#include <QSize>
#include <QString>

#include "core/animation.h"
#include "core/fontkerning.h"
#include "core/terrainset.h"
#include "palette.h"
#include "state.h"

namespace {

constexpr unsigned int kEcmPhysicalCharMask = 0x3FU;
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
    State::TileProperties tile_properties { };
    std::vector<uint16_t> tile_table;
    std::vector<State::MapBuffer> maps;
    vchar64::FontKerningTable font_kerning;
    vchar64::AnimationSet animation_set;
    std::vector<vchar64::TerrainSet> terrain_sets;
    int tile_count = 0;
    int max_other_bank_tile_count = 0;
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
    bool multi_bank = false;
    bool converted_to_arbitrary = false;
};

// Remaps active-bank tile kerning entries via `bank_new_to_old` while keeping
// kerning glyphs and pairs at indices `>= new_bank_tile_count` belonging to
// inactive banks in multi-bank projects.
void RemapFontKerningForBank(
    WorkingState& work,
    const std::vector<int>& bank_new_to_old,
    int old_bank_tile_count,
    int new_bank_tile_count)
{
    if (!work.font_kerning.enabled) {
        return;
    }
    const int existing_glyph_count = static_cast<int>(work.font_kerning.glyphs.size());
    const int inactive_tail = work.multi_bank
        ? std::max(
              work.max_other_bank_tile_count,
              (existing_glyph_count > old_bank_tile_count) ? existing_glyph_count : 0)
        : 0;
    const int preserved_count = std::max(new_bank_tile_count, inactive_tail);
    if (!work.multi_bank || preserved_count <= new_bank_tile_count) {
        work.font_kerning.remapTilesFromSurvivors(bank_new_to_old, new_bank_tile_count, work.tile_width * 8);
        return;
    }

    std::vector<int> full_new_to_old(static_cast<size_t>(preserved_count), -1);
    const int bank_limit = std::min(new_bank_tile_count, static_cast<int>(bank_new_to_old.size()));
    for (int i = 0; i < bank_limit; ++i) {
        full_new_to_old[static_cast<size_t>(i)] = bank_new_to_old[static_cast<size_t>(i)];
    }
    const int tail_end = std::min(preserved_count, existing_glyph_count);
    for (int i = new_bank_tile_count; i < tail_end; ++i) {
        full_new_to_old[static_cast<size_t>(i)] = i;
    }
    work.font_kerning.remapTilesFromSurvivors(full_new_to_old, preserved_count, work.tile_width * 8);
}

// Returns true when any of the 8 glyph bytes at `physical_slot` is non-zero.
[[nodiscard]] bool IsPhysicalGlyphNonZero(
    const State::CharsetBuffer& charset,
    int physical_slot) noexcept
{
    const size_t base = static_cast<size_t>(physical_slot) * 8U;
    for (size_t row = 0U; row < 8U; ++row) {
        if (charset[base + row] != 0U) {
            return true;
        }
    }
    return false;
}

// Reads the 8-byte glyph at `physical_slot` into an exact comparable 64-bit key.
[[nodiscard]] uint64_t ReadGlyphKey(
    const State::CharsetBuffer& charset,
    int physical_slot) noexcept
{
    uint64_t key = 0ULL;
    const size_t base = static_cast<size_t>(physical_slot) * 8U;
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

    if (work.tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        const size_t offset = (static_cast<size_t>(tile_index) * static_cast<size_t>(work.tile_height)
                                  + static_cast<size_t>(sub_y))
                * static_cast<size_t>(work.tile_width)
            + static_cast<size_t>(sub_x);
        if (offset >= work.tile_table.size()) {
            return -1;
        }
        return static_cast<int>(work.tile_table[offset]);
    }

    return State::formulaTileCharIndex(
        work.tile_properties,
        tile_index,
        sub_x,
        sub_y,
        work.char_count);
}

// Returns true when `work` uses a non-ECM `1x1` Formulaic layout
// (`TILE_LAYOUT_FORMULA` or `TILE_LAYOUT_FORMULA_SHEET`), where tile `i`
// maps 1:1 to character `i` without an explicit `_tileTable`.
[[nodiscard]] bool IsOneByOneNonEcmFormulaic(
    const WorkingState& work,
    bool is_ecm) noexcept
{
    return (work.tile_properties.layoutMode != State::TILE_LAYOUT_ARBITRARY)
        && (work.tile_area == 1)
        && !is_ecm;
}

// Marks physical glyph slots (`0..pool_size - 1`) that are either referenced by
// active tiles (or `_maps` in `1x1` non-ECM Formulaic), hold non-zero bytes, or
// are slot `0` pinned by `keep_index_zero`.
void MarkActivePhysicalSlots(
    const WorkingState& work,
    bool is_ecm,
    bool keep_index_zero,
    std::vector<bool>& out_active)
{
    const int pool_size = is_ecm ? State::ECM_CHAR_COUNT : work.char_count;
    out_active.assign(static_cast<size_t>(pool_size), false);

    const bool is_one_by_one_formula = IsOneByOneNonEcmFormulaic(work, is_ecm);

    if (is_one_by_one_formula) {
        for (const State::MapBuffer& map_buffer : work.maps) {
            for (const uint16_t cell : map_buffer) {
                if (static_cast<int>(cell) < pool_size) {
                    out_active[static_cast<size_t>(cell)] = true;
                }
            }
        }
        for (const vchar64::TileAnimation& animation : work.animation_set.tileAnimations) {
            if (static_cast<int>(animation.sourceTile) < pool_size) {
                out_active[static_cast<size_t>(animation.sourceTile)] = true;
            }
            for (const vchar64::TileAnimationFrame& frame : animation.frames) {
                if (static_cast<int>(frame.tileIndex) < pool_size) {
                    out_active[static_cast<size_t>(frame.tileIndex)] = true;
                }
            }
        }
    } else {
        for (int tile_index = 0; tile_index < work.tile_count; ++tile_index) {
            for (int sub_y = 0; sub_y < work.tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < work.tile_width; ++sub_x) {
                    const int char_index = GetTileCellChar(work, tile_index, sub_x, sub_y);
                    if (char_index >= 0 && char_index < work.char_count) {
                        const int physical_char = is_ecm
                            ? static_cast<int>(static_cast<unsigned int>(char_index) & kEcmPhysicalCharMask)
                            : char_index;
                        if (physical_char >= 0 && physical_char < pool_size) {
                            out_active[static_cast<size_t>(physical_char)] = true;
                        }
                    }
                }
            }
        }
    }

    for (const vchar64::CharCycleAnimation& cycle : work.animation_set.charCycles) {
        const int physical_char = is_ecm
            ? static_cast<int>(static_cast<unsigned int>(cycle.charIndex) & kEcmPhysicalCharMask)
            : static_cast<int>(cycle.charIndex);
        if (physical_char >= 0 && physical_char < pool_size) {
            out_active[static_cast<size_t>(physical_char)] = true;
        }
    }

    for (int physical_char = 0; physical_char < pool_size; ++physical_char) {
        if (!out_active[static_cast<size_t>(physical_char)]
            && IsPhysicalGlyphNonZero(work.charset, physical_char)) {
            out_active[static_cast<size_t>(physical_char)] = true;
        }
    }

    if (keep_index_zero && !out_active.empty()) {
        out_active[0] = true;
    }
}

// Returns the number of active physical glyph slots in `0..pool_size - 1`,
// matching the active-slot definition in `MarkActivePhysicalSlots`.
[[nodiscard]] int CountActivePhysicalSlots(
    const WorkingState& work,
    bool is_ecm,
    bool keep_index_zero)
{
    std::vector<bool> active;
    MarkActivePhysicalSlots(work, is_ecm, keep_index_zero, active);
    int active_count = 0;
    for (const bool is_slot_active : active) {
        if (is_slot_active) {
            ++active_count;
        }
    }
    return active_count;
}

// Returns a blank (`0x00`) physical glyph slot in `charset` to represent
// out-of-range Formulaic cells (`char_index < 0 || char_index >= char_count`)
// after converting to Arbitrary layout, preferring bank 0 (`0..63`) in ECM to
// preserve transparency.
[[nodiscard]] uint16_t FindBlankGlyphFallbackSlotForCharset(
    const State::CharsetBuffer& charset,
    int char_count,
    bool is_ecm) noexcept
{
    const int pool_limit = is_ecm ? State::ECM_CHAR_COUNT : char_count;
    for (int slot = 0; slot < pool_limit; ++slot) {
        if (!IsPhysicalGlyphNonZero(charset, slot)) {
            return static_cast<uint16_t>(slot);
        }
    }
    return uint16_t { 0U };
}

// Returns a blank (`0x00`) physical glyph slot to represent out-of-range
// Formulaic cells (`char_index < 0 || char_index >= work.char_count`) after converting to
// Arbitrary layout, preferring bank 0 (`0..63`) in ECM to preserve transparency.
[[nodiscard]] uint16_t FindBlankGlyphFallbackSlot(
    const WorkingState& work,
    bool is_ecm) noexcept
{
    return FindBlankGlyphFallbackSlotForCharset(work.charset, work.char_count, is_ecm);
}

// Materializes a Formulaic `State::CharsetBank` into `TILE_LAYOUT_ARBITRARY`
// (`interleaved = 1`) using `state.maxTilesForBank(bank_index)` and a verified
// blank-glyph fallback from `bank.charset` for out-of-range Formulaic cells.
// Updates both `bank.tileCount` and `bank.tileTable`.
void MaterializeFormulaicBankToArbitrary(
    const State& state,
    int bank_index,
    const State::TileProperties& source_properties,
    State::CharsetBank& bank)
{
    const int tile_width = std::max(1, source_properties.size.width());
    const int tile_height = std::max(1, source_properties.size.height());
    const size_t tile_area = static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height);
    const int expected_tiles = std::clamp(
        state.maxTilesForBank(bank_index),
        1,
        state.maxAllowedTiles());
    const size_t expected_table_size = static_cast<size_t>(expected_tiles) * tile_area;

    const int char_count = state.activeCharCount();
    const bool is_ecm = (state.characterMode() == State::CHARACTER_MODE_EXTENDED_COLOR);
    const uint16_t blank_fallback = FindBlankGlyphFallbackSlotForCharset(
        bank.charset,
        char_count,
        is_ecm);
    std::vector<uint16_t> table(expected_table_size, blank_fallback);

    for (int tile_index = 0; tile_index < expected_tiles; ++tile_index) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int char_index = State::formulaTileCharIndex(
                    source_properties,
                    tile_index,
                    sub_x,
                    sub_y,
                    char_count);
                if (char_index >= 0 && char_index < char_count) {
                    const size_t dest_offset = (static_cast<size_t>(tile_index) * static_cast<size_t>(tile_height)
                                                   + static_cast<size_t>(sub_y))
                            * static_cast<size_t>(tile_width)
                        + static_cast<size_t>(sub_x);
                    table[dest_offset] = static_cast<uint16_t>(char_index);
                }
            }
        }
    }

    bank.tileCount = expected_tiles;
    bank.tileTable = std::move(table);
}

// Materializes a `Formulaic` WorkingState into `TILE_LAYOUT_ARBITRARY` (`interleaved = 1`).
// Out-of-range Formulaic cells (`char_index < 0 || char_index >= work.char_count`) previously rendered
// blank, so they are seeded with a verified `0x00` slot rather than blindly writing `0U`
// (which would corrupt those cells if physical slot 0 contains non-zero pixels).
void ConvertToArbitrary(WorkingState& work)
{
    if (work.tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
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
                    const size_t dest_offset = (static_cast<size_t>(tile_index) * static_cast<size_t>(work.tile_height)
                                                   + static_cast<size_t>(sub_y))
                            * static_cast<size_t>(work.tile_width)
                        + static_cast<size_t>(sub_x);
                    table[dest_offset] = static_cast<uint16_t>(char_index);
                }
            }
        }
    }

    work.tile_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
    work.tile_properties.interleaved = 1;
    work.tile_properties.tileCount = clamped_count;
    work.tile_count = clamped_count;
    work.tile_table = std::move(table);
    work.converted_to_arbitrary = true;
}

// Composite key for Stage 4 character deduplication capturing the 8-byte glyph,
// per-char colors (all 4 ECM banks in ECM mode), per-char materials (all 4 ECM
// banks in ECM mode), Bitmap per-char Screen RAM color, and optional
// CharCycleAnimation participation.
struct CharDedupKey {
    uint64_t glyph = 0ULL;
    std::array<uint8_t, 4> colors { };
    std::array<uint8_t, 4> materials { };
    uint8_t screen_color = 0U;
    uint32_t char_cycle_signature = 0U;

    [[nodiscard]] bool operator==(const CharDedupKey& other) const noexcept = default;
};

// Hashes a `CharDedupKey` by combining its 64-bit glyph bits with packed color,
// material, and char-cycle animation metadata.
struct CharDedupKeyHash {
    [[nodiscard]] size_t operator()(const CharDedupKey& key) const noexcept
    {
        size_t hash_value = std::hash<uint64_t> { }(key.glyph);
        uint64_t packed_metadata = static_cast<uint64_t>(key.screen_color);
        for (size_t i = 0U; i < 4U; ++i) {
            packed_metadata = (packed_metadata << 8U)
                | (static_cast<uint64_t>(key.colors[i]) << 4U)
                | static_cast<uint64_t>(key.materials[i]);
        }
        hash_value ^= std::hash<uint64_t> { }(packed_metadata)
            + 0x9E3779B97F4A7C15ULL
            + (hash_value << 6U)
            + (hash_value >> 2U);
        hash_value ^= std::hash<uint32_t> { }(key.char_cycle_signature)
            + 0x9E3779B97F4A7C15ULL
            + (hash_value << 6U)
            + (hash_value >> 2U);
        return hash_value;
    }
};

// Precomputes per-physical-slot CharCycleAnimation participation signatures so
// static glyphs never deduplicate onto cycled glyphs and distinct cycled slots
// never collapse onto one physical slot. Returns a pool-sized vector where 0
// marks an unanimated slot and non-zero uniquely identifies a cycled slot.
[[nodiscard]] std::vector<uint32_t> BuildCharCycleSignatures(
    const WorkingState& work,
    bool is_ecm)
{
    const int pool_size = is_ecm ? State::ECM_CHAR_COUNT : work.char_count;
    std::vector<uint32_t> signatures(static_cast<size_t>(std::max(0, pool_size)), 0U);
    for (const vchar64::CharCycleAnimation& cycle : work.animation_set.charCycles) {
        const int physical_char = is_ecm
            ? static_cast<int>(static_cast<unsigned int>(cycle.charIndex) & kEcmPhysicalCharMask)
            : static_cast<int>(cycle.charIndex);
        if (physical_char >= 0 && physical_char < pool_size) {
            signatures[static_cast<size_t>(physical_char)] = static_cast<uint32_t>(physical_char + 1);
        }
    }
    return signatures;
}

// Precomputes per-tile TileAnimation sourceTile signatures so static tiles
// never collapse onto animated source tiles and distinct TileAnimations never
// collide onto the same sourceTile. Returns a tile_count-sized vector where 0
// marks a non-source tile and non-zero uniquely identifies a sourceTile.
[[nodiscard]] std::vector<uint32_t> BuildTileAnimationSourceSignatures(const WorkingState& work)
{
    std::vector<uint32_t> signatures(static_cast<size_t>(std::max(0, work.tile_count)), 0U);
    for (const vchar64::TileAnimation& animation : work.animation_set.tileAnimations) {
        if (animation.sourceTile < static_cast<uint16_t>(work.tile_count)) {
            signatures[static_cast<size_t>(animation.sourceTile)] = static_cast<uint32_t>(animation.sourceTile) + 1U;
        }
    }
    return signatures;
}

// Precomputes collision-free per-tile TerrainSet participation IDs so tiles
// carrying distinct autotiling masks or `emptyTile` roles are never collapsed
// together during duplicate tile or 1x1 duplicate char deduplication. Returns
// a `work.tile_count`-sized vector where 0 marks a tile with no terrain rules.
[[nodiscard]] std::vector<uint32_t> BuildTileTerrainSignatures(const WorkingState& work)
{
    const size_t tile_count = static_cast<size_t>(std::max(0, work.tile_count));
    std::vector<uint32_t> signatures(tile_count, 0U);
    if (work.terrain_sets.empty() || tile_count == 0U) {
        return signatures;
    }

    std::vector<std::vector<uint64_t>> records_per_tile(tile_count);
    for (size_t set_index = 0U; set_index < work.terrain_sets.size(); ++set_index) {
        const vchar64::TerrainSet& terrain_set = work.terrain_sets[set_index];
        if (static_cast<size_t>(terrain_set.emptyTile) < tile_count) {
            const uint64_t empty_record = (static_cast<uint64_t>(set_index) << 48U) | (uint64_t { 1U } << 47U);
            records_per_tile[static_cast<size_t>(terrain_set.emptyTile)].push_back(empty_record);
        }
        for (const auto& [tile_id, mask] : terrain_set.tileMasks) {
            if (static_cast<size_t>(tile_id) >= tile_count || mask.isEmpty()) {
                continue;
            }
            const uint64_t mask_record = (static_cast<uint64_t>(set_index) << 48U)
                | (uint64_t { 1U } << 46U)
                | (static_cast<uint64_t>(mask.baseTerrain) << 32U)
                | (static_cast<uint64_t>(mask.sides[0]) << 24U)
                | (static_cast<uint64_t>(mask.sides[1]) << 16U)
                | (static_cast<uint64_t>(mask.sides[2]) << 8U)
                | static_cast<uint64_t>(mask.sides[3]);
            records_per_tile[static_cast<size_t>(tile_id)].push_back(mask_record);
        }
    }

    std::map<std::vector<uint64_t>, uint32_t> signature_ids;
    uint32_t next_id = 1U;
    for (size_t tile_index = 0U; tile_index < tile_count; ++tile_index) {
        std::vector<uint64_t>& records = records_per_tile[tile_index];
        if (records.empty()) {
            continue;
        }
        std::sort(records.begin(), records.end());
        const auto [it, inserted] = signature_ids.emplace(std::move(records), next_id);
        if (inserted) {
            ++next_id;
        }
        signatures[tile_index] = it->second;
    }
    return signatures;
}

// Builds a composite deduplication key for physical glyph slot `physical_char`.
// In ECM, all 4 logical screen-code banks (`physical_char`, `physical_char+64`,
// `physical_char+128`, `physical_char+192`) must match in `_charColors` (when
// `PER_CHAR_DEF`) and `_charMaterials` to merge.
[[nodiscard]] CharDedupKey BuildCharDedupKey(
    const WorkingState& work,
    int physical_char,
    bool is_ecm,
    State::ForegroundColorMode foreground_mode,
    const std::vector<uint32_t>& char_cycle_signatures) noexcept
{
    CharDedupKey key;
    key.glyph = ReadGlyphKey(work.charset, physical_char);
    if (physical_char >= 0 && static_cast<size_t>(physical_char) < char_cycle_signatures.size()) {
        key.char_cycle_signature = char_cycle_signatures[static_cast<size_t>(physical_char)];
    }
    const bool track_char_colors = (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF);

    if (is_ecm) {
        for (int bank = 0; bank < 4; ++bank) {
            const size_t logical_index = static_cast<size_t>(bank * State::ECM_CHAR_COUNT + physical_char);
            if (track_char_colors && logical_index < work.char_colors.size()) {
                key.colors[static_cast<size_t>(bank)] = static_cast<uint8_t>(
                    work.char_colors[logical_index] & kColorNibbleMask);
            }
            if (logical_index < work.char_materials.size()) {
                key.materials[static_cast<size_t>(bank)] = static_cast<uint8_t>(
                    work.char_materials[logical_index] & State::kMaxCharMaterial);
            }
        }
        return key;
    }

    const size_t char_slot = static_cast<size_t>(physical_char);
    if (track_char_colors) {
        if (!work.is_bitmap_hires && char_slot < work.char_colors.size()) {
            key.colors[0] = static_cast<uint8_t>(work.char_colors[char_slot] & kColorNibbleMask);
        }
        if (work.is_bitmap && char_slot < work.char_screen_colors.size()) {
            key.screen_color = work.char_screen_colors[char_slot];
        }
    }
    if (char_slot < work.char_materials.size()) {
        key.materials[0] = static_cast<uint8_t>(work.char_materials[char_slot] & State::kMaxCharMaterial);
    }
    return key;
}

// Remaps char-indexed buffers (`char_colors`, `char_screen_colors`, `char_materials`)
// through `physical_remap`. In ECM, all 4 logical banks (`bank * 64 + physical_char`) move together.
void RemapCharIndexedBuffers(
    WorkingState& work,
    const std::vector<int>& physical_remap,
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

    for (int physical_char = 0; physical_char < pool_size; ++physical_char) {
        const size_t slot = static_cast<size_t>(physical_char);
        if (is_survivor != nullptr && !(*is_survivor)[slot]) {
            continue;
        }
        const int dest_physical_char = physical_remap[slot];
        if (dest_physical_char < 0 || dest_physical_char >= pool_size) {
            continue;
        }
        for (int bank = 0; bank < bank_count; ++bank) {
            const size_t source_index = static_cast<size_t>(bank * State::ECM_CHAR_COUNT + physical_char);
            const size_t dest_index = static_cast<size_t>(bank * State::ECM_CHAR_COUNT + dest_physical_char);
            if (source_index < work.char_colors.size() && dest_index < new_char_colors.size()) {
                new_char_colors[dest_index] = work.char_colors[source_index];
            }
            if (!new_char_screen_colors.empty()
                && source_index < work.char_screen_colors.size()
                && dest_index < new_char_screen_colors.size()) {
                new_char_screen_colors[dest_index] = work.char_screen_colors[source_index];
            }
            if (!new_char_materials.empty()
                && source_index < work.char_materials.size()
                && dest_index < new_char_materials.size()) {
                new_char_materials[dest_index] = work.char_materials[source_index];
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
            [](uint8_t material) { return (material & State::kMaxCharMaterial) != 0U; });
        work.char_materials = any_non_zero ? std::move(new_char_materials) : std::vector<uint8_t> { };
    }
}

// Builds a binary canonical key capturing every sub-cell's ECM bank + 8-byte physical
// glyph + per-char colors/material + char-cycle signature and the tile's gated Color RAM,
// Screen RAM, tag bytes, and tile-animation source signature.
// Dormant color entries in `GLOBAL`/`PER_CHAR` modes are masked to `0` so they do
// not block deduplication, whereas `PER_TILE` and `PER_CHAR_DEF` retain active color planes.
[[nodiscard]] std::string BuildTileKey(
    const WorkingState& work,
    int tile_index,
    bool is_ecm,
    State::ForegroundColorMode foreground_mode,
    const std::vector<uint32_t>& tile_anim_signatures,
    const std::vector<uint32_t>& tile_terrain_signatures,
    const std::vector<uint32_t>& char_cycle_signatures)
{
    const size_t key_bytes = static_cast<size_t>(work.tile_area) * 16U + 11U;
    std::string key;
    key.resize(key_bytes, '\0');

    const bool track_per_char_def = (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    size_t write_pos = 0U;
    for (int sub_y = 0; sub_y < work.tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < work.tile_width; ++sub_x) {
            const int char_index = GetTileCellChar(work, tile_index, sub_x, sub_y);
            if (char_index >= 0 && char_index < work.char_count) {
                const uint8_t bank = is_ecm
                    ? static_cast<uint8_t>(static_cast<unsigned int>(char_index) & kEcmBankMask)
                    : 0U;
                const int physical_char = is_ecm
                    ? static_cast<int>(static_cast<unsigned int>(char_index) & kEcmPhysicalCharMask)
                    : char_index;
                key[write_pos++] = static_cast<char>(bank);
                const size_t glyph_base = static_cast<size_t>(physical_char) * 8U;
                std::memcpy(key.data() + write_pos, work.charset.data() + glyph_base, 8U);
                write_pos += 8U;

                const size_t char_slot = static_cast<size_t>(char_index);
                uint8_t sub_color = 0U;
                uint8_t sub_screen_color = 0U;
                if (track_per_char_def) {
                    if (!work.is_bitmap_hires && char_slot < work.char_colors.size()) {
                        sub_color = static_cast<uint8_t>(work.char_colors[char_slot] & kColorNibbleMask);
                    }
                    if (work.is_bitmap && char_slot < work.char_screen_colors.size()) {
                        sub_screen_color = work.char_screen_colors[char_slot];
                    }
                }
                const uint8_t sub_material = (char_slot < work.char_materials.size())
                    ? static_cast<uint8_t>(work.char_materials[char_slot] & State::kMaxCharMaterial)
                    : uint8_t { 0U };
                key[write_pos++] = static_cast<char>(sub_color);
                key[write_pos++] = static_cast<char>(sub_screen_color);
                key[write_pos++] = static_cast<char>(sub_material);
                const uint32_t cycle_signature = (physical_char >= 0
                                                     && static_cast<size_t>(physical_char) < char_cycle_signatures.size())
                    ? char_cycle_signatures[static_cast<size_t>(physical_char)]
                    : 0U;
                std::memcpy(key.data() + write_pos, &cycle_signature, sizeof(uint32_t));
                write_pos += sizeof(uint32_t);
            } else {
                write_pos += 16U;
            }
        }
    }

    uint8_t color_key = 0U;
    uint8_t screen_color_key = 0U;
    if (foreground_mode == State::FOREGROUND_COLOR_PER_TILE) {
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
    const uint32_t tile_anim_signature = (tile_index >= 0
                                             && static_cast<size_t>(tile_index) < tile_anim_signatures.size())
        ? tile_anim_signatures[static_cast<size_t>(tile_index)]
        : 0U;
    const uint32_t tile_terrain_signature = (tile_index >= 0
                                                && static_cast<size_t>(tile_index) < tile_terrain_signatures.size())
        ? tile_terrain_signatures[static_cast<size_t>(tile_index)]
        : 0U;
    key[write_pos++] = static_cast<char>(color_key);
    key[write_pos++] = static_cast<char>(screen_color_key);
    key[write_pos++] = static_cast<char>(tile_tag_key);
    std::memcpy(key.data() + write_pos, &tile_anim_signature, sizeof(uint32_t));
    write_pos += sizeof(uint32_t);
    std::memcpy(key.data() + write_pos, &tile_terrain_signature, sizeof(uint32_t));
    return key;
}

// Rewrites all map cells across `maps` through `tile_remap`.
void RemapMaps(
    std::vector<State::MapBuffer>& maps,
    const std::vector<int>& tile_remap,
    int old_tile_count) noexcept
{
    for (State::MapBuffer& map_buffer : maps) {
        for (uint16_t& cell : map_buffer) {
            if (cell < static_cast<uint16_t>(old_tile_count)) {
                const int mapped = tile_remap[static_cast<size_t>(cell)];
                cell = (mapped >= 0) ? static_cast<uint16_t>(mapped) : 0U;
            } else {
                cell = 0U;
            }
        }
    }
}

// Remaps every TerrainSet's tile masks and emptyTile through `tile_remap`.
void RemapTerrainSets(
    std::vector<vchar64::TerrainSet>& terrain_sets,
    const std::vector<int>& tile_remap)
{
    for (vchar64::TerrainSet& terrain_set : terrain_sets) {
        terrain_set.remapTileIndices(tile_remap);
    }
}

// Remaps every TileAnimation's sourceTile and frame tileIndex through `tile_remap`.
void RemapTileAnimations(
    vchar64::AnimationSet& animation_set,
    const std::vector<int>& tile_remap) noexcept
{
    const auto remap_tile = [&](uint16_t tile_index) noexcept -> uint16_t {
        if (static_cast<size_t>(tile_index) < tile_remap.size()) {
            const int mapped = tile_remap[static_cast<size_t>(tile_index)];
            if (mapped >= 0) {
                return static_cast<uint16_t>(mapped);
            }
        }
        return uint16_t { 0U };
    };

    for (vchar64::TileAnimation& animation : animation_set.tileAnimations) {
        animation.sourceTile = remap_tile(animation.sourceTile);
        for (vchar64::TileAnimationFrame& frame : animation.frames) {
            frame.tileIndex = remap_tile(frame.tileIndex);
        }
    }
}

// Remaps every CharCycleAnimation's charIndex through `physical_remap`,
// preserving ECM background bank bits (0xC0) when `is_ecm` is true.
void RemapCharCycleAnimations(
    vchar64::AnimationSet& animation_set,
    const std::vector<int>& physical_remap,
    bool is_ecm) noexcept
{
    for (vchar64::CharCycleAnimation& cycle : animation_set.charCycles) {
        const int old_physical_char = is_ecm
            ? static_cast<int>(static_cast<unsigned int>(cycle.charIndex) & kEcmPhysicalCharMask)
            : static_cast<int>(cycle.charIndex);
        if (old_physical_char < 0 || static_cast<size_t>(old_physical_char) >= physical_remap.size()) {
            cycle.charIndex = uint16_t { 0U };
            continue;
        }
        const int new_physical_char = physical_remap[static_cast<size_t>(old_physical_char)];
        if (new_physical_char < 0) {
            cycle.charIndex = uint16_t { 0U };
            continue;
        }
        if (is_ecm) {
            const unsigned int bank = static_cast<unsigned int>(cycle.charIndex) & kEcmBankMask;
            cycle.charIndex = static_cast<uint16_t>(
                bank | (static_cast<unsigned int>(new_physical_char) & kEcmPhysicalCharMask));
        } else {
            cycle.charIndex = static_cast<uint16_t>(new_physical_char);
        }
    }
}

// Remaps 1x1 non-ECM Formulaic tile metadata (`tile_colors`, `tile_screen_colors`,
// `tile_tags`, `tile_names`), map cells, font kerning, and cursor indices through `physical_remap`.
// When `is_survivor != nullptr`, only surviving source slots copy metadata into their
// destination slot so dropped duplicates never clobber survivor entries.
void RemapFormulaOneByOneTileMetadata(
    WorkingState& work,
    const std::vector<int>& physical_remap,
    const std::vector<bool>* is_survivor,
    int pool_size)
{
    const auto should_copy = [&](int char_index) -> bool {
        const size_t slot = static_cast<size_t>(char_index);
        if (is_survivor != nullptr && !(*is_survivor)[slot]) {
            return false;
        }
        return physical_remap[slot] >= 0;
    };

    State::TileColorsBuffer new_colors = work.tile_colors;
    const size_t fill_limit = std::min(static_cast<size_t>(pool_size), new_colors.size());
    std::fill_n(new_colors.begin(), fill_limit, State::TILE_COLORS_DEFAULT);
    for (int char_index = 0; char_index < pool_size; ++char_index) {
        const size_t slot = static_cast<size_t>(char_index);
        if (!should_copy(char_index)) {
            continue;
        }
        const size_t dest_slot = static_cast<size_t>(physical_remap[slot]);
        if (dest_slot < new_colors.size() && slot < work.tile_colors.size()) {
            new_colors[dest_slot] = work.tile_colors[slot];
        }
    }
    work.tile_colors = std::move(new_colors);

    State::TileScreenColorsBuffer new_screen_colors = work.tile_screen_colors;
    const size_t screen_fill_limit = std::min(static_cast<size_t>(pool_size), new_screen_colors.size());
    std::fill_n(new_screen_colors.begin(), screen_fill_limit, State::kDefaultScreenColor);
    for (int char_index = 0; char_index < pool_size; ++char_index) {
        const size_t slot = static_cast<size_t>(char_index);
        if (!should_copy(char_index)) {
            continue;
        }
        const size_t dest_slot = static_cast<size_t>(physical_remap[slot]);
        if (dest_slot < new_screen_colors.size() && slot < work.tile_screen_colors.size()) {
            new_screen_colors[dest_slot] = work.tile_screen_colors[slot];
        }
    }
    work.tile_screen_colors = std::move(new_screen_colors);

    if (!work.tile_tags.empty()) {
        std::vector<uint8_t> new_tags(static_cast<size_t>(work.tile_count), uint8_t { 0U });
        for (int char_index = 0; char_index < pool_size; ++char_index) {
            const size_t slot = static_cast<size_t>(char_index);
            if (!should_copy(char_index)) {
                continue;
            }
            const size_t dest_slot = static_cast<size_t>(physical_remap[slot]);
            if (dest_slot < new_tags.size() && slot < work.tile_tags.size()) {
                new_tags[dest_slot] = work.tile_tags[slot];
            }
        }
        const bool any_tag = std::any_of(new_tags.begin(), new_tags.end(), [](uint8_t tag) { return tag != 0U; });
        work.tile_tags = any_tag ? std::move(new_tags) : std::vector<uint8_t> { };
    }
    if (!work.tile_names.empty()) {
        std::vector<QString> new_names(static_cast<size_t>(work.tile_count));
        for (int char_index = 0; char_index < pool_size; ++char_index) {
            const size_t slot = static_cast<size_t>(char_index);
            if (!should_copy(char_index)) {
                continue;
            }
            const size_t dest_slot = static_cast<size_t>(physical_remap[slot]);
            if (dest_slot < new_names.size() && slot < work.tile_names.size()) {
                new_names[dest_slot] = work.tile_names[slot];
            }
        }
        const bool any_name = std::any_of(
            new_names.begin(),
            new_names.end(),
            [](const QString& name) { return !name.isEmpty(); });
        work.tile_names = any_name ? std::move(new_names) : std::vector<QString> { };
    }

    RemapMaps(work.maps, physical_remap, pool_size);
    RemapTerrainSets(work.terrain_sets, physical_remap);
    RemapTileAnimations(work.animation_set, physical_remap);

    std::vector<int> new_to_old(static_cast<size_t>(work.tile_count), -1);
    for (int char_index = 0; char_index < pool_size; ++char_index) {
        if (!should_copy(char_index)) {
            continue;
        }
        const int dest_index = physical_remap[static_cast<size_t>(char_index)];
        if (dest_index >= 0 && dest_index < work.tile_count) {
            new_to_old[static_cast<size_t>(dest_index)] = char_index;
        }
    }
    RemapFontKerningForBank(work, new_to_old, work.tile_count, work.tile_count);

    if (work.tile_index >= 0 && work.tile_index < pool_size
        && physical_remap[static_cast<size_t>(work.tile_index)] >= 0) {
        work.tile_index = physical_remap[static_cast<size_t>(work.tile_index)];
    } else {
        work.tile_index = 0;
    }
    work.char_index = work.tile_index;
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

    if (work.tile_properties.layoutMode != State::TILE_LAYOUT_ARBITRARY) {
        ConvertToArbitrary(work);
    }

    const size_t tile_area_size = static_cast<size_t>(work.tile_area);
    std::vector<uint16_t> new_table(static_cast<size_t>(new_count) * tile_area_size, uint16_t { 0U });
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

    for (int new_tile_index = 0; new_tile_index < new_count; ++new_tile_index) {
        const int old_tile_index = survivors[static_cast<size_t>(new_tile_index)];
        const size_t source_offset = static_cast<size_t>(old_tile_index) * tile_area_size;
        const size_t dest_offset = static_cast<size_t>(new_tile_index) * tile_area_size;
        std::copy_n(work.tile_table.data() + source_offset, tile_area_size, new_table.data() + dest_offset);
        if (static_cast<size_t>(old_tile_index) < work.tile_colors.size()) {
            new_colors[static_cast<size_t>(new_tile_index)] = work.tile_colors[static_cast<size_t>(old_tile_index)];
        }
        if (static_cast<size_t>(old_tile_index) < work.tile_screen_colors.size()) {
            new_screen_colors[static_cast<size_t>(new_tile_index)] = work.tile_screen_colors[static_cast<size_t>(old_tile_index)];
        }
        if (!new_tile_tags.empty() && static_cast<size_t>(old_tile_index) < work.tile_tags.size()) {
            new_tile_tags[static_cast<size_t>(new_tile_index)] = work.tile_tags[static_cast<size_t>(old_tile_index)];
        }
        if (!new_tile_names.empty() && static_cast<size_t>(old_tile_index) < work.tile_names.size()) {
            new_tile_names[static_cast<size_t>(new_tile_index)] = work.tile_names[static_cast<size_t>(old_tile_index)];
        }
    }

    RemapMaps(work.maps, tile_remap, old_count);
    RemapTerrainSets(work.terrain_sets, tile_remap);
    RemapTileAnimations(work.animation_set, tile_remap);
    RemapFontKerningForBank(work, survivors, old_count, new_count);

    if (work.tile_index >= 0 && work.tile_index < old_count
        && tile_remap[static_cast<size_t>(work.tile_index)] >= 0) {
        work.tile_index = tile_remap[static_cast<size_t>(work.tile_index)];
    } else {
        work.tile_index = 0;
    }

    work.tile_count = new_count;
    work.tile_properties.tileCount = new_count;
    work.tile_table = std::move(new_table);
    work.tile_colors = std::move(new_colors);
    work.tile_screen_colors = std::move(new_screen_colors);
    if (!new_tile_tags.empty()) {
        const bool any_tag = std::any_of(new_tile_tags.begin(), new_tile_tags.end(), [](uint8_t tag) { return tag != 0U; });
        work.tile_tags = any_tag ? std::move(new_tile_tags) : std::vector<uint8_t> { };
    }
    if (!new_tile_names.empty()) {
        const bool any_name = std::any_of(
            new_tile_names.begin(),
            new_tile_names.end(),
            [](const QString& name) { return !name.isEmpty(); });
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
    for (const State::MapBuffer& map_buffer : work.maps) {
        for (const uint16_t cell : map_buffer) {
            if (cell < static_cast<uint16_t>(old_count)) {
                used[static_cast<size_t>(cell)] = true;
            }
        }
    }
    for (const vchar64::TileAnimation& animation : work.animation_set.tileAnimations) {
        if (animation.sourceTile < static_cast<uint16_t>(old_count)) {
            used[static_cast<size_t>(animation.sourceTile)] = true;
        }
        for (const vchar64::TileAnimationFrame& frame : animation.frames) {
            if (frame.tileIndex < static_cast<uint16_t>(old_count)) {
                used[static_cast<size_t>(frame.tileIndex)] = true;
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
    State::ForegroundColorMode foreground_mode,
    vchar64::AssetOptimizationStats& stats)
{
    const int old_count = work.tile_count;
    if (old_count <= 1) {
        return;
    }

    const std::vector<uint32_t> tile_anim_signatures = BuildTileAnimationSourceSignatures(work);
    const std::vector<uint32_t> tile_terrain_signatures = BuildTileTerrainSignatures(work);
    const std::vector<uint32_t> char_cycle_signatures = BuildCharCycleSignatures(work, is_ecm);

    std::unordered_map<std::string, int> seen_keys;
    seen_keys.reserve(static_cast<size_t>(old_count));
    std::vector<int> survivors;
    survivors.reserve(static_cast<size_t>(old_count));
    std::vector<int> tile_remap(static_cast<size_t>(old_count), 0);

    for (int tile_index = 0; tile_index < old_count; ++tile_index) {
        const std::string key = BuildTileKey(
            work,
            tile_index,
            is_ecm,
            foreground_mode,
            tile_anim_signatures,
            tile_terrain_signatures,
            char_cycle_signatures);
        const auto existing = seen_keys.find(key);
        if (existing != seen_keys.end()) {
            tile_remap[static_cast<size_t>(tile_index)] = existing->second;
        } else {
            const int new_tile_index = static_cast<int>(survivors.size());
            seen_keys.emplace(key, new_tile_index);
            survivors.push_back(tile_index);
            tile_remap[static_cast<size_t>(tile_index)] = new_tile_index;
        }
    }

    const int removed = old_count - static_cast<int>(survivors.size());
    if (removed <= 0) {
        return;
    }

    stats.duplicateTilesRemoved += removed;
    CompactSurvivingTiles(work, survivors, tile_remap);
}

// Remaps physical character indices across `tile_table` via `physical_remap`.
// In Extended Color Mode, bits 7..6 (`0xC0`) select the per-cell background color register
// (`$D021..$D024`) while bits 5..0 (`0x3F`) index the 64-glyph pool; preserving `0xC0` keeps
// each cell's ECM background bank intact when physical glyphs move.
void RemapTileTablePhysicalChars(
    std::vector<uint16_t>& tile_table,
    const std::vector<int>& physical_remap,
    bool is_ecm) noexcept
{
    for (uint16_t& cell_char : tile_table) {
        const int old_physical_char = is_ecm
            ? static_cast<int>(static_cast<unsigned int>(cell_char) & kEcmPhysicalCharMask)
            : static_cast<int>(cell_char);
        if (old_physical_char < 0 || static_cast<size_t>(old_physical_char) >= physical_remap.size()) {
            continue;
        }
        const int new_physical_char = physical_remap[static_cast<size_t>(old_physical_char)];
        if (new_physical_char < 0) {
            continue;
        }
        if (is_ecm) {
            const unsigned int bank = static_cast<unsigned int>(cell_char) & kEcmBankMask;
            cell_char = static_cast<uint16_t>(
                bank | (static_cast<unsigned int>(new_physical_char) & kEcmPhysicalCharMask));
        } else {
            cell_char = static_cast<uint16_t>(new_physical_char);
        }
    }
}

// Updates `work.char_index` across a physical-char remap (`physical_remap`), preserving
// ECM bank bits when the slot survived and resetting to `0` if stripped.
void RemapCursorCharIndex(
    WorkingState& work,
    const std::vector<int>& physical_remap,
    bool is_ecm) noexcept
{
    const int old_physical_char = is_ecm
        ? static_cast<int>(static_cast<unsigned int>(work.char_index) & kEcmPhysicalCharMask)
        : std::clamp(work.char_index, 0, work.char_count - 1);
    const int new_physical_char = physical_remap[static_cast<size_t>(old_physical_char)];
    if (new_physical_char < 0) {
        work.char_index = 0;
        return;
    }
    if (is_ecm) {
        const unsigned int bank = static_cast<unsigned int>(work.char_index) & kEcmBankMask;
        work.char_index = static_cast<int>(
            bank | (static_cast<unsigned int>(new_physical_char) & kEcmPhysicalCharMask));
    } else {
        work.char_index = new_physical_char;
    }
}

// Stage 3: Strips physical glyphs not referenced by active tiles (or `_maps` in
// `1x1` non-ECM Formulaic) and packs surviving physical glyphs contiguously.
// In `1x1` non-ECM Formulaic, `_tileTable` is empty and tile `i` maps directly to char `i`,
// so inspecting `_maps` lets us compact `_charset`, `_tileColors`, `_tileScreenColors`,
// and `_maps` in place while preserving Formulaic layout.
void ApplyUnusedCharsStage(
    WorkingState& work,
    bool is_ecm,
    bool keep_index_zero,
    vchar64::AssetOptimizationStats& stats)
{
    const int pool_size = is_ecm ? State::ECM_CHAR_COUNT : work.char_count;
    const bool is_one_by_one_formula = IsOneByOneNonEcmFormulaic(work, is_ecm);

    std::vector<bool> referenced(static_cast<size_t>(pool_size), false);
    if (is_one_by_one_formula) {
        for (const State::MapBuffer& map_buffer : work.maps) {
            for (const uint16_t cell : map_buffer) {
                if (static_cast<int>(cell) < pool_size) {
                    referenced[static_cast<size_t>(cell)] = true;
                }
            }
        }
        for (const vchar64::TileAnimation& animation : work.animation_set.tileAnimations) {
            if (static_cast<int>(animation.sourceTile) < pool_size) {
                referenced[static_cast<size_t>(animation.sourceTile)] = true;
            }
            for (const vchar64::TileAnimationFrame& frame : animation.frames) {
                if (static_cast<int>(frame.tileIndex) < pool_size) {
                    referenced[static_cast<size_t>(frame.tileIndex)] = true;
                }
            }
        }
    } else {
        for (const uint16_t cell_char : work.tile_table) {
            const int physical_char = is_ecm
                ? static_cast<int>(static_cast<unsigned int>(cell_char) & kEcmPhysicalCharMask)
                : static_cast<int>(cell_char);
            if (physical_char >= 0 && physical_char < pool_size) {
                referenced[static_cast<size_t>(physical_char)] = true;
            }
        }
    }
    for (const vchar64::CharCycleAnimation& cycle : work.animation_set.charCycles) {
        const int physical_char = is_ecm
            ? static_cast<int>(static_cast<unsigned int>(cycle.charIndex) & kEcmPhysicalCharMask)
            : static_cast<int>(cycle.charIndex);
        if (physical_char >= 0 && physical_char < pool_size) {
            referenced[static_cast<size_t>(physical_char)] = true;
        }
    }

    std::vector<bool> before_active(static_cast<size_t>(pool_size), false);
    std::vector<bool> survive(static_cast<size_t>(pool_size), false);
    bool any_survive = false;
    for (int physical_char = 0; physical_char < pool_size; ++physical_char) {
        const size_t slot = static_cast<size_t>(physical_char);
        before_active[slot] = referenced[slot] || IsPhysicalGlyphNonZero(work.charset, physical_char);
        survive[slot] = referenced[slot] || (keep_index_zero && physical_char == 0);
        if (survive[slot]) {
            any_survive = true;
        }
    }

    if (!any_survive && !survive.empty()) {
        survive[0] = true;
    }

    std::vector<int> physical_remap(static_cast<size_t>(pool_size), -1);
    int next_slot = 0;
    const int loop_start = keep_index_zero ? 1 : 0;
    if (keep_index_zero) {
        physical_remap[0] = 0;
        next_slot = 1;
    }
    for (int physical_char = loop_start; physical_char < pool_size; ++physical_char) {
        if (survive[static_cast<size_t>(physical_char)]) {
            physical_remap[static_cast<size_t>(physical_char)] = next_slot++;
        }
    }

    int removed_active = 0;
    bool any_moved = false;
    for (int physical_char = 0; physical_char < pool_size; ++physical_char) {
        const size_t slot = static_cast<size_t>(physical_char);
        if (before_active[slot] && !survive[slot]) {
            ++removed_active;
        }
        if (survive[slot] && physical_remap[slot] != physical_char) {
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
    for (int physical_char = 0; physical_char < pool_size; ++physical_char) {
        const int dest_physical_char = physical_remap[static_cast<size_t>(physical_char)];
        if (dest_physical_char >= 0) {
            std::copy_n(
                work.charset.data() + static_cast<size_t>(physical_char) * 8U,
                8U,
                new_charset.data() + static_cast<size_t>(dest_physical_char) * 8U);
        }
    }
    work.charset = std::move(new_charset);
    RemapCharIndexedBuffers(work, physical_remap, nullptr, is_ecm);
    RemapCharCycleAnimations(work.animation_set, physical_remap, is_ecm);

    if (is_one_by_one_formula) {
        RemapFormulaOneByOneTileMetadata(work, physical_remap, nullptr, pool_size);
        return;
    }

    RemapTileTablePhysicalChars(work.tile_table, physical_remap, is_ecm);

    RemapCursorCharIndex(work, physical_remap, is_ecm);
}

// Returns true when `1x1` non-ECM Formulaic has two active duplicate glyphs
// with differing per-tile colors (`PER_TILE`), tile tags, TileAnimation
// sourceTile participation, or TerrainSet masks/emptyTile roles, requiring
// conversion to Arbitrary layout so each tile keeps its own metadata.
[[nodiscard]] bool HasPerTileDuplicateColorConflict(
    const WorkingState& work,
    const std::vector<bool>& active,
    State::ForegroundColorMode foreground_mode,
    const std::vector<uint32_t>& char_cycle_signatures)
{
    struct TileMetadataSignature {
        uint64_t core = 0ULL;
        uint32_t terrain = 0U;

        [[nodiscard]] bool operator!=(const TileMetadataSignature& other) const noexcept
        {
            return core != other.core || terrain != other.terrain;
        }
    };

    const int tile_limit = std::min(work.char_count, work.tile_count);
    const std::vector<uint32_t> tile_anim_signatures = BuildTileAnimationSourceSignatures(work);
    const std::vector<uint32_t> tile_terrain_signatures = BuildTileTerrainSignatures(work);
    std::unordered_map<CharDedupKey, TileMetadataSignature, CharDedupKeyHash> seen_tile_metadata;
    seen_tile_metadata.reserve(static_cast<size_t>(tile_limit));
    for (int char_index = 0; char_index < tile_limit; ++char_index) {
        if (!active[static_cast<size_t>(char_index)]) {
            continue;
        }
        const CharDedupKey key = BuildCharDedupKey(
            work,
            char_index,
            false,
            foreground_mode,
            char_cycle_signatures);
        TileMetadataSignature metadata_signature { };
        if (foreground_mode == State::FOREGROUND_COLOR_PER_TILE) {
            if (!work.is_bitmap_hires && static_cast<size_t>(char_index) < work.tile_colors.size()) {
                metadata_signature.core = static_cast<uint64_t>(
                    static_cast<unsigned int>(work.tile_colors[static_cast<size_t>(char_index)]) & kColorNibbleMask);
            }
            if (work.is_bitmap && static_cast<size_t>(char_index) < work.tile_screen_colors.size()) {
                metadata_signature.core |= static_cast<uint64_t>(work.tile_screen_colors[static_cast<size_t>(char_index)]) << 8U;
            }
        }
        if (static_cast<size_t>(char_index) < work.tile_tags.size()) {
            metadata_signature.core |= static_cast<uint64_t>(work.tile_tags[static_cast<size_t>(char_index)]) << 16U;
        }
        if (static_cast<size_t>(char_index) < tile_anim_signatures.size()) {
            metadata_signature.core |= static_cast<uint64_t>(tile_anim_signatures[static_cast<size_t>(char_index)]) << 32U;
        }
        if (static_cast<size_t>(char_index) < tile_terrain_signatures.size()) {
            metadata_signature.terrain = tile_terrain_signatures[static_cast<size_t>(char_index)];
        }
        const auto existing = seen_tile_metadata.find(key);
        if (existing != seen_tile_metadata.end()) {
            if (existing->second != metadata_signature) {
                return true;
            }
        } else {
            seen_tile_metadata.emplace(key, metadata_signature);
        }
    }
    return false;
}

// Stage 4: Deduplicates active physical `8x8` glyphs while ignoring unreferenced
// trailing `0x00` blank capacity and guarding differing per-char colors/materials.
void ApplyDuplicateCharsStage(
    WorkingState& work,
    bool is_ecm,
    State::ForegroundColorMode foreground_mode,
    bool keep_index_zero,
    vchar64::AssetOptimizationStats& stats)
{
    const int pool_size = is_ecm ? State::ECM_CHAR_COUNT : work.char_count;
    std::vector<bool> active;
    MarkActivePhysicalSlots(work, is_ecm, keep_index_zero, active);
    const std::vector<uint32_t> char_cycle_signatures = BuildCharCycleSignatures(work, is_ecm);

    const bool was_one_by_one_formula = IsOneByOneNonEcmFormulaic(work, is_ecm);
    bool converted_conflict_here = false;
    std::vector<bool> pre_conflict_active = active;

    // In `1x1` non-ECM Formulaic mode, tile `i` is locked to char `i`. If two
    // duplicate glyphs carry different tile colors, tile tags, TileAnimation
    // sourceTile participation, or TerrainSet rules, collapsing them onto one
    // physical char requires `Arbitrary` layout so each tile keeps its own metadata.
    if (was_one_by_one_formula
        && (foreground_mode == State::FOREGROUND_COLOR_PER_TILE
            || !work.tile_tags.empty()
            || !work.animation_set.tileAnimations.empty()
            || !work.terrain_sets.empty())) {
        if (HasPerTileDuplicateColorConflict(work, active, foreground_mode, char_cycle_signatures)) {
            ConvertToArbitrary(work);
            converted_conflict_here = true;
        }
    }

    const std::vector<bool>& dedup_active = converted_conflict_here
        ? pre_conflict_active
        : active;

    std::vector<int> physical_remap(static_cast<size_t>(pool_size), -1);
    std::vector<bool> is_survivor(static_cast<size_t>(pool_size), false);
    std::unordered_map<CharDedupKey, int, CharDedupKeyHash> seen_glyphs;
    seen_glyphs.reserve(static_cast<size_t>(pool_size));

    int duplicates_removed = 0;
    int next_slot = 0;
    const int loop_start = keep_index_zero ? 1 : 0;

    if (keep_index_zero) {
        physical_remap[0] = 0;
        is_survivor[0] = true;
        next_slot = 1;
        if (dedup_active[0]) {
            seen_glyphs.emplace(
                BuildCharDedupKey(work, 0, is_ecm, foreground_mode, char_cycle_signatures),
                0);
        }
    }

    for (int physical_char = loop_start; physical_char < pool_size; ++physical_char) {
        const size_t slot = static_cast<size_t>(physical_char);
        if (!dedup_active[slot]) {
            continue;
        }
        const CharDedupKey key = BuildCharDedupKey(
            work,
            physical_char,
            is_ecm,
            foreground_mode,
            char_cycle_signatures);
        const auto existing = seen_glyphs.find(key);
        if (existing != seen_glyphs.end()) {
            physical_remap[slot] = existing->second;
            ++duplicates_removed;
        } else {
            physical_remap[slot] = next_slot;
            is_survivor[slot] = true;
            seen_glyphs.emplace(key, next_slot);
            ++next_slot;
        }
    }

    if (next_slot == 0) {
        physical_remap[0] = 0;
        is_survivor[0] = true;
        next_slot = 1;
    }

    bool any_moved = false;
    for (int physical_char = 0; physical_char < pool_size; ++physical_char) {
        const size_t slot = static_cast<size_t>(physical_char);
        if (dedup_active[slot] && physical_remap[slot] != physical_char) {
            any_moved = true;
            break;
        }
    }

    if (duplicates_removed == 0 && !any_moved && !converted_conflict_here) {
        return;
    }

    stats.duplicateCharsRemoved += duplicates_removed;

    // Compact surviving physical glyphs while preserving ECM split-screen bytes [512..2047].
    State::CharsetBuffer new_charset = work.charset;
    std::fill_n(new_charset.begin(), static_cast<size_t>(pool_size) * 8U, uint8_t { 0U });
    for (int physical_char = 0; physical_char < pool_size; ++physical_char) {
        const size_t slot = static_cast<size_t>(physical_char);
        if (is_survivor[slot]) {
            const int dest_physical_char = physical_remap[slot];
            std::copy_n(
                work.charset.data() + slot * 8U,
                8U,
                new_charset.data() + static_cast<size_t>(dest_physical_char) * 8U);
        }
    }
    work.charset = std::move(new_charset);
    RemapCharIndexedBuffers(work, physical_remap, &is_survivor, is_ecm);
    RemapCharCycleAnimations(work.animation_set, physical_remap, is_ecm);

    if (IsOneByOneNonEcmFormulaic(work, is_ecm)) {
        // Stay 1x1 non-ECM Formulaic when colors matched or FG mode is non-PER_TILE.
        RemapFormulaOneByOneTileMetadata(work, physical_remap, &is_survivor, pool_size);
        return;
    }

    if (converted_conflict_here) {
        int fallback_slot = -1;
        int first_active_slot = -1;
        for (int physical_char = 0; physical_char < pool_size; ++physical_char) {
            const size_t slot = static_cast<size_t>(physical_char);
            if (!dedup_active[slot]) {
                continue;
            }
            const int mapped = physical_remap[slot];
            if (first_active_slot < 0) {
                first_active_slot = mapped;
            }
            if (ReadGlyphKey(work.charset, mapped) == 0ULL) {
                fallback_slot = mapped;
                break;
            }
        }
        // When no active glyph is blank (for example, slot 0 holds '@'), point unplaced
        // blank tiles at the next free zeroed charset slot (`next_slot`) instead of
        // aliasing them onto a non-blank active glyph.
        if (fallback_slot < 0) {
            if (next_slot < pool_size) {
                fallback_slot = next_slot;
            } else {
                fallback_slot = (first_active_slot >= 0) ? first_active_slot : 0;
            }
        }

        const int table_limit = std::min(pool_size, static_cast<int>(work.tile_table.size()));
        for (int tile_index = 0; tile_index < table_limit; ++tile_index) {
            const size_t slot = static_cast<size_t>(tile_index);
            if (dedup_active[slot]) {
                work.tile_table[slot] = static_cast<uint16_t>(physical_remap[slot]);
            } else if (keep_index_zero && tile_index == 0) {
                // Keep unplaced Tile 0 pinned to blank slot 0 when `keep_index_zero` is set.
                work.tile_table[0] = 0U;
            } else {
                work.tile_table[slot] = static_cast<uint16_t>(fallback_slot);
            }
        }
        RemapCursorCharIndex(work, physical_remap, false);
        return;
    }

    RemapTileTablePhysicalChars(work.tile_table, physical_remap, is_ecm);

    RemapCursorCharIndex(work, physical_remap, is_ecm);
}

// Permutes charset glyphs, per-character colors/materials, and char-cycle
// animations across disjoint Formulaic tile slots according to `order`
// (`order[new_tile_index] == old_tile_index`).
void PermuteFormulaicTileSlots(
    WorkingState& work,
    const std::vector<int>& order,
    int tile_count)
{
    State::CharsetBuffer new_charset = work.charset;
    State::CharColorsBuffer new_char_colors = work.char_colors;
    State::CharScreenColorsBuffer new_char_screen_colors = work.char_screen_colors;
    std::vector<uint8_t> new_char_materials = work.char_materials;
    std::vector<int> char_old_to_new(static_cast<size_t>(work.char_count));
    std::iota(char_old_to_new.begin(), char_old_to_new.end(), 0);

    for (int new_tile_index = 0; new_tile_index < tile_count; ++new_tile_index) {
        const int old_tile_index = order[static_cast<size_t>(new_tile_index)];
        for (int sub_y = 0; sub_y < work.tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < work.tile_width; ++sub_x) {
                const int old_char = State::formulaTileCharIndex(
                    work.tile_properties,
                    old_tile_index,
                    sub_x,
                    sub_y,
                    work.char_count);
                const int new_char = State::formulaTileCharIndex(
                    work.tile_properties,
                    new_tile_index,
                    sub_x,
                    sub_y,
                    work.char_count);
                if (new_char < 0 || new_char >= work.char_count) {
                    continue;
                }
                const size_t new_char_slot = static_cast<size_t>(new_char);
                if (old_char < 0 || old_char >= work.char_count) {
                    std::fill_n(
                        new_charset.data() + new_char_slot * 8U,
                        8U,
                        uint8_t { 0U });
                    continue;
                }

                const size_t old_char_slot = static_cast<size_t>(old_char);
                char_old_to_new[old_char_slot] = new_char;
                std::copy_n(
                    work.charset.data() + old_char_slot * 8U,
                    8U,
                    new_charset.data() + new_char_slot * 8U);
                if (old_char_slot < work.char_colors.size() && new_char_slot < new_char_colors.size()) {
                    new_char_colors[new_char_slot] = work.char_colors[old_char_slot];
                }
                if (old_char_slot < work.char_screen_colors.size()
                    && new_char_slot < new_char_screen_colors.size()) {
                    new_char_screen_colors[new_char_slot] = work.char_screen_colors[old_char_slot];
                }
                if (old_char_slot < work.char_materials.size() && new_char_slot < new_char_materials.size()) {
                    new_char_materials[new_char_slot] = work.char_materials[old_char_slot];
                }
            }
        }
    }

    work.charset = std::move(new_charset);
    work.char_colors = std::move(new_char_colors);
    work.char_screen_colors = std::move(new_char_screen_colors);
    work.char_materials = std::move(new_char_materials);
    RemapCharCycleAnimations(work.animation_set, char_old_to_new, false);
}

// Stage 5: Reorders active tiles (`[sort_start .. tile_count)`) using `std::stable_sort`.
// Color-based modes (`kColorIndex`, `kPaletteLuminance`) require `FOREGROUND_COLOR_PER_TILE`
// because `_tileColors` is dormant in `GLOBAL` and `PER_CHAR` modes.
void ApplySortTilesStage(
    WorkingState& work,
    State::CharacterMode char_mode,
    State::ForegroundColorMode foreground_mode,
    vchar64::TileSortMode sort_mode,
    bool keep_index_zero,
    vchar64::AssetOptimizationStats& stats)
{
    if (sort_mode == vchar64::TileSortMode::kNone) {
        return;
    }
    if ((sort_mode == vchar64::TileSortMode::kColorIndex
            || sort_mode == vchar64::TileSortMode::kPaletteLuminance)
        && foreground_mode != State::FOREGROUND_COLOR_PER_TILE) {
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
        for (const State::MapBuffer& map_buffer : work.maps) {
            for (const uint16_t cell : map_buffer) {
                if (cell < static_cast<uint16_t>(count)) {
                    ++usage[static_cast<size_t>(cell)];
                }
            }
        }
    }

    std::array<int, Palette::kColorCount> luma_table { };
    if (sort_mode == vchar64::TileSortMode::kPaletteLuminance) {
        for (int color_index = 0; color_index < Palette::kColorCount; ++color_index) {
            const QColor& color = Palette::getColor(color_index);
            luma_table[static_cast<size_t>(color_index)] = 2126 * color.red()
                + 7152 * color.green()
                + 722 * color.blue();
        }
    }

    std::vector<int> order(static_cast<size_t>(count));
    std::iota(order.begin(), order.end(), 0);

    const auto read_sort_color = [&](int tile_index) noexcept -> unsigned int {
        const size_t tile_slot = static_cast<size_t>(tile_index);
        if (char_mode == State::CHARACTER_MODE_BITMAP_HIRES) {
            const uint8_t screen_color = (tile_slot < work.tile_screen_colors.size())
                ? work.tile_screen_colors[tile_slot]
                : State::kDefaultScreenColor;
            return (static_cast<unsigned int>(screen_color) >> 4U) & kColorNibbleMask;
        }
        const uint8_t color = (tile_slot < work.tile_colors.size())
            ? work.tile_colors[tile_slot]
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
                const unsigned int lhs_color = read_sort_color(lhs);
                const unsigned int rhs_color = read_sort_color(rhs);
                if (char_mode == State::CHARACTER_MODE_MULTICOLOR) {
                    // Group Hi-Res tiles (`0..7`) before Multicolor tiles (`8..15`); in 2bpp
                    // Multicolor mode, bits 2..0 select the palette color while bit 3 toggles 2bpp.
                    const int lhs_is_multicolor = (lhs_color >= 8U) ? 1 : 0;
                    const int rhs_is_multicolor = (rhs_color >= 8U) ? 1 : 0;
                    if (lhs_is_multicolor != rhs_is_multicolor) {
                        return lhs_is_multicolor < rhs_is_multicolor;
                    }
                    const unsigned int lhs_lookup = (lhs_is_multicolor != 0)
                        ? (lhs_color & kMulticolorColorMask)
                        : lhs_color;
                    const unsigned int rhs_lookup = (rhs_is_multicolor != 0)
                        ? (rhs_color & kMulticolorColorMask)
                        : rhs_color;
                    const int lhs_luma = luma_table[static_cast<size_t>(lhs_lookup)];
                    const int rhs_luma = luma_table[static_cast<size_t>(rhs_lookup)];
                    if (lhs_luma != rhs_luma) {
                        return lhs_luma < rhs_luma;
                    }
                    return lhs_color < rhs_color;
                }
                const int lhs_luma = luma_table[static_cast<size_t>(lhs_color)];
                const int rhs_luma = luma_table[static_cast<size_t>(rhs_color)];
                if (lhs_luma != rhs_luma) {
                    return lhs_luma < rhs_luma;
                }
                return lhs_color < rhs_color;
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
    for (int new_tile_index = 0; new_tile_index < count; ++new_tile_index) {
        old_to_new[static_cast<size_t>(order[static_cast<size_t>(new_tile_index)])] = new_tile_index;
    }

    State::TileColorsBuffer new_colors = work.tile_colors;
    for (int new_tile_index = 0; new_tile_index < count; ++new_tile_index) {
        const int old_tile_index = order[static_cast<size_t>(new_tile_index)];
        if (static_cast<size_t>(new_tile_index) < new_colors.size()
            && static_cast<size_t>(old_tile_index) < work.tile_colors.size()) {
            new_colors[static_cast<size_t>(new_tile_index)] = work.tile_colors[static_cast<size_t>(old_tile_index)];
        }
    }
    work.tile_colors = std::move(new_colors);

    State::TileScreenColorsBuffer new_screen_colors = work.tile_screen_colors;
    for (int new_tile_index = 0; new_tile_index < count; ++new_tile_index) {
        const int old_tile_index = order[static_cast<size_t>(new_tile_index)];
        if (static_cast<size_t>(new_tile_index) < new_screen_colors.size()
            && static_cast<size_t>(old_tile_index) < work.tile_screen_colors.size()) {
            new_screen_colors[static_cast<size_t>(new_tile_index)] = work.tile_screen_colors[static_cast<size_t>(old_tile_index)];
        }
    }
    work.tile_screen_colors = std::move(new_screen_colors);

    if (!work.tile_tags.empty()) {
        std::vector<uint8_t> new_tags(static_cast<size_t>(count), uint8_t { 0U });
        for (int new_tile_index = 0; new_tile_index < count; ++new_tile_index) {
            const int old_tile_index = order[static_cast<size_t>(new_tile_index)];
            if (static_cast<size_t>(old_tile_index) < work.tile_tags.size()) {
                new_tags[static_cast<size_t>(new_tile_index)] = work.tile_tags[static_cast<size_t>(old_tile_index)];
            }
        }
        work.tile_tags = std::move(new_tags);
    }
    if (!work.tile_names.empty()) {
        std::vector<QString> new_names(static_cast<size_t>(count));
        for (int new_tile_index = 0; new_tile_index < count; ++new_tile_index) {
            const int old_tile_index = order[static_cast<size_t>(new_tile_index)];
            if (static_cast<size_t>(old_tile_index) < work.tile_names.size()) {
                new_names[static_cast<size_t>(new_tile_index)] = work.tile_names[static_cast<size_t>(old_tile_index)];
            }
        }
        work.tile_names = std::move(new_names);
    }

    if (work.tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        const size_t tile_area_size = static_cast<size_t>(work.tile_area);
        std::vector<uint16_t> new_table(static_cast<size_t>(count) * tile_area_size, uint16_t { 0U });
        for (int new_tile_index = 0; new_tile_index < count; ++new_tile_index) {
            const int old_tile_index = order[static_cast<size_t>(new_tile_index)];
            std::copy_n(
                work.tile_table.data() + static_cast<size_t>(old_tile_index) * tile_area_size,
                tile_area_size,
                new_table.data() + static_cast<size_t>(new_tile_index) * tile_area_size);
        }
        work.tile_table = std::move(new_table);
    } else {
        // Disjoint Formulaic tiles (Linear, >= maxTiles() Interleaved, and 2D Sheet)
        // own non-overlapping glyph slots, so permuting `_charset` slots alongside
        // `_tileColors` and `_maps` preserves Formulaic layout without converting to
        // `Arbitrary`.
        PermuteFormulaicTileSlots(work, order, count);
    }

    RemapMaps(work.maps, old_to_new, count);
    RemapTerrainSets(work.terrain_sets, old_to_new);
    RemapTileAnimations(work.animation_set, old_to_new);
    RemapFontKerningForBank(work, order, count, count);
    work.tile_index = old_to_new[static_cast<size_t>(work.tile_index)];

    if (work.tile_properties.layoutMode != State::TILE_LAYOUT_ARBITRARY) {
        const int top_left_char = State::formulaTileCharIndex(
            work.tile_properties,
            work.tile_index,
            0,
            0,
            work.char_count);
        if (top_left_char >= 0) {
            work.char_index = std::clamp(top_left_char, 0, work.char_count - 1);
        }
    }
}

// Result of planning optimization for a single charset bank.
struct SingleBankPlanResult {
    State::CharsetBank after_bank;
    State::TileProperties after_tile_properties { };
    vchar64::FontKerningTable after_kerning;
    int after_char_index = 0;
    int after_tile_index = 0;
    vchar64::AssetOptimizationStats stats;
};

// Plans single-bank optimization for `bank_index` without mutating `state`.
// Isolates only map cells, terrain sets, and animations belonging to
// `bank_index` so cells and assets in other banks are never read or mutated.
// When optimization produces changes, updates `running_maps`,
// `running_animations`, and `running_terrains` directly in place so multi-bank
// passes avoid copying untouched maps across every bank iteration.
[[nodiscard]] SingleBankPlanResult PlanSingleBankOptimization(
    const State& state,
    int bank_index,
    std::vector<State::MapBuffer>& running_maps,
    vchar64::AnimationSet& running_animations,
    std::vector<vchar64::TerrainSet>& running_terrains,
    const vchar64::AssetOptimizationOptions& options)
{
    SingleBankPlanResult out;
    const State::CharacterMode char_mode = state.characterMode();
    const State::ForegroundColorMode foreground_mode = state.getForegroundColorMode();
    const bool is_ecm = (char_mode == State::CHARACTER_MODE_EXTENDED_COLOR);
    const bool is_bitmap = State::isBitmapMode(char_mode);
    const bool is_bitmap_hires = (char_mode == State::CHARACTER_MODE_BITMAP_HIRES);
    const bool multi_bank = (state.bankCount() > 1);
    const State::CharsetBank source_bank = state.captureCharsetBank(bank_index);

    State::TileProperties original_properties = state.tileProperties();
    const int tiles_before = std::max(1, state.maxTilesForBank(bank_index));
    if (original_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        original_properties.tileCount = tiles_before;
    }
    const int char_count = state.activeCharCount();

    WorkingState work;
    work.charset = source_bank.charset;
    work.tile_colors = source_bank.tileColors;
    work.tile_screen_colors = source_bank.tileScreenColors;
    work.char_colors = source_bank.charColors;
    work.char_screen_colors = source_bank.charScreenColors;
    work.char_materials = source_bank.charMaterials;
    work.tile_tags = source_bank.tileTags;
    work.tile_names = source_bank.tileNames;
    work.tile_properties = original_properties;
    work.tile_table = source_bank.tileTable;
    work.font_kerning = state.fontKerning();
    work.tile_count = tiles_before;
    int max_other_bank_tiles = 0;
    if (multi_bank) {
        const int total_banks = state.bankCount();
        for (int other_bank_index = 0; other_bank_index < total_banks; ++other_bank_index) {
            if (other_bank_index != bank_index) {
                max_other_bank_tiles = std::max(
                    max_other_bank_tiles,
                    state.maxTilesForBank(other_bank_index));
            }
        }
    }
    work.max_other_bank_tile_count = max_other_bank_tiles;
    work.tile_width = std::max(1, original_properties.size.width());
    work.tile_height = std::max(1, original_properties.size.height());
    work.tile_area = work.tile_width * work.tile_height;
    work.char_count = char_count;
    work.max_allowed_tiles = state.maxAllowedTiles();
    work.char_index = std::clamp(state.getCharIndex(), 0, char_count - 1);
    work.tile_index = std::clamp(state.getTileIndex(), 0, tiles_before - 1);
    work.is_ecm = is_ecm;
    work.is_bitmap = is_bitmap;
    work.is_bitmap_hires = is_bitmap_hires;
    work.multi_bank = multi_bank;

    // Extract only maps/cells, terrains, and animations belonging to `bank_index`.
    // Maps without per-room bank overrides use a whole-map fast path: maps assigned
    // to another bank are skipped in O(1), and maps assigned to `bank_index` operate
    // directly on their map buffer without allocating per-cell position pairs.
    std::vector<size_t> whole_map_indices;
    std::vector<std::pair<size_t, size_t>> extracted_cell_positions;
    std::vector<size_t> extracted_terrain_indices;
    std::vector<size_t> extracted_tile_anim_indices;
    std::vector<size_t> extracted_char_cycle_indices;
    if (!multi_bank) {
        work.maps = running_maps;
        work.terrain_sets = running_terrains;
        work.animation_set = running_animations;
    } else {
        State::MapBuffer override_bank_cells;
        for (size_t map_index = 0U; map_index < running_maps.size(); ++map_index) {
            const int map_index_int = static_cast<int>(map_index);
            if (!state.hasRoomBankOverrides(map_index_int)) {
                if (state.mapBankIndex(map_index_int) != bank_index) {
                    continue;
                }
                whole_map_indices.push_back(map_index);
                work.maps.push_back(running_maps[map_index]);
                continue;
            }
            const QSize map_size = state.getMapSize(map_index_int);
            const int width = map_size.width();
            const int height = map_size.height();
            const State::MapBuffer& map_buffer = running_maps[map_index];
            for (int y = 0; y < height; ++y) {
                const size_t row_base = static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = 0; x < width; ++x) {
                    const size_t linear = row_base + static_cast<size_t>(x);
                    if (linear < map_buffer.size()
                        && state.effectiveBankForCell(QPoint(x, y), map_index_int) == bank_index) {
                        extracted_cell_positions.emplace_back(map_index, linear);
                        override_bank_cells.push_back(map_buffer[linear]);
                    }
                }
            }
        }
        if (!extracted_cell_positions.empty()) {
            work.maps.push_back(std::move(override_bank_cells));
        }

        for (size_t i = 0U; i < running_terrains.size(); ++i) {
            if (running_terrains[i].bankIndex == bank_index) {
                extracted_terrain_indices.push_back(i);
                work.terrain_sets.push_back(running_terrains[i]);
            }
        }
        work.animation_set.videoStandard = running_animations.videoStandard;
        for (size_t i = 0U; i < running_animations.tileAnimations.size(); ++i) {
            if (running_animations.tileAnimations[i].bankIndex == bank_index) {
                extracted_tile_anim_indices.push_back(i);
                work.animation_set.tileAnimations.push_back(running_animations.tileAnimations[i]);
            }
        }
        for (size_t i = 0U; i < running_animations.charCycles.size(); ++i) {
            if (running_animations.charCycles[i].bankIndex == bank_index) {
                extracted_char_cycle_indices.push_back(i);
                work.animation_set.charCycles.push_back(running_animations.charCycles[i]);
            }
        }
    }

    const std::vector<State::MapBuffer> work_maps_before = work.maps;
    const std::vector<vchar64::TerrainSet> work_terrains_before = work.terrain_sets;
    const vchar64::AnimationSet work_anims_before = work.animation_set;

    const bool any_operation_requested = options.removeUnusedTiles
        || options.removeDuplicateTiles
        || options.removeUnusedChars
        || options.removeDuplicateChars
        || (options.tileSortMode != vchar64::TileSortMode::kNone
            && (options.tileSortMode == vchar64::TileSortMode::kMapUsageDescending
                || foreground_mode == State::FOREGROUND_COLOR_PER_TILE));

    bool preconverted_formulaic = false;
    if (any_operation_requested && work.tile_properties.layoutMode != State::TILE_LAYOUT_ARBITRARY) {
        const bool is_1d_formula = (work.tile_properties.layoutMode == State::TILE_LAYOUT_FORMULA);
        const bool is_overlapping_interleave = is_1d_formula
            && (work.tile_area > 1)
            && (work.tile_properties.interleaved > 1)
            && (work.tile_properties.interleaved < tiles_before);
        const bool overflows_char_pool = is_1d_formula
            && (work.tile_area > 1)
            && (work.tile_properties.interleaved > 1)
            && ((tiles_before - 1) + (work.tile_area - 1) * work.tile_properties.interleaved >= char_count);
        const bool is_multi_char_operation = (work.tile_area > 1)
            && (options.removeUnusedChars || options.removeDuplicateChars);
        if (is_ecm || is_overlapping_interleave || overflows_char_pool || is_multi_char_operation) {
            ConvertToArbitrary(work);
            preconverted_formulaic = true;
        }
    }

    out.stats.activeCharsBefore = CountActivePhysicalSlots(work, is_ecm, options.keepIndexZero);
    out.stats.tilesBefore = tiles_before;

    if (any_operation_requested) {
        if (options.removeUnusedTiles) {
            ApplyUnusedTilesStage(work, options.keepIndexZero, out.stats);
        }
        if (options.removeDuplicateTiles) {
            ApplyDuplicateTilesStage(work, is_ecm, foreground_mode, out.stats);
        }
        if (options.removeUnusedChars) {
            ApplyUnusedCharsStage(work, is_ecm, options.keepIndexZero, out.stats);
        }
        if (options.removeDuplicateChars) {
            ApplyDuplicateCharsStage(work, is_ecm, foreground_mode, options.keepIndexZero, out.stats);
        }
        if (options.tileSortMode != vchar64::TileSortMode::kNone) {
            ApplySortTilesStage(
                work,
                char_mode,
                foreground_mode,
                options.tileSortMode,
                options.keepIndexZero,
                out.stats);
        }
    }

    const bool any_stage_effect = (out.stats.unusedTilesRemoved > 0)
        || (out.stats.duplicateTilesRemoved > 0)
        || (out.stats.unusedCharsRemoved > 0)
        || (out.stats.duplicateCharsRemoved > 0)
        || out.stats.tilesReordered;
    const bool content_changed = (work.charset != source_bank.charset)
        || (work.tile_colors != source_bank.tileColors)
        || (work.tile_screen_colors != source_bank.tileScreenColors)
        || (work.char_colors != source_bank.charColors)
        || (work.char_screen_colors != source_bank.charScreenColors)
        || (work.char_materials != source_bank.charMaterials)
        || (work.tile_tags != source_bank.tileTags)
        || (work.tile_names != source_bank.tileNames)
        || (work.maps != work_maps_before)
        || (work.font_kerning != state.fontKerning())
        || (work.animation_set != work_anims_before)
        || (work.terrain_sets != work_terrains_before);

    if (preconverted_formulaic && !any_stage_effect && !content_changed) {
        work.converted_to_arbitrary = false;
        out.stats.activeCharsAfter = out.stats.activeCharsBefore;
        out.stats.tilesAfter = tiles_before;
        out.stats.convertedToArbitrary = false;
        out.stats.changed = false;
    } else {
        out.stats.activeCharsAfter = CountActivePhysicalSlots(work, is_ecm, options.keepIndexZero);
        out.stats.tilesAfter = work.tile_count;
        out.stats.convertedToArbitrary = work.converted_to_arbitrary;
        out.stats.changed = out.stats.convertedToArbitrary
            || content_changed
            || (work.tile_properties != original_properties)
            || (work.tile_table != source_bank.tileTable);
    }

    if (out.stats.changed) {
        out.after_bank.name = source_bank.name;
        out.after_bank.charset = std::move(work.charset);
        out.after_bank.tileColors = std::move(work.tile_colors);
        out.after_bank.tileScreenColors = std::move(work.tile_screen_colors);
        out.after_bank.charColors = std::move(work.char_colors);
        out.after_bank.charScreenColors = std::move(work.char_screen_colors);
        out.after_bank.charMaterials = std::move(work.char_materials);
        out.after_bank.tileTags = std::move(work.tile_tags);
        out.after_bank.tileNames = std::move(work.tile_names);
        out.after_bank.tileTable = std::move(work.tile_table);
        out.after_bank.tileCount = work.tile_count;
        out.after_tile_properties = work.tile_properties;
        out.after_kerning = std::move(work.font_kerning);
        out.after_char_index = std::clamp(work.char_index, 0, char_count - 1);
        out.after_tile_index = std::clamp(work.tile_index, 0, std::max(1, work.tile_count) - 1);

        if (!multi_bank) {
            running_maps = std::move(work.maps);
            running_terrains = std::move(work.terrain_sets);
            running_animations = std::move(work.animation_set);
        } else {
            for (size_t i = 0U; i < whole_map_indices.size(); ++i) {
                running_maps[whole_map_indices[i]] = std::move(work.maps[i]);
            }
            if (!extracted_cell_positions.empty()) {
                const State::MapBuffer& remapped_cells = work.maps[whole_map_indices.size()];
                for (size_t i = 0U; i < extracted_cell_positions.size(); ++i) {
                    const auto [map_index, linear] = extracted_cell_positions[i];
                    running_maps[map_index][linear] = remapped_cells[i];
                }
            }
            for (size_t i = 0U; i < extracted_terrain_indices.size(); ++i) {
                running_terrains[extracted_terrain_indices[i]] = work.terrain_sets[i];
            }
            for (size_t i = 0U; i < extracted_tile_anim_indices.size(); ++i) {
                running_animations.tileAnimations[extracted_tile_anim_indices[i]]
                    = work.animation_set.tileAnimations[i];
            }
            for (size_t i = 0U; i < extracted_char_cycle_indices.size(); ++i) {
                running_animations.charCycles[extracted_char_cycle_indices[i]]
                    = work.animation_set.charCycles[i];
            }
        }
    } else {
        out.after_bank = source_bank;
        out.after_tile_properties = original_properties;
        out.after_kerning = state.fontKerning();
        out.after_char_index = state.getCharIndex();
        out.after_tile_index = state.getTileIndex();
    }
    return out;
}

} // namespace

namespace vchar64 {

std::vector<uint16_t> materializeArbitraryTileTable(
    const State& state,
    const State::TileProperties& new_properties)
{
    if (new_properties.layoutMode != State::TILE_LAYOUT_ARBITRARY) {
        return { };
    }

    const int new_width = new_properties.size.width();
    const int new_height = new_properties.size.height();
    if (new_width < 1 || new_width > State::MAX_TILE_WIDTH
        || new_height < 1 || new_height > State::MAX_TILE_HEIGHT) {
        return { };
    }

    const int new_count = std::clamp(new_properties.tileCount, 1, state.maxAllowedTiles());
    const size_t new_table_size = static_cast<size_t>(new_count)
        * static_cast<size_t>(new_width)
        * static_cast<size_t>(new_height);
    std::vector<uint16_t> new_table(new_table_size, uint16_t { 0U });

    const State::TileProperties old_properties = state.tileProperties();
    const int copy_tiles = std::min(state.maxTiles(), new_count);
    const int copy_width = std::min(old_properties.size.width(), new_width);
    const int copy_height = std::min(old_properties.size.height(), new_height);
    const int char_limit = state.activeCharCount();

    for (int tile_index = 0; tile_index < copy_tiles; ++tile_index) {
        for (int sub_y = 0; sub_y < copy_height; ++sub_y) {
            for (int sub_x = 0; sub_x < copy_width; ++sub_x) {
                const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);
                if (char_index >= 0 && char_index < char_limit) {
                    const size_t dest_offset = (static_cast<size_t>(tile_index) * static_cast<size_t>(new_height)
                                                   + static_cast<size_t>(sub_y))
                            * static_cast<size_t>(new_width)
                        + static_cast<size_t>(sub_x);
                    new_table[dest_offset] = static_cast<uint16_t>(char_index);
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
    const int bank_count = state.bankCount();

    if (options.optimizeAllBanks && bank_count > 1 && state.supportsCharsetBanks()) {
        std::vector<State::CharsetBank> all_banks = state.captureAllCharsetBanks();
        std::vector<bool> bank_converted(static_cast<size_t>(bank_count), false);
        std::vector<State::MapBuffer> running_maps = state.maps();
        std::vector<vchar64::TerrainSet> running_terrains = state.terrainSets();
        vchar64::AnimationSet running_animations = state.animationSet();
        const State::TileProperties original_properties = state.tileProperties();
        State::TileProperties final_properties = original_properties;
        vchar64::FontKerningTable final_kerning = state.fontKerning();
        int final_char_index = state.getCharIndex();
        int final_tile_index = state.getTileIndex();

        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            SingleBankPlanResult bank_result = PlanSingleBankOptimization(
                state,
                bank_index,
                running_maps,
                running_animations,
                running_terrains,
                options);
            plan.stats.activeCharsBefore += bank_result.stats.activeCharsBefore;
            plan.stats.activeCharsAfter += bank_result.stats.activeCharsAfter;
            plan.stats.tilesBefore += bank_result.stats.tilesBefore;
            plan.stats.tilesAfter += bank_result.stats.tilesAfter;
            plan.stats.duplicateCharsRemoved += bank_result.stats.duplicateCharsRemoved;
            plan.stats.unusedCharsRemoved += bank_result.stats.unusedCharsRemoved;
            plan.stats.duplicateTilesRemoved += bank_result.stats.duplicateTilesRemoved;
            plan.stats.unusedTilesRemoved += bank_result.stats.unusedTilesRemoved;
            plan.stats.convertedToArbitrary = plan.stats.convertedToArbitrary || bank_result.stats.convertedToArbitrary;
            plan.stats.tilesReordered = plan.stats.tilesReordered || bank_result.stats.tilesReordered;
            plan.stats.changed = plan.stats.changed || bank_result.stats.changed;
            bank_converted[static_cast<size_t>(bank_index)] = bank_result.stats.convertedToArbitrary;

            all_banks[static_cast<size_t>(bank_index)] = std::move(bank_result.after_bank);
            if (bank_index == state.activeBankIndex()) {
                final_char_index = bank_result.after_char_index;
                final_tile_index = bank_result.after_tile_index;
                final_kerning = std::move(bank_result.after_kerning);
            }
        }
        // If any bank converted to Arbitrary, materialize any remaining Formulaic banks
        // from their canonical Formulaic tile counts so project-global layoutMode stays
        // consistent across all banks without reading stale `bank.tileCount` values.
        if (plan.stats.convertedToArbitrary && final_properties.layoutMode != State::TILE_LAYOUT_ARBITRARY) {
            final_properties.layoutMode = State::TILE_LAYOUT_ARBITRARY;
            final_properties.interleaved = 1;
            for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
                if (!bank_converted[static_cast<size_t>(bank_index)]) {
                    MaterializeFormulaicBankToArbitrary(
                        state,
                        bank_index,
                        original_properties,
                        all_banks[static_cast<size_t>(bank_index)]);
                }
            }
        }
        if (final_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
            final_properties.tileCount = all_banks[static_cast<size_t>(state.activeBankIndex())].tileCount;
        }
        if (final_kerning.enabled) {
            int max_after_tiles = (final_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY)
                ? final_properties.tileCount
                : state.maxTiles();
            if (final_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
                for (const State::CharsetBank& bank : all_banks) {
                    max_after_tiles = std::max(max_after_tiles, bank.tileCount);
                }
            }
            final_kerning.normalize(max_after_tiles, std::max(1, final_properties.size.width()) * 8);
        }

        plan.afterSnapshot.optimizeAllBanks = true;
        plan.afterSnapshot.activeBankIndex = state.activeBankIndex();
        plan.afterSnapshot.banks = std::move(all_banks);
        plan.afterSnapshot.tileProperties = final_properties;
        plan.afterSnapshot.maps = std::move(running_maps);
        plan.afterSnapshot.fontKerning = std::move(final_kerning);
        plan.afterSnapshot.animationSet = std::move(running_animations);
        plan.afterSnapshot.terrainSets = std::move(running_terrains);
        plan.afterSnapshot.charIndex = final_char_index;
        plan.afterSnapshot.tileIndex = final_tile_index;
        return plan;
    }

    const int active_bank = state.activeBankIndex();
    std::vector<State::MapBuffer> single_maps = state.maps();
    vchar64::AnimationSet single_animations = state.animationSet();
    std::vector<vchar64::TerrainSet> single_terrains = state.terrainSets();
    SingleBankPlanResult single = PlanSingleBankOptimization(
        state,
        active_bank,
        single_maps,
        single_animations,
        single_terrains,
        options);
    plan.stats = single.stats;

    // Converting a Formulaic multi-bank project to Arbitrary changes the
    // project-global layout mode, so promote the plan to an all-banks snapshot
    // and materialize every inactive Formulaic bank before applying.
    if (bank_count > 1 && state.supportsCharsetBanks() && single.stats.convertedToArbitrary) {
        const State::TileProperties original_properties = state.tileProperties();
        std::vector<State::CharsetBank> all_banks = state.captureAllCharsetBanks();
        all_banks[static_cast<size_t>(active_bank)] = std::move(single.after_bank);
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            if (bank_index != active_bank) {
                MaterializeFormulaicBankToArbitrary(
                    state,
                    bank_index,
                    original_properties,
                    all_banks[static_cast<size_t>(bank_index)]);
            }
        }
        plan.afterSnapshot.optimizeAllBanks = true;
        plan.afterSnapshot.targetBankIndex = active_bank;
        plan.afterSnapshot.activeBankIndex = active_bank;
        if (single.after_kerning.enabled) {
            int max_after_tiles = single.after_tile_properties.tileCount;
            for (const State::CharsetBank& bank : all_banks) {
                max_after_tiles = std::max(max_after_tiles, bank.tileCount);
            }
            single.after_kerning.normalize(
                max_after_tiles,
                std::max(1, single.after_tile_properties.size.width()) * 8);
        }
        plan.afterSnapshot.banks = std::move(all_banks);
        plan.afterSnapshot.tileProperties = single.after_tile_properties;
        plan.afterSnapshot.tileProperties.tileCount = plan.afterSnapshot.banks[static_cast<size_t>(active_bank)].tileCount;
        plan.afterSnapshot.maps = std::move(single_maps);
        plan.afterSnapshot.fontKerning = std::move(single.after_kerning);
        plan.afterSnapshot.animationSet = std::move(single_animations);
        plan.afterSnapshot.terrainSets = std::move(single_terrains);
        plan.afterSnapshot.charIndex = single.after_char_index;
        plan.afterSnapshot.tileIndex = single.after_tile_index;
        return plan;
    }

    plan.afterSnapshot.optimizeAllBanks = false;
    plan.afterSnapshot.targetBankIndex = active_bank;
    plan.afterSnapshot.activeBankIndex = active_bank;
    plan.afterSnapshot.charset = std::move(single.after_bank.charset);
    plan.afterSnapshot.tileColors = std::move(single.after_bank.tileColors);
    plan.afterSnapshot.tileScreenColors = std::move(single.after_bank.tileScreenColors);
    plan.afterSnapshot.charColors = std::move(single.after_bank.charColors);
    plan.afterSnapshot.charScreenColors = std::move(single.after_bank.charScreenColors);
    plan.afterSnapshot.charMaterials = std::move(single.after_bank.charMaterials);
    plan.afterSnapshot.tileTags = std::move(single.after_bank.tileTags);
    plan.afterSnapshot.tileNames = std::move(single.after_bank.tileNames);
    plan.afterSnapshot.tileProperties = single.after_tile_properties;
    plan.afterSnapshot.tileTable = std::move(single.after_bank.tileTable);
    plan.afterSnapshot.maps = std::move(single_maps);
    plan.afterSnapshot.fontKerning = std::move(single.after_kerning);
    plan.afterSnapshot.animationSet = std::move(single_animations);
    plan.afterSnapshot.terrainSets = std::move(single_terrains);
    plan.afterSnapshot.charIndex = single.after_char_index;
    plan.afterSnapshot.tileIndex = single.after_tile_index;
    return plan;
}

} // namespace vchar64
