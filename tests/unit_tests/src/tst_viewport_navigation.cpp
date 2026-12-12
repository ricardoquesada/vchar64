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

// Headless `QTest` suite for the trackpad / mouse navigation core:
// `ViewportCamera` (anchored zoom, overscroll clamping, cursor following, fit)
// and `vchar64::nav` (wheel / pinch interpretation, crisp-zoom snapping, and
// anchored scroll-area compensation).

#include <cmath>
#include <limits>
#include <optional>

#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QTest>

#include "core/navigationinput.h"
#include "core/viewportcamera.h"

namespace {

constexpr qreal kTolerance = 1e-9;

// Returns true when `actual` and `expected` differ by less than `tolerance`.
[[nodiscard]] bool NearlyEqual(qreal actual, qreal expected, qreal tolerance = kTolerance)
{
    return std::abs(actual - expected) < tolerance;
}

// Returns true when both coordinates of `actual` match `expected` within `tolerance`.
[[nodiscard]] bool NearlyEqualPoint(const QPointF& actual, const QPointF& expected, qreal tolerance = kTolerance)
{
    return NearlyEqual(actual.x(), expected.x(), tolerance) && NearlyEqual(actual.y(), expected.y(), tolerance);
}

} // namespace

class TestViewportNavigation : public QObject {
    Q_OBJECT

private slots:
    void cameraMapsContentAndScreen();
    void cameraAnchoredZoomKeepsAnchorFixed_data();
    void cameraAnchoredZoomKeepsAnchorFixed();
    void cameraZoomClampsAndRejectsNonFinite();
    void cameraOverscrollBounds();
    void cameraEnsureVisibleMinimalPan();
    void cameraFitZoom();
    void wheelZoomTrackpadEqualsOneNotch();
    void wheelZoomMultiplier();
    void wheelPanDelta();
    void nativeZoomMultiplier();
    void nearestCrispZoom_data();
    void nearestCrispZoom();
    void floorCrispZoom_data();
    void floorCrispZoom();
    void anchoredScrollOffset();
};

void TestViewportNavigation::cameraMapsContentAndScreen()
{
    const QSizeF viewport(640.0, 400.0);
    const QSizeF content(320.0, 200.0);
    ViewportCamera camera(2.0);
    camera.centerOn(content);

    QVERIFY(NearlyEqualPoint(camera.viewCenter(), QPointF(160.0, 100.0)));
    QVERIFY(NearlyEqualPoint(camera.viewportOrigin(viewport), QPointF(0.0, 0.0)));
    QVERIFY(NearlyEqualPoint(camera.contentToScreen(QPointF(240.0, 150.0), viewport), QPointF(480.0, 300.0)));
    QVERIFY(NearlyEqualPoint(camera.screenToContent(QPointF(480.0, 300.0), viewport), QPointF(240.0, 150.0)));

    const QRectF visible = camera.visibleContentRect(viewport);
    QVERIFY(NearlyEqualPoint(visible.topLeft(), QPointF(0.0, 0.0)));
    QVERIFY(NearlyEqual(visible.width(), 320.0));
    QVERIFY(NearlyEqual(visible.height(), 200.0));
}

void TestViewportNavigation::cameraAnchoredZoomKeepsAnchorFixed_data()
{
    QTest::addColumn<qreal>("startZoom");
    QTest::addColumn<qreal>("targetZoom");
    QTest::addColumn<QPointF>("anchor");

    // Golden example from the design doc: zoom 2 -> 3 anchored at (480, 300).
    QTest::newRow("design-doc golden") << 2.0 << 3.0 << QPointF(480.0, 300.0);
    QTest::newRow("zoom out at top-left") << 4.0 << 1.5 << QPointF(0.0, 0.0);
    QTest::newRow("zoom in at bottom-right") << 1.0 << 7.25 << QPointF(639.0, 399.0);
    QTest::newRow("fractional pinch step") << 2.37 << 2.37 * 1.0315 << QPointF(123.5, 77.25);
    QTest::newRow("deep zoom") << 0.5 << 64.0 << QPointF(320.0, 10.0);
}

void TestViewportNavigation::cameraAnchoredZoomKeepsAnchorFixed()
{
    QFETCH(qreal, startZoom);
    QFETCH(qreal, targetZoom);
    QFETCH(QPointF, anchor);

    const QSizeF viewport(640.0, 400.0);
    const QSizeF content(320.0, 200.0);
    ViewportCamera camera(startZoom);
    camera.centerOn(content);

    const QPointF content_under_anchor = camera.screenToContent(anchor, viewport);
    QVERIFY(camera.setZoom(targetZoom, viewport, content, anchor));
    QVERIFY(NearlyEqual(camera.zoom(), targetZoom));
    QVERIFY(NearlyEqualPoint(camera.contentToScreen(content_under_anchor, viewport), anchor, 1e-6));
}

