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

// Shared QImage preview widget supporting 2:1 Multicolor aspect display,
// configurable character/tile grid overlays, opt-in cell hover tracking,
// trackpad-friendly wheel scrubbing, and interactive character-unit drag
// selection with right-click clearing.

#include "importimagepreviewwidget.h"

#include <algorithm>
#include <cmath>

#include <QAction>
#include <QColor>
#include <QContextMenuEvent>
#include <QEvent>
#include <QGuiApplication>
#include <QImage>
#include <QMenu>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QSizePolicy>
#include <QWheelEvent>
#include <QWidget>

namespace {

constexpr int kDefaultDisplayWidth = 320;
constexpr int kDefaultDisplayHeight = 200;
constexpr int kCharPixelSize = 8;
// Suppress grid lines independently per axis when spacing drops below 4 screen pixels
// so dense 32x32 font or image previews do not fill solidly with grid lines.
constexpr qreal kMinGridStepScreenPx = 4.0;
// Standard Qt vertical wheel notch size (eighth-degree units: 15 degrees = 120).
constexpr int kWheelStepDelta = 120;

} // namespace

ImportImagePreviewWidget::ImportImagePreviewWidget(QWidget* parent)
    : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMinimumSize(kDefaultDisplayWidth, kDefaultDisplayHeight);
}

ImportImagePreviewWidget::~ImportImagePreviewWidget() = default;

void ImportImagePreviewWidget::setImage(const QImage& image)
{
    _image = image;
    if (!_image.isNull()) {
        // Normalize DPR so Qt paints the raw pixel buffer 1:1 into targetRect().
        _image.setDevicePixelRatio(1.0);
        if (_selecting) {
            const QRect grid_bounds(QPoint(0, 0), charGridSize());
            const QRect clamped = _selectedRegion.intersected(grid_bounds);
            if (clamped.isEmpty()) {
                _selecting = false;
                _selectedRegion = QRect();
            } else {
                _selectedRegion = clamped;
            }
        }
    } else {
        _selecting = false;
        _selectedRegion = QRect();
        updateHoveredCell(QPoint(-1, -1));
    }

    updateGeometry();
    update();
}

const QImage& ImportImagePreviewWidget::image() const noexcept
{
    return _image;
}

void ImportImagePreviewWidget::clearImage()
{
    _image = QImage();
    _selecting = false;
    _selectedRegion = QRect();
    updateHoveredCell(QPoint(-1, -1));
    updateGeometry();
    update();
}

void ImportImagePreviewWidget::setDoubleWideMulticolor(bool enabled)
{
    if (_doubleWideMulticolor == enabled) {
        return;
    }

    _doubleWideMulticolor = enabled;
    if (!_image.isNull() && _selecting) {
        const QSize grid_size = charGridSize();
        const QRect clamped = _selectedRegion.intersected(QRect(QPoint(0, 0), grid_size));
        if (clamped.isEmpty()) {
            _selecting = false;
            _selectedRegion = QRect();
        } else {
            _selectedRegion = clamped;
            _anchorChar = QPoint(
                std::clamp(_anchorChar.x(), 0, grid_size.width() - 1),
                std::clamp(_anchorChar.y(), 0, grid_size.height() - 1));
        }
    }
    updateGeometry();
    update();
}

void ImportImagePreviewWidget::enableGrid(bool enabled)
{
    if (_displayGrid == enabled) {
        return;
    }

    _displayGrid = enabled;
    update();
}

void ImportImagePreviewWidget::setCellPixelSize(const QSize& cell_pixel_size)
{
    const QSize clamped(
        std::max(1, cell_pixel_size.width()),
        std::max(1, cell_pixel_size.height()));
    if (_cellPixelSize == clamped) {
        return;
    }

    _cellPixelSize = clamped;
    if (_displayGrid) {
        update();
    }
}

void ImportImagePreviewWidget::setHoverTrackingEnabled(bool enabled)
{
    _hoverTrackingEnabled = enabled;
    setMouseTracking(enabled);
    if (!enabled) {
        updateHoveredCell(QPoint(-1, -1));
    }
}

void ImportImagePreviewWidget::setWheelScrubEnabled(bool enabled)
{
    _wheelScrubEnabled = enabled;
    if (!enabled) {
        _wheelAngleAccum = 0;
    }
}

void ImportImagePreviewWidget::setSelectionEnabled(bool enabled)
{
    if (_selectionEnabled == enabled) {
        return;
    }

    _selectionEnabled = enabled;
    if (!_selectionEnabled && _selecting) {
        _selecting = false;
        _selectedRegion = QRect();
        update();
    }
}

