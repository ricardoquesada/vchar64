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

// ViceDiscoverySidebar implementation: collapsible Smart Discovery sidebar
// showing pinned Active VIC-II telemetry, UI-thread deferred Charset 32x32
// thumbnails (honoring the VIC-II & 0x07 multicolor foreground mask), 6502
// VIC-II Palette swatch strips, canonical "mapCandidateListWidget" World Map
// thumbnails with 1-click duplicate-half crop chip and Pass-A hint, and Undo
// Last Auto-Apply.

#include "vice_ui/vicediscoverysidebar.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <QAbstractItemView>
#include <QColor>
#include <QFont>
#include <QFrame>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLatin1Char>
#include <QListView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRect>
#include <QRgb>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include "palette.h"
#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/vicesnapshot.h"
#include "vice_ui/viceuicommon.h"

namespace {

using ::vchar64::vice::ui::FormatHex2;
using ::vchar64::vice::ui::FormatHex4;

constexpr int kSidebarMinWidthPx = 220;
constexpr int kSidebarPreferredWidthPx = 264;
constexpr int kCharsetThumbSizePx = 32;
constexpr int kMapThumbWidthPx = 128;
constexpr int kMapThumbHeightPx = 72;
constexpr int kMapGridWidthPx = 176;
constexpr int kMapGridHeightPx = 98;
constexpr int kSwatchChipSizePx = 12;
constexpr int kSwatchChipGapPx = 2;
constexpr int kCharsetRowHeightPx = 42;
constexpr int kPaletteRowHeightPx = 36;

// Returns a concise localized video mode name for an ActiveVicSummary mode byte.
[[nodiscard]] QString VideoModeShortName(uint8_t mode)
{
    switch (static_cast<State::CharacterMode>(mode)) {
    case State::CHARACTER_MODE_HIRES:
        return ViceDiscoverySidebar::tr("Text Hi-Res");
    case State::CHARACTER_MODE_MULTICOLOR:
        return ViceDiscoverySidebar::tr("Text Multicolor");
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        return ViceDiscoverySidebar::tr("Extended Color");
    case State::CHARACTER_MODE_BITMAP_HIRES:
        return ViceDiscoverySidebar::tr("Bitmap Hi-Res");
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return ViceDiscoverySidebar::tr("Bitmap Multicolor");
    default:
        return ViceDiscoverySidebar::tr("Text Hi-Res");
    }
}

// Builds a styled section header label for one Smart Discovery group.
[[nodiscard]] QLabel* MakeSectionHeader(const QString& title, QWidget* parent_widget)
{
    auto* const header = new QLabel(title, parent_widget);
    QFont header_font = header->font();
    header_font.setBold(true);
    header_font.setPointSize(std::max(8, header_font.pointSize() - 1));
    header->setFont(header_font);
    return header;
}

// Renders a compact horizontal strip of C64 color swatches (12x12 px each) and
// returns it as a QIcon, or a null QIcon when `color_indices` is empty.
[[nodiscard]] QIcon RenderSwatchStripIcon(const std::vector<uint8_t>& color_indices)
{
    if (color_indices.empty()) {
        return QIcon();
    }
    const int count = static_cast<int>(color_indices.size());
    const int strip_width = (count * kSwatchChipSizePx) + ((count - 1) * kSwatchChipGapPx) + 2;
    const int strip_height = kSwatchChipSizePx + 2;

    QPixmap pixmap(strip_width, strip_height);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    for (int chip = 0; chip < count; ++chip) {
        const int left_x = 1 + chip * (kSwatchChipSizePx + kSwatchChipGapPx);
        const QColor color = Palette::getColor(static_cast<int>(color_indices[static_cast<size_t>(chip)] & 0x0FU));
        painter.fillRect(QRect(left_x, 1, kSwatchChipSizePx, kSwatchChipSizePx), color);
        painter.setPen(QColor(22, 24, 28, 220));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(QRect(left_x, 1, kSwatchChipSizePx - 1, kSwatchChipSizePx - 1));
    }
    painter.end();
    return QIcon(pixmap);
}

// Renders a 32x32 UI-thread mini-thumbnail from the first 16 non-empty glyphs of a
// 2 KiB charset slot in `ram_64k`. Returns a null icon when `ram_64k == nullptr`.
[[nodiscard]] QIcon RenderCharsetMiniThumb(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    bool multicolor_hint,
    const State* preview_state,
    const vchar64::vice::ActiveVicSummary& active_vic)
{
    if (ram_64k == nullptr) {
        return QIcon();
    }

    const QRgb background_rgb = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_BACKGROUND)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[0] & 0x0FU)).rgba();
    const QRgb multicolor1_rgb = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_MULTICOLOR1)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[1] & 0x0FU)).rgba();
    const QRgb multicolor2_rgb = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_MULTICOLOR2)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[2] & 0x0FU)).rgba();
    const int raw_foreground = (preview_state != nullptr)
        ? preview_state->getGlobalColorForPen(State::PEN_FOREGROUND)
        : 1;
    // In VIC-II Multicolor character mode, pen 11 masks the foreground color with & 0x07
    // (colors 0..7) so bit 3 acts as the multicolor flag; Hi-Res uses the full 4-bit color.
    const QRgb foreground_rgb = Palette::getColor(raw_foreground & 0x0F).rgba();
    const QRgb multicolor_foreground_rgb = Palette::getColor(raw_foreground & 0x07).rgba();

    const std::array<QRgb, 4> multicolor_palette {
        background_rgb,
        multicolor1_rgb,
        multicolor2_rgb,
        multicolor_foreground_rgb,
    };

    // Collect up to 16 visually informative glyphs (non-blank and non-solid-0xFF).
    std::array<int, 16> chosen_glyphs { };
    int chosen_count = 0;
    std::array<bool, 256> used { };

    for (int char_index = 0; char_index < 256 && chosen_count < 16; ++char_index) {
        bool all_zero = true;
        bool all_ff = true;
        for (int row = 0; row < 8; ++row) {
            const size_t offset = (static_cast<size_t>(charset_address)
                                      + static_cast<size_t>(char_index) * 8U
                                      + static_cast<size_t>(row))
                & 0xFFFFU;
            const uint8_t byte_value = ram_64k[offset];
            if (byte_value != 0x00U) {
                all_zero = false;
            }
            if (byte_value != 0xFFU) {
                all_ff = false;
            }
        }
        if (!all_zero && !all_ff) {
            chosen_glyphs[static_cast<size_t>(chosen_count)] = char_index;
            used[static_cast<size_t>(char_index)] = true;
            ++chosen_count;
        }
    }

    for (int char_index = 0; char_index < 256 && chosen_count < 16; ++char_index) {
        if (!used[static_cast<size_t>(char_index)]) {
            chosen_glyphs[static_cast<size_t>(chosen_count)] = char_index;
            ++chosen_count;
        }
    }

    QImage image(kCharsetThumbSizePx, kCharsetThumbSizePx, QImage::Format_ARGB32);
    image.fill(background_rgb);

    for (int slot = 0; slot < 16; ++slot) {
        const int glyph_index = chosen_glyphs[static_cast<size_t>(slot)];
        const int tile_x = (slot % 4) * 8;
        const int tile_y = (slot / 4) * 8;
        for (int row = 0; row < 8; ++row) {
            const size_t offset = (static_cast<size_t>(charset_address)
                                      + static_cast<size_t>(glyph_index) * 8U
                                      + static_cast<size_t>(row))
                & 0xFFFFU;
            const uint8_t row_byte = ram_64k[offset];
            QRgb* const scanline = static_cast<QRgb*>(
                static_cast<void*>(image.scanLine(tile_y + row)));
            QRgb* const dest = scanline + tile_x;

            if (multicolor_hint) {
                for (unsigned int pair_index = 0U; pair_index < 4U; ++pair_index) {
                    const unsigned int shift = 6U - (pair_index * 2U);
                    const size_t pen_bits = static_cast<size_t>((static_cast<unsigned int>(row_byte) >> shift) & 0x03U);
                    const QRgb pixel_rgb = multicolor_palette[pen_bits];
                    dest[pair_index * 2U] = pixel_rgb;
                    dest[pair_index * 2U + 1U] = pixel_rgb;
                }
            } else {
                for (unsigned int bit = 0U; bit < 8U; ++bit) {
                    const bool is_set = ((static_cast<unsigned int>(row_byte) >> (7U - bit)) & 0x01U) != 0U;
                    dest[bit] = is_set ? foreground_rgb : background_rgb;
                }
            }
        }
    }

    QPixmap pixmap = QPixmap::fromImage(image);
    QPainter border_painter(&pixmap);
    border_painter.setPen(QColor(110, 120, 136, 180));
    border_painter.setBrush(Qt::NoBrush);
    border_painter.drawRect(0, 0, kCharsetThumbSizePx - 1, kCharsetThumbSizePx - 1);
    border_painter.end();
    return QIcon(pixmap);
}

