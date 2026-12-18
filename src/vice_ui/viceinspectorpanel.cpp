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

#include "vice_ui/viceinspectorpanel.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QAbstractItemView>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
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
#include <QRadioButton>
#include <QRect>
#include <QRgb>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <QtGlobal>

#include "colorrectwidget.h"
#include "palette.h"
#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice/vicesnapshot.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/viceuicommon.h"
#include "vice_ui/viceviewporttoolbar.h"

namespace {

using ::vchar64::vice::ui::AlignAddressDown;
using ::vchar64::vice::ui::FormatHex2;
using ::vchar64::vice::ui::FormatHex4;
using ::vchar64::vice::ui::MakeHexSpinBox;
using ::vchar64::vice::ui::MakeSwatchWidget;

constexpr int kInspectorMinWidthPx = 300;
constexpr int kInspectorPreferredWidthPx = 344;
constexpr int kMaxCharsetOffset = 0xF800;
constexpr int kMaxScreenRamOffset = 0xFC00;
constexpr int kMaxUiTileDimension = 16;
constexpr int kMaxUiMapDimension = 1024;

constexpr int kCharsetThumbPx = 40;
constexpr int kTilesetThumbW = 56;
constexpr int kTilesetThumbH = 28;
constexpr int kMapThumbW = 144;
constexpr int kMapThumbH = 80;
constexpr int kBitmapThumbW = 80;
constexpr int kBitmapThumbH = 50;
constexpr int kSwatchChipPx = 12;
constexpr int kSwatchGapPx = 2;

// Combo-box indices for `_formulaicPatternCombo`.
enum class FormulaicPatternIndex : int {
    kLinear = 0,
    kInterleaved = 1,
    kSheet = 2,
};

// Inclusive `[min_stride, max_stride]` bounds for `_tileInterleavedSpin`.
struct FormulaicStrideRange {
    int min_stride = 1;
    int max_stride = 1;
};

// Maps a `_formulaicPatternCombo` index to `FormulaicPatternIndex`.
[[nodiscard]] constexpr FormulaicPatternIndex FormulaicPatternFromComboIndex(int combo_index) noexcept
{
    switch (combo_index) {
    case static_cast<int>(FormulaicPatternIndex::kInterleaved):
        return FormulaicPatternIndex::kInterleaved;
    case static_cast<int>(FormulaicPatternIndex::kSheet):
        return FormulaicPatternIndex::kSheet;
    case static_cast<int>(FormulaicPatternIndex::kLinear):
    default:
        return FormulaicPatternIndex::kLinear;
    }
}

// Maps a `FormulaicPatternIndex` to its corresponding `State::TileLayoutMode`.
[[nodiscard]] constexpr State::TileLayoutMode FormulaicLayoutModeForPattern(
    FormulaicPatternIndex pattern_index) noexcept
{
    return (pattern_index == FormulaicPatternIndex::kSheet)
        ? State::TILE_LAYOUT_FORMULA_SHEET
        : State::TILE_LAYOUT_FORMULA;
}

// Computes the valid inclusive `[min_stride, max_stride]` range for
// `_tileInterleavedSpin` given `tile_size`, `character_mode`, and `pattern_index`.
[[nodiscard]] FormulaicStrideRange ResolveFormulaicStrideRange(
    QSize tile_size,
    uint8_t character_mode,
    FormulaicPatternIndex pattern_index) noexcept
{
    const int raw_max_stride = vchar64::vice::FormulaicMaxInterleaved(
        tile_size,
        character_mode,
        FormulaicLayoutModeForPattern(pattern_index));
    int min_stride = 1;
    if (pattern_index == FormulaicPatternIndex::kSheet) {
        min_stride = std::max(1, tile_size.width());
    } else if (pattern_index == FormulaicPatternIndex::kInterleaved) {
        min_stride = std::min(2, raw_max_stride);
    }
    return FormulaicStrideRange { min_stride, std::max(min_stride, raw_max_stride) };
}

// Updates an expandable Advanced drawer button arrow/checked state and drawer visibility.
void UpdateAdvancedDrawerUi(
    QToolButton* toggle_button,
    QWidget* drawer,
    bool expanded)
{
    if (toggle_button != nullptr) {
        const QSignalBlocker blocker(toggle_button);
        toggle_button->setChecked(expanded);
        toggle_button->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    }
    if (drawer != nullptr) {
        drawer->setVisible(expanded);
    }
}

// Builds a bold uppercase-style section header label.
[[nodiscard]] QLabel* MakeSectionHeader(const QString& title, QWidget* parent)
{
    auto* const label = new QLabel(title, parent);
    QFont font = label->font();
    font.setBold(true);
    font.setPointSize(std::max(8, font.pointSize() - 1));
    label->setFont(font);
    return label;
}

// Builds a subtle horizontal separator line.
[[nodiscard]] QFrame* MakeHorizontalDivider(QWidget* parent)
{
    auto* const line = new QFrame(parent);
    line->setFrameShape(QFrame::HLine);
    line->setFrameShadow(QFrame::Sunken);
    return line;
}

// Builds a compact native push button without CSS overrides so QMacStyle
// preserves native macOS Aqua button rendering.
[[nodiscard]] QPushButton* MakeCompactPushButton(
    const QString& text,
    QWidget* parent,
    const QString& object_name = QString())
{
    auto* const button = new QPushButton(text, parent);
    if (!object_name.isEmpty()) {
        button->setObjectName(object_name);
    }
    button->setAutoDefault(false);
    button->setAttribute(Qt::WA_MacSmallSize);
    button->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    return button;
}

// Builds a compact native step button (`<` / `>`) for address spinboxes.
[[nodiscard]] QToolButton* MakeStepToolButton(
    const QString& text,
    QWidget* parent,
    const QString& object_name = QString())
{
    auto* const button = new QToolButton(parent);
    if (!object_name.isEmpty()) {
        button->setObjectName(object_name);
    }
    button->setText(text);
    button->setAutoRaise(true);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setAttribute(Qt::WA_MacSmallSize);
    return button;
}

// Sizes a compact QListWidget cleanly to its items up to `max_height_px` so the
// outer QScrollArea handles vertical scrolling without nested scrollbars.
void FitListHeight(QListWidget* list_widget, int row_height_px, int max_height_px)
{
    if (list_widget == nullptr) {
        return;
    }
    const int count = list_widget->count();
    if (count <= 0) {
        list_widget->setFixedHeight(0);
        return;
    }
    const int frame = list_widget->frameWidth() * 2;
    const int ideal = count * row_height_px + frame + 4;
    list_widget->setFixedHeight(std::min(ideal, max_height_px));
}

// Maps combo index to ViceTileLayout.
[[nodiscard]] constexpr vchar64::vice::ViceTileLayout TileLayoutForComboIndex(int combo_index) noexcept
{
    switch (combo_index) {
    case 1:
        return vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY;
    case 2:
        return vchar64::vice::ViceTileLayout::kInterleavedColMajor;
    case 3:
        return vchar64::vice::ViceTileLayout::kPlanarRowMajor;
    default:
        return vchar64::vice::ViceTileLayout::kInterleavedRowMajor;
    }
}

// Maps combo index to ViceMapLayout.
[[nodiscard]] constexpr vchar64::vice::ViceMapLayout MapLayoutForComboIndex(int combo_index) noexcept
{
    switch (combo_index) {
    case 1:
        return vchar64::vice::ViceMapLayout::kRowMajorFlipY;
    case 2:
        return vchar64::vice::ViceMapLayout::kColumnMajor;
    default:
        return vchar64::vice::ViceMapLayout::kRowMajor;
    }
}

// Returns a short display label for a ViceTileLayout.
[[nodiscard]] QString TileLayoutShortName(vchar64::vice::ViceTileLayout layout)
{
    switch (layout) {
    case vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY:
        return ViceInspectorPanel::tr("Flip-Y");
    case vchar64::vice::ViceTileLayout::kInterleavedColMajor:
        return ViceInspectorPanel::tr("Col-Major");
    case vchar64::vice::ViceTileLayout::kPlanarRowMajor:
        return ViceInspectorPanel::tr("Planar");
    case vchar64::vice::ViceTileLayout::kInterleavedRowMajor:
    default:
        return ViceInspectorPanel::tr("Row-Major");
    }
}

// Returns a short display label for a ViceMapLayout.
[[nodiscard]] QString MapLayoutShortName(vchar64::vice::ViceMapLayout layout)
{
    switch (layout) {
    case vchar64::vice::ViceMapLayout::kRowMajorFlipY:
        return ViceInspectorPanel::tr("Flip-Y");
    case vchar64::vice::ViceMapLayout::kColumnMajor:
        return ViceInspectorPanel::tr("Col-Major");
    case vchar64::vice::ViceMapLayout::kRowMajor:
    default:
        return ViceInspectorPanel::tr("Row-Major");
    }
}

// Resets a step combo, address spinbox, and slider back to VIC-II alignment.
void ResetStepToAligned(QComboBox* step_combo, QSpinBox* spin, QSlider* slider, int aligned_step)
{
    const QSignalBlocker blocker(step_combo);
    step_combo->setCurrentIndex(0);
    spin->setSingleStep(aligned_step);
    slider->setSingleStep(aligned_step);
    slider->setPageStep(aligned_step);
}

// Resolves a 4-color C64 palette array from preview state or active VIC summary.
[[nodiscard]] std::array<QRgb, 4> ResolveMiniPalette(
    const State* preview_state,
    const vchar64::vice::ActiveVicSummary& active_vic,
    bool is_multicolor) noexcept
{
    const QRgb bg = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_BACKGROUND)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[0] & 0x0FU)).rgba();
    const QRgb mc1 = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_MULTICOLOR1)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[1] & 0x0FU)).rgba();
    const QRgb mc2 = (preview_state != nullptr)
        ? Palette::getColor(preview_state->getGlobalColorForPen(State::PEN_MULTICOLOR2)).rgba()
        : Palette::getColor(static_cast<int>(active_vic.vicBgColors[2] & 0x0FU)).rgba();
    const int raw_fg = (preview_state != nullptr)
        ? preview_state->getGlobalColorForPen(State::PEN_FOREGROUND)
        : 1;
    const QRgb fg = Palette::getColor(is_multicolor ? (raw_fg & 0x07) : (raw_fg & 0x0F)).rgba();
    return { bg, mc1, mc2, fg };
}

// Renders a 40x40 thumbnail of the first 16 non-empty glyphs of a 2 KiB charset.
[[nodiscard]] QIcon RenderCharsetThumb(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    bool multicolor_hint,
    const State* preview_state,
    const vchar64::vice::ActiveVicSummary& active_vic)
{
    if (ram_64k == nullptr) {
        return QIcon();
    }
    const std::array<QRgb, 4> palette = ResolveMiniPalette(preview_state, active_vic, multicolor_hint);

    std::array<int, 16> glyphs { };
    std::array<bool, 256> used { };
    int count = 0;
    for (int ch = 0; ch < 256 && count < 16; ++ch) {
        bool all_zero = true;
        bool all_ff = true;
        for (int row = 0; row < 8; ++row) {
            const uint8_t row_byte = ram_64k[(static_cast<size_t>(charset_address) + static_cast<size_t>(ch) * 8U + static_cast<size_t>(row)) & 0xFFFFU];
            if (row_byte != 0x00U) {
                all_zero = false;
            }
            if (row_byte != 0xFFU) {
                all_ff = false;
            }
        }
        if (!all_zero && !all_ff) {
            glyphs[static_cast<size_t>(count++)] = ch;
            used[static_cast<size_t>(ch)] = true;
        }
    }
    for (int ch = 0; ch < 256 && count < 16; ++ch) {
        if (!used[static_cast<size_t>(ch)]) {
            glyphs[static_cast<size_t>(count++)] = ch;
        }
    }

    QImage image(32, 32, QImage::Format_ARGB32);
    image.fill(palette[0]);
    for (int slot = 0; slot < 16; ++slot) {
        const int glyph_index = glyphs[static_cast<size_t>(slot)];
        const int tile_x = (slot % 4) * 8;
        const int tile_y = (slot / 4) * 8;
        for (int row = 0; row < 8; ++row) {
            const uint8_t row_byte = ram_64k[(static_cast<size_t>(charset_address) + static_cast<size_t>(glyph_index) * 8U + static_cast<size_t>(row)) & 0xFFFFU];
            QRgb* const dst = static_cast<QRgb*>(static_cast<void*>(image.scanLine(tile_y + row))) + tile_x;
            if (multicolor_hint) {
                for (unsigned int pair_index = 0U; pair_index < 4U; ++pair_index) {
                    const QRgb pixel_color = palette[(static_cast<unsigned int>(row_byte) >> (6U - pair_index * 2U)) & 0x03U];
                    dst[pair_index * 2U] = pixel_color;
                    dst[pair_index * 2U + 1U] = pixel_color;
                }
            } else {
                for (unsigned int bit = 0U; bit < 8U; ++bit) {
                    dst[bit] = (((static_cast<unsigned int>(row_byte) >> (7U - bit)) & 0x01U) != 0U) ? palette[3] : palette[0];
                }
            }
        }
    }

    QPixmap pixmap = QPixmap::fromImage(image.scaled(kCharsetThumbPx, kCharsetThumbPx, Qt::IgnoreAspectRatio, Qt::FastTransformation));
    QPainter painter(&pixmap);
    painter.setPen(QColor(115, 125, 140, 180));
    painter.drawRect(0, 0, pixmap.width() - 1, pixmap.height() - 1);
    painter.end();
    return QIcon(pixmap);
}

// Renders a horizontal strip of C64 palette swatches.
[[nodiscard]] QIcon RenderSwatchStripIcon(const std::vector<uint8_t>& colors)
{
    if (colors.empty()) {
        return QIcon();
    }
    const int swatch_count = static_cast<int>(colors.size());
    const int strip_width = swatch_count * kSwatchChipPx + (swatch_count - 1) * kSwatchGapPx + 2;
    const int strip_height = kSwatchChipPx + 2;
    QPixmap pixmap(strip_width, strip_height);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    for (int i = 0; i < swatch_count; ++i) {
        const int x = 1 + i * (kSwatchChipPx + kSwatchGapPx);
        painter.fillRect(QRect(x, 1, kSwatchChipPx, kSwatchChipPx), Palette::getColor(static_cast<int>(colors[static_cast<size_t>(i)] & 0x0FU)));
        painter.setPen(QColor(22, 24, 28, 220));
        painter.drawRect(QRect(x, 1, kSwatchChipPx - 1, kSwatchChipPx - 1));
    }
    painter.end();
    return QIcon(pixmap);
}

