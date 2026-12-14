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

// QUndoCommand undo/redo snapshot capture, stroke coalescing, and restoration.
//
// Key undo invariants enforced here:
// - Bounded charset/color snapshots: PasteCommand and CutCommand capture
//   CharsetColorSnapshot buffers rather than using std::back_inserter,
//   preventing unbounded vector growth across repeated redo cycles.
// - Pre-mutation flood-fill patches: FillMapCommand::redo() captures _before
//   over _plan.bounds before writing _plan.coords, preserving untouched obstacle
//   walls and interior pockets on undo().
// - Earliest-first brush union: PaintMapCommand::mergeWith() checks the
//   earlier patch before the later patch and current map, preserving
//   pre-stroke cell values across self-overlapping drags.

#include "commands.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <QObject>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QUndoCommand>

#include "core/clipboardcodec.h"

namespace {

constexpr size_t kCharsetAndColorBytes = static_cast<size_t>(
    State::CHAR_BUFFER_SIZE + State::TILE_COLORS_BUFFER_SIZE);

// Intersects a destination [block_width x row_count] map paste/cut region at
// `linear_offset` with `map_size`, clamping horizontal and vertical extents to
// [0 .. map_width - dst_x] and [0 .. map_height - dst_y] so edge selections
// never wrap onto the next row or read/write past `_map.size()`.
QRect ComputeClippedMapRect(
    const QSize& map_size,
    int linear_offset,
    int block_width,
    int row_count) noexcept
{
    const int map_width = map_size.width();
    const int map_height = map_size.height();
    if (map_width <= 0 || map_height <= 0 || linear_offset < 0 || block_width <= 0 || row_count <= 0) {
        return { };
    }
    const uint64_t total_cells = static_cast<uint64_t>(map_width) * static_cast<uint64_t>(map_height);
    if (static_cast<uint64_t>(linear_offset) >= total_cells) {
        return { };
    }

    const int dst_x = linear_offset % map_width;
    const int dst_y = linear_offset / map_width;
    const int cols = std::clamp(block_width, 0, map_width - dst_x);
    const int rows = std::clamp(row_count, 0, map_height - dst_y);
    if (cols <= 0 || rows <= 0) {
        return { };
    }
    return QRect(dst_x, dst_y, cols, rows);
}

QString CopyBufferTypeLabel(State::CopyRange::BufferType type)
{
    switch (type) {
    case State::CopyRange::CHARS:
        return QObject::tr("Chars");
    case State::CopyRange::TILES:
        return QObject::tr("Tiles");
    case State::CopyRange::MAP:
        return QObject::tr("Map");
    }
    return QObject::tr("Chars");
}

// Extracts a strided map slice into a tightly packed [blockSize x count]
// subgrid so PasteCommand retains only the copied region on the undo stack.
template <typename SrcElemT, typename DstVecT>
void NormalizeMapCopyBuffer(
    const SrcElemT* buffer,
    State::CopyRange& copy_range,
    DstVecT& out_buffer)
{
    if (buffer == nullptr || copy_range.offset < 0 || copy_range.blockSize <= 0 || copy_range.count <= 0) {
        return;
    }

    const uint64_t tight_cells = static_cast<uint64_t>(copy_range.blockSize)
        * static_cast<uint64_t>(copy_range.count);
    if (tight_cells == 0ULL || tight_cells > State::kMaxMapCells) {
        return;
    }

    const size_t tight_size = static_cast<size_t>(tight_cells);
    out_buffer.assign(tight_size, static_cast<typename DstVecT::value_type>(0U));

    const uint64_t row_width_cells = (copy_range.sourceRowWidth >= copy_range.blockSize)
        ? (static_cast<uint64_t>(copy_range.sourceRowWidth)
              * static_cast<uint64_t>(copy_range.count))
        : 0ULL;
    const bool has_explicit_row_width = (copy_range.offset == 0 && copy_range.skip <= 0)
        && (row_width_cells > 0ULL)
        && (copy_range.bufferSize == static_cast<int>(row_width_cells));
    const bool is_already_tight = (copy_range.offset == 0)
        && ((copy_range.bufferSize == static_cast<int>(tight_size))
            || (copy_range.bufferSize <= 0 && copy_range.skip <= 0));
    const int src_stride = has_explicit_row_width
        ? copy_range.sourceRowWidth
        : (is_already_tight
                  ? copy_range.blockSize
                  : (copy_range.blockSize + std::max(0, copy_range.skip)));

    for (int row = 0; row < copy_range.count; ++row) {
        const uint64_t src_row_offset = static_cast<uint64_t>(copy_range.offset)
            + static_cast<uint64_t>(row) * static_cast<uint64_t>(src_stride);
        size_t cols_to_read = static_cast<size_t>(copy_range.blockSize);
        if (copy_range.bufferSize > 0) {
            if (src_row_offset >= static_cast<uint64_t>(copy_range.bufferSize)) {
                break;
            }
            const size_t remaining_bytes = static_cast<size_t>(
                static_cast<uint64_t>(copy_range.bufferSize) - src_row_offset);
            cols_to_read = std::min(cols_to_read, remaining_bytes);
        }
        std::copy_n(
            buffer + static_cast<size_t>(src_row_offset),
            cols_to_read,
            out_buffer.data() + static_cast<size_t>(row) * static_cast<size_t>(copy_range.blockSize));
    }

    copy_range.offset = 0;
    copy_range.skip = 0;
    copy_range.sourceRowWidth = copy_range.blockSize;
    copy_range.bufferSize = static_cast<int>(tight_size);
}

[[nodiscard]] uint8_t ActiveGlobalScreenColor(const State& state) noexcept
{
    const unsigned int vmx_hi = static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)) & 0x0FU;
    const unsigned int vmx_lo = static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)) & 0x0FU;
    return static_cast<uint8_t>((vmx_hi << 4U) | vmx_lo);
}

