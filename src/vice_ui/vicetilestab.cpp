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

// ViceTilesTab implementation: Workspace Tab 2 supporting Standard 1x1 Chars,
// Arbitrary Tile Tables (1x1..16x16), and 40x25 Bitmap Picture Rip with
// synchronized Tab 1/Tab 2 upper bounds, collapsible Advanced RAM Options
// (Tile/Char Colors & Materials), and Map -> Tileset tile cross-linking.

#include "vice_ui/vicetilestab.h"

#include <algorithm>
#include <cstdint>
#include <optional>

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPoint>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include "state.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice_ui/viceuicommon.h"
#include "vice_ui/viceviewportcanvas.h"

namespace {

using ::vchar64::vice::ui::AlignAddressDown;
using ::vchar64::vice::ui::FormatHex2;
using ::vchar64::vice::ui::FormatHex4;
using ::vchar64::vice::ui::MakeHexSpinBox;

constexpr int kMaxCharsetOffset = 0xF800; // 65536 - 2048.
constexpr int kMaxScreenRamOffset = 0xFC00; // 65536 - 1024.
constexpr int kMaxUiTileDimension = 16;

// Maps Tab 2's tile-layout combo index to ViceTileLayout, defaulting to
// `kInterleavedRowMajor` for unrecognized indices.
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

// Formats and returns the C64 RAM address label for `tile_index` inside an
// arbitrary tile table rooted at `table_base_address`. Planar tables store
// plane 0 at stride 1 (`base + tile_index`), whereas interleaved layouts store
// `tile_width * tile_height` contiguous bytes per tile.
[[nodiscard]] QString FormatTileTableAddressLabel(
    int table_base_address,
    int tile_index,
    int tile_width,
    int tile_height,
    vchar64::vice::ViceTileLayout layout)
{
    const bool is_planar = (layout == vchar64::vice::ViceTileLayout::kPlanarRowMajor);
    const unsigned int byte_offset = is_planar
        ? static_cast<unsigned int>(tile_index)
        : static_cast<unsigned int>(tile_index)
            * static_cast<unsigned int>(tile_width)
            * static_cast<unsigned int>(tile_height);
    const unsigned int tile_address = (static_cast<unsigned int>(table_base_address) + byte_offset) & 0xFFFFU;
    if (is_planar) {
        return ViceTilesTab::tr("%1, plane 0").arg(FormatHex4(tile_address));
    }
    return FormatHex4(tile_address);
}

} // namespace

ViceTilesTab::ViceTilesTab(QWidget* parent)
    : QWidget(parent)
{
    buildUi();
    connectSignals();
}

ViceTilesTab::~ViceTilesTab() = default;