// Renders a 56x28 thumbnail showing the first 2 decoded tiles of a TilesetDiscovery.
[[nodiscard]] QIcon RenderTilesetThumb(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& discovery,
    const State* preview_state,
    const vchar64::vice::ActiveVicSummary& active_vic,
    uint8_t character_mode)
{
    if (ram_64k == nullptr) {
        return QIcon();
    }
    const int tile_width = std::clamp(discovery.tileSize.width(), 1, 16);
    const int tile_height = std::clamp(discovery.tileSize.height(), 1, 16);
    const int tile_area = tile_width * tile_height;
    const int count = std::max(1, discovery.tileCount);
    const bool is_multicolor = (character_mode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
    const int formulaic_char_budget = vchar64::vice::FormulaicCharBudget(character_mode);
    const std::array<QRgb, 4> palette = ResolveMiniPalette(preview_state, active_vic, is_multicolor);

    const int tiles_to_draw = std::min(count, 2);
    QImage strip(kTilesetThumbW, kTilesetThumbH, QImage::Format_ARGB32);
    strip.fill(palette[0]);

    const int slot_width = kTilesetThumbW / 2;
    QPainter strip_painter(&strip);

    for (int tile_index = 0; tile_index < tiles_to_draw; ++tile_index) {
        QImage tile_image(tile_width * 8, tile_height * 8, QImage::Format_ARGB32);
        tile_image.fill(palette[0]);
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                uint8_t ch = 0U;
                if (discovery.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
                    const State::TileProperties tile_properties {
                        QSize(tile_width, tile_height),
                        discovery.tileInterleaved,
                        discovery.formulaicLayoutMode,
                        0
                    };
                    const int resolved = State::formulaTileCharIndex(
                        tile_properties,
                        tile_index,
                        sub_x,
                        sub_y,
                        formulaic_char_budget);
                    ch = (resolved >= 0) ? static_cast<uint8_t>(resolved & 0xFF) : uint8_t { 0U };
                } else if (discovery.sourceKind == vchar64::vice::TilesetSourceKind::kLiveScreenBlocks
                    && static_cast<size_t>((tile_index + 1) * tile_area) <= discovery.extractedTileTable.size()) {
                    ch = static_cast<uint8_t>(discovery.extractedTileTable[static_cast<size_t>(tile_index * tile_area + sub_y * tile_width + sub_x)] & 0xFFU);
                } else {
                    int char_offset = 0;
                    switch (discovery.layout) {
                    case vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY:
                        char_offset = tile_index * tile_area + (tile_height - 1 - sub_y) * tile_width + sub_x;
                        break;
                    case vchar64::vice::ViceTileLayout::kInterleavedColMajor:
                        char_offset = tile_index * tile_area + sub_x * tile_height + sub_y;
                        break;
                    case vchar64::vice::ViceTileLayout::kPlanarRowMajor:
                        char_offset = (sub_y * tile_width + sub_x) * count + tile_index;
                        break;
                    case vchar64::vice::ViceTileLayout::kInterleavedRowMajor:
                    default:
                        char_offset = tile_index * tile_area + sub_y * tile_width + sub_x;
                        break;
                    }
                    ch = ram_64k[(static_cast<size_t>(discovery.address) + static_cast<size_t>(char_offset)) & 0xFFFFU];
                }

                for (int row = 0; row < 8; ++row) {
                    const uint8_t row_byte = ram_64k[(static_cast<size_t>(discovery.charsetAddress) + static_cast<size_t>(ch) * 8U + static_cast<size_t>(row)) & 0xFFFFU];
                    QRgb* const dst = static_cast<QRgb*>(static_cast<void*>(tile_image.scanLine(sub_y * 8 + row))) + sub_x * 8;
                    if (is_multicolor) {
                        for (unsigned int pair_index = 0U; pair_index < 4U; ++pair_index) {
                            const QRgb pixel_color = palette[(static_cast<unsigned int>(row_byte) >> (6U - pair_index * 2U)) & 0x03U];
                            dst[pair_index * 2U] = pixel_color;
                            dst[pair_index * 2U + 1U] = pixel_color;
                        }
                    } else {
                        for (unsigned int bit = 0U; bit < 8U; ++bit) {
                            dst[bit] = (((static_cast<unsigned int>(row_byte) >> (7U - bit)) & 0x01U) != 0U) ? palette[3] : palette[0];
                        }
                    }
                }
            }
        }
        const QImage scaled = tile_image.scaled(slot_width - 2, kTilesetThumbH - 2, Qt::KeepAspectRatio, Qt::FastTransformation);
        const int draw_x = tile_index * slot_width + (slot_width - scaled.width()) / 2;
        const int draw_y = (kTilesetThumbH - scaled.height()) / 2;
        strip_painter.drawImage(draw_x, draw_y, scaled);
    }
    strip_painter.setPen(QColor(115, 125, 140, 180));
    strip_painter.drawRect(0, 0, kTilesetThumbW - 1, kTilesetThumbH - 1);
    strip_painter.end();
    return QIcon(QPixmap::fromImage(strip));
}

// Renders an 80x50 downsampled thumbnail of an 8 KiB C64 bitmap slot.
[[nodiscard]] QIcon RenderBitmapThumb(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::BitmapDiscovery& discovery,
    const vchar64::vice::ActiveVicSummary& active_vic)
{
    if (ram_64k == nullptr) {
        return QIcon();
    }
    QImage img(kBitmapThumbW, kBitmapThumbH, QImage::Format_ARGB32);
    const QRgb bg = Palette::getColor(static_cast<int>(active_vic.vicBgColors[0] & 0x0FU)).rgba();
    img.fill(bg);

    for (int cy = 0; cy < 25; ++cy) {
        for (int cx = 0; cx < 40; ++cx) {
            const int cell = cy * 40 + cx;
            const uint8_t screen_byte = ram_64k[(static_cast<size_t>(discovery.screenRamAddress) + static_cast<size_t>(cell)) & 0xFFFFU];
            const QRgb hi_col = Palette::getColor((screen_byte >> 4U) & 0x0FU).rgba();
            const QRgb lo_col = Palette::getColor(screen_byte & 0x0FU).rgba();
            const QRgb cr_col = (color_ram_1024 != nullptr)
                ? Palette::getColor(color_ram_1024[cell] & 0x0FU).rgba()
                : lo_col;

            for (int sub_y = 0; sub_y < 2; ++sub_y) {
                const uint8_t row_byte = ram_64k[(static_cast<size_t>(discovery.address) + static_cast<size_t>(cell) * 8U + static_cast<size_t>(sub_y * 4 + 2)) & 0xFFFFU];
                QRgb* const dst = static_cast<QRgb*>(static_cast<void*>(img.scanLine(cy * 2 + sub_y))) + cx * 2;
                for (int sub_x = 0; sub_x < 2; ++sub_x) {
                    if (discovery.suggestedMulticolor) {
                        const unsigned int pair = (static_cast<unsigned int>(row_byte) >> (6U - static_cast<unsigned int>(sub_x) * 4U)) & 0x03U;
                        dst[sub_x] = (pair == 0U) ? bg : ((pair == 1U) ? hi_col : ((pair == 2U) ? lo_col : cr_col));
                    } else {
                        const bool set = ((static_cast<unsigned int>(row_byte) >> (6U - static_cast<unsigned int>(sub_x) * 4U)) & 0x01U) != 0U;
                        dst[sub_x] = set ? hi_col : lo_col;
                    }
                }
            }
        }
    }

    QPixmap pm = QPixmap::fromImage(img);
    QPainter painter(&pm);
    painter.setPen(QColor(115, 125, 140, 180));
    painter.drawRect(0, 0, pm.width() - 1, pm.height() - 1);
    painter.end();
    return QIcon(pm);
}

} // namespace

ViceInspectorPanel::ViceInspectorPanel(QWidget* parent)
    : QWidget(parent)
{
    setMinimumWidth(kInspectorMinWidthPx);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    buildUi();
    connectSignals();
    setStage(ViceViewportToolbar::StageKind::kCharset);
}

ViceInspectorPanel::~ViceInspectorPanel() = default;

void ViceInspectorPanel::setStage(ViceViewportToolbar::StageKind stage)
{
    _stage = stage;
    if (_stageStack != nullptr) {
        _stageStack->setCurrentIndex(static_cast<int>(stage));
    }
}

void ViceInspectorPanel::syncFromSession(
    vchar64::vice::ViceRipSession& session,
    bool allow_unaligned,
    bool valid_snapshot)
{
    _allowUnaligned = allow_unaligned;
    _validSnapshot = valid_snapshot;

    const vchar64::vice::ViceRipConfig& config = session.config();
    _cachedCharacterMode = config.characterMode;
    if (!valid_snapshot) {
        _hadNonDefaultCharsetAdvanced = false;
        _hadNonDefaultTilesAdvanced = false;
    }

    syncCharsetControls(session);
    syncTilesetControls(config);
    syncMapControls(config);
    syncBitmapControls(session);
}

void ViceInspectorPanel::setActiveVicSummary(
    const vchar64::vice::ActiveVicSummary& summary,
    bool is_c128,
    int ram_bank)
{
    _activeVic = summary;
    _hasActiveVic = true;
    _isC128 = is_c128;
    _ramBank = ram_bank;

    if (_scenes.empty()) {
        vchar64::vice::ViceSceneDiscovery live_placeholder;
        live_placeholder.isLiveVic = true;
        live_placeholder.isBitmap = summary.isBitmapMode;
        live_placeholder.title = summary.isBitmapMode
            ? tr("Live VIC-II Bitmap")
            : (summary.isSeuck ? tr("Live SEUCK Screen") : tr("Live VIC-II Screen"));
        live_placeholder.subtitle = summary.isBitmapMode
            ? tr("BM %1 · SR %2").arg(FormatHex4(summary.bitmapAddress), FormatHex4(summary.screenRamAddress))
            : tr("CS %1 · SR %2").arg(FormatHex4(summary.charsetAddress), FormatHex4(summary.screenRamAddress));
        _scenes.push_back(std::move(live_placeholder));
        rebuildSceneList();
    }
}

void ViceInspectorPanel::setAnalysisResult(const vchar64::vice::ViceAnalysisResult& result)
{
    _activeVic = result.activeVic;
    _hasActiveVic = true;
    _ramBank = result.ramBank;
    _scenes = result.scenes;
    _charsets = result.charsets;
    _paletteClusters = result.vicClusters;
    _tilesets = result.tilesets;
    _mapDiscoveries = result.mapDiscoveries;
    _bitmaps = result.bitmaps;
    _isPassAMapList = true;
    _scanning = false;
    _scanningMessage.clear();
    _scanStatusLabel->clear();
    _scanStatusLabel->setVisible(false);

    rebuildSceneList();
    rebuildCharsetList();
    rebuildPaletteList();
    rebuildTilesetList();
    rebuildMapList();
    rebuildBitmapList();
}

void ViceInspectorPanel::setTilesetDiscoveries(
    const std::vector<vchar64::vice::TilesetDiscovery>& tilesets)
{
    _tilesets = tilesets;
    rebuildTilesetList();
}

void ViceInspectorPanel::setMapDiscoveries(
    const std::vector<vchar64::vice::MapDiscovery>& discoveries,
    bool is_pass_a)
{
    _mapDiscoveries = discoveries;
    _isPassAMapList = is_pass_a;
    rebuildMapList();
}

void ViceInspectorPanel::refreshThumbnails(
    const State* preview_state,
    const vchar64::vice::ViceSnapshot* snapshot,
    int ram_bank,
    vchar64::vice::ViceMapLayout map_layout,
    bool map_16bit_le)
{
    if (snapshot == nullptr) {
        return;
    }
    const uint8_t* const ram_64k = snapshot->ramBankData(ram_bank);
    if (ram_64k == nullptr) {
        return;
    }

    // 1. Charset thumbnails.
    const int charset_count = std::min(_charsetListWidget->count(), static_cast<int>(_charsets.size()));
    for (int i = 0; i < charset_count; ++i) {
        if (QListWidgetItem* const item = _charsetListWidget->item(i)) {
            const vchar64::vice::CharsetDiscovery& charset = _charsets[static_cast<size_t>(i)];
            const bool is_multicolor = charset.isActiveVic
                ? (_activeVic.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR))
                : charset.multicolorHint;
            item->setIcon(RenderCharsetThumb(ram_64k, charset.address, is_multicolor, preview_state, _activeVic));
        }
    }

    // 2. Tileset thumbnails.
    const uint8_t tileset_character_mode = (preview_state != nullptr)
        ? static_cast<uint8_t>(preview_state->characterMode())
        : _activeVic.characterMode;
    const int tileset_count = std::min(_tilesetListWidget->count(), static_cast<int>(_tilesets.size()));
    for (int i = 0; i < tileset_count; ++i) {
        if (QListWidgetItem* const item = _tilesetListWidget->item(i)) {
            item->setIcon(RenderTilesetThumb(
                ram_64k,
                _tilesets[static_cast<size_t>(i)],
                preview_state,
                _activeVic,
                tileset_character_mode));
        }
    }

    // 3. Map thumbnails.
    if (preview_state != nullptr && !_mapDiscoveries.empty()) {
        const vchar64::ViceTileMicroAtlas atlas = vchar64::BuildViceTileMicroAtlas(*preview_state);
        const int map_count = std::min(_mapCandidateListWidget->count(), static_cast<int>(_mapDiscoveries.size()));
        for (int i = 0; i < map_count; ++i) {
            if (QListWidgetItem* const item = _mapCandidateListWidget->item(i)) {
                const vchar64::vice::MapDiscovery& discovery = _mapDiscoveries[static_cast<size_t>(i)];
                const vchar64::vice::ViceMapLayout effective_layout = discovery.layoutInferred ? discovery.suggestedLayout : map_layout;
                // Honor a live match's verified cell width so an 8-bit hit renders
                // cleanly even when the UI 16-bit checkbox is enabled.
                const bool effective_16bit = discovery.matchedLiveScreen ? discovery.is16BitLE : map_16bit_le;
                const QImage thumb = vchar64::RenderViceMapCandidateThumbnail(
                    atlas,
                    ram_64k,
                    discovery.address,
                    discovery.width,
                    discovery.height,
                    effective_layout,
                    effective_16bit,
                    kMapThumbW,
                    kMapThumbH);
                if (!thumb.isNull()) {
                    item->setIcon(QIcon(QPixmap::fromImage(thumb)));
                }
            }
        }
    }

    // 4. Bitmap thumbnails.
    const int bitmap_count = std::min(_bitmapListWidget->count(), static_cast<int>(_bitmaps.size()));
    for (int i = 0; i < bitmap_count; ++i) {
        if (QListWidgetItem* const item = _bitmapListWidget->item(i)) {
            item->setIcon(RenderBitmapThumb(ram_64k, snapshot->colorRam().data(), _bitmaps[static_cast<size_t>(i)], _activeVic));
        }
    }
}

void ViceInspectorPanel::clearAnalysis()
{
    _hasActiveVic = false;
    _isC128 = false;
    _ramBank = 0;
    _scenes.clear();
    _charsets.clear();
    _paletteClusters.clear();
    _tilesets.clear();
    _mapDiscoveries.clear();
    _bitmaps.clear();
    _cropCandidateIndex = -1;
    _scanning = false;
    _scanningMessage.clear();
    _scanStatusLabel->clear();
    _scanStatusLabel->setVisible(false);

    rebuildSceneList();
    rebuildCharsetList();
    rebuildPaletteList();
    rebuildTilesetList();
    rebuildMapList();
    rebuildBitmapList();
}

void ViceInspectorPanel::setScanning(bool scanning, const QString& message)
{
    _scanning = scanning;
    _scanningMessage = message;
    if (scanning) {
        _scanStatusLabel->setText(message.isEmpty() ? tr("Scanning...") : message);
        _scanStatusLabel->setVisible(true);
    } else {
        _scanStatusLabel->clear();
        _scanStatusLabel->setVisible(false);
    }
}

bool ViceInspectorPanel::isScanning() const noexcept
{
    return _scanning;
}

void ViceInspectorPanel::setCanUndoAutoApply(bool enabled)
{
    if (_undoAutoApplyBtn != nullptr) {
        _undoAutoApplyBtn->setEnabled(enabled);
        _undoAutoApplyBtn->setVisible(enabled);
    }
}

bool ViceInspectorPanel::canUndoAutoApply() const noexcept
{
    return (_undoAutoApplyBtn != nullptr) && _undoAutoApplyBtn->isEnabled();
}

int ViceInspectorPanel::rememberedCharsetStep() const noexcept
{
    return (_charsetAddrSpin != nullptr) ? std::max(1, _charsetAddrSpin->singleStep()) : 2048;
}

int ViceInspectorPanel::rememberedScreenStep() const noexcept
{
    return (_screenAddrSpin != nullptr) ? std::max(1, _screenAddrSpin->singleStep()) : 1024;
}

int ViceInspectorPanel::rememberedTileTableAddress() const noexcept
{
    return (_tileTableAddrSpin != nullptr) ? _tileTableAddrSpin->value() : 0x3000;
}

QSize ViceInspectorPanel::rememberedTileSize() const noexcept
{
    const int width = (_tileWidthSpin != nullptr) ? _tileWidthSpin->value() : 2;
    const int height = (_tileHeightSpin != nullptr) ? _tileHeightSpin->value() : 2;
    return QSize(width, height);
}

int ViceInspectorPanel::rememberedTileCount() const noexcept
{
    return (_tileCountSpin != nullptr) ? _tileCountSpin->value() : 64;
}

vchar64::vice::ViceTileLayout ViceInspectorPanel::rememberedTileLayout() const noexcept
{
    return (_tileLayoutCombo != nullptr)
        ? TileLayoutForComboIndex(_tileLayoutCombo->currentIndex())
        : vchar64::vice::ViceTileLayout::kInterleavedRowMajor;
}

State::TileLayoutMode ViceInspectorPanel::rememberedFormulaicLayoutMode() const noexcept
{
    if (_formulaicPatternCombo == nullptr) {
        return State::TILE_LAYOUT_FORMULA;
    }
    return FormulaicLayoutModeForPattern(
        FormulaicPatternFromComboIndex(_formulaicPatternCombo->currentIndex()));
}

int ViceInspectorPanel::rememberedTileInterleaved() const noexcept
{
    if (_formulaicPatternCombo != nullptr
        && FormulaicPatternFromComboIndex(_formulaicPatternCombo->currentIndex()) == FormulaicPatternIndex::kLinear) {
        return 1;
    }
    return (_tileInterleavedSpin != nullptr) ? _tileInterleavedSpin->value() : 1;
}

int ViceInspectorPanel::rememberedCustomMapAddress() const noexcept
{
    return (_mapAddrSpin != nullptr) ? _mapAddrSpin->value() : 0xE000;
}

QSize ViceInspectorPanel::rememberedCustomMapSize() const noexcept
{
    const int w = (_mapWidthSpin != nullptr) ? _mapWidthSpin->value() : 16;
    const int h = (_mapHeightSpin != nullptr) ? _mapHeightSpin->value() : 25;
    return QSize(w, h);
}

vchar64::vice::ViceMapLayout ViceInspectorPanel::rememberedMapLayout() const noexcept
{
    return (_mapLayoutCombo != nullptr)
        ? MapLayoutForComboIndex(_mapLayoutCombo->currentIndex())
        : vchar64::vice::ViceMapLayout::kRowMajor;
}