// Expands `before` to cover the union with `incoming_before`, preferring
// already-captured cells in `before` over `incoming_before` and current maps
// so pre-stroke tile and color values survive self-overlapping drag strokes.
void MergeBeforePatch(
    const State::MapBuffer& current_map,
    const State::ColorMapBuffer& current_color_map,
    const State::ScreenColorMapBuffer* current_screen_map,
    const QSize& map_size,
    const MapRegionPatch& incoming_before,
    MapRegionPatch& before,
    bool& captured)
{
    if (incoming_before.bounds.isEmpty()) {
        return;
    }
    if (before.bounds.isEmpty()) {
        before = incoming_before;
        captured = true;
        return;
    }

    const QRect first_bounds = before.bounds;
    const QRect second_bounds = incoming_before.bounds;
    const QRect united = first_bounds.united(second_bounds);
    if (united == first_bounds) {
        return;
    }

    const size_t united_cells = static_cast<size_t>(united.width()) * static_cast<size_t>(united.height());
    State::MapBuffer merged_cells(united_cells, uint16_t { 0U });
    State::ColorMapBuffer merged_color_cells(united_cells, State::TILE_COLORS_DEFAULT);
    const bool track_screen_colors = (current_screen_map != nullptr)
        || !before.screenColorCells.empty()
        || !incoming_before.screenColorCells.empty();
    State::ScreenColorMapBuffer merged_screen_cells;
    if (track_screen_colors) {
        merged_screen_cells.assign(united_cells, State::kDefaultScreenColor);
    }
    const int map_width = map_size.width();
    const int map_height = map_size.height();

    for (int y = united.top(); y <= united.bottom(); ++y) {
        for (int x = united.left(); x <= united.right(); ++x) {
            uint16_t original_value = 0U;
            uint8_t original_color = State::TILE_COLORS_DEFAULT;
            uint8_t original_screen = State::kDefaultScreenColor;
            const bool in_map_bounds = (x >= 0 && x < map_width && y >= 0 && y < map_height);
            const size_t map_linear_index = in_map_bounds
                ? (static_cast<size_t>(y) * static_cast<size_t>(map_width) + static_cast<size_t>(x))
                : 0U;

            if (first_bounds.contains(x, y)) {
                const size_t first_index = static_cast<size_t>(y - first_bounds.top())
                        * static_cast<size_t>(first_bounds.width())
                    + static_cast<size_t>(x - first_bounds.left());
                original_value = before.cells[first_index];
                if (first_index < before.colorCells.size()) {
                    original_color = before.colorCells[first_index];
                } else if (in_map_bounds && map_linear_index < current_color_map.size()) {
                    original_color = current_color_map[map_linear_index];
                }
                if (track_screen_colors) {
                    if (first_index < before.screenColorCells.size()) {
                        original_screen = before.screenColorCells[first_index];
                    } else if (in_map_bounds && current_screen_map != nullptr && map_linear_index < current_screen_map->size()) {
                        original_screen = (*current_screen_map)[map_linear_index];
                    }
                }
            } else if (second_bounds.contains(x, y)) {
                const size_t second_index = static_cast<size_t>(y - second_bounds.top())
                        * static_cast<size_t>(second_bounds.width())
                    + static_cast<size_t>(x - second_bounds.left());
                original_value = incoming_before.cells[second_index];
                if (second_index < incoming_before.colorCells.size()) {
                    original_color = incoming_before.colorCells[second_index];
                } else if (in_map_bounds && map_linear_index < current_color_map.size()) {
                    original_color = current_color_map[map_linear_index];
                }
                if (track_screen_colors) {
                    if (second_index < incoming_before.screenColorCells.size()) {
                        original_screen = incoming_before.screenColorCells[second_index];
                    } else if (in_map_bounds && current_screen_map != nullptr && map_linear_index < current_screen_map->size()) {
                        original_screen = (*current_screen_map)[map_linear_index];
                    }
                }
            } else if (in_map_bounds) {
                if (map_linear_index < current_map.size()) {
                    original_value = current_map[map_linear_index];
                }
                if (map_linear_index < current_color_map.size()) {
                    original_color = current_color_map[map_linear_index];
                }
                if (track_screen_colors && current_screen_map != nullptr && map_linear_index < current_screen_map->size()) {
                    original_screen = (*current_screen_map)[map_linear_index];
                }
            }
            const size_t dst_index = static_cast<size_t>(y - united.top())
                    * static_cast<size_t>(united.width())
                + static_cast<size_t>(x - united.left());
            merged_cells[dst_index] = original_value;
            merged_color_cells[dst_index] = static_cast<uint8_t>(original_color & 0x0FU);
            if (track_screen_colors) {
                merged_screen_cells[dst_index] = original_screen;
            }
        }
    }

    before.bounds = united;
    before.cells = std::move(merged_cells);
    before.colorCells = std::move(merged_color_cells);
    before.screenColorCells = std::move(merged_screen_cells);
}

// Lazily allocates and zero-fills `out_buffer` to `W * H * 8` bytes before
// capturing `tile_index`. Zero-filling prevents uninitialized tail reads on
// Formulaic tiles whose area exceeds `activeCharCount()`.
void CaptureTileBuffer(
    const State& state,
    int tile_index,
    std::vector<uint8_t>& out_buffer)
{
    const State::TileProperties props = state.tileProperties();
    const int tile_width = std::clamp(props.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(props.size.height(), 1, State::MAX_TILE_HEIGHT);
    const size_t required_bytes = static_cast<size_t>(tile_width)
        * static_cast<size_t>(tile_height)
        * 8U;
    out_buffer.assign(required_bytes, uint8_t { 0U });
    state.copyTileFromIndex(tile_index, out_buffer.data(), static_cast<int>(out_buffer.size()));
}

} // namespace