void ViceTilesTab::syncFromSession(
    vchar64::vice::ViceRipSession& session,
    bool allow_unaligned,
    bool valid_snapshot)
{
    _allowUnaligned = allow_unaligned;
    _validSnapshot = valid_snapshot;

    const vchar64::vice::ViceRipConfig& config = session.config();
    const State* const preview_state = session.previewState();
    const bool is_bitmap = config.pictureRipMode;
    const bool is_tile_table = !is_bitmap && config.useTileTable;

    const int max_charset_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
    const int max_screen_offset = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
    const int clamped_bitmap_offset = std::clamp(
        static_cast<int>(config.charsetOrBitmapAddress),
        0,
        max_charset_offset);
    const int clamped_screen_offset = std::clamp(
        static_cast<int>(config.screenRamAddress),
        0,
        max_screen_offset);

    {
        const QSignalBlocker standard_radio_blocker(_layoutStandardRadio);
        const QSignalBlocker tile_table_radio_blocker(_layoutTileTableRadio);
        const QSignalBlocker bitmap_radio_blocker(_layoutBitmapRadio);
        const QSignalBlocker tile_table_address_blocker(_tileTableAddrSpin);
        const QSignalBlocker tile_table_slider_blocker(_tileTableSlider);
        const QSignalBlocker tile_width_blocker(_tileWidthSpin);
        const QSignalBlocker tile_height_blocker(_tileHeightSpin);
        const QSignalBlocker tile_count_blocker(_tileCountSpin);
        const QSignalBlocker tile_layout_blocker(_tileLayoutCombo);
        const QSignalBlocker bitmap_address_blocker(_bitmapAddrSpin);
        const QSignalBlocker bitmap_screen_address_blocker(_bitmapScreenAddrSpin);
        const QSignalBlocker bitmap_hires_blocker(_bitmapHiResRadio);
        const QSignalBlocker bitmap_multicolor_blocker(_bitmapMulticolorRadio);
        const QSignalBlocker tile_color_ram_check_blocker(_tileColorRamCheck);
        const QSignalBlocker tile_color_ram_spin_blocker(_tileColorRamAddrSpin);
        const QSignalBlocker materials_ram_check_blocker(_materialsRamCheck);
        const QSignalBlocker materials_ram_spin_blocker(_materialsRamAddrSpin);
        const QSignalBlocker materials_high_nibble_blocker(_materialsHighNibbleCheck);

        if (is_bitmap) {
            _layoutBitmapRadio->setChecked(true);
            setActiveLayoutStackPage(2);
        } else if (is_tile_table) {
            _layoutTileTableRadio->setChecked(true);
            setActiveLayoutStackPage(1);
        } else {
            _layoutStandardRadio->setChecked(true);
            setActiveLayoutStackPage(0);
        }

        // Keep Tab 2 bitmap upper bounds strictly aligned with Tab 1 across all updates.
        _bitmapAddrSpin->setMaximum(max_charset_offset);
        _bitmapScreenAddrSpin->setMaximum(max_screen_offset);
        _bitmapAddrSpin->setValue(clamped_bitmap_offset);
        _bitmapScreenAddrSpin->setValue(clamped_screen_offset);

        const bool is_multicolor = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
            || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        _bitmapMulticolorRadio->setChecked(is_multicolor);
        _bitmapHiResRadio->setChecked(!is_multicolor);

        _tileTableAddrSpin->setValue(std::clamp(static_cast<int>(config.tileTableAddress), 0, 0xFFFF));
        _tileTableSlider->setValue(std::clamp(static_cast<int>(config.tileTableAddress), 0, 0xFFFF));
        if (valid_snapshot) {
            _tileWidthSpin->setValue(std::clamp(config.tileSize.width(), 1, kMaxUiTileDimension));
            _tileHeightSpin->setValue(std::clamp(config.tileSize.height(), 1, kMaxUiTileDimension));
        }
        _tileCountSpin->setValue(std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles));
        _tileLayoutCombo->setCurrentIndex(std::clamp(static_cast<int>(config.tileLayout), 0, 3));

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

    // Auto-expand Advanced RAM Options only on the rising edge of RAM tile colors
    // or materials so manually collapsing the drawer sticks across subsequent edits.
    if (!valid_snapshot) {
        _hadNonDefaultAdvanced = false;
    } else {
        const bool has_non_default_advanced = (config.tileOrCharColorRamAddress >= 0)
            || (config.charMaterialsRamAddress >= 0);
        if (has_non_default_advanced && !_hadNonDefaultAdvanced && !_advancedToggleBtn->isChecked()) {
            updateAdvancedDrawerUi(true);
        }
        _hadNonDefaultAdvanced = has_non_default_advanced;
    }

    // Update enabled states.
    _layoutStandardRadio->setEnabled(valid_snapshot);
    _layoutTileTableRadio->setEnabled(valid_snapshot);
    _layoutBitmapRadio->setEnabled(valid_snapshot);
    _tileTablePrevBtn->setEnabled(valid_snapshot);
    _tileTableAddrSpin->setEnabled(valid_snapshot);
    _tileTableNextBtn->setEnabled(valid_snapshot);
    _tileWidthSpin->setEnabled(valid_snapshot);
    _tileHeightSpin->setEnabled(valid_snapshot);
    _tileCountSpin->setEnabled(valid_snapshot);
    _tileLayoutCombo->setEnabled(valid_snapshot);
    _tileTableSlider->setEnabled(valid_snapshot);
    _tileColorRamCheck->setEnabled(valid_snapshot && !is_bitmap);
    _tileColorRamAddrSpin->setEnabled(valid_snapshot && !is_bitmap && _tileColorRamCheck->isChecked());
    _materialsRamCheck->setEnabled(valid_snapshot && !is_bitmap);
    _materialsRamAddrSpin->setEnabled(valid_snapshot && !is_bitmap && _materialsRamCheck->isChecked());
    _materialsHighNibbleCheck->setEnabled(valid_snapshot && !is_bitmap && _materialsRamCheck->isChecked());
    _bitmapAddrSpin->setEnabled(valid_snapshot);
    _bitmapScreenAddrSpin->setEnabled(valid_snapshot);
    _bitmapHiResRadio->setEnabled(valid_snapshot);
    _bitmapMulticolorRadio->setEnabled(valid_snapshot);

    if (!valid_snapshot || preview_state == nullptr) {
        clearPreview();
        return;
    }

    ViceViewportCanvas::ViewMode target_view_mode = ViceViewportCanvas::ViewMode::ScreenMap;
    if (is_tile_table) {
        target_view_mode = ViceViewportCanvas::ViewMode::Tileset;
        const State::TileProperties tile_properties = preview_state->getTileProperties();
        _tab2PreviewTitleLabel->setText(
            tr("Decoded Tileset (%1 tiles, %2x%3 chars)")
                .arg(preview_state->maxTiles())
                .arg(tile_properties.size.width())
                .arg(tile_properties.size.height()));
    } else if (is_bitmap) {
        target_view_mode = ViceViewportCanvas::ViewMode::Bitmap40x25;
        _tab2PreviewTitleLabel->setText(
            preview_state->isBitmapMulticolorMode()
                ? tr("40x25 Bitmap Multicolor Screen (160x200)")
                : tr("40x25 Bitmap Hi-Res Screen (320x200)"));
    } else {
        target_view_mode = ViceViewportCanvas::ViewMode::ScreenMap;
        _tab2PreviewTitleLabel->setText(tr("Standard 1x1 Screen Preview (40x25)"));
    }

    const bool mode_changed = (_tab2Preview->viewMode() != target_view_mode);
    const bool source_changed = (_tab2Preview->sourceState() != preview_state);
    _tab2Preview->setViewMode(target_view_mode);
    if (source_changed) {
        _tab2Preview->setSource(preview_state, &session.tileAtlasCache());
        _tab2Preview->zoomToFit();
    } else {
        _tab2Preview->refreshContent();
        if (mode_changed) {
            _tab2Preview->zoomToFit();
        }
    }
}

