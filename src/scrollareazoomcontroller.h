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

#ifndef VCHAR64_SCROLLAREAZOOMCONTROLLER_H_
#define VCHAR64_SCROLLAREAZOOMCONTROLLER_H_

#include <functional>
#include <optional>

#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QScrollArea>
#include <QWidget>
#include <QtGlobal>

class ViewportNavigator;
class ZoomableView;

// Connects a ViewportNavigator to a scroll-area-hosted ZoomableView (charset,
// tileset) for cursor-anchored pinch and Ctrl/Cmd+scroll zoom.
//
// The browsers keep their native scrollbars ("Strategy A"): plain scrolling is
// left to QScrollArea, while pinch, Ctrl/Cmd+wheel, smart zoom, and
// middle-drag panning are routed through this controller. Zoom changes keep
// the point under the cursor fixed by compensating the scrollbars (see
// rescaleAnchored()), and snap to crisp zoom when the gesture ends if
// Preferences::getSnapZoomToPixels() is enabled.
class ScrollAreaZoomController : public QObject {
    Q_OBJECT

public:
    // Smallest browser magnification (half a screen px per C64 px).
    static constexpr qreal kMinBrowserZoom = 0.5;
    // Largest browser magnification.
    static constexpr qreal kMaxBrowserZoom = 16.0;

    // Creates the controller (parented to content) and its navigator. content
    // is the widget placed inside a QScrollArea (via setWidget() / .ui), and
    // view is the same object seen through its ZoomableView interface.
    ScrollAreaZoomController(QWidget* content, ZoomableView* view);

    // Returns the QScrollArea whose viewport hosts content, or nullptr.
    [[nodiscard]] static QScrollArea* findEnclosingScrollArea(const QWidget* content);

    // Clamps zoom to [kMinBrowserZoom, kMaxBrowserZoom]. Returns the clamped
    // zoom, or std::nullopt when zoom is not finite.
    [[nodiscard]] static std::optional<qreal> clampBrowserZoom(qreal zoom) noexcept;

    // Returns the zoom that fits contentWidth C64 px to the hosting viewport
    // width, snapped down to a crisp zoom when
    // Preferences::getSnapZoomToPixels() is enabled. Returns std::nullopt when
    // content is not hosted in a scroll area.
    [[nodiscard]] static std::optional<qreal> fitWidthZoom(const QWidget* content, qreal contentWidth);

    // Applies a zoom change while keeping anchorContentPx fixed on screen.
    //
    // Records the scroll offset, runs applyZoom (which must store newZoom and
    // update the widget's minimum size and geometry), resizes content
    // synchronously so QScrollArea recomputes its scrollbar ranges, then moves
    // the scrollbars with vchar64::nav::AnchoredScrollOffset(). Passing
    // std::nullopt for anchorContentPx anchors at the center of the visible
    // area.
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
    void onSnapZoomToPixelsChanged(bool enabled);

private:
    QPointer<QWidget> _content;
    ZoomableView* _view = nullptr;
    ViewportNavigator* _navigator = nullptr;
    // Last zoom anchor stored in scroll-area viewport coordinates so it stays
    // valid after intermediate zoom steps shift _content->pos().
    std::optional<QPointF> _lastAnchorViewport;
    std::optional<qreal> _zoomBeforeSmartFit;
};

#endif // VCHAR64_SCROLLAREAZOOMCONTROLLER_H_