// Collects and returns ordered palette swatch color indices from a 6502 VIC-II
// cluster ($D021..$D024).
[[nodiscard]] std::vector<uint8_t> ClusterSwatchColors(const vchar64::vice::VicRegisterCluster& cluster)
{
    std::vector<uint8_t> colors;
    colors.reserve(4U);
    if (cluster.d021.has_value()) {
        colors.push_back(*cluster.d021);
    }
    if (cluster.d022.has_value()) {
        colors.push_back(*cluster.d022);
    }
    if (cluster.d023.has_value()) {
        colors.push_back(*cluster.d023);
    }
    if (cluster.d024.has_value()) {
        colors.push_back(*cluster.d024);
    }
    return colors;
}

// Formats and returns a concise 1-line summary for one 6502 VIC-II register
// cluster card.
[[nodiscard]] QString FormatPaletteClusterLabel(
    const vchar64::vice::VicRegisterCluster& cluster,
    uint8_t fallback_vic_bank)
{
    QStringList parts;
    if (cluster.hasBgPalette()) {
        QStringList background_values;
        if (cluster.d021.has_value()) {
            background_values.append(QString::number(*cluster.d021));
        }
        if (cluster.d022.has_value()) {
            background_values.append(QString::number(*cluster.d022));
        }
        if (cluster.d023.has_value()) {
            background_values.append(QString::number(*cluster.d023));
        }
        if (cluster.d024.has_value()) {
            background_values.append(QString::number(*cluster.d024));
        }
        parts.append(ViceDiscoverySidebar::tr("BG %1").arg(background_values.join(QStringLiteral(", "))));
    }
    if (parts.isEmpty() && cluster.d018.has_value()) {
        const std::optional<uint16_t> charset_address = cluster.resolvedCharsetAddress(fallback_vic_bank);
        if (charset_address.has_value()) {
            parts.append(ViceDiscoverySidebar::tr("Charset %1").arg(FormatHex4(*charset_address)));
        } else {
            parts.append(QStringLiteral("$D018=%1").arg(FormatHex2(*cluster.d018)));
        }
    }
    return QStringLiteral("%1 · %2").arg(FormatHex4(cluster.codeAddress), parts.join(QStringLiteral(" · ")));
}

