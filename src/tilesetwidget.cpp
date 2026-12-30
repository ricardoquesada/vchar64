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

#include "tilesetwidget.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QColor>
#include <QEvent>
#include <QFont>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QRgb>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QScrollBar>
#include <QShowEvent>
#include <QSize>
#include <QString>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "canvaspainting.h"
#include "core/documentimagerenderer.h"
#include "core/indexformat.h"
#include "core/materialpalette.h"
#include "core/navigationinput.h"
#include "core/tileatlascache.h"
#include "core/tilesetgridlayout.h"
#include "core/tilestamp.h"
#include "mainwindow.h"
#include "palette.h"
#include "preferences.h"
#include "scrollareazoomcontroller.h"
#include "state.h"

namespace {

constexpr int kDefaultColumns = 32;
constexpr int kDefaultRows = 8;
constexpr int kOffset = 2;
// Reserve headroom below QWIDGETSIZE_MAX so 4,096 x 32x32 sheets never overflow Qt bounds.
constexpr qreal kMaxSafeWidgetPx = static_cast<qreal>(QWIDGETSIZE_MAX - 1024);
// Monotonic viewport reflow settles in at most 2 passes (initial width + scrollbar appearance).
constexpr int kMaxRelayoutDepth = 2;
// Zoom changes smaller than this are treated as no-ops.
constexpr qreal kZoomEpsilon = 1e-9;

// Returns true when every cell in `rect` maps to a valid tile index
// (`0..max_tiles - 1`), rejecting partial final-row trailing empty slots.
[[nodiscard]] bool IsSelectionRectWithinMaxTiles(
    const QRect& rect,
    int tile_columns,
    int max_tiles) noexcept
{
    if (tile_columns <= 0 || max_tiles <= 0 || !rect.isValid() || rect.left() < 0 || rect.top() < 0) {
        return false;
    }
    return (rect.bottom() * tile_columns + rect.right()) < max_tiles;
}

// Formats status-bar text for a tileset cell, e.g. "x: 1, y: 0 | Tile: 17 ($11) \"Cactus\" | Tag: 5".
// Cells beyond the last valid tile (a partially filled final row) show coordinates only.
[[nodiscard]] QString TileCellStatusMessage(
    const State* state,
    const QPoint& cell,
    int tile_index,
    int max_tiles)
{
    if (tile_index < 0 || tile_index >= max_tiles) {
        return TilesetWidget::tr("x: %1, y: %2").arg(cell.x()).arg(cell.y());
    }
    QString message = TilesetWidget::tr("x: %1, y: %2 | Tile: %3")
                          .arg(cell.x())
                          .arg(cell.y())
                          .arg(vchar64::formatIndexDecHex(tile_index));
    if (state != nullptr) {
        const QString tile_name = state->getTileName(tile_index);
        if (!tile_name.isEmpty()) {
            message += QStringLiteral(" \"%1\"").arg(tile_name);
        }
        const uint8_t tile_tag = state->getTileTag(tile_index);
        if (tile_tag != 0U) {
            message += TilesetWidget::tr(" | Tag: %1").arg(static_cast<int>(tile_tag));
        }
    }
    return message;
}

} // namespace

TilesetWidget::TilesetWidget(QWidget* parent)
    : QWidget(parent)
    , _columns(kDefaultColumns)
    , _tileColumns(kDefaultColumns)
    , _rows(kDefaultRows)
    , _tileRows(kDefaultRows)
{
    attachToScrollAreaViewport();
    updateGeometryMetrics();
    setMouseTracking(true);
}

void TilesetWidget::getSelectionRange(State::CopyRange* copy_range) const
{
    Q_ASSERT(copy_range != nullptr);

    const State* state = _activeState.data();
    const State::TileProperties tile_properties = (state != nullptr)
        ? state->getTileProperties()
        : State::TileProperties { { 1, 1 }, 1 };

    const QRect selection_rect = _selection.normalizedRect(_cursorPos);
    copy_range->offset = selection_rect.y() * _tileColumns + selection_rect.x();
    copy_range->blockSize = selection_rect.width();
    copy_range->count = selection_rect.height();
    copy_range->skip = _tileColumns - selection_rect.width();
    copy_range->sourceRowWidth = _tileColumns;
    copy_range->type = State::CopyRange::TILES;
    copy_range->tileProperties = tile_properties;
    const int char_bytes = (state != nullptr)
        ? static_cast<int>(state->getCharsetBuffer().size())
        : State::CHAR_BUFFER_SIZE;
    const int color_bytes = (state != nullptr)
        ? static_cast<int>(state->getTileColors().size())
        : State::TILE_COLORS_BUFFER_SIZE;
    copy_range->bufferSize = char_bytes + color_bytes;
}

void TilesetWidget::enableGrid(bool enabled)
{
    if (_displayGrid != enabled) {
        _displayGrid = enabled;
        update();
    }
}

void TilesetWidget::enableMaterialVision(bool enabled)
{
    if (_displayMaterialVision != enabled) {
        _displayMaterialVision = enabled;
        update();
    }
}

