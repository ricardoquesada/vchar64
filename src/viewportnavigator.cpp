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

// ViewportNavigator implementation: Qt event plumbing for native trackpad
// gestures, the QPinchGesture fallback, wheel zoom/pan, and middle-drag panning.

#include "viewportnavigator.h"

#include <algorithm>
#include <cmath>
#include <optional>

#include <QCursor>
#include <QEvent>
#include <QGestureEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QObject>
#include <QPinchGesture>
#include <QPointF>
#include <QTimer>
#include <QWheelEvent>
#include <QWidget>

#include "core/navigationinput.h"

namespace {

// Wheels have no gesture phases; this idle gap after the last Ctrl+wheel event
// ends the zoom interaction (and triggers crisp-zoom snapping).
constexpr int kWheelIdleTimeoutMs = 150;

// Maps a native gesture's anchor into `target`'s local coordinate space.
// On macOS, Qt 6 forwards `QNativeGestureEvent` to child widgets with `position()`
// still in top-level window coordinates rather than child-local coordinates, so
// widgets offset from the window's top-left (such as `BigCharWidget` inside
// `QMdiArea` or bottom docks) must derive local coordinates from `globalPosition()`.
[[nodiscard]] QPointF NativeGestureLocalPosition(const QWidget* target, const QNativeGestureEvent* event)
{
    if (target == nullptr) {
        return event->position();
    }
    return target->mapFromGlobal(event->globalPosition());
}

} // namespace

ViewportNavigator::ViewportNavigator(QWidget* target, Mode mode)
    : QObject(target)
    , _target(target)
    , _mode(mode)
{
    Q_ASSERT(target != nullptr);

    _wheelIdleTimer.setSingleShot(true);
    _wheelIdleTimer.setInterval(kWheelIdleTimeoutMs);
    connect(&_wheelIdleTimer, &QTimer::timeout, this, &ViewportNavigator::endZoomInteraction);

    target->installEventFilter(this);
#ifndef Q_OS_MACOS
    // macOS always delivers QNativeGestureEvent for trackpad pinches. Elsewhere
    // (e.g. touchscreens, some X11 setups) fall back to Qt's gesture recognizer.
    target->grabGesture(Qt::PinchGesture);
#endif
}

bool ViewportNavigator::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != _target) {
        return QObject::eventFilter(watched, event);
    }

    switch (event->type()) {
    case QEvent::NativeGesture:
        return handleNativeGesture(static_cast<QNativeGestureEvent*>(event));
    case QEvent::Gesture:
        return handlePinchGesture(static_cast<QGestureEvent*>(event));
    case QEvent::Wheel:
        return handleWheel(static_cast<QWheelEvent*>(event));
    case QEvent::MouseButtonPress:
        return handleMousePress(static_cast<QMouseEvent*>(event));
    case QEvent::MouseMove:
        return handleMouseMove(static_cast<QMouseEvent*>(event));
    case QEvent::MouseButtonRelease:
        return handleMouseRelease(static_cast<QMouseEvent*>(event));
    default:
        return QObject::eventFilter(watched, event);
    }
}

bool ViewportNavigator::handleNativeGesture(QNativeGestureEvent* event)
{
    switch (event->gestureType()) {
    case Qt::BeginNativeGesture:
        _nativeGestureActive = true;
        beginZoomInteraction();
        event->accept();
        return true;
    case Qt::ZoomNativeGesture:
        _nativeGestureActive = true;
        beginZoomInteraction();
        emit zoomBy(vchar64::nav::NativeZoomMultiplier(event->value()), NativeGestureLocalPosition(_target, event));
        event->accept();
        return true;
    case Qt::EndNativeGesture:
        _nativeGestureActive = false;
        endZoomInteraction();
        event->accept();
        return true;
    case Qt::SmartZoomNativeGesture:
        emit smartZoomRequested(NativeGestureLocalPosition(_target, event));
        event->accept();
        return true;
    case Qt::PanNativeGesture: {
        const QPointF delta = event->delta();
        if (std::isfinite(delta.x()) && std::isfinite(delta.y()) && !delta.isNull()) {
            emit panBy(delta);
        }
        event->accept();
        return true;
    }
    default:
        return false;
    }
}

