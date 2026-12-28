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

#ifndef VCHAR64_VICE_VICETILESETSCANNER_INTERNAL_H_
#define VCHAR64_VICE_VICETILESETSCANNER_INTERNAL_H_

// Internal RAM-scanning primitives shared between `vicetilesetscanner.cpp`
// (live-screen & screen-anchored map finder) and `vicedormantscanner.cpp`
// (dormant tile-table, formulaic charset, and visual-seam layout scanners).

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "vice/viceripper.h"

namespace vchar64::vice::detail {

inline constexpr int kRamSizeBytes = 65536;

// Tile width and height in 8x8 characters.
struct TileDimensions {
    int width = 0;
    int height = 0;
};

// Aggregated visual pixel-seam similarity across compared non-empty glyph edges.
struct SeamMatch {
    int similarity_sum = 0;
    int edge_count = 0;
};

// Looks up the visual pixel-seam similarity between `first_char` and
// `second_char` in `seam_lut` and accumulates it when at least one compared
// edge is non-empty (`similarity >= 0`).
inline void AccumulateSeamSample(
    const std::array<int8_t, 65536>& seam_lut,
    uint8_t first_char,
    uint8_t second_char,
    SeamMatch& accumulator) noexcept
{
    const int8_t similarity = seam_lut[static_cast<size_t>(first_char) * 256U + static_cast<size_t>(second_char)];
    if (similarity >= 0) {
        accumulator.similarity_sum += static_cast<int>(similarity);
        ++accumulator.edge_count;
    }
}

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
[[nodiscard]] inline std::vector<uint8_t> BuildExclusionMask(
    const std::vector<std::pair<int, int>>& exclude_ranges)
{
    std::vector<uint8_t> excluded(static_cast<size_t>(kRamSizeBytes), 0U);
    for (const std::pair<int, int>& range : exclude_ranges) {
        if (range.second <= 0 || range.first >= kRamSizeBytes) {
            continue;
        }
        const int64_t raw_start = static_cast<int64_t>(range.first);
        const int64_t raw_end = raw_start + static_cast<int64_t>(range.second);
        if (raw_end <= 0) {
            continue;
        }
        const int clamped_start = static_cast<int>(std::clamp<int64_t>(raw_start, 0, kRamSizeBytes));
        const int clamped_end = static_cast<int>(std::clamp<int64_t>(raw_end, clamped_start, kRamSizeBytes));
        for (int address = clamped_start; address < clamped_end; ++address) {
            excluded[static_cast<size_t>(address)] = 1U;
        }
    }
    return excluded;
}

// Returns true when any byte in `[start, start + length)` is marked excluded.
[[nodiscard]] inline bool OverlapsExcluded(
    const std::vector<uint8_t>& excluded,
    int start,
    int length) noexcept
{
    if (start < 0 || length <= 0 || (start + length) > kRamSizeBytes) {
        return true;
    }
    const int end = start + length;
    // Check coarse 16-byte steps first for fast rejection, then verify exact bytes.
    for (int address = start; address < end; address += 16) {
        if (excluded[static_cast<size_t>(address)] != 0U) {
            return true;
        }
    }
    for (int address = start; address < end; ++address) {
        if (excluded[static_cast<size_t>(address)] != 0U) {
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
    ViceTileLayout layout) noexcept
{
    const uint32_t offset = ResolveViceTileTableOffset(
        tile_index,
        sub_x,
        sub_y,
        tile_width,
        tile_height,
        tile_count,
        layout);
    return ReadRam(ram_64k, table_address + static_cast<int>(offset));
}

} // namespace vchar64::vice::detail

#endif // VCHAR64_VICE_VICETILESETSCANNER_INTERNAL_H_
