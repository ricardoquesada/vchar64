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
// - Earliest-first sparse brush recording: PaintMapCommand::mergeWith()
//   inserts incoming sparse cells into _seenBeforeIndices and keeps only the
//   first pre-stroke snapshot per linearIndex, preserving original cell values
//   across self-overlapping drags in O(1) amortized time.

#include "commands.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QList>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QUndoCommand>
#include <QtGlobal>

#include "core/animation.h"
#include "core/clipboardcodec.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/terrainset.h"
#include "state.h"

namespace {

// Coalesces `edit` into `edits` keyed by packed 64-bit `(x, y)` coordinates in
// `edit_index_by_coord`, keeping the latest tile index and merging any explicit
// Color RAM or Screen RAM color flags without duplicating coordinates.
void CoalesceMapCellEdit(
    const State::MapCellEdit& edit,
    std::vector<State::MapCellEdit>& edits,
    std::unordered_map<uint64_t, size_t>& edit_index_by_coord)
{
    const uint64_t coord_key = (static_cast<uint64_t>(static_cast<uint32_t>(edit.coord.x())) << 32)
        | static_cast<uint64_t>(static_cast<uint32_t>(edit.coord.y()));
    const auto [it, inserted] = edit_index_by_coord.emplace(coord_key, edits.size());
    if (inserted) {
        edits.push_back(edit);
        return;
    }
    State::MapCellEdit& target = edits[it->second];
    target.tile = edit.tile;
    if (edit.applyColor) {
        target.applyColor = true;
        target.color = edit.color;
    }
    if (edit.applyScreenColor) {
        target.applyScreenColor = true;
        target.screenColor = edit.screenColor;
    }
}

// Intersects a destination [block_width x row_count] map paste/cut region at
// `linear_offset` with `map_size`, clamping horizontal and vertical extents to
// [0 .. map_width - destination_x] and [0 .. map_height - destination_y] so
// edge selections never wrap onto the next row or read/write past `_map.size()`.
// Returns the clipped map-cell rectangle, or an empty QRect when invalid.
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

    const int destination_x = linear_offset % map_width;
    const int destination_y = linear_offset / map_width;
    const int clipped_width = std::clamp(block_width, 0, map_width - destination_x);
    const int clipped_height = std::clamp(row_count, 0, map_height - destination_y);
    if (clipped_width <= 0 || clipped_height <= 0) {
        return { };
    }
    return QRect(destination_x, destination_y, clipped_width, clipped_height);
}

// Returns the translated user-facing label for a clipboard buffer type.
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
template <typename SourceElementT, typename DestVectorT>
void NormalizeMapCopyBuffer(
    const SourceElementT* buffer,
    State::CopyRange& copy_range,
    DestVectorT& out_buffer)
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
    out_buffer.assign(tight_size, static_cast<typename DestVectorT::value_type>(0U));

    const uint64_t row_width_cells = (copy_range.sourceRowWidth >= copy_range.blockSize)
        ? (static_cast<uint64_t>(copy_range.sourceRowWidth)
              * static_cast<uint64_t>(copy_range.count))
        : 0ULL;
    const bool has_explicit_row_width = (copy_range.offset == 0 && copy_range.skip <= 0)
        && (row_width_cells > 0ULL)
        && (copy_range.bufferSize > 0
            && static_cast<uint64_t>(copy_range.bufferSize) == row_width_cells);
    const bool is_already_tight = (copy_range.offset == 0)
        && ((copy_range.bufferSize > 0
                && static_cast<uint64_t>(copy_range.bufferSize) == static_cast<uint64_t>(tight_size))
            || (copy_range.bufferSize <= 0 && copy_range.skip <= 0));
    const int source_stride = has_explicit_row_width
        ? copy_range.sourceRowWidth
        : (is_already_tight
                  ? copy_range.blockSize
                  : (copy_range.blockSize + std::max(0, copy_range.skip)));

    for (int row = 0; row < copy_range.count; ++row) {
        const uint64_t source_row_offset = static_cast<uint64_t>(copy_range.offset)
            + static_cast<uint64_t>(row) * static_cast<uint64_t>(source_stride);
        size_t columns_to_read = static_cast<size_t>(copy_range.blockSize);
        if (copy_range.bufferSize > 0) {
            if (source_row_offset >= static_cast<uint64_t>(copy_range.bufferSize)) {
                break;
            }
            const size_t remaining_elements = static_cast<size_t>(
                static_cast<uint64_t>(copy_range.bufferSize) - source_row_offset);
            columns_to_read = std::min(columns_to_read, remaining_elements);
        }
        std::copy_n(
            buffer + static_cast<size_t>(source_row_offset),
            columns_to_read,
            out_buffer.data() + static_cast<size_t>(row) * static_cast<size_t>(copy_range.blockSize));
    }

    copy_range.offset = 0;
    copy_range.skip = 0;
    copy_range.sourceRowWidth = copy_range.blockSize;
    copy_range.bufferSize = static_cast<int>(tight_size);
}

// Packs the global PEN_MULTICOLOR1 (high nybble) and PEN_MULTICOLOR2 (low
// nybble) colors into a single VIC-II Screen RAM color byte.
[[nodiscard]] uint8_t ActiveGlobalScreenColor(const State& state) noexcept
{
    const unsigned int screen_high_nybble = static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)) & 0x0FU;
    const unsigned int screen_low_nybble = static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)) & 0x0FU;
    return static_cast<uint8_t>((screen_high_nybble << 4U) | screen_low_nybble);
}

// Lazily allocates and zero-fills `out_buffer` to `W * H * 8` bytes before
// capturing `tile_index`. Zero-filling prevents uninitialized tail reads on
// Formulaic tiles whose area exceeds `activeCharCount()`.
void CaptureTileBuffer(
    const State& state,
    int tile_index,
    std::vector<uint8_t>& out_buffer)
{
    const State::TileProperties tile_properties = state.tileProperties();
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    const size_t required_bytes = static_cast<size_t>(tile_width)
        * static_cast<size_t>(tile_height)
        * 8U;
    out_buffer.assign(required_bytes, uint8_t { 0U });
    state.copyTileFromIndex(tile_index, out_buffer.data(), static_cast<int>(out_buffer.size()));
}

// Switches `state`'s active editing bank to `bank_index` before applying or
// undoing a bank-scoped asset command so the user immediately sees the change.
void EnsureActiveBank(State* state, int bank_index)
{
    if (state != nullptr && state->activeBankIndex() != bank_index
        && bank_index >= 0 && bank_index < state->bankCount()) {
        state->setActiveBankIndex(bank_index);
    }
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
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
    , _pen(pen)
    , _mergeable(mergeable)
{
    _points.append(position);
    setText(QObject::tr("Paint Tile #%1").arg(_tileIndex));
}

PaintTileCommand::PaintTileCommand(
    State* state,
    int tile_index,
    const QList<QPoint>& positions,
    int pen,
    bool mergeable,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
    , _pen(pen)
    , _points(positions)
    , _mergeable(mergeable)
{
    setText(QObject::tr("Paint Tile #%1").arg(_tileIndex));
}

PaintTileCommand::PaintTileCommand(
    State* state,
    int tile_index,
    std::vector<State::TilePixelPenEdit> edits,
    bool mergeable,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
    , _pen(-1)
    , _edits(std::move(edits))
    , _mergeable(mergeable)
{
    setText(QObject::tr("Paint Tile #%1").arg(_tileIndex));
}

void PaintTileCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        EnsureActiveBank(_state, _bankIndex);
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void PaintTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->isValidTileIndex(_tileIndex)) {
            return;
        }
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        if (_pen < 0) {
            _state->_applyTilePointEdits(_tileIndex, _edits);
        } else {
            _state->_applyTilePoints(_tileIndex, _points, _pen);
        }
        CaptureTileBuffer(*_state, _tileIndex, _afterBuffer);
        _points.clear();
        _points.squeeze();
        _edits.clear();
        _edits.shrink_to_fit();
        _captured = true;
        return;
    }

    if (!_afterBuffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _afterBuffer.data(), static_cast<int>(_afterBuffer.size()));
    }
}

bool PaintTileCommand::mergeWith(const QUndoCommand* other)
{
    if (other->id() != id()) {
        return false;
    }

    const PaintTileCommand* const other_command = dynamic_cast<const PaintTileCommand*>(other);
    if (other_command == nullptr
        || !_captured
        || !other_command->_captured
        || _state != other_command->_state
        || _bankIndex != other_command->_bankIndex
        || _pen != other_command->_pen
        || _tileIndex != other_command->_tileIndex
        || !other_command->_mergeable) {
        return false;
    }

    if (!other_command->_afterBuffer.empty()) {
        _afterBuffer = other_command->_afterBuffer;
    }
    return true;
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
    , _bankIndex(state->activeBankIndex())
    , _copyRange(payload.toCopyRange())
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
        // TILES edits switch to the affected bank without switching active maps.
        _state->_setMapIndex(_mapIndex);
        _state->restoreMapPatch(_beforeMap);
    } else {
        EnsureActiveBank(_state, _bankIndex);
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
        if (_copyMapBuffer.empty()) {
            return;
        }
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
        const uint8_t* const color_data = _copyColorBuffer.empty() ? nullptr : _copyColorBuffer.data();
        const uint8_t* const screen_color_data = _copyScreenColorBuffer.empty() ? nullptr : _copyScreenColorBuffer.data();
        _state->_pasteMap(_offset, _copyRange, _copyMapBuffer.data(), color_data, screen_color_data);
        return;
    }

    EnsureActiveBank(_state, _bankIndex);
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

    if (_copyRange.type == State::CopyRange::TILES || _copyRange.type == State::CopyRange::CHARS) {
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
    }
}

CutCommand::CutCommand(
    State* state,
    const State::CopyRange& copy_range,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _offset(copy_range.offset)
    , _mapIndex(state->getMapIndex())
    , _bankIndex(state->activeBankIndex())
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
        // TILES edits switch to the affected bank without switching active maps.
        _state->_setMapIndex(_mapIndex);
        _state->restoreMapPatch(_beforeMap);
    } else {
        EnsureActiveBank(_state, _bankIndex);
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
            _applyColor = (_state->foregroundColorModeForMap(_mapIndex) == State::FOREGROUND_COLOR_PER_CHAR);
            _applyScreenColor = _applyColor && (_state->screenColorMapAt(_mapIndex) != nullptr);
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

    EnsureActiveBank(_state, _bankIndex);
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
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Flip Tile Horizontally #%1").arg(_tileIndex));
}

void FlipTileHCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        EnsureActiveBank(_state, _bankIndex);
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void FlipTileHCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->isValidTileIndex(_tileIndex) || _state->hasAliasedSubChars(_tileIndex)) {
            return;
        }
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _state->_tileFlipHorizontally(_tileIndex);
        CaptureTileBuffer(*_state, _tileIndex, _afterBuffer);
        _captured = true;
        return;
    }
    if (!_afterBuffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _afterBuffer.data(), static_cast<int>(_afterBuffer.size()));
    }
}

FlipTileVCommand::FlipTileVCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Flip Tile Vertically #%1").arg(_tileIndex));
}

void FlipTileVCommand::undo()
{
    EnsureActiveBank(_state, _bankIndex);
    _state->_tileFlipVertically(_tileIndex);
}

void FlipTileVCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    _state->_tileFlipVertically(_tileIndex);
}

ShiftLeftTileCommand::ShiftLeftTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Shift Tile Left #%1").arg(_tileIndex));
}

void ShiftLeftTileCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        EnsureActiveBank(_state, _bankIndex);
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void ShiftLeftTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->isValidTileIndex(_tileIndex) || _state->hasAliasedSubChars(_tileIndex)) {
            return;
        }
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _state->_tileShiftLeft(_tileIndex);
        CaptureTileBuffer(*_state, _tileIndex, _afterBuffer);
        _captured = true;
        return;
    }
    if (!_afterBuffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _afterBuffer.data(), static_cast<int>(_afterBuffer.size()));
    }
}

ShiftRightTileCommand::ShiftRightTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Shift Tile Right #%1").arg(_tileIndex));
}

void ShiftRightTileCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        EnsureActiveBank(_state, _bankIndex);
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void ShiftRightTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->isValidTileIndex(_tileIndex) || _state->hasAliasedSubChars(_tileIndex)) {
            return;
        }
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _state->_tileShiftRight(_tileIndex);
        CaptureTileBuffer(*_state, _tileIndex, _afterBuffer);
        _captured = true;
        return;
    }
    if (!_afterBuffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _afterBuffer.data(), static_cast<int>(_afterBuffer.size()));
    }
}

ShiftUpTileCommand::ShiftUpTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Shift Tile Up #%1").arg(_tileIndex));
}

void ShiftUpTileCommand::undo()
{
    EnsureActiveBank(_state, _bankIndex);
    _state->_tileShiftDown(_tileIndex);
}

void ShiftUpTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    _state->_tileShiftUp(_tileIndex);
}

ShiftDownTileCommand::ShiftDownTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Shift Tile Down #%1").arg(_tileIndex));
}

void ShiftDownTileCommand::undo()
{
    EnsureActiveBank(_state, _bankIndex);
    _state->_tileShiftUp(_tileIndex);
}

void ShiftDownTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    _state->_tileShiftDown(_tileIndex);
}

RotateTileCommand::RotateTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Rotate Tile #%1").arg(_tileIndex));
}

void RotateTileCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        EnsureActiveBank(_state, _bankIndex);
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void RotateTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->canRotateTile(_tileIndex)) {
            return;
        }
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _state->_tileRotate(_tileIndex);
        CaptureTileBuffer(*_state, _tileIndex, _afterBuffer);
        _captured = true;
        return;
    }
    if (!_afterBuffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _afterBuffer.data(), static_cast<int>(_afterBuffer.size()));
    }
}

InvertTileCommand::InvertTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Invert Tile #%1").arg(_tileIndex));
}

void InvertTileCommand::undo()
{
    EnsureActiveBank(_state, _bankIndex);
    _state->_tileInvert(_tileIndex);
}

void InvertTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    _state->_tileInvert(_tileIndex);
}

ClearTileCommand::ClearTileCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Clear Tile #%1").arg(_tileIndex));
}

void ClearTileCommand::undo()
{
    if (!_captured) {
        return;
    }
    EnsureActiveBank(_state, _bankIndex);
    if (_wasArbitrary) {
        _state->_setTileTableRow(_tileIndex, _oldTileRow);
    } else if (!_buffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void ClearTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured && _state->isValidTileIndex(_tileIndex)) {
        _wasArbitrary = _state->isArbitraryTileLayout();
        if (_wasArbitrary) {
            const State::TileProperties tile_properties = _state->tileProperties();
            const int tile_width = tile_properties.size.width();
            const int tile_height = tile_properties.size.height();
            _oldTileRow.resize(static_cast<size_t>(tile_width * tile_height));
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int char_index = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
                    _oldTileRow[static_cast<size_t>(sub_y * tile_width + sub_x)] = (char_index >= 0)
                        ? static_cast<uint16_t>(char_index)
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
    , _bankIndex(state->activeBankIndex())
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
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured || !_state->isArbitraryTileLayout() || !_state->isValidTileIndex(_tileIndex)) {
        return;
    }
    const QSize tile_size = _state->getTileProperties().size;
    const int width = std::max(1, tile_size.width());
    const int height = std::max(1, tile_size.height());
    std::vector<uint16_t> tile_row(static_cast<size_t>(width * height), uint16_t { 0U });
    for (int sub_y = 0; sub_y < height; ++sub_y) {
        for (int sub_x = 0; sub_x < width; ++sub_x) {
            const int current = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
            if (current >= 0) {
                tile_row[static_cast<size_t>(sub_y * width + sub_x)] = static_cast<uint16_t>(current);
            }
        }
    }
    // Replay patches in reverse order into a single row update so large drag
    // strokes bump _tileTableRevision and emit signals once instead of per cell.
    for (auto it = _patches.crbegin(); it != _patches.crend(); ++it) {
        if (it->subX >= 0 && it->subX < width && it->subY >= 0 && it->subY < height) {
            tile_row[static_cast<size_t>(it->subY * width + it->subX)] = it->oldChar;
        }
    }
    _state->_setTileTableRow(_tileIndex, tile_row);
}

void SetTileCharCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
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
    if (!_state->isArbitraryTileLayout() || !_state->isValidTileIndex(_tileIndex)) {
        return;
    }
    const QSize tile_size = _state->getTileProperties().size;
    const int width = std::max(1, tile_size.width());
    const int height = std::max(1, tile_size.height());
    std::vector<uint16_t> tile_row(static_cast<size_t>(width * height), uint16_t { 0U });
    for (int sub_y = 0; sub_y < height; ++sub_y) {
        for (int sub_x = 0; sub_x < width; ++sub_x) {
            const int current = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
            if (current >= 0) {
                tile_row[static_cast<size_t>(sub_y * width + sub_x)] = static_cast<uint16_t>(current);
            }
        }
    }
    for (const CellPatch& patch : _patches) {
        if (patch.subX >= 0 && patch.subX < width && patch.subY >= 0 && patch.subY < height) {
            tile_row[static_cast<size_t>(patch.subY * width + patch.subX)] = patch.newChar;
        }
    }
    _state->_setTileTableRow(_tileIndex, tile_row);
}

bool SetTileCharCommand::mergeWith(const QUndoCommand* other)
{
    if (other->id() != id()) {
        return false;
    }

    const SetTileCharCommand* const other_command = dynamic_cast<const SetTileCharCommand*>(other);
    if (other_command == nullptr
        || _state != other_command->_state
        || _bankIndex != other_command->_bankIndex
        || _tileIndex != other_command->_tileIndex
        || !other_command->_mergeable
        || !other_command->_captured) {
        return false;
    }

    _patches.insert(
        _patches.end(),
        other_command->_patches.cbegin(),
        other_command->_patches.cend());
    return true;
}

AddTileCommand::AddTileCommand(State* state, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
{
    setText(QObject::tr("Add Tile"));
}

AddTileCommand::AddTileCommand(State* state, int source_tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _sourceTileIndex(source_tile_index)
    , _isDuplicate(true)
{
    setText(QObject::tr("Duplicate Tile #%1").arg(_sourceTileIndex));
}

void AddTileCommand::undo()
{
    if (_captured) {
        EnsureActiveBank(_state, _bankIndex);
        _state->_tileRemove(
            _insertIndex,
            _previousTileIndex,
            _isDuplicate ? &_oldMaps : nullptr,
            &_beforeKerning,
            /*remapMaps=*/false,
            &_beforeTerrainSets,
            &_beforeAnimationSet);
    }
}

void AddTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->isArbitraryTileLayout() || _state->maxTiles() >= _state->maxAllowedTiles()) {
            return;
        }
        const State::TileProperties tile_properties = _state->tileProperties();
        const int tile_width = tile_properties.size.width();
        const int tile_height = tile_properties.size.height();
        const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
        _previousTileIndex = _state->getTileIndex();
        _beforeKerning = _state->fontKerning();
        _beforeTerrainSets = _state->terrainSets();
        _beforeAnimationSet = _state->animationSet();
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
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int char_index = _state->getTileCharIndex(_sourceTileIndex, sub_x, sub_y);
                    _tileChars[static_cast<size_t>(sub_y * tile_width + sub_x)] = (char_index >= 0)
                        ? static_cast<uint16_t>(char_index)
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
                const vchar64::GlyphSpacingMetric& source_metric = _beforeKerning.glyphs[static_cast<size_t>(_sourceTileIndex)];
                _insertedMetric = vchar64::GlyphSpacingMetric {
                    source_metric.leftMargin,
                    source_metric.advanceWidth,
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
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Delete Tile #%1").arg(_tileIndex));
}

void DeleteTileCommand::undo()
{
    if (_captured) {
        EnsureActiveBank(_state, _bankIndex);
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
            _deletedName,
            &_beforeTerrainSets,
            &_beforeAnimationSet);
    }
}

void DeleteTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->isArbitraryTileLayout()
            || !_state->isValidTileIndex(_tileIndex)
            || _state->maxTiles() <= 1) {
            return;
        }
        const State::TileProperties tile_properties = _state->tileProperties();
        const int tile_width = tile_properties.size.width();
        const int tile_height = tile_properties.size.height();
        _previousTileIndex = _state->getTileIndex();
        _deletedChars.resize(static_cast<size_t>(tile_width * tile_height));
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int char_index = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
                _deletedChars[static_cast<size_t>(sub_y * tile_width + sub_x)] = (char_index >= 0)
                    ? static_cast<uint16_t>(char_index)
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
        _beforeTerrainSets = _state->terrainSets();
        _beforeAnimationSet = _state->animationSet();
        _captured = true;
    }
    _state->_tileRemove(_tileIndex, -1, nullptr, nullptr, /*remapMaps=*/true);
}

DetachSharedTileCharsCommand::DetachSharedTileCharsCommand(
    State* state,
    int tile_index,
    std::vector<uint16_t> new_row,
    std::vector<SlotPatch> slot_patches,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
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
    EnsureActiveBank(_state, _bankIndex);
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
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->isArbitraryTileLayout() || !_state->isValidTileIndex(_tileIndex)) {
            return;
        }
        const State::TileProperties tile_properties = _state->tileProperties();
        const int tile_width = tile_properties.size.width();
        const int tile_height = tile_properties.size.height();
        _oldRow.resize(static_cast<size_t>(tile_width * tile_height));
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int char_index = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
                _oldRow[static_cast<size_t>(sub_y * tile_width + sub_x)] = (char_index >= 0)
                    ? static_cast<uint16_t>(char_index)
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
        EnsureActiveBank(_state, _bankIndex);
        _state->_restoreTileProperties(
            _old,
            _oldTileTable,
            _oldMaps,
            &_oldFontKerning,
            &_oldTileTags,
            &_oldTileNames,
            &_oldTerrainSets,
            &_oldAnimationSet,
            _oldRoomBankOverrides.empty() ? nullptr : &_oldRoomBankOverrides);
    }
}

void SetTilePropertiesCommand::redo()
{
    if (!_captured) {
        _bankIndex = _state->activeBankIndex();
        _old = _state->getTileProperties();
        _oldTileTable = _state->tileTable();
        _oldMaps = _state->maps();
        _oldFontKerning = _state->fontKerning();
        _oldTileTags = _state->tileTags();
        _oldTileNames = _state->tileNames();
        _oldTerrainSets = _state->terrainSets();
        _oldAnimationSet = _state->animationSet();
        _oldRoomBankOverrides = _state->roomBankOverrides();
        _captured = true;
    } else {
        EnsureActiveBank(_state, _bankIndex);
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
    EnsureActiveBank(_state, _bankIndex);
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
            &_oldTileNames,
            &_oldTerrainSets,
            &_oldAnimationSet,
            &_oldRoomBankOverrides);
        return;
    }
    _state->_setCharacterMode(
        _old,
        _oldRoomBankOverrides.empty() ? nullptr : &_oldRoomBankOverrides,
        _oldMaps.empty() ? nullptr : &_oldMaps);
}

void SetCharacterModeCommand::redo()
{
    if (!_captured) {
        _bankIndex = _state->activeBankIndex();
        _old = _state->characterMode();
        _hasBitmapSnapshot = State::isBitmapMode(_old) || State::isBitmapMode(_new);
        if (_hasBitmapSnapshot) {
            _oldMaps = _state->maps();
            _oldRoomBankOverrides = _state->roomBankOverrides();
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
            _oldFontKerning = _state->fontKerning();
            _oldTerrainSets = _state->terrainSets();
            _oldAnimationSet = _state->animationSet();
            _oldCharIndex = _state->getCharIndex();
            _oldTileIndex = _state->getTileIndex();
        } else if (_state->hasAnyRoomBankOverrides()) {
            _oldMaps = _state->maps();
            _oldRoomBankOverrides = _state->roomBankOverrides();
        }
        _captured = true;
    } else {
        EnsureActiveBank(_state, _bankIndex);
    }
    _state->_setCharacterMode(_new);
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
    , _mapIndex(state->getMapIndex())
    , _bankIndex(state->activeBankIndex())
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
        if (_targetsGlobalPen && _state->getMapIndex() != _mapIndex) {
            _state->_setMapIndex(_mapIndex);
        }
        EnsureActiveBank(_state, _bankIndex);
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
        if (_isCharTarget) {
            const bool is_char_screen = _state->isBitmapMode()
                && (_pen == State::PEN_MULTICOLOR1 || _pen == State::PEN_MULTICOLOR2);
            _targetsGlobalPen = (_pen != State::PEN_FOREGROUND) && !is_char_screen;
        } else {
            const bool is_per_tile = (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE);
            const bool is_per_tile_pen = is_per_tile
                && (_pen == State::PEN_FOREGROUND
                    || (_state->isBitmapMode()
                        && (_pen == State::PEN_MULTICOLOR1 || _pen == State::PEN_MULTICOLOR2)));
            _targetsGlobalPen = !is_per_tile_pen;
        }
        if (_targetsGlobalPen && _state->getMapIndex() != _mapIndex) {
            _state->_setMapIndex(_mapIndex);
        }
        EnsureActiveBank(_state, _bankIndex);
        // Pin negative default indices on first execution so later undo/redo
        // targets the original tile/char even after the user changes selection.
        if (_tileIdx < 0) {
            _tileIdx = _isCharTarget ? _state->getCharIndex() : _state->getTileIndex();
        }
        if (_isCharTarget) {
            const int char_limit = _state->activeCharCount();
            if (_tileIdx < 0 || _tileIdx >= char_limit) {
                _tileIdx = std::clamp(_state->getCharIndex(), 0, char_limit - 1);
            }
            if (!_targetsGlobalPen) {
                if (_state->isBitmapMode() && _pen == State::PEN_MULTICOLOR1) {
                    _old = static_cast<int>((_state->getScreenColorForChar(_tileIdx) >> 4U) & 0x0FU);
                } else if (_state->isBitmapMode() && _pen == State::PEN_MULTICOLOR2) {
                    _old = static_cast<int>(_state->getScreenColorForChar(_tileIdx) & 0x0FU);
                } else {
                    const State::CharColorsBuffer& char_colors = _state->charColors();
                    _old = (static_cast<size_t>(_tileIdx) < char_colors.size())
                        ? static_cast<int>(char_colors[static_cast<size_t>(_tileIdx)] & 0x0FU)
                        : static_cast<int>(State::TILE_COLORS_DEFAULT & 0x0FU);
                }
            } else {
                _old = _state->getGlobalColorForPen(_pen);
            }
        } else {
            _old = _state->getColorForPen(_pen, _tileIdx);
        }
        _captured = true;
    } else {
        if (_targetsGlobalPen && _state->getMapIndex() != _mapIndex) {
            _state->_setMapIndex(_mapIndex);
        }
        EnsureActiveBank(_state, _bankIndex);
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
        EnsureActiveBank(_state, _bankIndex);
        _state->_setForegroundColorMode(
            _oldMode,
            _oldRoomBankOverrides.empty() ? nullptr : &_oldRoomBankOverrides,
            _oldMaps.empty() ? nullptr : &_oldMaps);
    }
}

void SetForegroundColorMode::redo()
{
    if (!_captured) {
        _bankIndex = _state->activeBankIndex();
        _oldMode = _state->getForegroundColorMode();
        if (_state->hasAnyRoomBankOverrides()) {
            _oldRoomBankOverrides = _state->roomBankOverrides();
            _oldMaps = _state->maps();
        }
        _captured = true;
    } else {
        EnsureActiveBank(_state, _bankIndex);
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
        // Atomically restore all map buffers, color-map buffers, screen-color buffers, per-map dimensions, entities, and room overrides.
        _state->_restoreMapsVariable(
            _oldMaps,
            _oldColorMaps,
            _oldMapSizes,
            _oldScreenColorMaps.empty() ? nullptr : &_oldScreenColorMaps,
            _oldEntityLayers,
            &_oldRoomColorOverrides,
            &_oldRoomBankOverrides);
    }
}

