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

#include "vice/vicetilesetscanner.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QSize>

#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"
#include "vice/vicetilesetscanner_internal.h"

namespace {

using ::vchar64::vice::detail::AccumulateSeamSample;
using ::vchar64::vice::detail::BuildExclusionMask;
using ::vchar64::vice::detail::IsCanceled;
using ::vchar64::vice::detail::kRamSizeBytes;
using ::vchar64::vice::detail::OverlapsExcluded;
using ::vchar64::vice::detail::ReadRam;
using ::vchar64::vice::detail::SeamMatch;
using ::vchar64::vice::detail::TileDimensions;

constexpr int kScreenWidth = 40;
constexpr int kScreenHeight = 25;
constexpr int kScreenBytes = 1000;
constexpr int kScreenSlotBytes = 1024;
constexpr int kColorRamBytes = 1024;
constexpr int kMaxClassCount = 1024;

// Skip C64 zero-page, stack, and KERNAL vectors ($0000..$03FF) while keeping
// $0400..$07FF searchable for games that relocate Screen RAM to VIC Banks 1..3.
constexpr int kMapScanStartAddress = 0x0400;
constexpr int kMaxMapStride = 512;
constexpr int kMaxVerificationsPerPass = 4096;
constexpr int kMaxPrimaryDimension = 1024;
constexpr size_t kMaxGappedAnchors = 12U;
constexpr int kMaxReverseLookupMaps = 2;

constexpr std::array<TileDimensions, 5> kLiveScreenTileSizes { {
    { 2, 2 },
    { 2, 3 },
    { 3, 3 },
    { 4, 2 },
    { 4, 4 },
} };

constexpr std::array<vchar64::vice::ViceTileLayout, 3> kInterleavedTileLayouts {
    vchar64::vice::ViceTileLayout::kInterleavedRowMajor,
    vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY,
    vchar64::vice::ViceTileLayout::kInterleavedColMajor,
};

// Reorders a row-major `tile_width * tile_height` screen block into the byte
// sequence expected by `layout` for interleaved RAM searches.
[[nodiscard]] std::vector<uint8_t> EncodeInterleavedBlock(
    const std::vector<uint8_t>& row_major_block,
    int tile_width,
    int tile_height,
    vchar64::vice::ViceTileLayout layout)
{
    std::vector<uint8_t> encoded;
    encoded.reserve(row_major_block.size());
    switch (layout) {
    case vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY:
        for (int sub_y = tile_height - 1; sub_y >= 0; --sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                encoded.push_back(row_major_block[static_cast<size_t>(sub_y * tile_width + sub_x)]);
            }
        }
        break;
    case vchar64::vice::ViceTileLayout::kInterleavedColMajor:
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                encoded.push_back(row_major_block[static_cast<size_t>(sub_y * tile_width + sub_x)]);
            }
        }
        break;
    case vchar64::vice::ViceTileLayout::kInterleavedRowMajor:
    case vchar64::vice::ViceTileLayout::kPlanarRowMajor:
        encoded = row_major_block;
        break;
    }
    return encoded;
}

// Searches 64 KiB RAM for a contiguous interleaved tile table containing the
// top non-constant blocks observed on the live screen.
[[nodiscard]] std::optional<vchar64::vice::TilesetDiscovery> SearchRamForLiveScreenBlocks(
    const uint8_t* ram_64k,
    const std::vector<uint8_t>& excluded,
    uint16_t charset_address,
    int tile_width,
    int tile_height,
    const std::vector<std::vector<uint8_t>>& top_blocks,
    const std::atomic<bool>* cancel_flag)
{
    if (top_blocks.size() < 3U) {
        return std::nullopt;
    }
    const int tile_area = tile_width * tile_height;
    if (tile_area < 4) {
        return std::nullopt;
    }

    const size_t pattern_count = std::min<size_t>(top_blocks.size(), 8U);
    // Heap-allocated 65,537-entry table mapping each RAM byte to the first
    // excluded address at or after it (or kRamSizeBytes if none), avoiding
    // large stack allocations on QThreadPool workers.
    std::vector<int> next_excluded(static_cast<size_t>(kRamSizeBytes) + 1U, kRamSizeBytes);
    for (int byte_offset = kRamSizeBytes - 1; byte_offset >= 0; --byte_offset) {
        next_excluded[static_cast<size_t>(byte_offset)] = (excluded[static_cast<size_t>(byte_offset)] != 0U)
            ? byte_offset
            : next_excluded[static_cast<size_t>(byte_offset + 1)];
    }

    int best_matched_blocks = 0;
    int best_table_start = -1;
    int best_table_count = 0;
    vchar64::vice::ViceTileLayout best_layout = vchar64::vice::ViceTileLayout::kInterleavedRowMajor;

    for (const vchar64::vice::ViceTileLayout layout : kInterleavedTileLayouts) {
        if (IsCanceled(cancel_flag)) {
            return std::nullopt;
        }
        std::vector<std::vector<uint8_t>> patterns;
        patterns.reserve(pattern_count);
        for (size_t index = 0U; index < pattern_count; ++index) {
            patterns.push_back(EncodeInterleavedBlock(top_blocks[index], tile_width, tile_height, layout));
        }

        // Collect (address, pattern_id) hits across unexcluded RAM.
        std::vector<std::pair<int, int>> hits;
        for (size_t pattern_index = 0U; pattern_index < patterns.size(); ++pattern_index) {
            if (IsCanceled(cancel_flag)) {
                return std::nullopt;
            }
            const std::vector<uint8_t>& pattern = patterns[pattern_index];
            const uint8_t first_byte = pattern[0];
            for (int address = 0x0800; address + tile_area <= kRamSizeBytes; ++address) {
                if ((address & 0x3FF) == 0 && IsCanceled(cancel_flag)) {
                    return std::nullopt;
                }
                if (excluded[static_cast<size_t>(address)] != 0U || ram_64k[address] != first_byte) {
                    continue;
                }
                bool match = true;
                for (int byte_offset = 1; byte_offset < tile_area; ++byte_offset) {
                    if (excluded[static_cast<size_t>(address + byte_offset)] != 0U
                        || ram_64k[address + byte_offset] != pattern[static_cast<size_t>(byte_offset)]) {
                        match = false;
                        break;
                    }
                }
                if (match) {
                    hits.emplace_back(address, static_cast<int>(pattern_index));
                }
            }
        }
        if (hits.size() < 3U) {
            continue;
        }
        std::sort(hits.begin(), hits.end());

        // Partition sorted hits by phase (`address % tile_area`) so each phase
        // runs an O(hits) two-pointer sliding window without cross-phase scans.
        std::vector<std::vector<std::pair<int, int>>> phase_hits(static_cast<size_t>(tile_area));
        for (const std::pair<int, int>& hit : hits) {
            phase_hits[static_cast<size_t>(hit.first % tile_area)].push_back(hit);
        }

        // Track per-layout best (tie-breaking equal matched counts by lowest
        // anchor address within a layout, while preserving first-layout wins
        // across layouts).
        const int max_window_bytes = std::min(256 * tile_area, 4096);
        int layout_best_matched_blocks = 0;
        int layout_best_anchor = -1;
        int layout_best_table_start = -1;
        int layout_best_table_count = 0;

        for (const std::vector<std::pair<int, int>>& bucket : phase_hits) {
            if (bucket.size() < 3U) {
                continue;
            }
            std::array<int, 8> pattern_counts { };
            int distinct_matched = 0;
            size_t right = 0U;

            for (size_t left = 0U; left < bucket.size(); ++left) {
                if ((left & 0x3FFU) == 0U && IsCanceled(cancel_flag)) {
                    return std::nullopt;
                }
                const int anchor_address = bucket[left].first;
                const int max_clean_end = next_excluded[static_cast<size_t>(anchor_address)];
                if (right < left) {
                    right = left;
                }
                while (right < bucket.size()) {
                    const int candidate_address = bucket[right].first;
                    if (candidate_address - anchor_address >= max_window_bytes
                        || candidate_address + tile_area > max_clean_end) {
                        break;
                    }
                    const size_t pattern_id = static_cast<size_t>(bucket[right].second);
                    if (pattern_counts[pattern_id] == 0) {
                        ++distinct_matched;
                    }
                    ++pattern_counts[pattern_id];
                    ++right;
                }

                if (right > left
                    && distinct_matched >= 3
                    && (distinct_matched > layout_best_matched_blocks
                        || (distinct_matched == layout_best_matched_blocks
                            && (layout_best_anchor < 0 || anchor_address < layout_best_anchor)))) {
                    const int max_hit_address = bucket[right - 1U].first;
                    // Align start back to nearest 256-byte boundary if clean,
                    // otherwise use anchor_address.
                    int table_start = anchor_address;
                    const int page_start = anchor_address & ~0xFF;
                    if (page_start >= 0x0800
                        && ((anchor_address - page_start) % tile_area) == 0
                        && (anchor_address - page_start) <= 32 * tile_area
                        && (((max_hit_address - page_start) / tile_area) + 1) <= 256
                        && !OverlapsExcluded(excluded, page_start, (max_hit_address + tile_area) - page_start)) {
                        table_start = page_start;
                    }
                    const int span_tiles = ((max_hit_address - table_start) / tile_area) + 1;
                    if (!OverlapsExcluded(excluded, table_start, span_tiles * tile_area)) {
                        const int first_excluded_after_start = next_excluded[static_cast<size_t>(table_start)];
                        const int available_bytes = first_excluded_after_start - table_start;
                        const int max_fitting_tiles = std::min(256, available_bytes / tile_area);
                        if (max_fitting_tiles >= span_tiles && max_fitting_tiles >= 1) {
                            const int min_tiles = std::min(16, max_fitting_tiles);
                            const int rounded_tiles = std::clamp(span_tiles, min_tiles, max_fitting_tiles);
                            layout_best_matched_blocks = distinct_matched;
                            layout_best_anchor = anchor_address;
                            layout_best_table_start = table_start;
                            layout_best_table_count = rounded_tiles;
                        }
                    }
                }

                if (right > left) {
                    const size_t leaving_pattern = static_cast<size_t>(bucket[left].second);
                    --pattern_counts[leaving_pattern];
                    if (pattern_counts[leaving_pattern] == 0) {
                        --distinct_matched;
                    }
                }
            }
        }

        if (layout_best_matched_blocks > best_matched_blocks) {
            best_matched_blocks = layout_best_matched_blocks;
            best_table_start = layout_best_table_start;
            best_table_count = layout_best_table_count;
            best_layout = layout;
        }
    }

    if (best_matched_blocks < 3 || best_table_start < 0) {
        return std::nullopt;
    }

    vchar64::vice::TilesetDiscovery discovery;
    discovery.sourceKind = vchar64::vice::TilesetSourceKind::kRamTileTable;
    discovery.address = static_cast<uint16_t>(best_table_start);
    discovery.charsetAddress = charset_address;
    discovery.tileSize = QSize(tile_width, tile_height);
    discovery.tileCount = best_table_count;
    discovery.layout = best_layout;
    discovery.score = 0.65 + 0.06 * static_cast<double>(best_matched_blocks);
    return discovery;
}

// Builds a `ViceRipConfig` from a Pass-A `TilesetDiscovery` so live-screen
// reverse-lookup routes through the shared `FindMapsMatchingLiveScreen` solver.
[[nodiscard]] vchar64::vice::ViceRipConfig BuildRipConfigFromTilesetDiscovery(
    const vchar64::vice::TilesetDiscovery& tileset,
    uint16_t screen_ram_address,
    uint8_t character_mode) noexcept
{
    vchar64::vice::ViceRipConfig config;
    config.charsetOrBitmapAddress = tileset.charsetAddress;
    config.screenRamAddress = screen_ram_address;
    config.characterMode = character_mode;
    config.tileSize = tileset.tileSize;
    config.tileCount = tileset.tileCount;
    config.tileLayout = tileset.layout;
    if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kFormulaic;
        config.formulaicLayoutMode = tileset.formulaicLayoutMode;
        config.tileInterleaved = tileset.tileInterleaved;
    } else {
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        config.tileTableAddress = tileset.address;
    }
    return config;
}

// Flat tile catalog and 1-to-many character-block equivalence table built in
// Stage 1 of `FindMapsMatchingLiveScreen`.
struct ScreenAnchoredTileCatalog {
    int tile_width = 1;
    int tile_height = 1;
    int tile_area = 1;
    int tile_count = 0;
    // True when ECM screen bytes must be masked with `& 0x3FU` (bits 6..7
    // hold background color selectors).
    bool mask_screen_ecm = false;
    bool has_per_tile_colors = false;
    // Row-major `tile_count * tile_area` character matrix; tile `t` occupies
    // `[t * tile_area, (t + 1) * tile_area)`.
    std::vector<uint8_t> flat_tiles;
    // Maps each tile ID to a compact visual equivalence class so aliased tiles
    // with identical characters count as one pattern in Stage 4 checks.
    std::vector<int> tile_to_class_id;
    int class_count = 0;
    // 1-to-many lookup mapping each `W * H` character block to all matching
    // tile IDs, preserving aliases that differ only in color or collision.
    std::map<std::vector<uint8_t>, std::vector<uint16_t>> block_to_tiles;
    // 4-bit foreground color nibble per tile when FOREGROUND_COLOR_PER_TILE is active.
    std::vector<uint8_t> per_tile_colors;
};

// Reads one 4-bit Screen Color RAM nibble honoring custom RAM
// (`colorRamAddress >= 0`) or the 1,024-byte hardware `$D800` buffer.
[[nodiscard]] inline uint8_t ReadScreenColorNibble(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& config,
    int screen_index) noexcept
{
    if (config.colorRamAddress >= 0) {
        return static_cast<uint8_t>(ReadRam(ram_64k, config.colorRamAddress + screen_index) & 0x0FU);
    }
    if (color_ram_1024 != nullptr && screen_index >= 0 && screen_index < kColorRamBytes) {
        return static_cast<uint8_t>(color_ram_1024[static_cast<size_t>(screen_index)] & 0x0FU);
    }
    return State::TILE_COLORS_DEFAULT;
}

// Narrows duplicate-character tile candidates to those matching the majority
// Screen Color RAM nibble inside `[screen_x0..screen_x0+visible_width) x
// [screen_y0..screen_y0+visible_height)`. Retains the unfiltered candidate set
// if the intersection is empty.
void NarrowCandidatesByColorRam(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& config,
    const ScreenAnchoredTileCatalog& catalog,
    int screen_x0,
    int screen_y0,
    int visible_width,
    int visible_height,
    std::vector<uint16_t>& candidates)
{
    if (!catalog.has_per_tile_colors || candidates.size() <= 1U) {
        return;
    }
    if (config.colorRamAddress < 0 && color_ram_1024 == nullptr) {
        return;
    }
    std::array<int, 16> color_histogram { };
    for (int dy = 0; dy < visible_height; ++dy) {
        for (int dx = 0; dx < visible_width; ++dx) {
            const int screen_index = (screen_y0 + dy) * kScreenWidth + (screen_x0 + dx);
            const uint8_t nibble = ReadScreenColorNibble(ram_64k, color_ram_1024, config, screen_index);
            ++color_histogram[static_cast<size_t>(nibble)];
        }
    }
    uint8_t majority_color = 0U;
    int majority_count = -1;
    for (size_t color_index = 0U; color_index < color_histogram.size(); ++color_index) {
        if (color_histogram[color_index] > majority_count) {
            majority_count = color_histogram[color_index];
            majority_color = static_cast<uint8_t>(color_index);
        }
    }
    std::vector<uint16_t> filtered;
    filtered.reserve(candidates.size());
    for (const uint16_t tile_id : candidates) {
        if (static_cast<size_t>(tile_id) < catalog.per_tile_colors.size()
            && catalog.per_tile_colors[static_cast<size_t>(tile_id)] == majority_color) {
            filtered.push_back(tile_id);
        }
    }
    if (!filtered.empty()) {
        candidates = std::move(filtered);
    }
}

