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

/**
 * @file tilestamp.h
 * @brief Rectangular multi-tile map brush stamps, stamp memory, and raster shape helpers (`vchar64_core`).
 */

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include <QPoint>
#include <QRect>
#include <QSize>

namespace vchar64 {

/**
 * @brief Rectangular `width x height` tile stamp used by `MapWidget` Paint, Line, Rect, and Fill tools.
 *
 * Stores row-major 16-bit tile indices and optional parallel `$D800` Color RAM and
 * Bitmap Screen RAM planes captured from the map or tileset.
 */
struct TileStamp {
    int width = 0;
    int height = 0;
    std::vector<uint16_t> tiles;
    std::vector<uint8_t> colors; /**< Optional per-cell 4-bit `$D800` colors (same size as `tiles` or empty). */
    std::vector<uint8_t> screenColors; /**< Optional per-cell Screen RAM colors (same size as `tiles` or empty). */

    /** @brief Constructs a `1x1` stamp containing `tileIndex`. */
    [[nodiscard]] static TileStamp fromSingleTile(uint16_t tileIndex);

    /** @brief Returns true when `width > 0`, `height > 0`, and `tiles.size() == width * height`. */
    [[nodiscard]] bool isValid() const noexcept;

    /** @brief Returns true when the stamp spans more than one tile cell (`width > 1 || height > 1`). */
    [[nodiscard]] bool isMultiTile() const noexcept;

    /** @brief Returns the tile at `(x, y)` wrapped modulo `(width, height)`. */
    [[nodiscard]] uint16_t tileAtWrapped(int x, int y) const noexcept;

    /** @brief Returns the optional `$D800` color at `(x, y)` wrapped modulo `(width, height)`. */
    [[nodiscard]] std::optional<uint8_t> colorAtWrapped(int x, int y) const noexcept;

    /** @brief Returns the optional Screen RAM color at `(x, y)` wrapped modulo `(width, height)`. */
    [[nodiscard]] std::optional<uint8_t> screenColorAtWrapped(int x, int y) const noexcept;

    /** @brief Picks a cell index in `[0, tiles.size())` deterministically from `seed` for Random Stamp mode. */
    [[nodiscard]] size_t pickRandomCellIndex(uint32_t seed) const noexcept;

    /** @brief Clamps all tile indices to `[0, maxTiles - 1]`. */
    void clampTiles(int maxTiles) noexcept;

    [[nodiscard]] bool operator==(const TileStamp& other) const noexcept
    {
        return width == other.width
            && height == other.height
            && tiles == other.tiles
            && colors == other.colors
            && screenColors == other.screenColors;
    }

    [[nodiscard]] bool operator!=(const TileStamp& other) const noexcept
    {
        return !(*this == other);
    }
};

/** @brief Nine-slot (`1..9`) stamp memory bank for instant level-design brush recall. */
struct StampMemory {
    static constexpr int kSlotCount = 9;

    std::array<TileStamp, kSlotCount> entries;

    void store(int slotIndex, const TileStamp& stamp);
    [[nodiscard]] const TileStamp* recall(int slotIndex) const noexcept;
    [[nodiscard]] bool hasSlot(int slotIndex) const noexcept;
    void clearAll();
};

/** @brief Computes 8-connected Bresenham grid cells along the segment from `start` to `end` (inclusive). */
[[nodiscard]] std::vector<QPoint> ComputeBresenhamLine(const QPoint& start, const QPoint& end);

/** @brief Computes grid cells forming a filled or hollow 1-cell-thick rectangle over `rect`. */
[[nodiscard]] std::vector<QPoint> ComputeRectPoints(const QRect& rect, bool filled);

} // namespace vchar64
