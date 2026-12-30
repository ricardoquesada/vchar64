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

// Tile and character pixel-editing transforms for State (invert, clear, flip,
// reflect, rotate, cyclic shift, flood fill, pen swap, and pixel painting).

#include "state.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <QList>
#include <QObject>
#include <QPoint>
#include <QUndoStack>

#include "commands.h"
#include "core/binaryio.h"

namespace {

using vchar64::TileTableOffset;

constexpr std::array<uint8_t, 8> kMulticolorMasks = {
    192U, 192U, 48U, 48U, 12U, 12U, 3U, 3U
};

// Writes one pixel (1 bit in Hi-Res/ECM, 2-bit pair in Multicolor) for
// `position` inside `tile_index`, resolving the sub-character via
// `state.getTileCharIndex()`. Returns true if `charset` changed.
bool WriteTilePixelPen(
    const State& state,
    State::CharsetBuffer& charset,
    int tile_index,
    const QPoint& position,
    int pen,
    bool is_extended_color_mode) noexcept
{
    const int pixel_x = position.x();
    const int pixel_y = position.y();
    const State::TileProperties tile_properties = state.tileProperties();
    const int max_pixel_x = tile_properties.size.width() * 8;
    const int max_pixel_y = tile_properties.size.height() * 8;
    if (pixel_x < 0 || pixel_x >= max_pixel_x || pixel_y < 0 || pixel_y >= max_pixel_y) {
        return false;
    }

    const int bit_index = (pixel_x % 8) + (pixel_y % 8) * 8;
    const int char_index = state.getTileCharIndex(tile_index, pixel_x / 8, pixel_y / 8);
    if (char_index < 0 || char_index >= state.activeCharCount()) {
        return false;
    }

    const bool is_multicolor = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF)
        ? state.shouldBeDisplayedInMulticolorForCharInActiveRoom(char_index)
        : state.shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
    const int physical_char_index = is_extended_color_mode
        ? static_cast<int>(static_cast<unsigned int>(char_index) & 0x3FU)
        : char_index;
    const size_t byte_index = static_cast<size_t>(physical_char_index) * 8U
        + static_cast<size_t>(bit_index / 8);
    if (byte_index >= charset.size()) {
        return false;
    }
    const unsigned int bit_in_row = static_cast<unsigned int>(bit_index % 8);

    uint8_t and_mask = 0U;
    uint8_t or_mask = 0U;
    if (!is_multicolor) {
        const unsigned int shift = 7U - bit_in_row;
        // In 1bpp modes (Hi-Res, ECM, and Bitmap Hi-Res), PEN_FOREGROUND sets bit 1;
        // in Bitmap Hi-Res, PEN_MULTICOLOR1 (VmxHi) also sets bit 1.
        const bool is_foreground_bit = (pen == State::PEN_FOREGROUND)
            || (state.isBitmapHiResMode() && pen == State::PEN_MULTICOLOR1);
        const unsigned int bit_value = is_foreground_bit ? 1U : 0U;
        and_mask = static_cast<uint8_t>(1U << shift);
        or_mask = static_cast<uint8_t>(bit_value << shift);
    } else {
        const unsigned int shift = (7U - bit_in_row) & 0xFEU;
        and_mask = kMulticolorMasks[bit_in_row];
        or_mask = static_cast<uint8_t>((static_cast<unsigned int>(pen) & 0x03U) << shift);
    }

    uint8_t updated = static_cast<uint8_t>(charset[byte_index] & static_cast<uint8_t>(~and_mask));
    updated = static_cast<uint8_t>(updated | or_mask);
    if (updated == charset[byte_index]) {
        return false;
    }

    charset[byte_index] = updated;
    return true;
}

