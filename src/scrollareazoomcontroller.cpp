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

#include "scrollareazoomcontroller.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>

#include <QObject>
#include <QPointF>
#include <QScrollArea>
#include <QScrollBar>
#include <QSize>
#include <QStyle>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "core/navigationinput.h"
#include "preferences.h"
#include "viewportnavigator.h"
#include "zoomableview.h"

ScrollAreaZoomController::ScrollAreaZoomController(QWidget* content, ZoomableView* view)
    : QObject(content)
    , _content(content)
    , _view(view)
    , _navigator(new ViewportNavigator(content, ViewportNavigator::Mode::ScrollArea))
{
    Q_ASSERT(content != nullptr && view != nullptr);

    connect(_navigator, &ViewportNavigator::zoomBy, this, &ScrollAreaZoomController::onZoomBy);
    connect(_navigator, &ViewportNavigator::panBy, this, &ScrollAreaZoomController::onPanBy);
    connect(_navigator, &ViewportNavigator::smartZoomRequested, this, &ScrollAreaZoomController::onSmartZoom);
    connect(_navigator, &ViewportNavigator::gestureEnded, this, &ScrollAreaZoomController::onGestureEnded);
    connect(
        &Preferences::getInstance(),
        &Preferences::snapZoomToPixelsChanged,
        this,
        &ScrollAreaZoomController::onSnapZoomToPixelsChanged);
}

QScrollArea* ScrollAreaZoomController::findEnclosingScrollArea(const QWidget* content)
{
    if (content == nullptr) {
        return nullptr;
    }
    // QScrollArea::setWidget() reparents the content into the scroll area's viewport.
    const QWidget* const viewport = content->parentWidget();
    if (viewport == nullptr) {
        return nullptr;
    }
    auto* const scroll_area = qobject_cast<QScrollArea*>(viewport->parentWidget());
    if (scroll_area == nullptr || scroll_area->viewport() != viewport) {
        return nullptr;
    }
    return scroll_area;
}

std::optional<qreal> ScrollAreaZoomController::clampBrowserZoom(qreal zoom) noexcept
{
    if (!std::isfinite(zoom)) {
        return std::nullopt;
    }
    return std::clamp(zoom, kMinBrowserZoom, kMaxBrowserZoom);
}

std::optional<qreal> ScrollAreaZoomController::fitWidthZoom(const QWidget* content, qreal content_width)
{
    const QScrollArea* const scroll_area = findEnclosingScrollArea(content);
    if (scroll_area == nullptr || content_width <= 0.0) {
        return std::nullopt;
    }

    // Reserve room for the vertical scrollbar only when it is currently hidden
    // (not yet subtracted from viewport()->width()), can appear, and is not transient.
    const QScrollBar* const vertical_bar = scroll_area->verticalScrollBar();
    const bool reserve_scrollbar = (vertical_bar != nullptr)
        && !vertical_bar->isVisible()
        && (scroll_area->verticalScrollBarPolicy() != Qt::ScrollBarAlwaysOff)
        && (scroll_area->style()->styleHint(QStyle::SH_ScrollBar_Transient, nullptr, scroll_area) == 0);
    const int scrollbar_extent = reserve_scrollbar ? vertical_bar->sizeHint().width() : 0;
    const qreal available_width = static_cast<qreal>(scroll_area->viewport()->width() - scrollbar_extent);
    if (available_width <= 0.0) {
        return std::nullopt;
    }

    const qreal raw_zoom = std::clamp(available_width / content_width, kMinBrowserZoom, kMaxBrowserZoom);
    if (!Preferences::getInstance().getSnapZoomToPixels()) {
        return raw_zoom;
    }
    return vchar64::nav::FloorCrispZoom(raw_zoom, content->devicePixelRatioF(), kMinBrowserZoom, kMaxBrowserZoom);
}