// Builds the Stage 1 flat tile catalog and 1-to-many equivalence map for
// `active_config`. `force_mask_screen_ecm` and `standard_1x1_tile_count`
// configure the two-pass ECM 1x1 search (raw 8-bit first, then 6-bit masked).
// Returns `std::nullopt` when geometry or tile count is invalid.
[[nodiscard]] std::optional<ScreenAnchoredTileCatalog> BuildScreenAnchoredTileCatalog(
    const uint8_t* ram_64k,
    const vchar64::vice::ViceRipConfig& active_config,
    bool force_mask_screen_ecm,
    int standard_1x1_tile_count)
{
    ScreenAnchoredTileCatalog catalog;

    if (active_config.tilesetMode == vchar64::vice::ViceTilesetMode::kStandard1x1) {
        catalog.tile_width = 1;
        catalog.tile_height = 1;
        catalog.tile_area = 1;
        catalog.tile_count = std::clamp(standard_1x1_tile_count, 2, 256);
        catalog.mask_screen_ecm = force_mask_screen_ecm;
        catalog.flat_tiles.resize(static_cast<size_t>(catalog.tile_count));
        catalog.tile_to_class_id.resize(static_cast<size_t>(catalog.tile_count));
        for (int tile_index = 0; tile_index < catalog.tile_count; ++tile_index) {
            catalog.flat_tiles[static_cast<size_t>(tile_index)] = static_cast<uint8_t>(tile_index);
            catalog.tile_to_class_id[static_cast<size_t>(tile_index)] = tile_index;
        }
        catalog.class_count = catalog.tile_count;
        return catalog;
    }

    const int raw_width = active_config.tileSize.width();
    const int raw_height = active_config.tileSize.height();
    if (raw_width < 1 || raw_width > State::MAX_TILE_WIDTH
        || raw_height < 1 || raw_height > State::MAX_TILE_HEIGHT) {
        return std::nullopt;
    }
    catalog.tile_width = raw_width;
    catalog.tile_height = raw_height;
    catalog.tile_area = raw_width * raw_height;

    if (active_config.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable) {
        catalog.tile_count = std::clamp(active_config.tileCount, 1, State::kMaxArbitraryTiles);
        if (catalog.tile_count < 2) {
            return std::nullopt;
        }
        const vchar64::vice::RippedTilesetData ripped = vchar64::vice::RipTilesetTable(ram_64k, active_config);
        const size_t expected_entries = static_cast<size_t>(catalog.tile_count) * static_cast<size_t>(catalog.tile_area);
        if (ripped.tileTable.size() != expected_entries) {
            return std::nullopt;
        }
        catalog.flat_tiles.resize(expected_entries, 0U);
        for (size_t index = 0U; index < expected_entries; ++index) {
            catalog.flat_tiles[index] = static_cast<uint8_t>(ripped.tileTable[index] & 0xFFU);
        }
    } else {
        const State::TileProperties tile_properties = vchar64::vice::BuildFormulaicTileProperties(active_config);
        const int char_budget = vchar64::vice::FormulaicCharBudget(active_config.characterMode);
        catalog.tile_count = State::formulaMaxTiles(tile_properties, char_budget);
        if (catalog.tile_count < 2) {
            return std::nullopt;
        }
        catalog.flat_tiles.resize(
            static_cast<size_t>(catalog.tile_count) * static_cast<size_t>(catalog.tile_area),
            0U);
        for (int tile_index = 0; tile_index < catalog.tile_count; ++tile_index) {
            for (int sub_y = 0; sub_y < catalog.tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < catalog.tile_width; ++sub_x) {
                    const int char_index = State::formulaTileCharIndex(tile_properties, tile_index, sub_x, sub_y, char_budget);
                    const size_t destination_index = static_cast<size_t>(
                        tile_index * catalog.tile_area + sub_y * catalog.tile_width + sub_x);
                    catalog.flat_tiles[destination_index] = (char_index >= 0)
                        ? static_cast<uint8_t>(char_index & 0xFF)
                        : uint8_t { 0U };
                }
            }
        }
    }

    const bool is_ecm = (active_config.characterMode
        == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
    if (is_ecm) {
        // Mask ECM screen bytes only when every tile definition uses 6-bit char
        // indices (< 64); tile tables embedding BG bits 6..7 compare unmasked.
        bool all_under_64 = true;
        for (const uint8_t char_byte : catalog.flat_tiles) {
            if (char_byte >= static_cast<uint8_t>(State::ECM_CHAR_COUNT)) {
                all_under_64 = false;
                break;
            }
        }
        catalog.mask_screen_ecm = all_under_64;
    }

    catalog.tile_to_class_id.assign(static_cast<size_t>(catalog.tile_count), -1);
    std::vector<uint8_t> block(static_cast<size_t>(catalog.tile_area), 0U);
    for (int tile_index = 0; tile_index < catalog.tile_count; ++tile_index) {
        const size_t base = static_cast<size_t>(tile_index) * static_cast<size_t>(catalog.tile_area);
        for (int byte_offset = 0; byte_offset < catalog.tile_area; ++byte_offset) {
            block[static_cast<size_t>(byte_offset)] = catalog.flat_tiles[base + static_cast<size_t>(byte_offset)];
        }
        std::vector<uint16_t>& bucket = catalog.block_to_tiles[block];
        int class_id = 0;
        if (bucket.empty()) {
            class_id = catalog.class_count++;
        } else {
            class_id = catalog.tile_to_class_id[static_cast<size_t>(bucket[0])];
        }
        bucket.push_back(static_cast<uint16_t>(tile_index));
        catalog.tile_to_class_id[static_cast<size_t>(tile_index)] = class_id;
    }

    if (active_config.foregroundColorMode == static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE)
        && active_config.tileOrCharColorRamAddress >= 0) {
        catalog.has_per_tile_colors = true;
        catalog.per_tile_colors.resize(static_cast<size_t>(catalog.tile_count), State::TILE_COLORS_DEFAULT);
        for (int tile_index = 0; tile_index < catalog.tile_count; ++tile_index) {
            catalog.per_tile_colors[static_cast<size_t>(tile_index)] = static_cast<uint8_t>(
                ReadRam(ram_64k, active_config.tileOrCharColorRamAddress + tile_index) & 0x0FU);
        }
    }

    return catalog;
}

// One decoded tile position in the Stage 2 screen constraint grid.
struct ConstraintCell {
    std::vector<uint16_t> candidates;
    // Shared equivalence class ID, or -1 if candidates span multiple classes.
    int single_class_id = -1;
    bool is_border = false;
    // True when any candidate belongs to the screen's most frequent class.
    bool is_dominant = false;
};

// Stage 2 decoded screen grid (including clipped outer border tiles) for one
// candidate scroll phase `(phase_x, phase_y)`.
struct ConstraintGrid {
    int phase_x = 0;
    int phase_y = 0;
    int rows = 0;
    int cols = 0;
    std::vector<ConstraintCell> cells;
    int total_valid_cells = 0;
    // Most frequent visual class on screen (sky/background); guards Stage 4
    // against matching zeroed or uniform RAM.
    int dominant_class_id = -1;
    int non_dominant_total = 0;
    int distinct_grid_classes = 0;
};

// Ranked sub-tile scroll phase `(phase_x, phase_y)` evaluated in Stage 2.
struct ScrollPhaseCandidate {
    int score = 0;
    int phase_x = 0;
    int phase_y = 0;
};

// Finalizes class frequency statistics (`dominant_class_id`, `is_dominant`,
// `non_dominant_total`, `distinct_grid_classes`) on `grid`.
void FinalizeConstraintGridStats(
    const ScreenAnchoredTileCatalog& catalog,
    ConstraintGrid& grid)
{
    std::vector<int> class_counts(static_cast<size_t>(std::max(1, catalog.class_count)), 0);
    grid.total_valid_cells = 0;
    grid.distinct_grid_classes = 0;
    for (ConstraintCell& cell : grid.cells) {
        if (cell.candidates.empty()) {
            continue;
        }
        ++grid.total_valid_cells;
        const int first_class = catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[0])];
        bool same_class = true;
        for (size_t index = 1U; index < cell.candidates.size(); ++index) {
            if (catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[index])] != first_class) {
                same_class = false;
                break;
            }
        }
        cell.single_class_id = same_class ? first_class : -1;
        if (same_class && first_class >= 0 && first_class < catalog.class_count) {
            if (class_counts[static_cast<size_t>(first_class)] == 0) {
                ++grid.distinct_grid_classes;
            }
            ++class_counts[static_cast<size_t>(first_class)];
        }
    }

    // Fallback if every decoded cell was a multi-class border fragment.
    if (grid.distinct_grid_classes == 0 && grid.total_valid_cells > 0) {
        for (const ConstraintCell& cell : grid.cells) {
            if (cell.candidates.empty()) {
                continue;
            }
            const int class_id = catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[0])];
            if (class_id >= 0 && class_id < catalog.class_count) {
                if (class_counts[static_cast<size_t>(class_id)] == 0) {
                    ++grid.distinct_grid_classes;
                }
                ++class_counts[static_cast<size_t>(class_id)];
            }
        }
    }

    int dominant_class = -1;
    int dominant_count = 0;
    for (int class_id = 0; class_id < catalog.class_count; ++class_id) {
        if (class_counts[static_cast<size_t>(class_id)] > dominant_count) {
            dominant_count = class_counts[static_cast<size_t>(class_id)];
            dominant_class = class_id;
        }
    }
    grid.dominant_class_id = dominant_class;
    grid.non_dominant_total = 0;
    for (ConstraintCell& cell : grid.cells) {
        if (cell.candidates.empty()) {
            continue;
        }
        bool has_dominant = false;
        if (dominant_class >= 0) {
            for (const uint16_t tile_id : cell.candidates) {
                if (catalog.tile_to_class_id[static_cast<size_t>(tile_id)] == dominant_class) {
                    has_dominant = true;
                    break;
                }
            }
        }
        cell.is_dominant = has_dominant;
        if (!has_dominant) {
            ++grid.non_dominant_total;
        }
    }
}

// Decodes a 40x25 Stage 2 `ConstraintGrid` for 1x1 character/tile configs,
// returning `std::nullopt` when valid cell or non-dominant floors are unmet.
[[nodiscard]] std::optional<ConstraintGrid> Decode1x1ConstraintGrid(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& active_config,
    const ScreenAnchoredTileCatalog& catalog,
    const std::array<uint8_t, kScreenBytes>& screen_chars,
    int min_cells_required)
{
    ConstraintGrid grid;
    grid.phase_x = 0;
    grid.phase_y = 0;
    grid.rows = kScreenHeight;
    grid.cols = kScreenWidth;
    grid.cells.resize(static_cast<size_t>(kScreenBytes));
    if (active_config.tilesetMode == vchar64::vice::ViceTilesetMode::kStandard1x1) {
        // Standard 1x1 maps store raw character indices directly (identity catalog).
        for (int screen_index = 0; screen_index < kScreenBytes; ++screen_index) {
            const uint8_t screen_char = screen_chars[static_cast<size_t>(screen_index)];
            if (static_cast<int>(screen_char) < catalog.tile_count) {
                grid.cells[static_cast<size_t>(screen_index)].candidates.push_back(static_cast<uint16_t>(screen_char));
            }
        }
    } else {
        // 1x1 kTileTable and kFormulaic configs can remap characters >= tile_count,
        // alias tiles by color, or use 16-bit IDs, so look up block_to_tiles.
        std::vector<uint8_t> single_block(1U, 0U);
        for (int screen_index = 0; screen_index < kScreenBytes; ++screen_index) {
            single_block[0] = screen_chars[static_cast<size_t>(screen_index)];
            const auto it = catalog.block_to_tiles.find(single_block);
            if (it != catalog.block_to_tiles.end()) {
                ConstraintCell& cell = grid.cells[static_cast<size_t>(screen_index)];
                cell.candidates = it->second;
                NarrowCandidatesByColorRam(
                    ram_64k,
                    color_ram_1024,
                    active_config,
                    catalog,
                    screen_index % kScreenWidth,
                    screen_index / kScreenWidth,
                    1,
                    1,
                    cell.candidates);
            }
        }
    }
    FinalizeConstraintGridStats(catalog, grid);
    if (grid.total_valid_cells < min_cells_required || grid.non_dominant_total <= 0) {
        return std::nullopt;
    }
    return grid;
}

// Scores every sub-tile scroll phase `(phase_x, phase_y)` against full tiles on
// `screen_chars` and returns up to the top 2 phases (empty on cancellation).
[[nodiscard]] std::vector<ScrollPhaseCandidate> FindTopScrollPhases(
    const ScreenAnchoredTileCatalog& catalog,
    const std::array<uint8_t, kScreenBytes>& screen_chars,
    const std::atomic<bool>* cancel_flag)
{
    const int tile_width = catalog.tile_width;
    const int tile_height = catalog.tile_height;
    const int min_full_matches = (tile_width >= 6 || tile_height >= 6) ? 2 : 4;
    std::vector<ScrollPhaseCandidate> scored_phases;
    std::vector<uint8_t> block(static_cast<size_t>(catalog.tile_area), 0U);

    for (int phase_y = 0; phase_y < tile_height; ++phase_y) {
        for (int phase_x = 0; phase_x < tile_width; ++phase_x) {
            if (IsCanceled(cancel_flag)) {
                return { };
            }
            const int full_cols = (kScreenWidth - phase_x) / tile_width;
            const int full_rows = (kScreenHeight - phase_y) / tile_height;
            if (full_cols <= 0 || full_rows <= 0) {
                continue;
            }
            int total_full = 0;
            int non_constant_full = 0;
            for (int row = 0; row < full_rows; ++row) {
                for (int col = 0; col < full_cols; ++col) {
                    const int screen_x0 = phase_x + col * tile_width;
                    const int screen_y0 = phase_y + row * tile_height;
                    bool all_same = true;
                    uint8_t first_char = 0U;
                    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                            const uint8_t screen_char = screen_chars[static_cast<size_t>(
                                (screen_y0 + sub_y) * kScreenWidth + (screen_x0 + sub_x))];
                            if (sub_y == 0 && sub_x == 0) {
                                first_char = screen_char;
                            } else if (screen_char != first_char) {
                                all_same = false;
                            }
                            block[static_cast<size_t>(sub_y * tile_width + sub_x)] = screen_char;
                        }
                    }
                    if (catalog.block_to_tiles.find(block) != catalog.block_to_tiles.end()) {
                        ++total_full;
                        if (!all_same) {
                            ++non_constant_full;
                        }
                    }
                }
            }
            if (total_full >= min_full_matches) {
                // Weight non-constant tiles 4x so uniform background fills do
                // not outscore the true scroll alignment.
                scored_phases.push_back(ScrollPhaseCandidate { non_constant_full * 4 + total_full, phase_x, phase_y });
            }
        }
    }

    std::sort(
        scored_phases.begin(),
        scored_phases.end(),
        [](const ScrollPhaseCandidate& lhs, const ScrollPhaseCandidate& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            const int lhs_sum = lhs.phase_x + lhs.phase_y;
            const int rhs_sum = rhs.phase_x + rhs.phase_y;
            if (lhs_sum != rhs_sum) {
                return lhs_sum < rhs_sum;
            }
            if (lhs.phase_y != rhs.phase_y) {
                return lhs.phase_y < rhs.phase_y;
            }
            return lhs.phase_x < rhs.phase_x;
        });

    if (scored_phases.size() > 2U) {
        scored_phases.resize(2U);
    }
    return scored_phases;
}

// Matches a partially visible border tile fragment against `catalog`, narrows
// by Screen Color RAM, and returns candidate tile IDs when at most 8 match.
[[nodiscard]] std::vector<uint16_t> MatchClippedBorderCell(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& active_config,
    const ScreenAnchoredTileCatalog& catalog,
    const std::array<uint8_t, kScreenBytes>& screen_chars,
    int tile_sub_x0,
    int tile_sub_y0,
    int screen_x0,
    int screen_y0,
    int visible_width,
    int visible_height,
    bool can_narrow_color)
{
    std::vector<uint16_t> matches;
    matches.reserve(10U);
    for (int tile_index = 0; tile_index < catalog.tile_count; ++tile_index) {
        const size_t base = static_cast<size_t>(tile_index) * static_cast<size_t>(catalog.tile_area);
        bool matched = true;
        for (int dy = 0; dy < visible_height && matched; ++dy) {
            const size_t tile_row = base + static_cast<size_t>((tile_sub_y0 + dy) * catalog.tile_width + tile_sub_x0);
            const size_t screen_row = static_cast<size_t>((screen_y0 + dy) * kScreenWidth + screen_x0);
            for (int dx = 0; dx < visible_width; ++dx) {
                if (catalog.flat_tiles[tile_row + static_cast<size_t>(dx)]
                    != screen_chars[screen_row + static_cast<size_t>(dx)]) {
                    matched = false;
                    break;
                }
            }
        }
        if (matched) {
            matches.push_back(static_cast<uint16_t>(tile_index));
            if (!can_narrow_color && matches.size() > 8U) {
                break;
            }
        }
    }
    if (matches.empty()) {
        return { };
    }
    NarrowCandidatesByColorRam(
        ram_64k,
        color_ram_1024,
        active_config,
        catalog,
        screen_x0,
        screen_y0,
        visible_width,
        visible_height,
        matches);
    if (matches.size() > 8U) {
        return { };
    }
    return matches;
}

// Decodes one extended `ConstraintGrid` (full tiles plus clipped border tiles)
// at scroll phase `(phase_x, phase_y)`.
[[nodiscard]] ConstraintGrid BuildScrolledConstraintGrid(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& active_config,
    const ScreenAnchoredTileCatalog& catalog,
    const std::array<uint8_t, kScreenBytes>& screen_chars,
    int phase_x,
    int phase_y,
    int min_border_chars,
    bool can_narrow_color)
{
    const int tile_width = catalog.tile_width;
    const int tile_height = catalog.tile_height;
    const int full_cols = (kScreenWidth - phase_x) / tile_width;
    const int full_rows = (kScreenHeight - phase_y) / tile_height;
    const bool has_left = (phase_x > 0);
    const bool has_right = (phase_x + full_cols * tile_width < kScreenWidth);
    const bool has_top = (phase_y > 0);
    const bool has_bottom = (phase_y + full_rows * tile_height < kScreenHeight);

    const int min_col = has_left ? -1 : 0;
    const int max_col = has_right ? full_cols : (full_cols - 1);
    const int min_row = has_top ? -1 : 0;
    const int max_row = has_bottom ? full_rows : (full_rows - 1);

    ConstraintGrid grid;
    grid.phase_x = phase_x;
    grid.phase_y = phase_y;
    grid.cols = max_col - min_col + 1;
    grid.rows = max_row - min_row + 1;
    grid.cells.resize(static_cast<size_t>(grid.rows * grid.cols));
    std::vector<uint8_t> block(static_cast<size_t>(catalog.tile_area), 0U);

    for (int row = min_row; row <= max_row; ++row) {
        const int tile_sub_y0 = (row < 0) ? (tile_height - phase_y) : 0;
        const int tile_sub_y1 = (row == full_rows) ? (kScreenHeight - (phase_y + full_rows * tile_height)) : tile_height;
        const int screen_y0 = (row < 0) ? 0 : (phase_y + row * tile_height);
        const int visible_height = tile_sub_y1 - tile_sub_y0;

        for (int col = min_col; col <= max_col; ++col) {
            const int tile_sub_x0 = (col < 0) ? (tile_width - phase_x) : 0;
            const int tile_sub_x1 = (col == full_cols) ? (kScreenWidth - (phase_x + full_cols * tile_width)) : tile_width;
            const int screen_x0 = (col < 0) ? 0 : (phase_x + col * tile_width);
            const int visible_width = tile_sub_x1 - tile_sub_x0;

            ConstraintCell& cell = grid.cells[static_cast<size_t>((row - min_row) * grid.cols + (col - min_col))];
            const bool is_full = (visible_width == tile_width && visible_height == tile_height);
            if (is_full) {
                for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                        block[static_cast<size_t>(sub_y * tile_width + sub_x)]
                            = screen_chars[static_cast<size_t>((screen_y0 + sub_y) * kScreenWidth + (screen_x0 + sub_x))];
                    }
                }
                const auto it = catalog.block_to_tiles.find(block);
                if (it != catalog.block_to_tiles.end()) {
                    cell.candidates = it->second;
                    NarrowCandidatesByColorRam(
                        ram_64k,
                        color_ram_1024,
                        active_config,
                        catalog,
                        screen_x0,
                        screen_y0,
                        visible_width,
                        visible_height,
                        cell.candidates);
                }
            } else if (visible_width * visible_height >= min_border_chars) {
                // Decode clipped border fragments with enough visible characters
                // to stay narrow (<= 8 candidates), boosting signal on large tiles.
                std::vector<uint16_t> matches = MatchClippedBorderCell(
                    ram_64k,
                    color_ram_1024,
                    active_config,
                    catalog,
                    screen_chars,
                    tile_sub_x0,
                    tile_sub_y0,
                    screen_x0,
                    screen_y0,
                    visible_width,
                    visible_height,
                    can_narrow_color);
                if (!matches.empty()) {
                    cell.candidates = std::move(matches);
                    cell.is_border = true;
                }
            }
        }
    }

    FinalizeConstraintGridStats(catalog, grid);
    return grid;
}