void TestViewportNavigation::cameraZoomClampsAndRejectsNonFinite()
{
    const QSizeF viewport(640.0, 400.0);
    const QSizeF content(320.0, 200.0);
    ViewportCamera camera(2.0);

    QVERIFY(!camera.setZoom(std::numeric_limits<qreal>::quiet_NaN(), viewport, content, std::nullopt));
    QVERIFY(!camera.setZoom(std::numeric_limits<qreal>::infinity(), viewport, content, std::nullopt));
    QVERIFY(!camera.setZoom(-std::numeric_limits<qreal>::infinity(), viewport, content, std::nullopt));
    QVERIFY(NearlyEqual(camera.zoom(), 2.0));

    QVERIFY(camera.setZoom(1e6, viewport, content, std::nullopt));
    QVERIFY(NearlyEqual(camera.zoom(), ViewportCamera::kMaxZoom));
    QVERIFY(camera.setZoom(1e-6, viewport, content, std::nullopt));
    QVERIFY(NearlyEqual(camera.zoom(), ViewportCamera::kMinZoom));
    QVERIFY(!camera.setZoom(1e-9, viewport, content, std::nullopt));

    const ViewportCamera nan_camera(std::numeric_limits<qreal>::quiet_NaN());
    QVERIFY(NearlyEqual(nan_camera.zoom(), 1.0));
}

void TestViewportNavigation::cameraOverscrollBounds()
{
    const QSizeF content(320.0, 200.0);
    const qreal margin = 320.0; // max(width, height, 256)
    ViewportCamera camera(2.0);
    camera.centerOn(content);

    QVERIFY(camera.panByPixels(QPointF(1e9, 1e9), content));
    QVERIFY(NearlyEqualPoint(camera.viewCenter(), QPointF(-margin, -margin)));
    QVERIFY(camera.panByPixels(QPointF(-1e9, -1e9), content));
    QVERIFY(NearlyEqualPoint(camera.viewCenter(), QPointF(content.width() + margin, content.height() + margin)));

    QVERIFY(!camera.panByPixels(QPointF(0.0, 0.0), content));
    QVERIFY(!camera.panByPixels(QPointF(std::numeric_limits<qreal>::quiet_NaN(), 1.0), content));

    // Tiny contents still get the 256 px minimum overscroll margin.
    const QSizeF tiny_content(8.0, 8.0);
    ViewportCamera tiny_camera(4.0);
    QVERIFY(tiny_camera.panByPixels(QPointF(1e9, 0.0), tiny_content));
    QVERIFY(NearlyEqual(tiny_camera.viewCenter().x(), -256.0));
}

void TestViewportNavigation::cameraEnsureVisibleMinimalPan()
{
    const QSizeF viewport(640.0, 400.0);
    const QSizeF content(3200.0, 2000.0);
    ViewportCamera camera(2.0);
    camera.setViewCenter(QPointF(160.0, 100.0), content);

    // Already visible: no pan.
    QVERIFY(!camera.ensureVisible(QRectF(100.0, 100.0, 16.0, 16.0), viewport, content, 8.0));

    // Off the right edge: pan exactly so the right edge sits `margin` px inside.
    QVERIFY(camera.ensureVisible(QRectF(400.0, 100.0, 16.0, 16.0), viewport, content, 8.0));
    const QPointF right_edge = camera.contentToScreen(QPointF(416.0, 116.0), viewport);
    QVERIFY(NearlyEqual(right_edge.x(), 640.0 - 8.0));
    QVERIFY(NearlyEqual(camera.contentToScreen(QPointF(400.0, 100.0), viewport).y(), 200.0));

    // Off the top-left: the leading edges align to the margin.
    QVERIFY(camera.ensureVisible(QRectF(0.0, 0.0, 16.0, 16.0), viewport, content, 8.0));
    QVERIFY(NearlyEqualPoint(camera.contentToScreen(QPointF(0.0, 0.0), viewport), QPointF(8.0, 8.0)));
}

