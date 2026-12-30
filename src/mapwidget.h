/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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

#ifndef VCHAR64_MAPWIDGET_H_
#define VCHAR64_MAPWIDGET_H_

#include <cstdint>
#include <optional>
#include <vector>

#include <QEvent>
#include <QHash>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QTimer>
#include <QWidget>
#include <Qt>

#include "core/gridselection.h"
#include "core/tileatlascache.h"
#include "core/tilestamp.h"
#include "state.h"
#include "viewportcanvas.h"

// Viewport-clipped, dirty-atlas-backed C64 tile map editor widget.
//
// Binds to the active document via ActiveDocumentRelay and restricts
// paintEvent() blits and grid lines to the exposed viewport (O(visible_cells)
// on 4096 x 4096 maps). Uses TileAtlasCache when the sheet fits within memory
// caps, or falls back to reusable single-tile and 1-pixel-per-sub-char
// micro-thumbnail scratch buffers without allocating an atlas. Pan and zoom
// come from ViewportCanvas, with per-document camera memory.
class MapWidget : public ViewportCanvas {
    Q_OBJECT

public:
    // Interactive mouse and keyboard tool active on the map canvas.
    enum MapMode {
        PAINT_MODE,
        SELECT_MODE,
        FILL_MODE,
        TEXT_MODE,
        RECT_MODE,
        TERRAIN_MODE,
        ENTITY_MODE,
    };

    explicit MapWidget(QWidget* parent = nullptr);

    void enableGrid(bool enabled);
    // Toggles the C64 40x25-character (320x200 px) screen-boundary overlay.
    void enableScreenGrid(bool enabled);
    // Toggles the interactive corner minimap overlay.
    void enableMinimap(bool enabled);
    // Toggles the Material Vision (M) per-character collision overlay.
    void enableMaterialVision(bool enabled);
    [[nodiscard]] bool isMaterialVisionEnabled() const noexcept { return _displayMaterialVision; }
    // Toggles the Entity and Trigger Zone overlay across all map modes.
    void enableDisplayEntities(bool enabled);
    // Toggles authentic PAL horizontal chroma bleed and CRT scanline preview.
    void enableCrtPreview(bool enabled);
    // Starts or stops live 50/60 Hz playback of tile and charset pixel-cycling
    // animations.
    void setAnimationPlaying(bool playing);
    [[nodiscard]] bool isAnimationPlaying() const noexcept { return _animationPlaying; }
    // Selects the active 8-bit EntityType::typeId placed by ENTITY_MODE.
    void setActiveEntityTypeId(uint8_t typeId) noexcept { _activeEntityTypeId = typeId; }
    [[nodiscard]] uint8_t activeEntityTypeId() const noexcept { return _activeEntityTypeId; }
    void setMode(MapMode mode);
    [[nodiscard]] MapMode getMode() const noexcept { return _mode; }

    // Sets the active multi-tile brush stamp captured from Tileset or Map.
    void setActiveStamp(const vchar64::TileStamp& stamp);
    // Returns the active single-tile or multi-tile brush stamp.
    [[nodiscard]] const vchar64::TileStamp& activeStamp() const noexcept { return _activeStamp; }
    // Enables or disables Random Stamp mode when painting or filling with a
    // multi-tile stamp.
    void setRandomStampMode(bool enabled);
    // Stores the active stamp (or current selection in Select mode) into Stamp
    // Memory slot 0..8.
    void storeStampSlot(int slotIndex);
    // Recalls Stamp Memory slot 0..8 as the active brush stamp.
    bool recallStampSlot(int slotIndex);

    // Selects the active TerrainSet index and 1-based terrain ID used by
    // TERRAIN_MODE.
    void setActiveTerrain(int terrainSetIndex, uint8_t terrainId);
    [[nodiscard]] int activeTerrainSetIndex() const noexcept { return _activeTerrainSetIndex; }
    [[nodiscard]] uint8_t activeTerrainId() const noexcept { return _activeTerrainId; }

    // Highlights specific map cells (used by Select Same Tile and Find
    // Tile/Char in Map).
    void setHighlightedCells(std::vector<QPoint> cells);
    void clearHighlightedCells();
    [[nodiscard]] const std::vector<QPoint>& highlightedCells() const noexcept { return _highlightedCells; }
    // Selects and highlights every cell in the active map equal to tileIndex
    // (or the active tile if tileIndex < 0).
    int selectSameTile(int tileIndex = -1);

    // Returns the normalized map cell rectangle covered by the current cursor
    // or selection.
    [[nodiscard]] QRect selectedCellRect() const noexcept;
    // Populates copyRange (CopyRange::MAP) for the current cursor or
    // rectangular selection.
    void getSelectionRange(State::CopyRange* copyRange) const;
    // Returns the linear row-major map cell index (y * mapWidth + x) at the
    // top-left of the selection.
    [[nodiscard]] int getCursorPos() const noexcept;
    [[nodiscard]] QPoint getCursorCoord() const noexcept { return _cursorPos; }
    // Returns the Room Grid index covering the current map cursor, or -1 when
    // Room Grid is disabled or no document is active.
    [[nodiscard]] int currentRoomIndex() const noexcept;
    // Selects the full cell rectangle of Room Grid index `roomIndex` (switching
    // to SELECT_MODE if needed), activates that room's live palette context in
    // `State`, and optionally centers the viewport on it. Returns true when
    // `roomIndex` is valid.
    bool selectRoom(int roomIndex, bool centerViewport = false);

