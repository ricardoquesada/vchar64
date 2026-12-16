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

// Pure responsive grid layout, safe-zoom clamping, fit-all optimization, and
// reflow-aware scroll anchoring for TilesetWidget.

#include "core/tilesetgridlayout.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

#include <QPointF>
#include <QtTypes>

#include "core/navigationinput.h"

namespace {

// 4:1 landscape target aspect ratio preserves classic 1x1 (32x8), 2x2 (16x4),
// and 4x4 (8x2) sheets before a scroll-area viewport has an active width.
constexpr double kFallbackAspectRatio = 4.0;
constexpr int kCharPixelSize = 8;

// Returns true when `value` is finite and strictly positive.
[[nodiscard]] bool IsPositiveFinite(qreal value) noexcept
{
    return std::isfinite(value) && value > 0.0;
}

// Returns the rounded widget span in logical pixels for a sheet axis of
// `c64_content_px` plus symmetric `border_offset_px` margins at `zoom`.
[[nodiscard]] qreal ScaledSpanPx(int64_t c64_content_px, int border_offset_px, qreal zoom) noexcept
{
    const qreal total_c64_px = static_cast<qreal>(
        c64_content_px + static_cast<int64_t>(border_offset_px) * 2);
    return std::ceil(total_c64_px * zoom);
}

// Computes a viewport-independent landscape column count for `max_tiles` tiles
// of `tile_width_chars x tile_height_chars` when no visible viewport width exists.
[[nodiscard]] int ComputeAspectBalancedColumns(
    int tile_width_chars,
    int tile_height_chars,
    int max_tiles) noexcept
{
    const double scaled_area = static_cast<double>(max_tiles)
        * kFallbackAspectRatio
        * (static_cast<double>(tile_height_chars) / static_cast<double>(tile_width_chars));
    const double ideal_columns = std::ceil(std::sqrt(std::max(1.0, scaled_area)));
    return static_cast<int>(std::clamp(ideal_columns, 1.0, static_cast<double>(max_tiles)));
}

// Returns the largest zoom <= `viewport_span / logical_span` whose `std::ceil`
// scaled span does not exceed `viewport_span` due to IEEE-754 rounding.
[[nodiscard]] qreal MaxFittingAxisZoom(qreal viewport_span, qreal logical_span) noexcept
{
    qreal zoom = viewport_span / logical_span;
    while (zoom > 0.0 && std::ceil(logical_span * zoom) > viewport_span) {
        zoom = std::nextafter(zoom, 0.0);
    }
    return zoom;
}

} // namespace

