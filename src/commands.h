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

// Reversible QUndoCommand implementations for State (vchar64_core).
//
// Every interactive mutation in VChar64 pushes one of these command objects
// onto State::_undoStack. Commands capture minimal, bounded pre-mutation
// snapshots (CharsetColorSnapshot, MapRegionPatch, or lazily sized W * H * 8
// byte tile buffers) lazily during their initial redo() execution and invoke
// State's protected direct-mutation helpers so undo/redo transitions never
// re-enter _undoStack.

#ifndef VCHAR64_COMMANDS_H_
#define VCHAR64_COMMANDS_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <QList>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QUndoCommand>

#include "core/animation.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/terrainset.h"
#include "state.h"

struct ClipboardPayload;

using CharsetColorSnapshot = State::CharsetColorSnapshot;
using MapRegionPatch = State::MapRegionPatch;

// Command IDs returned by QUndoCommand::id() for continuous drag-stroke
// merging.
enum UndoCommands {
    Cmd_PaintTile = 1,
    Cmd_PaintMap = 2,
    Cmd_SetTileChar = 3,
    Cmd_PaintMapCells = 4,
};

// Paints one or more pixels on a single tile with drag-stroke coalescing.
//
// Captures the tile's original W * H * 8 byte glyph data once (_captured) and
// accumulates subsequent drag strokes via mergeWith() when _mergeable is true
// and both commands target the same _bankIndex, _tileIndex, and _pen mode
// (uniform pen >= 0 or per-point pen sentinel -1).
class PaintTileCommand : public QUndoCommand {
public:
    PaintTileCommand(
        State* state,
        int tileIndex,
        const QPoint& position,
        int pen,
        bool mergeable,
        QUndoCommand* parent = nullptr);
    PaintTileCommand(
        State* state,
        int tileIndex,
        const QList<QPoint>& positions,
        int pen,
        bool mergeable,
        QUndoCommand* parent = nullptr);
    PaintTileCommand(
        State* state,
        int tileIndex,
        std::vector<State::TilePixelPenEdit> edits,
        bool mergeable,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;
    [[nodiscard]] int id() const override { return Cmd_PaintTile; }
    bool mergeWith(const QUndoCommand* other) override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex = 0;
    int _pen = -1;
    std::vector<uint8_t> _buffer;
    std::vector<uint8_t> _afterBuffer;
    QList<QPoint> _points;
    std::vector<State::TilePixelPenEdit> _edits;
    bool _mergeable = false;
    bool _captured = false;
};

// Pastes a CHARS, TILES, or MAP selection at `offset`.
//
// For CHARS and TILES, captures a CharsetColorSnapshot (_charset, _tileColors,
// _tileScreenColors, _charColors, _charScreenColors, _charMaterials, and
// _tileTable) before pasting so undo() restores glyphs, colors, character
// materials, and arbitrary tile composition atomically. Treats `offset` as an
// explicit destination tileIndex for CopyRange::TILES in both layout modes.
// For MAP, captures a tight MapRegionPatch covering only the destination
// sub-grid intersected with _mapSize, slices optional colorBuffer per-cell
// $D800 colors, and records _mapIndex so undo() and redo() switch back to the
// edited map.
class PasteCommand : public QUndoCommand {
public:
    PasteCommand(
        State* state,
        int offset,
        const ClipboardPayload& payload,
        bool tileRefsOnly = false,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _offset;
    int _mapIndex = 0;
    int _bankIndex = 0;
    State::CopyRange _copyRange;
    std::vector<uint8_t> _copyBuffer;
    State::MapBuffer _copyMapBuffer;
    State::ColorMapBuffer _copyColorBuffer;
    State::ScreenColorMapBuffer _copyScreenColorBuffer;
    State::TileColorsBuffer _copyTileColors;
    State::TileScreenColorsBuffer _copyTileScreenColors;
    State::CharColorsBuffer _copyCharColors;
    State::CharScreenColorsBuffer _copyCharScreenColors;
    std::vector<uint8_t> _copyCharMaterials;
    std::vector<uint16_t> _copyTileTable;
    State::TileProperties _copyTileProperties { };
    bool _tileRefsOnly = false;
    CharsetColorSnapshot _beforeChars { };
    MapRegionPatch _beforeMap { };
    bool _captured = false;
};

// Zero-fills a CHARS, TILES, or MAP selection while preserving undo state.
//
// Uses CharsetColorSnapshot (instead of a zero-filled PasteCommand buffer) for
// CHARS and TILES so cutting preserves _tileColors (TILE_COLORS_DEFAULT vs
// 0x00) without std::back_inserter memory growth across repeated redo cycles.
// For TILES in TILE_LAYOUT_ARBITRARY, resets the selected tiles' _tileTable
// rows to 0 without zeroing shared _charset glyphs. For MAP, targets the
// _mapIndex active at construction on both undo() and redo(), and in
// FOREGROUND_COLOR_PER_CHAR mode also resets cut cells' colors to
// TILE_COLORS_DEFAULT and restores pre-cut colors via MapRegionPatch.
class CutCommand : public QUndoCommand {
public:
    CutCommand(
        State* state,
        const State::CopyRange& copyRange,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _offset = 0;
    int _mapIndex = 0;
    int _bankIndex = 0;
    State::CopyRange _copyRange;
    CharsetColorSnapshot _beforeChars { };
    MapRegionPatch _beforeMap { };
    bool _applyColor = false;
    bool _applyScreenColor = false;
    bool _captured = false;
};

// Horizontally mirrors a tile (reverses bits or 2-bit Multicolor pairs).
//
// Snapshots the pre-flip tile buffer (W * H * 8 bytes) on initial redo() so
// undo() restores the exact original bytes even on mixed Hi-Res/Multicolor
// multi-char tiles in FOREGROUND_COLOR_PER_CHAR_DEF mode.
class FlipTileHCommand : public QUndoCommand {
public:
    FlipTileHCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
    std::vector<uint8_t> _buffer;
    std::vector<uint8_t> _afterBuffer;
    bool _captured = false;
};

// Self-inverse vertical mirror command for a tile.
class FlipTileVCommand : public QUndoCommand {
public:
    FlipTileVCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
};

// Circularly shifts a tile left by 1 pixel (1 bit in Hi-Res, 2 bits in
// Multicolor).
//
// Snapshots the pre-shift tile buffer (W * H * 8 bytes) on initial redo() so
// undo() restores the exact original bytes even if sub-char focus changes
// between Hi-Res and Multicolor sub-chars in FOREGROUND_COLOR_PER_CHAR_DEF
// mode.
class ShiftLeftTileCommand : public QUndoCommand {
public:
    ShiftLeftTileCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
    std::vector<uint8_t> _buffer;
    std::vector<uint8_t> _afterBuffer;
    bool _captured = false;
};

// Circularly shifts a tile right by 1 pixel (1 bit in Hi-Res, 2 bits in
// Multicolor).
//
// Snapshots the pre-shift tile buffer (W * H * 8 bytes) on initial redo() so
// undo() restores the exact original bytes even if sub-char focus changes
// between Hi-Res and Multicolor sub-chars in FOREGROUND_COLOR_PER_CHAR_DEF
// mode.
class ShiftRightTileCommand : public QUndoCommand {
public:
    ShiftRightTileCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
    std::vector<uint8_t> _buffer;
    std::vector<uint8_t> _afterBuffer;
    bool _captured = false;
};

// Circularly shifts a tile up by 1 pixel row; undo() shifts down.
class ShiftUpTileCommand : public QUndoCommand {
public:
    ShiftUpTileCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
};

// Circularly shifts a tile down by 1 pixel row; undo() shifts up.
class ShiftDownTileCommand : public QUndoCommand {
public:
    ShiftDownTileCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
};

// Rotates a square Hi-Res tile 90 degrees clockwise.
//
// Snapshots the pre-rotation tile buffer (W * H * 8 bytes) on initial redo() so
// undo() restores the original glyph bytes in O(1) rather than running three
// sequential 90-degree rotations.
class RotateTileCommand : public QUndoCommand {
public:
    RotateTileCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
    std::vector<uint8_t> _buffer;
    std::vector<uint8_t> _afterBuffer;
    bool _captured = false;
};

// Self-inverse bitwise NOT (~byte) command for all character rows in a tile.
class InvertTileCommand : public QUndoCommand {
public:
    InvertTileCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
};

// Clears a tile's character bytes (Formulaic) or _tileTable row (Arbitrary)
// with lossless undo().
class ClearTileCommand : public QUndoCommand {
public:
    ClearTileCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
    std::vector<uint8_t> _buffer;
    std::vector<uint16_t> _oldTileRow;
    bool _wasArbitrary = false;
    bool _captured = false;
};

// Assigns character indices to (subX, subY) cells in Arbitrary mode with
// drag-stroke coalescing and reverse undo().
class SetTileCharCommand : public QUndoCommand {
public:
    struct CellPatch {
        int subX = 0;
        int subY = 0;
        uint16_t oldChar = 0U;
        uint16_t newChar = 0U;
    };

