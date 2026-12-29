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

#ifndef VCHAR64_VICE_UI_VICEUICOMMON_H_
#define VCHAR64_VICE_UI_VICEUICOMMON_H_

// Shared internal UI formatting, address alignment, and widget-factory helpers
// for VICE Snapshot Studio (vchar64_ui).

#include <algorithm>

#include <QGuiApplication>
#include <QKeyEvent>
#include <QLatin1Char>
#include <QMouseEvent>
#include <QSpinBox>
#include <QString>
#include <QWheelEvent>
#include <QWidget>
#include <Qt>

#include "colorrectwidget.h"

namespace vchar64::vice::ui {

inline constexpr int kSwatchWidthPx = 36;
inline constexpr int kSwatchHeightPx = 18;

// Returns the fine-increment step for Shift-modified address stepping (half of
// baseStep, clamped to at least 1, e.g. $800 -> $400, $400 -> $200).
[[nodiscard]] inline int FineAddressStep(int baseStep) noexcept
{
    return std::max(1, baseStep / 2);
}

// Hexadecimal address spinbox that halves its step size whenever Shift is held
// during Up/Down arrow stepping, mouse wheel scrolling, or spin-button clicks.
class ViceHexSpinBox final : public QSpinBox {
public:
    explicit ViceHexSpinBox(QWidget* parent = nullptr)
        : QSpinBox(parent)
    {
    }

    void stepBy(int steps) override
    {
        const bool fine = _fineStepFromEvent
            || ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0);
        if (!fine) {
            QSpinBox::stepBy(steps);
            return;
        }
        const int fine_step = FineAddressStep(singleStep());
        setValue(std::clamp(value() + steps * fine_step, minimum(), maximum()));
    }

protected:
    void keyPressEvent(QKeyEvent* event) override
    {
        if (event != nullptr
            && ((event->modifiers() & Qt::ShiftModifier) != 0)
            && ((event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) == 0)
            && (event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)) {
            _fineStepFromEvent = true;
            stepBy((event->key() == Qt::Key_Up) ? 1 : -1);
            _fineStepFromEvent = false;
            event->accept();
            return;
        }
        QSpinBox::keyPressEvent(event);
    }

    void wheelEvent(QWheelEvent* event) override
    {
        _fineStepFromEvent = (event != nullptr)
            && ((event->modifiers() & Qt::ShiftModifier) != 0);
        QSpinBox::wheelEvent(event);
        _fineStepFromEvent = false;
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        _fineStepFromEvent = (event != nullptr)
            && ((event->modifiers() & Qt::ShiftModifier) != 0);
        QSpinBox::mousePressEvent(event);
        _fineStepFromEvent = false;
    }

private:
    bool _fineStepFromEvent = false;
};

// Formats an 8-bit hardware register or index as uppercase 2-digit hex prefixed
// with '$'.
[[nodiscard]] inline QString FormatHex2(unsigned int value)
{
    return QStringLiteral("$%1").arg(value & 0xFFU, 2, 16, QLatin1Char('0')).toUpper();
}

// Formats a 16-bit C64/C128 address as uppercase 4-digit hex prefixed with '$'.
[[nodiscard]] inline QString FormatHex4(unsigned int value)
{
    return QStringLiteral("$%1").arg(value & 0xFFFFU, 4, 16, QLatin1Char('0')).toUpper();
}

// Clamps and aligns value down to an exact multiple of alignment within
// [0, maxValue].
[[nodiscard]] inline int AlignAddressDown(int value, int alignment, int maxValue) noexcept
{
    const int clamped_value = std::clamp(value, 0, maxValue);
    if (alignment <= 1) {
        return clamped_value;
    }
    return std::clamp((clamped_value / alignment) * alignment, 0, maxValue);
}

// Constructs a '$'-prefixed hexadecimal ViceHexSpinBox configured for C64/C128
// address entry with Shift half-step support.
[[nodiscard]] inline QSpinBox* MakeHexSpinBox(
    QWidget* parentWidget,
    const QString& objectName,
    int maxValue,
    int singleStep,
    int initialValue)
{
    auto* const spin_box = new ViceHexSpinBox(parentWidget);
    spin_box->setObjectName(objectName);
    spin_box->setRange(0, maxValue);
    spin_box->setSingleStep(singleStep);
    spin_box->setDisplayIntegerBase(16);
    spin_box->setPrefix(QStringLiteral("$"));
    spin_box->setValue(std::clamp(initialValue, 0, maxValue));
    spin_box->setMinimumWidth(78);
    return spin_box;
}

// Constructs an interactive fixed-size (36x18) ColorRectWidget palette swatch.
[[nodiscard]] inline ColorRectWidget* MakeSwatchWidget(
    QWidget* parentWidget,
    const QString& objectName,
    const QString& tooltip)
{
    ColorRectWidget* const swatch_widget = new ColorRectWidget(parentWidget);
    swatch_widget->setObjectName(objectName);
    swatch_widget->setFixedSize(kSwatchWidthPx, kSwatchHeightPx);
    swatch_widget->setInteractive(true);
    swatch_widget->setColorIndex(0);
    swatch_widget->setToolTip(tooltip);
    return swatch_widget;
}

} // namespace vchar64::vice::ui

#endif // VCHAR64_VICE_UI_VICEUICOMMON_H_
