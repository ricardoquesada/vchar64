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

/**
 * @file mapwidget.h
 * @brief Viewport-clipped, `TileAtlasCache`-backed C64 tile map dock canvas (`vchar64`).
 */

#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include <QHash>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QTimer>

#include "core/gridselection.h"
#include "core/tileatlascache.h"
#include "core/tilestamp.h"
#include "state.h"
#include "viewportcanvas.h"

/**
 * @brief Viewport-clipped, dirty-atlas-backed C64 tile map editor widget.
 *
 * Binds to the active document via `ActiveDocumentRelay` and restricts `paintEvent()`
 * blits and grid lines to the exposed viewport (`O(visible_cells)` on `4096 x 4096` maps).
 * Uses `TileAtlasCache` when the sheet fits within memory caps, or falls back to reusable
 * single-tile and 1-pixel-per-sub-char micro-thumbnail scratch buffers without allocating
 * an atlas. Pan and zoom come from `ViewportCanvas`, with per-document camera memory.
 */
class MapWidget : public ViewportCanvas {
    Q_OBJECT

public:
    /** @brief Interactive mouse/keyboard tool active on the map canvas. */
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
    /** @brief Toggles the C64 40x25-character (320x200 px) screen-boundary overlay. */
    void enableScreenGrid(bool enabled);
    /** @brief Toggles the interactive corner minimap overlay. */
    void enableMinimap(bool enabled);
    /** @brief Toggles the Material Vision (`M`) per-character collision overlay. */
    void enableMaterialVision(bool enabled);
    [[nodiscard]] bool isMaterialVisionEnabled() const noexcept { return _displayMaterialVision; }
    /** @brief Toggles the Entity & Trigger Zone overlay across all map modes. */
    void enableDisplayEntities(bool enabled);
    [[nodiscard]] bool isDisplayEntitiesEnabled() const noexcept { return _displayEntities; }
    /** @brief Toggles authentic PAL horizontal chroma bleed and CRT scanline preview. */
    void enableCrtPreview(bool enabled);
    [[nodiscard]] bool isCrtPreviewEnabled() const noexcept { return _displayCrtPreview; }
    /** @brief Starts or stops live 50/60 Hz playback of tile and charset pixel-cycling animations. */
    void setAnimationPlaying(bool playing);
    [[nodiscard]] bool isAnimationPlaying() const noexcept { return _animationPlaying; }
    /** @brief Selects the active 8-bit `EntityType::typeId` placed by `ENTITY_MODE`. */
    void setActiveEntityTypeId(uint8_t typeId) noexcept { _activeEntityTypeId = typeId; }
    [[nodiscard]] uint8_t activeEntityTypeId() const noexcept { return _activeEntityTypeId; }
    void setMode(MapMode mode);
    [[nodiscard]] MapMode getMode() const noexcept { return _mode; }

    /** @brief Sets the active multi-tile brush stamp (captured from Tileset or Map). */
    void setActiveStamp(const vchar64::TileStamp& stamp);
    [[nodiscard]] const vchar64::TileStamp& activeStamp() const noexcept { return _activeStamp; }
    /** @brief Enables or disables Random Stamp mode when painting/filling with a multi-tile stamp. */
    void setRandomStampMode(bool enabled);
    [[nodiscard]] bool isRandomStampMode() const noexcept { return _randomStampMode; }
    /** @brief Stores the active stamp (or current selection in Select mode) into Stamp Memory slot `0..8`. */
    void storeStampSlot(int slotIndex);
    /** @brief Recalls Stamp Memory slot `0..8` as the active brush stamp. */
    bool recallStampSlot(int slotIndex);
    [[nodiscard]] const vchar64::StampMemory& stampMemory() const noexcept { return _stampMemory; }

    /** @brief Selects the active TerrainSet index and 1-based terrain ID used by `TERRAIN_MODE`. */
    void setActiveTerrain(int terrainSetIndex, uint8_t terrainId);
    [[nodiscard]] int activeTerrainSetIndex() const noexcept { return _activeTerrainSetIndex; }
    [[nodiscard]] uint8_t activeTerrainId() const noexcept { return _activeTerrainId; }

    /** @brief Highlights specific map cells (used by Select Same Tile and Find Tile/Char in Map). */
    void setHighlightedCells(std::vector<QPoint> cells);
    void clearHighlightedCells();
    [[nodiscard]] const std::vector<QPoint>& highlightedCells() const noexcept { return _highlightedCells; }
    /** @brief Selects/highlights every cell in the active map equal to `tileIndex` (or active tile if `< 0`). */
    int selectSameTile(int tileIndex = -1);