// Formats and returns a detailed tooltip listing every register written in a
// 6502 VIC-II cluster.
[[nodiscard]] QString FormatPaletteClusterTooltip(
    const vchar64::vice::VicRegisterCluster& cluster,
    uint8_t fallback_vic_bank)
{
    QStringList lines;
    lines.append(ViceDiscoverySidebar::tr("6502 VIC-II write cluster @ %1").arg(FormatHex4(cluster.codeAddress)));
    if (cluster.d021.has_value()) {
        lines.append(QStringLiteral("$D021 (BG0): %1").arg(*cluster.d021));
    }
    if (cluster.d022.has_value()) {
        lines.append(QStringLiteral("$D022 (MC1): %1").arg(*cluster.d022));
    }
    if (cluster.d023.has_value()) {
        lines.append(QStringLiteral("$D023 (MC2): %1").arg(*cluster.d023));
    }
    if (cluster.d024.has_value()) {
        lines.append(QStringLiteral("$D024 (BG3): %1").arg(*cluster.d024));
    }
    if (cluster.d018.has_value()) {
        const std::optional<uint16_t> charset_address = cluster.resolvedCharsetAddress(fallback_vic_bank);
        const std::optional<uint16_t> screen_address = cluster.resolvedScreenAddress(fallback_vic_bank);
        lines.append(QStringLiteral("$D018=%1 (CS %2, SR %3)")
                .arg(
                    FormatHex2(*cluster.d018),
                    charset_address.has_value() ? FormatHex4(*charset_address) : QStringLiteral("?"),
                    screen_address.has_value() ? FormatHex4(*screen_address) : QStringLiteral("?")));
    }
    if (cluster.dd00.has_value()) {
        lines.append(QStringLiteral("$DD00=%1 (VIC Bank %2)")
                .arg(FormatHex2(*cluster.dd00))
                .arg(cluster.resolvedVicBank(fallback_vic_bank)));
    }
    lines.append(ViceDiscoverySidebar::tr("Click to apply palette"));
    return lines.join(QLatin1Char('\n'));
}

// Sizes a scroll-free QListWidget tightly to its item count so the outer sidebar
// QScrollArea scrolls smoothly without nested scrollbars.
void ResizeListToContent(QListWidget* list_widget, int item_height_px)
{
    if (list_widget == nullptr) {
        return;
    }
    const int item_count = list_widget->count();
    if (item_count <= 0) {
        list_widget->setFixedHeight(0);
        return;
    }
    list_widget->setFixedHeight((item_count * item_height_px) + 6);
}

// Returns true when the active QStyle does not already emit itemActivated() on
// single click, preventing duplicate activations on single-click-activate styles
// while preserving 1-click activation on macOS/Windows/Fusion.
[[nodiscard]] bool ShouldConnectItemClicked(const QListWidget* list_widget)
{
    return (list_widget != nullptr)
        && (list_widget->style() == nullptr
            || list_widget->style()->styleHint(QStyle::SH_ItemView_ActivateItemOnSingleClick, nullptr, list_widget) == 0);
}

} // namespace

ViceDiscoverySidebar::ViceDiscoverySidebar(QWidget* parent)
    : QWidget(parent)
{
    setMinimumWidth(kSidebarMinWidthPx);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    buildUi();
    updateSectionVisibility();
    updateStatusSummary();
}

ViceDiscoverySidebar::~ViceDiscoverySidebar() = default;

void ViceDiscoverySidebar::setActiveVicSummary(
    const vchar64::vice::ActiveVicSummary& summary,
    bool is_c128,
    int ram_bank)
{
    _activeVic = summary;
    _hasActiveVic = true;
    _isC128 = is_c128;
    _ramBank = ram_bank;
    rebuildActiveVicCard();
    updateSectionVisibility();
    updateStatusSummary();
}

void ViceDiscoverySidebar::setAnalysisResult(const vchar64::vice::ViceAnalysisResult& analysis)
{
    _activeVic = analysis.activeVic;
    _hasActiveVic = true;
    _ramBank = analysis.ramBank;
    _charsets = analysis.charsets;

    _paletteClusters.clear();
    for (const vchar64::vice::VicRegisterCluster& cluster : analysis.vicClusters) {
        if (cluster.hasBgPalette() || cluster.d018.has_value()) {
            _paletteClusters.push_back(cluster);
        }
    }

    _mapDiscoveries = analysis.mapDiscoveries;
    _isPassAMapList = true;
    _scanning = false;
    _scanningMessage.clear();

    rebuildActiveVicCard();
    rebuildCharsetList();
    rebuildPaletteList();
    rebuildMapList();
    updateDuplicateHalfCropChip();
    updatePassAMapHint();
    updateSectionVisibility();
    updateStatusSummary();
}

void ViceDiscoverySidebar::setMapDiscoveries(
    const std::vector<vchar64::vice::MapDiscovery>& discoveries,
    bool is_pass_a)
{
    _mapDiscoveries = discoveries;
    _isPassAMapList = is_pass_a;
    rebuildMapList();
    updateDuplicateHalfCropChip();
    updatePassAMapHint();
    updateSectionVisibility();
    updateStatusSummary();
}

void ViceDiscoverySidebar::setTileTableActive(bool use_tile_table)
{
    if (_useTileTable == use_tile_table) {
        return;
    }
    _useTileTable = use_tile_table;
    updatePassAMapHint();
}

void ViceDiscoverySidebar::setMapsSectionExpanded(bool expanded)
{
    _mapsExpanded = expanded;
    if (_mapsToggleButton != nullptr) {
        const QSignalBlocker blocker(_mapsToggleButton);
        _mapsToggleButton->setChecked(expanded);
        _mapsToggleButton->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    }
    if (_mapsBodyWidget != nullptr) {
        _mapsBodyWidget->setVisible(expanded);
    }
}

bool ViceDiscoverySidebar::isMapsSectionExpanded() const noexcept
{
    return _mapsExpanded;
}

