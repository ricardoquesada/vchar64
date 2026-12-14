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
 * @file charsetimagecache.h
 * @brief Cached `256 x 64` image of all 256 glyphs for the charset dock.
 *
 * Replaces per-paint rasterization of 256 glyphs (`utilsDrawCharInPainter` x 256 on
 * every hover repaint) with a single cached image that is rebuilt only when needed.
 */

#include <bitset>
#include <cstdint>

#include <QImage>
#include <QSize>

#include "state.h"

/**
 * @brief Lazily rebuilt glyph sheet (`256 x (ceil(activeChars / 32) * 8)` px, premultiplied ARGB32).
 *
 * `sync()` performs a full rebuild only when:
 * - `invalidate()` was called,
 * - the bound `State` differs from the previous call (MDI active-document switch),
 * - the global `Palette::activePalette()` or VIC-II mode / tile-table revision changed.
 *
 * Single-glyph or single-tile edits marked via `markCharDirty()`, `markBytesDirty()`,
 * or `markTileDirty()` update only the affected `8 x 8` glyphs in place without
 * re-rasterizing the full sheet.
 *
 * Example:
 * @code
 * CharsetImageCache cache;
 * painter.drawImage(QPointF(2, 2), cache.sync(state)); // first call rasterizes
 * painter.drawImage(QPointF(2, 2), cache.sync(state)); // reuses cached image
 * @endcode
 */
class CharsetImageCache {
public:
    /** @brief Forces a full sheet rebuild on the next `sync()`. */
    void invalidate() noexcept
    {
        _allDirty = true;
        _dirtyChars.reset();
    }

    /** @brief Marks a single character glyph (`0..kMaxBitmapChars - 1`) for incremental update. */
    void markCharDirty(int charIndex) noexcept;

    /** @brief Marks every character glyph overlapped by byte range `[pos, pos + count)` dirty. */
    void markBytesDirty(int pos, int count) noexcept;

    /** @brief Marks every character referenced by `tileIndex` dirty for incremental update. */
    void markTileDirty(const State& state, int tileIndex) noexcept;

    /**
     * @brief Returns the glyph sheet for `state`, rebuilding or patching dirty glyphs if stale.
     * @param state Source document providing charset bytes and VIC-II pens.
     * @return Reference to the cached image (valid until the next `sync()`).
     */
    const QImage& sync(const State& state);

    /** @brief Returns `true` if the most recent `sync()` performed a full sheet rebuild (for testing). */
    [[nodiscard]] bool lastSyncRebuilt() const noexcept
    {
        return _lastSyncRebuilt;
    }

    /** @brief Returns the number of character glyphs rasterized during the most recent `sync()`. */
    [[nodiscard]] int lastSyncedCharCount() const noexcept
    {
        return _lastSyncedCharCount;
    }

private:
    QImage _image;
    const State* _cachedState = nullptr;
    int _cachedPaletteIndex = -1;
    State::CharacterMode _cachedCharacterMode = State::CHARACTER_MODE_HIRES;
    State::ForegroundColorMode _cachedFgMode = State::FOREGROUND_COLOR_GLOBAL;
    int _cachedActiveCharCount = 0;
    QSize _cachedTileSize { 0, 0 };
    int _cachedInterleaved = 0;
    State::TileLayoutMode _cachedLayoutMode = State::TILE_LAYOUT_FORMULA;
    uint64_t _cachedTileTableRevision = 0ULL;
    std::bitset<State::kMaxBitmapChars> _dirtyChars { };
    bool _allDirty = true;
    bool _lastSyncRebuilt = false;
    int _lastSyncedCharCount = 0;
};