void TestViewportNavigation::cameraFitZoom()
{
    const ViewportCamera camera(1.0);
    QVERIFY(!camera.fitZoom(QSizeF(640.0, 400.0), QSizeF(0.0, 200.0), 0.0).has_value());
    QVERIFY(!camera.fitZoom(QSizeF(10.0, 10.0), QSizeF(320.0, 200.0), 8.0).has_value());

    const std::optional<qreal> letterbox = camera.fitZoom(QSizeF(640.0, 400.0), QSizeF(320.0, 100.0), 0.0);
    QVERIFY(letterbox.has_value());
    QVERIFY(NearlyEqual(*letterbox, 2.0));

    const std::optional<qreal> with_margin = camera.fitZoom(QSizeF(656.0, 416.0), QSizeF(320.0, 200.0), 8.0);
    QVERIFY(with_margin.has_value());
    QVERIFY(NearlyEqual(*with_margin, 2.0));

    const std::optional<qreal> huge_map = camera.fitZoom(QSizeF(100.0, 100.0), QSizeF(1e6, 1e6), 0.0);
    QVERIFY(huge_map.has_value());
    QVERIFY(NearlyEqual(*huge_map, ViewportCamera::kMinZoom));
}

void TestViewportNavigation::wheelZoomTrackpadEqualsOneNotch()
{
    // Regression: a macOS trackpad Cmd+scroll emits dozens of tiny deltas. They
    // must compose to the same zoom as one mouse notch instead of one full preset
    // step each (the old behavior jumped from 100% to 25%/200% in one swipe).
    qreal accumulated = 1.0;
    for (int event_index = 0; event_index < 40; ++event_index) {
        accumulated *= vchar64::nav::WheelZoomMultiplier(3);
    }
    QVERIFY(NearlyEqual(accumulated, vchar64::nav::WheelZoomMultiplier(120)));
    QVERIFY(NearlyEqual(accumulated, 1.25));
}

void TestViewportNavigation::wheelZoomMultiplier()
{
    QVERIFY(NearlyEqual(vchar64::nav::WheelZoomMultiplier(0), 1.0));
    QVERIFY(NearlyEqual(vchar64::nav::WheelZoomMultiplier(120), 1.25));
    QVERIFY(NearlyEqual(vchar64::nav::WheelZoomMultiplier(-120), 0.8));
    QVERIFY(NearlyEqual(vchar64::nav::WheelZoomMultiplier(120 * 100), vchar64::nav::kMaxWheelZoomMultiplier));
    QVERIFY(NearlyEqual(vchar64::nav::WheelZoomMultiplier(-120 * 100), vchar64::nav::kMinWheelZoomMultiplier));
}

void TestViewportNavigation::wheelPanDelta()
{
    using vchar64::nav::WheelPanDelta;

    // Trackpad pixel deltas win over angle deltas.
    const std::optional<QPointF> trackpad = WheelPanDelta(QPoint(3, -7), QPoint(24, -56), Qt::NoModifier, Qt::ScrollUpdate);
    QVERIFY(trackpad.has_value());
    QVERIFY(NearlyEqualPoint(*trackpad, QPointF(3.0, -7.0)));

    // One mouse notch pans 48 px.
    const std::optional<QPointF> notch = WheelPanDelta(QPoint(), QPoint(0, -120), Qt::NoModifier, Qt::NoScrollPhase);
    QVERIFY(notch.has_value());
    QVERIFY(NearlyEqualPoint(*notch, QPointF(0.0, -48.0)));

    // Shift turns a vertical-only wheel into horizontal panning.
    const std::optional<QPointF> shifted = WheelPanDelta(QPoint(), QPoint(0, 120), Qt::ShiftModifier, Qt::NoScrollPhase);
    QVERIFY(shifted.has_value());
    QVERIFY(NearlyEqualPoint(*shifted, QPointF(48.0, 0.0)));

    // Ctrl (Cmd on macOS) is reserved for zoom.
    QVERIFY(!WheelPanDelta(QPoint(3, 3), QPoint(0, 120), Qt::ControlModifier, Qt::ScrollUpdate).has_value());

    // Phase-only trackpad events are still consumed as zero pans.
    const std::optional<QPointF> phase_only = WheelPanDelta(QPoint(), QPoint(), Qt::NoModifier, Qt::ScrollEnd);
    QVERIFY(phase_only.has_value());
    QVERIFY(phase_only->isNull());

    QVERIFY(!WheelPanDelta(QPoint(), QPoint(), Qt::NoModifier, Qt::NoScrollPhase).has_value());
}

