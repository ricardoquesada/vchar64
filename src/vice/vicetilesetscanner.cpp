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
#include <map>
#include <memory>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QRect>
#include <QSize>

#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"

namespace {

constexpr int kRamSizeBytes = 65536;
constexpr int kScreenWidth = 40;
constexpr int kScreenHeight = 25;
constexpr int kScreenBytes = 1000;

constexpr std::array<std::pair<int, int>, 5> kLiveScreenTileSizes { {
    { 2, 2 },
    { 2, 3 },
    { 3, 3 },
    { 4, 2 },
    { 4, 4 },
} };

constexpr std::array<std::pair<int, int>, 6> kDormantTileSizes { {
    { 2, 2 },
    { 3, 3 },
    { 4, 4 },
    { 4, 2 },
    { 2, 4 },
    { 8, 8 },
} };

// Returns true when cooperative cancellation has been requested by the caller.
[[nodiscard]] inline bool IsCanceled(const std::atomic<bool>* cancel_flag) noexcept
{
    return cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed);
}

// Reads one byte from a 64 KiB RAM buffer with 16-bit wraparound.
[[nodiscard]] inline uint8_t ReadRam(const uint8_t* ram_64k, int address) noexcept
{
    return ram_64k[static_cast<size_t>(address & 0xFFFF)];
}

// Marks all bytes covered by `exclude_ranges` into a 64 KiB exclusion mask.
[[nodiscard]] std::vector<uint8_t> BuildExclusionMask(
    const std::vector<std::pair<int, int>>& exclude_ranges)
{
    std::vector<uint8_t> excluded(static_cast<size_t>(kRamSizeBytes), 0U);
    for (const std::pair<int, int>& range : exclude_ranges) {
        if (range.second <= 0) {
            continue;
        }
        const int clamped_start = std::clamp(range.first, 0, kRamSizeBytes - 1);
        const int clamped_end = std::clamp(range.first + range.second, clamped_start, kRamSizeBytes);
        for (int addr = clamped_start; addr < clamped_end; ++addr) {
            excluded[static_cast<size_t>(addr)] = 1U;
        }
    }
    return excluded;
}

// Returns true when any byte in `[start, start + length)` is marked excluded.
[[nodiscard]] bool OverlapsExcluded(
    const std::vector<uint8_t>& excluded,
    int start,
    int length) noexcept
{
    if (start < 0 || length <= 0 || (start + length) > kRamSizeBytes) {
        return true;
    }
    const int end = start + length;
    // Check coarse 16-byte steps first for fast rejection, then verify exact bytes.
    for (int addr = start; addr < end; addr += 16) {
        if (excluded[static_cast<size_t>(addr)] != 0U) {
            return true;
        }
    }
    for (int addr = start; addr < end; ++addr) {
        if (excluded[static_cast<size_t>(addr)] != 0U) {
            return true;
        }
    }
    return false;
}

// Computes the character index stored in a candidate RAM tile table for visual
// coordinates `(sub_x, sub_y)` inside tile `tile_index`.
[[nodiscard]] inline uint8_t ReadTileCharFromRam(
    const uint8_t* ram_64k,
    int table_address,
    int tile_index,
    int sub_x,
    int sub_y,
    int tile_width,
    int tile_height,
    int tile_count,
    vchar64::vice::ViceTileLayout layout) noexcept
{
    const int tile_area = tile_width * tile_height;
    int offset = 0;
    switch (layout) {
    case vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY:
        offset = tile_index * tile_area + (tile_height - 1 - sub_y) * tile_width + sub_x;
        break;
    case vchar64::vice::ViceTileLayout::kInterleavedColMajor:
        offset = tile_index * tile_area + sub_x * tile_height + sub_y;
        break;
    case vchar64::vice::ViceTileLayout::kPlanarRowMajor:
        offset = (sub_y * tile_width + sub_x) * tile_count + tile_index;
        break;
    case vchar64::vice::ViceTileLayout::kInterleavedRowMajor:
    default:
        offset = tile_index * tile_area + sub_y * tile_width + sub_x;
        break;
    }
    return ReadRam(ram_64k, table_address + offset);
}

// Computes the character index for visual coordinates `(sub_x, sub_y)` inside
// `tile_index` for either a RAM-backed tile table (`kRamTileTable` /
// `kSeuckBlocks`) or a native Formulaic tileset (`kFormulaicCharset`).
[[nodiscard]] inline uint8_t ReadTilesetChar(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    int tile_index,
    int sub_x,
    int sub_y,
    int char_budget = 256) noexcept
{
    if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
        const State::TileProperties props {
            tileset.tileSize,
            tileset.tileInterleaved,
            tileset.formulaicLayoutMode,
            0
        };
        const int ch = State::formulaTileCharIndex(props, tile_index, sub_x, sub_y, char_budget);
        return (ch >= 0) ? static_cast<uint8_t>(ch & 0xFF) : uint8_t { 0U };
    }
    return ReadTileCharFromRam(
        ram_64k,
        static_cast<int>(tileset.address),
        tile_index,
        sub_x,
        sub_y,
        tileset.tileSize.width(),
        tileset.tileSize.height(),
        tileset.tileCount,
        tileset.layout);
}

// Evaluates visual seam continuity between the outer edges of two tiles
// (`top_tile` visually above `bottom_tile`) using a TilesetDiscovery.
[[nodiscard]] std::pair<int, int> TilesetVerticalBorderMatch(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    int top_tile,
    int bottom_tile,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    int char_budget = 256) noexcept
{
    const int tile_width = tileset.tileSize.width();
    const int tile_height = tileset.tileSize.height();
    int sum = 0;
    int count = 0;
    for (int x = 0; x < tile_width; ++x) {
        const uint8_t top_char = ReadTilesetChar(ram_64k, tileset, top_tile, x, tile_height - 1, char_budget);
        const uint8_t bottom_char = ReadTilesetChar(ram_64k, tileset, bottom_tile, x, 0, char_budget);
        const int8_t similarity = seam_luts.vSeam[static_cast<size_t>(top_char) * 256U + bottom_char];
        if (similarity >= 0) {
            sum += static_cast<int>(similarity);
            ++count;
        }
    }
    return { sum, count };
}

// Evaluates visual seam continuity between the outer edges of two horizontally
// adjacent tiles (`left_tile` visually left of `right_tile`) using a TilesetDiscovery.
[[nodiscard]] std::pair<int, int> TilesetHorizontalBorderMatch(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    int left_tile,
    int right_tile,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    int char_budget = 256) noexcept
{
    const int tile_width = tileset.tileSize.width();
    const int tile_height = tileset.tileSize.height();
    int sum = 0;
    int count = 0;
    for (int y = 0; y < tile_height; ++y) {
        const uint8_t left_char = ReadTilesetChar(ram_64k, tileset, left_tile, tile_width - 1, y, char_budget);
        const uint8_t right_char = ReadTilesetChar(ram_64k, tileset, right_tile, 0, y, char_budget);
        const int8_t similarity = seam_luts.hSeam[static_cast<size_t>(left_char) * 256U + right_char];
        if (similarity >= 0) {
            sum += static_cast<int>(similarity);
            ++count;
        }
    }
    return { sum, count };
}

// Samples non-identical adjacent tile pairs on `map_discovery` to score how
// smoothly a Formulaic tileset joins across map boundaries. Returns [0.0, 1.0].
[[nodiscard]] double ScoreFormulaicMapCoherence(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    const vchar64::vice::MapDiscovery& map_discovery,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    int char_budget = 256) noexcept
{
    const int map_w = map_discovery.width;
    const int map_h = map_discovery.height;
    const int tile_count = tileset.tileCount;
    if (map_w < 2 || map_h < 2 || tile_count < 2) {
        return 0.0;
    }
    const int map_start = static_cast<int>(map_discovery.address);
    if (map_start + map_w * map_h > kRamSizeBytes) {
        return 0.0;
    }

    const int row_step = std::max(1, (map_h - 1) / 32);
    int rm_sum = 0;
    int rm_count = 0;
    int fy_sum = 0;
    int fy_count = 0;
    int h_sum = 0;
    int h_count = 0;

    for (int y = 0; y < map_h - 1; y += row_step) {
        for (int x = 0; x < map_w; ++x) {
            const int t0 = static_cast<int>(ram_64k[map_start + y * map_w + x]);
            const int t1 = static_cast<int>(ram_64k[map_start + (y + 1) * map_w + x]);
            if (t0 < tile_count && t1 < tile_count && t0 != t1) {
                const std::pair<int, int> rm = TilesetVerticalBorderMatch(ram_64k, tileset, t0, t1, seam_luts, char_budget);
                rm_sum += rm.first;
                rm_count += rm.second;
                const std::pair<int, int> fy = TilesetVerticalBorderMatch(ram_64k, tileset, t1, t0, seam_luts, char_budget);
                fy_sum += fy.first;
                fy_count += fy.second;
            }
            if (x + 1 < map_w) {
                const int tr = static_cast<int>(ram_64k[map_start + y * map_w + x + 1]);
                if (t0 < tile_count && tr < tile_count && t0 != tr) {
                    const std::pair<int, int> hm = TilesetHorizontalBorderMatch(ram_64k, tileset, t0, tr, seam_luts, char_budget);
                    h_sum += hm.first;
                    h_count += hm.second;
                }
            }
        }
    }

    if (rm_count < 8 && h_count < 8) {
        return 0.0;
    }
    const double v_rm = (rm_count >= 8) ? (static_cast<double>(rm_sum) / (100.0 * static_cast<double>(rm_count))) : 0.0;
    const double v_fy = (fy_count >= 8) ? (static_cast<double>(fy_sum) / (100.0 * static_cast<double>(fy_count))) : 0.0;
    const double h_avg = (h_count >= 8) ? (static_cast<double>(h_sum) / (100.0 * static_cast<double>(h_count))) : 0.0;
    const double best_v = std::max(v_rm, v_fy);
    return (h_count >= 8 && rm_count >= 8) ? (0.60 * best_v + 0.40 * h_avg) : std::max(best_v, h_avg);
}

// Returns the byte length occupied by a RAM tile table discovery.
[[nodiscard]] int TilesetByteLength(const vchar64::vice::TilesetDiscovery& discovery) noexcept
{
    return std::max(1, discovery.tileCount)
        * std::max(1, discovery.tileSize.width())
        * std::max(1, discovery.tileSize.height());
}

// Evaluates visual seam continuity between the outer edges of two tiles
// (`top_tile` visually above `bottom_tile`). Returns `{sum_similarity, count}`.
[[nodiscard]] std::pair<int, int> TileVerticalBorderMatch(
    const uint8_t* ram_64k,
    int table_address,
    int top_tile,
    int bottom_tile,
    int tile_width,
    int tile_height,
    int tile_count,
    vchar64::vice::ViceTileLayout tile_layout,
    const vchar64::vice::CharsetSeamLuts& seam_luts) noexcept
{
    int sum = 0;
    int count = 0;
    for (int x = 0; x < tile_width; ++x) {
        const uint8_t top_char = ReadTileCharFromRam(
            ram_64k,
            table_address,
            top_tile,
            x,
            tile_height - 1,
            tile_width,
            tile_height,
            tile_count,
            tile_layout);
        const uint8_t bottom_char = ReadTileCharFromRam(
            ram_64k,
            table_address,
            bottom_tile,
            x,
            0,
            tile_width,
            tile_height,
            tile_count,
            tile_layout);
        const int8_t similarity = seam_luts.vSeam[static_cast<size_t>(top_char) * 256U + bottom_char];
        if (similarity >= 0) {
            sum += static_cast<int>(similarity);
            ++count;
        }
    }
    return { sum, count };
}

// Evaluates visual seam continuity between the outer edges of two horizontally
// adjacent tiles (`left_tile` visually left of `right_tile`).
[[nodiscard]] std::pair<int, int> TileHorizontalBorderMatch(
    const uint8_t* ram_64k,
    int table_address,
    int left_tile,
    int right_tile,
    int tile_width,
    int tile_height,
    int tile_count,
    vchar64::vice::ViceTileLayout tile_layout,
    const vchar64::vice::CharsetSeamLuts& seam_luts) noexcept
{
    int sum = 0;
    int count = 0;
    for (int y = 0; y < tile_height; ++y) {
        const uint8_t left_char = ReadTileCharFromRam(
            ram_64k,
            table_address,
            left_tile,
            tile_width - 1,
            y,
            tile_width,
            tile_height,
            tile_count,
            tile_layout);
        const uint8_t right_char = ReadTileCharFromRam(
            ram_64k,
            table_address,
            right_tile,
            0,
            y,
            tile_width,
            tile_height,
            tile_count,
            tile_layout);
        const int8_t similarity = seam_luts.hSeam[static_cast<size_t>(left_char) * 256U + right_char];
        if (similarity >= 0) {
            sum += static_cast<int>(similarity);
            ++count;
        }
    }
    return { sum, count };
}

// Computes the exact maximum byte value observed inside an 8-bit map
// candidate's RAM footprint. Returns 0 for 16-bit LE maps.
[[nodiscard]] int ObservedMaxTileInMap(
    const uint8_t* ram_64k,
    const vchar64::vice::MapDiscovery& map_discovery) noexcept
{
    if (map_discovery.is16BitLE) {
        return 0;
    }
    const int cells = std::max(1, map_discovery.width) * std::max(1, map_discovery.height);
    const int start = static_cast<int>(map_discovery.address);
    const int end = std::min(kRamSizeBytes, start + cells);
    int max_tile = 0;
    for (int addr = start; addr < end; ++addr) {
        max_tile = std::max(max_tile, static_cast<int>(ram_64k[addr]));
    }
    return max_tile;
}

// Samples non-identical adjacent tile pairs on `map_discovery` to score how
// smoothly a candidate tile table joins across map boundaries. Returns a score
// in [0.0, 1.0].
[[nodiscard]] double ScoreTileTableMapCoherence(
    const uint8_t* ram_64k,
    int table_address,
    int tile_width,
    int tile_height,
    int tile_count,
    vchar64::vice::ViceTileLayout tile_layout,
    const vchar64::vice::MapDiscovery& map_discovery,
    const vchar64::vice::CharsetSeamLuts& seam_luts) noexcept
{
    const int map_w = map_discovery.width;
    const int map_h = map_discovery.height;
    if (map_w < 2 || map_h < 2) {
        return 0.0;
    }
    const int map_start = static_cast<int>(map_discovery.address);
    const int map_cells = map_w * map_h;
    if (map_start + map_cells > kRamSizeBytes) {
        return 0.0;
    }

    const int row_step = std::max(1, (map_h - 1) / 32);
    int rm_sum = 0;
    int rm_count = 0;
    int fy_sum = 0;
    int fy_count = 0;
    int h_sum = 0;
    int h_count = 0;

    for (int y = 0; y < map_h - 1; y += row_step) {
        for (int x = 0; x < map_w; ++x) {
            const int t0 = static_cast<int>(ram_64k[map_start + y * map_w + x]);
            const int t1 = static_cast<int>(ram_64k[map_start + (y + 1) * map_w + x]);
            if (t0 < tile_count && t1 < tile_count && t0 != t1) {
                const std::pair<int, int> rm = TileVerticalBorderMatch(
                    ram_64k,
                    table_address,
                    t0,
                    t1,
                    tile_width,
                    tile_height,
                    tile_count,
                    tile_layout,
                    seam_luts);
                rm_sum += rm.first;
                rm_count += rm.second;

                const std::pair<int, int> fy = TileVerticalBorderMatch(
                    ram_64k,
                    table_address,
                    t1,
                    t0,
                    tile_width,
                    tile_height,
                    tile_count,
                    tile_layout,
                    seam_luts);
                fy_sum += fy.first;
                fy_count += fy.second;
            }
            if (x + 1 < map_w) {
                const int tr = static_cast<int>(ram_64k[map_start + y * map_w + x + 1]);
                if (t0 < tile_count && tr < tile_count && t0 != tr) {
                    const std::pair<int, int> hm = TileHorizontalBorderMatch(
                        ram_64k,
                        table_address,
                        t0,
                        tr,
                        tile_width,
                        tile_height,
                        tile_count,
                        tile_layout,
                        seam_luts);
                    h_sum += hm.first;
                    h_count += hm.second;
                }
            }
        }
    }

    const double rm_avg = (rm_count >= 16) ? (static_cast<double>(rm_sum) / (100.0 * static_cast<double>(rm_count))) : 0.0;
    const double fy_avg = (fy_count >= 16) ? (static_cast<double>(fy_sum) / (100.0 * static_cast<double>(fy_count))) : 0.0;
    const double h_avg = (h_count >= 16) ? (static_cast<double>(h_sum) / (100.0 * static_cast<double>(h_count))) : 0.0;
    const double best_v = std::max(rm_avg, fy_avg);
    if (best_v <= 0.0 && h_avg <= 0.0) {
        return 0.0;
    }
    return 0.55 * best_v + 0.45 * h_avg;
}

