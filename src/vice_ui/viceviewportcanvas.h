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

#ifndef VCHAR64_VICE_UI_VICEVIEWPORTCANVAS_H_
#define VCHAR64_VICE_UI_VICEVIEWPORTCANVAS_H_

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include <QEvent>
#include <QImage>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QSizeF>

#include "state.h"
#include "vice/viceripper.h"
#include "viewportcanvas.h"

class TileAtlasCache;

// Multi-mode free-camera preview canvas for VICE Snapshot Studio Tabs 1-3.
//
// Subclasses ViewportCanvas to deliver 60 FPS trackpad pinch-zoom and panning,
// LIFO Alt+wheel RAM address scrubbing, MapWidget-parity TileAtlasCache,
// direct-viewport, zoomed-out, and content-space PAL-CRT rendering, Tab 1
// 16x16 Bitmap-color-aware Charset previews, cell highlight cross-linking, and
// non-destructive interactive Map Crop overlays.
//
// Installs itself as a LIFO event filter after ViewportCanvas's internal
// ViewportNavigator so Alt+wheel scrubs RAM addresses via
// addressScrubStepped(int) while plain wheel pans and Cmd/Ctrl+wheel zooms
// identically to MapWidget. Renders content-space PAL chroma bleed into a
// straight QImage::Format_ARGB32 scratch buffer (capped at 2048x2048 C64 px)
// with content-aligned scanlines at zoom >= 2.0.
class ViceViewportCanvas : public ViewportCanvas {
    Q_OBJECT

public:
    // Content layout and rendering specialization for this canvas.
    enum class ViewMode : uint8_t {
        // 16x16 (128x128 C64 px) character sheet preserving Bitmap per-cell
        // colors.
        Charset16x16 = 0,
        // Active screen map (40x25 or custom).
        ScreenMap = 1,
        // Active tileset arranged in max(1, 32 / tileW) columns.
        Tileset = 2,
        // 40x25 Bitmap Hi-Res or Multicolor screen preview.
        Bitmap40x25 = 3,
        // Arbitrary WxH World Map supporting interactive Crop selection.
        WorldMap = 4,
    };

    explicit ViceViewportCanvas(QWidget* parent = nullptr);
    ~ViceViewportCanvas() override;

    // Binds a non-owning preview State and optional shared TileAtlasCache.
    void setSource(const State* state, TileAtlasCache* atlasCache = nullptr);
    // Returns the currently bound preview State (may be nullptr).
    [[nodiscard]] const State* sourceState() const noexcept;

    // Switches the rendering mode and notifies ViewportCanvas of new content
    // bounds.
    void setViewMode(ViewMode mode);
    // Returns the active ViewMode.
    [[nodiscard]] ViewMode viewMode() const noexcept;

    // Triggers a repaint after incremental ViceRipSession updates, re-syncing
    // content bounds if resized.
    void refreshContent();

    // Enables or disables Alt+wheel RAM address scrubbing (default false).
    void setAddressScrubEnabled(bool enabled);
    // Returns true when Alt+wheel emits addressScrubStepped().
    [[nodiscard]] bool isAddressScrubEnabled() const noexcept;

    // Shows or hides the character/tile grid overlay (suppressed below 4 px
    // screen spacing).
    void setGridVisible(bool visible);
    // Returns true when the grid overlay is visible.
    [[nodiscard]] bool isGridVisible() const noexcept;

    // Enables or disables content-space PAL chroma-bleed and scanline preview.
    void setCrtPreviewEnabled(bool enabled);
    // Returns true when content-space PAL/CRT preview is active.
    [[nodiscard]] bool isCrtPreviewEnabled() const noexcept;

    // Marks whether a custom RAM map is active.
    void setCustomMapActive(bool customMapActive);
    // Returns true when a custom RAM map is active.
    [[nodiscard]] bool isCustomMapActive() const noexcept;

    // Highlights a logical (col, row) cell (or clears the highlight),
    // optionally scrolling it into view.
    void setHighlightedCell(std::optional<QPoint> cell, bool scrollIntoView = false);
    // Returns the currently highlighted cell, if any.
    [[nodiscard]] std::optional<QPoint> highlightedCell() const noexcept;

    // Highlights a tile index (Tileset) or character index (Charset16x16),
    // converting it to grid coordinates and optionally scrolling it into view.
    void setHighlightedTileIndex(std::optional<int> tileIndex, bool scrollIntoView = true);

