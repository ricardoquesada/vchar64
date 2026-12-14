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

// Implements CharsetImageCache staleness checks, full rebuilds, and incremental glyph updates.

#include "core/charsetimagecache.h"

#include <algorithm>
#include <cstddef>
#include <vector>

#include "core/documentimagerenderer.h"
#include "palette.h"
#include "state.h"

void CharsetImageCache::markCharDirty(int char_index) noexcept
{
    if (_allDirty) {
        return;
    }
    if (char_index >= 0 && char_index < State::kMaxBitmapChars) {
        _dirtyChars.set(static_cast<size_t>(char_index));
    }
}

void CharsetImageCache::markBytesDirty(int pos, int count) noexcept
{
    if (_allDirty || count <= 0) {
        return;
    }
    const int first_char = std::max(0, pos / 8);
    const int last_char = std::min(State::kMaxBitmapChars - 1, (pos + count - 1) / 8);
    for (int char_index = first_char; char_index <= last_char; ++char_index) {
        _dirtyChars.set(static_cast<size_t>(char_index));
    }
}

void CharsetImageCache::markTileDirty(const State& state, int tile_index) noexcept
{
    if (_allDirty || _cachedState != &state) {
        invalidate();
        return;
    }
    if (tile_index < 0 || tile_index >= state.maxTiles()) {
        return;
    }

    const State::TileProperties tile_props = state.getTileProperties();
    const int tile_width = std::clamp(tile_props.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_props.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int active_chars = std::clamp(state.activeCharCount(), 1, State::kMaxBitmapChars);
    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);
            if (char_index >= 0 && char_index < active_chars) {
                _dirtyChars.set(static_cast<size_t>(char_index));
            }
        }
    }
}

const QImage& CharsetImageCache::sync(const State& state)
{
    const int active_palette = Palette::activePalette();
    const State::CharacterMode char_mode = state.characterMode();
    const State::ForegroundColorMode fg_mode = state.getForegroundColorMode();
    const int active_chars = std::clamp(state.activeCharCount(), 1, State::kMaxBitmapChars);
    const State::TileProperties tile_props = state.getTileProperties();
    const uint64_t tile_table_rev = state.tileTableRevision();

    const bool tile_context_affects_charset = (fg_mode == State::FOREGROUND_COLOR_PER_TILE);
    const bool tile_context_changed = tile_context_affects_charset
        && (_cachedTileSize != tile_props.size
            || _cachedInterleaved != tile_props.interleaved
            || _cachedLayoutMode != tile_props.layoutMode
            || _cachedTileTableRevision != tile_table_rev);

    const bool needs_full_rebuild = _allDirty
        || _image.isNull()
        || _cachedState != &state
        || _cachedPaletteIndex != active_palette
        || _cachedCharacterMode != char_mode
        || _cachedFgMode != fg_mode
        || _cachedActiveCharCount != active_chars
        || tile_context_changed;

    _lastSyncRebuilt = needs_full_rebuild;
    if (needs_full_rebuild) {
        // Reuse the export renderer so the dock and PNG export always agree pixel-for-pixel.
        // Because all VIC-II palette colors are opaque (alpha == 255), reinterpreting straight
        // ARGB32 as premultiplied ARGB32 is bit-identical and avoids an extra full-image copy.
        _image = DocumentImageRenderer::renderCharset(state, false);
        if (!_image.isNull() && !_image.reinterpretAsFormat(QImage::Format_ARGB32_Premultiplied)) {
            _image = _image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
        _cachedState = &state;
        _cachedPaletteIndex = active_palette;
        _cachedCharacterMode = char_mode;
        _cachedFgMode = fg_mode;
        _cachedActiveCharCount = active_chars;
        _cachedTileSize = tile_props.size;
        _cachedInterleaved = tile_props.interleaved;
        _cachedLayoutMode = tile_props.layoutMode;
        _cachedTileTableRevision = tile_table_rev;
        _dirtyChars.reset();
        _allDirty = false;
        _lastSyncedCharCount = active_chars;
        return _image;
    }

    // Keep cached tile metadata current even when fg_mode is not PER_TILE so a later
    // switch compares cleanly without stale fields.
    _cachedTileSize = tile_props.size;
    _cachedInterleaved = tile_props.interleaved;
    _cachedLayoutMode = tile_props.layoutMode;
    _cachedTileTableRevision = tile_table_rev;

    if (!_dirtyChars.any()) {
        _lastSyncedCharCount = 0;
        return _image;
    }

    // In ECM mode, editing any physical glyph (0..63) updates all four background banks
    // (phys, phys + 64, phys + 128, phys + 192) on the 256-glyph sheet.
    if (state.isExtendedColorMode()) {
        std::bitset<State::kMaxBitmapChars> expanded { };
        for (int char_index = 0; char_index < active_chars; ++char_index) {
            if (!_dirtyChars.test(static_cast<size_t>(char_index))) {
                continue;
            }
            const int phys = static_cast<int>(static_cast<unsigned int>(char_index) & 0x3FU);
            for (int bank = 0; bank < 4; ++bank) {
                const int logical = (bank * State::ECM_CHAR_COUNT) + phys;
                if (logical < active_chars) {
                    expanded.set(static_cast<size_t>(logical));
                }
            }
        }
        _dirtyChars = expanded;
    }

    std::vector<int> dirty_indices;
    dirty_indices.reserve(_dirtyChars.count());
    for (int char_index = 0; char_index < active_chars; ++char_index) {
        if (_dirtyChars.test(static_cast<size_t>(char_index))) {
            dirty_indices.push_back(char_index);
        }
    }
    DocumentImageRenderer::drawCharsetChars(state, _image, dirty_indices, false);
    _dirtyChars.reset();
    _lastSyncedCharCount = static_cast<int>(dirty_indices.size());
    return _image;
}
