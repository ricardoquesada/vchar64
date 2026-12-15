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

// ViceMemoryMapBar implementation: 36 px interactive 64 KiB visual memory map
// bar painting all 256 pages color-coded by MemoryRegionKind, stacked active
// asset pins (CS/SR/TL/MP/SP), hover tooltips, deterministic click routing,
// smooth pin dragging, and kSpritesOnly filtering.

#include "vice_ui/vicememorymapbar.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

#include <QColor>
#include <QEvent>
#include <QFont>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QRgb>
#include <QSizePolicy>

#include "vice_ui/viceuicommon.h"

namespace {

using vchar64::vice::ui::FormatHex4;

constexpr int kBarHeightPx = 36;
constexpr int kMinBarWidthPx = 220;
constexpr int kDefaultBarWidthPx = 640;
constexpr int kHorizontalMarginPx = 6;
constexpr int kStripTopPx = 22;
constexpr int kStripHeightPx = 12;
constexpr int kBadgeWidthPx = 22;
constexpr int kBadgeHeightPx = 10;
constexpr int kBadgeGapPx = 2;
constexpr qreal kDragThresholdPx = 3.0;
constexpr int kTotalRamBytes = 65536;
constexpr int kPageSizeBytes = 256;
constexpr int kPageCount = 256;
constexpr int kSpriteBlockBytes = 64;

constexpr QRgb kColorEmpty = qRgb(37, 39, 44);
constexpr QRgb kColorCode6502 = qRgb(74, 107, 138);
constexpr QRgb kColorCharset = qRgb(47, 168, 110);
constexpr QRgb kColorScreenRam = qRgb(217, 138, 43);
constexpr QRgb kColorTileTable = qRgb(142, 92, 217);
constexpr QRgb kColorMapData = qRgb(41, 163, 184);
constexpr QRgb kColorSpriteBank = qRgb(214, 77, 121);
constexpr QRgb kColorBitmap = qRgb(199, 165, 50);
constexpr QRgb kColorUnknownData = qRgb(82, 86, 96);

// Returns the compact 2-letter badge text displayed inside a pin pill.
[[nodiscard]] QString PinShortLabel(ViceMemoryMapBar::PinKind kind)
{
    switch (kind) {
    case ViceMemoryMapBar::PinKind::kCharset:
        return QStringLiteral("CS");
    case ViceMemoryMapBar::PinKind::kScreenRam:
        return QStringLiteral("SR");
    case ViceMemoryMapBar::PinKind::kTileTable:
        return QStringLiteral("TL");
    case ViceMemoryMapBar::PinKind::kMapData:
        return QStringLiteral("MP");
    case ViceMemoryMapBar::PinKind::kSpriteBank:
        return QStringLiteral("SP");
    }
    return QStringLiteral("CS");
}

// Returns a human-readable localized title for one pin kind (used in tooltips).
[[nodiscard]] QString PinDisplayName(ViceMemoryMapBar::PinKind kind)
{
    switch (kind) {
    case ViceMemoryMapBar::PinKind::kCharset:
        return ViceMemoryMapBar::tr("Charset / Bitmap (CS)");
    case ViceMemoryMapBar::PinKind::kScreenRam:
        return ViceMemoryMapBar::tr("Screen RAM (SR)");
    case ViceMemoryMapBar::PinKind::kTileTable:
        return ViceMemoryMapBar::tr("Tile Table (TL)");
    case ViceMemoryMapBar::PinKind::kMapData:
        return ViceMemoryMapBar::tr("Map RAM (MP)");
    case ViceMemoryMapBar::PinKind::kSpriteBank:
        return ViceMemoryMapBar::tr("Sprite Bank (SP)");
    }
    return ViceMemoryMapBar::tr("Memory Pin");
}

// Returns the accent fill color for a given pin badge.
[[nodiscard]] QColor PinColor(ViceMemoryMapBar::PinKind kind) noexcept
{
    switch (kind) {
    case ViceMemoryMapBar::PinKind::kCharset:
        return QColor::fromRgb(kColorCharset);
    case ViceMemoryMapBar::PinKind::kScreenRam:
        return QColor::fromRgb(kColorScreenRam);
    case ViceMemoryMapBar::PinKind::kTileTable:
        return QColor::fromRgb(kColorTileTable);
    case ViceMemoryMapBar::PinKind::kMapData:
        return QColor::fromRgb(kColorMapData);
    case ViceMemoryMapBar::PinKind::kSpriteBank:
        return QColor::fromRgb(kColorSpriteBank);
    }
    return QColor::fromRgb(kColorUnknownData);
}

// Returns true when `[left_px, right_px]` overlaps any occupied horizontal interval in `row`.
[[nodiscard]] bool OverlapsRow(
    const std::vector<std::pair<int, int>>& row,
    int left_px,
    int right_px) noexcept
{
    for (const std::pair<int, int>& interval : row) {
        if (left_px <= interval.second + kBadgeGapPx && right_px >= interval.first - kBadgeGapPx) {
            return true;
        }
    }
    return false;
}

} // namespace

