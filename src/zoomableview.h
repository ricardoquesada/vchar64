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
 * @file zoomableview.h
 * @brief Interface shared by every zoomable canvas (map, tile editor, charset, tileset).
 */

#pragma once

#include <optional>

#include <QPointF>

#include "core/viewportcamera.h"

/**
 * @brief Non-`QObject` zoom interface that lets `MainWindow` drive any canvas uniformly.
 *
 * Implementers also declare a `zoomChanged(qreal)` Qt signal (an interface cannot
 * declare signals because it is not a `QObject`). Zoom is expressed in logical screen
 * pixels per C64 pixel, so `1.0` is "Actual Size" (shown as `100%`).
 *
 * Example:
 * @code
 * if (auto* view = dynamic_cast<ZoomableView*>(focused_widget)) {
 *     view->zoomIn(); // 200% -> 250%
 * }
 * @endcode
 */
class ZoomableView {
public:
    virtual ~ZoomableView() = default;

    /** @brief Current magnification (logical px per C64 px). */
    [[nodiscard]] virtual qreal zoomFactor() const = 0;

    /**
     * @brief Applies a clamped magnification.
     * @param zoom Target magnification (logical px per C64 px).
     * @param anchorPx Optional point (widget-local px) that stays fixed on screen;
     *        `std::nullopt` anchors at the center of the visible area.
     */
    virtual void setZoomFactor(qreal zoom, std::optional<QPointF> anchorPx) = 0;

    /** @brief Fits the whole content into the visible area (snapped down when crisp zoom is on). */
    virtual void zoomToFit() = 0;

    /** @brief Increases zoom by one `ViewportCamera::kZoomStep`. */
    virtual void zoomIn() { setZoomFactor(zoomFactor() * ViewportCamera::kZoomStep, std::nullopt); }

    /** @brief Decreases zoom by one `ViewportCamera::kZoomStep`. */
    virtual void zoomOut() { setZoomFactor(zoomFactor() / ViewportCamera::kZoomStep, std::nullopt); }

    /** @brief Resets zoom to one logical screen pixel per C64 pixel (`100%`). */
    virtual void zoomToActualSize() { setZoomFactor(1.0, std::nullopt); }

protected:
    ZoomableView() = default;
    ZoomableView(const ZoomableView&) = default;
    ZoomableView& operator=(const ZoomableView&) = default;
};