void ViceDiscoverySidebar::refreshThumbnails(
    const State* preview_state,
    const vchar64::vice::ViceSnapshot* snapshot,
    int ram_bank,
    vchar64::vice::ViceMapLayout map_layout,
    bool map_16bit_le)
{
    const uint8_t* const ram_64k = (snapshot != nullptr) ? snapshot->ramBankData(ram_bank) : nullptr;

    // 1. Refresh Active VIC-II card swatch icon against current Palette::activePalette().
    if (_hasActiveVic) {
        rebuildActiveVicCard();
    }

    // 2. Refresh Charset 32x32 mini-thumbnails.
    if (ram_64k != nullptr && _charsetListWidget != nullptr) {
        const int count = std::min(_charsetListWidget->count(), static_cast<int>(_charsets.size()));
        for (int row = 0; row < count; ++row) {
            const vchar64::vice::CharsetDiscovery& discovery = _charsets[static_cast<size_t>(row)];
            QListWidgetItem* const item = _charsetListWidget->item(row);
            if (item != nullptr) {
                item->setIcon(RenderCharsetMiniThumb(
                    ram_64k,
                    discovery.address,
                    discovery.multicolorHint,
                    preview_state,
                    _activeVic));
            }
        }
    }

    // 3. Refresh 6502 Palette swatch icons against active C64 palette.
    if (_paletteListWidget != nullptr) {
        const int count = std::min(_paletteListWidget->count(), static_cast<int>(_paletteClusters.size()));
        for (int row = 0; row < count; ++row) {
            QListWidgetItem* const item = _paletteListWidget->item(row);
            if (item != nullptr) {
                item->setIcon(RenderSwatchStripIcon(
                    ClusterSwatchColors(_paletteClusters[static_cast<size_t>(row)])));
            }
        }
    }

    // 4. Refresh World Map aspect-preserving candidate thumbnails via shared micro-atlas.
    if (preview_state != nullptr && ram_64k != nullptr && _mapCandidateListWidget != nullptr && !_mapDiscoveries.empty()) {
        const vchar64::ViceTileMicroAtlas micro_atlas = vchar64::BuildViceTileMicroAtlas(*preview_state);
        const int count = std::min(_mapCandidateListWidget->count(), static_cast<int>(_mapDiscoveries.size()));
        for (int row = 0; row < count; ++row) {
            const vchar64::vice::MapDiscovery& discovery = _mapDiscoveries[static_cast<size_t>(row)];
            const QImage thumbnail = vchar64::RenderViceMapCandidateThumbnail(
                micro_atlas,
                ram_64k,
                discovery.address,
                discovery.width,
                discovery.height,
                map_layout,
                map_16bit_le,
                kMapThumbWidthPx,
                kMapThumbHeightPx);

            QPixmap padded(kMapThumbWidthPx, kMapThumbHeightPx);
            padded.fill(QColor(24, 24, 24));
            if (!thumbnail.isNull()) {
                QPainter painter(&padded);
                painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
                const int offset_x = (kMapThumbWidthPx - thumbnail.width()) / 2;
                const int offset_y = (kMapThumbHeightPx - thumbnail.height()) / 2;
                painter.drawImage(offset_x, offset_y, thumbnail);
                painter.setPen(QColor(95, 102, 114, 170));
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(0, 0, kMapThumbWidthPx - 1, kMapThumbHeightPx - 1);
                painter.end();
            }

            QListWidgetItem* const item = _mapCandidateListWidget->item(row);
            if (item != nullptr) {
                item->setIcon(QIcon(padded));
            }
        }
    }
}

void ViceDiscoverySidebar::clearAnalysis()
{
    _hasActiveVic = false;
    _isC128 = false;
    _ramBank = 0;
    _activeVic = vchar64::vice::ActiveVicSummary { };
    _charsets.clear();
    _paletteClusters.clear();
    _mapDiscoveries.clear();
    _scanning = false;
    _scanningMessage.clear();
    _isPassAMapList = true;
    _cropCandidateIndex = -1;

    rebuildActiveVicCard();
    rebuildCharsetList();
    rebuildPaletteList();
    rebuildMapList();
    updateDuplicateHalfCropChip();
    updatePassAMapHint();
    updateSectionVisibility();
    updateStatusSummary();
}

void ViceDiscoverySidebar::setScanning(bool scanning, const QString& message)
{
    _scanning = scanning;
    _scanningMessage = message;
    updateStatusSummary();
}

bool ViceDiscoverySidebar::isScanning() const noexcept
{
    return _scanning;
}

void ViceDiscoverySidebar::setCanUndoAutoApply(bool enabled)
{
    if (_undoAutoApplyButton != nullptr) {
        _undoAutoApplyButton->setEnabled(enabled);
        _undoAutoApplyButton->setVisible(enabled);
    }
}

bool ViceDiscoverySidebar::canUndoAutoApply() const noexcept
{
    return (_undoAutoApplyButton != nullptr) && _undoAutoApplyButton->isEnabled();
}

QListWidget* ViceDiscoverySidebar::mapCandidateListWidget() const noexcept
{
    return _mapCandidateListWidget;
}

const std::vector<vchar64::vice::CharsetDiscovery>& ViceDiscoverySidebar::charsetDiscoveries() const noexcept
{
    return _charsets;
}

const std::vector<vchar64::vice::VicRegisterCluster>& ViceDiscoverySidebar::paletteClusters() const noexcept
{
    return _paletteClusters;
}

const std::vector<vchar64::vice::MapDiscovery>& ViceDiscoverySidebar::mapDiscoveries() const noexcept
{
    return _mapDiscoveries;
}

QSize ViceDiscoverySidebar::sizeHint() const
{
    return QSize(kSidebarPreferredWidthPx, 640);
}

