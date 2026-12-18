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

#include "vice_ui/viceviewportcanvas.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <QColor>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QRgb>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QWheelEvent>
#include <QtGlobal>

#include "core/crtfilter.h"
#include "core/documentimagerenderer.h"
#include "core/tileatlascache.h"
#include "palette.h"
#include "preferences.h"
#include "state.h"

namespace {

constexpr int kCharsetGridCols = 16;
constexpr int kCharsetGridRows = 16;
constexpr int kCharsetCharCount = kCharsetGridCols * kCharsetGridRows;
constexpr int kCharPixelDimension = 8;
constexpr int kTilesetBaseCharCols = 32;

// Standard Qt wheel notch size (15 degrees = 120 eighth-degree units).
constexpr int kWheelStepDelta = 120;
// Suppress grid lines when cell spacing drops below 4 screen pixels.
constexpr qreal kMinGridSpacingScreenPx = 4.0;
// Maximum C64 pixel extent eligible for per-frame content-space PAL filtering.
constexpr int kMaxCrtRegionDimension = 2048;
// Minimum zoom magnification at which content-aligned CRT scanlines appear.
constexpr qreal kMinScanlineZoom = 2.0;
// Screen-space corner handle dimension (logical px) for the interactive Crop box.
constexpr qreal kCropHandleSizePx = 7.0;

// Resizes `buffer` only when its pixel dimensions or QImage::Format change.
// Returns true when `buffer` is valid and ready for writing.
[[nodiscard]] bool EnsureScratchBuffer(
    QImage& buffer,
    int pixel_width,
    int pixel_height,
    QImage::Format format)
{
    if (pixel_width <= 0 || pixel_height <= 0) {
        return false;
    }
    if (buffer.width() != pixel_width
        || buffer.height() != pixel_height
        || buffer.format() != format) {
        buffer = QImage(pixel_width, pixel_height, format);
    }
    return !buffer.isNull();
}

// Builds and returns a single-pass map from effective character index [0..255]
// to the lowest tile index referencing it (or -1 if unreferenced), avoiding
// O(256 * tiles * tileArea) rescans in Arbitrary layout +
// FOREGROUND_COLOR_PER_TILE mode.
[[nodiscard]] std::array<int, kCharsetCharCount> BuildFirstTileForEffectiveChar256(
    const State& state) noexcept
{
    std::array<int, kCharsetCharCount> first_tile;
    first_tile.fill(-1);

    const State::TileProperties tile_properties = state.getTileProperties();
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int max_tiles = std::max(1, state.maxTiles());

    for (int tile_index = 0; tile_index < max_tiles; ++tile_index) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int sub_char = state.getTileCharIndex(tile_index, sub_x, sub_y);
                if (sub_char < 0) {
                    continue;
                }
                const int effective_char = state.effectiveCharIndex(sub_char);
                if (effective_char >= 0 && effective_char < kCharsetCharCount
                    && first_tile[static_cast<size_t>(effective_char)] < 0) {
                    first_tile[static_cast<size_t>(effective_char)] = tile_index;
                }
            }
        }
    }
    return first_tile;
}

// Draws subtle horizontal phosphor scanlines aligned to every C64 raster line
// inside `[first_pixel_y, last_pixel_y)` across
// `[dest_left, dest_left + region_width)`.
void PaintContentScanlines(
    QPainter& painter,
    qreal dest_left,
    qreal region_width,
    int first_pixel_y,
    int last_pixel_y)
{
    painter.setPen(Qt::NoPen);
    const QColor scanline_color(0, 0, 0, 56);
    for (int pixel_y = first_pixel_y; pixel_y < last_pixel_y; ++pixel_y) {
        painter.fillRect(
            QRectF(dest_left, static_cast<qreal>(pixel_y) + 0.65, region_width, 0.35),
            scanline_color);
    }
}

} // namespace

ViceViewportCanvas::ViceViewportCanvas(QWidget* parent)
    : ViewportCanvas(parent)
{
    setAutoFitPreferred(true);
    setMinimumSize(160, 120);
    // Installed AFTER ViewportCanvas's base constructor installed ViewportNavigator,
    // so Qt's LIFO filter order runs ViceViewportCanvas::eventFilter() first and
    // lets Alt+wheel intercept scrubbing while plain wheel pans and Ctrl+wheel zooms.
    installEventFilter(this);
}

ViceViewportCanvas::~ViceViewportCanvas() = default;

void ViceViewportCanvas::setSource(const State* state, TileAtlasCache* atlas_cache)
{
    _state = state;
    _atlasCache = atlas_cache;
    if (_state == nullptr) {
        _cropDragging = false;
        _highlightedCell.reset();
        _cropRect.reset();
        updateHoveredCell(QPoint(-1, -1));
    }
    refreshContent();
}

const State* ViceViewportCanvas::sourceState() const noexcept
{
    return _state;
}

void ViceViewportCanvas::setViewMode(ViewMode mode)
{
    if (_viewMode == mode) {
        return;
    }
    _viewMode = mode;
    _crtCacheValid = false;
    _cropDragging = false;
    _highlightedCell.reset();
    if (_viewMode != ViewMode::WorldMap) {
        _cropRect.reset();
    }
    updateHoveredCell(QPoint(-1, -1));
    refreshContent();
}

ViceViewportCanvas::ViewMode ViceViewportCanvas::viewMode() const noexcept
{
    return _viewMode;
}

void ViceViewportCanvas::refreshContent()
{
    _charsetImageDirty = true;
    _crtCacheValid = false;
    if (_state != nullptr) {
        const QSize grid = gridDimensions();
        const QRect grid_bounds(QPoint(0, 0), grid);
        if (_highlightedCell.has_value() && !isValidGridCell(*_highlightedCell)) {
            _highlightedCell.reset();
        }
        if (_cropRect.has_value()) {
            const QRect clamped = _cropRect->normalized().intersected(grid_bounds);
            if (clamped.isEmpty()) {
                _cropRect.reset();
            } else {
                _cropRect = clamped;
            }
        }
    }

    const QSizeF next_size = contentSize();
    if (next_size != _lastContentSize) {
        _lastContentSize = next_size;
        notifyContentSizeChanged();
    } else {
        update();
    }
}

void ViceViewportCanvas::setAddressScrubEnabled(bool enabled)
{
    _addressScrubEnabled = enabled;
    if (!enabled) {
        _wheelAngleAccum = 0;
    }
}

