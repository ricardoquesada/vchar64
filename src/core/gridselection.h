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
 * @file gridselection.h
 * @brief Shared rectangular cell-grid selection state and math for `CharsetWidget`,
 *        `TilesetWidget`, and `MapWidget`.
 *
 * Stores a signed inclusive `size` anchored at the widget's cursor cell so dragging or
 * Shift+Arrow extension in any direction produces consistent bounds without collapsing
 * to 0-width or 0-height at column 0 / row 0.
 */

#include <algorithm>
#include <cmath>

#include <QPoint>
#include <QRect>
#include <QSize>

namespace vchar64 {

/**
 * @brief Signed rectangular cell selection anchored at an external cursor `(col, row)`.
 *
 * Positive `size.width()`/`height()` extends rightward/downward from the cursor
 * (inclusive of the cursor cell: `1` selects only the cursor cell). Negative values
 * extend leftward/upward (`-1` selects the cursor cell plus the cell immediately to its
 * left/above). `0` is never a valid active span.
 */
struct GridSelection {
    bool active = false;
    QSize size { 1, 1 };

    /** @brief Deactivates the selection and resets the span to `1 x 1`. */
    void clear() noexcept
    {
        active = false;
        size = QSize(1, 1);
    }

    /**
     * @brief Sets the signed inclusive selection spanning from `cursor` to `target`,
     *        clamped to `[0, cols - 1] x [0, rows - 1]`.
     */
    void dragTo(const QPoint& cursor, const QPoint& target, int cols, int rows) noexcept
    {
        const int safe_cols = std::max(1, cols);
        const int safe_rows = std::max(1, rows);
        const int clamped_cx = std::clamp(cursor.x(), 0, safe_cols - 1);
        const int clamped_cy = std::clamp(cursor.y(), 0, safe_rows - 1);
        const int clamped_tx = std::clamp(target.x(), 0, safe_cols - 1);
        const int clamped_ty = std::clamp(target.y(), 0, safe_rows - 1);

        int end_x = clamped_tx;
        int end_y = clamped_ty;
        if (end_x >= clamped_cx) {
            ++end_x;
        }
        if (end_y >= clamped_cy) {
            ++end_y;
        }
        size = QSize(end_x - clamped_cx, end_y - clamped_cy);
        active = true;
    }

    /**
     * @brief Extends or shrinks the selection by `delta` (from Shift+Arrow input),
     *        skipping the degenerate `0` span and clamping to `[0, cols - 1] x [0, rows - 1]`.
     *
     * At `cursor.x() == 0`, negative width is impossible so the lower bound is `1`
     * (never collapsing to `0` or `-0`). Same for `cursor.y() == 0`.
     */
    void stepWithShift(const QPoint& cursor, const QPoint& delta, int cols, int rows) noexcept
    {
        const int safe_cols = std::max(1, cols);
        const int safe_rows = std::max(1, rows);
        const int clamped_cx = std::clamp(cursor.x(), 0, safe_cols - 1);
        const int clamped_cy = std::clamp(cursor.y(), 0, safe_rows - 1);

        if (!active) {
            size = QSize(1, 1);
        }

        const auto step_axis = [](int current, int step, int cursor_pos, int axis_len) noexcept {
            int next = current + step;
            if (next == 0) {
                next = (step < 0) ? -1 : 1;
            }
            const int min_val = (cursor_pos > 0) ? -cursor_pos : 1;
            const int max_val = axis_len - cursor_pos;
            return std::clamp(next, min_val, max_val);
        };

        const int next_w = (delta.x() != 0)
            ? step_axis(size.width(), delta.x(), clamped_cx, safe_cols)
            : size.width();
        const int next_h = (delta.y() != 0)
            ? step_axis(size.height(), delta.y(), clamped_cy, safe_rows)
            : size.height();

        size = QSize(next_w, next_h);
        active = true;
    }

    /**
     * @brief Re-clamps an active selection span to `[0, cols - 1] x [0, rows - 1]`
     *        after the grid dimensions change without collapsing any axis to `0`.
     */
    void clampToGrid(const QPoint& cursor, int cols, int rows) noexcept
    {
        if (!active) {
            return;
        }
        const int safe_cols = std::max(1, cols);
        const int safe_rows = std::max(1, rows);
        const int clamped_cx = std::clamp(cursor.x(), 0, safe_cols - 1);
        const int clamped_cy = std::clamp(cursor.y(), 0, safe_rows - 1);

        const auto clamp_axis = [](int current, int cursor_pos, int axis_len) noexcept {
            const int min_val = (cursor_pos > 0) ? -cursor_pos : 1;
            const int max_val = axis_len - cursor_pos;
            int clamped = std::clamp(current, min_val, max_val);
            if (clamped == 0) {
                clamped = 1;
            }
            return clamped;
        };

        size = QSize(
            clamp_axis(size.width(), clamped_cx, safe_cols),
            clamp_axis(size.height(), clamped_cy, safe_rows));
    }

    /**
     * @brief Returns the normalized positive cell rectangle `[left, top, width, height]`
     *        corresponding to `(cursor, size)`. When `!active`, returns the `1 x 1` cell at `cursor`.
     */
    [[nodiscard]] QRect normalizedRect(const QPoint& cursor) const noexcept
    {
        if (!active) {
            return QRect(cursor, QSize(1, 1));
        }
        int x = cursor.x();
        int y = cursor.y();
        int w = size.width();
        int h = size.height();
        if (w < 0) {
            x += w;
            w = std::abs(w) + 1;
        }
        if (h < 0) {
            y += h;
            h = std::abs(h) + 1;
        }
        return QRect(x, y, std::max(1, w), std::max(1, h));
    }
};

} // namespace vchar64
