/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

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

// Clipboard cut and paste routines for State (chars, tiles, and maps).

#include "state.h"

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <QDebug>
#include <QPoint>
#include <QUndoStack>

#include "commands.h"
#include "core/binaryio.h"
#include "core/clipboardcodec.h"

namespace {

using vchar64::MapLinearIndex;
using vchar64::TileTableOffset;

} // namespace

void State::paste(int offset, const ClipboardPayload& payload, bool tile_refs_only)
{
    if (payload.count <= 0 || payload.blockSize <= 0) {
        return;
    }
    if (payload.type == CopyRange::TILES && payload.tileProperties.size != _tileProperties.size) {
        qWarning() << "Cannot paste tiles with mismatched dimensions:"
                   << payload.tileProperties.size << "vs" << _tileProperties.size;
        return;
    }
    if (payload.type == CopyRange::MAP && payload.mapCells.empty()) {
        return;
    }
    _undoStack->push(new PasteCommand(this, offset, payload, tile_refs_only));
}

void State::cut(const CopyRange& copy_range)
{
    if (copy_range.count <= 0 || copy_range.blockSize <= 0) {
        return;
    }
    _undoStack->push(new CutCommand(this, copy_range));
}

void State::_pasteCharsPayload(int dst_char_start, const ClipboardPayload& payload)
{
    const int src_char_count = static_cast<int>(payload.charset.size() / 8U);
    const int dst_char_count = activeCharCount();
    if (payload.type != CopyRange::CHARS
        || src_char_count <= 0
        || dst_char_start < 0 || dst_char_start >= dst_char_count
        || payload.offset < 0 || payload.offset >= src_char_count
        || payload.blockSize <= 0 || payload.count <= 0) {
        return;
    }

    const bool was_multicolor = shouldBeDisplayedInMulticolor2(_tileIndex);
    const int stride = payload.blockSize + std::max(0, payload.skip);

    int dst_char = dst_char_start;
    int src_char = payload.offset;
    int remaining = payload.count;

    bool any_char_color_updated = false;
    bool any_char_material_updated = false;

    while (remaining > 0 && dst_char < dst_char_count && src_char < src_char_count) {
        const int chars_to_copy = std::min({ payload.blockSize,
            dst_char_count - dst_char,
            src_char_count - src_char });
        if (chars_to_copy <= 0) {
            break;
        }
        if (isExtendedColorMode()) {
            for (int col = 0; col < chars_to_copy; ++col) {
                const int effective_dst = effectiveCharIndex(dst_char + col);
                const size_t src_char_index = static_cast<size_t>(src_char + col);
                const size_t dst_char_index = static_cast<size_t>(dst_char + col);
                std::memcpy(
                    _charset.data() + static_cast<size_t>(effective_dst) * 8U,
                    payload.charset.data() + src_char_index * 8U,
                    8U);
                if (src_char_index < payload.tileColors.size() && dst_char_index < _tileColors.size()) {
                    _tileColors[dst_char_index] = static_cast<uint8_t>(payload.tileColors[src_char_index] & 0x0FU);
                }
                if (src_char_index < payload.charColors.size() && dst_char_index < _charColors.size()) {
                    _charColors[dst_char_index] = static_cast<uint8_t>(payload.charColors[src_char_index] & 0x0FU);
                    any_char_color_updated = true;
                }
                if (src_char_index < payload.charMaterials.size()) {
                    setCharMaterialDirect(dst_char + col, payload.charMaterials[src_char_index]);
                    any_char_material_updated = true;
                }
                emit bytesUpdated(effective_dst * 8, 8);
            }
        } else {
            const int bytes_to_copy = chars_to_copy * 8;
            std::memcpy(
                _charset.data() + static_cast<size_t>(dst_char) * 8U,
                payload.charset.data() + static_cast<size_t>(src_char) * 8U,
                static_cast<size_t>(bytes_to_copy));

            for (int col = 0; col < chars_to_copy; ++col) {
                const size_t src_char_index = static_cast<size_t>(src_char + col);
                const size_t dst_char_index = static_cast<size_t>(dst_char + col);
                if (src_char_index < payload.tileColors.size() && dst_char_index < _tileColors.size()) {
                    _tileColors[dst_char_index] = static_cast<uint8_t>(payload.tileColors[src_char_index] & 0x0FU);
                }
                if (src_char_index < payload.tileScreenColors.size() && dst_char_index < _tileScreenColors.size()) {
                    _tileScreenColors[dst_char_index] = payload.tileScreenColors[src_char_index];
                }
                if (src_char_index < payload.charColors.size() && dst_char_index < _charColors.size()) {
                    _charColors[dst_char_index] = static_cast<uint8_t>(payload.charColors[src_char_index] & 0x0FU);
                    any_char_color_updated = true;
                }
                if (isBitmapMode() && src_char_index < payload.charScreenColors.size()) {
                    setCharScreenColorDirect(dst_char + col, payload.charScreenColors[src_char_index]);
                    any_char_color_updated = true;
                }
                if (src_char_index < payload.charMaterials.size()) {
                    setCharMaterialDirect(dst_char + col, payload.charMaterials[src_char_index]);
                    any_char_material_updated = true;
                }
            }

            emit bytesUpdated(dst_char * 8, bytes_to_copy);
        }

        dst_char += stride;
        src_char += stride;
        --remaining;
    }

    emit charsetUpdated();
    if (any_char_color_updated) {
        emit charColorUpdated(-1);
    }
    if (any_char_material_updated) {
        emit charMaterialUpdated(-1);
    }
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    const bool is_multicolor_now = shouldBeDisplayedInMulticolor2(_tileIndex);
    if (was_multicolor != is_multicolor_now) {
        emit multicolorModeToggled(is_multicolor_now);
    }
    emit contentsChanged();
}

