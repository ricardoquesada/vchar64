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

#ifndef VCHAR64_VIEWPORTNAVIGATOR_H_
#define VCHAR64_VIEWPORTNAVIGATOR_H_

#include <optional>

#include <QCursor>
#include <QEvent>
#include <QGestureEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QTimer>
#include <QWheelEvent>
#include <QWidget>
#include <QtGlobal>

// Event filter that translates pinch, smart zoom, wheel, and middle-drag input
// on a single widget into pan and zoom signals.
//
// C++ port of Pixem's `ViewportZoomController`. Raw event values are
// interpreted by the headless `vchar64::nav` helpers; this class handles only
// the Qt event plumbing.
//
//   Input                                   | Signal
//   ----------------------------------------|----------------------------------
//   `ZoomNativeGesture` / `QPinchGesture`   | `zoomBy(exp(value), fingers)`
//   `Ctrl`/`Cmd` + wheel                    | `zoomBy(1.25^(delta/120), cursor)`
//   `SmartZoomNativeGesture`                | `smartZoomRequested(cursor)`
//   Plain wheel (`Mode::FreeCamera` only)   | `panBy(delta)`
//   `PanNativeGesture`, middle-button drag  | `panBy(delta)`
//
// Anchors are reported in the target widget's local coordinates.
// `gestureStarted()` and `gestureEnded()` bracket each zoom interaction
// (native gesture phases, or a 150 ms idle timeout for wheels, which have no
// phases) so canvases can snap to crisp zoom.
class ViewportNavigator : public QObject {
    Q_OBJECT

public:
    // Controls how plain (unmodified) wheel events are handled.
    enum class Mode {
        // Plain wheel pans the camera (map, tile editor).
        FreeCamera,
        // Plain wheel is left to the enclosing `QScrollArea` (charset,
        // tileset).
        ScrollArea,
    };

    // Installs the filter on `target`, which also serves as the `QObject`
    // parent.
    ViewportNavigator(QWidget* target, Mode mode);

signals:
    // Emitted to multiply the zoom by `factor`, keeping `anchorPx`
    // (target-local) fixed.
    void zoomBy(qreal factor, QPointF anchorPx);
    // Emitted to move the content by `deltaPx` logical pixels.
    void panBy(QPointF deltaPx);
    // Emitted to toggle between fit-to-view and the previous zoom, anchored at
    // `anchorPx`.
    void smartZoomRequested(QPointF anchorPx);
    // Emitted when a zoom interaction begins (cancel any snap animation).
    void gestureStarted();
    // Emitted when a zoom interaction ends (snap to crisp zoom if enabled).
    void gestureEnded();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    bool handleNativeGesture(QNativeGestureEvent* event);
    bool handlePinchGesture(QGestureEvent* event);
    bool handleWheel(QWheelEvent* event);
    bool handleMousePress(QMouseEvent* event);
    bool handleMouseMove(QMouseEvent* event);
    bool handleMouseRelease(QMouseEvent* event);
    void beginZoomInteraction();
    void endZoomInteraction();

    QPointer<QWidget> _target;
    Mode _mode;
    QTimer _wheelIdleTimer;
    bool _nativeGestureActive = false;
    bool _zoomInteractionActive = false;
    std::optional<QPointF> _panLastPos;
    std::optional<QCursor> _cursorBeforePan;
};

#endif // VCHAR64_VIEWPORTNAVIGATOR_H_