    [[nodiscard]] const TileAtlasCache& atlasCache() const noexcept
    {
        return _atlasCache;
    }

public slots:
    // Switches the observed State document (or nullptr) and invalidates
    // _atlasCache.
    void setActiveState(State* state);
    void onTilePropertiesUpdated();
    void onTileCompositionUpdated(int tileIndex);
    void onMapSizeUpdated();
    // Clears transient drag/selection state and repaints for mapIndex without
    // invalidating _atlasCache.
    void onMapIndexUpdated(int mapIndex);
    void onMapContentUpdated();
    void onCharacterModeChanged(State::CharacterMode mode);
    void onMulticolorModeToggled(bool enabled);
    void onColorPropertiesUpdated(int pen);
    void onTileColorUpdated(int tileIndex);
    void onCharColorUpdated(int charIndex);
    void onCharMaterialUpdated(int charIndex);
    void onMaterialPaletteUpdated();
    void onRoomGridUpdated();
    void onRoomColorOverridesUpdated(int mapIndex);
    void onCharsetBanksUpdated();
    void onActiveBankChanged(int bankIndex);
    void onEntityLayerUpdated();
    void onAnimationsUpdated();
    void onTileUpdated(int tileIndex);
    // Repaints the ghost paint brush preview when the active tile changes while
    // hovering.
    void onTileIndexUpdated(int tileIndex);
    void onBytesUpdated(int pos, int count);
    void onCharsetUpdated();

signals:
    // Emitted when the rectangular selection size changes; QSize() when nothing
    // is selected.
    void selectionSizeChanged(QSize size);
    // Emitted when an in-canvas shortcut (for example, Escape in Text mode)
    // requests switching tools.
    void modeChangeRequested(MapWidget::MapMode mode);
    // Emitted when the user double-clicks a Room Grid `R{N}` badge on the
    // canvas to edit that room's VIC-II color override.
    void roomColorEditRequested(int roomIndex);

protected:
    [[nodiscard]] QSizeF contentSize() const override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

private:
    // Returns the map cell under pos, or std::nullopt over the desk area
    // outside the map.
    [[nodiscard]] std::optional<QPoint> cellAt(const QPointF& pos) const;
    // Returns the map cell under pos, clamped to the map edges for drag
    // continuation.
    [[nodiscard]] QPoint clampedCellAt(const QPointF& pos) const;
    // Returns the content-space (C64 px) rectangle of map cell.
    [[nodiscard]] QRectF cellContentRect(const QPoint& cell) const;
    // Returns the Room Grid index whose `R{N}` badge contains `screenPos`, or
    // std::nullopt when Room Grid badges are hidden or `screenPos` misses them.
    [[nodiscard]] std::optional<int> roomBadgeAt(const QPointF& screenPos) const;
    // Restores the mouse cursor corresponding to the active MapMode.
    void applyModeCursor();
    // When a room is already active in `State`, updates `activeRoomIndex()` to
    // follow cursor movement into another room.
    void syncActiveRoomFromCursor();
    // Emits selectionSizeChanged() if the visible selection size differs from
    // the last report.
    void reportSelectionSize();
    // Returns the screen-space rectangle of the corner minimap overlay (empty
    // when hidden or too small).
    [[nodiscard]] QRectF minimapRect() const;
    // Rebuilds the corner minimap in O(minimap_pixels) via zero-alloc direct
    // pixel sampling.
    void syncMinimapImage(const State& state);
    // Draws the corner minimap overlay and current viewport indicator in screen
    // space.
    void paintMinimap(QPainter& painter, const State& state);
    // Pans the camera so the content point corresponding to screenPos inside
    // the minimap is centered.
    void panToMinimapPos(const QPointF& screenPos);

