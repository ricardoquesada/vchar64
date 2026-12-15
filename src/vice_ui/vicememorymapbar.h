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

/**
 * @file vicememorymapbar.h
 * @brief Interactive `36 px` 64 KiB visual memory map bar (`$0000`–`$FFFF`) for
 *        VICE Snapshot Studio (`vchar64_ui`).
 *
 * Paints all 256 256-byte pages color-coded by `vchar64::vice::MemoryRegionKind`,
 * renders stacked labeled range pins (`CS`, `SR`, `TL`, `MP`, `SP`) above the
 * strip, displays `$XXXX–$YYYY` region tooltips on hover, routes clicks
 * deterministically to asset regions (or strictly to `spriteBankAddress` in
 * `kSpritesOnly` mode), and supports smooth horizontal pin dragging.
 */

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QColor>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QWidget>

#include "vice/vicememoryanalyzer.h"

class QEvent;
class QMouseEvent;
class QPaintEvent;

/**
 * @brief Interactive `36 px` 64 KiB C64/C128 RAM heatmap and asset pin scrubber.
 */
class ViceMemoryMapBar : public QWidget {
    Q_OBJECT

public:
    /** @brief Identifies each draggable/clickable asset range pin displayed on the bar. */
    enum class PinKind : uint8_t {
        kCharset = 0, /**< `CS`: Charset or Bitmap base pointer. */
        kScreenRam = 1, /**< `SR`: Screen RAM base pointer. */
        kTileTable = 2, /**< `TL`: Arbitrary Tile Table base pointer. */
        kMapData = 3, /**< `MP`: Custom Map RAM (or Screen Map) base pointer. */
        kSpriteBank = 4, /**< `SP`: Hardware Sprite Bank base pointer. */
    };

    /** @brief Visual descriptor for one active memory pointer on the 64 KiB bar. */
    struct MemoryPin {
        PinKind kind = PinKind::kCharset;
        uint16_t startAddress = 0x0000U;
        int byteLength = 0; /**< Highlighted byte span on the strip (`0` draws point stem only). */
        bool visible = true;
        bool active = false; /**< Draws an accent outline indicating the active tab's focused pointer. */

        [[nodiscard]] bool operator==(const MemoryPin&) const = default;
    };

    explicit ViceMemoryMapBar(QWidget* parent = nullptr);
    ~ViceMemoryMapBar() override;

    /** @brief Updates the 256-page semantic classification map (`$0000`–`$FFFF`). */
    void setPageMap(const std::array<vchar64::vice::MemoryRegionKind, 256>& pageMap);
    /** @brief Returns the active 256-page classification map. */
    [[nodiscard]] const std::array<vchar64::vice::MemoryRegionKind, 256>& pageMap() const noexcept;
    /** @brief Resets all 256 pages to `MemoryRegionKind::kEmpty`. */
    void clearPageMap();

    /** @brief Replaces the displayed set of active asset pins (`CS`, `SR`, `TL`, `MP`, `SP`). */
    void setPins(const std::vector<MemoryPin>& pins);
    /** @brief Returns the currently configured pins. */
    [[nodiscard]] const std::vector<MemoryPin>& pins() const noexcept;

    /** @brief Marks `kind` as the active focused pointer (highlighted with an accent ring). */
    void setActivePin(PinKind kind);
    /** @brief Returns the currently active focused pin kind. */
    [[nodiscard]] PinKind activePin() const noexcept;

    /** @brief Enables `kSpritesOnly` filtering (shows only `SP` pins and routes all clicks to sprite bank). */
    void setSpritesOnlyMode(bool spritesOnly);
    /** @brief Returns `true` when `kSpritesOnly` mode is active. */
    [[nodiscard]] bool isSpritesOnlyMode() const noexcept;

    /**
     * @brief Controls whether `CS` (2 KiB, max `$F800`) and `SR` (1 KiB, max `$FC00`)
     *        pin drags snap to VIC-II hardware slot boundaries (`false`) or 256-byte
     *        pages (`true`), matching `ImportVICEDialog::applyAddressToPin()` so pins
     *        never snap backward mid-drag.
     */
    void setAllowUnaligned(bool allowUnaligned);
    /** @brief Returns `true` when unaligned `CS`/`SR` pin dragging is enabled. */
    [[nodiscard]] bool allowUnaligned() const noexcept;