// Reorders a row-major `tw * th` screen block into the byte sequence expected
// by `layout` for interleaved RAM searches.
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
        for (int y = tile_height - 1; y >= 0; --y) {
            for (int x = 0; x < tile_width; ++x) {
                encoded.push_back(row_major_block[static_cast<size_t>(y * tile_width + x)]);
            }
        }
        break;
    case vchar64::vice::ViceTileLayout::kInterleavedColMajor:
        for (int x = 0; x < tile_width; ++x) {
            for (int y = 0; y < tile_height; ++y) {
                encoded.push_back(row_major_block[static_cast<size_t>(y * tile_width + x)]);
            }
        }
        break;
    case vchar64::vice::ViceTileLayout::kInterleavedRowMajor:
    default:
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

    static constexpr std::array<vchar64::vice::ViceTileLayout, 3> kInterleavedLayouts {
        vchar64::vice::ViceTileLayout::kInterleavedRowMajor,
        vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY,
        vchar64::vice::ViceTileLayout::kInterleavedColMajor,
    };

    const size_t pattern_count = std::min<size_t>(top_blocks.size(), 8U);
    int best_matched_blocks = 0;
    int best_table_start = -1;
    int best_table_count = 0;
    vchar64::vice::ViceTileLayout best_layout = vchar64::vice::ViceTileLayout::kInterleavedRowMajor;

    for (const vchar64::vice::ViceTileLayout layout : kInterleavedLayouts) {
        if (IsCanceled(cancel_flag)) {
            return std::nullopt;
        }
        std::vector<std::vector<uint8_t>> patterns;
        patterns.reserve(pattern_count);
        for (size_t i = 0U; i < pattern_count; ++i) {
            patterns.push_back(EncodeInterleavedBlock(top_blocks[i], tile_width, tile_height, layout));
        }

        // Collect (address, pattern_id) hits across unexcluded RAM.
        std::vector<std::pair<int, int>> hits;
        for (size_t pat_idx = 0U; pat_idx < patterns.size(); ++pat_idx) {
            const std::vector<uint8_t>& pat = patterns[pat_idx];
            const uint8_t first_byte = pat[0];
            for (int addr = 0x0800; addr + tile_area <= kRamSizeBytes; ++addr) {
                if (excluded[static_cast<size_t>(addr)] != 0U || ram_64k[addr] != first_byte) {
                    continue;
                }
                bool match = true;
                for (int k = 1; k < tile_area; ++k) {
                    if (excluded[static_cast<size_t>(addr + k)] != 0U || ram_64k[addr + k] != pat[static_cast<size_t>(k)]) {
                        match = false;
                        break;
                    }
                }
                if (match) {
                    hits.emplace_back(addr, static_cast<int>(pat_idx));
                }
            }
        }
        if (hits.size() < 3U) {
            continue;
        }
        std::sort(hits.begin(), hits.end());

        // Sliding window of up to 256 tiles (`256 * tile_area` bytes) with matching phase.
        const int max_window_bytes = std::min(256 * tile_area, 4096);
        for (size_t i = 0U; i < hits.size(); ++i) {
            const int anchor = hits[i].first;
            const int phase = anchor % tile_area;
            std::array<bool, 8> seen_patterns { };
            int distinct_matched = 0;
            int max_hit_addr = anchor;

            for (size_t j = i; j < hits.size(); ++j) {
                const int candidate_addr = hits[j].first;
                if (candidate_addr - anchor >= max_window_bytes) {
                    break;
                }
                if ((candidate_addr % tile_area) != phase) {
                    continue;
                }
                const size_t pid = static_cast<size_t>(hits[j].second);
                if (!seen_patterns[pid]) {
                    seen_patterns[pid] = true;
                    ++distinct_matched;
                }
                max_hit_addr = candidate_addr;
            }

            if (distinct_matched >= 3 && distinct_matched > best_matched_blocks) {
                // Align start back to nearest 16-byte or 256-byte boundary if clean,
                // otherwise use anchor.
                int table_start = anchor;
                const int page_start = anchor & ~0xFF;
                if (page_start >= 0x0800
                    && ((anchor - page_start) % tile_area) == 0
                    && (anchor - page_start) <= 32 * tile_area
                    && !OverlapsExcluded(excluded, page_start, (max_hit_addr + tile_area) - page_start)) {
                    table_start = page_start;
                }
                const int span_tiles = ((max_hit_addr - table_start) / tile_area) + 1;
                const int rounded_tiles = std::clamp(
                    std::max(span_tiles, 16),
                    16,
                    std::min(256, (kRamSizeBytes - table_start) / tile_area));
                best_matched_blocks = distinct_matched;
                best_table_start = table_start;
                best_table_count = rounded_tiles;
                best_layout = layout;
            }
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
    int tile_w = 1;
    int tile_h = 1;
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
    int screen_idx) noexcept
{
    if (config.colorRamAddress >= 0) {
        return static_cast<uint8_t>(ReadRam(ram_64k, config.colorRamAddress + screen_idx) & 0x0FU);
    }
    if (color_ram_1024 != nullptr && screen_idx >= 0 && screen_idx < 1024) {
        return static_cast<uint8_t>(color_ram_1024[static_cast<size_t>(screen_idx)] & 0x0FU);
    }
    return State::TILE_COLORS_DEFAULT;
}

// Narrows duplicate-character tile candidates to those matching the majority
// Screen Color RAM nibble inside `[scr_x0..scr_x0+vis_w) x [scr_y0..scr_y0+vis_h)`.
// Retains the unfiltered candidate set if the intersection is empty.
void NarrowCandidatesByColorRam(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& config,
    const ScreenAnchoredTileCatalog& catalog,
    int scr_x0,
    int scr_y0,
    int vis_w,
    int vis_h,
    std::vector<uint16_t>& candidates)
{
    if (!catalog.has_per_tile_colors || candidates.size() <= 1U) {
        return;
    }
    if (config.colorRamAddress < 0 && color_ram_1024 == nullptr) {
        return;
    }
    std::array<int, 16> color_hist { };
    for (int dy = 0; dy < vis_h; ++dy) {
        for (int dx = 0; dx < vis_w; ++dx) {
            const int screen_idx = (scr_y0 + dy) * kScreenWidth + (scr_x0 + dx);
            const uint8_t nibble = ReadScreenColorNibble(ram_64k, color_ram_1024, config, screen_idx);
            ++color_hist[static_cast<size_t>(nibble)];
        }
    }
    uint8_t majority_color = 0U;
    int majority_count = -1;
    for (size_t c = 0U; c < color_hist.size(); ++c) {
        if (color_hist[c] > majority_count) {
            majority_count = color_hist[c];
            majority_color = static_cast<uint8_t>(c);
        }
    }
    std::vector<uint16_t> filtered;
    filtered.reserve(candidates.size());
    for (const uint16_t tid : candidates) {
        if (static_cast<size_t>(tid) < catalog.per_tile_colors.size()
            && catalog.per_tile_colors[static_cast<size_t>(tid)] == majority_color) {
            filtered.push_back(tid);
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
    const bool is_ecm = (active_config.characterMode
        == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));

    if (active_config.tilesetMode == vchar64::vice::ViceTilesetMode::kStandard1x1) {
        catalog.tile_w = 1;
        catalog.tile_h = 1;
        catalog.tile_area = 1;
        catalog.tile_count = std::clamp(standard_1x1_tile_count, 2, 256);
        catalog.mask_screen_ecm = force_mask_screen_ecm;
        catalog.flat_tiles.resize(static_cast<size_t>(catalog.tile_count));
        catalog.tile_to_class_id.resize(static_cast<size_t>(catalog.tile_count));
        for (int t = 0; t < catalog.tile_count; ++t) {
            catalog.flat_tiles[static_cast<size_t>(t)] = static_cast<uint8_t>(t);
            catalog.tile_to_class_id[static_cast<size_t>(t)] = t;
        }
        catalog.class_count = catalog.tile_count;
        return catalog;
    }

    const int raw_w = active_config.tileSize.width();
    const int raw_h = active_config.tileSize.height();
    if (raw_w < 1 || raw_w > State::MAX_TILE_WIDTH || raw_h < 1 || raw_h > State::MAX_TILE_HEIGHT) {
        return std::nullopt;
    }
    catalog.tile_w = raw_w;
    catalog.tile_h = raw_h;
    catalog.tile_area = raw_w * raw_h;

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
        for (size_t i = 0U; i < expected_entries; ++i) {
            catalog.flat_tiles[i] = static_cast<uint8_t>(ripped.tileTable[i] & 0xFFU);
        }
    } else {
        const State::TileProperties props = vchar64::vice::BuildFormulaicTileProperties(active_config);
        const int char_budget = vchar64::vice::FormulaicCharBudget(active_config.characterMode);
        catalog.tile_count = State::formulaMaxTiles(props, char_budget);
        if (catalog.tile_count < 2) {
            return std::nullopt;
        }
        catalog.flat_tiles.resize(
            static_cast<size_t>(catalog.tile_count) * static_cast<size_t>(catalog.tile_area),
            0U);
        for (int t = 0; t < catalog.tile_count; ++t) {
            for (int sy = 0; sy < catalog.tile_h; ++sy) {
                for (int sx = 0; sx < catalog.tile_w; ++sx) {
                    const int ch = State::formulaTileCharIndex(props, t, sx, sy, char_budget);
                    const size_t dst = static_cast<size_t>(t * catalog.tile_area + sy * catalog.tile_w + sx);
                    catalog.flat_tiles[dst] = (ch >= 0) ? static_cast<uint8_t>(ch & 0xFF) : uint8_t { 0U };
                }
            }
        }
    }

    if (is_ecm) {
        // Mask ECM screen bytes only when every tile definition uses 6-bit char
        // indices (< 64); tile tables embedding BG bits 6..7 compare unmasked.
        bool all_under_64 = true;
        for (const uint8_t ch : catalog.flat_tiles) {
            if (ch >= static_cast<uint8_t>(State::ECM_CHAR_COUNT)) {
                all_under_64 = false;
                break;
            }
        }
        catalog.mask_screen_ecm = all_under_64;
    }

    catalog.tile_to_class_id.assign(static_cast<size_t>(catalog.tile_count), -1);
    std::vector<uint8_t> block(static_cast<size_t>(catalog.tile_area), 0U);
    for (int t = 0; t < catalog.tile_count; ++t) {
        const size_t base = static_cast<size_t>(t) * static_cast<size_t>(catalog.tile_area);
        for (int k = 0; k < catalog.tile_area; ++k) {
            block[static_cast<size_t>(k)] = catalog.flat_tiles[base + static_cast<size_t>(k)];
        }
        std::vector<uint16_t>& bucket = catalog.block_to_tiles[block];
        int class_id = 0;
        if (bucket.empty()) {
            class_id = catalog.class_count++;
        } else {
            class_id = catalog.tile_to_class_id[static_cast<size_t>(bucket[0])];
        }
        bucket.push_back(static_cast<uint16_t>(t));
        catalog.tile_to_class_id[static_cast<size_t>(t)] = class_id;
    }

    if (active_config.foregroundColorMode == static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE)
        && active_config.tileOrCharColorRamAddress >= 0) {
        catalog.has_per_tile_colors = true;
        catalog.per_tile_colors.resize(static_cast<size_t>(catalog.tile_count), State::TILE_COLORS_DEFAULT);
        for (int t = 0; t < catalog.tile_count; ++t) {
            catalog.per_tile_colors[static_cast<size_t>(t)] = static_cast<uint8_t>(
                ReadRam(ram_64k, active_config.tileOrCharColorRamAddress + t) & 0x0FU);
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
        for (size_t i = 1U; i < cell.candidates.size(); ++i) {
            if (catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[i])] != first_class) {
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
            const int cid = catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[0])];
            if (cid >= 0 && cid < catalog.class_count) {
                if (class_counts[static_cast<size_t>(cid)] == 0) {
                    ++grid.distinct_grid_classes;
                }
                ++class_counts[static_cast<size_t>(cid)];
            }
        }
    }

    int dom_class = -1;
    int dom_count = 0;
    for (int cid = 0; cid < catalog.class_count; ++cid) {
        if (class_counts[static_cast<size_t>(cid)] > dom_count) {
            dom_count = class_counts[static_cast<size_t>(cid)];
            dom_class = cid;
        }
    }
    grid.dominant_class_id = dom_class;
    grid.non_dominant_total = 0;
    for (ConstraintCell& cell : grid.cells) {
        if (cell.candidates.empty()) {
            continue;
        }
        bool has_dom = false;
        if (dom_class >= 0) {
            for (const uint16_t tid : cell.candidates) {
                if (catalog.tile_to_class_id[static_cast<size_t>(tid)] == dom_class) {
                    has_dom = true;
                    break;
                }
            }
        }
        cell.is_dominant = has_dom;
        if (!has_dom) {
            ++grid.non_dominant_total;
        }
    }
}