PaintTileCommand::PaintTileCommand(
    State* state,
    int tile_index,
    const QPoint& position,
    int pen,
    bool mergeable,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
    , _pen(pen)
    , _mergeable(mergeable)
{
    _points.append(position);
    setText(QObject::tr("Paint Tile #%1").arg(_tileIndex));
}

void PaintTileCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void PaintTileCommand::redo()
{
    if (!_captured && _state->isValidTileIndex(_tileIndex)) {
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _captured = true;
    }

    _state->_applyTilePoints(_tileIndex, _points, _pen);
}

bool PaintTileCommand::mergeWith(const QUndoCommand* other)
{
    if (other->id() != id()) {
        return false;
    }

    const PaintTileCommand* const other_cmd = dynamic_cast<const PaintTileCommand*>(other);
    if (other_cmd == nullptr
        || _state != other_cmd->_state
        || _pen != other_cmd->_pen
        || _tileIndex != other_cmd->_tileIndex
        || !other_cmd->_mergeable) {
        return false;
    }

    _points.append(other_cmd->_points);
    return true;
}

PasteCommand::PasteCommand(
    State* state,
    int offset,
    const State::CopyRange& copy_range,
    const uint8_t* buffer,
    const uint8_t* color_buffer,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _offset(offset)
    , _mapIndex(state->getMapIndex())
    , _copyRange(copy_range)
{
    if (copy_range.type == State::CopyRange::CHARS || copy_range.type == State::CopyRange::TILES) {
        _copyBuffer.assign(kCharsetAndColorBytes, 0U);
        if (buffer != nullptr) {
            const size_t available_bytes = (copy_range.bufferSize > 0)
                ? std::min(static_cast<size_t>(copy_range.bufferSize), kCharsetAndColorBytes)
                : kCharsetAndColorBytes;
            std::copy_n(buffer, available_bytes, _copyBuffer.data());
        }
        _copyRange.bufferSize = static_cast<int>(kCharsetAndColorBytes);
    } else {
        // Save the unmutated CopyRange before NormalizeMapCopyBuffer overwrites
        // offset/skip/sourceRowWidth/bufferSize so color_buffer slices identically.
        const State::CopyRange original_range = _copyRange;
        NormalizeMapCopyBuffer(buffer, _copyRange, _copyMapBuffer);
        if (color_buffer != nullptr) {
            State::CopyRange color_range = original_range;
            NormalizeMapCopyBuffer(color_buffer, color_range, _copyColorBuffer);
            for (uint8_t& color_entry : _copyColorBuffer) {
                color_entry &= 0x0FU;
            }
        }
    }

    setText(QObject::tr("Paste %1").arg(CopyBufferTypeLabel(_copyRange.type)));
}

PasteCommand::PasteCommand(
    State* state,
    int offset,
    const ClipboardPayload& payload,
    bool tile_refs_only,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _offset(offset)
    , _mapIndex(state->getMapIndex())
    , _copyRange(payload.toCopyRange())
    , _usePayload(true)
    , _tileRefsOnly(tile_refs_only)
{
    if (payload.type == State::CopyRange::MAP) {
        const State::CopyRange original_range = _copyRange;
        NormalizeMapCopyBuffer(payload.mapCells.data(), _copyRange, _copyMapBuffer);
        if (!payload.mapColors.empty()) {
            State::CopyRange color_range = original_range;
            color_range.bufferSize = static_cast<int>(payload.mapColors.size());
            NormalizeMapCopyBuffer(payload.mapColors.data(), color_range, _copyColorBuffer);
            for (uint8_t& color_entry : _copyColorBuffer) {
                color_entry &= 0x0FU;
            }
        }
        if (!payload.mapScreenColors.empty()) {
            State::CopyRange screen_range = original_range;
            screen_range.bufferSize = static_cast<int>(payload.mapScreenColors.size());
            NormalizeMapCopyBuffer(payload.mapScreenColors.data(), screen_range, _copyScreenColorBuffer);
        }
    } else if (payload.type == State::CopyRange::TILES || payload.type == State::CopyRange::CHARS) {
        _copyBuffer.assign(payload.charset.begin(), payload.charset.end());
        _copyTileColors = payload.tileColors;
        _copyTileScreenColors = payload.tileScreenColors;
        _copyCharColors = payload.charColors;
        _copyCharScreenColors = payload.charScreenColors;
        _copyCharMaterials = payload.charMaterials;
        _copyTileTable = payload.tileTable;
        _copyTileProperties = payload.tileProperties;
    }

    setText(QObject::tr("Paste %1").arg(CopyBufferTypeLabel(_copyRange.type)));
}

void PasteCommand::undo()
{
    if (!_captured) {
        return;
    }

    if (_copyRange.type == State::CopyRange::MAP) {
        // Switch back to the edited map before restoring its patch; CHARS and
        // TILES edits share one charset and must never switch active maps.
        _state->_setMapIndex(_mapIndex);
        _state->restoreMapPatch(_beforeMap);
    } else {
        _state->restoreCharsetAndColors(
            _beforeChars.charset,
            _beforeChars.tileColors,
            &_beforeChars.tileTable,
            &_beforeChars.tileScreenColors,
            &_beforeChars.charColors,
            &_beforeChars.charScreenColors,
            &_beforeChars.charMaterials);
    }
}

void PasteCommand::redo()
{
    if (_copyRange.type == State::CopyRange::MAP) {
        // Target the map that was active when this paste command was created.
        _state->_setMapIndex(_mapIndex);
        if (!_captured) {
            const QRect affected = ComputeClippedMapRect(
                _state->mapSize(),
                _offset,
                _copyRange.blockSize,
                _copyRange.count);
            if (!affected.isEmpty()) {
                _beforeMap = _state->captureMapPatch(affected);
            }
            _captured = true;
        }
        const uint8_t* const color_ptr = _copyColorBuffer.empty() ? nullptr : _copyColorBuffer.data();
        const uint8_t* const screen_ptr = _copyScreenColorBuffer.empty() ? nullptr : _copyScreenColorBuffer.data();
        _state->_pasteMap(_offset, _copyRange, _copyMapBuffer.data(), color_ptr, screen_ptr);
        return;
    }

    if (!_captured) {
        _beforeChars.charset = _state->charset();
        _beforeChars.tileColors = _state->tileColors();
        _beforeChars.tileScreenColors = _state->tileScreenColors();
        _beforeChars.charColors = _state->charColors();
        _beforeChars.charScreenColors = _state->charScreenColors();
        _beforeChars.charMaterials = _state->charMaterials();
        _beforeChars.tileTable = _state->tileTable();
        _captured = true;
    }

    if (_usePayload && (_copyRange.type == State::CopyRange::TILES || _copyRange.type == State::CopyRange::CHARS)) {
        ClipboardPayload payload;
        payload.type = _copyRange.type;
        payload.offset = _copyRange.offset;
        payload.blockSize = _copyRange.blockSize;
        payload.skip = _copyRange.skip;
        payload.count = _copyRange.count;
        payload.sourceRowWidth = _copyRange.sourceRowWidth;
        payload.tileProperties = _copyTileProperties;
        payload.charset = _copyBuffer;
        payload.tileColors = _copyTileColors;
        payload.tileScreenColors = _copyTileScreenColors;
        payload.charColors = _copyCharColors;
        payload.charScreenColors = _copyCharScreenColors;
        payload.charMaterials = _copyCharMaterials;
        payload.tileTable = _copyTileTable;
        if (_copyRange.type == State::CopyRange::TILES) {
            _state->_pasteTilesPayload(_offset, payload, _tileRefsOnly);
        } else {
            _state->_pasteCharsPayload(_offset, payload);
        }
        return;
    }

    _state->_paste(_offset, _copyRange, _copyBuffer.data());
}

CutCommand::CutCommand(
    State* state,
    const State::CopyRange& copy_range,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _offset(copy_range.offset)
    , _mapIndex(state->getMapIndex())
    , _copyRange(copy_range)
{
    setText(QObject::tr("Cut %1").arg(CopyBufferTypeLabel(_copyRange.type)));
}

void CutCommand::undo()
{
    if (!_captured) {
        return;
    }

    if (_copyRange.type == State::CopyRange::MAP) {
        // Switch back to the edited map before restoring its patch; CHARS and
        // TILES edits share one charset and must never switch active maps.
        _state->_setMapIndex(_mapIndex);
        _state->restoreMapPatch(_beforeMap);
    } else {
        _state->restoreCharsetAndColors(
            _beforeChars.charset,
            _beforeChars.tileColors,
            &_beforeChars.tileTable,
            &_beforeChars.tileScreenColors,
            &_beforeChars.charColors,
            &_beforeChars.charScreenColors,
            &_beforeChars.charMaterials);
    }
}

void CutCommand::redo()
{
    if (_copyRange.type == State::CopyRange::MAP) {
        // Target the map that was active when this cut command was created.
        _state->_setMapIndex(_mapIndex);
        const QRect affected = ComputeClippedMapRect(
            _state->mapSize(),
            _offset,
            _copyRange.blockSize,
            _copyRange.count);
        if (!_captured) {
            _applyColor = (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
            _applyScreenColor = _applyColor && !_state->screenColorMaps().empty();
            if (!affected.isEmpty()) {
                _beforeMap = _state->captureMapPatch(affected);
            }
            _captured = true;
        }
        if (!affected.isEmpty()) {
            _state->_fillMapRect(
                affected,
                uint16_t { 0U },
                _applyColor,
                State::TILE_COLORS_DEFAULT,
                _applyScreenColor,
                State::kDefaultScreenColor);
        }
        return;
    }

    if (!_captured) {
        _beforeChars.charset = _state->charset();
        _beforeChars.tileColors = _state->tileColors();
        _beforeChars.tileScreenColors = _state->tileScreenColors();
        _beforeChars.charColors = _state->charColors();
        _beforeChars.charScreenColors = _state->charScreenColors();
        _beforeChars.charMaterials = _state->charMaterials();
        _beforeChars.tileTable = _state->tileTable();
        _captured = true;
    }

    if (_copyRange.type == State::CopyRange::TILES) {
        _state->_cutTiles(_copyRange);
        return;
    }

    _state->_cutChars(_copyRange);
}

FlipTileHCommand::FlipTileHCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Flip Tile Horizontally #%1").arg(_tileIndex));
}

void FlipTileHCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void FlipTileHCommand::redo()
{
    if (!_captured && _state->isValidTileIndex(_tileIndex) && !_state->hasAliasedSubChars(_tileIndex)) {
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _captured = true;
    }
    _state->_tileFlipHorizontally(_tileIndex);
}

FlipTileVCommand::FlipTileVCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Flip Tile Vertically #%1").arg(_tileIndex));
}

void FlipTileVCommand::undo()
{
    _state->_tileFlipVertically(_tileIndex);
}

void FlipTileVCommand::redo()
{
    _state->_tileFlipVertically(_tileIndex);
}

ShiftLeftTileCommand::ShiftLeftTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Shift Tile Left #%1").arg(_tileIndex));
}

void ShiftLeftTileCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void ShiftLeftTileCommand::redo()
{
    if (!_captured && _state->isValidTileIndex(_tileIndex) && !_state->hasAliasedSubChars(_tileIndex)) {
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _captured = true;
    }
    _state->_tileShiftLeft(_tileIndex);
}

ShiftRightTileCommand::ShiftRightTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Shift Tile Right #%1").arg(_tileIndex));
}

void ShiftRightTileCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void ShiftRightTileCommand::redo()
{
    if (!_captured && _state->isValidTileIndex(_tileIndex) && !_state->hasAliasedSubChars(_tileIndex)) {
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _captured = true;
    }
    _state->_tileShiftRight(_tileIndex);
}

ShiftUpTileCommand::ShiftUpTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Shift Tile Up #%1").arg(_tileIndex));
}