// Returns true if swapping `pen_a` and `pen_b` across `char_indices` (using
// `source_tile_index` when tile-scoped) will mutate at least one byte in `state`.
[[nodiscard]] bool WouldCharsSwapPensModify(
    const State& state,
    const std::vector<int>& char_indices,
    int pen_a,
    int pen_b,
    int source_tile_index) noexcept
{
    if (char_indices.empty() || pen_a == pen_b
        || pen_a < 0 || pen_a >= State::PEN_MAX || pen_b < 0 || pen_b >= State::PEN_MAX) {
        return false;
    }
    const int char_limit = state.activeCharCount();
    const State::CharsetBuffer& charset = state.charset();
    const unsigned int multicolor_a = static_cast<unsigned int>(pen_a) & 0x03U;
    const unsigned int multicolor_b = static_cast<unsigned int>(pen_b) & 0x03U;
    const bool a_is_fg1 = (pen_a == State::PEN_FOREGROUND)
        || (state.isBitmapHiResMode() && pen_a == State::PEN_MULTICOLOR1);
    const bool b_is_fg1 = (pen_b == State::PEN_FOREGROUND)
        || (state.isBitmapHiResMode() && pen_b == State::PEN_MULTICOLOR1);

    for (const int raw_char : char_indices) {
        if (raw_char < 0 || raw_char >= char_limit) {
            continue;
        }
        const int physical_char = state.effectiveCharIndex(raw_char);
        if (physical_char < 0 || physical_char >= char_limit) {
            continue;
        }
        const bool is_multicolor = (source_tile_index >= 0
                                       && state.getForegroundColorMode() != State::FOREGROUND_COLOR_PER_CHAR_DEF)
            ? state.shouldBeDisplayedInMulticolorInActiveRoom(source_tile_index)
            : state.shouldBeDisplayedInMulticolorForCharInActiveRoom(raw_char);
        if (!is_multicolor) {
            if (a_is_fg1 != b_is_fg1) {
                return true;
            }
            continue;
        }
        if (multicolor_a == multicolor_b) {
            continue;
        }
        const size_t base = static_cast<size_t>(physical_char) * 8U;
        for (size_t row = 0U; row < 8U; ++row) {
            const uint8_t src = charset[base + row];
            for (unsigned int shift = 0U; shift < 8U; shift += 2U) {
                const unsigned int bits = (static_cast<unsigned int>(src) >> shift) & 0x03U;
                if (bits == multicolor_a || bits == multicolor_b) {
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace

bool State::canRotateTile(int tile_index) const noexcept
{
    if (!isValidTileIndex(tile_index)) {
        return false;
    }
    // 90-degree in-place rotation requires an N x N character grid where every
    // sub-cell maps to a valid character; rotating partial Formulaic tiles would
    // drop valid glyphs into unmapped (-1) slots and overwrite live glyphs with 0.
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    if (tile_width != tile_height) {
        return false;
    }
    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            if (getTileCharIndex(tile_index, sub_x, sub_y) < 0) {
                return false;
            }
        }
    }
    // VIC-II Multicolor glyphs are 4x8 double-wide pixels (2:1 aspect ratio);
    // rotating 4x8 into 8x4 cannot map losslessly back onto 2-bit pixel pairs.
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF
        && _characterMode == CHARACTER_MODE_MULTICOLOR) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int sub_char = getTileCharIndex(tile_index, sub_x, sub_y);
                if (sub_char >= 0 && shouldBeDisplayedInMulticolorForCharInActiveRoom(sub_char)) {
                    return false;
                }
            }
        }
    } else if (shouldBeDisplayedInMulticolorInActiveRoom(tile_index)) {
        return false;
    }
    // In ECM, tiles whose sub-characters alias the same physical glyph cannot
    // be rotated or undone losslessly in place.
    if (hasAliasedSubChars(tile_index)) {
        return false;
    }
    return true;
}

uint8_t State::reverseCharRowBits(uint8_t row_byte, bool is_multicolor_tile) noexcept
{
    if (is_multicolor_tile) {
        // Swap 2-bit pixel pairs [7:6]<->[1:0] and [5:4]<->[3:2] intact so
        // Multicolor pen codes 01 ($D022) and 10 ($D023) never transpose.
        return static_cast<uint8_t>(
            ((row_byte & 0x03U) << 6U)
            | ((row_byte & 0x0CU) << 2U)
            | ((row_byte & 0x30U) >> 2U)
            | ((row_byte & 0xC0U) >> 6U));
    }

    uint8_t reversed = 0U;
    for (unsigned int bit = 0U; bit < 8U; ++bit) {
        reversed = static_cast<uint8_t>(
            reversed | (((static_cast<unsigned int>(row_byte) >> bit) & 0x01U) << (7U - bit)));
    }
    return reversed;
}

void State::tilePaint(int tile_index, const QPoint& point, int pen, bool mergeable)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    _undoStack->push(new PaintTileCommand(this, tile_index, point, pen, mergeable));
}

void State::tilePaintPixels(int tile_index, const QList<QPoint>& points, int pen, bool mergeable)
{
    if (!isValidTileIndex(tile_index) || points.isEmpty() || pen < 0 || pen >= PEN_MAX) {
        return;
    }
    _undoStack->push(new PaintTileCommand(this, tile_index, points, pen, mergeable));
}