// Stage 2: Evaluates scroll phases `(px, py) in [0..tile_w-1] x [0..tile_h-1]`
// and builds extended `ConstraintGrid`s (full tiles plus clipped border tiles)
// for up to the top 2 phases.
[[nodiscard]] std::vector<ConstraintGrid> DecodeScreenConstraintGrids(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ViceRipConfig& active_config,
    const ScreenAnchoredTileCatalog& catalog,
    const std::array<uint8_t, kScreenBytes>& screen_chars,
    const std::atomic<bool>* cancel_flag)
{
    std::vector<ConstraintGrid> grids;
    const int tile_w = catalog.tile_w;
    const int tile_h = catalog.tile_h;
    const int min_cells_required = (tile_w >= 6 || tile_h >= 6) ? 4 : 6;

    if (tile_w == 1 && tile_h == 1) {
        ConstraintGrid grid;
        grid.phase_x = 0;
        grid.phase_y = 0;
        grid.rows = kScreenHeight;
        grid.cols = kScreenWidth;
        grid.cells.resize(static_cast<size_t>(kScreenBytes));
        if (active_config.tilesetMode == vchar64::vice::ViceTilesetMode::kStandard1x1) {
            // Standard 1x1 maps store raw character indices directly (identity catalog).
            for (int i = 0; i < kScreenBytes; ++i) {
                const uint8_t ch = screen_chars[static_cast<size_t>(i)];
                if (static_cast<int>(ch) < catalog.tile_count) {
                    grid.cells[static_cast<size_t>(i)].candidates.push_back(static_cast<uint16_t>(ch));
                }
            }
        } else {
            // 1x1 kTileTable and kFormulaic configs can remap characters >= tile_count,
            // alias tiles by color, or use 16-bit IDs, so look up block_to_tiles.
            std::vector<uint8_t> single_block(1U, 0U);
            for (int i = 0; i < kScreenBytes; ++i) {
                single_block[0] = screen_chars[static_cast<size_t>(i)];
                const auto it = catalog.block_to_tiles.find(single_block);
                if (it != catalog.block_to_tiles.end()) {
                    ConstraintCell& cell = grid.cells[static_cast<size_t>(i)];
                    cell.candidates = it->second;
                    NarrowCandidatesByColorRam(
                        ram_64k,
                        color_ram_1024,
                        active_config,
                        catalog,
                        i % kScreenWidth,
                        i / kScreenWidth,
                        1,
                        1,
                        cell.candidates);
                }
            }
        }
        FinalizeConstraintGridStats(catalog, grid);
        if (grid.total_valid_cells >= min_cells_required && grid.non_dominant_total > 0) {
            grids.push_back(std::move(grid));
        }
        return grids;
    }

    struct PhaseScore {
        int score = 0;
        int phase_x = 0;
        int phase_y = 0;
    };
    std::vector<PhaseScore> scored_phases;
    const int min_full_matches = (tile_w >= 6 || tile_h >= 6) ? 2 : 4;
    std::vector<uint8_t> block(static_cast<size_t>(catalog.tile_area), 0U);

    for (int py = 0; py < tile_h; ++py) {
        for (int px = 0; px < tile_w; ++px) {
            if (IsCanceled(cancel_flag)) {
                return { };
            }
            const int full_cols = (kScreenWidth - px) / tile_w;
            const int full_rows = (kScreenHeight - py) / tile_h;
            if (full_cols <= 0 || full_rows <= 0) {
                continue;
            }
            int total_full = 0;
            int non_const_full = 0;
            for (int r = 0; r < full_rows; ++r) {
                for (int c = 0; c < full_cols; ++c) {
                    const int scr_x0 = px + c * tile_w;
                    const int scr_y0 = py + r * tile_h;
                    bool all_same = true;
                    uint8_t first_ch = 0U;
                    for (int sy = 0; sy < tile_h; ++sy) {
                        for (int sx = 0; sx < tile_w; ++sx) {
                            const uint8_t ch = screen_chars[static_cast<size_t>((scr_y0 + sy) * kScreenWidth + (scr_x0 + sx))];
                            if (sy == 0 && sx == 0) {
                                first_ch = ch;
                            } else if (ch != first_ch) {
                                all_same = false;
                            }
                            block[static_cast<size_t>(sy * tile_w + sx)] = ch;
                        }
                    }
                    if (catalog.block_to_tiles.find(block) != catalog.block_to_tiles.end()) {
                        ++total_full;
                        if (!all_same) {
                            ++non_const_full;
                        }
                    }
                }
            }
            if (total_full >= min_full_matches) {
                // Weight non-constant tiles 4x so uniform background fills do
                // not outscore the true scroll alignment.
                scored_phases.push_back(PhaseScore { non_const_full * 4 + total_full, px, py });
            }
        }
    }

    std::sort(
        scored_phases.begin(),
        scored_phases.end(),
        [](const PhaseScore& lhs, const PhaseScore& rhs) {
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

    const size_t keep_phases = std::min<size_t>(scored_phases.size(), 2U);
    const int min_border_chars = std::max(2, catalog.tile_area / 6);
    const bool can_narrow_color = catalog.has_per_tile_colors
        && (active_config.colorRamAddress >= 0 || color_ram_1024 != nullptr);

    for (size_t phase_idx = 0U; phase_idx < keep_phases; ++phase_idx) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        const int px = scored_phases[phase_idx].phase_x;
        const int py = scored_phases[phase_idx].phase_y;
        const int full_cols = (kScreenWidth - px) / tile_w;
        const int full_rows = (kScreenHeight - py) / tile_h;
        const bool has_left = (px > 0);
        const bool has_right = (px + full_cols * tile_w < kScreenWidth);
        const bool has_top = (py > 0);
        const bool has_bottom = (py + full_rows * tile_h < kScreenHeight);

        const int c_min = has_left ? -1 : 0;
        const int c_max = has_right ? full_cols : (full_cols - 1);
        const int r_min = has_top ? -1 : 0;
        const int r_max = has_bottom ? full_rows : (full_rows - 1);

        ConstraintGrid grid;
        grid.phase_x = px;
        grid.phase_y = py;
        grid.cols = c_max - c_min + 1;
        grid.rows = r_max - r_min + 1;
        grid.cells.resize(static_cast<size_t>(grid.rows * grid.cols));

        for (int r = r_min; r <= r_max; ++r) {
            const int tile_sy0 = (r < 0) ? (tile_h - py) : 0;
            const int tile_sy1 = (r == full_rows) ? (kScreenHeight - (py + full_rows * tile_h)) : tile_h;
            const int scr_y0 = (r < 0) ? 0 : (py + r * tile_h);
            const int vis_h = tile_sy1 - tile_sy0;

            for (int c = c_min; c <= c_max; ++c) {
                const int tile_sx0 = (c < 0) ? (tile_w - px) : 0;
                const int tile_sx1 = (c == full_cols) ? (kScreenWidth - (px + full_cols * tile_w)) : tile_w;
                const int scr_x0 = (c < 0) ? 0 : (px + c * tile_w);
                const int vis_w = tile_sx1 - tile_sx0;

                ConstraintCell& cell = grid.cells[static_cast<size_t>((r - r_min) * grid.cols + (c - c_min))];
                const bool is_full = (vis_w == tile_w && vis_h == tile_h);
                if (is_full) {
                    for (int sy = 0; sy < tile_h; ++sy) {
                        for (int sx = 0; sx < tile_w; ++sx) {
                            block[static_cast<size_t>(sy * tile_w + sx)]
                                = screen_chars[static_cast<size_t>((scr_y0 + sy) * kScreenWidth + (scr_x0 + sx))];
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
                            scr_x0,
                            scr_y0,
                            vis_w,
                            vis_h,
                            cell.candidates);
                    }
                } else if (vis_w * vis_h >= min_border_chars) {
                    // Decode clipped border fragments with enough visible characters
                    // to stay narrow (<= 8 candidates), boosting signal on large tiles.
                    std::vector<uint16_t> matches;
                    matches.reserve(10U);
                    for (int t = 0; t < catalog.tile_count; ++t) {
                        const size_t base = static_cast<size_t>(t) * static_cast<size_t>(catalog.tile_area);
                        bool ok = true;
                        for (int dy = 0; dy < vis_h && ok; ++dy) {
                            const size_t tile_row = base + static_cast<size_t>((tile_sy0 + dy) * tile_w + tile_sx0);
                            const size_t scr_row = static_cast<size_t>((scr_y0 + dy) * kScreenWidth + scr_x0);
                            for (int dx = 0; dx < vis_w; ++dx) {
                                if (catalog.flat_tiles[tile_row + static_cast<size_t>(dx)]
                                    != screen_chars[scr_row + static_cast<size_t>(dx)]) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                        if (ok) {
                            matches.push_back(static_cast<uint16_t>(t));
                            if (!can_narrow_color && matches.size() > 8U) {
                                break;
                            }
                        }
                    }
                    if (!matches.empty()) {
                        NarrowCandidatesByColorRam(
                            ram_64k,
                            color_ram_1024,
                            active_config,
                            catalog,
                            scr_x0,
                            scr_y0,
                            vis_w,
                            vis_h,
                            matches);
                        if (!matches.empty() && matches.size() <= 8U) {
                            cell.candidates = std::move(matches);
                            cell.is_border = true;
                        }
                    }
                }
            }
        }

        FinalizeConstraintGridStats(catalog, grid);
        if (grid.total_valid_cells >= min_cells_required && grid.non_dominant_total > 0) {
            grids.push_back(std::move(grid));
        }
    }

    return grids;
}

// Stack-inline candidate matcher (1..4 tile IDs) for hot RAM anchor/probe loops.
struct InlineCandidates {
    std::array<uint16_t, 4> ids { };
    uint8_t count = 0U;

    [[nodiscard]] inline bool matches(uint16_t value) const noexcept
    {
        for (uint8_t i = 0U; i < count; ++i) {
            if (ids[i] == value) {
                return true;
            }
        }
        return false;
    }
};

// Packs a `ConstraintCell` with `1..4` candidates into an `InlineCandidates`.
[[nodiscard]] inline InlineCandidates MakeInlineCandidates(const ConstraintCell& cell) noexcept
{
    InlineCandidates out;
    const size_t n = std::min<size_t>(cell.candidates.size(), 4U);
    out.count = static_cast<uint8_t>(n);
    for (size_t i = 0U; i < n; ++i) {
        out.ids[i] = cell.candidates[i];
    }
    return out;
}

// Reads one 8-bit or 16-bit little-endian tile index from `[addr, addr + cell_bytes)`.
[[nodiscard]] inline uint16_t ReadMapCell(
    const uint8_t* ram_64k,
    int addr,
    int cell_bytes) noexcept
{
    if (cell_bytes == 2) {
        const uint16_t lo = static_cast<uint16_t>(ram_64k[static_cast<size_t>(addr)]);
        const uint16_t hi = static_cast<uint16_t>(ram_64k[static_cast<size_t>(addr + 1)]);
        return static_cast<uint16_t>(lo | static_cast<uint16_t>(hi << 8U));
    }
    return static_cast<uint16_t>(ram_64k[static_cast<size_t>(addr)]);
}

// Returns true when `value` belongs to `cell.candidates`.
[[nodiscard]] inline bool CellMatchesValue(
    const ConstraintCell& cell,
    uint16_t value) noexcept
{
    for (const uint16_t cand : cell.candidates) {
        if (cand == value) {
            return true;
        }
    }
    return false;
}

// Single cross-axis cell checked in O(1) to reject wrong map strides early.
struct ProbePoint {
    int r = 0;
    int c = 0;
    InlineCandidates candidates { };
};

// Pass 3A primary anchor: 3..6 contiguous grid cells along one row or column.
struct ContiguousAnchor {
    int r = 0;
    int c = 0;
    int length = 0;
    std::array<InlineCandidates, 6> run { };
    std::array<ProbePoint, 2> probes { };
    int probe_count = 0;
    int score = 0;
};

// Pass 3B fallback anchor: two non-dominant cells separated by `gap` cells on
// one row or column, tolerating animated tiles and moving char-based actors.
struct GappedAnchor {
    int r1 = 0;
    int c1 = 0;
    int gap = 2;
    InlineCandidates cand1 { };
    InlineCandidates cand2 { };
    std::array<ProbePoint, 2> probes { };
    int probe_count = 0;
    int score = 0;
};

// Stage 4 verified 2D viewport hit passed into Stage 5 boundary expansion.
struct VerifiedViewportHit {
    // Signed RAM address of constraint grid cell (0, 0); may be negative when
    // occluded or clipped leading cells project below $0000.
    int viewport_origin_addr = 0;
    int stride = 0;
    vchar64::vice::ViceMapLayout layout = vchar64::vice::ViceMapLayout::kRowMajor;
    int cell_bytes = 1;
    // Matched bounding box used to anchor Stage 5 camera-offset expansion.
    int min_matched_r = 0;
    int max_matched_r = 0;
    int min_matched_c = 0;
    int max_matched_c = 0;
    int matched_cells = 0;
    int total_valid_cells = 0;
    double match_ratio = 0.0;
    int matched_zero_count = 0;
    // True when tile 0 is absent or not the dominant screen class; guards Stage 5
    // zero-padding scoring from penalizing valid sky/background strips.
    bool zero_is_not_dominant = true;
};

// Selects up to 2 diverse cross-axis probe cells (`pr != anchor_r` for
// horizontal anchors, `pc != anchor_c` for vertical anchors) with `1..4`
// candidates, preferring rare non-dominant full tiles on distinct rows/cols.
// `anchor_salt` diversifies ties per anchor; returns the probe count written
// to `out_probes` (0..2).
[[nodiscard]] int SelectCrossAxisProbes(
    const ConstraintGrid& grid,
    const ScreenAnchoredTileCatalog& catalog,
    const std::vector<int>& class_freqs,
    bool is_col_major,
    int anchor_r,
    int anchor_c,
    int anchor_salt,
    std::array<ProbePoint, 2>& out_probes)
{
    struct CandidateProbe {
        int r = 0;
        int c = 0;
        int score = 0;
    };
    std::vector<CandidateProbe> candidates;
    for (int r = 0; r < grid.rows; ++r) {
        if (!is_col_major && r == anchor_r) {
            continue;
        }
        for (int c = 0; c < grid.cols; ++c) {
            if (is_col_major && c == anchor_c) {
                continue;
            }
            const ConstraintCell& cell = grid.cells[static_cast<size_t>(r * grid.cols + c)];
            if (cell.candidates.empty() || cell.candidates.size() > 4U) {
                continue;
            }
            const int cid = catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[0])];
            const int freq = (cid >= 0 && cid < static_cast<int>(class_freqs.size()))
                ? class_freqs[static_cast<size_t>(cid)]
                : 100;
            const int cross_dist = is_col_major ? std::abs(c - anchor_c) : std::abs(r - anchor_r);
            int score = (!cell.is_dominant ? 300 : 0)
                + (cell.candidates.size() == 1U ? 80 : -static_cast<int>(cell.candidates.size()) * 25)
                + (!cell.is_border ? 40 : 0)
                + std::max(0, 60 - freq * 2)
                - cross_dist * 3;
            // Deterministic diversity across anchors so one sprite cannot defeat all anchors.
            if (((r * 7 + c * 13 + anchor_salt * 5) & 3) == 0) {
                score += 15;
            }
            candidates.push_back(CandidateProbe { r, c, score });
        }
    }
    if (candidates.empty()) {
        return 0;
    }
    std::sort(
        candidates.begin(),
        candidates.end(),
        [](const CandidateProbe& lhs, const CandidateProbe& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            if (lhs.r != rhs.r) {
                return lhs.r < rhs.r;
            }
            return lhs.c < rhs.c;
        });

    const CandidateProbe& p0 = candidates[0];
    out_probes[0] = ProbePoint {
        p0.r,
        p0.c,
        MakeInlineCandidates(grid.cells[static_cast<size_t>(p0.r * grid.cols + p0.c)])
    };
    int count = 1;

    // Prefer Probe 1 on both a different row and a different column from Probe 0.
    int second_idx = -1;
    for (size_t i = 1U; i < candidates.size(); ++i) {
        if (candidates[i].r != p0.r && candidates[i].c != p0.c) {
            second_idx = static_cast<int>(i);
            break;
        }
    }
    if (second_idx < 0 && candidates.size() > 1U) {
        second_idx = 1;
    }
    if (second_idx >= 0) {
        const CandidateProbe& p1 = candidates[static_cast<size_t>(second_idx)];
        out_probes[1] = ProbePoint {
            p1.r,
            p1.c,
            MakeInlineCandidates(grid.cells[static_cast<size_t>(p1.r * grid.cols + p1.c)])
        };
        count = 2;
    }
    return count;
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
        for (size_t i = start + 1U; i < end; ++i) {
            if (items[i].score > items[best_index].score) {
                best_index = i;
            }
        }
        selected.push_back(items[best_index]);
    }
    return selected;
}

// Extracts up to 6 diverse contiguous runs (`L in [3..6]`) along distinct
// rows (horizontal) or distinct columns (vertical).
[[nodiscard]] std::vector<ContiguousAnchor> ExtractContiguousAnchors(
    const ConstraintGrid& grid,
    const ScreenAnchoredTileCatalog& catalog,
    const std::vector<int>& class_freqs,
    bool is_col_major)
{
    const int num_lines = is_col_major ? grid.cols : grid.rows;
    const int line_len = is_col_major ? grid.rows : grid.cols;
    if (num_lines < 2 || line_len < 3) {
        return { };
    }

    std::vector<ContiguousAnchor> line_anchors;
    line_anchors.reserve(static_cast<size_t>(num_lines));

    for (int line = 0; line < num_lines; ++line) {
        ContiguousAnchor best_on_line;
        bool has_best = false;
        const int max_len = std::min(6, line_len);

        for (int len = max_len; len >= 3; --len) {
            for (int pos = 0; pos + len <= line_len; ++pos) {
                bool valid = true;
                std::array<int, 6> classes { };
                int distinct = 0;
                int non_dom = 0;
                int fanout = 0;
                int borders = 0;

                for (int k = 0; k < len; ++k) {
                    const int r = is_col_major ? (pos + k) : line;
                    const int c = is_col_major ? line : (pos + k);
                    const ConstraintCell& cell = grid.cells[static_cast<size_t>(r * grid.cols + c)];
                    if (cell.candidates.empty() || cell.candidates.size() > 4U) {
                        valid = false;
                        break;
                    }
                    const int cid = catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[0])];
                    classes[static_cast<size_t>(k)] = cid;
                    bool seen = false;
                    for (int prev = 0; prev < k; ++prev) {
                        if (classes[static_cast<size_t>(prev)] == cid) {
                            seen = true;
                            break;
                        }
                    }
                    if (!seen) {
                        ++distinct;
                    }
                    if (!cell.is_dominant) {
                        ++non_dom;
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
                    + len * 100
                    + non_dom * 45
                    + distinct * 30
                    - fanout * 8
                    - borders * 12;
                if (!has_best || score > best_on_line.score) {
                    best_on_line.r = is_col_major ? pos : line;
                    best_on_line.c = is_col_major ? line : pos;
                    best_on_line.length = len;
                    best_on_line.score = score;
                    for (int k = 0; k < len; ++k) {
                        const int r = is_col_major ? (pos + k) : line;
                        const int c = is_col_major ? line : (pos + k);
                        best_on_line.run[static_cast<size_t>(k)]
                            = MakeInlineCandidates(grid.cells[static_cast<size_t>(r * grid.cols + c)]);
                    }
                    has_best = true;
                }
            }
        }

        if (has_best) {
            best_on_line.probe_count = SelectCrossAxisProbes(
                grid,
                catalog,
                class_freqs,
                is_col_major,
                best_on_line.r,
                best_on_line.c,
                line,
                best_on_line.probes);
            if (best_on_line.probe_count > 0) {
                line_anchors.push_back(best_on_line);
            }
        }
    }

    // Spread up to 6 anchors evenly across the screen so a HUD or local sprite
    // cluster cannot occlude every anchor.
    constexpr size_t kMaxContiguousAnchors = 6U;
    return SelectBestPerBucket(line_anchors, kMaxContiguousAnchors);
}

