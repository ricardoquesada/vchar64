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

#include "viewportcanvas.h"

#include <cmath>
#include <optional>

#include <QAbstractAnimation>
#include <QColor>
#include <QEasingCurve>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QResizeEvent>
#include <QRgb>
#include <QSizeF>
#include <QSizePolicy>
#include <QVariant>
#include <QVariantAnimation>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "core/navigationinput.h"
#include "core/viewportcamera.h"
#include "preferences.h"
#include "viewportnavigator.h"

namespace {

// Gap (logical px) kept around the content by fit-to-window and cursor following.
constexpr qreal kViewportMarginPx = 8.0;
// Duration of the post-gesture ease to the nearest crisp zoom.
constexpr int kSnapAnimationMs = 120;
// Zoom differences below this are not worth animating.
constexpr qreal kZoomEpsilon = 1e-6;
// Desk (area outside the content) and artboard border colors for light and dark palettes.
constexpr QRgb kLightDeskColor = qRgb(216, 218, 222);
constexpr QRgb kDarkDeskColor = qRgb(26, 26, 28);
constexpr QRgb kLightBorderColor = qRgba(0, 0, 0, 56);
constexpr QRgb kDarkBorderColor = qRgba(255, 255, 255, 42);
// Palette window lightness below which the UI is considered dark.
constexpr int kDarkPaletteLightness = 128;

} // namespace

ViewportCanvas::ViewportCanvas(QWidget* parent)
    : QWidget(parent)
    , _navigator(new ViewportNavigator(this, ViewportNavigator::Mode::FreeCamera))
    , _snapAnimation(new QVariantAnimation(this))
{
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    _snapAnimation->setDuration(kSnapAnimationMs);
    _snapAnimation->setEasingCurve(QEasingCurve::OutCubic);
    connect(_snapAnimation, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        applyZoom(value.toReal(), _snapAnchor);
    });

    connect(_navigator, &ViewportNavigator::zoomBy, this, &ViewportCanvas::onNavigatorZoomBy);
    connect(_navigator, &ViewportNavigator::panBy, this, &ViewportCanvas::onNavigatorPanBy);
    connect(_navigator, &ViewportNavigator::smartZoomRequested, this, &ViewportCanvas::onNavigatorSmartZoom);
    connect(_navigator, &ViewportNavigator::gestureStarted, this, &ViewportCanvas::onNavigatorGestureStarted);
    connect(_navigator, &ViewportNavigator::gestureEnded, this, &ViewportCanvas::onNavigatorGestureEnded);
    connect(&Preferences::getInstance(), &Preferences::snapZoomToPixelsChanged, this, [this](bool enabled) {
        if (_autoFitActive) {
            fitToViewport();
            return;
        }
        if (!enabled) {
            return;
        }
        const qreal crisp_zoom = vchar64::nav::NearestCrispZoom(
            _camera.zoom(), devicePixelRatioF(), ViewportCamera::kMinZoom, ViewportCamera::kMaxZoom);
        animateZoomTo(crisp_zoom, std::nullopt);
    });
}

ViewportCanvas::~ViewportCanvas() = default;

qreal ViewportCanvas::zoomFactor() const
{
    return _camera.zoom();
}

void ViewportCanvas::setZoomFactor(qreal zoom, std::optional<QPointF> anchor_px)
{
    stopSnapAnimation();
    _autoFitActive = false;
    _zoomBeforeSmartFit.reset();
    applyZoom(zoom, anchor_px);
}

void ViewportCanvas::zoomToFit()
{
    stopSnapAnimation();
    _autoFitActive = _autoFitPreferred;
    fitToViewport();
}

ViewportCanvas::CameraState ViewportCanvas::cameraState() const noexcept
{
    return CameraState { _camera.zoom(), _camera.viewCenter() };
}

void ViewportCanvas::setCameraState(const CameraState& state)
{
    stopSnapAnimation();
    _autoFitActive = false;
    _zoomBeforeSmartFit.reset();
    applyZoom(state.zoom, std::nullopt);
    _camera.setViewCenter(state.viewCenter, contentSize());
    update();
}

void ViewportCanvas::setAutoFitPreferred(bool preferred)
{
    _autoFitPreferred = preferred;
    _autoFitActive = preferred;
}

void ViewportCanvas::notifyContentSizeChanged()
{
    if (_autoFitActive) {
        fitToViewport();
        return;
    }
    // Re-clamp the center against the new overscroll bounds.
    _camera.setViewCenter(_camera.viewCenter(), contentSize());
    update();
}

void ViewportCanvas::centerContent()
{
    _camera.centerOn(contentSize());
    update();
}

void ViewportCanvas::centerOnContentPoint(const QPointF& content_point)
{
    stopSnapAnimation();
    if (_camera.setViewCenter(content_point, contentSize())) {
        _autoFitActive = false;
        update();
    }
}

QRectF ViewportCanvas::visibleContentRect() const
{
    return _camera.visibleContentRect(viewportSize());
}