void TilesetWidget::setHighlightedTiles(std::vector<int> tile_indices)
{
    _highlightedTiles = std::move(tile_indices);
    update();
}

void TilesetWidget::clearHighlightedTiles()
{
    if (!_highlightedTiles.empty()) {
        _highlightedTiles.clear();
        update();
    }
}

vchar64::TileStamp TilesetWidget::buildStampFromSelection() const
{
    const QRect selection_rect = _selection.normalizedRect(_cursorPos);
    vchar64::TileStamp stamp;
    stamp.width = std::max(1, selection_rect.width());
    stamp.height = std::max(1, selection_rect.height());
    stamp.tiles.resize(
        static_cast<size_t>(stamp.width) * static_cast<size_t>(stamp.height),
        uint16_t { 0U });
    const int safe_max = std::max(1, _maxTiles);
    size_t output_index = 0U;
    for (int row = selection_rect.top(); row <= selection_rect.bottom(); ++row) {
        for (int col = selection_rect.left(); col <= selection_rect.right(); ++col) {
            const int tile_index = std::clamp(row * _tileColumns + col, 0, safe_max - 1);
            stamp.tiles[output_index++] = static_cast<uint16_t>(tile_index);
        }
    }
    return stamp;
}

void TilesetWidget::setZoomFactor(qreal zoom, std::optional<QPointF> anchor_px)
{
    const std::optional<qreal> clamped_zoom = ScrollAreaZoomController::clampBrowserZoom(zoom);
    if (!clamped_zoom.has_value()) {
        return;
    }

    attachToScrollAreaViewport();
    const qreal new_zoom = maxSafeZoomForZoom(*clamped_zoom);
    if (std::abs(new_zoom - _zoomLevel) < kZoomEpsilon) {
        return;
    }

    const State* const state = _activeState.data();
    const QSize tile_size = activeTileCharSize();
    const int max_tiles = (state != nullptr) ? std::max(1, state->maxTiles()) : _maxTiles;
    const int viewport_width = availableViewportWidthPx();
    const vchar64::TilesetGridMetrics next_grid = vchar64::ComputeResponsiveTilesetGrid(
        viewport_width,
        tile_size.width(),
        tile_size.height(),
        max_tiles,
        new_zoom,
        kOffset);

    QScrollArea* const scroll_area = ScrollAreaZoomController::findEnclosingScrollArea(this);
    if (scroll_area == nullptr) {
        const bool columns_changed = (next_grid.tileColumns != _tileColumns);
        _zoomLevel = new_zoom;
        _maxTiles = max_tiles;
        _tileColumns = next_grid.tileColumns;
        _tileRows = next_grid.tileRows;
        _columns = next_grid.charColumns;
        _rows = next_grid.charRows;
        syncCursorToState(columns_changed);
        updateGeometryMetrics();
        update();
        emit zoomChanged(_zoomLevel);
        return;
    }

    QScrollBar* const horizontal_bar = scroll_area->horizontalScrollBar();
    QScrollBar* const vertical_bar = scroll_area->verticalScrollBar();
    QWidget* const viewport = scroll_area->viewport();
    const QPointF old_scroll(horizontal_bar->value(), vertical_bar->value());
    const QPointF anchor_viewport = anchor_px.has_value()
        ? *anchor_px + QPointF(pos())
        : QPointF(viewport->width() * 0.5, viewport->height() * 0.5);
    const qreal old_zoom = _zoomLevel;
    const int old_columns = _tileColumns;
    const int old_rows = _tileRows;

    _zoomLevel = new_zoom;
    _maxTiles = max_tiles;
    _tileColumns = next_grid.tileColumns;
    _tileRows = next_grid.tileRows;
    _columns = next_grid.charColumns;
    _rows = next_grid.charRows;
    syncCursorToState(next_grid.tileColumns != old_columns);

    {
        // Resize synchronously so QScrollArea updates scrollbar ranges and triggers any
        // scrollbar-driven viewport reflow before we compute the anchored scroll offset.
        const QScopedValueRollback<bool> suppress_guard(_suppressViewportResizeScroll, true);
        updateGeometryMetrics();
        resize(minimumSize().expandedTo(viewport->size()));
        if (_tileColumns != next_grid.tileColumns) {
            resize(minimumSize().expandedTo(viewport->size()));
        }
    }

    const QPointF new_scroll = vchar64::ComputeReflowedScrollOffset(
        old_scroll,
        anchor_viewport,
        old_zoom,
        _zoomLevel,
        old_columns,
        old_rows,
        _tileColumns,
        tile_size.width(),
        tile_size.height(),
        _maxTiles,
        kOffset);
    horizontal_bar->setValue(static_cast<int>(std::lround(new_scroll.x())));
    vertical_bar->setValue(static_cast<int>(std::lround(new_scroll.y())));
    update();
    emit zoomChanged(_zoomLevel);
}