bool ViceViewportCanvas::isAddressScrubEnabled() const noexcept
{
    return _addressScrubEnabled;
}

void ViceViewportCanvas::setGridVisible(bool visible)
{
    if (_displayGrid == visible) {
        return;
    }
    _displayGrid = visible;
    update();
}

bool ViceViewportCanvas::isGridVisible() const noexcept
{
    return _displayGrid;
}

void ViceViewportCanvas::setCrtPreviewEnabled(bool enabled)
{
    if (_displayCrtPreview == enabled) {
        return;
    }
    _displayCrtPreview = enabled;
    _crtCacheValid = false;
    update();
}

bool ViceViewportCanvas::isCrtPreviewEnabled() const noexcept
{
    return _displayCrtPreview;
}

void ViceViewportCanvas::setCustomMapActive(bool custom_map_active)
{
    if (_customMapActive == custom_map_active) {
        return;
    }
    _customMapActive = custom_map_active;
    update();
}

bool ViceViewportCanvas::isCustomMapActive() const noexcept
{
    return _customMapActive;
}

void ViceViewportCanvas::setHighlightedCell(std::optional<QPoint> cell, bool scroll_into_view)
{
    if (cell.has_value() && !isValidGridCell(*cell)) {
        cell.reset();
    }
    const bool changed = (_highlightedCell != cell);
    _highlightedCell = cell;

    if (scroll_into_view && _highlightedCell.has_value()) {
        ensureContentVisible(contentRectForCell(*_highlightedCell));
    }
    if (changed) {
        update();
    }
}

std::optional<QPoint> ViceViewportCanvas::highlightedCell() const noexcept
{
    return _highlightedCell;
}

void ViceViewportCanvas::setHighlightedTileIndex(std::optional<int> tile_index, bool scroll_into_view)
{
    if (!tile_index.has_value() || _state == nullptr || *tile_index < 0) {
        setHighlightedCell(std::nullopt, false);
        return;
    }

    if (_viewMode == ViewMode::Charset16x16) {
        if (*tile_index >= kCharsetCharCount) {
            setHighlightedCell(std::nullopt, false);
            return;
        }
        setHighlightedCell(
            QPoint(*tile_index % kCharsetGridCols, *tile_index / kCharsetGridCols),
            scroll_into_view);
        return;
    }

    if (_viewMode == ViewMode::Tileset) {
        const int max_tiles = std::max(1, _state->maxTiles());
        if (*tile_index >= max_tiles) {
            setHighlightedCell(std::nullopt, false);
            return;
        }
        const QSize grid = gridDimensions();
        const int cols = std::max(1, grid.width());
        setHighlightedCell(QPoint(*tile_index % cols, *tile_index / cols), scroll_into_view);
        return;
    }

    if (_viewMode == ViewMode::ScreenMap) {
        const QSize map_size = _state->getMapSize();
        const State::MapBuffer& map_buffer = _state->map();
        const int map_width = map_size.width();
        const int map_height = map_size.height();
        if (map_width <= 0 || map_height <= 0) {
            setHighlightedCell(std::nullopt, false);
            return;
        }
        if (_highlightedCell.has_value()
            && _highlightedCell->x() >= 0 && _highlightedCell->x() < map_width
            && _highlightedCell->y() >= 0 && _highlightedCell->y() < map_height) {
            const size_t current_offset = static_cast<size_t>(_highlightedCell->y())
                    * static_cast<size_t>(map_width)
                + static_cast<size_t>(_highlightedCell->x());
            if (current_offset < map_buffer.size()
                && static_cast<int>(map_buffer[current_offset]) == *tile_index) {
                setHighlightedCell(_highlightedCell, scroll_into_view);
                return;
            }
        }
        const size_t total_cells = std::min(
            map_buffer.size(),
            static_cast<size_t>(map_width) * static_cast<size_t>(map_height));
        for (size_t offset = 0U; offset < total_cells; ++offset) {
            if (static_cast<int>(map_buffer[offset]) == *tile_index) {
                const int cell_x = static_cast<int>(offset % static_cast<size_t>(map_width));
                const int cell_y = static_cast<int>(offset / static_cast<size_t>(map_width));
                setHighlightedCell(QPoint(cell_x, cell_y), scroll_into_view);
                return;
            }
        }
        setHighlightedCell(std::nullopt, false);
        return;
    }

    setHighlightedCell(std::nullopt, false);
}

void ViceViewportCanvas::setCropModeEnabled(bool enabled)
{
    if (_cropModeEnabled == enabled) {
        return;
    }
    _cropModeEnabled = enabled;
    _cropDragging = false;
    setCursor(_cropModeEnabled ? Qt::CrossCursor : Qt::ArrowCursor);
    update();
}

bool ViceViewportCanvas::isCropModeEnabled() const noexcept
{
    return _cropModeEnabled;
}

void ViceViewportCanvas::setCropRect(std::optional<QRect> crop_rect)
{
    std::optional<QRect> sanitized;
    if (crop_rect.has_value()) {
        const QRect normalized = crop_rect->normalized();
        if (!normalized.isEmpty()) {
            if (_state != nullptr) {
                const QRect clamped = normalized.intersected(QRect(QPoint(0, 0), gridDimensions()));
                if (!clamped.isEmpty()) {
                    sanitized = clamped;
                }
            } else {
                sanitized = normalized;
            }
        }
    }

    if (_cropRect == sanitized) {
        return;
    }
    _cropRect = sanitized;
    update();
}

std::optional<QRect> ViceViewportCanvas::cropRect() const noexcept
{
    return _cropRect;
}

void ViceViewportCanvas::clearCropRect()
{
    _cropDragging = false;
    if (!_cropRect.has_value()) {
        return;
    }
    _cropRect.reset();
    emit cropRectChanged(std::nullopt);
    update();
}

