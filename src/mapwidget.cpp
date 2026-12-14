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

// MapWidget implementation for viewport-clipped atlas rendering and brush/fill/select tools.

#include "mapwidget.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <QByteArray>
#include <QColor>
#include <QEvent>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QRgb>
#include <QSizeF>
#include <QString>

#include "core/documentimagerenderer.h"
#include "core/indexformat.h"
#include "core/tileatlascache.h"
#include "mainwindow.h"
#include "palette.h"
#include "preferences.h"
#include "state.h"
#include "utils.h"

namespace {

constexpr int kOffset = 0;
// Standard C64 screen dimensions in C64 pixels (40x25 characters).
constexpr qreal kC64ScreenWidthPx = 320.0;
constexpr qreal kC64ScreenHeightPx = 200.0;
// Minimap overlay sizing (logical px).
constexpr qreal kMinimapMaxWidth = 180.0;
constexpr qreal kMinimapMaxHeight = 120.0;
constexpr qreal kMinimapMarginPx = 12.0;
constexpr int kMinimapMinCanvasWidth = 280;
constexpr int kMinimapMinCanvasHeight = 200;
// Suppress tile/screen grid lines when spacing drops below 4 screen pixels.
constexpr qreal kMinGridSpacingScreenPx = 4.0;

// Formats status-bar text for a map cell, e.g. "x: 12, y: 5 | Tile: 17 ($11)",
// optionally prefixed with "Screen (sx, sy) | " when the 40x25 Screen Grid is visible,
// plus Color in Text One Per Char mode or VmxHi/VmxLo(/CmxLo) in Bitmap modes.
[[nodiscard]] QString MapCellStatusMessage(const State& state, const QPoint& cell, bool include_screen_coords)
{
    QString prefix;
    if (include_screen_coords) {
        const QSize tile_size = state.getTileProperties().size;
        const int char_x = cell.x() * std::max(1, tile_size.width());
        const int char_y = cell.y() * std::max(1, tile_size.height());
        prefix = MapWidget::tr("Screen (%1, %2) | ").arg(char_x / 40).arg(char_y / 25);
    }

    const int tile_index = state.getTileIndexFromMap(cell);
    QString tile_label = vchar64::formatIndexDecHex(tile_index);
    const QString tile_name = state.getTileName(tile_index);
    if (!tile_name.isEmpty()) {
        tile_label += QStringLiteral(" \"%1\"").arg(tile_name);
    }
    const uint8_t tile_tag = state.getTileTag(tile_index);
    const QString tag_suffix = (tile_tag != 0U)
        ? MapWidget::tr(" | Tag: %1").arg(static_cast<int>(tile_tag))
        : QString();

    if (state.isBitmapMode()) {
        int vmx_hi = 0;
        int vmx_lo = 0;
        int cmx_lo = 0;
        const State::ForegroundColorMode fg_mode = state.getForegroundColorMode();
        if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR) {
            const int screen_color = state.getScreenColorFromMap(cell);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
            cmx_lo = state.getColorFromMap(cell);
        } else if (fg_mode == State::FOREGROUND_COLOR_PER_TILE) {
            const uint8_t screen_color = state.getScreenColorForTile(tile_index);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
            cmx_lo = state.getColorForPen(State::PEN_FOREGROUND, tile_index);
        } else if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            const int lead_char = state.getCharIndexFromTileIndex(tile_index);
            const uint8_t screen_color = state.getScreenColorForChar(lead_char);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
            cmx_lo = state.getColorForPenForChar(State::PEN_FOREGROUND, lead_char);
        } else {
            vmx_hi = state.getColorForPen(State::PEN_MULTICOLOR1);
            vmx_lo = state.getColorForPen(State::PEN_MULTICOLOR2);
            cmx_lo = state.getColorForPen(State::PEN_FOREGROUND);
        }

        if (state.isBitmapMulticolorMode()) {
            return prefix
                + MapWidget::tr("x: %1, y: %2 | Tile: %3 | VmxHi: %4, VmxLo: %5, CmxLo: %6")
                      .arg(cell.x())
                      .arg(cell.y())
                      .arg(tile_label)
                      .arg(vchar64::formatIndexDecHex(vmx_hi))
                      .arg(vchar64::formatIndexDecHex(vmx_lo))
                      .arg(vchar64::formatIndexDecHex(cmx_lo))
                + tag_suffix;
        }

        return prefix
            + MapWidget::tr("x: %1, y: %2 | Tile: %3 | VmxHi: %4, VmxLo: %5")
                  .arg(cell.x())
                  .arg(cell.y())
                  .arg(tile_label)
                  .arg(vchar64::formatIndexDecHex(vmx_hi))
                  .arg(vchar64::formatIndexDecHex(vmx_lo))
            + tag_suffix;
    }

    if (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR) {
        const int cell_color = state.getColorFromMap(cell);
        return prefix
            + MapWidget::tr("x: %1, y: %2 | Tile: %3 | Color: %4")
                  .arg(cell.x())
                  .arg(cell.y())
                  .arg(tile_label)
                  .arg(vchar64::formatIndexDecHex(cell_color))
            + tag_suffix;
    }

    return prefix
        + MapWidget::tr("x: %1, y: %2 | Tile: %3")
              .arg(cell.x())
              .arg(cell.y())
              .arg(tile_label)
        + tag_suffix;
}

// Translates an ASCII character to a map screen code, preserving the currently
// selected tile's 2-bit background bank (bits 7..6) when ECM is active and
// folding uppercase C64 screen codes (65..90) onto 1..26 for compact <= 64-tile fonts.
[[nodiscard]] quint8 ResolveTypedMapScreenCode(const State& state, quint8 ascii_code)
{
    quint8 screen_code = utilsAsciiToScreenCode(&state, ascii_code);
    if (state.isExtendedColorMode()) {
        const int bank_source = state.isArbitraryTileLayout() ? state.getCharIndex() : state.getTileIndex();
        const quint8 bg_bank_bits = static_cast<quint8>(static_cast<unsigned int>(bank_source) & 0xC0U);
        screen_code = static_cast<quint8>((screen_code & 0x3FU) | bg_bank_bits);
    } else if (state.getKeyboardMapping() == State::KEYBOARD_MAPPING_C64
        && state.maxTiles() <= 64
        && screen_code >= 65U && screen_code <= 90U) {
        screen_code = static_cast<quint8>(screen_code - 64U);
    }
    return screen_code;
}

