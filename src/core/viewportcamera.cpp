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

// ViewportCamera implementation: anchored zoom, clamped overscroll panning,
// fit-to-viewport, and minimal-pan cursor following.

#include "core/viewportcamera.h"

#include <algorithm>
#include <cmath>
#include <optional>

#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QtTypes>

namespace {

// Minimum overscroll margin (content px) so tiny contents (e.g. a single 8x8
// char) can still be panned around comfortably.
constexpr qreal kMinOverscrollMargin = 256.0;
// Zoom changes smaller than this are treated as no-ops.
constexpr qreal kZoomEpsilon = 1e-9;

// Returns true when both coordinates of `point` are finite.
[[nodiscard]] bool IsFinitePoint(const QPointF& point) noexcept
{
    return std::isfinite(point.x()) && std::isfinite(point.y());
}

// Returns the screen-space delta (along one axis) that brings the segment
// [`start`, `end`] inside [`margin`, `extent - margin`] with the smallest
// movement. Segments larger than the available span align their leading edge.
[[nodiscard]] qreal MinimalAxisPan(qreal start, qreal end, qreal extent, qreal margin) noexcept
{
    const qreal clamped_margin = std::clamp(margin, 0.0, extent * 0.5);
    const qreal available_start = clamped_margin;
    const qreal available_end = extent - clamped_margin;
    if (end - start > available_end - available_start) {
        return available_start - start;
    }
    if (start < available_start) {
        return available_start - start;
    }
    if (end > available_end) {
        return available_end - end;
    }
    return 0.0;
}

} // namespace

ViewportCamera::ViewportCamera(qreal zoom) noexcept
    : _zoom(std::isfinite(zoom) ? std::clamp(zoom, kMinZoom, kMaxZoom) : 1.0)
{
}

QPointF ViewportCamera::viewportOrigin(const QSizeF& viewport) const noexcept
{
    return QPointF(
        viewport.width() * 0.5 - _viewCenter.x() * _zoom,
        viewport.height() * 0.5 - _viewCenter.y() * _zoom);
}

QPointF ViewportCamera::contentToScreen(const QPointF& content, const QSizeF& viewport) const noexcept
{
    return viewportOrigin(viewport) + content * _zoom;
}

QPointF ViewportCamera::screenToContent(const QPointF& screen, const QSizeF& viewport) const noexcept
{
    return (screen - viewportOrigin(viewport)) / _zoom;
}

QRectF ViewportCamera::visibleContentRect(const QSizeF& viewport) const noexcept
{
    const QPointF top_left = screenToContent(QPointF(0.0, 0.0), viewport);
    return QRectF(top_left, QSizeF(viewport.width() / _zoom, viewport.height() / _zoom));
}

bool ViewportCamera::setZoom(qreal zoom, const QSizeF& viewport, const QSizeF& content, std::optional<QPointF> anchor)
{
    if (!std::isfinite(zoom)) {
        return false;
    }
    const qreal clamped_zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    if (std::abs(clamped_zoom - _zoom) < kZoomEpsilon) {
        return false;
    }

    if (!anchor.has_value() || !IsFinitePoint(*anchor) || viewport.isEmpty()) {
        _zoom = clamped_zoom;
        return true;
    }

    // Keep the content point under the anchor fixed: solve
    // anchor == viewport/2 + (anchored_content - new_center) * new_zoom for new_center.
    const QPointF anchored_content = screenToContent(*anchor, viewport);
    _zoom = clamped_zoom;
    const QPointF half_viewport(viewport.width() * 0.5, viewport.height() * 0.5);
    setViewCenter(anchored_content - (*anchor - half_viewport) / _zoom, content);
    return true;
}

bool ViewportCamera::panByPixels(const QPointF& delta, const QSizeF& content)
{
    if (!IsFinitePoint(delta) || delta.isNull()) {
        return false;
    }
    return setViewCenter(_viewCenter - delta / _zoom, content);
}

bool ViewportCamera::setViewCenter(const QPointF& center, const QSizeF& content)
{
    if (!IsFinitePoint(center)) {
        return false;
    }

    const qreal margin = std::max({ content.width(), content.height(), kMinOverscrollMargin });
    const QPointF clamped_center(
        std::clamp(center.x(), -margin, content.width() + margin),
        std::clamp(center.y(), -margin, content.height() + margin));
    if (clamped_center == _viewCenter) {
        return false;
    }
    _viewCenter = clamped_center;
    return true;
}

void ViewportCamera::centerOn(const QSizeF& content) noexcept
{
    _viewCenter = QPointF(content.width() * 0.5, content.height() * 0.5);
}

bool ViewportCamera::ensureVisible(const QRectF& content_rect, const QSizeF& viewport, const QSizeF& content, qreal margin_px)
{
    if (viewport.isEmpty() || !content_rect.isValid()) {
        return false;
    }

    const QPointF screen_top_left = contentToScreen(content_rect.topLeft(), viewport);
    const QPointF screen_bottom_right = contentToScreen(content_rect.bottomRight(), viewport);
    const qreal safe_margin = std::max(0.0, margin_px);
    const QPointF pan_delta(
        MinimalAxisPan(screen_top_left.x(), screen_bottom_right.x(), viewport.width(), safe_margin),
        MinimalAxisPan(screen_top_left.y(), screen_bottom_right.y(), viewport.height(), safe_margin));
    return panByPixels(pan_delta, content);
}

std::optional<qreal> ViewportCamera::fitZoom(const QSizeF& viewport, const QSizeF& content, qreal margin_px) const noexcept
{
    if (!(viewport.width() > 0.0) || !(viewport.height() > 0.0)
        || !(content.width() > 0.0) || !(content.height() > 0.0)
        || !std::isfinite(margin_px)) {
        return std::nullopt;
    }
    const qreal safe_margin = std::max(0.0, margin_px);
    const qreal available_width = viewport.width() - 2.0 * safe_margin;
    const qreal available_height = viewport.height() - 2.0 * safe_margin;
    if (!(available_width > 0.0) || !(available_height > 0.0)) {
        return std::nullopt;
    }
    const qreal raw_zoom = std::min(available_width / content.width(), available_height / content.height());
    if (!std::isfinite(raw_zoom) || !(raw_zoom > 0.0)) {
        return std::nullopt;
    }
    return std::clamp(raw_zoom, kMinZoom, kMaxZoom);
}