// Extracts diverse non-dominant gapped pairs `(pos1, pos1 + gap)` with
// `gap in [2..6]` spread across distinct lines, column parities, and gaps for
// animated / heavily occluded scenes when contiguous runs fail.
[[nodiscard]] std::vector<GappedAnchor> ExtractGappedAnchors(
    const ConstraintGrid& grid,
    const ScreenAnchoredTileCatalog& catalog,
    const std::vector<int>& class_freqs,
    bool is_col_major,
    size_t max_anchors)
{
    const int num_lines = is_col_major ? grid.cols : grid.rows;
    const int line_len = is_col_major ? grid.rows : grid.cols;
    if (num_lines < 2 || line_len < 3) {
        return { };
    }

    std::vector<GappedAnchor> line_pairs;
    line_pairs.reserve(static_cast<size_t>(num_lines));

    for (int line = 0; line < num_lines; ++line) {
        const int preferred_gap = 2 + (line % 5);
        const int preferred_parity = line % 3;
        GappedAnchor best_pair;
        bool has_best = false;

        for (int gap = 2; gap <= std::min(6, line_len - 1); ++gap) {
            for (int pos = 0; pos + gap < line_len; ++pos) {
                const int r1 = is_col_major ? pos : line;
                const int c1 = is_col_major ? line : pos;
                const int r2 = is_col_major ? (pos + gap) : line;
                const int c2 = is_col_major ? line : (pos + gap);
                const ConstraintCell& cell1 = grid.cells[static_cast<size_t>(r1 * grid.cols + c1)];
                const ConstraintCell& cell2 = grid.cells[static_cast<size_t>(r2 * grid.cols + c2)];
                if (cell1.candidates.empty() || cell1.candidates.size() > 4U
                    || cell2.candidates.empty() || cell2.candidates.size() > 4U) {
                    continue;
                }
                if (cell1.is_dominant || cell2.is_dominant) {
                    continue;
                }
                const int cid1 = catalog.tile_to_class_id[static_cast<size_t>(cell1.candidates[0])];
                const int cid2 = catalog.tile_to_class_id[static_cast<size_t>(cell2.candidates[0])];
                if (cid1 == cid2) {
                    continue;
                }
                const int freq1 = (cid1 >= 0 && cid1 < static_cast<int>(class_freqs.size()))
                    ? class_freqs[static_cast<size_t>(cid1)]
                    : 100;
                const int freq2 = (cid2 >= 0 && cid2 < static_cast<int>(class_freqs.size()))
                    ? class_freqs[static_cast<size_t>(cid2)]
                    : 100;
                const int score = std::max(0, 80 - freq1 * 2)
                    + std::max(0, 80 - freq2 * 2)
                    + (gap == preferred_gap ? 45 : 0)
                    + ((pos % 3) == preferred_parity ? 35 : 0)
                    - static_cast<int>(cell1.candidates.size() + cell2.candidates.size()) * 15
                    - (cell1.is_border ? 20 : 0)
                    - (cell2.is_border ? 20 : 0);
                if (!has_best || score > best_pair.score) {
                    best_pair.r1 = r1;
                    best_pair.c1 = c1;
                    best_pair.gap = gap;
                    best_pair.cand1 = MakeInlineCandidates(cell1);
                    best_pair.cand2 = MakeInlineCandidates(cell2);
                    best_pair.score = score;
                    has_best = true;
                }
            }
        }

        if (has_best) {
            best_pair.probe_count = SelectCrossAxisProbes(
                grid,
                catalog,
                class_freqs,
                is_col_major,
                best_pair.r1,
                best_pair.c1,
                line + 17,
                best_pair.probes);
            if (best_pair.probe_count > 0) {
                line_pairs.push_back(best_pair);
            }
        }
    }

    return SelectBestPerBucket(line_pairs, max_anchors);
}

// Skip C64 zero-page, stack, and KERNAL vectors ($0000..$03FF) while keeping
// $0400..$07FF searchable for games that relocate Screen RAM to VIC Banks 1..3.
constexpr int kMapScanStartAddr = 0x0400;
constexpr int kMaxMapStride = 512;
constexpr int kMaxVerificationsPerPass = 4096;