void ScrollAreaZoomController::rescaleAnchored(
    QWidget* content,
    qreal old_zoom,
    qreal new_zoom,
    std::optional<QPointF> anchor_content_px,
    const std::function<void()>& apply_zoom)
{
    QScrollArea* const scroll_area = findEnclosingScrollArea(content);
    if (scroll_area == nullptr) {
        apply_zoom();
        return;
    }

    QScrollBar* const horizontal_bar = scroll_area->horizontalScrollBar();
    QScrollBar* const vertical_bar = scroll_area->verticalScrollBar();
    QWidget* const viewport = scroll_area->viewport();
    const QPointF old_scroll(horizontal_bar->value(), vertical_bar->value());

    // Express the anchor in viewport coordinates; the content widget sits at
    // -scroll inside the viewport (or at the origin when it fits entirely).
    const QPointF anchor_viewport = anchor_content_px.has_value()
        ? *anchor_content_px + QPointF(content->pos())
        : QPointF(viewport->width() * 0.5, viewport->height() * 0.5);

    apply_zoom();

    // Resize synchronously: QScrollArea's internal event filter recomputes the
    // scrollbar ranges on the widget's Resize event, so the values set below are
    // not clamped against stale ranges.
    content->resize(content->minimumSize().expandedTo(viewport->size()));

    const QPointF new_scroll = vchar64::nav::AnchoredScrollOffset(old_scroll, anchor_viewport, old_zoom, new_zoom);
    horizontal_bar->setValue(static_cast<int>(std::lround(new_scroll.x())));
    vertical_bar->setValue(static_cast<int>(std::lround(new_scroll.y())));
}

void ScrollAreaZoomController::onZoomBy(qreal factor, QPointF anchor_px)
{
    if (_content != nullptr) {
        _lastAnchorViewport = anchor_px + QPointF(_content->pos());
    } else {
        _lastAnchorViewport.reset();
    }
    _zoomBeforeSmartFit.reset();
    _view->setZoomFactor(_view->zoomFactor() * factor, anchor_px);
}

void ScrollAreaZoomController::onPanBy(QPointF delta_px)
{
    QScrollArea* const scroll_area = findEnclosingScrollArea(_content);
    if (scroll_area == nullptr) {
        return;
    }
    QScrollBar* const horizontal_bar = scroll_area->horizontalScrollBar();
    QScrollBar* const vertical_bar = scroll_area->verticalScrollBar();
    horizontal_bar->setValue(horizontal_bar->value() - static_cast<int>(std::lround(delta_px.x())));
    vertical_bar->setValue(vertical_bar->value() - static_cast<int>(std::lround(delta_px.y())));
}

void ScrollAreaZoomController::onSmartZoom(QPointF anchor_px)
{
    // Two-finger double-tap toggles between "fit" and the zoom used before fitting.
    if (_zoomBeforeSmartFit.has_value()) {
        const qreal restored_zoom = *_zoomBeforeSmartFit;
        _zoomBeforeSmartFit.reset();
        _view->setZoomFactor(restored_zoom, anchor_px);
        return;
    }
    _zoomBeforeSmartFit = _view->zoomFactor();
    _view->zoomToFit();
}

void ScrollAreaZoomController::onGestureEnded()
{
    if (_content == nullptr || !Preferences::getInstance().getSnapZoomToPixels()) {
        return;
    }
    const qreal crisp_zoom = vchar64::nav::NearestCrispZoom(
        _view->zoomFactor(), _content->devicePixelRatioF(), kMinBrowserZoom, kMaxBrowserZoom);
    const std::optional<QPointF> anchor_content = _lastAnchorViewport.has_value()
        ? std::optional<QPointF>(*_lastAnchorViewport - QPointF(_content->pos()))
        : std::nullopt;
    _view->setZoomFactor(crisp_zoom, anchor_content);
}

void ScrollAreaZoomController::onSnapZoomToPixelsChanged(bool enabled)
{
    if (_content == nullptr) {
        return;
    }
    if (_zoomBeforeSmartFit.has_value()) {
        _view->zoomToFit();
        return;
    }
    if (!enabled) {
        return;
    }
    const qreal crisp_zoom = vchar64::nav::NearestCrispZoom(
        _view->zoomFactor(), _content->devicePixelRatioF(), kMinBrowserZoom, kMaxBrowserZoom);
    _view->setZoomFactor(crisp_zoom, std::nullopt);
}