void ViceDiscoverySidebar::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    emit becameVisible();
}

void ViceDiscoverySidebar::onCharsetItemActivated(QListWidgetItem* item)
{
    if (item == nullptr) {
        return;
    }
    const int row = item->data(Qt::UserRole).toInt();
    if (row >= 0 && static_cast<size_t>(row) < _charsets.size()) {
        emit charsetDiscoveryActivated(_charsets[static_cast<size_t>(row)]);
    }
}

void ViceDiscoverySidebar::onPaletteItemActivated(QListWidgetItem* item)
{
    if (item == nullptr) {
        return;
    }
    const int row = item->data(Qt::UserRole).toInt();
    if (row >= 0 && static_cast<size_t>(row) < _paletteClusters.size()) {
        emit paletteClusterActivated(_paletteClusters[static_cast<size_t>(row)]);
    }
}

void ViceDiscoverySidebar::onMapItemActivated(QListWidgetItem* item)
{
    if (item == nullptr) {
        return;
    }
    const int row = item->data(Qt::UserRole).toInt();
    if (row >= 0 && static_cast<size_t>(row) < _mapDiscoveries.size()) {
        const vchar64::vice::MapDiscovery& discovery = _mapDiscoveries[static_cast<size_t>(row)];
        if (discovery.isDuplicateHalf && discovery.suggestedUniqueCrop.has_value()) {
            _cropCandidateIndex = row;
            updateDuplicateHalfCropChip();
        }
        emit mapDiscoveryActivated(discovery);
    }
}

void ViceDiscoverySidebar::onMapCurrentRowChanged(int row)
{
    if (row >= 0 && static_cast<size_t>(row) < _mapDiscoveries.size()
        && _mapDiscoveries[static_cast<size_t>(row)].isDuplicateHalf
        && _mapDiscoveries[static_cast<size_t>(row)].suggestedUniqueCrop.has_value()) {
        _cropCandidateIndex = row;
        updateDuplicateHalfCropChip();
    }
}

void ViceDiscoverySidebar::onDuplicateHalfCropClicked()
{
    if (_cropCandidateIndex < 0 || static_cast<size_t>(_cropCandidateIndex) >= _mapDiscoveries.size()) {
        return;
    }
    const vchar64::vice::MapDiscovery& discovery = _mapDiscoveries[static_cast<size_t>(_cropCandidateIndex)];
    if (!discovery.isDuplicateHalf || !discovery.suggestedUniqueCrop.has_value()) {
        return;
    }
    emit mapDuplicateHalfCropActivated(discovery, *discovery.suggestedUniqueCrop);
}

