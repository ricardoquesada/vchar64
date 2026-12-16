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

// Pure wheel / gesture value interpretation and crisp-zoom snapping helpers.

#include "core/navigationinput.h"

#include <algorithm>
#include <cmath>
#include <optional>

#include <QPoint>
#include <QPointF>
#include <Qt>
#include <QtTypes>

namespace {

// Absorbs floating-point noise such as `2.9999999` when flooring device-pixel scales.
constexpr qreal kCrispEpsilon = 1e-9;

// Returns true when `value` is finite and strictly positive.
[[nodiscard]] bool IsPositiveFinite(qreal value) noexcept
{
    return std::isfinite(value) && value > 0.0;
}

// Converts a crisp device-pixel scale back to a logical zoom, clamped to the
// allowed range.
[[nodiscard]] qreal DeviceScaleToZoom(qreal device_scale, qreal device_pixel_ratio, qreal min_zoom, qreal max_zoom) noexcept
{
    return std::clamp(device_scale / device_pixel_ratio, min_zoom, max_zoom);
}

} // namespace

namespace vchar64::nav {

qreal NativeZoomMultiplier(qreal delta) noexcept
{
    if (!std::isfinite(delta) || delta == 0.0) {
        return 1.0;
    }
    return std::exp(std::clamp(delta, -kMaxNativeZoomDelta, kMaxNativeZoomDelta));
}

qreal WheelZoomMultiplier(int angle_delta_y) noexcept
{
    if (angle_delta_y == 0) {
        return 1.0;
    }
    const qreal raw_multiplier = std::pow(kWheelZoomBase, static_cast<qreal>(angle_delta_y) / kWheelUnitsPerNotch);
    return std::clamp(raw_multiplier, kMinWheelZoomMultiplier, kMaxWheelZoomMultiplier);
}

std::optional<QPointF> WheelPanDelta(
    const QPoint& pixel_delta,
    const QPoint& angle_delta,
    Qt::KeyboardModifiers modifiers,
    Qt::ScrollPhase phase) noexcept
{
    if ((modifiers & Qt::ControlModifier) != 0) {
        return std::nullopt;
    }

    if (!pixel_delta.isNull()) {
        return QPointF(pixel_delta);
    }

    if (!angle_delta.isNull()) {
        qreal delta_x = static_cast<qreal>(angle_delta.x()) / kWheelUnitsPerNotch * kWheelPanPxPerNotch;
        qreal delta_y = static_cast<qreal>(angle_delta.y()) / kWheelUnitsPerNotch * kWheelPanPxPerNotch;
        // Shift+wheel on a vertical-only mouse wheel pans horizontally.
        if ((modifiers & Qt::ShiftModifier) != 0 && delta_x == 0.0 && delta_y != 0.0) {
            delta_x = delta_y;
            delta_y = 0.0;
        }
        return QPointF(delta_x, delta_y);
    }

    if (phase != Qt::NoScrollPhase) {
        return QPointF(0.0, 0.0);
    }
    return std::nullopt;
}

qreal NearestCrispZoom(qreal zoom, qreal device_pixel_ratio, qreal min_zoom, qreal max_zoom) noexcept
{
    if (!IsPositiveFinite(zoom) || !IsPositiveFinite(device_pixel_ratio)) {
        return std::clamp(1.0, min_zoom, max_zoom);
    }

    const qreal device_scale = zoom * device_pixel_ratio;
    if (device_scale >= 1.0) {
        return DeviceScaleToZoom(std::max(1.0, std::round(device_scale)), device_pixel_ratio, min_zoom, max_zoom);
    }
    // Zoomed out: snap to 1/n device px per C64 px for uniform downsampling.
    const qreal divisor = std::max(1.0, std::round(1.0 / device_scale));
    return DeviceScaleToZoom(1.0 / divisor, device_pixel_ratio, min_zoom, max_zoom);
}

qreal FloorCrispZoom(qreal zoom, qreal device_pixel_ratio, qreal min_zoom, qreal max_zoom) noexcept
{
    if (!IsPositiveFinite(zoom) || !IsPositiveFinite(device_pixel_ratio)) {
        return std::clamp(1.0, min_zoom, max_zoom);
    }

    const qreal device_scale = zoom * device_pixel_ratio;
    if (device_scale + kCrispEpsilon >= 1.0) {
        return DeviceScaleToZoom(std::floor(device_scale + kCrispEpsilon), device_pixel_ratio, min_zoom, max_zoom);
    }
    const qreal divisor = std::ceil(1.0 / device_scale - kCrispEpsilon);
    return DeviceScaleToZoom(1.0 / std::max(1.0, divisor), device_pixel_ratio, min_zoom, max_zoom);
}

QPointF AnchoredScrollOffset(
    const QPointF& old_scroll,
    const QPointF& anchor_viewport,
    qreal old_zoom,
    qreal new_zoom) noexcept
{
    if (!IsPositiveFinite(old_zoom) || !IsPositiveFinite(new_zoom)) {
        return old_scroll;
    }
    const QPointF anchored_content = (old_scroll + anchor_viewport) / old_zoom;
    return anchored_content * new_zoom - anchor_viewport;
}

} // namespace vchar64::nav