    /** @brief Returns the normalized map cell rectangle covered by the current cursor or selection. */
    [[nodiscard]] QRect selectedCellRect() const noexcept;
    /** @brief Populates `copyRange` (`CopyRange::MAP`) for the current cursor or rectangular selection. */
    void getSelectionRange(State::CopyRange* copyRange) const;
    /** @brief Returns the linear row-major map cell index (`y * mapWidth + x`) at the top-left of the selection. */
    [[nodiscard]] int getCursorPos() const noexcept;
    [[nodiscard]] QPoint getCursorCoord() const noexcept { return _cursorPos; }

public slots:
    /** @brief Switches the observed `State` document (or `nullptr`) and invalidates `_atlasCache`. */
    void setActiveState(State* state);
    void onTilePropertiesUpdated();
    void onTileCompositionUpdated(int tileIndex);
    void onMapSizeUpdated();
    /** @brief Clears transient drag/selection state and repaints for `mapIndex` without invalidating `_atlasCache`. */
    void onMapIndexUpdated(int mapIndex);
    void onMapContentUpdated();
    void onCharacterModeChanged(State::CharacterMode mode);
    void onMulticolorModeToggled(bool enabled);
    void onColorPropertiesUpdated(int pen);
    void onCharColorUpdated(int charIndex);
    void onCharMaterialUpdated(int charIndex);
    void onMaterialPaletteUpdated();
    void onFlexiGridUpdated();
    void onEntityLayerUpdated();
    void onAnimationsUpdated();
    void onSpriteBankUpdated();
    void onTileUpdated(int tileIndex);
    /** @brief Repaints the ghost paint brush preview when the active tile changes while hovering. */
    void onTileIndexUpdated(int tileIndex);
    void onBytesUpdated(int pos, int count);
    void onCharsetUpdated();
    void onFileLoaded();

signals:
    /** @brief Emitted when the rectangular selection size changes; `QSize()` when nothing is selected. */
    void selectionSizeChanged(QSize size);
    /** @brief Emitted when an in-canvas shortcut (e.g. Escape in Text mode) requests switching tools. */
    void modeChangeRequested(MapWidget::MapMode mode);
    /** @brief Emitted when the active multi-tile stamp changes (e.g. RMB drag capture or slot recall). */
    void activeStampChanged(const vchar64::TileStamp& stamp);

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
    /** @brief Map cell under `pos`, or `std::nullopt` over the desk area outside the map. */
    [[nodiscard]] std::optional<QPoint> cellAt(const QPointF& pos) const;
    /** @brief Map cell under `pos`, clamped to the map edges (drag continuation). */
    [[nodiscard]] QPoint clampedCellAt(const QPointF& pos) const;
    /** @brief Content-space (C64 px) rectangle of map cell `cell`. */
    [[nodiscard]] QRectF cellContentRect(const QPoint& cell) const;
    /** @brief Emits `selectionSizeChanged()` if the visible selection size differs from the last report. */
    void reportSelectionSize();
    /** @brief Returns the screen-space rectangle of the corner minimap overlay (empty when hidden/too small). */
    [[nodiscard]] QRectF minimapRect() const;
    /** @brief Rebuilds the corner minimap in `O(minimap_pixels)` via zero-alloc direct pixel sampling. */
    void syncMinimapImage(const State& state);
    /** @brief Draws the corner minimap overlay and current viewport indicator in screen space. */
    void paintMinimap(QPainter& painter, const State& state);
    /** @brief Pans the camera so the content point corresponding to `screenPos` inside the minimap is centered. */
    void panToMinimapPos(const QPointF& screenPos);

    /** @brief Captures a rectangular `TileStamp` from `region` of the active map. */
    [[nodiscard]] vchar64::TileStamp captureMapStamp(const State& state, const QRect& region) const;
    /** @brief Builds `MapCellEdit` entries for stamping `_activeStamp` at `origin` (or picking one random tile). */
    void appendStampEdits(
        const State& state,
        const QPoint& origin,
        std::vector<State::MapCellEdit>* outEdits);
    /** @brief Builds a single-cell `MapCellEdit` using `tileIndex` and optional stamp or active `$D800`/Screen colors. */
    [[nodiscard]] State::MapCellEdit makeCellEdit(
        const State& state,
        const QPoint& coord,
        uint16_t tileIndex,
        std::optional<uint8_t> stampColor = std::nullopt,
        std::optional<uint8_t> stampScreenColor = std::nullopt) const;
    /** @brief Paints `_activeStamp` at `origin`, or a Bresenham line when `Shift` is held. */
    void paintStampAt(State& state, const QPoint& origin, bool mergeable);
    /** @brief Applies a Terrain Brush edit (or erase when `erase == true`) at `cell`. */
    void paintTerrainAt(State& state, const QPoint& cell, bool erase, bool mergeable);
    /** @brief Draws a translucent ghost preview of a single tile at `cell`. */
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
    /** @brief Draws the Material Vision overlay across exposed map cells. */
    void paintMaterialVision(
        QPainter& painter,
        const State& state,
        int firstCol,
        int lastCol,
        int firstRow,
        int lastRow,
        int tileWidth,
        int tileHeight);
    /** @brief Draws highlighted cells (Find Usage / Select Same Tile) across exposed map cells. */
    void paintHighlightedCells(
        QPainter& painter,
        int tilePixelWidth,
        int tilePixelHeight);
    /** @brief Draws Flexi-Grid room boundaries and optional `R0`, `R1`, ... room index badges. */
    void paintFlexiGrid(
        QPainter& painter,
        const State& state,
        const QRectF& exposedLogical,
        int tilePixelWidth,
        int tilePixelHeight);
    /** @brief Draws non-destructive cycled charset glyphs over animated cells during playback. */
    void paintCycledCharsetOverlay(
        QPainter& painter,
        const State& state,
        int startCol,
        int endCol,
        int startRow,
        int endRow,
        int tileWidth,
        int tileHeight);
    /** @brief Draws 8-bit Entity badges (or bound C64 hardware sprites) and Trigger Zones. */
    void paintEntitiesAndZones(
        QPainter& painter,
        const State& state,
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
};