void ViceDiscoverySidebar::buildUi()
{
    auto* const root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(6, 6, 6, 6);
    root_layout->setSpacing(6);

    // Header row: title + status indicator + Undo Last Pick action (visible only when undoable).
    auto* const title_label = new QLabel(tr("Found in Snapshot"), this);
    QFont title_font = title_label->font();
    title_font.setBold(true);
    title_label->setFont(title_font);
    root_layout->addWidget(title_label);

    _statusLabel = new QLabel(this);
    _statusLabel->setObjectName(QStringLiteral("discoveryStatusLabel"));
    _statusLabel->setWordWrap(true);
    QFont status_font = _statusLabel->font();
    status_font.setPointSize(std::max(8, status_font.pointSize() - 1));
    _statusLabel->setFont(status_font);
    _statusLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));
    root_layout->addWidget(_statusLabel);

    _undoAutoApplyButton = new QPushButton(tr("Undo Last Pick"), this);
    _undoAutoApplyButton->setObjectName(QStringLiteral("undoAutoApplyButton"));
    _undoAutoApplyButton->setEnabled(false);
    _undoAutoApplyButton->setVisible(false);
    _undoAutoApplyButton->setToolTip(tr("Revert the previous 1-click sidebar selection"));
    connect(_undoAutoApplyButton, &QPushButton::clicked, this, &ViceDiscoverySidebar::undoAutoApplyRequested);
    root_layout->addWidget(_undoAutoApplyButton);

    // Scrollable container hosting all 4 grouped discovery sections.
    _scrollArea = new QScrollArea(this);
    _scrollArea->setWidgetResizable(true);
    _scrollArea->setFrameShape(QFrame::NoFrame);
    _scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto* const scroll_body = new QWidget(_scrollArea);
    auto* const body_layout = new QVBoxLayout(scroll_body);
    body_layout->setContentsMargins(0, 2, 2, 4);
    body_layout->setSpacing(10);

    // Section 1: Live Screen (current VIC-II hardware display).
    _activeVicSection = new QWidget(scroll_body);
    auto* const active_vic_layout = new QVBoxLayout(_activeVicSection);
    active_vic_layout->setContentsMargins(0, 0, 0, 0);
    active_vic_layout->setSpacing(4);
    active_vic_layout->addWidget(MakeSectionHeader(tr("Live Screen"), _activeVicSection));

    _activeVicButton = new QPushButton(_activeVicSection);
    _activeVicButton->setObjectName(QStringLiteral("activeVicDiscoveryButton"));
    _activeVicButton->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _activeVicButton->setStyleSheet(QStringLiteral("QPushButton { text-align: left; padding: 6px; }"));
    connect(_activeVicButton, &QPushButton::clicked, this, &ViceDiscoverySidebar::activeVicActivated);
    active_vic_layout->addWidget(_activeVicButton);
    body_layout->addWidget(_activeVicSection);

    // Section 2: Charsets (32x32 UI-thread thumbnails).
    _charsetsSection = new QWidget(scroll_body);
    auto* const charsets_layout = new QVBoxLayout(_charsetsSection);
    charsets_layout->setContentsMargins(0, 0, 0, 0);
    charsets_layout->setSpacing(4);
    _charsetsHeaderLabel = MakeSectionHeader(tr("Charsets"), _charsetsSection);
    charsets_layout->addWidget(_charsetsHeaderLabel);

    _charsetListWidget = new QListWidget(_charsetsSection);
    _charsetListWidget->setObjectName(QStringLiteral("charsetDiscoveryListWidget"));
    _charsetListWidget->setIconSize(QSize(kCharsetThumbSizePx, kCharsetThumbSizePx));
    _charsetListWidget->setMovement(QListView::Static);
    _charsetListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    _charsetListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _charsetListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _charsetListWidget->setTextElideMode(Qt::ElideRight);
    connect(_charsetListWidget, &QListWidget::itemActivated, this, &ViceDiscoverySidebar::onCharsetItemActivated);
    if (ShouldConnectItemClicked(_charsetListWidget)) {
        connect(_charsetListWidget, &QListWidget::itemClicked, this, &ViceDiscoverySidebar::onCharsetItemActivated);
    }
    charsets_layout->addWidget(_charsetListWidget);
    body_layout->addWidget(_charsetsSection);

    // Section 3: Color Palettes detected in game code.
    _palettesSection = new QWidget(scroll_body);
    auto* const palettes_layout = new QVBoxLayout(_palettesSection);
    palettes_layout->setContentsMargins(0, 0, 0, 0);
    palettes_layout->setSpacing(4);
    _palettesHeaderLabel = MakeSectionHeader(tr("Color Palettes"), _palettesSection);
    palettes_layout->addWidget(_palettesHeaderLabel);

    _paletteListWidget = new QListWidget(_palettesSection);
    _paletteListWidget->setObjectName(QStringLiteral("paletteDiscoveryListWidget"));
    _paletteListWidget->setIconSize(QSize(86, kSwatchChipSizePx + 2));
    _paletteListWidget->setMovement(QListView::Static);
    _paletteListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    _paletteListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _paletteListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _paletteListWidget->setTextElideMode(Qt::ElideRight);
    connect(_paletteListWidget, &QListWidget::itemActivated, this, &ViceDiscoverySidebar::onPaletteItemActivated);
    if (ShouldConnectItemClicked(_paletteListWidget)) {
        connect(_paletteListWidget, &QListWidget::itemClicked, this, &ViceDiscoverySidebar::onPaletteItemActivated);
    }
    palettes_layout->addWidget(_paletteListWidget);
    body_layout->addWidget(_palettesSection);

    // Section 4: Candidate Maps (collapsible header + canonical "mapCandidateListWidget" + crop chip + hint).
    _mapsSection = new QWidget(scroll_body);
    auto* const maps_layout = new QVBoxLayout(_mapsSection);
    maps_layout->setContentsMargins(0, 0, 0, 0);
    maps_layout->setSpacing(4);

    _mapsToggleButton = new QToolButton(_mapsSection);
    _mapsToggleButton->setObjectName(QStringLiteral("mapsSectionToggleButton"));
    _mapsToggleButton->setText(tr("Candidate Maps"));
    _mapsToggleButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _mapsToggleButton->setArrowType(Qt::DownArrow);
    _mapsToggleButton->setCheckable(true);
    _mapsToggleButton->setChecked(true);
    _mapsToggleButton->setAutoRaise(true);
    QFont maps_header_font = _mapsToggleButton->font();
    maps_header_font.setBold(true);
    maps_header_font.setPointSize(std::max(8, maps_header_font.pointSize() - 1));
    _mapsToggleButton->setFont(maps_header_font);
    _mapsToggleButton->setToolTip(tr("Show or hide candidate world maps detected in RAM"));
    connect(_mapsToggleButton, &QToolButton::toggled, this, &ViceDiscoverySidebar::setMapsSectionExpanded);
    maps_layout->addWidget(_mapsToggleButton);

    _mapsBodyWidget = new QWidget(_mapsSection);
    auto* const maps_body_layout = new QVBoxLayout(_mapsBodyWidget);
    maps_body_layout->setContentsMargins(0, 0, 0, 0);
    maps_body_layout->setSpacing(4);

    _passAMapHintLabel = new QLabel(
        tr("Previewing as 1x1 chars. For multi-char game maps, configure a Tile Table in Tiles & Bitmap."),
        _mapsBodyWidget);
    _passAMapHintLabel->setObjectName(QStringLiteral("passAMapHintLabel"));
    _passAMapHintLabel->setWordWrap(true);
    QFont hint_font = _passAMapHintLabel->font();
    hint_font.setPointSize(std::max(8, hint_font.pointSize() - 1));
    _passAMapHintLabel->setFont(hint_font);
    _passAMapHintLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));
    _passAMapHintLabel->setVisible(false);
    maps_body_layout->addWidget(_passAMapHintLabel);

    _mapCandidateListWidget = new QListWidget(_mapsBodyWidget);
    _mapCandidateListWidget->setObjectName(QStringLiteral("mapCandidateListWidget"));
    _mapCandidateListWidget->setViewMode(QListView::IconMode);
    _mapCandidateListWidget->setFlow(QListView::TopToBottom);
    _mapCandidateListWidget->setWrapping(false);
    _mapCandidateListWidget->setMovement(QListView::Static);
    _mapCandidateListWidget->setResizeMode(QListView::Adjust);
    _mapCandidateListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    _mapCandidateListWidget->setIconSize(QSize(kMapThumbWidthPx, kMapThumbHeightPx));
    _mapCandidateListWidget->setGridSize(QSize(kMapGridWidthPx, kMapGridHeightPx));
    _mapCandidateListWidget->setSpacing(4);
    _mapCandidateListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _mapCandidateListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    connect(_mapCandidateListWidget, &QListWidget::itemActivated, this, &ViceDiscoverySidebar::onMapItemActivated);
    if (ShouldConnectItemClicked(_mapCandidateListWidget)) {
        connect(_mapCandidateListWidget, &QListWidget::itemClicked, this, &ViceDiscoverySidebar::onMapItemActivated);
    }
    connect(_mapCandidateListWidget, &QListWidget::currentRowChanged, this, &ViceDiscoverySidebar::onMapCurrentRowChanged);
    maps_body_layout->addWidget(_mapCandidateListWidget);

    _duplicateHalfCropButton = new QPushButton(_mapsBodyWidget);
    _duplicateHalfCropButton->setObjectName(QStringLiteral("duplicateHalfCropButton"));
    _duplicateHalfCropButton->setVisible(false);
    connect(
        _duplicateHalfCropButton,
        &QPushButton::clicked,
        this,
        &ViceDiscoverySidebar::onDuplicateHalfCropClicked);
    maps_body_layout->addWidget(_duplicateHalfCropButton);
    maps_layout->addWidget(_mapsBodyWidget);
    body_layout->addWidget(_mapsSection);

    body_layout->addStretch(1);
    _scrollArea->setWidget(scroll_body);
    root_layout->addWidget(_scrollArea, 1);
}

