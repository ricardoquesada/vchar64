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

/**
 * @file viceviewportcanvas.h
 * @brief Free-camera VICE Snapshot Studio preview canvas (`vchar64_ui`).
 *
 * Subclasses `ViewportCanvas` to deliver 60 FPS trackpad pinch-zoom and panning,
 * LIFO `Alt`+wheel RAM address scrubbing, `MapWidget`-parity `TileAtlasCache` /
 * direct-viewport / zoomed-out / content-space PAL-CRT rendering, Tab 1 `16x16`
 * Bitmap-color-aware Charset previews, Active VIC-II Sprite Overlays, cell
 * highlight cross-linking, and non-destructive interactive Map Crop overlays.
 */

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QSizeF>

#include "core/spritebank.h"
#include "state.h"
#include "vice/viceripper.h"
#include "viewportcanvas.h"

class QEvent;
class QMouseEvent;
class QPaintEvent;
class TileAtlasCache;

/**
 * @brief Multi-mode free-camera canvas for VICE Snapshot Studio Tabs 1–3.
 *
 * Installs itself as a LIFO event filter after `ViewportCanvas`'s internal
 * `ViewportNavigator` so `Alt`+wheel scrubs RAM addresses via
 * `addressScrubStepped(int)` while plain wheel pans and `Cmd`/`Ctrl`+wheel
 * zooms identically to `MapWidget`. Renders content-space PAL chroma bleed into
 * a straight `QImage::Format_ARGB32` scratch buffer (capped at `2048x2048` C64
 * px) with content-aligned scanlines at `zoom >= 2.0`.
 */
class ViceViewportCanvas : public ViewportCanvas {
    Q_OBJECT

public:
    /** @brief Content layout and rendering specialization for this canvas. */
    enum class ViewMode : uint8_t {
        Charset16x16 = 0, /**< `16x16` (`128x128` C64 px) character sheet preserving Bitmap per-cell colors. */
        ScreenMap = 1, /**< Active screen map (`40x25` or custom) with optional Active VIC-II Sprite Overlay. */
        Tileset = 2, /**< Active tileset arranged in `max(1, 32 / tileW)` columns. */
        Bitmap40x25 = 3, /**< `40x25` Bitmap Hi-Res / Multicolor screen preview. */
        WorldMap = 4, /**< Arbitrary `WxH` World Map supporting interactive Crop selection. */
    };

    explicit ViceViewportCanvas(QWidget* parent = nullptr);
    ~ViceViewportCanvas() override;

    /** @brief Binds a non-owning preview `State` and optional shared `TileAtlasCache`. */
    void setSource(const State* state, TileAtlasCache* atlasCache = nullptr);
    /** @brief Returns the currently bound preview `State` (may be `nullptr`). */
    [[nodiscard]] const State* sourceState() const noexcept;

    /** @brief Switches the rendering mode and notifies `ViewportCanvas` of new content bounds. */
    void setViewMode(ViewMode mode);
    /** @brief Returns the active `ViewMode`. */
    [[nodiscard]] ViewMode viewMode() const noexcept;

    /** @brief Triggers a repaint after incremental `ViceRipSession` updates, re-syncing content bounds if resized. */
    void refreshContent();

    /** @brief Enables or disables `Alt`+wheel RAM address scrubbing (default `false`). */
    void setAddressScrubEnabled(bool enabled);
    /** @brief Returns `true` when `Alt`+wheel emits `addressScrubStepped()`. */
    [[nodiscard]] bool isAddressScrubEnabled() const noexcept;

    /** @brief Shows or hides the character/tile grid overlay (suppressed below `4 px` screen spacing). */
    void setGridVisible(bool visible);
    /** @brief Returns `true` when the grid overlay is visible. */
    [[nodiscard]] bool isGridVisible() const noexcept;

    /** @brief Enables or disables content-space PAL chroma-bleed + scanline preview. */
    void setCrtPreviewEnabled(bool enabled);
    /** @brief Returns `true` when content-space PAL/CRT preview is active. */
    [[nodiscard]] bool isCrtPreviewEnabled() const noexcept;

    /** @brief Enables or disables compositing active VIC-II hardware sprites over `ViewMode::ScreenMap`. */
    void setSpriteOverlayEnabled(bool enabled);
    /** @brief Returns `true` when the Active VIC-II Sprite Overlay is enabled. */
    [[nodiscard]] bool isSpriteOverlayEnabled() const noexcept;

    /** @brief Marks whether a custom RAM map is active (suppressing hardware sprite overlay compositing). */
    void setCustomMapActive(bool customMapActive);
    /** @brief Returns `true` when a custom RAM map is active. */
    [[nodiscard]] bool isCustomMapActive() const noexcept;

    /** @brief Supplies active VIC-II sprites and hardware metadata for `ScreenMap` overlay compositing. */
    void setActiveVicSprites(
        const vchar64::SpriteBank& sprites,
        const std::vector<vchar64::vice::ViceSpriteMeta>& spriteMeta);
    /** @brief Clears cached active VIC-II overlay sprites. */
    void clearActiveVicSprites();

    /** @brief Highlights a logical `(col, row)` cell (or clears highlight), optionally scrolling it into view. */
    void setHighlightedCell(std::optional<QPoint> cell, bool scrollIntoView = false);
    /** @brief Returns the currently highlighted cell, if any. */
    [[nodiscard]] std::optional<QPoint> highlightedCell() const noexcept;

    /**
     * @brief Highlights a tile index (`Tileset`) or character index (`Charset16x16`),
     *        converting it to grid coordinates and optionally scrolling it into view.
     */
    void setHighlightedTileIndex(std::optional<int> tileIndex, bool scrollIntoView = true);