void TilesetWidget::zoomToFit()
{
    attachToScrollAreaViewport();
    const QScrollArea* const scroll_area = ScrollAreaZoomController::findEnclosingScrollArea(this);
    if (scroll_area == nullptr) {
        return;
    }
    const QWidget* const viewport = scroll_area->viewport();
    if (viewport == nullptr || viewport->width() <= 0 || viewport->height() <= 0) {
        return;
    }

    const State* const state = _activeState.data();
    const QSize tile_size = activeTileCharSize();
    const int max_tiles = (state != nullptr) ? std::max(1, state->maxTiles()) : _maxTiles;
    const std::optional<qreal> fit_zoom = vchar64::ComputeFitAllTilesetZoom(
        viewport->width(),
        viewport->height(),
        tile_size.width(),
        tile_size.height(),
        max_tiles,
        kOffset,
        ScrollAreaZoomController::kMinBrowserZoom,
        ScrollAreaZoomController::kMaxBrowserZoom);
    if (!fit_zoom.has_value()) {
        return;
    }

    const qreal target_zoom = Preferences::getInstance().getSnapZoomToPixels()
        ? vchar64::nav::FloorCrispZoom(
              *fit_zoom,
              devicePixelRatioF(),
              ScrollAreaZoomController::kMinBrowserZoom,
              ScrollAreaZoomController::kMaxBrowserZoom)
        : *fit_zoom;
    setZoomFactor(target_zoom, std::nullopt);
}

void TilesetWidget::setActiveState(State* state)
{
    if (_activeState == state) {
        return;
    }

    _activeState = state;
    if (state == nullptr) {
        _atlasCache.clear();
    } else {
        _atlasCache.markAllDirty();
    }
    _selection.clear();
    _highlightedTiles.clear();

    if (state != nullptr) {
        onTilePropertiesUpdated();
        onTileIndexUpdated(state->getTileIndex());
    }

    update();
}

void TilesetWidget::onTileIndexUpdated(int selected_tile_index)
{
    const bool had_selection = _selection.active;
    _selection.clear();

    const int clamped_index = std::clamp(selected_tile_index, 0, std::max(0, _maxTiles - 1));
    const int safe_columns = std::max(1, _tileColumns);
    const int col = clamped_index % safe_columns;
    const int row = clamped_index / safe_columns;
    if (had_selection || _cursorPos != QPoint(col, row)) {
        _cursorPos = QPoint(col, row);
        update();
    }
}

void TilesetWidget::onTilePropertiesUpdated()
{
    const State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    attachToScrollAreaViewport();
    const QSize tile_size = activeTileCharSize();
    const int max_tiles = std::max(1, state->maxTiles());
    const int viewport_width = availableViewportWidthPx();

    const qreal safe_zoom = maxSafeZoomForZoom(_zoomLevel);
    const bool zoom_clamped = std::abs(safe_zoom - _zoomLevel) >= kZoomEpsilon;
    if (zoom_clamped) {
        _zoomLevel = safe_zoom;
    }

    const vchar64::TilesetGridMetrics grid = vchar64::ComputeResponsiveTilesetGrid(
        viewport_width,
        tile_size.width(),
        tile_size.height(),
        max_tiles,
        _zoomLevel,
        kOffset);
    const bool columns_changed = (grid.tileColumns != _tileColumns);

    _maxTiles = max_tiles;
    _tileColumns = grid.tileColumns;
    _tileRows = grid.tileRows;
    _columns = grid.charColumns;
    _rows = grid.charRows;
    syncCursorToState(columns_changed);

    _atlasCache.markAllDirty();
    updateGeometryMetrics();
    if (zoom_clamped) {
        emit zoomChanged(_zoomLevel);
    }
    update();
}

void TilesetWidget::onTileCompositionUpdated(int tile_index)
{
    if (tile_index < 0) {
        _atlasCache.markAllDirty();
    } else {
        _atlasCache.markTileDirty(tile_index);
    }
    update();
}

void TilesetWidget::onCharacterModeChanged(State::CharacterMode mode)
{
    Q_UNUSED(mode)
    _atlasCache.markAllDirty();
    update();
}

void TilesetWidget::onMulticolorModeToggled(bool state)
{
    Q_UNUSED(state)
    _atlasCache.markAllDirty();
    update();
}

void TilesetWidget::onColorPropertiesUpdated(int pen)
{
    const State* const state = _activeState.data();
    // In `One Per Tile` and `One Per Char (Def)` modes, actual color edits emit
    // targeted `tileColorUpdated()` / `charColorUpdated()` signals; skip full
    // atlas thrashing when tile/char selection refreshes the Color Dock.
    if (state != nullptr
        && (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE
            || state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF)
        && (pen == State::PEN_FOREGROUND
            || (state->isBitmapMode()
                && (pen == State::PEN_MULTICOLOR1 || pen == State::PEN_MULTICOLOR2)))) {
        update();
        return;
    }

    _atlasCache.markAllDirty();
    update();
}

void TilesetWidget::onTileColorUpdated(int tile_index)
{
    if (tile_index < 0) {
        _atlasCache.markAllDirty();
    } else {
        _atlasCache.markTileDirty(tile_index);
    }
    update();
}