int ViceInspectorPanel::rememberedMapStep() const noexcept
{
    return (_mapAddrSpin != nullptr) ? std::max(1, _mapAddrSpin->singleStep()) : 16;
}

bool ViceInspectorPanel::isMap16BitChecked() const noexcept
{
    return (_map16BitCheck != nullptr) && _map16BitCheck->isChecked();
}

bool ViceInspectorPanel::isBitmapMulticolorChecked() const noexcept
{
    return (_bitmapMulticolorRadio != nullptr) && _bitmapMulticolorRadio->isChecked();
}

QListWidget* ViceInspectorPanel::sceneListWidget() const noexcept
{
    return _sceneListWidget;
}

QListWidget* ViceInspectorPanel::charsetCandidateListWidget() const noexcept
{
    return _charsetListWidget;
}

QListWidget* ViceInspectorPanel::tilesetCandidateListWidget() const noexcept
{
    return _tilesetListWidget;
}

QListWidget* ViceInspectorPanel::mapCandidateListWidget() const noexcept
{
    return _mapCandidateListWidget;
}

QListWidget* ViceInspectorPanel::bitmapCandidateListWidget() const noexcept
{
    return _bitmapListWidget;
}

const std::vector<vchar64::vice::ViceSceneDiscovery>& ViceInspectorPanel::sceneDiscoveries() const noexcept
{
    return _scenes;
}

const std::vector<vchar64::vice::CharsetDiscovery>& ViceInspectorPanel::charsetDiscoveries() const noexcept
{
    return _charsets;
}

const std::vector<vchar64::vice::TilesetDiscovery>& ViceInspectorPanel::tilesetDiscoveries() const noexcept
{
    return _tilesets;
}

const std::vector<vchar64::vice::MapDiscovery>& ViceInspectorPanel::mapDiscoveries() const noexcept
{
    return _mapDiscoveries;
}

const std::vector<vchar64::vice::BitmapDiscovery>& ViceInspectorPanel::bitmapDiscoveries() const noexcept
{
    return _bitmaps;
}

QSize ViceInspectorPanel::sizeHint() const
{
    return QSize(kInspectorPreferredWidthPx, 640);
}

void ViceInspectorPanel::buildUi()
{
    auto* const root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    _scrollArea = new QScrollArea(this);
    _scrollArea->setWidgetResizable(true);
    _scrollArea->setFrameShape(QFrame::StyledPanel);
    _scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* const content = new QWidget(_scrollArea);
    auto* const vbox = new QVBoxLayout(content);
    vbox->setContentsMargins(8, 8, 8, 8);
    vbox->setSpacing(8);

    // 1. Pinned Top Section: Detected Scenes + Undo button + Scanning status.
    auto* const scenes_header = new QHBoxLayout();
    scenes_header->setSpacing(6);
    scenes_header->addWidget(MakeSectionHeader(tr("Detected Scenes"), content));
    _scanStatusLabel = new QLabel(content);
    _scanStatusLabel->setObjectName(QStringLiteral("inspectorScanStatusLabel"));
    _scanStatusLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    _scanStatusLabel->setVisible(false);
    scenes_header->addWidget(_scanStatusLabel);
    scenes_header->addStretch(1);

    _undoAutoApplyBtn = MakeCompactPushButton(tr("Undo"), content, QStringLiteral("undoAutoApplyButton"));
    _undoAutoApplyBtn->setToolTip(tr("Revert the last 1-click Scene or Candidate auto-apply"));
    _undoAutoApplyBtn->setEnabled(false);
    _undoAutoApplyBtn->setVisible(false);
    scenes_header->addWidget(_undoAutoApplyBtn);
    vbox->addLayout(scenes_header);

    _sceneListWidget = new QListWidget(content);
    _sceneListWidget->setObjectName(QStringLiteral("sceneListWidget"));
    _sceneListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    _sceneListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _sceneListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _sceneListWidget->setSpacing(2);
    vbox->addWidget(_sceneListWidget);

    vbox->addWidget(MakeHorizontalDivider(content));

    // 2. Stage-Scoped Stacked Inspector.
    _stageStack = new QStackedWidget(content);
    _stageStack->setObjectName(QStringLiteral("inspectorStageStack"));
    _stageStack->addWidget(buildCharsetPage());
    _stageStack->addWidget(buildTilesetPage());
    _stageStack->addWidget(buildMapPage());
    _stageStack->addWidget(buildBitmapPage());
    vbox->addWidget(_stageStack);
    vbox->addStretch(1);

    _scrollArea->setWidget(content);
    root->addWidget(_scrollArea);
}

QWidget* ViceInspectorPanel::buildCharsetPage()
{
    auto* const page = new QWidget(this);
    auto* const layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    // Candidates: Detected Charsets.
    layout->addWidget(MakeSectionHeader(tr("Detected Charsets"), page));
    _charsetListWidget = new QListWidget(page);
    _charsetListWidget->setObjectName(QStringLiteral("charsetCandidateListWidget"));
    _charsetListWidget->setIconSize(QSize(kCharsetThumbPx, kCharsetThumbPx));
    _charsetListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _charsetListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _charsetListWidget->setSpacing(2);
    layout->addWidget(_charsetListWidget);

    // Candidates: 6502 Palettes (hidden when empty).
    _palettesSection = new QWidget(page);
    auto* const pal_vbox = new QVBoxLayout(_palettesSection);
    pal_vbox->setContentsMargins(0, 2, 0, 0);
    pal_vbox->setSpacing(4);
    pal_vbox->addWidget(MakeSectionHeader(tr("6502 Palettes"), _palettesSection));
    _paletteListWidget = new QListWidget(_palettesSection);
    _paletteListWidget->setObjectName(QStringLiteral("paletteCandidateListWidget"));
    _paletteListWidget->setIconSize(QSize(56, 14));
    _paletteListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _paletteListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    pal_vbox->addWidget(_paletteListWidget);
    _palettesSection->setVisible(false);
    layout->addWidget(_palettesSection);

    layout->addWidget(MakeHorizontalDivider(page));
    layout->addWidget(MakeSectionHeader(tr("Charset & Screen"), page));

    // Charset Address.
    auto* const cs_row = new QHBoxLayout();
    cs_row->setSpacing(4);
    cs_row->addWidget(new QLabel(tr("Charset:"), page));
    _charsetPrevBtn = MakeStepToolButton(tr("<"), page);
    _charsetAddrSpin = MakeHexSpinBox(page, QStringLiteral("charsetAddrSpin"), kMaxCharsetOffset, 2048, 0x1000);
    _charsetNextBtn = MakeStepToolButton(tr(">"), page);
    cs_row->addWidget(_charsetPrevBtn);
    cs_row->addWidget(_charsetAddrSpin, 1);
    cs_row->addWidget(_charsetNextBtn);
    layout->addLayout(cs_row);

    _charsetSlider = new QSlider(Qt::Horizontal, page);
    _charsetSlider->setObjectName(QStringLiteral("charsetSlider"));
    _charsetSlider->setRange(0, kMaxCharsetOffset);
    _charsetSlider->setSingleStep(2048);
    _charsetSlider->setPageStep(2048);
    _charsetSlider->setValue(0x1000);
    layout->addWidget(_charsetSlider);

    // Screen RAM Address.
    auto* const sr_row = new QHBoxLayout();
    sr_row->setSpacing(4);
    sr_row->addWidget(new QLabel(tr("Screen:"), page));
    _screenPrevBtn = MakeStepToolButton(tr("<"), page);
    _screenAddrSpin = MakeHexSpinBox(page, QStringLiteral("screenAddrSpin"), kMaxScreenRamOffset, 1024, 0x0400);
    _screenNextBtn = MakeStepToolButton(tr(">"), page);
    sr_row->addWidget(_screenPrevBtn);
    sr_row->addWidget(_screenAddrSpin, 1);
    sr_row->addWidget(_screenNextBtn);
    layout->addLayout(sr_row);

    _screenSlider = new QSlider(Qt::Horizontal, page);
    _screenSlider->setObjectName(QStringLiteral("screenSlider"));
    _screenSlider->setRange(0, kMaxScreenRamOffset);
    _screenSlider->setSingleStep(1024);
    _screenSlider->setPageStep(1024);
    _screenSlider->setValue(0x0400);
    layout->addWidget(_screenSlider);

    // Video Mode & FG Mode.
    auto* const mode_row = new QHBoxLayout();
    mode_row->setSpacing(6);
    mode_row->addWidget(new QLabel(tr("Mode:"), page));
    _charModeCombo = new QComboBox(page);
    _charModeCombo->setObjectName(QStringLiteral("charModeCombo"));
    _charModeCombo->addItem(tr("Hi-Res"));
    _charModeCombo->addItem(tr("Multicolor"));
    _charModeCombo->addItem(tr("Extended Color (ECM)"));
    mode_row->addWidget(_charModeCombo, 1);
    layout->addLayout(mode_row);

    auto* const fg_row = new QHBoxLayout();
    fg_row->setSpacing(6);
    fg_row->addWidget(new QLabel(tr("FG Color:"), page));
    _fgModeCombo = new QComboBox(page);
    _fgModeCombo->setObjectName(QStringLiteral("fgModeCombo"));
    _fgModeCombo->addItem(tr("One Per Char ($D800)"));
    _fgModeCombo->addItem(tr("One Per Tile (Guessed)"));
    _fgModeCombo->addItem(tr("Global"));
    _fgModeCombo->addItem(tr("Per Char (Charset RAM)"));
    fg_row->addWidget(_fgModeCombo, 1);
    layout->addLayout(fg_row);

    // Palette Swatches.
    auto* const swatch_row1 = new QHBoxLayout();
    swatch_row1->setSpacing(5);
    _labelBg = new QLabel(tr("BG:"), page);
    _swatchBg = MakeSwatchWidget(page, QStringLiteral("swatchBg"), tr("Background color ($D021). Click to override."));
    _labelMc1 = new QLabel(tr("MC1:"), page);
    _swatchMc1 = MakeSwatchWidget(page, QStringLiteral("swatchMc1"), tr("Multicolor 1 / ECM BG1 ($D022). Click to override."));
    _labelMc2 = new QLabel(tr("MC2:"), page);
    _swatchMc2 = MakeSwatchWidget(page, QStringLiteral("swatchMc2"), tr("Multicolor 2 / ECM BG2 ($D023). Click to override."));
    swatch_row1->addWidget(_labelBg);
    swatch_row1->addWidget(_swatchBg);
    swatch_row1->addWidget(_labelMc1);
    swatch_row1->addWidget(_swatchMc1);
    swatch_row1->addWidget(_labelMc2);
    swatch_row1->addWidget(_swatchMc2);
    swatch_row1->addStretch(1);
    layout->addLayout(swatch_row1);

    auto* const swatch_row2 = new QHBoxLayout();
    swatch_row2->setSpacing(5);
    _labelBg3 = new QLabel(tr("BG3:"), page);
    _swatchBg3 = MakeSwatchWidget(page, QStringLiteral("swatchBg3"), tr("ECM Background 3 ($D024). Click to override."));
    _labelFg = new QLabel(tr("FG:"), page);
    _swatchFg = MakeSwatchWidget(page, QStringLiteral("swatchFg"), tr("Global foreground pen color. Click to override."));
    _resetColorsBtn = MakeCompactPushButton(tr("Reset Colors"), page, QStringLiteral("resetColorsButton"));
    swatch_row2->addWidget(_labelBg3);
    swatch_row2->addWidget(_swatchBg3);
    swatch_row2->addWidget(_labelFg);
    swatch_row2->addWidget(_swatchFg);
    swatch_row2->addStretch(1);
    swatch_row2->addWidget(_resetColorsBtn);
    layout->addLayout(swatch_row2);

    // Collapsible Advanced RAM Options.
    _charsetAdvancedToggle = new QToolButton(page);
    _charsetAdvancedToggle->setObjectName(QStringLiteral("charsetAdvancedToggleButton"));
    _charsetAdvancedToggle->setText(tr("Advanced RAM Options"));
    _charsetAdvancedToggle->setAutoRaise(true);
    _charsetAdvancedToggle->setAttribute(Qt::WA_MacSmallSize);
    _charsetAdvancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _charsetAdvancedToggle->setArrowType(Qt::RightArrow);
    _charsetAdvancedToggle->setCheckable(true);
    _charsetAdvancedToggle->setChecked(false);
    layout->addWidget(_charsetAdvancedToggle);

    _charsetAdvancedDrawer = new QFrame(page);
    _charsetAdvancedDrawer->setObjectName(QStringLiteral("charsetAdvancedDrawer"));
    static_cast<QFrame*>(_charsetAdvancedDrawer)->setFrameShape(QFrame::StyledPanel);
    auto* const adv = new QVBoxLayout(_charsetAdvancedDrawer);
    adv->setContentsMargins(6, 6, 6, 6);
    adv->setSpacing(5);

    auto* const bank_row = new QHBoxLayout();
    bank_row->setSpacing(3);
    static constexpr std::array<const char*, 4> kBankLabels { "B0", "B1", "B2", "B3" };
    for (size_t i = 0U; i < _vicBankBtns.size(); ++i) {
        QPushButton* const button = MakeCompactPushButton(
            QString::fromLatin1(kBankLabels[i]),
            _charsetAdvancedDrawer,
            QStringLiteral("vicBankButton%1").arg(i));
        button->setCheckable(true);
        button->setToolTip(tr("VIC Bank %1 ($%2)").arg(i).arg(static_cast<unsigned int>(i) * 0x4000U, 4, 16, QLatin1Char('0')).toUpper());
        _vicBankBtns[i] = button;
        bank_row->addWidget(button);
    }
    bank_row->addStretch(1);
    adv->addLayout(bank_row);

    _allowUnalignedCheck = new QCheckBox(tr("Allow unaligned addresses"), _charsetAdvancedDrawer);
    _allowUnalignedCheck->setObjectName(QStringLiteral("allowUnalignedCheck"));
    adv->addWidget(_allowUnalignedCheck);

    auto* const cs_step_row = new QHBoxLayout();
    cs_step_row->addWidget(new QLabel(tr("CS Step:"), _charsetAdvancedDrawer));
    _charsetStepCombo = new QComboBox(_charsetAdvancedDrawer);
    _charsetStepCombo->setObjectName(QStringLiteral("charsetStepCombo"));
    _charsetStepCombo->addItem(tr("2K ($800)"), 2048);
    _charsetStepCombo->addItem(tr("256 B ($100)"), 256);
    _charsetStepCombo->addItem(tr("64 B ($40)"), 64);
    _charsetStepCombo->addItem(tr("8 B ($08)"), 8);
    _charsetStepCombo->addItem(tr("1 B ($01)"), 1);
    cs_step_row->addWidget(_charsetStepCombo, 1);
    adv->addLayout(cs_step_row);

    auto* const sr_step_row = new QHBoxLayout();
    sr_step_row->addWidget(new QLabel(tr("SR Step:"), _charsetAdvancedDrawer));
    _screenStepCombo = new QComboBox(_charsetAdvancedDrawer);
    _screenStepCombo->setObjectName(QStringLiteral("screenStepCombo"));
    _screenStepCombo->addItem(tr("1K ($400)"), 1024);
    _screenStepCombo->addItem(tr("256 B ($100)"), 256);
    _screenStepCombo->addItem(tr("64 B ($40)"), 64);
    _screenStepCombo->addItem(tr("8 B ($08)"), 8);
    _screenStepCombo->addItem(tr("1 B ($01)"), 1);
    sr_step_row->addWidget(_screenStepCombo, 1);
    adv->addLayout(sr_step_row);

    auto* const cram_row = new QHBoxLayout();
    _customColorRamCheck = new QCheckBox(tr("Color RAM @"), _charsetAdvancedDrawer);
    _customColorRamCheck->setObjectName(QStringLiteral("customColorRamCheck"));
    _colorRamAddrSpin = MakeHexSpinBox(_charsetAdvancedDrawer, QStringLiteral("colorRamAddrSpin"), 0xFFFF, 256, 0xD800);
    cram_row->addWidget(_customColorRamCheck);
    cram_row->addWidget(_colorRamAddrSpin, 1);
    adv->addLayout(cram_row);

    _charsetAdvancedDrawer->setVisible(false);
    layout->addWidget(_charsetAdvancedDrawer);
    layout->addStretch(1);
    return page;
}

