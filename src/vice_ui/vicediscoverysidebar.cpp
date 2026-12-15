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
// thumbnails with 1-click duplicate-half crop chip and Pass-A hint, Sprite
// Banks with mini-icons, Undo Last Auto-Apply, and kSpritesOnly filtering.

#include "vice_ui/vicediscoverysidebar.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QAbstractItemView>
#include <QColor>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QListView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRgb>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStringList>
#include <QStyle>
#include <QVBoxLayout>

#include "core/spritebank.h"
#include "palette.h"
#include "state.h"
#include "vice/vicemerge.h"
#include "vice/vicesnapshot.h"
#include "vice_ui/viceuicommon.h"

namespace {

using vchar64::vice::ui::FormatHex2;
using vchar64::vice::ui::FormatHex4;

constexpr int kSidebarMinWidthPx = 220;
constexpr int kSidebarPreferredWidthPx = 276;
constexpr int kCharsetThumbSizePx = 32;
constexpr int kMapThumbWidthPx = 144;
constexpr int kMapThumbHeightPx = 96;
constexpr int kMapGridWidthPx = 188;
constexpr int kMapGridHeightPx = 124;
constexpr int kSpriteThumbWidthPx = 28;
constexpr int kSpriteThumbHeightPx = 24;
constexpr int kSwatchChipSizePx = 12;
constexpr int kSwatchChipGapPx = 2;
constexpr int kCharsetRowHeightPx = 42;
constexpr int kPaletteRowHeightPx = 36;
constexpr int kSpriteBankRowHeightPx = 36;

// Formats an exclusive 32-bit RAM end address (up to $10000) as uppercase hex.
[[nodiscard]] QString FormatHexEndAddress(uint32_t end_address)
{
    if (end_address > 0xFFFFU) {
        return QStringLiteral("$%1").arg(end_address, 5, 16, QLatin1Char('0')).toUpper();
    }
    return FormatHex4(static_cast<uint16_t>(end_address));
}

// Returns a concise localized video mode name for an ActiveVicSummary mode byte.
[[nodiscard]] QString VideoModeShortName(uint8_t mode)
{
    switch (static_cast<State::CharacterMode>(mode)) {
    case State::CHARACTER_MODE_HIRES:
        return ViceDiscoverySidebar::tr("Text Hi-Res");
    case State::CHARACTER_MODE_MULTICOLOR:
        return ViceDiscoverySidebar::tr("Text MC");
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        return ViceDiscoverySidebar::tr("ECM");
    case State::CHARACTER_MODE_BITMAP_HIRES:
        return ViceDiscoverySidebar::tr("Bitmap HR");
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return ViceDiscoverySidebar::tr("Bitmap MC");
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

// Renders a compact horizontal strip of C64 color swatches (12x12 px each) into a QIcon.
[[nodiscard]] QIcon RenderSwatchStripIcon(const std::vector<uint8_t>& color_indices)
{
    if (color_indices.empty()) {
        return QIcon();
    }
    const int count = static_cast<int>(color_indices.size());
    const int strip_w = (count * kSwatchChipSizePx) + ((count - 1) * kSwatchChipGapPx) + 2;
    const int strip_h = kSwatchChipSizePx + 2;

    QPixmap pixmap(strip_w, strip_h);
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

    const QRgb bg_rgb = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_BACKGROUND)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[0] & 0x0FU)).rgba();
    const QRgb mc1_rgb = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_MULTICOLOR1)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[1] & 0x0FU)).rgba();
    const QRgb mc2_rgb = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_MULTICOLOR2)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[2] & 0x0FU)).rgba();
    const int raw_fg = (preview_state != nullptr)
        ? preview_state->getGlobalColorForPen(State::PEN_FOREGROUND)
        : 1;
    // In VIC-II Multicolor character mode, pen 11 masks the foreground color with & 0x07
    // (colors 0..7) so bit 3 acts as the multicolor flag; Hi-Res uses the full 4-bit color.
    const QRgb fg_rgb = Palette::getColor(raw_fg & 0x0F).rgba();
    const QRgb mc_fg_rgb = Palette::getColor(raw_fg & 0x07).rgba();

    const std::array<QRgb, 4> mc_palette { bg_rgb, mc1_rgb, mc2_rgb, mc_fg_rgb };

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
            const uint8_t byte_val = ram_64k[offset];
            if (byte_val != 0x00U) {
                all_zero = false;
            }
            if (byte_val != 0xFFU) {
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
    image.fill(bg_rgb);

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
                    const QRgb pixel_rgb = mc_palette[pen_bits];
                    dest[pair_index * 2U] = pixel_rgb;
                    dest[pair_index * 2U + 1U] = pixel_rgb;
                }
            } else {
                for (unsigned int bit = 0U; bit < 8U; ++bit) {
                    const bool is_set = ((static_cast<unsigned int>(row_byte) >> (7U - bit)) & 0x01U) != 0U;
                    dest[bit] = is_set ? fg_rgb : bg_rgb;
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

// Renders a compact mini-icon for the first non-empty hardware sprite inside a discovered bank.
[[nodiscard]] QIcon RenderSpriteBankMiniIcon(
    const uint8_t* ram_64k,
    const vchar64::vice::SpriteBankDiscovery& discovery,
    const vchar64::vice::ActiveVicSummary& active_vic)
{
    if (ram_64k == nullptr || discovery.spriteCount <= 0) {
        return QIcon();
    }

    const int probe_limit = std::min(discovery.spriteCount, 16);
    int chosen_slot = 0;
    for (int slot = 0; slot < probe_limit; ++slot) {
        const uint32_t slot_addr = static_cast<uint32_t>(discovery.startAddress)
            + static_cast<uint32_t>(slot) * 64U;
        if (slot_addr + 63U > 65536U) {
            break;
        }
        bool any_non_zero = false;
        for (size_t byte_index = 0U; byte_index < 63U; ++byte_index) {
            if (ram_64k[static_cast<size_t>(slot_addr) + byte_index] != 0U) {
                any_non_zero = true;
                break;
            }
        }
        if (any_non_zero) {
            chosen_slot = slot;
            break;
        }
    }

    const uint32_t chosen_addr = static_cast<uint32_t>(discovery.startAddress)
        + static_cast<uint32_t>(chosen_slot) * 64U;
    if (chosen_addr + 63U > 65536U) {
        return QIcon();
    }

    const uint8_t bg_color_index = static_cast<uint8_t>(active_vic.vicBgColors[0] & 0x0FU);
    vchar64::SpriteBank mini_bank;
    mini_bank.multicolor0 = active_vic.spriteMulticolors[0];
    mini_bank.multicolor1 = active_vic.spriteMulticolors[1];
    vchar64::HardwareSprite sprite;
    // Avoid white-on-white thumbnails when the snapshot background ($D021) is White (1).
    sprite.color = (bg_color_index == 1U) ? 0U : 1U;
    sprite.multicolor = false;
    std::copy_n(ram_64k + static_cast<size_t>(chosen_addr), sprite.pixels.size(), sprite.pixels.begin());
    mini_bank.sprites.push_back(sprite);

    const QImage rendered = vchar64::RenderSpriteImage(mini_bank, 0, false);
    QPixmap pixmap(kSpriteThumbWidthPx, kSpriteThumbHeightPx);
    pixmap.fill(Palette::getColor(static_cast<int>(bg_color_index)));

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    const int offset_x = (kSpriteThumbWidthPx - rendered.width()) / 2;
    const int offset_y = (kSpriteThumbHeightPx - rendered.height()) / 2;
    painter.drawImage(offset_x, offset_y, rendered);
    painter.setPen(QColor(110, 120, 136, 180));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(0, 0, kSpriteThumbWidthPx - 1, kSpriteThumbHeightPx - 1);
    painter.end();
    return QIcon(pixmap);
}

// Collects ordered palette swatch color indices from a 6502 VIC-II cluster ($D021..$D026).
[[nodiscard]] std::vector<uint8_t> ClusterSwatchColors(const vchar64::vice::VicRegisterCluster& cluster)
{
    std::vector<uint8_t> colors;
    colors.reserve(6U);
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
    if (cluster.d025.has_value()) {
        colors.push_back(*cluster.d025);
    }
    if (cluster.d026.has_value()) {
        colors.push_back(*cluster.d026);
    }
    return colors;
}

// Formats a concise 1-line summary for one 6502 VIC-II register cluster card.
[[nodiscard]] QString FormatPaletteClusterLabel(
    const vchar64::vice::VicRegisterCluster& cluster,
    uint8_t fallback_vic_bank)
{
    QStringList parts;
    if (cluster.hasBgPalette()) {
        QStringList bg_vals;
        if (cluster.d021.has_value()) {
            bg_vals.append(QString::number(*cluster.d021));
        }
        if (cluster.d022.has_value()) {
            bg_vals.append(QString::number(*cluster.d022));
        }
        if (cluster.d023.has_value()) {
            bg_vals.append(QString::number(*cluster.d023));
        }
        if (cluster.d024.has_value()) {
            bg_vals.append(QString::number(*cluster.d024));
        }
        parts.append(ViceDiscoverySidebar::tr("BG %1").arg(bg_vals.join(QLatin1Char(','))));
    }
    if (cluster.hasSpriteMulticolors()) {
        QStringList sp_vals;
        if (cluster.d025.has_value()) {
            sp_vals.append(QString::number(*cluster.d025));
        }
        if (cluster.d026.has_value()) {
            sp_vals.append(QString::number(*cluster.d026));
        }
        parts.append(ViceDiscoverySidebar::tr("SP %1").arg(sp_vals.join(QLatin1Char(','))));
    }
    if (parts.isEmpty() && cluster.d018.has_value()) {
        const std::optional<uint16_t> cs_addr = cluster.resolvedCharsetAddress(fallback_vic_bank);
        if (cs_addr.has_value()) {
            parts.append(QStringLiteral("$D018=%1 (CS %2)")
                    .arg(FormatHex2(*cluster.d018), FormatHex4(*cs_addr)));
        } else {
            parts.append(QStringLiteral("$D018=%1").arg(FormatHex2(*cluster.d018)));
        }
    }
    return QStringLiteral("%1 — %2").arg(FormatHex4(cluster.codeAddress), parts.join(QStringLiteral(" · ")));
}

// Formats a detailed tooltip listing every register written in a 6502 VIC-II cluster.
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
    if (cluster.d025.has_value()) {
        lines.append(QStringLiteral("$D025 (SP MC0): %1").arg(*cluster.d025));
    }
    if (cluster.d026.has_value()) {
        lines.append(QStringLiteral("$D026 (SP MC1): %1").arg(*cluster.d026));
    }
    if (cluster.d018.has_value()) {
        const std::optional<uint16_t> cs_addr = cluster.resolvedCharsetAddress(fallback_vic_bank);
        const std::optional<uint16_t> sr_addr = cluster.resolvedScreenAddress(fallback_vic_bank);
        lines.append(QStringLiteral("$D018=%1 (CS %2, SR %3)")
                .arg(
                    FormatHex2(*cluster.d018),
                    cs_addr.has_value() ? FormatHex4(*cs_addr) : QStringLiteral("?"),
                    sr_addr.has_value() ? FormatHex4(*sr_addr) : QStringLiteral("?")));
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
        if (cluster.hasBgPalette() || cluster.hasSpriteMulticolors() || cluster.d018.has_value()) {
            _paletteClusters.push_back(cluster);
        }
    }

    _mapDiscoveries = analysis.mapDiscoveries;
    _isPassAMapList = true;
    _spriteBanks = analysis.spriteBanks;
    _scanning = false;
    _scanningMessage.clear();

    rebuildActiveVicCard();
    rebuildCharsetList();
    rebuildPaletteList();
    rebuildMapList();
    rebuildSpriteBankList();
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
            const QImage thumb = vchar64::RenderViceMapCandidateThumbnail(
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
            if (!thumb.isNull()) {
                QPainter painter(&padded);
                painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
                const int offset_x = (kMapThumbWidthPx - thumb.width()) / 2;
                const int offset_y = (kMapThumbHeightPx - thumb.height()) / 2;
                painter.drawImage(offset_x, offset_y, thumb);
                painter.end();
            }

            QListWidgetItem* const item = _mapCandidateListWidget->item(row);
            if (item != nullptr) {
                item->setIcon(QIcon(padded));
            }
        }
    }

    // 5. Refresh Sprite Bank mini-icons.
    if (ram_64k != nullptr && _spriteBankListWidget != nullptr) {
        const int count = std::min(_spriteBankListWidget->count(), static_cast<int>(_spriteBanks.size()));
        for (int row = 0; row < count; ++row) {
            QListWidgetItem* const item = _spriteBankListWidget->item(row);
            if (item != nullptr) {
                item->setIcon(RenderSpriteBankMiniIcon(
                    ram_64k,
                    _spriteBanks[static_cast<size_t>(row)],
                    _activeVic));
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
    _spriteBanks.clear();
    _scanning = false;
    _scanningMessage.clear();
    _isPassAMapList = true;
    _cropCandidateIndex = -1;

    rebuildActiveVicCard();
    rebuildCharsetList();
    rebuildPaletteList();
    rebuildMapList();
    rebuildSpriteBankList();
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
    }
}

bool ViceDiscoverySidebar::canUndoAutoApply() const noexcept
{
    return (_undoAutoApplyButton != nullptr) && _undoAutoApplyButton->isEnabled();
}

void ViceDiscoverySidebar::setSpritesOnlyMode(bool sprites_only)
{
    if (_spritesOnlyMode == sprites_only) {
        return;
    }
    _spritesOnlyMode = sprites_only;
    rebuildActiveVicCard();
    updateSectionVisibility();
    updateStatusSummary();
}

bool ViceDiscoverySidebar::isSpritesOnlyMode() const noexcept
{
    return _spritesOnlyMode;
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

const std::vector<vchar64::vice::SpriteBankDiscovery>& ViceDiscoverySidebar::spriteBankDiscoveries() const noexcept
{
    return _spriteBanks;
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

void ViceDiscoverySidebar::onSpriteBankItemActivated(QListWidgetItem* item)
{
    if (item == nullptr) {
        return;
    }
    const int row = item->data(Qt::UserRole).toInt();
    if (row >= 0 && static_cast<size_t>(row) < _spriteBanks.size()) {
        emit spriteBankDiscoveryActivated(_spriteBanks[static_cast<size_t>(row)]);
    }
}

void ViceDiscoverySidebar::buildUi()
{
    auto* const root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(6, 6, 6, 6);
    root_layout->setSpacing(6);

    // Header row: title + status indicator + Undo Last Auto-Apply action.
    auto* const title_label = new QLabel(tr("Smart Discovery"), this);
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
    root_layout->addWidget(_statusLabel);

    _undoAutoApplyButton = new QPushButton(tr("Undo Last Auto-Apply"), this);
    _undoAutoApplyButton->setObjectName(QStringLiteral("undoAutoApplyButton"));
    _undoAutoApplyButton->setEnabled(false);
    _undoAutoApplyButton->setToolTip(tr("Revert the previous 1-click Smart Discovery change"));
    connect(_undoAutoApplyButton, &QPushButton::clicked, this, &ViceDiscoverySidebar::undoAutoApplyRequested);
    root_layout->addWidget(_undoAutoApplyButton);

    // Scrollable container hosting all 5 grouped discovery sections.
    _scrollArea = new QScrollArea(this);
    _scrollArea->setWidgetResizable(true);
    _scrollArea->setFrameShape(QFrame::NoFrame);
    _scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto* const scroll_body = new QWidget(_scrollArea);
    auto* const body_layout = new QVBoxLayout(scroll_body);
    body_layout->setContentsMargins(0, 2, 2, 4);
    body_layout->setSpacing(10);

    // Section 1: Active VIC-II (Pinned).
    _activeVicSection = new QWidget(scroll_body);
    auto* const active_vic_layout = new QVBoxLayout(_activeVicSection);
    active_vic_layout->setContentsMargins(0, 0, 0, 0);
    active_vic_layout->setSpacing(4);
    active_vic_layout->addWidget(MakeSectionHeader(tr("Active VIC-II (Pinned)"), _activeVicSection));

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

    // Section 3: 6502 In-Game Palettes.
    _palettesSection = new QWidget(scroll_body);
    auto* const palettes_layout = new QVBoxLayout(_palettesSection);
    palettes_layout->setContentsMargins(0, 0, 0, 0);
    palettes_layout->setSpacing(4);
    _palettesHeaderLabel = MakeSectionHeader(tr("6502 In-Game Palettes"), _palettesSection);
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

    // Section 4: World Maps (canonical "mapCandidateListWidget" + 1-click Crop chip + Pass-A hint).
    _mapsSection = new QWidget(scroll_body);
    auto* const maps_layout = new QVBoxLayout(_mapsSection);
    maps_layout->setContentsMargins(0, 0, 0, 0);
    maps_layout->setSpacing(4);
    _mapsHeaderLabel = MakeSectionHeader(tr("World Maps"), _mapsSection);
    maps_layout->addWidget(_mapsHeaderLabel);

    _passAMapHintLabel = new QLabel(
        tr("Pass-A preview uses 1x1 chars. Configure a Tile Table in Tab 2 to decode multi-char maps."),
        _mapsSection);
    _passAMapHintLabel->setObjectName(QStringLiteral("passAMapHintLabel"));
    _passAMapHintLabel->setWordWrap(true);
    QFont hint_font = _passAMapHintLabel->font();
    hint_font.setPointSize(std::max(8, hint_font.pointSize() - 1));
    _passAMapHintLabel->setFont(hint_font);
    _passAMapHintLabel->setVisible(false);
    maps_layout->addWidget(_passAMapHintLabel);

    _mapCandidateListWidget = new QListWidget(_mapsSection);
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
    maps_layout->addWidget(_mapCandidateListWidget);

    _duplicateHalfCropButton = new QPushButton(_mapsSection);
    _duplicateHalfCropButton->setObjectName(QStringLiteral("duplicateHalfCropButton"));
    _duplicateHalfCropButton->setVisible(false);
    connect(
        _duplicateHalfCropButton,
        &QPushButton::clicked,
        this,
        &ViceDiscoverySidebar::onDuplicateHalfCropClicked);
    maps_layout->addWidget(_duplicateHalfCropButton);
    body_layout->addWidget(_mapsSection);

    // Section 5: Sprite Banks.
    _spriteBanksSection = new QWidget(scroll_body);
    auto* const sprites_layout = new QVBoxLayout(_spriteBanksSection);
    sprites_layout->setContentsMargins(0, 0, 0, 0);
    sprites_layout->setSpacing(4);
    _spriteBanksHeaderLabel = MakeSectionHeader(tr("Sprite Banks"), _spriteBanksSection);
    sprites_layout->addWidget(_spriteBanksHeaderLabel);

    _spriteBankListWidget = new QListWidget(_spriteBanksSection);
    _spriteBankListWidget->setObjectName(QStringLiteral("spriteBankDiscoveryListWidget"));
    _spriteBankListWidget->setIconSize(QSize(kSpriteThumbWidthPx, kSpriteThumbHeightPx));
    _spriteBankListWidget->setMovement(QListView::Static);
    _spriteBankListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    _spriteBankListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _spriteBankListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _spriteBankListWidget->setTextElideMode(Qt::ElideRight);
    connect(_spriteBankListWidget, &QListWidget::itemActivated, this, &ViceDiscoverySidebar::onSpriteBankItemActivated);
    if (ShouldConnectItemClicked(_spriteBankListWidget)) {
        connect(_spriteBankListWidget, &QListWidget::itemClicked, this, &ViceDiscoverySidebar::onSpriteBankItemActivated);
    }
    sprites_layout->addWidget(_spriteBankListWidget);
    body_layout->addWidget(_spriteBanksSection);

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
    if (_spritesOnlyMode) {
        _activeVicButton->setText(
            tr("Active VIC Sprites\n$D015=%1 (%2 enabled)")
                .arg(FormatHex2(_activeVic.activeSpriteMask))
                .arg(_activeVic.activeSpriteCount));
        const std::vector<uint8_t> sp_colors {
            _activeVic.spriteMulticolors[0],
            _activeVic.spriteMulticolors[1],
        };
        _activeVicButton->setIcon(RenderSwatchStripIcon(sp_colors));
        _activeVicButton->setIconSize(QSize(30, kSwatchChipSizePx + 2));
        _activeVicButton->setToolTip(tr("Click to inspect active VIC-II hardware sprites"));
        return;
    }

    const QString bank_suffix = _isC128
        ? tr(" · C128 B%1").arg(_ramBank)
        : QString();
    const QString primary_addr = _activeVic.isBitmapMode
        ? tr("BM %1").arg(FormatHex4(_activeVic.bitmapAddress))
        : tr("CS %1").arg(FormatHex4(_activeVic.charsetAddress));
    _activeVicButton->setText(
        tr("%1 (Bank %2%3)\n%4 · SR %5 · %6 spr")
            .arg(VideoModeShortName(_activeVic.characterMode))
            .arg(_activeVic.vicBank)
            .arg(bank_suffix)
            .arg(primary_addr)
            .arg(FormatHex4(_activeVic.screenRamAddress))
            .arg(_activeVic.activeSpriteCount));

    const std::vector<uint8_t> bg_colors {
        _activeVic.vicBgColors[0],
        _activeVic.vicBgColors[1],
        _activeVic.vicBgColors[2],
        _activeVic.vicBgColors[3],
    };
    _activeVicButton->setIcon(RenderSwatchStripIcon(bg_colors));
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
        tags.append(discovery.multicolorHint ? QStringLiteral("MC?") : QStringLiteral("HR?"));
        if (discovery.referencedBy6502) {
            tags.append(tr("6502 ref"));
        }

        const QString label = QStringLiteral("%1  [%2]")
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
        _palettesHeaderLabel->setText(tr("6502 In-Game Palettes (%1)").arg(_paletteClusters.size()));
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

    if (_mapsHeaderLabel != nullptr) {
        _mapsHeaderLabel->setText(tr("World Maps (%1)").arg(_mapDiscoveries.size()));
    }
    ResizeListToContent(_mapCandidateListWidget, kMapGridHeightPx);
}

void ViceDiscoverySidebar::rebuildSpriteBankList()
{
    if (_spriteBankListWidget == nullptr) {
        return;
    }
    const QSignalBlocker blocker(_spriteBankListWidget);
    _spriteBankListWidget->clear();

    for (size_t index = 0U; index < _spriteBanks.size(); ++index) {
        const vchar64::vice::SpriteBankDiscovery& discovery = _spriteBanks[index];
        const QString label = tr("%1–%2 (%3 spr)")
                                  .arg(FormatHex4(discovery.startAddress), FormatHexEndAddress(discovery.endAddress))
                                  .arg(discovery.spriteCount);
        auto* const item = new QListWidgetItem(label);
        item->setData(Qt::UserRole, static_cast<int>(index));
        item->setSizeHint(QSize(180, kSpriteBankRowHeightPx));
        item->setToolTip(
            tr("Sprite Bank @ %1–%2\n%3 sprite blocks (%4 matched, pad0=%5%)\nClick to jump to Tab 4")
                .arg(FormatHex4(discovery.startAddress), FormatHexEndAddress(discovery.endAddress))
                .arg(discovery.spriteCount)
                .arg(discovery.matchedSlotCount)
                .arg(static_cast<int>(discovery.padZeroRatio * 100.0 + 0.5)));
        _spriteBankListWidget->addItem(item);
    }

    if (_spriteBanksHeaderLabel != nullptr) {
        _spriteBanksHeaderLabel->setText(tr("Sprite Banks (%1)").arg(_spriteBanks.size()));
    }
    ResizeListToContent(_spriteBankListWidget, kSpriteBankRowHeightPx);
}

void ViceDiscoverySidebar::updateDuplicateHalfCropChip()
{
    if (_duplicateHalfCropButton == nullptr) {
        return;
    }
    if (_spritesOnlyMode
        || _cropCandidateIndex < 0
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
    const bool show_hint = !_spritesOnlyMode
        && !_useTileTable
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
        _charsetsSection->setVisible(!_spritesOnlyMode && !_charsets.empty());
    }
    if (_palettesSection != nullptr) {
        _palettesSection->setVisible(!_spritesOnlyMode && !_paletteClusters.empty());
    }
    if (_mapsSection != nullptr) {
        _mapsSection->setVisible(!_spritesOnlyMode && !_mapDiscoveries.empty());
    }
    if (_spriteBanksSection != nullptr) {
        _spriteBanksSection->setVisible(!_spriteBanks.empty());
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
    if (_spritesOnlyMode) {
        _statusLabel->setText(
            tr("Found %1 sprite bank(s) · %2 active VIC sprite(s)")
                .arg(_spriteBanks.size())
                .arg(_activeVic.activeSpriteCount));
        return;
    }
    _statusLabel->setText(
        tr("Found %1 charset(s), %2 palette(s), %3 map(s), %4 sprite bank(s)")
            .arg(_charsets.size())
            .arg(_paletteClusters.size())
            .arg(_mapDiscoveries.size())
            .arg(_spriteBanks.size()));
}
