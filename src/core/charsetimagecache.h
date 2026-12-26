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

#ifndef VCHAR64_CORE_CHARSETIMAGECACHE_H_
#define VCHAR64_CORE_CHARSETIMAGECACHE_H_

#include <array>
#include <bitset>
#include <cstdint>

#include <QImage>
#include <QSize>

#include "state.h"

// Lazily rebuilt glyph sheet (`256 x (ceil(activeChars / 32) * 8)` px,
// premultiplied ARGB32) for the charset dock. Replaces per-paint rasterization
// of all glyphs with a single cached image rebuilt only when needed.
//
// `sync()` performs a full rebuild only when `invalidate()` was called, the
// bound `State` changed (MDI active-document switch), or the active palette,
// VIC-II mode, or tile-table revision changed. Single-glyph or single-tile
// edits marked via `markCharDirty()`, `markBytesDirty()`, or `markTileDirty()`
// update only the affected 8x8 glyphs in place.
//
// Example:
//   CharsetImageCache cache;
//   painter.drawImage(QPointF(2, 2), cache.sync(state)); // Rasterizes.
//   painter.drawImage(QPointF(2, 2), cache.sync(state)); // Reuses cache.
class CharsetImageCache {
public:
    CharsetImageCache() = default;

    // Not copyable or movable.
    CharsetImageCache(const CharsetImageCache&) = delete;
    CharsetImageCache& operator=(const CharsetImageCache&) = delete;

    // Forces a full sheet rebuild on the next `sync()`.
    void invalidate() noexcept
    {
        _allDirty = true;
        _dirtyChars.reset();
    }

    // Marks a single character glyph (`0..kMaxBitmapChars - 1`) for incremental
    // update.
    void markCharDirty(int charIndex) noexcept;

    // Marks every character glyph overlapped by byte range `[pos, pos + count)`
    // dirty.
    void markBytesDirty(int pos, int count) noexcept;

    // Marks every character referenced by `tileIndex` dirty for incremental
    // update.
    void markTileDirty(const State& state, int tileIndex) noexcept;

    // Returns the glyph sheet for `state` (optionally using `roomIndex`'s
    // per-room VIC-II color overrides when `roomIndex >= 0`), rebuilding or
    // patching dirty glyphs if stale. The returned reference remains valid
    // until the next `sync()`.
    const QImage& sync(const State& state, int roomIndex = -1);

    // Returns true if the most recent `sync()` performed a full sheet rebuild
    // (intended for testing).
    [[nodiscard]] bool lastSyncRebuilt() const noexcept
    {
        return _lastSyncRebuilt;
    }

    // Returns the number of character glyphs rasterized during the most recent
    // `sync()`.
    [[nodiscard]] int lastSyncedCharCount() const noexcept
    {
        return _lastSyncedCharCount;
    }

private:
    QImage _image;
    const State* _cachedState = nullptr;
    int _cachedBankIndex = -1;
    int _cachedPaletteIndex = -1;
    State::CharacterMode _cachedCharacterMode = State::CHARACTER_MODE_HIRES;
    State::ForegroundColorMode _cachedFgMode = State::FOREGROUND_COLOR_GLOBAL;
    int _cachedActiveCharCount = 0;
    QSize _cachedTileSize { 0, 0 };
    int _cachedInterleaved = 0;
    State::TileLayoutMode _cachedLayoutMode = State::TILE_LAYOUT_FORMULA;
    uint64_t _cachedTileTableRevision = 0ULL;
    std::array<int, State::PEN_MAX> _cachedRegisterColors { -1, -1, -1, -1, -1 };
    std::bitset<State::kMaxBitmapChars> _dirtyChars { };
    bool _allDirty = true;
    bool _lastSyncRebuilt = false;
    int _lastSyncedCharCount = 0;
};

#endif // VCHAR64_CORE_CHARSETIMAGECACHE_H_
