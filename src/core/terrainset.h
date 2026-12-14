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
 * @file terrainset.h
 * @brief C64-native editor-only 4-bit Edge (NESW) and Corner (Wang) Terrain autotiling (`vchar64_core`).
 *
 * Lets level designers tag tiles with lightweight 4-slot Edge or Corner terrain
 * patterns and paint auto-connecting platforms, caves, roads, and shorelines on
 * standard 8-bit/16-bit VChar64 tile maps with zero C64 runtime overhead.
 */

#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QPoint>
#include <QSize>
#include <QString>

namespace vchar64 {

/** @brief Bitmask topology for a TerrainSet. */
enum class TerrainMatchType : uint8_t {
    kEdge4 = 0, /**< 4-bit NESW edge connectivity (`slots`: [0]=N, [1]=E, [2]=S, [3]=W; bitmask 0..15). */
    kCorner4 = 1, /**< 4-corner Wang tileset (`slots`: [0]=NW, [1]=NE, [2]=SW, [3]=SE). */
};

/** @brief Named terrain entry (1-based ID `1..15`; ID `0` represents empty/untagged). */
struct TerrainEntry {
    QString name;
    QColor color;

    [[nodiscard]] bool operator==(const TerrainEntry& other) const noexcept
    {
        return name == other.name && color == other.color;
    }

    [[nodiscard]] bool operator!=(const TerrainEntry& other) const noexcept
    {
        return !(*this == other);
    }
};

/**
 * @brief Per-tile 4-slot terrain assignment.
 *
 * - In `kEdge4`: `baseTerrain` (`1..15`) identifies the terrain this tile belongs
 *   to, while `slots[0..3]` (`N, E, S, W`) are non-zero (`baseTerrain`) on each
 *   side that connects to a neighbor of the same terrain (`0` = open edge).
 * - In `kCorner4`: `slots[0..3]` (`NW, NE, SW, SE`) store the terrain ID (`0..15`)
 *   at each corner of the tile (`baseTerrain` is ignored / `0`).
 */
struct TerrainTileMask {
    uint8_t baseTerrain = 0U;
    std::array<uint8_t, 4> sides { 0U, 0U, 0U, 0U };

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return baseTerrain == 0U
            && sides[0] == 0U
            && sides[1] == 0U
            && sides[2] == 0U
            && sides[3] == 0U;
    }

    /** @brief Returns the 4-bit NESW connectivity mask (`bit0=N, bit1=E, bit2=S, bit3=W`) for `kEdge4`. */
    [[nodiscard]] uint8_t edgeBitmask() const noexcept
    {
        uint8_t mask = 0U;
        for (int i = 0; i < 4; ++i) {
            if (sides[static_cast<size_t>(i)] != 0U) {
                mask = static_cast<uint8_t>(mask | (1U << static_cast<unsigned int>(i)));
            }
        }
        return mask;
    }

    [[nodiscard]] bool operator==(const TerrainTileMask& other) const noexcept
    {
        return baseTerrain == other.baseTerrain && sides == other.sides;
    }

    [[nodiscard]] bool operator!=(const TerrainTileMask& other) const noexcept
    {
        return !(*this == other);
    }
};

/** @brief Collection of named terrains and tile-to-mask mappings for autotile painting. */
struct TerrainSet {
    static constexpr int kMaxTerrainSets = 32;
    static constexpr int kMaxTerrainsPerSet = 15;
    static constexpr int kMaxNameLength = 32;

    QString name;
    TerrainMatchType matchType = TerrainMatchType::kEdge4;
    uint16_t emptyTile = 0U; /**< Tile index written when erasing a terrain cell. */
    std::vector<TerrainEntry> terrains; /**< Index `i` corresponds to terrain ID `i + 1` (`1..15`). */
    std::map<uint16_t, TerrainTileMask> tileMasks;

