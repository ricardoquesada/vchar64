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

#include "canvaspainting.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include <QColor>
#include <QPainter>
#include <QPen>
#include <QRect>
#include <QString>

#include "core/documentimagerenderer.h"
#include "core/gridselection.h"
#include "core/materialpalette.h"
#include "core/tileatlascache.h"
#include "state.h"

namespace vchar64::ui {

namespace {

    // Resolves the tile index rendered at logical grid coordinate `cell`,
    // returning `-1` for out-of-range trailing tileset slots.
    [[nodiscard]] int ResolveGridCellTile(
        const TileGridPaintParams& params,
        const QPoint& cell,
        int bank_index) noexcept
    {
        if (params.isTilesetGrid) {
            const int tile_index = cell.y() * params.gridSize.width() + cell.x();
            return (tile_index >= 0 && tile_index < params.maxTiles) ? tile_index : -1;
        }

        const int raw_tile = params.state->getTileIndexFromMap(cell);
        if (params.animatedTileLutsByBank != nullptr
            && bank_index >= 0
            && static_cast<size_t>(bank_index) < params.animatedTileLutsByBank->size()) {
            const std::vector<uint16_t>& bank_lut = (*params.animatedTileLutsByBank)[static_cast<size_t>(bank_index)];
            if (raw_tile >= 0 && static_cast<size_t>(raw_tile) < bank_lut.size()) {
                return static_cast<int>(bank_lut[static_cast<size_t>(raw_tile)]);
            }
        } else if (params.animatedTileLut != nullptr
            && !params.animatedTileLut->empty()
            && raw_tile >= 0
            && static_cast<size_t>(raw_tile) < params.animatedTileLut->size()) {
            return static_cast<int>((*params.animatedTileLut)[static_cast<size_t>(raw_tile)]);
        }
        return raw_tile;
    }

} // namespace

bool EnsureCanvasScratchBuffer(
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

void PaintCrtContentScanlines(
    QPainter& painter,
    qreal left,
    qreal width,
    int first_pixel_y,
    int last_pixel_y)
{
    if (width <= 0.0 || first_pixel_y >= last_pixel_y) {
        return;
    }
    const QColor scanline_color(0, 0, 0, 56);
    painter.setPen(Qt::NoPen);
    painter.setBrush(scanline_color);
    for (int pixel_y = first_pixel_y; pixel_y < last_pixel_y; ++pixel_y) {
        painter.fillRect(
            QRectF(left, static_cast<qreal>(pixel_y) + 0.65, width, 0.35),
            scanline_color);
    }
}

void RenderTileGridToBuffer(
    const TileGridPaintParams& params,
    QImage& target_buffer)
{
    if (params.state == nullptr || target_buffer.isNull()) {
        return;
    }

    const int tile_pixel_width = params.tileWidth * 8;
    const int tile_pixel_height = params.tileHeight * 8;

    if (params.isTilesetGrid) {
        target_buffer.fill(params.backgroundRgba);
    }

    const bool has_multi_banks = !params.isTilesetGrid && (params.state->bankCount() > 1);
    const int active_bank = params.state->activeBankIndex();

    if (params.useDirectViewport || params.atlasCache == nullptr) {
        const bool is_bitmap_mode = params.state->isBitmapMode();
        const bool has_room_overrides = !params.isTilesetGrid
            && params.state->roomGrid().enabled
            && params.state->hasRoomColorOverrides();
        for (int row = params.startRow; row < params.endRow; ++row) {
            for (int col = params.startCol; col < params.endCol; ++col) {
                const QPoint cell(col, row);
                const int cell_bank = has_multi_banks
                    ? params.state->effectiveBankForCell(cell)
                    : active_bank;
                const int tile_index = ResolveGridCellTile(params, cell, cell_bank);
                if (tile_index < 0) {
                    continue;
                }
                const int forced_foreground = params.usePerCharColors
                    ? params.state->getColorFromMap(cell)
                    : -1;
                const int forced_screen_color = (params.usePerCharColors && is_bitmap_mode)
                    ? params.state->getScreenColorFromMap(cell)
                    : -1;
                const int room_index = has_room_overrides
                    ? params.state->roomIndexForCell(cell)
                    : -1;
                DocumentImageRenderer::drawTileToImage(
                    *params.state,
                    target_buffer,
                    (col - params.startCol) * tile_pixel_width,
                    (row - params.startRow) * tile_pixel_height,
                    tile_index,
                    params.tileWidth,
                    params.tileHeight,
                    false,
                    forced_foreground,
                    forced_screen_color,
                    room_index,
                    cell_bank);
            }
        }
        return;
    }

    QPainter buffer_painter(&target_buffer);
    const QImage& base_atlas = params.atlasCache->atlasImage();
    std::array<const QImage*, 16> color_atlases { };
    const bool has_room_overrides = !params.isTilesetGrid
        && params.state->roomGrid().enabled
        && params.state->hasRoomColorOverrides();
    const bool is_bitmap_mode = params.state->isBitmapMode();
    QImage room_tile_scratch;
    bool has_cached_room_tile = false;
    int cached_room_tile_index = -1;
    int cached_room_id = -1;
    int cached_room_bank = -1;
    int cached_room_fg = -1;
    int cached_room_screen = -1;
    for (int row = params.startRow; row < params.endRow; ++row) {
        for (int col = params.startCol; col < params.endCol; ++col) {
            const QPoint cell(col, row);
            const int cell_bank = has_multi_banks
                ? params.state->effectiveBankForCell(cell)
                : active_bank;
            const int tile_index = ResolveGridCellTile(params, cell, cell_bank);
            if (tile_index < 0) {
                continue;
            }
            const int room_index = has_room_overrides
                ? params.state->roomIndexForCell(cell)
                : -1;
            const bool needs_scratch = (cell_bank != active_bank)
                || (has_room_overrides && params.state->roomColorOverride(-1, room_index) != nullptr);
            if (needs_scratch) {
                if (EnsureCanvasScratchBuffer(room_tile_scratch, tile_pixel_width, tile_pixel_height)) {
                    const int forced_foreground = params.usePerCharColors
                        ? params.state->getColorFromMap(cell)
                        : -1;
                    const int forced_screen_color = (params.usePerCharColors && is_bitmap_mode)
                        ? params.state->getScreenColorFromMap(cell)
                        : -1;
                    if (!has_cached_room_tile
                        || tile_index != cached_room_tile_index
                        || room_index != cached_room_id
                        || cell_bank != cached_room_bank
                        || forced_foreground != cached_room_fg
                        || forced_screen_color != cached_room_screen) {
                        DocumentImageRenderer::drawTileToImage(
                            *params.state,
                            room_tile_scratch,
                            0,
                            0,
                            tile_index,
                            params.tileWidth,
                            params.tileHeight,
                            false,
                            forced_foreground,
                            forced_screen_color,
                            room_index,
                            cell_bank);
                        has_cached_room_tile = true;
                        cached_room_tile_index = tile_index;
                        cached_room_id = room_index;
                        cached_room_bank = cell_bank;
                        cached_room_fg = forced_foreground;
                        cached_room_screen = forced_screen_color;
                    }
                    buffer_painter.drawImage(
                        QRect(
                            (col - params.startCol) * tile_pixel_width,
                            (row - params.startRow) * tile_pixel_height,
                            tile_pixel_width,
                            tile_pixel_height),
                        room_tile_scratch);
                }
                continue;
            }
            const QImage* atlas = &base_atlas;
            if (params.usePerCharColors) {
                const size_t color_index = static_cast<size_t>(
                    static_cast<unsigned int>(params.state->getColorFromMap(cell)) & 0x0FU);
                if (color_atlases[color_index] == nullptr) {
                    color_atlases[color_index] = &params.atlasCache->atlasImageForColor(
                        *params.state,
                        static_cast<int>(color_index));
                }
                atlas = color_atlases[color_index];
            }
            if (atlas != nullptr && !atlas->isNull()) {
                buffer_painter.drawImage(
                    QRect(
                        (col - params.startCol) * tile_pixel_width,
                        (row - params.startRow) * tile_pixel_height,
                        tile_pixel_width,
                        tile_pixel_height),
                    *atlas,
                    params.atlasCache->sourceRectForTile(tile_index));
            }
        }
    }
    buffer_painter.end();
}

void PaintTileGridNonCrt(
    QPainter& painter,
    const TileGridPaintParams& params,
    const TileGridScratchBuffers& buffers)
{
    if (params.state == nullptr
        || params.startCol >= params.endCol
        || params.startRow >= params.endRow) {
        return;
    }

    const int tile_pixel_width = params.tileWidth * 8;
    const int tile_pixel_height = params.tileHeight * 8;

    if (params.useZoomedOutSampler) {
        if (buffers.zoomedOut == nullptr) {
            return;
        }
        const int visible_cols = params.endCol - params.startCol;
        const int visible_rows = params.endRow - params.startRow;
        const qreal region_left = static_cast<qreal>(params.startCol * tile_pixel_width);
        const qreal region_top = static_cast<qreal>(params.startRow * tile_pixel_height);
        const qreal region_width = static_cast<qreal>(visible_cols * tile_pixel_width);
        const qreal region_height = static_cast<qreal>(visible_rows * tile_pixel_height);
        const int sample_width = std::clamp(
            static_cast<int>(std::ceil(region_width * params.zoom)),
            1,
            std::max(1, params.viewportWidth));
        const int sample_height = std::clamp(
            static_cast<int>(std::ceil(region_height * params.zoom)),
            1,
            std::max(1, params.viewportHeight));

        if (!EnsureCanvasScratchBuffer(*buffers.zoomedOut, sample_width, sample_height)) {
            return;
        }
        for (int sample_y = 0; sample_y < sample_height; ++sample_y) {
            const int row = std::clamp(
                params.startRow + ((sample_y * visible_rows) / sample_height),
                0,
                params.gridSize.height() - 1);
            QRgb* const scanline = static_cast<QRgb*>(
                static_cast<void*>(buffers.zoomedOut->scanLine(sample_y)));
            for (int sample_x = 0; sample_x < sample_width; ++sample_x) {
                const int col = std::clamp(
                    params.startCol + ((sample_x * visible_cols) / sample_width),
                    0,
                    params.gridSize.width() - 1);
                const QPoint cell(col, row);
                const int cell_bank = (!params.isTilesetGrid && params.state->bankCount() > 1)
                    ? params.state->effectiveBankForCell(cell)
                    : params.state->activeBankIndex();
                const int tile_index = ResolveGridCellTile(params, cell, cell_bank);
                if (tile_index < 0) {
                    scanline[sample_x] = params.backgroundRgb;
                } else {
                    scanline[sample_x] = DocumentImageRenderer::sampleTileCenterPixel(
                        *params.state,
                        tile_index,
                        cell,
                        params.usePerCharColors,
                        params.backgroundRgb);
                }
            }
        }
        painter.drawImage(
            QRectF(region_left, region_top, region_width, region_height),
            *buffers.zoomedOut);
        return;
    }

    const bool has_room_overrides = !params.isTilesetGrid
        && params.state->roomGrid().enabled
        && params.state->hasRoomColorOverrides();
    const bool has_multi_banks = !params.isTilesetGrid && (params.state->bankCount() > 1);
    const int active_bank = params.state->activeBankIndex();

    if (params.useDirectViewport || params.atlasCache == nullptr) {
        QImage* const scratch_buffer = params.useMicroThumbnail ? buffers.tileMicro : buffers.tile;
        const int scratch_width = params.useMicroThumbnail ? params.tileWidth : tile_pixel_width;
        const int scratch_height = params.useMicroThumbnail ? params.tileHeight : tile_pixel_height;
        if (scratch_buffer == nullptr
            || !EnsureCanvasScratchBuffer(*scratch_buffer, scratch_width, scratch_height)) {
            return;
        }

        const bool is_bitmap_mode = params.state->isBitmapMode();
        bool has_cached_cell = false;
        int cached_tile_index = -1;
        int cached_room_index = -1;
        int cached_bank_index = -1;
        int cached_forced_foreground = -1;
        int cached_forced_screen = -1;

        for (int row = params.startRow; row < params.endRow; ++row) {
            const qreal dest_y = static_cast<qreal>(row * tile_pixel_height);
            for (int col = params.startCol; col < params.endCol; ++col) {
                const QPoint cell(col, row);
                const int cell_bank = has_multi_banks
                    ? params.state->effectiveBankForCell(cell)
                    : active_bank;
                const int tile_index = ResolveGridCellTile(params, cell, cell_bank);
                if (tile_index < 0) {
                    continue;
                }
                const int forced_foreground = params.usePerCharColors
                    ? params.state->getColorFromMap(cell)
                    : -1;
                const int forced_screen = (params.usePerCharColors && is_bitmap_mode)
                    ? params.state->getScreenColorFromMap(cell)
                    : -1;
                const int room_index = has_room_overrides
                    ? params.state->roomIndexForCell(cell)
                    : -1;
                // Reuse the scratch image across consecutive identical cells (such as blank runs).
                if (!has_cached_cell
                    || tile_index != cached_tile_index
                    || room_index != cached_room_index
                    || cell_bank != cached_bank_index
                    || forced_foreground != cached_forced_foreground
                    || forced_screen != cached_forced_screen) {
                    if (params.useMicroThumbnail) {
                        DocumentImageRenderer::rasterizeTileMicroThumbnail(
                            *params.state,
                            *scratch_buffer,
                            tile_index,
                            params.tileWidth,
                            params.tileHeight,
                            forced_foreground,
                            forced_screen,
                            params.backgroundRgba,
                            room_index,
                            cell_bank);
                    } else {
                        DocumentImageRenderer::drawTileToImage(
                            *params.state,
                            *scratch_buffer,
                            0,
                            0,
                            tile_index,
                            params.tileWidth,
                            params.tileHeight,
                            false,
                            forced_foreground,
                            forced_screen,
                            room_index,
                            cell_bank);
                    }
                    has_cached_cell = true;
                    cached_tile_index = tile_index;
                    cached_room_index = room_index;
                    cached_bank_index = cell_bank;
                    cached_forced_foreground = forced_foreground;
                    cached_forced_screen = forced_screen;
                }
                painter.drawImage(
                    QRectF(
                        static_cast<qreal>(col * tile_pixel_width),
                        dest_y,
                        static_cast<qreal>(tile_pixel_width),
                        static_cast<qreal>(tile_pixel_height)),
                    *scratch_buffer);
            }
        }
        return;
    }

    // Cache each accessed C64 color sheet for the duration of this paint call so
    // `atlasImageForColor` runs context validation at most 16 times per repaint.
    // Rooms with an active per-room color override (RCOL) or cells using a
    // non-active charset bank bypass the shared atlas and rasterize through the
    // scratch tile buffer with consecutive-cell caching.
    const QImage& base_atlas = params.atlasCache->atlasImage();
    std::array<const QImage*, 16> color_atlases { };
    QImage* const room_scratch = (has_room_overrides || has_multi_banks)
        ? (params.useMicroThumbnail ? buffers.tileMicro : buffers.tile)
        : nullptr;
    const int room_scratch_w = params.useMicroThumbnail ? params.tileWidth : tile_pixel_width;
    const int room_scratch_h = params.useMicroThumbnail ? params.tileHeight : tile_pixel_height;
    const bool is_bitmap_mode = params.state->isBitmapMode();
    bool has_cached_room_cell = false;
    int cached_room_tile_index = -1;
    int cached_room_id = -1;
    int cached_room_bank = -1;
    int cached_room_fg = -1;
    int cached_room_screen = -1;
    for (int row = params.startRow; row < params.endRow; ++row) {
        const qreal dest_y = static_cast<qreal>(row * tile_pixel_height);
        for (int col = params.startCol; col < params.endCol; ++col) {
            const QPoint cell(col, row);
            const int cell_bank = has_multi_banks
                ? params.state->effectiveBankForCell(cell)
                : active_bank;
            const int tile_index = ResolveGridCellTile(params, cell, cell_bank);
            if (tile_index < 0) {
                continue;
            }
            const int room_index = has_room_overrides
                ? params.state->roomIndexForCell(cell)
                : -1;
            const bool needs_scratch = (cell_bank != active_bank)
                || (has_room_overrides && params.state->roomColorOverride(-1, room_index) != nullptr);
            if (needs_scratch && room_scratch != nullptr) {
                if (EnsureCanvasScratchBuffer(*room_scratch, room_scratch_w, room_scratch_h)) {
                    const int forced_foreground = params.usePerCharColors
                        ? params.state->getColorFromMap(cell)
                        : -1;
                    const int forced_screen = (params.usePerCharColors && is_bitmap_mode)
                        ? params.state->getScreenColorFromMap(cell)
                        : -1;
                    if (!has_cached_room_cell
                        || tile_index != cached_room_tile_index
                        || room_index != cached_room_id
                        || cell_bank != cached_room_bank
                        || forced_foreground != cached_room_fg
                        || forced_screen != cached_room_screen) {
                        if (params.useMicroThumbnail) {
                            DocumentImageRenderer::rasterizeTileMicroThumbnail(
                                *params.state,
                                *room_scratch,
                                tile_index,
                                params.tileWidth,
                                params.tileHeight,
                                forced_foreground,
                                forced_screen,
                                params.backgroundRgba,
                                room_index,
                                cell_bank);
                        } else {
                            DocumentImageRenderer::drawTileToImage(
                                *params.state,
                                *room_scratch,
                                0,
                                0,
                                tile_index,
                                params.tileWidth,
                                params.tileHeight,
                                false,
                                forced_foreground,
                                forced_screen,
                                room_index,
                                cell_bank);
                        }
                        has_cached_room_cell = true;
                        cached_room_tile_index = tile_index;
                        cached_room_id = room_index;
                        cached_room_bank = cell_bank;
                        cached_room_fg = forced_foreground;
                        cached_room_screen = forced_screen;
                    }
                    painter.drawImage(
                        QRectF(
                            static_cast<qreal>(col * tile_pixel_width),
                            dest_y,
                            static_cast<qreal>(tile_pixel_width),
                            static_cast<qreal>(tile_pixel_height)),
                        *room_scratch);
                }
                continue;
            }
            const QImage* atlas = &base_atlas;
            if (params.usePerCharColors) {
                const size_t color_index = static_cast<size_t>(
                    static_cast<unsigned int>(params.state->getColorFromMap(cell)) & 0x0FU);
                if (color_atlases[color_index] == nullptr) {
                    color_atlases[color_index] = &params.atlasCache->atlasImageForColor(
                        *params.state,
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
                    params.atlasCache->sourceRectForTile(tile_index));
            }
        }
    }
}

void PaintMaterialVisionCharCell(
    QPainter& painter,
    const QRectF& char_rect,
    uint8_t material_id,
    const vchar64::MaterialPalette& palette,
    bool draw_labels)
{
    QColor overlay = palette.colorForId(material_id);
    if (overlay.alpha() == 0) {
        return;
    }
    overlay.setAlpha(120);
    painter.fillRect(char_rect, overlay);
    if (draw_labels) {
        painter.setPen(QColor(255, 255, 255, 230));
        painter.drawText(
            char_rect,
            Qt::AlignCenter,
            QString::number(static_cast<int>(material_id), 16).toUpper());
        painter.setPen(Qt::NoPen);
    }
}

void PaintGridFocusFrame(
    QPainter& painter,
    int char_columns,
    int char_rows,
    int offset)
{
    QPen focus_pen;
    focus_pen.setColor({ 149, 195, 244, 255 });
    focus_pen.setWidthF(3.0);
    focus_pen.setCosmetic(true);
    focus_pen.setStyle(Qt::PenStyle::SolidLine);
    painter.setPen(focus_pen);

    const int left = offset - 1;
    const int top = offset - 1;
    const int right = char_columns * 8 + offset;
    const int bottom = char_rows * 8 + offset;
    painter.drawLine(left, top, left, bottom);
    painter.drawLine(right, top, right, bottom);
    painter.drawLine(left, top, right, top);
    painter.drawLine(left, bottom, right, bottom);
}

void PaintGridSelectionMarquee(
    QPainter& painter,
    const vchar64::GridSelection& selection,
    const QPoint& cursor_pos,
    int cell_pixel_width,
    int cell_pixel_height,
    int offset)
{
    QPen selection_pen;
    selection_pen.setColor({ 149, 195, 244, 255 });
    selection_pen.setWidthF(2.0);
    selection_pen.setCosmetic(true);
    selection_pen.setStyle(Qt::PenStyle::SolidLine);
    painter.setPen(selection_pen);

    if (selection.active) {
        const QRect selection_rect = selection.normalizedRect(cursor_pos);
        painter.setBrush(QColor(149, 195, 244, 64));
        painter.drawRect(
            selection_rect.x() * cell_pixel_width + offset,
            selection_rect.y() * cell_pixel_height + offset,
            selection_rect.width() * cell_pixel_width,
            selection_rect.height() * cell_pixel_height);
    } else {
        painter.setBrush(QColor(128, 0, 0, 0));
        painter.drawRect(
            cursor_pos.x() * cell_pixel_width + offset,
            cursor_pos.y() * cell_pixel_height + offset,
            cell_pixel_width,
            cell_pixel_height);
    }
}

} // namespace vchar64::ui
