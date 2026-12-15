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

// ColorRectWidget swatch painting for live State pens and static C64 color indices.

#include "colorrectwidget.h"

#include <QColor>
#include <QMetaMethod>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>

#include "palette.h"
#include "state.h"

ColorRectWidget::ColorRectWidget(QWidget* parent)
    : QWidget(parent)
{
    setMinimumSize(60, 10);
}

ColorRectWidget::~ColorRectWidget() = default;

void ColorRectWidget::setPen(int pen)
{
    Q_ASSERT(pen >= 0 && pen < State::PEN_MAX && "Invalid pen");
    setCursor(Qt::PointingHandCursor);
    if (_pen != pen || _mode != SHOW_PEN_MODE) {
        _pen = pen;
        _mode = SHOW_PEN_MODE;
        update();
    }
}

void ColorRectWidget::setColorIndex(int color_index)
{
    Q_ASSERT(color_index >= 0 && color_index < 16 && "Invalid color");
    if (_interactive) {
        setCursor(Qt::PointingHandCursor);
    } else {
        unsetCursor();
    }
    if (_colorIndex != color_index || _mode != SHOW_COLORINDEX_MODE) {
        _colorIndex = color_index;
        _mode = SHOW_COLORINDEX_MODE;
        update();
    }
}

void ColorRectWidget::setSelected(bool selected)
{
    if (_selected != selected) {
        _selected = selected;
        update();
    }
}

void ColorRectWidget::setInteractive(bool enabled)
{
    _interactive = enabled;
    if (_interactive || _mode == SHOW_PEN_MODE) {
        setCursor(Qt::PointingHandCursor);
    } else {
        unsetCursor();
    }
}

void ColorRectWidget::setActiveState(State* state)
{
    if (_activeState == state) {
        return;
    }

    _activeState = state;
    if (_mode == SHOW_PEN_MODE) {
        update();
    }
}

void ColorRectWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);

    if (_mode == SHOW_PEN_MODE) {
        painter.fillRect(event->rect(), Palette::getColorForPen(_activeState.data(), _pen));
    } else {
        painter.fillRect(event->rect(), Palette::getColor(_colorIndex));
    }

    if (_selected) {
        QPen border_pen;
        border_pen.setColor(Qt::red);
        border_pen.setWidth(3);
        border_pen.setStyle(Qt::PenStyle::SolidLine);
        painter.setPen(border_pen);
        painter.drawRect(0, 0, width() - 1, height() - 1);
    }
}

void ColorRectWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        if (_mode == SHOW_PEN_MODE) {
            emit penClicked(_pen);
            if (_interactive) {
                emit clicked();
            }
            event->accept();
            return;
        }
        if (_interactive) {
            // Only consume the mouse press when a receiver is explicitly connected
            // to clicked(). Legacy dialogs (ImportImageDialog, ImportFontDialog,
            // ImportKoalaDialog) mark swatches interactive for cursor feedback but
            // rely on mousePressEvent() bubbling up to the parent dialog.
            const bool has_click_listener = isSignalConnected(
                QMetaMethod::fromSignal(&ColorRectWidget::clicked));
            emit clicked();
            if (has_click_listener) {
                event->accept();
                return;
            }
        }
    }

    QWidget::mousePressEvent(event);
}