void ViceTilesTab::highlightTileIndex(int tile_index)
{
    if (_tab2Preview == nullptr) {
        return;
    }
    const State* const preview_state = _tab2Preview->sourceState();
    const int max_tiles = (preview_state != nullptr) ? std::max(1, preview_state->maxTiles()) : 256;
    const int clamped_tile = std::clamp(tile_index, 0, max_tiles - 1);
    _tab2Preview->setHighlightedTileIndex(clamped_tile, true);

    if (preview_state != nullptr && _layoutTileTableRadio->isChecked()) {
        const State::TileProperties tile_properties = preview_state->getTileProperties();
        const int tile_width = std::max(1, tile_properties.size.width());
        const int tile_height = std::max(1, tile_properties.size.height());
        const QString address_text = FormatTileTableAddressLabel(
            _tileTableAddrSpin->value(),
            clamped_tile,
            tile_width,
            tile_height,
            rememberedTileLayout());
        const QString tile_text = (clamped_tile > 0xFF)
            ? FormatHex4(static_cast<unsigned int>(clamped_tile))
            : FormatHex2(static_cast<unsigned int>(clamped_tile));
        _tab2HoverLabel->setText(tr("Selected: Tile #%1 (%2)").arg(tile_text, address_text));
    }
}

void ViceTilesTab::setGridVisible(bool visible)
{
    if (_tab2Preview != nullptr) {
        _tab2Preview->setGridVisible(visible);
    }
}

void ViceTilesTab::setCrtPreviewEnabled(bool enabled)
{
    if (_tab2Preview != nullptr) {
        _tab2Preview->setCrtPreviewEnabled(enabled);
    }
}

void ViceTilesTab::clearPreview()
{
    _hadNonDefaultAdvanced = false;
    if (_tab2Preview != nullptr) {
        _tab2Preview->setHighlightedCell(std::nullopt, false);
        _tab2Preview->setSource(nullptr, nullptr);
    }
    if (_tab2HoverLabel != nullptr) {
        _tab2HoverLabel->setText(tr("Alt+Wheel: scrub RAM"));
    }
}

int ViceTilesTab::rememberedTileTableAddress() const noexcept
{
    return (_tileTableAddrSpin != nullptr) ? _tileTableAddrSpin->value() : 0x3000;
}

QSize ViceTilesTab::rememberedTileSize() const noexcept
{
    const int tile_width = (_tileWidthSpin != nullptr) ? _tileWidthSpin->value() : 2;
    const int tile_height = (_tileHeightSpin != nullptr) ? _tileHeightSpin->value() : 2;
    return QSize(tile_width, tile_height);
}

int ViceTilesTab::rememberedTileCount() const noexcept
{
    return (_tileCountSpin != nullptr) ? _tileCountSpin->value() : 64;
}

vchar64::vice::ViceTileLayout ViceTilesTab::rememberedTileLayout() const noexcept
{
    return (_tileLayoutCombo != nullptr)
        ? TileLayoutForComboIndex(_tileLayoutCombo->currentIndex())
        : vchar64::vice::ViceTileLayout::kInterleavedRowMajor;
}