void SetMapSizeCommand::redo()
{
    if (!_captured) {
        // Lazily snapshot every map, color-map, screen-color buffer, per-map size, entity layer, and room overrides before resizing.
        _oldMapSizes = _state->mapSizes();
        _oldMaps = _state->maps();
        _oldColorMaps = _state->colorMaps();
        _oldScreenColorMaps = _state->screenColorMaps();
        _oldEntityLayers = _state->entityLayers();
        _oldRoomColorOverrides = _state->roomColorOverrides();
        _oldRoomBankOverrides = _state->roomBankOverrides();
        _captured = true;
    }
    _state->_setMapSize(_new);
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

    // Capture _before, _startCoord, _targetTile, and active pen colors from the
    // untouched map BEFORE writing _plan.coords so pre-existing obstacle walls
    // and colors inside _plan.bounds remain bit-exact across undo()/redo().
    if (!_captured) {
        if (_plan.coords.empty()) {
            return;
        }
        _startCoord = _plan.coords.front();
        const int map_width = _state->getMapSize().width();
        const State::MapBuffer& active_map = _state->getMapBuffer();
        const size_t start_linear = static_cast<size_t>(_startCoord.y()) * static_cast<size_t>(map_width)
            + static_cast<size_t>(_startCoord.x());
        if (start_linear >= active_map.size()) {
            return;
        }
        _targetTile = active_map[start_linear];
        _applyColor = (_state->foregroundColorModeForMap(_mapIndex) == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        _applyScreenColor = _applyColor && (_state->screenColorMapAt(_mapIndex) != nullptr);
        _screenColor = ActiveGlobalScreenColor(*_state);
        _before = _state->captureMapPatch(_plan.bounds);
        _captured = true;

        _state->_applyFloodFillCoords(_plan.coords, _tileIdx, _applyColor, _fgColor, _applyScreenColor, _screenColor);
        // Release the potentially large coordinate list immediately after initial
        // execution; subsequent redo() calls recompute the exact region from
        // `_startCoord` and `_targetTile` on the restored map.
        _plan.coords.clear();
        _plan.coords.shrink_to_fit();
        return;
    }

    const State::FloodFillPlan recomputed = _state->collectFloodFillRegion(_startCoord, _targetTile, _tileIdx);
    if (recomputed.coords.empty()) {
        return;
    }
    _state->_applyFloodFillCoords(recomputed.coords, _tileIdx, _applyColor, _fgColor, _applyScreenColor, _screenColor);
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
    , _tileIdx(static_cast<uint16_t>(
          std::clamp(tile_index, 0, std::max(0, state->maxTilesForCell(position) - 1))))
    , _mergeable(mergeable)
    , _mapSize(state->getMapSize())
{
    _points.append(position);
    setText(QObject::tr("Paint Map #%1").arg(static_cast<int>(_tileIdx)));
}

void PaintMapCommand::undo()
{
    if (_captured && !_beforeCells.empty()) {
        _state->_setMapIndex(_mapIndex);
        _state->restoreSparseMapCells(_beforeCells, _hasScreenColors);
    }
}

void PaintMapCommand::redo()
{
    _state->_setMapIndex(_mapIndex);

    // Capture `_applyColor`, `_fgColor`, and pre-stroke cell state on initial redo()
    // so undoing, changing the foreground pen, and redoing stamps the original color.
    if (!_captured && !_points.isEmpty() && _state->isValidMapCoord(_points.first())) {
        _applyColor = (_state->foregroundColorModeForMap(_mapIndex) == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        _hasScreenColors = (_state->screenColorMapAt(_mapIndex) != nullptr);
        _applyScreenColor = _applyColor && _hasScreenColors;
        _screenColor = ActiveGlobalScreenColor(*_state);
        const State::SparseMapCell before_cell = _state->captureSparseMapCell(_points.first());
        _beforeCells.push_back(before_cell);
        _seenBeforeIndices.insert(before_cell.linearIndex);
        _captured = true;
    }

    _state->_applyMapPoints(_points, _tileIdx, _applyColor, _fgColor, _applyScreenColor, _screenColor);
}

bool PaintMapCommand::mergeWith(const QUndoCommand* other)
{
    if (other->id() != id()) {
        return false;
    }

    const PaintMapCommand* const other_command = dynamic_cast<const PaintMapCommand*>(other);
    // Never coalesce drag strokes across different maps, tiles, sizes, or foreground modes/colors.
    if (other_command == nullptr
        || _state != other_command->_state
        || _mapIndex != other_command->_mapIndex
        || _tileIdx != other_command->_tileIdx
        || _applyColor != other_command->_applyColor
        || (_applyColor && _fgColor != other_command->_fgColor)
        || _applyScreenColor != other_command->_applyScreenColor
        || (_applyScreenColor && _screenColor != other_command->_screenColor)
        || !other_command->_mergeable
        || _mapSize != other_command->_mapSize
        || _state->mapSize() != _mapSize) {
        return false;
    }

    const size_t count = other_command->_beforeCells.size();
    for (size_t cell_index = 0U; cell_index < count; ++cell_index) {
        const State::SparseMapCell& incoming = other_command->_beforeCells[cell_index];
        if (_seenBeforeIndices.insert(incoming.linearIndex).second) {
            _beforeCells.push_back(incoming);
            if (static_cast<qsizetype>(cell_index) < other_command->_points.size()) {
                _points.append(other_command->_points[static_cast<qsizetype>(cell_index)]);
            }
        }
    }
    if (!_captured && !_beforeCells.empty()) {
        _hasScreenColors = _hasScreenColors || other_command->_hasScreenColors;
        _captured = true;
    }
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
    , _tileIdx(static_cast<uint16_t>(
          std::clamp(tile_index, 0, std::max(0, state->maxTilesAcrossBanks() - 1))))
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
        _applyColor = (_state->foregroundColorModeForMap(_mapIndex) == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        _applyScreenColor = _applyColor && (_state->screenColorMapAt(_mapIndex) != nullptr);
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
    , _startTileIdx(static_cast<uint16_t>(
          std::clamp(start_tile_index, 0, std::max(0, state->maxTilesAcrossBanks() - 1))))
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
        _applyColor = (_state->foregroundColorModeForMap(_mapIndex) == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        _applyScreenColor = _applyColor && (_state->screenColorMapAt(_mapIndex) != nullptr);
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
    , _mapIndex(state->getMapIndex())
    , _singleMapOnly(!state->hasUniformMapSizes())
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
    if (!_captured || !_applied) {
        return;
    }

    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }

    switch (_operation) {
    case Operation::InsertRow:
        _state->_deleteMapRow(
            _resolvedIndex,
            _singleMapOnly,
            &_oldEntityLayers,
            &_oldRoomColorOverrides,
            &_oldRoomBankOverrides);
        break;
    case Operation::DeleteRow:
        _state->_restoreMapRow(
            _resolvedIndex,
            _deletedMaps,
            _deletedColorMaps,
            _deletedScreenColorMaps,
            _singleMapOnly,
            &_oldEntityLayers,
            &_oldRoomColorOverrides,
            &_oldRoomBankOverrides);
        break;
    case Operation::InsertColumn:
        _state->_deleteMapColumn(
            _resolvedIndex,
            _singleMapOnly,
            &_oldEntityLayers,
            &_oldRoomColorOverrides,
            &_oldRoomBankOverrides);
        break;
    case Operation::DeleteColumn:
        _state->_restoreMapColumn(
            _resolvedIndex,
            _deletedMaps,
            _deletedColorMaps,
            _deletedScreenColorMaps,
            _singleMapOnly,
            &_oldEntityLayers,
            &_oldRoomColorOverrides,
            &_oldRoomBankOverrides);
        break;
    }
}

void ModifyMapRowColCommand::redo()
{
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }

    if (!_captured) {
        const QSize old_size = _state->getMapSize();
        const int width = old_size.width();
        const int height = old_size.height();
        _captured = true;
        _applied = false;

        const auto capture_row_slice = [&](size_t map_slot, size_t row_offset) {
            const State::MapBuffer& map_buffer = _state->maps()[map_slot];
            State::MapBuffer map_slice(static_cast<size_t>(width), static_cast<uint16_t>(0U));
            if (row_offset + static_cast<size_t>(width) <= map_buffer.size()) {
                std::copy_n(map_buffer.data() + row_offset, static_cast<size_t>(width), map_slice.data());
            }
            _deletedMaps.push_back(std::move(map_slice));

            if (map_slot < _state->colorMaps().size()) {
                const State::ColorMapBuffer& color_buffer = _state->colorMaps()[map_slot];
                State::ColorMapBuffer color_slice(static_cast<size_t>(width), State::TILE_COLORS_DEFAULT);
                if (row_offset + static_cast<size_t>(width) <= color_buffer.size()) {
                    std::copy_n(color_buffer.data() + row_offset, static_cast<size_t>(width), color_slice.data());
                }
                _deletedColorMaps.push_back(std::move(color_slice));
            }
            if (map_slot < _state->screenColorMaps().size()) {
                const State::ScreenColorMapBuffer& screen_color_buffer = _state->screenColorMaps()[map_slot];
                if (screen_color_buffer.empty()) {
                    // Push an empty placeholder so uniform-map `slice_index == map_index` stays aligned on undo().
                    _deletedScreenColorMaps.emplace_back();
                } else {
                    State::ScreenColorMapBuffer screen_slice(static_cast<size_t>(width), State::kDefaultScreenColor);
                    if (row_offset + static_cast<size_t>(width) <= screen_color_buffer.size()) {
                        std::copy_n(
                            screen_color_buffer.data() + row_offset,
                            static_cast<size_t>(width),
                            screen_slice.data());
                    }
                    _deletedScreenColorMaps.push_back(std::move(screen_slice));
                }
            }
        };

        const auto capture_col_slice = [&](size_t map_slot) {
            const State::MapBuffer& map_buffer = _state->maps()[map_slot];
            State::MapBuffer map_slice(static_cast<size_t>(height), static_cast<uint16_t>(0U));
            for (int row = 0; row < height; ++row) {
                const size_t cell_index = static_cast<size_t>(row) * static_cast<size_t>(width)
                    + static_cast<size_t>(_resolvedIndex);
                if (cell_index < map_buffer.size()) {
                    map_slice[static_cast<size_t>(row)] = map_buffer[cell_index];
                }
            }
            _deletedMaps.push_back(std::move(map_slice));

            if (map_slot < _state->colorMaps().size()) {
                const State::ColorMapBuffer& color_buffer = _state->colorMaps()[map_slot];
                State::ColorMapBuffer color_slice(static_cast<size_t>(height), State::TILE_COLORS_DEFAULT);
                for (int row = 0; row < height; ++row) {
                    const size_t cell_index = static_cast<size_t>(row) * static_cast<size_t>(width)
                        + static_cast<size_t>(_resolvedIndex);
                    if (cell_index < color_buffer.size()) {
                        color_slice[static_cast<size_t>(row)] = color_buffer[cell_index];
                    }
                }
                _deletedColorMaps.push_back(std::move(color_slice));
            }
            if (map_slot < _state->screenColorMaps().size()) {
                const State::ScreenColorMapBuffer& screen_color_buffer = _state->screenColorMaps()[map_slot];
                if (screen_color_buffer.empty()) {
                    // Push an empty placeholder so uniform-map `slice_index == map_index` stays aligned on undo().
                    _deletedScreenColorMaps.emplace_back();
                } else {
                    State::ScreenColorMapBuffer screen_slice(static_cast<size_t>(height), State::kDefaultScreenColor);
                    for (int row = 0; row < height; ++row) {
                        const size_t cell_index = static_cast<size_t>(row) * static_cast<size_t>(width)
                            + static_cast<size_t>(_resolvedIndex);
                        if (cell_index < screen_color_buffer.size()) {
                            screen_slice[static_cast<size_t>(row)] = screen_color_buffer[cell_index];
                        }
                    }
                    _deletedScreenColorMaps.push_back(std::move(screen_slice));
                }
            }
        };

        const size_t active_slot = static_cast<size_t>(
            std::clamp(_mapIndex, 0, static_cast<int>(_state->maps().size()) - 1));

        switch (_operation) {
        case Operation::InsertRow: {
            const QSize new_size(width, height + 1);
            const bool can_resize = _singleMapOnly
                ? _state->canResizeActiveMapTo(new_size)
                : _state->canResizeMapsTo(new_size);
            if (can_resize) {
                _resolvedIndex = std::clamp(_index, 0, height);
                _applied = true;
            }
            break;
        }
        case Operation::InsertColumn: {
            const QSize new_size(width + 1, height);
            const bool can_resize = _singleMapOnly
                ? _state->canResizeActiveMapTo(new_size)
                : _state->canResizeMapsTo(new_size);
            if (can_resize) {
                _resolvedIndex = std::clamp(_index, 0, width);
                _applied = true;
            }
            break;
        }
        case Operation::DeleteRow:
            if (height > 1) {
                _resolvedIndex = std::clamp(_index, 0, height - 1);
                const size_t row_offset = static_cast<size_t>(_resolvedIndex) * static_cast<size_t>(width);
                if (_singleMapOnly) {
                    capture_row_slice(active_slot, row_offset);
                } else {
                    const size_t map_count = _state->maps().size();
                    _deletedMaps.reserve(map_count);
                    _deletedColorMaps.reserve(_state->colorMaps().size());
                    _deletedScreenColorMaps.reserve(_state->screenColorMaps().size());
                    for (size_t map_slot = 0U; map_slot < map_count; ++map_slot) {
                        capture_row_slice(map_slot, row_offset);
                    }
                }
                _applied = true;
            }
            break;
        case Operation::DeleteColumn:
            if (width > 1) {
                _resolvedIndex = std::clamp(_index, 0, width - 1);
                if (_singleMapOnly) {
                    capture_col_slice(active_slot);
                } else {
                    const size_t map_count = _state->maps().size();
                    _deletedMaps.reserve(map_count);
                    _deletedColorMaps.reserve(_state->colorMaps().size());
                    _deletedScreenColorMaps.reserve(_state->screenColorMaps().size());
                    for (size_t map_slot = 0U; map_slot < map_count; ++map_slot) {
                        capture_col_slice(map_slot);
                    }
                }
                _applied = true;
            }
            break;
        }

        if (_applied) {
            if (_singleMapOnly) {
                _oldEntityLayers = { _state->entityLayer(_mapIndex) };
                _oldRoomColorOverrides = { _state->roomColorOverridesForMap(_mapIndex) };
                _oldRoomBankOverrides = { _state->roomBankOverridesForMap(_mapIndex) };
            } else {
                _oldEntityLayers = _state->entityLayers();
                _oldRoomColorOverrides = _state->roomColorOverrides();
                _oldRoomBankOverrides = _state->roomBankOverrides();
            }
        }
    }

    if (!_applied) {
        return;
    }

    switch (_operation) {
    case Operation::InsertRow:
        _state->_insertMapRow(_resolvedIndex, _singleMapOnly);
        break;
    case Operation::DeleteRow:
        _state->_deleteMapRow(_resolvedIndex, _singleMapOnly);
        break;
    case Operation::InsertColumn:
        _state->_insertMapColumn(_resolvedIndex, _singleMapOnly);
        break;
    case Operation::DeleteColumn:
        _state->_deleteMapColumn(_resolvedIndex, _singleMapOnly);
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
        _state->_restoreActiveMapPlanes(
            _oldMap,
            _applyColor ? &_oldColorMap : nullptr,
            (_applyScreenColor && !_oldScreenColorMap.empty()) ? &_oldScreenColorMap : nullptr,
            _mapSize);
    }
}

void ClearMapCommand::redo()
{
    _state->_setMapIndex(_mapIndex);
    // Snapshot the tile plane plus active mode/pen on initial redo() — and copy
    // color planes only when `_applyColor` is active — so undo()/redo() remains
    // deterministic without retaining unused color buffers.
    if (!_captured) {
        _mapSize = _state->getMapSize();
        _oldMap = _state->getMapBuffer();
        _applyColor = (_state->foregroundColorModeForMap(_mapIndex) == State::FOREGROUND_COLOR_PER_CHAR);
        _fgColor = static_cast<uint8_t>(_state->getGlobalColorForPen(State::PEN_FOREGROUND));
        if (_applyColor) {
            _oldColorMap = _state->getColorMapBuffer();
            if (const State::ScreenColorMapBuffer* const active_screen_map = _state->screenColorMapAt(_mapIndex);
                active_screen_map != nullptr) {
                _oldScreenColorMap = *active_screen_map;
            }
        }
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
    State::ScreenColorMapBuffer initial_screen_color_map,
    const QSize& initial_map_size,
    const QString& initial_map_name,
    std::optional<State::MapColorOverride> initial_color_override,
    std::optional<vchar64::MapEntityLayer> initial_entity_layer,
    std::optional<State::RoomColorMap> initial_room_color_overrides,
    int initial_map_bank_index,
    std::optional<State::RoomBankMap> initial_room_bank_overrides)
    : QUndoCommand(parent)
    , _state(state)
    , _insertIndex(insert_index)
    , _initialMap(std::move(initial_map))
    , _initialColorMap(std::move(initial_color_map))
    , _initialScreenColorMap(std::move(initial_screen_color_map))
    , _initialMapSize(initial_map_size)
    , _initialMapName(initial_map_name)
    , _initialColorOverride(std::move(initial_color_override))
    , _initialEntityLayer(std::move(initial_entity_layer))
    , _initialRoomColorOverrides(std::move(initial_room_color_overrides))
    , _initialMapBankIndex(initial_map_bank_index)
    , _initialRoomBankOverrides(std::move(initial_room_bank_overrides))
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
        const QSize resolved_size = (_initialMapSize == QSize())
            ? _state->getMapSize()
            : _initialMapSize;
        if (!_state->canAddMap(resolved_size)) {
            return;
        }
        // Record the caller's active map and target size so undo()/redo() remain
        // deterministic even after switching between heterogeneous maps.
        _initialMapSize = resolved_size;
        _previousMapIndex = _state->getMapIndex();
        if (!_isDuplicate) {
            _insertIndex = _state->getMapCount();
            const size_t cell_count = static_cast<size_t>(_initialMapSize.width())
                * static_cast<size_t>(_initialMapSize.height());
            _initialMap.assign(cell_count, 0U);
            _initialColorMap.assign(cell_count, State::TILE_COLORS_DEFAULT);
            if (_state->isBitmapModeForBank(_initialMapBankIndex)) {
                _initialScreenColorMap.assign(cell_count, State::kDefaultScreenColor);
            }
        } else {
            _insertIndex = std::clamp(_insertIndex, 0, _state->getMapCount());
        }
        _captured = true;
    }
    _state->_mapInsert(
        _insertIndex,
        _initialMap,
        _initialColorMap,
        _initialScreenColorMap,
        _initialMapName,
        _initialMapSize,
        _initialColorOverride.has_value() ? &(*_initialColorOverride) : nullptr,
        _initialEntityLayer.has_value() ? &(*_initialEntityLayer) : nullptr,
        _initialRoomColorOverrides.has_value() ? &(*_initialRoomColorOverrides) : nullptr,
        _initialMapBankIndex,
        _initialRoomBankOverrides.has_value() ? &(*_initialRoomBankOverrides) : nullptr);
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
        _state->_mapInsert(
            _mapIndex,
            _oldMap,
            _oldColorMap,
            _oldScreenColorMap,
            _oldMapName,
            _oldMapSize,
            &_oldMapColorOverride,
            &_oldMapEntityLayer,
            &_oldRoomColorOverrides,
            _oldMapBankIndex,
            &_oldRoomBankOverrides);
    }
}

void DeleteMapCommand::redo()
{
    if (!_captured) {
        if (_state->getMapCount() <= 1) {
            return;
        }
        // Snapshot the deleted map, color planes, name, dimensions, color override,
        // bank assignment, and entity layer once so undo() reinserts everything losslessly.
        _mapIndex = std::clamp(_mapIndex, 0, _state->getMapCount() - 1);
        _oldMap = _state->mapAt(_mapIndex);
        _oldColorMap = _state->colorMapAt(_mapIndex);
        _oldMapName = _state->getMapName(_mapIndex);
        _oldMapSize = _state->getMapSize(_mapIndex);
        _oldMapColorOverride = _state->mapColorOverride(_mapIndex);
        _oldRoomColorOverrides = _state->roomColorOverridesForMap(_mapIndex);
        _oldMapBankIndex = _state->mapBankIndex(_mapIndex);
        _oldRoomBankOverrides = _state->roomBankOverridesForMap(_mapIndex);
        _oldMapEntityLayer = _state->entityLayer(_mapIndex);
        if (const State::ScreenColorMapBuffer* const active_screen_map = _state->screenColorMapAt(_mapIndex);
            active_screen_map != nullptr) {
            _oldScreenColorMap = *active_screen_map;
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
        const bool capture_all_banks = _after.optimizeAllBanks;
        _before.optimizeAllBanks = capture_all_banks;
        _before.targetBankIndex = _after.targetBankIndex;
        _before.activeBankIndex = _state->activeBankIndex();
        if (capture_all_banks) {
            _before.banks = _state->captureAllCharsetBanks();
        } else {
            EnsureActiveBank(_state, _after.targetBankIndex);
            _before.charset = _state->charset();
            _before.tileColors = _state->tileColors();
            _before.tileScreenColors = _state->tileScreenColors();
            _before.charColors = _state->charColors();
            _before.charScreenColors = _state->charScreenColors();
            _before.charMaterials = _state->charMaterials();
            _before.tileTags = _state->tileTags();
            _before.tileNames = _state->tileNames();
            _before.tileTable = _state->tileTable();
        }
        _before.tileProperties = _state->tileProperties();
        _before.maps = _state->maps();
        _before.fontKerning = _state->fontKerning();
        _before.animationSet = _state->animationSet();
        _before.terrainSets = _state->terrainSets();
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
    , _bankIndex(state->activeBankIndex())
    , _charIndex(char_index)
    , _new(static_cast<uint8_t>(material & State::kMaxCharMaterial))
{
    setText(QObject::tr("Char Material #%1 = %2").arg(_charIndex).arg(static_cast<int>(_new)));
}

void SetCharMaterialCommand::undo()
{
    if (_captured) {
        EnsureActiveBank(_state, _bankIndex);
        _state->_setCharMaterial(_charIndex, _old);
    }
}

void SetCharMaterialCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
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
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
    , _new(tag)
{
    setText(QObject::tr("Tile Tag #%1 = %2").arg(_tileIndex).arg(static_cast<int>(_new)));
}

void SetTileTagCommand::undo()
{
    if (_captured) {
        EnsureActiveBank(_state, _bankIndex);
        _state->_setTileTag(_tileIndex, _old);
    }
}

void SetTileTagCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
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
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
    , _new(State::sanitizeTileName(name))
{
    setText(QObject::tr("Rename Tile #%1").arg(_tileIndex));
}

void SetTileNameCommand::undo()
{
    if (_captured) {
        EnsureActiveBank(_state, _bankIndex);
        _state->_setTileName(_tileIndex, _old);
    }
}

void SetTileNameCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        _old = _state->getTileName(_tileIndex);
        _captured = true;
    }
    _state->_setTileName(_tileIndex, _new);
}

FloodFillTileCommand::FloodFillTileCommand(
    State* state,
    int tile_index,
    const QPoint& pixel_position,
    int pen,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
    , _pixelPos(pixel_position)
    , _pen(pen)
{
    setText(QObject::tr("Flood Fill Tile #%1").arg(_tileIndex));
}

void FloodFillTileCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        EnsureActiveBank(_state, _bankIndex);
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void FloodFillTileCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->isValidTileIndex(_tileIndex)) {
            return;
        }
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _state->_tileFloodFill(_tileIndex, _pixelPos, _pen);
        CaptureTileBuffer(*_state, _tileIndex, _afterBuffer);
        _captured = true;
        return;
    }
    if (!_afterBuffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _afterBuffer.data(), static_cast<int>(_afterBuffer.size()));
    }
}