// Stage 2: Evaluates scroll phases `(phase_x, phase_y)` and builds extended
// `ConstraintGrid`s (full tiles plus clipped border tiles) for up to the top 2
// phases.
[[nodiscard]] std::vector<ConstraintGrid> DecodeScreenConstraintGrids(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& active_config,
    const ScreenAnchoredTileCatalog& catalog,
    const std::array<uint8_t, kScreenBytes>& screen_chars,
    const std::atomic<bool>* cancel_flag)
{
    std::vector<ConstraintGrid> grids;
    const int min_cells_required = (catalog.tile_width >= 6 || catalog.tile_height >= 6) ? 4 : 6;

    if (catalog.tile_width == 1 && catalog.tile_height == 1) {
        std::optional<ConstraintGrid> grid = Decode1x1ConstraintGrid(
            ram_64k,
            color_ram_1024,
            active_config,
            catalog,
            screen_chars,
            min_cells_required);
        if (grid.has_value()) {
            grids.push_back(std::move(*grid));
        }
        return grids;
    }

    const std::vector<ScrollPhaseCandidate> top_phases = FindTopScrollPhases(catalog, screen_chars, cancel_flag);
    const int min_border_chars = std::max(2, catalog.tile_area / 6);
    const bool can_narrow_color = catalog.has_per_tile_colors
        && (active_config.colorRamAddress >= 0 || color_ram_1024 != nullptr);

    for (size_t phase_index = 0U; phase_index < top_phases.size(); ++phase_index) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        ConstraintGrid grid = BuildScrolledConstraintGrid(
            ram_64k,
            color_ram_1024,
            active_config,
            catalog,
            screen_chars,
            top_phases[phase_index].phase_x,
            top_phases[phase_index].phase_y,
            min_border_chars,
            can_narrow_color);
        if (grid.total_valid_cells >= min_cells_required && grid.non_dominant_total > 0) {
            grids.push_back(std::move(grid));
        }
    }

    return grids;
}

// Stack-inline candidate list (1..4 tile IDs) for hot RAM anchor/probe loops.
struct InlineCandidates {
    std::array<uint16_t, 4> ids { };
    uint8_t count = 0U;
};

// Returns true when `value` matches any tile ID in `candidates`.
[[nodiscard]] inline bool InlineCandidatesMatch(
    const InlineCandidates& candidates,
    uint16_t value) noexcept
{
    for (uint8_t index = 0U; index < candidates.count; ++index) {
        if (candidates.ids[index] == value) {
            return true;
        }
    }
    return false;
}

// Packs a `ConstraintCell` with `1..4` candidates into an `InlineCandidates`.
[[nodiscard]] inline InlineCandidates MakeInlineCandidates(const ConstraintCell& cell) noexcept
{
    InlineCandidates packed;
    const size_t candidate_count = std::min<size_t>(cell.candidates.size(), 4U);
    packed.count = static_cast<uint8_t>(candidate_count);
    for (size_t index = 0U; index < candidate_count; ++index) {
        packed.ids[index] = cell.candidates[index];
    }
    return packed;
}

// Reads one 8-bit or 16-bit little-endian tile index from
// `[address, address + cell_bytes)`.
[[nodiscard]] inline uint16_t ReadMapCell(
    const uint8_t* ram_64k,
    int address,
    int cell_bytes) noexcept
{
    if (cell_bytes == 2) {
        const uint16_t low_byte = static_cast<uint16_t>(ram_64k[static_cast<size_t>(address)]);
        const uint16_t high_byte = static_cast<uint16_t>(ram_64k[static_cast<size_t>(address + 1)]);
        return static_cast<uint16_t>(low_byte | static_cast<uint16_t>(high_byte << 8U));
    }
    return static_cast<uint16_t>(ram_64k[static_cast<size_t>(address)]);
}

// Returns true when the `cell_bytes`-wide cell at `address` lies within
// searchable RAM (`[kMapScanStartAddress, kRamSizeBytes - cell_bytes]`) and
// has no bytes marked in `excluded`.
[[nodiscard]] inline bool IsRamCellAccessible(
    const std::vector<uint8_t>& excluded,
    int address,
    int cell_bytes) noexcept
{
    if (address < kMapScanStartAddress || address > kRamSizeBytes - cell_bytes) {
        return false;
    }
    if (excluded[static_cast<size_t>(address)] != 0U) {
        return false;
    }
    return cell_bytes == 1 || excluded[static_cast<size_t>(address + 1)] == 0U;
}

// Computes the signed RAM address offset from `base_address` by
// `(row_delta, col_delta)` cells under `layout`, `stride`, and `cell_bytes`.
[[nodiscard]] inline int ComputeMapCellAddress(
    int base_address,
    int row_delta,
    int col_delta,
    int stride,
    int cell_bytes,
    vchar64::vice::ViceMapLayout layout) noexcept
{
    if (layout == vchar64::vice::ViceMapLayout::kColumnMajor) {
        return base_address + col_delta * stride * cell_bytes + row_delta * cell_bytes;
    }
    const int row_sign = (layout == vchar64::vice::ViceMapLayout::kRowMajorFlipY) ? -1 : 1;
    return base_address + row_sign * row_delta * stride * cell_bytes + col_delta * cell_bytes;
}

// Returns true when `value` belongs to `cell.candidates`.
[[nodiscard]] inline bool CellMatchesValue(
    const ConstraintCell& cell,
    uint16_t value) noexcept
{
    for (const uint16_t candidate : cell.candidates) {
        if (candidate == value) {
            return true;
        }
    }
    return false;
}

// Single cross-axis cell checked in O(1) to reject wrong map strides early.
struct ProbePoint {
    int row = 0;
    int col = 0;
    InlineCandidates candidates { };
};

// Up to two cross-axis probe points paired with an anchor for O(1) stride
// filtering.
struct CrossAxisProbes {
    std::array<ProbePoint, 2> points { };
    int count = 0;
};

// Ranked candidate cross-axis cell scored during probe selection.
struct CandidateProbe {
    int row = 0;
    int col = 0;
    int score = 0;
};

// Pass 3A primary anchor: 3..6 contiguous grid cells along one row or column.
struct ContiguousAnchor {
    int row = 0;
    int col = 0;
    int length = 0;
    std::array<InlineCandidates, 6> run { };
    CrossAxisProbes probes { };
    int score = 0;
};

// Pass 3B fallback anchor: two non-dominant cells separated by `gap` cells on
// one row or column, tolerating animated tiles and moving char-based actors.
struct GappedAnchor {
    int first_row = 0;
    int first_col = 0;
    int gap = 2;
    InlineCandidates first_candidates { };
    InlineCandidates second_candidates { };
    CrossAxisProbes probes { };
    int score = 0;
};

// Stage 4 verified 2D viewport hit passed into Stage 5 boundary expansion.
struct VerifiedViewportHit {
    // Signed RAM address of constraint grid cell (0, 0); may be negative when
    // occluded or clipped leading cells project below $0000.
    int viewport_origin_address = 0;
    int stride = 0;
    vchar64::vice::ViceMapLayout layout = vchar64::vice::ViceMapLayout::kRowMajor;
    int cell_bytes = 1;
    // Matched bounding box used to anchor Stage 5 camera-offset expansion.
    int min_matched_row = 0;
    int max_matched_row = 0;
    int min_matched_col = 0;
    int max_matched_col = 0;
    int matched_cells = 0;
    int total_valid_cells = 0;
    double match_ratio = 0.0;
    int matched_zero_count = 0;
    // True when tile 0 is absent or not the dominant screen class; enables
    // Stage 5 zero-padding boundary scoring without penalizing sky/background
    // strips.
    bool can_score_zero_padding = true;
};

// Selects up to 2 diverse cross-axis probe cells (`row != anchor_row` for
// horizontal anchors, `col != anchor_col` for vertical anchors) with `1..4`
// candidates, preferring rare non-dominant full tiles on distinct rows/cols.
// `anchor_salt` diversifies ties per anchor.
[[nodiscard]] CrossAxisProbes SelectCrossAxisProbes(
    const ConstraintGrid& grid,
    const ScreenAnchoredTileCatalog& catalog,
    const std::vector<int>& class_frequencies,
    bool is_col_major,
    int anchor_row,
    int anchor_col,
    int anchor_salt)
{
    CrossAxisProbes result;
    std::vector<CandidateProbe> candidates;
    for (int row = 0; row < grid.rows; ++row) {
        if (!is_col_major && row == anchor_row) {
            continue;
        }
        for (int col = 0; col < grid.cols; ++col) {
            if (is_col_major && col == anchor_col) {
                continue;
            }
            const ConstraintCell& cell = grid.cells[static_cast<size_t>(row * grid.cols + col)];
            if (cell.candidates.empty() || cell.candidates.size() > 4U) {
                continue;
            }
            const int class_id = catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[0])];
            const int frequency = (class_id >= 0 && class_id < static_cast<int>(class_frequencies.size()))
                ? class_frequencies[static_cast<size_t>(class_id)]
                : 100;
            const int cross_distance = is_col_major ? std::abs(col - anchor_col) : std::abs(row - anchor_row);
            int score = (!cell.is_dominant ? 300 : 0)
                + (cell.candidates.size() == 1U ? 80 : -static_cast<int>(cell.candidates.size()) * 25)
                + (!cell.is_border ? 40 : 0)
                + std::max(0, 60 - frequency * 2)
                - cross_distance * 3;
            // Deterministic diversity across anchors so one sprite cannot defeat all anchors.
            if (((row * 7 + col * 13 + anchor_salt * 5) & 3) == 0) {
                score += 15;
            }
            candidates.push_back(CandidateProbe { row, col, score });
        }
    }
    if (candidates.empty()) {
        return result;
    }
    std::sort(
        candidates.begin(),
        candidates.end(),
        [](const CandidateProbe& lhs, const CandidateProbe& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            if (lhs.row != rhs.row) {
                return lhs.row < rhs.row;
            }
            return lhs.col < rhs.col;
        });

    const CandidateProbe& primary_probe = candidates[0];
    result.points[0] = ProbePoint {
        primary_probe.row,
        primary_probe.col,
        MakeInlineCandidates(grid.cells[static_cast<size_t>(primary_probe.row * grid.cols + primary_probe.col)]),
    };
    result.count = 1;

    // Prefer Probe 1 on both a different row and a different column from Probe 0.
    int second_index = -1;
    for (size_t index = 1U; index < candidates.size(); ++index) {
        if (candidates[index].row != primary_probe.row && candidates[index].col != primary_probe.col) {
            second_index = static_cast<int>(index);
            break;
        }
    }
    if (second_index < 0 && candidates.size() > 1U) {
        second_index = 1;
    }
    if (second_index >= 0) {
        const CandidateProbe& secondary_probe = candidates[static_cast<size_t>(second_index)];
        result.points[1] = ProbePoint {
            secondary_probe.row,
            secondary_probe.col,
            MakeInlineCandidates(grid.cells[static_cast<size_t>(secondary_probe.row * grid.cols + secondary_probe.col)]),
        };
        result.count = 2;
    }
    return result;
}

// Selects up to `max_count` highest-scoring elements from evenly spaced
// buckets across `items`, preserving spatial spread across the screen.
template <typename T>
[[nodiscard]] std::vector<T> SelectBestPerBucket(const std::vector<T>& items, size_t max_count)
{
    if (max_count == 0U) {
        return { };
    }
    if (items.size() <= max_count) {
        return items;
    }
    std::vector<T> selected;
    selected.reserve(max_count);
    for (size_t bucket = 0U; bucket < max_count; ++bucket) {
        const size_t start = (bucket * items.size()) / max_count;
        const size_t end = ((bucket + 1U) * items.size()) / max_count;
        size_t best_index = start;
        for (size_t index = start + 1U; index < end; ++index) {
            if (items[index].score > items[best_index].score) {
                best_index = index;
            }
        }
        selected.push_back(items[best_index]);
    }
    return selected;
}

// Extracts up to 6 diverse contiguous runs (`length in [3..6]`) along distinct
// rows (horizontal) or distinct columns (vertical).
[[nodiscard]] std::vector<ContiguousAnchor> ExtractContiguousAnchors(
    const ConstraintGrid& grid,
    const ScreenAnchoredTileCatalog& catalog,
    const std::vector<int>& class_frequencies,
    bool is_col_major)
{
    const int line_count = is_col_major ? grid.cols : grid.rows;
    const int line_length = is_col_major ? grid.rows : grid.cols;
    if (line_count < 2 || line_length < 3) {
        return { };
    }

    std::vector<ContiguousAnchor> line_anchors;
    line_anchors.reserve(static_cast<size_t>(line_count));

    for (int line = 0; line < line_count; ++line) {
        ContiguousAnchor best_on_line;
        bool has_best = false;
        const int max_length = std::min(6, line_length);

        for (int length = max_length; length >= 3; --length) {
            for (int pos = 0; pos + length <= line_length; ++pos) {
                bool valid = true;
                std::array<int, 6> classes { };
                int distinct = 0;
                int non_dominant_count = 0;
                int fanout = 0;
                int borders = 0;

                for (int offset = 0; offset < length; ++offset) {
                    const int row = is_col_major ? (pos + offset) : line;
                    const int col = is_col_major ? line : (pos + offset);
                    const ConstraintCell& cell = grid.cells[static_cast<size_t>(row * grid.cols + col)];
                    if (cell.candidates.empty() || cell.candidates.size() > 4U) {
                        valid = false;
                        break;
                    }
                    const int class_id = catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[0])];
                    classes[static_cast<size_t>(offset)] = class_id;
                    bool seen = false;
                    for (int prev = 0; prev < offset; ++prev) {
                        if (classes[static_cast<size_t>(prev)] == class_id) {
                            seen = true;
                            break;
                        }
                    }
                    if (!seen) {
                        ++distinct;
                    }
                    if (!cell.is_dominant) {
                        ++non_dominant_count;
                    }
                    fanout += static_cast<int>(cell.candidates.size());
                    if (cell.is_border) {
                        ++borders;
                    }
                }
                if (!valid || distinct < 2) {
                    continue;
                }

                const int score = (distinct >= 3 ? 1000 : 0)
                    + length * 100
                    + non_dominant_count * 45
                    + distinct * 30
                    - fanout * 8
                    - borders * 12;
                if (!has_best || score > best_on_line.score) {
                    best_on_line.row = is_col_major ? pos : line;
                    best_on_line.col = is_col_major ? line : pos;
                    best_on_line.length = length;
                    best_on_line.score = score;
                    for (int offset = 0; offset < length; ++offset) {
                        const int row = is_col_major ? (pos + offset) : line;
                        const int col = is_col_major ? line : (pos + offset);
                        best_on_line.run[static_cast<size_t>(offset)]
                            = MakeInlineCandidates(grid.cells[static_cast<size_t>(row * grid.cols + col)]);
                    }
                    has_best = true;
                }
            }
        }

        if (has_best) {
            best_on_line.probes = SelectCrossAxisProbes(
                grid,
                catalog,
                class_frequencies,
                is_col_major,
                best_on_line.row,
                best_on_line.col,
                line);
            if (best_on_line.probes.count > 0) {
                line_anchors.push_back(best_on_line);
            }
        }
    }

    // Spread up to 6 anchors evenly across the screen so a HUD or local sprite
    // cluster cannot occlude every anchor.
    constexpr size_t kMaxContiguousAnchors = 6U;
    return SelectBestPerBucket(line_anchors, kMaxContiguousAnchors);
}