QWidget* ViceInspectorPanel::buildTilesetPage()
{
    auto* const page = new QWidget(this);
    auto* const layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    // Candidates: Detected Tilesets + Scan button.
    auto* const header = new QHBoxLayout();
    header->addWidget(MakeSectionHeader(tr("Detected Tilesets"), page));
    header->addStretch(1);
    _scanTilesetsBtn = MakeCompactPushButton(tr("Scan Tilesets"), page, QStringLiteral("scanTilesetsButton"));
    _scanTilesetsBtn->setToolTip(tr("Rescan 64 KiB RAM for tile tables using the active Charset"));
    header->addWidget(_scanTilesetsBtn);
    layout->addLayout(header);

    _tilesetsEmptyHint = new QLabel(
        tr("No multi-char tileset detected yet. Click Scan Tilesets or configure a Tile Table below."),
        page);
    _tilesetsEmptyHint->setWordWrap(true);
    _tilesetsEmptyHint->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    layout->addWidget(_tilesetsEmptyHint);

    _tilesetListWidget = new QListWidget(page);
    _tilesetListWidget->setObjectName(QStringLiteral("tilesetCandidateListWidget"));
    _tilesetListWidget->setIconSize(QSize(kTilesetThumbW, kTilesetThumbH));
    _tilesetListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _tilesetListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _tilesetListWidget->setSpacing(2);
    layout->addWidget(_tilesetListWidget);

    layout->addWidget(MakeHorizontalDivider(page));
    layout->addWidget(MakeSectionHeader(tr("Tileset Parameters"), page));

    auto* const mode_group = new QButtonGroup(page);
    auto* const radio_row = new QHBoxLayout();
    radio_row->setSpacing(6);
    _layoutStandardRadio = new QRadioButton(tr("1x1"), page);
    _layoutStandardRadio->setObjectName(QStringLiteral("layoutStandardRadio"));
    _layoutFormulaicRadio = new QRadioButton(tr("Formulaic"), page);
    _layoutFormulaicRadio->setObjectName(QStringLiteral("layoutFormulaicRadio"));
    _layoutTileTableRadio = new QRadioButton(tr("Tile Table"), page);
    _layoutTileTableRadio->setObjectName(QStringLiteral("layoutTileTableRadio"));
    _layoutStandardRadio->setChecked(true);
    mode_group->addButton(_layoutStandardRadio, 0);
    mode_group->addButton(_layoutFormulaicRadio, 1);
    mode_group->addButton(_layoutTileTableRadio, 2);
    radio_row->addWidget(_layoutStandardRadio);
    radio_row->addWidget(_layoutFormulaicRadio);
    radio_row->addWidget(_layoutTileTableRadio);
    radio_row->addStretch(1);
    layout->addLayout(radio_row);

    // Shared multi-character geometry row (visible for Formulaic and Tile Table).
    _tileGeometryWidget = new QWidget(page);
    auto* const geometry_row = new QHBoxLayout(_tileGeometryWidget);
    geometry_row->setContentsMargins(0, 0, 0, 0);
    geometry_row->setSpacing(4);
    _tileWidthSpin = new QSpinBox(_tileGeometryWidget);
    _tileWidthSpin->setObjectName(QStringLiteral("tileWidthSpin"));
    _tileWidthSpin->setRange(1, kMaxUiTileDimension);
    _tileWidthSpin->setValue(2);
    _tileWidthSpin->setPrefix(tr("W:"));
    _tileHeightSpin = new QSpinBox(_tileGeometryWidget);
    _tileHeightSpin->setObjectName(QStringLiteral("tileHeightSpin"));
    _tileHeightSpin->setRange(1, kMaxUiTileDimension);
    _tileHeightSpin->setValue(2);
    _tileHeightSpin->setPrefix(tr("H:"));
    _tileCountSpin = new QSpinBox(_tileGeometryWidget);
    _tileCountSpin->setObjectName(QStringLiteral("tileCountSpin"));
    _tileCountSpin->setRange(1, State::kMaxArbitraryTiles);
    _tileCountSpin->setValue(64);
    _tileCountSpin->setPrefix(tr("N:"));
    geometry_row->addWidget(_tileWidthSpin, 1);
    geometry_row->addWidget(_tileHeightSpin, 1);
    geometry_row->addWidget(_tileCountSpin, 1);
    _tileGeometryWidget->setVisible(false);
    layout->addWidget(_tileGeometryWidget);

    // Formulaic-specific controls (Linear / Interleaved / 2D Sheet).
    _formulaicControlsWidget = new QWidget(page);
    _formulaicControlsWidget->setObjectName(QStringLiteral("formulaicControlsWidget"));
    auto* const formulaic_layout = new QVBoxLayout(_formulaicControlsWidget);
    formulaic_layout->setContentsMargins(0, 0, 0, 0);
    formulaic_layout->setSpacing(5);

    auto* const pattern_row = new QHBoxLayout();
    pattern_row->setSpacing(4);
    pattern_row->addWidget(new QLabel(tr("Pattern:"), _formulaicControlsWidget));
    _formulaicPatternCombo = new QComboBox(_formulaicControlsWidget);
    _formulaicPatternCombo->setObjectName(QStringLiteral("formulaicPatternCombo"));
    _formulaicPatternCombo->addItem(tr("Linear"));
    _formulaicPatternCombo->addItem(tr("Interleaved"));
    _formulaicPatternCombo->addItem(tr("2D Sheet"));
    pattern_row->addWidget(_formulaicPatternCombo, 1);
    formulaic_layout->addLayout(pattern_row);

    auto* const stride_row = new QHBoxLayout();
    stride_row->setSpacing(4);
    _tileInterleavedLabel = new QLabel(tr("Stride:"), _formulaicControlsWidget);
    _tileInterleavedSpin = new QSpinBox(_formulaicControlsWidget);
    _tileInterleavedSpin->setObjectName(QStringLiteral("tileInterleavedSpin"));
    _tileInterleavedSpin->setRange(1, State::kMaxInterleaved);
    _tileInterleavedSpin->setValue(1);
    _tileInterleavedSpin->setToolTip(
        tr("Linear = 1; Interleaved = char step between planes (2..max); 2D Sheet = sheet width in chars (e.g. 16)"));
    stride_row->addWidget(_tileInterleavedLabel);
    stride_row->addWidget(_tileInterleavedSpin, 1);
    formulaic_layout->addLayout(stride_row);

    _formulaicSummaryLabel = new QLabel(_formulaicControlsWidget);
    _formulaicSummaryLabel->setObjectName(QStringLiteral("formulaicSummaryLabel"));
    _formulaicSummaryLabel->setWordWrap(true);
    _formulaicSummaryLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    formulaic_layout->addWidget(_formulaicSummaryLabel);

    _formulaicControlsWidget->setVisible(false);
    layout->addWidget(_formulaicControlsWidget);

    _tileTableControlsWidget = new QWidget(page);
    auto* const tt_vbox = new QVBoxLayout(_tileTableControlsWidget);
    tt_vbox->setContentsMargins(0, 0, 0, 0);
    tt_vbox->setSpacing(5);

    auto* const addr_row = new QHBoxLayout();
    addr_row->setSpacing(4);
    addr_row->addWidget(new QLabel(tr("Address:"), _tileTableControlsWidget));
    _tileTablePrevBtn = MakeStepToolButton(tr("<"), _tileTableControlsWidget, QStringLiteral("tileTablePrevButton"));
    _tileTableAddrSpin = MakeHexSpinBox(_tileTableControlsWidget, QStringLiteral("tileTableAddrSpin"), 0xFFFF, 64, 0x3000);
    _tileTableNextBtn = MakeStepToolButton(tr(">"), _tileTableControlsWidget, QStringLiteral("tileTableNextButton"));
    addr_row->addWidget(_tileTablePrevBtn);
    addr_row->addWidget(_tileTableAddrSpin, 1);
    addr_row->addWidget(_tileTableNextBtn);
    tt_vbox->addLayout(addr_row);

    _tileTableSlider = new QSlider(Qt::Horizontal, _tileTableControlsWidget);
    _tileTableSlider->setObjectName(QStringLiteral("tileTableSlider"));
    _tileTableSlider->setRange(0, 0xFFFF);
    _tileTableSlider->setSingleStep(64);
    _tileTableSlider->setPageStep(64);
    _tileTableSlider->setValue(0x3000);
    tt_vbox->addWidget(_tileTableSlider);

    auto* const lay_row = new QHBoxLayout();
    lay_row->addWidget(new QLabel(tr("Layout:"), _tileTableControlsWidget));
    _tileLayoutCombo = new QComboBox(_tileTableControlsWidget);
    _tileLayoutCombo->setObjectName(QStringLiteral("tileLayoutCombo"));
    _tileLayoutCombo->addItem(tr("Interleaved (Row-Major)"));
    _tileLayoutCombo->addItem(tr("Interleaved (Flip-Y)"));
    _tileLayoutCombo->addItem(tr("Interleaved (Col-Major)"));
    _tileLayoutCombo->addItem(tr("Planar (CharPad)"));
    lay_row->addWidget(_tileLayoutCombo, 1);
    tt_vbox->addLayout(lay_row);

    _tileTableControlsWidget->setVisible(false);
    layout->addWidget(_tileTableControlsWidget);

    // Collapsible Advanced (Tile Colors & Materials).
    _tilesAdvancedToggle = new QToolButton(page);
    _tilesAdvancedToggle->setObjectName(QStringLiteral("tilesAdvancedToggleButton"));
    _tilesAdvancedToggle->setText(tr("Colors && Materials RAM"));
    _tilesAdvancedToggle->setAutoRaise(true);
    _tilesAdvancedToggle->setAttribute(Qt::WA_MacSmallSize);
    _tilesAdvancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _tilesAdvancedToggle->setArrowType(Qt::RightArrow);
    _tilesAdvancedToggle->setCheckable(true);
    _tilesAdvancedToggle->setChecked(false);
    layout->addWidget(_tilesAdvancedToggle);

    _tilesAdvancedDrawer = new QFrame(page);
    _tilesAdvancedDrawer->setObjectName(QStringLiteral("tilesAdvancedDrawer"));
    static_cast<QFrame*>(_tilesAdvancedDrawer)->setFrameShape(QFrame::StyledPanel);
    auto* const adv = new QVBoxLayout(_tilesAdvancedDrawer);
    adv->setContentsMargins(6, 6, 6, 6);
    adv->setSpacing(5);

    auto* const tc_row = new QHBoxLayout();
    _tileColorRamCheck = new QCheckBox(tr("Tile Colors @"), _tilesAdvancedDrawer);
    _tileColorRamCheck->setObjectName(QStringLiteral("tileColorRamCheck"));
    _tileColorRamAddrSpin = MakeHexSpinBox(_tilesAdvancedDrawer, QStringLiteral("tileColorRamAddrSpin"), 0xFFFF, 256, 0x3800);
    tc_row->addWidget(_tileColorRamCheck);
    tc_row->addWidget(_tileColorRamAddrSpin, 1);
    adv->addLayout(tc_row);

    auto* const mat_row = new QHBoxLayout();
    _materialsRamCheck = new QCheckBox(tr("Materials @"), _tilesAdvancedDrawer);
    _materialsRamCheck->setObjectName(QStringLiteral("materialsRamCheck"));
    _materialsRamAddrSpin = MakeHexSpinBox(_tilesAdvancedDrawer, QStringLiteral("materialsRamAddrSpin"), 0xFFFF, 256, 0x3800);
    mat_row->addWidget(_materialsRamCheck);
    mat_row->addWidget(_materialsRamAddrSpin, 1);
    adv->addLayout(mat_row);

    _materialsHighNibbleCheck = new QCheckBox(tr("High Nibble (bits 4-7)"), _tilesAdvancedDrawer);
    _materialsHighNibbleCheck->setObjectName(QStringLiteral("materialsHighNibbleCheck"));
    adv->addWidget(_materialsHighNibbleCheck);

    _tilesAdvancedDrawer->setVisible(false);
    layout->addWidget(_tilesAdvancedDrawer);
    layout->addStretch(1);
    return page;
}

QWidget* ViceInspectorPanel::buildMapPage()
{
    auto* const page = new QWidget(this);
    auto* const layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    // Candidates: Detected Maps + Scan button.
    auto* const header = new QHBoxLayout();
    header->addWidget(MakeSectionHeader(tr("Detected Maps"), page));
    header->addStretch(1);
    _scanMapsBtn = MakeCompactPushButton(tr("Scan Maps"), page, QStringLiteral("scanMapsButton"));
    _scanMapsBtn->setToolTip(tr("Scan 64 KiB RAM for level maps matching the active tile count"));
    header->addWidget(_scanMapsBtn);
    layout->addLayout(header);

    _mapsEmptyHint = new QLabel(tr("No candidate maps detected yet. Click Scan Maps to search RAM."), page);
    _mapsEmptyHint->setWordWrap(true);
    _mapsEmptyHint->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    layout->addWidget(_mapsEmptyHint);

    _mapCandidateListWidget = new QListWidget(page);
    _mapCandidateListWidget->setObjectName(QStringLiteral("mapCandidateListWidget"));
    _mapCandidateListWidget->setViewMode(QListView::ListMode);
    _mapCandidateListWidget->setIconSize(QSize(48, 48));
    _mapCandidateListWidget->setSpacing(2);
    _mapCandidateListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _mapCandidateListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(_mapCandidateListWidget);

    _duplicateHalfCropBtn = new QPushButton(page);
    _duplicateHalfCropBtn->setObjectName(QStringLiteral("duplicateHalfCropButton"));
    _duplicateHalfCropBtn->setAutoDefault(false);
    _duplicateHalfCropBtn->setAttribute(Qt::WA_MacSmallSize);
    _duplicateHalfCropBtn->setVisible(false);
    layout->addWidget(_duplicateHalfCropBtn);

    layout->addWidget(MakeHorizontalDivider(page));
    layout->addWidget(MakeSectionHeader(tr("Map Parameters"), page));

    auto* const src_group = new QButtonGroup(page);
    auto* const src_row = new QHBoxLayout();
    _mapSourceScreenRadio = new QRadioButton(tr("Live Screen"), page);
    _mapSourceScreenRadio->setObjectName(QStringLiteral("mapSourceScreenRadio"));
    _mapSourceCustomRadio = new QRadioButton(tr("Custom RAM Map"), page);
    _mapSourceCustomRadio->setObjectName(QStringLiteral("mapSourceCustomRadio"));
    _mapSourceScreenRadio->setChecked(true);
    src_group->addButton(_mapSourceScreenRadio, 0);
    src_group->addButton(_mapSourceCustomRadio, 1);
    src_row->addWidget(_mapSourceScreenRadio);
    src_row->addWidget(_mapSourceCustomRadio);
    src_row->addStretch(1);
    layout->addLayout(src_row);

    _customMapControlsWidget = new QWidget(page);
    _customMapControlsWidget->setObjectName(QStringLiteral("customMapControlsWidget"));
    auto* const cm = new QVBoxLayout(_customMapControlsWidget);
    cm->setContentsMargins(0, 0, 0, 0);
    cm->setSpacing(5);

    auto* const addr_row = new QHBoxLayout();
    addr_row->setSpacing(4);
    addr_row->addWidget(new QLabel(tr("Address:"), _customMapControlsWidget));
    _mapPrevBtn = MakeStepToolButton(tr("<"), _customMapControlsWidget, QStringLiteral("mapPrevButton"));
    _mapAddrSpin = MakeHexSpinBox(_customMapControlsWidget, QStringLiteral("mapAddrSpin"), 0xFFFF, 16, 0xE000);
    _mapNextBtn = MakeStepToolButton(tr(">"), _customMapControlsWidget, QStringLiteral("mapNextButton"));
    addr_row->addWidget(_mapPrevBtn);
    addr_row->addWidget(_mapAddrSpin, 1);
    addr_row->addWidget(_mapNextBtn);
    cm->addLayout(addr_row);

    _mapSlider = new QSlider(Qt::Horizontal, _customMapControlsWidget);
    _mapSlider->setObjectName(QStringLiteral("mapSlider"));
    _mapSlider->setRange(0, 0xFFFF);
    _mapSlider->setSingleStep(16);
    _mapSlider->setPageStep(16);
    _mapSlider->setValue(0xE000);
    cm->addWidget(_mapSlider);

    auto* const step_row = new QHBoxLayout();
    step_row->addWidget(new QLabel(tr("Step:"), _customMapControlsWidget));
    _mapStepCombo = new QComboBox(_customMapControlsWidget);
    _mapStepCombo->setObjectName(QStringLiteral("mapStepCombo"));
    _mapStepCombo->addItem(tr("16 B ($10)"), 16);
    _mapStepCombo->addItem(tr("1 B ($01)"), 1);
    _mapStepCombo->addItem(tr("64 B ($40)"), 64);
    _mapStepCombo->addItem(tr("256 B ($100)"), 256);
    _mapStepCombo->addItem(tr("1 KiB ($400)"), 1024);
    step_row->addWidget(_mapStepCombo, 1);
    cm->addLayout(step_row);

    auto* const w_row = new QHBoxLayout();
    w_row->setSpacing(4);
    _mapWidthSpin = new QSpinBox(_customMapControlsWidget);
    _mapWidthSpin->setObjectName(QStringLiteral("mapWidthSpin"));
    _mapWidthSpin->setRange(1, kMaxUiMapDimension);
    _mapWidthSpin->setValue(16);
    _mapWidthSpin->setPrefix(tr("W:"));
    _mapWidthHalfBtn = MakeCompactPushButton(tr("1/2 W"), _customMapControlsWidget, QStringLiteral("mapWidthHalfButton"));
    _mapWidthDoubleBtn = MakeCompactPushButton(tr("2x W"), _customMapControlsWidget, QStringLiteral("mapWidthDoubleButton"));
    w_row->addWidget(_mapWidthSpin, 1);
    w_row->addWidget(_mapWidthHalfBtn);
    w_row->addWidget(_mapWidthDoubleBtn);
    cm->addLayout(w_row);

    auto* const h_row = new QHBoxLayout();
    h_row->setSpacing(4);
    _mapHeightSpin = new QSpinBox(_customMapControlsWidget);
    _mapHeightSpin->setObjectName(QStringLiteral("mapHeightSpin"));
    _mapHeightSpin->setRange(1, kMaxUiMapDimension);
    _mapHeightSpin->setValue(25);
    _mapHeightSpin->setPrefix(tr("H:"));
    _mapAutoHeightBtn = MakeCompactPushButton(tr("Auto H"), _customMapControlsWidget, QStringLiteral("mapAutoHeightButton"));
    h_row->addWidget(_mapHeightSpin, 1);
    h_row->addWidget(_mapAutoHeightBtn);
    cm->addLayout(h_row);

    auto* const lay_row = new QHBoxLayout();
    lay_row->addWidget(new QLabel(tr("Layout:"), _customMapControlsWidget));
    _mapLayoutCombo = new QComboBox(_customMapControlsWidget);
    _mapLayoutCombo->setObjectName(QStringLiteral("mapLayoutCombo"));
    _mapLayoutCombo->addItem(tr("Row-Major"));
    _mapLayoutCombo->addItem(tr("Row-Major (Flip-Y)"));
    _mapLayoutCombo->addItem(tr("Column-Major"));
    lay_row->addWidget(_mapLayoutCombo, 1);
    cm->addLayout(lay_row);

    _map16BitCheck = new QCheckBox(tr("16-bit LE indices"), _customMapControlsWidget);
    _map16BitCheck->setObjectName(QStringLiteral("map16BitCheck"));
    cm->addWidget(_map16BitCheck);

    _customMapControlsWidget->setVisible(false);
    layout->addWidget(_customMapControlsWidget);
    layout->addStretch(1);
    return page;
}