void ViewportCanvas::paintBackdrop(QPainter& painter, const QRect& exposed) const
{
    const bool is_dark = palette().color(QPalette::Window).lightness() < kDarkPaletteLightness;
    painter.fillRect(exposed, QColor::fromRgb(is_dark ? kDarkDeskColor : kLightDeskColor));

    const QSizeF content_size = contentSize();
    if (content_size.isEmpty()) {
        return;
    }
    QPen border_pen(QColor::fromRgba(is_dark ? kDarkBorderColor : kLightBorderColor));
    border_pen.setCosmetic(true);
    painter.save();
    painter.setPen(border_pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(contentRectToScreen(QRectF(QPointF(0.0, 0.0), content_size)).adjusted(-0.5, -0.5, 0.5, 0.5));
    painter.restore();
}

QRectF ViewportCanvas::beginContentPaint(QPainter& painter, const QRect& exposed) const
{
    painter.translate(snappedOrigin());
    painter.scale(_camera.zoom(), _camera.zoom());
    return painter.transform().inverted().mapRect(QRectF(exposed));
}

QPointF ViewportCanvas::contentPointAt(const QPointF& screen_px) const
{
    return (screen_px - snappedOrigin()) / _camera.zoom();
}

QRectF ViewportCanvas::contentRectToScreen(const QRectF& content_rect) const
{
    const QPointF origin = snappedOrigin();
    const qreal zoom = _camera.zoom();
    return QRectF(origin + content_rect.topLeft() * zoom, content_rect.size() * zoom);
}

bool ViewportCanvas::isInsideContent(const QPointF& screen_px) const
{
    const QPointF content_point = contentPointAt(screen_px);
    const QSizeF content_size = contentSize();
    return content_point.x() >= 0.0 && content_point.y() >= 0.0
        && content_point.x() < content_size.width() && content_point.y() < content_size.height();
}

void ViewportCanvas::ensureContentVisible(const QRectF& content_rect)
{
    stopSnapAnimation();
    if (_camera.ensureVisible(content_rect, viewportSize(), contentSize(), kViewportMarginPx)) {
        _autoFitActive = false;
        update();
    }
}

void ViewportCanvas::resizeEvent(QResizeEvent* event)
{
    if (_autoFitActive) {
        fitToViewport();
    }
    QWidget::resizeEvent(event);
}

void ViewportCanvas::onNavigatorZoomBy(qreal factor, QPointF anchor_px)
{
    stopSnapAnimation();
    _autoFitActive = false;
    _zoomBeforeSmartFit.reset();
    _lastGestureAnchor = anchor_px;
    applyZoom(_camera.zoom() * factor, anchor_px);
}

void ViewportCanvas::onNavigatorPanBy(QPointF delta_px)
{
    stopSnapAnimation();
    if (_camera.panByPixels(delta_px, contentSize())) {
        _autoFitActive = false;
        update();
    }
}

void ViewportCanvas::onNavigatorSmartZoom(QPointF anchor_px)
{
    stopSnapAnimation();
    // Two-finger double-tap toggles between "fit" and the zoom used before fitting.
    if (_zoomBeforeSmartFit.has_value()) {
        const qreal restored_zoom = *_zoomBeforeSmartFit;
        _zoomBeforeSmartFit.reset();
        _autoFitActive = false;
        animateZoomTo(restored_zoom, anchor_px);
        return;
    }
    _zoomBeforeSmartFit = _camera.zoom();
    fitToViewport();
}

void ViewportCanvas::onNavigatorGestureStarted()
{
    stopSnapAnimation();
}

void ViewportCanvas::onNavigatorGestureEnded()
{
    if (!Preferences::getInstance().getSnapZoomToPixels()) {
        return;
    }
    const qreal crisp_zoom = vchar64::nav::NearestCrispZoom(
        _camera.zoom(), devicePixelRatioF(), ViewportCamera::kMinZoom, ViewportCamera::kMaxZoom);
    animateZoomTo(crisp_zoom, _lastGestureAnchor);
}

void ViewportCanvas::applyZoom(qreal zoom, std::optional<QPointF> anchor_px)
{
    if (!_camera.setZoom(zoom, viewportSize(), contentSize(), anchor_px)) {
        return;
    }
    update();
    emit zoomChanged(_camera.zoom());
}

void ViewportCanvas::fitToViewport()
{
    stopSnapAnimation();
    const std::optional<qreal> fit_zoom = _camera.fitZoom(viewportSize(), contentSize(), kViewportMarginPx);
    if (fit_zoom.has_value()) {
        const qreal target_zoom = Preferences::getInstance().getSnapZoomToPixels()
            ? vchar64::nav::FloorCrispZoom(*fit_zoom, devicePixelRatioF(), ViewportCamera::kMinZoom, ViewportCamera::kMaxZoom)
            : *fit_zoom;
        applyZoom(target_zoom, std::nullopt);
    }
    centerContent();
}

void ViewportCanvas::animateZoomTo(qreal target_zoom, std::optional<QPointF> anchor_px)
{
    stopSnapAnimation();
    if (std::abs(target_zoom - _camera.zoom()) < kZoomEpsilon) {
        return;
    }
    _snapAnchor = anchor_px;
    _snapAnimation->setStartValue(_camera.zoom());
    _snapAnimation->setEndValue(target_zoom);
    _snapAnimation->start();
}

void ViewportCanvas::stopSnapAnimation()
{
    if (_snapAnimation->state() == QAbstractAnimation::Running) {
        _snapAnimation->stop();
    }
}

QPointF ViewportCanvas::snappedOrigin() const
{
    const QPointF origin = _camera.viewportOrigin(viewportSize());
    const qreal device_pixel_ratio = devicePixelRatioF();
    return QPointF(
        std::round(origin.x() * device_pixel_ratio) / device_pixel_ratio,
        std::round(origin.y() * device_pixel_ratio) / device_pixel_ratio);
}

QSizeF ViewportCanvas::viewportSize() const
{
    return QSizeF(size());
}
