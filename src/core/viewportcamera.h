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

#pragma once

/**
 * @file viewportcamera.h
 * @brief Headless free 2D pan/zoom camera shared by the map and tile editor canvases.
 *
 * Pure value type (no `QObject`, no widgets) so the anchored-zoom math can be unit
 * tested without a window server. Content space is measured in C64 pixels.
 */

#include <optional>

#include <QPointF>
#include <QRectF>
#include <QSizeF>

/**
 * @brief Free 2D pan/zoom camera mapping viewport pixels to content pixels and back.
 *
 * The camera stores a magnification (`zoom`, logical screen pixels per content pixel)
 * and the content point shown at the center of the viewport (`viewCenter`).
 *
 * Example (`zoom = 2`, `viewCenter = (160, 100)`, viewport `640 x 400`):
 * @code
 * ViewportCamera camera(2.0);
 * camera.setViewCenter(QPointF(160, 100), QSizeF(320, 200));
 * camera.contentToScreen(QPointF(240, 150), QSizeF(640, 400)); // == (480, 300)
 * camera.screenToContent(QPointF(480, 300), QSizeF(640, 400)); // == (240, 150)
 * @endcode
 */
class ViewportCamera {
public:
    /** @brief Smallest magnification: shows a 4096-cell-wide map in a normal window. */
    static constexpr qreal kMinZoom = 1.0 / 16.0;
    /** @brief Largest magnification: lets a single 8x8 char fill a large editor. */
    static constexpr qreal kMaxZoom = 128.0;
    /** @brief Multiplicative step used by keyboard / menu zoom in and zoom out. */
    static constexpr qreal kZoomStep = 1.25;

    /** @brief Creates a camera at `zoom` (clamped) centered on content origin `(0, 0)`. */
    explicit ViewportCamera(qreal zoom = 2.0) noexcept;

    [[nodiscard]] qreal zoom() const noexcept { return _zoom; }
    [[nodiscard]] QPointF viewCenter() const noexcept { return _viewCenter; }

    /** @brief Screen position of content `(0, 0)` for a viewport of size `viewport`. */
    [[nodiscard]] QPointF viewportOrigin(const QSizeF& viewport) const noexcept;
    /** @brief Maps a content-space point (C64 px) to viewport (logical screen) pixels. */
    [[nodiscard]] QPointF contentToScreen(const QPointF& content, const QSizeF& viewport) const noexcept;
    /** @brief Maps a viewport (logical screen) point to content space (C64 px). */
    [[nodiscard]] QPointF screenToContent(const QPointF& screen, const QSizeF& viewport) const noexcept;
    /** @brief Content-space rectangle currently covered by the viewport (not clipped to content). */
    [[nodiscard]] QRectF visibleContentRect(const QSizeF& viewport) const noexcept;

    /**
     * @brief Sets the magnification, clamped to `[kMinZoom, kMaxZoom]`.
     *
     * When `anchor` (viewport px) is provided, the content point under the anchor stays
     * under the anchor after rescaling (cursor- or finger-anchored zoom).
     *
     * @return `true` if the zoom changed; `false` for non-finite input or no-op changes.
     */
    bool setZoom(qreal zoom, const QSizeF& viewport, const QSizeF& content, std::optional<QPointF> anchor);

    /** @brief Pans the content by `delta` viewport pixels (positive x moves content right). */
    bool panByPixels(const QPointF& delta, const QSizeF& content);

    /**
     * @brief Centers the viewport on `center`, clamped to generous overscroll bounds.
     *
     * The center is clamped to `[-margin, content + margin]` with
     * `margin = max(content.width, content.height, 256)`, so the user can drift past
     * the edges but never lose the content entirely.
     *
     * @return `true` if the center changed; `false` for non-finite input or no-op changes.
     */
    bool setViewCenter(const QPointF& center, const QSizeF& content);

    /** @brief Centers the viewport on the middle of `content`. */
    void centerOn(const QSizeF& content) noexcept;

    /**
     * @brief Pans by the minimal amount so `contentRect` (plus `marginPx` screen px) is visible.
     *
     * Used to keep the keyboard cursor on screen. When `contentRect` is larger than the
     * viewport along an axis, its leading edge is aligned instead.
     *
     * @return `true` if the camera panned.
     */
    bool ensureVisible(const QRectF& contentRect, const QSizeF& viewport, const QSizeF& content, qreal marginPx);

    /**
     * @brief Returns the zoom that fits `content` inside `viewport` minus `marginPx` per side.
     * @return The clamped fit zoom, or `std::nullopt` for empty content or a too-small viewport.
     */
    [[nodiscard]] std::optional<qreal> fitZoom(const QSizeF& viewport, const QSizeF& content, qreal marginPx) const noexcept;

private:
    qreal _zoom;
    QPointF _viewCenter;
};