QWidget* ViceInspectorPanel::buildBitmapPage()
{
    auto* const page = new QWidget(this);
    auto* const layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    layout->addWidget(MakeSectionHeader(tr("Detected Bitmaps"), page));
    _bitmapsEmptyHint = new QLabel(tr("No 8 KiB bitmap detected automatically. Set Bitmap and Screen RAM addresses below."), page);
    _bitmapsEmptyHint->setWordWrap(true);
    _bitmapsEmptyHint->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    layout->addWidget(_bitmapsEmptyHint);

    _bitmapListWidget = new QListWidget(page);
    _bitmapListWidget->setObjectName(QStringLiteral("bitmapCandidateListWidget"));
    _bitmapListWidget->setIconSize(QSize(kBitmapThumbW, kBitmapThumbH));
    _bitmapListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _bitmapListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _bitmapListWidget->setSpacing(2);
    layout->addWidget(_bitmapListWidget);

    layout->addWidget(MakeHorizontalDivider(page));
    layout->addWidget(MakeSectionHeader(tr("Bitmap Parameters"), page));

    auto* const bm_row = new QHBoxLayout();
    bm_row->setSpacing(4);
    bm_row->addWidget(new QLabel(tr("Bitmap:"), page));
    _bitmapPrevBtn = MakeStepToolButton(tr("<"), page);
    _bitmapAddrSpin = MakeHexSpinBox(page, QStringLiteral("bitmapAddrSpin"), kMaxCharsetOffset, 0x2000, 0x2000);
    _bitmapNextBtn = MakeStepToolButton(tr(">"), page);
    bm_row->addWidget(_bitmapPrevBtn);
    bm_row->addWidget(_bitmapAddrSpin, 1);
    bm_row->addWidget(_bitmapNextBtn);
    layout->addLayout(bm_row);

    _bitmapSlider = new QSlider(Qt::Horizontal, page);
    _bitmapSlider->setObjectName(QStringLiteral("bitmapSlider"));
    _bitmapSlider->setRange(0, kMaxCharsetOffset);
    _bitmapSlider->setSingleStep(0x2000);
    _bitmapSlider->setPageStep(0x2000);
    _bitmapSlider->setValue(0x2000);
    layout->addWidget(_bitmapSlider);

    auto* const sr_row = new QHBoxLayout();
    sr_row->setSpacing(4);
    sr_row->addWidget(new QLabel(tr("Screen:"), page));
    _bitmapScreenPrevBtn = MakeStepToolButton(tr("<"), page);
    _bitmapScreenAddrSpin = MakeHexSpinBox(page, QStringLiteral("bitmapScreenAddrSpin"), kMaxScreenRamOffset, 0x0400, 0x0400);
    _bitmapScreenNextBtn = MakeStepToolButton(tr(">"), page);
    sr_row->addWidget(_bitmapScreenPrevBtn);
    sr_row->addWidget(_bitmapScreenAddrSpin, 1);
    sr_row->addWidget(_bitmapScreenNextBtn);
    layout->addLayout(sr_row);

    auto* const mode_group = new QButtonGroup(page);
    auto* const mode_row = new QHBoxLayout();
    _bitmapHiResRadio = new QRadioButton(tr("Hi-Res (320x200)"), page);
    _bitmapHiResRadio->setObjectName(QStringLiteral("bitmapHiResRadio"));
    _bitmapMulticolorRadio = new QRadioButton(tr("Multicolor (160x200)"), page);
    _bitmapMulticolorRadio->setObjectName(QStringLiteral("bitmapMulticolorRadio"));
    _bitmapHiResRadio->setChecked(true);
    mode_group->addButton(_bitmapHiResRadio, 0);
    mode_group->addButton(_bitmapMulticolorRadio, 1);
    mode_row->addWidget(_bitmapHiResRadio);
    mode_row->addWidget(_bitmapMulticolorRadio);
    layout->addLayout(mode_row);

    _bitmapBgRowWidget = new QWidget(page);
    auto* const bg_row = new QHBoxLayout(_bitmapBgRowWidget);
    bg_row->setContentsMargins(0, 0, 0, 0);
    bg_row->addWidget(new QLabel(tr("Background ($D021):"), _bitmapBgRowWidget));
    _bitmapSwatchBg = MakeSwatchWidget(_bitmapBgRowWidget, QStringLiteral("bitmapSwatchBg"), tr("Background color ($D021). Click to override."));
    bg_row->addWidget(_bitmapSwatchBg);
    bg_row->addStretch(1);
    _bitmapBgRowWidget->setVisible(false);
    layout->addWidget(_bitmapBgRowWidget);

    _bitmapAdvancedToggle = new QToolButton(page);
    _bitmapAdvancedToggle->setObjectName(QStringLiteral("bitmapAdvancedToggleButton"));
    _bitmapAdvancedToggle->setText(tr("Advanced RAM Options"));
    _bitmapAdvancedToggle->setAutoRaise(true);
    _bitmapAdvancedToggle->setAttribute(Qt::WA_MacSmallSize);
    _bitmapAdvancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _bitmapAdvancedToggle->setArrowType(Qt::RightArrow);
    _bitmapAdvancedToggle->setCheckable(true);
    _bitmapAdvancedToggle->setChecked(false);
    layout->addWidget(_bitmapAdvancedToggle);

    _bitmapAdvancedDrawer = new QFrame(page);
    _bitmapAdvancedDrawer->setObjectName(QStringLiteral("bitmapAdvancedDrawer"));
    static_cast<QFrame*>(_bitmapAdvancedDrawer)->setFrameShape(QFrame::StyledPanel);
    auto* const adv = new QVBoxLayout(_bitmapAdvancedDrawer);
    adv->setContentsMargins(6, 6, 6, 6);
    adv->setSpacing(5);

    _bitmapAllowUnalignedCheck = new QCheckBox(tr("Allow unaligned addresses"), _bitmapAdvancedDrawer);
    _bitmapAllowUnalignedCheck->setObjectName(QStringLiteral("bitmapAllowUnalignedCheck"));
    adv->addWidget(_bitmapAllowUnalignedCheck);

    auto* const cram_row = new QHBoxLayout();
    _bitmapCustomColorRamCheck = new QCheckBox(tr("Color RAM @"), _bitmapAdvancedDrawer);
    _bitmapCustomColorRamCheck->setObjectName(QStringLiteral("bitmapCustomColorRamCheck"));
    _bitmapColorRamAddrSpin = MakeHexSpinBox(_bitmapAdvancedDrawer, QStringLiteral("bitmapColorRamAddrSpin"), 0xFFFF, 256, 0xD800);
    cram_row->addWidget(_bitmapCustomColorRamCheck);
    cram_row->addWidget(_bitmapColorRamAddrSpin, 1);
    adv->addLayout(cram_row);

    _bitmapAdvancedDrawer->setVisible(false);
    layout->addWidget(_bitmapAdvancedDrawer);
    layout->addStretch(1);
    return page;
}

void ViceInspectorPanel::connectSignals()
{
    // Detected Scenes & Undo.
    connect(_undoAutoApplyBtn, &QPushButton::clicked, this, &ViceInspectorPanel::undoAutoApplyRequested);
    connect(_sceneListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int scene_index = item->data(Qt::UserRole).toInt();
        if (scene_index >= 0 && static_cast<size_t>(scene_index) < _scenes.size()) {
            emit sceneActivated(_scenes[static_cast<size_t>(scene_index)]);
        }
    });

    connectCharsetSignals();
    connectTilesetSignals();
    connectMapSignals();
    connectBitmapSignals();
}

void ViceInspectorPanel::connectCharsetSignals()
{
    // Stage 0: Charset & Palette candidates.
    connect(_charsetListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int charset_index = item->data(Qt::UserRole).toInt();
        if (charset_index >= 0 && static_cast<size_t>(charset_index) < _charsets.size()) {
            emit charsetDiscoveryActivated(_charsets[static_cast<size_t>(charset_index)]);
        }
    });
    connect(_paletteListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int palette_index = item->data(Qt::UserRole).toInt();
        if (palette_index >= 0 && static_cast<size_t>(palette_index) < _paletteClusters.size()) {
            emit paletteClusterActivated(_paletteClusters[static_cast<size_t>(palette_index)]);
        }
    });

    // Stage 0: Charset & Screen address controls.
    connect(_charsetPrevBtn, &QToolButton::clicked, this, [this]() {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
        const int step = std::max(1, _charsetAddrSpin->singleStep());
        _charsetAddrSpin->setValue(std::clamp(_charsetAddrSpin->value() - step, 0, _charsetAddrSpin->maximum()));
    });
    connect(_charsetNextBtn, &QToolButton::clicked, this, [this]() {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
        const int step = std::max(1, _charsetAddrSpin->singleStep());
        _charsetAddrSpin->setValue(std::clamp(_charsetAddrSpin->value() + step, 0, _charsetAddrSpin->maximum()));
    });
    connect(_charsetAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int address) {
        {
            const QSignalBlocker blocker(_charsetSlider);
            _charsetSlider->setValue(address);
        }
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
        emit charsetAddressChanged(address);
    });
    connect(_charsetAddrSpin, &QSpinBox::editingFinished, this, [this]() {
        if (!_allowUnaligned) {
            const int aligned = AlignAddressDown(_charsetAddrSpin->value(), 2048, kMaxCharsetOffset);
            if (aligned != _charsetAddrSpin->value()) {
                _charsetAddrSpin->setValue(aligned);
            }
        }
    });
    connect(_charsetSlider, &QSlider::sliderMoved, this, [this](int address) {
        const int step = _allowUnaligned ? std::max(1, _charsetAddrSpin->singleStep()) : 2048;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        const int target = AlignAddressDown(address, step, max_offset);
        {
            const QSignalBlocker blocker(_charsetAddrSpin);
            _charsetAddrSpin->setValue(target);
        }
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
        emit charsetAddressDragged(target);
    });
    connect(_charsetSlider, &QSlider::sliderReleased, this, [this]() {
        if (_charsetSlider->value() != _charsetAddrSpin->value()) {
            const QSignalBlocker blocker(_charsetSlider);
            _charsetSlider->setValue(_charsetAddrSpin->value());
        }
        emit addressDragFinished();
    });
    connect(_charsetSlider, &QSlider::valueChanged, this, [this](int address) {
        if (_charsetSlider->isSliderDown()) {
            return;
        }
        const int step = _allowUnaligned ? std::max(1, _charsetAddrSpin->singleStep()) : 2048;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        const int target = AlignAddressDown(address, step, max_offset);
        if (_charsetSlider->value() != target) {
            const QSignalBlocker blocker(_charsetSlider);
            _charsetSlider->setValue(target);
        }
        _charsetAddrSpin->setValue(target);
    });

    connect(_screenPrevBtn, &QToolButton::clicked, this, [this]() {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
        const int step = std::max(1, _screenAddrSpin->singleStep());
        _screenAddrSpin->setValue(std::clamp(_screenAddrSpin->value() - step, 0, _screenAddrSpin->maximum()));
    });
    connect(_screenNextBtn, &QToolButton::clicked, this, [this]() {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
        const int step = std::max(1, _screenAddrSpin->singleStep());
        _screenAddrSpin->setValue(std::clamp(_screenAddrSpin->value() + step, 0, _screenAddrSpin->maximum()));
    });
    connect(_screenAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int address) {
        {
            const QSignalBlocker blocker(_screenSlider);
            _screenSlider->setValue(address);
        }
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
        emit screenAddressChanged(address);
    });
    connect(_screenAddrSpin, &QSpinBox::editingFinished, this, [this]() {
        if (!_allowUnaligned) {
            const int aligned = AlignAddressDown(_screenAddrSpin->value(), 1024, kMaxScreenRamOffset);
            if (aligned != _screenAddrSpin->value()) {
                _screenAddrSpin->setValue(aligned);
            }
        }
    });
    connect(_screenSlider, &QSlider::sliderMoved, this, [this](int address) {
        const int step = _allowUnaligned ? std::max(1, _screenAddrSpin->singleStep()) : 1024;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        const int target = AlignAddressDown(address, step, max_offset);
        {
            const QSignalBlocker blocker(_screenAddrSpin);
            _screenAddrSpin->setValue(target);
        }
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
        emit screenAddressDragged(target);
    });
    connect(_screenSlider, &QSlider::sliderReleased, this, [this]() {
        if (_screenSlider->value() != _screenAddrSpin->value()) {
            const QSignalBlocker blocker(_screenSlider);
            _screenSlider->setValue(_screenAddrSpin->value());
        }
        emit addressDragFinished();
    });
    connect(_screenSlider, &QSlider::valueChanged, this, [this](int address) {
        if (_screenSlider->isSliderDown()) {
            return;
        }
        const int step = _allowUnaligned ? std::max(1, _screenAddrSpin->singleStep()) : 1024;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        const int target = AlignAddressDown(address, step, max_offset);
        if (_screenSlider->value() != target) {
            const QSignalBlocker blocker(_screenSlider);
            _screenSlider->setValue(target);
        }
        _screenAddrSpin->setValue(target);
    });

    connect(_charModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ViceInspectorPanel::charModeChanged);
    connect(_fgModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ViceInspectorPanel::fgModeChanged);

    connect(_swatchBg, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kBg)); });
    connect(_swatchMc1, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kMc1)); });
    connect(_swatchMc2, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kMc2)); });
    connect(_swatchBg3, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kBg3)); });
    connect(_swatchFg, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kFg)); });
    connect(_resetColorsBtn, &QPushButton::clicked, this, &ViceInspectorPanel::resetColorsRequested);

    for (size_t i = 0U; i < _vicBankBtns.size(); ++i) {
        connect(_vicBankBtns[i], &QPushButton::clicked, this, [this, i]() {
            emit vicBankSelected(static_cast<int>(i));
        });
    }
    connect(_charsetAdvancedToggle, &QToolButton::toggled, this, [this](bool expanded) {
        UpdateAdvancedDrawerUi(_charsetAdvancedToggle, _charsetAdvancedDrawer, expanded);
    });
    connect(_allowUnalignedCheck, &QCheckBox::toggled, this, &ViceInspectorPanel::allowUnalignedToggled);
    connect(_charsetStepCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index < 0) {
            return;
        }
        const int step = _charsetStepCombo->itemData(index).toInt();
        if (step <= 0) {
            return;
        }
        _charsetAddrSpin->setSingleStep(step);
        _charsetSlider->setSingleStep(step);
        _charsetSlider->setPageStep(step);
        if (step < 2048 && !_allowUnaligned) {
            emit allowUnalignedToggled(true);
        }
    });
    connect(_screenStepCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index < 0) {
            return;
        }
        const int step = _screenStepCombo->itemData(index).toInt();
        if (step <= 0) {
            return;
        }
        _screenAddrSpin->setSingleStep(step);
        _screenSlider->setSingleStep(step);
        _screenSlider->setPageStep(step);
        if (step < 1024 && !_allowUnaligned) {
            emit allowUnalignedToggled(true);
        }
    });
    connect(_customColorRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _colorRamAddrSpin->setEnabled(_validSnapshot && checked);
        emit customColorRamChanged(checked, _colorRamAddrSpin->value());
    });
    connect(_colorRamAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        if (_customColorRamCheck->isChecked()) {
            emit customColorRamChanged(true, value);
        }
    });
}