void ViceDiscoverySidebar::rebuildActiveVicCard()
{
    if (_activeVicButton == nullptr) {
        return;
    }
    if (!_hasActiveVic) {
        _activeVicButton->setText(tr("No snapshot loaded"));
        _activeVicButton->setIcon(QIcon());
        _activeVicButton->setEnabled(false);
        return;
    }

    _activeVicButton->setEnabled(true);
    const QString bank_suffix = _isC128
        ? tr(" · C128 B%1").arg(_ramBank)
        : QString();
    const QString primary_address = _activeVic.isBitmapMode
        ? tr("Bitmap %1").arg(FormatHex4(_activeVic.bitmapAddress))
        : tr("Charset %1").arg(FormatHex4(_activeVic.charsetAddress));
    _activeVicButton->setText(
        tr("%1 (Bank %2%3)\n%4 · Screen %5")
            .arg(VideoModeShortName(_activeVic.characterMode))
            .arg(_activeVic.vicBank)
            .arg(bank_suffix)
            .arg(primary_address)
            .arg(FormatHex4(_activeVic.screenRamAddress)));

    const std::vector<uint8_t> background_colors {
        _activeVic.vicBgColors[0],
        _activeVic.vicBgColors[1],
        _activeVic.vicBgColors[2],
        _activeVic.vicBgColors[3],
    };
    _activeVicButton->setIcon(RenderSwatchStripIcon(background_colors));
    _activeVicButton->setIconSize(QSize(58, kSwatchChipSizePx + 2));
    _activeVicButton->setToolTip(tr("Click to jump back to live VIC-II hardware settings"));
}

void ViceDiscoverySidebar::rebuildCharsetList()
{
    if (_charsetListWidget == nullptr) {
        return;
    }
    const QSignalBlocker blocker(_charsetListWidget);
    _charsetListWidget->clear();

    for (size_t index = 0U; index < _charsets.size(); ++index) {
        const vchar64::vice::CharsetDiscovery& discovery = _charsets[index];
        QStringList tags;
        if (discovery.isActiveVic) {
            tags.append(tr("Active"));
        }
        tags.append(discovery.multicolorHint ? tr("Multicolor") : tr("Hi-Res"));
        if (discovery.referencedBy6502) {
            tags.append(tr("Code ref"));
        }

        const QString label = QStringLiteral("%1 · %2")
                                  .arg(FormatHex4(discovery.address), tags.join(QStringLiteral(" · ")));
        auto* const item = new QListWidgetItem(label);
        item->setData(Qt::UserRole, static_cast<int>(index));
        item->setSizeHint(QSize(180, kCharsetRowHeightPx));
        item->setToolTip(
            tr("Charset @ %1\nPeriodicity gap: %2 | Entropy: %3 | Distinct bytes: %4\nClick to inspect")
                .arg(FormatHex4(discovery.address))
                .arg(discovery.periodicityGap, 0, 'f', 3)
                .arg(discovery.entropy, 0, 'f', 2)
                .arg(discovery.distinctBytes));
        _charsetListWidget->addItem(item);
    }

    if (_charsetsHeaderLabel != nullptr) {
        _charsetsHeaderLabel->setText(tr("Charsets (%1)").arg(_charsets.size()));
    }
    ResizeListToContent(_charsetListWidget, kCharsetRowHeightPx);
}

void ViceDiscoverySidebar::rebuildPaletteList()
{
    if (_paletteListWidget == nullptr) {
        return;
    }
    const QSignalBlocker blocker(_paletteListWidget);
    _paletteListWidget->clear();

    for (size_t index = 0U; index < _paletteClusters.size(); ++index) {
        const vchar64::vice::VicRegisterCluster& cluster = _paletteClusters[index];
        const QIcon swatch_icon = RenderSwatchStripIcon(ClusterSwatchColors(cluster));
        const QString label = FormatPaletteClusterLabel(cluster, _activeVic.vicBank);
        auto* const item = new QListWidgetItem(swatch_icon, label);
        item->setData(Qt::UserRole, static_cast<int>(index));
        item->setSizeHint(QSize(180, kPaletteRowHeightPx));
        item->setToolTip(FormatPaletteClusterTooltip(cluster, _activeVic.vicBank));
        _paletteListWidget->addItem(item);
    }

    if (_palettesHeaderLabel != nullptr) {
        _palettesHeaderLabel->setText(tr("Color Palettes (%1)").arg(_paletteClusters.size()));
    }
    ResizeListToContent(_paletteListWidget, kPaletteRowHeightPx);
}