    SetTileCharCommand(
        State* state,
        int tileIndex,
        int subX,
        int subY,
        uint16_t newChar,
        bool mergeable,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;
    [[nodiscard]] int id() const override { return Cmd_SetTileChar; }
    bool mergeWith(const QUndoCommand* other) override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
    bool _mergeable;
    std::vector<CellPatch> _patches;
    bool _captured = false;
};

// Appends a blank tile or inserts a duplicated tile at sourceTile + 1, shifting
// maps and _tileColors cleanly.
class AddTileCommand : public QUndoCommand {
public:
    explicit AddTileCommand(State* state, QUndoCommand* parent = nullptr);
    AddTileCommand(State* state, int sourceTileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _sourceTileIndex = -1;
    int _insertIndex = -1;
    int _previousTileIndex = 0;
    std::vector<uint16_t> _tileChars;
    uint8_t _tileColor = State::TILE_COLORS_DEFAULT;
    uint8_t _tileScreenColor = State::kDefaultScreenColor;
    uint8_t _tileTag = 0U;
    QString _tileName;
    std::vector<State::MapBuffer> _oldMaps;
    vchar64::FontKerningTable _beforeKerning;
    vchar64::GlyphSpacingMetric _insertedMetric;
    std::vector<vchar64::TerrainSet> _beforeTerrainSets;
    vchar64::AnimationSet _beforeAnimationSet;
    bool _isDuplicate = false;
    bool _captured = false;
};

// Deletes an Arbitrary tile, remaps map cells (cell == deleted -> 0,
// > deleted -> cell - 1), and restores all on undo().
class DeleteTileCommand : public QUndoCommand {
public:
    DeleteTileCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
    int _previousTileIndex = 0;
    std::vector<uint16_t> _deletedChars;
    uint8_t _deletedColor = State::TILE_COLORS_DEFAULT;
    uint8_t _deletedScreenColor = State::kDefaultScreenColor;
    uint8_t _deletedTag = 0U;
    QString _deletedName;
    std::vector<State::MapBuffer> _oldMaps;
    vchar64::FontKerningTable _beforeKerning;
    std::vector<vchar64::TerrainSet> _beforeTerrainSets;
    vchar64::AnimationSet _beforeAnimationSet;
    bool _captured = false;
};

// Clones shared or self-aliased glyphs (along with per-char colors and
// materials) in a tile into unused charset slots and restores them on undo().
class DetachSharedTileCharsCommand : public QUndoCommand {
public:
    struct SlotPatch {
        uint16_t physicalChar = 0U;
        uint16_t logicalChar = 0U;
        State::CharGlyph before { };
        State::CharGlyph after { };
        uint8_t beforeColor = State::TILE_COLORS_DEFAULT;
        uint8_t afterColor = State::TILE_COLORS_DEFAULT;
        uint8_t beforeScreenColor = State::kDefaultScreenColor;
        uint8_t afterScreenColor = State::kDefaultScreenColor;
        uint8_t beforeMaterial = 0U;
        uint8_t afterMaterial = 0U;
    };

