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

#include <algorithm>
#include <array>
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
#include "core/tilesetgridlayout.h"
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
    void cameraEnsureVisibleNarrowViewportAndFitZoomRejectsNaN();
    void wheelZoomTrackpadEqualsOneNotch();
    void wheelZoomMultiplier();
    void wheelPanDelta();
    void nativeZoomMultiplier();
    void nearestCrispZoom_data();
    void nearestCrispZoom();
    void floorCrispZoom_data();
    void floorCrispZoom();
    void anchoredScrollOffset();
    void tilesetGridResponsiveReflow();
    void tilesetGridMaxSafeZoom();
    void tilesetGridFitAllZoom();
    void tilesetGridReflowedScrollOffset();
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
    QTest::addColumn<qreal>("start_zoom");
    QTest::addColumn<qreal>("target_zoom");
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
    QFETCH(qreal, start_zoom);
    QFETCH(qreal, target_zoom);
    QFETCH(QPointF, anchor);

    const QSizeF viewport(640.0, 400.0);
    const QSizeF content(320.0, 200.0);
    ViewportCamera camera(start_zoom);
    camera.centerOn(content);

    const QPointF content_under_anchor = camera.screenToContent(anchor, viewport);
    QVERIFY(camera.setZoom(target_zoom, viewport, content, anchor));
    QVERIFY(NearlyEqual(camera.zoom(), target_zoom));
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

void TestViewportNavigation::cameraEnsureVisibleNarrowViewportAndFitZoomRejectsNaN()
{
    const QSizeF content(320.0, 200.0);
    const QSizeF narrow_viewport(10.0, 10.0);
    ViewportCamera camera(1.0);
    camera.centerOn(content);

    // Margin 8.0 exceeds half of narrow_viewport (5.0): clamping keeps the target's
    // leading edge at 5.0 (inside [0, 10]) rather than panning it near/past the edge.
    QVERIFY(camera.ensureVisible(QRectF(20.0, 20.0, 4.0, 4.0), narrow_viewport, content, 8.0));
    const QPointF screen_pos = camera.contentToScreen(QPointF(20.0, 20.0), narrow_viewport);
    QVERIFY(screen_pos.x() >= 0.0 && screen_pos.x() <= narrow_viewport.width());
    QVERIFY(screen_pos.y() >= 0.0 && screen_pos.y() <= narrow_viewport.height());
    QVERIFY(NearlyEqualPoint(screen_pos, QPointF(5.0, 5.0)));

    // fitZoom must reject NaN viewport, content, or margin instead of returning NaN.
    const qreal nan_value = std::numeric_limits<qreal>::quiet_NaN();
    QVERIFY(!camera.fitZoom(QSizeF(nan_value, 200.0), content, 0.0).has_value());
    QVERIFY(!camera.fitZoom(QSizeF(320.0, 200.0), QSizeF(nan_value, 200.0), 0.0).has_value());
    QVERIFY(!camera.fitZoom(QSizeF(320.0, 200.0), content, nan_value).has_value());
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
    QTest::addColumn<qreal>("device_pixel_ratio");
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
    QFETCH(qreal, device_pixel_ratio);
    QFETCH(qreal, expected);

    const qreal snapped = vchar64::nav::NearestCrispZoom(
        zoom, device_pixel_ratio, ViewportCamera::kMinZoom, ViewportCamera::kMaxZoom);
    QVERIFY2(NearlyEqual(snapped, expected), qPrintable(QStringLiteral("got %1").arg(snapped)));
}