bool ViceTilesTab::isBitmapMulticolorChecked() const noexcept
{
    return (_bitmapMulticolorRadio != nullptr) && _bitmapMulticolorRadio->isChecked();
}

void ViceTilesTab::onTab2ScrubStepped(int delta_steps)
{
    if (!_validSnapshot || delta_steps == 0) {
        return;
    }
    if (_layoutTileTableRadio->isChecked()) {
        const int step = std::max(1, _tileTableAddrSpin->singleStep());
        _tileTableAddrSpin->setValue(std::clamp(
            _tileTableAddrSpin->value() + (delta_steps * step),
            _tileTableAddrSpin->minimum(),
            _tileTableAddrSpin->maximum()));
    } else if (_layoutBitmapRadio->isChecked()) {
        const int step = std::max(1, _bitmapAddrSpin->singleStep());
        _bitmapAddrSpin->setValue(std::clamp(
            _bitmapAddrSpin->value() + (delta_steps * step),
            _bitmapAddrSpin->minimum(),
            _bitmapAddrSpin->maximum()));
    } else {
        emit standardScreenScrubStepped(delta_steps);
    }
}

void ViceTilesTab::onTab2Hovered(const QPoint& cell)
{
    const State* const preview_state = _tab2Preview->sourceState();
    if (cell.x() < 0 || cell.y() < 0 || !_validSnapshot || preview_state == nullptr) {
        _tab2HoverLabel->setText(tr("Alt+Wheel: scrub RAM"));
        return;
    }

    if (_layoutTileTableRadio->isChecked()) {
        const State::TileProperties tile_properties = preview_state->getTileProperties();
        const int tile_width = std::max(1, tile_properties.size.width());
        const int tile_height = std::max(1, tile_properties.size.height());
        const int tile_columns = std::max(1, 32 / tile_width);
        const int tile_index = cell.y() * tile_columns + cell.x();
        if (tile_index < 0 || tile_index >= preview_state->maxTiles()) {
            _tab2HoverLabel->setText(tr("Alt+Wheel: scrub RAM"));
            return;
        }
        const QString address_text = FormatTileTableAddressLabel(
            _tileTableAddrSpin->value(),
            tile_index,
            tile_width,
            tile_height,
            rememberedTileLayout());
        const QString tile_text = (tile_index > 0xFF)
            ? FormatHex4(static_cast<unsigned int>(tile_index))
            : FormatHex2(static_cast<unsigned int>(tile_index));
        _tab2HoverLabel->setText(tr("Hover: Tile #%1 (%2)").arg(tile_text, address_text));
    } else {
        const QSize map_size = preview_state->getMapSize();
        if (cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
            _tab2HoverLabel->setText(tr("Alt+Wheel: scrub RAM"));
            return;
        }
        const int cell_index = cell.y() * map_size.width() + cell.x();
        _tab2HoverLabel->setText(
            tr("Hover: (%1,%2) Cell #%3").arg(cell.x()).arg(cell.y()).arg(cell_index));
    }
}

void ViceTilesTab::onAdvancedToggleChanged(bool expanded)
{
    updateAdvancedDrawerUi(expanded);
}

