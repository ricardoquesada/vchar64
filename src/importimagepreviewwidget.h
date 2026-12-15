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

/**
 * @file importimagepreviewwidget.h
 * @brief Shared QImage preview widget with 2:1 Multicolor aspect scaling, grid overlay,
 *        opt-in cell hover tracking, trackpad-friendly wheel scrubbing, and interactive
 *        character-coordinate region selection (`vchar64`).
 */

#pragma once

#include <QImage>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QWidget>

class QContextMenuEvent;
class QEvent;
class QMouseEvent;
class QPaintEvent;
class QRectF;
class QWheelEvent;

/**
 * @brief Renders a `QImage` scaled to fit while preserving aspect ratio, with optional
 *        2x horizontal Multicolor pixel stretch, character/tile grid overlay, opt-in
 *        `_cellPixelSize` hover tracking, trackpad-accumulated wheel scrubbing, and
 *        mouse drag-selection in `8x8` character coordinates.
 */
class ImportImagePreviewWidget : public QWidget {
    Q_OBJECT

public:
    explicit ImportImagePreviewWidget(QWidget* parent = nullptr);
    ~ImportImagePreviewWidget() override;

    /** @brief Sets the preview image and normalizes `devicePixelRatio` to `1.0`. */
    void setImage(const QImage& image);
    /** @brief Returns the currently displayed preview image (null if unset). */
    [[nodiscard]] const QImage& image() const noexcept;
    /** @brief Clears the displayed image and resets the preview to empty. */
    void clearImage();

    /** @brief Enables 2x horizontal display scaling for native `4x8` Multicolor previews. */
    void setDoubleWideMulticolor(bool enabled);

    /** @brief Toggles the character/tile grid overlay. */
    void enableGrid(bool enabled);

    /** @brief Sets the grid cell spacing in logical display pixels (clamped `>= 1`, default `8x8`). */
    void setCellPixelSize(const QSize& cellPixelSize);

    /** @brief Enables or disables hover cell tracking (`hoveredCellChanged`) without requiring a mouse drag; toggles `setMouseTracking()` and resets hover to `QPoint(-1, -1)` when disabled. */
    void setHoverTrackingEnabled(bool enabled);

    /** @brief Enables or disables mouse-wheel scrubbing (`wheelStepped`) with trackpad angle accumulation; resets the accumulator when disabled. */
    void setWheelScrubEnabled(bool enabled);

    /** @brief Enables or disables interactive left-drag character-region selection and right-click clearing. */
    void setSelectionEnabled(bool enabled);

    /** @brief Sets the highlighted crop region in `8x8` character coordinates, clamped to image bounds (empty clears). */
    void setSelectedRegion(const QRect& region);
    /** @brief Returns the active character-coordinate crop region, or an empty `QRect` if unset. */
    [[nodiscard]] QRect selectedRegion() const noexcept;
    /** @brief Clears any active selection (`_selecting = false`) and emits `selectedRegionUpdated(QRect())`. */
    void clearSelection();

    [[nodiscard]] QSize minimumSizeHint() const override;
    [[nodiscard]] QSize sizeHint() const override;

signals:
    /** @brief Emitted when interactive drag selection, Shift+click extension, or clearing changes the crop rect. */
    void selectedRegionUpdated(const QRect& region);
    /** @brief Emitted when hover tracking is enabled and the pointer moves to a different `_cellPixelSize` cell (or `QPoint(-1, -1)` outside). */
    void hoveredCellChanged(const QPoint& cell);
    /** @brief Emitted when wheel scrubbing is enabled and accumulated vertical wheel delta reaches whole 120-unit notches. */
    void wheelStepped(int deltaSteps);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    [[nodiscard]] QSize logicalDisplaySize() const noexcept;
    [[nodiscard]] QSize charGridSize() const noexcept;
    [[nodiscard]] QRectF targetRect() const noexcept;
    [[nodiscard]] QPoint mapWidgetPosToChar(const QPointF& pos) const noexcept;
    [[nodiscard]] QPoint mapWidgetPosToCell(const QPointF& pos) const noexcept;
    [[nodiscard]] QRect buildSelectionFromAnchor(const QPoint& targetChar) const noexcept;
    void updateHoveredCell(const QPoint& cell);

    QImage _image;
    bool _doubleWideMulticolor = false;
    bool _displayGrid = false;
    QSize _cellPixelSize { 8, 8 };
    bool _hoverTrackingEnabled = false;
    bool _wheelScrubEnabled = false;
    QPoint _lastHoveredCell { -1, -1 };
    int _wheelAngleAccum = 0;
    bool _selectionEnabled = false;
    bool _selecting = false;
    QPoint _anchorChar { 0, 0 };
    QRect _selectedRegion;
};