void State::tilePaintPixels(
    int tile_index,
    const std::vector<TilePixelPenEdit>& edits,
    bool mergeable)
{
    if (!isValidTileIndex(tile_index) || edits.empty()) {
        return;
    }
    std::vector<TilePixelPenEdit> valid_edits;
    valid_edits.reserve(edits.size());
    for (const TilePixelPenEdit& edit : edits) {
        if (edit.pen >= 0 && edit.pen < PEN_MAX) {
            valid_edits.push_back(edit);
        }
    }
    if (valid_edits.empty()) {
        return;
    }
    _undoStack->push(new PaintTileCommand(this, tile_index, std::move(valid_edits), mergeable));
}

void State::tileFloodFill(int tile_index, const QPoint& pixel_pos, int pen)
{
    if (!isValidTileIndex(tile_index) || pen < 0 || pen >= PEN_MAX) {
        return;
    }
    const int max_px_x = _tileProperties.size.width() * 8;
    const int max_px_y = _tileProperties.size.height() * 8;
    if (pixel_pos.x() < 0 || pixel_pos.x() >= max_px_x
        || pixel_pos.y() < 0 || pixel_pos.y() >= max_px_y) {
        return;
    }
    const int start_char = getTileCharIndex(tile_index, pixel_pos.x() / 8, pixel_pos.y() / 8);
    if (start_char < 0 || start_char >= activeCharCount()) {
        return;
    }
    const bool is_start_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
        ? shouldBeDisplayedInMulticolorForCharInActiveRoom(start_char)
        : shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
    const int start_x = is_start_multicolor ? (pixel_pos.x() & ~1) : pixel_pos.x();
    const int target_value = tileGetPen(tile_index, QPoint(start_x, pixel_pos.y()));
    const int replacement_value = is_start_multicolor
        ? static_cast<int>(static_cast<unsigned int>(pen) & 0x03U)
        : (((pen == PEN_FOREGROUND) || (isBitmapHiResMode() && pen == PEN_MULTICOLOR1)) ? 1 : 0);
    if (target_value == replacement_value) {
        return;
    }
    _undoStack->push(new FloodFillTileCommand(this, tile_index, pixel_pos, pen));
}

void State::tileReflectHorizontally(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ReflectTileHCommand(this, tile_index));
}

void State::tileReflectVertically(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ReflectTileVCommand(this, tile_index));
}

void State::tileSwapPens(int tile_index, int pen_a, int pen_b)
{
    if (!isValidTileIndex(tile_index) || pen_a == pen_b
        || pen_a < 0 || pen_a >= PEN_MAX || pen_b < 0 || pen_b >= PEN_MAX) {
        return;
    }
    std::vector<int> chars;
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    chars.reserve(static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height));
    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index >= 0 && char_index < activeCharCount()) {
                chars.push_back(char_index);
            }
        }
    }
    if (chars.empty() || !WouldCharsSwapPensModify(*this, chars, pen_a, pen_b, tile_index)) {
        return;
    }
    _undoStack->push(new SwapPensCommand(
        this,
        std::move(chars),
        pen_a,
        pen_b,
        QObject::tr("Swap Pens in Tile #%1").arg(tile_index),
        nullptr,
        tile_index));
}

void State::charsSwapPens(const std::vector<int>& char_indices, int pen_a, int pen_b)
{
    if (!WouldCharsSwapPensModify(*this, char_indices, pen_a, pen_b, -1)) {
        return;
    }
    _undoStack->push(new SwapPensCommand(this, char_indices, pen_a, pen_b));
}

void State::tileInvert(int tile_index)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    _undoStack->push(new InvertTileCommand(this, tile_index));
}

void State::tileClear(int tile_index)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    _undoStack->push(new ClearTileCommand(this, tile_index));
}

void State::tileFlipHorizontally(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new FlipTileHCommand(this, tile_index));
}

void State::tileFlipVertically(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new FlipTileVCommand(this, tile_index));
}

void State::tileRotate(int tile_index)
{
    if (!canRotateTile(tile_index)) {
        return;
    }
    _undoStack->push(new RotateTileCommand(this, tile_index));
}

void State::tileShiftLeft(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ShiftLeftTileCommand(this, tile_index));
}

void State::tileShiftRight(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ShiftRightTileCommand(this, tile_index));
}

void State::tileShiftUp(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ShiftUpTileCommand(this, tile_index));
}

