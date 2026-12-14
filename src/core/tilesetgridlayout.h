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
 * @file tilesetgridlayout.h
 * @brief Pure responsive grid layout, fit-all zoom, and reflow scroll math for `TilesetWidget`.
 *
 * Lives in `vchar64_core` (zero `Qt6::Widgets` dependency) so viewport reflow,
 * widget-bound safety clamping, fit-all zoom optimization, and reflow-aware scroll
 * anchoring are unit-tested headlessly under `QTEST_GUILESS_MAIN`.
 */

#include <optional>

#include <QPointF>
#include <QtTypes>

namespace vchar64 {

/**
 * @brief Grid dimensions produced by responsive tileset layout.
 *
 * `tileColumns x tileRows` counts logical tiles, while `charColumns x charRows`
 * expresses the same sheet in 8x8 C64 character cells (`tileColumns * tileWidthChars`).
 */
struct TilesetGridMetrics {
    int tileColumns = 1;
    int tileRows = 1;
    int charColumns = 1;
    int charRows = 1;

    [[nodiscard]] bool operator==(const TilesetGridMetrics&) const noexcept = default;
};

/**
 * @brief Computes responsive tileset column and row counts for the available viewport width.
 *
 * Packs as many `tileWidthChars * 8` C64-pixel tiles across `viewportWidthPx` at `zoomLevel`
 * as fit without overflowing `viewportWidthPx` (matching `std::ceil` widget rounding), clamped
 * to `[1, maxTiles]`. When `viewportWidthPx <= 0` (pre-layout or detached widget), falls back
 * to a 4:1 landscape grid that preserves classic `1x1` (`32x8`), `2x2` (`16x4`), and `4x4`
 * (`8x2`) layouts while keeping large tiles horizontal.
 *
 * Example: 47 tiles of `12x12` chars in a `720 px` viewport at `0.5` zoom -> `14 cols x 4 rows`.
 */
[[nodiscard]] TilesetGridMetrics ComputeResponsiveTilesetGrid(
    int viewportWidthPx,
    int tileWidthChars,
    int tileHeightChars,
    int maxTiles,
    qreal zoomLevel,
    int borderOffsetPx) noexcept;

/**
 * @brief Clamps `requestedZoom` into `[minZoom, maxZoom]` and below `maxWidgetPx` after reflow.
 *
 * Prevents extreme sheets (such as 4,096 tiles at `32x32` chars) from exceeding Qt's
 * `QWIDGETSIZE_MAX` coordinate ceiling when zooming in reduces the reflowed column count.
 */
[[nodiscard]] qreal ComputeMaxSafeTilesetZoom(
    int viewportWidthPx,
    int tileWidthChars,
    int tileHeightChars,
    int maxTiles,
    qreal requestedZoom,
    int borderOffsetPx,
    qreal maxWidgetPx,
    qreal minZoom,
    qreal maxZoom) noexcept;

/**
 * @brief Returns the largest zoom in `[minZoom, maxZoom]` that fits all tiles inside the viewport.
 *
 * Evaluates every Pareto-optimal `(cols, rows)` breakpoint in `O(sqrt(maxTiles))` time so
 * every tile fits simultaneously within `viewportWidthPx x viewportHeightPx` without scrolling.
 * Returns `std::nullopt` when either viewport dimension is `<= 0`.
 */
[[nodiscard]] std::optional<qreal> ComputeFitAllTilesetZoom(
    int viewportWidthPx,
    int viewportHeightPx,
    int tileWidthChars,
    int tileHeightChars,
    int maxTiles,
    int borderOffsetPx,
    qreal minZoom,
    qreal maxZoom) noexcept;

/**
 * @brief Computes the scroll offset that keeps the tile under `anchorViewport` fixed after zoom/reflow.
 *
 * Delegates to `vchar64::nav::AnchoredScrollOffset()` when `oldTileColumns == newTileColumns`.
 * When columns reflow, resolves the anchored tile index and local vertical offset before the
 * transition and places that same tile back under `anchorViewport.y()` in the new row layout.
 */
[[nodiscard]] QPointF ComputeReflowedScrollOffset(
    const QPointF& oldScroll,
    const QPointF& anchorViewport,
    qreal oldZoom,
    qreal newZoom,
    int oldTileColumns,
    int oldTileRows,
    int newTileColumns,
    int tileWidthChars,
    int tileHeightChars,
    int maxTiles,
    int borderOffsetPx) noexcept;

} // namespace vchar64