    DetachSharedTileCharsCommand(
        State* state,
        int tileIndex,
        std::vector<uint16_t> newRow,
        std::vector<SlotPatch> slotPatches,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex;
    std::vector<uint16_t> _oldRow;
    std::vector<uint16_t> _newRow;
    std::vector<SlotPatch> _slots;
    bool _captured = false;
};

// Updates tile dimensions (1..32 x 1..32), interleave factor, layout mode, and
// arbitrary tile count.
class SetTilePropertiesCommand : public QUndoCommand {
public:
    SetTilePropertiesCommand(
        State* state,
        const State::TileProperties& properties,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    State::TileProperties _new;
    State::TileProperties _old { };
    std::vector<uint16_t> _oldTileTable;
    std::vector<State::MapBuffer> _oldMaps;
    vchar64::FontKerningTable _oldFontKerning;
    std::vector<uint8_t> _oldTileTags;
    std::vector<QString> _oldTileNames;
    std::vector<vchar64::TerrainSet> _oldTerrainSets;
    vchar64::AnimationSet _oldAnimationSet;
    std::vector<State::RoomBankMap> _oldRoomBankOverrides;
    int _bankIndex = 0;
    bool _captured = false;
};

// Updates persisted export addresses, format, and section bitmask.
class SetExportPropertiesCommand : public QUndoCommand {
public:
    SetExportPropertiesCommand(
        State* state,
        const State::ExportProperties& properties,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    State::ExportProperties _new;
    State::ExportProperties _old { };
    bool _captured = false;
};

// Switches VIC-II display mode (Hi-Res, Multicolor, Extended Color, Bitmap
// Hi-Res, or Bitmap Multicolor), snapshotting full buffers and metadata on
// Bitmap/Text transitions.
class SetCharacterModeCommand : public QUndoCommand {
public:
    SetCharacterModeCommand(
        State* state,
        State::CharacterMode mode,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    State::CharacterMode _old = State::CHARACTER_MODE_HIRES;
    State::CharacterMode _new;
    bool _hasBitmapSnapshot = false;
    State::CharsetBuffer _oldCharset;
    State::TileColorsBuffer _oldTileColors;
    State::TileScreenColorsBuffer _oldTileScreenColors;
    State::CharColorsBuffer _oldCharColors;
    State::CharScreenColorsBuffer _oldCharScreenColors;
    std::vector<uint8_t> _oldCharMaterials;
    std::vector<uint8_t> _oldTileTags;
    std::vector<QString> _oldTileNames;
    std::vector<State::ScreenColorMapBuffer> _oldScreenColorMaps;
    std::vector<uint16_t> _oldTileTable;
    State::TileProperties _oldTileProperties { };
    std::vector<State::MapBuffer> _oldMaps;
    vchar64::FontKerningTable _oldFontKerning;
    std::vector<vchar64::TerrainSet> _oldTerrainSets;
    vchar64::AnimationSet _oldAnimationSet;
    int _oldCharIndex = 0;
    int _oldTileIndex = 0;
    int _bankIndex = 0;
    std::vector<State::RoomBankMap> _oldRoomBankOverrides;
    bool _captured = false;
};

// Sets the 4-bit C64 color (0..15) for a global pen, a specific tile, or a
// specific character.
class SetColorCommand : public QUndoCommand {
public:
    SetColorCommand(
        State* state,
        int color,
        int pen,
        int tileIdx,
        QUndoCommand* parent = nullptr,
        bool isCharTarget = false);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    int _bankIndex = 0;
    int _pen;
    int _old = 0;
    int _new;
    int _tileIdx;
    bool _isCharTarget = false;
    bool _targetsGlobalPen = false;
    bool _captured = false;
};

// Switches PEN_FOREGROUND between global, per-tile, per-map-cell, and
// per-character Color RAM modes.
class SetForegroundColorMode : public QUndoCommand {
public:
    SetForegroundColorMode(
        State* state,
        State::ForegroundColorMode mode,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    State::ForegroundColorMode _mode;
    State::ForegroundColorMode _oldMode = State::FOREGROUND_COLOR_GLOBAL;
    std::vector<State::RoomBankMap> _oldRoomBankOverrides;
    std::vector<State::MapBuffer> _oldMaps;
    bool _captured = false;
};

// Resizes all project maps to a uniform size while lazily snapshotting per-map
// sizes, map/color/screen-color planes, entity layers, and room overrides so
// undo() restores everything losslessly.
class SetMapSizeCommand : public QUndoCommand {
public:
    SetMapSizeCommand(State* state, const QSize& mapSize, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    QSize _new;
    std::vector<QSize> _oldMapSizes;
    std::vector<State::MapBuffer> _oldMaps;
    std::vector<State::ColorMapBuffer> _oldColorMaps;
    std::vector<State::ScreenColorMapBuffer> _oldScreenColorMaps;
    std::vector<vchar64::MapEntityLayer> _oldEntityLayers;
    std::vector<State::RoomColorMap> _oldRoomColorOverrides;
    std::vector<State::RoomBankMap> _oldRoomBankOverrides;
    bool _captured = false;
};

// Flood-fills a 4-connected map region while preserving non-filled interior
// obstacles on undo().
//
// Captures MapRegionPatch over _plan.bounds on _mapIndex (plus the active
// PEN_FOREGROUND color in FOREGROUND_COLOR_PER_CHAR mode) before writing
// _tileIdx into _plan.coords. Restoring _before on undo() switches back to
// _mapIndex and preserves any interior wall tiles, enclosed pockets, and cell
// colors inside the bounding box.
class FillMapCommand : public QUndoCommand {
public:
    FillMapCommand(
        State* state,
        State::FloodFillPlan plan,
        uint16_t replacementTile,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

    // Exposes retained plan coordinate count/capacity (0 after first redo()) for tests.
    [[nodiscard]] size_t retainedPlanCoordCount() const noexcept { return _plan.coords.size(); }
    [[nodiscard]] size_t retainedPlanCoordCapacity() const noexcept { return _plan.coords.capacity(); }

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    uint16_t _tileIdx = 0U;
    QPoint _startCoord { -1, -1 };
    uint16_t _targetTile = 0U;
    State::FloodFillPlan _plan { };
    MapRegionPatch _before { };
    bool _applyColor = false;
    uint8_t _fgColor = State::TILE_COLORS_DEFAULT;
    bool _applyScreenColor = false;
    uint8_t _screenColor = State::kDefaultScreenColor;
    bool _captured = false;
};

// Paints one or more map cells during click or continuous brush-drag strokes.
//
// In FOREGROUND_COLOR_PER_CHAR mode, captures the active PEN_FOREGROUND color
// on initial redo() and refuses to coalesce strokes across mode or color
// changes. Pre-stroke cells are stored sparsely (_beforeCells, deduplicated by
// linearIndex) so consecutive drag steps coalesce in O(1) amortized time and
// O(N) memory while preserving true pre-stroke values across self-overlapping
// strokes.
class PaintMapCommand : public QUndoCommand {
public:
    PaintMapCommand(
        State* state,
        const QPoint& position,
        int tileIdx,
        bool mergeable,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;
    [[nodiscard]] int id() const override { return Cmd_PaintMap; }
    bool mergeWith(const QUndoCommand* other) override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    uint16_t _tileIdx;
    bool _mergeable;
    QList<QPoint> _points;
    std::vector<State::SparseMapCell> _beforeCells;
    std::unordered_set<uint32_t> _seenBeforeIndices;
    QSize _mapSize { };
    bool _applyColor = false;
    uint8_t _fgColor = State::TILE_COLORS_DEFAULT;
    bool _applyScreenColor = false;
    uint8_t _screenColor = State::kDefaultScreenColor;
    bool _hasScreenColors = false;
    bool _captured = false;
};

// Paints a normalized rectangular region of per-cell $D800 colors on _mapIndex.
//
// Does not merge consecutive commands so discrete swatch clicks and cell-color
// strokes remain individually undoable.
class PaintColorMapCommand : public QUndoCommand {
public:
    PaintColorMapCommand(
        State* state,
        const QRect& region,
        int color,
        QUndoCommand* parent = nullptr);
    PaintColorMapCommand(
        State* state,
        const QRect& region,
        uint8_t screenColor,
        bool isScreenColor,
        uint8_t nibbleMask = 0xFFU,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    QRect _region { };
    uint8_t _newColor = State::TILE_COLORS_DEFAULT;
    uint8_t _nibbleMask = 0xFFU;
    bool _isScreenColor = false;
    MapRegionPatch _before { };
    bool _captured = false;
};

// Fills a normalized rectangular map region with `tileIdx` (and captured pen
// color in PER_CHAR mode) after snapshotting for undo().
class FillMapRectCommand : public QUndoCommand {
public:
    FillMapRectCommand(
        State* state,
        const QRect& region,
        int tileIdx,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    QRect _region { };
    uint16_t _tileIdx = 0U;
    MapRegionPatch _before { };
    bool _applyColor = false;
    uint8_t _fgColor = State::TILE_COLORS_DEFAULT;
    bool _applyScreenColor = false;
    uint8_t _screenColor = State::kDefaultScreenColor;
    bool _captured = false;
};

// Fills a normalized rectangular map region row-major with startTileIdx,
// startTileIdx + 1, ... (wrapping at maxTiles()).
class FillMapRectIncrementalCommand : public QUndoCommand {
public:
    FillMapRectIncrementalCommand(
        State* state,
        const QRect& region,
        int startTileIdx,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    QRect _region { };
    uint16_t _startTileIdx = 0U;
    MapRegionPatch _before { };
    bool _applyColor = false;
    uint8_t _fgColor = State::TILE_COLORS_DEFAULT;
    bool _applyScreenColor = false;
    uint8_t _screenColor = State::kDefaultScreenColor;
    bool _captured = false;
};

// Inserts or deletes a single row or column across all project maps (when
// dimensions are uniform) or only the active map (when maps are heterogeneous),
// preserving color planes and entity layers losslessly on undo().
class ModifyMapRowColCommand : public QUndoCommand {
public:
    enum class Operation {
        InsertRow,
        DeleteRow,
        InsertColumn,
        DeleteColumn,
    };