void ViceInspectorPanel::connectTilesetSignals()
{
    connect(_scanTilesetsBtn, &QPushButton::clicked, this, &ViceInspectorPanel::scanTilesetsRequested);
    connect(_tilesetListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int tileset_index = item->data(Qt::UserRole).toInt();
        if (tileset_index >= 0 && static_cast<size_t>(tileset_index) < _tilesets.size()) {
            emit tilesetDiscoveryActivated(_tilesets[static_cast<size_t>(tileset_index)]);
        }
    });
    connect(_layoutStandardRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit tilesetModeChanged(vchar64::vice::ViceTilesetMode::kStandard1x1);
        }
    });
    connect(_layoutFormulaicRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit tilesetModeChanged(vchar64::vice::ViceTilesetMode::kFormulaic);
        }
    });
    connect(_layoutTileTableRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit tilesetModeChanged(vchar64::vice::ViceTilesetMode::kTileTable);
        }
    });
    connect(_tileTablePrevBtn, &QToolButton::clicked, this, [this]() {
        const int step = std::max(1, _tileTableAddrSpin->singleStep());
        _tileTableAddrSpin->setValue(std::clamp(_tileTableAddrSpin->value() - step, 0, _tileTableAddrSpin->maximum()));
    });
    connect(_tileTableNextBtn, &QToolButton::clicked, this, [this]() {
        const int step = std::max(1, _tileTableAddrSpin->singleStep());
        _tileTableAddrSpin->setValue(std::clamp(_tileTableAddrSpin->value() + step, 0, _tileTableAddrSpin->maximum()));
    });
    connect(_tileTableAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int address) {
        {
            const QSignalBlocker blocker(_tileTableSlider);
            _tileTableSlider->setValue(address);
        }
        emit tileTableAddressChanged(address);
    });
    connect(_tileTableSlider, &QSlider::sliderMoved, this, [this](int address) {
        const int step = std::max(1, _tileTableAddrSpin->singleStep());
        const int target = AlignAddressDown(address, step, _tileTableAddrSpin->maximum());
        {
            const QSignalBlocker blocker(_tileTableAddrSpin);
            _tileTableAddrSpin->setValue(target);
        }
        emit tileTableAddressDragged(target);
    });
    connect(_tileTableSlider, &QSlider::sliderReleased, this, [this]() {
        if (_tileTableSlider->value() != _tileTableAddrSpin->value()) {
            const QSignalBlocker blocker(_tileTableSlider);
            _tileTableSlider->setValue(_tileTableAddrSpin->value());
        }
        emit addressDragFinished();
    });
    connect(_tileTableSlider, &QSlider::valueChanged, this, [this](int address) {
        if (_tileTableSlider->isSliderDown()) {
            return;
        }
        const int step = std::max(1, _tileTableAddrSpin->singleStep());
        const int target = AlignAddressDown(address, step, _tileTableAddrSpin->maximum());
        if (_tileTableSlider->value() != target) {
            const QSignalBlocker blocker(_tileTableSlider);
            _tileTableSlider->setValue(target);
        }
        _tileTableAddrSpin->setValue(target);
    });

    const auto emit_formulaic_geometry = [this]() {
        const QSize tile_size(_tileWidthSpin->value(), _tileHeightSpin->value());
        const FormulaicPatternIndex pattern_index = FormulaicPatternFromComboIndex(
            _formulaicPatternCombo->currentIndex());
        const State::TileLayoutMode layout_mode = FormulaicLayoutModeForPattern(pattern_index);
        const int stride = (pattern_index == FormulaicPatternIndex::kLinear)
            ? 1
            : _tileInterleavedSpin->value();
        updateFormulaicControlsUi(_cachedCharacterMode);
        emit formulaicGeometryChanged(tile_size, layout_mode, stride);
    };
    const auto emit_tile_table_geometry = [this]() {
        emit tileGeometryChanged(
            QSize(_tileWidthSpin->value(), _tileHeightSpin->value()),
            _tileCountSpin->value(),
            TileLayoutForComboIndex(_tileLayoutCombo->currentIndex()));
    };
    const auto on_tile_dimension_changed = [this, emit_formulaic_geometry, emit_tile_table_geometry](int) {
        if (_layoutFormulaicRadio->isChecked()) {
            const FormulaicPatternIndex pattern_index = FormulaicPatternFromComboIndex(
                _formulaicPatternCombo->currentIndex());
            const FormulaicStrideRange stride_range = ResolveFormulaicStrideRange(
                QSize(_tileWidthSpin->value(), _tileHeightSpin->value()),
                _cachedCharacterMode,
                pattern_index);
            {
                const QSignalBlocker blocker(_tileInterleavedSpin);
                _tileInterleavedSpin->setRange(stride_range.min_stride, stride_range.max_stride);
                const int clamped_stride = std::clamp(
                    _tileInterleavedSpin->value(),
                    stride_range.min_stride,
                    stride_range.max_stride);
                if (_tileInterleavedSpin->value() != clamped_stride) {
                    _tileInterleavedSpin->setValue(clamped_stride);
                }
            }
            emit_formulaic_geometry();
        } else {
            emit_tile_table_geometry();
        }
    };
    connect(_tileWidthSpin, qOverload<int>(&QSpinBox::valueChanged), this, on_tile_dimension_changed);
    connect(_tileHeightSpin, qOverload<int>(&QSpinBox::valueChanged), this, on_tile_dimension_changed);
    connect(_formulaicPatternCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, emit_formulaic_geometry](int index) {
        const FormulaicPatternIndex pattern_index = FormulaicPatternFromComboIndex(index);
        const QSize tile_size(_tileWidthSpin->value(), _tileHeightSpin->value());
        const FormulaicStrideRange stride_range = ResolveFormulaicStrideRange(
            tile_size,
            _cachedCharacterMode,
            pattern_index);
        {
            const QSignalBlocker blocker(_tileInterleavedSpin);
            _tileInterleavedSpin->setRange(stride_range.min_stride, stride_range.max_stride);
            if (pattern_index == FormulaicPatternIndex::kLinear) {
                _tileInterleavedSpin->setValue(1);
            } else if (pattern_index == FormulaicPatternIndex::kInterleaved) {
                _tileInterleavedSpin->setValue(stride_range.max_stride);
            } else {
                const int default_sheet = std::clamp(16, stride_range.min_stride, stride_range.max_stride);
                _tileInterleavedSpin->setValue(default_sheet);
            }
        }
        _tileInterleavedSpin->setEnabled(
            _validSnapshot
            && _layoutFormulaicRadio->isChecked()
            && pattern_index != FormulaicPatternIndex::kLinear);
        emit_formulaic_geometry();
    });
    connect(_tileInterleavedSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this, emit_formulaic_geometry](int) {
        if (_layoutFormulaicRadio->isChecked()) {
            emit_formulaic_geometry();
        }
    });
    connect(_tileCountSpin, qOverload<int>(&QSpinBox::valueChanged), this, [emit_tile_table_geometry](int) { emit_tile_table_geometry(); });
    connect(_tileLayoutCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [emit_tile_table_geometry](int) { emit_tile_table_geometry(); });

    connect(_tilesAdvancedToggle, &QToolButton::toggled, this, [this](bool expanded) {
        UpdateAdvancedDrawerUi(_tilesAdvancedToggle, _tilesAdvancedDrawer, expanded);
    });
    connect(_tileColorRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _tileColorRamAddrSpin->setEnabled(_validSnapshot && checked);
        emit tileColorRamChanged(checked, _tileColorRamAddrSpin->value());
    });
    connect(_tileColorRamAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int address) {
        if (_tileColorRamCheck->isChecked()) {
            emit tileColorRamChanged(true, address);
        }
    });
    connect(_materialsRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _materialsRamAddrSpin->setEnabled(_validSnapshot && checked);
        _materialsHighNibbleCheck->setEnabled(_validSnapshot && checked);
        emit materialsRamChanged(checked, _materialsRamAddrSpin->value(), _materialsHighNibbleCheck->isChecked());
    });
    connect(_materialsRamAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int address) {
        if (_materialsRamCheck->isChecked()) {
            emit materialsRamChanged(true, address, _materialsHighNibbleCheck->isChecked());
        }
    });
    connect(_materialsHighNibbleCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (_materialsRamCheck->isChecked()) {
            emit materialsRamChanged(true, _materialsRamAddrSpin->value(), checked);
        }
    });
}

void ViceInspectorPanel::connectMapSignals()
{
    connect(_scanMapsBtn, &QPushButton::clicked, this, &ViceInspectorPanel::scanMapsRequested);
    connect(_mapCandidateListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int map_index = item->data(Qt::UserRole).toInt();
        if (map_index >= 0 && static_cast<size_t>(map_index) < _mapDiscoveries.size()) {
            _cropCandidateIndex = map_index;
            updateDuplicateHalfCropChip();
            emit mapDiscoveryActivated(_mapDiscoveries[static_cast<size_t>(map_index)]);
        }
    });
    connect(_duplicateHalfCropBtn, &QPushButton::clicked, this, [this]() {
        if (_cropCandidateIndex >= 0 && static_cast<size_t>(_cropCandidateIndex) < _mapDiscoveries.size()) {
            const vchar64::vice::MapDiscovery& discovery = _mapDiscoveries[static_cast<size_t>(_cropCandidateIndex)];
            if (discovery.isDuplicateHalf && discovery.suggestedUniqueCrop.has_value()) {
                emit mapDuplicateHalfCropActivated(discovery, *discovery.suggestedUniqueCrop);
            }
        }
    });
    connect(_mapSourceScreenRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit mapSourceChanged(false);
        }
    });
    connect(_mapSourceCustomRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit mapSourceChanged(true);
        }
    });
    connect(_mapPrevBtn, &QToolButton::clicked, this, [this]() {
        const int step = std::max(1, _mapAddrSpin->singleStep());
        _mapAddrSpin->setValue(std::clamp(_mapAddrSpin->value() - step, 0, _mapAddrSpin->maximum()));
    });
    connect(_mapNextBtn, &QToolButton::clicked, this, [this]() {
        const int step = std::max(1, _mapAddrSpin->singleStep());
        _mapAddrSpin->setValue(std::clamp(_mapAddrSpin->value() + step, 0, _mapAddrSpin->maximum()));
    });
    connect(_mapAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int address) {
        {
            const QSignalBlocker blocker(_mapSlider);
            _mapSlider->setValue(address);
        }
        if (_mapSourceCustomRadio->isChecked()) {
            emit mapAddressChanged(address);
        }
    });
    connect(_mapSlider, &QSlider::sliderMoved, this, [this](int address) {
        const int step = std::max(1, _mapAddrSpin->singleStep());
        const int target = AlignAddressDown(address, step, _mapAddrSpin->maximum());
        {
            const QSignalBlocker blocker(_mapAddrSpin);
            _mapAddrSpin->setValue(target);
        }
        if (_mapSourceCustomRadio->isChecked()) {
            emit mapAddressDragged(target);
        }
    });
    connect(_mapSlider, &QSlider::sliderReleased, this, [this]() {
        if (_mapSlider->value() != _mapAddrSpin->value()) {
            const QSignalBlocker blocker(_mapSlider);
            _mapSlider->setValue(_mapAddrSpin->value());
        }
        emit addressDragFinished();
    });
    connect(_mapSlider, &QSlider::valueChanged, this, [this](int address) {
        if (_mapSlider->isSliderDown()) {
            return;
        }
        const int step = std::max(1, _mapAddrSpin->singleStep());
        const int target = AlignAddressDown(address, step, _mapAddrSpin->maximum());
        if (_mapSlider->value() != target) {
            const QSignalBlocker blocker(_mapSlider);
            _mapSlider->setValue(target);
        }
        _mapAddrSpin->setValue(target);
    });
    connect(_mapStepCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int step_index) {
        if (step_index < 0) {
            return;
        }
        const int step = _mapStepCombo->itemData(step_index).toInt();
        if (step > 0) {
            _mapAddrSpin->setSingleStep(step);
            _mapSlider->setSingleStep(step);
            _mapSlider->setPageStep(step);
        }
    });

    const auto emit_map_geometry = [this]() {
        if (_mapSourceCustomRadio->isChecked()) {
            emit mapGeometryChanged(
                QSize(_mapWidthSpin->value(), _mapHeightSpin->value()),
                MapLayoutForComboIndex(_mapLayoutCombo->currentIndex()),
                _map16BitCheck->isChecked());
        }
    };
    connect(_mapWidthSpin, qOverload<int>(&QSpinBox::valueChanged), this, [emit_map_geometry](int) { emit_map_geometry(); });
    connect(_mapWidthHalfBtn, &QPushButton::clicked, this, [this]() {
        _mapWidthSpin->setValue(std::max(1, _mapWidthSpin->value() / 2));
    });
    connect(_mapWidthDoubleBtn, &QPushButton::clicked, this, [this]() {
        _mapWidthSpin->setValue(std::min(kMaxUiMapDimension, _mapWidthSpin->value() * 2));
    });
    connect(_mapHeightSpin, qOverload<int>(&QSpinBox::valueChanged), this, [emit_map_geometry](int) { emit_map_geometry(); });
    connect(_mapAutoHeightBtn, &QPushButton::clicked, this, &ViceInspectorPanel::autoHeightRequested);
    connect(_mapLayoutCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [emit_map_geometry](int) { emit_map_geometry(); });
    connect(_map16BitCheck, &QCheckBox::toggled, this, [emit_map_geometry](bool) { emit_map_geometry(); });
}

void ViceInspectorPanel::connectBitmapSignals()
{
    connect(_bitmapListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int bitmap_index = item->data(Qt::UserRole).toInt();
        if (bitmap_index >= 0 && static_cast<size_t>(bitmap_index) < _bitmaps.size()) {
            emit bitmapDiscoveryActivated(_bitmaps[static_cast<size_t>(bitmap_index)]);
        }
    });
    connect(_bitmapPrevBtn, &QToolButton::clicked, this, [this]() {
        const int step = _allowUnaligned ? 256 : 0x2000;
        _bitmapAddrSpin->setValue(std::clamp(_bitmapAddrSpin->value() - step, 0, _bitmapAddrSpin->maximum()));
    });
    connect(_bitmapNextBtn, &QToolButton::clicked, this, [this]() {
        const int step = _allowUnaligned ? 256 : 0x2000;
        _bitmapAddrSpin->setValue(std::clamp(_bitmapAddrSpin->value() + step, 0, _bitmapAddrSpin->maximum()));
    });
    connect(_bitmapAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int address) {
        {
            const QSignalBlocker blocker(_bitmapSlider);
            _bitmapSlider->setValue(address);
        }
        emit bitmapAddressChanged(address);
    });
    connect(_bitmapSlider, &QSlider::sliderMoved, this, [this](int address) {
        const int step = _allowUnaligned ? 256 : 0x2000;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        const int target = AlignAddressDown(address, step, max_offset);
        {
            const QSignalBlocker blocker(_bitmapAddrSpin);
            _bitmapAddrSpin->setValue(target);
        }
        emit bitmapAddressDragged(target);
    });
    connect(_bitmapSlider, &QSlider::sliderReleased, this, [this]() {
        if (_bitmapSlider->value() != _bitmapAddrSpin->value()) {
            const QSignalBlocker blocker(_bitmapSlider);
            _bitmapSlider->setValue(_bitmapAddrSpin->value());
        }
        emit addressDragFinished();
    });
    connect(_bitmapSlider, &QSlider::valueChanged, this, [this](int address) {
        if (_bitmapSlider->isSliderDown()) {
            return;
        }
        const int step = _allowUnaligned ? 256 : 0x2000;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        const int target = AlignAddressDown(address, step, max_offset);
        if (_bitmapSlider->value() != target) {
            const QSignalBlocker blocker(_bitmapSlider);
            _bitmapSlider->setValue(target);
        }
        _bitmapAddrSpin->setValue(target);
    });
    connect(_bitmapScreenPrevBtn, &QToolButton::clicked, this, [this]() {
        const int step = _allowUnaligned ? 256 : 1024;
        _bitmapScreenAddrSpin->setValue(std::clamp(_bitmapScreenAddrSpin->value() - step, 0, _bitmapScreenAddrSpin->maximum()));
    });
    connect(_bitmapScreenNextBtn, &QToolButton::clicked, this, [this]() {
        const int step = _allowUnaligned ? 256 : 1024;
        _bitmapScreenAddrSpin->setValue(std::clamp(_bitmapScreenAddrSpin->value() + step, 0, _bitmapScreenAddrSpin->maximum()));
    });
    connect(_bitmapScreenAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ViceInspectorPanel::bitmapScreenAddressChanged);
    connect(_bitmapHiResRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit bitmapModeChanged(false);
        }
    });
    connect(_bitmapMulticolorRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit bitmapModeChanged(true);
        }
    });
    connect(_bitmapSwatchBg, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kBg)); });
    connect(_bitmapAdvancedToggle, &QToolButton::toggled, this, [this](bool expanded) {
        UpdateAdvancedDrawerUi(_bitmapAdvancedToggle, _bitmapAdvancedDrawer, expanded);
    });
    connect(_bitmapAllowUnalignedCheck, &QCheckBox::toggled, this, &ViceInspectorPanel::allowUnalignedToggled);
    connect(_bitmapCustomColorRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _bitmapColorRamAddrSpin->setEnabled(_validSnapshot && checked);
        emit customColorRamChanged(checked, _bitmapColorRamAddrSpin->value());
    });
    connect(_bitmapColorRamAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        if (_bitmapCustomColorRamCheck->isChecked()) {
            emit customColorRamChanged(true, value);
        }
    });
}

