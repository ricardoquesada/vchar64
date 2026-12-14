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
 * @file scrollareazoomcontroller.h
 * @brief Cursor-anchored pinch / Cmd+scroll zoom for widgets hosted inside a `QScrollArea`.
 */

#pragma once

#include <functional>
#include <optional>

#include <QObject>
#include <QPointF>
#include <QPointer>

QT_BEGIN_NAMESPACE
class QScrollArea;
class QWidget;
QT_END_NAMESPACE

class ViewportNavigator;
class ZoomableView;

/**
 * @brief Connects a `ViewportNavigator` to a scroll-area-hosted `ZoomableView` (charset, tileset).
 *
 * The browsers keep their native scrollbars ("Strategy A"): plain scrolling is left to
 * `QScrollArea`, while pinch, `Ctrl`/`Cmd`+wheel, smart zoom, and middle-drag panning are
 * routed through this controller. Zoom changes keep the point under the cursor fixed by
 * compensating the scrollbars (see `rescaleAnchored()`), and snap to crisp zoom when the
 * gesture ends if `Preferences::getSnapZoomToPixels()` is enabled.
 */
class ScrollAreaZoomController : public QObject {
    Q_OBJECT

public:
    /** @brief Smallest browser magnification (half a screen px per C64 px). */
    static constexpr qreal kMinBrowserZoom = 0.5;
    /** @brief Largest browser magnification. */
    static constexpr qreal kMaxBrowserZoom = 16.0;

    /**
     * @brief Creates the controller (parented to `content`) and its navigator.
     * @param content Widget placed inside a `QScrollArea` (via `setWidget()` / `.ui`).
     * @param view The same object seen through its `ZoomableView` interface.
     */
    ScrollAreaZoomController(QWidget* content, ZoomableView* view);

    /** @brief Returns the `QScrollArea` whose viewport hosts `content`, or `nullptr`. */
    [[nodiscard]] static QScrollArea* findEnclosingScrollArea(const QWidget* content);

    /**
     * @brief Clamps `zoom` to `[kMinBrowserZoom, kMaxBrowserZoom]`.
     * @return The clamped zoom, or `std::nullopt` when `zoom` is not finite.
     */
    [[nodiscard]] static std::optional<qreal> clampBrowserZoom(qreal zoom) noexcept;

    /**
     * @brief Returns the zoom that fits `contentWidth` C64 px to the hosting viewport width.
     *
     * Snapped down to a crisp zoom when `Preferences::getSnapZoomToPixels()` is enabled.
     * Returns `std::nullopt` when `content` is not hosted in a scroll area.
     */
    [[nodiscard]] static std::optional<qreal> fitWidthZoom(const QWidget* content, qreal contentWidth);

    /**
     * @brief Applies a zoom change while keeping `anchorContentPx` fixed on screen.
     *
     * Steps: record the scroll offset, run `applyZoom` (which must update the widget's
     * minimum size), resize the widget synchronously so `QScrollArea` recomputes its
     * scrollbar ranges, then move the scrollbars with `vchar64::nav::AnchoredScrollOffset()`.
     *
     * @param content Scroll-area-hosted widget being rescaled.
     * @param oldZoom Magnification before the change.
     * @param newZoom Magnification after the change.
     * @param anchorContentPx Point in `content` coordinates to keep fixed; `std::nullopt`
     *        anchors at the center of the visible area.
     * @param applyZoom Callback that stores `newZoom` and updates geometry.
     */
    static void rescaleAnchored(
        QWidget* content,
        qreal oldZoom,
        qreal newZoom,
        std::optional<QPointF> anchorContentPx,
        const std::function<void()>& applyZoom);

private slots:
    void onZoomBy(qreal factor, QPointF anchorPx);
    void onPanBy(QPointF deltaPx);
    void onSmartZoom(QPointF anchorPx);
    void onGestureEnded();

private:
    QPointer<QWidget> _content;
    ZoomableView* _view = nullptr;
    ViewportNavigator* _navigator = nullptr;
    // Last zoom anchor stored in scroll-area viewport coordinates so it stays valid
    // after intermediate zoom steps shift `_content->pos()`.
    std::optional<QPointF> _lastAnchorViewport;
    std::optional<qreal> _zoomBeforeSmartFit;
};