void ShiftUpTileCommand::undo()
{
    _state->_tileShiftDown(_tileIndex);
}

void ShiftUpTileCommand::redo()
{
    _state->_tileShiftUp(_tileIndex);
}

ShiftDownTileCommand::ShiftDownTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Shift Tile Down #%1").arg(_tileIndex));
}

void ShiftDownTileCommand::undo()
{
    _state->_tileShiftUp(_tileIndex);
}

void ShiftDownTileCommand::redo()
{
    _state->_tileShiftDown(_tileIndex);
}

RotateTileCommand::RotateTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Rotate Tile #%1").arg(_tileIndex));
}

void RotateTileCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void RotateTileCommand::redo()
{
    if (!_state->canRotateTile(_tileIndex)) {
        return;
    }
    if (!_captured) {
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _captured = true;
    }
    _state->_tileRotate(_tileIndex);
}

InvertTileCommand::InvertTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Invert Tile #%1").arg(_tileIndex));
}

void InvertTileCommand::undo()
{
    _state->_tileInvert(_tileIndex);
}

void InvertTileCommand::redo()
{
    _state->_tileInvert(_tileIndex);
}

ClearTileCommand::ClearTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Clear Tile #%1").arg(_tileIndex));
}

void ClearTileCommand::undo()
{
    if (!_captured) {
        return;
    }
    if (_wasArbitrary) {
        _state->_setTileTableRow(_tileIndex, _oldTileRow);
    } else if (!_buffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void ClearTileCommand::redo()
{
    if (!_captured && _state->isValidTileIndex(_tileIndex)) {
        _wasArbitrary = _state->isArbitraryTileLayout();
        if (_wasArbitrary) {
            const State::TileProperties props = _state->tileProperties();
            const int tile_width = props.size.width();
            const int tile_height = props.size.height();
            _oldTileRow.resize(static_cast<size_t>(tile_width * tile_height));
            for (int y = 0; y < tile_height; ++y) {
                for (int x = 0; x < tile_width; ++x) {
                    const int ch = _state->getTileCharIndex(_tileIndex, x, y);
                    _oldTileRow[static_cast<size_t>(y * tile_width + x)] = (ch >= 0)
                        ? static_cast<uint16_t>(ch)
                        : uint16_t { 0U };
                }
            }
        } else {
            CaptureTileBuffer(*_state, _tileIndex, _buffer);
        }
        _captured = true;
    }
    _state->_tileClear(_tileIndex);
}

SetTileCharCommand::SetTileCharCommand(
    State* state,
    int tile_index,
    int sub_x,
    int sub_y,
    uint16_t new_char,
    bool mergeable,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
    , _mergeable(mergeable)
{
    CellPatch patch { };
    patch.subX = sub_x;
    patch.subY = sub_y;
    patch.newChar = new_char;
    _patches.push_back(patch);
    setText(QObject::tr("Compose Tile #%1").arg(_tileIndex));
}

void SetTileCharCommand::undo()
{
    if (!_captured) {
        return;
    }
    // Replay patches in reverse order so a drag stroke that revisits a cell restores its original glyph.
    for (auto it = _patches.crbegin(); it != _patches.crend(); ++it) {
        _state->_setTileCharIndex(_tileIndex, it->subX, it->subY, it->oldChar);
    }
}

void SetTileCharCommand::redo()
{
    if (!_captured) {
        if (!_state->isArbitraryTileLayout()
            || !_state->isValidTileIndex(_tileIndex)
            || _patches.empty()) {
            return;
        }
        const int old_char = _state->getTileCharIndex(
            _tileIndex,
            _patches[0].subX,
            _patches[0].subY);
        if (old_char < 0) {
            return;
        }
        _patches[0].oldChar = static_cast<uint16_t>(old_char);
        _captured = true;
    }
    for (const CellPatch& patch : _patches) {
        _state->_setTileCharIndex(_tileIndex, patch.subX, patch.subY, patch.newChar);
    }
}

bool SetTileCharCommand::mergeWith(const QUndoCommand* other)
{
    if (other->id() != id()) {
        return false;
    }

    const SetTileCharCommand* const other_cmd = dynamic_cast<const SetTileCharCommand*>(other);
    if (other_cmd == nullptr
        || _state != other_cmd->_state
        || _tileIndex != other_cmd->_tileIndex
        || !other_cmd->_mergeable
        || !other_cmd->_captured) {
        return false;
    }

    _patches.insert(
        _patches.end(),
        other_cmd->_patches.cbegin(),
        other_cmd->_patches.cend());
    return true;
}

AddTileCommand::AddTileCommand(State* state, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
{
    setText(QObject::tr("Add Tile"));
}

AddTileCommand::AddTileCommand(State* state, int source_tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _sourceTileIndex(source_tile_index)
    , _isDuplicate(true)
{
    setText(QObject::tr("Duplicate Tile #%1").arg(_sourceTileIndex));
}

void AddTileCommand::undo()
{
    if (_captured) {
        _state->_tileRemove(
            _insertIndex,
            _previousTileIndex,
            _isDuplicate ? &_oldMaps : nullptr,
            &_beforeKerning);
    }
}

void AddTileCommand::redo()
{
    if (!_captured) {
        if (!_state->isArbitraryTileLayout() || _state->maxTiles() >= _state->maxAllowedTiles()) {
            return;
        }
        const State::TileProperties props = _state->tileProperties();
        const int tile_width = props.size.width();
        const int tile_height = props.size.height();
        const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
        _previousTileIndex = _state->getTileIndex();
        _beforeKerning = _state->fontKerning();
        const uint16_t default_advance = static_cast<uint16_t>(tile_width * 8);

        if (!_isDuplicate) {
            _insertIndex = _state->maxTiles();
            _tileChars.assign(tile_area, uint16_t { 0U });
            _tileColor = State::TILE_COLORS_DEFAULT;
            _tileScreenColor = State::kDefaultScreenColor;
            _tileTag = 0U;
            _tileName.clear();
            _insertedMetric = vchar64::GlyphSpacingMetric { 0, default_advance, 0U };
        } else {
            if (!_state->isValidTileIndex(_sourceTileIndex)) {
                return;
            }
            _insertIndex = _sourceTileIndex + 1;
            _tileChars.resize(tile_area);
            for (int y = 0; y < tile_height; ++y) {
                for (int x = 0; x < tile_width; ++x) {
                    const int ch = _state->getTileCharIndex(_sourceTileIndex, x, y);
                    _tileChars[static_cast<size_t>(y * tile_width + x)] = (ch >= 0)
                        ? static_cast<uint16_t>(ch)
                        : uint16_t { 0U };
                }
            }
            const State::TileColorsBuffer& state_colors = _state->tileColors();
            _tileColor = (static_cast<size_t>(_sourceTileIndex) < state_colors.size())
                ? state_colors[static_cast<size_t>(_sourceTileIndex)]
                : State::TILE_COLORS_DEFAULT;
            _tileScreenColor = _state->getScreenColorForTile(_sourceTileIndex);
            _tileTag = _state->getTileTag(_sourceTileIndex);
            _tileName = _state->getTileName(_sourceTileIndex);
            _oldMaps = _state->maps();
            // Copy spacing metrics from the source tile but clear codePoint so
            // duplicate tiles do not claim the original character label.
            if (_beforeKerning.enabled
                && static_cast<size_t>(_sourceTileIndex) < _beforeKerning.glyphs.size()) {
                const vchar64::GlyphSpacingMetric& src_metric = _beforeKerning.glyphs[static_cast<size_t>(_sourceTileIndex)];
                _insertedMetric = vchar64::GlyphSpacingMetric {
                    src_metric.leftMargin,
                    src_metric.advanceWidth,
                    0U
                };
            } else {
                _insertedMetric = vchar64::GlyphSpacingMetric { 0, default_advance, 0U };
            }
        }
        _captured = true;
    }
    _state->_tileInsert(
        _insertIndex,
        _tileChars,
        _tileColor,
        nullptr,
        -1,
        _tileScreenColor,
        &_insertedMetric,
        nullptr,
        _tileTag,
        _tileName);
}

DeleteTileCommand::DeleteTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Delete Tile #%1").arg(_tileIndex));
}

void DeleteTileCommand::undo()
{
    if (_captured) {
        _state->_tileInsert(
            _tileIndex,
            _deletedChars,
            _deletedColor,
            &_oldMaps,
            _previousTileIndex,
            _deletedScreenColor,
            nullptr,
            &_beforeKerning,
            _deletedTag,
            _deletedName);
    }
}

void DeleteTileCommand::redo()
{
    if (!_captured) {
        if (!_state->isArbitraryTileLayout()
            || !_state->isValidTileIndex(_tileIndex)
            || _state->maxTiles() <= 1) {
            return;
        }
        const State::TileProperties props = _state->tileProperties();
        const int tile_width = props.size.width();
        const int tile_height = props.size.height();
        _previousTileIndex = _state->getTileIndex();
        _deletedChars.resize(static_cast<size_t>(tile_width * tile_height));
        for (int y = 0; y < tile_height; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const int ch = _state->getTileCharIndex(_tileIndex, x, y);
                _deletedChars[static_cast<size_t>(y * tile_width + x)] = (ch >= 0)
                    ? static_cast<uint16_t>(ch)
                    : uint16_t { 0U };
            }
        }
        const State::TileColorsBuffer& state_colors = _state->tileColors();
        _deletedColor = (static_cast<size_t>(_tileIndex) < state_colors.size())
            ? state_colors[static_cast<size_t>(_tileIndex)]
            : State::TILE_COLORS_DEFAULT;
        _deletedScreenColor = _state->getScreenColorForTile(_tileIndex);
        _deletedTag = _state->getTileTag(_tileIndex);
        _deletedName = _state->getTileName(_tileIndex);
        _oldMaps = _state->maps();
        _beforeKerning = _state->fontKerning();
        _captured = true;
    }
    _state->_tileDeleteWithRemap(_tileIndex);
}

DetachSharedTileCharsCommand::DetachSharedTileCharsCommand(
    State* state,
    int tile_index,
    std::vector<uint16_t> new_row,
    std::vector<SlotPatch> slot_patches,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
    , _newRow(std::move(new_row))
    , _slots(std::move(slot_patches))
{
    setText(QObject::tr("Detach Shared Chars (Tile #%1)").arg(_tileIndex));
}

void DetachSharedTileCharsCommand::undo()
{
    if (!_captured) {
        return;
    }
    std::vector<State::DetachSlotUpdate> slot_updates;
    slot_updates.reserve(_slots.size());
    for (const SlotPatch& slot : _slots) {
        slot_updates.push_back(State::DetachSlotUpdate {
            slot.physicalChar,
            slot.logicalChar,
            slot.before,
            slot.beforeColor,
            slot.beforeScreenColor,
            slot.beforeMaterial,
        });
    }
    _state->_applyDetachTileChars(_tileIndex, _oldRow, slot_updates);
}

void DetachSharedTileCharsCommand::redo()
{
    if (!_captured) {
        if (!_state->isArbitraryTileLayout() || !_state->isValidTileIndex(_tileIndex)) {
            return;
        }
        const State::TileProperties props = _state->tileProperties();
        const int tile_width = props.size.width();
        const int tile_height = props.size.height();
        _oldRow.resize(static_cast<size_t>(tile_width * tile_height));
        for (int y = 0; y < tile_height; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const int ch = _state->getTileCharIndex(_tileIndex, x, y);
                _oldRow[static_cast<size_t>(y * tile_width + x)] = (ch >= 0)
                    ? static_cast<uint16_t>(ch)
                    : uint16_t { 0U };
            }
        }
        _captured = true;
    }
    std::vector<State::DetachSlotUpdate> slot_updates;
    slot_updates.reserve(_slots.size());
    for (const SlotPatch& slot : _slots) {
        slot_updates.push_back(State::DetachSlotUpdate {
            slot.physicalChar,
            slot.logicalChar,
            slot.after,
            slot.afterColor,
            slot.afterScreenColor,
            slot.afterMaterial,
        });
    }
    _state->_applyDetachTileChars(_tileIndex, _newRow, slot_updates);
}

SetTilePropertiesCommand::SetTilePropertiesCommand(
    State* state,
    const State::TileProperties& properties,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _new(properties)
{
    setText(QObject::tr("Tile Properties %1x%2 - %3")
            .arg(properties.size.width())
            .arg(properties.size.height())
            .arg(properties.interleaved));
}

void SetTilePropertiesCommand::undo()
{
    if (_captured) {
        _state->_restoreTileProperties(
            _old,
            _oldTileTable,
            _oldMaps,
            &_oldFontKerning,
            &_oldTileTags,
            &_oldTileNames);
    }
}

void SetTilePropertiesCommand::redo()
{
    if (!_captured) {
        _old = _state->getTileProperties();
        _oldTileTable = _state->tileTable();
        _oldMaps = _state->maps();
        _oldFontKerning = _state->fontKerning();
        _oldTileTags = _state->tileTags();
        _oldTileNames = _state->tileNames();
        _captured = true;
    }
    _state->_setTileProperties(_new);
}

SetExportPropertiesCommand::SetExportPropertiesCommand(
    State* state,
    const State::ExportProperties& properties,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _new(properties)
{
    setText(QObject::tr("Export Properties"));
}

void SetExportPropertiesCommand::undo()
{
    if (_captured) {
        _state->_setExportProperties(_old);
    }
}

void SetExportPropertiesCommand::redo()
{
    if (!_captured) {
        _old = _state->getExportProperties();
        _captured = true;
    }
    _state->_setExportProperties(_new);
}

SetCharacterModeCommand::SetCharacterModeCommand(
    State* state,
    State::CharacterMode mode,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _new(mode)
{
    switch (_new) {
    case State::CHARACTER_MODE_HIRES:
        setText(QObject::tr("Character Mode: Hi-Res"));
        break;
    case State::CHARACTER_MODE_MULTICOLOR:
        setText(QObject::tr("Character Mode: Multicolor"));
        break;
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        setText(QObject::tr("Character Mode: Extended Color"));
        break;
    case State::CHARACTER_MODE_BITMAP_HIRES:
        setText(QObject::tr("Character Mode: Bitmap Hi-Res"));
        break;
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        setText(QObject::tr("Character Mode: Bitmap Multicolor"));
        break;
    }
}

void SetCharacterModeCommand::undo()
{
    if (!_captured) {
        return;
    }
    if (_hasBitmapSnapshot) {
        _state->_restoreCharacterModeSnapshot(
            _old,
            _oldCharset,
            _oldTileColors,
            _oldTileScreenColors,
            _oldScreenColorMaps,
            _oldTileTable,
            _oldTileProperties,
            _oldMaps,
            _oldCharIndex,
            _oldTileIndex,
            &_oldFontKerning,
            &_oldCharColors,
            &_oldCharScreenColors,
            &_oldCharMaterials,
            &_oldTileTags,
            &_oldTileNames);
        return;
    }
    _state->_setCharacterMode(_old);
}

void SetCharacterModeCommand::redo()
{
    if (!_captured) {
        _old = _state->characterMode();
        _hasBitmapSnapshot = State::isBitmapMode(_old) || State::isBitmapMode(_new);
        if (_hasBitmapSnapshot) {
            _oldCharset = _state->charset();
            _oldTileColors = _state->tileColors();
            _oldTileScreenColors = _state->tileScreenColors();
            _oldCharColors = _state->charColors();
            _oldCharScreenColors = _state->charScreenColors();
            _oldCharMaterials = _state->charMaterials();
            _oldTileTags = _state->tileTags();
            _oldTileNames = _state->tileNames();
            _oldScreenColorMaps = _state->screenColorMaps();
            _oldTileTable = _state->tileTable();
            _oldTileProperties = _state->tileProperties();
            _oldMaps = _state->maps();
            _oldFontKerning = _state->fontKerning();
            _oldCharIndex = _state->getCharIndex();
            _oldTileIndex = _state->getTileIndex();
        }
        _captured = true;
    }
    _state->_setCharacterMode(_new);
}

SetMulticolorModeCommand::SetMulticolorModeCommand(
    State* state,
    bool multicolor_enabled,
    QUndoCommand* parent)
    : SetCharacterModeCommand(
          state,
          multicolor_enabled ? State::CHARACTER_MODE_MULTICOLOR : State::CHARACTER_MODE_HIRES,
          parent)
{
    if (multicolor_enabled) {
        setText(QObject::tr("Multicolor enabled"));
    } else {
        setText(QObject::tr("Multicolor disabled"));
    }
}

SetColorCommand::SetColorCommand(
    State* state,
    int color,
    int pen,
    int tile_index,
    QUndoCommand* parent,
    bool is_char_target)
    : QUndoCommand(parent)
    , _state(state)
    , _pen(pen)
    , _new(static_cast<int>(static_cast<unsigned int>(color) & 0x0FU))
    , _tileIdx(tile_index)
    , _isCharTarget(is_char_target)
{
    setText(QObject::tr("Color[%1] = %2")
            .arg(pen)
            .arg(_new));
}

void SetColorCommand::undo()
{
    if (_captured) {
        if (_isCharTarget) {
            _state->_setColorForPenForChar(_pen, _old, _tileIdx);
        } else {
            _state->_setColorForPen(_pen, _old, _tileIdx);
        }
    }
}

void SetColorCommand::redo()
{
    if (!_captured) {
        _old = _isCharTarget
            ? _state->getColorForPenForChar(_pen, _tileIdx)
            : _state->getColorForPen(_pen, _tileIdx);
        _captured = true;
    }
    if (_isCharTarget) {
        _state->_setColorForPenForChar(_pen, _new, _tileIdx);
    } else {
        _state->_setColorForPen(_pen, _new, _tileIdx);
    }
}

SetForegroundColorMode::SetForegroundColorMode(
    State* state,
    State::ForegroundColorMode mode,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mode(mode)
{
    setText(QObject::tr("Foreground Mode = %1").arg(static_cast<int>(mode)));
}

void SetForegroundColorMode::undo()
{
    if (_captured) {
        _state->_setForegroundColorMode(_oldMode);
    }
}

void SetForegroundColorMode::redo()
{
    if (!_captured) {
        _oldMode = _state->getForegroundColorMode();
        _captured = true;
    }
    _state->_setForegroundColorMode(_mode);
}

SetMapSizeCommand::SetMapSizeCommand(State* state, const QSize& map_size, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _new(map_size)
{
    setText(QObject::tr("Map Size %1x%2")
            .arg(map_size.width())
            .arg(map_size.height()));
}

void SetMapSizeCommand::undo()
{
    if (_captured) {
        // Atomically restore all map buffers, color-map buffers, screen-color buffers, and dimensions in a single pass.
        _state->_restoreMaps(_oldMaps, _oldColorMaps, _old, &_oldScreenColorMaps);
    }
}

void SetMapSizeCommand::redo()
{
    if (!_captured) {
        // Lazily snapshot every map, color-map, and screen-color buffer on initial redo() before cropping.
        _old = _state->getMapSize();
        _oldMaps = _state->maps();
        _oldColorMaps = _state->colorMaps();
        _oldScreenColorMaps = _state->screenColorMaps();
        _captured = true;
    }
    _state->_setMapSize(_new);
}

FillMapCommand::FillMapCommand(
    State* state,
    const QPoint& coord,
    int tile_index,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _coord(coord)
    , _tileIdx(static_cast<uint16_t>(std::clamp(tile_index, 0, state->maxTiles() - 1)))
{
    setText(QObject::tr("Map Fill"));
}

FillMapCommand::FillMapCommand(
    State* state,
    State::FloodFillPlan plan,
    uint16_t replacement_tile,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _tileIdx(replacement_tile)
    , _plan(std::move(plan))
    , _planReady(true)
{
    setText(QObject::tr("Map Fill"));
}

void FillMapCommand::undo()
{
    if (_captured && !_before.bounds.isEmpty()) {
        _state->_setMapIndex(_mapIndex);
        _state->restoreMapPatch(_before);
    }
}

void FillMapCommand::redo()
{
    _state->_setMapIndex(_mapIndex);

    if (!_planReady) {
        if (_state->isValidMapCoord(_coord)) {
            const size_t start_index = static_cast<size_t>(_coord.y())
                    * static_cast<size_t>(_state->mapSize().width())
                + static_cast<size_t>(_coord.x());
            const uint16_t target_tile = _state->map()[start_index];
            _plan = _state->collectFloodFillRegion(_coord, target_tile, _tileIdx);
        }
        _planReady = true;
    }

    if (_plan.coords.empty()) {
        return;
    }

    // Capture _before, _applyColor, and _fgColor from the untouched active map
    // BEFORE writing _plan.coords so pre-existing obstacle walls and colors
    // inside _plan.bounds remain bit-exact across undo()/redo().
    if (!_captured) {
        _applyColor = (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        _applyScreenColor = _applyColor && !_state->screenColorMaps().empty();
        _screenColor = ActiveGlobalScreenColor(*_state);
        _before = _state->captureMapPatch(_plan.bounds);
        _captured = true;
    }

    _state->_applyFloodFillCoords(_plan.coords, _tileIdx, _applyColor, _fgColor, _applyScreenColor, _screenColor);
}

PaintMapCommand::PaintMapCommand(
    State* state,
    const QPoint& position,
    int tile_index,
    bool mergeable,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _tileIdx(static_cast<uint16_t>(std::clamp(tile_index, 0, state->maxTiles() - 1)))
    , _mergeable(mergeable)
    , _mapSize(state->getMapSize())
{
    _points.append(position);
    setText(QObject::tr("Paint Map #%1").arg(static_cast<int>(_tileIdx)));
}

void PaintMapCommand::undo()
{
    if (_captured && !_before.bounds.isEmpty()) {
        _state->_setMapIndex(_mapIndex);
        _state->restoreMapPatch(_before);
    }
}

void PaintMapCommand::redo()
{
    _state->_setMapIndex(_mapIndex);

    // Capture `_applyColor` and `_fgColor` on initial redo() so undoing, changing
    // the foreground pen, and redoing deterministically stamps the original color.
    if (!_captured && !_points.isEmpty() && _state->isValidMapCoord(_points.first())) {
        _applyColor = (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        _applyScreenColor = _applyColor && !_state->screenColorMaps().empty();
        _screenColor = ActiveGlobalScreenColor(*_state);
        _before = _state->captureMapPatch(QRect(_points.first(), QSize(1, 1)));
        _captured = true;
    }

    _state->_applyMapPoints(_points, _tileIdx, _applyColor, _fgColor, _applyScreenColor, _screenColor);
}

bool PaintMapCommand::mergeWith(const QUndoCommand* other)
{
    if (other->id() != id()) {
        return false;
    }

    const PaintMapCommand* const other_cmd = dynamic_cast<const PaintMapCommand*>(other);
    // Never coalesce drag strokes across different maps, tiles, sizes, or foreground modes/colors.
    if (other_cmd == nullptr
        || _state != other_cmd->_state
        || _mapIndex != other_cmd->_mapIndex
        || _tileIdx != other_cmd->_tileIdx
        || _applyColor != other_cmd->_applyColor
        || (_applyColor && _fgColor != other_cmd->_fgColor)
        || _applyScreenColor != other_cmd->_applyScreenColor
        || (_applyScreenColor && _screenColor != other_cmd->_screenColor)
        || !other_cmd->_mergeable
        || _mapSize != other_cmd->_mapSize
        || _state->mapSize() != _mapSize) {
        return false;
    }

    MergeBeforePatch(
        _state->mapAt(_mapIndex),
        _state->colorMapAt(_mapIndex),
        _state->screenColorMapAt(_mapIndex),
        _mapSize,
        other_cmd->_before,
        _before,
        _captured);
    _points.append(other_cmd->_points);
    return true;
}

PaintColorMapCommand::PaintColorMapCommand(
    State* state,
    const QRect& region,
    int color,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _region(region.normalized())
    , _newColor(static_cast<uint8_t>(static_cast<unsigned int>(color) & 0x0FU))
{
    setText(QObject::tr("Paint Map Color"));
}

PaintColorMapCommand::PaintColorMapCommand(
    State* state,
    const QRect& region,
    uint8_t screen_color,
    bool is_screen_color,
    uint8_t nibble_mask,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _region(region.normalized())
    , _newColor(is_screen_color ? screen_color : static_cast<uint8_t>(screen_color & 0x0FU))
    , _nibbleMask(nibble_mask)
    , _isScreenColor(is_screen_color)
{
    setText(is_screen_color ? QObject::tr("Paint Map Screen Color") : QObject::tr("Paint Map Color"));
}

void PaintColorMapCommand::undo()
{
    if (_captured && !_before.bounds.isEmpty()) {
        _state->_setMapIndex(_mapIndex);
        _state->restoreMapPatch(_before);
    }
}

void PaintColorMapCommand::redo()
{
    _state->_setMapIndex(_mapIndex);

    const QRect map_bounds(0, 0, _state->mapSize().width(), _state->mapSize().height());
    const QRect clipped = _region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    // Snapshot pre-edit tiles and colors over `clipped` once before painting so
    // undo() restores the exact rectangle on `_mapIndex`.
    if (!_captured) {
        _before = _state->captureMapPatch(clipped);
        _captured = true;
    }

    if (_isScreenColor) {
        _state->_screenColorMapPaint(clipped, _newColor, _nibbleMask);
    } else {
        _state->_colorMapPaint(clipped, static_cast<int>(_newColor));
    }
}

FillMapRectCommand::FillMapRectCommand(
    State* state,
    const QRect& region,
    int tile_index,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _region(region.normalized())
    , _tileIdx(static_cast<uint16_t>(std::clamp(tile_index, 0, state->maxTiles() - 1)))
{
    setText(QObject::tr("Clear Map Region"));
}

void FillMapRectCommand::undo()
{
    if (_captured && !_before.bounds.isEmpty()) {
        _state->_setMapIndex(_mapIndex);
        _state->restoreMapPatch(_before);
    }
}

void FillMapRectCommand::redo()
{
    _state->_setMapIndex(_mapIndex);

    const QRect map_bounds(0, 0, _state->mapSize().width(), _state->mapSize().height());
    const QRect clipped = _region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    if (!_captured) {
        _applyColor = (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        _applyScreenColor = _applyColor && !_state->screenColorMaps().empty();
        _screenColor = ActiveGlobalScreenColor(*_state);
        _before = _state->captureMapPatch(clipped);
        _captured = true;
    }

    _state->_fillMapRect(clipped, _tileIdx, _applyColor, _fgColor, _applyScreenColor, _screenColor);
}

FillMapRectIncrementalCommand::FillMapRectIncrementalCommand(
    State* state,
    const QRect& region,
    int start_tile_index,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _region(region.normalized())
    , _startTileIdx(static_cast<uint16_t>(std::clamp(start_tile_index, 0, state->maxTiles() - 1)))
{
    setText(QObject::tr("Incremental Fill Map Region"));
}

void FillMapRectIncrementalCommand::undo()
{
    if (_captured && !_before.bounds.isEmpty()) {
        _state->_setMapIndex(_mapIndex);
        _state->restoreMapPatch(_before);
    }
}

void FillMapRectIncrementalCommand::redo()
{
    _state->_setMapIndex(_mapIndex);

    const QRect map_bounds(0, 0, _state->mapSize().width(), _state->mapSize().height());
    const QRect clipped = _region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    if (!_captured) {
        _applyColor = (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        _applyScreenColor = _applyColor && !_state->screenColorMaps().empty();
        _screenColor = ActiveGlobalScreenColor(*_state);
        _before = _state->captureMapPatch(clipped);
        _captured = true;
    }

    _state->_fillMapRectIncremental(
        clipped, _startTileIdx, _applyColor, _fgColor, _applyScreenColor, _screenColor);
}

ModifyMapRowColCommand::ModifyMapRowColCommand(
    State* state,
    Operation operation,
    int index,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _operation(operation)
    , _index(index)
{
    switch (_operation) {
    case Operation::InsertRow:
        setText(QObject::tr("Insert Map Row"));
        break;
    case Operation::DeleteRow:
        setText(QObject::tr("Delete Map Row"));
        break;
    case Operation::InsertColumn:
        setText(QObject::tr("Insert Map Column"));
        break;
    case Operation::DeleteColumn:
        setText(QObject::tr("Delete Map Column"));
        break;
    }
}

void ModifyMapRowColCommand::undo()
{
    if (_captured) {
        _state->_restoreMaps(_oldMaps, _oldColorMaps, _oldSize, &_oldScreenColorMaps);
    }
}

void ModifyMapRowColCommand::redo()
{
    if (!_captured) {
        _oldSize = _state->getMapSize();
        _oldMaps = _state->maps();
        _oldColorMaps = _state->colorMaps();
        _oldScreenColorMaps = _state->screenColorMaps();
        _captured = true;
    }

    switch (_operation) {
    case Operation::InsertRow:
        _state->_insertMapRow(_index);
        break;
    case Operation::DeleteRow:
        _state->_deleteMapRow(_index);
        break;
    case Operation::InsertColumn:
        _state->_insertMapColumn(_index);
        break;
    case Operation::DeleteColumn:
        _state->_deleteMapColumn(_index);
        break;
    }
}

ClearMapCommand::ClearMapCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _tileIdx(tile_index)
{
    setText(QObject::tr("Map Clear"));
}

void ClearMapCommand::undo()
{
    if (_captured) {
        _state->_setMapIndex(_mapIndex);
        _state->_setMap(_oldMap, _mapSize);
        if (_applyColor) {
            _state->_setColorMap(_oldColorMap, _mapSize);
        }
        if (_applyScreenColor && !_oldScreenColorMap.empty()) {
            _state->_setScreenColorMap(_oldScreenColorMap, _mapSize);
        }
    }
}

void ClearMapCommand::redo()
{
    _state->_setMapIndex(_mapIndex);
    // Snapshot both tile and color planes plus active mode/pen on initial redo()
    // so undo()/redo() remains deterministic after subsequent mode or pen changes.
    if (!_captured) {
        _mapSize = _state->getMapSize();
        _oldMap = _state->getMapBuffer();
        _oldColorMap = _state->getColorMapBuffer();
        if (const State::ScreenColorMapBuffer* const active_screen = _state->screenColorMapAt(_mapIndex);
            active_screen != nullptr) {
            _oldScreenColorMap = *active_screen;
        }
        _applyColor = (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        _applyScreenColor = _applyColor && !_oldScreenColorMap.empty();
        _screenColor = ActiveGlobalScreenColor(*_state);
        _captured = true;
    }
    _state->_mapClear(_tileIdx, _applyColor, _fgColor, _applyScreenColor, _screenColor);
}

AddMapCommand::AddMapCommand(State* state, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
{
    setText(QObject::tr("Add Map"));
}

AddMapCommand::AddMapCommand(
    State* state,
    int insert_index,
    State::MapBuffer initial_map,
    State::ColorMapBuffer initial_color_map,
    const QString& text,
    QUndoCommand* parent,
    State::ScreenColorMapBuffer initial_screen_color_map)
    : QUndoCommand(parent)
    , _state(state)
    , _insertIndex(insert_index)
    , _initialMap(std::move(initial_map))
    , _initialColorMap(std::move(initial_color_map))
    , _initialScreenColorMap(std::move(initial_screen_color_map))
    , _isDuplicate(true)
{
    setText(text);
}

void AddMapCommand::undo()
{
    if (_captured) {
        // Remove the inserted map and restore the previously viewed map index.
        _state->_mapDelete(_insertIndex, _previousMapIndex);
    }
}

void AddMapCommand::redo()
{
    if (!_captured) {
        if (!_state->canAddMap()) {
            return;
        }
        // Record the caller's active map so undo() returns to it instead of
        // jumping to the end of the map list.
        _previousMapIndex = _state->getMapIndex();
        if (!_isDuplicate) {
            _insertIndex = _state->getMapCount();
            const QSize map_size = _state->getMapSize();
            const size_t cell_count = static_cast<size_t>(map_size.width())
                * static_cast<size_t>(map_size.height());
            _initialMap.assign(cell_count, 0U);
            _initialColorMap.assign(cell_count, State::TILE_COLORS_DEFAULT);
            if (!_state->screenColorMaps().empty()) {
                _initialScreenColorMap.assign(cell_count, State::kDefaultScreenColor);
            }
        } else {
            _insertIndex = std::clamp(_insertIndex, 0, _state->getMapCount());
        }
        _captured = true;
    }
    _state->_mapInsert(_insertIndex, _initialMap, _initialColorMap, _initialScreenColorMap);
}

DeleteMapCommand::DeleteMapCommand(State* state, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
{
    setText(QObject::tr("Delete Map #%1").arg(_mapIndex + 1));
}

void DeleteMapCommand::undo()
{
    if (_captured) {
        _state->_mapInsert(_mapIndex, _oldMap, _oldColorMap, _oldScreenColorMap, _oldMapName);
    }
}

void DeleteMapCommand::redo()
{
    if (!_captured) {
        if (_state->getMapCount() <= 1) {
            return;
        }
        // Snapshot the deleted map, color map, screen-color map, and name once so undo() reinserts all at _mapIndex.
        _mapIndex = std::clamp(_mapIndex, 0, _state->getMapCount() - 1);
        _oldMap = _state->mapAt(_mapIndex);
        _oldColorMap = _state->colorMapAt(_mapIndex);
        _oldMapName = _state->getMapName(_mapIndex);
        if (const State::ScreenColorMapBuffer* const active_screen = _state->screenColorMapAt(_mapIndex);
            active_screen != nullptr) {
            _oldScreenColorMap = *active_screen;
        }
        _captured = true;
    }
    _state->_mapDelete(_mapIndex);
}

MoveMapCommand::MoveMapCommand(State* state, int from_index, int to_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _fromIndex(from_index)
    , _toIndex(to_index)
{
    setText(QObject::tr("Move Map"));
}

void MoveMapCommand::undo()
{
    _state->_mapMove(_toIndex, _fromIndex);
}

void MoveMapCommand::redo()
{
    _state->_mapMove(_fromIndex, _toIndex);
}

RenameMapCommand::RenameMapCommand(State* state, int map_index, QString new_name, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(map_index)
    , _newName(std::move(new_name))
{
    setText(QObject::tr("Rename Map #%1").arg(map_index + 1));
}

void RenameMapCommand::undo()
{
    if (_captured) {
        _state->_setMapName(_mapIndex, _oldName);
    }
}

void RenameMapCommand::redo()
{
    if (!_captured) {
        _oldName = _state->getMapName(_mapIndex);
        _captured = true;
    }
    _state->_setMapName(_mapIndex, _newName);
}

OptimizeAssetsCommand::OptimizeAssetsCommand(
    State* state,
    State::AssetOptimizationSnapshot after_snapshot,
    const QString& text,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _after(std::move(after_snapshot))
{
    setText(text.isEmpty() ? QObject::tr("Optimize Assets") : text);
}

void OptimizeAssetsCommand::undo()
{
    if (_captured) {
        _state->_applyOptimizationSnapshot(_before);
    }
}

void OptimizeAssetsCommand::redo()
{
    // Lazily snapshot `_before` on first execution, then replay immutable `_after`
    // deterministically on initial push and every subsequent `redo()`.
    if (!_captured) {
        _before.charset = _state->charset();
        _before.tileColors = _state->tileColors();
        _before.tileScreenColors = _state->tileScreenColors();
        _before.charColors = _state->charColors();
        _before.charScreenColors = _state->charScreenColors();
        _before.charMaterials = _state->charMaterials();
        _before.tileTags = _state->tileTags();
        _before.tileNames = _state->tileNames();
        _before.tileProperties = _state->tileProperties();
        _before.tileTable = _state->tileTable();
        _before.maps = _state->maps();
        _before.fontKerning = _state->fontKerning();
        _before.charIndex = _state->getCharIndex();
        _before.tileIndex = _state->getTileIndex();
        _captured = true;
    }
    _state->_applyOptimizationSnapshot(_after);
}

SetFontKerningCommand::SetFontKerningCommand(
    State* state,
    vchar64::FontKerningTable after_kerning,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _after(std::move(after_kerning))
{
    setText(_after.isEmpty() ? QObject::tr("Disable Font Kerning") : QObject::tr("Edit Font Kerning"));
}

void SetFontKerningCommand::undo()
{
    if (_captured) {
        _state->_setFontKerning(_before);
    }
}

void SetFontKerningCommand::redo()
{
    if (!_captured) {
        _before = _state->fontKerning();
        _captured = true;
    }
    _state->_setFontKerning(_after);
}

SetCharMaterialCommand::SetCharMaterialCommand(
    State* state,
    int char_index,
    uint8_t material,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _charIndex(char_index)
    , _new(static_cast<uint8_t>(material & State::kMaxCharMaterial))
{
    setText(QObject::tr("Char Material #%1 = %2").arg(_charIndex).arg(static_cast<int>(_new)));
}

void SetCharMaterialCommand::undo()
{
    if (_captured) {
        _state->_setCharMaterial(_charIndex, _old);
    }
}

void SetCharMaterialCommand::redo()
{
    if (!_captured) {
        _old = _state->getCharMaterial(_charIndex);
        _captured = true;
    }
    _state->_setCharMaterial(_charIndex, _new);
}

SetTileTagCommand::SetTileTagCommand(
    State* state,
    int tile_index,
    uint8_t tag,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
    , _new(tag)
{
    setText(QObject::tr("Tile Tag #%1 = %2").arg(_tileIndex).arg(static_cast<int>(_new)));
}

void SetTileTagCommand::undo()
{
    if (_captured) {
        _state->_setTileTag(_tileIndex, _old);
    }
}

void SetTileTagCommand::redo()
{
    if (!_captured) {
        _old = _state->getTileTag(_tileIndex);
        _captured = true;
    }
    _state->_setTileTag(_tileIndex, _new);
}

SetTileNameCommand::SetTileNameCommand(
    State* state,
    int tile_index,
    QString name,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _tileIndex(tile_index)
    , _new(State::sanitizeTileName(name))
{
    setText(QObject::tr("Rename Tile #%1").arg(_tileIndex));
}

void SetTileNameCommand::undo()
{
    if (_captured) {
        _state->_setTileName(_tileIndex, _old);
    }
}

void SetTileNameCommand::redo()
{
    if (!_captured) {
        _old = _state->getTileName(_tileIndex);
        _captured = true;
    }
    _state->_setTileName(_tileIndex, _new);
}
