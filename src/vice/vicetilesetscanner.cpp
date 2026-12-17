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
    int sub_y) noexcept
{
    if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
        const State::TileProperties props {
            tileset.tileSize,
            tileset.tileInterleaved,
            tileset.formulaicLayoutMode,
            0
        };
        const int ch = State::formulaTileCharIndex(props, tile_index, sub_x, sub_y, 256);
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
    const vchar64::vice::CharsetSeamLuts& seam_luts) noexcept
{
    const int tile_width = tileset.tileSize.width();
    const int tile_height = tileset.tileSize.height();
    int sum = 0;
    int count = 0;
    for (int x = 0; x < tile_width; ++x) {
        const uint8_t top_char = ReadTilesetChar(ram_64k, tileset, top_tile, x, tile_height - 1);
        const uint8_t bottom_char = ReadTilesetChar(ram_64k, tileset, bottom_tile, x, 0);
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
    const vchar64::vice::CharsetSeamLuts& seam_luts) noexcept
{
    const int tile_width = tileset.tileSize.width();
    const int tile_height = tileset.tileSize.height();
    int sum = 0;
    int count = 0;
    for (int y = 0; y < tile_height; ++y) {
        const uint8_t left_char = ReadTilesetChar(ram_64k, tileset, left_tile, tile_width - 1, y);
        const uint8_t right_char = ReadTilesetChar(ram_64k, tileset, right_tile, 0, y);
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
    const vchar64::vice::CharsetSeamLuts& seam_luts) noexcept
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
                const std::pair<int, int> rm = TilesetVerticalBorderMatch(ram_64k, tileset, t0, t1, seam_luts);
                rm_sum += rm.first;
                rm_count += rm.second;
                const std::pair<int, int> fy = TilesetVerticalBorderMatch(ram_64k, tileset, t1, t0, seam_luts);
                fy_sum += fy.first;
                fy_count += fy.second;
            }
            if (x + 1 < map_w) {
                const int tr = static_cast<int>(ram_64k[map_start + y * map_w + x + 1]);
                if (t0 < tile_count && tr < tile_count && t0 != tr) {
                    const std::pair<int, int> hm = TilesetHorizontalBorderMatch(ram_64k, tileset, t0, tr, seam_luts);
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

// Computes the exact maximum byte value observed inside a map candidate's RAM
// footprint.
[[nodiscard]] int ObservedMaxTileInMap(
    const uint8_t* ram_64k,
    const vchar64::vice::MapDiscovery& map_discovery) noexcept
{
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

// Reverse-maps live Screen RAM cells into tile IDs using a discovered RAM tile
// table, then searches 64 KiB RAM for a world map containing that tile grid.
[[nodiscard]] std::optional<vchar64::vice::MapDiscovery> FindWorldMapMatchingLiveScreen(
    const uint8_t* ram_64k,
    const std::vector<uint8_t>& excluded,
    uint16_t screen_ram_address,
    const vchar64::vice::TilesetDiscovery& tileset,
    int screen_offset_y)
{
    const int tile_w = tileset.tileSize.width();
    const int tile_h = tileset.tileSize.height();
    const int tile_count = tileset.tileCount;
    if (tile_w < 1 || tile_h < 1 || tile_count < 4 || tile_count > 256) {
        return std::nullopt;
    }
    const int cols = kScreenWidth / tile_w;
    const int rows = (kScreenHeight - screen_offset_y) / tile_h;
    if (cols < 5 || rows < 4) {
        return std::nullopt;
    }

    // Build lookup from row-major block bytes -> tile index.
    std::map<std::vector<uint8_t>, int> block_to_tile;
    const int tile_area = tile_w * tile_h;
    for (int t = 0; t < tile_count; ++t) {
        std::vector<uint8_t> block(static_cast<size_t>(tile_area), 0U);
        for (int sy = 0; sy < tile_h; ++sy) {
            for (int sx = 0; sx < tile_w; ++sx) {
                block[static_cast<size_t>(sy * tile_w + sx)] = ReadTilesetChar(
                    ram_64k,
                    tileset,
                    t,
                    sx,
                    sy);
            }
        }
        block_to_tile.try_emplace(std::move(block), t);
    }

    std::vector<int> screen_tiles(static_cast<size_t>(cols * rows), -1);
    int matched_cells = 0;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            std::vector<uint8_t> block(static_cast<size_t>(tile_area), 0U);
            for (int sy = 0; sy < tile_h; ++sy) {
                for (int sx = 0; sx < tile_w; ++sx) {
                    const int screen_pos = (screen_offset_y + r * tile_h + sy) * kScreenWidth + (c * tile_w + sx);
                    block[static_cast<size_t>(sy * tile_w + sx)] = ReadRam(ram_64k, static_cast<int>(screen_ram_address) + screen_pos);
                }
            }
            const auto it = block_to_tile.find(block);
            if (it != block_to_tile.end()) {
                screen_tiles[static_cast<size_t>(r * cols + c)] = it->second;
                ++matched_cells;
            }
        }
    }

    if (matched_cells < (cols * rows) / 2) {
        return std::nullopt;
    }

    // Pick a non-constant horizontal anchor run of 6 matched tiles on a row.
    constexpr int kAnchorLen = 6;
    int anchor_row = -1;
    int anchor_col = -1;
    std::array<uint8_t, kAnchorLen> anchor_bytes { };
    for (int r = 0; r < rows && anchor_row < 0; ++r) {
        for (int c = 0; c + kAnchorLen <= cols; ++c) {
            bool all_valid = true;
            std::array<uint8_t, kAnchorLen> candidate { };
            int distinct = 0;
            for (int k = 0; k < kAnchorLen; ++k) {
                const int tid = screen_tiles[static_cast<size_t>(r * cols + c + k)];
                if (tid < 0 || tid > 255) {
                    all_valid = false;
                    break;
                }
                candidate[static_cast<size_t>(k)] = static_cast<uint8_t>(tid);
                bool seen = false;
                for (int p = 0; p < k; ++p) {
                    if (candidate[static_cast<size_t>(p)] == candidate[static_cast<size_t>(k)]) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    ++distinct;
                }
            }
            if (all_valid && distinct >= 3) {
                anchor_row = r;
                anchor_col = c;
                anchor_bytes = candidate;
                break;
            }
        }
    }
    if (anchor_row < 0) {
        return std::nullopt;
    }

    // Search RAM for the anchor run and test map widths in [cols, 128].
    for (int addr = 0x0800; addr + kAnchorLen <= kRamSizeBytes; ++addr) {
        if (excluded[static_cast<size_t>(addr)] != 0U || ram_64k[addr] != anchor_bytes[0]) {
            continue;
        }
        bool anchor_match = true;
        for (int k = 1; k < kAnchorLen; ++k) {
            if (ram_64k[addr + k] != anchor_bytes[static_cast<size_t>(k)]) {
                anchor_match = false;
                break;
            }
        }
        if (!anchor_match) {
            continue;
        }

        for (int width = cols; width <= 128; ++width) {
            int verified = 0;
            int total = 0;
            const int origin = addr - anchor_row * width - anchor_col;
            if (origin < 0x0800) {
                continue;
            }
            for (int r = 0; r < rows; ++r) {
                for (int c = 0; c < cols; ++c) {
                    const int expected_tile = screen_tiles[static_cast<size_t>(r * cols + c)];
                    if (expected_tile < 0) {
                        continue;
                    }
                    const int cell_addr = origin + r * width + c;
                    if (cell_addr < 0 || cell_addr >= kRamSizeBytes) {
                        continue;
                    }
                    ++total;
                    if (static_cast<int>(ram_64k[cell_addr]) == expected_tile) {
                        ++verified;
                    }
                }
            }
            if (total >= 16 && verified * 100 >= total * 70) {
                // Expand height forward while bytes stay within [0, tile_count - 1].
                int height = rows;
                while (origin + (height + 1) * width <= kRamSizeBytes && height < 256) {
                    bool row_valid = true;
                    for (int x = 0; x < width; ++x) {
                        if (static_cast<int>(ram_64k[origin + height * width + x]) >= tile_count) {
                            row_valid = false;
                            break;
                        }
                    }
                    if (!row_valid) {
                        break;
                    }
                    ++height;
                }
                vchar64::vice::MapDiscovery found;
                found.address = static_cast<uint16_t>(origin);
                found.width = width;
                found.height = height;
                found.byteLength = width * height;
                found.maxTileIndexUsed = tile_count - 1;
                found.suggestedLayout = vchar64::vice::ViceMapLayout::kRowMajor;
                found.layoutInferred = true;
                found.matchedLiveScreen = true;
                found.score = 18.0 + std::log2(static_cast<double>(std::max(1, found.byteLength)));
                return found;
            }
        }
    }
    return std::nullopt;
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

LiveScreenTilesetOutput DetectLiveScreenTilesets(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    uint16_t screen_ram_address,
    uint16_t charset_address,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag)
{
    LiveScreenTilesetOutput output;
    if (ram_64k == nullptr) {
        return output;
    }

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
        const int max_linear_tiles = std::max(1, 256 / tile_area);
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
                            const uint8_t ch = ReadRam(ram_64k, static_cast<int>(screen_ram_address) + screen_index);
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
                if ((base_char % tile_area) == 0 && (base_char + tile_area) <= 256) {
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
                            if (expected >= 256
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
                    if (step >= 2 && step <= max_interleaved && (base_char + (tile_area - 1) * step) < 256) {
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
                                256));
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
        formula_tileset.tileCount = State::formulaMaxTiles(formula_props, 256);
        formula_tileset.layout = ViceTileLayout::kInterleavedRowMajor;
        formula_tileset.formulaicLayoutMode = best_screen.formulaic_layout;
        formula_tileset.tileInterleaved = best_screen.formulaic_interleaved;
        formula_tileset.score = 0.72 + std::min(0.26, 0.08 * best_screen.score);
        formula_tileset.screenOffsetY = best_screen.offset_y;
        formula_tileset.isFormulaic = true;
        formula_tileset.extractedMapSize = best_screen.map_size;
        formula_tileset.extractedMapCells = std::move(best_screen.map_cells);
        formula_tileset.extractedMapColors = std::move(best_screen.map_colors);

        const std::optional<MapDiscovery> rev_map = FindWorldMapMatchingLiveScreen(
            ram_64k,
            excluded,
            screen_ram_address,
            formula_tileset,
            best_screen.offset_y);
        if (rev_map.has_value()) {
            output.reverseLookupMaps.push_back(*rev_map);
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
        const std::optional<MapDiscovery> rev_map = FindWorldMapMatchingLiveScreen(
            ram_64k,
            excluded,
            screen_ram_address,
            *ram_match,
            best_screen.offset_y);
        if (rev_map.has_value()) {
            output.reverseLookupMaps.push_back(*rev_map);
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
                if (mp.maxTileIndexUsed < tile_count && mp.byteLength >= 64) {
                    best_map_coherence = std::max(
                        best_map_coherence,
                        ScoreFormulaicMapCoherence(ram_64k, cand, mp, seam_luts));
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
