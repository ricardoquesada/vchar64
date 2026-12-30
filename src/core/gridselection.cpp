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

#include "core/gridselection.h"

#include <algorithm>
#include <cstdlib>

#include <QPoint>
#include <QRect>
#include <QSize>

namespace vchar64 {

namespace {

    // Advances a signed selection span along one axis by `step_delta`, skipping
    // the degenerate 0 span and clamping to the valid range for `cursor_position`
    // within `[0, axis_length - 1]`.
    [[nodiscard]] int StepAxisSpan(
        int current_span,
        int step_delta,
        int cursor_position,
        int axis_length) noexcept
    {
        int next_span = current_span + step_delta;
        if (next_span == 0) {
            next_span = (step_delta < 0) ? -1 : 1;
        }
        const int min_span = (cursor_position > 0) ? -cursor_position : 1;
        const int max_span = axis_length - cursor_position;
        return std::clamp(next_span, min_span, max_span);
    }

    // Clamps a signed selection span along one axis to the valid range for
    // `cursor_position` within `[0, axis_length - 1]`, guaranteeing a non-zero
    // span.
    [[nodiscard]] int ClampAxisSpan(
        int current_span,
        int cursor_position,
        int axis_length) noexcept
    {
        const int min_span = (cursor_position > 0) ? -cursor_position : 1;
        const int max_span = axis_length - cursor_position;
        int clamped_span = std::clamp(current_span, min_span, max_span);
        if (clamped_span == 0) {
            clamped_span = 1;
        }
        return clamped_span;
    }

} // namespace

void GridSelection::dragTo(const QPoint& cursor, const QPoint& target, int columns, int rows) noexcept
{
    const int safe_columns = std::max(1, columns);
    const int safe_rows = std::max(1, rows);
    const int clamped_cursor_x = std::clamp(cursor.x(), 0, safe_columns - 1);
    const int clamped_cursor_y = std::clamp(cursor.y(), 0, safe_rows - 1);
    const int clamped_target_x = std::clamp(target.x(), 0, safe_columns - 1);
    const int clamped_target_y = std::clamp(target.y(), 0, safe_rows - 1);

    int end_x = clamped_target_x;
    int end_y = clamped_target_y;
    if (end_x >= clamped_cursor_x) {
        ++end_x;
    }
    if (end_y >= clamped_cursor_y) {
        ++end_y;
    }
    size = QSize(end_x - clamped_cursor_x, end_y - clamped_cursor_y);
    active = true;
}

void GridSelection::stepWithShift(const QPoint& cursor, const QPoint& delta, int columns, int rows) noexcept
{
    const int safe_columns = std::max(1, columns);
    const int safe_rows = std::max(1, rows);
    const int clamped_cursor_x = std::clamp(cursor.x(), 0, safe_columns - 1);
    const int clamped_cursor_y = std::clamp(cursor.y(), 0, safe_rows - 1);

    if (!active) {
        size = QSize(1, 1);
    }

    const int next_width = (delta.x() != 0)
        ? StepAxisSpan(size.width(), delta.x(), clamped_cursor_x, safe_columns)
        : size.width();
    const int next_height = (delta.y() != 0)
        ? StepAxisSpan(size.height(), delta.y(), clamped_cursor_y, safe_rows)
        : size.height();

    size = QSize(next_width, next_height);
    active = true;
}

void GridSelection::clampToGrid(const QPoint& cursor, int columns, int rows) noexcept
{
    if (!active) {
        return;
    }
    const int safe_columns = std::max(1, columns);
    const int safe_rows = std::max(1, rows);
    const int clamped_cursor_x = std::clamp(cursor.x(), 0, safe_columns - 1);
    const int clamped_cursor_y = std::clamp(cursor.y(), 0, safe_rows - 1);

    size = QSize(
        ClampAxisSpan(size.width(), clamped_cursor_x, safe_columns),
        ClampAxisSpan(size.height(), clamped_cursor_y, safe_rows));
}

QRect GridSelection::normalizedRect(const QPoint& cursor) const noexcept
{
    if (!active) {
        return QRect(cursor, QSize(1, 1));
    }
    int left = cursor.x();
    int top = cursor.y();
    int width = size.width();
    int height = size.height();
    if (width < 0) {
        left += width;
        width = std::abs(width) + 1;
    }
    if (height < 0) {
        top += height;
        height = std::abs(height) + 1;
    }
    return QRect(left, top, std::max(1, width), std::max(1, height));
}

} // namespace vchar64
