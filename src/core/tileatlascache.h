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

#ifndef VCHAR64_CORE_TILEATLASCACHE_H_
#define VCHAR64_CORE_TILEATLASCACHE_H_

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QImage>
#include <QRect>
#include <QSize>

#include "state.h"

// Dirty-tracked contiguous `QImage::Format_ARGB32_Premultiplied` tile sheet
// cache (16, 32, or 64 columns) for O(1) viewport blitting and headless tile
// rendering, backed by a 4,096-bit dirty set and a dynamic reverse char-to-tile
// lookup index (`_charToTiles`).
//
// Invalidates all tile slots (up to `kMaxTiles = 4,096`) when the bound
// `const State*`, global `Palette::activePalette()`, tile geometry, layout
// mode, tile count, active charset capacity, interleaving, or global VIC-II
// registers change. Enforces a 64 MiB base atlas cap and a 16 MiB per-color
// layer cap, releasing cached sheets in O(1) when exceeded.
class TileAtlasCache {
public:
    static constexpr int kMaxTiles = State::kMaxBitmapTiles;
    // Maximum base atlas pixel count (16M pixels = 64 MiB ARGB32).
    static constexpr size_t kMaxAtlasPixels = 16ULL * 1024ULL * 1024ULL;
    // Maximum per-color atlas layer pixel count (4M pixels = 16 MiB ARGB32).
    static constexpr size_t kMaxColorLayerPixels = 4ULL * 1024ULL * 1024ULL;

    TileAtlasCache() = default;

    // Not copyable or movable.
    TileAtlasCache(const TileAtlasCache&) = delete;
    TileAtlasCache& operator=(const TileAtlasCache&) = delete;

    // Returns true when the contiguous tile sheet for `bankIndex` (or the active
    // bank when `bankIndex < 0`) fits within `kMaxAtlasPixels` (or
    // `kMaxColorLayerPixels` when `forColorLayer` is true).
    [[nodiscard]] static bool canCacheAtlas(
        const State& state,
        bool forColorLayer = false,
        int bankIndex = -1) noexcept;

    // Marks a single tile slot (`0..kMaxTiles - 1`) for re-rasterization on the
    // next `sync()`.
    void markTileDirty(int tileIndex) noexcept;

    // Marks all tiles referencing any character in
    // `[firstChar, firstChar + charCount)` dirty. Rebuilds `_charToTiles` if
    // `_cachedTileTableRevision != state.tileTableRevision()` before resolving
    // dirty tile indices, or falls back to `markAllDirty()` if unbound or
    // already fully dirty.
    void markTilesDirtyForChars(int firstChar, int charCount, const State& state);

    // Marks all tile slots dirty after bulk charset, color, or mode updates.
    void markAllDirty() noexcept;

    // Releases all lazily allocated per-color atlas layers without clearing the
    // base atlas.
    void clearColorLayers() noexcept;

    // Releases the base atlas, all per-color layers, and the reverse
    // char-to-tile index.
    void clear() noexcept;

    // Synchronizes the backing `QImage` atlas against `state` (optionally using
    // `roomIndex`'s per-room VIC-II color overrides when `roomIndex >= 0`),
    // rasterizing only dirty tiles. Releases all cached sheets and
    // `_charToTiles` without allocating when `!canCacheAtlas(state, false)`.
    void sync(const State& state, int roomIndex = -1, int bankIndex = -1);

    // Returns the premultiplied ARGB32 sprite sheet from the latest `sync()`,
    // or a null image if over cap.
    [[nodiscard]] const QImage& atlasImage() const noexcept
    {
        return _atlas;
    }

    // Returns a lazily initialized premultiplied ARGB32 sprite sheet forced to
    // C64 color `color & 0x0F`. Returns an empty `QImage` without syncing
    // `_atlas` when `!canCacheAtlas(state, true, effectiveBank)`. Calls
    // `sync(state, effectiveRoom, effectiveBank)` if the bound document or
    // shared rendering context changed. When `roomIndex` or `bankIndex` is `< 0`,
    // preserves the room/explicit-bank context established by the most recent
    // `sync()` on `state` (falling back to `state.activeBankIndex()` when `sync()`
    // was not bound to an explicit bank). Used in Text and ECM
    // `State::FOREGROUND_COLOR_PER_CHAR` modes so `MapWidget` blits per-cell
    // foreground colors (0..15) without thrashing `_atlas`. Bitmap `PER_CHAR`
    // mode bypasses color layers and renders directly.
    [[nodiscard]] const QImage& atlasImageForColor(
        const State& state,
        int color,
        int roomIndex = -1,
        int bankIndex = -1);