// Extracts diverse non-dominant gapped pairs `(pos, pos + gap)` with
// `gap in [2..6]` spread across distinct lines, column parities, and gaps for
// animated / heavily occluded scenes when contiguous runs fail.
[[nodiscard]] std::vector<GappedAnchor> ExtractGappedAnchors(
    const ConstraintGrid& grid,
    const ScreenAnchoredTileCatalog& catalog,
    const std::vector<int>& class_frequencies,
    bool is_col_major,
    size_t max_anchors)
{
    const int line_count = is_col_major ? grid.cols : grid.rows;
    const int line_length = is_col_major ? grid.rows : grid.cols;
    if (line_count < 2 || line_length < 3) {
        return { };
    }

    std::vector<GappedAnchor> line_pairs;
    line_pairs.reserve(static_cast<size_t>(line_count));

    for (int line = 0; line < line_count; ++line) {
        const int preferred_gap = 2 + (line % 5);
        const int preferred_parity = line % 3;
        GappedAnchor best_pair;
        bool has_best = false;

        for (int gap = 2; gap <= std::min(6, line_length - 1); ++gap) {
            for (int pos = 0; pos + gap < line_length; ++pos) {
                const int first_row = is_col_major ? pos : line;
                const int first_col = is_col_major ? line : pos;
                const int second_row = is_col_major ? (pos + gap) : line;
                const int second_col = is_col_major ? line : (pos + gap);
                const ConstraintCell& first_cell = grid.cells[static_cast<size_t>(first_row * grid.cols + first_col)];
                const ConstraintCell& second_cell = grid.cells[static_cast<size_t>(second_row * grid.cols + second_col)];
                if (first_cell.candidates.empty() || first_cell.candidates.size() > 4U
                    || second_cell.candidates.empty() || second_cell.candidates.size() > 4U) {
                    continue;
                }
                if (first_cell.is_dominant || second_cell.is_dominant) {
                    continue;
                }
                const int first_class_id = catalog.tile_to_class_id[static_cast<size_t>(first_cell.candidates[0])];
                const int second_class_id = catalog.tile_to_class_id[static_cast<size_t>(second_cell.candidates[0])];
                if (first_class_id == second_class_id) {
                    continue;
                }
                const int first_frequency = (first_class_id >= 0 && first_class_id < static_cast<int>(class_frequencies.size()))
                    ? class_frequencies[static_cast<size_t>(first_class_id)]
                    : 100;
                const int second_frequency = (second_class_id >= 0 && second_class_id < static_cast<int>(class_frequencies.size()))
                    ? class_frequencies[static_cast<size_t>(second_class_id)]
                    : 100;
                const int score = std::max(0, 80 - first_frequency * 2)
                    + std::max(0, 80 - second_frequency * 2)
                    + (gap == preferred_gap ? 45 : 0)
                    + ((pos % 3) == preferred_parity ? 35 : 0)
                    - static_cast<int>(first_cell.candidates.size() + second_cell.candidates.size()) * 15
                    - (first_cell.is_border ? 20 : 0)
                    - (second_cell.is_border ? 20 : 0);
                if (!has_best || score > best_pair.score) {
                    best_pair.first_row = first_row;
                    best_pair.first_col = first_col;
                    best_pair.gap = gap;
                    best_pair.first_candidates = MakeInlineCandidates(first_cell);
                    best_pair.second_candidates = MakeInlineCandidates(second_cell);
                    best_pair.score = score;
                    has_best = true;
                }
            }
        }

        if (has_best) {
            best_pair.probes = SelectCrossAxisProbes(
                grid,
                catalog,
                class_frequencies,
                is_col_major,
                best_pair.first_row,
                best_pair.first_col,
                line + 17);
            if (best_pair.probes.count > 0) {
                line_pairs.push_back(best_pair);
            }
        }
    }

    return SelectBestPerBucket(line_pairs, max_anchors);
}

// Stage 4: Runs fuzzy 2D viewport verification with a two-tier confidence gate
// (high-confidence >= 65% and partial/animated-scene >= 50%). Returns a
// `VerifiedViewportHit` on acceptance, or `std::nullopt` on rejection.
[[nodiscard]] std::optional<VerifiedViewportHit> VerifyViewportHit(
    const uint8_t* ram_64k,
    const std::vector<uint8_t>& excluded,
    const ScreenAnchoredTileCatalog& catalog,
    const ConstraintGrid& grid,
    int viewport_origin_address,
    int stride,
    vchar64::vice::ViceMapLayout layout,
    int cell_bytes) noexcept
{
    const bool is_col_major = (layout == vchar64::vice::ViceMapLayout::kColumnMajor);
    const int min_partial_matches = (grid.total_valid_cells + 1) / 2;

    int matched = 0;
    int non_dominant_matched = 0;
    int remaining = grid.total_valid_cells;
    int min_row = grid.rows;
    int max_row = -1;
    int min_col = grid.cols;
    int max_col = -1;
    int matched_zero_count = 0;

    static_assert(State::kMaxArbitraryTiles <= kMaxClassCount);
    std::array<uint64_t, 16> seen_class_bits { };
    int distinct_matched_classes = 0;

    for (int row = 0; row < grid.rows; ++row) {
        for (int col = 0; col < grid.cols; ++col) {
            const ConstraintCell& cell = grid.cells[static_cast<size_t>(row * grid.cols + col)];
            if (cell.candidates.empty()) {
                continue;
            }

            const int cell_address = ComputeMapCellAddress(
                viewport_origin_address,
                row,
                col,
                stride,
                cell_bytes,
                layout);

            bool cell_matched = false;
            uint16_t ram_value = 0U;
            // Count out-of-bounds and excluded cells as misses (they still
            // decrement `remaining`) so partial overlaps cannot inflate match_ratio.
            if (IsRamCellAccessible(excluded, cell_address, cell_bytes)) {
                ram_value = ReadMapCell(ram_64k, cell_address, cell_bytes);
                cell_matched = CellMatchesValue(cell, ram_value);
            }

            --remaining;
            if (cell_matched) {
                ++matched;
                if (!cell.is_dominant) {
                    ++non_dominant_matched;
                }
                if (ram_value == 0U) {
                    ++matched_zero_count;
                }
                if (row < min_row) {
                    min_row = row;
                }
                if (row > max_row) {
                    max_row = row;
                }
                if (col < min_col) {
                    min_col = col;
                }
                if (col > max_col) {
                    max_col = col;
                }
                if (static_cast<int>(ram_value) < catalog.tile_count) {
                    const int class_id = catalog.tile_to_class_id[static_cast<size_t>(ram_value)];
                    if (class_id >= 0 && class_id < kMaxClassCount) {
                        const size_t word = static_cast<size_t>(class_id) >> 6U;
                        const uint64_t bit = uint64_t { 1U } << (static_cast<unsigned int>(class_id) & 63U);
                        if ((seen_class_bits[word] & bit) == 0U) {
                            seen_class_bits[word] |= bit;
                            ++distinct_matched_classes;
                        }
                    }
                }
            }

            if (matched + remaining < min_partial_matches) {
                return std::nullopt;
            }
        }
    }

    if (max_row < min_row || max_col < min_col) {
        return std::nullopt;
    }

    const int matched_span = is_col_major ? (max_row - min_row + 1) : (max_col - min_col + 1);
    if (matched_span > stride) {
        return std::nullopt;
    }

    const double match_ratio = static_cast<double>(matched) / static_cast<double>(grid.total_valid_cells);
    const double non_dominant_ratio = (grid.non_dominant_total > 0)
        ? (static_cast<double>(non_dominant_matched) / static_cast<double>(grid.non_dominant_total))
        : 0.0;

    // Two-tier confidence gate: high-confidence (>= 65%) covers normal and
    // sprite-occluded screens; partial (>= 50% with >= 3 distinct classes)
    // rescues animated tiles and moving char-based actors while non-dominant
    // floors block blank-sky false positives.
    const bool is_large_tile = (catalog.tile_width >= 6 || catalog.tile_height >= 6);
    const int high_min_valid = is_large_tile ? 4 : 6;
    const int high_min_classes = (grid.distinct_grid_classes >= 4) ? 3 : 2;
    const bool passes_high = (grid.total_valid_cells >= high_min_valid)
        && (match_ratio >= 0.65)
        && (non_dominant_ratio >= 0.55)
        && (distinct_matched_classes >= high_min_classes);

    const int partial_min_matched = is_large_tile ? 5 : 6;
    const bool passes_partial = (match_ratio >= 0.50)
        && (non_dominant_ratio >= 0.45)
        && (matched >= partial_min_matched)
        && (distinct_matched_classes >= 3);

    if (!passes_high && !passes_partial) {
        return std::nullopt;
    }

    VerifiedViewportHit hit;
    hit.viewport_origin_address = viewport_origin_address;
    hit.stride = stride;
    hit.layout = layout;
    hit.cell_bytes = cell_bytes;
    hit.min_matched_row = min_row;
    hit.max_matched_row = max_row;
    hit.min_matched_col = min_col;
    hit.max_matched_col = max_col;
    hit.matched_cells = matched;
    hit.total_valid_cells = grid.total_valid_cells;
    hit.match_ratio = match_ratio;
    hit.matched_zero_count = matched_zero_count;
    hit.can_score_zero_padding = (matched_zero_count == 0)
        || (grid.dominant_class_id < 0)
        || (catalog.tile_to_class_id[0] != grid.dominant_class_id);
    return hit;
}

// Packs `(viewport_origin_address, stride, layout)` into a 64-bit deduplication
// key. Adds a `+0x400000` bias so negative signed origins pack cleanly into
// the low 24 bits without collisions.
[[nodiscard]] inline uint64_t PackViewportHitKey(
    int viewport_origin_address,
    int stride,
    vchar64::vice::ViceMapLayout layout) noexcept
{
    const uint64_t biased_origin = static_cast<uint64_t>(static_cast<int64_t>(viewport_origin_address) + 0x400000LL) & 0xFFFFFFULL;
    const uint64_t packed_stride = static_cast<uint64_t>(stride & 0xFFF) << 24U;
    const uint64_t packed_layout = static_cast<uint64_t>(static_cast<uint8_t>(layout) & 0x0FU) << 36U;
    return biased_origin | packed_stride | packed_layout;
}

// Stage 3 anchor strategy: primary contiguous runs (Pass 3A) or gapped pairs
// (Pass 3B fallback run only when Pass 3A yields zero hits globally).
enum class AnchorSearchMode {
    kContiguous,
    kGapped,
};

// Shared Stage 3 scan context and verification budget for one `(grid, axis)` pass.
struct AxisSearchState {
    const uint8_t* ram_64k = nullptr;
    const std::vector<uint8_t>& excluded;
    const ScreenAnchoredTileCatalog& catalog;
    const ConstraintGrid& grid;
    bool is_col_major = false;
    int cell_bytes = 1;
    const std::atomic<bool>* cancel_flag = nullptr;
    std::vector<VerifiedViewportHit>& verified_hits;
    std::unordered_set<uint64_t> evaluated_keys { };
    int total_verifications = 0;
};

// Tests candidate strides `[min_stride..kMaxMapStride]` and layout signs for a
// matched anchor at `anchor_address`, running O(1) dual cross-axis probes
// before invoking Stage 4 `VerifyViewportHit`.
//
// In/out parameters:
// - `state.evaluated_keys` records tested `(origin, stride, layout)` keys.
// - `state.total_verifications` and `anchor_verifications` are incremented up
//   to `kMaxVerificationsPerPass` and `per_anchor_cap`.
// - `state.verified_hits` is appended to whenever `VerifyViewportHit` accepts.
//
// Returns false if cooperative cancellation was triggered, true otherwise.
[[nodiscard]] bool ProbeAnchorStridesAndVerify(
    AxisSearchState& state,
    int anchor_address,
    int anchor_row,
    int anchor_col,
    int min_stride,
    const CrossAxisProbes& probes,
    int& anchor_verifications,
    int per_anchor_cap)
{
    const int sign_count = state.is_col_major ? 1 : 2;
    const int cell_bytes = state.cell_bytes;
    for (int stride = min_stride; stride <= kMaxMapStride; ++stride) {
        if (state.total_verifications >= kMaxVerificationsPerPass
            || anchor_verifications >= per_anchor_cap) {
            break;
        }
        for (int sign_index = 0; sign_index < sign_count; ++sign_index) {
            const vchar64::vice::ViceMapLayout layout = state.is_col_major
                ? vchar64::vice::ViceMapLayout::kColumnMajor
                : ((sign_index == 0) ? vchar64::vice::ViceMapLayout::kRowMajor
                                     : vchar64::vice::ViceMapLayout::kRowMajorFlipY);
            bool probe_hit = false;
            for (int probe_index = 0; probe_index < probes.count; ++probe_index) {
                const ProbePoint& probe = probes.points[static_cast<size_t>(probe_index)];
                const int probe_address = ComputeMapCellAddress(
                    anchor_address,
                    probe.row - anchor_row,
                    probe.col - anchor_col,
                    stride,
                    cell_bytes,
                    layout);
                if (IsRamCellAccessible(state.excluded, probe_address, cell_bytes)
                    && InlineCandidatesMatch(probe.candidates, ReadMapCell(state.ram_64k, probe_address, cell_bytes))) {
                    probe_hit = true;
                    break;
                }
            }
            if (!probe_hit) {
                continue;
            }
            if (state.total_verifications >= kMaxVerificationsPerPass
                || anchor_verifications >= per_anchor_cap) {
                break;
            }
            const int origin_address = ComputeMapCellAddress(
                anchor_address,
                -anchor_row,
                -anchor_col,
                stride,
                cell_bytes,
                layout);
            const uint64_t key = PackViewportHitKey(origin_address, stride, layout);
            if (!state.evaluated_keys.insert(key).second) {
                continue;
            }
            ++state.total_verifications;
            ++anchor_verifications;
            if ((state.total_verifications & 0xFF) == 0 && IsCanceled(state.cancel_flag)) {
                return false;
            }
            const std::optional<VerifiedViewportHit> verified = VerifyViewportHit(
                state.ram_64k,
                state.excluded,
                state.catalog,
                state.grid,
                origin_address,
                stride,
                layout,
                cell_bytes);
            if (verified.has_value()) {
                state.verified_hits.push_back(*verified);
            }
        }
    }
    return true;
}

// Pass 3A helper: scans RAM for contiguous 3..6-cell anchors and appends
// accepted viewport hits to `state.verified_hits`.
void SearchContiguousAnchors(
    AxisSearchState& state,
    const std::vector<int>& class_frequencies)
{
    const std::vector<ContiguousAnchor> anchors = ExtractContiguousAnchors(
        state.grid,
        state.catalog,
        class_frequencies,
        state.is_col_major);
    if (anchors.empty()) {
        return;
    }
    const int cell_bytes = state.cell_bytes;
    const int per_anchor_cap = std::max(512, kMaxVerificationsPerPass / static_cast<int>(anchors.size()));

    for (const ContiguousAnchor& anchor : anchors) {
        if (IsCanceled(state.cancel_flag) || state.total_verifications >= kMaxVerificationsPerPass) {
            return;
        }
        int anchor_verifications = 0;
        const int max_address = kRamSizeBytes - anchor.length * cell_bytes;
        const int min_stride = std::max(4, anchor.length);

        for (int address = kMapScanStartAddress; address <= max_address; ++address) {
            if ((address & 0x0FFF) == 0 && IsCanceled(state.cancel_flag)) {
                return;
            }
            if (!IsRamCellAccessible(state.excluded, address, cell_bytes)
                || !InlineCandidatesMatch(anchor.run[0], ReadMapCell(state.ram_64k, address, cell_bytes))) {
                continue;
            }
            bool run_matched = true;
            for (int offset = 1; offset < anchor.length; ++offset) {
                const int cell_address = address + offset * cell_bytes;
                if (!IsRamCellAccessible(state.excluded, cell_address, cell_bytes)
                    || !InlineCandidatesMatch(
                        anchor.run[static_cast<size_t>(offset)],
                        ReadMapCell(state.ram_64k, cell_address, cell_bytes))) {
                    run_matched = false;
                    break;
                }
            }
            if (!run_matched) {
                continue;
            }
            if (!ProbeAnchorStridesAndVerify(
                    state,
                    address,
                    anchor.row,
                    anchor.col,
                    min_stride,
                    anchor.probes,
                    anchor_verifications,
                    per_anchor_cap)) {
                return;
            }
            if (anchor_verifications >= per_anchor_cap
                || state.total_verifications >= kMaxVerificationsPerPass) {
                break;
            }
        }
    }
}

// Pass 3B fallback helper: scans RAM for non-dominant gapped anchor pairs when
// Pass 3A yields zero hits globally, appending verified hits to
// `state.verified_hits`.
void SearchGappedAnchors(
    AxisSearchState& state,
    const std::vector<int>& class_frequencies)
{
    const size_t initial_hits = state.verified_hits.size();
    const std::vector<GappedAnchor> gapped_anchors = ExtractGappedAnchors(
        state.grid,
        state.catalog,
        class_frequencies,
        state.is_col_major,
        kMaxGappedAnchors);
    if (gapped_anchors.empty()) {
        return;
    }
    const int cell_bytes = state.cell_bytes;
    const int per_anchor_cap = std::max(256, kMaxVerificationsPerPass / static_cast<int>(gapped_anchors.size()));

    for (size_t gapped_index = 0U; gapped_index < gapped_anchors.size(); ++gapped_index) {
        // Stop after wave 1 (6 anchors) if this axis already found verified hits.
        if (gapped_index == 6U && state.verified_hits.size() > initial_hits) {
            break;
        }
        if (IsCanceled(state.cancel_flag) || state.total_verifications >= kMaxVerificationsPerPass) {
            return;
        }
        const GappedAnchor& anchor = gapped_anchors[gapped_index];
        int anchor_verifications = 0;
        const int max_address = kRamSizeBytes - (anchor.gap + 1) * cell_bytes;
        const int min_stride = std::max(4, anchor.gap + 1);

        for (int address = kMapScanStartAddress; address <= max_address; ++address) {
            if ((address & 0x0FFF) == 0 && IsCanceled(state.cancel_flag)) {
                return;
            }
            if (!IsRamCellAccessible(state.excluded, address, cell_bytes)
                || !InlineCandidatesMatch(anchor.first_candidates, ReadMapCell(state.ram_64k, address, cell_bytes))) {
                continue;
            }
            const int second_address = address + anchor.gap * cell_bytes;
            if (!IsRamCellAccessible(state.excluded, second_address, cell_bytes)
                || !InlineCandidatesMatch(anchor.second_candidates, ReadMapCell(state.ram_64k, second_address, cell_bytes))) {
                continue;
            }
            if (!ProbeAnchorStridesAndVerify(
                    state,
                    address,
                    anchor.first_row,
                    anchor.first_col,
                    min_stride,
                    anchor.probes,
                    anchor_verifications,
                    per_anchor_cap)) {
                return;
            }
            if (anchor_verifications >= per_anchor_cap
                || state.total_verifications >= kMaxVerificationsPerPass) {
                break;
            }
        }
    }
}

