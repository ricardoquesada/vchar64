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
    void dragTo(const QPoint& cursor, const QPoint& target, int cols, int rows) noexcept;

    // Extends or shrinks the selection by `delta` (from Shift+Arrow input),
    // skipping the degenerate 0 span and clamping to
    // `[0, cols - 1] x [0, rows - 1]`. At `cursor.x() == 0`, negative width is
    // impossible so the lower bound is 1 (never collapsing to 0 or -0); the
    // same holds for `cursor.y() == 0`.
    void stepWithShift(const QPoint& cursor, const QPoint& delta, int cols, int rows) noexcept;

    // Re-clamps an active selection span to `[0, cols - 1] x [0, rows - 1]`
    // after the grid dimensions change without collapsing any axis to 0.
    void clampToGrid(const QPoint& cursor, int cols, int rows) noexcept;

    // Returns the normalized positive cell rectangle `[left, top, width, height]`
    // corresponding to `(cursor, size)`. When `!active`, returns the 1x1 cell
    // at `cursor`.
    [[nodiscard]] QRect normalizedRect(const QPoint& cursor) const noexcept;
};

} // namespace vchar64

#endif // VCHAR64_CORE_GRIDSELECTION_H_