ViceMemoryMapBar::ViceMemoryMapBar(QWidget* parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setFixedHeight(kBarHeightPx);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    _pageMap.fill(vchar64::vice::MemoryRegionKind::kEmpty);
}

ViceMemoryMapBar::~ViceMemoryMapBar() = default;

void ViceMemoryMapBar::setPageMap(const std::array<vchar64::vice::MemoryRegionKind, 256>& page_map)
{
    if (_pageMap == page_map) {
        return;
    }
    _pageMap = page_map;
    update();
}

const std::array<vchar64::vice::MemoryRegionKind, 256>& ViceMemoryMapBar::pageMap() const noexcept
{
    return _pageMap;
}

void ViceMemoryMapBar::clearPageMap()
{
    _pageMap.fill(vchar64::vice::MemoryRegionKind::kEmpty);
    update();
}

void ViceMemoryMapBar::setPins(const std::vector<MemoryPin>& pins)
{
    if (_pins == pins) {
        return;
    }
    _pins = pins;
    if (_spritesOnlyMode) {
        _activePin = PinKind::kSpriteBank;
    } else {
        for (const MemoryPin& pin : _pins) {
            if (pin.active) {
                _activePin = pin.kind;
                break;
            }
        }
    }
    for (MemoryPin& pin : _pins) {
        pin.active = (pin.kind == _activePin);
    }
    if (_draggingPin.has_value()) {
        bool still_present = false;
        for (size_t pin_index = 0U; pin_index < _pins.size(); ++pin_index) {
            if (_pins[pin_index].kind == *_draggingPin && _pins[pin_index].visible) {
                _draggingPinIndex = pin_index;
                still_present = true;
                break;
            }
        }
        if (!still_present) {
            _draggingPin.reset();
            _dragMoved = false;
        }
    }
    update();
}

const std::vector<ViceMemoryMapBar::MemoryPin>& ViceMemoryMapBar::pins() const noexcept
{
    return _pins;
}

void ViceMemoryMapBar::setActivePin(PinKind kind)
{
    const PinKind effective_kind = _spritesOnlyMode ? PinKind::kSpriteBank : kind;
    if (_activePin == effective_kind) {
        return;
    }
    _activePin = effective_kind;
    for (MemoryPin& pin : _pins) {
        pin.active = (pin.kind == _activePin);
    }
    update();
}

ViceMemoryMapBar::PinKind ViceMemoryMapBar::activePin() const noexcept
{
    return _activePin;
}

void ViceMemoryMapBar::setSpritesOnlyMode(bool sprites_only)
{
    if (_spritesOnlyMode == sprites_only) {
        return;
    }
    _spritesOnlyMode = sprites_only;
    if (_spritesOnlyMode) {
        _activePin = PinKind::kSpriteBank;
        for (MemoryPin& pin : _pins) {
            pin.active = (pin.kind == _activePin);
        }
        if (_draggingPin.has_value() && *_draggingPin != PinKind::kSpriteBank) {
            _draggingPin.reset();
            _dragMoved = false;
        }
    }
    update();
}

bool ViceMemoryMapBar::isSpritesOnlyMode() const noexcept
{
    return _spritesOnlyMode;
}

void ViceMemoryMapBar::setAllowUnaligned(bool allow_unaligned)
{
    _allowUnaligned = allow_unaligned;
}

bool ViceMemoryMapBar::allowUnaligned() const noexcept
{
    return _allowUnaligned;
}

QRect ViceMemoryMapBar::stripRect() const noexcept
{
    const int available_w = std::max(1, width() - (2 * kHorizontalMarginPx));
    return QRect(kHorizontalMarginPx, kStripTopPx, available_w, kStripHeightPx);
}