void State::_pasteTilesPayload(int dst_tile_start, const ClipboardPayload& payload, bool tile_refs_only)
{
    if (payload.type != CopyRange::TILES
        || dst_tile_start < 0 || dst_tile_start >= maxTiles()
        || payload.offset < 0 || payload.blockSize <= 0 || payload.count <= 0) {
        return;
    }

    if (payload.tileProperties.size != _tileProperties.size) {
        qWarning() << "Tile paste skipped due to size mismatch:"
                   << payload.tileProperties.size << "vs" << _tileProperties.size;
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int tile_area = tile_width * tile_height;
    if (tile_area <= 0 || tile_area > kMaxTileArea) {
        return;
    }

    const int src_char_count = static_cast<int>(payload.charset.size() / 8U);
    if (!tile_refs_only && src_char_count <= 0) {
        return;
    }
    const int dst_char_count = activeCharCount();
    const int src_max_tiles = (payload.tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY)
        ? std::clamp(payload.tileProperties.tileCount, 1, kMaxBitmapTiles)
        : formulaMaxTiles(payload.tileProperties, src_char_count);
    const bool src_is_arbitrary = (payload.tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY);
    const bool dst_is_arbitrary = isArbitraryTileLayout();
    const bool was_multicolor = shouldBeDisplayedInMulticolor2(_tileIndex);

    std::bitset<kMaxBitmapChars> copied_effective_chars;
    int src_skip = 0;
    int dst_skip = 0;
    int remaining = payload.count;
    bool any_table_updated = false;

    while (remaining > 0) {
        for (int col = 0; col < payload.blockSize; ++col) {
            const int src_tile = payload.offset + col + src_skip;
            const int dst_tile = dst_tile_start + col + dst_skip;
            if (src_tile < 0 || src_tile >= src_max_tiles || dst_tile < 0 || dst_tile >= maxTiles()) {
                break;
            }

            if (static_cast<size_t>(src_tile) < payload.tileColors.size()
                && static_cast<size_t>(dst_tile) < _tileColors.size()) {
                _tileColors[static_cast<size_t>(dst_tile)] = static_cast<uint8_t>(
                    payload.tileColors[static_cast<size_t>(src_tile)] & 0x0FU);
            }
            if (static_cast<size_t>(src_tile) < payload.tileScreenColors.size()
                && static_cast<size_t>(dst_tile) < _tileScreenColors.size()) {
                _tileScreenColors[static_cast<size_t>(dst_tile)] = payload.tileScreenColors[static_cast<size_t>(src_tile)];
            }

            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    int src_char_index = -1;
                    if (src_is_arbitrary) {
                        const size_t src_offset = TileTableOffset(src_tile, sub_x, sub_y, tile_width, tile_height);
                        if (src_offset < payload.tileTable.size()) {
                            src_char_index = static_cast<int>(payload.tileTable[src_offset]);
                        }
                    } else {
                        src_char_index = formulaTileCharIndex(
                            payload.tileProperties,
                            src_tile,
                            sub_x,
                            sub_y,
                            src_char_count);
                    }

                    if (dst_is_arbitrary) {
                        const uint16_t resolved_char = (src_char_index >= 0 && src_char_index < dst_char_count)
                            ? static_cast<uint16_t>(src_char_index)
                            : uint16_t { 0U };
                        const size_t dst_offset = TileTableOffset(dst_tile, sub_x, sub_y, tile_width, tile_height);
                        if (dst_offset < _tileTable.size()) {
                            _tileTable[dst_offset] = resolved_char;
                            any_table_updated = true;
                        }
                        if (!tile_refs_only
                            && src_char_index >= 0 && src_char_index < src_char_count && src_char_index < dst_char_count
                            && static_cast<size_t>(src_char_index) * 8U + 8U <= payload.charset.size()) {
                            const int effective_char_index = effectiveCharIndex(src_char_index);
                            if (!copied_effective_chars.test(static_cast<size_t>(effective_char_index))) {
                                copied_effective_chars.set(static_cast<size_t>(effective_char_index));
                                std::copy_n(
                                    payload.charset.data() + static_cast<size_t>(src_char_index) * 8U,
                                    8U,
                                    _charset.data() + static_cast<size_t>(effective_char_index) * 8U);
                                emit bytesUpdated(effective_char_index * 8, 8);
                            }
                        }
                    } else {
                        const int dst_char_index = getTileCharIndex(dst_tile, sub_x, sub_y);
                        if (src_char_index >= 0 && src_char_index < src_char_count
                            && static_cast<size_t>(src_char_index) * 8U + 8U <= payload.charset.size()
                            && dst_char_index >= 0 && dst_char_index < dst_char_count) {
                            const int effective_dst_char = effectiveCharIndex(dst_char_index);
                            std::copy_n(
                                payload.charset.data() + static_cast<size_t>(src_char_index) * 8U,
                                8U,
                                _charset.data() + static_cast<size_t>(effective_dst_char) * 8U);
                            emit bytesUpdated(effective_dst_char * 8, 8);
                        }
                    }
                }
            }
        }
        src_skip += std::max(0, payload.skip) + payload.blockSize;
        dst_skip += std::max(0, payload.skip) + payload.blockSize;
        --remaining;
    }

    if (any_table_updated) {
        ++_tileTableRevision;
        emit tileCompositionUpdated(-1);
    }
    emit charsetUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    const bool is_multicolor_now = shouldBeDisplayedInMulticolor2(_tileIndex);
    if (was_multicolor != is_multicolor_now) {
        emit multicolorModeToggled(is_multicolor_now);
    }
    emit contentsChanged();
}