QImage ViceViewportCanvas::renderedCharsetImage() const
{
    if (_state == nullptr) {
        _cachedCharsetImage = QImage { };
        _charsetImageDirty = true;
        return QImage { };
    }

    CharsetCacheKey current_key;
    current_key.state = _state;
    current_key.paletteId = Palette::activePalette();
    current_key.characterMode = _state->characterMode();
    current_key.foregroundMode = _state->getForegroundColorMode();
    current_key.tileTableRevision = _state->tileTableRevision();
    for (int pen = 0; pen < State::PEN_MAX; ++pen) {
        current_key.pens[static_cast<size_t>(pen)] = static_cast<uint8_t>(_state->getGlobalColorForPen(pen) & 0x0F);
    }

    // Return the cached 128x128 sheet whenever state pointer, global palette,
    // display/foreground modes, tile table revision, and pens are unchanged so
    // mouse-move hover highlights perform zero per-pixel re-rasterization.
    if (!_charsetImageDirty && !_cachedCharsetImage.isNull() && (_cachedCharsetKey == current_key)) {
        return _cachedCharsetImage;
    }

    QImage image(
        kCharsetGridCols * kCharPixelDimension,
        kCharsetGridRows * kCharPixelDimension,
        QImage::Format_ARGB32);
    image.fill(Palette::getColor(_state->getGlobalColorForPen(State::PEN_BACKGROUND)));

    const bool is_bitmap = _state->isBitmapMode();
    const bool is_per_tile = (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE);
    const bool needs_arbitrary_lookup = !is_bitmap && is_per_tile && _state->isArbitraryTileLayout();
    // Precompute a single-pass 256-entry char -> first tile map in Arbitrary
    // PER_TILE mode so large tilesets (e.g. 1,024 8x8/16x16 tiles) avoid
    // calling State::getTileIndexFromCharIndex() linearly 256 times per build.
    const std::array<int, kCharsetCharCount> first_tile_for_char = needs_arbitrary_lookup
        ? BuildFirstTileForEffectiveChar256(*_state)
        : std::array<int, kCharsetCharCount> { };
    const int active_char_limit = std::max(1, _state->activeCharCount()) - 1;
    const State::TileColorsBuffer& tile_colors = _state->tileColors();

    for (int char_index = 0; char_index < kCharsetCharCount; ++char_index) {
        const int col = char_index % kCharsetGridCols;
        const int row = char_index / kCharsetGridCols;
        if (is_bitmap) {
            const int forced_foreground = (static_cast<size_t>(char_index) < tile_colors.size())
                ? static_cast<int>(tile_colors[static_cast<size_t>(char_index)] & 0x0FU)
                : static_cast<int>(State::TILE_COLORS_DEFAULT);
            const int forced_screen = static_cast<int>(_state->getScreenColorForTile(char_index));
            DocumentImageRenderer::drawCharToImage(
                *_state,
                image,
                col * kCharPixelDimension,
                row * kCharPixelDimension,
                char_index,
                char_index,
                false,
                forced_foreground,
                forced_screen);
        } else {
            int tile_index = 0;
            if (needs_arbitrary_lookup) {
                const int effective_char = _state->effectiveCharIndex(std::clamp(char_index, 0, active_char_limit));
                if (effective_char >= 0 && effective_char < kCharsetCharCount
                    && first_tile_for_char[static_cast<size_t>(effective_char)] >= 0) {
                    tile_index = first_tile_for_char[static_cast<size_t>(effective_char)];
                }
            } else if (is_per_tile) {
                tile_index = _state->getTileIndexFromCharIndex(char_index);
            }
            DocumentImageRenderer::drawCharToImage(
                *_state,
                image,
                col * kCharPixelDimension,
                row * kCharPixelDimension,
                char_index,
                tile_index,
                false);
        }
    }

    _cachedCharsetImage = image;
    _cachedCharsetKey = current_key;
    _charsetImageDirty = false;
    return _cachedCharsetImage;
}

QSize ViceViewportCanvas::gridDimensions() const noexcept
{
    if (_state == nullptr) {
        return QSize(0, 0);
    }

    if (_viewMode == ViewMode::Charset16x16) {
        return QSize(kCharsetGridCols, kCharsetGridRows);
    }

    if (_viewMode == ViewMode::Tileset) {
        const State::TileProperties tile_properties = _state->getTileProperties();
        const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
        const int max_tiles = std::max(1, _state->maxTiles());
        const int tile_columns = std::max(1, kTilesetBaseCharCols / tile_width);
        const int tile_rows = std::max(1, (max_tiles + tile_columns - 1) / tile_columns);
        return QSize(tile_columns, tile_rows);
    }

    const QSize map_size = _state->getMapSize();
    return QSize(std::max(1, map_size.width()), std::max(1, map_size.height()));
}

QSize ViceViewportCanvas::cellPixelSize() const noexcept
{
    if (_state == nullptr || _viewMode == ViewMode::Charset16x16) {
        return QSize(kCharPixelDimension, kCharPixelDimension);
    }

    const State::TileProperties tile_properties = _state->getTileProperties();
    const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    return QSize(tile_width * kCharPixelDimension, tile_height * kCharPixelDimension);
}

QPoint ViceViewportCanvas::cellAtWidgetPos(const QPointF& widget_pos) const noexcept
{
    if (_state == nullptr || !isInsideContent(widget_pos)) {
        return QPoint(-1, -1);
    }

    const QSize cell_pixel_size = cellPixelSize();
    if (cell_pixel_size.width() <= 0 || cell_pixel_size.height() <= 0) {
        return QPoint(-1, -1);
    }

    const QPointF content_point = contentPointAt(widget_pos);
    const QPoint candidate(
        static_cast<int>(std::floor(content_point.x() / static_cast<qreal>(cell_pixel_size.width()))),
        static_cast<int>(std::floor(content_point.y() / static_cast<qreal>(cell_pixel_size.height()))));
    if (!isValidGridCell(candidate)) {
        return QPoint(-1, -1);
    }
    return candidate;
}

QPointF ViceViewportCanvas::widgetCenterForCell(const QPoint& cell) const
{
    return contentRectToScreen(contentRectForCell(cell)).center();
}

QSizeF ViceViewportCanvas::contentSize() const
{
    if (_state == nullptr) {
        return QSizeF();
    }
    const QSize grid = gridDimensions();
    const QSize cell_pixel_size = cellPixelSize();
    return QSizeF(
        static_cast<qreal>(grid.width() * cell_pixel_size.width()),
        static_cast<qreal>(grid.height() * cell_pixel_size.height()));
}