void ViceInspectorPanel::syncCharsetControls(vchar64::vice::ViceRipSession& session)
{
    const vchar64::vice::ViceRipConfig& config = session.config();
    const bool is_bitmap = config.pictureRipMode;
    const int max_charset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
    const int max_screen = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
    const int clamped_charset = std::clamp(static_cast<int>(config.charsetOrBitmapAddress), 0, max_charset);
    const int clamped_screen = std::clamp(static_cast<int>(config.screenRamAddress), 0, max_screen);

    {
        const QSignalBlocker charset_spin_blocker(_charsetAddrSpin);
        const QSignalBlocker charset_slider_blocker(_charsetSlider);
        const QSignalBlocker screen_spin_blocker(_screenAddrSpin);
        const QSignalBlocker screen_slider_blocker(_screenSlider);
        const QSignalBlocker char_mode_blocker(_charModeCombo);
        const QSignalBlocker fg_mode_blocker(_fgModeCombo);
        const QSignalBlocker allow_unaligned_blocker(_allowUnalignedCheck);
        const QSignalBlocker custom_color_ram_blocker(_customColorRamCheck);
        const QSignalBlocker color_ram_spin_blocker(_colorRamAddrSpin);

        _allowUnalignedCheck->setChecked(_allowUnaligned);
        _charsetAddrSpin->setMaximum(max_charset);
        _charsetSlider->setMaximum(max_charset);
        _screenAddrSpin->setMaximum(max_screen);
        _screenSlider->setMaximum(max_screen);

        if (!_allowUnaligned) {
            ResetStepToAligned(_charsetStepCombo, _charsetAddrSpin, _charsetSlider, 2048);
            ResetStepToAligned(_screenStepCombo, _screenAddrSpin, _screenSlider, 1024);
        }

        _charsetAddrSpin->setValue(clamped_charset);
        _charsetSlider->setValue(clamped_charset);
        _screenAddrSpin->setValue(clamped_screen);
        _screenSlider->setValue(clamped_screen);

        if (is_bitmap) {
            const bool is_bitmap_multicolor = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
                || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
            _charModeCombo->setCurrentIndex(is_bitmap_multicolor ? 1 : 0);
        } else {
            _charModeCombo->setCurrentIndex(std::clamp(static_cast<int>(config.characterMode), 0, 2));
        }

        const State::ForegroundColorMode fg_mode = (config.foregroundColorMode <= static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF))
            ? static_cast<State::ForegroundColorMode>(config.foregroundColorMode)
            : State::FOREGROUND_COLOR_PER_CHAR;
        _fgModeCombo->setCurrentIndex(vchar64::vice::LegacyComboIndexForForegroundMode(fg_mode));

        const bool has_custom_color_ram = (config.colorRamAddress >= 0);
        _customColorRamCheck->setChecked(has_custom_color_ram);
        if (has_custom_color_ram) {
            _colorRamAddrSpin->setValue(std::clamp(config.colorRamAddress, 0, 0xFFFF));
        }
    }

    // Auto-expand Advanced drawer only on rising edge of non-default options.
    if (_validSnapshot) {
        const bool has_charset_advanced = _allowUnaligned || (config.colorRamAddress >= 0);
        if (has_charset_advanced && !_hadNonDefaultCharsetAdvanced && !_charsetAdvancedToggle->isChecked()) {
            UpdateAdvancedDrawerUi(_charsetAdvancedToggle, _charsetAdvancedDrawer, true);
        }
        _hadNonDefaultCharsetAdvanced = has_charset_advanced;
    }

    // VIC Bank pills.
    const int current_bank = (clamped_screen >> 14) & 0x03;
    for (size_t i = 0U; i < _vicBankBtns.size(); ++i) {
        const QSignalBlocker blocker(_vicBankBtns[i]);
        _vicBankBtns[i]->setChecked(static_cast<int>(i) == current_bank);
        _vicBankBtns[i]->setEnabled(_validSnapshot);
    }

    // Palette swatches.
    const std::array<uint8_t, 64> vic = session.effectiveVicRegisters();
    const uint8_t fg_color = vchar64::vice::EffectiveGlobalForeground(session.paletteOverrides());
    _swatchBg->setColorIndex(static_cast<int>(vic[0x21U] & 0x0FU));
    _swatchMc1->setColorIndex(static_cast<int>(vic[0x22U] & 0x0FU));
    _swatchMc2->setColorIndex(static_cast<int>(vic[0x23U] & 0x0FU));
    _swatchBg3->setColorIndex(static_cast<int>(vic[0x24U] & 0x0FU));
    _swatchFg->setColorIndex(static_cast<int>(fg_color & 0x0FU));

    const bool is_multicolor = !is_bitmap && (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
    const bool is_ecm = !is_bitmap && (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
    _labelBg->setText(is_ecm ? tr("BG0:") : tr("BG:"));
    _labelMc1->setText(is_ecm ? tr("BG1:") : tr("MC1:"));
    _labelMc2->setText(is_ecm ? tr("BG2:") : tr("MC2:"));
    _labelMc1->setVisible(is_multicolor || is_ecm);
    _swatchMc1->setVisible(is_multicolor || is_ecm);
    _labelMc2->setVisible(is_multicolor || is_ecm);
    _swatchMc2->setVisible(is_multicolor || is_ecm);
    _labelBg3->setVisible(is_ecm);
    _swatchBg3->setVisible(is_ecm);
    _labelFg->setVisible(!is_bitmap);
    _swatchFg->setVisible(!is_bitmap);

    _charsetPrevBtn->setEnabled(_validSnapshot);
    _charsetAddrSpin->setEnabled(_validSnapshot);
    _charsetNextBtn->setEnabled(_validSnapshot);
    _charsetSlider->setEnabled(_validSnapshot);
    _screenPrevBtn->setEnabled(_validSnapshot);
    _screenAddrSpin->setEnabled(_validSnapshot);
    _screenNextBtn->setEnabled(_validSnapshot);
    _screenSlider->setEnabled(_validSnapshot);
    _charModeCombo->setEnabled(_validSnapshot && !is_bitmap);
    _fgModeCombo->setEnabled(_validSnapshot && !is_bitmap);
    _swatchBg->setEnabled(_validSnapshot);
    _swatchMc1->setEnabled(_validSnapshot);
    _swatchMc2->setEnabled(_validSnapshot);
    _swatchBg3->setEnabled(_validSnapshot);
    _swatchFg->setEnabled(_validSnapshot);
    _resetColorsBtn->setEnabled(_validSnapshot);
    _allowUnalignedCheck->setEnabled(_validSnapshot);
    _charsetStepCombo->setEnabled(_validSnapshot);
    _screenStepCombo->setEnabled(_validSnapshot);
    _customColorRamCheck->setEnabled(_validSnapshot);
    _colorRamAddrSpin->setEnabled(_validSnapshot && _customColorRamCheck->isChecked());
}

void ViceInspectorPanel::syncTilesetControls(const vchar64::vice::ViceRipConfig& config)
{
    const bool is_bitmap = config.pictureRipMode;
    const bool is_formulaic = !is_bitmap && (config.tilesetMode == vchar64::vice::ViceTilesetMode::kFormulaic);
    const bool is_tile_table = !is_bitmap && (config.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable);
    const bool is_multi_char = is_formulaic || is_tile_table;

    {
        const QSignalBlocker standard_layout_blocker(_layoutStandardRadio);
        const QSignalBlocker formulaic_layout_blocker(_layoutFormulaicRadio);
        const QSignalBlocker tile_table_layout_blocker(_layoutTileTableRadio);
        const QSignalBlocker formulaic_pattern_blocker(_formulaicPatternCombo);
        const QSignalBlocker tile_interleaved_blocker(_tileInterleavedSpin);
        const QSignalBlocker tile_table_spin_blocker(_tileTableAddrSpin);
        const QSignalBlocker tile_table_slider_blocker(_tileTableSlider);
        const QSignalBlocker tile_width_blocker(_tileWidthSpin);
        const QSignalBlocker tile_height_blocker(_tileHeightSpin);
        const QSignalBlocker tile_count_blocker(_tileCountSpin);
        const QSignalBlocker tile_layout_blocker(_tileLayoutCombo);
        const QSignalBlocker tile_color_check_blocker(_tileColorRamCheck);
        const QSignalBlocker tile_color_spin_blocker(_tileColorRamAddrSpin);
        const QSignalBlocker materials_check_blocker(_materialsRamCheck);
        const QSignalBlocker materials_spin_blocker(_materialsRamAddrSpin);
        const QSignalBlocker materials_nibble_blocker(_materialsHighNibbleCheck);

        _layoutStandardRadio->setChecked(!is_multi_char);
        _layoutFormulaicRadio->setChecked(is_formulaic);
        _layoutTileTableRadio->setChecked(is_tile_table);
        _tileTableAddrSpin->setValue(std::clamp(static_cast<int>(config.tileTableAddress), 0, 0xFFFF));
        _tileTableSlider->setValue(std::clamp(static_cast<int>(config.tileTableAddress), 0, 0xFFFF));
        if (_validSnapshot) {
            _tileWidthSpin->setValue(std::clamp(config.tileSize.width(), 1, kMaxUiTileDimension));
            _tileHeightSpin->setValue(std::clamp(config.tileSize.height(), 1, kMaxUiTileDimension));
        }
        _tileCountSpin->setValue(std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles));
        _tileLayoutCombo->setCurrentIndex(std::clamp(static_cast<int>(config.tileLayout), 0, 3));

        const FormulaicPatternIndex pattern_index = (config.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
            ? FormulaicPatternIndex::kSheet
            : ((config.tileInterleaved > 1) ? FormulaicPatternIndex::kInterleaved : FormulaicPatternIndex::kLinear);
        _formulaicPatternCombo->setCurrentIndex(static_cast<int>(pattern_index));
        const FormulaicStrideRange stride_range = ResolveFormulaicStrideRange(
            QSize(_tileWidthSpin->value(), _tileHeightSpin->value()),
            config.characterMode,
            pattern_index);
        _tileInterleavedSpin->setRange(stride_range.min_stride, stride_range.max_stride);
        _tileInterleavedSpin->setValue(
            std::clamp(config.tileInterleaved, stride_range.min_stride, stride_range.max_stride));
        updateFormulaicControlsUi(config.characterMode);

        const bool has_tile_colors = (config.tileOrCharColorRamAddress >= 0);
        _tileColorRamCheck->setChecked(has_tile_colors);
        if (has_tile_colors) {
            _tileColorRamAddrSpin->setValue(std::clamp(config.tileOrCharColorRamAddress, 0, 0xFFFF));
        }
        const bool has_materials = (config.charMaterialsRamAddress >= 0);
        _materialsRamCheck->setChecked(has_materials);
        if (has_materials) {
            _materialsRamAddrSpin->setValue(std::clamp(config.charMaterialsRamAddress, 0, 0xFFFF));
        }
        _materialsHighNibbleCheck->setChecked(config.charMaterialsHighNibble);
    }

    if (_validSnapshot) {
        const bool has_tiles_advanced = (config.tileOrCharColorRamAddress >= 0)
            || (config.charMaterialsRamAddress >= 0);
        if (has_tiles_advanced && !_hadNonDefaultTilesAdvanced && !_tilesAdvancedToggle->isChecked()) {
            UpdateAdvancedDrawerUi(_tilesAdvancedToggle, _tilesAdvancedDrawer, true);
        }
        _hadNonDefaultTilesAdvanced = has_tiles_advanced;
    }

    _tileGeometryWidget->setVisible(is_multi_char);
    _tileCountSpin->setVisible(is_tile_table);
    _formulaicControlsWidget->setVisible(is_formulaic);
    _tileTableControlsWidget->setVisible(is_tile_table);

    const FormulaicPatternIndex current_pattern = FormulaicPatternFromComboIndex(
        _formulaicPatternCombo->currentIndex());
    _scanTilesetsBtn->setEnabled(_validSnapshot && !is_bitmap);
    _layoutStandardRadio->setEnabled(_validSnapshot);
    _layoutFormulaicRadio->setEnabled(_validSnapshot);
    _layoutTileTableRadio->setEnabled(_validSnapshot);
    _tileWidthSpin->setEnabled(_validSnapshot && is_multi_char);
    _tileHeightSpin->setEnabled(_validSnapshot && is_multi_char);
    _formulaicPatternCombo->setEnabled(_validSnapshot && is_formulaic);
    _tileInterleavedSpin->setEnabled(
        _validSnapshot
        && is_formulaic
        && (current_pattern != FormulaicPatternIndex::kLinear));
    _tileTablePrevBtn->setEnabled(_validSnapshot && is_tile_table);
    _tileTableAddrSpin->setEnabled(_validSnapshot && is_tile_table);
    _tileTableNextBtn->setEnabled(_validSnapshot && is_tile_table);
    _tileTableSlider->setEnabled(_validSnapshot && is_tile_table);
    _tileCountSpin->setEnabled(_validSnapshot && is_tile_table);
    _tileLayoutCombo->setEnabled(_validSnapshot && is_tile_table);
    _tileColorRamCheck->setEnabled(_validSnapshot && !is_bitmap);
    _tileColorRamAddrSpin->setEnabled(_validSnapshot && !is_bitmap && _tileColorRamCheck->isChecked());
    _materialsRamCheck->setEnabled(_validSnapshot && !is_bitmap);
    _materialsRamAddrSpin->setEnabled(_validSnapshot && !is_bitmap && _materialsRamCheck->isChecked());
    _materialsHighNibbleCheck->setEnabled(_validSnapshot && !is_bitmap && _materialsRamCheck->isChecked());
}

void ViceInspectorPanel::syncMapControls(const vchar64::vice::ViceRipConfig& config)
{
    const bool is_bitmap = config.pictureRipMode;
    const bool is_custom_map = !is_bitmap && (config.mapRamAddress >= 0);

    {
        const QSignalBlocker screen_source_blocker(_mapSourceScreenRadio);
        const QSignalBlocker custom_source_blocker(_mapSourceCustomRadio);
        const QSignalBlocker map_addr_blocker(_mapAddrSpin);
        const QSignalBlocker map_slider_blocker(_mapSlider);
        const QSignalBlocker map_width_blocker(_mapWidthSpin);
        const QSignalBlocker map_height_blocker(_mapHeightSpin);
        const QSignalBlocker map_layout_blocker(_mapLayoutCombo);
        const QSignalBlocker map_16bit_blocker(_map16BitCheck);

        _mapSourceCustomRadio->setChecked(is_custom_map);
        _mapSourceScreenRadio->setChecked(!is_custom_map);
        if (is_custom_map) {
            const int map_address = std::clamp(config.mapRamAddress, 0, 0xFFFF);
            _mapAddrSpin->setValue(map_address);
            _mapSlider->setValue(map_address);
            _mapWidthSpin->setValue(std::clamp(config.mapSize.width(), 1, kMaxUiMapDimension));
            _mapHeightSpin->setValue(std::clamp(config.mapSize.height(), 1, kMaxUiMapDimension));
        }
        _mapLayoutCombo->setCurrentIndex(std::clamp(static_cast<int>(config.mapLayout), 0, 2));
        _map16BitCheck->setChecked(config.map16BitLE);
    }

    _customMapControlsWidget->setVisible(is_custom_map);

    _scanMapsBtn->setEnabled(_validSnapshot && !is_bitmap);
    _mapSourceScreenRadio->setEnabled(_validSnapshot && !is_bitmap);
    _mapSourceCustomRadio->setEnabled(_validSnapshot && !is_bitmap);
    const bool custom_map_enabled = _validSnapshot && !is_bitmap && is_custom_map;
    _mapPrevBtn->setEnabled(custom_map_enabled);
    _mapAddrSpin->setEnabled(custom_map_enabled);
    _mapNextBtn->setEnabled(custom_map_enabled);
    _mapSlider->setEnabled(custom_map_enabled);
    _mapStepCombo->setEnabled(custom_map_enabled);
    _mapWidthSpin->setEnabled(custom_map_enabled);
    _mapWidthHalfBtn->setEnabled(custom_map_enabled);
    _mapWidthDoubleBtn->setEnabled(custom_map_enabled);
    _mapHeightSpin->setEnabled(custom_map_enabled);
    _mapAutoHeightBtn->setEnabled(custom_map_enabled);
    _mapLayoutCombo->setEnabled(custom_map_enabled);
    _map16BitCheck->setEnabled(custom_map_enabled);
}

void ViceInspectorPanel::syncBitmapControls(vchar64::vice::ViceRipSession& session)
{
    const vchar64::vice::ViceRipConfig& config = session.config();
    const bool is_bitmap = config.pictureRipMode;
    const int max_bitmap = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
    const int max_screen = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
    const int clamped_bitmap = std::clamp(static_cast<int>(config.charsetOrBitmapAddress), 0, max_bitmap);
    const int clamped_screen = std::clamp(static_cast<int>(config.screenRamAddress), 0, max_screen);

    {
        const QSignalBlocker bitmap_spin_blocker(_bitmapAddrSpin);
        const QSignalBlocker bitmap_slider_blocker(_bitmapSlider);
        const QSignalBlocker bitmap_screen_blocker(_bitmapScreenAddrSpin);
        const QSignalBlocker bitmap_hires_blocker(_bitmapHiResRadio);
        const QSignalBlocker bitmap_multicolor_blocker(_bitmapMulticolorRadio);
        const QSignalBlocker bitmap_unaligned_blocker(_bitmapAllowUnalignedCheck);
        const QSignalBlocker bitmap_color_check_blocker(_bitmapCustomColorRamCheck);
        const QSignalBlocker bitmap_color_spin_blocker(_bitmapColorRamAddrSpin);

        const int bitmap_step = _allowUnaligned ? 256 : 0x2000;
        const int screen_step = _allowUnaligned ? 256 : 1024;
        _bitmapAllowUnalignedCheck->setChecked(_allowUnaligned);
        _bitmapAddrSpin->setMaximum(max_bitmap);
        _bitmapAddrSpin->setSingleStep(bitmap_step);
        _bitmapSlider->setMaximum(max_bitmap);
        _bitmapSlider->setSingleStep(bitmap_step);
        _bitmapSlider->setPageStep(bitmap_step);
        _bitmapScreenAddrSpin->setMaximum(max_screen);
        _bitmapScreenAddrSpin->setSingleStep(screen_step);

        _bitmapAddrSpin->setValue(clamped_bitmap);
        _bitmapSlider->setValue(clamped_bitmap);
        _bitmapScreenAddrSpin->setValue(clamped_screen);

        const bool is_bitmap_multicolor = is_bitmap
            ? ((config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
                  || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR)))
            : (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        _bitmapMulticolorRadio->setChecked(is_bitmap_multicolor);
        _bitmapHiResRadio->setChecked(!is_bitmap_multicolor);

        const bool has_custom_color_ram = (config.colorRamAddress >= 0);
        _bitmapCustomColorRamCheck->setChecked(has_custom_color_ram);
        if (has_custom_color_ram) {
            _bitmapColorRamAddrSpin->setValue(std::clamp(config.colorRamAddress, 0, 0xFFFF));
        }
    }

    const std::array<uint8_t, 64> vic = session.effectiveVicRegisters();
    _bitmapSwatchBg->setColorIndex(static_cast<int>(vic[0x21U] & 0x0FU));
    _bitmapBgRowWidget->setVisible(_bitmapMulticolorRadio->isChecked());

    _bitmapPrevBtn->setEnabled(_validSnapshot);
    _bitmapAddrSpin->setEnabled(_validSnapshot);
    _bitmapNextBtn->setEnabled(_validSnapshot);
    _bitmapSlider->setEnabled(_validSnapshot);
    _bitmapScreenPrevBtn->setEnabled(_validSnapshot);
    _bitmapScreenAddrSpin->setEnabled(_validSnapshot);
    _bitmapScreenNextBtn->setEnabled(_validSnapshot);
    _bitmapHiResRadio->setEnabled(_validSnapshot);
    _bitmapMulticolorRadio->setEnabled(_validSnapshot);
    _bitmapSwatchBg->setEnabled(_validSnapshot);
    _bitmapAllowUnalignedCheck->setEnabled(_validSnapshot);
    _bitmapCustomColorRamCheck->setEnabled(_validSnapshot);
    _bitmapColorRamAddrSpin->setEnabled(_validSnapshot && _bitmapCustomColorRamCheck->isChecked());
}

void ViceInspectorPanel::rebuildSceneList()
{
    const QSignalBlocker blocker(_sceneListWidget);
    _sceneListWidget->clear();
    for (size_t i = 0U; i < _scenes.size(); ++i) {
        const vchar64::vice::ViceSceneDiscovery& scene = _scenes[i];
        QString subtitle = scene.subtitle;
        if (scene.isLiveVic && _isC128 && !subtitle.contains(QStringLiteral("C128"))) {
            const QString prefix = tr("C128 B%1").arg(_ramBank);
            subtitle = subtitle.isEmpty() ? prefix : QStringLiteral("%1 · %2").arg(prefix, subtitle);
        }
        const QString text = subtitle.isEmpty()
            ? scene.title
            : QStringLiteral("%1\n%2").arg(scene.title, subtitle);
        auto* const item = new QListWidgetItem(text, _sceneListWidget);
        item->setData(Qt::UserRole, static_cast<int>(i));
        item->setToolTip(tr("Click to apply scene: %1").arg(subtitle));
    }
    FitListHeight(_sceneListWidget, 40, 170);
}

void ViceInspectorPanel::rebuildCharsetList()
{
    const QSignalBlocker blocker(_charsetListWidget);
    _charsetListWidget->clear();
    for (size_t i = 0U; i < _charsets.size(); ++i) {
        const vchar64::vice::CharsetDiscovery& charset = _charsets[i];
        QStringList tags;
        if (charset.isActiveVic) {
            tags.append(tr("Active"));
        }
        if (charset.referencedBy6502) {
            tags.append(tr("6502"));
        }
        tags.append(charset.multicolorHint ? tr("MC") : tr("HR"));
        if (charset.isHalfCharset) {
            tags.append(tr("128c"));
        }
        const QString label = QStringLiteral("%1  [%2]").arg(FormatHex4(charset.address), tags.join(QStringLiteral(" · ")));
        auto* const item = new QListWidgetItem(label, _charsetListWidget);
        item->setData(Qt::UserRole, static_cast<int>(i));
        item->setToolTip(tr("Charset @ %1 · Gap %2 · Entropy %3")
                .arg(FormatHex4(charset.address))
                .arg(charset.periodicityGap, 0, 'f', 3)
                .arg(charset.entropy, 0, 'f', 2));
    }
    FitListHeight(_charsetListWidget, kCharsetThumbPx + 8, 196);
}

void ViceInspectorPanel::rebuildPaletteList()
{
    const QSignalBlocker blocker(_paletteListWidget);
    _paletteListWidget->clear();
    for (size_t i = 0U; i < _paletteClusters.size(); ++i) {
        const vchar64::vice::VicRegisterCluster& cluster = _paletteClusters[i];
        std::vector<uint8_t> colors;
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
        QString label = FormatHex4(cluster.codeAddress);
        if (!colors.empty()) {
            QStringList values;
            for (const uint8_t color : colors) {
                values.append(QString::number(color));
            }
            label.append(tr(" · BG %1").arg(values.join(QStringLiteral(","))));
        } else if (cluster.d018.has_value()) {
            label.append(QStringLiteral(" · $D018=%1").arg(FormatHex2(*cluster.d018)));
        }
        auto* const item = new QListWidgetItem(RenderSwatchStripIcon(colors), label, _paletteListWidget);
        item->setData(Qt::UserRole, static_cast<int>(i));
    }
    _palettesSection->setVisible(!_paletteClusters.empty());
    FitListHeight(_paletteListWidget, 28, 120);
}

void ViceInspectorPanel::rebuildTilesetList()
{
    const QSignalBlocker blocker(_tilesetListWidget);
    _tilesetListWidget->clear();
    for (size_t i = 0U; i < _tilesets.size(); ++i) {
        const vchar64::vice::TilesetDiscovery& tileset = _tilesets[i];
        QString label;
        if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            const QString pattern = (tileset.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
                ? tr("%1-col Sheet").arg(tileset.tileInterleaved)
                : ((tileset.tileInterleaved <= 1)
                          ? tr("Linear")
                          : tr("Interleaved +%1").arg(tileset.tileInterleaved));
            label = tr("Formulaic %1x%2 · %3\nCS %4 · %5 tiles")
                        .arg(tileset.tileSize.width())
                        .arg(tileset.tileSize.height())
                        .arg(pattern, FormatHex4(tileset.charsetAddress))
                        .arg(tileset.tileCount);
        } else if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks) {
            label = tr("SEUCK %1 · %2x %3x%4\nCS %5 · Colors %6")
                        .arg(FormatHex4(tileset.address))
                        .arg(tileset.tileCount)
                        .arg(tileset.tileSize.width())
                        .arg(tileset.tileSize.height())
                        .arg(
                            FormatHex4(tileset.charsetAddress),
                            (tileset.tileColorRamAddress >= 0) ? FormatHex4(static_cast<unsigned int>(tileset.tileColorRamAddress)) : tr("auto"));
        } else if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kLiveScreenBlocks) {
            label = tr("Screen %1x%2 (%3 tiles)\nCS %4%5")
                        .arg(tileset.tileSize.width())
                        .arg(tileset.tileSize.height())
                        .arg(tileset.tileCount)
                        .arg(FormatHex4(tileset.charsetAddress))
                        .arg(tileset.isFormulaic ? tr(" · Formulaic") : QString());
        } else {
            label = tr("%1 · %2x %3x%4\nCS %5 · %6")
                        .arg(FormatHex4(tileset.address))
                        .arg(tileset.tileCount)
                        .arg(tileset.tileSize.width())
                        .arg(tileset.tileSize.height())
                        .arg(FormatHex4(tileset.charsetAddress), TileLayoutShortName(tileset.layout));
        }
        auto* const item = new QListWidgetItem(label, _tilesetListWidget);
        item->setData(Qt::UserRole, static_cast<int>(i));
    }
    _tilesetsEmptyHint->setVisible(_tilesets.empty());
    _tilesetListWidget->setVisible(!_tilesets.empty());
    FitListHeight(_tilesetListWidget, 44, 184);
}