void ViceTilesTab::buildUi()
{
    auto* const main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(6, 6, 6, 6);
    main_layout->setSpacing(6);

    const QString compact_step_btn_style = QStringLiteral("QPushButton { min-width: 0px; padding: 2px 7px; }");

    auto* const radio_row = new QHBoxLayout();
    radio_row->setSpacing(10);
    radio_row->addWidget(new QLabel(tr("Layout:"), this));

    auto* const layout_group = new QButtonGroup(this);
    _layoutStandardRadio = new QRadioButton(tr("Standard 1x1 Chars"), this);
    _layoutStandardRadio->setObjectName(QStringLiteral("layoutStandardRadio"));
    _layoutTileTableRadio = new QRadioButton(tr("Tile Table (1x1..16x16)"), this);
    _layoutTileTableRadio->setObjectName(QStringLiteral("layoutTileTableRadio"));
    _layoutBitmapRadio = new QRadioButton(tr("Bitmap Picture (40x25)"), this);
    _layoutBitmapRadio->setObjectName(QStringLiteral("layoutBitmapRadio"));
    _layoutStandardRadio->setChecked(true);

    layout_group->addButton(_layoutStandardRadio, 0);
    layout_group->addButton(_layoutTileTableRadio, 1);
    layout_group->addButton(_layoutBitmapRadio, 2);

    _advancedToggleBtn = new QToolButton(this);
    _advancedToggleBtn->setObjectName(QStringLiteral("tilesAdvancedToggleButton"));
    _advancedToggleBtn->setText(tr("Advanced RAM Options"));
    _advancedToggleBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _advancedToggleBtn->setArrowType(Qt::RightArrow);
    _advancedToggleBtn->setCheckable(true);
    _advancedToggleBtn->setChecked(false);

    radio_row->addWidget(_layoutStandardRadio);
    radio_row->addWidget(_layoutTileTableRadio);
    radio_row->addWidget(_layoutBitmapRadio);
    radio_row->addStretch(1);
    radio_row->addWidget(_advancedToggleBtn);
    main_layout->addLayout(radio_row);

    _layoutControlsStack = new QStackedWidget(this);
    _layoutControlsStack->setObjectName(QStringLiteral("layoutControlsStack"));

    // Stack page 0: Standard 1x1 Chars.
    auto* const standard_page = new QWidget(_layoutControlsStack);
    auto* const standard_layout = new QHBoxLayout(standard_page);
    standard_layout->setContentsMargins(0, 2, 0, 2);
    auto* const standard_hint = new QLabel(
        tr("Using standard 1x1 characters from Charset & Screen. Pick Tile Table for multi-char game tiles (2x2..8x8) or Bitmap Picture for full-screen art."),
        standard_page);
    standard_hint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    standard_hint->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));
    standard_hint->setToolTip(standard_hint->text());
    standard_layout->addWidget(standard_hint, 1);
    _layoutControlsStack->addWidget(standard_page);

    // Stack page 1: Tile Table Scanner (1x1..16x16).
    auto* const tile_page = new QWidget(_layoutControlsStack);
    auto* const tile_layout = new QVBoxLayout(tile_page);
    tile_layout->setContentsMargins(0, 2, 0, 2);
    tile_layout->setSpacing(4);
    auto* const tile_row = new QHBoxLayout();
    tile_row->setSpacing(6);
    tile_row->addWidget(new QLabel(tr("Tile Table @:"), tile_page));
    _tileTablePrevBtn = new QPushButton(tr("<"), tile_page);
    _tileTablePrevBtn->setObjectName(QStringLiteral("tileTablePrevButton"));
    _tileTablePrevBtn->setStyleSheet(compact_step_btn_style);
    _tileTablePrevBtn->setToolTip(tr("Step tile table address backward ($40 bytes)"));
    _tileTableAddrSpin = MakeHexSpinBox(tile_page, QStringLiteral("tileTableAddrSpin"), 0xFFFF, 64, 0x3000);
    _tileTableNextBtn = new QPushButton(tr(">"), tile_page);
    _tileTableNextBtn->setObjectName(QStringLiteral("tileTableNextButton"));
    _tileTableNextBtn->setStyleSheet(compact_step_btn_style);
    _tileTableNextBtn->setToolTip(tr("Step tile table address forward ($40 bytes)"));
    _tileWidthSpin = new QSpinBox(tile_page);
    _tileWidthSpin->setObjectName(QStringLiteral("tileWidthSpin"));
    _tileWidthSpin->setRange(1, kMaxUiTileDimension);
    _tileWidthSpin->setValue(2);
    _tileWidthSpin->setPrefix(tr("W:"));
    _tileHeightSpin = new QSpinBox(tile_page);
    _tileHeightSpin->setObjectName(QStringLiteral("tileHeightSpin"));
    _tileHeightSpin->setRange(1, kMaxUiTileDimension);
    _tileHeightSpin->setValue(2);
    _tileHeightSpin->setPrefix(tr("H:"));
    _tileCountSpin = new QSpinBox(tile_page);
    _tileCountSpin->setObjectName(QStringLiteral("tileCountSpin"));
    _tileCountSpin->setRange(1, State::kMaxArbitraryTiles);
    _tileCountSpin->setValue(64);
    _tileCountSpin->setPrefix(tr("N:"));
    _tileLayoutCombo = new QComboBox(tile_page);
    _tileLayoutCombo->setObjectName(QStringLiteral("tileLayoutCombo"));
    _tileLayoutCombo->addItem(tr("Interleaved (Row-Major)"));
    _tileLayoutCombo->addItem(tr("Interleaved (Flip-Y)"));
    _tileLayoutCombo->addItem(tr("Interleaved (Col-Major)"));
    _tileLayoutCombo->addItem(tr("Planar (CharPad)"));
    tile_row->addWidget(_tileTablePrevBtn);
    tile_row->addWidget(_tileTableAddrSpin);
    tile_row->addWidget(_tileTableNextBtn);
    tile_row->addWidget(_tileWidthSpin);
    tile_row->addWidget(_tileHeightSpin);
    tile_row->addWidget(_tileCountSpin);
    tile_row->addWidget(new QLabel(tr("Layout:"), tile_page));
    tile_row->addWidget(_tileLayoutCombo);
    tile_row->addStretch(1);
    tile_layout->addLayout(tile_row);

    _tileTableSlider = new QSlider(Qt::Horizontal, tile_page);
    _tileTableSlider->setObjectName(QStringLiteral("tileTableSlider"));
    _tileTableSlider->setRange(0, 0xFFFF);
    _tileTableSlider->setSingleStep(64);
    _tileTableSlider->setPageStep(64);
    _tileTableSlider->setValue(0x3000);
    tile_layout->addWidget(_tileTableSlider);
    _layoutControlsStack->addWidget(tile_page);

    // Stack page 2: 40x25 Bitmap Picture Rip.
    auto* const bitmap_page = new QWidget(_layoutControlsStack);
    auto* const bitmap_layout = new QHBoxLayout(bitmap_page);
    bitmap_layout->setContentsMargins(0, 2, 0, 2);
    bitmap_layout->setSpacing(8);
    bitmap_layout->addWidget(new QLabel(tr("Bitmap @:"), bitmap_page));
    _bitmapAddrSpin = MakeHexSpinBox(bitmap_page, QStringLiteral("bitmapAddrSpin"), kMaxCharsetOffset, 0x2000, 0x2000);
    bitmap_layout->addWidget(_bitmapAddrSpin);
    bitmap_layout->addWidget(new QLabel(tr("Screen @:"), bitmap_page));
    _bitmapScreenAddrSpin = MakeHexSpinBox(bitmap_page, QStringLiteral("bitmapScreenAddrSpin"), kMaxScreenRamOffset, 0x0400, 0x0400);
    bitmap_layout->addWidget(_bitmapScreenAddrSpin);

    auto* const bitmap_mode_group = new QButtonGroup(bitmap_page);
    _bitmapHiResRadio = new QRadioButton(tr("Hi-Res (320x200)"), bitmap_page);
    _bitmapHiResRadio->setObjectName(QStringLiteral("bitmapHiResRadio"));
    _bitmapMulticolorRadio = new QRadioButton(tr("Multicolor (160x200)"), bitmap_page);
    _bitmapMulticolorRadio->setObjectName(QStringLiteral("bitmapMulticolorRadio"));
    _bitmapHiResRadio->setChecked(true);
    bitmap_mode_group->addButton(_bitmapHiResRadio, 0);
    bitmap_mode_group->addButton(_bitmapMulticolorRadio, 1);
    bitmap_layout->addWidget(_bitmapHiResRadio);
    bitmap_layout->addWidget(_bitmapMulticolorRadio);
    bitmap_layout->addStretch(1);
    _layoutControlsStack->addWidget(bitmap_page);

    _layoutControlsStack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    setActiveLayoutStackPage(0);
    main_layout->addWidget(_layoutControlsStack);

    // Collapsible Advanced RAM Options drawer (always instantiated so findChild resolves all controls).
    _advancedDrawer = new QFrame(this);
    _advancedDrawer->setObjectName(QStringLiteral("tilesAdvancedDrawer"));
    static_cast<QFrame*>(_advancedDrawer)->setFrameShape(QFrame::StyledPanel);
    auto* const attributes_row = new QHBoxLayout(_advancedDrawer);
    attributes_row->setContentsMargins(8, 4, 8, 4);
    attributes_row->setSpacing(6);

    _tileColorRamCheck = new QCheckBox(tr("Tile/Char Colors @"), _advancedDrawer);
    _tileColorRamCheck->setObjectName(QStringLiteral("tileColorRamCheck"));
    _tileColorRamCheck->setToolTip(
        tr("Read per-tile (One Per Tile) or per-char (Per Char Charset RAM) 4-bit colors from a RAM address"));
    _tileColorRamAddrSpin = MakeHexSpinBox(_advancedDrawer, QStringLiteral("tileColorRamAddrSpin"), 0xFFFF, 256, 0x3800);

    _materialsRamCheck = new QCheckBox(tr("Materials @"), _advancedDrawer);
    _materialsRamCheck->setObjectName(QStringLiteral("materialsRamCheck"));
    _materialsRamCheck->setToolTip(tr("Read 256 4-bit character materials (0..15) from a RAM address"));
    _materialsRamAddrSpin = MakeHexSpinBox(_advancedDrawer, QStringLiteral("materialsRamAddrSpin"), 0xFFFF, 256, 0x3800);
    _materialsHighNibbleCheck = new QCheckBox(tr("High Nibble (bits 4-7)"), _advancedDrawer);
    _materialsHighNibbleCheck->setObjectName(QStringLiteral("materialsHighNibbleCheck"));
    _materialsHighNibbleCheck->setToolTip(
        tr("Extract materials from bits 4-7 (CharPad-style packed color+material attribute byte)"));

    attributes_row->addWidget(_tileColorRamCheck);
    attributes_row->addWidget(_tileColorRamAddrSpin);
    attributes_row->addWidget(_materialsRamCheck);
    attributes_row->addWidget(_materialsRamAddrSpin);
    attributes_row->addWidget(_materialsHighNibbleCheck);
    attributes_row->addStretch(1);
    _advancedDrawer->setVisible(false);
    main_layout->addWidget(_advancedDrawer);

    // Tab 2 live preview header + free-camera ViceViewportCanvas.
    auto* const tab2_header = new QHBoxLayout();
    tab2_header->setSpacing(6);
    _tab2PreviewTitleLabel = new QLabel(tr("Screen Preview (40x25)"), this);
    _tab2PreviewTitleLabel->setObjectName(QStringLiteral("tab2PreviewTitleLabel"));
    _tab2PreviewTitleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _tab2HoverLabel = new QLabel(tr("Alt+Wheel: scrub RAM"), this);
    _tab2HoverLabel->setObjectName(QStringLiteral("tab2HoverLabel"));
    _tab2HoverLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _tab2HoverLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    _tab2HoverLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));

    tab2_header->addWidget(_tab2PreviewTitleLabel, 1);
    tab2_header->addWidget(_tab2HoverLabel, 1);
    main_layout->addLayout(tab2_header);

    _tab2Preview = new ViceViewportCanvas(this);
    _tab2Preview->setObjectName(QStringLiteral("tab2Preview"));
    _tab2Preview->setViewMode(ViceViewportCanvas::ViewMode::ScreenMap);
    _tab2Preview->setAddressScrubEnabled(true);
    _tab2Preview->setMinimumSize(180, 120);
    main_layout->addWidget(_tab2Preview, 1);
}