ReflectTileHCommand::ReflectTileHCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Reflect Tile H #%1").arg(_tileIndex));
}

void ReflectTileHCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        EnsureActiveBank(_state, _bankIndex);
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void ReflectTileHCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        if (!_state->isValidTileIndex(_tileIndex)) {
            return;
        }
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _state->_tileReflectHorizontally(_tileIndex);
        CaptureTileBuffer(*_state, _tileIndex, _afterBuffer);
        _captured = true;
        return;
    }
    if (!_afterBuffer.empty()) {
        _state->copyTileToIndex(_tileIndex, _afterBuffer.data(), static_cast<int>(_afterBuffer.size()));
    }
}

ReflectTileVCommand::ReflectTileVCommand(State* state, int tile_index, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileIndex(tile_index)
{
    setText(QObject::tr("Reflect Tile V #%1").arg(_tileIndex));
}

void ReflectTileVCommand::undo()
{
    if (_captured && !_buffer.empty()) {
        EnsureActiveBank(_state, _bankIndex);
        _state->copyTileToIndex(_tileIndex, _buffer.data(), static_cast<int>(_buffer.size()));
    }
}

void ReflectTileVCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured && _state->isValidTileIndex(_tileIndex)) {
        CaptureTileBuffer(*_state, _tileIndex, _buffer);
        _captured = true;
    }
    _state->_tileReflectVertically(_tileIndex);
}