void State::tileShiftDown(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }
    _undoStack->push(new ShiftDownTileCommand(this, tile_index));
}

int State::tileGetPen(int tile_index, const QPoint& position) const
{
    if (!isValidTileIndex(tile_index)) {
        return 0;
    }

    const int px_x = position.x();
    const int px_y = position.y();
    const int max_px_x = _tileProperties.size.width() * 8;
    const int max_px_y = _tileProperties.size.height() * 8;
    if (px_x < 0 || px_x >= max_px_x || px_y < 0 || px_y >= max_px_y) {
        return 0;
    }

    const int bit_index = (px_x % 8) + (px_y % 8) * 8;
    const int char_index = getTileCharIndex(tile_index, px_x / 8, px_y / 8);
    if (char_index < 0 || char_index >= activeCharCount()) {
        return 0;
    }

    const int effective_char = effectiveCharIndex(char_index);
    const uint8_t row_byte = _charset[static_cast<size_t>(effective_char) * 8U
        + static_cast<size_t>(bit_index / 8)];
    const unsigned int bit_in_row = static_cast<unsigned int>(bit_index % 8);

    const bool is_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
        ? shouldBeDisplayedInMulticolorForCharInActiveRoom(char_index)
        : shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
    if (!is_multicolor) {
        const unsigned int shift = 7U - bit_in_row;
        return static_cast<int>((row_byte >> shift) & 0x01U);
    }

    const unsigned int shift = (7U - bit_in_row) & 0xFEU;
    return static_cast<int>((row_byte & kMulticolorMasks[bit_in_row]) >> shift);
}