QRect ViceMemoryMapBar::pinBadgeRect(PinKind kind) const
{
    const std::vector<PinLayoutItem> layouts = computePinLayouts();
    for (const PinLayoutItem& item : layouts) {
        if (item.kind == kind) {
            return item.badgeRect;
        }
    }
    return QRect();
}

QPoint ViceMemoryMapBar::pointForAddress(uint16_t address) const
{
    const QRect strip = stripRect();
    const int page = static_cast<int>(address) / kPageSizeBytes;
    const int x_pos = strip.left()
        + static_cast<int>(std::floor(((static_cast<qreal>(page) + 0.5) / static_cast<qreal>(kPageCount))
            * static_cast<qreal>(strip.width())));
    return QPoint(std::clamp(x_pos, strip.left(), strip.right()), strip.center().y());
}

QString ViceMemoryMapBar::regionKindDisplayName(vchar64::vice::MemoryRegionKind kind)
{
    using vchar64::vice::MemoryRegionKind;
    switch (kind) {
    case MemoryRegionKind::kEmpty:
        return tr("Empty RAM");
    case MemoryRegionKind::kCode6502:
        return tr("6502 Code");
    case MemoryRegionKind::kCharset:
        return tr("Charset");
    case MemoryRegionKind::kScreenRam:
        return tr("Screen RAM");
    case MemoryRegionKind::kTileTable:
        return tr("Tile Table");
    case MemoryRegionKind::kMapData:
        return tr("Map Data");
    case MemoryRegionKind::kSpriteBank:
        return tr("Sprite Bank");
    case MemoryRegionKind::kBitmap:
        return tr("Bitmap");
    case MemoryRegionKind::kUnknownData:
        return tr("Data");
    }
    return tr("Data");
}

QColor ViceMemoryMapBar::regionKindColor(vchar64::vice::MemoryRegionKind kind) noexcept
{
    using vchar64::vice::MemoryRegionKind;
    switch (kind) {
    case MemoryRegionKind::kEmpty:
        return QColor::fromRgb(kColorEmpty);
    case MemoryRegionKind::kCode6502:
        return QColor::fromRgb(kColorCode6502);
    case MemoryRegionKind::kCharset:
        return QColor::fromRgb(kColorCharset);
    case MemoryRegionKind::kScreenRam:
        return QColor::fromRgb(kColorScreenRam);
    case MemoryRegionKind::kTileTable:
        return QColor::fromRgb(kColorTileTable);
    case MemoryRegionKind::kMapData:
        return QColor::fromRgb(kColorMapData);
    case MemoryRegionKind::kSpriteBank:
        return QColor::fromRgb(kColorSpriteBank);
    case MemoryRegionKind::kBitmap:
        return QColor::fromRgb(kColorBitmap);
    case MemoryRegionKind::kUnknownData:
        return QColor::fromRgb(kColorUnknownData);
    }
    return QColor::fromRgb(kColorUnknownData);
}

QSize ViceMemoryMapBar::sizeHint() const
{
    return QSize(kDefaultBarWidthPx, kBarHeightPx);
}

QSize ViceMemoryMapBar::minimumSizeHint() const
{
    return QSize(kMinBarWidthPx, kBarHeightPx);
}