namespace vchar64 {

TilesetGridMetrics ComputeResponsiveTilesetGrid(
    int viewport_width_px,
    int tile_width_chars,
    int tile_height_chars,
    int max_tiles,
    qreal zoom_level,
    int border_offset_px) noexcept
{
    const int clamped_tile_width = std::max(1, tile_width_chars);
    const int clamped_tile_height = std::max(1, tile_height_chars);
    const int clamped_max_tiles = std::max(1, max_tiles);
    const int clamped_offset = std::max(0, border_offset_px);
    const qreal safe_zoom = IsPositiveFinite(zoom_level) ? zoom_level : 1.0;
    const int64_t tile_pixel_width = static_cast<int64_t>(clamped_tile_width) * kCharPixelSize;

    int tile_columns = 1;
    if (viewport_width_px <= 0) {
        tile_columns = ComputeAspectBalancedColumns(
            clamped_tile_width,
            clamped_tile_height,
            clamped_max_tiles);
    } else {
        const qreal viewport_width = static_cast<qreal>(viewport_width_px);
        const qreal available_c64_width = (viewport_width / safe_zoom)
            - static_cast<qreal>(static_cast<int64_t>(clamped_offset) * 2);
        if (available_c64_width > 0.0) {
            const qreal raw_columns = std::floor(
                available_c64_width / static_cast<qreal>(tile_pixel_width));
            tile_columns = static_cast<int>(
                std::clamp(raw_columns, 1.0, static_cast<qreal>(clamped_max_tiles)));
        }

        // Align with TilesetWidget::updateGeometryMetrics()'s std::ceil() width so
        // floating-point noise neither triggers a 1 px horizontal scrollbar nor leaves
        // an unused column when an exact multiple fits.
        while (tile_columns > 1
            && ScaledSpanPx(static_cast<int64_t>(tile_columns) * tile_pixel_width, clamped_offset, safe_zoom)
                > viewport_width) {
            --tile_columns;
        }
        while (tile_columns < clamped_max_tiles
            && ScaledSpanPx(static_cast<int64_t>(tile_columns + 1) * tile_pixel_width, clamped_offset, safe_zoom)
                <= viewport_width) {
            ++tile_columns;
        }
    }

    const int tile_rows = std::max(1, (clamped_max_tiles + tile_columns - 1) / tile_columns);
    return TilesetGridMetrics {
        tile_columns,
        tile_rows,
        tile_columns * clamped_tile_width,
        tile_rows * clamped_tile_height,
    };
}

qreal ComputeMaxSafeTilesetZoom(
    int viewport_width_px,
    int tile_width_chars,
    int tile_height_chars,
    int max_tiles,
    qreal requested_zoom,
    int border_offset_px,
    qreal max_widget_px,
    qreal min_zoom,
    qreal max_zoom) noexcept
{
    const qreal safe_min = IsPositiveFinite(min_zoom) ? min_zoom : 0.5;
    const qreal safe_max = (IsPositiveFinite(max_zoom) && max_zoom >= safe_min) ? max_zoom : safe_min;
    const qreal candidate = IsPositiveFinite(requested_zoom)
        ? std::clamp(requested_zoom, safe_min, safe_max)
        : safe_min;
    if (!IsPositiveFinite(max_widget_px)) {
        return candidate;
    }

    const int clamped_offset = std::max(0, border_offset_px);
    const int effective_viewport_width = (viewport_width_px > 0)
        ? static_cast<int>(std::min(static_cast<qreal>(viewport_width_px), max_widget_px))
        : viewport_width_px;

    const TilesetGridMetrics grid = ComputeResponsiveTilesetGrid(
        effective_viewport_width,
        tile_width_chars,
        tile_height_chars,
        max_tiles,
        candidate,
        clamped_offset);
    const qreal logical_width = static_cast<qreal>(
        static_cast<int64_t>(grid.charColumns) * kCharPixelSize + static_cast<int64_t>(clamped_offset) * 2);
    const qreal logical_height = static_cast<qreal>(
        static_cast<int64_t>(grid.charRows) * kCharPixelSize + static_cast<int64_t>(clamped_offset) * 2);
    const qreal max_logical = std::max(1.0, std::max(logical_width, logical_height));
    if (std::ceil(max_logical * candidate) <= max_widget_px) {
        return candidate;
    }

    // Lowering zoom can only increase tileColumns and decrease tileRows, so the
    // resulting sheet height at `safe_zoom` is guaranteed <= `max_widget_px`.
    const qreal safe_zoom = std::floor((max_widget_px / max_logical) * 100.0) / 100.0;
    return std::clamp(safe_zoom, safe_min, candidate);
}

std::optional<qreal> ComputeFitAllTilesetZoom(
    int viewport_width_px,
    int viewport_height_px,
    int tile_width_chars,
    int tile_height_chars,
    int max_tiles,
    int border_offset_px,
    qreal min_zoom,
    qreal max_zoom) noexcept
{
    if (viewport_width_px <= 0 || viewport_height_px <= 0) {
        return std::nullopt;
    }

    const int clamped_tile_width = std::max(1, tile_width_chars);
    const int clamped_tile_height = std::max(1, tile_height_chars);
    const int clamped_max_tiles = std::max(1, max_tiles);
    const int clamped_offset = std::max(0, border_offset_px);
    const qreal safe_min = IsPositiveFinite(min_zoom) ? min_zoom : 0.5;
    const qreal safe_max = (IsPositiveFinite(max_zoom) && max_zoom >= safe_min) ? max_zoom : safe_min;

    const int64_t tile_pixel_width = static_cast<int64_t>(clamped_tile_width) * kCharPixelSize;
    const int64_t tile_pixel_height = static_cast<int64_t>(clamped_tile_height) * kCharPixelSize;
    const int64_t margin_c64_px = static_cast<int64_t>(clamped_offset) * 2;
    const qreal viewport_width = static_cast<qreal>(viewport_width_px);
    const qreal viewport_height = static_cast<qreal>(viewport_height_px);

    qreal best_zoom = 0.0;
    // For each distinct row count `rows = ceil(N / columns)`, only the smallest `columns`
    // achieving `rows` can be optimal. Jumping directly across row-count steps visits
    // at most 2 * sqrt(N) candidates while finding the exact global maximum zoom.
    for (int columns = 1; columns <= clamped_max_tiles;) {
        const int rows = (clamped_max_tiles + columns - 1) / columns;
        const qreal logical_width = static_cast<qreal>(
            static_cast<int64_t>(columns) * tile_pixel_width + margin_c64_px);
        const qreal logical_height = static_cast<qreal>(
            static_cast<int64_t>(rows) * tile_pixel_height + margin_c64_px);

        const qreal zoom_for_width = MaxFittingAxisZoom(viewport_width, logical_width);
        const qreal zoom_for_height = MaxFittingAxisZoom(viewport_height, logical_height);
        best_zoom = std::max(best_zoom, std::min(zoom_for_width, zoom_for_height));

        if (rows <= 1) {
            break;
        }
        const int next_rows = rows - 1;
        const int next_columns = (clamped_max_tiles + next_rows - 1) / next_rows;
        columns = std::max(columns + 1, next_columns);
    }

    return std::clamp(best_zoom, safe_min, safe_max);
}

QPointF ComputeReflowedScrollOffset(
    const QPointF& old_scroll,
    const QPointF& anchor_viewport,
    qreal old_zoom,
    qreal new_zoom,
    int old_tile_columns,
    int old_tile_rows,
    int new_tile_columns,
    int tile_width_chars,
    int tile_height_chars,
    int max_tiles,
    int border_offset_px) noexcept
{
    if (!IsPositiveFinite(old_zoom) || !IsPositiveFinite(new_zoom)) {
        return old_scroll;
    }

    const int safe_old_columns = std::max(1, old_tile_columns);
    const int safe_old_rows = std::max(1, old_tile_rows);
    const int safe_new_columns = std::max(1, new_tile_columns);
    if (safe_old_columns == safe_new_columns) {
        return nav::AnchoredScrollOffset(old_scroll, anchor_viewport, old_zoom, new_zoom);
    }

    const qreal tile_pixel_width = static_cast<qreal>(std::max(1, tile_width_chars) * kCharPixelSize);
    const qreal tile_pixel_height = static_cast<qreal>(std::max(1, tile_height_chars) * kCharPixelSize);
    const qreal offset = static_cast<qreal>(std::max(0, border_offset_px));
    const int clamped_max_tiles = std::max(1, max_tiles);

    const QPointF old_content = (old_scroll + anchor_viewport) / old_zoom;
    const qreal grid_x = old_content.x() - offset;
    const qreal grid_y = old_content.y() - offset;

    const int old_column = std::clamp(
        static_cast<int>(std::floor(grid_x / tile_pixel_width)),
        0,
        safe_old_columns - 1);
    const int old_row = std::clamp(
        static_cast<int>(std::floor(grid_y / tile_pixel_height)),
        0,
        safe_old_rows - 1);
    const int anchor_tile = std::clamp(old_row * safe_old_columns + old_column, 0, clamped_max_tiles - 1);
    const int anchor_old_column = anchor_tile % safe_old_columns;
    const int anchor_old_row = anchor_tile / safe_old_columns;

    const qreal local_y = std::clamp(
        grid_y - static_cast<qreal>(anchor_old_row) * tile_pixel_height,
        0.0,
        tile_pixel_height);
    const int new_row = anchor_tile / safe_new_columns;
    const qreal new_scroll_y = (static_cast<qreal>(new_row) * tile_pixel_height + local_y + offset) * new_zoom
        - anchor_viewport.y();

    // Multi-column reflowed grids always fit horizontally, so horizontal scroll resets to 0.
    // Single-column grids can still exceed viewport width, so preserve horizontal tile offset.
    qreal new_scroll_x = 0.0;
    if (safe_new_columns == 1) {
        const qreal local_x = std::clamp(
            grid_x - static_cast<qreal>(anchor_old_column) * tile_pixel_width,
            0.0,
            tile_pixel_width);
        new_scroll_x = (local_x + offset) * new_zoom - anchor_viewport.x();
    }

    return QPointF(new_scroll_x, new_scroll_y);
}

} // namespace vchar64