    ModifyMapRowColCommand(
        State* state,
        Operation operation,
        int index,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    Operation _operation;
    int _index = 0;
    int _resolvedIndex = 0;
    int _mapIndex = 0;
    bool _singleMapOnly = false;
    // Stores only the single deleted row/column slice per affected map on Delete operations
    // (0 bytes stored for Insert operations, which undo by deleting the inserted slice).
    std::vector<State::MapBuffer> _deletedMaps;
    std::vector<State::ColorMapBuffer> _deletedColorMaps;
    std::vector<State::ScreenColorMapBuffer> _deletedScreenColorMaps;
    std::vector<vchar64::MapEntityLayer> _oldEntityLayers;
    std::vector<State::RoomColorMap> _oldRoomColorOverrides;
    std::vector<State::RoomBankMap> _oldRoomBankOverrides;
    bool _captured = false;
    bool _applied = false;
};

// Fills the entire active map with `tileIdx` (and captured pen color in
// PER_CHAR mode) after snapshotting for undo().
class ClearMapCommand : public QUndoCommand {
public:
    ClearMapCommand(State* state, int tileIdx, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    int _tileIdx;
    State::MapBuffer _oldMap;
    State::ColorMapBuffer _oldColorMap;
    State::ScreenColorMapBuffer _oldScreenColorMap;
    QSize _mapSize { };
    bool _applyColor = false;
    uint8_t _fgColor = State::TILE_COLORS_DEFAULT;
    bool _applyScreenColor = false;
    uint8_t _screenColor = State::kDefaultScreenColor;
    bool _captured = false;
};

// Appends a blank map or inserts a duplicated or imported map at _insertIndex,
// restoring _previousMapIndex on undo().
class AddMapCommand : public QUndoCommand {
public:
    // Creates a command that appends a blank zero-filled map with
    // TILE_COLORS_DEFAULT colors at the end of _maps.
    explicit AddMapCommand(State* state, QUndoCommand* parent = nullptr);
    // Creates a command that inserts `initialMap` and `initialColorMap` (with
    // optional size and name) at `insertIndex`.
    AddMapCommand(
        State* state,
        int insertIndex,
        State::MapBuffer initialMap,
        State::ColorMapBuffer initialColorMap,
        const QString& text,
        QUndoCommand* parent = nullptr,
        State::ScreenColorMapBuffer initialScreenColorMap = { },
        const QSize& initialMapSize = QSize(),
        const QString& initialMapName = QString(),
        std::optional<State::MapColorOverride> initialColorOverride = std::nullopt,
        std::optional<vchar64::MapEntityLayer> initialEntityLayer = std::nullopt,
        std::optional<State::RoomColorMap> initialRoomColorOverrides = std::nullopt,
        int initialMapBankIndex = 0,
        std::optional<State::RoomBankMap> initialRoomBankOverrides = std::nullopt);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _insertIndex = -1;
    int _previousMapIndex = 0;
    State::MapBuffer _initialMap;
    State::ColorMapBuffer _initialColorMap;
    State::ScreenColorMapBuffer _initialScreenColorMap;
    QSize _initialMapSize;
    QString _initialMapName;
    std::optional<State::MapColorOverride> _initialColorOverride;
    std::optional<vchar64::MapEntityLayer> _initialEntityLayer;
    std::optional<State::RoomColorMap> _initialRoomColorOverrides;
    int _initialMapBankIndex = 0;
    std::optional<State::RoomBankMap> _initialRoomBankOverrides;
    bool _isDuplicate = false;
    bool _captured = false;
};

// Deletes the active map after lazily snapshotting buffers, dimensions, color
// override, and entity layer for lossless undo().
class DeleteMapCommand : public QUndoCommand {
public:
    explicit DeleteMapCommand(State* state, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    State::MapBuffer _oldMap;
    State::ColorMapBuffer _oldColorMap;
    State::ScreenColorMapBuffer _oldScreenColorMap;
    QString _oldMapName;
    QSize _oldMapSize;
    State::MapColorOverride _oldMapColorOverride;
    State::RoomColorMap _oldRoomColorOverrides;
    int _oldMapBankIndex = 0;
    State::RoomBankMap _oldRoomBankOverrides;
    vchar64::MapEntityLayer _oldMapEntityLayer;
    bool _captured = false;
};

// Reorders a project map (and its $D800 and Screen RAM color planes) from
// `fromIndex` to `toIndex`.
class MoveMapCommand : public QUndoCommand {
public:
    MoveMapCommand(State* state, int fromIndex, int toIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _fromIndex = 0;
    int _toIndex = 0;
};

// Renames map _mapIndex to _newName (empty string resets to default "Map N"),
// restoring _oldName on undo().
class RenameMapCommand : public QUndoCommand {
public:
    RenameMapCommand(State* state, int mapIndex, QString newName, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    QString _oldName;
    QString _newName;
    bool _captured = false;
};

// Atomically applies a pre-computed AssetOptimizationSnapshot and restores
// _before on undo().
//
// Storing the pre-computed _after snapshot rather than re-planning on redo()
// keeps undo() and redo() deterministic even if global state (such as active
// Palette) changes.
class OptimizeAssetsCommand : public QUndoCommand {
public:
    // Creates a command applying `afterSnapshot` with undo label `text` (or
    // "Optimize Assets").
    OptimizeAssetsCommand(
        State* state,
        State::AssetOptimizationSnapshot afterSnapshot,
        const QString& text,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    State::AssetOptimizationSnapshot _before { };
    State::AssetOptimizationSnapshot _after;
    bool _captured = false;
};

// Atomically replaces State::_fontKerning with a normalized FontKerningTable
// and restores _before on undo().
class SetFontKerningCommand : public QUndoCommand {
public:
    SetFontKerningCommand(
        State* state,
        vchar64::FontKerningTable afterKerning,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    vchar64::FontKerningTable _before;
    vchar64::FontKerningTable _after;
    bool _captured = false;
};

// Updates a single character's 4-bit material ID (0..15) and restores _old on
// undo().
class SetCharMaterialCommand : public QUndoCommand {
public:
    SetCharMaterialCommand(
        State* state,
        int charIndex,
        uint8_t material,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _charIndex = 0;
    uint8_t _old = 0U;
    uint8_t _new = 0U;
    bool _captured = false;
};

// Updates a single tile's 8-bit tag (0..255) and restores _old on undo().
class SetTileTagCommand : public QUndoCommand {
public:
    SetTileTagCommand(
        State* state,
        int tileIndex,
        uint8_t tag,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex = 0;
    uint8_t _old = 0U;
    uint8_t _new = 0U;
    bool _captured = false;
};

// Updates a single tile's sanitized ASCII name (<= 32 chars) and restores _old
// on undo().
class SetTileNameCommand : public QUndoCommand {
public:
    SetTileNameCommand(
        State* state,
        int tileIndex,
        QString name,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex = 0;
    QString _old;
    QString _new;
    bool _captured = false;
};

// Performs 4-connected pixel flood fill on _tileIndex and restores the tile
// buffer on undo().
class FloodFillTileCommand : public QUndoCommand {
public:
    FloodFillTileCommand(
        State* state,
        int tileIndex,
        const QPoint& pixelPos,
        int pen,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex = 0;
    QPoint _pixelPos;
    int _pen = 0;
    std::vector<uint8_t> _buffer;
    std::vector<uint8_t> _afterBuffer;
    bool _captured = false;
};

// Mirrors the left half of _tileIndex horizontally onto the right half,
// restoring the tile buffer on undo().
class ReflectTileHCommand : public QUndoCommand {
public:
    ReflectTileHCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex = 0;
    std::vector<uint8_t> _buffer;
    std::vector<uint8_t> _afterBuffer;
    bool _captured = false;
};

// Mirrors the top half of _tileIndex vertically onto the bottom half, restoring
// the tile buffer on undo().
class ReflectTileVCommand : public QUndoCommand {
public:
    ReflectTileVCommand(State* state, int tileIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileIndex = 0;
    std::vector<uint8_t> _buffer;
    bool _captured = false;
};

// Swaps pixel values between _penA and _penB across _charIndices, restoring
// _beforeCharset on undo().
class SwapPensCommand : public QUndoCommand {
public:
    SwapPensCommand(
        State* state,
        std::vector<int> charIndices,
        int penA,
        int penB,
        const QString& text = { },
        QUndoCommand* parent = nullptr,
        int sourceTileIndex = -1);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    std::vector<int> _charIndices;
    int _penA = 0;
    int _penB = 0;
    int _sourceTileIndex = -1;
    State::CharsetBuffer _beforeCharset;
    State::CharsetBuffer _afterCharset;
    bool _captured = false;
};

// Reference-auto-corrected swap of two character slots (_charA <-> _charB).
class SwapCharsCommand : public QUndoCommand {
public:
    SwapCharsCommand(State* state, int charA, int charB, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _charA = 0;
    int _charB = 0;
    State::FullAssetSnapshot _before;
    bool _captured = false;
};

// Reference-auto-corrected swap of two tile slots (_tileA <-> _tileB).
class SwapTilesCommand : public QUndoCommand {
public:
    SwapTilesCommand(State* state, int tileA, int tileB, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _tileA = 0;
    int _tileB = 0;
    State::FullAssetSnapshot _before;
    bool _captured = false;
};

// Reference-auto-corrected character slot insertion or deletion at _charIndex.
class ModifyCharSlotCommand : public QUndoCommand {
public:
    ModifyCharSlotCommand(
        State* state,
        int charIndex,
        bool isInsert,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    int _charIndex = 0;
    bool _isInsert = true;
    State::FullAssetSnapshot _before;
    bool _captured = false;
};

// Sparse, drag-coalescing batch map write command used by stamps, shapes, and
// terrains.
class PaintMapCellsCommand : public QUndoCommand {
public:
    PaintMapCellsCommand(
        State* state,
        std::vector<State::MapCellEdit> edits,
        bool mergeable,
        const QString& text = { },
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;
    [[nodiscard]] int id() const override { return Cmd_PaintMapCells; }
    bool mergeWith(const QUndoCommand* other) override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    std::vector<State::MapCellEdit> _edits;
    std::vector<State::SparseMapCell> _beforeCells;
    std::unordered_set<uint32_t> _capturedIndices;
    std::unordered_map<uint64_t, size_t> _editIndexByCoord;
    bool _mergeable = false;
    bool _restoreScreenColors = false;
    bool _captured = false;
};

// Applies Flip H/V or wrapping Scroll to _region on the active map (including
// color planes).
class TransformMapRegionCommand : public QUndoCommand {
public:
    TransformMapRegionCommand(
        State* state,
        const QRect& region,
        State::MapRegionTransform transform,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    QRect _region;
    State::MapRegionTransform _transform = State::MapRegionTransform::kFlipH;
    State::MapRegionPatch _before;
    vchar64::MapEntityLayer _beforeEntityLayer;
    bool _captured = false;
};

// Crops all project maps (when dimensions are uniform) or only the active map
// (when heterogeneous) to _region, restoring affected buffers, entity layers,
// and room overrides on undo().
class CropMapCommand : public QUndoCommand {
public:
    CropMapCommand(State* state, const QRect& region, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    bool _singleMapOnly = false;
    QRect _region;
    std::vector<QSize> _oldMapSizes;
    std::vector<State::MapBuffer> _oldMaps;
    std::vector<State::ColorMapBuffer> _oldColorMaps;
    std::vector<State::ScreenColorMapBuffer> _oldScreenColorMaps;
    std::vector<vchar64::MapEntityLayer> _oldEntityLayers;
    std::vector<State::RoomColorMap> _oldRoomColorOverrides;
    std::vector<State::RoomBankMap> _oldRoomBankOverrides;
    bool _captured = false;
};

// Atomically replaces State::_materialPalette and restores _before on undo().
class SetMaterialPaletteCommand : public QUndoCommand {
public:
    SetMaterialPaletteCommand(
        State* state,
        vchar64::MaterialPalette afterPalette,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    vchar64::MaterialPalette _before;
    vchar64::MaterialPalette _after;
    bool _captured = false;
};

// Atomically replaces State::_terrainSets and restores _before on undo().
class SetTerrainSetsCommand : public QUndoCommand {
public:
    SetTerrainSetsCommand(
        State* state,
        std::vector<vchar64::TerrainSet> afterSets,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    std::vector<vchar64::TerrainSet> _before;
    std::vector<vchar64::TerrainSet> _after;
    bool _captured = false;
};

// Resizes only _mapIndex to _newSize while leaving all other project maps
// untouched.
class SetActiveMapSizeCommand : public QUndoCommand {
public:
    SetActiveMapSizeCommand(State* state, int mapIndex, const QSize& newSize, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    QSize _newSize;
    QSize _oldSize;
    State::MapBuffer _oldMap;
    State::ColorMapBuffer _oldColorMap;
    State::ScreenColorMapBuffer _oldScreenColorMap;
    bool _hasOldScreenColorMap = false;
    vchar64::MapEntityLayer _oldEntityLayer;
    State::RoomColorMap _oldRoomColorOverrides;
    State::RoomBankMap _oldRoomBankOverrides;
    bool _captured = false;
};

// Updates a single map's optional $D021-$D024 color register override.
class SetMapColorOverrideCommand : public QUndoCommand {
public:
    SetMapColorOverrideCommand(
        State* state,
        int mapIndex,
        State::MapColorOverride afterOverride,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    State::MapColorOverride _before;
    State::MapColorOverride _after;
    bool _captured = false;
};

// Updates a single room's optional VIC-II color register override on a map.
class SetRoomColorOverrideCommand : public QUndoCommand {
public:
    SetRoomColorOverrideCommand(
        State* state,
        int mapIndex,
        int roomIndex,
        State::RoomColorOverride afterOverride,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    int _roomIndex = 0;
    State::RoomColorOverride _before;
    State::RoomColorOverride _after;
    bool _captured = false;
};

// Atomically replaces State::_roomGrid and restores _before on undo().
class SetRoomGridCommand : public QUndoCommand {
public:
    SetRoomGridCommand(
        State* state,
        State::RoomGridConfig afterConfig,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    State::RoomGridConfig _before;
    State::RoomGridConfig _after;
    bool _captured = false;
};

// Atomically replaces State::_entityTypes and restores _before on undo().
class SetEntityTypesCommand : public QUndoCommand {
public:
    SetEntityTypesCommand(
        State* state,
        std::vector<vchar64::EntityType> afterTypes,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    std::vector<vchar64::EntityType> _before;
    std::vector<vchar64::EntityType> _after;
    bool _captured = false;
};

// Replaces map _mapIndex's entity and trigger zone layer and restores _before
// on undo().
class SetMapEntityLayerCommand : public QUndoCommand {
public:
    SetMapEntityLayerCommand(
        State* state,
        int mapIndex,
        vchar64::MapEntityLayer afterLayer,
        const QString& text = { },
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    vchar64::MapEntityLayer _before;
    vchar64::MapEntityLayer _after;
    bool _captured = false;
};

// Atomically replaces State::_animationSet and restores _before on undo().
class SetAnimationSetCommand : public QUndoCommand {
public:
    SetAnimationSetCommand(State* state, vchar64::AnimationSet afterSet, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    vchar64::AnimationSet _before;
    vchar64::AnimationSet _after;
    bool _captured = false;
};

// Switches State::_hardwarePlatform and restores _before on undo().
class SetHardwarePlatformCommand : public QUndoCommand {
public:
    SetHardwarePlatformCommand(State* state, vchar64::HardwarePlatform afterPlatform, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    vchar64::HardwarePlatform _before = vchar64::HardwarePlatform::kC64VicII;
    vchar64::HardwarePlatform _after = vchar64::HardwarePlatform::kC64VicII;
    State::KeyboardMapping _beforeKeyboardMapping = State::KEYBOARD_MAPPING_C64;
    bool _captured = false;
};

// Atomically replaces State::_keyMapConfig and restores _before on undo().
class SetKeyMapConfigCommand : public QUndoCommand {
public:
    SetKeyMapConfigCommand(State* state, vchar64::KeyMapConfig afterConfig, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    vchar64::KeyMapConfig _before;
    vchar64::KeyMapConfig _after;
    State::KeyboardMapping _beforeKeyboardMapping = State::KEYBOARD_MAPPING_C64;
    bool _captured = false;
};

// Atomically replaces State::_charset bytes (requiring an exact buffer-size
// match while preserving metadata and maps) and restores _before on undo().
class ReplaceCharsetCommand : public QUndoCommand {
public:
    ReplaceCharsetCommand(State* state, State::CharsetBuffer afterCharset, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    State::CharsetBuffer _before;
    State::CharsetBuffer _after;
    bool _captured = false;
};

// Atomically replaces tile properties, _tileTable, and optional tile/char
// foreground colors with lossless undo().
class ReplaceTilesetCommand : public QUndoCommand {
public:
    ReplaceTilesetCommand(State* state, State::TilesetSnapshot afterSnapshot, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    State::TilesetSnapshot _before;
    State::TilesetSnapshot _after;
    bool _captured = false;
};

// Atomically replaces State::_charMaterials (4-bit masked, lazy-empty when all
// zero) and restores _before on undo().
class ReplaceCharMaterialsCommand : public QUndoCommand {
public:
    ReplaceCharMaterialsCommand(State* state, std::vector<uint8_t> afterMaterials, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    std::vector<uint8_t> _before;
    std::vector<uint8_t> _after;
    bool _captured = false;
};

// Appends a new Charset/Tileset bank and optionally assigns it to a map or room
// atomically, restoring the prior bank list and assignment on undo().
class AddCharsetBankCommand : public QUndoCommand {
public:
    AddCharsetBankCommand(
        State* state,
        State::CharsetBank bank,
        int assignToMap = -1,
        int assignToRoom = -1,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    State::CharsetBank _bank;
    int _insertIndex = -1;
    int _assignToMap = -1;
    int _assignToRoom = -1;
    int _previousActiveBank = 0;
    int _previousMapBank = 0;
    int _previousRoomBank = -1;
    State::MapBuffer _previousMapBuffer;
    State::ScreenColorMapBuffer _previousScreenColorMap;
    State::RoomBankMap _previousRoomBankOverrides;
    bool _captured = false;
};

// Deletes a Charset/Tileset bank, remapping references to Bank 0 and shifting
// higher bank indices, with lossless restoration on undo().
class DeleteCharsetBankCommand : public QUndoCommand {
public:
    DeleteCharsetBankCommand(State* state, int bankIndex, QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    std::vector<State::CharsetBank> _beforeBanks;
    int _beforeActiveBank = 0;
    std::vector<int> _beforeMapBanks;
    std::vector<State::RoomBankMap> _beforeRoomBanks;
    std::vector<State::MapBuffer> _beforeMaps;
    std::vector<State::ScreenColorMapBuffer> _beforeScreenColorMaps;
    vchar64::FontKerningTable _beforeFontKerning;
    std::vector<vchar64::TerrainSet> _beforeTerrainSets;
    vchar64::AnimationSet _beforeAnimationSet;
    bool _captured = false;
};

// Renames a Charset/Tileset bank and restores _before on undo().
class RenameCharsetBankCommand : public QUndoCommand {
public:
    RenameCharsetBankCommand(
        State* state,
        int bankIndex,
        QString afterName,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _bankIndex = 0;
    QString _before;
    QString _after;
    bool _captured = false;
};

// Reorders a Charset/Tileset bank from `fromIndex` to `toIndex`, remapping all
// map, room, terrain, and animation references, and reverses on undo().
class MoveCharsetBankCommand : public QUndoCommand {
public:
    MoveCharsetBankCommand(
        State* state,
        int fromIndex,
        int toIndex,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _fromIndex = 0;
    int _toIndex = 0;
};

// Sets a map's default Charset/Tileset bank index and restores _before on undo().
class SetMapBankCommand : public QUndoCommand {
public:
    SetMapBankCommand(
        State* state,
        int mapIndex,
        int afterBankIndex,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    int _before = 0;
    int _after = 0;
    State::MapBuffer _oldMapBuffer;
    State::ScreenColorMapBuffer _oldScreenColorMap;
    State::RoomBankMap _oldRoomBankOverrides;
    bool _captured = false;
};

// Sets or clears (`afterBankIndex < 0`) a Room Grid room's bank override.
class SetRoomBankOverrideCommand : public QUndoCommand {
public:
    SetRoomBankOverrideCommand(
        State* state,
        int mapIndex,
        int roomIndex,
        int afterBankIndex,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    int _roomIndex = 0;
    int _before = -1;
    int _after = -1;
    State::MapBuffer _oldMapBuffer;
    bool _captured = false;
};

// Clears all Room Grid per-room bank overrides on _mapIndex in a single batch
// command, snapshotting _oldRoomBankOverrides and _oldMapBuffer once for
// lossless undo().
class ClearRoomBankOverridesCommand : public QUndoCommand {
public:
    ClearRoomBankOverridesCommand(
        State* state,
        int mapIndex,
        QUndoCommand* parent = nullptr);
    void undo() override;
    void redo() override;

private:
    State* _state = nullptr;
    int _mapIndex = 0;
    State::RoomBankMap _oldRoomBankOverrides;
    State::MapBuffer _oldMapBuffer;
    bool _captured = false;
};

#endif // VCHAR64_COMMANDS_H_
