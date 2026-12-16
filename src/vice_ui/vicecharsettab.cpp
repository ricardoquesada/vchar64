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

// ViceCharsetTab implementation: Workspace Tab 1 hosting side-by-side
// free-camera Charset (16x16) and Screen RAM ViceViewportCanvas previews, VIC
// Bank quick pills, clickable VIC palette swatches, and a collapsible Advanced
// RAM Options drawer.

#include "vice_ui/vicecharsettab.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QString>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include "colorrectwidget.h"
#include "state.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/viceuicommon.h"
#include "vice_ui/viceviewportcanvas.h"

namespace {

using ::vchar64::vice::ui::AlignAddressDown;
using ::vchar64::vice::ui::FormatHex2;
using ::vchar64::vice::ui::FormatHex4;
using ::vchar64::vice::ui::MakeHexSpinBox;
using ::vchar64::vice::ui::MakeSwatchWidget;

constexpr int kMaxCharsetOffset = 0xF800; // 65536 - 2048.
constexpr int kMaxScreenRamOffset = 0xFC00; // 65536 - 1024.

// Resets a step combo, address spinbox, and slider back to its VIC-II aligned
// step without emitting change signals.
void ResetAddressStepToAligned(
    QComboBox* step_combo,
    QSpinBox* address_spin,
    QSlider* slider,
    int aligned_step)
{
    const QSignalBlocker combo_blocker(step_combo);
    step_combo->setCurrentIndex(0);
    address_spin->setSingleStep(aligned_step);
    slider->setSingleStep(aligned_step);
    slider->setPageStep(aligned_step);
}

} // namespace

ViceCharsetTab::ViceCharsetTab(QWidget* parent)
    : QWidget(parent)
{
    buildUi();
    connectSignals();
}

ViceCharsetTab::~ViceCharsetTab() = default;