// Stage 4: Runs fuzzy 2D viewport verification with a two-tier confidence gate
// (high-confidence >= 65% and partial/animated-scene >= 50%). Returns a
// `VerifiedViewportHit` on acceptance, or `std::nullopt` on rejection.
[[nodiscard]] std::optional<VerifiedViewportHit> VerifyViewportHit(
    const uint8_t* ram_64k,
    const std::vector<uint8_t>& excluded,
    const ScreenAnchoredTileCatalog& catalog,
    const ConstraintGrid& grid,
    int viewport_origin_addr,
    int stride,
    vchar64::vice::ViceMapLayout layout,
    int cell_bytes) noexcept
{
    const bool is_col_major = (layout == vchar64::vice::ViceMapLayout::kColumnMajor);
    const int sign = (layout == vchar64::vice::ViceMapLayout::kRowMajorFlipY) ? -1 : 1;
    const int min_partial_matches = (grid.total_valid_cells + 1) / 2;

    int matched = 0;
    int non_dom_matched = 0;
    int remaining = grid.total_valid_cells;
    int min_r = grid.rows;
    int max_r = -1;
    int min_c = grid.cols;
    int max_c = -1;
    int matched_zero_count = 0;

    static_assert(State::kMaxArbitraryTiles <= 1024);
    std::array<uint64_t, 16> seen_class_bits { };
    int distinct_matched_classes = 0;

    for (int r = 0; r < grid.rows; ++r) {
        for (int c = 0; c < grid.cols; ++c) {
            const ConstraintCell& cell = grid.cells[static_cast<size_t>(r * grid.cols + c)];
            if (cell.candidates.empty()) {
                continue;
            }

            const int cell_addr = is_col_major
                ? (viewport_origin_addr + c * stride * cell_bytes + r * cell_bytes)
                : (viewport_origin_addr + sign * r * stride * cell_bytes + c * cell_bytes);

            bool cell_matched = false;
            uint16_t ram_val = 0U;
            // Count out-of-bounds and excluded cells as misses (they still
            // decrement `remaining`) so partial overlaps cannot inflate match_ratio.
            if (cell_addr >= kMapScanStartAddr
                && cell_addr <= kRamSizeBytes - cell_bytes
                && excluded[static_cast<size_t>(cell_addr)] == 0U
                && (cell_bytes == 1 || excluded[static_cast<size_t>(cell_addr + 1)] == 0U)) {
                ram_val = ReadMapCell(ram_64k, cell_addr, cell_bytes);
                cell_matched = CellMatchesValue(cell, ram_val);
            }

            --remaining;
            if (cell_matched) {
                ++matched;
                if (!cell.is_dominant) {
                    ++non_dom_matched;
                }
                if (ram_val == 0U) {
                    ++matched_zero_count;
                }
                if (r < min_r) {
                    min_r = r;
                }
                if (r > max_r) {
                    max_r = r;
                }
                if (c < min_c) {
                    min_c = c;
                }
                if (c > max_c) {
                    max_c = c;
                }
                if (static_cast<int>(ram_val) < catalog.tile_count) {
                    const int cid = catalog.tile_to_class_id[static_cast<size_t>(ram_val)];
                    if (cid >= 0 && cid < 1024) {
                        const size_t word = static_cast<size_t>(cid) >> 6U;
                        const uint64_t bit = uint64_t { 1U } << (static_cast<unsigned int>(cid) & 63U);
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

    if (max_r < min_r || max_c < min_c) {
        return std::nullopt;
    }

    const int matched_span = is_col_major ? (max_r - min_r + 1) : (max_c - min_c + 1);
    if (matched_span > stride) {
        return std::nullopt;
    }

    const double match_ratio = static_cast<double>(matched) / static_cast<double>(grid.total_valid_cells);
    const double non_dom_ratio = (grid.non_dominant_total > 0)
        ? (static_cast<double>(non_dom_matched) / static_cast<double>(grid.non_dominant_total))
        : 0.0;

    // Two-tier confidence gate: high-confidence (>= 65%) covers normal and
    // sprite-occluded screens; partial (>= 50% with >= 3 distinct classes)
    // rescues animated tiles and moving char-based actors while non-dominant
    // floors block blank-sky false positives.
    const bool is_large_tile = (catalog.tile_w >= 6 || catalog.tile_h >= 6);
    const int high_min_valid = is_large_tile ? 4 : 6;
    const int high_min_classes = (grid.distinct_grid_classes >= 4) ? 3 : 2;
    const bool passes_high = (grid.total_valid_cells >= high_min_valid)
        && (match_ratio >= 0.65)
        && (non_dom_ratio >= 0.55)
        && (distinct_matched_classes >= high_min_classes);

    const int partial_min_matched = is_large_tile ? 5 : 6;
    const bool passes_partial = (match_ratio >= 0.50)
        && (non_dom_ratio >= 0.45)
        && (matched >= partial_min_matched)
        && (distinct_matched_classes >= 3);

    if (!passes_high && !passes_partial) {
        return std::nullopt;
    }

    VerifiedViewportHit hit;
    hit.viewport_origin_addr = viewport_origin_addr;
    hit.stride = stride;
    hit.layout = layout;
    hit.cell_bytes = cell_bytes;
    hit.min_matched_r = min_r;
    hit.max_matched_r = max_r;
    hit.min_matched_c = min_c;
    hit.max_matched_c = max_c;
    hit.matched_cells = matched;
    hit.total_valid_cells = grid.total_valid_cells;
    hit.match_ratio = match_ratio;
    hit.matched_zero_count = matched_zero_count;
    hit.zero_is_not_dominant = (matched_zero_count == 0)
        || (grid.dominant_class_id < 0)
        || (catalog.tile_to_class_id[0] != grid.dominant_class_id);
    return hit;
}

// Packs `(viewport_origin_addr, stride, layout)` into a 64-bit deduplication
// key. Adds a `+0x400000` bias so negative signed origins pack cleanly into
// the low 24 bits without collisions.
[[nodiscard]] inline uint64_t PackViewportHitKey(
    int viewport_origin_addr,
    int stride,
    vchar64::vice::ViceMapLayout layout) noexcept
{
    const uint64_t biased_origin = static_cast<uint64_t>(static_cast<int64_t>(viewport_origin_addr) + 0x400000LL) & 0xFFFFFFULL;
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
    std::unordered_set<uint64_t> evaluated_keys;
    int total_verifications = 0;
};

// Tests candidate strides `[min_stride..kMaxMapStride]` and layout signs for a
// matched anchor at `anchor_addr`, running O(1) dual cross-axis probes before
// invoking Stage 4 `VerifyViewportHit`. Returns false if canceled.
[[nodiscard]] bool ProbeAnchorStridesAndVerify(
    AxisSearchState& state,
    int anchor_addr,
    int anchor_r,
    int anchor_c,
    int min_stride,
    const std::array<ProbePoint, 2>& probes,
    int probe_count,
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
            const int sign = (sign_index == 0) ? 1 : -1;
            bool probe_hit = false;
            for (int probe_index = 0; probe_index < probe_count; ++probe_index) {
                const ProbePoint& probe = probes[static_cast<size_t>(probe_index)];
                const int dr = probe.r - anchor_r;
                const int dc = probe.c - anchor_c;
                const int probe_addr = state.is_col_major
                    ? (anchor_addr + dc * stride * cell_bytes + dr * cell_bytes)
                    : (anchor_addr + sign * dr * stride * cell_bytes + dc * cell_bytes);
                if (probe_addr >= kMapScanStartAddr
                    && probe_addr <= kRamSizeBytes - cell_bytes
                    && state.excluded[static_cast<size_t>(probe_addr)] == 0U
                    && (cell_bytes == 1 || state.excluded[static_cast<size_t>(probe_addr + 1)] == 0U)
                    && probe.candidates.matches(ReadMapCell(state.ram_64k, probe_addr, cell_bytes))) {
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
            const int origin_addr = state.is_col_major
                ? (anchor_addr - anchor_c * stride * cell_bytes - anchor_r * cell_bytes)
                : (anchor_addr - sign * anchor_r * stride * cell_bytes - anchor_c * cell_bytes);
            const vchar64::vice::ViceMapLayout layout = state.is_col_major
                ? vchar64::vice::ViceMapLayout::kColumnMajor
                : ((sign > 0) ? vchar64::vice::ViceMapLayout::kRowMajor : vchar64::vice::ViceMapLayout::kRowMajorFlipY);
            const uint64_t key = PackViewportHitKey(origin_addr, stride, layout);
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
                origin_addr,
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

// Stage 3: Scans 64 KiB RAM along one layout axis (`is_col_major == false` for
// Row-Major + Flip-Y, `true` for Column-Major) using either Pass 3A contiguous
// anchors or Pass 3B gapped fallback anchors with O(1) dual cross-axis probes.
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
    std::vector<int> class_freqs(static_cast<size_t>(std::max(1, catalog.class_count)), 0);
    for (const ConstraintCell& cell : grid.cells) {
        if (!cell.candidates.empty()) {
            const int cid = catalog.tile_to_class_id[static_cast<size_t>(cell.candidates[0])];
            if (cid >= 0 && cid < catalog.class_count) {
                ++class_freqs[static_cast<size_t>(cid)];
            }
        }
    }

    AxisSearchState state {
        ram_64k,
        excluded,
        catalog,
        grid,
        is_col_major,
        cell_bytes,
        cancel_flag,
        verified_hits,
        { },
        0,
    };
    state.evaluated_keys.reserve(1024U);

    if (search_mode == AnchorSearchMode::kContiguous) {
        // Pass 3A: Contiguous 3..6-cell anchors.
        const std::vector<ContiguousAnchor> anchors = ExtractContiguousAnchors(
            grid,
            catalog,
            class_freqs,
            is_col_major);
        if (anchors.empty()) {
            return;
        }
        const int per_anchor_cap = std::max(512, kMaxVerificationsPerPass / static_cast<int>(anchors.size()));

        for (const ContiguousAnchor& anchor : anchors) {
            if (IsCanceled(cancel_flag) || state.total_verifications >= kMaxVerificationsPerPass) {
                return;
            }
            int anchor_verifications = 0;
            const int max_addr = kRamSizeBytes - anchor.length * cell_bytes;
            const int min_stride = std::max(4, anchor.length);

            for (int addr = kMapScanStartAddr; addr <= max_addr; ++addr) {
                if ((addr & 0x0FFF) == 0 && IsCanceled(cancel_flag)) {
                    return;
                }
                if (excluded[static_cast<size_t>(addr)] != 0U
                    || (cell_bytes == 2 && excluded[static_cast<size_t>(addr + 1)] != 0U)
                    || !anchor.run[0].matches(ReadMapCell(ram_64k, addr, cell_bytes))) {
                    continue;
                }
                bool run_ok = true;
                for (int k = 1; k < anchor.length; ++k) {
                    const int c_addr = addr + k * cell_bytes;
                    if (excluded[static_cast<size_t>(c_addr)] != 0U
                        || (cell_bytes == 2 && excluded[static_cast<size_t>(c_addr + 1)] != 0U)
                        || !anchor.run[static_cast<size_t>(k)].matches(ReadMapCell(ram_64k, c_addr, cell_bytes))) {
                        run_ok = false;
                        break;
                    }
                }
                if (!run_ok) {
                    continue;
                }
                if (!ProbeAnchorStridesAndVerify(
                        state,
                        addr,
                        anchor.r,
                        anchor.c,
                        min_stride,
                        anchor.probes,
                        anchor.probe_count,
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
        return;
    }

    // Pass 3B: Gapped-anchor fallback when Pass 3A yields zero hits globally
    // (rescues animated tile cycling and moving char-based actors).
    const size_t initial_hits = verified_hits.size();
    const std::vector<GappedAnchor> gapped_anchors = ExtractGappedAnchors(
        grid,
        catalog,
        class_freqs,
        is_col_major,
        12U);
    if (gapped_anchors.empty()) {
        return;
    }
    const int per_anchor_cap = std::max(256, kMaxVerificationsPerPass / static_cast<int>(gapped_anchors.size()));

    for (size_t gapped_index = 0U; gapped_index < gapped_anchors.size(); ++gapped_index) {
        // Stop after wave 1 (6 anchors) if this axis already found verified hits.
        if (gapped_index == 6U && verified_hits.size() > initial_hits) {
            break;
        }
        if (IsCanceled(cancel_flag) || state.total_verifications >= kMaxVerificationsPerPass) {
            return;
        }
        const GappedAnchor& anchor = gapped_anchors[gapped_index];
        int anchor_verifications = 0;
        const int max_addr = kRamSizeBytes - (anchor.gap + 1) * cell_bytes;
        const int min_stride = std::max(4, anchor.gap + 1);

        for (int addr = kMapScanStartAddr; addr <= max_addr; ++addr) {
            if ((addr & 0x0FFF) == 0 && IsCanceled(cancel_flag)) {
                return;
            }
            if (excluded[static_cast<size_t>(addr)] != 0U
                || (cell_bytes == 2 && excluded[static_cast<size_t>(addr + 1)] != 0U)
                || !anchor.cand1.matches(ReadMapCell(ram_64k, addr, cell_bytes))) {
                continue;
            }
            const int addr2 = addr + anchor.gap * cell_bytes;
            if (excluded[static_cast<size_t>(addr2)] != 0U
                || (cell_bytes == 2 && excluded[static_cast<size_t>(addr2 + 1)] != 0U)
                || !anchor.cand2.matches(ReadMapCell(ram_64k, addr2, cell_bytes))) {
                continue;
            }
            if (!ProbeAnchorStridesAndVerify(
                    state,
                    addr,
                    anchor.r1,
                    anchor.c1,
                    min_stride,
                    anchor.probes,
                    anchor.probe_count,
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

// Evaluates horizontal visual seam similarity between two flat-catalog tiles.
// Returns `{similarity_sum, compared_edge_count}` over non-empty glyph borders.
[[nodiscard]] std::pair<int, int> FlatTileHorizontalSeam(
    const ScreenAnchoredTileCatalog& catalog,
    int left_tile,
    int right_tile,
    const vchar64::vice::CharsetSeamLuts& seam_luts) noexcept
{
    const int tile_width = catalog.tile_w;
    const int tile_height = catalog.tile_h;
    const int tile_area = catalog.tile_area;
    int sum = 0;
    int count = 0;
    for (int y = 0; y < tile_height; ++y) {
        const uint8_t left_char = catalog.flat_tiles[static_cast<size_t>(left_tile * tile_area + y * tile_width + (tile_width - 1))];
        const uint8_t right_char = catalog.flat_tiles[static_cast<size_t>(right_tile * tile_area + y * tile_width)];
        const int8_t similarity = seam_luts.hSeam[static_cast<size_t>(left_char) * 256U + static_cast<size_t>(right_char)];
        if (similarity >= 0) {
            sum += static_cast<int>(similarity);
            ++count;
        }
    }
    return { sum, count };
}

// Evaluates vertical visual seam similarity between two flat-catalog tiles.
// Returns `{similarity_sum, compared_edge_count}` over non-empty glyph borders.
[[nodiscard]] std::pair<int, int> FlatTileVerticalSeam(
    const ScreenAnchoredTileCatalog& catalog,
    int top_tile,
    int bottom_tile,
    const vchar64::vice::CharsetSeamLuts& seam_luts) noexcept
{
    const int tile_width = catalog.tile_w;
    const int tile_height = catalog.tile_h;
    const int tile_area = catalog.tile_area;
    int sum = 0;
    int count = 0;
    for (int x = 0; x < tile_width; ++x) {
        const uint8_t top_char = catalog.flat_tiles[static_cast<size_t>(top_tile * tile_area + (tile_height - 1) * tile_width + x)];
        const uint8_t bottom_char = catalog.flat_tiles[static_cast<size_t>(bottom_tile * tile_area + x)];
        const int8_t similarity = seam_luts.vSeam[static_cast<size_t>(top_char) * 256U + static_cast<size_t>(bottom_char)];
        if (similarity >= 0) {
            sum += static_cast<int>(similarity);
            ++count;
        }
    }
    return { sum, count };
}

// Validity and all-zero classification for one map strip in Stage 5.
struct StripCheckResult {
    bool valid = false;
    bool all_zero = true;
};

// Checks whether a single `stride`-cell map strip at `addr` is valid, in-bounds,
// unexcluded, not in a 6502 code page (when `check_code_pages` is true), and
// whether all of its cells are zero.
[[nodiscard]] StripCheckResult CheckMapStripValid(
    const uint8_t* ram_64k,
    int addr,
    int stride,
    int cell_bytes,
    int tile_count,
    const std::vector<uint8_t>& excluded,
    const std::array<uint8_t, 256>& code_pages,
    bool check_code_pages) noexcept
{
    const int strip_bytes = stride * cell_bytes;
    if (addr < 0x0400 || addr + strip_bytes > kRamSizeBytes) {
        return StripCheckResult { false, false };
    }
    bool all_zero = true;
    for (int k = 0; k < stride; ++k) {
        const int c_addr = addr + k * cell_bytes;
        if (excluded[static_cast<size_t>(c_addr)] != 0U
            || (cell_bytes == 2 && excluded[static_cast<size_t>(c_addr + 1)] != 0U)) {
            return StripCheckResult { false, false };
        }
        if (check_code_pages) {
            if (code_pages[static_cast<size_t>(c_addr >> 8)] != 0U
                || (cell_bytes == 2 && code_pages[static_cast<size_t>((c_addr + 1) >> 8)] != 0U)) {
                return StripCheckResult { false, false };
            }
        }
        const uint16_t val = ReadMapCell(ram_64k, c_addr, cell_bytes);
        if (static_cast<int>(val) >= tile_count) {
            return StripCheckResult { false, false };
        }
        if (val != 0U) {
            all_zero = false;
        }
    }
    return StripCheckResult { true, all_zero };
}

// Returns true when the single cell at `addr` is out of bounds, excluded, in a
// 6502 code page, or holds a tile index `>= tile_count`.
[[nodiscard]] bool IsHardInvalidCell(
    const uint8_t* ram_64k,
    int addr,
    int cell_bytes,
    int tile_count,
    const std::vector<uint8_t>& excluded,
    const std::array<uint8_t, 256>& code_pages) noexcept
{
    if (addr < 0x0400 || addr + cell_bytes > kRamSizeBytes) {
        return true;
    }
    if (excluded[static_cast<size_t>(addr)] != 0U
        || (cell_bytes == 2 && excluded[static_cast<size_t>(addr + 1)] != 0U)) {
        return true;
    }
    if (code_pages[static_cast<size_t>(addr >> 8)] != 0U
        || (cell_bytes == 2 && code_pages[static_cast<size_t>((addr + 1) >> 8)] != 0U)) {
        return true;
    }
    return static_cast<int>(ReadMapCell(ram_64k, addr, cell_bytes)) >= tile_count;
}

// Expands outward from `start_addr` in whole-strip `step_bytes` increments
// (`-strip_bytes` backward or `+strip_bytes` forward), stopping on invalid
// strips and rewinding trailing runs of all-zero padding strips. Returns the
// number of valid strips added after any zero-padding rewind.
[[nodiscard]] int ExpandValidStrips(
    const uint8_t* ram_64k,
    int start_addr,
    int step_bytes,
    int stride,
    int cell_bytes,
    int tile_count,
    const std::vector<uint8_t>& excluded,
    const std::array<uint8_t, 256>& code_pages,
    int max_strips,
    int zero_strip_threshold,
    bool allow_interior_zero_bridge) noexcept
{
    int expanded_strips = 0;
    int zero_run = 0;
    int current_addr = start_addr;
    while (expanded_strips < max_strips) {
        const StripCheckResult strip_check = CheckMapStripValid(
            ram_64k,
            current_addr,
            stride,
            cell_bytes,
            tile_count,
            excluded,
            code_pages,
            /*check_code_pages=*/true);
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
        current_addr += step_bytes;
    }
    if (zero_run >= zero_strip_threshold) {
        expanded_strips -= zero_run;
    }
    return expanded_strips;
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

    const std::vector<std::pair<int, int>> code_ranges = vchar64::vice::CollectBaselineCodeRanges(ram_64k);
    std::array<uint8_t, 256> code_pages { };
    for (const std::pair<int, int>& range : code_ranges) {
        const int page = range.first / 256;
        if (page >= 0 && page < 256) {
            code_pages[static_cast<size_t>(page)] = 1U;
        }
    }

    bool any_multi_cam = false;
    for (const VerifiedViewportHit& hit : hits) {
        const bool is_col_major = (hit.layout == vchar64::vice::ViceMapLayout::kColumnMajor);
        const int matched_span = is_col_major
            ? (hit.max_matched_r - hit.min_matched_r + 1)
            : (hit.max_matched_c - hit.min_matched_c + 1);
        if (hit.stride - matched_span > 0) {
            any_multi_cam = true;
            break;
        }
    }

    std::unique_ptr<vchar64::vice::CharsetSeamLuts> seam_luts;
    if (any_multi_cam) {
        const State::CharsetBuffer charset_bytes = vchar64::vice::RipCharsetBytes(ram_64k, active_config);
        const bool is_multicolor = (active_config.characterMode
            == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        seam_luts = vchar64::vice::BuildCharsetSeamLuts(charset_bytes.data(), is_multicolor);
    }

    std::vector<vchar64::vice::MapDiscovery> expanded_maps;
    expanded_maps.reserve(hits.size());

    for (const VerifiedViewportHit& hit : hits) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        const bool is_col_major = (hit.layout == vchar64::vice::ViceMapLayout::kColumnMajor);
        const int stride = hit.stride;
        const int cell_bytes = hit.cell_bytes;
        const int strip_bytes = stride * cell_bytes;
        const int matched_span = is_col_major
            ? (hit.max_matched_r - hit.min_matched_r + 1)
            : (hit.max_matched_c - hit.min_matched_c + 1);
        const int max_cam = stride - matched_span;
        if (max_cam < 0) {
            continue;
        }

        int low_ram_strip_base = 0;
        int high_ram_strip_base = 0;
        int viewport_strips = 0;
        if (is_col_major) {
            low_ram_strip_base = hit.viewport_origin_addr + hit.min_matched_c * strip_bytes + hit.min_matched_r * cell_bytes;
            high_ram_strip_base = hit.viewport_origin_addr + hit.max_matched_c * strip_bytes + hit.min_matched_r * cell_bytes;
            viewport_strips = hit.max_matched_c - hit.min_matched_c + 1;
        } else {
            const int sign = (hit.layout == vchar64::vice::ViceMapLayout::kRowMajorFlipY) ? -1 : 1;
            const int addr_min_r = hit.viewport_origin_addr + sign * hit.min_matched_r * strip_bytes + hit.min_matched_c * cell_bytes;
            const int addr_max_r = hit.viewport_origin_addr + sign * hit.max_matched_r * strip_bytes + hit.min_matched_c * cell_bytes;
            low_ram_strip_base = std::min(addr_min_r, addr_max_r);
            high_ram_strip_base = std::max(addr_min_r, addr_max_r);
            viewport_strips = hit.max_matched_r - hit.min_matched_r + 1;
        }
        // Reject hits whose bounding-box strip range falls outside searchable
        // RAM; this guarantees `band_start >= 0x0400` and `band_end <= 65536`
        // before all Stage 5 residue seam reads.
        if (low_ram_strip_base < kMapScanStartAddr
            || high_ram_strip_base > kRamSizeBytes - matched_span * cell_bytes) {
            continue;
        }

        // Precompute O(1)-per-cam wrap-seam residue table over up to 64 sampled
        // strips inside the contiguous valid band around `low_ram_strip_base`.
        std::vector<int> residue_sum;
        std::vector<int> residue_count;
        int total_seam_sum = 0;
        int total_seam_count = 0;
        if (max_cam > 0 && seam_luts != nullptr) {
            residue_sum.assign(static_cast<size_t>(stride), 0);
            residue_count.assign(static_cast<size_t>(stride), 0);

            const int ref_addr = low_ram_strip_base;
            const int max_band_bytes = 64 * strip_bytes;
            int band_start = ref_addr;
            int zero_run_bytes = 0;
            while (band_start - cell_bytes >= 0x0400 && (ref_addr - (band_start - cell_bytes)) <= max_band_bytes) {
                const int next_a = band_start - cell_bytes;
                if (IsHardInvalidCell(ram_64k, next_a, cell_bytes, catalog.tile_count, excluded, code_pages)) {
                    break;
                }
                if (ReadMapCell(ram_64k, next_a, cell_bytes) == 0U) {
                    zero_run_bytes += cell_bytes;
                    if (zero_run_bytes >= 32) {
                        band_start += zero_run_bytes - cell_bytes;
                        break;
                    }
                } else {
                    zero_run_bytes = 0;
                }
                band_start = next_a;
            }

            int band_end = high_ram_strip_base + matched_span * cell_bytes;
            zero_run_bytes = 0;
            while (band_end + cell_bytes <= kRamSizeBytes && (band_end - ref_addr) <= max_band_bytes) {
                if (IsHardInvalidCell(ram_64k, band_end, cell_bytes, catalog.tile_count, excluded, code_pages)) {
                    break;
                }
                if (ReadMapCell(ram_64k, band_end, cell_bytes) == 0U) {
                    zero_run_bytes += cell_bytes;
                    if (zero_run_bytes >= 32) {
                        band_end -= (zero_run_bytes - cell_bytes);
                        break;
                    }
                } else {
                    zero_run_bytes = 0;
                }
                band_end += cell_bytes;
            }

            const int total_band_strips = (band_end - band_start + strip_bytes - 1) / strip_bytes;
            const int step_strips = std::max(1, total_band_strips / 64);
            for (int s = 0; s < total_band_strips; s += step_strips) {
                for (int k = 0; k < stride; ++k) {
                    const int a_addr = band_start + s * strip_bytes + k * cell_bytes;
                    const int b_addr = a_addr + cell_bytes;
                    if (b_addr + cell_bytes > band_end) {
                        break;
                    }
                    const int t_a = static_cast<int>(ReadMapCell(ram_64k, a_addr, cell_bytes));
                    const int t_b = static_cast<int>(ReadMapCell(ram_64k, b_addr, cell_bytes));
                    if (t_a >= catalog.tile_count || t_b >= catalog.tile_count || t_a == t_b) {
                        continue;
                    }
                    const std::pair<int, int> seam = is_col_major
                        ? FlatTileVerticalSeam(catalog, t_a, t_b, *seam_luts)
                        : FlatTileHorizontalSeam(catalog, t_a, t_b, *seam_luts);
                    if (seam.second > 0) {
                        const int delta_cells = (a_addr - ref_addr) / cell_bytes;
                        const int mod_raw = delta_cells % stride;
                        const int residue = (mod_raw < 0) ? (mod_raw + stride) : mod_raw;
                        residue_sum[static_cast<size_t>(residue)] += seam.first;
                        residue_count[static_cast<size_t>(residue)] += seam.second;
                        total_seam_sum += seam.first;
                        total_seam_count += seam.second;
                    }
                }
            }
        }

        const int zero_strip_threshold = std::max(1, (32 + strip_bytes - 1) / strip_bytes);
        constexpr int kMaxPrimaryDim = 1024;

        struct EvaluatedCam {
            bool valid = false;
            bool viewport_clean = false;
            int start_addr = 0;
            int total_strips = 0;
            double score = -1e9;
        };
        EvaluatedCam best_clean;
        EvaluatedCam best_any;

        for (int cam = 0; cam <= max_cam; ++cam) {
            const int vp_start = low_ram_strip_base - cam * cell_bytes;
            const int vp_end_strip = high_ram_strip_base - cam * cell_bytes;
            if (vp_start < 0x0400 || vp_end_strip + strip_bytes > kRamSizeBytes) {
                continue;
            }

            // Check whether every strip in the verified viewport band stays within
            // valid tile bounds and unexcluded RAM (code pages exempt inside viewport).
            bool viewport_clean = true;
            for (int strip_addr = vp_start; strip_addr <= vp_end_strip; strip_addr += strip_bytes) {
                const StripCheckResult chk = CheckMapStripValid(
                    ram_64k,
                    strip_addr,
                    stride,
                    cell_bytes,
                    catalog.tile_count,
                    excluded,
                    code_pages,
                    /*check_code_pages=*/false);
                if (!chk.valid) {
                    viewport_clean = false;
                    break;
                }
            }

            // Expand backward and forward in whole-stride steps.
            // When tile 0 is an active viewport background (>= 10% of matched
            // cells) and the tileset has a real ceiling (< 256), allow bridging
            // interior empty-space runs (e.g. SEUCK) and rewind only leading or
            // trailing zero-padding left at the final boundary.
            const bool allow_interior_zero_bridge = (catalog.tile_count < 256)
                && (hit.matched_zero_count * 10 >= hit.matched_cells);
            const int back_strips = ExpandValidStrips(
                ram_64k,
                vp_start - strip_bytes,
                -strip_bytes,
                stride,
                cell_bytes,
                catalog.tile_count,
                excluded,
                code_pages,
                kMaxPrimaryDim - viewport_strips,
                zero_strip_threshold,
                allow_interior_zero_bridge);
            const int forward_strips = ExpandValidStrips(
                ram_64k,
                vp_end_strip + strip_bytes,
                strip_bytes,
                stride,
                cell_bytes,
                catalog.tile_count,
                excluded,
                code_pages,
                kMaxPrimaryDim - viewport_strips - back_strips,
                zero_strip_threshold,
                allow_interior_zero_bridge);

            const int start_addr = vp_start - back_strips * strip_bytes;
            const int total_strips = viewport_strips + back_strips + forward_strips;
            const int end_addr = start_addr + total_strips * strip_bytes;
            if (start_addr < 0x0400 || end_addr > kRamSizeBytes || total_strips < 2) {
                continue;
            }

            double cam_score = 0.0;
            const int prev_cell = start_addr - cell_bytes;
            const int next_cell = end_addr;
            const bool prev_hard = IsHardInvalidCell(ram_64k, prev_cell, cell_bytes, catalog.tile_count, excluded, code_pages);
            const bool next_hard = IsHardInvalidCell(ram_64k, next_cell, cell_bytes, catalog.tile_count, excluded, code_pages);

            // 1. Hard boundary cleanliness.
            if (prev_hard) {
                cam_score += 0.50;
            }
            if (next_hard) {
                cam_score += 0.50;
            }

            // 2. Zero-padding cleanliness (only when tile 0 is absent or non-dominant).
            if (hit.zero_is_not_dominant) {
                const uint16_t first_cell_val = ReadMapCell(ram_64k, start_addr, cell_bytes);
                const uint16_t last_cell_val = ReadMapCell(ram_64k, end_addr - cell_bytes, cell_bytes);
                if (!prev_hard && prev_cell >= 0x0400 && ReadMapCell(ram_64k, prev_cell, cell_bytes) == 0U) {
                    cam_score += (first_cell_val != 0U) ? 0.35 : -0.25;
                } else if (first_cell_val == 0U && prev_hard) {
                    cam_score -= 0.15;
                }
                if (!next_hard && next_cell <= kRamSizeBytes - cell_bytes && ReadMapCell(ram_64k, next_cell, cell_bytes) == 0U) {
                    cam_score += (last_cell_val != 0U) ? 0.35 : -0.25;
                } else if (last_cell_val == 0U && next_hard) {
                    cam_score -= 0.15;
                }

                // Penalize an all-zero leading or trailing strip left over against a hard stop.
                const StripCheckResult first_strip = CheckMapStripValid(
                    ram_64k, start_addr, stride, cell_bytes, catalog.tile_count, excluded, code_pages, false);
                const StripCheckResult last_strip = CheckMapStripValid(
                    ram_64k, end_addr - strip_bytes, stride, cell_bytes, catalog.tile_count, excluded, code_pages, false);
                if (first_strip.all_zero) {
                    cam_score -= 0.30;
                }
                if (last_strip.all_zero) {
                    cam_score -= 0.30;
                }
            }

            // 3. Visual wrap-seam discontinuity in O(1) from pre-aggregated residues.
            // Residue `wrap_m` locates the seam between cell `stride - 1` of one
            // strip and cell `0` of the next strip for camera offset `cam`.
            if (max_cam > 0 && !residue_count.empty()) {
                const int wrap_m = (stride - 1 - cam) % stride;
                const int wrap_count = residue_count[static_cast<size_t>(wrap_m)];
                const int interior_count = total_seam_count - wrap_count;
                if (wrap_count >= 4 && interior_count >= 8) {
                    const double wrap_avg = static_cast<double>(residue_sum[static_cast<size_t>(wrap_m)])
                        / (100.0 * static_cast<double>(wrap_count));
                    const double interior_avg = static_cast<double>(total_seam_sum - residue_sum[static_cast<size_t>(wrap_m)])
                        / (100.0 * static_cast<double>(interior_count));
                    cam_score += 1.20 * (interior_avg - wrap_avg);
                }
            }

            // 4. Alignment tie-breaker.
            if ((start_addr & 0xFF) == 0) {
                cam_score += 0.04;
            } else if ((start_addr & 0x0F) == 0) {
                cam_score += 0.02;
            }

            if (viewport_clean && (!best_clean.valid || cam_score > best_clean.score)) {
                best_clean = EvaluatedCam { true, true, start_addr, total_strips, cam_score };
            }
            if (!best_any.valid || cam_score > best_any.score) {
                best_any = EvaluatedCam { true, viewport_clean, start_addr, total_strips, cam_score };
            }
        }

        const EvaluatedCam& chosen = best_clean.valid ? best_clean : best_any;
        if (!chosen.valid) {
            continue;
        }

        const int map_w = is_col_major ? chosen.total_strips : stride;
        const int map_h = is_col_major ? stride : chosen.total_strips;
        const int total_cells = map_w * map_h;
        const int byte_len = total_cells * cell_bytes;

        std::vector<uint8_t> seen_tiles(static_cast<size_t>(catalog.tile_count), 0U);
        int distinct_values = 0;
        for (int i = 0; i < total_cells; ++i) {
            const uint16_t val = ReadMapCell(ram_64k, chosen.start_addr + i * cell_bytes, cell_bytes);
            if (static_cast<int>(val) < catalog.tile_count && seen_tiles[static_cast<size_t>(val)] == 0U) {
                seen_tiles[static_cast<size_t>(val)] = 1U;
                ++distinct_values;
            }
        }

        vchar64::vice::MapDiscovery discovery;
        discovery.address = static_cast<uint16_t>(chosen.start_addr);
        discovery.width = map_w;
        discovery.height = map_h;
        discovery.byteLength = byte_len;
        discovery.distinctValues = distinct_values;
        discovery.maxTileIndexUsed = catalog.tile_count - 1;
        discovery.suggestedLayout = hit.layout;
        discovery.layoutInferred = true;
        discovery.matchedLiveScreen = true;
        discovery.is16BitLE = (cell_bytes == 2);
        discovery.screenMatchRatio = hit.match_ratio;

        double score = 20.0 + 4.0 * hit.match_ratio + std::log2(static_cast<double>(std::max(1, byte_len)));
        // Demote 40x25 double-buffer copies of Screen RAM so true larger world
        // maps rank ahead of mirror buffers.
        if (active_config.tilesetMode == vchar64::vice::ViceTilesetMode::kStandard1x1
            && !discovery.is16BitLE
            && discovery.width == kScreenWidth
            && discovery.height == kScreenHeight
            && (chosen.start_addr + kScreenBytes) <= kRamSizeBytes) {
            int mirror_matches = 0;
            for (int i = 0; i < kScreenBytes; ++i) {
                const uint8_t raw_byte = ram_64k[static_cast<size_t>(chosen.start_addr + i)];
                const uint8_t map_byte = catalog.mask_screen_ecm ? static_cast<uint8_t>(raw_byte & 0x3FU) : raw_byte;
                if (map_byte == screen_chars[static_cast<size_t>(i)]) {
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
    const std::optional<ScreenAnchoredTileCatalog> catalog_opt = BuildScreenAnchoredTileCatalog(
        ram_64k,
        active_config,
        force_mask_screen_ecm,
        standard_1x1_tile_count);
    if (!catalog_opt.has_value() || IsCanceled(cancel_flag)) {
        return { };
    }
    const ScreenAnchoredTileCatalog& catalog = *catalog_opt;

    std::array<uint8_t, kScreenBytes> screen_chars { };
    const int screen_base = static_cast<int>(active_config.screenRamAddress);
    for (int i = 0; i < kScreenBytes; ++i) {
        const uint8_t raw = ReadRam(ram_64k, screen_base + i);
        screen_chars[static_cast<size_t>(i)] = catalog.mask_screen_ecm ? static_cast<uint8_t>(raw & 0x3FU) : raw;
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

// Evaluates a single candidate RAM tile table window `[addr, addr + size)`
// using precomputed visual pixel-seam LUTs.
struct EvaluatedDormantTable {
    vchar64::vice::TilesetDiscovery discovery;
    bool valid = false;
};

[[nodiscard]] EvaluatedDormantTable EvaluateDormantTileWindow(
    const uint8_t* ram_64k,
    int address,
    uint16_t charset_address,
    int tile_width,
    int tile_height,
    int tile_count,
    vchar64::vice::ViceTileLayout layout,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    const vchar64::vice::MapDiscovery* paired_map) noexcept
{
    EvaluatedDormantTable result;
    const int tile_area = tile_width * tile_height;
    const int table_bytes = tile_count * tile_area;
    if (address < 0 || table_bytes < 64 || (address + table_bytes) > kRamSizeBytes) {
        return result;
    }

    // Verify non-empty glyph coverage and distinct character diversity.
    std::array<uint8_t, 256> seen_chars { };
    int distinct_chars = 0;
    int non_empty_bytes = 0;
    for (int i = 0; i < table_bytes; ++i) {
        const uint8_t ch = ram_64k[address + i];
        if (seen_chars[ch] == 0U) {
            seen_chars[ch] = 1U;
            ++distinct_chars;
        }
        if (seam_luts.nonEmptyGlyph[ch]) {
            ++non_empty_bytes;
        }
    }
    const double coverage = static_cast<double>(non_empty_bytes) / static_cast<double>(table_bytes);
    if (coverage < 0.70 || distinct_chars < 12) {
        return result;
    }

    // Sample up to 64 tiles for vertical intra-vs-inter-tile seam periodicity
    // and horizontal intra-tile seam continuity.
    const int sample_tiles = std::min(tile_count, 64);
    int v_intra_sum = 0;
    int v_intra_count = 0;
    int v_inter_sum = 0;
    int v_inter_count = 0;
    int h_intra_sum = 0;
    int h_intra_count = 0;

    for (int t = 0; t < sample_tiles; ++t) {
        for (int y = 0; y < tile_height; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const uint8_t cur_char = ReadTileCharFromRam(
                    ram_64k,
                    address,
                    t,
                    x,
                    y,
                    tile_width,
                    tile_height,
                    tile_count,
                    layout);

                if (y + 1 < tile_height) {
                    const uint8_t below_char = ReadTileCharFromRam(
                        ram_64k,
                        address,
                        t,
                        x,
                        y + 1,
                        tile_width,
                        tile_height,
                        tile_count,
                        layout);
                    const int8_t sim = seam_luts.vSeam[static_cast<size_t>(cur_char) * 256U + below_char];
                    if (sim >= 0) {
                        v_intra_sum += static_cast<int>(sim);
                        ++v_intra_count;
                    }
                } else if (t + 1 < sample_tiles) {
                    const uint8_t next_tile_top = ReadTileCharFromRam(
                        ram_64k,
                        address,
                        t + 1,
                        x,
                        0,
                        tile_width,
                        tile_height,
                        tile_count,
                        layout);
                    const int8_t sim = seam_luts.vSeam[static_cast<size_t>(cur_char) * 256U + next_tile_top];
                    if (sim >= 0) {
                        v_inter_sum += static_cast<int>(sim);
                        ++v_inter_count;
                    }
                }

                if (x + 1 < tile_width) {
                    const uint8_t right_char = ReadTileCharFromRam(
                        ram_64k,
                        address,
                        t,
                        x + 1,
                        y,
                        tile_width,
                        tile_height,
                        tile_count,
                        layout);
                    const int8_t sim = seam_luts.hSeam[static_cast<size_t>(cur_char) * 256U + right_char];
                    if (sim >= 0) {
                        h_intra_sum += static_cast<int>(sim);
                        ++h_intra_count;
                    }
                }
            }
        }
    }

    if (v_intra_count < 16 || v_inter_count < 8) {
        return result;
    }

    const double v_intra = static_cast<double>(v_intra_sum) / (100.0 * static_cast<double>(v_intra_count));
    const double v_inter = static_cast<double>(v_inter_sum) / (100.0 * static_cast<double>(v_inter_count));
    const double v_gap = v_intra - v_inter;
    const double h_intra = (h_intra_count >= 16)
        ? (static_cast<double>(h_intra_sum) / (100.0 * static_cast<double>(h_intra_count)))
        : 0.0;

    if (v_intra < 0.44 || v_gap < 0.020) {
        return result;
    }

    double map_coherence = 0.0;
    if (paired_map != nullptr) {
        map_coherence = ScoreTileTableMapCoherence(
            ram_64k,
            address,
            tile_width,
            tile_height,
            tile_count,
            layout,
            *paired_map,
            seam_luts);
    }

    const double size_weight = std::log2(static_cast<double>(std::max(64, table_bytes))) / 12.0;
    const bool touches_ram_top = (address + table_bytes) == kRamSizeBytes;
    const bool page_aligned = (address & 0xFF) == 0;
    const double boundary_bonus = (touches_ram_top ? 0.08 : 0.0) + (page_aligned ? 0.03 : 0.0);

    const double score = size_weight
        * (0.45 * v_intra + 1.40 * v_gap + 0.30 * h_intra + 0.90 * map_coherence + boundary_bonus);

    result.valid = true;
    result.discovery.sourceKind = vchar64::vice::TilesetSourceKind::kRamTileTable;
    result.discovery.address = static_cast<uint16_t>(address);
    result.discovery.charsetAddress = charset_address;
    result.discovery.tileSize = QSize(tile_width, tile_height);
    result.discovery.tileCount = tile_count;
    result.discovery.layout = layout;
    result.discovery.score = score;
    result.discovery.seamGap = v_gap;
    result.discovery.mapCoherence = map_coherence;
    return result;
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
                const uint16_t lpix = static_cast<uint16_t>((row_byte >> 6U) & 0x03U);
                const uint16_t rpix = static_cast<uint16_t>(row_byte & 0x03U);
                left_packed = static_cast<uint16_t>(left_packed | (lpix << (row * 2U)));
                right_packed = static_cast<uint16_t>(right_packed | (rpix << (row * 2U)));
            } else {
                const uint16_t lbit = static_cast<uint16_t>((row_byte >> 7U) & 0x01U);
                const uint16_t rbit = static_cast<uint16_t>(row_byte & 0x01U);
                left_packed = static_cast<uint16_t>(left_packed | (lbit << row));
                right_packed = static_cast<uint16_t>(right_packed | (rbit << row));
            }
        }
        luts->nonEmptyGlyph[glyph] = any_non_zero;
        top_row[glyph] = glyph_bytes[0];
        bottom_row[glyph] = glyph_bytes[7];
        left_edge[glyph] = left_packed;
        right_edge[glyph] = right_packed;
    }

    for (size_t a = 0U; a < 256U; ++a) {
        const uint8_t b_row = bottom_row[a];
        const uint16_t r_col = right_edge[a];
        const size_t row_offset = a * 256U;
        for (size_t b = 0U; b < 256U; ++b) {
            const uint8_t t_row = top_row[b];
            if (b_row != 0U || t_row != 0U) {
                const uint8_t diff = static_cast<uint8_t>(b_row ^ t_row);
                if (is_multicolor) {
                    const uint8_t pair_diff = static_cast<uint8_t>((diff | (diff >> 1U)) & 0x55U);
                    const int matches = 4 - std::popcount(pair_diff);
                    luts->vSeam[row_offset + b] = static_cast<int8_t>(matches * 25);
                } else {
                    const int matches = 8 - std::popcount(diff);
                    luts->vSeam[row_offset + b] = static_cast<int8_t>((matches * 100) / 8);
                }
            }

            const uint16_t l_col = left_edge[b];
            if (r_col != 0U || l_col != 0U) {
                const uint16_t diff = static_cast<uint16_t>(r_col ^ l_col);
                if (is_multicolor) {
                    const uint16_t pair_diff = static_cast<uint16_t>((diff | (diff >> 1U)) & 0x5555U);
                    const int matches = 8 - std::popcount(pair_diff);
                    luts->hSeam[row_offset + b] = static_cast<int8_t>((matches * 100) / 8);
                } else {
                    const int matches = 8 - std::popcount(diff);
                    luts->hSeam[row_offset + b] = static_cast<int8_t>((matches * 100) / 8);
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
            if ((byte_value == 0xA9U || byte_value == 0xA2U || byte_value == 0xA0U)
                && (page_data[offset + 2] == 0x8DU || page_data[offset + 2] == 0x8EU
                    || page_data[offset + 2] == 0x8CU || page_data[offset + 2] == 0x85U
                    || page_data[offset + 2] == 0x86U || page_data[offset + 2] == 0x84U)) {
                ++code_patterns;
            } else if (byte_value == 0x20U || byte_value == 0x4CU) {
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
    bool search_reverse_maps)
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
    all_excludes.emplace_back(static_cast<int>(screen_ram_address), 1024);
    const std::vector<uint8_t> excluded = BuildExclusionMask(all_excludes);

    struct BestScreenDecomposition {
        bool valid = false;
        int tile_w = 2;
        int tile_h = 2;
        int offset_y = 0;
        double score = 0.0;
        double reuse_ratio = 0.0;
        bool is_formulaic = false;
        bool is_native_formulaic = false;
        State::TileLayoutMode formulaic_layout = State::TILE_LAYOUT_FORMULA;
        int formulaic_interleaved = 1;
        std::vector<std::vector<uint8_t>> unique_blocks;
        std::vector<std::vector<uint8_t>> top_non_const_blocks;
        std::vector<uint16_t> map_cells;
        std::vector<uint8_t> map_colors;
        QSize map_size;
    };
    BestScreenDecomposition best_screen;

    for (const auto& [tile_w, tile_h] : kLiveScreenTileSizes) {
        if (IsCanceled(cancel_flag)) {
            output.canceled = true;
            return output;
        }
        const int cols = kScreenWidth / tile_w;
        const int tile_area = tile_w * tile_h;
        const int max_linear_tiles = std::max(1, char_budget / tile_area);
        const int max_interleaved = std::clamp(max_linear_tiles, 1, State::kMaxInterleaved);

        for (int offset_y = 0; offset_y <= std::min(4, tile_h); ++offset_y) {
            const int rows = (kScreenHeight - offset_y) / tile_h;
            if (cols < 4 || rows < 4) {
                continue;
            }
            const int total_cells = cols * rows;

            std::map<std::vector<uint8_t>, int> block_counts;
            std::vector<std::vector<uint8_t>> ordered_unique;
            std::map<std::vector<uint8_t>, uint16_t> block_to_id;
            std::vector<uint16_t> map_cells(static_cast<size_t>(total_cells), 0U);
            std::vector<uint8_t> map_colors(static_cast<size_t>(total_cells), State::TILE_COLORS_DEFAULT);
            std::vector<uint8_t> top_left_chars(static_cast<size_t>(total_cells), 0U);

            int non_const_instances = 0;
            for (int r = 0; r < rows; ++r) {
                for (int c = 0; c < cols; ++c) {
                    std::vector<uint8_t> block(static_cast<size_t>(tile_area), 0U);
                    bool all_same = true;
                    uint8_t first_char = 0U;
                    uint8_t cell_color = State::TILE_COLORS_DEFAULT;
                    for (int sy = 0; sy < tile_h; ++sy) {
                        for (int sx = 0; sx < tile_w; ++sx) {
                            const int screen_index = (offset_y + r * tile_h + sy) * kScreenWidth + (c * tile_w + sx);
                            const uint8_t raw_ch = ReadRam(ram_64k, static_cast<int>(screen_ram_address) + screen_index);
                            const uint8_t ch = is_ecm ? static_cast<uint8_t>(raw_ch & 0x3FU) : raw_ch;
                            if (sy == 0 && sx == 0) {
                                first_char = ch;
                                if (color_ram_1024 != nullptr && screen_index < kScreenBytes) {
                                    cell_color = static_cast<uint8_t>(color_ram_1024[screen_index] & 0x0FU);
                                }
                            } else if (ch != first_char) {
                                all_same = false;
                            }
                            block[static_cast<size_t>(sy * tile_w + sx)] = ch;
                        }
                    }

                    if (!all_same) {
                        ++non_const_instances;
                        ++block_counts[block];
                    }
                    auto [it, inserted] = block_to_id.try_emplace(block, static_cast<uint16_t>(ordered_unique.size()));
                    if (inserted) {
                        ordered_unique.push_back(block);
                    }
                    const size_t cell_idx = static_cast<size_t>(r * cols + c);
                    map_cells[cell_idx] = it->second;
                    map_colors[cell_idx] = cell_color;
                    top_left_chars[cell_idx] = first_char;
                }
            }

            const int unique_non_const = static_cast<int>(block_counts.size());
            const int unique_total = static_cast<int>(ordered_unique.size());
            if (unique_non_const < 3 || unique_total > 128 || non_const_instances < total_cells / 4) {
                continue;
            }

            const double reuse_ratio = static_cast<double>(non_const_instances)
                / static_cast<double>(unique_non_const);

            // Evaluate native VChar64 Formulaic layouts:
            // 1) Linear (interleaved = 1, base aligned to tile_area)
            // 2) Interleaved (interleaved = S in 2..max_interleaved)
            // 3) 2D Charset Sheet (row stride = 16 or 32)
            int linear_matches = 0;
            int sheet16_matches = 0;
            int sheet32_matches = 0;
            std::array<int, 256> interleaved_votes { };

            for (const auto& [blk, count] : block_counts) {
                (void)count;
                const int base_char = static_cast<int>(blk[0]);

                // Linear check.
                if ((base_char % tile_area) == 0 && (base_char + tile_area) <= char_budget) {
                    bool ok = true;
                    for (int sy = 0; sy < tile_h && ok; ++sy) {
                        for (int sx = 0; sx < tile_w; ++sx) {
                            if (static_cast<int>(blk[static_cast<size_t>(sy * tile_w + sx)]) != (base_char + sy * tile_w + sx)) {
                                ok = false;
                                break;
                            }
                        }
                    }
                    if (ok) {
                        ++linear_matches;
                    }
                }

                // 2D Sheet (R = 16 and R = 32) checks.
                auto matches_sheet = [&](int row_stride) -> bool {
                    if (row_stride < tile_w) {
                        return false;
                    }
                    const int col_in_sheet = base_char % row_stride;
                    const int row_in_sheet = base_char / row_stride;
                    if ((col_in_sheet % tile_w) != 0 || (row_in_sheet % tile_h) != 0) {
                        return false;
                    }
                    for (int sy = 0; sy < tile_h; ++sy) {
                        for (int sx = 0; sx < tile_w; ++sx) {
                            const int expected = base_char + sy * row_stride + sx;
                            if (expected >= char_budget
                                || static_cast<int>(blk[static_cast<size_t>(sy * tile_w + sx)]) != expected) {
                                return false;
                            }
                        }
                    }
                    return true;
                };
                if (matches_sheet(16)) {
                    ++sheet16_matches;
                }
                if (matches_sheet(32)) {
                    ++sheet32_matches;
                }

                // Interleaved check (vote on S = blk[1] - blk[0] in [2..max_interleaved]).
                if (tile_area >= 2 && base_char < max_linear_tiles) {
                    const int step = static_cast<int>(blk[1]) - base_char;
                    if (step >= 2 && step <= max_interleaved && (base_char + (tile_area - 1) * step) < char_budget) {
                        bool ok = true;
                        for (int sy = 0; sy < tile_h && ok; ++sy) {
                            for (int sx = 0; sx < tile_w; ++sx) {
                                const int expected = base_char + (sy * tile_w + sx) * step;
                                if (static_cast<int>(blk[static_cast<size_t>(sy * tile_w + sx)]) != expected) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                        if (ok) {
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
                / static_cast<double>(unique_non_const);
            const bool is_native_formulaic = (native_ratio >= 0.75)
                && (best_native_matches >= 3)
                && (reuse_ratio >= 1.5 || best_native_matches >= 6);

            if (!is_native_formulaic && reuse_ratio < 2.2) {
                continue;
            }

            // Rank by compression / reuse ratio, rewarding native formulaic layouts
            // and penalizing large offsets unless they dramatically improve fit.
            const double score = std::log2(std::max(1.1, reuse_ratio))
                + (is_native_formulaic ? 0.95 : 0.0)
                - 0.05 * static_cast<double>(offset_y);

            if (!best_screen.valid || score > best_screen.score) {
                std::vector<std::pair<int, std::vector<uint8_t>>> ranked_blocks;
                ranked_blocks.reserve(block_counts.size());
                for (const auto& [blk, cnt] : block_counts) {
                    ranked_blocks.emplace_back(cnt, blk);
                }
                std::sort(
                    ranked_blocks.begin(),
                    ranked_blocks.end(),
                    [](const auto& lhs, const auto& rhs) {
                        return lhs.first > rhs.first;
                    });
                std::vector<std::vector<uint8_t>> top_blocks;
                const size_t keep = std::min<size_t>(ranked_blocks.size(), 8U);
                top_blocks.reserve(keep);
                for (size_t k = 0U; k < keep; ++k) {
                    top_blocks.push_back(ranked_blocks[k].second);
                }

                std::vector<uint16_t> resolved_map_cells = std::move(map_cells);
                if (is_native_formulaic) {
                    const State::TileProperties formula_props {
                        QSize(tile_w, tile_h),
                        best_native_stride,
                        best_native_layout,
                        0
                    };
                    for (size_t cell_idx = 0U; cell_idx < resolved_map_cells.size(); ++cell_idx) {
                        resolved_map_cells[cell_idx] = static_cast<uint16_t>(
                            State::formulaTileFromCharIndex(
                                formula_props,
                                static_cast<int>(top_left_chars[cell_idx]),
                                char_budget));
                    }
                }

                best_screen.valid = true;
                best_screen.tile_w = tile_w;
                best_screen.tile_h = tile_h;
                best_screen.offset_y = offset_y;
                best_screen.score = score;
                best_screen.reuse_ratio = reuse_ratio;
                best_screen.is_formulaic = is_native_formulaic;
                best_screen.is_native_formulaic = is_native_formulaic;
                best_screen.formulaic_layout = best_native_layout;
                best_screen.formulaic_interleaved = best_native_stride;
                best_screen.unique_blocks = std::move(ordered_unique);
                best_screen.top_non_const_blocks = std::move(top_blocks);
                best_screen.map_cells = std::move(resolved_map_cells);
                best_screen.map_colors = std::move(map_colors);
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
        const State::TileProperties formula_props {
            QSize(best_screen.tile_w, best_screen.tile_h),
            best_screen.formulaic_interleaved,
            best_screen.formulaic_layout,
            0
        };
        TilesetDiscovery formula_tileset;
        formula_tileset.sourceKind = TilesetSourceKind::kFormulaicCharset;
        formula_tileset.address = charset_address;
        formula_tileset.charsetAddress = charset_address;
        formula_tileset.tileSize = QSize(best_screen.tile_w, best_screen.tile_h);
        formula_tileset.tileCount = State::formulaMaxTiles(formula_props, char_budget);
        formula_tileset.layout = ViceTileLayout::kInterleavedRowMajor;
        formula_tileset.formulaicLayoutMode = best_screen.formulaic_layout;
        formula_tileset.tileInterleaved = best_screen.formulaic_interleaved;
        formula_tileset.score = 0.72 + std::min(0.26, 0.08 * best_screen.score);
        formula_tileset.screenOffsetY = best_screen.offset_y;
        formula_tileset.isFormulaic = true;
        formula_tileset.extractedMapSize = best_screen.map_size;
        formula_tileset.extractedMapCells = std::move(best_screen.map_cells);
        formula_tileset.extractedMapColors = std::move(best_screen.map_colors);

        if (search_reverse_maps) {
            const ViceRipConfig formula_config = BuildRipConfigFromTilesetDiscovery(
                formula_tileset,
                screen_ram_address,
                character_mode);
            std::vector<MapDiscovery> rev_maps = FindMapsMatchingLiveScreen(
                ram_64k,
                color_ram_1024,
                formula_config,
                exclude_ranges,
                cancel_flag,
                2);
            if (IsCanceled(cancel_flag)) {
                output.canceled = true;
                return output;
            }
            for (MapDiscovery& rev_map : rev_maps) {
                output.reverseLookupMaps.push_back(std::move(rev_map));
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
        best_screen.tile_w,
        best_screen.tile_h,
        best_screen.top_non_const_blocks,
        cancel_flag);
    if (IsCanceled(cancel_flag)) {
        output.canceled = true;
        return output;
    }
    if (ram_match.has_value()) {
        output.tilesets.push_back(*ram_match);
        if (search_reverse_maps) {
            const ViceRipConfig ram_config = BuildRipConfigFromTilesetDiscovery(
                *ram_match,
                screen_ram_address,
                character_mode);
            std::vector<MapDiscovery> rev_maps = FindMapsMatchingLiveScreen(
                ram_64k,
                color_ram_1024,
                ram_config,
                exclude_ranges,
                cancel_flag,
                2);
            if (IsCanceled(cancel_flag)) {
                output.canceled = true;
                return output;
            }
            for (MapDiscovery& rev_map : rev_maps) {
                output.reverseLookupMaps.push_back(std::move(rev_map));
            }
        }
    }

    // 3. Emit a screen-extracted arbitrary tileset when reuse is strong.
    if (best_screen.reuse_ratio >= 3.2) {
        TilesetDiscovery screen_tileset;
        screen_tileset.sourceKind = TilesetSourceKind::kLiveScreenBlocks;
        screen_tileset.address = screen_ram_address;
        screen_tileset.charsetAddress = charset_address;
        screen_tileset.tileSize = QSize(best_screen.tile_w, best_screen.tile_h);
        screen_tileset.tileCount = static_cast<int>(best_screen.unique_blocks.size());
        screen_tileset.layout = ViceTileLayout::kInterleavedRowMajor;
        screen_tileset.score = 0.55 + std::min(0.45, 0.12 * best_screen.score);
        screen_tileset.screenOffsetY = best_screen.offset_y;
        screen_tileset.isFormulaic = false;
        screen_tileset.extractedMapSize = best_screen.map_size;
        screen_tileset.extractedTileTable.reserve(
            best_screen.unique_blocks.size()
            * static_cast<size_t>(best_screen.tile_w * best_screen.tile_h));
        for (const std::vector<uint8_t>& blk : best_screen.unique_blocks) {
            for (const uint8_t ch : blk) {
                screen_tileset.extractedTileTable.push_back(static_cast<uint16_t>(ch));
            }
        }
        screen_tileset.extractedMapCells = std::move(best_screen.map_cells);
        screen_tileset.extractedMapColors = std::move(best_screen.map_colors);
        output.tilesets.push_back(std::move(screen_tileset));
    }

    return output;
}

std::vector<TilesetDiscovery> DetectDormantTileTables(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    const CharsetSeamLuts& seam_luts,
    const std::vector<MapDiscovery>& paired_maps,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag,
    int max_candidates)
{
    std::vector<TilesetDiscovery> results;
    if (ram_64k == nullptr || max_candidates <= 0 || IsCanceled(cancel_flag)) {
        return results;
    }

    const std::vector<uint8_t> excluded = BuildExclusionMask(exclude_ranges);

    // Build deduplicated target (tile_count, paired_map_ptr) pairs.
    struct CountHypothesis {
        int tile_count = 64;
        const MapDiscovery* paired_map = nullptr;
    };
    std::vector<CountHypothesis> count_hypotheses;
    for (size_t i = 0U; i < std::min<size_t>(paired_maps.size(), 4U); ++i) {
        const MapDiscovery& map_disc = paired_maps[i];
        if (map_disc.is16BitLE) {
            continue;
        }
        const int observed_max = ObservedMaxTileInMap(ram_64k, map_disc);
        const int exact_count = std::clamp(observed_max + 1, 8, 256);
        bool exists = false;
        for (const CountHypothesis& h : count_hypotheses) {
            if (h.tile_count == exact_count) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            count_hypotheses.push_back(CountHypothesis { exact_count, &map_disc });
        }
    }
    if (count_hypotheses.empty()) {
        count_hypotheses.push_back(CountHypothesis { 64, nullptr });
        count_hypotheses.push_back(CountHypothesis { 32, nullptr });
        count_hypotheses.push_back(CountHypothesis { 128, nullptr });
    }

    static constexpr std::array<ViceTileLayout, 4> kAllTileLayouts {
        ViceTileLayout::kInterleavedRowMajor,
        ViceTileLayout::kInterleavedRowMajorFlipY,
        ViceTileLayout::kInterleavedColMajor,
        ViceTileLayout::kPlanarRowMajor,
    };

    std::vector<TilesetDiscovery> raw_candidates;
    raw_candidates.reserve(64U);

    // Scan 256-byte aligned RAM pages ($0800..$FF00) for dormant tile tables.
    for (int address = 0x0800; address < kRamSizeBytes; address += 256) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        if (excluded[static_cast<size_t>(address)] != 0U) {
            continue;
        }

        for (const CountHypothesis& hypothesis : count_hypotheses) {
            const int paired_start = (hypothesis.paired_map != nullptr)
                ? static_cast<int>(hypothesis.paired_map->address)
                : -1;
            const int paired_end = (hypothesis.paired_map != nullptr)
                ? (paired_start + std::max(1, hypothesis.paired_map->byteLength))
                : -1;

            for (const auto& [tile_w, tile_h] : kDormantTileSizes) {
                const int table_bytes = hypothesis.tile_count * tile_w * tile_h;
                if (address + table_bytes > kRamSizeBytes || table_bytes > 16384) {
                    continue;
                }
                if (paired_start >= 0 && address < paired_end && (address + table_bytes) > paired_start) {
                    continue;
                }
                if (OverlapsExcluded(excluded, address, table_bytes)) {
                    continue;
                }

                for (const ViceTileLayout layout : kAllTileLayouts) {
                    if (layout == ViceTileLayout::kPlanarRowMajor && (tile_w * tile_h) > 16) {
                        continue;
                    }
                    const EvaluatedDormantTable evaluated = EvaluateDormantTileWindow(
                        ram_64k,
                        address,
                        charset_address,
                        tile_w,
                        tile_h,
                        hypothesis.tile_count,
                        layout,
                        seam_luts,
                        hypothesis.paired_map);
                    if (evaluated.valid) {
                        raw_candidates.push_back(evaluated.discovery);
                    }
                }
            }
        }
    }

    std::sort(
        raw_candidates.begin(),
        raw_candidates.end(),
        [](const TilesetDiscovery& lhs, const TilesetDiscovery& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            return lhs.address < rhs.address;
        });

    // Non-maximum suppression across overlapping RAM regions so sub-slices
    // inside a winning tile table do not crowd out distinct candidates.
    for (const TilesetDiscovery& candidate : raw_candidates) {
        const int cand_start = static_cast<int>(candidate.address);
        const int cand_end = cand_start + TilesetByteLength(candidate);
        bool overlaps_winner = false;
        for (const TilesetDiscovery& accepted : results) {
            const int acc_start = static_cast<int>(accepted.address);
            const int acc_end = acc_start + TilesetByteLength(accepted);
            if (cand_start < acc_end && cand_end > acc_start) {
                overlaps_winner = true;
                break;
            }
        }
        if (!overlaps_winner) {
            results.push_back(candidate);
            if (static_cast<int>(results.size()) >= max_candidates) {
                break;
            }
        }
    }

    return results;
}

std::vector<TilesetDiscovery> DetectFormulaicCharsets(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    uint8_t character_mode,
    const CharsetSeamLuts& seam_luts,
    const std::vector<MapDiscovery>& paired_maps,
    const std::atomic<bool>* cancel_flag,
    int max_candidates)
{
    std::vector<TilesetDiscovery> results;
    if (ram_64k == nullptr || max_candidates <= 0 || IsCanceled(cancel_flag)) {
        return results;
    }

    const int char_budget = FormulaicCharBudget(character_mode);
    static constexpr std::array<std::pair<int, int>, 5> kFormulaicTileSizes { {
        { 2, 2 },
        { 3, 3 },
        { 4, 4 },
        { 4, 2 },
        { 2, 4 },
    } };

    std::vector<TilesetDiscovery> raw_candidates;
    for (const auto& [tile_w, tile_h] : kFormulaicTileSizes) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        const int tile_area = tile_w * tile_h;
        if (tile_area > char_budget) {
            continue;
        }

        // Build candidate (layoutMode, stride) hypotheses:
        // - Linear (interleaved = 1)
        // - 2D Sheet (rowStride = 16, 32)
        // - Interleaved (canonical max_interleaved, 64, 32, 16, plus observed map max + 1)
        struct FormulaHypothesis {
            State::TileLayoutMode layout = State::TILE_LAYOUT_FORMULA;
            int stride = 1;
        };
        std::vector<FormulaHypothesis> hypotheses;
        auto push_unique = [&hypotheses](State::TileLayoutMode layout, int stride) {
            for (const FormulaHypothesis& existing : hypotheses) {
                if (existing.layout == layout && existing.stride == stride) {
                    return;
                }
            }
            hypotheses.push_back(FormulaHypothesis { layout, stride });
        };

        push_unique(State::TILE_LAYOUT_FORMULA, 1);
        for (const int row_stride : { 16, 32 }) {
            if (row_stride >= tile_w && row_stride <= char_budget && (char_budget / row_stride) >= tile_h) {
                push_unique(State::TILE_LAYOUT_FORMULA_SHEET, row_stride);
            }
        }
        const int max_interleaved = FormulaicMaxInterleaved(QSize(tile_w, tile_h), character_mode, State::TILE_LAYOUT_FORMULA);
        for (const int stride : { max_interleaved, 64, 32, 16 }) {
            if (stride >= 2 && stride <= max_interleaved) {
                push_unique(State::TILE_LAYOUT_FORMULA, stride);
            }
        }
        for (size_t i = 0U; i < std::min<size_t>(paired_maps.size(), 4U); ++i) {
            if (paired_maps[i].is16BitLE) {
                continue;
            }
            const int obs_stride = ObservedMaxTileInMap(ram_64k, paired_maps[i]) + 1;
            if (obs_stride >= 2 && obs_stride <= max_interleaved) {
                push_unique(State::TILE_LAYOUT_FORMULA, obs_stride);
            }
        }

        for (const FormulaHypothesis& hyp : hypotheses) {
            const State::TileProperties props {
                QSize(tile_w, tile_h),
                hyp.stride,
                hyp.layout,
                0
            };
            const int tile_count = State::formulaMaxTiles(props, char_budget);
            const int sample_tiles = std::min(tile_count, (hyp.layout == State::TILE_LAYOUT_FORMULA && hyp.stride > 1) ? hyp.stride : tile_count);
            if (sample_tiles < 6) {
                continue;
            }

            int active_tiles = 0;
            int v_intra_sum = 0;
            int v_intra_count = 0;
            int v_intra_total = 0;
            int v_inter_sum = 0;
            int v_inter_count = 0;
            int v_inter_total = 0;
            int v_cross_sum = 0;
            int v_cross_count = 0;
            int h_intra_sum = 0;
            int h_intra_count = 0;
            int h_intra_total = 0;
            int h_inter_sum = 0;
            int h_inter_count = 0;
            int h_inter_total = 0;
            int h_cross_sum = 0;
            int h_cross_count = 0;

            const int tiles_per_row = (hyp.layout == State::TILE_LAYOUT_FORMULA_SHEET)
                ? std::max(1, hyp.stride / tile_w)
                : 1;

            for (int t = 0; t < sample_tiles; ++t) {
                int non_empty_in_tile = 0;
                for (int y = 0; y < tile_h; ++y) {
                    for (int x = 0; x < tile_w; ++x) {
                        const int ch = State::formulaTileCharIndex(props, t, x, y, char_budget);
                        if (ch < 0 || ch >= 256) {
                            continue;
                        }
                        const bool ch_non_empty = seam_luts.nonEmptyGlyph[static_cast<size_t>(ch)];
                        if (ch_non_empty) {
                            ++non_empty_in_tile;
                        }

                        if (y + 1 < tile_h) {
                            const int below = State::formulaTileCharIndex(props, t, x, y + 1, char_budget);
                            if (below >= 0 && below < 256) {
                                if (ch_non_empty || seam_luts.nonEmptyGlyph[static_cast<size_t>(below)]) {
                                    ++v_intra_total;
                                }
                                const int8_t sim = seam_luts.vSeam[static_cast<size_t>(ch) * 256U + static_cast<size_t>(below)];
                                if (sim >= 0) {
                                    v_intra_sum += static_cast<int>(sim);
                                    ++v_intra_count;
                                }
                            }
                            if (t + 1 < sample_tiles) {
                                const int cross_below = State::formulaTileCharIndex(props, t + 1, x, y + 1, char_budget);
                                if (cross_below >= 0 && cross_below < 256) {
                                    const int8_t sim = seam_luts.vSeam[static_cast<size_t>(ch) * 256U + static_cast<size_t>(cross_below)];
                                    if (sim >= 0) {
                                        v_cross_sum += static_cast<int>(sim);
                                        ++v_cross_count;
                                    }
                                }
                            }
                        } else {
                            const int next_v_tile = (hyp.layout == State::TILE_LAYOUT_FORMULA_SHEET)
                                ? (t + tiles_per_row)
                                : (t + 1);
                            if (next_v_tile < sample_tiles) {
                                const int next_top = State::formulaTileCharIndex(props, next_v_tile, x, 0, char_budget);
                                if (next_top >= 0 && next_top < 256) {
                                    if (ch_non_empty || seam_luts.nonEmptyGlyph[static_cast<size_t>(next_top)]) {
                                        ++v_inter_total;
                                    }
                                    const int8_t sim = seam_luts.vSeam[static_cast<size_t>(ch) * 256U + static_cast<size_t>(next_top)];
                                    if (sim >= 0) {
                                        v_inter_sum += static_cast<int>(sim);
                                        ++v_inter_count;
                                    }
                                }
                            }
                        }

                        if (x + 1 < tile_w) {
                            const int right = State::formulaTileCharIndex(props, t, x + 1, y, char_budget);
                            if (right >= 0 && right < 256) {
                                if (ch_non_empty || seam_luts.nonEmptyGlyph[static_cast<size_t>(right)]) {
                                    ++h_intra_total;
                                }
                                const int8_t sim = seam_luts.hSeam[static_cast<size_t>(ch) * 256U + static_cast<size_t>(right)];
                                if (sim >= 0) {
                                    h_intra_sum += static_cast<int>(sim);
                                    ++h_intra_count;
                                }
                            }
                            if (t + 1 < sample_tiles) {
                                const int cross_right = State::formulaTileCharIndex(props, t + 1, x + 1, y, char_budget);
                                if (cross_right >= 0 && cross_right < 256) {
                                    const int8_t sim = seam_luts.hSeam[static_cast<size_t>(ch) * 256U + static_cast<size_t>(cross_right)];
                                    if (sim >= 0) {
                                        h_cross_sum += static_cast<int>(sim);
                                        ++h_cross_count;
                                    }
                                }
                            }
                        } else if (t + 1 < sample_tiles) {
                            const int next_left = State::formulaTileCharIndex(props, t + 1, 0, y, char_budget);
                            if (next_left >= 0 && next_left < 256) {
                                if (ch_non_empty || seam_luts.nonEmptyGlyph[static_cast<size_t>(next_left)]) {
                                    ++h_inter_total;
                                }
                                const int8_t sim = seam_luts.hSeam[static_cast<size_t>(ch) * 256U + static_cast<size_t>(next_left)];
                                if (sim >= 0) {
                                    h_inter_sum += static_cast<int>(sim);
                                    ++h_inter_count;
                                }
                            }
                        }
                    }
                }
                if (non_empty_in_tile >= 2) {
                    ++active_tiles;
                }
            }

            if (active_tiles < 6 || v_intra_count < 16 || h_intra_count < 16) {
                continue;
            }

            const double v_intra = static_cast<double>(v_intra_sum) / (100.0 * static_cast<double>(v_intra_count));
            const double h_intra = static_cast<double>(h_intra_sum) / (100.0 * static_cast<double>(h_intra_count));

            const double v_intra_active = static_cast<double>(v_intra_count) / static_cast<double>(std::max(1, v_intra_total));
            const double v_inter_active = static_cast<double>(v_inter_count) / static_cast<double>(std::max(1, v_inter_total));
            const double h_intra_active = static_cast<double>(h_intra_count) / static_cast<double>(std::max(1, h_intra_total));
            const double h_inter_active = static_cast<double>(h_inter_count) / static_cast<double>(std::max(1, h_inter_total));

            double v_gap = 0.0;
            if (v_inter_count >= 8) {
                const double v_inter = static_cast<double>(v_inter_sum) / (100.0 * static_cast<double>(v_inter_count));
                v_gap = v_intra - v_inter;
            } else if (v_inter_total >= 8 && v_intra_active >= 0.45 && v_inter_active <= 0.15) {
                // Framed tiles with solid interior seams and blank outer borders.
                v_gap = 0.25 * (v_intra_active - v_inter_active) * v_intra;
            } else {
                continue;
            }
            if (v_cross_count >= 8) {
                // Same-offset cross-tile baseline cancels global polarity halves
                // (e.g., C64 ROM 0..127 normal vs 128..255 reverse-video chars).
                const double v_cross = static_cast<double>(v_cross_sum) / (100.0 * static_cast<double>(v_cross_count));
                v_gap = std::min(v_gap, v_intra - v_cross);
            }

            double h_gap = 0.0;
            if (h_inter_count >= 8) {
                const double h_inter = static_cast<double>(h_inter_sum) / (100.0 * static_cast<double>(h_inter_count));
                h_gap = h_intra - h_inter;
            } else if (h_inter_total >= 8 && h_intra_active >= 0.45 && h_inter_active <= 0.15) {
                h_gap = 0.25 * (h_intra_active - h_inter_active) * h_intra;
            } else {
                continue;
            }
            if (h_cross_count >= 8) {
                const double h_cross = static_cast<double>(h_cross_sum) / (100.0 * static_cast<double>(h_cross_count));
                h_gap = std::min(h_gap, h_intra - h_cross);
            }

            if (v_intra < 0.50 || v_gap < 0.050) {
                continue;
            }

            TilesetDiscovery cand;
            cand.sourceKind = TilesetSourceKind::kFormulaicCharset;
            cand.address = charset_address;
            cand.charsetAddress = charset_address;
            cand.tileSize = QSize(tile_w, tile_h);
            cand.tileCount = tile_count;
            cand.layout = ViceTileLayout::kInterleavedRowMajor;
            cand.formulaicLayoutMode = hyp.layout;
            cand.tileInterleaved = hyp.stride;
            cand.isFormulaic = true;
            cand.seamGap = 0.60 * v_gap + 0.40 * h_gap;

            double best_map_coherence = 0.0;
            for (const MapDiscovery& mp : paired_maps) {
                if (mp.is16BitLE) {
                    continue;
                }
                if (mp.maxTileIndexUsed < tile_count && mp.byteLength >= 64) {
                    best_map_coherence = std::max(
                        best_map_coherence,
                        ScoreFormulaicMapCoherence(ram_64k, cand, mp, seam_luts, char_budget));
                }
            }
            cand.mapCoherence = best_map_coherence;

            const bool passes_h_gate = (h_intra >= 0.45 && h_gap >= 0.040);
            const bool passes_map_gate = (best_map_coherence >= 0.48);
            if (!passes_h_gate && !passes_map_gate) {
                continue;
            }

            // Prefer compact tile dimensions (2x2 over 4x4) and canonical 16-col sheets on ties.
            const double compact_bonus = (tile_area <= 4) ? 0.05 : 0.0;
            const double sheet16_bonus = (hyp.layout == State::TILE_LAYOUT_FORMULA_SHEET && hyp.stride == 16) ? 0.02 : 0.0;
            cand.score = 0.34 * v_intra
                + 0.24 * h_intra
                + 0.50 * std::max(0.0, v_gap)
                + 0.35 * std::max(0.0, h_gap)
                + 0.28 * best_map_coherence
                + compact_bonus
                + sheet16_bonus;
            raw_candidates.push_back(std::move(cand));
        }
    }

    std::sort(
        raw_candidates.begin(),
        raw_candidates.end(),
        [](const TilesetDiscovery& lhs, const TilesetDiscovery& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            return (lhs.tileSize.width() * lhs.tileSize.height()) < (rhs.tileSize.width() * rhs.tileSize.height());
        });

    for (TilesetDiscovery& cand : raw_candidates) {
        results.push_back(std::move(cand));
        if (static_cast<int>(results.size()) >= max_candidates) {
            break;
        }
    }
    return results;
}

InferredMapLayout InferMapLayoutByVisualSeams(
    const uint8_t* ram_64k,
    const MapDiscovery& map_discovery,
    const TilesetDiscovery& tileset,
    const CharsetSeamLuts& seam_luts) noexcept
{
    InferredMapLayout result;
    if (ram_64k == nullptr
        || map_discovery.is16BitLE
        || (tileset.sourceKind != TilesetSourceKind::kRamTileTable
            && tileset.sourceKind != TilesetSourceKind::kSeuckBlocks
            && tileset.sourceKind != TilesetSourceKind::kFormulaicCharset)) {
        return result;
    }
    const int map_w = map_discovery.width;
    const int map_h = map_discovery.height;
    const int tile_w = tileset.tileSize.width();
    const int tile_h = tileset.tileSize.height();
    const int tile_count = tileset.tileCount;
    const int map_start = static_cast<int>(map_discovery.address);
    const int map_cells = map_w * map_h;
    if (map_w < 2 || map_h < 2 || tile_w < 1 || tile_h < 1 || tile_count < 2
        || map_start + map_cells > kRamSizeBytes) {
        return result;
    }

    const int row_step = std::max(1, (map_h - 1) / 48);

    int rm_sum = 0;
    int rm_count = 0;
    int fy_sum = 0;
    int fy_count = 0;

    for (int y = 0; y < map_h - 1; y += row_step) {
        for (int x = 0; x < map_w; ++x) {
            const int t0 = static_cast<int>(ram_64k[map_start + y * map_w + x]);
            const int t1 = static_cast<int>(ram_64k[map_start + (y + 1) * map_w + x]);
            if (t0 >= tile_count || t1 >= tile_count || t0 == t1) {
                continue;
            }
            const std::pair<int, int> rm = TilesetVerticalBorderMatch(ram_64k, tileset, t0, t1, seam_luts);
            rm_sum += rm.first;
            rm_count += rm.second;

            const std::pair<int, int> fy = TilesetVerticalBorderMatch(ram_64k, tileset, t1, t0, seam_luts);
            fy_sum += fy.first;
            fy_count += fy.second;
        }
    }

    // Also evaluate Column-Major vertical + horizontal seam score.
    int cm_sum = 0;
    int cm_count = 0;
    const int col_step = std::max(1, (map_w - 1) / 48);
    for (int x = 0; x < map_w - 1; x += col_step) {
        for (int y = 0; y < map_h - 1; y += row_step) {
            const int t0 = static_cast<int>(ram_64k[map_start + x * map_h + y]);
            const int t_below = static_cast<int>(ram_64k[map_start + x * map_h + y + 1]);
            const int t_right = static_cast<int>(ram_64k[map_start + (x + 1) * map_h + y]);
            if (t0 < tile_count && t_below < tile_count && t0 != t_below) {
                const std::pair<int, int> vm = TilesetVerticalBorderMatch(ram_64k, tileset, t0, t_below, seam_luts);
                cm_sum += vm.first;
                cm_count += vm.second;
            }
            if (t0 < tile_count && t_right < tile_count && t0 != t_right) {
                const std::pair<int, int> hm = TilesetHorizontalBorderMatch(ram_64k, tileset, t0, t_right, seam_luts);
                cm_sum += hm.first;
                cm_count += hm.second;
            }
        }
    }

    if (rm_count < 24 || fy_count < 24) {
        return result;
    }

    const double rm_score = static_cast<double>(rm_sum) / (100.0 * static_cast<double>(rm_count));
    const double fy_score = static_cast<double>(fy_sum) / (100.0 * static_cast<double>(fy_count));
    const double cm_score = (cm_count >= 24)
        ? (static_cast<double>(cm_sum) / (100.0 * static_cast<double>(cm_count)))
        : 0.0;

    // Require a clear margin (> 0.008) to override default Row-Major.
    if (fy_score > rm_score + 0.008 && fy_score >= cm_score) {
        result.layout = ViceMapLayout::kRowMajorFlipY;
        result.confident = true;
        result.margin = fy_score - rm_score;
    } else if (cm_score > std::max(rm_score, fy_score) + 0.030) {
        result.layout = ViceMapLayout::kColumnMajor;
        result.confident = true;
        result.margin = cm_score - std::max(rm_score, fy_score);
    } else if (rm_score > fy_score + 0.008) {
        result.layout = ViceMapLayout::kRowMajor;
        result.confident = true;
        result.margin = rm_score - fy_score;
    }

    return result;
}

} // namespace vchar64::vice