void TilesetWidget::onCharColorUpdated(int char_index)
{
    const State* const state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    if (char_index < 0) {
        _atlasCache.markAllDirty();
    } else {
        _atlasCache.markTilesDirtyForChars(char_index, 1, *state);
    }
    update();
}

void TilesetWidget::onCharMaterialUpdated(int char_index)
{
    Q_UNUSED(char_index)
    if (_displayMaterialVision) {
        update();
    }
}

void TilesetWidget::onMaterialPaletteUpdated()
{
    if (_displayMaterialVision) {
        update();
    }
}

void TilesetWidget::onTileUpdated(int tile_index)
{
    _atlasCache.markTileDirty(tile_index);
    update();
}

void TilesetWidget::onBytesUpdated(int byte_offset, int byte_count)
{
    const State* state = _activeState.data();
    if (state == nullptr || byte_count <= 0) {
        return;
    }

    const int max_char = std::max(0, state->activeCharCount() - 1);
    const int first_char = std::clamp(byte_offset / 8, 0, max_char);
    const int last_char = std::clamp((byte_offset + byte_count - 1) / 8, 0, max_char);
    _atlasCache.markTilesDirtyForChars(first_char, last_char - first_char + 1, *state);
    update();
}

void TilesetWidget::onCharsetUpdated()
{
    _atlasCache.markAllDirty();
    update();
}

bool TilesetWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == _watchedViewport && event->type() == QEvent::Resize) {
        relayoutForViewport(!_suppressViewportResizeScroll);
    }
    return QWidget::eventFilter(watched, event);
}

void TilesetWidget::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::ParentChange) {
        attachToScrollAreaViewport();
        relayoutForViewport(false);
    }
}

void TilesetWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    attachToScrollAreaViewport();
    relayoutForViewport(false);
}

void TilesetWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);

    // Clear the exposed device rectangle before zoom scaling so zoomed-out views
    // and empty MDI states clear cleanly.
    painter.fillRect(event->rect(), QWidget::palette().color(QWidget::backgroundRole()));

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    // Sync unconditionally so over-cap states release any previous document's cached
    // atlas in O(1) without allocating before falling back to single-tile blitting.
    const int active_room = state->activeRoomIndex();
    _atlasCache.sync(*state, active_room);
    const bool use_atlas = !_atlasCache.atlasImage().isNull();

    painter.scale(_zoomLevel, _zoomLevel);
    painter.setBrush(QColor(0, 0, 0));
    painter.setPen(Qt::NoPen);

    const State::TileProperties tile_properties = state->getTileProperties();
    const int tile_width = std::max(1, tile_properties.size.width());
    const int tile_height = std::max(1, tile_properties.size.height());
    const int tile_pixel_width = tile_width * 8;
    const int tile_pixel_height = tile_height * 8;
    const int max_tiles = state->maxTiles();
    const int tile_columns = std::max(1, _tileColumns);
    const int tile_rows = std::max(1, _tileRows);

    // Compute visible tile rows using exclusive bottom (`top + height`) so bottom rows
    // never clip by 1 pixel when scrolling or zooming large 32x32 tilesets.
    const QRect exposed = event->rect();
    const qreal safe_zoom = (_zoomLevel > 0.0) ? _zoomLevel : 1.0;
    const qreal exposed_top = static_cast<qreal>(exposed.top()) / safe_zoom;
    const qreal exposed_bottom = static_cast<qreal>(exposed.top() + exposed.height()) / safe_zoom;
    const int start_row = std::clamp(
        static_cast<int>(std::floor((exposed_top - static_cast<qreal>(kOffset)) / static_cast<qreal>(tile_pixel_height))),
        0,
        tile_rows);
    const int end_row = std::clamp(
        static_cast<int>(std::ceil((exposed_bottom - static_cast<qreal>(kOffset)) / static_cast<qreal>(tile_pixel_height))),
        0,
        tile_rows);
    const int first_tile = start_row * tile_columns;
    const int last_tile = std::min(max_tiles, end_row * tile_columns);

    if (use_atlas) {
        const QImage& atlas = _atlasCache.atlasImage();
        for (int tile_index = first_tile; tile_index < last_tile; ++tile_index) {
            const int col = tile_index % tile_columns;
            const int row = tile_index / tile_columns;
            const QRectF destination_rect(
                static_cast<qreal>(col * tile_pixel_width + kOffset),
                static_cast<qreal>(row * tile_pixel_height + kOffset),
                static_cast<qreal>(tile_pixel_width),
                static_cast<qreal>(tile_pixel_height));
            painter.drawImage(destination_rect, atlas, QRectF(_atlasCache.sourceRectForTile(tile_index)));
        }
    } else if (first_tile < last_tile) {
        // Fall back to a reusable <= 256 KiB single-tile buffer for over-cap sheets.
        if (_tileScratchBuffer.width() != tile_pixel_width
            || _tileScratchBuffer.height() != tile_pixel_height
            || _tileScratchBuffer.format() != QImage::Format_ARGB32_Premultiplied) {
            _tileScratchBuffer = QImage(
                tile_pixel_width,
                tile_pixel_height,
                QImage::Format_ARGB32_Premultiplied);
        }
        if (!_tileScratchBuffer.isNull()) {
            const int bg_color_index = (active_room >= 0)
                ? static_cast<int>(state->effectivePenColorForRoom(State::PEN_BACKGROUND, active_room))
                : state->getGlobalColorForPen(State::PEN_BACKGROUND);
            const QRgb background_rgba = Palette::getColor(bg_color_index).rgba();
            for (int tile_index = first_tile; tile_index < last_tile; ++tile_index) {
                const int col = tile_index % tile_columns;
                const int row = tile_index / tile_columns;
                _tileScratchBuffer.fill(background_rgba);
                DocumentImageRenderer::drawTileToImage(
                    *state,
                    _tileScratchBuffer,
                    0,
                    0,
                    tile_index,
                    tile_width,
                    tile_height,
                    false,
                    -1,
                    -1,
                    active_room);
                const QRectF destination_rect(
                    static_cast<qreal>(col * tile_pixel_width + kOffset),
                    static_cast<qreal>(row * tile_pixel_height + kOffset),
                    static_cast<qreal>(tile_pixel_width),
                    static_cast<qreal>(tile_pixel_height));
                painter.drawImage(destination_rect, _tileScratchBuffer);
            }
        }
    }

    if (_displayGrid && start_row <= end_row) {
        const qreal content_top = static_cast<qreal>(kOffset);
        const qreal content_bottom = static_cast<qreal>(tile_rows * tile_pixel_height + kOffset);
        if (exposed_bottom >= content_top && exposed_top <= content_bottom) {
            QPen grid_pen = painter.pen();
            grid_pen.setColor(Preferences::getInstance().getGridColor());
            grid_pen.setStyle(Qt::DashLine);
            grid_pen.setCosmetic(true);
            painter.setPen(grid_pen);

            const qreal grid_left = static_cast<qreal>(kOffset);
            const qreal grid_right = static_cast<qreal>(tile_columns * tile_pixel_width + kOffset);
            for (int row = start_row; row <= end_row; ++row) {
                const qreal line_y = static_cast<qreal>(row * tile_pixel_height + kOffset);
                painter.drawLine(QPointF(grid_left, line_y), QPointF(grid_right, line_y));
            }

            if (start_row < end_row) {
                const qreal grid_top = static_cast<qreal>(start_row * tile_pixel_height + kOffset);
                const qreal grid_bottom = static_cast<qreal>(end_row * tile_pixel_height + kOffset);
                for (int col = 0; col <= tile_columns; ++col) {
                    const qreal line_x = static_cast<qreal>(col * tile_pixel_width + kOffset);
                    painter.drawLine(QPointF(line_x, grid_top), QPointF(line_x, grid_bottom));
                }
            }
        }
    }

    if (_displayMaterialVision && first_tile < last_tile) {
        const vchar64::MaterialPalette& material_palette = state->materialPalette();
        const bool draw_labels = (_zoomLevel * 8.0) >= 14.0;
        painter.save();
        painter.setPen(Qt::NoPen);
        QFont label_font = painter.font();
        label_font.setPixelSize(6);
        label_font.setBold(true);
        painter.setFont(label_font);
        for (int tile_index = first_tile; tile_index < last_tile; ++tile_index) {
            const int col = tile_index % tile_columns;
            const int row = tile_index / tile_columns;
            const int base_x = col * tile_width * 8 + kOffset;
            const int base_y = row * tile_height * 8 + kOffset;
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int char_index = state->getTileCharIndex(tile_index, sub_x, sub_y);
                    if (char_index < 0) {
                        continue;
                    }
                    const QRectF char_rect(
                        static_cast<qreal>(base_x + sub_x * 8),
                        static_cast<qreal>(base_y + sub_y * 8),
                        8.0,
                        8.0);
                    vchar64::ui::PaintMaterialVisionCharCell(
                        painter,
                        char_rect,
                        state->getCharMaterial(char_index),
                        material_palette,
                        draw_labels);
                }
            }
        }
        painter.restore();
    }

    if (!_highlightedTiles.empty()) {
        painter.save();
        QPen highlight_pen(QColor(255, 210, 64, 240));
        highlight_pen.setWidthF(2.0);
        highlight_pen.setCosmetic(true);
        painter.setPen(highlight_pen);
        painter.setBrush(QColor(255, 196, 48, 72));
        for (const int tile_index : _highlightedTiles) {
            if (tile_index < 0 || tile_index >= _maxTiles) {
                continue;
            }
            const int col = tile_index % std::max(1, _tileColumns);
            const int row = tile_index / std::max(1, _tileColumns);
            painter.drawRect(
                col * 8 * tile_width + kOffset,
                row * 8 * tile_height + kOffset,
                8 * tile_width,
                8 * tile_height);
        }
        painter.restore();
    }

    painter.setPen(Qt::NoPen);

    paintFocus(painter);
    paintSelectedTile(painter);
}