// Stage 3: Scans 64 KiB RAM along one layout axis (`is_col_major == false` for
// Row-Major + Flip-Y, `true` for Column-Major) using either Pass 3A contiguous
// anchors or Pass 3B gapped fallback anchors with O(1) dual cross-axis probes.
//
// Appends accepted `VerifiedViewportHit` records to `verified_hits` (existing
// entries are preserved) and returns early if `cancel_flag` is set or the
// per-pass verification budget is exhausted.
void SearchAxisForViewportHits(
    const uint8_t* ram_64k,
    const std::vector<uint8_t>& excluded,
    const ScreenAnchoredTileCatalog& catalog,
    const ConstraintGrid& grid,
    bool is_col_major,
    int cell_bytes,
    AnchorSearchMode search_mode,
    const std::atomic<bool>* cancel_flag,
    std::vector<VerifiedViewportHit>& verified_hits)
{
    std::vector<int> class_frequencies(static_cast<size_t>(std::max(1, catalog.class_count)), 0);
    for (const ConstraintCell& cell : grid.cells) {
        if (!cell.candidates.empty()) {
            const int class_id = catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[0])];
            if (class_id >= 0 && class_id < catalog.class_count) {
                ++class_frequencies[static_cast<size_t>(class_id)];
            }
        }
    }

    AxisSearchState state {
        .ram_64k = ram_64k,
        .excluded = excluded,
        .catalog = catalog,
        .grid = grid,
        .is_col_major = is_col_major,
        .cell_bytes = cell_bytes,
        .cancel_flag = cancel_flag,
        .verified_hits = verified_hits,
        .evaluated_keys = { },
        .total_verifications = 0,
    };
    state.evaluated_keys.reserve(1024U);

    if (search_mode == AnchorSearchMode::kContiguous) {
        SearchContiguousAnchors(state, class_frequencies);
    } else {
        SearchGappedAnchors(state, class_frequencies);
    }
}

// Evaluates horizontal visual seam similarity between two flat-catalog tiles.
// Masks glyph indices to 6 bits (`& 0x3F`) in Extended Color Mode because bits
// 6..7 encode background color selectors rather than glyph indices.
[[nodiscard]] SeamMatch FlatTileHorizontalSeam(
    const ScreenAnchoredTileCatalog& catalog,
    int left_tile,
    int right_tile,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    bool is_ecm) noexcept
{
    const int tile_width = catalog.tile_width;
    const int tile_height = catalog.tile_height;
    const int tile_area = catalog.tile_area;
    SeamMatch match;
    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        uint8_t left_char = catalog.flat_tiles[static_cast<size_t>(left_tile * tile_area + sub_y * tile_width + (tile_width - 1))];
        uint8_t right_char = catalog.flat_tiles[static_cast<size_t>(right_tile * tile_area + sub_y * tile_width)];
        if (is_ecm) {
            left_char = static_cast<uint8_t>(left_char & 0x3FU);
            right_char = static_cast<uint8_t>(right_char & 0x3FU);
        }
        AccumulateSeamSample(seam_luts.hSeam, left_char, right_char, match);
    }
    return match;
}

// Evaluates vertical visual seam similarity between two flat-catalog tiles.
// Masks glyph indices to 6 bits (`& 0x3F`) in Extended Color Mode because bits
// 6..7 encode background color selectors rather than glyph indices.
[[nodiscard]] SeamMatch FlatTileVerticalSeam(
    const ScreenAnchoredTileCatalog& catalog,
    int top_tile,
    int bottom_tile,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    bool is_ecm) noexcept
{
    const int tile_width = catalog.tile_width;
    const int tile_height = catalog.tile_height;
    const int tile_area = catalog.tile_area;
    SeamMatch match;
    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
        uint8_t top_char = catalog.flat_tiles[static_cast<size_t>(top_tile * tile_area + (tile_height - 1) * tile_width + sub_x)];
        uint8_t bottom_char = catalog.flat_tiles[static_cast<size_t>(bottom_tile * tile_area + sub_x)];
        if (is_ecm) {
            top_char = static_cast<uint8_t>(top_char & 0x3FU);
            bottom_char = static_cast<uint8_t>(bottom_char & 0x3FU);
        }
        AccumulateSeamSample(seam_luts.vSeam, top_char, bottom_char, match);
    }
    return match;
}

// Controls whether `CheckMapStripValid` rejects strips overlapping 6502 code pages.
enum class CodePageCheck {
    kAllow,
    kReject,
};

// Heap-allocated 64 KiB prefix sums enabling O(1) strip validity and all-zero
// checks inside Stage 5 (`CheckMapStripValid`) without stressing QThreadPool
// worker stacks.
struct StripPrefixSums {
    // 1-byte cell prefix sums over byte addresses [0..65536] (65,537 entries).
    std::vector<int> invalid_allow_code_1b;
    std::vector<int> invalid_reject_code_1b;
    std::vector<int> non_zero_1b;

    // 2-byte LE cell prefix sums partitioned by byte-address parity
    // (`parity 0` = even `2*k`, `parity 1` = odd `2*k + 1`, 32,769 entries each).
    std::array<std::vector<int>, 2> invalid_allow_code_2b;
    std::array<std::vector<int>, 2> invalid_reject_code_2b;
    std::array<std::vector<int>, 2> non_zero_2b;
};

// Precomputes O(1) strip prefix sums once per `ExpandAndScoreViewportHits()`
// pass for the requested cell widths (`build_1b` and/or `build_2b`).
[[nodiscard]] StripPrefixSums BuildStripPrefixSums(
    const uint8_t* ram_64k,
    int tile_count,
    const std::vector<uint8_t>& excluded,
    const std::array<uint8_t, 256>& code_pages,
    bool build_1b,
    bool build_2b)
{
    StripPrefixSums prefix;
    if (build_1b) {
        const size_t count = static_cast<size_t>(kRamSizeBytes) + 1U;
        prefix.invalid_allow_code_1b.assign(count, 0);
        prefix.invalid_reject_code_1b.assign(count, 0);
        prefix.non_zero_1b.assign(count, 0);
        for (int address = 0; address < kRamSizeBytes; ++address) {
            const bool accessible = IsRamCellAccessible(excluded, address, 1);
            const uint16_t value = ReadMapCell(ram_64k, address, 1);
            const bool in_code = (code_pages[static_cast<size_t>(address >> 8)] != 0U);
            const bool invalid_allow = !accessible || (static_cast<int>(value) >= tile_count);
            const bool invalid_reject = invalid_allow || in_code;
            const size_t slot = static_cast<size_t>(address);
            prefix.invalid_allow_code_1b[slot + 1U] = prefix.invalid_allow_code_1b[slot] + (invalid_allow ? 1 : 0);
            prefix.invalid_reject_code_1b[slot + 1U] = prefix.invalid_reject_code_1b[slot] + (invalid_reject ? 1 : 0);
            prefix.non_zero_1b[slot + 1U] = prefix.non_zero_1b[slot] + ((value != 0U) ? 1 : 0);
        }
    }
    if (build_2b) {
        constexpr size_t kHalfRamSlots = static_cast<size_t>(kRamSizeBytes / 2);
        const size_t count = kHalfRamSlots + 1U;
        for (size_t parity = 0U; parity < 2U; ++parity) {
            prefix.invalid_allow_code_2b[parity].assign(count, 0);
            prefix.invalid_reject_code_2b[parity].assign(count, 0);
            prefix.non_zero_2b[parity].assign(count, 0);
            for (size_t slot = 0U; slot < kHalfRamSlots; ++slot) {
                const int address = static_cast<int>(slot * 2U + parity);
                bool invalid_allow = true;
                bool invalid_reject = true;
                bool non_zero = false;
                if (address + 2 <= kRamSizeBytes) {
                    const bool accessible = IsRamCellAccessible(excluded, address, 2);
                    const uint16_t value = ReadMapCell(ram_64k, address, 2);
                    const bool in_code = (code_pages[static_cast<size_t>(address >> 8)] != 0U)
                        || (code_pages[static_cast<size_t>((address + 1) >> 8)] != 0U);
                    invalid_allow = !accessible || (static_cast<int>(value) >= tile_count);
                    invalid_reject = invalid_allow || in_code;
                    non_zero = (value != 0U);
                }
                prefix.invalid_allow_code_2b[parity][slot + 1U]
                    = prefix.invalid_allow_code_2b[parity][slot] + (invalid_allow ? 1 : 0);
                prefix.invalid_reject_code_2b[parity][slot + 1U]
                    = prefix.invalid_reject_code_2b[parity][slot] + (invalid_reject ? 1 : 0);
                prefix.non_zero_2b[parity][slot + 1U]
                    = prefix.non_zero_2b[parity][slot] + (non_zero ? 1 : 0);
            }
        }
    }
    return prefix;
}

// Invariant RAM, map geometry, and mask state shared across Stage 5 strip
// validation and boundary expansion for one verified viewport hit.
struct MapExpansionContext {
    const uint8_t* ram_64k = nullptr;
    int stride = 0;
    int cell_bytes = 1;
    int tile_count = 0;
    const std::vector<uint8_t>& excluded;
    const std::array<uint8_t, 256>& code_pages;
    const StripPrefixSums& strip_prefix;
};

// Validity and all-zero classification for one map strip in Stage 5.
struct StripCheckResult {
    bool valid = false;
    bool all_zero = true;
};

// Checks in O(1) whether a single `context.stride`-cell map strip at `address`
// is in-bounds, unexcluded, within `context.tile_count`, not in a 6502 code
// page (when `code_page_check == CodePageCheck::kReject`), and whether all
// cells are zero.
[[nodiscard]] StripCheckResult CheckMapStripValid(
    const MapExpansionContext& context,
    int address,
    CodePageCheck code_page_check) noexcept
{
    const int strip_bytes = context.stride * context.cell_bytes;
    if (address < kMapScanStartAddress || address + strip_bytes > kRamSizeBytes) {
        return StripCheckResult { false, false };
    }
    if (context.cell_bytes == 1) {
        const size_t start = static_cast<size_t>(address);
        const size_t end = start + static_cast<size_t>(context.stride);
        const std::vector<int>& invalid_prefix = (code_page_check == CodePageCheck::kReject)
            ? context.strip_prefix.invalid_reject_code_1b
            : context.strip_prefix.invalid_allow_code_1b;
        if (invalid_prefix[end] - invalid_prefix[start] != 0) {
            return StripCheckResult { false, false };
        }
        const bool all_zero = (context.strip_prefix.non_zero_1b[end] - context.strip_prefix.non_zero_1b[start]) == 0;
        return StripCheckResult { true, all_zero };
    }

    const size_t parity = static_cast<size_t>(address & 1);
    const size_t slot_start = static_cast<size_t>(address >> 1);
    const size_t slot_end = slot_start + static_cast<size_t>(context.stride);
    const std::vector<int>& invalid_prefix = (code_page_check == CodePageCheck::kReject)
        ? context.strip_prefix.invalid_reject_code_2b[parity]
        : context.strip_prefix.invalid_allow_code_2b[parity];
    if (invalid_prefix[slot_end] - invalid_prefix[slot_start] != 0) {
        return StripCheckResult { false, false };
    }
    const bool all_zero = (context.strip_prefix.non_zero_2b[parity][slot_end]
                              - context.strip_prefix.non_zero_2b[parity][slot_start])
        == 0;
    return StripCheckResult { true, all_zero };
}

// Returns true when the single cell at `address` is out of bounds, excluded,
// in a 6502 code page, or holds a tile index `>= context.tile_count`.
[[nodiscard]] bool IsHardInvalidCell(
    const MapExpansionContext& context,
    int address) noexcept
{
    if (!IsRamCellAccessible(context.excluded, address, context.cell_bytes)) {
        return true;
    }
    if (context.code_pages[static_cast<size_t>(address >> 8)] != 0U
        || (context.cell_bytes == 2 && context.code_pages[static_cast<size_t>((address + 1) >> 8)] != 0U)) {
        return true;
    }
    return static_cast<int>(ReadMapCell(context.ram_64k, address, context.cell_bytes)) >= context.tile_count;
}

// Expands outward from `start_address` in whole-strip `step_bytes` increments
// (`-strip_bytes` backward or `+strip_bytes` forward), stopping on invalid
// strips and rewinding trailing runs of all-zero padding strips. Returns the
// number of valid strips added after any zero-padding rewind.
[[nodiscard]] int ExpandValidStrips(
    const MapExpansionContext& context,
    int start_address,
    int step_bytes,
    int max_strips,
    int zero_strip_threshold,
    bool allow_interior_zero_bridge) noexcept
{
    int expanded_strips = 0;
    int zero_run = 0;
    int current_address = start_address;
    while (expanded_strips < max_strips) {
        const StripCheckResult strip_check = CheckMapStripValid(
            context,
            current_address,
            CodePageCheck::kReject);
        if (!strip_check.valid) {
            break;
        }
        ++expanded_strips;
        if (strip_check.all_zero) {
            ++zero_run;
            if (!allow_interior_zero_bridge && zero_run >= zero_strip_threshold) {
                expanded_strips -= zero_run;
                zero_run = 0;
                break;
            }
        } else {
            zero_run = 0;
        }
        current_address += step_bytes;
    }
    if (zero_run >= zero_strip_threshold) {
        expanded_strips -= zero_run;
    }
    return expanded_strips;
}

// Marks each 256-byte page classified as baseline 6502 code into a lookup mask.
[[nodiscard]] std::array<uint8_t, 256> BuildCodePageMask(const uint8_t* ram_64k)
{
    const std::vector<std::pair<int, int>> code_ranges = vchar64::vice::CollectBaselineCodeRanges(ram_64k);
    std::array<uint8_t, 256> code_pages { };
    for (const std::pair<int, int>& range : code_ranges) {
        const int page = range.first / 256;
        if (page >= 0 && page < 256) {
            code_pages[static_cast<size_t>(page)] = 1U;
        }
    }
    return code_pages;
}

// Scan direction for measuring a contiguous valid map band around a hit.
enum class BandScanDirection {
    kBackward,
    kForward,
};

// Scans outward from `initial_boundary` (inclusive start for `kBackward`,
// exclusive end for `kForward`) up to `max_band_bytes` from `reference_address`,
// stopping at hard-invalid cells or a 32-byte run of zero tiles (rewinding
// that zero run). Returns the adjusted boundary address.
[[nodiscard]] int ScanValidBandExtent(
    const MapExpansionContext& context,
    int initial_boundary,
    int reference_address,
    int max_band_bytes,
    BandScanDirection direction) noexcept
{
    const int cell_bytes = context.cell_bytes;
    const int step = (direction == BandScanDirection::kForward) ? cell_bytes : -cell_bytes;
    int boundary = initial_boundary;
    int zero_run_bytes = 0;

    while (true) {
        const int probe_address = (direction == BandScanDirection::kForward)
            ? boundary
            : (boundary - cell_bytes);
        if (direction == BandScanDirection::kForward) {
            if (probe_address + cell_bytes > kRamSizeBytes
                || (probe_address - reference_address) > max_band_bytes) {
                break;
            }
        } else {
            if (probe_address < kMapScanStartAddress
                || (reference_address - probe_address) > max_band_bytes) {
                break;
            }
        }
        if (IsHardInvalidCell(context, probe_address)) {
            break;
        }
        if (ReadMapCell(context.ram_64k, probe_address, cell_bytes) == 0U) {
            zero_run_bytes += cell_bytes;
            if (zero_run_bytes >= 32) {
                const int rewind_sign = (direction == BandScanDirection::kForward) ? 1 : -1;
                boundary -= rewind_sign * (zero_run_bytes - cell_bytes);
                break;
            }
        } else {
            zero_run_bytes = 0;
        }
        boundary += step;
    }
    return boundary;
}

// Pre-aggregated visual seam similarities bucketed by cell offset modulo
// stride, enabling O(1) wrap-seam discontinuity scoring per camera offset.
struct WrapSeamResidues {
    std::vector<int> similarity_sum;
    std::vector<int> edge_count;
    int total_similarity_sum = 0;
    int total_edge_count = 0;
};

// Precomputes O(1)-per-camera wrap-seam residue totals over up to 64 sampled
// strips inside the contiguous valid band around `low_ram_strip_base`.
[[nodiscard]] WrapSeamResidues ComputeWrapSeamResidues(
    const MapExpansionContext& context,
    const ScreenAnchoredTileCatalog& catalog,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    bool is_col_major,
    bool is_ecm,
    int low_ram_strip_base,
    int high_ram_strip_base,
    int matched_span)
{
    WrapSeamResidues residues;
    const int stride = context.stride;
    const int cell_bytes = context.cell_bytes;
    const int strip_bytes = stride * cell_bytes;
    residues.similarity_sum.assign(static_cast<size_t>(stride), 0);
    residues.edge_count.assign(static_cast<size_t>(stride), 0);

    const int reference_address = low_ram_strip_base;
    const int max_band_bytes = 64 * strip_bytes;
    const int band_start = ScanValidBandExtent(
        context,
        reference_address,
        reference_address,
        max_band_bytes,
        BandScanDirection::kBackward);
    const int band_end = ScanValidBandExtent(
        context,
        high_ram_strip_base + matched_span * cell_bytes,
        reference_address,
        max_band_bytes,
        BandScanDirection::kForward);

    const int total_band_strips = (band_end - band_start + strip_bytes - 1) / strip_bytes;
    const int step_strips = std::max(1, total_band_strips / 64);
    for (int strip_index = 0; strip_index < total_band_strips; strip_index += step_strips) {
        for (int offset = 0; offset < stride; ++offset) {
            const int first_address = band_start + strip_index * strip_bytes + offset * cell_bytes;
            const int second_address = first_address + cell_bytes;
            if (second_address + cell_bytes > band_end) {
                break;
            }
            const int first_tile = static_cast<int>(ReadMapCell(context.ram_64k, first_address, cell_bytes));
            const int second_tile = static_cast<int>(ReadMapCell(context.ram_64k, second_address, cell_bytes));
            if (first_tile >= catalog.tile_count || second_tile >= catalog.tile_count || first_tile == second_tile) {
                continue;
            }
            const SeamMatch seam = is_col_major
                ? FlatTileVerticalSeam(catalog, first_tile, second_tile, seam_luts, is_ecm)
                : FlatTileHorizontalSeam(catalog, first_tile, second_tile, seam_luts, is_ecm);
            if (seam.edge_count > 0) {
                const int delta_cells = (first_address - reference_address) / cell_bytes;
                const int raw_modulo = delta_cells % stride;
                const int residue = (raw_modulo < 0) ? (raw_modulo + stride) : raw_modulo;
                residues.similarity_sum[static_cast<size_t>(residue)] += seam.similarity_sum;
                residues.edge_count[static_cast<size_t>(residue)] += seam.edge_count;
                residues.total_similarity_sum += seam.similarity_sum;
                residues.total_edge_count += seam.edge_count;
            }
        }
    }
    return residues;
}