bool ViceViewportCanvas::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != this || event == nullptr || event->type() != QEvent::Wheel) {
        return ViewportCanvas::eventFilter(watched, event);
    }

    auto* const wheel_event = static_cast<QWheelEvent*>(event);
    const Qt::KeyboardModifiers modifiers = wheel_event->modifiers();
    const bool is_alt_scrub = _addressScrubEnabled
        && ((modifiers & Qt::AltModifier) != 0)
        && ((modifiers & Qt::ControlModifier) == 0);
    if (!is_alt_scrub) {
        // Plain wheel pans and Control+wheel zooms via ViewportNavigator.
        return ViewportCanvas::eventFilter(watched, event);
    }

    // Fall back from angleDelta.y -> angleDelta.x -> pixelDelta.y -> pixelDelta.x
    // to handle macOS Option+wheel horizontal axis swapping and trackpad deltas.
    int delta = wheel_event->angleDelta().y();
    if (delta == 0) {
        delta = wheel_event->angleDelta().x();
    }
    if (delta == 0) {
        delta = wheel_event->pixelDelta().y();
    }
    if (delta == 0) {
        delta = wheel_event->pixelDelta().x();
    }

    if (delta != 0) {
        _wheelAngleAccum += delta;
        const int steps = _wheelAngleAccum / kWheelStepDelta;
        if (steps != 0) {
            _wheelAngleAccum -= steps * kWheelStepDelta;
            emit addressScrubStepped(steps);
        }
    }

    if (wheel_event->phase() == Qt::ScrollEnd) {
        _wheelAngleAccum = 0;
    }

    wheel_event->accept();
    return true;
}

void ViceViewportCanvas::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);
    paintBackdrop(painter, event->rect());

    if (_state == nullptr) {
        return;
    }

    const QSizeF content_bounds = contentSize();
    if (content_bounds.isEmpty()) {
        return;
    }

    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    const QRectF exposed_logical = beginContentPaint(painter, event->rect());

    if (_viewMode == ViewMode::Charset16x16) {
        paintCharsetContent(painter, exposed_logical);
    } else {
        paintGridContent(painter, exposed_logical);
    }

    if (_displayGrid) {
        const QSize grid = gridDimensions();
        const QSize cell_pixel_size = cellPixelSize();
        const int start_col = std::clamp(
            static_cast<int>(std::floor(exposed_logical.left() / static_cast<qreal>(cell_pixel_size.width()))),
            0,
            grid.width());
        const int end_col = std::clamp(
            static_cast<int>(std::ceil(exposed_logical.right() / static_cast<qreal>(cell_pixel_size.width()))),
            0,
            grid.width());
        const int start_row = std::clamp(
            static_cast<int>(std::floor(exposed_logical.top() / static_cast<qreal>(cell_pixel_size.height()))),
            0,
            grid.height());
        const int end_row = std::clamp(
            static_cast<int>(std::ceil(exposed_logical.bottom() / static_cast<qreal>(cell_pixel_size.height()))),
            0,
            grid.height());
        paintGridLines(painter, start_col, end_col, start_row, end_row);
    }

    paintCellHighlights(painter);
    painter.restore();

    // Paint crop dimming, corner handles, and WxH readout in screen space so
    // stroke thickness and typography stay crisp at any magnification.
    paintCropOverlay(painter);
}

void ViceViewportCanvas::mousePressEvent(QMouseEvent* event)
{
    if (_state == nullptr) {
        ViewportCanvas::mousePressEvent(event);
        return;
    }

    if (event->button() == Qt::RightButton && (_cropModeEnabled || _cropRect.has_value())) {
        clearCropRect();
        event->accept();
        return;
    }

    if (event->button() != Qt::LeftButton) {
        ViewportCanvas::mousePressEvent(event);
        return;
    }

    const QPoint clicked_cell = cellAtWidgetPos(event->position());
    if (clicked_cell.x() < 0 || clicked_cell.y() < 0) {
        ViewportCanvas::mousePressEvent(event);
        return;
    }

    if (_cropModeEnabled) {
        _cropDragging = true;
        _cropAnchorCell = clicked_cell;
        const QRect next_crop(clicked_cell, QSize(1, 1));
        if (_cropRect != next_crop) {
            _cropRect = next_crop;
            emit cropRectChanged(_cropRect);
        }
        update();
        event->accept();
        return;
    }

    emit cellActivated(clicked_cell);
    event->accept();
}

void ViceViewportCanvas::mouseMoveEvent(QMouseEvent* event)
{
    updateHoveredCell(cellAtWidgetPos(event->position()));

    if (_cropModeEnabled && _cropDragging && _state != nullptr) {
        if ((event->buttons() & Qt::LeftButton) == 0) {
            _cropDragging = false;
            update();
            ViewportCanvas::mouseMoveEvent(event);
            return;
        }
        const QPoint target_cell = clampedCellAtWidgetPos(event->position());
        const QRect next_crop = buildCropRectFromAnchor(target_cell);
        if (_cropRect != next_crop) {
            _cropRect = next_crop;
            emit cropRectChanged(_cropRect);
            update();
        }
        event->accept();
        return;
    }

    ViewportCanvas::mouseMoveEvent(event);
}

void ViceViewportCanvas::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && _cropDragging) {
        _cropDragging = false;
        update();
        event->accept();
        return;
    }
    ViewportCanvas::mouseReleaseEvent(event);
}

void ViceViewportCanvas::leaveEvent(QEvent* event)
{
    updateHoveredCell(QPoint(-1, -1));
    ViewportCanvas::leaveEvent(event);
}

void ViceViewportCanvas::paintCharsetContent(QPainter& painter, const QRectF& exposed_logical)
{
    const bool was_charset_dirty = _charsetImageDirty;
    const CharsetCacheKey previous_charset_key = _cachedCharsetKey;
    const QImage charset_image = renderedCharsetImage();
    if (charset_image.isNull()) {
        return;
    }
    if (was_charset_dirty || (_cachedCharsetKey != previous_charset_key)) {
        _crtCacheValid = false;
    }

    const QRectF content_rect(0.0, 0.0, static_cast<qreal>(charset_image.width()), static_cast<qreal>(charset_image.height()));
    if (!exposed_logical.intersects(content_rect)) {
        return;
    }

    if (_displayCrtPreview) {
        const QSize region_pixel_size = charset_image.size();
        const CrtCacheKey crt_key {
            _viewMode,
            0,
            kCharsetGridCols,
            0,
            kCharsetGridRows,
            Palette::activePalette(),
            region_pixel_size,
            _displayCrtPreview,
        };
        bool crt_ready = _crtCacheValid
            && (_crtCacheKey == crt_key)
            && (_crtScratchBuffer.size() == region_pixel_size)
            && (_crtScratchBuffer.format() == QImage::Format_ARGB32);

        if (!crt_ready) {
            if (EnsureScratchBuffer(
                    _crtScratchBuffer,
                    region_pixel_size.width(),
                    region_pixel_size.height(),
                    QImage::Format_ARGB32)) {
                QPainter crt_painter(&_crtScratchBuffer);
                crt_painter.setCompositionMode(QPainter::CompositionMode_Source);
                crt_painter.drawImage(0, 0, charset_image);
                crt_painter.end();

                vchar64::CrtFilterOptions crt_options;
                crt_options.enabled = true;
                crt_options.palChromaBleed = true;
                crt_options.scanlines = false;
                vchar64::ApplyCrtPalEffectInPlace(_crtScratchBuffer, crt_options);
                _crtCacheKey = crt_key;
                _crtCacheValid = true;
                crt_ready = true;
            } else {
                _crtCacheValid = false;
            }
        }

        painter.drawImage(content_rect, crt_ready ? _crtScratchBuffer : charset_image);
        if (zoomFactor() >= kMinScanlineZoom) {
            PaintContentScanlines(painter, 0.0, content_rect.width(), 0, charset_image.height());
        }
        return;
    }

    painter.drawImage(content_rect, charset_image);
}