// Resizes a reusable 1-tile premultiplied scratch buffer (`<= 256 KiB` at 32x32)
// only when its dimensions or format change. Returns true when usable.
[[nodiscard]] bool EnsureTileScratchBuffer(QImage& buffer, int pixel_width, int pixel_height)
{
    if (pixel_width <= 0 || pixel_height <= 0) {
        return false;
    }
    if (buffer.width() != pixel_width
        || buffer.height() != pixel_height
        || buffer.format() != QImage::Format_ARGB32_Premultiplied) {
        buffer = QImage(pixel_width, pixel_height, QImage::Format_ARGB32_Premultiplied);
    }
    return !buffer.isNull();
}

} // namespace

MapWidget::MapWidget(QWidget* parent)
    : ViewportCanvas(parent)
{
    setCursor(Qt::ArrowCursor);
}

void MapWidget::enableGrid(bool enabled)
{
    if (_displayGrid != enabled) {
        _displayGrid = enabled;
        update();
    }
}

void MapWidget::enableScreenGrid(bool enabled)
{
    if (_displayScreenGrid != enabled) {
        _displayScreenGrid = enabled;
        update();
    }
}

void MapWidget::enableMinimap(bool enabled)
{
    if (_displayMinimap != enabled) {
        _displayMinimap = enabled;
        _draggingMinimap = false;
        if (_displayMinimap) {
            _minimapDirty = true;
        }
        update();
    }
}

void MapWidget::setMode(MapMode mode)
{
    if (_mode != mode) {
        _mode = mode;
        _draggingContent = false;
        _lastPaintedCell = QPoint(-1, -1);
        _commandMergeable = false;
        if (_mode != SELECT_MODE && _mode != TEXT_MODE && _selection.active) {
            _selection.clear();
        }
        update();
    }

    switch (_mode) {
    case PAINT_MODE:
        setCursor(Qt::CrossCursor);
        break;
    case FILL_MODE:
        setCursor(Qt::PointingHandCursor);
        break;
    case SELECT_MODE:
        setCursor(Qt::ArrowCursor);
        break;
    case TEXT_MODE:
        setCursor(Qt::IBeamCursor);
        break;
    }
    reportSelectionSize();
}

QRect MapWidget::selectedCellRect() const noexcept
{
    return _selection.normalizedRect(_cursorPos);
}

void MapWidget::getSelectionRange(State::CopyRange* copy_range) const
{
    Q_ASSERT(copy_range != nullptr);

    const QRect selected_rect = selectedCellRect();
    copy_range->offset = selected_rect.y() * _mapSize.width() + selected_rect.x();
    copy_range->blockSize = selected_rect.width();
    copy_range->count = selected_rect.height();
    copy_range->skip = _mapSize.width() - selected_rect.width();
    copy_range->sourceRowWidth = _mapSize.width();
    copy_range->type = State::CopyRange::MAP;
    copy_range->tileProperties.size = { -1, -1 };
    copy_range->tileProperties.interleaved = -1;
    copy_range->bufferSize = _mapSize.width() * _mapSize.height();
}

int MapWidget::getCursorPos() const noexcept
{
    return _cursorPos.y() * _mapSize.width() + _cursorPos.x();
}