void ViceMemoryMapBar::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);
    painter.fillRect(event->rect(), palette().color(QPalette::Window));

    const QRect strip = stripRect();
    if (strip.width() <= 0 || strip.height() <= 0) {
        return;
    }

    // 1. Paint all 256 pages ($0000-$FFFF) with contiguous pixel spans (zero rounding seams).
    for (int page = 0; page < kPageCount; ++page) {
        const int x0 = strip.left() + (page * strip.width()) / kPageCount;
        const int x1 = strip.left() + ((page + 1) * strip.width()) / kPageCount;
        const int span_w = std::max(1, x1 - x0);
        painter.fillRect(
            QRect(x0, strip.top(), span_w, strip.height()),
            regionKindColor(_pageMap[static_cast<size_t>(page)]));
    }

    // 2. Draw subtle translucent span highlights for active pin byte ranges.
    const std::vector<PinLayoutItem> layouts = computePinLayouts();
    for (const PinLayoutItem& item : layouts) {
        if (item.byteLength <= 0) {
            continue;
        }
        const int start_byte = static_cast<int>(item.startAddress);
        const int end_byte = std::min(kTotalRamBytes, start_byte + item.byteLength);
        const int x0 = strip.left()
            + static_cast<int>(std::floor((static_cast<qreal>(start_byte) / static_cast<qreal>(kTotalRamBytes))
                * static_cast<qreal>(strip.width())));
        const int x1 = strip.left()
            + static_cast<int>(std::ceil((static_cast<qreal>(end_byte) / static_cast<qreal>(kTotalRamBytes))
                * static_cast<qreal>(strip.width())));
        const int span_w = std::max(2, x1 - x0);
        QColor span_fill = PinColor(item.kind);
        span_fill.setAlpha(72);
        painter.fillRect(QRect(x0, strip.top(), span_w, strip.height()), span_fill);
        QColor top_bar = PinColor(item.kind).lighter(135);
        painter.fillRect(QRect(x0, strip.top(), span_w, 2), top_bar);
    }

    // 3. Draw 16 KiB VIC-II bank dividers at $4000, $8000, and $C000.
    painter.setPen(QColor(255, 255, 255, 68));
    for (int bank = 1; bank < 4; ++bank) {
        const int bank_x = strip.left() + (bank * strip.width()) / 4;
        painter.drawLine(bank_x, strip.top(), bank_x, strip.bottom());
    }

    // 4. Draw hover page indicator on the heatmap strip.
    if (_hoveredPage >= 0 && _hoveredPage < kPageCount) {
        const int x0 = strip.left() + (_hoveredPage * strip.width()) / kPageCount;
        const int x1 = strip.left() + ((_hoveredPage + 1) * strip.width()) / kPageCount;
        painter.setPen(QColor(255, 255, 255, 210));
        painter.setBrush(QColor(255, 255, 255, 45));
        painter.drawRect(QRect(x0, strip.top(), std::max(2, x1 - x0), strip.height() - 1));
    }

    // 5. Frame the 64 KiB strip cleanly.
    painter.setPen(QColor(15, 16, 19, 220));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(strip.adjusted(0, 0, -1, -1));

    // 6. Paint pin leader stems and stacked badges (active/dragged badge drawn last on top).
    QFont badge_font = font();
    badge_font.setPixelSize(8);
    badge_font.setBold(true);
    painter.setFont(badge_font);

    const auto draw_pin_item = [&painter, &strip, this](const PinLayoutItem& item) {
        const QColor base_color = PinColor(item.kind);
        const bool is_emphasized = item.active
            || (_draggingPin.has_value() && *_draggingPin == item.kind)
            || (_hoveredPin.has_value() && *_hoveredPin == item.kind);

        // Leader stem stays attached to the badge even when 3+ colliding badges nudge horizontally.
        QPen stem_pen(is_emphasized ? QColor(255, 240, 175, 255) : base_color.lighter(125));
        stem_pen.setWidth(1);
        painter.setPen(stem_pen);
        const int stem_top = item.badgeRect.bottom();
        const int stem_x = std::clamp(
            item.anchorX,
            item.badgeRect.left() + 2,
            item.badgeRect.right() - 2);
        painter.drawLine(stem_x, stem_top, item.anchorX, strip.top());

        // Badge pill.
        painter.setBrush(is_emphasized ? base_color.lighter(118) : base_color);
        painter.setPen(is_emphasized ? QColor(255, 245, 195, 255) : QColor(20, 22, 26, 220));
        painter.drawRoundedRect(item.badgeRect, 2.0, 2.0);

        painter.setPen(QColor(250, 252, 255, 255));
        painter.drawText(item.badgeRect, Qt::AlignCenter, PinShortLabel(item.kind));
    };

    for (const PinLayoutItem& item : layouts) {
        const bool is_top_priority = item.active
            || (_draggingPin.has_value() && *_draggingPin == item.kind);
        if (!is_top_priority) {
            draw_pin_item(item);
        }
    }
    for (const PinLayoutItem& item : layouts) {
        const bool is_top_priority = item.active
            || (_draggingPin.has_value() && *_draggingPin == item.kind);
        if (is_top_priority) {
            draw_pin_item(item);
        }
    }
}