void TestViewportNavigation::nativeZoomMultiplier()
{
    using vchar64::nav::NativeZoomMultiplier;

    QVERIFY(NearlyEqual(NativeZoomMultiplier(0.0), 1.0));
    QVERIFY(NearlyEqual(NativeZoomMultiplier(std::numeric_limits<qreal>::quiet_NaN()), 1.0));
    QVERIFY(NearlyEqual(NativeZoomMultiplier(0.031), std::exp(0.031)));
    QVERIFY(NearlyEqual(NativeZoomMultiplier(0.2) * NativeZoomMultiplier(-0.2), 1.0));
    QVERIFY(NearlyEqual(NativeZoomMultiplier(50.0), std::exp(vchar64::nav::kMaxNativeZoomDelta)));
    QVERIFY(NearlyEqual(NativeZoomMultiplier(-50.0), std::exp(-vchar64::nav::kMaxNativeZoomDelta)));
}

void TestViewportNavigation::nearestCrispZoom_data()
{
    QTest::addColumn<qreal>("zoom");
    QTest::addColumn<qreal>("devicePixelRatio");
    QTest::addColumn<qreal>("expected");

    QTest::newRow("retina 3.09") << 3.09 << 2.0 << 3.0;
    QTest::newRow("standard 3.09") << 3.09 << 1.0 << 3.0;
    QTest::newRow("150% scaling 2.10") << 2.10 << 1.5 << 2.0;
    QTest::newRow("retina zoomed out 0.30") << 0.30 << 2.0 << 0.25;
    QTest::newRow("retina half-step") << 1.3 << 2.0 << 1.5;
    QTest::newRow("125% scaling") << 2.0 << 1.25 << 2.4;
    QTest::newRow("3x dpr") << 1.0 << 3.0 << 1.0;
    QTest::newRow("clamped to min") << 1e-6 << 1.0 << ViewportCamera::kMinZoom;
    QTest::newRow("clamped to max") << 1e6 << 1.0 << ViewportCamera::kMaxZoom;
}

void TestViewportNavigation::nearestCrispZoom()
{
    QFETCH(qreal, zoom);
    QFETCH(qreal, devicePixelRatio);
    QFETCH(qreal, expected);

    const qreal snapped = vchar64::nav::NearestCrispZoom(
        zoom, devicePixelRatio, ViewportCamera::kMinZoom, ViewportCamera::kMaxZoom);
    QVERIFY2(NearlyEqual(snapped, expected), qPrintable(QStringLiteral("got %1").arg(snapped)));
}

void TestViewportNavigation::floorCrispZoom_data()
{
    QTest::addColumn<qreal>("zoom");
    QTest::addColumn<qreal>("devicePixelRatio");
    QTest::addColumn<qreal>("expected");

    QTest::newRow("standard 3.9") << 3.9 << 1.0 << 3.0;
    QTest::newRow("retina 3.9") << 3.9 << 2.0 << 3.5;
    QTest::newRow("exact integer survives noise") << 2.9999999999 << 1.0 << 3.0;
    QTest::newRow("zoomed out 0.4") << 0.4 << 1.0 << 1.0 / 3.0;
    QTest::newRow("exact half") << 0.5 << 1.0 << 0.5;
}

void TestViewportNavigation::floorCrispZoom()
{
    QFETCH(qreal, zoom);
    QFETCH(qreal, devicePixelRatio);
    QFETCH(qreal, expected);

    const qreal snapped = vchar64::nav::FloorCrispZoom(
        zoom, devicePixelRatio, ViewportCamera::kMinZoom, ViewportCamera::kMaxZoom);
    QVERIFY2(NearlyEqual(snapped, expected), qPrintable(QStringLiteral("got %1").arg(snapped)));
}

void TestViewportNavigation::anchoredScrollOffset()
{
    using vchar64::nav::AnchoredScrollOffset;

    QVERIFY(NearlyEqualPoint(
        AnchoredScrollOffset(QPointF(0.0, 0.0), QPointF(100.0, 50.0), 2.0, 4.0),
        QPointF(100.0, 50.0)));

    // The content point under the anchor is identical before and after.
    const QPointF old_scroll(37.0, 512.0);
    const QPointF anchor(210.0, 95.0);
    const QPointF new_scroll = AnchoredScrollOffset(old_scroll, anchor, 2.0, 2.6);
    QVERIFY(NearlyEqualPoint((old_scroll + anchor) / 2.0, (new_scroll + anchor) / 2.6, 1e-6));

    // Invalid zooms leave the scroll offset untouched.
    QVERIFY(NearlyEqualPoint(AnchoredScrollOffset(old_scroll, anchor, 0.0, 2.0), old_scroll));
}

QTEST_GUILESS_MAIN(TestViewportNavigation)

#include "tst_viewport_navigation.moc"