    // Enables or disables interactive left-drag Map Crop mode (right-click
    // clears the crop).
    void setCropModeEnabled(bool enabled);
    // Returns true when interactive Crop mode is active.
    [[nodiscard]] bool isCropModeEnabled() const noexcept;

    // Sets the active cell-coordinate crop rectangle programmatically without
    // emitting cropRectChanged().
    void setCropRect(std::optional<QRect> cropRect);
    // Returns the active cell-coordinate crop rectangle, if any.
    [[nodiscard]] std::optional<QRect> cropRect() const noexcept;
    // Clears the active crop rectangle and emits cropRectChanged(std::nullopt)
    // if previously set.
    void clearCropRect();

    // Renders (or returns the cached) 16x16 (128x128 px) Tab 1 character sheet
    // via DocumentImageRenderer::drawCharToImage(), preserving Bitmap per-cell
    // Screen RAM and Color RAM colors.
    //
    // Uses a single-pass 256-entry effective-char-to-tile lookup table in
    // Arbitrary FOREGROUND_COLOR_PER_TILE mode and caches the result across
    // hover and pan repaints until refreshContent(), mode, pen, revision, or
    // Palette::activePalette() changes.
    [[nodiscard]] QImage renderedCharsetImage() const;

    // Returns logical grid dimensions (cols, rows) for the current ViewMode and
    // bound State.
    [[nodiscard]] QSize gridDimensions() const noexcept;
    // Returns C64 pixel dimensions (cellW, cellH) of one logical cell.
    [[nodiscard]] QSize cellPixelSize() const noexcept;
    // Maps a widget-local coordinate to a valid logical cell, or
    // QPoint(-1, -1) outside content.
    [[nodiscard]] QPoint cellAtWidgetPos(const QPointF& widgetPos) const noexcept;
    // Maps a logical cell coordinate (col, row) to its widget-local center
    // point.
    [[nodiscard]] QPointF widgetCenterForCell(const QPoint& cell) const;

signals:
    // Emitted when Alt+wheel accumulates whole 120-unit notches while scrubbing
    // is enabled.
    void addressScrubStepped(int deltaSteps);
    // Emitted when the hovered cell changes (QPoint(-1, -1) on leave or desk
    // hover).
    void hoveredCellChanged(const QPoint& cell);
    // Emitted on left-click over a valid cell when Crop mode is disabled.
    void cellActivated(const QPoint& cell);
    // Emitted whenever interactive Crop dragging or right-click clearing
    // updates the crop rect.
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
    struct CharsetCacheKey {
        const State* state = nullptr;
        int paletteId = -1;
        State::CharacterMode characterMode = State::CHARACTER_MODE_HIRES;
        State::ForegroundColorMode foregroundMode = State::FOREGROUND_COLOR_GLOBAL;
        uint64_t tileTableRevision = 0U;
        std::array<uint8_t, State::PEN_MAX> pens { };

        [[nodiscard]] bool operator==(const CharsetCacheKey&) const = default;
    };

    struct CrtCacheKey {
        ViewMode viewMode = ViewMode::ScreenMap;
        int startCol = 0;
        int endCol = 0;
        int startRow = 0;
        int endRow = 0;
        int paletteId = -1;
        QSize regionPixelSize;
        bool crtEnabled = false;

        [[nodiscard]] bool operator==(const CrtCacheKey&) const = default;
    };

    void paintCharsetContent(QPainter& painter, const QRectF& exposedLogical);
    void paintGridContent(QPainter& painter, const QRectF& exposedLogical);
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

    bool _customMapActive = false;

    QPoint _lastHoveredCell { -1, -1 };
    std::optional<QPoint> _highlightedCell;

    bool _cropModeEnabled = false;
    bool _cropDragging = false;
    QPoint _cropAnchorCell { 0, 0 };
    std::optional<QRect> _cropRect;

    // Reusable scratch buffers matching MapWidget's allocation discipline.
    QImage _crtScratchBuffer;
    CrtCacheKey _crtCacheKey { };
    bool _crtCacheValid = false;
    QImage _zoomedOutScratchBuffer;
    QImage _tileScratchBuffer;
    QImage _tileMicroScratchBuffer;

    // Cached 128x128 Tab 1 charset sheet invalidated on refreshContent(),
    // state/mode changes, or global Palette::activePalette() changes so hover
    // and pan repaints do zero per-pixel re-rasterization.
    mutable QImage _cachedCharsetImage;
    mutable CharsetCacheKey _cachedCharsetKey { };
    mutable bool _charsetImageDirty = true;
};

#endif // VCHAR64_VICE_UI_VICEVIEWPORTCANVAS_H_