void ViceMemoryMapBar::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }

    const QPoint click_pt = event->position().toPoint();
    const std::vector<PinLayoutItem> layouts = computePinLayouts();
    const PinLayoutItem* const hit_item = findPinAtPoint(layouts, click_pt);
    if (hit_item != nullptr) {
        _draggingPin = hit_item->kind;
        _draggingPinIndex = hit_item->pinIndex;
        _dragStartX = event->position().x();
        _dragMoved = false;
        _dragCurrentAddress = hit_item->startAddress;
        _activePin = hit_item->kind;
        for (MemoryPin& pin : _pins) {
            pin.active = (pin.kind == _activePin);
        }
        setCursor(Qt::ClosedHandCursor);
        update();
        event->accept();
        return;
    }

    const QRect strip = stripRect();
    if (strip.adjusted(-2, -2, 2, 2).contains(click_pt)) {
        const int clicked_page = pageForWidgetX(event->position().x());
        vchar64::vice::MemoryRegionKind resolved_kind = vchar64::vice::MemoryRegionKind::kEmpty;
        const uint16_t resolved_addr = resolveClickedRegionAddress(
            clicked_page,
            event->position().x(),
            resolved_kind);
        emit regionActivated(resolved_kind, resolved_addr);
        event->accept();
        return;
    }

    QWidget::mousePressEvent(event);
}

void ViceMemoryMapBar::mouseMoveEvent(QMouseEvent* event)
{
    if (_draggingPin.has_value()) {
        if ((event->buttons() & Qt::LeftButton) == 0) {
            const PinKind released_kind = *_draggingPin;
            const uint16_t released_addr = _dragCurrentAddress;
            const bool had_drag = _dragMoved;
            _draggingPin.reset();
            _dragMoved = false;
            setCursor(Qt::ArrowCursor);
            update();
            if (had_drag) {
                emit pinDragFinished(released_kind, released_addr);
            }
            QWidget::mouseMoveEvent(event);
            return;
        }

        if (!_dragMoved && std::abs(event->position().x() - _dragStartX) >= kDragThresholdPx) {
            _dragMoved = true;
        }

        if (_dragMoved) {
            const uint16_t next_addr = snappedDragAddressForX(*_draggingPin, event->position().x());
            if (next_addr != _dragCurrentAddress) {
                _dragCurrentAddress = next_addr;
                if (_draggingPinIndex < _pins.size() && _pins[_draggingPinIndex].kind == *_draggingPin) {
                    _pins[_draggingPinIndex].startAddress = next_addr;
                }
                setToolTip(tr("%1 @ %2").arg(PinDisplayName(*_draggingPin), FormatHex4(next_addr)));
                update();
                emit pinDragged(*_draggingPin, next_addr);
            }
        }
        event->accept();
        return;
    }

    updateHoverState(event->position());
    QWidget::mouseMoveEvent(event);
}

void ViceMemoryMapBar::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && _draggingPin.has_value()) {
        const PinKind released_kind = *_draggingPin;
        const uint16_t released_addr = _dragCurrentAddress;
        const bool had_drag = _dragMoved;
        _draggingPin.reset();
        _dragMoved = false;
        setCursor(Qt::ArrowCursor);
        update();

        if (had_drag) {
            emit pinDragFinished(released_kind, released_addr);
        } else {
            emit pinClicked(released_kind, released_addr);
        }
        event->accept();
        return;
    }

    QWidget::mouseReleaseEvent(event);
}

void ViceMemoryMapBar::leaveEvent(QEvent* event)
{
    const bool had_hover = (_hoveredPage >= 0) || _hoveredPin.has_value();
    _hoveredPage = -1;
    _hoveredPin.reset();
    if (!_draggingPin.has_value()) {
        setCursor(Qt::ArrowCursor);
    }
    if (had_hover) {
        emit addressHovered(-1, vchar64::vice::MemoryRegionKind::kEmpty);
        update();
    }
    QWidget::leaveEvent(event);
}