// Expansion bounds and composite boundary/seam score for one candidate camera
// offset inside a verified viewport hit's stride.
struct EvaluatedCamera {
    bool valid = false;
    bool viewport_clean = false;
    int start_address = 0;
    int total_strips = 0;
    double score = -1e9;
};

// Evaluates one candidate `camera_offset` (`0..max_camera_offset`) by
// expanding backward/forward in whole-stride steps and scoring hard stops,
// zero-padding boundaries, O(1) wrap-seam discontinuity, and address alignment.
[[nodiscard]] EvaluatedCamera EvaluateCameraOffset(
    const MapExpansionContext& context,
    const VerifiedViewportHit& hit,
    int low_ram_strip_base,
    int high_ram_strip_base,
    int viewport_strips,
    int camera_offset,
    int max_camera_offset,
    int zero_strip_threshold,
    const WrapSeamResidues& wrap_residues) noexcept
{
    EvaluatedCamera result;
    const int stride = context.stride;
    const int cell_bytes = context.cell_bytes;
    const int strip_bytes = stride * cell_bytes;

    const int viewport_start_address = low_ram_strip_base - camera_offset * cell_bytes;
    const int viewport_end_strip_address = high_ram_strip_base - camera_offset * cell_bytes;
    if (viewport_start_address < kMapScanStartAddress
        || viewport_end_strip_address + strip_bytes > kRamSizeBytes) {
        return result;
    }

    // Check whether every strip in the verified viewport band stays within
    // valid tile bounds and unexcluded RAM (code pages exempt inside viewport).
    bool viewport_clean = true;
    for (int strip_address = viewport_start_address;
        strip_address <= viewport_end_strip_address;
        strip_address += strip_bytes) {
        const StripCheckResult strip_check = CheckMapStripValid(
            context,
            strip_address,
            CodePageCheck::kAllow);
        if (!strip_check.valid) {
            viewport_clean = false;
            break;
        }
    }

    // Expand backward and forward in whole-stride steps.
    // When tile 0 is an active viewport background (>= 10% of matched cells)
    // and the tileset has a real ceiling (< 256), allow bridging interior
    // empty-space runs (e.g. SEUCK) and rewind only leading or trailing
    // zero-padding left at the final boundary.
    const bool allow_interior_zero_bridge = (context.tile_count < 256)
        && (hit.matched_zero_count * 10 >= hit.matched_cells);
    const int back_strips = ExpandValidStrips(
        context,
        viewport_start_address - strip_bytes,
        -strip_bytes,
        kMaxPrimaryDimension - viewport_strips,
        zero_strip_threshold,
        allow_interior_zero_bridge);
    const int forward_strips = ExpandValidStrips(
        context,
        viewport_end_strip_address + strip_bytes,
        strip_bytes,
        kMaxPrimaryDimension - viewport_strips - back_strips,
        zero_strip_threshold,
        allow_interior_zero_bridge);

    const int start_address = viewport_start_address - back_strips * strip_bytes;
    const int total_strips = viewport_strips + back_strips + forward_strips;
    const int end_address = start_address + total_strips * strip_bytes;
    if (start_address < kMapScanStartAddress || end_address > kRamSizeBytes || total_strips < 2) {
        return result;
    }

    double camera_score = 0.0;
    const int previous_cell_address = start_address - cell_bytes;
    const int next_cell_address = end_address;
    const bool previous_cell_invalid = IsHardInvalidCell(context, previous_cell_address);
    const bool next_cell_invalid = IsHardInvalidCell(context, next_cell_address);

    // 1. Hard boundary cleanliness.
    if (previous_cell_invalid) {
        camera_score += 0.50;
    }
    if (next_cell_invalid) {
        camera_score += 0.50;
    }

    // 2. Zero-padding cleanliness (only when tile 0 is absent or non-dominant).
    if (hit.can_score_zero_padding) {
        const uint16_t first_cell_value = ReadMapCell(context.ram_64k, start_address, cell_bytes);
        const uint16_t last_cell_value = ReadMapCell(context.ram_64k, end_address - cell_bytes, cell_bytes);
        if (!previous_cell_invalid
            && previous_cell_address >= kMapScanStartAddress
            && ReadMapCell(context.ram_64k, previous_cell_address, cell_bytes) == 0U) {
            camera_score += (first_cell_value != 0U) ? 0.35 : -0.25;
        } else if (first_cell_value == 0U && previous_cell_invalid) {
            camera_score -= 0.15;
        }
        if (!next_cell_invalid
            && next_cell_address <= kRamSizeBytes - cell_bytes
            && ReadMapCell(context.ram_64k, next_cell_address, cell_bytes) == 0U) {
            camera_score += (last_cell_value != 0U) ? 0.35 : -0.25;
        } else if (last_cell_value == 0U && next_cell_invalid) {
            camera_score -= 0.15;
        }

        // Penalize an all-zero leading or trailing strip left over against a hard stop.
        const StripCheckResult first_strip = CheckMapStripValid(context, start_address, CodePageCheck::kAllow);
        const StripCheckResult last_strip = CheckMapStripValid(
            context,
            end_address - strip_bytes,
            CodePageCheck::kAllow);
        if (first_strip.all_zero) {
            camera_score -= 0.30;
        }
        if (last_strip.all_zero) {
            camera_score -= 0.30;
        }
    }

    // 3. Visual wrap-seam discontinuity in O(1) from pre-aggregated residues.
    // Residue `wrap_residue` locates the seam between cell `stride - 1` of one
    // strip and cell `0` of the next strip for `camera_offset`.
    if (max_camera_offset > 0 && !wrap_residues.edge_count.empty()) {
        const int wrap_residue = (stride - 1 - camera_offset) % stride;
        const int wrap_count = wrap_residues.edge_count[static_cast<size_t>(wrap_residue)];
        const int interior_count = wrap_residues.total_edge_count - wrap_count;
        if (wrap_count >= 4 && interior_count >= 8) {
            const double wrap_average = static_cast<double>(
                                            wrap_residues.similarity_sum[static_cast<size_t>(wrap_residue)])
                / (100.0 * static_cast<double>(wrap_count));
            const double interior_average = static_cast<double>(
                                                wrap_residues.total_similarity_sum
                                                - wrap_residues.similarity_sum[static_cast<size_t>(wrap_residue)])
                / (100.0 * static_cast<double>(interior_count));
            camera_score += 1.20 * (interior_average - wrap_average);
        }
    }

    // 4. Alignment tie-breaker.
    if ((start_address & 0xFF) == 0) {
        camera_score += 0.04;
    } else if ((start_address & 0x0F) == 0) {
        camera_score += 0.02;
    }

    result.valid = true;
    result.viewport_clean = viewport_clean;
    result.start_address = start_address;
    result.total_strips = total_strips;
    result.score = camera_score;
    return result;
}

// Constructs a scored `MapDiscovery` from `hit` and `chosen_camera` (demoting
// 40x25 Screen RAM double-buffer mirrors) and merges/appends it into
// `expanded_maps`.
void BuildAndDeduplicateMapDiscovery(
    const uint8_t* ram_64k,
    const vchar64::vice::ViceRipConfig& active_config,
    const ScreenAnchoredTileCatalog& catalog,
    const std::array<uint8_t, kScreenBytes>& screen_chars,
    const VerifiedViewportHit& hit,
    const EvaluatedCamera& chosen_camera,
    bool is_col_major,
    std::vector<vchar64::vice::MapDiscovery>& expanded_maps)
{
    const int map_width = is_col_major ? chosen_camera.total_strips : hit.stride;
    const int map_height = is_col_major ? hit.stride : chosen_camera.total_strips;
    const int total_cells = map_width * map_height;
    const int byte_length = total_cells * hit.cell_bytes;

    std::vector<uint8_t> seen_tiles(static_cast<size_t>(catalog.tile_count), 0U);
    int distinct_values = 0;
    for (int cell_index = 0; cell_index < total_cells; ++cell_index) {
        const uint16_t value = ReadMapCell(
            ram_64k,
            chosen_camera.start_address + cell_index * hit.cell_bytes,
            hit.cell_bytes);
        if (static_cast<int>(value) < catalog.tile_count && seen_tiles[static_cast<size_t>(value)] == 0U) {
            seen_tiles[static_cast<size_t>(value)] = 1U;
            ++distinct_values;
        }
    }

    vchar64::vice::MapDiscovery discovery;
    discovery.address = static_cast<uint16_t>(chosen_camera.start_address);
    discovery.width = map_width;
    discovery.height = map_height;
    discovery.byteLength = byte_length;
    discovery.distinctValues = distinct_values;
    discovery.maxTileIndexUsed = catalog.tile_count - 1;
    discovery.suggestedLayout = hit.layout;
    discovery.layoutInferred = true;
    discovery.matchedLiveScreen = true;
    discovery.is16BitLE = (hit.cell_bytes == 2);
    discovery.screenMatchRatio = hit.match_ratio;

    double score = 20.0 + 4.0 * hit.match_ratio + std::log2(static_cast<double>(std::max(1, byte_length)));
    // Demote 40x25 double-buffer copies of Screen RAM so true larger world
    // maps rank ahead of mirror buffers.
    if (active_config.tilesetMode == vchar64::vice::ViceTilesetMode::kStandard1x1
        && !discovery.is16BitLE
        && discovery.width == kScreenWidth
        && discovery.height == kScreenHeight
        && (chosen_camera.start_address + kScreenBytes) <= kRamSizeBytes) {
        int mirror_matches = 0;
        for (int screen_index = 0; screen_index < kScreenBytes; ++screen_index) {
            const uint8_t raw_byte = ram_64k[static_cast<size_t>(chosen_camera.start_address + screen_index)];
            const uint8_t map_byte = catalog.mask_screen_ecm ? static_cast<uint8_t>(raw_byte & 0x3FU) : raw_byte;
            if (map_byte == screen_chars[static_cast<size_t>(screen_index)]) {
                ++mirror_matches;
            }
        }
        if (mirror_matches * 100 >= kScreenBytes * 98) {
            score -= 4.0;
        }
    }
    discovery.score = score;

    bool merged = false;
    for (vchar64::vice::MapDiscovery& existing : expanded_maps) {
        if (existing.address == discovery.address
            && existing.width == discovery.width
            && existing.height == discovery.height
            && existing.suggestedLayout == discovery.suggestedLayout
            && existing.is16BitLE == discovery.is16BitLE) {
            if (discovery.screenMatchRatio > existing.screenMatchRatio
                || (discovery.screenMatchRatio == existing.screenMatchRatio && discovery.score > existing.score)) {
                existing = discovery;
            }
            merged = true;
            break;
        }
    }
    if (!merged) {
        expanded_maps.push_back(discovery);
    }
}

// Stage 5: Expands every verified viewport hit backward and forward, solves
// `camX` / `camY` via boundary cleanliness + O(1) pre-aggregated visual wrap
// seam drop, deduplicates expanded discoveries, and scores them.
[[nodiscard]] std::vector<vchar64::vice::MapDiscovery> ExpandAndScoreViewportHits(
    const uint8_t* ram_64k,
    const vchar64::vice::ViceRipConfig& active_config,
    const ScreenAnchoredTileCatalog& catalog,
    const std::array<uint8_t, kScreenBytes>& screen_chars,
    const std::vector<uint8_t>& excluded,
    const std::vector<VerifiedViewportHit>& hits,
    const std::atomic<bool>* cancel_flag,
    int max_candidates)
{
    if (hits.empty()) {
        return { };
    }

    constexpr size_t kMaxStage5Hits = 512U;
    std::vector<size_t> selected_hit_indices;
    selected_hit_indices.reserve(hits.size());
    for (size_t index = 0U; index < hits.size(); ++index) {
        selected_hit_indices.push_back(index);
    }
    if (selected_hit_indices.size() > kMaxStage5Hits) {
        auto rank_before = [&hits](size_t lhs_index, size_t rhs_index) {
            const VerifiedViewportHit& lhs = hits[lhs_index];
            const VerifiedViewportHit& rhs = hits[rhs_index];
            if (lhs.match_ratio != rhs.match_ratio) {
                return lhs.match_ratio > rhs.match_ratio;
            }
            if (lhs.matched_cells != rhs.matched_cells) {
                return lhs.matched_cells > rhs.matched_cells;
            }
            if (lhs.stride != rhs.stride) {
                return lhs.stride > rhs.stride;
            }
            return lhs_index < rhs_index;
        };
        std::nth_element(
            selected_hit_indices.begin(),
            selected_hit_indices.begin() + static_cast<std::ptrdiff_t>(kMaxStage5Hits),
            selected_hit_indices.end(),
            rank_before);
        selected_hit_indices.resize(kMaxStage5Hits);
        // Restore original discovery order so exact-tie deduplication stays deterministic.
        std::sort(selected_hit_indices.begin(), selected_hit_indices.end());
    }

    const std::array<uint8_t, 256> code_pages = BuildCodePageMask(ram_64k);
    const bool is_ecm = (active_config.characterMode
        == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));

    bool has_multi_camera_hit = false;
    bool need_1b_prefix = false;
    bool need_2b_prefix = false;
    for (const size_t hit_index : selected_hit_indices) {
        const VerifiedViewportHit& hit = hits[hit_index];
        if (hit.cell_bytes == 1) {
            need_1b_prefix = true;
        } else {
            need_2b_prefix = true;
        }
        const bool is_col_major = (hit.layout == vchar64::vice::ViceMapLayout::kColumnMajor);
        const int matched_span = is_col_major
            ? (hit.max_matched_row - hit.min_matched_row + 1)
            : (hit.max_matched_col - hit.min_matched_col + 1);
        if (hit.stride - matched_span > 0) {
            has_multi_camera_hit = true;
        }
    }

    const StripPrefixSums strip_prefix = BuildStripPrefixSums(
        ram_64k,
        catalog.tile_count,
        excluded,
        code_pages,
        need_1b_prefix,
        need_2b_prefix);

    std::unique_ptr<vchar64::vice::CharsetSeamLuts> seam_luts;
    if (has_multi_camera_hit) {
        const State::CharsetBuffer charset_bytes = vchar64::vice::RipCharsetBytes(ram_64k, active_config);
        const bool is_multicolor = (active_config.characterMode
            == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        seam_luts = vchar64::vice::BuildCharsetSeamLuts(charset_bytes.data(), is_multicolor);
    }

    std::vector<vchar64::vice::MapDiscovery> expanded_maps;
    expanded_maps.reserve(selected_hit_indices.size());

    for (const size_t hit_index : selected_hit_indices) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        const VerifiedViewportHit& hit = hits[hit_index];
        const bool is_col_major = (hit.layout == vchar64::vice::ViceMapLayout::kColumnMajor);
        const int stride = hit.stride;
        const int cell_bytes = hit.cell_bytes;
        const int strip_bytes = stride * cell_bytes;
        const int matched_span = is_col_major
            ? (hit.max_matched_row - hit.min_matched_row + 1)
            : (hit.max_matched_col - hit.min_matched_col + 1);
        const int max_camera_offset = stride - matched_span;
        if (max_camera_offset < 0) {
            continue;
        }

        int low_ram_strip_base = 0;
        int high_ram_strip_base = 0;
        int viewport_strips = 0;
        if (is_col_major) {
            low_ram_strip_base = ComputeMapCellAddress(
                hit.viewport_origin_address,
                hit.min_matched_row,
                hit.min_matched_col,
                stride,
                cell_bytes,
                hit.layout);
            high_ram_strip_base = ComputeMapCellAddress(
                hit.viewport_origin_address,
                hit.min_matched_row,
                hit.max_matched_col,
                stride,
                cell_bytes,
                hit.layout);
            viewport_strips = hit.max_matched_col - hit.min_matched_col + 1;
        } else {
            const int address_min_row = ComputeMapCellAddress(
                hit.viewport_origin_address,
                hit.min_matched_row,
                hit.min_matched_col,
                stride,
                cell_bytes,
                hit.layout);
            const int address_max_row = ComputeMapCellAddress(
                hit.viewport_origin_address,
                hit.max_matched_row,
                hit.min_matched_col,
                stride,
                cell_bytes,
                hit.layout);
            low_ram_strip_base = std::min(address_min_row, address_max_row);
            high_ram_strip_base = std::max(address_min_row, address_max_row);
            viewport_strips = hit.max_matched_row - hit.min_matched_row + 1;
        }
        // Reject hits whose bounding-box strip range falls outside searchable
        // RAM; this guarantees `band_start >= kMapScanStartAddress` and
        // `band_end <= kRamSizeBytes` before all Stage 5 residue seam reads.
        if (low_ram_strip_base < kMapScanStartAddress
            || high_ram_strip_base > kRamSizeBytes - matched_span * cell_bytes) {
            continue;
        }

        const MapExpansionContext context {
            .ram_64k = ram_64k,
            .stride = stride,
            .cell_bytes = cell_bytes,
            .tile_count = catalog.tile_count,
            .excluded = excluded,
            .code_pages = code_pages,
            .strip_prefix = strip_prefix,
        };

        WrapSeamResidues wrap_residues;
        if (max_camera_offset > 0 && seam_luts != nullptr) {
            wrap_residues = ComputeWrapSeamResidues(
                context,
                catalog,
                *seam_luts,
                is_col_major,
                is_ecm,
                low_ram_strip_base,
                high_ram_strip_base,
                matched_span);
        }

        const int zero_strip_threshold = std::max(1, (32 + strip_bytes - 1) / strip_bytes);
        EvaluatedCamera best_clean;
        EvaluatedCamera best_any;
        for (int camera_offset = 0; camera_offset <= max_camera_offset; ++camera_offset) {
            if ((camera_offset & 0x0F) == 0 && IsCanceled(cancel_flag)) {
                return { };
            }
            const EvaluatedCamera evaluated = EvaluateCameraOffset(
                context,
                hit,
                low_ram_strip_base,
                high_ram_strip_base,
                viewport_strips,
                camera_offset,
                max_camera_offset,
                zero_strip_threshold,
                wrap_residues);
            if (!evaluated.valid) {
                continue;
            }
            if (evaluated.viewport_clean && (!best_clean.valid || evaluated.score > best_clean.score)) {
                best_clean = evaluated;
            }
            if (!best_any.valid || evaluated.score > best_any.score) {
                best_any = evaluated;
            }
        }

        const EvaluatedCamera& chosen_camera = best_clean.valid ? best_clean : best_any;
        if (!chosen_camera.valid) {
            continue;
        }

        BuildAndDeduplicateMapDiscovery(
            ram_64k,
            active_config,
            catalog,
            screen_chars,
            hit,
            chosen_camera,
            is_col_major,
            expanded_maps);
    }

    std::sort(
        expanded_maps.begin(),
        expanded_maps.end(),
        [](const vchar64::vice::MapDiscovery& lhs, const vchar64::vice::MapDiscovery& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            if (lhs.screenMatchRatio != rhs.screenMatchRatio) {
                return lhs.screenMatchRatio > rhs.screenMatchRatio;
            }
            return lhs.address < rhs.address;
        });

    if (static_cast<int>(expanded_maps.size()) > max_candidates) {
        expanded_maps.resize(static_cast<size_t>(max_candidates));
    }
    return expanded_maps;
}