    /** @brief Enables or disables interactive left-drag Map Crop mode (right-click clears crop). */
    void setCropModeEnabled(bool enabled);
    /** @brief Returns `true` when interactive Crop mode is active. */
    [[nodiscard]] bool isCropModeEnabled() const noexcept;

    /** @brief Sets the active cell-coordinate crop rectangle programmatically without emitting `cropRectChanged()`. */
    void setCropRect(std::optional<QRect> cropRect);
    /** @brief Returns the active cell-coordinate crop rectangle, if any. */
    [[nodiscard]] std::optional<QRect> cropRect() const noexcept;
    /** @brief Clears the active crop rectangle and emits `cropRectChanged(std::nullopt)` if previously set. */
    void clearCropRect();

    /**
     * @brief Renders (or returns the cached) `16x16` (`128x128` px) Tab 1 character
     *        sheet via `DocumentImageRenderer::drawCharToImage()`, preserving Bitmap
     *        per-cell Screen RAM and Color RAM colors.
     *
     * Uses a single-pass 256-entry effective-char-to-tile lookup table in Arbitrary
     * `FOREGROUND_COLOR_PER_TILE` mode and caches the result across hover/pan
     * repaints until `refreshContent()`, mode/pen/revision, or `Palette::activePalette()`
     * changes.
     */
    [[nodiscard]] QImage renderedCharsetImage() const;

    /** @brief Returns logical grid dimensions `(cols, rows)` for the current `ViewMode` and bound `State`. */
    [[nodiscard]] QSize gridDimensions() const noexcept;
    /** @brief Returns C64 pixel dimensions `(cellW, cellH)` of one logical cell. */
    [[nodiscard]] QSize cellPixelSize() const noexcept;
    /** @brief Maps a widget-local coordinate to a valid logical cell, or `QPoint(-1, -1)` outside content. */
    [[nodiscard]] QPoint cellAtWidgetPos(const QPointF& widgetPos) const noexcept;
    /** @brief Maps a logical cell coordinate `(col, row)` to its widget-local center point. */
    [[nodiscard]] QPointF widgetCenterForCell(const QPoint& cell) const;

signals:
    /** @brief Emitted when `Alt`+wheel accumulates whole `120`-unit notches while scrubbing is enabled. */
    void addressScrubStepped(int deltaSteps);
    /** @brief Emitted when the hovered cell changes (`QPoint(-1, -1)` on leave or desk hover). */
    void hoveredCellChanged(const QPoint& cell);
    /** @brief Emitted on left-click over a valid cell when Crop mode is disabled. */
    void cellActivated(const QPoint& cell);
    /** @brief Emitted whenever interactive Crop dragging or right-click clearing updates the crop rect. */
    void cropRectChanged(std::optional<QRect> cropRect);

protected:
    [[nodiscard]] QSizeF contentSize() const override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    void paintCharsetContent(QPainter& painter, const QRectF& exposedLogical);
    void paintGridContent(QPainter& painter, const QRectF& exposedLogical);
    void paintSpriteOverlay(QPainter& painter, const QSizeF& contentBounds) const;
    void paintGridLines(QPainter& painter, int startCol, int endCol, int startRow, int endRow) const;
    void paintCellHighlights(QPainter& painter) const;
    void paintCropOverlay(QPainter& painter) const;

    [[nodiscard]] QPoint clampedCellAtWidgetPos(const QPointF& widgetPos) const noexcept;
    [[nodiscard]] QRect buildCropRectFromAnchor(const QPoint& targetCell) const noexcept;
    [[nodiscard]] QRectF contentRectForCell(const QPoint& cell) const noexcept;
    [[nodiscard]] bool isValidGridCell(const QPoint& cell) const noexcept;
    void updateHoveredCell(const QPoint& cell);

    const State* _state = nullptr;
    TileAtlasCache* _atlasCache = nullptr;
    ViewMode _viewMode = ViewMode::ScreenMap;
    QSizeF _lastContentSize;

    bool _addressScrubEnabled = false;
    int _wheelAngleAccum = 0;

    bool _displayGrid = false;
    bool _displayCrtPreview = false;

    bool _spriteOverlayEnabled = false;
    bool _customMapActive = false;
    vchar64::SpriteBank _overlaySprites;
    std::vector<vchar64::vice::ViceSpriteMeta> _overlaySpriteMeta;

    QPoint _lastHoveredCell { -1, -1 };
    std::optional<QPoint> _highlightedCell;

    bool _cropModeEnabled = false;
    bool _cropDragging = false;
    QPoint _cropAnchorCell { 0, 0 };
    std::optional<QRect> _cropRect;

    // Reusable scratch buffers matching MapWidget's allocation discipline.
    QImage _crtScratchBuffer;
    QImage _zoomedOutScratchBuffer;
    QImage _tileScratchBuffer;
    QImage _tileMicroScratchBuffer;

    struct CharsetCacheKey {
        const State* state = nullptr;
        int paletteId = -1;
        State::CharacterMode characterMode = State::CHARACTER_MODE_HIRES;
        State::ForegroundColorMode foregroundMode = State::FOREGROUND_COLOR_GLOBAL;
        uint64_t tileTableRevision = 0U;
        std::array<uint8_t, State::PEN_MAX> pens { };

        [[nodiscard]] bool operator==(const CharsetCacheKey&) const = default;
    };

    // Cached 128x128 Tab 1 charset sheet invalidated on refreshContent(), state/mode
    // changes, or global Palette::activePalette() changes so hover/pan repaints do
    // zero per-pixel re-rasterization.
    mutable QImage _cachedCharsetImage;
    mutable CharsetCacheKey _cachedCharsetKey { };
    mutable bool _charsetImageDirty = true;
};