    /** @brief Sanitizes a terrain or set name to printable ASCII (`<= 32` chars). */
    [[nodiscard]] static QString sanitizeName(const QString& rawName);

    /** @brief Default vibrant color for 1-based `terrainId` (`1..15`). */
    [[nodiscard]] static QColor defaultTerrainColor(int terrainId) noexcept;

    /** @brief Counts how many of the 16 distinct 4-bit patterns are tagged for 1-based `terrainId`. */
    [[nodiscard]] int coveredPatternCount(uint8_t terrainId) const noexcept;

    /**
     * @brief Remaps tile indices in `tileMasks` and `emptyTile` using `oldToNew`.
     *
     * Entries mapping to `< 0` are dropped from `tileMasks` (and reset `emptyTile` to `0`).
     */
    void remapTileIndices(const std::vector<int>& oldToNew);

    /** @brief Swaps tile indices `tileA` and `tileB` inside `tileMasks` and `emptyTile`. */
    void swapTileIndices(uint16_t tileA, uint16_t tileB);

    /** @brief Drops any tile mask entries with `tile >= maxTiles` and clamps `emptyTile`. */
    void clampTileIndices(int maxTiles);

    [[nodiscard]] bool operator==(const TerrainSet& other) const noexcept
    {
        return name == other.name
            && matchType == other.matchType
            && emptyTile == other.emptyTile
            && terrains == other.terrains
            && tileMasks == other.tileMasks;
    }

    [[nodiscard]] bool operator!=(const TerrainSet& other) const noexcept
    {
        return !(*this == other);
    }
};

/** @brief One cell update produced by the terrain autotiling solver. */
struct TerrainCellUpdate {
    QPoint coord;
    uint16_t tileIndex = 0U;

    [[nodiscard]] bool operator==(const TerrainCellUpdate& other) const noexcept
    {
        return coord == other.coord && tileIndex == other.tileIndex;
    }
};

/**
 * @brief Computes tile updates for painting (or erasing) `terrainId` at `center` on `map`.
 *
 * - For `kEdge4`: updates `center` and its 4 cardinal neighbors (`N, E, S, W`) so
 *   connected edges match neighboring cells of the same terrain, falling back to
 *   the closest-Hamming-distance tagged tile when a tileset defines fewer than 16 patterns.
 * - For `kCorner4`: sets all 4 corners of `center` to `terrainId` (or `0` when
 *   erasing) and reconciles touching corners on the 8 surrounding neighbors.
 *
 * @param map Row-major `mapSize.width() * mapSize.height()` tile-index buffer.
 * @param mapSize Map dimensions (`width > 0 && height > 0`).
 * @param maxTiles Upper exclusive bound on valid tile indices (`1..4096`).
 * @param set Active TerrainSet defining tile patterns.
 * @param center Map cell coordinate clicked or dragged over.
 * @param terrainId 1-based terrain ID (`1..set.terrains.size()`), ignored when `erase == true`.
 * @param erase When true, clears terrain at `center` (writes `set.emptyTile` / corner `0`).
 * @return List of `(coord, newTileIndex)` edits that actually change `map`.
 */
[[nodiscard]] std::vector<TerrainCellUpdate> ComputeTerrainPaintUpdates(
    const std::vector<uint16_t>& map,
    const QSize& mapSize,
    int maxTiles,
    const TerrainSet& set,
    const QPoint& center,
    uint8_t terrainId,
    bool erase = false);

/** @brief Serializes a project's TerrainSets into a v6 `"TRRN"` metadata chunk payload. */
[[nodiscard]] QByteArray SerializeTerrainSetsChunk(const std::vector<TerrainSet>& sets);

/** @brief Deserializes a v6 `"TRRN"` metadata chunk payload, clamping tile indices to `maxTiles`. */
[[nodiscard]] bool DeserializeTerrainSetsChunk(
    const QByteArray& payload,
    int maxTiles,
    std::vector<TerrainSet>* outSets);

} // namespace vchar64