// Executes Stages 1-5 of Screen-Anchored Map Discovery for one ECM masking
// configuration (`force_mask_screen_ecm` and `standard_1x1_tile_count`).
// Returns up to `max_candidates` ranked discoveries, or empty on cancellation.
[[nodiscard]] std::vector<vchar64::vice::MapDiscovery> RunScreenAnchoredSearchPass(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& active_config,
    const std::vector<uint8_t>& excluded,
    const std::atomic<bool>* cancel_flag,
    int max_candidates,
    bool force_mask_screen_ecm,
    int standard_1x1_tile_count)
{
    const std::optional<ScreenAnchoredTileCatalog> catalog_result = BuildScreenAnchoredTileCatalog(
        ram_64k,
        active_config,
        force_mask_screen_ecm,
        standard_1x1_tile_count);
    if (!catalog_result.has_value() || IsCanceled(cancel_flag)) {
        return { };
    }
    const ScreenAnchoredTileCatalog& catalog = *catalog_result;

    std::array<uint8_t, kScreenBytes> screen_chars { };
    const int screen_base = static_cast<int>(active_config.screenRamAddress);
    for (int screen_index = 0; screen_index < kScreenBytes; ++screen_index) {
        const uint8_t raw_char = ReadRam(ram_64k, screen_base + screen_index);
        screen_chars[static_cast<size_t>(screen_index)] = catalog.mask_screen_ecm
            ? static_cast<uint8_t>(raw_char & 0x3FU)
            : raw_char;
    }

    const std::vector<ConstraintGrid> grids = DecodeScreenConstraintGrids(
        ram_64k,
        color_ram_1024,
        active_config,
        catalog,
        screen_chars,
        cancel_flag);
    if (grids.empty() || IsCanceled(cancel_flag)) {
        return { };
    }

    std::array<int, 2> cell_width_order { 1, 2 };
    int cell_width_passes = 2;
    if (catalog.tile_count > 256) {
        cell_width_order[0] = 2;
        cell_width_passes = 1;
    } else if (active_config.map16BitLE) {
        cell_width_order[0] = 2;
        cell_width_order[1] = 1;
        cell_width_passes = 2;
    }

    std::vector<VerifiedViewportHit> verified_hits;
    for (int pass = 0; pass < cell_width_passes; ++pass) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        const int cell_bytes = cell_width_order[static_cast<size_t>(pass)];
        // Pass 3A (Contiguous 3..6-cell anchors) followed by Pass 3B
        // (Gapped-anchor fallback only when Pass 3A yields zero hits across all
        // phases and axes).
        for (const AnchorSearchMode mode : { AnchorSearchMode::kContiguous, AnchorSearchMode::kGapped }) {
            if (mode == AnchorSearchMode::kGapped && !verified_hits.empty()) {
                break;
            }
            for (const ConstraintGrid& grid : grids) {
                for (const bool is_col_major : { false, true }) {
                    SearchAxisForViewportHits(
                        ram_64k,
                        excluded,
                        catalog,
                        grid,
                        is_col_major,
                        cell_bytes,
                        mode,
                        cancel_flag,
                        verified_hits);
                    if (IsCanceled(cancel_flag)) {
                        return { };
                    }
                }
            }
        }
        if (!verified_hits.empty()) {
            break;
        }
    }

    if (verified_hits.empty() || IsCanceled(cancel_flag)) {
        return { };
    }

    return ExpandAndScoreViewportHits(
        ram_64k,
        active_config,
        catalog,
        screen_chars,
        excluded,
        verified_hits,
        cancel_flag,
        max_candidates);
}

// Block frequency entry ranked to pick the top non-constant live-screen tiles.
struct RankedBlock {
    int count = 0;
    std::vector<uint8_t> block;
};

// Winning live-screen block decomposition across candidate tile dimensions and
// HUD vertical offsets.
struct BestScreenDecomposition {
    bool valid = false;
    int tile_width = 2;
    int tile_height = 2;
    int offset_y = 0;
    double score = 0.0;
    double reuse_ratio = 0.0;
    bool is_native_formulaic = false;
    State::TileLayoutMode formulaic_layout = State::TILE_LAYOUT_FORMULA;
    int formulaic_interleaved = 1;
    std::vector<std::vector<uint8_t>> unique_blocks;
    std::vector<std::vector<uint8_t>> top_non_constant_blocks;
    std::vector<uint16_t> map_cells;
    std::vector<uint8_t> map_colors;
    QSize map_size;
};

// Sampled live-screen block decomposition for one `(tile_size, offset_y)`.
struct ScreenBlockGridSample {
    int non_constant_instances = 0;
    std::map<std::vector<uint8_t>, int> block_counts;
    std::vector<std::vector<uint8_t>> ordered_unique;
    std::vector<uint16_t> map_cells;
    std::vector<uint8_t> map_colors;
    std::vector<uint8_t> top_left_chars;
};

// Best native VChar64 Formulaic layout fit observed on sampled live-screen blocks.
struct NativeFormulaicMatch {
    bool is_native = false;
    State::TileLayoutMode layout = State::TILE_LAYOUT_FORMULA;
    int stride = 1;
};

// Returns true when `block` matches a 2D Charset Sheet tile of size
// `tile_width x tile_height` with row stride `row_stride` within `char_budget`.
[[nodiscard]] bool MatchesFormulaicSheet(
    const std::vector<uint8_t>& block,
    int tile_width,
    int tile_height,
    int row_stride,
    int char_budget) noexcept
{
    if (row_stride < tile_width) {
        return false;
    }
    const int base_char = static_cast<int>(block[0]);
    const int col_in_sheet = base_char % row_stride;
    const int row_in_sheet = base_char / row_stride;
    if ((col_in_sheet % tile_width) != 0 || (row_in_sheet % tile_height) != 0) {
        return false;
    }
    if (col_in_sheet + tile_width > row_stride
        || row_in_sheet + tile_height > (char_budget / row_stride)) {
        return false;
    }
    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const int expected = base_char + sub_y * row_stride + sub_x;
            if (expected >= char_budget
                || static_cast<int>(block[static_cast<size_t>(sub_y * tile_width + sub_x)]) != expected) {
                return false;
            }
        }
    }
    return true;
}

// Samples live 40x25 Screen RAM into a `cols x rows` grid of
// `tile_width x tile_height` character blocks starting at row `offset_y`.
[[nodiscard]] ScreenBlockGridSample SampleScreenBlockGrid(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    uint16_t screen_ram_address,
    bool is_ecm,
    int tile_width,
    int tile_height,
    int offset_y,
    int cols,
    int rows)
{
    ScreenBlockGridSample sample;
    const int tile_area = tile_width * tile_height;
    const int total_cells = cols * rows;
    std::map<std::vector<uint8_t>, uint16_t> block_to_id;
    sample.map_cells.assign(static_cast<size_t>(total_cells), 0U);
    sample.map_colors.assign(static_cast<size_t>(total_cells), State::TILE_COLORS_DEFAULT);
    sample.top_left_chars.assign(static_cast<size_t>(total_cells), 0U);

    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            std::vector<uint8_t> block(static_cast<size_t>(tile_area), 0U);
            bool all_same = true;
            uint8_t first_char = 0U;
            uint8_t cell_color = State::TILE_COLORS_DEFAULT;
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int screen_index = (offset_y + row * tile_height + sub_y) * kScreenWidth
                        + (col * tile_width + sub_x);
                    const uint8_t raw_char = ReadRam(ram_64k, static_cast<int>(screen_ram_address) + screen_index);
                    const uint8_t screen_char = is_ecm ? static_cast<uint8_t>(raw_char & 0x3FU) : raw_char;
                    if (sub_y == 0 && sub_x == 0) {
                        first_char = screen_char;
                        if (color_ram_1024 != nullptr && screen_index < kScreenBytes) {
                            cell_color = static_cast<uint8_t>(color_ram_1024[screen_index] & 0x0FU);
                        }
                    } else if (screen_char != first_char) {
                        all_same = false;
                    }
                    block[static_cast<size_t>(sub_y * tile_width + sub_x)] = screen_char;
                }
            }

            if (!all_same) {
                ++sample.non_constant_instances;
                ++sample.block_counts[block];
            }
            auto [it, inserted] = block_to_id.try_emplace(block, static_cast<uint16_t>(sample.ordered_unique.size()));
            if (inserted) {
                sample.ordered_unique.push_back(block);
            }
            const size_t cell_index = static_cast<size_t>(row * cols + col);
            sample.map_cells[cell_index] = it->second;
            sample.map_colors[cell_index] = cell_color;
            sample.top_left_chars[cell_index] = first_char;
        }
    }
    return sample;
}

// Evaluates sampled non-constant live-screen blocks against native VChar64
// Formulaic layouts (Linear, 2D Charset Sheet with stride 16/32, and
// Interleaved strides `2..max_interleaved`) and returns the best match.
[[nodiscard]] NativeFormulaicMatch EvaluateNativeFormulaicLayout(
    const std::map<std::vector<uint8_t>, int>& block_counts,
    int tile_width,
    int tile_height,
    int char_budget,
    int max_interleaved,
    double reuse_ratio) noexcept
{
    const int tile_area = tile_width * tile_height;
    const int unique_non_constant = static_cast<int>(block_counts.size());

    int linear_matches = 0;
    int sheet16_matches = 0;
    int sheet32_matches = 0;
    std::array<int, 256> interleaved_votes { };

    for (const std::pair<const std::vector<uint8_t>, int>& entry : block_counts) {
        const std::vector<uint8_t>& block = entry.first;
        const int base_char = static_cast<int>(block[0]);

        // Linear check (interleaved = 1, base aligned to tile_area).
        if ((base_char % tile_area) == 0 && (base_char + tile_area) <= char_budget) {
            bool matched = true;
            for (int sub_y = 0; sub_y < tile_height && matched; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    if (static_cast<int>(block[static_cast<size_t>(sub_y * tile_width + sub_x)])
                        != (base_char + sub_y * tile_width + sub_x)) {
                        matched = false;
                        break;
                    }
                }
            }
            if (matched) {
                ++linear_matches;
            }
        }

        // 2D Charset Sheet (row stride 16 and 32) checks.
        if (MatchesFormulaicSheet(block, tile_width, tile_height, 16, char_budget)) {
            ++sheet16_matches;
        }
        if (MatchesFormulaicSheet(block, tile_width, tile_height, 32, char_budget)) {
            ++sheet32_matches;
        }

        // Interleaved check (vote on step = block[1] - block[0] in [2..max_interleaved]).
        // Require `base_char < step` to match `State::formulaTileFromCharIndex()`'s
        // `% step` decoding so modulo-aliased blocks cannot vote for a false stride.
        if (tile_area >= 2) {
            const int step = static_cast<int>(block[1]) - base_char;
            if (step >= 2 && step <= max_interleaved
                && base_char < step
                && (base_char + (tile_area - 1) * step) < char_budget) {
                bool matched = true;
                for (int sub_y = 0; sub_y < tile_height && matched; ++sub_y) {
                    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                        const int expected = base_char + (sub_y * tile_width + sub_x) * step;
                        if (static_cast<int>(block[static_cast<size_t>(sub_y * tile_width + sub_x)]) != expected) {
                            matched = false;
                            break;
                        }
                    }
                }
                if (matched) {
                    ++interleaved_votes[static_cast<size_t>(step)];
                }
            }
        }
    }

    int best_interleaved_stride = 0;
    int best_interleaved_matches = 0;
    for (int step = 2; step <= max_interleaved; ++step) {
        if (interleaved_votes[static_cast<size_t>(step)] > best_interleaved_matches) {
            best_interleaved_matches = interleaved_votes[static_cast<size_t>(step)];
            best_interleaved_stride = step;
        }
    }

    // Pick best native formulaic candidate (tie-break: Linear > Sheet-16 > Interleaved > Sheet-32).
    int best_native_matches = linear_matches;
    State::TileLayoutMode best_native_layout = State::TILE_LAYOUT_FORMULA;
    int best_native_stride = 1;
    if (sheet16_matches > best_native_matches) {
        best_native_matches = sheet16_matches;
        best_native_layout = State::TILE_LAYOUT_FORMULA_SHEET;
        best_native_stride = 16;
    }
    if (best_interleaved_matches > best_native_matches) {
        best_native_matches = best_interleaved_matches;
        best_native_layout = State::TILE_LAYOUT_FORMULA;
        best_native_stride = best_interleaved_stride;
    }
    if (sheet32_matches > best_native_matches) {
        best_native_matches = sheet32_matches;
        best_native_layout = State::TILE_LAYOUT_FORMULA_SHEET;
        best_native_stride = 32;
    }

    const double native_ratio = static_cast<double>(best_native_matches)
        / static_cast<double>(unique_non_constant);
    const bool is_native = (native_ratio >= 0.75)
        && (best_native_matches >= 3)
        && (reuse_ratio >= 1.5 || best_native_matches >= 6);
    return NativeFormulaicMatch {
        .is_native = is_native,
        .layout = best_native_layout,
        .stride = best_native_stride,
    };
}

// Searches RAM for uncompressed world maps matching `tileset` on the live
// screen and appends up to `kMaxReverseLookupMaps` discoveries to
// `reverse_lookup_maps`. Returns false if canceled.
[[nodiscard]] bool AppendReverseLookupMaps(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::TilesetDiscovery& tileset,
    uint16_t screen_ram_address,
    uint8_t character_mode,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag,
    std::vector<vchar64::vice::MapDiscovery>& reverse_lookup_maps)
{
    const vchar64::vice::ViceRipConfig rip_config = BuildRipConfigFromTilesetDiscovery(
        tileset,
        screen_ram_address,
        character_mode);
    std::vector<vchar64::vice::MapDiscovery> reverse_maps = vchar64::vice::FindMapsMatchingLiveScreen(
        ram_64k,
        color_ram_1024,
        rip_config,
        exclude_ranges,
        cancel_flag,
        kMaxReverseLookupMaps);
    if (IsCanceled(cancel_flag)) {
        return false;
    }
    for (vchar64::vice::MapDiscovery& reverse_map : reverse_maps) {
        reverse_lookup_maps.push_back(std::move(reverse_map));
    }
    return true;
}

} // namespace