std::vector<ViceMemoryMapBar::PinLayoutItem> ViceMemoryMapBar::computePinLayouts() const
{
    const QRect strip = stripRect();
    std::vector<size_t> visible_indices;
    visible_indices.reserve(_pins.size());
    for (size_t pin_index = 0U; pin_index < _pins.size(); ++pin_index) {
        const MemoryPin& pin = _pins[pin_index];
        if (!pin.visible) {
            continue;
        }
        if (_spritesOnlyMode && pin.kind != PinKind::kSpriteBank) {
            continue;
        }
        visible_indices.push_back(pin_index);
    }

    std::sort(visible_indices.begin(), visible_indices.end(), [this](size_t lhs, size_t rhs) {
        const MemoryPin& pin_a = _pins[lhs];
        const MemoryPin& pin_b = _pins[rhs];
        if (pin_a.startAddress != pin_b.startAddress) {
            return pin_a.startAddress < pin_b.startAddress;
        }
        return static_cast<uint8_t>(pin_a.kind) < static_cast<uint8_t>(pin_b.kind);
    });

    std::array<std::vector<std::pair<int, int>>, 2> occupied_rows;
    const std::array<int, 2> row_y_positions { 1, 11 };

    std::vector<PinLayoutItem> layouts;
    layouts.reserve(visible_indices.size());

    const int max_badge_left = std::max(strip.left(), strip.right() - kBadgeWidthPx + 1);
    for (const size_t pin_index : visible_indices) {
        const MemoryPin& pin = _pins[pin_index];
        const int raw_anchor = strip.left()
            + static_cast<int>(std::round((static_cast<qreal>(pin.startAddress) / static_cast<qreal>(kTotalRamBytes))
                * static_cast<qreal>(strip.width())));
        const int anchor_x = std::clamp(raw_anchor, strip.left(), strip.right());
        const int ideal_left = std::clamp(anchor_x - (kBadgeWidthPx / 2), strip.left(), max_badge_left);

        int chosen_row = 0;
        int chosen_left = ideal_left;
        bool placed = false;

        // First try stacking cleanly across the two top badge rows at the exact anchor X.
        for (int row_index = 0; row_index < 2; ++row_index) {
            if (!OverlapsRow(occupied_rows[static_cast<size_t>(row_index)], ideal_left, ideal_left + kBadgeWidthPx - 1)) {
                chosen_row = row_index;
                chosen_left = ideal_left;
                placed = true;
                break;
            }
        }

        // When 3+ pins share one address, nudge horizontally so zero badges overwrite each other.
        if (!placed) {
            const int step = kBadgeWidthPx + kBadgeGapPx;
            for (int offset_mult = 1; offset_mult <= 8 && !placed; ++offset_mult) {
                const std::array<int, 2> candidate_lefts {
                    std::clamp(ideal_left + (offset_mult * step), strip.left(), max_badge_left),
                    std::clamp(ideal_left - (offset_mult * step), strip.left(), max_badge_left),
                };
                for (int row_index = 0; row_index < 2 && !placed; ++row_index) {
                    for (const int cand_left : candidate_lefts) {
                        if (!OverlapsRow(
                                occupied_rows[static_cast<size_t>(row_index)],
                                cand_left,
                                cand_left + kBadgeWidthPx - 1)) {
                            chosen_row = row_index;
                            chosen_left = cand_left;
                            placed = true;
                            break;
                        }
                    }
                }
            }
        }

        occupied_rows[static_cast<size_t>(chosen_row)].emplace_back(
            chosen_left,
            chosen_left + kBadgeWidthPx - 1);

        PinLayoutItem item;
        item.pinIndex = pin_index;
        item.kind = pin.kind;
        item.startAddress = pin.startAddress;
        item.byteLength = pin.byteLength;
        item.active = (pin.kind == _activePin);
        item.anchorX = anchor_x;
        item.badgeRect = QRect(
            chosen_left,
            row_y_positions[static_cast<size_t>(chosen_row)],
            kBadgeWidthPx,
            kBadgeHeightPx);
        layouts.push_back(item);
    }

    return layouts;
}

const ViceMemoryMapBar::PinLayoutItem* ViceMemoryMapBar::findPinAtPoint(
    const std::vector<PinLayoutItem>& layouts,
    const QPoint& point) noexcept
{
    // Pass 1: exact badge hit, preferring the visually foreground active pin first.
    for (const PinLayoutItem& item : layouts) {
        if (item.active && item.badgeRect.contains(point)) {
            return &item;
        }
    }
    for (size_t rev = layouts.size(); rev > 0U; --rev) {
        const PinLayoutItem& item = layouts[rev - 1U];
        if (!item.active && item.badgeRect.contains(point)) {
            return &item;
        }
    }

    // Pass 2: slight touch-friendly padding fallback outside exact badge rects.
    for (const PinLayoutItem& item : layouts) {
        if (item.active && item.badgeRect.adjusted(-2, -1, 2, 1).contains(point)) {
            return &item;
        }
    }
    for (size_t rev = layouts.size(); rev > 0U; --rev) {
        const PinLayoutItem& item = layouts[rev - 1U];
        if (!item.active && item.badgeRect.adjusted(-2, -1, 2, 1).contains(point)) {
            return &item;
        }
    }
    return nullptr;
}