void ViceViewportCanvas::paintGridContent(QPainter& painter, const QRectF& exposed_logical)
{
    const QSize grid = gridDimensions();
    const QSize cell_pixel_size = cellPixelSize();
    const int tile_pixel_width = cell_pixel_size.width();
    const int tile_pixel_height = cell_pixel_size.height();
    const int tile_width = std::max(1, tile_pixel_width / kCharPixelDimension);
    const int tile_height = std::max(1, tile_pixel_height / kCharPixelDimension);

    const bool is_tileset = (_viewMode == ViewMode::Tileset);
    const int max_tiles = std::max(1, _state->maxTiles());

    const bool use_per_char_colors = !is_tileset
        && (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
    const bool use_bitmap_per_char = _state->isBitmapMode() && use_per_char_colors;
    bool use_direct_viewport = (_atlasCache == nullptr)
        || use_bitmap_per_char
        || !TileAtlasCache::canCacheAtlas(*_state, use_per_char_colors);
    if (!use_direct_viewport) {
        _atlasCache->sync(*_state);
        if (_atlasCache->atlasImage().isNull()) {
            use_direct_viewport = true;
        }
    }

    const int start_col = std::clamp(
        static_cast<int>(std::floor(exposed_logical.left() / static_cast<qreal>(tile_pixel_width))),
        0,
        grid.width());
    const int end_col = std::clamp(
        static_cast<int>(std::ceil(exposed_logical.right() / static_cast<qreal>(tile_pixel_width))),
        0,
        grid.width());
    const int start_row = std::clamp(
        static_cast<int>(std::floor(exposed_logical.top() / static_cast<qreal>(tile_pixel_height))),
        0,
        grid.height());
    const int end_row = std::clamp(
        static_cast<int>(std::ceil(exposed_logical.bottom() / static_cast<qreal>(tile_pixel_height))),
        0,
        grid.height());
    if (start_col >= end_col || start_row >= end_row) {
        return;
    }

    const QColor background_color = Palette::getColor(_state->getGlobalColorForPen(State::PEN_BACKGROUND));
    const QRgb background_rgba = background_color.rgba();
    const QRgb background_rgb = background_color.rgb();

    if (is_tileset) {
        // Fill trailing unused cells in an incomplete last tileset row cleanly.
        painter.fillRect(
            QRectF(
                static_cast<qreal>(start_col * tile_pixel_width),
                static_cast<qreal>(start_row * tile_pixel_height),
                static_cast<qreal>((end_col - start_col) * tile_pixel_width),
                static_cast<qreal>((end_row - start_row) * tile_pixel_height)),
            background_color);
    }

    const qreal zoom = zoomFactor();
    const bool use_zoomed_out_sampler = (static_cast<qreal>(tile_pixel_width) * zoom <= 1.0)
        || (static_cast<qreal>(tile_pixel_height) * zoom <= 1.0);
    const bool use_micro_thumbnail = (static_cast<qreal>(kCharPixelDimension) * zoom <= 1.0);
    const int crt_region_width = (end_col - start_col) * tile_pixel_width;
    const int crt_region_height = (end_row - start_row) * tile_pixel_height;
    const bool use_crt_path = _displayCrtPreview
        && !use_zoomed_out_sampler
        && crt_region_width > 0 && crt_region_width <= kMaxCrtRegionDimension
        && crt_region_height > 0 && crt_region_height <= kMaxCrtRegionDimension;

    const auto resolve_cell_tile = [this, is_tileset, grid_cols = grid.width(), max_tiles](const QPoint& cell) -> int {
        if (is_tileset) {
            const int tile_index = cell.y() * grid_cols + cell.x();
            return (tile_index >= 0 && tile_index < max_tiles) ? tile_index : -1;
        }
        return _state->getTileIndexFromMap(cell);
    };

    // Allocate _crtScratchBuffer as straight Format_ARGB32 (not premultiplied)
    // and cap the region at kMaxCrtRegionDimension (2048x2048 C64 px) so
    // ApplyCrtPalEffectInPlace() filters directly with zero copy, and cache the
    // filtered image across hover and crop-box repaints. Scanlines stay disabled
    // inside the PAL filter and are painted directly in content space at
    // zoom >= kMinScanlineZoom (2.0) to avoid moire aliasing.
    if (use_crt_path) {
        const QSize region_pixel_size(crt_region_width, crt_region_height);
        const CrtCacheKey crt_key {
            _viewMode,
            start_col,
            end_col,
            start_row,
            end_row,
            Palette::activePalette(),
            region_pixel_size,
            _displayCrtPreview,
        };
        const bool atlas_changed = !use_direct_viewport && (_atlasCache->lastSyncedTileCount() > 0);
        bool crt_ready = _crtCacheValid
            && !atlas_changed
            && (_crtCacheKey == crt_key)
            && (_crtScratchBuffer.size() == region_pixel_size)
            && (_crtScratchBuffer.format() == QImage::Format_ARGB32);

        if (!crt_ready) {
            if (EnsureScratchBuffer(_crtScratchBuffer, crt_region_width, crt_region_height, QImage::Format_ARGB32)) {
                if (is_tileset) {
                    _crtScratchBuffer.fill(background_rgba);
                }
                if (use_direct_viewport) {
                    for (int row = start_row; row < end_row; ++row) {
                        for (int col = start_col; col < end_col; ++col) {
                            const QPoint cell(col, row);
                            const int tile_index = resolve_cell_tile(cell);
                            if (tile_index < 0) {
                                continue;
                            }
                            const int forced_foreground = use_per_char_colors ? _state->getColorFromMap(cell) : -1;
                            const int forced_screen = (use_per_char_colors && _state->isBitmapMode())
                                ? _state->getScreenColorFromMap(cell)
                                : -1;
                            DocumentImageRenderer::drawTileToImage(
                                *_state,
                                _crtScratchBuffer,
                                (col - start_col) * tile_pixel_width,
                                (row - start_row) * tile_pixel_height,
                                tile_index,
                                tile_width,
                                tile_height,
                                false,
                                forced_foreground,
                                forced_screen);
                        }
                    }
                } else {
                    QPainter crt_painter(&_crtScratchBuffer);
                    const QImage& base_atlas = _atlasCache->atlasImage();
                    std::array<const QImage*, 16> color_atlases { };
                    for (int row = start_row; row < end_row; ++row) {
                        for (int col = start_col; col < end_col; ++col) {
                            const QPoint cell(col, row);
                            const int tile_index = resolve_cell_tile(cell);
                            if (tile_index < 0) {
                                continue;
                            }
                            const QImage* atlas = &base_atlas;
                            if (use_per_char_colors) {
                                const size_t color_index = static_cast<size_t>(
                                    static_cast<unsigned int>(_state->getColorFromMap(cell)) & 0x0FU);
                                if (color_atlases[color_index] == nullptr) {
                                    color_atlases[color_index] = &_atlasCache->atlasImageForColor(
                                        *_state,
                                        static_cast<int>(color_index));
                                }
                                atlas = color_atlases[color_index];
                            }
                            if (atlas != nullptr && !atlas->isNull()) {
                                crt_painter.drawImage(
                                    QRect(
                                        (col - start_col) * tile_pixel_width,
                                        (row - start_row) * tile_pixel_height,
                                        tile_pixel_width,
                                        tile_pixel_height),
                                    *atlas,
                                    _atlasCache->sourceRectForTile(tile_index));
                            }
                        }
                    }
                    crt_painter.end();
                }

                vchar64::CrtFilterOptions crt_options;
                crt_options.enabled = true;
                crt_options.palChromaBleed = true;
                crt_options.scanlines = false;
                vchar64::ApplyCrtPalEffectInPlace(_crtScratchBuffer, crt_options);
                _crtCacheKey = crt_key;
                _crtCacheValid = true;
                crt_ready = true;
            } else {
                _crtCacheValid = false;
            }
        }

        if (crt_ready) {
            const qreal dest_left = static_cast<qreal>(start_col * tile_pixel_width);
            const qreal dest_top = static_cast<qreal>(start_row * tile_pixel_height);
            painter.drawImage(
                QRectF(dest_left, dest_top, static_cast<qreal>(crt_region_width), static_cast<qreal>(crt_region_height)),
                _crtScratchBuffer);

            if (zoom >= kMinScanlineZoom) {
                PaintContentScanlines(
                    painter,
                    dest_left,
                    static_cast<qreal>(crt_region_width),
                    start_row * tile_pixel_height,
                    end_row * tile_pixel_height);
            }
            return;
        }
    }

    if (use_zoomed_out_sampler) {
        const int visible_cols = end_col - start_col;
        const int visible_rows = end_row - start_row;
        const qreal region_left = static_cast<qreal>(start_col * tile_pixel_width);
        const qreal region_top = static_cast<qreal>(start_row * tile_pixel_height);
        const qreal region_width = static_cast<qreal>(visible_cols * tile_pixel_width);
        const qreal region_height = static_cast<qreal>(visible_rows * tile_pixel_height);
        const int sample_width = std::clamp(
            static_cast<int>(std::ceil(region_width * zoom)),
            1,
            std::max(1, width()));
        const int sample_height = std::clamp(
            static_cast<int>(std::ceil(region_height * zoom)),
            1,
            std::max(1, height()));

        if (EnsureScratchBuffer(_zoomedOutScratchBuffer, sample_width, sample_height, QImage::Format_ARGB32_Premultiplied)) {
            for (int sample_y = 0; sample_y < sample_height; ++sample_y) {
                const int row = std::clamp(
                    start_row + ((sample_y * visible_rows) / sample_height),
                    0,
                    grid.height() - 1);
                QRgb* const scanline = static_cast<QRgb*>(
                    static_cast<void*>(_zoomedOutScratchBuffer.scanLine(sample_y)));
                for (int sample_x = 0; sample_x < sample_width; ++sample_x) {
                    const int col = std::clamp(
                        start_col + ((sample_x * visible_cols) / sample_width),
                        0,
                        grid.width() - 1);
                    const QPoint cell(col, row);
                    const int tile_index = resolve_cell_tile(cell);
                    if (tile_index < 0) {
                        scanline[sample_x] = background_rgb;
                    } else {
                        scanline[sample_x] = DocumentImageRenderer::sampleTileCenterPixel(
                            *_state,
                            tile_index,
                            cell,
                            use_per_char_colors,
                            background_rgb);
                    }
                }
            }
            painter.drawImage(
                QRectF(region_left, region_top, region_width, region_height),
                _zoomedOutScratchBuffer);
        }
        return;
    }

    if (use_direct_viewport) {
        QImage& scratch_buffer = use_micro_thumbnail ? _tileMicroScratchBuffer : _tileScratchBuffer;
        const int scratch_width = use_micro_thumbnail ? tile_width : tile_pixel_width;
        const int scratch_height = use_micro_thumbnail ? tile_height : tile_pixel_height;
        if (!EnsureScratchBuffer(scratch_buffer, scratch_width, scratch_height, QImage::Format_ARGB32_Premultiplied)) {
            return;
        }

        const bool is_bitmap_mode = _state->isBitmapMode();
        bool has_cached_cell = false;
        int cached_tile_index = -1;
        int cached_forced_foreground = -1;
        int cached_forced_screen = -1;

        for (int row = start_row; row < end_row; ++row) {
            const qreal dest_y = static_cast<qreal>(row * tile_pixel_height);
            for (int col = start_col; col < end_col; ++col) {
                const QPoint cell(col, row);
                const int tile_index = resolve_cell_tile(cell);
                if (tile_index < 0) {
                    continue;
                }
                const int forced_foreground = use_per_char_colors ? _state->getColorFromMap(cell) : -1;
                const int forced_screen = (use_per_char_colors && is_bitmap_mode)
                    ? _state->getScreenColorFromMap(cell)
                    : -1;
                if (!has_cached_cell
                    || tile_index != cached_tile_index
                    || forced_foreground != cached_forced_foreground
                    || forced_screen != cached_forced_screen) {
                    if (use_micro_thumbnail) {
                        DocumentImageRenderer::rasterizeTileMicroThumbnail(
                            *_state,
                            scratch_buffer,
                            tile_index,
                            tile_width,
                            tile_height,
                            forced_foreground,
                            forced_screen,
                            background_rgba);
                    } else {
                        DocumentImageRenderer::drawTileToImage(
                            *_state,
                            scratch_buffer,
                            0,
                            0,
                            tile_index,
                            tile_width,
                            tile_height,
                            false,
                            forced_foreground,
                            forced_screen);
                    }
                    has_cached_cell = true;
                    cached_tile_index = tile_index;
                    cached_forced_foreground = forced_foreground;
                    cached_forced_screen = forced_screen;
                }
                painter.drawImage(
                    QRectF(
                        static_cast<qreal>(col * tile_pixel_width),
                        dest_y,
                        static_cast<qreal>(tile_pixel_width),
                        static_cast<qreal>(tile_pixel_height)),
                    scratch_buffer);
            }
        }
        return;
    }

    const QImage& base_atlas = _atlasCache->atlasImage();
    std::array<const QImage*, 16> color_atlases { };
    for (int row = start_row; row < end_row; ++row) {
        const qreal dest_y = static_cast<qreal>(row * tile_pixel_height);
        for (int col = start_col; col < end_col; ++col) {
            const QPoint cell(col, row);
            const int tile_index = resolve_cell_tile(cell);
            if (tile_index < 0) {
                continue;
            }
            const QImage* atlas = &base_atlas;
            if (use_per_char_colors) {
                const size_t color_index = static_cast<size_t>(
                    static_cast<unsigned int>(_state->getColorFromMap(cell)) & 0x0FU);
                if (color_atlases[color_index] == nullptr) {
                    color_atlases[color_index] = &_atlasCache->atlasImageForColor(
                        *_state,
                        static_cast<int>(color_index));
                }
                atlas = color_atlases[color_index];
            }
            if (atlas != nullptr && !atlas->isNull()) {
                painter.drawImage(
                    QRectF(
                        static_cast<qreal>(col * tile_pixel_width),
                        dest_y,
                        static_cast<qreal>(tile_pixel_width),
                        static_cast<qreal>(tile_pixel_height)),
                    *atlas,
                    _atlasCache->sourceRectForTile(tile_index));
            }
        }
    }
}

void ViceViewportCanvas::paintGridLines(
    QPainter& painter,
    int start_col,
    int end_col,
    int start_row,
    int end_row) const
{
    if (start_col >= end_col || start_row >= end_row) {
        return;
    }
    const QSize cell_pixel_size = cellPixelSize();
    const qreal zoom = zoomFactor();
    const bool draw_vertical_grid = (static_cast<qreal>(cell_pixel_size.width()) * zoom) >= kMinGridSpacingScreenPx;
    const bool draw_horizontal_grid = (static_cast<qreal>(cell_pixel_size.height()) * zoom) >= kMinGridSpacingScreenPx;
    if (!draw_vertical_grid && !draw_horizontal_grid) {
        return;
    }

    QPen grid_pen(Preferences::getInstance().getGridColor());
    grid_pen.setStyle(Qt::DashLine);
    grid_pen.setCosmetic(true);
    painter.setPen(grid_pen);
    painter.setBrush(Qt::NoBrush);

    const qreal left_x = static_cast<qreal>(start_col * cell_pixel_size.width());
    const qreal right_x = static_cast<qreal>(end_col * cell_pixel_size.width());
    const qreal top_y = static_cast<qreal>(start_row * cell_pixel_size.height());
    const qreal bottom_y = static_cast<qreal>(end_row * cell_pixel_size.height());

    if (draw_vertical_grid) {
        for (int col = start_col; col <= end_col; ++col) {
            const qreal line_x = static_cast<qreal>(col * cell_pixel_size.width());
            painter.drawLine(QPointF(line_x, top_y), QPointF(line_x, bottom_y));
        }
    }
    if (draw_horizontal_grid) {
        for (int row = start_row; row <= end_row; ++row) {
            const qreal line_y = static_cast<qreal>(row * cell_pixel_size.height());
            painter.drawLine(QPointF(left_x, line_y), QPointF(right_x, line_y));
        }
    }
}

void ViceViewportCanvas::paintCellHighlights(QPainter& painter) const
{
    if (_highlightedCell.has_value() && isValidGridCell(*_highlightedCell)) {
        const QRectF highlight_rect = contentRectForCell(*_highlightedCell);
        QPen highlight_pen(QColor(255, 202, 58, 255));
        highlight_pen.setWidthF(2.0);
        highlight_pen.setCosmetic(true);
        painter.setPen(highlight_pen);
        painter.setBrush(QColor(255, 202, 58, 48));
        painter.drawRect(highlight_rect);
    }

    if (!_cropDragging && _lastHoveredCell.x() >= 0 && isValidGridCell(_lastHoveredCell)) {
        const QRectF hover_rect = contentRectForCell(_lastHoveredCell);
        QPen hover_pen(QColor(255, 255, 255, 190));
        hover_pen.setWidthF(1.0);
        hover_pen.setCosmetic(true);
        painter.setPen(hover_pen);
        painter.setBrush(QColor(255, 255, 255, 24));
        painter.drawRect(hover_rect);
    }
}

void ViceViewportCanvas::paintCropOverlay(QPainter& painter) const
{
    if (!_cropRect.has_value() || _cropRect->isEmpty() || _state == nullptr) {
        return;
    }

    const QSizeF content_bounds = contentSize();
    const QSize cell_pixel_size = cellPixelSize();
    const QRect crop = _cropRect->normalized();
    const QRectF crop_content(
        static_cast<qreal>(crop.x() * cell_pixel_size.width()),
        static_cast<qreal>(crop.y() * cell_pixel_size.height()),
        static_cast<qreal>(crop.width() * cell_pixel_size.width()),
        static_cast<qreal>(crop.height() * cell_pixel_size.height()));

    const QRectF artboard_screen = contentRectToScreen(QRectF(QPointF(0.0, 0.0), content_bounds));
    const QRectF crop_screen = contentRectToScreen(crop_content);

    painter.save();
    painter.setPen(Qt::NoPen);
    const QColor dim_color(0, 0, 0, 128);

    // Dim the four strips surrounding the crop region inside the artboard.
    if (crop_screen.top() > artboard_screen.top()) {
        painter.fillRect(QRectF(
                             artboard_screen.left(),
                             artboard_screen.top(),
                             artboard_screen.width(),
                             crop_screen.top() - artboard_screen.top()),
            dim_color);
    }
    if (crop_screen.bottom() < artboard_screen.bottom()) {
        painter.fillRect(QRectF(
                             artboard_screen.left(),
                             crop_screen.bottom(),
                             artboard_screen.width(),
                             artboard_screen.bottom() - crop_screen.bottom()),
            dim_color);
    }
    if (crop_screen.left() > artboard_screen.left()) {
        painter.fillRect(QRectF(
                             artboard_screen.left(),
                             crop_screen.top(),
                             crop_screen.left() - artboard_screen.left(),
                             crop_screen.height()),
            dim_color);
    }
    if (crop_screen.right() < artboard_screen.right()) {
        painter.fillRect(QRectF(
                             crop_screen.right(),
                             crop_screen.top(),
                             artboard_screen.right() - crop_screen.right(),
                             crop_screen.height()),
            dim_color);
    }

    QPen crop_pen(QColor(76, 201, 240, 255));
    crop_pen.setWidthF(2.0);
    painter.setPen(crop_pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(crop_screen);

    // Draw crisp corner handles.
    const qreal half_handle = kCropHandleSizePx * 0.5;
    const std::array<QPointF, 4> corners {
        crop_screen.topLeft(),
        crop_screen.topRight(),
        crop_screen.bottomLeft(),
        crop_screen.bottomRight(),
    };
    painter.setPen(QColor(18, 22, 28, 230));
    painter.setBrush(QColor(76, 201, 240, 255));
    for (const QPointF& corner : corners) {
        painter.drawRect(QRectF(
            corner.x() - half_handle,
            corner.y() - half_handle,
            kCropHandleSizePx,
            kCropHandleSizePx));
    }

    // Draw live WxH dimension pill anchored near the top-left corner of the crop box.
    const QString readout = QStringLiteral("%1x%2").arg(crop.width()).arg(crop.height());
    QFont badge_font = font();
    badge_font.setPointSize(std::max(8, badge_font.pointSize() - 1));
    badge_font.setBold(true);
    painter.setFont(badge_font);
    const QFontMetrics metrics(badge_font);
    const QSize text_size = metrics.size(Qt::TextSingleLine, readout);
    const qreal pill_width = static_cast<qreal>(text_size.width() + 12);
    const qreal pill_height = static_cast<qreal>(text_size.height() + 6);
    const qreal pill_x = std::clamp(
        crop_screen.left() + 4.0,
        4.0,
        std::max(4.0, static_cast<qreal>(width()) - pill_width - 4.0));
    const qreal pill_y = std::clamp(
        crop_screen.top() - pill_height - 4.0,
        4.0,
        std::max(4.0, static_cast<qreal>(height()) - pill_height - 4.0));
    const QRectF pill_rect(pill_x, pill_y, pill_width, pill_height);

    painter.setPen(QColor(76, 201, 240, 220));
    painter.setBrush(QColor(18, 22, 28, 220));
    painter.drawRoundedRect(pill_rect, 3.0, 3.0);
    painter.setPen(QColor(240, 248, 255, 255));
    painter.drawText(pill_rect, Qt::AlignCenter, readout);
    painter.restore();
}

QPoint ViceViewportCanvas::clampedCellAtWidgetPos(const QPointF& widget_pos) const noexcept
{
    const QSize grid = gridDimensions();
    const QSize cell_pixel_size = cellPixelSize();
    if (grid.width() <= 0 || grid.height() <= 0 || cell_pixel_size.width() <= 0 || cell_pixel_size.height() <= 0) {
        return QPoint(0, 0);
    }

    const QPointF content_point = contentPointAt(widget_pos);
    const int col = std::clamp(
        static_cast<int>(std::floor(content_point.x() / static_cast<qreal>(cell_pixel_size.width()))),
        0,
        grid.width() - 1);
    const int row = std::clamp(
        static_cast<int>(std::floor(content_point.y() / static_cast<qreal>(cell_pixel_size.height()))),
        0,
        grid.height() - 1);
    return QPoint(col, row);
}

QRect ViceViewportCanvas::buildCropRectFromAnchor(const QPoint& target_cell) const noexcept
{
    const QSize grid = gridDimensions();
    if (grid.width() <= 0 || grid.height() <= 0) {
        return QRect();
    }
    const int anchor_x = std::clamp(_cropAnchorCell.x(), 0, grid.width() - 1);
    const int anchor_y = std::clamp(_cropAnchorCell.y(), 0, grid.height() - 1);
    const int target_x = std::clamp(target_cell.x(), 0, grid.width() - 1);
    const int target_y = std::clamp(target_cell.y(), 0, grid.height() - 1);
    const int min_x = std::min(anchor_x, target_x);
    const int max_x = std::max(anchor_x, target_x);
    const int min_y = std::min(anchor_y, target_y);
    const int max_y = std::max(anchor_y, target_y);
    return QRect(min_x, min_y, (max_x - min_x) + 1, (max_y - min_y) + 1);
}

QRectF ViceViewportCanvas::contentRectForCell(const QPoint& cell) const noexcept
{
    const QSize cell_pixel_size = cellPixelSize();
    return QRectF(
        static_cast<qreal>(cell.x() * cell_pixel_size.width()),
        static_cast<qreal>(cell.y() * cell_pixel_size.height()),
        static_cast<qreal>(cell_pixel_size.width()),
        static_cast<qreal>(cell_pixel_size.height()));
}

bool ViceViewportCanvas::isValidGridCell(const QPoint& cell) const noexcept
{
    if (_state == nullptr || cell.x() < 0 || cell.y() < 0) {
        return false;
    }
    const QSize grid = gridDimensions();
    if (cell.x() >= grid.width() || cell.y() >= grid.height()) {
        return false;
    }
    if (_viewMode == ViewMode::Tileset) {
        const int tile_index = cell.y() * grid.width() + cell.x();
        return tile_index < std::max(1, _state->maxTiles());
    }
    return true;
}

void ViceViewportCanvas::updateHoveredCell(const QPoint& cell)
{
    if (_lastHoveredCell == cell) {
        return;
    }
    _lastHoveredCell = cell;
    emit hoveredCellChanged(_lastHoveredCell);
    update();
}