namespace vchar64::vice {

std::unique_ptr<CharsetSeamLuts> BuildCharsetSeamLuts(
    const uint8_t* charset_2048,
    bool is_multicolor)
{
    auto luts = std::make_unique<CharsetSeamLuts>();
    luts->isMulticolor = is_multicolor;
    luts->vSeam.fill(-1);
    luts->hSeam.fill(-1);
    if (charset_2048 == nullptr) {
        return luts;
    }

    // Precompute vertical top/bottom rows and compact horizontal left/right
    // edge columns for all 256 glyphs.
    std::array<uint8_t, 256> top_row { };
    std::array<uint8_t, 256> bottom_row { };
    std::array<uint16_t, 256> left_edge { };
    std::array<uint16_t, 256> right_edge { };

    for (size_t glyph = 0U; glyph < 256U; ++glyph) {
        const uint8_t* const glyph_bytes = charset_2048 + glyph * 8U;
        bool any_non_zero = false;
        uint16_t left_packed = 0U;
        uint16_t right_packed = 0U;
        for (unsigned int row = 0U; row < 8U; ++row) {
            const uint8_t row_byte = glyph_bytes[row];
            if (row_byte != 0U) {
                any_non_zero = true;
            }
            if (is_multicolor) {
                const uint16_t left_pixel = static_cast<uint16_t>((row_byte >> 6U) & 0x03U);
                const uint16_t right_pixel = static_cast<uint16_t>(row_byte & 0x03U);
                left_packed = static_cast<uint16_t>(left_packed | (left_pixel << (row * 2U)));
                right_packed = static_cast<uint16_t>(right_packed | (right_pixel << (row * 2U)));
            } else {
                const uint16_t left_bit = static_cast<uint16_t>((row_byte >> 7U) & 0x01U);
                const uint16_t right_bit = static_cast<uint16_t>(row_byte & 0x01U);
                left_packed = static_cast<uint16_t>(left_packed | (left_bit << row));
                right_packed = static_cast<uint16_t>(right_packed | (right_bit << row));
            }
        }
        luts->nonEmptyGlyph[glyph] = any_non_zero;
        top_row[glyph] = glyph_bytes[0];
        bottom_row[glyph] = glyph_bytes[7];
        left_edge[glyph] = left_packed;
        right_edge[glyph] = right_packed;
    }

    for (size_t first_glyph = 0U; first_glyph < 256U; ++first_glyph) {
        const uint8_t bottom_row_byte = bottom_row[first_glyph];
        const uint16_t right_edge_bits = right_edge[first_glyph];
        const size_t row_offset = first_glyph * 256U;
        for (size_t second_glyph = 0U; second_glyph < 256U; ++second_glyph) {
            const uint8_t top_row_byte = top_row[second_glyph];
            if (bottom_row_byte != 0U || top_row_byte != 0U) {
                const uint8_t diff = static_cast<uint8_t>(bottom_row_byte ^ top_row_byte);
                if (is_multicolor) {
                    const uint8_t pair_diff = static_cast<uint8_t>((diff | (diff >> 1U)) & 0x55U);
                    const int matches = 4 - std::popcount(pair_diff);
                    luts->vSeam[row_offset + second_glyph] = static_cast<int8_t>(matches * 25);
                } else {
                    const int matches = 8 - std::popcount(diff);
                    luts->vSeam[row_offset + second_glyph] = static_cast<int8_t>((matches * 100) / 8);
                }
            }

            const uint16_t left_edge_bits = left_edge[second_glyph];
            if (right_edge_bits != 0U || left_edge_bits != 0U) {
                const uint16_t diff = static_cast<uint16_t>(right_edge_bits ^ left_edge_bits);
                if (is_multicolor) {
                    const uint16_t pair_diff = static_cast<uint16_t>((diff | (diff >> 1U)) & 0x5555U);
                    const int matches = 8 - std::popcount(pair_diff);
                    luts->hSeam[row_offset + second_glyph] = static_cast<int8_t>((matches * 100) / 8);
                } else {
                    const int matches = 8 - std::popcount(diff);
                    luts->hSeam[row_offset + second_glyph] = static_cast<int8_t>((matches * 100) / 8);
                }
            }
        }
    }

    return luts;
}

std::vector<std::pair<int, int>> CollectBaselineCodeRanges(const uint8_t* ram_64k)
{
    std::vector<std::pair<int, int>> code_ranges;
    if (ram_64k == nullptr) {
        return code_ranges;
    }
    constexpr int kPageCount = 256;
    constexpr int kPageSizeBytes = 256;
    for (int page = 0; page < kPageCount; ++page) {
        const uint8_t* const page_data = ram_64k + static_cast<size_t>(page) * static_cast<size_t>(kPageSizeBytes);
        int code_patterns = 0;
        int high_bit_bytes = 0;
        for (int offset = 0; offset < kPageSizeBytes; ++offset) {
            const uint8_t byte_value = page_data[offset];
            if (byte_value >= 0x80U) {
                ++high_bit_bytes;
            }
            if (offset > kPageSizeBytes - 3) {
                continue;
            }
            // Match 6502 immediate-load + store pairs:
            // LDA/LDX/LDY #imm (0xA9/0xA2/0xA0) followed by STA/STX/STY abs
            // (0x8D/0x8E/0x8C) or STA/STX/STY zp (0x85/0x86/0x84).
            const uint8_t next_opcode = page_data[offset + 2];
            if ((byte_value == 0xA9U || byte_value == 0xA2U || byte_value == 0xA0U)
                && (next_opcode == 0x8DU || next_opcode == 0x8EU || next_opcode == 0x8CU
                    || next_opcode == 0x85U || next_opcode == 0x86U || next_opcode == 0x84U)) {
                ++code_patterns;
            } else if (byte_value == 0x20U || byte_value == 0x4CU) {
                // Match 6502 JSR abs (0x20) or JMP abs (0x4C) targeting valid
                // non-zero-page code space ($0800..$F8FF), rejecting repeated fills.
                const uint8_t high_byte = page_data[offset + 2];
                if (high_byte >= 0x08U
                    && high_byte <= 0xF8U
                    && !(page_data[offset + 1] == byte_value && high_byte == byte_value)) {
                    ++code_patterns;
                }
            }
        }
        // Genuine 6502 code always contains load/store/branch opcodes >= 0x80;
        // requiring >= 16 high-bit bytes prevents 0x20 space or low-ID map pages
        // from being misclassified as executable code.
        if (code_patterns >= 6 && high_bit_bytes >= 16) {
            code_ranges.emplace_back(page * kPageSizeBytes, kPageSizeBytes);
        }
    }
    return code_ranges;
}

std::vector<MapDiscovery> FindMapsMatchingLiveScreen(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const ViceRipConfig& active_config,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag,
    int max_candidates)
{
    if (ram_64k == nullptr || max_candidates <= 0 || active_config.pictureRipMode || IsCanceled(cancel_flag)) {
        return { };
    }

    // Auto-exclude active Screen RAM, Charset, and RAM Tile Table so direct
    // callers with empty `exclude_ranges` never self-match Screen RAM or expand
    // into the active Tile Table.
    std::vector<std::pair<int, int>> all_excludes = exclude_ranges;
    all_excludes.emplace_back(static_cast<int>(active_config.screenRamAddress), kScreenBytes);
    all_excludes.emplace_back(static_cast<int>(active_config.charsetOrBitmapAddress), State::CHAR_BUFFER_SIZE);
    if (active_config.tilesetMode == ViceTilesetMode::kTileTable
        && active_config.customTileTableOverride.empty()) {
        const int tile_width = active_config.tileSize.width();
        const int tile_height = active_config.tileSize.height();
        if (tile_width >= 1 && tile_width <= State::MAX_TILE_WIDTH && tile_height >= 1 && tile_height <= State::MAX_TILE_HEIGHT) {
            const int tile_count = std::clamp(active_config.tileCount, 1, State::kMaxArbitraryTiles);
            all_excludes.emplace_back(static_cast<int>(active_config.tileTableAddress), tile_count * tile_width * tile_height);
        }
    }
    const std::vector<uint8_t> excluded = BuildExclusionMask(all_excludes);

    const bool is_ecm = (active_config.characterMode
        == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
    if (active_config.tilesetMode == ViceTilesetMode::kStandard1x1 && is_ecm) {
        // Two-pass ECM 1x1 search: check raw 8-bit bytes first (for maps that
        // store ECM BG bits 6..7 directly), then fall back to 6-bit masked chars.
        std::vector<MapDiscovery> raw_results = RunScreenAnchoredSearchPass(
            ram_64k,
            color_ram_1024,
            active_config,
            excluded,
            cancel_flag,
            max_candidates,
            /*force_mask_screen_ecm=*/false,
            /*standard_1x1_tile_count=*/256);
        if (!raw_results.empty() || IsCanceled(cancel_flag)) {
            return raw_results;
        }
        return RunScreenAnchoredSearchPass(
            ram_64k,
            color_ram_1024,
            active_config,
            excluded,
            cancel_flag,
            max_candidates,
            /*force_mask_screen_ecm=*/true,
            /*standard_1x1_tile_count=*/State::ECM_CHAR_COUNT);
    }

    return RunScreenAnchoredSearchPass(
        ram_64k,
        color_ram_1024,
        active_config,
        excluded,
        cancel_flag,
        max_candidates,
        /*force_mask_screen_ecm=*/false,
        /*standard_1x1_tile_count=*/256);
}

LiveScreenTilesetOutput DetectLiveScreenTilesets(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    uint16_t screen_ram_address,
    uint16_t charset_address,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag,
    uint8_t character_mode,
    ReverseMapSearch reverse_map_search)
{
    LiveScreenTilesetOutput output;
    if (ram_64k == nullptr) {
        return output;
    }

    // ECM limits addressable glyphs to 64 (bits 0..5) and stores background
    // color selectors in bits 6..7 of each Screen RAM byte.
    const bool is_ecm = (character_mode
        == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
    const int char_budget = FormulaicCharBudget(character_mode);

    std::vector<std::pair<int, int>> all_excludes = exclude_ranges;
    all_excludes.emplace_back(static_cast<int>(screen_ram_address), kScreenSlotBytes);
    const std::vector<uint8_t> excluded = BuildExclusionMask(all_excludes);

    BestScreenDecomposition best_screen;

    for (const TileDimensions& tile_dimensions : kLiveScreenTileSizes) {
        if (IsCanceled(cancel_flag)) {
            output.canceled = true;
            return output;
        }
        const int tile_width = tile_dimensions.width;
        const int tile_height = tile_dimensions.height;
        const int cols = kScreenWidth / tile_width;
        const int tile_area = tile_width * tile_height;
        const int max_linear_tiles = std::max(1, char_budget / tile_area);
        const int max_interleaved = std::clamp(max_linear_tiles, 1, State::kMaxInterleaved);

        for (int offset_y = 0; offset_y <= std::min(4, tile_height); ++offset_y) {
            const int rows = (kScreenHeight - offset_y) / tile_height;
            if (cols < 4 || rows < 4) {
                continue;
            }
            const int total_cells = cols * rows;
            ScreenBlockGridSample sample = SampleScreenBlockGrid(
                ram_64k,
                color_ram_1024,
                screen_ram_address,
                is_ecm,
                tile_width,
                tile_height,
                offset_y,
                cols,
                rows);

            const int unique_non_constant = static_cast<int>(sample.block_counts.size());
            const int unique_total = static_cast<int>(sample.ordered_unique.size());
            if (unique_non_constant < 3 || unique_total > 128 || sample.non_constant_instances < total_cells / 4) {
                continue;
            }

            const double reuse_ratio = static_cast<double>(sample.non_constant_instances)
                / static_cast<double>(unique_non_constant);

            const NativeFormulaicMatch formulaic_match = EvaluateNativeFormulaicLayout(
                sample.block_counts,
                tile_width,
                tile_height,
                char_budget,
                max_interleaved,
                reuse_ratio);

            if (!formulaic_match.is_native && reuse_ratio < 2.2) {
                continue;
            }

            // Rank by compression / reuse ratio, rewarding native formulaic layouts
            // and penalizing large offsets unless they dramatically improve fit.
            const double score = std::log2(std::max(1.1, reuse_ratio))
                + (formulaic_match.is_native ? 0.95 : 0.0)
                - 0.05 * static_cast<double>(offset_y);

            if (!best_screen.valid || score > best_screen.score) {
                std::vector<RankedBlock> ranked_blocks;
                ranked_blocks.reserve(sample.block_counts.size());
                for (const std::pair<const std::vector<uint8_t>, int>& entry : sample.block_counts) {
                    ranked_blocks.push_back(RankedBlock { entry.second, entry.first });
                }
                std::sort(
                    ranked_blocks.begin(),
                    ranked_blocks.end(),
                    [](const RankedBlock& lhs, const RankedBlock& rhs) {
                        return lhs.count > rhs.count;
                    });
                std::vector<std::vector<uint8_t>> top_blocks;
                const size_t keep = std::min<size_t>(ranked_blocks.size(), 8U);
                top_blocks.reserve(keep);
                for (size_t index = 0U; index < keep; ++index) {
                    top_blocks.push_back(std::move(ranked_blocks[index].block));
                }

                std::vector<uint16_t> resolved_map_cells = std::move(sample.map_cells);
                if (formulaic_match.is_native) {
                    const State::TileProperties formula_properties {
                        .size = QSize(tile_width, tile_height),
                        .interleaved = formulaic_match.stride,
                        .layoutMode = formulaic_match.layout,
                        .tileCount = 0,
                    };
                    for (size_t cell_index = 0U; cell_index < resolved_map_cells.size(); ++cell_index) {
                        resolved_map_cells[cell_index] = static_cast<uint16_t>(
                            State::formulaTileFromCharIndex(
                                formula_properties,
                                static_cast<int>(sample.top_left_chars[cell_index]),
                                char_budget));
                    }
                }

                best_screen.valid = true;
                best_screen.tile_width = tile_width;
                best_screen.tile_height = tile_height;
                best_screen.offset_y = offset_y;
                best_screen.score = score;
                best_screen.reuse_ratio = reuse_ratio;
                best_screen.is_native_formulaic = formulaic_match.is_native;
                best_screen.formulaic_layout = formulaic_match.layout;
                best_screen.formulaic_interleaved = formulaic_match.stride;
                best_screen.unique_blocks = std::move(sample.ordered_unique);
                best_screen.top_non_constant_blocks = std::move(top_blocks);
                best_screen.map_cells = std::move(resolved_map_cells);
                best_screen.map_colors = std::move(sample.map_colors);
                best_screen.map_size = QSize(cols, rows);
            }
        }
    }

    if (!best_screen.valid) {
        return output;
    }

    // 1. If the live screen obeys a native VChar64 Formulaic layout (Linear,
    //    Interleaved, or 2D Charset Sheet such as Boulder Dash's 16-col grid),
    //    emit a native kFormulaicCharset discovery and search RAM for any
    //    off-screen world map using those formulaic tile indices.
    if (best_screen.is_native_formulaic) {
        const State::TileProperties formula_properties {
            .size = QSize(best_screen.tile_width, best_screen.tile_height),
            .interleaved = best_screen.formulaic_interleaved,
            .layoutMode = best_screen.formulaic_layout,
            .tileCount = 0,
        };
        TilesetDiscovery formula_tileset;
        formula_tileset.sourceKind = TilesetSourceKind::kFormulaicCharset;
        formula_tileset.address = charset_address;
        formula_tileset.charsetAddress = charset_address;
        formula_tileset.tileSize = QSize(best_screen.tile_width, best_screen.tile_height);
        formula_tileset.tileCount = State::formulaMaxTiles(formula_properties, char_budget);
        formula_tileset.layout = ViceTileLayout::kInterleavedRowMajor;
        formula_tileset.formulaicLayoutMode = best_screen.formulaic_layout;
        formula_tileset.tileInterleaved = best_screen.formulaic_interleaved;
        formula_tileset.score = 0.72 + std::min(0.26, 0.08 * best_screen.score);
        formula_tileset.screenOffsetY = best_screen.offset_y;
        formula_tileset.isFormulaic = true;
        formula_tileset.extractedMapSize = best_screen.map_size;
        formula_tileset.extractedMapCells = std::move(best_screen.map_cells);
        formula_tileset.extractedMapColors = std::move(best_screen.map_colors);

        if (reverse_map_search == ReverseMapSearch::kEnabled) {
            if (!AppendReverseLookupMaps(
                    ram_64k,
                    color_ram_1024,
                    formula_tileset,
                    screen_ram_address,
                    character_mode,
                    exclude_ranges,
                    cancel_flag,
                    output.reverseLookupMaps)) {
                output.canceled = true;
                return output;
            }
        }
        output.tilesets.push_back(std::move(formula_tileset));
        return output;
    }

    // 2. Otherwise try to locate a RAM-backed tile table containing these exact
    //    screen blocks.
    const std::optional<TilesetDiscovery> ram_match = SearchRamForLiveScreenBlocks(
        ram_64k,
        excluded,
        charset_address,
        best_screen.tile_width,
        best_screen.tile_height,
        best_screen.top_non_constant_blocks,
        cancel_flag);
    if (IsCanceled(cancel_flag)) {
        output.canceled = true;
        return output;
    }
    if (ram_match.has_value()) {
        output.tilesets.push_back(*ram_match);
        if (reverse_map_search == ReverseMapSearch::kEnabled) {
            if (!AppendReverseLookupMaps(
                    ram_64k,
                    color_ram_1024,
                    *ram_match,
                    screen_ram_address,
                    character_mode,
                    exclude_ranges,
                    cancel_flag,
                    output.reverseLookupMaps)) {
                output.canceled = true;
                return output;
            }
        }
    }

    // 3. Emit a screen-extracted arbitrary tileset when reuse is strong.
    if (best_screen.reuse_ratio >= 3.2) {
        TilesetDiscovery screen_tileset;
        screen_tileset.sourceKind = TilesetSourceKind::kLiveScreenBlocks;
        screen_tileset.address = screen_ram_address;
        screen_tileset.charsetAddress = charset_address;
        screen_tileset.tileSize = QSize(best_screen.tile_width, best_screen.tile_height);
        screen_tileset.tileCount = static_cast<int>(best_screen.unique_blocks.size());
        screen_tileset.layout = ViceTileLayout::kInterleavedRowMajor;
        screen_tileset.score = 0.55 + std::min(0.45, 0.12 * best_screen.score);
        screen_tileset.screenOffsetY = best_screen.offset_y;
        screen_tileset.isFormulaic = false;
        screen_tileset.extractedMapSize = best_screen.map_size;
        screen_tileset.extractedTileTable.reserve(
            best_screen.unique_blocks.size()
            * static_cast<size_t>(best_screen.tile_width * best_screen.tile_height));
        for (const std::vector<uint8_t>& block : best_screen.unique_blocks) {
            for (const uint8_t char_byte : block) {
                screen_tileset.extractedTileTable.push_back(static_cast<uint16_t>(char_byte));
            }
        }
        screen_tileset.extractedMapCells = std::move(best_screen.map_cells);
        screen_tileset.extractedMapColors = std::move(best_screen.map_colors);
        output.tilesets.push_back(std::move(screen_tileset));
    }

    return output;
}

} // namespace vchar64::vice