    /** @brief Returns the pixel rectangle of the 256-page heatmap strip inside the widget. */
    [[nodiscard]] QRect stripRect() const noexcept;
    /** @brief Returns the current badge rectangle for visible pin `kind`, or empty `QRect` if hidden. */
    [[nodiscard]] QRect pinBadgeRect(PinKind kind) const;
    /** @brief Returns a widget-local point centered on `address` inside the 64 KiB heatmap strip. */
    [[nodiscard]] QPoint pointForAddress(uint16_t address) const;

    /** @brief Returns the localized display name for a `MemoryRegionKind`. */
    [[nodiscard]] static QString regionKindDisplayName(vchar64::vice::MemoryRegionKind kind);
    /** @brief Returns the semantic heatmap fill color for a `MemoryRegionKind`. */
    [[nodiscard]] static QColor regionKindColor(vchar64::vice::MemoryRegionKind kind) noexcept;

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

signals:
    /**
     * @brief Emitted when clicking on the 64 KiB heatmap strip outside a pin badge.
     *
     * Aligns `kCharset` to 2 KiB, `kBitmap` to 8 KiB, and `kScreenRam` to 1 KiB,
     * while preserving the exact clicked 256-byte page for `kMapData` and
     * `kSpriteBank` so callers can match adjacent discoveries by `[start, end)`
     * range containment before falling back to raw pin addressing.
     */
    void regionActivated(vchar64::vice::MemoryRegionKind kind, uint16_t address);
    /** @brief Emitted when clicking (without dragging) a pin badge. */
    void pinClicked(ViceMemoryMapBar::PinKind kind, uint16_t address);
    /** @brief Emitted continuously while dragging a pin badge across the 64 KiB address space. */
    void pinDragged(ViceMemoryMapBar::PinKind kind, uint16_t address);
    /** @brief Emitted on mouse release after dragging a pin badge. */
    void pinDragFinished(ViceMemoryMapBar::PinKind kind, uint16_t address);
    /** @brief Emitted when the hovered address changes (`-1` on pointer leave). */
    void addressHovered(int address, vchar64::vice::MemoryRegionKind kind);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    struct PinLayoutItem {
        size_t pinIndex = 0U;
        PinKind kind = PinKind::kCharset;
        uint16_t startAddress = 0x0000U;
        int byteLength = 0;
        bool active = false;
        int anchorX = 0;
        QRect badgeRect;
    };

    [[nodiscard]] std::vector<PinLayoutItem> computePinLayouts() const;
    [[nodiscard]] static const PinLayoutItem* findPinAtPoint(
        const std::vector<PinLayoutItem>& layouts,
        const QPoint& point) noexcept;
    [[nodiscard]] int pageForWidgetX(qreal widgetX) const noexcept;
    [[nodiscard]] uint16_t snappedDragAddressForX(PinKind kind, qreal widgetX) const noexcept;
    [[nodiscard]] uint16_t resolveClickedRegionAddress(
        int page,
        qreal widgetX,
        vchar64::vice::MemoryRegionKind& outKind) const noexcept;
    [[nodiscard]] std::pair<uint16_t, uint16_t> contiguousRangeForPage(int page) const noexcept;
    void updateHoverState(const QPointF& widgetPos);

    std::array<vchar64::vice::MemoryRegionKind, 256> _pageMap { };
    std::vector<MemoryPin> _pins;
    PinKind _activePin = PinKind::kCharset;
    bool _spritesOnlyMode = false;
    bool _allowUnaligned = false;

    std::optional<PinKind> _draggingPin;
    size_t _draggingPinIndex = 0U;
    qreal _dragStartX = 0.0;
    bool _dragMoved = false;
    uint16_t _dragCurrentAddress = 0x0000U;

    int _hoveredPage = -1;
    std::optional<PinKind> _hoveredPin;
};