void State::_tileInvert(int tile_index)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();
    std::bitset<kMaxBitmapChars> inverted_chars;

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            const int effective_char = effectiveCharIndex(char_index);
            // Deduplicate physical glyphs so self-aliased tiles invert each glyph once and undo stays self-inverse.
            const size_t bit_pos = static_cast<size_t>(effective_char);
            if (inverted_chars.test(bit_pos)) {
                continue;
            }
            inverted_chars.set(bit_pos);
            const size_t char_base = static_cast<size_t>(effective_char) * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                _charset[char_base + row] = static_cast<uint8_t>(~_charset[char_base + row]);
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileClear(int tile_index)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    if (isArbitraryTileLayout()) {
        // Clear only this tile's _tileTable row so sibling tiles sharing the same glyphs stay intact.
        const size_t row_offset = TileTableOffset(tile_index, 0, 0, tile_width, tile_height);
        const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
        if (row_offset + tile_area <= _tileTable.size()) {
            std::fill_n(_tileTable.data() + row_offset, tile_area, uint16_t { 0U });
        }
        ++_tileTableRevision;
        emit tileCompositionUpdated(tile_index);
        emit contentsChanged();
        return;
    }

    const int char_limit = activeCharCount();
    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            std::fill_n(_charset.data() + char_base, 8U, uint8_t { 0U });
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileFlipHorizontally(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            const bool is_multicolor_char = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
                ? shouldBeDisplayedInMulticolorForCharInActiveRoom(char_index)
                : shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                _charset[char_base + row] = reverseCharRowBits(
                    _charset[char_base + row],
                    is_multicolor_char);
            }
        }
    }

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width / 2; ++x) {
            const int left_char = getTileCharIndex(tile_index, x, y);
            const int right_char = getTileCharIndex(tile_index, tile_width - 1 - x, y);
            if (left_char < 0 || left_char >= char_limit || right_char < 0 || right_char >= char_limit) {
                continue;
            }
            const size_t left_base = static_cast<size_t>(effectiveCharIndex(left_char)) * 8U;
            const size_t right_base = static_cast<size_t>(effectiveCharIndex(right_char)) * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                std::swap(_charset[left_base + row], _charset[right_base + row]);
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileFlipVertically(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            for (size_t row = 0U; row < 4U; ++row) {
                std::swap(_charset[char_base + row], _charset[char_base + (7U - row)]);
            }
        }
    }

    for (int y = 0; y < tile_height / 2; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int top_char = getTileCharIndex(tile_index, x, y);
            const int bottom_char = getTileCharIndex(tile_index, x, tile_height - 1 - y);
            if (top_char < 0 || top_char >= char_limit || bottom_char < 0 || bottom_char >= char_limit) {
                continue;
            }
            const size_t top_base = static_cast<size_t>(effectiveCharIndex(top_char)) * 8U;
            const size_t bottom_base = static_cast<size_t>(effectiveCharIndex(bottom_char)) * 8U;
            for (size_t row = 0U; row < 8U; ++row) {
                std::swap(_charset[top_base + row], _charset[bottom_base + row]);
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileReflectHorizontally(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int pixel_width = _tileProperties.size.width() * 8;
    const int pixel_height = _tileProperties.size.height() * 8;
    const int half_width = pixel_width / 2;
    const bool is_extended_color_mode = isExtendedColorMode();
    bool any_changed = false;

    for (int y = 0; y < pixel_height; ++y) {
        for (int x = 0; x < half_width; ++x) {
            const int src_char = getTileCharIndex(tile_index, x / 8, y / 8);
            if (src_char < 0 || src_char >= activeCharCount()) {
                continue;
            }
            const bool is_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
                ? shouldBeDisplayedInMulticolorForCharInActiveRoom(src_char)
                : shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
            const int raw_pen = tileGetPen(tile_index, QPoint(x, y));
            int pen = State::PEN_BACKGROUND;
            if (is_multicolor) {
                pen = raw_pen;
            } else if (raw_pen != 0) {
                pen = isBitmapHiResMode() ? State::PEN_MULTICOLOR1 : State::PEN_FOREGROUND;
            }
            const int mirror_x = pixel_width - 1 - x;
            if (WriteTilePixelPen(*this, _charset, tile_index, QPoint(mirror_x, y), pen, is_extended_color_mode)) {
                any_changed = true;
            }
        }
    }

    if (any_changed) {
        emit tileUpdated(tile_index);
        emit contentsChanged();
    }
}

void State::_tileReflectVertically(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int pixel_height = tile_height * 8;
    const int half_height = pixel_height / 2;
    const int char_limit = activeCharCount();
    bool any_changed = false;

    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
        for (int y = 0; y < half_height; ++y) {
            const int mirror_y = pixel_height - 1 - y;
            const int src_char = getTileCharIndex(tile_index, sub_x, y / 8);
            const int dst_char = getTileCharIndex(tile_index, sub_x, mirror_y / 8);
            if (src_char < 0 || src_char >= char_limit || dst_char < 0 || dst_char >= char_limit) {
                continue;
            }
            const size_t src_offset = static_cast<size_t>(effectiveCharIndex(src_char)) * 8U
                + static_cast<size_t>(y % 8);
            const size_t dst_offset = static_cast<size_t>(effectiveCharIndex(dst_char)) * 8U
                + static_cast<size_t>(mirror_y % 8);
            if (_charset[dst_offset] != _charset[src_offset]) {
                _charset[dst_offset] = _charset[src_offset];
                any_changed = true;
            }
        }
    }

    if (any_changed) {
        emit tileUpdated(tile_index);
        emit contentsChanged();
    }
}

void State::_tileFloodFill(int tile_index, const QPoint& pixel_pos, int pen)
{
    if (!isValidTileIndex(tile_index) || pen < 0 || pen >= PEN_MAX) {
        return;
    }

    const int pixel_width = _tileProperties.size.width() * 8;
    const int pixel_height = _tileProperties.size.height() * 8;
    if (pixel_pos.x() < 0 || pixel_pos.x() >= pixel_width
        || pixel_pos.y() < 0 || pixel_pos.y() >= pixel_height) {
        return;
    }

    const int start_char = getTileCharIndex(tile_index, pixel_pos.x() / 8, pixel_pos.y() / 8);
    if (start_char < 0 || start_char >= activeCharCount()) {
        return;
    }
    const bool is_start_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
        ? shouldBeDisplayedInMulticolorForCharInActiveRoom(start_char)
        : shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
    const int start_x = is_start_multicolor ? (pixel_pos.x() & ~1) : pixel_pos.x();
    const int target_value = tileGetPen(tile_index, QPoint(start_x, pixel_pos.y()));

    const int replacement_value = is_start_multicolor
        ? static_cast<int>(static_cast<unsigned int>(pen) & 0x03U)
        : (((pen == PEN_FOREGROUND) || (isBitmapHiResMode() && pen == PEN_MULTICOLOR1)) ? 1 : 0);
    if (target_value == replacement_value) {
        return;
    }

    const bool is_extended_color_mode = isExtendedColorMode();
    std::vector<uint8_t> visited(static_cast<size_t>(pixel_width) * static_cast<size_t>(pixel_height), 0U);
    std::vector<QPoint> queue;
    queue.reserve(static_cast<size_t>(pixel_width) * static_cast<size_t>(pixel_height));
    queue.emplace_back(start_x, pixel_pos.y());
    visited[static_cast<size_t>(pixel_pos.y()) * static_cast<size_t>(pixel_width) + static_cast<size_t>(start_x)] = 1U;

    bool any_changed = false;
    for (size_t head = 0U; head < queue.size(); ++head) {
        const QPoint current_pos = queue[head];
        const int current_char_index = getTileCharIndex(tile_index, current_pos.x() / 8, current_pos.y() / 8);
        if (current_char_index < 0 || current_char_index >= activeCharCount()) {
            continue;
        }
        const bool is_current_multicolor = (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)
            ? shouldBeDisplayedInMulticolorForCharInActiveRoom(current_char_index)
            : shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
        if (is_current_multicolor != is_start_multicolor) {
            continue;
        }
        if (tileGetPen(tile_index, current_pos) != target_value) {
            continue;
        }
        if (WriteTilePixelPen(*this, _charset, tile_index, current_pos, pen, is_extended_color_mode)) {
            any_changed = true;
        }

        const int step_x = is_current_multicolor ? 2 : 1;
        const std::array<QPoint, 4> neighbors { {
            QPoint(current_pos.x() - step_x, current_pos.y()),
            QPoint(current_pos.x() + step_x, current_pos.y()),
            QPoint(current_pos.x(), current_pos.y() - 1),
            QPoint(current_pos.x(), current_pos.y() + 1),
        } };
        for (const QPoint& next : neighbors) {
            if (next.x() < 0 || next.x() >= pixel_width || next.y() < 0 || next.y() >= pixel_height) {
                continue;
            }
            const int neighbor_x = is_current_multicolor ? (next.x() & ~1) : next.x();
            const size_t visited_index = static_cast<size_t>(next.y()) * static_cast<size_t>(pixel_width)
                + static_cast<size_t>(neighbor_x);
            if (visited[visited_index] == 0U) {
                visited[visited_index] = 1U;
                queue.emplace_back(neighbor_x, next.y());
            }
        }
    }

    if (any_changed) {
        emit tileUpdated(tile_index);
        emit contentsChanged();
    }
}

void State::_charsSwapPens(
    const std::vector<int>& char_indices,
    int pen_a,
    int pen_b,
    int source_tile_index)
{
    if (char_indices.empty() || pen_a == pen_b
        || pen_a < 0 || pen_a >= PEN_MAX || pen_b < 0 || pen_b >= PEN_MAX) {
        return;
    }

    const int char_limit = activeCharCount();
    std::vector<uint8_t> seen(static_cast<size_t>(char_limit), 0U);
    bool any_changed = false;

    const unsigned int multicolor_a = static_cast<unsigned int>(pen_a) & 0x03U;
    const unsigned int multicolor_b = static_cast<unsigned int>(pen_b) & 0x03U;
    const bool a_is_fg1 = (pen_a == PEN_FOREGROUND) || (isBitmapHiResMode() && pen_a == PEN_MULTICOLOR1);
    const bool b_is_fg1 = (pen_b == PEN_FOREGROUND) || (isBitmapHiResMode() && pen_b == PEN_MULTICOLOR1);

    for (const int raw_char : char_indices) {
        if (raw_char < 0 || raw_char >= char_limit) {
            continue;
        }
        const int physical_char_index = effectiveCharIndex(raw_char);
        if (physical_char_index < 0 || physical_char_index >= char_limit
            || seen[static_cast<size_t>(physical_char_index)] != 0U) {
            continue;
        }
        seen[static_cast<size_t>(physical_char_index)] = 1U;

        const bool is_multicolor = (source_tile_index >= 0
                                       && _foregroundColorMode != FOREGROUND_COLOR_PER_CHAR_DEF)
            ? shouldBeDisplayedInMulticolorInActiveRoom(source_tile_index)
            : shouldBeDisplayedInMulticolorForCharInActiveRoom(raw_char);
        const size_t base = static_cast<size_t>(physical_char_index) * 8U;
        if (is_multicolor) {
            for (size_t row = 0U; row < 8U; ++row) {
                const uint8_t src = _charset[base + row];
                uint8_t dst = 0U;
                for (unsigned int shift = 0U; shift < 8U; shift += 2U) {
                    unsigned int bits = (static_cast<unsigned int>(src) >> shift) & 0x03U;
                    if (bits == multicolor_a) {
                        bits = multicolor_b;
                    } else if (bits == multicolor_b) {
                        bits = multicolor_a;
                    }
                    dst = static_cast<uint8_t>(dst | (bits << shift));
                }
                if (dst != src) {
                    _charset[base + row] = dst;
                    any_changed = true;
                }
            }
        } else if (a_is_fg1 != b_is_fg1) {
            for (size_t row = 0U; row < 8U; ++row) {
                _charset[base + row] = static_cast<uint8_t>(~_charset[base + row]);
            }
            any_changed = true;
        }
    }

    if (any_changed) {
        emit charsetUpdated();
        emit contentsChanged();
    }
}

void State::_tileRotate(int tile_index)
{
    if (!canRotateTile(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();

    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const CharGlyph src = getCharFromTile(tile_index, x, y);
            CharGlyph rotated { };

            for (unsigned int row = 0U; row < 8U; ++row) {
                for (unsigned int col = 0U; col < 8U; ++col) {
                    if ((src[row] & static_cast<uint8_t>(1U << (7U - col))) != 0U) {
                        rotated[col] = static_cast<uint8_t>(
                            rotated[col] | static_cast<uint8_t>(1U << row));
                    }
                }
            }

            setCharForTile(tile_index, x, y, rotated);
        }
    }

    if (tile_width > 1) {
        std::vector<CharGlyph> rotated_chars(static_cast<size_t>(tile_width * tile_height));

        for (int y = 0; y < tile_height; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const size_t dst_index = static_cast<size_t>((tile_width - 1 - y) + x * tile_width);
                rotated_chars[dst_index] = getCharFromTile(tile_index, x, y);
            }
        }

        for (int y = 0; y < tile_height; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const size_t src_index = static_cast<size_t>(x + y * tile_width);
                setCharForTile(tile_index, x, y, rotated_chars[src_index]);
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileShiftLeft(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();
    const int shift_passes = shouldBeDisplayedInMulticolorInActiveRoom(tile_index) ? 2 : 1;

    for (int pass = 0; pass < shift_passes; ++pass) {
        for (int y = 0; y < tile_height; ++y) {
            for (size_t row = 0U; row < 8U; ++row) {
                uint8_t left_bit = 0U;
                uint8_t prev_left_bit = 0U;
                int rightmost_valid_char = -1;

                for (int x = tile_width - 1; x >= 0; --x) {
                    const int char_index = getTileCharIndex(tile_index, x, y);
                    if (char_index < 0 || char_index >= char_limit) {
                        continue;
                    }
                    if (rightmost_valid_char < 0) {
                        rightmost_valid_char = char_index;
                    }
                    uint8_t& cell = _charset[static_cast<size_t>(effectiveCharIndex(char_index)) * 8U + row];
                    left_bit = static_cast<uint8_t>((static_cast<unsigned int>(cell) >> 7U) & 0x01U);
                    cell = static_cast<uint8_t>(
                        ((static_cast<unsigned int>(cell) << 1U) & 0xFEU)
                        | static_cast<unsigned int>(prev_left_bit));
                    prev_left_bit = left_bit;
                }

                // Wrap into the actual rightmost valid cell so partial Formulaic rows
                // (W * H > activeCharCount()) stay cyclic and lossless under Undo/Redo.
                if (rightmost_valid_char >= 0) {
                    uint8_t& cell = _charset[static_cast<size_t>(effectiveCharIndex(rightmost_valid_char)) * 8U + row];
                    cell = static_cast<uint8_t>(
                        (static_cast<unsigned int>(cell) & 0xFEU)
                        | static_cast<unsigned int>(left_bit));
                }
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileShiftRight(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();
    const int shift_passes = shouldBeDisplayedInMulticolorInActiveRoom(tile_index) ? 2 : 1;

    for (int pass = 0; pass < shift_passes; ++pass) {
        for (int y = 0; y < tile_height; ++y) {
            for (size_t row = 0U; row < 8U; ++row) {
                uint8_t right_bit = 0U;
                uint8_t prev_right_bit = 0U;
                int leftmost_valid_char = -1;

                for (int x = 0; x < tile_width; ++x) {
                    const int char_index = getTileCharIndex(tile_index, x, y);
                    if (char_index < 0 || char_index >= char_limit) {
                        continue;
                    }
                    if (leftmost_valid_char < 0) {
                        leftmost_valid_char = char_index;
                    }
                    uint8_t& cell = _charset[static_cast<size_t>(effectiveCharIndex(char_index)) * 8U + row];
                    right_bit = static_cast<uint8_t>(static_cast<unsigned int>(cell) & 0x01U);
                    cell = static_cast<uint8_t>(
                        ((static_cast<unsigned int>(cell) >> 1U) & 0x7FU)
                        | (static_cast<unsigned int>(prev_right_bit) << 7U));
                    prev_right_bit = right_bit;
                }

                // Wrap into the actual leftmost valid cell so _tileShiftRight is the
                // exact mathematical inverse of _tileShiftLeft for lossless Undo/Redo.
                if (leftmost_valid_char >= 0) {
                    uint8_t& cell = _charset[static_cast<size_t>(effectiveCharIndex(leftmost_valid_char)) * 8U + row];
                    cell = static_cast<uint8_t>(
                        (static_cast<unsigned int>(cell) & 0x7FU)
                        | (static_cast<unsigned int>(right_bit) << 7U));
                }
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileShiftUp(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();

    for (int x = 0; x < tile_width; ++x) {
        uint8_t prev_top_byte = 0U;
        int bottommost_valid_char = -1;

        for (int y = tile_height - 1; y >= 0; --y) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            if (bottommost_valid_char < 0) {
                bottommost_valid_char = char_index;
            }
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            const uint8_t top_byte = _charset[char_base];

            for (size_t row = 0U; row < 7U; ++row) {
                _charset[char_base + row] = _charset[char_base + row + 1U];
            }

            _charset[char_base + 7U] = prev_top_byte;
            prev_top_byte = top_byte;
        }

        // Wrap into the actual bottommost valid cell so partial Formulaic columns
        // (W * H > activeCharCount()) stay cyclic and lossless under Undo/Redo.
        if (bottommost_valid_char >= 0) {
            _charset[static_cast<size_t>(effectiveCharIndex(bottommost_valid_char)) * 8U + 7U] = prev_top_byte;
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileShiftDown(int tile_index)
{
    if (!isValidTileIndex(tile_index) || hasAliasedSubChars(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();

    for (int x = 0; x < tile_width; ++x) {
        uint8_t prev_bottom_byte = 0U;
        int topmost_valid_char = -1;

        for (int y = 0; y < tile_height; ++y) {
            const int char_index = getTileCharIndex(tile_index, x, y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            if (topmost_valid_char < 0) {
                topmost_valid_char = char_index;
            }
            const size_t char_base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
            const uint8_t bottom_byte = _charset[char_base + 7U];

            for (size_t row = 7U; row > 0U; --row) {
                _charset[char_base + row] = _charset[char_base + row - 1U];
            }

            _charset[char_base] = prev_bottom_byte;
            prev_bottom_byte = bottom_byte;
        }

        // Wrap into the actual topmost valid cell so _tileShiftDown is the
        // exact mathematical inverse of _tileShiftUp for lossless Undo/Redo.
        if (topmost_valid_char >= 0) {
            _charset[static_cast<size_t>(effectiveCharIndex(topmost_valid_char)) * 8U] = prev_bottom_byte;
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

void State::_applyTilePoints(int tile_index, const QList<QPoint>& points, int pen)
{
    if (!isValidTileIndex(tile_index) || pen < 0 || pen >= PEN_MAX) {
        return;
    }

    bool any_changed = false;
    const bool is_extended_color_mode = isExtendedColorMode();

    for (const QPoint& position : points) {
        if (WriteTilePixelPen(
                *this,
                _charset,
                tile_index,
                position,
                pen,
                is_extended_color_mode)) {
            any_changed = true;
        }
    }

    if (any_changed) {
        emit tileUpdated(tile_index);
        emit contentsChanged();
    }
}

void State::_applyTilePointEdits(int tile_index, const std::vector<TilePixelPenEdit>& edits)
{
    if (!isValidTileIndex(tile_index) || edits.empty()) {
        return;
    }

    bool any_changed = false;
    const bool is_extended_color_mode = isExtendedColorMode();

    for (const TilePixelPenEdit& edit : edits) {
        if (edit.pen < 0 || edit.pen >= PEN_MAX) {
            continue;
        }
        if (WriteTilePixelPen(
                *this,
                _charset,
                tile_index,
                edit.point,
                edit.pen,
                is_extended_color_mode)) {
            any_changed = true;
        }
    }

    if (any_changed) {
        emit tileUpdated(tile_index);
        emit contentsChanged();
    }
}
