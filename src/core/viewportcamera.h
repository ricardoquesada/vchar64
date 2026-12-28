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

#ifndef VCHAR64_CORE_VIEWPORTCAMERA_H_
#define VCHAR64_CORE_VIEWPORTCAMERA_H_

#include <optional>

#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QtTypes>

// Headless free 2D pan/zoom camera shared by the map and tile editor canvases,
// mapping viewport pixels to content pixels (measured in C64 pixels) and back.
// Pure value type with no `QObject` or widget dependency so anchored-zoom math
// can be unit-tested without a window server.
//
// Stores a magnification (`zoom`, logical screen pixels per content pixel) and
// the content point shown at the center of the viewport (`viewCenter`).
//
// Example (`zoom = 2`, `viewCenter = (160, 100)`, viewport 640x400):
//   ViewportCamera camera(2.0);
//   camera.setViewCenter(QPointF(160, 100), QSizeF(320, 200));
//   camera.contentToScreen(QPointF(240, 150), QSizeF(640, 400)); // (480, 300)
//   camera.screenToContent(QPointF(480, 300), QSizeF(640, 400)); // (240, 150)
class ViewportCamera {
public:
    // Smallest magnification: shows a 4096-cell-wide map in a normal window.
    static constexpr qreal kMinZoom = 1.0 / 16.0;
    // Largest magnification: lets a single 8x8 char fill a large editor.
    static constexpr qreal kMaxZoom = 128.0;
    // Multiplicative step used by keyboard and menu zoom in/out.
    static constexpr qreal kZoomStep = 1.25;

    // Creates a camera at `zoom` (clamped) centered on content origin `(0, 0)`.
    explicit ViewportCamera(qreal zoom = 2.0) noexcept;

    ViewportCamera(const ViewportCamera&) noexcept = default;
    ViewportCamera& operator=(const ViewportCamera&) noexcept = default;

    [[nodiscard]] qreal zoom() const noexcept { return _zoom; }
    [[nodiscard]] QPointF viewCenter() const noexcept { return _viewCenter; }

    // Returns the screen position of content `(0, 0)` for `viewport`.
    [[nodiscard]] QPointF viewportOrigin(const QSizeF& viewport) const noexcept;
    // Maps a content-space point (C64 px) to viewport (logical screen) pixels.
    [[nodiscard]] QPointF contentToScreen(const QPointF& content, const QSizeF& viewport) const noexcept;
    // Maps a viewport (logical screen) point to content space (C64 px).
    [[nodiscard]] QPointF screenToContent(const QPointF& screen, const QSizeF& viewport) const noexcept;
    // Returns the content-space rectangle currently covered by `viewport`
    // (not clipped to content).
    [[nodiscard]] QRectF visibleContentRect(const QSizeF& viewport) const noexcept;

    // Sets the magnification, clamped to `[kMinZoom, kMaxZoom]`. When `anchor`
    // (viewport px) is provided, the content point under the anchor stays
    // fixed after rescaling (cursor- or finger-anchored zoom). Returns true if
    // the zoom changed, or false for non-finite input or no-op changes.
    bool setZoom(qreal zoom, const QSizeF& viewport, const QSizeF& content, std::optional<QPointF> anchor);

    // Pans the content by `delta` viewport pixels (positive x moves content
    // right). Returns true if the camera moved.
    bool panByPixels(const QPointF& delta, const QSizeF& content);

    // Centers the viewport on `center`, clamped to `[-margin, content + margin]`
    // where `margin = max(content.width, content.height, 256)`, so the user can
    // drift past the edges without losing the content entirely. Returns true if
    // the center changed, or false for non-finite input or no-op changes.
    bool setViewCenter(const QPointF& center, const QSizeF& content);

    // Centers the viewport on the middle of `content`.
    void centerOn(const QSizeF& content) noexcept;

    // Pans by the minimal amount so `contentRect` (plus `marginPx` screen px)
    // is visible. Used to keep the keyboard cursor on screen; when
    // `contentRect` is larger than the viewport along an axis, its leading
    // edge is aligned instead. Returns true if the camera panned.
    bool ensureVisible(const QRectF& contentRect, const QSizeF& viewport, const QSizeF& content, qreal marginPx);

    // Returns the clamped zoom that fits `content` inside `viewport` minus
    // `marginPx` per side, or `std::nullopt` for empty content or a too-small
    // viewport.
    [[nodiscard]] std::optional<qreal> fitZoom(const QSizeF& viewport, const QSizeF& content, qreal marginPx) const noexcept;

private:
    qreal _zoom;
    QPointF _viewCenter;
};

#endif // VCHAR64_CORE_VIEWPORTCAMERA_H_
