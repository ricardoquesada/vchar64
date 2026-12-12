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

#pragma once

/**
 * @file tileatlascache.h
 * @brief Dirty-tracked contiguous `QImage` tile sheet cache for O(1) viewport blitting.
 *
 * Replaces legacy per-tile `QImage` arrays with a single
 * `QImage::Format_ARGB32_Premultiplied` sprite sheet backed by a 4,096-bit dirty set
 * and a dynamic reverse `char -> tiles` lookup index (`_charToTiles`).
 */

#include <array>
#include <bitset>
#include <cstdint>
#include <vector>

#include <QImage>
#include <QRect>
#include <QSize>

#include "state.h"

/**
 * @brief Dirty-tracked `QImage` tile sheet cache (`16`, `32`, or `64` columns) for headless and UI tile rendering.
 *
 * Automatically invalidates all tile slots (up to `kMaxTiles = 4096`) whenever the bound
 * `const State*` pointer (MDI active-document switch), global `Palette::activePalette()`,
 * tile dimensions, layout mode, tile count, active charset capacity, interleaving, or global
 * VIC-II color/mode registers change.
 */
class TileAtlasCache {
public:
    static constexpr int kMaxTiles = State::kMaxBitmapTiles;

    TileAtlasCache() = default;

    /** @brief Marks a single tile slot (`0..kMaxTiles - 1`) for re-rasterization on the next `sync()`. */
    void markTileDirty(int tileIndex) noexcept;

    /** @brief Marks every tile referencing `effectiveChar` dirty using the cached reverse index. */
    void markCharDirty(int effectiveChar) noexcept;

    /**
     * @brief Marks all tiles referencing any character in `[firstChar, firstChar + charCount)` dirty.
     *
     * Rebuilds `_charToTiles` if `_cachedTileTableRevision != state.tileTableRevision()` before
     * resolving dirty tile indices, or falls back to `markAllDirty()` if unbound/all-dirty.
     */
    void markTilesDirtyForChars(int firstChar, int charCount, const State& state) noexcept;

    /** @brief Marks all tile slots dirty after bulk charset, color, or mode updates. */
    void markAllDirty() noexcept;

    /**
     * @brief Synchronizes the backing `QImage` atlas against `state`, rasterizing only dirty tiles.
     * @param state Source document whose charset, tile properties, and VIC-II pens drive rendering.
     */
    void sync(const State& state);

    /** @brief Returns the premultiplied ARGB32 sprite sheet updated by the most recent `sync()`. */
    [[nodiscard]] const QImage& atlasImage() const noexcept
    {
        return _atlas;
    }

    /**
     * @brief Returns a lazily initialized premultiplied ARGB32 sprite sheet forced to C64 color `color & 0x0F`.
     *
     * Calls `sync(state)` if the bound document or shared rendering context changed.
     * Used in Text/ECM `State::FOREGROUND_COLOR_PER_CHAR` mode so `MapWidget` and
     * `ImportVICEScreenRAMWidget` can blit per-cell foreground colors (`0..15`)
     * without thrashing the base `_atlas`. Bitmap `PER_CHAR` mode bypasses color layers
     * and rasterizes visible cells directly via `DocumentImageRenderer::drawTileToImage()`.
     */
    [[nodiscard]] const QImage& atlasImageForColor(const State& state, int color);

    /**
     * @brief Returns the pixel sub-rectangle inside `atlasImage()` for `tileIndex`
     *        (clamped safely to `[0, maxTiles - 1]`).
     */
    [[nodiscard]] QRect sourceRectForTile(int tileIndex) const noexcept;

    /** @brief Returns the active atlas grid column count (`16` for `<= 256`, `32` for `<= 1,024`, `64` for `> 1,024` tiles). */
    [[nodiscard]] int columns() const noexcept
    {
        return _columns;
    }

    /** @brief Returns `true` if `tileIndex` is scheduled for re-rasterization on the next `sync()`. */
    [[nodiscard]] bool isTileDirty(int tileIndex) const noexcept;

    /** @brief Returns `true` if the lazy per-color layer for `color & 0x0F` has been allocated. */
    [[nodiscard]] bool isColorLayerInitialized(int color) const noexcept;

    /** @brief Returns the number of tiles rasterized during the most recent `sync()` call (for testing). */
    [[nodiscard]] int lastSyncedTileCount() const noexcept
    {
        return _lastSyncedTileCount;
    }

private:
    struct AtlasContext {
        const State* state = nullptr;
        int paletteIndex = -1;
        QSize tileSize { 0, 0 };
        int interleaved = 0;
        State::TileLayoutMode layoutMode = State::TILE_LAYOUT_FORMULA;
        int tileCount = 0;
        int activeCharCount = 256;
        State::CharacterMode characterMode = State::CHARACTER_MODE_HIRES;
        State::ForegroundColorMode fgMode = State::FOREGROUND_COLOR_GLOBAL;
        int bgColor = -1;
        int mc1Color = -1;
        int mc2Color = -1;
        int bg3Color = -1;
        int globalFgColor = -1;

        [[nodiscard]] bool operator==(const AtlasContext&) const = default;
    };

    struct ColorLayer {
        QImage atlas;
        std::bitset<kMaxTiles> dirty_tiles { };
        bool initialized = false;
    };

    [[nodiscard]] static AtlasContext captureAtlasContext(const State& state) noexcept;
    [[nodiscard]] static bool hasSharedContextChanged(
        const AtlasContext& cached,
        const AtlasContext& current) noexcept;
    [[nodiscard]] static bool hasGlobalForegroundChanged(
        const AtlasContext& cached,
        const AtlasContext& current) noexcept;

    [[nodiscard]] bool hasContextChanged(const State& state) const noexcept;
    void rebuildReverseIndex(const State& state);
    void clearColorLayers() noexcept;
    void rasterizeTile(
        const State& state,
        QImage& targetAtlas,
        int tileIndex,
        int tw,
        int th,
        int forcedForegroundColor = -1);

    QImage _atlas;
    std::array<ColorLayer, 16> _colorLayers { };
    std::bitset<kMaxTiles> _dirtyTiles { };
    std::bitset<kMaxTiles> _tilesToExpandChars { };
    std::vector<std::vector<uint16_t>> _charToTiles;
    bool _allDirty = true;

    AtlasContext _cachedContext { };
    uint64_t _cachedTileTableRevision = 0ULL;

    int _columns = 16;
    int _maxTiles = kMaxTiles;
    int _tilePixelWidth = 8;
    int _tilePixelHeight = 8;
    int _lastSyncedTileCount = 0;
};

namespace vchar64 {
using ::TileAtlasCache;
} // namespace vchar64