void State::_pasteMap(
    int dst_offset,
    const CopyRange& copy_range,
    const uint16_t* orig_buffer,
    const uint8_t* color_buffer,
    const uint8_t* screen_color_buffer)
{
    const int dst_width = _mapSize.width();
    const int dst_height = _mapSize.height();
    if (orig_buffer == nullptr || dst_width <= 0 || dst_height <= 0
        || dst_offset < 0 || copy_range.offset < 0
        || copy_range.blockSize <= 0 || copy_range.count <= 0) {
        return;
    }

    const uint64_t dst_total = static_cast<uint64_t>(dst_width) * static_cast<uint64_t>(dst_height);
    if (static_cast<uint64_t>(dst_offset) >= dst_total) {
        return;
    }

    const int dst_x = dst_offset % dst_width;
    const int dst_y = dst_offset / dst_width;
    const int cols_to_copy = std::clamp(copy_range.blockSize, 0, dst_width - dst_x);
    const int rows_to_copy = std::clamp(copy_range.count, 0, dst_height - dst_y);
    if (cols_to_copy <= 0 || rows_to_copy <= 0) {
        return;
    }

    const uint64_t tight_cells = static_cast<uint64_t>(copy_range.blockSize)
        * static_cast<uint64_t>(copy_range.count);
    const uint64_t row_width_cells = (copy_range.sourceRowWidth >= copy_range.blockSize)
        ? (static_cast<uint64_t>(copy_range.sourceRowWidth) * static_cast<uint64_t>(copy_range.count))
        : 0ULL;
    const bool has_explicit_row_width = (copy_range.offset == 0 && copy_range.skip <= 0)
        && (row_width_cells > 0ULL)
        && (copy_range.bufferSize > 0 && static_cast<uint64_t>(copy_range.bufferSize) == row_width_cells);
    const bool is_tight_buffer = (copy_range.offset == 0)
        && ((copy_range.bufferSize > 0 && static_cast<uint64_t>(copy_range.bufferSize) == tight_cells)
            || (copy_range.bufferSize <= 0 && copy_range.skip <= 0));
    const int src_stride = has_explicit_row_width
        ? copy_range.sourceRowWidth
        : (is_tight_buffer
                  ? copy_range.blockSize
                  : (copy_range.blockSize + std::max(0, copy_range.skip)));

    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = _mutableScreenColorMap(_mapIndex);
    const int map_bank = mapBankIndex(_mapIndex);
    const bool per_cell_banks = hasRoomBankOverrides(_mapIndex);
    const uint16_t default_max_valid_tile = static_cast<uint16_t>(
        std::max(1, maxTilesForBank(map_bank)) - 1);
    // Both Bitmap Hi-Res and Bitmap Multicolor map Screen RAM high/low nibbles
    // (`VmxHi` / `VmxLo`) to `PEN_MULTICOLOR1` and `PEN_MULTICOLOR2`, so fill
    // Text-to-Bitmap pastes with those pens only when the clipboard lacks screen
    // colors and the target map uses FOREGROUND_COLOR_PER_CHAR.
    const bool fill_default_screen_color = (foregroundColorModeForMap(_mapIndex) == FOREGROUND_COLOR_PER_CHAR);
    const uint8_t default_screen_color = packScreenColor(
        getGlobalColorForPen(PEN_MULTICOLOR1),
        getGlobalColorForPen(PEN_MULTICOLOR2));
    for (int row = 0; row < rows_to_copy; ++row) {
        const uint64_t src_row_offset = static_cast<uint64_t>(copy_range.offset)
            + static_cast<uint64_t>(row) * static_cast<uint64_t>(src_stride);
        int valid_cols = cols_to_copy;
        if (copy_range.bufferSize > 0) {
            if (src_row_offset >= static_cast<uint64_t>(copy_range.bufferSize)) {
                break;
            }
            const uint64_t available = static_cast<uint64_t>(copy_range.bufferSize) - src_row_offset;
            valid_cols = static_cast<int>(std::min<uint64_t>(static_cast<uint64_t>(cols_to_copy), available));
        }
        if (valid_cols <= 0) {
            break;
        }

        const size_t dst_row_offset = MapLinearIndex(dst_x, dst_y + row, dst_width);
        for (int col = 0; col < valid_cols; ++col) {
            const uint16_t pasted_tile = orig_buffer[static_cast<size_t>(src_row_offset) + static_cast<size_t>(col)];
            const uint16_t max_valid_tile = per_cell_banks
                ? static_cast<uint16_t>(std::max(1, maxTilesForCell(QPoint(dst_x + col, dst_y + row))) - 1)
                : default_max_valid_tile;
            active_map[dst_row_offset + static_cast<size_t>(col)] = std::min(pasted_tile, max_valid_tile);
        }
        if (color_buffer != nullptr) {
            for (int col = 0; col < valid_cols; ++col) {
                active_color_map[dst_row_offset + static_cast<size_t>(col)] = static_cast<uint8_t>(
                    color_buffer[static_cast<size_t>(src_row_offset) + static_cast<size_t>(col)] & 0x0FU);
            }
        }
        if (active_screen_map != nullptr) {
            if (screen_color_buffer != nullptr) {
                std::copy_n(
                    screen_color_buffer + static_cast<size_t>(src_row_offset),
                    static_cast<size_t>(valid_cols),
                    active_screen_map->data() + dst_row_offset);
            } else if (fill_default_screen_color) {
                std::fill_n(
                    active_screen_map->data() + dst_row_offset,
                    static_cast<size_t>(valid_cols),
                    default_screen_color);
            }
        }
    }

    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_cutChars(const CopyRange& copy_range)
{
    const int char_limit = activeCharCount();
    if (copy_range.type != CopyRange::CHARS
        || copy_range.offset < 0
        || copy_range.offset >= char_limit
        || copy_range.blockSize <= 0
        || copy_range.count <= 0) {
        return;
    }

    const int stride = copy_range.blockSize + std::max(0, copy_range.skip);
    int dst_char = copy_range.offset;
    int remaining = copy_range.count;

    while (remaining > 0 && dst_char < char_limit) {
        const int chars_to_clear = std::min(copy_range.blockSize, char_limit - dst_char);
        if (chars_to_clear <= 0) {
            break;
        }
        if (isExtendedColorMode()) {
            for (int col = 0; col < chars_to_clear; ++col) {
                const int effective_dst = effectiveCharIndex(dst_char + col);
                std::fill_n(_charset.data() + static_cast<size_t>(effective_dst) * 8U, 8U, uint8_t { 0U });
                emit bytesUpdated(effective_dst * 8, 8);
            }
        } else {
            const int bytes_to_clear = chars_to_clear * 8;
            std::fill_n(
                _charset.data() + static_cast<size_t>(dst_char) * 8U,
                static_cast<size_t>(bytes_to_clear),
                uint8_t { 0U });
            emit bytesUpdated(dst_char * 8, bytes_to_clear);
        }
        dst_char += stride;
        --remaining;
    }

    emit charsetUpdated();
    emit contentsChanged();
}

void State::_cutTiles(const CopyRange& copy_range)
{
    if (copy_range.type != CopyRange::TILES
        || copy_range.offset < 0
        || copy_range.blockSize <= 0
        || copy_range.count <= 0) {
        return;
    }

    const int row_stride = copy_range.blockSize + std::max(0, copy_range.skip);
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int total_tiles = maxTiles();
    const bool is_arbitrary = isArbitraryTileLayout();

    for (int row = 0; row < copy_range.count; ++row) {
        for (int col = 0; col < copy_range.blockSize; ++col) {
            const int tile_index = copy_range.offset + row * row_stride + col;
            if (tile_index < 0 || tile_index >= total_tiles) {
                break;
            }
            if (is_arbitrary) {
                const size_t row_offset = TileTableOffset(tile_index, 0, 0, tile_width, tile_height);
                const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
                if (row_offset + tile_area <= _tileTable.size()) {
                    std::fill_n(_tileTable.data() + row_offset, tile_area, uint16_t { 0U });
                }
            } else {
                const int char_limit = activeCharCount();
                for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                        const int char_index = getTileCharIndex(tile_index, sub_x, sub_y);
                        if (char_index >= 0 && char_index < char_limit) {
                            const int effective_char_index = effectiveCharIndex(char_index);
                            std::fill_n(
                                _charset.data() + static_cast<size_t>(effective_char_index) * 8U,
                                8U,
                                uint8_t { 0U });
                            emit bytesUpdated(effective_char_index * 8, 8);
                        }
                    }
                }
            }
        }
    }

    if (is_arbitrary) {
        ++_tileTableRevision;
        emit tileCompositionUpdated(-1);
    } else {
        emit charsetUpdated();
    }
    emit contentsChanged();
}
