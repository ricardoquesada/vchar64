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

// TileAtlasCache-backed 40x25 Screen RAM preview painter for VICE .vsf snapshot import.
//
// Clears the exposed device-coordinate event->rect() before applying any logical
// scale transform, then blits each (col, row) map cell from ImportVICEDialog::atlasCache().

#include "importvicescreenramwidget.h"

#include <array>
#include <cstddef>

#include <QColor>
#include <QImage>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPoint>
#include <QPointF>
#include <QRectF>

#include "core/tileatlascache.h"
#include "importvicedialog.h"
#include "state.h"

namespace {

constexpr int kPixelSize = 1;
constexpr int kColumns = 40;
constexpr int kRows = 25;
constexpr int kOffset = 0;

} // namespace

ImportVICEScreenRAMWidget::ImportVICEScreenRAMWidget(QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(
        kPixelSize * kColumns * 8 + kOffset * 2,
        kPixelSize * kRows * 8 + kOffset * 2);
}

void ImportVICEScreenRAMWidget::setDisplayGrid(bool enabled)
{
    if (enabled != _displayGrid) {
        _displayGrid = enabled;
        update();
    }
}

void ImportVICEScreenRAMWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);

    // Fill the exposed device-coordinate rectangle before applying scale transform.
    painter.fillRect(event->rect(), QWidget::palette().color(QWidget::backgroundRole()));

    if (_parentDialog == nullptr) {
        return;
    }

    const State* state = _parentDialog->previewState();
    if (state == nullptr) {
        return;
    }

    painter.scale(kPixelSize, kPixelSize);
    painter.setBrush(QColor(0, 0, 0));
    painter.setPen(Qt::NoPen);

    // Cache each accessed C64 color sheet for the duration of this paintEvent so
    // `atlasImageForColor` validates context at most 16 times per repaint.
    TileAtlasCache& atlas_cache = _parentDialog->atlasCache();
    const bool use_per_char_colors = (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
    const QImage& base_atlas = atlas_cache.atlasImage();
    std::array<const QImage*, 16> color_atlases { };
    for (int row = 0; row < kRows; ++row) {
        for (int col = 0; col < kColumns; ++col) {
            const QPoint cell(col, row);
            const int tile_index = state->getTileIndexFromMap(cell);
            const QImage* atlas = &base_atlas;
            if (use_per_char_colors) {
                const size_t color_index = static_cast<size_t>(
                    static_cast<unsigned int>(state->getColorFromMap(cell)) & 0x0FU);
                if (color_atlases[color_index] == nullptr) {
                    color_atlases[color_index] = &atlas_cache.atlasImageForColor(*state, static_cast<int>(color_index));
                }
                atlas = color_atlases[color_index];
            }
            const QRectF dest_rect(
                static_cast<qreal>(col * 8 + kOffset),
                static_cast<qreal>(row * 8 + kOffset),
                8.0,
                8.0);
            painter.drawImage(dest_rect, *atlas, QRectF(atlas_cache.sourceRectForTile(tile_index)));
        }
    }

    if (_displayGrid) {
        QPen grid_pen = painter.pen();
        grid_pen.setColor(QColor(0, 128, 0));
        grid_pen.setStyle(Qt::DashLine);
        grid_pen.setWidthF(1.0 / static_cast<qreal>(kPixelSize));
        painter.setPen(grid_pen);

        for (int row = 0; row <= kRows; ++row) {
            painter.drawLine(
                QPointF(static_cast<qreal>(kOffset), static_cast<qreal>(row * 8 + kOffset)),
                QPointF(static_cast<qreal>(kColumns * 8 + kOffset), static_cast<qreal>(row * 8 + kOffset)));
        }

        for (int col = 0; col <= kColumns; ++col) {
            painter.drawLine(
                QPointF(static_cast<qreal>(col * 8 + kOffset), static_cast<qreal>(kOffset)),
                QPointF(static_cast<qreal>(col * 8 + kOffset), static_cast<qreal>(kRows * 8 + kOffset)));
        }
    }
}