void ViceTilesTab::connectSignals()
{
    connect(_layoutStandardRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            setActiveLayoutStackPage(0);
            emit layoutModeChanged(LayoutMode::kStandard);
        }
    });
    connect(_layoutTileTableRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            setActiveLayoutStackPage(1);
            emit layoutModeChanged(LayoutMode::kTileTable);
        }
    });
    connect(_layoutBitmapRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            setActiveLayoutStackPage(2);
            emit layoutModeChanged(LayoutMode::kBitmap);
        }
    });

    connect(_tileTablePrevBtn, &QPushButton::clicked, this, [this]() {
        const int step = std::max(1, _tileTableAddrSpin->singleStep());
        _tileTableAddrSpin->setValue(std::clamp(
            _tileTableAddrSpin->value() - step,
            _tileTableAddrSpin->minimum(),
            _tileTableAddrSpin->maximum()));
    });
    connect(_tileTableNextBtn, &QPushButton::clicked, this, [this]() {
        const int step = std::max(1, _tileTableAddrSpin->singleStep());
        _tileTableAddrSpin->setValue(std::clamp(
            _tileTableAddrSpin->value() + step,
            _tileTableAddrSpin->minimum(),
            _tileTableAddrSpin->maximum()));
    });
    connect(_tileTableAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        {
            const QSignalBlocker slider_blocker(_tileTableSlider);
            _tileTableSlider->setValue(value);
        }
        emit tileTableAddressChanged(value);
    });
    connect(_tileTableSlider, &QSlider::sliderMoved, this, [this](int value) {
        const int step = std::max(1, _tileTableAddrSpin->singleStep());
        const int target = AlignAddressDown(value, step, _tileTableAddrSpin->maximum());
        {
            const QSignalBlocker spin_blocker(_tileTableAddrSpin);
            _tileTableAddrSpin->setValue(target);
        }
        emit tileTableAddressDragged(target);
    });
    connect(_tileTableSlider, &QSlider::sliderReleased, this, [this]() {
        if (_tileTableSlider->value() != _tileTableAddrSpin->value()) {
            const QSignalBlocker slider_blocker(_tileTableSlider);
            _tileTableSlider->setValue(_tileTableAddrSpin->value());
        }
        emit addressDragFinished();
    });
    connect(_tileTableSlider, &QSlider::valueChanged, this, [this](int value) {
        if (_tileTableSlider->isSliderDown()) {
            return;
        }
        const int step = std::max(1, _tileTableAddrSpin->singleStep());
        const int target = AlignAddressDown(value, step, _tileTableAddrSpin->maximum());
        if (_tileTableSlider->value() != target) {
            const QSignalBlocker slider_blocker(_tileTableSlider);
            _tileTableSlider->setValue(target);
        }
        _tileTableAddrSpin->setValue(target);
    });

    const auto emit_tile_geometry = [this]() {
        emit tileGeometryChanged(
            QSize(_tileWidthSpin->value(), _tileHeightSpin->value()),
            _tileCountSpin->value(),
            TileLayoutForComboIndex(_tileLayoutCombo->currentIndex()));
    };
    connect(_tileWidthSpin, qOverload<int>(&QSpinBox::valueChanged), this, [emit_tile_geometry](int) {
        emit_tile_geometry();
    });
    connect(_tileHeightSpin, qOverload<int>(&QSpinBox::valueChanged), this, [emit_tile_geometry](int) {
        emit_tile_geometry();
    });
    connect(_tileCountSpin, qOverload<int>(&QSpinBox::valueChanged), this, [emit_tile_geometry](int) {
        emit_tile_geometry();
    });
    connect(_tileLayoutCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [emit_tile_geometry](int) {
        emit_tile_geometry();
    });

    connect(_bitmapAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ViceTilesTab::bitmapAddressChanged);
    connect(_bitmapAddrSpin, &QSpinBox::editingFinished, this, [this]() {
        if (!_allowUnaligned) {
            const int aligned = AlignAddressDown(_bitmapAddrSpin->value(), 2048, kMaxCharsetOffset);
            if (aligned != _bitmapAddrSpin->value()) {
                _bitmapAddrSpin->setValue(aligned);
            }
        }
    });
    connect(_bitmapScreenAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ViceTilesTab::bitmapScreenAddressChanged);
    connect(_bitmapScreenAddrSpin, &QSpinBox::editingFinished, this, [this]() {
        if (!_allowUnaligned) {
            const int aligned = AlignAddressDown(_bitmapScreenAddrSpin->value(), 1024, kMaxScreenRamOffset);
            if (aligned != _bitmapScreenAddrSpin->value()) {
                _bitmapScreenAddrSpin->setValue(aligned);
            }
        }
    });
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

    connect(_advancedToggleBtn, &QToolButton::toggled, this, &ViceTilesTab::onAdvancedToggleChanged);
    connect(_tileColorRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _tileColorRamAddrSpin->setEnabled(_validSnapshot && !_layoutBitmapRadio->isChecked() && checked);
        emit tileColorRamChanged(checked, _tileColorRamAddrSpin->value());
    });
    connect(_tileColorRamAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        if (_tileColorRamCheck->isChecked()) {
            emit tileColorRamChanged(true, value);
        }
    });
    connect(_materialsRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        const bool enabled = _validSnapshot && !_layoutBitmapRadio->isChecked() && checked;
        _materialsRamAddrSpin->setEnabled(enabled);
        _materialsHighNibbleCheck->setEnabled(enabled);
        emit materialsRamChanged(checked, _materialsRamAddrSpin->value(), _materialsHighNibbleCheck->isChecked());
    });
    connect(_materialsRamAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        if (_materialsRamCheck->isChecked()) {
            emit materialsRamChanged(true, value, _materialsHighNibbleCheck->isChecked());
        }
    });
    connect(_materialsHighNibbleCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (_materialsRamCheck->isChecked()) {
            emit materialsRamChanged(true, _materialsRamAddrSpin->value(), checked);
        }
    });

    connect(_tab2Preview, &ViceViewportCanvas::addressScrubStepped, this, &ViceTilesTab::onTab2ScrubStepped);
    connect(_tab2Preview, &ViceViewportCanvas::hoveredCellChanged, this, &ViceTilesTab::onTab2Hovered);
}

void ViceTilesTab::setActiveLayoutStackPage(int page_index)
{
    if (_layoutControlsStack == nullptr) {
        return;
    }
    for (int index = 0; index < _layoutControlsStack->count(); ++index) {
        if (QWidget* const page = _layoutControlsStack->widget(index)) {
            const bool is_active = (index == page_index);
            page->setSizePolicy(
                is_active ? QSizePolicy::Expanding : QSizePolicy::Ignored,
                is_active ? QSizePolicy::Maximum : QSizePolicy::Ignored);
        }
    }
    _layoutControlsStack->setCurrentIndex(page_index);
    _layoutControlsStack->updateGeometry();
}

void ViceTilesTab::updateAdvancedDrawerUi(bool expanded)
{
    if (_advancedToggleBtn != nullptr) {
        const QSignalBlocker blocker(_advancedToggleBtn);
        _advancedToggleBtn->setChecked(expanded);
        _advancedToggleBtn->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    }
    if (_advancedDrawer != nullptr) {
        _advancedDrawer->setVisible(expanded);
    }
}