    // Captures a rectangular TileStamp from region of the active map.
    [[nodiscard]] vchar64::TileStamp captureMapStamp(const State& state, const QRect& region) const;
    // Builds MapCellEdit entries for stamping _activeStamp at origin (or
    // picking one random tile).
    void appendStampEdits(
        const State& state,
        const QPoint& origin,
        std::vector<State::MapCellEdit>* outEdits);
    // Builds a single-cell MapCellEdit from _activeStamp (random pick or
    // wrapped (deltaX, deltaY) offset), preserving per-cell stamp colors.
    [[nodiscard]] State::MapCellEdit makeStampCellEdit(
        const State& state,
        const QPoint& coord,
        int deltaX,
        int deltaY,
        bool useRandom);
    // Paints _activeStamp at origin, or a Bresenham line when Shift is held.
    void paintStampAt(State& state, const QPoint& origin, bool mergeable);
    // Flood-fills the contiguous region at `cell` using the active tile or
    // multi-tile stamp.
    void floodFillAt(State& state, const QPoint& cell);
    // Applies a Terrain Brush edit (or erases when erase is true) at cell.
    // Returns true only when an undoable map edit was actually pushed.
    [[nodiscard]] bool paintTerrainAt(State& state, const QPoint& cell, bool erase, bool mergeable);
    // Draws a translucent ghost preview of a single tile at cell.
    void drawGhostTile(
        QPainter& painter,
        const State& state,
        const QPoint& cell,
        int tileIndex,
        bool useDirectViewport,
        bool useMicroThumbnail,
        bool usePerCharColors,
        int tileWidth,
        int tileHeight);
    // Draws the Material Vision overlay across exposed map cells.
    void paintMaterialVision(
        QPainter& painter,
        const State& state,
        int firstCol,
        int lastCol,
        int firstRow,
        int lastRow,
        int tileWidth,
        int tileHeight);
    // Draws highlighted cells (Find Usage / Select Same Tile) across exposed
    // map cells.
    void paintHighlightedCells(
        QPainter& painter,
        int startCol,
        int endCol,
        int startRow,
        int endRow,
        int tilePixelWidth,
        int tilePixelHeight);
    // Draws Room Grid boundaries and optional R0, R1, ... room index
    // badges.
    void paintRoomGrid(
        QPainter& painter,
        const State& state,
        const QRectF& exposedLogical,
        int tilePixelWidth,
        int tilePixelHeight);
    // Draws non-destructive cycled charset glyphs over animated cells during
    // playback.
    void paintCycledCharsetOverlay(
        QPainter& painter,
        const State& state,
        int startCol,
        int endCol,
        int startRow,
        int endRow,
        int tileWidth,
        int tileHeight,
        const std::vector<std::vector<uint16_t>>& animatedTileLutsByBank);
    // Draws 8-bit Entity badges and Trigger Zones overlapping the visible cell
    // range `[startCol, endCol) x [startRow, endRow)`.
    void paintEntitiesAndZones(
        QPainter& painter,
        const State& state,
        int startCol,
        int endCol,
        int startRow,
        int endRow,
        int tilePixelWidth,
        int tilePixelHeight);

    QPointer<State> _activeState;
    TileAtlasCache _atlasCache;
    // Reusable <= 256 KiB single-tile buffer for direct-viewport rendering.
    QImage _tileScratchBuffer;
    // Reusable <= 4 KiB (<= 32x32 px) micro-thumbnail buffer when 8 * zoom <= 1 px.
    QImage _tileMicroScratchBuffer;
    // Reusable viewport-sized buffer for O(viewport_pixels) zoomed-out rendering.
    QImage _zoomedOutScratchBuffer;
    QImage _crtScratchBuffer;
    QImage _minimapImage;
    bool _minimapDirty = true;
    int _minimapPaletteIndex = -1;
    // Per-document camera memory so switching documents restores each view.
    QHash<const State*, CameraState> _cameraMemory;

    bool _displayGrid = false;
    bool _displayScreenGrid = false;
    bool _displayMinimap = true;
    bool _displayMaterialVision = false;
    bool _displayEntities = true;
    bool _displayCrtPreview = false;
    bool _draggingMinimap = false;
    bool _draggingContent = false;
    bool _capturingStamp = false;
    Qt::MouseButton _stampCaptureButton = Qt::NoButton;
    bool _draggingRect = false;
    bool _draggingZone = false;
    bool _randomStampMode = false;
    vchar64::GridSelection _selection;
    QSize _reportedSelectionSize;
    std::optional<QPoint> _hoverCell;
    QPoint _cursorPos { 0, 0 };
    QPoint _lastPaintedCell { -1, -1 };
    std::optional<QPoint> _lastPaintAnchor;
    QPoint _stampCaptureStart { 0, 0 };
    QPoint _rectStartCell { 0, 0 };
    QPoint _rectCurrentCell { 0, 0 };
    QSize _mapSize { 40, 25 };
    QSize _tileSize { 1, 1 };
    MapMode _mode = SELECT_MODE;
    bool _commandMergeable = false;
    int _altValue = -1;
    vchar64::TileStamp _activeStamp = vchar64::TileStamp::fromSingleTile(0U);
    bool _syncingTileFromStamp = false;
    vchar64::StampMemory _stampMemory;
    uint32_t _randomSeed = 1U;
    int _activeTerrainSetIndex = 0;
    uint8_t _activeTerrainId = 1U;
    uint8_t _activeEntityTypeId = 0U;
    QPoint _zoneStartCell { 0, 0 };
    QPoint _zoneCurrentCell { 0, 0 };
    std::vector<QPoint> _highlightedCells;
    QTimer _animTimer;
    bool _animationPlaying = false;
    uint64_t _animFrameTick = 0ULL;
    // Reusable per-frame animated tile LUT storage (allocated lazily only for
    // banks that actually define at least one tile animation).
    std::vector<std::vector<uint16_t>> _animatedTileLutsByBank;
    std::vector<std::vector<uint8_t>> _animatedTileResolvedMasksByBank;
};

#endif // VCHAR64_MAPWIDGET_H_
