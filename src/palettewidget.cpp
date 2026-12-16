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

// PaletteWidget implementation for 16-color VIC-II swatch rendering and selection.

#include "palettewidget.h"

#include <algorithm>
#include <cstddef>

#include <QColor>
#include <QFont>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPoint>
#include <QRect>
#include <QResizeEvent>
#include <QRgb>
#include <QSize>
#include <QString>
#include <QWidget>

#include "core/indexformat.h"
#include "mainwindow.h"
#include "palette.h"
#include "state.h"

namespace {

constexpr int kDefaultSwatchWidth = 24;
constexpr int kDefaultSwatchHeight = 16;
constexpr int kColumns = 8;
constexpr int kRows = 2;

// Maps widget-local coordinates `position` into a clamped C64 color index (`0..15`)
// for the `kColumns x kRows` swatch grid, respecting luminance order when enabled.
[[nodiscard]] int ColorIndexAtPosition(
    const QPoint& position,
    const QSize& swatch_size,
    bool luminance_order) noexcept
{
    const int safe_width = std::max(1, swatch_size.width());
    const int safe_height = std::max(1, swatch_size.height());
    const int column = std::clamp(position.x() / safe_width, 0, kColumns - 1);
    const int row = std::clamp(position.y() / safe_height, 0, kRows - 1);
    const int slot = kColumns * row + column;
    return luminance_order ? Palette::kLuminanceOrder[static_cast<size_t>(slot)] : slot;
}

} // namespace

PaletteWidget::PaletteWidget(QWidget* parent)
    : QWidget(parent)
    , _pixelSize(kDefaultSwatchWidth, kDefaultSwatchHeight)
    , _sizeHint(_pixelSize.width() * kColumns, _pixelSize.height() * kRows)
{
    setMinimumSize(_sizeHint);
    setMouseTracking(true);
}

void PaletteWidget::setActiveState(State* state)
{
    if (_activeState == state) {
        return;
    }

    _activeState = state;
    update();
}

void PaletteWidget::setLuminanceOrder(bool enabled)
{
    if (_luminanceOrder == enabled) {
        return;
    }
    _luminanceOrder = enabled;
    update();
}

void PaletteWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);

    painter.fillRect(event->rect(), QWidget::palette().color(QWidget::backgroundRole()));

    int current_color = 0;
    int selected_pen = State::PEN_BACKGROUND;
    const State* state = _activeState.data();
    if (state != nullptr) {
        selected_pen = state->getSelectedPen();
        current_color = (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF)
            ? state->getColorForPenForChar(selected_pen, state->getCharIndex())
            : state->getColorForPen(selected_pen, state->getTileIndex());
    }

    QPen selection_pen;
    selection_pen.setColor(Qt::red);
    selection_pen.setWidth(3);
    selection_pen.setStyle(Qt::PenStyle::DotLine);

    const bool show_multicolor_foreground_hint = (selected_pen == State::PEN_FOREGROUND
        && state != nullptr
        && state->isMulticolorMode());
    const bool use_luminance_order = _luminanceOrder && !show_multicolor_foreground_hint;

    QFont label_font;
    if (show_multicolor_foreground_hint) {
        label_font = painter.font();
        label_font.setPixelSize(std::clamp(_pixelSize.height() - 5, 7, 11));
        label_font.setBold(true);
    }

    for (int row = 0; row < kRows; ++row) {
        for (int col = 0; col < kColumns; ++col) {
            const int slot = kColumns * row + col;
            const int swatch_color_index = use_luminance_order
                ? Palette::kLuminanceOrder[static_cast<size_t>(slot)]
                : slot;

            if (swatch_color_index == current_color) {
                painter.setPen(selection_pen);
            } else {
                painter.setPen(Qt::PenStyle::NoPen);
            }

            // In VIC-II Multicolor mode, Color RAM bit 3 selects Multicolor (8..15) vs Hi-Res (0..7)
            // while bits 0..2 select the actual foreground color (0..7).
            int displayed_color = swatch_color_index;
            if (show_multicolor_foreground_hint) {
                displayed_color %= 8;
            }
            const QColor swatch_color = Palette::getColor(displayed_color);
            painter.setBrush(swatch_color);

            const QRect swatch_rect(
                col * _pixelSize.width(),
                row * _pixelSize.height(),
                _pixelSize.width() - 1,
                _pixelSize.height() - 1);
            painter.drawRect(swatch_rect);

            if (show_multicolor_foreground_hint) {
                painter.setFont(label_font);
                painter.setPen(qGray(swatch_color.rgb()) > 128 ? Qt::black : Qt::white);
                painter.drawText(swatch_rect, Qt::AlignCenter, (row == 0) ? QStringLiteral("H") : QStringLiteral("M"));
            }
        }
    }

    if (show_multicolor_foreground_hint) {
        QPen divider_pen(QWidget::palette().color(QWidget::foregroundRole()));
        divider_pen.setWidth(1);
        painter.setPen(divider_pen);
        const int divider_y = _pixelSize.height() - 1;
        painter.drawLine(0, divider_y, kColumns * _pixelSize.width() - 1, divider_y);
    }
}

void PaletteWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    event->accept();

    const State* const state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    const bool use_luminance_order = _luminanceOrder
        && !(state->getSelectedPen() == State::PEN_FOREGROUND && state->isMulticolorMode());
    const int color_index = ColorIndexAtPosition(event->pos(), _pixelSize, use_luminance_order);
    const int selected_pen = state->getSelectedPen();
    MainWindow::getInstance()->applyPaletteColor(selected_pen, color_index);
    update();
}

void PaletteWidget::mouseMoveEvent(QMouseEvent* event)
{
    event->accept();

    if (event->buttons() != Qt::NoButton) {
        return;
    }

    const State* const state = _activeState.data();
    const bool use_luminance_order = _luminanceOrder
        && !(state != nullptr && state->getSelectedPen() == State::PEN_FOREGROUND && state->isMulticolorMode());
    const int color_index = ColorIndexAtPosition(event->pos(), _pixelSize, use_luminance_order);
    if (state != nullptr && state->getSelectedPen() == State::PEN_FOREGROUND && state->isMulticolorMode()) {
        const int displayed_color = color_index % 8;
        const QString mode_label = (color_index >= 8) ? tr("Multicolor") : tr("Hi-Res");
        MainWindow::getInstance()->showMessageOnStatusBar(
            tr("%1 %2 [%3]")
                .arg(Palette::colorName(displayed_color))
                .arg(vchar64::formatIndexDecHex(color_index))
                .arg(mode_label));
        return;
    }

    MainWindow::getInstance()->showMessageOnStatusBar(
        tr("%1 %2")
            .arg(Palette::colorName(color_index))
            .arg(vchar64::formatIndexDecHex(color_index)));
}

QSize PaletteWidget::sizeHint() const
{
    return _sizeHint;
}

void PaletteWidget::resizeEvent(QResizeEvent* event)
{
    Q_UNUSED(event)

    const int swatch_width = std::max(1, size().width() / kColumns);
    const int swatch_height = std::max(1, size().height() / kRows);
    _pixelSize = QSize(swatch_width, swatch_height);
}