void ImportImagePreviewWidget::setSelectedRegion(const QRect& region)
{
    const QRect normalized = region.normalized();
    if (normalized.isEmpty()) {
        if (!_selecting && _selectedRegion.isEmpty()) {
            return;
        }
        _selecting = false;
        _selectedRegion = QRect();
        update();
        return;
    }

    const QRect clamped = _image.isNull()
        ? normalized
        : normalized.intersected(QRect(QPoint(0, 0), charGridSize()));
    if (clamped.isEmpty()) {
        _selecting = false;
        _selectedRegion = QRect();
        update();
        return;
    }

    _selecting = true;
    _selectedRegion = clamped;
    _anchorChar = clamped.topLeft();
    update();
}

QRect ImportImagePreviewWidget::selectedRegion() const noexcept
{
    return _selecting ? _selectedRegion : QRect();
}

void ImportImagePreviewWidget::clearSelection()
{
    if (!_selecting && _selectedRegion.isEmpty()) {
        return;
    }

    _selecting = false;
    _selectedRegion = QRect();
    emit selectedRegionUpdated(QRect());
    update();
}

QSize ImportImagePreviewWidget::minimumSizeHint() const
{
    return QSize(kDefaultDisplayWidth, kDefaultDisplayHeight);
}

QSize ImportImagePreviewWidget::sizeHint() const
{
    const QSize logical = logicalDisplaySize();
    return QSize(
        std::clamp(logical.width(), kDefaultDisplayWidth, 640),
        std::clamp(logical.height(), kDefaultDisplayHeight, 480));
}

void ImportImagePreviewWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);
    painter.fillRect(event->rect(), palette().color(backgroundRole()));

    if (_image.isNull()) {
        return;
    }

    const QRectF draw_rect = targetRect();
    if (draw_rect.isEmpty()) {
        return;
    }

    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(draw_rect, _image);

    const QSize logical = logicalDisplaySize();
    const qreal scale_x = draw_rect.width() / static_cast<qreal>(logical.width());
    const qreal scale_y = draw_rect.height() / static_cast<qreal>(logical.height());

    if (_displayGrid) {
        const int step_x = std::max(1, _cellPixelSize.width());
        const int step_y = std::max(1, _cellPixelSize.height());
        const bool draw_vertical = (static_cast<qreal>(step_x) * scale_x) >= kMinGridStepScreenPx;
        const bool draw_horizontal = (static_cast<qreal>(step_y) * scale_y) >= kMinGridStepScreenPx;

        if (draw_vertical || draw_horizontal) {
            QPen grid_pen;
            grid_pen.setColor(QColor(0, 128, 0));
            grid_pen.setStyle(Qt::DotLine);
            painter.setPen(grid_pen);

            if (draw_vertical) {
                for (int logical_x = 0; logical_x <= logical.width(); logical_x += step_x) {
                    const qreal screen_x = draw_rect.left() + (static_cast<qreal>(logical_x) * scale_x);
                    painter.drawLine(QPointF(screen_x, draw_rect.top()), QPointF(screen_x, draw_rect.bottom()));
                }
            }

            if (draw_horizontal) {
                for (int logical_y = 0; logical_y <= logical.height(); logical_y += step_y) {
                    const qreal screen_y = draw_rect.top() + (static_cast<qreal>(logical_y) * scale_y);
                    painter.drawLine(QPointF(draw_rect.left(), screen_y), QPointF(draw_rect.right(), screen_y));
                }
            }
        }
    }

    if (_selecting && !_selectedRegion.isEmpty()) {
        QPen selection_pen;
        selection_pen.setColor(QColor(149, 195, 244, 255));
        painter.setPen(selection_pen);
        painter.setBrush(QColor(149, 195, 244, 64));

        const qreal selection_x = draw_rect.left()
            + (static_cast<qreal>(_selectedRegion.x() * kCharPixelSize) * scale_x);
        const qreal selection_y = draw_rect.top()
            + (static_cast<qreal>(_selectedRegion.y() * kCharPixelSize) * scale_y);
        const qreal selection_width = static_cast<qreal>(_selectedRegion.width() * kCharPixelSize) * scale_x;
        const qreal selection_height = static_cast<qreal>(_selectedRegion.height() * kCharPixelSize) * scale_y;
        painter.drawRect(QRectF(selection_x, selection_y, selection_width, selection_height));
    }
}