SwapPensCommand::SwapPensCommand(
    State* state,
    std::vector<int> char_indices,
    int pen_a,
    int pen_b,
    const QString& text,
    QUndoCommand* parent,
    int source_tile_index)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _charIndices(std::move(char_indices))
    , _penA(pen_a)
    , _penB(pen_b)
    , _sourceTileIndex(source_tile_index)
{
    setText(text.isEmpty() ? QObject::tr("Swap Pens") : text);
}

void SwapPensCommand::undo()
{
    if (_captured) {
        EnsureActiveBank(_state, _bankIndex);
        _state->_replaceCharset(_beforeCharset);
    }
}

void SwapPensCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        _beforeCharset = _state->charset();
        _state->_charsSwapPens(_charIndices, _penA, _penB, _sourceTileIndex);
        _afterCharset = _state->charset();
        _captured = true;
        return;
    }
    _state->_replaceCharset(_afterCharset);
}

SwapCharsCommand::SwapCharsCommand(State* state, int char_a, int char_b, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _charA(char_a)
    , _charB(char_b)
{
    setText(QObject::tr("Swap Chars #%1 <-> #%2").arg(_charA).arg(_charB));
}

void SwapCharsCommand::undo()
{
    if (_captured) {
        _state->_restoreFullAssetSnapshot(_before);
    }
}

void SwapCharsCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        const bool modifies_maps = _state->isIdentity1x1FormulaLayout();
        _before = _state->_captureFullAssetSnapshot(modifies_maps);
        _captured = true;
    }
    _state->_swapChars(_charA, _charB);
}

SwapTilesCommand::SwapTilesCommand(State* state, int tile_a, int tile_b, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _tileA(tile_a)
    , _tileB(tile_b)
{
    setText(QObject::tr("Swap Tiles #%1 <-> #%2").arg(_tileA).arg(_tileB));
}

void SwapTilesCommand::undo()
{
    if (_captured) {
        _state->_restoreFullAssetSnapshot(_before);
    }
}

void SwapTilesCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        _before = _state->_captureFullAssetSnapshot();
        _captured = true;
    }
    _state->_swapTiles(_tileA, _tileB);
}

ModifyCharSlotCommand::ModifyCharSlotCommand(
    State* state,
    int char_index,
    bool is_insert,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _charIndex(char_index)
    , _isInsert(is_insert)
{
    setText(_isInsert
            ? QObject::tr("Insert Char Slot #%1").arg(_charIndex)
            : QObject::tr("Delete Char Slot #%1").arg(_charIndex));
}

void ModifyCharSlotCommand::undo()
{
    if (_captured) {
        _state->_restoreFullAssetSnapshot(_before);
    }
}

void ModifyCharSlotCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        const bool modifies_maps = _state->isIdentity1x1FormulaLayout();
        _before = _state->_captureFullAssetSnapshot(modifies_maps);
        _captured = true;
    }
    if (_isInsert) {
        _state->_charInsertAt(_charIndex);
    } else {
        _state->_charDeleteAt(_charIndex);
    }
}