void TilesetWidget::mousePressEvent(QMouseEvent* event)
{
    event->accept();

    State* state = _activeState.data();
    if (state == nullptr || event->button() != Qt::LeftButton) {
        return;
    }

    const State::TileProperties tile_properties = state->getTileProperties();
    const int tile_width = std::max(1, tile_properties.size.width());
    const int tile_height = std::max(1, tile_properties.size.height());

    const QPoint cell = mapMousePositionToCell(event->pos(), tile_width, tile_height);
    const int tile_index = cell.x() + cell.y() * _tileColumns;
    if (tile_index < 0 || tile_index >= _maxTiles) {
        return;
    }

    const Qt::KeyboardModifiers modifiers = event->modifiers();
    if ((modifiers & Qt::ControlModifier) != 0 && (modifiers & Qt::ShiftModifier) == 0) {
        const int from_tile = state->getTileIndex();
        _selection.clear();
        if (from_tile != tile_index && state->swapTiles(from_tile, tile_index)) {
            MainWindow::getInstance()->showMessageOnStatusBar(
                tr("Swapped Tiles %1 <-> %2")
                    .arg(vchar64::formatIndexDecHex(from_tile))
                    .arg(vchar64::formatIndexDecHex(tile_index)));
        }
        update();
        return;
    }

    if ((modifiers & Qt::ShiftModifier) != 0) {
        vchar64::GridSelection candidate = _selection;
        candidate.dragTo(_cursorPos, cell, _tileColumns, _tileRows);
        if (IsSelectionRectWithinMaxTiles(candidate.normalizedRect(_cursorPos), _tileColumns, _maxTiles)) {
            _selection = candidate;
            emit stampSelected(buildStampFromSelection());
            update();
        }
        return;
    }

    const bool had_selection = _selection.active;
    _selection.clear();

    if (_cursorPos != cell) {
        _cursorPos = cell;
        state->setTileIndex(tile_index);
        update();
    } else if (had_selection) {
        emit stampSelected(vchar64::TileStamp::fromSingleTile(static_cast<uint16_t>(tile_index)));
        update();
    }
}

void TilesetWidget::mouseMoveEvent(QMouseEvent* event)
{
    event->accept();

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    const State::TileProperties tile_properties = state->getTileProperties();
    const int tile_width = std::max(1, tile_properties.size.width());
    const int tile_height = std::max(1, tile_properties.size.height());

    const QPoint cell = mapMousePositionToCell(event->pos(), tile_width, tile_height);
    const int tile_index = cell.x() + cell.y() * _tileColumns;

    if (event->buttons() == Qt::NoButton) {
        MainWindow::getInstance()->showMessageOnStatusBar(
            TileCellStatusMessage(state, cell, tile_index, _maxTiles));
        return;
    }

    if (event->buttons() == Qt::LeftButton) {
        if (tile_index < 0 || tile_index >= _maxTiles) {
            return;
        }
        if (!_selection.active && cell == _cursorPos) {
            return;
        }
        vchar64::GridSelection candidate = _selection;
        candidate.dragTo(_cursorPos, cell, _tileColumns, _tileRows);
        if (!IsSelectionRectWithinMaxTiles(candidate.normalizedRect(_cursorPos), _tileColumns, _maxTiles)) {
            return;
        }
        _selection = candidate;
        if (_selection.active) {
            emit stampSelected(buildStampFromSelection());
        }
        update();
    }
}

void TilesetWidget::keyPressEvent(QKeyEvent* event)
{
    event->accept();

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    QPoint cursor_delta;
    switch (event->key()) {
    case Qt::Key_Left:
        cursor_delta = { -1, 0 };
        break;
    case Qt::Key_Right:
        cursor_delta = { +1, 0 };
        break;
    case Qt::Key_Down:
        cursor_delta = { 0, +1 };
        break;
    case Qt::Key_Up:
        cursor_delta = { 0, -1 };
        break;
    default:
        QWidget::keyPressEvent(event);
        return;
    }

    const bool is_selecting = (event->modifiers() & Qt::ShiftModifier) != 0;

    if (_selection.active && !is_selecting) {
        _selection.clear();
        const int current_tile = std::clamp(
            _cursorPos.y() * _tileColumns + _cursorPos.x(),
            0,
            std::max(0, _maxTiles - 1));
        emit stampSelected(vchar64::TileStamp::fromSingleTile(static_cast<uint16_t>(current_tile)));
    } else if (is_selecting) {
        vchar64::GridSelection candidate = _selection;
        candidate.stepWithShift(_cursorPos, cursor_delta, _tileColumns, _tileRows);
        if (IsSelectionRectWithinMaxTiles(candidate.normalizedRect(_cursorPos), _tileColumns, _maxTiles)) {
            _selection = candidate;
            emit stampSelected(buildStampFromSelection());
        }
    } else {
        QPoint next_cursor_position = _cursorPos + cursor_delta;
        next_cursor_position = QPoint(
            std::clamp(next_cursor_position.x(), 0, std::max(0, _tileColumns - 1)),
            std::clamp(next_cursor_position.y(), 0, std::max(0, _tileRows - 1)));

        const int tile_index = next_cursor_position.y() * _tileColumns + next_cursor_position.x();
        if (next_cursor_position != _cursorPos && tile_index >= 0 && tile_index < _maxTiles) {
            _cursorPos = next_cursor_position;
            state->setTileIndex(tile_index);

            MainWindow::getInstance()->showMessageOnStatusBar(
                TileCellStatusMessage(state, _cursorPos, tile_index, _maxTiles));
        }
    }

    update();
}

