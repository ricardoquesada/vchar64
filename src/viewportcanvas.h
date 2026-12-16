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

#ifndef VCHAR64_VIEWPORTCANVAS_H_
#define VCHAR64_VIEWPORTCANVAS_H_

#include <optional>

#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSizeF>
#include <QWidget>

#include "core/viewportcamera.h"
#include "zoomableview.h"

QT_BEGIN_NAMESPACE
class QPainter;
class QResizeEvent;
class QVariantAnimation;
QT_END_NAMESPACE

class ViewportNavigator;

// Base `QWidget` that owns a `ViewportCamera` and Pixem-style trackpad
// navigation for the map and tile editor canvases.
//
// Subclasses (`MapWidget`, `BigCharWidget`) only report their `contentSize()`
// in C64 pixels and paint in content coordinates after `beginContentPaint()`.
// This class owns everything camera-related:
//
// - Pinch / `Cmd`+scroll zoom anchored at the fingers or cursor, two-finger /
//   wheel / middle-drag panning, and smart zoom (via an internal
//   `ViewportNavigator`).
// - Crisp-zoom snapping after a gesture (eased over 120 ms) when
//   `Preferences::getSnapZoomToPixels()` is enabled.
// - Optional auto-fit (re-fit on resize until the user zooms or pans manually).
// - A neutral desk backdrop with a 1 px artboard border around the content.
//
// Example subclass paint:
//   void MyCanvas::paintEvent(QPaintEvent* event) {
//       QPainter painter(this);
//       paintBackdrop(painter, event->rect());
//       const QRectF visible = beginContentPaint(painter, event->rect());
//       // Draw C64-pixel content intersecting `visible`.
//   }
class ViewportCanvas : public QWidget, public ZoomableView {
    Q_OBJECT

public:
    // Camera snapshot used for per-document view memory.
    struct CameraState {
        qreal zoom = 2.0;
        QPointF viewCenter;
    };

    explicit ViewportCanvas(QWidget* parent = nullptr);
    ~ViewportCanvas() override;

    [[nodiscard]] qreal zoomFactor() const override;
    // Cancels any snap animation and auto-fit, then applies `zoom` around
    // `anchorPx`.
    void setZoomFactor(qreal zoom, std::optional<QPointF> anchorPx) override;
    // Fits and centers the content, re-arming auto-fit for canvases that
    // prefer it.
    void zoomToFit() override;

    [[nodiscard]] CameraState cameraState() const noexcept;
    // Restores a snapshot from `cameraState()` and disables auto-fit.
    void setCameraState(const CameraState& state);

signals:
    // Emitted after the magnification changes (logical px per C64 px).
    void zoomChanged(qreal zoom);

protected:
    // Returns the content extent in C64 pixels (for example, map cells x tile
    // size x 8).
    [[nodiscard]] virtual QSizeF contentSize() const = 0;

    // Opts into auto-fit, re-fitting on resize until the first manual zoom or
    // pan.
    void setAutoFitPreferred(bool preferred);

    // Notifies the camera when a subclass's `contentSize()` changes.
    void notifyContentSizeChanged();

    // Centers the content without changing the zoom.
    void centerContent();
    // Centers the viewport on `contentPoint` (C64 px) and disables auto-fit.
    void centerOnContentPoint(const QPointF& contentPoint);
    // Returns the content-space rectangle currently covered by the viewport.
    [[nodiscard]] QRectF visibleContentRect() const;

    // Fills `exposed` with the desk color and draws the artboard border.
    void paintBackdrop(QPainter& painter, const QRect& exposed) const;

    // Applies the camera transform (`translate(origin) * scale(zoom)`) to
    // `painter` and returns the exposed area in content coordinates (not
    // clipped to the content).
    QRectF beginContentPaint(QPainter& painter, const QRect& exposed) const;

    // Maps a widget-local point to content coordinates (C64 px).
    [[nodiscard]] QPointF contentPointAt(const QPointF& screenPx) const;
    // Maps a content-space rectangle to widget-local coordinates.
    [[nodiscard]] QRectF contentRectToScreen(const QRectF& contentRect) const;
    // Returns `true` when `screenPx` lies over the content (not the desk area).
    [[nodiscard]] bool isInsideContent(const QPointF& screenPx) const;

    // Pans minimally so `contentRect` stays visible for keyboard cursor
    // following.
    void ensureContentVisible(const QRectF& contentRect);

    void resizeEvent(QResizeEvent* event) override;

private slots:
    void onNavigatorZoomBy(qreal factor, QPointF anchorPx);
    void onNavigatorPanBy(QPointF deltaPx);
    void onNavigatorSmartZoom(QPointF anchorPx);
    void onNavigatorGestureStarted();
    void onNavigatorGestureEnded();

private:
    // Applies `zoom` around `anchorPx` without touching animation or auto-fit
    // state.
    void applyZoom(qreal zoom, std::optional<QPointF> anchorPx);
    // Fits and centers the content without changing auto-fit state.
    void fitToViewport();
    // Eases from the current zoom to `targetZoom` around `anchorPx`.
    void animateZoomTo(qreal targetZoom, std::optional<QPointF> anchorPx);
    void stopSnapAnimation();
    // Returns the camera origin rounded to whole device pixels to avoid seams
    // between tile blits.
    [[nodiscard]] QPointF snappedOrigin() const;
    [[nodiscard]] QSizeF viewportSize() const;

    ViewportCamera _camera;
    ViewportNavigator* _navigator = nullptr;
    QVariantAnimation* _snapAnimation = nullptr;
    std::optional<QPointF> _snapAnchor;
    std::optional<QPointF> _lastGestureAnchor;
    std::optional<qreal> _zoomBeforeSmartFit;
    bool _autoFitPreferred = false;
    bool _autoFitActive = false;
};

#endif // VCHAR64_VIEWPORTCANVAS_H_