PaintMapCellsCommand::PaintMapCellsCommand(
    State* state,
    std::vector<State::MapCellEdit> edits,
    bool mergeable,
    const QString& text,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _edits(std::move(edits))
    , _mergeable(mergeable)
    , _restoreScreenColors(state->isBitmapModeForMap(state->getMapIndex()))
{
    setText(text.isEmpty() ? QObject::tr("Paint Map Cells") : text);
}

void PaintMapCellsCommand::undo()
{
    if (!_captured || _beforeCells.empty()) {
        return;
    }
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    _state->restoreSparseMapCells(_beforeCells, _restoreScreenColors);
}

void PaintMapCellsCommand::redo()
{
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    if (!_captured) {
        _beforeCells.reserve(_edits.size());
        _editIndexByCoord.reserve(_edits.size());
        std::vector<State::MapCellEdit> coalesced;
        coalesced.reserve(_edits.size());
        for (const State::MapCellEdit& edit : _edits) {
            if (!_state->isValidMapCoord(edit.coord)) {
                continue;
            }
            const State::SparseMapCell cell = _state->captureSparseMapCell(edit.coord);
            if (_capturedIndices.insert(cell.linearIndex).second) {
                _beforeCells.push_back(cell);
            }
            CoalesceMapCellEdit(edit, coalesced, _editIndexByCoord);
        }
        _edits = std::move(coalesced);
        _captured = true;
    }
    _state->_applyMapCellEdits(_edits);
}

bool PaintMapCellsCommand::mergeWith(const QUndoCommand* other)
{
    if (other->id() != id()) {
        return false;
    }
    const PaintMapCellsCommand* const other_command = dynamic_cast<const PaintMapCellsCommand*>(other);
    if (other_command == nullptr
        || _state != other_command->_state
        || _mapIndex != other_command->_mapIndex
        || _restoreScreenColors != other_command->_restoreScreenColors
        || text() != other_command->text()
        || !other_command->_mergeable) {
        return false;
    }

    for (const State::SparseMapCell& cell : other_command->_beforeCells) {
        if (_capturedIndices.insert(cell.linearIndex).second) {
            _beforeCells.push_back(cell);
        }
    }
    for (const State::MapCellEdit& edit : other_command->_edits) {
        CoalesceMapCellEdit(edit, _edits, _editIndexByCoord);
    }
    return true;
}

TransformMapRegionCommand::TransformMapRegionCommand(
    State* state,
    const QRect& region,
    State::MapRegionTransform transform,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _region(region)
    , _transform(transform)
{
    switch (_transform) {
    case State::MapRegionTransform::kFlipH:
        setText(QObject::tr("Flip Map Horizontally"));
        break;
    case State::MapRegionTransform::kFlipV:
        setText(QObject::tr("Flip Map Vertically"));
        break;
    case State::MapRegionTransform::kScrollLeft:
        setText(QObject::tr("Scroll Map Left"));
        break;
    case State::MapRegionTransform::kScrollRight:
        setText(QObject::tr("Scroll Map Right"));
        break;
    case State::MapRegionTransform::kScrollUp:
        setText(QObject::tr("Scroll Map Up"));
        break;
    case State::MapRegionTransform::kScrollDown:
        setText(QObject::tr("Scroll Map Down"));
        break;
    }
}

void TransformMapRegionCommand::undo()
{
    if (!_captured || _before.bounds.isEmpty()) {
        return;
    }
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    _state->restoreMapPatch(_before);
    _state->_setMapEntityLayer(_mapIndex, _beforeEntityLayer);
}

void TransformMapRegionCommand::redo()
{
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    if (!_captured) {
        _before = _state->captureMapPatch(_region);
        _beforeEntityLayer = _state->entityLayer(_mapIndex);
        _captured = true;
    }
    _state->_transformMapRegion(_region, _transform);
}

CropMapCommand::CropMapCommand(State* state, const QRect& region, QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(state->getMapIndex())
    , _singleMapOnly(!state->hasUniformMapSizes())
    , _region(region)
{
    setText(QObject::tr("Crop Map to Selection"));
}

void CropMapCommand::undo()
{
    if (!_captured) {
        return;
    }
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    if (_singleMapOnly) {
        _state->_restoreSingleMap(
            _mapIndex,
            _oldMapSizes[0],
            _oldMaps[0],
            _oldColorMaps[0],
            _oldScreenColorMaps.empty() ? nullptr : &_oldScreenColorMaps[0],
            _oldEntityLayers[0],
            &_oldRoomColorOverrides[0],
            &_oldRoomBankOverrides[0]);
        return;
    }
    _state->_restoreMapsVariable(
        _oldMaps,
        _oldColorMaps,
        _oldMapSizes,
        _oldScreenColorMaps.empty() ? nullptr : &_oldScreenColorMaps,
        _oldEntityLayers,
        &_oldRoomColorOverrides,
        &_oldRoomBankOverrides);
}

void CropMapCommand::redo()
{
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    if (!_captured) {
        if (_singleMapOnly) {
            _oldMapSizes = { _state->getMapSize(_mapIndex) };
            _oldMaps = { _state->mapAt(_mapIndex) };
            _oldColorMaps = { _state->colorMapAt(_mapIndex) };
            if (const State::ScreenColorMapBuffer* const screen_color_map = _state->screenColorMapAt(_mapIndex);
                screen_color_map != nullptr) {
                _oldScreenColorMaps = { *screen_color_map };
            }
            _oldEntityLayers = { _state->entityLayer(_mapIndex) };
            _oldRoomColorOverrides = { _state->roomColorOverridesForMap(_mapIndex) };
            _oldRoomBankOverrides = { _state->roomBankOverridesForMap(_mapIndex) };
        } else {
            _oldMapSizes = _state->mapSizes();
            _oldMaps = _state->maps();
            _oldColorMaps = _state->colorMaps();
            _oldScreenColorMaps = _state->screenColorMaps();
            _oldEntityLayers = _state->entityLayers();
            _oldRoomColorOverrides = _state->roomColorOverrides();
            _oldRoomBankOverrides = _state->roomBankOverrides();
        }
        _captured = true;
    }
    _state->_cropMaps(_region, _singleMapOnly);
}

SetMaterialPaletteCommand::SetMaterialPaletteCommand(
    State* state,
    vchar64::MaterialPalette after_palette,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _after(std::move(after_palette))
{
    setText(QObject::tr("Edit Material Definitions"));
}

void SetMaterialPaletteCommand::undo()
{
    if (_captured) {
        _state->_setMaterialPalette(_before);
    }
}

void SetMaterialPaletteCommand::redo()
{
    if (!_captured) {
        _before = _state->materialPalette();
        _captured = true;
    }
    _state->_setMaterialPalette(_after);
}

SetTerrainSetsCommand::SetTerrainSetsCommand(
    State* state,
    std::vector<vchar64::TerrainSet> after_sets,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _after(std::move(after_sets))
{
    setText(QObject::tr("Edit Terrain Sets"));
}

void SetTerrainSetsCommand::undo()
{
    if (_captured) {
        _state->_setTerrainSets(_before);
    }
}

void SetTerrainSetsCommand::redo()
{
    if (!_captured) {
        _before = _state->terrainSets();
        _captured = true;
    }
    _state->_setTerrainSets(_after);
}

SetActiveMapSizeCommand::SetActiveMapSizeCommand(
    State* state,
    int map_index,
    const QSize& new_size,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(map_index)
    , _newSize(new_size)
{
    setText(QObject::tr("Resize Map #%1 (%2x%3)")
            .arg(_mapIndex + 1)
            .arg(_newSize.width())
            .arg(_newSize.height()));
}

void SetActiveMapSizeCommand::undo()
{
    if (!_captured) {
        return;
    }
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    _state->_restoreSingleMap(
        _mapIndex,
        _oldSize,
        _oldMap,
        _oldColorMap,
        _hasOldScreenColorMap ? &_oldScreenColorMap : nullptr,
        _oldEntityLayer,
        &_oldRoomColorOverrides,
        &_oldRoomBankOverrides);
}

void SetActiveMapSizeCommand::redo()
{
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    if (!_captured) {
        _oldSize = _state->getMapSize(_mapIndex);
        _oldMap = _state->mapAt(_mapIndex);
        _oldColorMap = _state->colorMapAt(_mapIndex);
        if (const State::ScreenColorMapBuffer* const screen_color_map = _state->screenColorMapAt(_mapIndex);
            screen_color_map != nullptr) {
            _oldScreenColorMap = *screen_color_map;
            _hasOldScreenColorMap = true;
        }
        _oldEntityLayer = _state->entityLayer(_mapIndex);
        _oldRoomColorOverrides = _state->roomColorOverridesForMap(_mapIndex);
        _oldRoomBankOverrides = _state->roomBankOverridesForMap(_mapIndex);
        _captured = true;
    }
    _state->_setActiveMapSize(_newSize);
}

SetMapColorOverrideCommand::SetMapColorOverrideCommand(
    State* state,
    int map_index,
    State::MapColorOverride after_override,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(map_index)
    , _after(after_override)
{
    setText(QObject::tr("Map #%1 Color Override").arg(_mapIndex + 1));
}

void SetMapColorOverrideCommand::undo()
{
    if (_captured) {
        _state->_setMapColorOverride(_mapIndex, _before);
    }
}

void SetMapColorOverrideCommand::redo()
{
    if (!_captured) {
        _before = _state->mapColorOverride(_mapIndex);
        _captured = true;
    }
    _state->_setMapColorOverride(_mapIndex, _after);
}

SetRoomColorOverrideCommand::SetRoomColorOverrideCommand(
    State* state,
    int map_index,
    int room_index,
    State::RoomColorOverride after_override,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(map_index)
    , _roomIndex(room_index)
    , _after(after_override)
{
    setText(QObject::tr("Map #%1 Room R%2 Color Override").arg(_mapIndex + 1).arg(_roomIndex));
}

void SetRoomColorOverrideCommand::undo()
{
    if (_captured) {
        _state->_setRoomColorOverride(_mapIndex, _roomIndex, _before);
    }
}

void SetRoomColorOverrideCommand::redo()
{
    if (!_captured) {
        if (const State::RoomColorOverride* const existing = _state->roomColorOverride(_mapIndex, _roomIndex);
            existing != nullptr) {
            _before = *existing;
        } else {
            _before = State::RoomColorOverride { };
        }
        _captured = true;
    }
    _state->_setRoomColorOverride(_mapIndex, _roomIndex, _after);
}

SetRoomGridCommand::SetRoomGridCommand(
    State* state,
    State::RoomGridConfig after_config,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _after(after_config)
{
    setText(QObject::tr("Update Room Grid"));
}

void SetRoomGridCommand::undo()
{
    if (_captured) {
        _state->_setRoomGrid(_before);
    }
}

void SetRoomGridCommand::redo()
{
    if (!_captured) {
        _before = _state->roomGrid();
        _captured = true;
    }
    _state->_setRoomGrid(_after);
}

SetEntityTypesCommand::SetEntityTypesCommand(
    State* state,
    std::vector<vchar64::EntityType> after_types,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _after(std::move(after_types))
{
    setText(QObject::tr("Edit Entity Types"));
}

void SetEntityTypesCommand::undo()
{
    if (_captured) {
        _state->_setEntityTypes(_before);
    }
}

void SetEntityTypesCommand::redo()
{
    if (!_captured) {
        _before = _state->entityTypes();
        _captured = true;
    }
    _state->_setEntityTypes(_after);
}

SetMapEntityLayerCommand::SetMapEntityLayerCommand(
    State* state,
    int map_index,
    vchar64::MapEntityLayer after_layer,
    const QString& text,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(map_index)
    , _after(std::move(after_layer))
{
    setText(text.isEmpty() ? QObject::tr("Edit Map Entities") : text);
}

void SetMapEntityLayerCommand::undo()
{
    if (!_captured) {
        return;
    }
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    _state->_setMapEntityLayer(_mapIndex, _before);
}

void SetMapEntityLayerCommand::redo()
{
    if (_state->getMapIndex() != _mapIndex) {
        _state->_setMapIndex(_mapIndex);
    }
    if (!_captured) {
        _before = _state->entityLayer(_mapIndex);
        _captured = true;
    }
    _state->_setMapEntityLayer(_mapIndex, _after);
}

SetAnimationSetCommand::SetAnimationSetCommand(
    State* state,
    vchar64::AnimationSet after_set,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _after(std::move(after_set))
{
    setText(QObject::tr("Edit Animations"));
}

void SetAnimationSetCommand::undo()
{
    if (_captured) {
        _state->_setAnimationSet(_before);
    }
}

void SetAnimationSetCommand::redo()
{
    if (!_captured) {
        _before = _state->animationSet();
        _captured = true;
    }
    _state->_setAnimationSet(_after);
}

SetHardwarePlatformCommand::SetHardwarePlatformCommand(
    State* state,
    vchar64::HardwarePlatform after_platform,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _after(after_platform)
{
    setText(QObject::tr("Change Hardware Profile"));
}

void SetHardwarePlatformCommand::undo()
{
    if (_captured) {
        _state->_setHardwarePlatform(_before, &_beforeKeyboardMapping);
    }
}

void SetHardwarePlatformCommand::redo()
{
    if (!_captured) {
        _before = _state->hardwarePlatform();
        _beforeKeyboardMapping = _state->getKeyboardMapping();
        _captured = true;
    }
    _state->_setHardwarePlatform(_after);
}

SetKeyMapConfigCommand::SetKeyMapConfigCommand(
    State* state,
    vchar64::KeyMapConfig after_config,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _after(std::move(after_config))
{
    setText(QObject::tr("Change Text Key Map"));
}

void SetKeyMapConfigCommand::undo()
{
    if (_captured) {
        _state->_setKeyMapConfig(_before, &_beforeKeyboardMapping);
    }
}

void SetKeyMapConfigCommand::redo()
{
    if (!_captured) {
        _before = _state->keyMapConfig();
        _beforeKeyboardMapping = _state->getKeyboardMapping();
        _captured = true;
    }
    _state->_setKeyMapConfig(_after);
}

ReplaceCharsetCommand::ReplaceCharsetCommand(
    State* state,
    State::CharsetBuffer after_charset,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _after(std::move(after_charset))
{
    setText(QObject::tr("Replace Charset"));
}

void ReplaceCharsetCommand::undo()
{
    if (_captured) {
        EnsureActiveBank(_state, _bankIndex);
        _state->_replaceCharset(_before);
    }
}

void ReplaceCharsetCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        // Lazily capture `_before` once after confirming an exact size match so
        // mismatched buffers never corrupt `_charset`.
        if (_after.size() != _state->charset().size()) {
            return;
        }
        _before = _state->charset();
        _captured = true;
    }
    _state->_replaceCharset(_after);
}

ReplaceTilesetCommand::ReplaceTilesetCommand(
    State* state,
    State::TilesetSnapshot after_snapshot,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _after(std::move(after_snapshot))
{
    setText(QObject::tr("Replace Tileset"));
}

void ReplaceTilesetCommand::undo()
{
    if (_captured) {
        EnsureActiveBank(_state, _bankIndex);
        _state->_restoreTilesetSnapshot(_before);
    }
}

void ReplaceTilesetCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        _before = _state->_captureTilesetSnapshot();
        _captured = true;
    }
    _state->_restoreTilesetSnapshot(_after);
}

ReplaceCharMaterialsCommand::ReplaceCharMaterialsCommand(
    State* state,
    std::vector<uint8_t> after_materials,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(state->activeBankIndex())
    , _after(std::move(after_materials))
{
    setText(QObject::tr("Replace Character Materials"));
}

void ReplaceCharMaterialsCommand::undo()
{
    if (_captured) {
        EnsureActiveBank(_state, _bankIndex);
        _state->_replaceCharMaterials(_before);
    }
}

void ReplaceCharMaterialsCommand::redo()
{
    EnsureActiveBank(_state, _bankIndex);
    if (!_captured) {
        _before = _state->charMaterials();
        _captured = true;
    }
    _state->_replaceCharMaterials(_after);
}

AddCharsetBankCommand::AddCharsetBankCommand(
    State* state,
    State::CharsetBank bank,
    int assign_to_map,
    int assign_to_room,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bank(std::move(bank))
    , _assignToMap(assign_to_map)
    , _assignToRoom(assign_to_room)
{
    const QString label = _bank.name.isEmpty()
        ? QObject::tr("Add Charset Bank")
        : QObject::tr("Add Charset Bank '%1'").arg(_bank.name);
    setText(label);
}

void AddCharsetBankCommand::undo()
{
    if (!_captured) {
        return;
    }
    // Restore the assigned map/room BEFORE removing the inserted bank so
    // `_removeCharsetBank` never remaps `_assignToMap` to Bank 0.
    if (_assignToMap >= 0 && _assignToMap < _state->getMapCount()) {
        if (_assignToRoom >= 0) {
            _state->_restoreRoomBankOverride(
                _assignToMap,
                _assignToRoom,
                _previousRoomBank,
                &_previousMapBuffer);
        } else {
            _state->_restoreMapBankState(
                _assignToMap,
                _previousMapBank,
                &_previousMapBuffer,
                &_previousScreenColorMap,
                &_previousRoomBankOverrides);
        }
    }
    _state->_removeCharsetBank(_insertIndex, _previousActiveBank);
}

void AddCharsetBankCommand::redo()
{
    if (!_captured) {
        _insertIndex = _state->bankCount();
        _previousActiveBank = _state->activeBankIndex();
        if (_assignToMap >= 0 && _assignToMap < _state->getMapCount()) {
            _previousMapBank = _state->mapBankIndex(_assignToMap);
            _previousMapBuffer = _state->mapAt(_assignToMap);
            if (const State::ScreenColorMapBuffer* const screen_map = _state->screenColorMapAt(_assignToMap);
                screen_map != nullptr) {
                _previousScreenColorMap = *screen_map;
            } else {
                _previousScreenColorMap.clear();
            }
            _previousRoomBankOverrides = _state->roomBankOverridesForMap(_assignToMap);
            if (_assignToRoom >= 0) {
                _previousRoomBank = _state->roomBankOverride(_assignToRoom, _assignToMap);
            }
        }
        _captured = true;
    }
    _state->_insertCharsetBank(_insertIndex, _bank, _insertIndex);
    if (_assignToMap >= 0 && _assignToMap < _state->getMapCount()) {
        if (_assignToRoom >= 0) {
            _state->_setRoomBankOverride(_assignToMap, _assignToRoom, _insertIndex);
        } else {
            _state->_setMapBankIndex(_assignToMap, _insertIndex);
        }
    }
}

DeleteCharsetBankCommand::DeleteCharsetBankCommand(
    State* state,
    int bank_index,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(bank_index)
{
    setText(QObject::tr("Delete Charset Bank #%1").arg(_bankIndex));
}

void DeleteCharsetBankCommand::undo()
{
    if (!_captured) {
        return;
    }
    _state->_restoreAllBanksState(
        _beforeBanks,
        _beforeActiveBank,
        _beforeMapBanks,
        _beforeRoomBanks,
        &_beforeTerrainSets,
        &_beforeAnimationSet,
        &_beforeFontKerning,
        &_beforeMaps,
        &_beforeScreenColorMaps);
}

void DeleteCharsetBankCommand::redo()
{
    if (!_captured) {
        _beforeBanks = _state->captureAllCharsetBanks();
        _beforeActiveBank = _state->activeBankIndex();
        _beforeMapBanks = _state->mapBankIndices();
        _beforeRoomBanks = _state->roomBankOverrides();
        _beforeMaps = _state->maps();
        _beforeScreenColorMaps = _state->screenColorMaps();
        _beforeFontKerning = _state->fontKerning();
        _beforeTerrainSets = _state->terrainSets();
        _beforeAnimationSet = _state->animationSet();
        _captured = true;
    }
    _state->_removeCharsetBank(_bankIndex);
}

RenameCharsetBankCommand::RenameCharsetBankCommand(
    State* state,
    int bank_index,
    QString after_name,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _bankIndex(bank_index)
    , _after(std::move(after_name))
{
    setText(QObject::tr("Rename Charset Bank #%1").arg(_bankIndex));
}

void RenameCharsetBankCommand::undo()
{
    if (_captured) {
        _state->_renameCharsetBank(_bankIndex, _before);
    }
}

void RenameCharsetBankCommand::redo()
{
    if (!_captured) {
        _before = _state->rawBankName(_bankIndex);
        _captured = true;
    }
    _state->_renameCharsetBank(_bankIndex, _after);
}

MoveCharsetBankCommand::MoveCharsetBankCommand(
    State* state,
    int from_index,
    int to_index,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _fromIndex(from_index)
    , _toIndex(to_index)
{
    setText(QObject::tr("Move Charset Bank #%1 -> #%2").arg(_fromIndex).arg(_toIndex));
}

void MoveCharsetBankCommand::undo()
{
    _state->_moveCharsetBank(_toIndex, _fromIndex);
}

void MoveCharsetBankCommand::redo()
{
    _state->_moveCharsetBank(_fromIndex, _toIndex);
}

SetMapBankCommand::SetMapBankCommand(
    State* state,
    int map_index,
    int after_bank_index,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(map_index)
    , _after(after_bank_index)
{
    setText(QObject::tr("Set Map #%1 Charset Bank").arg(_mapIndex + 1));
}

void SetMapBankCommand::undo()
{
    if (_captured) {
        _state->_restoreMapBankState(
            _mapIndex,
            _before,
            &_oldMapBuffer,
            &_oldScreenColorMap,
            &_oldRoomBankOverrides);
    }
}

void SetMapBankCommand::redo()
{
    if (!_captured) {
        _before = _state->mapBankIndex(_mapIndex);
        _oldMapBuffer = _state->mapAt(_mapIndex);
        if (const State::ScreenColorMapBuffer* const screen_map = _state->screenColorMapAt(_mapIndex);
            screen_map != nullptr) {
            _oldScreenColorMap = *screen_map;
        } else {
            _oldScreenColorMap.clear();
        }
        _oldRoomBankOverrides = _state->roomBankOverridesForMap(_mapIndex);
        _captured = true;
    }
    _state->_setMapBankIndex(_mapIndex, _after);
}

SetRoomBankOverrideCommand::SetRoomBankOverrideCommand(
    State* state,
    int map_index,
    int room_index,
    int after_bank_index,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(map_index)
    , _roomIndex(room_index)
    , _after(after_bank_index)
{
    setText((_after < 0)
            ? QObject::tr("Reset Room R%1 Charset Bank").arg(_roomIndex)
            : QObject::tr("Set Room R%1 Charset Bank").arg(_roomIndex));
}

void SetRoomBankOverrideCommand::undo()
{
    if (_captured) {
        _state->_restoreRoomBankOverride(_mapIndex, _roomIndex, _before, &_oldMapBuffer);
    }
}

void SetRoomBankOverrideCommand::redo()
{
    if (!_captured) {
        _before = _state->roomBankOverride(_roomIndex, _mapIndex);
        _oldMapBuffer = _state->mapAt(_mapIndex);
        _captured = true;
    }
    _state->_setRoomBankOverride(_mapIndex, _roomIndex, _after);
}

ClearRoomBankOverridesCommand::ClearRoomBankOverridesCommand(
    State* state,
    int map_index,
    QUndoCommand* parent)
    : QUndoCommand(parent)
    , _state(state)
    , _mapIndex(map_index)
{
    setText(QObject::tr("Clear Map #%1 Room Bank Overrides").arg(_mapIndex + 1));
}

void ClearRoomBankOverridesCommand::undo()
{
    if (_captured) {
        _state->_restoreRoomBankOverridesForMap(
            _mapIndex,
            _oldRoomBankOverrides,
            &_oldMapBuffer);
    }
}

void ClearRoomBankOverridesCommand::redo()
{
    if (!_captured) {
        _oldRoomBankOverrides = _state->roomBankOverridesForMap(_mapIndex);
        _oldMapBuffer = _state->mapAt(_mapIndex);
        _captured = true;
    }
    _state->_clearRoomBankOverridesForMap(_mapIndex);
}