void ViceCharsetTab::syncFromSession(
    vchar64::vice::ViceRipSession& session,
    bool allow_unaligned,
    bool valid_snapshot)
{
    _allowUnaligned = allow_unaligned;
    _validSnapshot = valid_snapshot;

    const vchar64::vice::ViceRipConfig& config = session.config();
    const State* const preview_state = session.previewState();
    const bool is_bitmap = config.pictureRipMode;
    const bool is_custom_map = !is_bitmap && (config.mapRamAddress >= 0);

    const int max_charset_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
    const int max_screen_offset = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
    const int clamped_charset_offset = std::clamp(
        static_cast<int>(config.charsetOrBitmapAddress),
        0,
        max_charset_offset);
    const int clamped_screen_offset = std::clamp(
        static_cast<int>(config.screenRamAddress),
        0,
        max_screen_offset);

    {
        const QSignalBlocker unaligned_blocker(_allowUnalignedCheck);
        const QSignalBlocker charset_spin_blocker(_charsetAddrSpin);
        const QSignalBlocker charset_slider_blocker(_charsetSlider);
        const QSignalBlocker screen_spin_blocker(_screenAddrSpin);
        const QSignalBlocker screen_slider_blocker(_screenSlider);
        const QSignalBlocker char_mode_blocker(_charModeCombo);
        const QSignalBlocker foreground_mode_blocker(_fgModeCombo);
        const QSignalBlocker color_ram_check_blocker(_customColorRamCheck);
        const QSignalBlocker color_ram_spin_blocker(_colorRamAddrSpin);

        _allowUnalignedCheck->setChecked(_allowUnaligned);
        _charsetAddrSpin->setMaximum(max_charset_offset);
        _charsetSlider->setMaximum(max_charset_offset);
        _screenAddrSpin->setMaximum(max_screen_offset);
        _screenSlider->setMaximum(max_screen_offset);

        if (!_allowUnaligned) {
            ResetAddressStepToAligned(_charsetStepCombo, _charsetAddrSpin, _charsetSlider, 2048);
            ResetAddressStepToAligned(_screenStepCombo, _screenAddrSpin, _screenSlider, 1024);
        }

        _charsetAddrSpin->setValue(clamped_charset_offset);
        _charsetSlider->setValue(clamped_charset_offset);
        _screenAddrSpin->setValue(clamped_screen_offset);
        _screenSlider->setValue(clamped_screen_offset);

        if (is_bitmap) {
            const bool is_bitmap_multicolor = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
                || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
            _charModeCombo->setCurrentIndex(is_bitmap_multicolor ? 1 : 0);
        } else {
            _charModeCombo->setCurrentIndex(std::clamp(static_cast<int>(config.characterMode), 0, 2));
        }

        const State::ForegroundColorMode foreground_mode = (config.foregroundColorMode <= static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF))
            ? static_cast<State::ForegroundColorMode>(config.foregroundColorMode)
            : State::FOREGROUND_COLOR_PER_CHAR;
        _fgModeCombo->setCurrentIndex(vchar64::vice::LegacyComboIndexForForegroundMode(foreground_mode));

        const bool has_custom_color_ram = (config.colorRamAddress >= 0);
        _customColorRamCheck->setChecked(has_custom_color_ram);
        if (has_custom_color_ram) {
            _colorRamAddrSpin->setValue(std::clamp(config.colorRamAddress, 0, 0xFFFF));
        }
    }

    // Auto-expand Advanced RAM Options only on the rising edge of a non-default
    // option so users can collapse the drawer without subsequent edits re-opening it.
    if (!valid_snapshot) {
        _hadNonDefaultAdvanced = false;
    } else {
        const bool has_non_default_advanced = _allowUnaligned || (config.colorRamAddress >= 0);
        if (has_non_default_advanced && !_hadNonDefaultAdvanced && !_advancedToggleBtn->isChecked()) {
            updateAdvancedDrawerUi(true);
        }
        _hadNonDefaultAdvanced = has_non_default_advanced;
    }

    // Sync VIC Bank quick pills from Screen RAM's 16 KiB bank.
    const int current_bank = (clamped_screen_offset >> 14) & 0x03;
    for (size_t bank_index = 0U; bank_index < _vicBankBtns.size(); ++bank_index) {
        const QSignalBlocker blocker(_vicBankBtns[bank_index]);
        _vicBankBtns[bank_index]->setChecked(static_cast<int>(bank_index) == current_bank);
    }

    // Sync clickable palette swatches from effective VIC registers and global foreground,
    // showing only the swatches relevant to the active video mode.
    const std::array<uint8_t, 64> vic_registers = session.effectiveVicRegisters();
    const uint8_t effective_foreground = vchar64::vice::EffectiveGlobalForeground(session.paletteOverrides());
    _swatchBg->setColorIndex(static_cast<int>(vic_registers[0x21U] & 0x0FU));
    _swatchMc1->setColorIndex(static_cast<int>(vic_registers[0x22U] & 0x0FU));
    _swatchMc2->setColorIndex(static_cast<int>(vic_registers[0x23U] & 0x0FU));
    _swatchBg3->setColorIndex(static_cast<int>(vic_registers[0x24U] & 0x0FU));
    _swatchFg->setColorIndex(static_cast<int>(effective_foreground & 0x0FU));

    const bool is_multicolor_text = !is_bitmap
        && (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
    const bool is_ecm_text = !is_bitmap
        && (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
    const bool show_mc12 = is_multicolor_text || is_ecm_text;
    const bool show_bg3 = is_ecm_text;
    const bool show_fg = !is_bitmap;

    _labelBg->setText(is_ecm_text ? tr("BG0:") : tr("BG:"));
    _labelMc1->setText(is_ecm_text ? tr("BG1:") : tr("MC1:"));
    _labelMc2->setText(is_ecm_text ? tr("BG2:") : tr("MC2:"));
    _labelMc1->setVisible(show_mc12);
    _swatchMc1->setVisible(show_mc12);
    _labelMc2->setVisible(show_mc12);
    _swatchMc2->setVisible(show_mc12);
    _labelBg3->setVisible(show_bg3);
    _swatchBg3->setVisible(show_bg3);
    _labelFg->setVisible(show_fg);
    _swatchFg->setVisible(show_fg);

    // Update enabled states across all controls.
    _charsetPrevBtn->setEnabled(valid_snapshot);
    _charsetAddrSpin->setEnabled(valid_snapshot);
    _charsetNextBtn->setEnabled(valid_snapshot);
    _charsetStepCombo->setEnabled(valid_snapshot);
    _charsetSlider->setEnabled(valid_snapshot);
    _screenPrevBtn->setEnabled(valid_snapshot);
    _screenAddrSpin->setEnabled(valid_snapshot);
    _screenNextBtn->setEnabled(valid_snapshot);
    _screenStepCombo->setEnabled(valid_snapshot);
    _screenSlider->setEnabled(valid_snapshot);
    _displayGridCheck->setEnabled(valid_snapshot);
    _displayCrtCheck->setEnabled(valid_snapshot);
    _charModeCombo->setEnabled(valid_snapshot && !is_bitmap);
    _fgModeCombo->setEnabled(valid_snapshot && !is_bitmap);
    _customColorRamCheck->setEnabled(valid_snapshot);
    _colorRamAddrSpin->setEnabled(valid_snapshot && _customColorRamCheck->isChecked());
    for (QPushButton* const bank_button : _vicBankBtns) {
        bank_button->setEnabled(valid_snapshot);
    }
    _allowUnalignedCheck->setEnabled(valid_snapshot);
    _swatchBg->setEnabled(valid_snapshot);
    _swatchMc1->setEnabled(valid_snapshot);
    _swatchMc2->setEnabled(valid_snapshot);
    _swatchBg3->setEnabled(valid_snapshot);
    _swatchFg->setEnabled(valid_snapshot);
    _resetColorsBtn->setEnabled(valid_snapshot);

    // Bind preview state and atlas cache to both canvases and refresh headers.
    if (!valid_snapshot || preview_state == nullptr) {
        clearPreviews();
        return;
    }

    _bitmapCharsetHintLabel->setVisible(preview_state->isBitmapMode());
    const QSize map_size = preview_state->getMapSize();
    const State::TileProperties tile_properties = preview_state->getTileProperties();
    if (preview_state->isBitmapMode()) {
        _screenTitleLabel->setText(tr("Bitmap Screen (40x25)"));
    } else if (preview_state->isArbitraryTileLayout()) {
        _screenTitleLabel->setText(
            tr("Tile Map (%1x%2, %3x%4 tiles)")
                .arg(map_size.width())
                .arg(map_size.height())
                .arg(tile_properties.size.width())
                .arg(tile_properties.size.height()));
    } else {
        _screenTitleLabel->setText(
            tr("Screen RAM (%1x%2)").arg(map_size.width()).arg(map_size.height()));
    }

    _screenPreview->setCustomMapActive(is_custom_map);

    if (_charsetPreview->sourceState() != preview_state) {
        _charsetPreview->setSource(preview_state, &session.tileAtlasCache());
        _charsetPreview->zoomToFit();
    } else {
        _charsetPreview->refreshContent();
    }

    if (_screenPreview->sourceState() != preview_state) {
        _screenPreview->setSource(preview_state, &session.tileAtlasCache());
        _screenPreview->zoomToFit();
    } else {
        _screenPreview->refreshContent();
    }
}

void ViceCharsetTab::setGridVisible(bool visible)
{
    if (_displayGridCheck != nullptr) {
        const QSignalBlocker blocker(_displayGridCheck);
        _displayGridCheck->setChecked(visible);
    }
    if (_charsetPreview != nullptr) {
        _charsetPreview->setGridVisible(visible);
    }
    if (_screenPreview != nullptr) {
        _screenPreview->setGridVisible(visible);
    }
}

void ViceCharsetTab::setCrtPreviewEnabled(bool enabled)
{
    if (_displayCrtCheck != nullptr) {
        const QSignalBlocker blocker(_displayCrtCheck);
        _displayCrtCheck->setChecked(enabled);
    }
    if (_charsetPreview != nullptr) {
        _charsetPreview->setCrtPreviewEnabled(enabled);
    }
    if (_screenPreview != nullptr) {
        _screenPreview->setCrtPreviewEnabled(enabled);
    }
}

void ViceCharsetTab::highlightCharIndex(int char_index)
{
    if (_charsetPreview == nullptr) {
        return;
    }
    const int clamped_char = std::clamp(char_index, 0, 255);
    _charsetPreview->setHighlightedTileIndex(clamped_char, true);
    const unsigned int char_address = (static_cast<unsigned int>(_charsetAddrSpin->value())
                                          + static_cast<unsigned int>(clamped_char) * 8U)
        & 0xFFFFU;
    _charsetHoverLabel->setText(
        tr("Selected: Char #%1 (%2)")
            .arg(FormatHex2(static_cast<unsigned int>(clamped_char)), FormatHex4(char_address)));
}

void ViceCharsetTab::clearPreviews()
{
    _hadNonDefaultAdvanced = false;
    if (_charsetPreview != nullptr) {
        _charsetPreview->setHighlightedCell(std::nullopt, false);
        _charsetPreview->setSource(nullptr, nullptr);
    }
    if (_screenPreview != nullptr) {
        _screenPreview->setSource(nullptr, nullptr);
    }
    if (_bitmapCharsetHintLabel != nullptr) {
        _bitmapCharsetHintLabel->setVisible(false);
    }
    if (_charsetHoverLabel != nullptr) {
        _charsetHoverLabel->setText(tr("Alt+Wheel: scrub RAM"));
    }
    if (_screenHoverLabel != nullptr) {
        _screenHoverLabel->setText(tr("Click cell to inspect glyph"));
    }
}

void ViceCharsetTab::onCharsetStepChanged(int index)
{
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
    emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
    if (step < 2048 && !_allowUnaligned) {
        _allowUnalignedCheck->setChecked(true);
    }
}

void ViceCharsetTab::onScreenStepChanged(int index)
{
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
    emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
    if (step < 1024 && !_allowUnaligned) {
        _allowUnalignedCheck->setChecked(true);
    }
}

void ViceCharsetTab::onCharsetScrubStepped(int delta_steps)
{
    if (!_validSnapshot || delta_steps == 0) {
        return;
    }
    emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
    const int step = std::max(1, _charsetAddrSpin->singleStep());
    const int next_address = std::clamp(
        _charsetAddrSpin->value() + (delta_steps * step),
        _charsetAddrSpin->minimum(),
        _charsetAddrSpin->maximum());
    _charsetAddrSpin->setValue(next_address);
}

void ViceCharsetTab::onScreenScrubStepped(int delta_steps)
{
    if (!_validSnapshot || delta_steps == 0) {
        return;
    }
    emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
    const int step = std::max(1, _screenAddrSpin->singleStep());
    const int next_address = std::clamp(
        _screenAddrSpin->value() + (delta_steps * step),
        _screenAddrSpin->minimum(),
        _screenAddrSpin->maximum());
    _screenAddrSpin->setValue(next_address);
}

void ViceCharsetTab::onCharsetHovered(const QPoint& cell)
{
    const State* const preview_state = _charsetPreview->sourceState();
    if (cell.x() < 0 || cell.y() < 0 || !_validSnapshot || preview_state == nullptr) {
        _charsetHoverLabel->setText(tr("Alt+Wheel: scrub RAM"));
        return;
    }

    const int char_index = std::clamp(cell.y() * 16 + cell.x(), 0, 255);
    const unsigned int char_address = (static_cast<unsigned int>(_charsetAddrSpin->value())
                                          + static_cast<unsigned int>(char_index) * 8U)
        & 0xFFFFU;
    _charsetHoverLabel->setText(
        tr("Hover: Char #%1 (%2)")
            .arg(FormatHex2(static_cast<unsigned int>(char_index)), FormatHex4(char_address)));
}

void ViceCharsetTab::onScreenHovered(const QPoint& cell)
{
    const State* const preview_state = _screenPreview->sourceState();
    if (cell.x() < 0 || cell.y() < 0 || !_validSnapshot || preview_state == nullptr) {
        _screenHoverLabel->setText(tr("Click cell to inspect glyph"));
        return;
    }

    const QSize map_size = preview_state->getMapSize();
    if (cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
        _screenHoverLabel->setText(tr("Click cell to inspect glyph"));
        return;
    }

    const size_t offset = static_cast<size_t>(cell.y()) * static_cast<size_t>(map_size.width())
        + static_cast<size_t>(cell.x());
    const State::MapBuffer& map_cells = preview_state->map();
    const State::ColorMapBuffer& color_cells = preview_state->colorMap();
    if (offset >= map_cells.size()) {
        _screenHoverLabel->setText(tr("Click cell to inspect glyph"));
        return;
    }

    const unsigned int tile_value = static_cast<unsigned int>(map_cells[offset]);
    const unsigned int color_value = (offset < color_cells.size())
        ? static_cast<unsigned int>(color_cells[offset] & 0x0FU)
        : static_cast<unsigned int>(State::TILE_COLORS_DEFAULT);
    const QString tile_text = (tile_value > 0xFFU) ? FormatHex4(tile_value) : FormatHex2(tile_value);
    _screenHoverLabel->setText(
        tr("Hover: (%1,%2) Tile #%3 Color %4")
            .arg(cell.x())
            .arg(cell.y())
            .arg(tile_text, FormatHex2(color_value)));
}

void ViceCharsetTab::onScreenCellActivated(const QPoint& cell)
{
    const State* const preview_state = _screenPreview->sourceState();
    if (cell.x() < 0 || cell.y() < 0 || !_validSnapshot || preview_state == nullptr) {
        return;
    }
    const QSize map_size = preview_state->getMapSize();
    if (cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
        return;
    }
    const size_t offset = static_cast<size_t>(cell.y()) * static_cast<size_t>(map_size.width())
        + static_cast<size_t>(cell.x());
    const State::MapBuffer& map_cells = preview_state->map();
    if (offset >= map_cells.size()) {
        return;
    }

    const int cell_value = static_cast<int>(map_cells[offset]);
    if (preview_state->isBitmapMode() && cell_value >= 256) {
        // Tab 1's 16x16 Charset sheet only displays the first 256 bitmap cells;
        // do not wrap cells #256..#999 modulo 256 onto an unrelated glyph.
        if (_charsetPreview != nullptr) {
            _charsetPreview->setHighlightedCell(std::nullopt, false);
        }
        if (_charsetHoverLabel != nullptr) {
            _charsetHoverLabel->setText(
                tr("Selected: Cell #%1 (beyond first 256 bitmap cells)").arg(cell_value));
        }
        return;
    }

    int char_index = cell_value & 0xFF;
    if (preview_state->isArbitraryTileLayout()) {
        char_index = preview_state->getCharIndexFromTileIndex(cell_value) & 0xFF;
    }
    highlightCharIndex(char_index);
}

void ViceCharsetTab::onAdvancedToggleChanged(bool expanded)
{
    updateAdvancedDrawerUi(expanded);
}

void ViceCharsetTab::buildUi()
{
    auto* const main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(6, 6, 6, 6);
    main_layout->setSpacing(6);

    const QString compact_step_btn_style = QStringLiteral("QPushButton { min-width: 0px; padding: 2px 7px; }");
    const QString compact_pill_style = QStringLiteral("QPushButton { min-width: 0px; padding: 2px 7px; }");

    auto* const preview_row = new QHBoxLayout();
    preview_row->setSpacing(10);

    // Left pane: 16x16 Charset free-camera canvas + 1-row address scrubber.
    auto* const left_column = new QVBoxLayout();
    left_column->setSpacing(4);
    auto* const charset_header = new QHBoxLayout();
    charset_header->addWidget(new QLabel(tr("Charset (16x16)"), this));
    charset_header->addStretch(1);
    _charsetHoverLabel = new QLabel(tr("Alt+Wheel: scrub RAM"), this);
    _charsetHoverLabel->setObjectName(QStringLiteral("charsetHoverLabel"));
    _charsetHoverLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _charsetHoverLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    _charsetHoverLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));
    charset_header->addWidget(_charsetHoverLabel, 1);
    left_column->addLayout(charset_header);

    _charsetPreview = new ViceViewportCanvas(this);
    _charsetPreview->setObjectName(QStringLiteral("charsetPreview"));
    _charsetPreview->setViewMode(ViceViewportCanvas::ViewMode::Charset16x16);
    _charsetPreview->setAddressScrubEnabled(true);
    _charsetPreview->setMinimumSize(120, 110);
    left_column->addWidget(_charsetPreview, 1);

    _bitmapCharsetHintLabel = new QLabel(
        tr("Bitmap mode: showing first 256 of 1,000 bitmap cells (see Tiles & Bitmap tab for full view)."),
        this);
    _bitmapCharsetHintLabel->setObjectName(QStringLiteral("bitmapCharsetHintLabel"));
    _bitmapCharsetHintLabel->setWordWrap(true);
    _bitmapCharsetHintLabel->setVisible(false);
    left_column->addWidget(_bitmapCharsetHintLabel);

    auto* const charset_controls_row = new QHBoxLayout();
    charset_controls_row->setSpacing(4);
    _charsetPrevBtn = new QPushButton(tr("<"), this);
    _charsetPrevBtn->setStyleSheet(compact_step_btn_style);
    _charsetPrevBtn->setToolTip(tr("Previous charset address"));
    _charsetAddrSpin = MakeHexSpinBox(this, QStringLiteral("charsetAddrSpin"), kMaxCharsetOffset, 2048, 0x1000);
    _charsetNextBtn = new QPushButton(tr(">"), this);
    _charsetNextBtn->setStyleSheet(compact_step_btn_style);
    _charsetNextBtn->setToolTip(tr("Next charset address"));
    _charsetSlider = new QSlider(Qt::Horizontal, this);
    _charsetSlider->setObjectName(QStringLiteral("charsetSlider"));
    _charsetSlider->setRange(0, kMaxCharsetOffset);
    _charsetSlider->setSingleStep(2048);
    _charsetSlider->setPageStep(2048);
    _charsetSlider->setValue(0x1000);
    charset_controls_row->addWidget(_charsetPrevBtn);
    charset_controls_row->addWidget(_charsetAddrSpin);
    charset_controls_row->addWidget(_charsetNextBtn);
    charset_controls_row->addWidget(_charsetSlider, 1);
    left_column->addLayout(charset_controls_row);
    preview_row->addLayout(left_column, 2);

    // Right pane: Screen RAM / Tile Map free-camera canvas + 1-row address scrubber.
    auto* const right_column = new QVBoxLayout();
    right_column->setSpacing(4);
    auto* const screen_header = new QHBoxLayout();
    screen_header->setSpacing(6);
    _screenTitleLabel = new QLabel(tr("Screen RAM (40x25)"), this);
    _screenTitleLabel->setObjectName(QStringLiteral("screenTitleLabel"));
    _screenTitleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    screen_header->addWidget(_screenTitleLabel, 1);
    _screenHoverLabel = new QLabel(tr("Click cell to inspect glyph"), this);
    _screenHoverLabel->setObjectName(QStringLiteral("screenHoverLabel"));
    _screenHoverLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _screenHoverLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    _screenHoverLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));
    screen_header->addWidget(_screenHoverLabel, 1);
    right_column->addLayout(screen_header);

    _screenPreview = new ViceViewportCanvas(this);
    _screenPreview->setObjectName(QStringLiteral("screenPreview"));
    _screenPreview->setViewMode(ViceViewportCanvas::ViewMode::ScreenMap);
    _screenPreview->setAddressScrubEnabled(true);
    _screenPreview->setMinimumSize(160, 110);
    right_column->addWidget(_screenPreview, 1);

    auto* const screen_controls_row = new QHBoxLayout();
    screen_controls_row->setSpacing(4);
    _screenPrevBtn = new QPushButton(tr("<"), this);
    _screenPrevBtn->setStyleSheet(compact_step_btn_style);
    _screenPrevBtn->setToolTip(tr("Previous screen RAM address"));
    _screenAddrSpin = MakeHexSpinBox(this, QStringLiteral("screenAddrSpin"), kMaxScreenRamOffset, 1024, 0x0400);
    _screenNextBtn = new QPushButton(tr(">"), this);
    _screenNextBtn->setStyleSheet(compact_step_btn_style);
    _screenNextBtn->setToolTip(tr("Next screen RAM address"));
    _screenSlider = new QSlider(Qt::Horizontal, this);
    _screenSlider->setObjectName(QStringLiteral("screenSlider"));
    _screenSlider->setRange(0, kMaxScreenRamOffset);
    _screenSlider->setSingleStep(1024);
    _screenSlider->setPageStep(1024);
    _screenSlider->setValue(0x0400);
    screen_controls_row->addWidget(_screenPrevBtn);
    screen_controls_row->addWidget(_screenAddrSpin);
    screen_controls_row->addWidget(_screenNextBtn);
    screen_controls_row->addWidget(_screenSlider, 1);
    right_column->addLayout(screen_controls_row);
    preview_row->addLayout(right_column, 3);

    main_layout->addLayout(preview_row, 1);

    // Row 1 below previews: Mode, Foreground Color, Grid/CRT toggles, and Advanced RAM toggle.
    auto* const mode_row = new QHBoxLayout();
    mode_row->setSpacing(6);
    mode_row->addWidget(new QLabel(tr("Mode:"), this));
    _charModeCombo = new QComboBox(this);
    _charModeCombo->setObjectName(QStringLiteral("charModeCombo"));
    _charModeCombo->addItem(tr("Hi-Res"));
    _charModeCombo->addItem(tr("Multicolor"));
    _charModeCombo->addItem(tr("Extended Color (ECM)"));
    mode_row->addWidget(_charModeCombo);

    mode_row->addWidget(new QLabel(tr("FG Color:"), this));
    _fgModeCombo = new QComboBox(this);
    _fgModeCombo->setObjectName(QStringLiteral("fgModeCombo"));
    _fgModeCombo->addItem(tr("One Per Char ($D800)"));
    _fgModeCombo->addItem(tr("One Per Tile (Guessed)"));
    _fgModeCombo->addItem(tr("Global"));
    _fgModeCombo->addItem(tr("Per Char (Charset RAM)"));
    mode_row->addWidget(_fgModeCombo);

    _displayGridCheck = new QCheckBox(tr("Grid"), this);
    _displayGridCheck->setObjectName(QStringLiteral("displayGridCheck"));
    _displayCrtCheck = new QCheckBox(tr("CRT"), this);
    _displayCrtCheck->setObjectName(QStringLiteral("displayCrtCheck"));
    _displayCrtCheck->setToolTip(tr("Preview PAL chroma bleed and CRT scanlines"));
    mode_row->addWidget(_displayGridCheck);
    mode_row->addWidget(_displayCrtCheck);
    mode_row->addStretch(1);

    _advancedToggleBtn = new QToolButton(this);
    _advancedToggleBtn->setObjectName(QStringLiteral("charsetAdvancedToggleButton"));
    _advancedToggleBtn->setText(tr("Advanced RAM Options"));
    _advancedToggleBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _advancedToggleBtn->setArrowType(Qt::RightArrow);
    _advancedToggleBtn->setCheckable(true);
    _advancedToggleBtn->setChecked(false);
    mode_row->addWidget(_advancedToggleBtn);
    main_layout->addLayout(mode_row);

    // Row 2 below previews: Clickable VIC-II palette swatch overrides.
    auto* const palette_row = new QHBoxLayout();
    palette_row->setSpacing(6);
    palette_row->addWidget(new QLabel(tr("Palette:"), this));

    _labelBg = new QLabel(tr("BG:"), this);
    palette_row->addWidget(_labelBg);
    _swatchBg = MakeSwatchWidget(this, QStringLiteral("swatchBg"), tr("Background color ($D021). Click to override."));
    palette_row->addWidget(_swatchBg);

    _labelMc1 = new QLabel(tr("MC1:"), this);
    palette_row->addWidget(_labelMc1);
    _swatchMc1 = MakeSwatchWidget(this, QStringLiteral("swatchMc1"), tr("Multicolor 1 / ECM BG1 ($D022). Click to override."));
    palette_row->addWidget(_swatchMc1);

    _labelMc2 = new QLabel(tr("MC2:"), this);
    palette_row->addWidget(_labelMc2);
    _swatchMc2 = MakeSwatchWidget(this, QStringLiteral("swatchMc2"), tr("Multicolor 2 / ECM BG2 ($D023). Click to override."));
    palette_row->addWidget(_swatchMc2);

    _labelBg3 = new QLabel(tr("BG3:"), this);
    palette_row->addWidget(_labelBg3);
    _swatchBg3 = MakeSwatchWidget(this, QStringLiteral("swatchBg3"), tr("ECM Background 3 ($D024). Click to override."));
    palette_row->addWidget(_swatchBg3);

    _labelFg = new QLabel(tr("FG:"), this);
    palette_row->addWidget(_labelFg);
    _swatchFg = MakeSwatchWidget(this, QStringLiteral("swatchFg"), tr("Global foreground pen color. Click to override."));
    palette_row->addWidget(_swatchFg);

    _resetColorsBtn = new QPushButton(tr("Reset Colors"), this);
    _resetColorsBtn->setObjectName(QStringLiteral("resetColorsButton"));
    palette_row->addWidget(_resetColorsBtn);
    palette_row->addStretch(1);
    main_layout->addLayout(palette_row);

    // Collapsible Advanced RAM Options drawer (VIC Bank, fine Steps, Allow unaligned, custom Color RAM).
    // Always instantiated for findChild lookup, collapsed by default for calm initial UX.
    _advancedDrawer = new QFrame(this);
    _advancedDrawer->setObjectName(QStringLiteral("charsetAdvancedDrawer"));
    static_cast<QFrame*>(_advancedDrawer)->setFrameShape(QFrame::StyledPanel);
    auto* const advanced_vbox = new QVBoxLayout(_advancedDrawer);
    advanced_vbox->setContentsMargins(8, 5, 8, 5);
    advanced_vbox->setSpacing(4);

    auto* const bank_row = new QHBoxLayout();
    bank_row->setSpacing(6);
    bank_row->addWidget(new QLabel(tr("VIC Bank:"), _advancedDrawer));
    static constexpr std::array<const char*, 4> kBankLabels {
        "B0 $0000",
        "B1 $4000",
        "B2 $8000",
        "B3 $C000",
    };
    for (size_t bank_index = 0U; bank_index < _vicBankBtns.size(); ++bank_index) {
        auto* const bank_button = new QPushButton(QString::fromLatin1(kBankLabels[bank_index]), _advancedDrawer);
        bank_button->setObjectName(QStringLiteral("vicBankButton%1").arg(bank_index));
        bank_button->setCheckable(true);
        bank_button->setStyleSheet(compact_pill_style);
        _vicBankBtns[bank_index] = bank_button;
        bank_row->addWidget(bank_button);
    }
    bank_row->addSpacing(8);
    _allowUnalignedCheck = new QCheckBox(tr("Allow unaligned"), _advancedDrawer);
    _allowUnalignedCheck->setObjectName(QStringLiteral("allowUnalignedCheck"));
    _customColorRamCheck = new QCheckBox(tr("Color RAM @"), _advancedDrawer);
    _customColorRamCheck->setObjectName(QStringLiteral("customColorRamCheck"));
    _colorRamAddrSpin = MakeHexSpinBox(_advancedDrawer, QStringLiteral("colorRamAddrSpin"), 0xFFFF, 256, 0xD800);
    bank_row->addWidget(_allowUnalignedCheck);
    bank_row->addWidget(_customColorRamCheck);
    bank_row->addWidget(_colorRamAddrSpin);
    bank_row->addStretch(1);
    advanced_vbox->addLayout(bank_row);

    auto* const steps_row = new QHBoxLayout();
    steps_row->setSpacing(6);
    _charsetStepCombo = new QComboBox(_advancedDrawer);
    _charsetStepCombo->setObjectName(QStringLiteral("charsetStepCombo"));
    _charsetStepCombo->addItem(tr("2K ($800)"), 2048);
    _charsetStepCombo->addItem(tr("256 B ($100)"), 256);
    _charsetStepCombo->addItem(tr("64 B ($40)"), 64);
    _charsetStepCombo->addItem(tr("8 B ($08)"), 8);
    _charsetStepCombo->addItem(tr("1 B ($01)"), 1);

    _screenStepCombo = new QComboBox(_advancedDrawer);
    _screenStepCombo->setObjectName(QStringLiteral("screenStepCombo"));
    _screenStepCombo->addItem(tr("1K ($400)"), 1024);
    _screenStepCombo->addItem(tr("256 B ($100)"), 256);
    _screenStepCombo->addItem(tr("64 B ($40)"), 64);
    _screenStepCombo->addItem(tr("8 B ($08)"), 8);
    _screenStepCombo->addItem(tr("1 B ($01)"), 1);

    steps_row->addWidget(new QLabel(tr("Charset Step:"), _advancedDrawer));
    steps_row->addWidget(_charsetStepCombo);
    steps_row->addSpacing(10);
    steps_row->addWidget(new QLabel(tr("Screen Step:"), _advancedDrawer));
    steps_row->addWidget(_screenStepCombo);
    steps_row->addStretch(1);
    advanced_vbox->addLayout(steps_row);

    _advancedDrawer->setVisible(false);
    main_layout->addWidget(_advancedDrawer);
}