void ImportImagePreviewWidget::mousePressEvent(QMouseEvent* event)
{
    if (!_selectionEnabled || _image.isNull() || event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }

    event->accept();
    const QPoint target_char = mapWidgetPosToChar(event->position());

    if ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0) {
        // Shift+click extends the selection from the existing anchor character.
        _selecting = true;
        _selectedRegion = buildSelectionFromAnchor(target_char);
    } else {
        // Plain click resets any prior selection and sets a new drag anchor.
        _anchorChar = target_char;
        _selecting = false;
        _selectedRegion = QRect();
    }

    emit selectedRegionUpdated(selectedRegion());
    update();
}

void ImportImagePreviewWidget::mouseMoveEvent(QMouseEvent* event)
{
    // Emit deduplicated hover updates before the drag-selection guard so hover
    // readouts work even when selection is disabled or no mouse button is held.
    if (_hoverTrackingEnabled) {
        updateHoveredCell(mapWidgetPosToCell(event->position()));
    }

    if (!_selectionEnabled || _image.isNull() || (event->buttons() & Qt::LeftButton) == 0) {
        QWidget::mouseMoveEvent(event);
        return;
    }

    event->accept();
    const QPoint target_char = mapWidgetPosToChar(event->position());
    const QRect next_region = buildSelectionFromAnchor(target_char);
    if (_selecting && next_region == _selectedRegion) {
        return;
    }
    _selecting = true;
    _selectedRegion = next_region;

    emit selectedRegionUpdated(_selectedRegion);
    update();
}

void ImportImagePreviewWidget::leaveEvent(QEvent* event)
{
    if (_hoverTrackingEnabled) {
        updateHoveredCell(QPoint(-1, -1));
    }
    QWidget::leaveEvent(event);
}

void ImportImagePreviewWidget::wheelEvent(QWheelEvent* event)
{
    if (!_wheelScrubEnabled) {
        QWidget::wheelEvent(event);
        return;
    }

    event->accept();
    const int delta_y = event->angleDelta().y();
    if (delta_y == 0) {
        return;
    }

    // Accumulate fractional vertical angle deltas (macOS trackpads emit sub-120
    // eighth-degree increments) and emit only whole 120-unit wheel notches.
    _wheelAngleAccum += delta_y;
    const int steps = _wheelAngleAccum / kWheelStepDelta;
    if (steps != 0) {
        _wheelAngleAccum -= steps * kWheelStepDelta;
        emit wheelStepped(steps);
    }
}

void ImportImagePreviewWidget::contextMenuEvent(QContextMenuEvent* event)
{
    if (!_selectionEnabled || _image.isNull()) {
        QWidget::contextMenuEvent(event);
        return;
    }

    QMenu menu(this);
    QAction* const clear_action = menu.addAction(tr("Clear Selection"));
    clear_action->setEnabled(_selecting);
    if (menu.exec(event->globalPos()) == clear_action) {
        clearSelection();
    }
    event->accept();
}

// Returns the logical display size, doubling width for native 4x8 Multicolor previews.
QSize ImportImagePreviewWidget::logicalDisplaySize() const noexcept
{
    if (_image.isNull()) {
        return QSize(kDefaultDisplayWidth, kDefaultDisplayHeight);
    }
    const int scale_x = _doubleWideMulticolor ? 2 : 1;
    return QSize(std::max(1, _image.width() * scale_x), std::max(1, _image.height()));
}

// Returns the character grid dimensions (in 8x8 display-pixel cells).
QSize ImportImagePreviewWidget::charGridSize() const noexcept
{
    const QSize logical = logicalDisplaySize();
    return QSize(
        std::max(1, logical.width() / kCharPixelSize),
        std::max(1, logical.height() / kCharPixelSize));
}

// Computes the centered aspect-preserving destination rectangle inside the widget.
QRectF ImportImagePreviewWidget::targetRect() const noexcept
{
    const QSize logical = logicalDisplaySize();
    if (logical.width() <= 0 || logical.height() <= 0 || width() <= 0 || height() <= 0) {
        return QRectF();
    }

    const qreal scale_x = static_cast<qreal>(width()) / static_cast<qreal>(logical.width());
    const qreal scale_y = static_cast<qreal>(height()) / static_cast<qreal>(logical.height());
    const qreal scale = std::min(scale_x, scale_y);
    const qreal draw_width = static_cast<qreal>(logical.width()) * scale;
    const qreal draw_height = static_cast<qreal>(logical.height()) * scale;
    const qreal offset_x = (static_cast<qreal>(width()) - draw_width) * 0.5;
    const qreal offset_y = (static_cast<qreal>(height()) - draw_height) * 0.5;
    return QRectF(offset_x, offset_y, draw_width, draw_height);
}