void MapWidget::setActiveState(State* state)
{
    if (_activeState == state) {
        return;
    }

    // Remember the outgoing document's camera so switching back restores it.
    if (const State* const previous_state = _activeState.data()) {
        _cameraMemory.insert(previous_state, cameraState());
    }

    _activeState = state;
    if (state == nullptr) {
        _atlasCache.clear();
        _tileScratchBuffer = QImage { };
        _tileMicroScratchBuffer = QImage { };
        _zoomedOutScratchBuffer = QImage { };
    } else {
        _atlasCache.markAllDirty();
    }
    _minimapDirty = true;
    _minimapPaletteIndex = -1;
    _draggingMinimap = false;
    _draggingContent = false;
    _lastPaintedCell = QPoint(-1, -1);
    _hoverCell.reset();
    _draggingContent = false;
    _lastPaintedCell = QPoint(-1, -1);
    _commandMergeable = false;
    _altValue = -1;

    if (state != nullptr) {
        _tileSize = state->getTileProperties().size;
        _mapSize = state->getMapSize();
        _cursorPos = QPoint(
            std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
            std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
        _selection.clear();

        const auto remembered_camera = _cameraMemory.constFind(state);
        if (remembered_camera != _cameraMemory.constEnd()) {
            setCameraState(*remembered_camera);
        } else {
            // Prune the entry when the document closes; the key is only compared,
            // never dereferenced, so a dangling pointer value is harmless here.
            connect(state, &QObject::destroyed, this, [this, state]() {
                _cameraMemory.remove(state);
            });
            notifyContentSizeChanged();
            centerContent();
        }
    }

    reportSelectionSize();
    update();
}

void MapWidget::onTilePropertiesUpdated()
{
    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    _tileSize = state->getTileProperties().size;
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    notifyContentSizeChanged();
    update();
}

void MapWidget::onTileCompositionUpdated(int tile_index)
{
    if (tile_index < 0) {
        _atlasCache.markAllDirty();
    } else {
        _atlasCache.markTileDirty(tile_index);
    }
    _minimapDirty = true;
    update();
}

void MapWidget::onMapSizeUpdated()
{
    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    _mapSize = state->getMapSize();
    _cursorPos = QPoint(
        std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
        std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
    _selection.clear();
    _minimapDirty = true;
    notifyContentSizeChanged();
    reportSelectionSize();
    update();
}

void MapWidget::onMapIndexUpdated(int map_index)
{
    Q_UNUSED(map_index)
    // Reset transient drag/selection state on map switch, but keep _atlasCache
    // intact because all maps share the same charset, tile size, and colors.
    _draggingContent = false;
    _lastPaintedCell = QPoint(-1, -1);
    _commandMergeable = false;
    _altValue = -1;
    _selection.clear();
    _minimapDirty = true;
    reportSelectionSize();
    update();
}

void MapWidget::onMapContentUpdated()
{
    _minimapDirty = true;
    update();
}

void MapWidget::onCharacterModeChanged(State::CharacterMode mode)
{
    Q_UNUSED(mode)
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onMulticolorModeToggled(bool enabled)
{
    Q_UNUSED(enabled)
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onColorPropertiesUpdated(int pen)
{
    const State* const state = _activeState.data();
    // In `One Per Char` mode, the 16 per-color map sheets ignore `PEN_FOREGROUND`,
    // so picking a new foreground brush color only needs a repaint.
    if (pen == State::PEN_FOREGROUND && state != nullptr
        && state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR) {
        update();
        return;
    }
    // In `One Per Char (Def)` mode, per-char pen edits already emit `charColorUpdated()`
    // for targeted `markTilesDirtyForChars()` invalidation; skip full atlas thrashing.
    if (state != nullptr
        && state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF
        && (pen == State::PEN_FOREGROUND
            || (state->isBitmapMode()
                && (pen == State::PEN_MULTICOLOR1 || pen == State::PEN_MULTICOLOR2)))) {
        update();
        return;
    }

    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onCharColorUpdated(int char_index)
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
    _minimapDirty = true;
    update();
}

void MapWidget::onTileUpdated(int tile_index)
{
    _atlasCache.markTileDirty(tile_index);
    _minimapDirty = true;
    update();
}

void MapWidget::onTileIndexUpdated(int tile_index)
{
    Q_UNUSED(tile_index)
    if (_mode == PAINT_MODE && _hoverCell.has_value()) {
        update();
    }
}

void MapWidget::onBytesUpdated(int pos, int count)
{
    State* state = _activeState.data();
    if (state == nullptr || count <= 0) {
        return;
    }

    const int max_char = std::max(0, state->activeCharCount() - 1);
    const int first_char = std::clamp(pos / 8, 0, max_char);
    const int last_char = std::clamp((pos + count - 1) / 8, 0, max_char);
    _atlasCache.markTilesDirtyForChars(first_char, last_char - first_char + 1, *state);
    _minimapDirty = true;
    update();
}

void MapWidget::onCharsetUpdated()
{
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onFileLoaded()
{
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    onTilePropertiesUpdated();
    onMapSizeUpdated();
}

QSizeF MapWidget::contentSize() const
{
    if (_activeState == nullptr) {
        return QSizeF();
    }
    return QSizeF(
        static_cast<qreal>(_mapSize.width() * std::max(1, _tileSize.width()) * 8),
        static_cast<qreal>(_mapSize.height() * std::max(1, _tileSize.height()) * 8));
}

void MapWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);
    paintBackdrop(painter, event->rect());

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    const bool use_per_char_colors = (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
    const bool use_bitmap_per_char = state->isBitmapMode() && use_per_char_colors;
    bool use_direct_viewport = use_bitmap_per_char
        || !TileAtlasCache::canCacheAtlas(*state, use_per_char_colors);
    if (!use_direct_viewport) {
        _atlasCache.sync(*state);
        if (_atlasCache.atlasImage().isNull()) {
            use_direct_viewport = true;
        }
    } else {
        // Direct viewport and minimap both bypass the atlas; reclaim any stale buffers.
        _atlasCache.clear();
    }

    const QSize map_size = state->getMapSize();
    _mapSize = map_size;

    const State::TileProperties tile_properties = state->getTileProperties();
    _tileSize = tile_properties.size;
    const int tile_width = std::max(1, _tileSize.width());
    const int tile_height = std::max(1, _tileSize.height());
    const int tile_pixel_width = tile_width * 8;
    const int tile_pixel_height = tile_height * 8;

    // Apply the camera transform, then clip both tile blits and grid lines to the
    // exposed content-space bounds.
    painter.save();
    const QRectF exposed_logical = beginContentPaint(painter, event->rect());
    painter.setBrush(QColor(0, 0, 0));
    painter.setPen(Qt::NoPen);

    const int start_col = std::clamp(
        static_cast<int>(std::floor(exposed_logical.left() / static_cast<qreal>(tile_pixel_width))),
        0,
        map_size.width());
    const int end_col = std::clamp(
        static_cast<int>(std::ceil(exposed_logical.right() / static_cast<qreal>(tile_pixel_width))),
        0,
        map_size.width());
    const int start_row = std::clamp(
        static_cast<int>(std::floor(exposed_logical.top() / static_cast<qreal>(tile_pixel_height))),
        0,
        map_size.height());
    const int end_row = std::clamp(
        static_cast<int>(std::ceil(exposed_logical.bottom() / static_cast<qreal>(tile_pixel_height))),
        0,
        map_size.height());

    // Switch to a <= 32x32 px micro-thumbnail (1 px per sub-char, 64x fewer pixel writes)
    // once an 8x8 character shrinks to at most 1 screen pixel on screen, and switch to
    // O(viewport_pixels) direct sampling once an entire tile shrinks to <= 1 screen pixel.
    const qreal zoom = zoomFactor();
    const bool use_zoomed_out_sampler = (static_cast<qreal>(tile_pixel_width) * zoom <= 1.0)
        || (static_cast<qreal>(tile_pixel_height) * zoom <= 1.0);
    const bool use_micro_thumbnail = (8.0 * zoom <= 1.0);
    if (use_zoomed_out_sampler) {
        if (start_col < end_col && start_row < end_row) {
            const int visible_cols = end_col - start_col;
            const int visible_rows = end_row - start_row;
            const qreal region_left = static_cast<qreal>(start_col * tile_pixel_width + kOffset);
            const qreal region_top = static_cast<qreal>(start_row * tile_pixel_height + kOffset);
            const qreal region_width = static_cast<qreal>(visible_cols * tile_pixel_width);
            const qreal region_height = static_cast<qreal>(visible_rows * tile_pixel_height);
            const int sample_w = std::clamp(
                static_cast<int>(std::ceil(region_width * zoom)),
                1,
                std::max(1, width()));
            const int sample_h = std::clamp(
                static_cast<int>(std::ceil(region_height * zoom)),
                1,
                std::max(1, height()));

            if (EnsureTileScratchBuffer(_zoomedOutScratchBuffer, sample_w, sample_h)) {
                const QRgb bg_rgb = Palette::getColor(
                    state->getGlobalColorForPen(State::PEN_BACKGROUND))
                                        .rgb();
                for (int sy = 0; sy < sample_h; ++sy) {
                    const int row = std::clamp(
                        start_row + ((sy * visible_rows) / sample_h),
                        0,
                        map_size.height() - 1);
                    QRgb* const scanline = static_cast<QRgb*>(
                        static_cast<void*>(_zoomedOutScratchBuffer.scanLine(sy)));
                    for (int sx = 0; sx < sample_w; ++sx) {
                        const int col = std::clamp(
                            start_col + ((sx * visible_cols) / sample_w),
                            0,
                            map_size.width() - 1);
                        const QPoint cell(col, row);
                        const int tile_index = state->getTileIndexFromMap(cell);
                        scanline[sx] = DocumentImageRenderer::sampleTileCenterPixel(
                            *state, tile_index, cell, use_per_char_colors, bg_rgb);
                    }
                }
                painter.drawImage(
                    QRectF(region_left, region_top, region_width, region_height),
                    _zoomedOutScratchBuffer);
            }
        }
    } else if (use_direct_viewport) {
        QImage& scratch_buffer = use_micro_thumbnail ? _tileMicroScratchBuffer : _tileScratchBuffer;
        const int scratch_width = use_micro_thumbnail ? tile_width : tile_pixel_width;
        const int scratch_height = use_micro_thumbnail ? tile_height : tile_pixel_height;
        if (start_col < end_col && start_row < end_row
            && EnsureTileScratchBuffer(scratch_buffer, scratch_width, scratch_height)) {
            const QRgb background_rgba = Palette::getColor(
                state->getGlobalColorForPen(State::PEN_BACKGROUND))
                                             .rgba();
            const bool is_bitmap_mode = state->isBitmapMode();

            bool has_cached_cell = false;
            int cached_tile_index = -1;
            int cached_forced_fg = -1;
            int cached_forced_screen = -1;

            for (int row = start_row; row < end_row; ++row) {
                const qreal dest_y = static_cast<qreal>(row * tile_pixel_height + kOffset);
                for (int col = start_col; col < end_col; ++col) {
                    const QPoint cell(col, row);
                    const int tile_index = state->getTileIndexFromMap(cell);
                    const int forced_fg = use_per_char_colors ? state->getColorFromMap(cell) : -1;
                    const int forced_screen = (use_per_char_colors && is_bitmap_mode)
                        ? state->getScreenColorFromMap(cell)
                        : -1;
                    // Reuse the scratch image across consecutive identical cells (such as blank runs).
                    if (!has_cached_cell
                        || tile_index != cached_tile_index
                        || forced_fg != cached_forced_fg
                        || forced_screen != cached_forced_screen) {
                        if (use_micro_thumbnail) {
                            DocumentImageRenderer::rasterizeTileMicroThumbnail(
                                *state,
                                scratch_buffer,
                                tile_index,
                                tile_width,
                                tile_height,
                                forced_fg,
                                forced_screen,
                                background_rgba);
                        } else {
                            DocumentImageRenderer::drawTileToImage(
                                *state,
                                scratch_buffer,
                                0,
                                0,
                                tile_index,
                                tile_width,
                                tile_height,
                                false,
                                forced_fg,
                                forced_screen);
                        }
                        has_cached_cell = true;
                        cached_tile_index = tile_index;
                        cached_forced_fg = forced_fg;
                        cached_forced_screen = forced_screen;
                    }
                    const QRectF dest_rect(
                        static_cast<qreal>(col * tile_pixel_width + kOffset),
                        dest_y,
                        static_cast<qreal>(tile_pixel_width),
                        static_cast<qreal>(tile_pixel_height));
                    painter.drawImage(dest_rect, scratch_buffer);
                }
            }
        }
    } else {
        // Cache each accessed C64 color sheet for the duration of this paintEvent so
        // `atlasImageForColor` runs context validation at most 16 times per repaint.
        const QImage& base_atlas = _atlasCache.atlasImage();
        std::array<const QImage*, 16> color_atlases { };
        for (int row = start_row; row < end_row; ++row) {
            for (int col = start_col; col < end_col; ++col) {
                const QPoint cell(col, row);
                const int tile_index = state->getTileIndexFromMap(cell);
                const QImage* atlas = &base_atlas;
                if (use_per_char_colors) {
                    const size_t color_index = static_cast<size_t>(
                        static_cast<unsigned int>(state->getColorFromMap(cell)) & 0x0FU);
                    if (color_atlases[color_index] == nullptr) {
                        color_atlases[color_index] = &_atlasCache.atlasImageForColor(*state, static_cast<int>(color_index));
                    }
                    atlas = color_atlases[color_index];
                }
                if (atlas != nullptr && !atlas->isNull()) {
                    const QRectF dest_rect(
                        static_cast<qreal>(col * tile_pixel_width + kOffset),
                        static_cast<qreal>(row * tile_pixel_height + kOffset),
                        static_cast<qreal>(tile_pixel_width),
                        static_cast<qreal>(tile_pixel_height));
                    painter.drawImage(dest_rect, *atlas, _atlasCache.sourceRectForTile(tile_index));
                }
            }
        }
    }

    if (_displayGrid) {
        const bool draw_h_grid = (static_cast<qreal>(tile_pixel_height) * zoom) >= kMinGridSpacingScreenPx;
        const bool draw_v_grid = (static_cast<qreal>(tile_pixel_width) * zoom) >= kMinGridSpacingScreenPx;
        if (draw_h_grid || draw_v_grid) {
            QPen grid_pen(Preferences::getInstance().getGridColor());
            grid_pen.setStyle(Qt::DashLine);
            // Cosmetic pens stay 1 device pixel wide regardless of the camera zoom.
            grid_pen.setCosmetic(true);
            painter.setPen(grid_pen);

            if (draw_h_grid) {
                const qreal line_start_x = static_cast<qreal>(start_col * tile_pixel_width + kOffset);
                const qreal line_end_x = static_cast<qreal>(end_col * tile_pixel_width + kOffset);
                for (int row = start_row; row <= end_row; ++row) {
                    const qreal line_y = static_cast<qreal>(row * tile_pixel_height + kOffset);
                    painter.drawLine(QPointF(line_start_x, line_y), QPointF(line_end_x, line_y));
                }
            }

            if (draw_v_grid) {
                const qreal line_start_y = static_cast<qreal>(start_row * tile_pixel_height + kOffset);
                const qreal line_end_y = static_cast<qreal>(end_row * tile_pixel_height + kOffset);
                for (int col = start_col; col <= end_col; ++col) {
                    const qreal line_x = static_cast<qreal>(col * tile_pixel_width + kOffset);
                    painter.drawLine(QPointF(line_x, line_start_y), QPointF(line_x, line_end_y));
                }
            }
        }
    }

    if (_displayScreenGrid) {
        const bool draw_v_screen = (kC64ScreenWidthPx * zoom) >= kMinGridSpacingScreenPx;
        const bool draw_h_screen = (kC64ScreenHeightPx * zoom) >= kMinGridSpacingScreenPx;
        if (draw_v_screen || draw_h_screen) {
            // Draw 40x25-character (320x200 px) C64 screen boundaries clipped to the exposed map.
            const qreal map_width_px = static_cast<qreal>(map_size.width() * tile_pixel_width);
            const qreal map_height_px = static_cast<qreal>(map_size.height() * tile_pixel_height);
            QPen screen_pen(QColor(255, 200, 64, 185));
            screen_pen.setWidthF(2.0);
            screen_pen.setCosmetic(true);
            screen_pen.setStyle(Qt::SolidLine);
            painter.setPen(screen_pen);

            const qreal min_x = std::max(0.0, exposed_logical.left());
            const qreal max_x = std::min(map_width_px, exposed_logical.right());
            const qreal min_y = std::max(0.0, exposed_logical.top());
            const qreal max_y = std::min(map_height_px, exposed_logical.bottom());

            if (draw_v_screen && min_x <= max_x) {
                const qreal first_x = std::max(
                    kC64ScreenWidthPx,
                    std::ceil(min_x / kC64ScreenWidthPx) * kC64ScreenWidthPx);
                for (qreal line_x = first_x; line_x <= max_x && line_x < map_width_px; line_x += kC64ScreenWidthPx) {
                    painter.drawLine(QPointF(line_x, min_y), QPointF(line_x, max_y));
                }
            }
            if (draw_h_screen && min_y <= max_y) {
                const qreal first_y = std::max(
                    kC64ScreenHeightPx,
                    std::ceil(min_y / kC64ScreenHeightPx) * kC64ScreenHeightPx);
                for (qreal line_y = first_y; line_y <= max_y && line_y < map_height_px; line_y += kC64ScreenHeightPx) {
                    painter.drawLine(QPointF(min_x, line_y), QPointF(max_x, line_y));
                }
            }
        }
    }

    if (_hoverCell.has_value()
        && _hoverCell->x() >= 0 && _hoverCell->x() < map_size.width()
        && _hoverCell->y() >= 0 && _hoverCell->y() < map_size.height()) {
        const QRectF hover_rect(
            static_cast<qreal>(_hoverCell->x() * tile_pixel_width + kOffset),
            static_cast<qreal>(_hoverCell->y() * tile_pixel_height + kOffset),
            static_cast<qreal>(tile_pixel_width),
            static_cast<qreal>(tile_pixel_height));
        if (_mode == PAINT_MODE) {
            const int brush_tile = state->getTileIndex();
            if (use_direct_viewport) {
                QImage& brush_buffer = use_micro_thumbnail ? _tileMicroScratchBuffer : _tileScratchBuffer;
                const int brush_width = use_micro_thumbnail ? tile_width : tile_pixel_width;
                const int brush_height = use_micro_thumbnail ? tile_height : tile_pixel_height;
                if (EnsureTileScratchBuffer(brush_buffer, brush_width, brush_height)) {
                    const int brush_fg = use_per_char_colors
                        ? state->getGlobalColorForPen(State::PEN_FOREGROUND)
                        : -1;
                    const int brush_screen = (use_per_char_colors && state->isBitmapMode())
                        ? static_cast<int>(
                              ((static_cast<unsigned int>(state->getGlobalColorForPen(State::PEN_MULTICOLOR1)) & 0x0FU) << 4U)
                              | (static_cast<unsigned int>(state->getGlobalColorForPen(State::PEN_MULTICOLOR2)) & 0x0FU))
                        : -1;
                    const QRgb background_rgba = Palette::getColor(
                        state->getGlobalColorForPen(State::PEN_BACKGROUND))
                                                     .rgba();
                    if (use_micro_thumbnail) {
                        DocumentImageRenderer::rasterizeTileMicroThumbnail(
                            *state,
                            brush_buffer,
                            brush_tile,
                            tile_width,
                            tile_height,
                            brush_fg,
                            brush_screen,
                            background_rgba);
                    } else {
                        DocumentImageRenderer::drawTileToImage(
                            *state,
                            brush_buffer,
                            0,
                            0,
                            brush_tile,
                            tile_width,
                            tile_height,
                            false,
                            brush_fg,
                            brush_screen);
                    }
                    painter.save();
                    painter.setOpacity(0.55);
                    painter.drawImage(hover_rect, brush_buffer);
                    painter.restore();
                }
            } else {
                const QImage* brush_atlas = &_atlasCache.atlasImage();
                if (use_per_char_colors) {
                    const int fg_color = state->getGlobalColorForPen(State::PEN_FOREGROUND);
                    brush_atlas = &_atlasCache.atlasImageForColor(*state, fg_color);
                }
                if (brush_atlas != nullptr && !brush_atlas->isNull()) {
                    painter.save();
                    painter.setOpacity(0.55);
                    painter.drawImage(hover_rect, *brush_atlas, _atlasCache.sourceRectForTile(brush_tile));
                    painter.restore();
                }
            }
        }
        QPen hover_pen(QColor(255, 255, 255, 130));
        hover_pen.setCosmetic(true);
        painter.setPen(hover_pen);
        painter.setBrush((_mode == PAINT_MODE) ? Qt::NoBrush : QColor(255, 255, 255, 28));
        painter.drawRect(hover_rect);
    }

    QPen cursor_pen;
    cursor_pen.setColor({ 149, 195, 244, 255 });
    cursor_pen.setWidthF(hasFocus() ? 3.0 : 1.0);
    cursor_pen.setCosmetic(true);
    cursor_pen.setStyle(Qt::SolidLine);
    painter.setPen(cursor_pen);

    if (_selection.active) {
        const QRect sel_rect = _selection.normalizedRect(_cursorPos);
        painter.setBrush(QColor(149, 195, 244, 64));
        painter.drawRect(QRectF(
            static_cast<qreal>(sel_rect.x() * tile_pixel_width + kOffset),
            static_cast<qreal>(sel_rect.y() * tile_pixel_height + kOffset),
            static_cast<qreal>(sel_rect.width() * tile_pixel_width),
            static_cast<qreal>(sel_rect.height() * tile_pixel_height)));
    } else {
        const QRectF cursor_rect(
            static_cast<qreal>(_cursorPos.x() * tile_pixel_width + kOffset),
            static_cast<qreal>(_cursorPos.y() * tile_pixel_height + kOffset),
            static_cast<qreal>(tile_pixel_width),
            static_cast<qreal>(tile_pixel_height));
        if (_mode == TEXT_MODE) {
            // Draw a subtle box plus a prominent left-edge text caret so active text entry is unmistakable.
            QPen caret_box_pen(QColor(255, 200, 64, hasFocus() ? 220 : 120));
            caret_box_pen.setWidthF(1.0);
            caret_box_pen.setCosmetic(true);
            painter.setPen(caret_box_pen);
            painter.setBrush(QColor(255, 200, 64, hasFocus() ? 36 : 18));
            painter.drawRect(cursor_rect);

            QPen caret_bar_pen(QColor(255, 210, 64, 255));
            caret_bar_pen.setWidthF(hasFocus() ? 3.0 : 1.5);
            caret_bar_pen.setCosmetic(true);
            painter.setPen(caret_bar_pen);
            painter.drawLine(cursor_rect.topLeft(), cursor_rect.bottomLeft());
        } else {
            painter.setBrush(QColor(128, 0, 0, 0));
            painter.drawRect(cursor_rect);
        }
    }

    painter.restore();
    if (_displayMinimap) {
        paintMinimap(painter, *state);
    }
}

void MapWidget::mousePressEvent(QMouseEvent* event)
{
    event->accept();

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    if (event->button() == Qt::LeftButton && _displayMinimap) {
        const QRectF mini = minimapRect();
        if (!mini.isEmpty() && mini.contains(event->position())) {
            _draggingContent = false;
            _lastPaintedCell = QPoint(-1, -1);
            _draggingMinimap = true;
            panToMinimapPos(event->position());
            return;
        }
    }

    // Clicks on the desk area around the map (reachable through overscroll) must
    // never paint, fill, or move the cursor to an edge cell.
    const std::optional<QPoint> pressed_cell = cellAt(event->position());
    if (!pressed_cell.has_value()) {
        _draggingContent = false;
        _lastPaintedCell = QPoint(-1, -1);
        _commandMergeable = false;
        return;
    }
    _draggingContent = true;
    const QPoint cell = *pressed_cell;

    if ((event->button() == Qt::LeftButton && (_mode == SELECT_MODE || _mode == TEXT_MODE))
        || event->button() == Qt::RightButton) {
        if ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0) {
            _selection.dragTo(_cursorPos, cell, _mapSize.width(), _mapSize.height());
        } else {
            _selection.clear();
            _cursorPos = cell;
            if (_mode != TEXT_MODE || event->button() == Qt::RightButton) {
                state->setTileIndex(state->getTileIndexFromMap(_cursorPos));
            }
        }
        reportSelectionSize();
        update();
    } else if (event->button() == Qt::LeftButton && _mode == PAINT_MODE) {
        _cursorPos = cell;
        _lastPaintedCell = cell;
        state->mapPaint(cell, state->getTileIndex(), false);
        _commandMergeable = true;
    } else if (event->button() == Qt::LeftButton && _mode == FILL_MODE) {
        _cursorPos = cell;
        state->mapFill(cell, state->getTileIndex());
    }
}

void MapWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    State* const state = _activeState.data();
    if (state == nullptr || _mode != TEXT_MODE || event->button() != Qt::LeftButton) {
        ViewportCanvas::mouseDoubleClickEvent(event);
        return;
    }

    if (_displayMinimap) {
        const QRectF mini = minimapRect();
        if (!mini.isEmpty() && mini.contains(event->position())) {
            event->accept();
            return;
        }
    }

    const std::optional<QPoint> clicked_cell = cellAt(event->position());
    if (!clicked_cell.has_value()) {
        return;
    }

    const QPoint cell = *clicked_cell;
    const int space_code = static_cast<int>(ResolveTypedMapScreenCode(*state, 0x20U));
    if (state->getTileIndexFromMap(cell) == space_code) {
        _cursorPos = cell;
        _selection.clear();
        reportSelectionSize();
        update();
        return;
    }

    // Select the contiguous non-space word on the clicked row.
    int start_x = cell.x();
    while (start_x > 0 && state->getTileIndexFromMap(QPoint(start_x - 1, cell.y())) != space_code) {
        --start_x;
    }
    int end_x = cell.x();
    while (end_x + 1 < _mapSize.width()
        && state->getTileIndexFromMap(QPoint(end_x + 1, cell.y())) != space_code) {
        ++end_x;
    }

    _cursorPos = QPoint(start_x, cell.y());
    _selection.active = (end_x > start_x);
    _selection.size = QSize(end_x - start_x + 1, 1);
    reportSelectionSize();
    update();
    event->accept();
}

void MapWidget::mouseMoveEvent(QMouseEvent* event)
{
    event->accept();

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    if (_draggingMinimap) {
        if ((event->buttons() & Qt::LeftButton) != 0) {
            panToMinimapPos(event->position());
        } else {
            _draggingMinimap = false;
        }
        return;
    }

    if (event->buttons() == Qt::NoButton) {
        const QRectF mini = minimapRect();
        const bool over_minimap = _displayMinimap && !mini.isEmpty() && mini.contains(event->position());
        const std::optional<QPoint> hovered_cell = over_minimap ? std::nullopt : cellAt(event->position());
        if (hovered_cell != _hoverCell) {
            _hoverCell = hovered_cell;
            update();
        }
        if (hovered_cell.has_value()) {
            MainWindow::getInstance()->showMessageOnStatusBar(
                MapCellStatusMessage(*state, *hovered_cell, _displayScreenGrid));
        }
        return;
    }

    // Ignore drags that originated outside the map (for example on the overscroll desk).
    if (!_draggingContent) {
        return;
    }

    const QPoint cell = clampedCellAt(event->position());

    if ((event->buttons() == Qt::LeftButton && (_mode == SELECT_MODE || _mode == TEXT_MODE))
        || event->buttons() == Qt::RightButton) {
        _selection.dragTo(_cursorPos, cell, _mapSize.width(), _mapSize.height());
        reportSelectionSize();
        update();
    } else if (event->buttons() == Qt::LeftButton && _mode == PAINT_MODE) {
        if (cell != _lastPaintedCell) {
            _cursorPos = cell;
            _lastPaintedCell = cell;
            state->mapPaint(cell, state->getTileIndex(), _commandMergeable);
            _commandMergeable = true;
        }
    }
}

void MapWidget::mouseReleaseEvent(QMouseEvent* event)
{
    event->accept();
    _commandMergeable = false;
    _draggingMinimap = false;
    _draggingContent = false;
    _lastPaintedCell = QPoint(-1, -1);
}

void MapWidget::leaveEvent(QEvent* event)
{
    if (_hoverCell.has_value()) {
        _hoverCell.reset();
        update();
    }
    ViewportCanvas::leaveEvent(event);
}

void MapWidget::keyPressEvent(QKeyEvent* event)
{
    event->accept();

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    const QPoint old_cursor_pos = _cursorPos;
    const bool old_selecting = _selection.active;
    const QSize old_selecting_size = _selection.size;
    bool space_pressed = false;
    bool is_arrow_key = false;

    QPoint cursor_delta;
    switch (event->key()) {
    case Qt::Key_Left:
        cursor_delta = { -1, 0 };
        is_arrow_key = true;
        break;
    case Qt::Key_Right:
        cursor_delta = { +1, 0 };
        is_arrow_key = true;
        break;
    case Qt::Key_Down:
        cursor_delta = { 0, +1 };
        is_arrow_key = true;
        break;
    case Qt::Key_Up:
        cursor_delta = { 0, -1 };
        is_arrow_key = true;
        break;
    case Qt::Key_Backspace:
    case Qt::Key_Delete: {
        const int raw_space_code = static_cast<int>(ResolveTypedMapScreenCode(*state, 0x20U));
        const int clear_tile = (raw_space_code >= 0 && raw_space_code < state->maxTiles())
            ? raw_space_code
            : 0;
        if (_selection.active) {
            state->mapFillRect(selectedCellRect(), clear_tile);
        } else if (event->key() == Qt::Key_Backspace && _mode == TEXT_MODE) {
            // In Text mode, Backspace steps left before clearing so it deletes the
            // character immediately before the caret rather than the cell ahead of it.
            if (_cursorPos.x() > 0) {
                _cursorPos.rx() -= 1;
            }
            state->mapPaint(_cursorPos, clear_tile, false);
        } else {
            state->mapPaint(_cursorPos, clear_tile, false);
            if (event->key() == Qt::Key_Backspace) {
                cursor_delta = { -1, 0 };
            }
        }
        break;
    }
    case Qt::Key_Escape:
        if (_mode == TEXT_MODE) {
            emit modeChangeRequested(SELECT_MODE);
            return;
        }
        if (_selection.active) {
            _selection.clear();
            reportSelectionSize();
            update();
            return;
        }
        QWidget::keyPressEvent(event);
        return;
    case Qt::Key_Enter:
    case Qt::Key_Return:
        cursor_delta = { -_cursorPos.x(), +1 };
        break;
    case Qt::Key_Space:
        space_pressed = true;
        if (_mode != TEXT_MODE) {
            break;
        }
        Q_FALLTHROUGH();
    default: {
        if ((event->modifiers() & Qt::AltModifier) != 0
            && event->key() >= Qt::Key_0 && event->key() <= Qt::Key_9) {
            const int digit_value = event->key() - Qt::Key_0;
            _altValue = (_altValue == -1) ? digit_value : ((_altValue * 10 + digit_value) & 0xFFFF);
            break;
        }

        // Only Text mode accepts printable characters onto the map; other modes
        // let unmodified single letters bubble up to MainWindow tool shortcuts.
        if (_mode != TEXT_MODE || event->text().isEmpty()
            || (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) != 0) {
            QWidget::keyPressEvent(event);
            return;
        }

        const QByteArray latin1_bytes = event->text().toLatin1();
        if (latin1_bytes.isEmpty()) {
            return;
        }
        const quint8 ascii_code = static_cast<quint8>(static_cast<unsigned char>(latin1_bytes[0]));
        const quint8 screen_code = ResolveTypedMapScreenCode(*state, ascii_code);
        state->mapPaint(_cursorPos, static_cast<int>(screen_code), false);
        cursor_delta = { +1, 0 };
        break;
    }
    }

    bool is_selecting = false;
    if (_mode == SELECT_MODE || _mode == TEXT_MODE) {
        is_selecting = is_arrow_key && ((event->modifiers() & Qt::ShiftModifier) != 0);
    }

    if (_selection.active && !is_selecting) {
        _selection.clear();
    } else if (is_selecting) {
        _selection.stepWithShift(_cursorPos, cursor_delta, _mapSize.width(), _mapSize.height());
    } else {
        _cursorPos += cursor_delta;
        _cursorPos = QPoint(
            std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
            std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));

        MainWindow::getInstance()->showMessageOnStatusBar(
            MapCellStatusMessage(*state, _cursorPos, _displayScreenGrid));
    }

    if (_mode == SELECT_MODE && _cursorPos != old_cursor_pos) {
        state->setTileIndex(state->getTileIndexFromMap(_cursorPos));
    }

    if (_cursorPos != old_cursor_pos
        || _selection.active != old_selecting
        || _selection.size != old_selecting_size) {
        ensureContentVisible(cellContentRect(_cursorPos));
        reportSelectionSize();
        update();
    }

    if ((_mode == PAINT_MODE || _mode == SELECT_MODE) && space_pressed) {
        state->mapPaint(_cursorPos, state->getTileIndex(), false);
    } else if (_mode == FILL_MODE && space_pressed) {
        state->mapFill(_cursorPos, state->getTileIndex());
    }
}

void MapWidget::keyReleaseEvent(QKeyEvent* event)
{
    if (_altValue == -1) {
        ViewportCanvas::keyReleaseEvent(event);
        return;
    }

    event->accept();
    if ((event->modifiers() & Qt::AltModifier) == 0) {
        if (State* state = _activeState.data()) {
            state->mapPaint(_cursorPos, _altValue, false);
            _cursorPos += { +1, 0 };
            _cursorPos = QPoint(
                std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
                std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
            ensureContentVisible(cellContentRect(_cursorPos));
        }
        _altValue = -1;
    }
}

std::optional<QPoint> MapWidget::cellAt(const QPointF& pos) const
{
    if (!isInsideContent(pos)) {
        return std::nullopt;
    }
    return clampedCellAt(pos);
}

QPoint MapWidget::clampedCellAt(const QPointF& pos) const
{
    const QPointF content_point = contentPointAt(pos);
    const qreal tile_pixel_width = static_cast<qreal>(std::max(1, _tileSize.width())) * 8.0;
    const qreal tile_pixel_height = static_cast<qreal>(std::max(1, _tileSize.height())) * 8.0;

    const int raw_col = static_cast<int>(std::floor((content_point.x() - kOffset) / tile_pixel_width));
    const int raw_row = static_cast<int>(std::floor((content_point.y() - kOffset) / tile_pixel_height));

    return QPoint(
        std::clamp(raw_col, 0, std::max(0, _mapSize.width() - 1)),
        std::clamp(raw_row, 0, std::max(0, _mapSize.height() - 1)));
}

QRectF MapWidget::cellContentRect(const QPoint& cell) const
{
    const qreal tile_pixel_width = static_cast<qreal>(std::max(1, _tileSize.width())) * 8.0;
    const qreal tile_pixel_height = static_cast<qreal>(std::max(1, _tileSize.height())) * 8.0;
    return QRectF(
        static_cast<qreal>(cell.x()) * tile_pixel_width + kOffset,
        static_cast<qreal>(cell.y()) * tile_pixel_height + kOffset,
        tile_pixel_width,
        tile_pixel_height);
}

void MapWidget::reportSelectionSize()
{
    // A 1x1 "selection" is just the cursor; report it as no selection.
    const QSize selection_size = _selection.active ? selectedCellRect().size() : QSize();
    if (selection_size == _reportedSelectionSize) {
        return;
    }
    _reportedSelectionSize = selection_size;
    emit selectionSizeChanged(selection_size);
}

QRectF MapWidget::minimapRect() const
{
    const QSizeF content = contentSize();
    if (!_displayMinimap || content.isEmpty()
        || width() < kMinimapMinCanvasWidth || height() < kMinimapMinCanvasHeight) {
        return QRectF();
    }

    const qreal scale = std::min(kMinimapMaxWidth / content.width(), kMinimapMaxHeight / content.height());
    const qreal mini_w = std::max(24.0, content.width() * scale);
    const qreal mini_h = std::max(16.0, content.height() * scale);
    return QRectF(
        static_cast<qreal>(width()) - mini_w - kMinimapMarginPx,
        static_cast<qreal>(height()) - mini_h - kMinimapMarginPx,
        mini_w,
        mini_h);
}

void MapWidget::syncMinimapImage(const State& state)
{
    const int map_w = std::max(1, _mapSize.width());
    const int map_h = std::max(1, _mapSize.height());
    const int thumb_w = std::min(map_w, static_cast<int>(kMinimapMaxWidth));
    const int thumb_h = std::min(map_h, static_cast<int>(kMinimapMaxHeight));
    const int active_palette = Palette::activePalette();
    if (!_minimapDirty
        && _minimapPaletteIndex == active_palette
        && _minimapImage.width() == thumb_w
        && _minimapImage.height() == thumb_h) {
        return;
    }

    if (!EnsureTileScratchBuffer(_minimapImage, thumb_w, thumb_h)) {
        return;
    }

    const bool use_per_char_colors = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
    const QRgb bg_rgb = Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND)).rgb();

    // Sample one representative pixel per minimap pixel in O(thumb_w * thumb_h)
    // without allocating or touching `_atlasCache`, preserving exact VIC-II colors
    // across all five display modes (including Bitmap PER_CHAR).
    for (int ty = 0; ty < thumb_h; ++ty) {
        const int cell_y = std::clamp((ty * map_h) / thumb_h, 0, map_h - 1);
        QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(_minimapImage.scanLine(ty)));
        for (int tx = 0; tx < thumb_w; ++tx) {
            const int cell_x = std::clamp((tx * map_w) / thumb_w, 0, map_w - 1);
            const QPoint cell(cell_x, cell_y);
            const int tile_index = state.getTileIndexFromMap(cell);
            scanline[tx] = DocumentImageRenderer::sampleTileCenterPixel(
                state, tile_index, cell, use_per_char_colors, bg_rgb);
        }
    }
    _minimapDirty = false;
    _minimapPaletteIndex = active_palette;
}

