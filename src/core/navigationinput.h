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

#pragma once

/**
 * @file navigationinput.h
 * @brief Pure functions translating raw wheel / gesture values into pan and zoom actions.
 *
 * The functions take plain event *values* (deltas, modifiers, scroll phase) instead of
 * `QWheelEvent*` or `QNativeGestureEvent*`, so they can be unit tested headlessly
 * without a `QPointingDevice` or a `QGuiApplication`.
 */

#include <optional>

#include <QPoint>
#include <QPointF>
#include <Qt>

namespace vchar64::nav {

/** @brief Zoom factor produced by one standard `120`-unit mouse wheel notch. */
inline constexpr qreal kWheelZoomBase = 1.25;
/** @brief `QWheelEvent::angleDelta()` units per standard mouse wheel notch. */
inline constexpr qreal kWheelUnitsPerNotch = 120.0;
/** @brief Pan distance (logical px) produced by one mouse wheel notch. */
inline constexpr qreal kWheelPanPxPerNotch = 48.0;
/** @brief Per-event clamp for `ZoomNativeGesture` values, bounding `exp()` to `[1/e, e]`. */
inline constexpr qreal kMaxNativeZoomDelta = 1.0;
/** @brief Per-event clamp for wheel zoom multipliers. */
inline constexpr qreal kMinWheelZoomMultiplier = 0.25;
inline constexpr qreal kMaxWheelZoomMultiplier = 4.0;

/**
 * @brief Converts a `ZoomNativeGesture` value into a multiplicative zoom factor.
 *
 * Uses `exp(clamp(delta, -1, 1))`, so pinching in and out by the same amount is
 * symmetric and the factor is always strictly positive.
 *
 * Examples: `0.031` -> `1.0315`, `0.0` -> `1.0`, `NaN` -> `1.0`.
 */
[[nodiscard]] qreal NativeZoomMultiplier(qreal delta) noexcept;

/**
 * @brief Converts a vertical wheel delta into a proportional zoom multiplier.
 *
 * Uses `1.25^(delta / 120)`, so one mouse notch is exactly one `1.25x` step and a
 * trackpad's many tiny deltas compose to the same total instead of one step each.
 *
 * Examples: `120` -> `1.25`, `-120` -> `0.8`, `3` -> `1.00559`, `0` -> `1.0`.
 */
[[nodiscard]] qreal WheelZoomMultiplier(int angleDeltaY) noexcept;

/**
 * @brief Extracts a pan delta (logical px) from a wheel event's values.
 *
 * - Smooth trackpad `pixelDelta` wins when present (1:1 pixels).
 * - Otherwise `angleDelta` is scaled to `kWheelPanPxPerNotch` per notch; `Shift`
 *   turns a purely vertical wheel into horizontal panning.
 * - Returns `std::nullopt` while `Ctrl` (`Cmd` on macOS) is held, because that
 *   combination is reserved for zoom, or when the event carries no motion at all.
 * - Trackpad phase events without motion (`ScrollBegin` / `ScrollEnd`) yield `(0, 0)`
 *   so callers still accept them.
 */
[[nodiscard]] std::optional<QPointF> WheelPanDelta(
    const QPoint& pixelDelta,
    const QPoint& angleDelta,
    Qt::KeyboardModifiers modifiers,
    Qt::ScrollPhase phase) noexcept;

/**
 * @brief Returns the zoom closest to `zoom` that maps C64 pixels to whole device pixels.
 *
 * A zoom is "crisp" when `zoom * devicePixelRatio` equals an integer `n >= 1`, or
 * `1 / n` when zoomed out, so every C64 pixel covers the same number of device pixels
 * and dithered art shows no moire. The result is clamped to `[minZoom, maxZoom]`.
 *
 * Examples (`dpr`, `zoom` -> result): `(2.0, 3.09)` -> `3.0`; `(1.5, 2.10)` -> `2.0`;
 * `(2.0, 0.30)` -> `0.25`.
 */
[[nodiscard]] qreal NearestCrispZoom(qreal zoom, qreal devicePixelRatio, qreal minZoom, qreal maxZoom) noexcept;

/**
 * @brief Returns the largest crisp zoom (see `NearestCrispZoom`) that is `<= zoom`.
 *
 * Used by fit-to-window so snapped content never overflows the viewport.
 * Example: `(1.0, 3.9)` -> `3.0`.
 */
[[nodiscard]] qreal FloorCrispZoom(qreal zoom, qreal devicePixelRatio, qreal minZoom, qreal maxZoom) noexcept;

/**
 * @brief Computes the scroll offset that keeps `anchorViewport` fixed when a scroll-area
 *        widget is rescaled from `oldZoom` to `newZoom`.
 *
 * The content point under the anchor is `(oldScroll + anchor) / oldZoom`; the new offset
 * places that point under the anchor again: `content * newZoom - anchor`.
 *
 * Example: `oldScroll (0, 0)`, `anchor (100, 50)`, zoom `2 -> 4` -> `(100, 50)`.
 */
[[nodiscard]] QPointF AnchoredScrollOffset(
    const QPointF& oldScroll,
    const QPointF& anchorViewport,
    qreal oldZoom,
    qreal newZoom) noexcept;

} // namespace vchar64::nav