int ViceMemoryMapBar::pageForWidgetX(qreal widget_x) const noexcept
{
    const QRect strip = stripRect();
    if (strip.width() <= 0) {
        return 0;
    }
    const qreal normalized = std::clamp(
        (widget_x - static_cast<qreal>(strip.left())) / static_cast<qreal>(strip.width()),
        0.0,
        0.999999);
    return std::clamp(static_cast<int>(std::floor(normalized * static_cast<qreal>(kPageCount))), 0, kPageCount - 1);
}

// Snaps a horizontal drag coordinate to the target pin's valid RAM alignment:
// 64 B slots for Sprite Bank, 2 KiB (max $F800) for aligned Charset, 1 KiB
// (max $FC00) for aligned Screen RAM, and 256 B pages for Tile Table, Map RAM,
// or unaligned CS/SR drags. Keeping drag snapping aligned with
// ImportVICEDialog::applyAddressToPin() prevents pins from jumping backward on
// each 16 ms coalesced sync tick.
uint16_t ViceMemoryMapBar::snappedDragAddressForX(PinKind kind, qreal widget_x) const noexcept
{
    const QRect strip = stripRect();
    if (strip.width() <= 0) {
        return 0x0000U;
    }
    const qreal normalized = std::clamp(
        (widget_x - static_cast<qreal>(strip.left())) / static_cast<qreal>(strip.width()),
        0.0,
        0.999999);
    if (kind == PinKind::kSpriteBank) {
        constexpr int kSpriteSlots = kTotalRamBytes / kSpriteBlockBytes;
        const int slot = std::clamp(
            static_cast<int>(std::floor(normalized * static_cast<qreal>(kSpriteSlots))),
            0,
            kSpriteSlots - 1);
        return static_cast<uint16_t>(slot * kSpriteBlockBytes);
    }
    if (!_allowUnaligned && kind == PinKind::kCharset) {
        constexpr int kCharsetSlotBytes = 2048;
        constexpr int kCharsetSlots = kTotalRamBytes / kCharsetSlotBytes; // 32 slots, max $F800
        const int slot = std::clamp(
            static_cast<int>(std::floor(normalized * static_cast<qreal>(kCharsetSlots))),
            0,
            kCharsetSlots - 1);
        return static_cast<uint16_t>(slot * kCharsetSlotBytes);
    }
    if (!_allowUnaligned && kind == PinKind::kScreenRam) {
        constexpr int kScreenSlotBytes = 1024;
        constexpr int kScreenSlots = kTotalRamBytes / kScreenSlotBytes; // 64 slots, max $FC00
        const int slot = std::clamp(
            static_cast<int>(std::floor(normalized * static_cast<qreal>(kScreenSlots))),
            0,
            kScreenSlots - 1);
        return static_cast<uint16_t>(slot * kScreenSlotBytes);
    }
    const int page = std::clamp(
        static_cast<int>(std::floor(normalized * static_cast<qreal>(kPageCount))),
        0,
        kPageCount - 1);
    return static_cast<uint16_t>(page * kPageSizeBytes);
}

uint16_t ViceMemoryMapBar::resolveClickedRegionAddress(
    int page,
    qreal widget_x,
    vchar64::vice::MemoryRegionKind& out_kind) const noexcept
{
    using vchar64::vice::MemoryRegionKind;
    const int clamped_page = std::clamp(page, 0, kPageCount - 1);
    const MemoryRegionKind page_kind = _pageMap[static_cast<size_t>(clamped_page)];

    if (_spritesOnlyMode) {
        out_kind = MemoryRegionKind::kSpriteBank;
        if (page_kind == MemoryRegionKind::kSpriteBank) {
            return static_cast<uint16_t>(clamped_page * kPageSizeBytes);
        }
        return snappedDragAddressForX(PinKind::kSpriteBank, widget_x);
    }

    out_kind = page_kind;
    switch (page_kind) {
    case MemoryRegionKind::kCharset:
        // Align to exact 2 KiB VIC-II charset slot so adjacent charsets remain distinct.
        return static_cast<uint16_t>((clamped_page / 8) * 0x0800);
    case MemoryRegionKind::kBitmap:
        // Align to exact 8 KiB VIC-II bitmap slot.
        return static_cast<uint16_t>((clamped_page / 32) * 0x2000);
    case MemoryRegionKind::kScreenRam:
        // Align to exact 1 KiB VIC-II screen RAM slot.
        return static_cast<uint16_t>((clamped_page / 4) * 0x0400);
    case MemoryRegionKind::kTileTable:
        return contiguousRangeForPage(clamped_page).first;
    case MemoryRegionKind::kMapData:
    case MemoryRegionKind::kSpriteBank:
        // Preserve the exact clicked 256-byte page so callers can match adjacent
        // map or sprite-bank discoveries by [start, end) range containment.
        return static_cast<uint16_t>(clamped_page * kPageSizeBytes);
    case MemoryRegionKind::kEmpty:
    case MemoryRegionKind::kCode6502:
    case MemoryRegionKind::kUnknownData:
        return static_cast<uint16_t>(clamped_page * kPageSizeBytes);
    }
    return static_cast<uint16_t>(clamped_page * kPageSizeBytes);
}