    // Returns the pixel sub-rectangle inside `atlasImage()` for `tileIndex`,
    // clamped safely to `[0, maxTiles - 1]`.
    [[nodiscard]] QRect sourceRectForTile(int tileIndex) const noexcept;

    // Returns the active atlas grid column count (16 for <= 256, 32 for
    // <= 1,024, and 64 for > 1,024 tiles).
    [[nodiscard]] int columns() const noexcept
    {
        return _columns;
    }

    // Returns true if `tileIndex` is scheduled for re-rasterization on the next
    // `sync()`.
    [[nodiscard]] bool isTileDirty(int tileIndex) const noexcept;

    // Returns true if the lazy per-color layer for `color & 0x0F` has been
    // allocated.
    [[nodiscard]] bool isColorLayerInitialized(int color) const noexcept;

    // Returns the number of tiles rasterized during the most recent `sync()`
    // call (intended for testing).
    [[nodiscard]] int lastSyncedTileCount() const noexcept
    {
        return _lastSyncedTileCount;
    }

private:
    struct AtlasContext {
        const State* state = nullptr;
        int roomIndex = -1;
        int bankIndex = 0;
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
        std::bitset<kMaxTiles> dirtyTiles { };
        bool initialized = false;
    };

    [[nodiscard]] static AtlasContext captureAtlasContext(
        const State& state,
        int roomIndex = -1,
        int bankIndex = -1) noexcept;
    [[nodiscard]] static bool hasSharedContextChanged(
        const AtlasContext& cached,
        const AtlasContext& current) noexcept;
    [[nodiscard]] static bool hasGlobalForegroundChanged(
        const AtlasContext& cached,
        const AtlasContext& current) noexcept;

    [[nodiscard]] bool hasContextChanged(const State& state, int roomIndex = -1, int bankIndex = -1) const noexcept;
    // Rebuilds `_charToTiles` and per-tile FNV-1a signatures for `bankIndex`.
    // Returns true when prior signatures for the same state, bank, and tile
    // geometry were diffed and modified tiles were marked in `_dirtyTiles`.
    [[nodiscard]] bool rebuildReverseIndex(const State& state, int bankIndex = -1);
    void rasterizeTile(
        const State& state,
        QImage& targetAtlas,
        int tileIndex,
        int tileWidth,
        int tileHeight,
        int forcedForegroundColor = -1,
        int roomIndex = -1,
        int bankIndex = -1);

    QImage _atlas;
    // Member empty image returned by `atlasImageForColor()` on over-cap or OOM
    // bailouts, avoiding a function-local static `QImage` with non-trivial
    // teardown ordering.
    QImage _nullAtlas;
    std::array<ColorLayer, 16> _colorLayers { };
    std::bitset<kMaxTiles> _dirtyTiles { };
    std::bitset<kMaxTiles> _tilesToExpandChars { };
    std::vector<std::vector<uint16_t>> _charToTiles;
    // Per-tile 64-bit FNV-1a sub-char layout hashes used to dirty only modified
    // tiles when `tileTableRevision()` advances without a full rebuild.
    std::array<uint64_t, kMaxTiles> _tileSignatures { };
    bool _hasTileSignatures = false;
    bool _allDirty = true;

    AtlasContext _cachedContext { };
    bool _hasExplicitBank = false;
    uint64_t _cachedTileTableRevision = 0ULL;

    int _columns = 16;
    int _maxTiles = kMaxTiles;
    int _tilePixelWidth = 8;
    int _tilePixelHeight = 8;
    int _lastSyncedTileCount = 0;
};

#endif // VCHAR64_CORE_TILEATLASCACHE_H_
