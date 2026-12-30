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

#ifndef VCHAR64_CORE_NAVIGATIONINPUT_H_
#define VCHAR64_CORE_NAVIGATIONINPUT_H_

// Pure functions translating raw wheel and gesture event values (deltas,
// modifiers, and scroll phase) into pan and zoom actions so they can be unit
// tested headlessly without a `QPointingDevice` or `QGuiApplication`.

#include <optional>

#include <QPoint>
#include <QPointF>
#include <Qt>
#include <QtGlobal>

namespace vchar64::nav {

// Zoom factor produced by one standard 120-unit mouse wheel notch.
inline constexpr qreal kWheelZoomBase = 1.25;
// `QWheelEvent::angleDelta()` units per standard mouse wheel notch.
inline constexpr qreal kWheelUnitsPerNotch = 120.0;
// Pan distance (logical pixels) produced by one mouse wheel notch.
inline constexpr qreal kWheelPanPxPerNotch = 48.0;
// Per-event clamp for `ZoomNativeGesture` values, bounding `exp()` to
// `[1/e, e]`.
inline constexpr qreal kMaxNativeZoomDelta = 1.0;
// Per-event clamps for wheel zoom multipliers.
inline constexpr qreal kMinWheelZoomMultiplier = 0.25;
inline constexpr qreal kMaxWheelZoomMultiplier = 4.0;

// Converts a `ZoomNativeGesture` value into a multiplicative zoom factor using
// `exp(clamp(delta, -1, 1))`, so pinching in and out by the same amount is
// symmetric and the factor is always strictly positive.
// Examples: 0.031 -> 1.0315, 0.0 -> 1.0, NaN -> 1.0.
[[nodiscard]] qreal NativeZoomMultiplier(qreal delta) noexcept;

// Converts a vertical wheel delta into a proportional zoom multiplier using
// `1.25^(delta / 120)`, so one mouse notch is one 1.25x step and a trackpad's
// many small deltas compose to the same total.
// Examples: 120 -> 1.25, -120 -> 0.8, 3 -> 1.00559, 0 -> 1.0.
[[nodiscard]] qreal WheelZoomMultiplier(int angleDeltaY) noexcept;

// Extracts a pan delta (logical pixels) from a wheel event's values:
// - Smooth trackpad `pixelDelta` wins when present (1:1 pixels).
// - Otherwise `angleDelta` is scaled to `kWheelPanPxPerNotch` per notch; Shift
//   turns a purely vertical wheel into horizontal panning.
// - Returns `std::nullopt` while Ctrl (Cmd on macOS) is held (reserved for
//   zoom), or when the event carries no motion at all.
// - Trackpad phase events without motion (`ScrollBegin` / `ScrollEnd`) yield
//   `(0, 0)` so callers still accept them.
[[nodiscard]] std::optional<QPointF> WheelPanDelta(
    const QPoint& pixelDelta,
    const QPoint& angleDelta,
    Qt::KeyboardModifiers modifiers,
    Qt::ScrollPhase phase) noexcept;

// Returns the zoom closest to `zoom` that maps C64 pixels to whole device
// pixels, clamped to `[minZoom, maxZoom]`. A zoom is crisp when
// `zoom * devicePixelRatio` equals an integer `n >= 1`, or `1 / n` when zoomed
// out, so dithered art shows no moire.
// Examples (`dpr`, `zoom` -> result): (2.0, 3.09) -> 3.0; (1.5, 2.10) -> 2.0;
// (2.0, 0.30) -> 0.25.
[[nodiscard]] qreal NearestCrispZoom(qreal zoom, qreal devicePixelRatio, qreal minZoom, qreal maxZoom) noexcept;

// Returns the largest crisp zoom (see `NearestCrispZoom`) that is `<= zoom`.
// Used by fit-to-window so snapped content never overflows the viewport.
// Example: (1.0, 3.9) -> 3.0.
[[nodiscard]] qreal FloorCrispZoom(qreal zoom, qreal devicePixelRatio, qreal minZoom, qreal maxZoom) noexcept;

// Computes the scroll offset that keeps `anchorViewport` fixed when a
// scroll-area widget is rescaled from `oldZoom` to `newZoom`. The content
// point under the anchor is `(oldScroll + anchor) / oldZoom`, and the new
// offset is `content * newZoom - anchor`.
// Example: `oldScroll (0, 0)`, `anchor (100, 50)`, zoom `2 -> 4` -> `(100, 50)`.
[[nodiscard]] QPointF AnchoredScrollOffset(
    const QPointF& oldScroll,
    const QPointF& anchorViewport,
    qreal oldZoom,
    qreal newZoom) noexcept;

} // namespace vchar64::nav

#endif // VCHAR64_CORE_NAVIGATIONINPUT_H_