bool ViewportNavigator::handlePinchGesture(QGestureEvent* event)
{
    // A platform that streams native gestures may also synthesize QPinchGesture;
    // never apply the same pinch twice.
    if (_nativeGestureActive) {
        return false;
    }
    auto* const pinch = static_cast<QPinchGesture*>(event->gesture(Qt::PinchGesture));
    if (pinch == nullptr || _target == nullptr) {
        return false;
    }

    if (pinch->state() == Qt::GestureStarted) {
        beginZoomInteraction();
    }

    if ((pinch->changeFlags() & QPinchGesture::ScaleFactorChanged) != 0) {
        const qreal scale_factor = pinch->scaleFactor();
        if (std::isfinite(scale_factor) && scale_factor > 0.0 && std::abs(scale_factor - 1.0) > 1e-6) {
            const QPointF global_anchor = pinch->hasHotSpot() ? pinch->hotSpot() : pinch->centerPoint();
            emit zoomBy(
                std::clamp(scale_factor, vchar64::nav::kMinWheelZoomMultiplier, vchar64::nav::kMaxWheelZoomMultiplier),
                _target->mapFromGlobal(global_anchor));
        }
    }

    if (pinch->state() == Qt::GestureFinished || pinch->state() == Qt::GestureCanceled) {
        endZoomInteraction();
    }
    event->accept(pinch);
    return true;
}

bool ViewportNavigator::handleWheel(QWheelEvent* event)
{
    if ((event->modifiers() & Qt::ControlModifier) != 0) {
        // Trackpads may report only pixel deltas; fall back to them for zoom.
        const int angle_delta_y = (event->angleDelta().y() != 0) ? event->angleDelta().y() : event->pixelDelta().y();
        const qreal multiplier = vchar64::nav::WheelZoomMultiplier(angle_delta_y);
        if (multiplier != 1.0) {
            beginZoomInteraction();
            emit zoomBy(multiplier, event->position());
            _wheelIdleTimer.start();
        }
        event->accept();
        return true;
    }

    if (_mode != Mode::FreeCamera) {
        return false;
    }

    const std::optional<QPointF> pan_delta = vchar64::nav::WheelPanDelta(
        event->pixelDelta(), event->angleDelta(), event->modifiers(), event->phase());
    if (!pan_delta.has_value()) {
        return false;
    }
    if (!pan_delta->isNull()) {
        emit panBy(*pan_delta);
    }
    event->accept();
    return true;
}

bool ViewportNavigator::handleMousePress(QMouseEvent* event)
{
    if (event->button() != Qt::MiddleButton || _target == nullptr) {
        return false;
    }
    // Track global coordinates so scroll-area content shifting beneath the cursor
    // during panning never feeds back into the delta calculation.
    _panLastPos = event->globalPosition();
    if (!_cursorBeforePan.has_value()) {
        _cursorBeforePan = _target->cursor();
    }
    _target->setCursor(Qt::ClosedHandCursor);
    event->accept();
    return true;
}

bool ViewportNavigator::handleMouseMove(QMouseEvent* event)
{
    if (!_panLastPos.has_value()) {
        return false;
    }
    if ((event->buttons() & Qt::MiddleButton) == 0) {
        // Recover cleanly if the middle-button release happened outside the window.
        _panLastPos.reset();
        if (_target != nullptr && _cursorBeforePan.has_value()) {
            _target->setCursor(*_cursorBeforePan);
        }
        _cursorBeforePan.reset();
        return false;
    }
    const QPointF global_position = event->globalPosition();
    const QPointF delta = global_position - *_panLastPos;
    _panLastPos = global_position;
    if (!delta.isNull()) {
        emit panBy(delta);
    }
    event->accept();
    return true;
}

bool ViewportNavigator::handleMouseRelease(QMouseEvent* event)
{
    if (event->button() != Qt::MiddleButton || !_panLastPos.has_value()) {
        return false;
    }
    _panLastPos.reset();
    if (_target != nullptr && _cursorBeforePan.has_value()) {
        _target->setCursor(*_cursorBeforePan);
    }
    _cursorBeforePan.reset();
    event->accept();
    return true;
}

void ViewportNavigator::beginZoomInteraction()
{
    if (_zoomInteractionActive) {
        return;
    }
    _zoomInteractionActive = true;
    emit gestureStarted();
}

void ViewportNavigator::endZoomInteraction()
{
    _wheelIdleTimer.stop();
    if (!_zoomInteractionActive) {
        return;
    }
    _zoomInteractionActive = false;
    emit gestureEnded();
}