void ViceDiscoverySidebar::rebuildMapList()
{
    if (_mapCandidateListWidget == nullptr) {
        return;
    }
    const QSignalBlocker blocker(_mapCandidateListWidget);
    _mapCandidateListWidget->clear();
    _cropCandidateIndex = -1;

    for (size_t index = 0U; index < _mapDiscoveries.size(); ++index) {
        const vchar64::vice::MapDiscovery& discovery = _mapDiscoveries[index];
        // Exact "$XXXX (WxH)" format preserved verbatim for existing tests and users.
        const QString label = QStringLiteral("%1 (%2x%3)")
                                  .arg(FormatHex4(discovery.address))
                                  .arg(discovery.width)
                                  .arg(discovery.height);
        auto* const item = new QListWidgetItem(label);
        item->setData(Qt::UserRole, static_cast<int>(index));
        item->setSizeHint(QSize(kMapGridWidthPx, kMapGridHeightPx));

        QString tooltip = tr("Candidate Map @ %1\nDimensions: %2 x %3 (%4 bytes)\nDistinct tiles: %5")
                              .arg(FormatHex4(discovery.address))
                              .arg(discovery.width)
                              .arg(discovery.height)
                              .arg(discovery.byteLength)
                              .arg(discovery.distinctValues);
        if (discovery.isDuplicateHalf && discovery.suggestedUniqueCrop.has_value()) {
            const QRect crop = *discovery.suggestedUniqueCrop;
            tooltip += tr("\nDuplicate half detected (%1% match) — suggested crop: %2x%3")
                           .arg(static_cast<int>(discovery.nonDominantMatch * 100.0 + 0.5))
                           .arg(crop.width())
                           .arg(crop.height());
            if (_cropCandidateIndex < 0) {
                _cropCandidateIndex = static_cast<int>(index);
            }
        }
        tooltip += tr("\nClick to inspect");
        item->setToolTip(tooltip);
        _mapCandidateListWidget->addItem(item);
    }

    if (_mapsToggleButton != nullptr) {
        _mapsToggleButton->setText(tr("Candidate Maps (%1)").arg(_mapDiscoveries.size()));
    }
    ResizeListToContent(_mapCandidateListWidget, kMapGridHeightPx);
}

void ViceDiscoverySidebar::updateDuplicateHalfCropChip()
{
    if (_duplicateHalfCropButton == nullptr) {
        return;
    }
    if (_cropCandidateIndex < 0
        || static_cast<size_t>(_cropCandidateIndex) >= _mapDiscoveries.size()) {
        _duplicateHalfCropButton->setVisible(false);
        return;
    }

    const vchar64::vice::MapDiscovery& discovery = _mapDiscoveries[static_cast<size_t>(_cropCandidateIndex)];
    if (!discovery.isDuplicateHalf || !discovery.suggestedUniqueCrop.has_value()) {
        _duplicateHalfCropButton->setVisible(false);
        return;
    }

    const QRect crop = *discovery.suggestedUniqueCrop;
    _duplicateHalfCropButton->setText(
        tr("Crop %1x%2 (%3 unique half)")
            .arg(crop.width())
            .arg(crop.height())
            .arg(FormatHex4(discovery.address)));
    _duplicateHalfCropButton->setToolTip(
        tr("Apply 1-click non-destructive crop (%1x%2) to isolate the unique half of %3 (%4% duplicate match)")
            .arg(crop.width())
            .arg(crop.height())
            .arg(FormatHex4(discovery.address))
            .arg(static_cast<int>(discovery.nonDominantMatch * 100.0 + 0.5)));
    _duplicateHalfCropButton->setVisible(true);
}

void ViceDiscoverySidebar::updatePassAMapHint()
{
    if (_passAMapHintLabel == nullptr) {
        return;
    }
    const bool show_hint = !_useTileTable
        && _isPassAMapList
        && !_mapDiscoveries.empty();
    _passAMapHintLabel->setVisible(show_hint);
}

void ViceDiscoverySidebar::updateSectionVisibility()
{
    if (_activeVicSection != nullptr) {
        _activeVicSection->setVisible(_hasActiveVic);
    }
    if (_charsetsSection != nullptr) {
        _charsetsSection->setVisible(!_charsets.empty());
    }
    if (_palettesSection != nullptr) {
        _palettesSection->setVisible(!_paletteClusters.empty());
    }
    if (_mapsSection != nullptr) {
        _mapsSection->setVisible(!_mapDiscoveries.empty());
    }
    updateDuplicateHalfCropChip();
    updatePassAMapHint();
}

void ViceDiscoverySidebar::updateStatusSummary()
{
    if (_statusLabel == nullptr) {
        return;
    }
    if (_scanning) {
        _statusLabel->setText(
            _scanningMessage.isEmpty()
                ? tr("Scanning 64 KiB RAM...")
                : _scanningMessage);
        return;
    }
    if (!_hasActiveVic) {
        _statusLabel->setText(tr("Load a .vsf snapshot to scan 64 KiB RAM."));
        return;
    }
    const QString charset_count = (_charsets.size() == 1U)
        ? tr("1 charset")
        : tr("%1 charsets").arg(_charsets.size());
    const QString palette_count = (_paletteClusters.size() == 1U)
        ? tr("1 palette")
        : tr("%1 palettes").arg(_paletteClusters.size());
    const QString map_count = (_mapDiscoveries.size() == 1U)
        ? tr("1 map")
        : tr("%1 maps").arg(_mapDiscoveries.size());
    _statusLabel->setText(QStringLiteral("%1 · %2 · %3").arg(charset_count, palette_count, map_count));
}