std::pair<uint16_t, uint16_t> ViceMemoryMapBar::contiguousRangeForPage(int page) const noexcept
{
    const int clamped_page = std::clamp(page, 0, kPageCount - 1);
    const vchar64::vice::MemoryRegionKind target_kind = _pageMap[static_cast<size_t>(clamped_page)];

    int first_page = clamped_page;
    while (first_page > 0 && _pageMap[static_cast<size_t>(first_page - 1)] == target_kind) {
        --first_page;
    }

    int last_page = clamped_page;
    while (last_page + 1 < kPageCount && _pageMap[static_cast<size_t>(last_page + 1)] == target_kind) {
        ++last_page;
    }

    const uint16_t start_addr = static_cast<uint16_t>(first_page * kPageSizeBytes);
    const uint16_t end_addr = static_cast<uint16_t>((last_page * kPageSizeBytes) + (kPageSizeBytes - 1));
    return { start_addr, end_addr };
}

void ViceMemoryMapBar::updateHoverState(const QPointF& widget_pos)
{
    const QPoint hover_pt = widget_pos.toPoint();
    const std::vector<PinLayoutItem> layouts = computePinLayouts();
    const PinLayoutItem* const hit_item = findPinAtPoint(layouts, hover_pt);

    if (hit_item != nullptr) {
        const std::optional<PinKind> next_pin = hit_item->kind;
        const uint16_t next_pin_addr = hit_item->startAddress;
        const bool changed = (_hoveredPin != next_pin) || (_hoveredPage != -1);
        _hoveredPin = next_pin;
        _hoveredPage = -1;
        setCursor(Qt::OpenHandCursor);
        setToolTip(tr("%1 @ %2 — Drag to scrub")
                .arg(PinDisplayName(*next_pin), FormatHex4(next_pin_addr)));
        if (changed) {
            const int pin_page = static_cast<int>(next_pin_addr) / kPageSizeBytes;
            emit addressHovered(
                static_cast<int>(next_pin_addr),
                _pageMap[static_cast<size_t>(std::clamp(pin_page, 0, kPageCount - 1))]);
            update();
        }
        return;
    }

    const QRect strip = stripRect();
    if (strip.adjusted(-2, -2, 2, 2).contains(hover_pt)) {
        const int next_page = pageForWidgetX(widget_pos.x());
        const bool changed = (_hoveredPage != next_page) || _hoveredPin.has_value();
        _hoveredPin.reset();
        _hoveredPage = next_page;
        setCursor(Qt::PointingHandCursor);

        if (changed) {
            const vchar64::vice::MemoryRegionKind kind = _pageMap[static_cast<size_t>(next_page)];
            const std::pair<uint16_t, uint16_t> range = contiguousRangeForPage(next_page);
            if (_spritesOnlyMode) {
                const uint16_t sprite_addr = snappedDragAddressForX(PinKind::kSpriteBank, widget_pos.x());
                setToolTip(tr("%1–%2 — %3 (Click to set Sprite Bank @ %4)")
                        .arg(FormatHex4(range.first), FormatHex4(range.second), regionKindDisplayName(kind), FormatHex4(sprite_addr)));
            } else {
                setToolTip(tr("%1–%2 — %3")
                        .arg(FormatHex4(range.first), FormatHex4(range.second), regionKindDisplayName(kind)));
            }
            emit addressHovered(next_page * kPageSizeBytes, kind);
            update();
        }
        return;
    }

    if (_hoveredPage >= 0 || _hoveredPin.has_value()) {
        _hoveredPage = -1;
        _hoveredPin.reset();
        setCursor(Qt::ArrowCursor);
        setToolTip(QString());
        emit addressHovered(-1, vchar64::vice::MemoryRegionKind::kEmpty);
        update();
    }
}