void TestViewportNavigation::floorCrispZoom_data()
{
    QTest::addColumn<qreal>("zoom");
    QTest::addColumn<qreal>("device_pixel_ratio");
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
    QFETCH(qreal, device_pixel_ratio);
    QFETCH(qreal, expected);

    const qreal snapped = vchar64::nav::FloorCrispZoom(
        zoom, device_pixel_ratio, ViewportCamera::kMinZoom, ViewportCamera::kMaxZoom);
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

void TestViewportNavigation::tilesetGridResponsiveReflow()
{
    using vchar64::ComputeResponsiveTilesetGrid;
    using vchar64::TilesetGridMetrics;

    constexpr int kOffset = 2;

    // Comic Sans 12-char-tall font (47 tiles of 12x12 chars) in a 720 px wide bottom dock.
    const TilesetGridMetrics half_zoom = ComputeResponsiveTilesetGrid(720, 12, 12, 47, 0.5, kOffset);
    QCOMPARE(half_zoom.tileColumns, 14);
    QCOMPARE(half_zoom.tileRows, 4);
    QCOMPARE(half_zoom.charColumns, 168);
    QCOMPARE(half_zoom.charRows, 48);

    const TilesetGridMetrics full_zoom = ComputeResponsiveTilesetGrid(720, 12, 12, 47, 1.0, kOffset);
    QCOMPARE(full_zoom.tileColumns, 7);
    QCOMPARE(full_zoom.tileRows, 7);

    const TilesetGridMetrics double_zoom = ComputeResponsiveTilesetGrid(720, 12, 12, 47, 2.0, kOffset);
    QCOMPARE(double_zoom.tileColumns, 3);
    QCOMPARE(double_zoom.tileRows, 16);

    // Narrow sidebar dock never collapses below 1 column.
    const TilesetGridMetrics narrow = ComputeResponsiveTilesetGrid(64, 12, 12, 47, 1.0, kOffset);
    QCOMPARE(narrow.tileColumns, 1);
    QCOMPARE(narrow.tileRows, 47);

    // Small tile count never invents phantom trailing columns.
    const TilesetGridMetrics four_tiles = ComputeResponsiveTilesetGrid(720, 2, 2, 4, 2.0, kOffset);
    QCOMPARE(four_tiles.tileColumns, 4);
    QCOMPARE(four_tiles.tileRows, 1);

    // Large 32x32 bitmap tiles pack horizontally instead of collapsing to 1 column.
    const TilesetGridMetrics huge_tiles = ComputeResponsiveTilesetGrid(720, 32, 32, 64, 0.5, kOffset);
    QCOMPARE(huge_tiles.tileColumns, 5);
    QCOMPARE(huge_tiles.tileRows, 13);

    // Pre-layout fallback (viewportWidthPx <= 0) preserves classic layouts and keeps large tiles landscape.
    const TilesetGridMetrics fallback_1x1 = ComputeResponsiveTilesetGrid(0, 1, 1, 256, 2.0, kOffset);
    QCOMPARE(fallback_1x1.tileColumns, 32);
    QCOMPARE(fallback_1x1.tileRows, 8);
    const TilesetGridMetrics fallback_2x2 = ComputeResponsiveTilesetGrid(0, 2, 2, 64, 2.0, kOffset);
    QCOMPARE(fallback_2x2.tileColumns, 16);
    QCOMPARE(fallback_2x2.tileRows, 4);
    const TilesetGridMetrics fallback_4x4 = ComputeResponsiveTilesetGrid(-10, 4, 4, 16, 2.0, kOffset);
    QCOMPARE(fallback_4x4.tileColumns, 8);
    QCOMPARE(fallback_4x4.tileRows, 2);
    const TilesetGridMetrics fallback_12x12 = ComputeResponsiveTilesetGrid(0, 12, 12, 47, 0.5, kOffset);
    QCOMPARE(fallback_12x12.tileColumns, 14);
    QCOMPARE(fallback_12x12.tileRows, 4);

    // Exact std::ceil boundary & monotonicity check across fractional zooms (guarantees zero
    // horizontal scrollbar jitter and zero vertical scrollbar oscillation).
    static constexpr std::array<qreal, 7> kTestZooms = { 0.5, 0.6, 0.75, 1.0, 1.33, 2.0, 3.0 };
    for (const qreal zoom : kTestZooms) {
        int previous_columns = 47;
        int previous_rows = 1;
        for (int width = 1200; width >= 40; width -= 7) {
            const TilesetGridMetrics grid = ComputeResponsiveTilesetGrid(width, 12, 12, 47, zoom, kOffset);
            QVERIFY(grid.tileColumns >= 1 && grid.tileColumns <= 47);
            QVERIFY(grid.tileColumns <= previous_columns);
            QVERIFY(grid.tileRows >= previous_rows);
            previous_columns = grid.tileColumns;
            previous_rows = grid.tileRows;

            const qreal rendered_width = std::ceil(static_cast<qreal>(grid.charColumns * 8 + kOffset * 2) * zoom);
            if (grid.tileColumns > 1) {
                QVERIFY2(
                    rendered_width <= static_cast<qreal>(width),
                    qPrintable(QStringLiteral("width=%1 zoom=%2 cols=%3 rendered=%4")
                            .arg(width)
                            .arg(zoom)
                            .arg(grid.tileColumns)
                            .arg(rendered_width)));
            }
            if (grid.tileColumns < 47) {
                const qreal next_width = std::ceil(
                    static_cast<qreal>((grid.tileColumns + 1) * 12 * 8 + kOffset * 2) * zoom);
                QVERIFY(next_width > static_cast<qreal>(width));
            }
        }
    }

    // Degenerate inputs sanitize cleanly instead of dividing by zero or producing NaN.
    const TilesetGridMetrics sanitized = ComputeResponsiveTilesetGrid(
        500, 0, -2, 0, std::numeric_limits<qreal>::quiet_NaN(), -5);
    QCOMPARE(sanitized.tileColumns, 1);
    QCOMPARE(sanitized.tileRows, 1);
}

void TestViewportNavigation::tilesetGridMaxSafeZoom()
{
    using vchar64::ComputeMaxSafeTilesetZoom;
    using vchar64::ComputeResponsiveTilesetGrid;
    using vchar64::TilesetGridMetrics;

    constexpr int kOffset = 2;
    constexpr qreal kMaxWidgetPx = 16776191.0; // QWIDGETSIZE_MAX - 1024
    constexpr qreal kMinZoom = 0.5;
    constexpr qreal kMaxZoom = 16.0;

    // Normal tileset reaches full 16x zoom unclamped.
    QVERIFY(NearlyEqual(
        ComputeMaxSafeTilesetZoom(720, 12, 12, 47, 16.0, kOffset, kMaxWidgetPx, kMinZoom, kMaxZoom),
        16.0));

    // Extreme 4,096 x 32x32 sheet forced to 1 column (1,048,580 C64 px tall) clamps below QWIDGETSIZE_MAX.
    const qreal clamped = ComputeMaxSafeTilesetZoom(
        100, 32, 32, 4096, 16.0, kOffset, kMaxWidgetPx, kMinZoom, kMaxZoom);
    QVERIFY(clamped < 16.0);
    QVERIFY(clamped >= kMinZoom);
    const TilesetGridMetrics grid = ComputeResponsiveTilesetGrid(100, 32, 32, 4096, clamped, kOffset);
    const qreal height_px = std::ceil(static_cast<qreal>(grid.charRows * 8 + kOffset * 2) * clamped);
    QVERIFY(height_px <= kMaxWidgetPx);

    // Non-finite zoom falls back to minZoom.
    QVERIFY(NearlyEqual(
        ComputeMaxSafeTilesetZoom(
            720, 1, 1, 256, std::numeric_limits<qreal>::quiet_NaN(), kOffset, kMaxWidgetPx, kMinZoom, kMaxZoom),
        kMinZoom));
}

void TestViewportNavigation::tilesetGridFitAllZoom()
{
    using vchar64::ComputeFitAllTilesetZoom;
    using vchar64::ComputeResponsiveTilesetGrid;
    using vchar64::TilesetGridMetrics;

    constexpr int kOffset = 2;
    constexpr qreal kMinZoom = 0.5;
    constexpr qreal kMaxZoom = 16.0;

    QVERIFY(!ComputeFitAllTilesetZoom(0, 220, 12, 12, 47, kOffset, kMinZoom, kMaxZoom).has_value());
    QVERIFY(!ComputeFitAllTilesetZoom(720, 0, 12, 12, 47, kOffset, kMinZoom, kMaxZoom).has_value());

    // Verify O(sqrt(N)) solver matches exhaustive brute-force across diverse aspect ratios and tile counts,
    // and guarantees every tile fits inside both viewport axes (before and after crisp floor snapping).
    struct FitAllCase {
        int viewport_width;
        int viewport_height;
        int tile_width;
        int tile_height;
        int max_tiles;
    };
    static constexpr std::array<FitAllCase, 6> kCases = { {
        { 720, 220, 12, 12, 47 },
        { 720, 220, 1, 1, 256 },
        { 720, 220, 2, 2, 64 },
        { 260, 600, 3, 5, 95 },
        { 900, 300, 4, 2, 1000 },
        { 500, 400, 8, 8, 1 },
    } };

    for (const FitAllCase& test_case : kCases) {
        const std::optional<qreal> fit = ComputeFitAllTilesetZoom(
            test_case.viewport_width,
            test_case.viewport_height,
            test_case.tile_width,
            test_case.tile_height,
            test_case.max_tiles,
            kOffset,
            kMinZoom,
            kMaxZoom);
        QVERIFY(fit.has_value());

        qreal brute_best = 0.0;
        for (int columns = 1; columns <= test_case.max_tiles; ++columns) {
            const int rows = (test_case.max_tiles + columns - 1) / columns;
            const qreal logical_width = static_cast<qreal>(columns * test_case.tile_width * 8 + kOffset * 2);
            const qreal logical_height = static_cast<qreal>(rows * test_case.tile_height * 8 + kOffset * 2);
            const qreal candidate_zoom = std::min(
                static_cast<qreal>(test_case.viewport_width) / logical_width,
                static_cast<qreal>(test_case.viewport_height) / logical_height);
            brute_best = std::max(brute_best, candidate_zoom);
        }
        const qreal expected = std::clamp(brute_best, kMinZoom, kMaxZoom);
        QVERIFY2(
            NearlyEqual(*fit, expected, 1e-6),
            qPrintable(QStringLiteral("fit=%1 expected=%2").arg(*fit).arg(expected)));

        if (brute_best >= kMinZoom) {
            const TilesetGridMetrics grid = ComputeResponsiveTilesetGrid(
                test_case.viewport_width,
                test_case.tile_width,
                test_case.tile_height,
                test_case.max_tiles,
                *fit,
                kOffset);
            const qreal rendered_width = std::ceil(static_cast<qreal>(grid.charColumns * 8 + kOffset * 2) * (*fit));
            const qreal rendered_height = std::ceil(static_cast<qreal>(grid.charRows * 8 + kOffset * 2) * (*fit));
            QVERIFY(rendered_width <= static_cast<qreal>(test_case.viewport_width));
            QVERIFY(rendered_height <= static_cast<qreal>(test_case.viewport_height));

            // Flooring to crisp zoom preserves the fit-all guarantee.
            const qreal crisp = vchar64::nav::FloorCrispZoom(*fit, 2.0, kMinZoom, kMaxZoom);
            const TilesetGridMetrics crisp_grid = ComputeResponsiveTilesetGrid(
                test_case.viewport_width,
                test_case.tile_width,
                test_case.tile_height,
                test_case.max_tiles,
                crisp,
                kOffset);
            QVERIFY(std::ceil(static_cast<qreal>(crisp_grid.charColumns * 8 + kOffset * 2) * crisp)
                <= static_cast<qreal>(test_case.viewport_width));
            QVERIFY(std::ceil(static_cast<qreal>(crisp_grid.charRows * 8 + kOffset * 2) * crisp)
                <= static_cast<qreal>(test_case.viewport_height));
        }
    }

    // Overwhelmingly large sheet clamps cleanly to minZoom; single tiny tile clamps to maxZoom.
    const std::optional<qreal> huge_fit = ComputeFitAllTilesetZoom(720, 220, 32, 32, 4096, kOffset, kMinZoom, kMaxZoom);
    QVERIFY(huge_fit.has_value());
    QVERIFY(NearlyEqual(*huge_fit, kMinZoom));

    const std::optional<qreal> tiny_fit = ComputeFitAllTilesetZoom(720, 220, 1, 1, 1, kOffset, kMinZoom, kMaxZoom);
    QVERIFY(tiny_fit.has_value());
    QVERIFY(NearlyEqual(*tiny_fit, kMaxZoom));
}

void TestViewportNavigation::tilesetGridReflowedScrollOffset()
{
    using vchar64::ComputeReflowedScrollOffset;
    using vchar64::nav::AnchoredScrollOffset;

    constexpr int kOffset = 2;

    // Unchanged column count matches AnchoredScrollOffset identically.
    const QPointF old_scroll(24.0, 300.0);
    const QPointF anchor(180.0, 90.0);
    QVERIFY(NearlyEqualPoint(
        ComputeReflowedScrollOffset(old_scroll, anchor, 1.0, 1.25, 7, 7, 7, 12, 12, 47, kOffset),
        AnchoredScrollOffset(old_scroll, anchor, 1.0, 1.25)));

    // Reflowing from 7 cols to 14 cols (zooming 1.0 -> 0.5) keeps the anchored tile at anchor.y().
    // Tile 23 is at (col 2, row 3) in a 7-col grid, and moves to (col 9, row 1) in a 14-col grid.
    constexpr int kTileWidth = 12;
    constexpr int kTileHeight = 12;
    constexpr qreal kTilePixels = 96.0;
    const qreal local_y = 30.0;
    const QPointF tile23_scroll(0.0, 200.0);
    const QPointF tile23_content(2.0 * kTilePixels + 40.0 + kOffset, 3.0 * kTilePixels + local_y + kOffset);
    const QPointF tile23_anchor = tile23_content * 1.0 - tile23_scroll;

    const QPointF reflowed_out = ComputeReflowedScrollOffset(
        tile23_scroll, tile23_anchor, 1.0, 0.5, 7, 7, 14, kTileWidth, kTileHeight, 47, kOffset);
    QVERIFY(NearlyEqual(reflowed_out.x(), 0.0));
    const qreal expected_y_out = (1.0 * kTilePixels + local_y + kOffset) * 0.5 - tile23_anchor.y();
    QVERIFY(NearlyEqual(reflowed_out.y(), expected_y_out));

    // Reflowing down to 1 column preserves both vertical and horizontal offsets inside the anchored tile.
    const QPointF reflowed_single = ComputeReflowedScrollOffset(
        tile23_scroll, tile23_anchor, 1.0, 4.0, 7, 7, 1, kTileWidth, kTileHeight, 47, kOffset);
    const qreal expected_x_single = (40.0 + kOffset) * 4.0 - tile23_anchor.x();
    const qreal expected_y_single = (23.0 * kTilePixels + local_y + kOffset) * 4.0 - tile23_anchor.y();
    QVERIFY(NearlyEqual(reflowed_single.x(), expected_x_single));
    QVERIFY(NearlyEqual(reflowed_single.y(), expected_y_single));

    // Invalid zooms leave the scroll offset untouched.
    QVERIFY(NearlyEqualPoint(
        ComputeReflowedScrollOffset(old_scroll, anchor, 0.0, 1.0, 7, 7, 14, kTileWidth, kTileHeight, 47, kOffset),
        old_scroll));
}

QTEST_GUILESS_MAIN(TestViewportNavigation)

#include "tst_viewport_navigation.moc"