QSize TilesetWidget::sizeHint() const
{
    return _sizeHint;
}

void TilesetWidget::paintFocus(QPainter& painter)
{
    if (!hasFocus()) {
        return;
    }

    vchar64::ui::PaintGridFocusFrame(painter, _columns, _rows, kOffset);
}

void TilesetWidget::paintSelectedTile(QPainter& painter)
{
    const State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    const State::TileProperties tile_properties = state->getTileProperties();
    const int tile_width = std::max(1, tile_properties.size.width());
    const int tile_height = std::max(1, tile_properties.size.height());

    vchar64::ui::PaintGridSelectionMarquee(
        painter,
        _selection,
        _cursorPos,
        8 * tile_width,
        8 * tile_height,
        kOffset);
}

void TilesetWidget::attachToScrollAreaViewport()
{
    const QScrollArea* const scroll_area = ScrollAreaZoomController::findEnclosingScrollArea(this);
    QWidget* const viewport = (scroll_area != nullptr) ? scroll_area->viewport() : nullptr;
    if (viewport == _watchedViewport) {
        return;
    }
    if (_watchedViewport != nullptr) {
        _watchedViewport->removeEventFilter(this);
    }
    _watchedViewport = viewport;
    if (_watchedViewport != nullptr) {
        _watchedViewport->installEventFilter(this);
    }
}

int TilesetWidget::availableViewportWidthPx() const noexcept
{
    const QScrollArea* const scroll_area = ScrollAreaZoomController::findEnclosingScrollArea(this);
    if (scroll_area == nullptr) {
        return 0;
    }
    const QWidget* const viewport = scroll_area->viewport();
    if (viewport == nullptr || !viewport->isVisible()) {
        return 0;
    }
    return std::max(0, viewport->width());
}

QSize TilesetWidget::activeTileCharSize() const noexcept
{
    const State* const state = _activeState.data();
    if (state == nullptr) {
        return QSize(1, 1);
    }
    const State::TileProperties properties = state->getTileProperties();
    return QSize(
        std::max(1, properties.size.width()),
        std::max(1, properties.size.height()));
}

// Computes the largest browser zoom <= requested_zoom that keeps reflowed widget
// dimensions safely under kMaxSafeWidgetPx so 4,096 x 32x32 sheets never overflow Qt widget bounds.
qreal TilesetWidget::maxSafeZoomForZoom(qreal requested_zoom) const noexcept
{
    const State* const state = _activeState.data();
    const QSize tile_size = activeTileCharSize();
    const int max_tiles = (state != nullptr) ? std::max(1, state->maxTiles()) : _maxTiles;
    return vchar64::ComputeMaxSafeTilesetZoom(
        availableViewportWidthPx(),
        tile_size.width(),
        tile_size.height(),
        max_tiles,
        requested_zoom,
        kOffset,
        kMaxSafeWidgetPx,
        ScrollAreaZoomController::kMinBrowserZoom,
        ScrollAreaZoomController::kMaxBrowserZoom);
}

void TilesetWidget::syncCursorToState(bool columns_changed)
{
    const State* const state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    // Rectangular Shift-drag selections depend on the previous column stride, so clear
    // them when reflow changes _tileColumns and re-anchor on the active tile index.
    if (columns_changed && _selection.active) {
        _selection.clear();
    }

    if (!_selection.active) {
        const int synced_tile_index = std::clamp(state->getTileIndex(), 0, _maxTiles - 1);
        _cursorPos = QPoint(synced_tile_index % _tileColumns, synced_tile_index / _tileColumns);
        return;
    }

    _cursorPos = QPoint(
        std::clamp(_cursorPos.x(), 0, _tileColumns - 1),
        std::clamp(_cursorPos.y(), 0, _tileRows - 1));
    const int clamped_tile_index = _cursorPos.y() * _tileColumns + _cursorPos.x();
    if (clamped_tile_index >= _maxTiles && _maxTiles > 0) {
        const int valid_tile_index = _maxTiles - 1;
        _cursorPos = QPoint(valid_tile_index % _tileColumns, valid_tile_index / _tileColumns);
    }
    _selection.clampToGrid(_cursorPos, _tileColumns, _tileRows);
    if (!IsSelectionRectWithinMaxTiles(_selection.normalizedRect(_cursorPos), _tileColumns, _maxTiles)) {
        _selection.clear();
        const int synced_tile_index = std::clamp(state->getTileIndex(), 0, std::max(0, _maxTiles - 1));
        const int safe_columns = std::max(1, _tileColumns);
        _cursorPos = QPoint(synced_tile_index % safe_columns, synced_tile_index / safe_columns);
    }
}

