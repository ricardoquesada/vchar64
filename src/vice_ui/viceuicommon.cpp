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

#include "vice_ui/viceuicommon.h"

#include <algorithm>
#include <cstdint>

#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QSpinBox>
#include <QString>
#include <QWheelEvent>
#include <QWidget>
#include <Qt>

#include "colorrectwidget.h"
#include "state.h"
#include "vice/viceripper.h"

namespace vchar64::vice::ui {

ViceHexSpinBox::ViceHexSpinBox(QWidget* parent)
    : QSpinBox(parent)
{
}

void ViceHexSpinBox::stepBy(int steps)
{
    const bool fine = _fineStepFromEvent
        || ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0);
    if (!fine) {
        QSpinBox::stepBy(steps);
        return;
    }
    interpretText();
    const int fine_step = FineAddressStep(singleStep());
    setValue(std::clamp(value() + steps * fine_step, minimum(), maximum()));
}

void ViceHexSpinBox::keyPressEvent(QKeyEvent* event)
{
    if (event != nullptr
        && ((event->modifiers() & Qt::ShiftModifier) != 0)
        && ((event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) == 0)
        && (event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)) {
        interpretText();
        _fineStepFromEvent = true;
        stepBy((event->key() == Qt::Key_Up) ? 1 : -1);
        _fineStepFromEvent = false;
        event->accept();
        return;
    }
    QSpinBox::keyPressEvent(event);
}

void ViceHexSpinBox::wheelEvent(QWheelEvent* event)
{
    _fineStepFromEvent = (event != nullptr)
        && ((event->modifiers() & Qt::ShiftModifier) != 0);
    QSpinBox::wheelEvent(event);
    _fineStepFromEvent = false;
}

void ViceHexSpinBox::mousePressEvent(QMouseEvent* event)
{
    _fineStepFromEvent = (event != nullptr)
        && ((event->modifiers() & Qt::ShiftModifier) != 0);
    QSpinBox::mousePressEvent(event);
    _fineStepFromEvent = false;
}

bool HasExplicitTileOrCharColors(const ViceRipConfig& config) noexcept
{
    return !config.pictureRipMode
        && (config.foregroundColorMode == static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE)
            || config.foregroundColorMode == static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF)
            || config.tileOrCharColorRamAddress >= 0);
}

QSpinBox* MakeHexSpinBox(
    QWidget* parent_widget,
    const QString& object_name,
    int max_value,
    int single_step,
    int initial_value)
{
    auto* const spin_box = new ViceHexSpinBox(parent_widget);
    spin_box->setObjectName(object_name);
    spin_box->setRange(0, max_value);
    spin_box->setSingleStep(single_step);
    spin_box->setDisplayIntegerBase(16);
    spin_box->setPrefix(QStringLiteral("$"));
    spin_box->setKeyboardTracking(false);
    spin_box->setValue(std::clamp(initial_value, 0, max_value));
    spin_box->setMinimumWidth(78);
    return spin_box;
}

ColorRectWidget* MakeSwatchWidget(
    QWidget* parent_widget,
    const QString& object_name,
    const QString& tooltip)
{
    ColorRectWidget* const swatch_widget = new ColorRectWidget(parent_widget);
    swatch_widget->setObjectName(object_name);
    swatch_widget->setFixedSize(kSwatchWidthPx, kSwatchHeightPx);
    swatch_widget->setInteractive(true);
    swatch_widget->setColorIndex(0);
    swatch_widget->setToolTip(tooltip);
    return swatch_widget;
}

} // namespace vchar64::vice::ui