// Maps a widget-local pointer coordinate to the nearest clamped character cell.
QPoint ImportImagePreviewWidget::mapWidgetPosToChar(const QPointF& pos) const noexcept
{
    const QRectF draw_rect = targetRect();
    const QSize logical = logicalDisplaySize();
    const QSize char_grid = charGridSize();
    if (draw_rect.width() <= 0.0 || draw_rect.height() <= 0.0
        || logical.width() <= 0 || logical.height() <= 0) {
        return QPoint(0, 0);
    }

    // Match paintEvent()'s exact per-character pixel pitch (8 logical px per cell)
    // so hit-testing stays aligned even when logical dimensions are not multiples of 8.
    const qreal cell_width = (draw_rect.width() * static_cast<qreal>(kCharPixelSize))
        / static_cast<qreal>(logical.width());
    const qreal cell_height = (draw_rect.height() * static_cast<qreal>(kCharPixelSize))
        / static_cast<qreal>(logical.height());
    const int char_x = std::clamp(
        static_cast<int>(std::floor((pos.x() - draw_rect.left()) / cell_width)),
        0,
        char_grid.width() - 1);
    const int char_y = std::clamp(
        static_cast<int>(std::floor((pos.y() - draw_rect.top()) / cell_height)),
        0,
        char_grid.height() - 1);
    return QPoint(char_x, char_y);
}

// Maps a widget-local pointer coordinate to a `_cellPixelSize`-pitched cell,
// returning `QPoint(-1, -1)` when the image is empty or `pos` lies outside `targetRect()`.
QPoint ImportImagePreviewWidget::mapWidgetPosToCell(const QPointF& pos) const noexcept
{
    if (_image.isNull()) {
        return QPoint(-1, -1);
    }

    const QRectF draw_rect = targetRect();
    if (draw_rect.isEmpty() || !draw_rect.contains(pos)) {
        return QPoint(-1, -1);
    }

    const QSize logical = logicalDisplaySize();
    if (logical.width() <= 0 || logical.height() <= 0) {
        return QPoint(-1, -1);
    }

    const int step_x = std::max(1, _cellPixelSize.width());
    const int step_y = std::max(1, _cellPixelSize.height());
    const int grid_columns = std::max(1, logical.width() / step_x);
    const int grid_rows = std::max(1, logical.height() / step_y);
    const qreal cell_width = (draw_rect.width() * static_cast<qreal>(step_x))
        / static_cast<qreal>(logical.width());
    const qreal cell_height = (draw_rect.height() * static_cast<qreal>(step_y))
        / static_cast<qreal>(logical.height());
    if (cell_width <= 0.0 || cell_height <= 0.0) {
        return QPoint(-1, -1);
    }

    const int cell_x = std::clamp(
        static_cast<int>(std::floor((pos.x() - draw_rect.left()) / cell_width)),
        0,
        grid_columns - 1);
    const int cell_y = std::clamp(
        static_cast<int>(std::floor((pos.y() - draw_rect.top()) / cell_height)),
        0,
        grid_rows - 1);
    return QPoint(cell_x, cell_y);
}

// Returns the inclusive character-coordinate bounding box between `_anchorChar` and `target_char`.
QRect ImportImagePreviewWidget::buildSelectionFromAnchor(const QPoint& target_char) const noexcept
{
    const QSize char_grid = charGridSize();
    const int clamped_anchor_x = std::clamp(_anchorChar.x(), 0, char_grid.width() - 1);
    const int clamped_anchor_y = std::clamp(_anchorChar.y(), 0, char_grid.height() - 1);
    const int clamped_target_x = std::clamp(target_char.x(), 0, char_grid.width() - 1);
    const int clamped_target_y = std::clamp(target_char.y(), 0, char_grid.height() - 1);

    const int min_x = std::min(clamped_anchor_x, clamped_target_x);
    const int max_x = std::max(clamped_anchor_x, clamped_target_x);
    const int min_y = std::min(clamped_anchor_y, clamped_target_y);
    const int max_y = std::max(clamped_anchor_y, clamped_target_y);
    return QRect(min_x, min_y, (max_x - min_x) + 1, (max_y - min_y) + 1);
}

// Emits `hoveredCellChanged` only when the hovered cell actually changes.
void ImportImagePreviewWidget::updateHoveredCell(const QPoint& cell)
{
    if (_lastHoveredCell == cell) {
        return;
    }
    _lastHoveredCell = cell;
    emit hoveredCellChanged(_lastHoveredCell);
}