void TilesetWidget::relayoutForViewport(bool preserve_scroll)
{
    if (_relayoutDepth >= kMaxRelayoutDepth) {
        return;
    }

    const State* const state = _activeState.data();
    const QSize tile_size = activeTileCharSize();
    const int max_tiles = (state != nullptr) ? std::max(1, state->maxTiles()) : _maxTiles;
    const int viewport_width = availableViewportWidthPx();

    const qreal safe_zoom = maxSafeZoomForZoom(_zoomLevel);
    const bool zoom_clamped = std::abs(safe_zoom - _zoomLevel) >= kZoomEpsilon;
    const qreal effective_zoom = zoom_clamped ? safe_zoom : _zoomLevel;

    const vchar64::TilesetGridMetrics next_grid = vchar64::ComputeResponsiveTilesetGrid(
        viewport_width,
        tile_size.width(),
        tile_size.height(),
        max_tiles,
        effective_zoom,
        kOffset);

    const bool grid_changed = (next_grid.tileColumns != _tileColumns)
        || (next_grid.tileRows != _tileRows)
        || (next_grid.charColumns != _columns)
        || (next_grid.charRows != _rows)
        || (max_tiles != _maxTiles);
    if (!grid_changed && !zoom_clamped) {
        return;
    }

    const int old_columns = _tileColumns;
    const int old_rows = _tileRows;
    const qreal old_zoom = _zoomLevel;
    const bool columns_changed = (next_grid.tileColumns != old_columns);

    QScrollArea* const scroll_area = ScrollAreaZoomController::findEnclosingScrollArea(this);
    QPointF old_scroll(0.0, 0.0);
    if (preserve_scroll && scroll_area != nullptr) {
        old_scroll = QPointF(
            scroll_area->horizontalScrollBar()->value(),
            scroll_area->verticalScrollBar()->value());
    }

    _maxTiles = max_tiles;
    _tileColumns = next_grid.tileColumns;
    _tileRows = next_grid.tileRows;
    _columns = next_grid.charColumns;
    _rows = next_grid.charRows;
    if (zoom_clamped) {
        _zoomLevel = safe_zoom;
    }
    syncCursorToState(columns_changed);

    const QScopedValueRollback<int> depth_guard(_relayoutDepth, _relayoutDepth + 1);
    updateGeometryMetrics();
    if (preserve_scroll && columns_changed && _relayoutDepth == 1 && scroll_area != nullptr) {
        QWidget* const viewport = scroll_area->viewport();
        if (viewport != nullptr) {
            resize(minimumSize().expandedTo(viewport->size()));
            if (_tileColumns != next_grid.tileColumns) {
                resize(minimumSize().expandedTo(viewport->size()));
            }
            const QPointF new_scroll = vchar64::ComputeReflowedScrollOffset(
                old_scroll,
                QPointF(0.0, 0.0),
                old_zoom,
                _zoomLevel,
                old_columns,
                old_rows,
                _tileColumns,
                tile_size.width(),
                tile_size.height(),
                _maxTiles,
                kOffset);
            scroll_area->horizontalScrollBar()->setValue(static_cast<int>(std::lround(new_scroll.x())));
            scroll_area->verticalScrollBar()->setValue(static_cast<int>(std::lround(new_scroll.y())));
        }
    }

    if (zoom_clamped) {
        emit zoomChanged(_zoomLevel);
    }
    update();
}

void TilesetWidget::updateGeometryMetrics()
{
    const qreal max_widget_px = static_cast<qreal>(QWIDGETSIZE_MAX);
    const qreal width_px = std::clamp(
        std::ceil(static_cast<qreal>(_columns * 8 + kOffset * 2) * _zoomLevel),
        1.0,
        max_widget_px);
    const qreal height_px = std::clamp(
        std::ceil(static_cast<qreal>(_rows * 8 + kOffset * 2) * _zoomLevel),
        1.0,
        max_widget_px);
    _sizeHint = QSize(static_cast<int>(width_px), static_cast<int>(height_px));
    setMinimumSize(_sizeHint);
    updateGeometry();
}

QPoint TilesetWidget::mapMousePositionToCell(const QPoint& position, int tile_width, int tile_height) const noexcept
{
    const qreal safe_zoom = (_zoomLevel > 0.0) ? _zoomLevel : 1.0;
    const qreal tile_pixel_width = static_cast<qreal>(std::max(1, tile_width) * 8);
    const qreal tile_pixel_height = static_cast<qreal>(std::max(1, tile_height) * 8);

    const int raw_column = static_cast<int>(
        std::floor((static_cast<qreal>(position.x()) / safe_zoom - static_cast<qreal>(kOffset)) / tile_pixel_width));
    const int raw_row = static_cast<int>(
        std::floor((static_cast<qreal>(position.y()) / safe_zoom - static_cast<qreal>(kOffset)) / tile_pixel_height));

    return QPoint(
        std::clamp(raw_column, 0, std::max(0, _tileColumns - 1)),
        std::clamp(raw_row, 0, std::max(0, _tileRows - 1)));
}
