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

#include <memory>
#include <optional>

#include <QHash>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QSizeF>

#include "core/tileatlascache.h"
#include "state.h"
#include "viewportcanvas.h"

QT_BEGIN_NAMESPACE
class QImage;
QT_END_NAMESPACE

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
    };

    explicit MapWidget(QWidget* parent = nullptr);

    void enableGrid(bool enabled);
    /** @brief Toggles the C64 40x25-character (320x200 px) screen-boundary overlay. */
    void enableScreenGrid(bool enabled);
    /** @brief Toggles the interactive corner minimap overlay. */
    void enableMinimap(bool enabled);
    void setMode(MapMode mode);
    [[nodiscard]] MapMode getMode() const noexcept { return _mode; }

    /** @brief Returns the normalized map cell rectangle covered by the current cursor or selection. */
    [[nodiscard]] QRect selectedCellRect() const noexcept;
    /** @brief Populates `copyRange` (`CopyRange::MAP`) for the current cursor or rectangular selection. */
    void getSelectionRange(State::CopyRange* copyRange) const;
    /** @brief Returns the linear row-major map cell index (`y * mapWidth + x`) at the top-left of the selection. */
    [[nodiscard]] int getCursorPos() const noexcept;
    [[nodiscard]] QPoint getCursorCoord() const noexcept { return _cursorPos; }

    /** @brief Renders the full active map at 1:1 pixel scale via `DocumentImageRenderer::renderMap()`. */
    [[nodiscard]] std::unique_ptr<QImage> renderToQImage();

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

    QPointer<State> _activeState;
    TileAtlasCache _atlasCache;
    // Reusable <= 256 KiB single-tile buffer for direct-viewport rendering.
    QImage _tileScratchBuffer;
    // Reusable <= 4 KiB (<= 32x32 px) micro-thumbnail buffer when 8 * zoom <= 1 px.
    QImage _tileMicroScratchBuffer;
    QImage _minimapImage;
    bool _minimapDirty = true;
    // Per-document camera memory so switching documents restores each view.
    QHash<const State*, CameraState> _cameraMemory;

    bool _displayGrid = false;
    bool _displayScreenGrid = false;
    bool _displayMinimap = true;
    bool _draggingMinimap = false;
    bool _selecting = false;
    QSize _selectingSize { 1, 1 };
    QSize _reportedSelectionSize;
    std::optional<QPoint> _hoverCell;
    QPoint _cursorPos { 0, 0 };
    QSize _mapSize { 40, 25 };
    QSize _tileSize { 1, 1 };
    MapMode _mode = SELECT_MODE;
    bool _commandMergeable = false;
    int _altValue = -1;
};
