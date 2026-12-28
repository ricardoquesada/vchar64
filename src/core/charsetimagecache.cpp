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

#include "core/charsetimagecache.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QImage>

#include "core/documentimagerenderer.h"
#include "palette.h"
#include "state.h"

namespace {

constexpr unsigned int kEcmPhysicalCharMask = 0x3FU;

} // namespace

void CharsetImageCache::markCharDirty(int char_index) noexcept
{
    if (_allDirty) {
        return;
    }
    if (char_index >= 0 && char_index < State::kMaxBitmapChars) {
        _dirtyChars.set(static_cast<size_t>(char_index));
    }
}

void CharsetImageCache::markBytesDirty(int byte_offset, int byte_count) noexcept
{
    if (_allDirty || byte_count <= 0) {
        return;
    }
    const int first_char = std::max(0, byte_offset / 8);
    const int last_char = std::min(State::kMaxBitmapChars - 1, (byte_offset + byte_count - 1) / 8);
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

    const State::TileProperties tile_properties = state.getTileProperties();
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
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

const QImage& CharsetImageCache::sync(const State& state, int room_index)
{
    const int active_palette = Palette::activePalette();
    const int active_bank = state.activeBankIndex();
    const State::CharacterMode char_mode = state.characterMode();
    const State::ForegroundColorMode foreground_mode = state.getForegroundColorMode();
    const int active_chars = std::clamp(state.activeCharCount(), 1, State::kMaxBitmapChars);
    const State::TileProperties tile_properties = state.getTileProperties();
    const uint64_t tile_table_revision = state.tileTableRevision();

    std::array<int, State::PEN_MAX> register_colors { };
    for (int pen = 0; pen < State::PEN_MAX; ++pen) {
        register_colors[static_cast<size_t>(pen)] = (room_index >= 0)
            ? static_cast<int>(state.effectivePenColorForRoom(pen, room_index))
            : state.getGlobalColorForPen(pen);
    }

    const bool tile_context_affects_charset = (foreground_mode == State::FOREGROUND_COLOR_PER_TILE);
    const bool tile_context_changed = tile_context_affects_charset
        && (_cachedTileSize != tile_properties.size
            || _cachedInterleaved != tile_properties.interleaved
            || _cachedLayoutMode != tile_properties.layoutMode
            || _cachedTileTableRevision != tile_table_revision);

    const bool needs_full_rebuild = _allDirty
        || _image.isNull()
        || _cachedState != &state
        || _cachedBankIndex != active_bank
        || _cachedPaletteIndex != active_palette
        || _cachedCharacterMode != char_mode
        || _cachedFgMode != foreground_mode
        || _cachedActiveCharCount != active_chars
        || _cachedRegisterColors != register_colors
        || tile_context_changed;

    _lastSyncRebuilt = needs_full_rebuild;
    if (needs_full_rebuild) {
        // Reuse the export renderer so the dock and PNG export always agree pixel-for-pixel.
        // Because all VIC-II palette colors are opaque (alpha == 255), reinterpreting straight
        // ARGB32 as premultiplied ARGB32 is bit-identical and avoids an extra full-image copy.
        _image = DocumentImageRenderer::renderCharset(state, false, room_index);
        if (!_image.isNull() && !_image.reinterpretAsFormat(QImage::Format_ARGB32_Premultiplied)) {
            _image = _image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        }
        _cachedState = &state;
        _cachedBankIndex = active_bank;
        _cachedPaletteIndex = active_palette;
        _cachedCharacterMode = char_mode;
        _cachedFgMode = foreground_mode;
        _cachedActiveCharCount = active_chars;
        _cachedTileSize = tile_properties.size;
        _cachedInterleaved = tile_properties.interleaved;
        _cachedLayoutMode = tile_properties.layoutMode;
        _cachedTileTableRevision = tile_table_revision;
        _cachedRegisterColors = register_colors;
        _dirtyChars.reset();
        _allDirty = false;
        _lastSyncedCharCount = active_chars;
        return _image;
    }

    // Keep cached tile metadata current even when foreground_mode is not PER_TILE so a later
    // switch compares cleanly without stale fields.
    _cachedTileSize = tile_properties.size;
    _cachedInterleaved = tile_properties.interleaved;
    _cachedLayoutMode = tile_properties.layoutMode;
    _cachedTileTableRevision = tile_table_revision;

    if (!_dirtyChars.any()) {
        _lastSyncedCharCount = 0;
        return _image;
    }

    // In ECM mode, editing any physical glyph (0..63) updates all four background banks
    // (physical_char, physical_char + 64, physical_char + 128, physical_char + 192) on the 256-glyph sheet.
    if (state.isExtendedColorMode()) {
        std::bitset<State::kMaxBitmapChars> expanded { };
        for (int char_index = 0; char_index < active_chars; ++char_index) {
            if (!_dirtyChars.test(static_cast<size_t>(char_index))) {
                continue;
            }
            const int physical_char = static_cast<int>(static_cast<unsigned int>(char_index) & kEcmPhysicalCharMask);
            for (int bank = 0; bank < 4; ++bank) {
                const int logical_char = (bank * State::ECM_CHAR_COUNT) + physical_char;
                if (logical_char < active_chars) {
                    expanded.set(static_cast<size_t>(logical_char));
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
    DocumentImageRenderer::drawCharsetChars(state, _image, dirty_indices, false, room_index);
    _dirtyChars.reset();
    _lastSyncedCharCount = static_cast<int>(dirty_indices.size());
    return _image;
}