void ViceCharsetTab::connectSignals()
{
    connect(_charsetPrevBtn, &QPushButton::clicked, this, [this]() {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
        const int step = std::max(1, _charsetAddrSpin->singleStep());
        _charsetAddrSpin->setValue(std::clamp(_charsetAddrSpin->value() - step, 0, _charsetAddrSpin->maximum()));
    });
    connect(_charsetNextBtn, &QPushButton::clicked, this, [this]() {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
        const int step = std::max(1, _charsetAddrSpin->singleStep());
        _charsetAddrSpin->setValue(std::clamp(_charsetAddrSpin->value() + step, 0, _charsetAddrSpin->maximum()));
    });
    connect(_charsetAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        {
            const QSignalBlocker slider_blocker(_charsetSlider);
            _charsetSlider->setValue(value);
        }
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
        emit charsetAddressChanged(value);
    });
    connect(_charsetAddrSpin, &QSpinBox::editingFinished, this, [this]() {
        if (!_allowUnaligned) {
            const int aligned = AlignAddressDown(_charsetAddrSpin->value(), 2048, kMaxCharsetOffset);
            if (aligned != _charsetAddrSpin->value()) {
                _charsetAddrSpin->setValue(aligned);
            }
        }
    });
    connect(_charsetSlider, &QSlider::sliderMoved, this, [this](int value) {
        const int step = _allowUnaligned ? std::max(1, _charsetAddrSpin->singleStep()) : 2048;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        const int target = AlignAddressDown(value, step, max_offset);
        {
            const QSignalBlocker spin_blocker(_charsetAddrSpin);
            _charsetAddrSpin->setValue(target);
        }
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
        emit charsetAddressDragged(target);
    });
    connect(_charsetSlider, &QSlider::sliderReleased, this, [this]() {
        if (_charsetSlider->value() != _charsetAddrSpin->value()) {
            const QSignalBlocker slider_blocker(_charsetSlider);
            _charsetSlider->setValue(_charsetAddrSpin->value());
        }
        emit addressDragFinished();
    });
    connect(_charsetSlider, &QSlider::valueChanged, this, [this](int value) {
        if (_charsetSlider->isSliderDown()) {
            return;
        }
        const int step = _allowUnaligned ? std::max(1, _charsetAddrSpin->singleStep()) : 2048;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        const int target = AlignAddressDown(value, step, max_offset);
        if (_charsetSlider->value() != target) {
            const QSignalBlocker slider_blocker(_charsetSlider);
            _charsetSlider->setValue(target);
        }
        _charsetAddrSpin->setValue(target);
    });
    connect(_charsetStepCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ViceCharsetTab::onCharsetStepChanged);
    connect(_charsetPreview, &ViceViewportCanvas::addressScrubStepped, this, &ViceCharsetTab::onCharsetScrubStepped);
    connect(_charsetPreview, &ViceViewportCanvas::hoveredCellChanged, this, &ViceCharsetTab::onCharsetHovered);
    connect(_charsetPreview, &ViceViewportCanvas::cellActivated, this, [this](const QPoint&) {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset);
    });

    connect(_screenPrevBtn, &QPushButton::clicked, this, [this]() {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
        const int step = std::max(1, _screenAddrSpin->singleStep());
        _screenAddrSpin->setValue(std::clamp(_screenAddrSpin->value() - step, 0, _screenAddrSpin->maximum()));
    });
    connect(_screenNextBtn, &QPushButton::clicked, this, [this]() {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
        const int step = std::max(1, _screenAddrSpin->singleStep());
        _screenAddrSpin->setValue(std::clamp(_screenAddrSpin->value() + step, 0, _screenAddrSpin->maximum()));
    });
    connect(_screenAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        {
            const QSignalBlocker slider_blocker(_screenSlider);
            _screenSlider->setValue(value);
        }
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
        emit screenAddressChanged(value);
    });
    connect(_screenAddrSpin, &QSpinBox::editingFinished, this, [this]() {
        if (!_allowUnaligned) {
            const int aligned = AlignAddressDown(_screenAddrSpin->value(), 1024, kMaxScreenRamOffset);
            if (aligned != _screenAddrSpin->value()) {
                _screenAddrSpin->setValue(aligned);
            }
        }
    });
    connect(_screenSlider, &QSlider::sliderMoved, this, [this](int value) {
        const int step = _allowUnaligned ? std::max(1, _screenAddrSpin->singleStep()) : 1024;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        const int target = AlignAddressDown(value, step, max_offset);
        {
            const QSignalBlocker spin_blocker(_screenAddrSpin);
            _screenAddrSpin->setValue(target);
        }
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
        emit screenAddressDragged(target);
    });
    connect(_screenSlider, &QSlider::sliderReleased, this, [this]() {
        if (_screenSlider->value() != _screenAddrSpin->value()) {
            const QSignalBlocker slider_blocker(_screenSlider);
            _screenSlider->setValue(_screenAddrSpin->value());
        }
        emit addressDragFinished();
    });
    connect(_screenSlider, &QSlider::valueChanged, this, [this](int value) {
        if (_screenSlider->isSliderDown()) {
            return;
        }
        const int step = _allowUnaligned ? std::max(1, _screenAddrSpin->singleStep()) : 1024;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        const int target = AlignAddressDown(value, step, max_offset);
        if (_screenSlider->value() != target) {
            const QSignalBlocker slider_blocker(_screenSlider);
            _screenSlider->setValue(target);
        }
        _screenAddrSpin->setValue(target);
    });
    connect(_screenStepCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ViceCharsetTab::onScreenStepChanged);
    connect(_screenPreview, &ViceViewportCanvas::addressScrubStepped, this, &ViceCharsetTab::onScreenScrubStepped);
    connect(_screenPreview, &ViceViewportCanvas::hoveredCellChanged, this, &ViceCharsetTab::onScreenHovered);
    connect(_screenPreview, &ViceViewportCanvas::cellActivated, this, [this](const QPoint& cell) {
        emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam);
        onScreenCellActivated(cell);
    });

    connect(_displayGridCheck, &QCheckBox::toggled, this, &ViceCharsetTab::gridToggled);
    connect(_displayCrtCheck, &QCheckBox::toggled, this, &ViceCharsetTab::crtPreviewToggled);

    connect(_charModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ViceCharsetTab::charModeChanged);
    connect(_fgModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ViceCharsetTab::fgModeChanged);

    for (size_t bank_index = 0U; bank_index < _vicBankBtns.size(); ++bank_index) {
        connect(_vicBankBtns[bank_index], &QPushButton::clicked, this, [this, bank_index]() {
            emit vicBankSelected(static_cast<int>(bank_index));
        });
    }

    connect(_swatchBg, &ColorRectWidget::clicked, this, [this]() {
        emit swatchClicked(static_cast<int>(SwatchSlot::kBg));
    });
    connect(_swatchMc1, &ColorRectWidget::clicked, this, [this]() {
        emit swatchClicked(static_cast<int>(SwatchSlot::kMc1));
    });
    connect(_swatchMc2, &ColorRectWidget::clicked, this, [this]() {
        emit swatchClicked(static_cast<int>(SwatchSlot::kMc2));
    });
    connect(_swatchBg3, &ColorRectWidget::clicked, this, [this]() {
        emit swatchClicked(static_cast<int>(SwatchSlot::kBg3));
    });
    connect(_swatchFg, &ColorRectWidget::clicked, this, [this]() {
        emit swatchClicked(static_cast<int>(SwatchSlot::kFg));
    });
    connect(_resetColorsBtn, &QPushButton::clicked, this, &ViceCharsetTab::resetColorsRequested);

    connect(_advancedToggleBtn, &QToolButton::toggled, this, &ViceCharsetTab::onAdvancedToggleChanged);
    connect(_allowUnalignedCheck, &QCheckBox::toggled, this, &ViceCharsetTab::allowUnalignedToggled);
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

void ViceCharsetTab::updateAdvancedDrawerUi(bool expanded)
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