void ViceInspectorPanel::rebuildMapList()
{
    const QSignalBlocker blocker(_mapCandidateListWidget);
    _mapCandidateListWidget->clear();
    _cropCandidateIndex = -1;
    for (size_t i = 0U; i < _mapDiscoveries.size(); ++i) {
        const vchar64::vice::MapDiscovery& map_discovery = _mapDiscoveries[i];
        QString label = QStringLiteral("%1 (%2x%3)")
                            .arg(FormatHex4(map_discovery.address))
                            .arg(map_discovery.width)
                            .arg(map_discovery.height);
        QStringList details;
        if (map_discovery.matchedLiveScreen) {
            // Structural SEUCK matches set matchedLiveScreen with a zero match ratio.
            if (map_discovery.screenMatchRatio > 0.0) {
                details.append(tr("Live Match %1%").arg(static_cast<int>(map_discovery.screenMatchRatio * 100.0 + 0.5)));
            } else {
                details.append(tr("Live Match"));
            }
            details.append(MapLayoutShortName(map_discovery.suggestedLayout));
        } else if (map_discovery.layoutInferred && map_discovery.suggestedLayout != vchar64::vice::ViceMapLayout::kRowMajor) {
            details.append(MapLayoutShortName(map_discovery.suggestedLayout));
        }
        if (map_discovery.is16BitLE) {
            details.append(tr("16-bit"));
        }
        if (map_discovery.isDuplicateHalf) {
            details.append(tr("Dup %1%").arg(static_cast<int>(map_discovery.nonDominantMatch * 100.0 + 0.5)));
            if (_cropCandidateIndex < 0) {
                _cropCandidateIndex = static_cast<int>(i);
            }
        }
        if (!details.isEmpty()) {
            label.append(QStringLiteral("\n%1").arg(details.join(QStringLiteral(" · "))));
        }
        auto* const item = new QListWidgetItem(label, _mapCandidateListWidget);
        item->setData(Qt::UserRole, static_cast<int>(i));
    }
    _mapsEmptyHint->setVisible(_mapDiscoveries.empty());
    _mapCandidateListWidget->setVisible(!_mapDiscoveries.empty());
    FitListHeight(_mapCandidateListWidget, 54, 210);
    updateDuplicateHalfCropChip();
}

void ViceInspectorPanel::rebuildBitmapList()
{
    const QSignalBlocker blocker(_bitmapListWidget);
    _bitmapListWidget->clear();
    for (size_t i = 0U; i < _bitmaps.size(); ++i) {
        const vchar64::vice::BitmapDiscovery& bitmap = _bitmaps[i];
        const QString label = QStringLiteral("%1 (%2)\nSR %3%4")
                                  .arg(
                                      FormatHex4(bitmap.address),
                                      bitmap.suggestedMulticolor ? tr("MC") : tr("HR"),
                                      FormatHex4(bitmap.screenRamAddress),
                                      bitmap.isActiveVic ? tr(" · Active") : QString());
        auto* const item = new QListWidgetItem(label, _bitmapListWidget);
        item->setData(Qt::UserRole, static_cast<int>(i));
    }
    _bitmapsEmptyHint->setVisible(_bitmaps.empty());
    _bitmapListWidget->setVisible(!_bitmaps.empty());
    FitListHeight(_bitmapListWidget, kBitmapThumbH + 10, 180);
}

void ViceInspectorPanel::updateDuplicateHalfCropChip()
{
    if (_duplicateHalfCropBtn == nullptr) {
        return;
    }
    if (_cropCandidateIndex < 0 || static_cast<size_t>(_cropCandidateIndex) >= _mapDiscoveries.size()) {
        _duplicateHalfCropBtn->setVisible(false);
        return;
    }
    const vchar64::vice::MapDiscovery& map_discovery = _mapDiscoveries[static_cast<size_t>(_cropCandidateIndex)];
    if (!map_discovery.isDuplicateHalf || !map_discovery.suggestedUniqueCrop.has_value()) {
        _duplicateHalfCropBtn->setVisible(false);
        return;
    }
    const QRect crop = *map_discovery.suggestedUniqueCrop;
    _duplicateHalfCropBtn->setText(
        tr("Crop Unique %1x%2 (%3 @ %4)")
            .arg(crop.width())
            .arg(crop.height())
            .arg(QString::number(static_cast<int>(map_discovery.nonDominantMatch * 100.0 + 0.5)) + QLatin1Char('%'), FormatHex4(map_discovery.address)));
    _duplicateHalfCropBtn->setVisible(true);
}

void ViceInspectorPanel::updateFormulaicControlsUi(uint8_t character_mode)
{
    if (_formulaicPatternCombo == nullptr || _tileInterleavedLabel == nullptr || _formulaicSummaryLabel == nullptr) {
        return;
    }
    const FormulaicPatternIndex pattern_index = FormulaicPatternFromComboIndex(
        _formulaicPatternCombo->currentIndex());
    const int tile_width = std::max(1, _tileWidthSpin->value());
    const int tile_height = std::max(1, _tileHeightSpin->value());
    const State::TileLayoutMode layout_mode = FormulaicLayoutModeForPattern(pattern_index);
    const int stride = (pattern_index == FormulaicPatternIndex::kLinear)
        ? 1
        : _tileInterleavedSpin->value();
    const int char_budget = vchar64::vice::FormulaicCharBudget(character_mode);
    const State::TileProperties tile_properties { QSize(tile_width, tile_height), stride, layout_mode, 0 };
    const int max_tiles = State::formulaMaxTiles(tile_properties, char_budget);

    if (pattern_index == FormulaicPatternIndex::kSheet) {
        _tileInterleavedLabel->setText(tr("Cols:"));
        _formulaicSummaryLabel->setText(
            tr("%1 tiles · %2-col sheet (+0, +1, +%2, ...)")
                .arg(max_tiles)
                .arg(stride));
    } else if (pattern_index == FormulaicPatternIndex::kInterleaved) {
        _tileInterleavedLabel->setText(tr("Stride:"));
        _formulaicSummaryLabel->setText(
            tr("%1 tiles · interleaved +%2 per cell")
                .arg(max_tiles)
                .arg(stride));
    } else {
        _tileInterleavedLabel->setText(tr("Stride:"));
        const int area = tile_width * tile_height;
        _formulaicSummaryLabel->setText(
            tr("%1 tiles · linear (%2t..%2t+%3)")
                .arg(max_tiles)
                .arg(area)
                .arg(std::max(0, area - 1)));
    }
}
