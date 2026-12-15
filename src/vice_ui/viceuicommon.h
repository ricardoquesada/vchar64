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

/**
 * @file viceuicommon.h
 * @brief Shared internal UI formatting, address alignment, and widget-factory
 *        helpers for VICE Snapshot Studio (`vchar64_ui`).
 */

#pragma once

#include <algorithm>

#include <QLatin1Char>
#include <QSpinBox>
#include <QString>
#include <QWidget>

#include "colorrectwidget.h"

namespace vchar64::vice::ui {

inline constexpr int kSwatchWidthPx = 36;
inline constexpr int kSwatchHeightPx = 18;

/** @brief Formats an 8-bit hardware register or index as uppercase 2-digit hex prefixed with `$`. */
[[nodiscard]] inline QString FormatHex2(unsigned int value)
{
    return QStringLiteral("$%1").arg(value & 0xFFU, 2, 16, QLatin1Char('0')).toUpper();
}

/** @brief Formats a 16-bit C64/C128 address as uppercase 4-digit hex prefixed with `$`. */
[[nodiscard]] inline QString FormatHex4(unsigned int value)
{
    return QStringLiteral("$%1").arg(value & 0xFFFFU, 4, 16, QLatin1Char('0')).toUpper();
}

/** @brief Clamps and aligns `value` down to an exact multiple of `alignment` within `[0, maxValue]`. */
[[nodiscard]] inline int AlignAddressDown(int value, int alignment, int maxValue) noexcept
{
    const int clamped = std::clamp(value, 0, maxValue);
    if (alignment <= 1) {
        return clamped;
    }
    return std::clamp((clamped / alignment) * alignment, 0, maxValue);
}

/** @brief Constructs a `$`-prefixed hexadecimal `QSpinBox` configured for C64/C128 address entry. */
[[nodiscard]] inline QSpinBox* MakeHexSpinBox(
    QWidget* parentWidget,
    const QString& objectName,
    int maxValue,
    int singleStep,
    int initialValue)
{
    auto* const spin = new QSpinBox(parentWidget);
    spin->setObjectName(objectName);
    spin->setRange(0, maxValue);
    spin->setSingleStep(singleStep);
    spin->setDisplayIntegerBase(16);
    spin->setPrefix(QStringLiteral("$"));
    spin->setValue(std::clamp(initialValue, 0, maxValue));
    spin->setMinimumWidth(78);
    return spin;
}

/** @brief Constructs an interactive fixed-size (`36x18`) `ColorRectWidget` palette swatch. */
[[nodiscard]] inline ColorRectWidget* MakeSwatchWidget(
    QWidget* parentWidget,
    const QString& objectName,
    const QString& tooltip)
{
    auto* const swatch = new ColorRectWidget(parentWidget);
    swatch->setObjectName(objectName);
    swatch->setFixedSize(kSwatchWidthPx, kSwatchHeightPx);
    swatch->setInteractive(true);
    swatch->setColorIndex(0);
    swatch->setToolTip(tooltip);
    return swatch;
}

} // namespace vchar64::vice::ui
