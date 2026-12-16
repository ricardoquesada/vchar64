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

#ifndef VCHAR64_CORE_GRIDSELECTION_H_
#define VCHAR64_CORE_GRIDSELECTION_H_

#include <algorithm>
#include <cmath>

#include <QPoint>
#include <QRect>
#include <QSize>

namespace vchar64 {

// Signed rectangular cell-grid selection shared by `CharsetWidget`,
// `TilesetWidget`, and `MapWidget`, anchored at an external cursor `(col, row)`.
//
// Positive `size.width()` / `height()` extends rightward / downward from the
// cursor (inclusive of the cursor cell: 1 selects only the cursor cell).
// Negative values extend leftward / upward (-1 selects the cursor cell plus the
// cell immediately to its left or above). 0 is never a valid active span.
struct GridSelection {
    bool active = false;
    QSize size { 1, 1 };

    // Deactivates the selection and resets the span to 1x1.
    void clear() noexcept
    {
        active = false;
        size = QSize(1, 1);
    }

    // Sets the signed inclusive selection spanning from `cursor` to `target`,
    // clamped to `[0, cols - 1] x [0, rows - 1]`.
    void dragTo(const QPoint& cursor, const QPoint& target, int cols, int rows) noexcept
    {
        const int safe_columns = std::max(1, cols);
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

    // Extends or shrinks the selection by `delta` (from Shift+Arrow input),
    // skipping the degenerate 0 span and clamping to
    // `[0, cols - 1] x [0, rows - 1]`. At `cursor.x() == 0`, negative width is
    // impossible so the lower bound is 1 (never collapsing to 0 or -0); the
    // same holds for `cursor.y() == 0`.
    void stepWithShift(const QPoint& cursor, const QPoint& delta, int cols, int rows) noexcept
    {
        const int safe_columns = std::max(1, cols);
        const int safe_rows = std::max(1, rows);
        const int clamped_cursor_x = std::clamp(cursor.x(), 0, safe_columns - 1);
        const int clamped_cursor_y = std::clamp(cursor.y(), 0, safe_rows - 1);

        if (!active) {
            size = QSize(1, 1);
        }

        const auto step_axis = [](int current_span, int step_delta, int cursor_position, int axis_length) noexcept -> int {
            int next_span = current_span + step_delta;
            if (next_span == 0) {
                next_span = (step_delta < 0) ? -1 : 1;
            }
            const int min_span = (cursor_position > 0) ? -cursor_position : 1;
            const int max_span = axis_length - cursor_position;
            return std::clamp(next_span, min_span, max_span);
        };

        const int next_width = (delta.x() != 0)
            ? step_axis(size.width(), delta.x(), clamped_cursor_x, safe_columns)
            : size.width();
        const int next_height = (delta.y() != 0)
            ? step_axis(size.height(), delta.y(), clamped_cursor_y, safe_rows)
            : size.height();

        size = QSize(next_width, next_height);
        active = true;
    }

    // Re-clamps an active selection span to `[0, cols - 1] x [0, rows - 1]`
    // after the grid dimensions change without collapsing any axis to 0.
    void clampToGrid(const QPoint& cursor, int cols, int rows) noexcept
    {
        if (!active) {
            return;
        }
        const int safe_columns = std::max(1, cols);
        const int safe_rows = std::max(1, rows);
        const int clamped_cursor_x = std::clamp(cursor.x(), 0, safe_columns - 1);
        const int clamped_cursor_y = std::clamp(cursor.y(), 0, safe_rows - 1);

        const auto clamp_axis = [](int current_span, int cursor_position, int axis_length) noexcept -> int {
            const int min_span = (cursor_position > 0) ? -cursor_position : 1;
            const int max_span = axis_length - cursor_position;
            int clamped_span = std::clamp(current_span, min_span, max_span);
            if (clamped_span == 0) {
                clamped_span = 1;
            }
            return clamped_span;
        };

        size = QSize(
            clamp_axis(size.width(), clamped_cursor_x, safe_columns),
            clamp_axis(size.height(), clamped_cursor_y, safe_rows));
    }

    // Returns the normalized positive cell rectangle `[left, top, width, height]`
    // corresponding to `(cursor, size)`. When `!active`, returns the 1x1 cell
    // at `cursor`.
    [[nodiscard]] QRect normalizedRect(const QPoint& cursor) const noexcept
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
};

} // namespace vchar64

#endif // VCHAR64_CORE_GRIDSELECTION_H_