void MapWidget::paintMinimap(QPainter& painter, const State& state)
{
    const QRectF mini = minimapRect();
    const QSizeF content = contentSize();
    if (mini.isEmpty() || content.isEmpty()) {
        return;
    }

    syncMinimapImage(state);

    painter.save();
    // Backdrop frame around the minimap.
    painter.setPen(QPen(QColor(255, 255, 255, 90), 1.0));
    painter.setBrush(QColor(16, 16, 20, 210));
    painter.drawRoundedRect(mini.adjusted(-3.0, -3.0, 3.0, 3.0), 3.0, 3.0);

    painter.drawImage(mini, _minimapImage);

    // Draw screen-grid dividers inside the minimap only when spacing stays readable.
    if (_displayScreenGrid) {
        const bool draw_v_mini = ((kC64ScreenWidthPx / content.width()) * mini.width()) >= kMinGridSpacingScreenPx;
        const bool draw_h_mini = ((kC64ScreenHeightPx / content.height()) * mini.height()) >= kMinGridSpacingScreenPx;
        if (draw_v_mini || draw_h_mini) {
            painter.setPen(QPen(QColor(255, 200, 64, 150), 1.0));
            if (draw_v_mini) {
                for (qreal sx = kC64ScreenWidthPx; sx < content.width(); sx += kC64ScreenWidthPx) {
                    const qreal px = mini.left() + (sx / content.width()) * mini.width();
                    painter.drawLine(QPointF(px, mini.top()), QPointF(px, mini.bottom()));
                }
            }
            if (draw_h_mini) {
                for (qreal sy = kC64ScreenHeightPx; sy < content.height(); sy += kC64ScreenHeightPx) {
                    const qreal py = mini.top() + (sy / content.height()) * mini.height();
                    painter.drawLine(QPointF(mini.left(), py), QPointF(mini.right(), py));
                }
            }
        }
    }

    // Highlight the visible viewport rectangle clipped to the minimap bounds.
    const QRectF visible = visibleContentRect();
    const QRectF view_mini(
        mini.left() + (visible.left() / content.width()) * mini.width(),
        mini.top() + (visible.top() / content.height()) * mini.height(),
        (visible.width() / content.width()) * mini.width(),
        (visible.height() / content.height()) * mini.height());
    const QRectF clipped_view = view_mini.intersected(mini);
    if (!clipped_view.isEmpty()) {
        painter.setPen(QPen(QColor(149, 195, 244, 245), 1.5));
        painter.setBrush(QColor(149, 195, 244, 48));
        painter.drawRect(clipped_view);
    }
    painter.restore();
}

void MapWidget::panToMinimapPos(const QPointF& screen_pos)
{
    const QRectF mini = minimapRect();
    const QSizeF content = contentSize();
    if (mini.isEmpty() || content.isEmpty()) {
        return;
    }

    const qreal norm_x = std::clamp((screen_pos.x() - mini.left()) / mini.width(), 0.0, 1.0);
    const qreal norm_y = std::clamp((screen_pos.y() - mini.top()) / mini.height(), 0.0, 1.0);
    centerOnContentPoint(QPointF(norm_x * content.width(), norm_y * content.height()));
}
