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

// ViceMapTab implementation: Workspace Tab 3 hosting full-bleed free-camera
// World Map preview, Fit/100%/200%/Grid/CRT/Crop toolbar, 1/2 W / 2x W / Auto H
// dimension helpers, 1-click duplicate-half crop banner, "Show Discovered Maps"
// sidebar shortcut, and Map -> Tileset click cross-link.

#include "vice_ui/vicemaptab.h"

#include <algorithm>
#include <cstddef>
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
#include <QRect>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QString>
#include <QVBoxLayout>

#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice_ui/viceuicommon.h"
#include "vice_ui/viceviewportcanvas.h"

namespace {

using ::vchar64::vice::ui::AlignAddressDown;
using ::vchar64::vice::ui::FormatHex2;
using ::vchar64::vice::ui::FormatHex4;
using ::vchar64::vice::ui::MakeHexSpinBox;

constexpr int kMaxUiMapDimension = 512;

// Maps Tab 3's map-layout combo index to ViceMapLayout, defaulting to
// `kRowMajor` for unrecognized indices.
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

} // namespace

ViceMapTab::ViceMapTab(QWidget* parent)
    : QWidget(parent)
{
    buildUi();
    connectSignals();
}

ViceMapTab::~ViceMapTab() = default;

void ViceMapTab::syncFromSession(
    vchar64::vice::ViceRipSession& session,
    bool valid_snapshot)
{
    _validSnapshot = valid_snapshot;

    const vchar64::vice::ViceRipConfig& config = session.config();
    _screenRamAddress = config.screenRamAddress;
    const State* const preview_state = session.previewState();
    const bool is_bitmap = config.pictureRipMode;
    const bool is_custom_map = !is_bitmap && (config.mapRamAddress >= 0);

    {
        const QSignalBlocker screen_radio_blocker(_mapSourceScreenRadio);
        const QSignalBlocker custom_radio_blocker(_mapSourceCustomRadio);
        const QSignalBlocker map_address_blocker(_mapAddrSpin);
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

    const bool custom_enabled = valid_snapshot && !is_bitmap && is_custom_map;
    _mapSourceScreenRadio->setEnabled(valid_snapshot && !is_bitmap);
    _mapSourceCustomRadio->setEnabled(valid_snapshot && !is_bitmap);
    _liveScreenHintLabel->setVisible(!is_custom_map);
    _customMapControlsWidget->setVisible(is_custom_map);
    _mapPrevBtn->setEnabled(custom_enabled);
    _mapAddrSpin->setEnabled(custom_enabled);
    _mapNextBtn->setEnabled(custom_enabled);
    _mapStepCombo->setEnabled(custom_enabled);
    _mapSlider->setEnabled(custom_enabled);
    _mapWidthSpin->setEnabled(custom_enabled);
    _mapWidthHalfBtn->setEnabled(custom_enabled);
    _mapWidthDoubleBtn->setEnabled(custom_enabled);
    _mapHeightSpin->setEnabled(custom_enabled);
    _mapAutoHeightBtn->setEnabled(custom_enabled);
    _mapLayoutCombo->setEnabled(custom_enabled);
    _map16BitCheck->setEnabled(custom_enabled);
    _scanMapsBtn->setEnabled(valid_snapshot && !is_bitmap);

    _zoomFitBtn->setEnabled(valid_snapshot);
    _zoom100Btn->setEnabled(valid_snapshot);
    _zoom200Btn->setEnabled(valid_snapshot);
    _gridBtn->setEnabled(valid_snapshot);
    _crtBtn->setEnabled(valid_snapshot);
    _cropToggleBtn->setEnabled(valid_snapshot);

    const std::optional<QRect> effective_crop = session.effectiveMapCropRect();
    _hasActiveCrop = effective_crop.has_value();
    _clearCropBtn->setEnabled(valid_snapshot && _hasActiveCrop);
    _tab3MapPreview->setCropRect(effective_crop);
    if (is_bitmap) {
        _lastInspectedTileIndex = -1;
        _inspectTileBtn->setText(tr("Inspect Tile in Tileset"));
        _inspectTileBtn->setEnabled(false);
    } else {
        _inspectTileBtn->setEnabled(valid_snapshot && _lastInspectedTileIndex >= 0);
    }
    updateDuplicateHalfBannerUi();

    if (!valid_snapshot || preview_state == nullptr) {
        clearPreview();
        return;
    }

    const QSize map_size = preview_state->getMapSize();
    const QString map_dimensions_text = effective_crop.has_value()
        ? tr("%1x%2 (cropped from %3x%4)")
              .arg(effective_crop->width())
              .arg(effective_crop->height())
              .arg(map_size.width())
              .arg(map_size.height())
        : tr("%1x%2").arg(map_size.width()).arg(map_size.height());
    _tab3MapTitleLabel->setText(tr("Map Overview (%1)").arg(map_dimensions_text));

    if (_tab3MapPreview->sourceState() != preview_state) {
        _tab3MapPreview->setSource(preview_state, &session.tileAtlasCache());
        _tab3MapPreview->zoomToFit();
    } else {
        _tab3MapPreview->refreshContent();
    }
}

void ViceMapTab::setSidebarVisible(bool sidebar_visible)
{
    _sidebarVisible = sidebar_visible;
    if (_showDiscoveredMapsBtn != nullptr) {
        _showDiscoveredMapsBtn->setVisible(!_sidebarVisible);
    }
}

void ViceMapTab::setSuggestedDuplicateHalfDiscovery(
    const std::optional<vchar64::vice::MapDiscovery>& discovery,
    bool has_active_crop)
{
    _suggestedDuplicateHalf = discovery;
    _hasActiveCrop = has_active_crop;
    updateDuplicateHalfBannerUi();
}

void ViceMapTab::setGridVisible(bool visible)
{
    if (_gridBtn != nullptr) {
        const QSignalBlocker blocker(_gridBtn);
        _gridBtn->setChecked(visible);
    }
    if (_tab3MapPreview != nullptr) {
        _tab3MapPreview->setGridVisible(visible);
    }
}

void ViceMapTab::setCrtPreviewEnabled(bool enabled)
{
    if (_crtBtn != nullptr) {
        const QSignalBlocker blocker(_crtBtn);
        _crtBtn->setChecked(enabled);
    }
    if (_tab3MapPreview != nullptr) {
        _tab3MapPreview->setCrtPreviewEnabled(enabled);
    }
}

void ViceMapTab::clearPreview()
{
    _lastInspectedTileIndex = -1;
    _suggestedDuplicateHalf.reset();
    _hasActiveCrop = false;
    updateDuplicateHalfBannerUi();
    if (_cropToggleBtn != nullptr) {
        const QSignalBlocker blocker(_cropToggleBtn);
        _cropToggleBtn->setChecked(false);
    }
    if (_tab3MapPreview != nullptr) {
        _tab3MapPreview->setCropModeEnabled(false);
        _tab3MapPreview->setHighlightedCell(std::nullopt, false);
        _tab3MapPreview->setCropRect(std::nullopt);
        _tab3MapPreview->setSource(nullptr, nullptr);
    }
    if (_tab3MapHoverLabel != nullptr) {
        _tab3MapHoverLabel->setText(tr("Click cell to inspect tile"));
    }
    if (_inspectTileBtn != nullptr) {
        _inspectTileBtn->setText(tr("Inspect Tile in Tileset"));
        _inspectTileBtn->setEnabled(false);
    }
}

int ViceMapTab::rememberedCustomMapAddress() const noexcept
{
    return (_mapAddrSpin != nullptr) ? _mapAddrSpin->value() : 0xE000;
}

QSize ViceMapTab::rememberedCustomMapSize() const noexcept
{
    const int map_width = (_mapWidthSpin != nullptr) ? _mapWidthSpin->value() : 16;
    const int map_height = (_mapHeightSpin != nullptr) ? _mapHeightSpin->value() : 25;
    return QSize(map_width, map_height);
}

vchar64::vice::ViceMapLayout ViceMapTab::rememberedMapLayout() const noexcept
{
    return (_mapLayoutCombo != nullptr)
        ? MapLayoutForComboIndex(_mapLayoutCombo->currentIndex())
        : vchar64::vice::ViceMapLayout::kRowMajor;
}

bool ViceMapTab::isMap16BitChecked() const noexcept
{
    return (_map16BitCheck != nullptr) && _map16BitCheck->isChecked();
}

void ViceMapTab::onMapStepChanged(int index)
{
    if (index < 0) {
        return;
    }
    const int step = _mapStepCombo->itemData(index).toInt();
    if (step > 0) {
        _mapAddrSpin->setSingleStep(step);
        _mapSlider->setSingleStep(step);
        _mapSlider->setPageStep(step);
    }
}

void ViceMapTab::onMapScrubStepped(int delta_steps)
{
    if (!_validSnapshot || delta_steps == 0) {
        return;
    }
    if (_mapSourceCustomRadio->isChecked()) {
        const int step = std::max(1, _mapAddrSpin->singleStep());
        _mapAddrSpin->setValue(std::clamp(
            _mapAddrSpin->value() + (delta_steps * step),
            _mapAddrSpin->minimum(),
            _mapAddrSpin->maximum()));
    } else {
        emit screenScrubStepped(delta_steps);
    }
}

void ViceMapTab::onMapHovered(const QPoint& cell)
{
    const State* const preview_state = _tab3MapPreview->sourceState();
    if (cell.x() < 0 || cell.y() < 0 || !_validSnapshot || preview_state == nullptr) {
        _tab3MapHoverLabel->setText(tr("Click cell to inspect tile"));
        return;
    }

    const QSize map_size = preview_state->getMapSize();
    if (cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
        _tab3MapHoverLabel->setText(tr("Click cell to inspect tile"));
        return;
    }

    const size_t offset = static_cast<size_t>(cell.y()) * static_cast<size_t>(map_size.width())
        + static_cast<size_t>(cell.x());
    const State::MapBuffer& map_cells = preview_state->map();
    if (offset >= map_cells.size()) {
        _tab3MapHoverLabel->setText(tr("Click cell to inspect tile"));
        return;
    }

    const unsigned int tile_value = static_cast<unsigned int>(map_cells[offset]);
    // Mirror RipMapBuffers() byte-for-byte: Live Screen RAM (!is_custom_map)
    // always uses 1-byte stride and row-major addressing even if Flip-Y or
    // 16-bit LE is remembered on Custom Map controls.
    const bool is_custom_map = _mapSourceCustomRadio->isChecked();
    const unsigned int map_base = is_custom_map
        ? static_cast<unsigned int>(_mapAddrSpin->value())
        : static_cast<unsigned int>(_screenRamAddress);
    const unsigned int stride = (is_custom_map && _map16BitCheck->isChecked()) ? 2U : 1U;
    const vchar64::vice::ViceMapLayout effective_layout = is_custom_map
        ? MapLayoutForComboIndex(_mapLayoutCombo->currentIndex())
        : vchar64::vice::ViceMapLayout::kRowMajor;
    const size_t source_index = vchar64::vice::MapSourceCellIndex(
        cell.x(),
        cell.y(),
        map_size.width(),
        map_size.height(),
        effective_layout);
    const unsigned int ram_address = (map_base + static_cast<unsigned int>(source_index) * stride) & 0xFFFFU;
    const QString tile_text = (tile_value > 0xFFU) ? FormatHex4(tile_value) : FormatHex2(tile_value);
    _tab3MapHoverLabel->setText(
        tr("Hover: Map (%1,%2) -> Tile #%3 @ %4")
            .arg(cell.x())
            .arg(cell.y())
            .arg(tile_text, FormatHex4(ram_address)));
}

void ViceMapTab::onMapCellActivated(const QPoint& cell)
{
    const State* const preview_state = _tab3MapPreview->sourceState();
    // Bitmap mode has no tileset to inspect; ignore clicks so inspectTileButton
    // stays disabled instead of surfacing a dead cross-link.
    if (cell.x() < 0 || cell.y() < 0 || !_validSnapshot || preview_state == nullptr
        || preview_state->isBitmapMode()) {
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

    const int tile_index = static_cast<int>(map_cells[offset]);
    _lastInspectedTileIndex = tile_index;
    _tab3MapPreview->setHighlightedCell(cell, false);

    const QString tile_text = (tile_index > 0xFF)
        ? FormatHex4(static_cast<unsigned int>(tile_index))
        : FormatHex2(static_cast<unsigned int>(tile_index));
    _inspectTileBtn->setText(tr("Inspect Tile %1 in Tileset").arg(tile_text));
    _inspectTileBtn->setEnabled(true);

    emit inspectTileRequested(tile_index);
}

void ViceMapTab::onApplyDuplicateHalfBannerClicked()
{
    if (!_suggestedDuplicateHalf.has_value()
        || !_suggestedDuplicateHalf->isDuplicateHalf
        || !_suggestedDuplicateHalf->suggestedUniqueCrop.has_value()) {
        return;
    }
    emit applySuggestedCropRequested(*_suggestedDuplicateHalf->suggestedUniqueCrop);
}

void ViceMapTab::buildUi()
{
    auto* const main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(6, 6, 6, 6);
    main_layout->setSpacing(6);

    const QString compact_button_style = QStringLiteral("QPushButton { min-width: 0px; padding: 2px 8px; }");

    // Row 1: Map source (Live Screen RAM vs Custom RAM Map) + Scan button.
    auto* const source_row = new QHBoxLayout();
    source_row->setSpacing(8);
    source_row->addWidget(new QLabel(tr("Map Source:"), this));

    auto* const source_group = new QButtonGroup(this);
    _mapSourceScreenRadio = new QRadioButton(tr("Live Screen RAM"), this);
    _mapSourceScreenRadio->setObjectName(QStringLiteral("mapSourceScreenRadio"));
    _mapSourceCustomRadio = new QRadioButton(tr("Custom RAM Map"), this);
    _mapSourceCustomRadio->setObjectName(QStringLiteral("mapSourceCustomRadio"));
    _mapSourceScreenRadio->setChecked(true);
    source_group->addButton(_mapSourceScreenRadio, 0);
    source_group->addButton(_mapSourceCustomRadio, 1);

    _scanMapsBtn = new QPushButton(tr("Scan Maps"), this);
    _scanMapsBtn->setObjectName(QStringLiteral("scanMapsButton"));
    _scanMapsBtn->setToolTip(
        tr("Scan 64 KiB RAM for contiguous regions of valid tile indices and update Candidate Maps"));

    _showDiscoveredMapsBtn = new QPushButton(tr("Show Discovered Maps"), this);
    _showDiscoveredMapsBtn->setObjectName(QStringLiteral("showDiscoveredMapsButton"));
    _showDiscoveredMapsBtn->setToolTip(tr("Open the sidebar to browse detected maps"));
    _showDiscoveredMapsBtn->setVisible(false);

    source_row->addWidget(_mapSourceScreenRadio);
    source_row->addWidget(_mapSourceCustomRadio);
    source_row->addStretch(1);
    source_row->addWidget(_scanMapsBtn);
    main_layout->addLayout(source_row);

    // Friendly 1-line hint shown in Live Screen mode instead of disabled expert controls.
    _liveScreenHintLabel = new QLabel(
        tr("Showing the live screen. Use Crop below to trim a sub-region, or choose Custom RAM Map (or Scan Maps) to rip larger scrolling levels."),
        this);
    _liveScreenHintLabel->setObjectName(QStringLiteral("liveScreenHintLabel"));
    _liveScreenHintLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    _liveScreenHintLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));
    _liveScreenHintLabel->setToolTip(_liveScreenHintLabel->text());
    main_layout->addWidget(_liveScreenHintLabel);

    // Collapsible Custom RAM Map controls (hidden in Live Screen mode so no greyed-out controls clutter the tab).
    _customMapControlsWidget = new QWidget(this);
    _customMapControlsWidget->setObjectName(QStringLiteral("customMapControlsWidget"));
    auto* const custom_map_layout = new QVBoxLayout(_customMapControlsWidget);
    custom_map_layout->setContentsMargins(0, 0, 0, 0);
    custom_map_layout->setSpacing(4);

    // Custom Row A: Address + < / > + Slider + Step all on one sleek line.
    auto* const slider_row = new QHBoxLayout();
    slider_row->setSpacing(6);
    slider_row->addWidget(new QLabel(tr("Address:"), _customMapControlsWidget));
    _mapPrevBtn = new QPushButton(tr("<"), _customMapControlsWidget);
    _mapPrevBtn->setObjectName(QStringLiteral("mapPrevButton"));
    _mapPrevBtn->setStyleSheet(compact_button_style);
    _mapPrevBtn->setToolTip(tr("Step map address backward by Step"));
    _mapAddrSpin = MakeHexSpinBox(_customMapControlsWidget, QStringLiteral("mapAddrSpin"), 0xFFFF, 16, 0xE000);
    _mapNextBtn = new QPushButton(tr(">"), _customMapControlsWidget);
    _mapNextBtn->setObjectName(QStringLiteral("mapNextButton"));
    _mapNextBtn->setStyleSheet(compact_button_style);
    _mapNextBtn->setToolTip(tr("Step map address forward by Step"));

    _mapSlider = new QSlider(Qt::Horizontal, _customMapControlsWidget);
    _mapSlider->setObjectName(QStringLiteral("mapSlider"));
    _mapSlider->setRange(0, 0xFFFF);
    _mapSlider->setSingleStep(16);
    _mapSlider->setPageStep(16);
    _mapSlider->setValue(0xE000);

    _mapStepCombo = new QComboBox(_customMapControlsWidget);
    _mapStepCombo->setObjectName(QStringLiteral("mapStepCombo"));
    _mapStepCombo->addItem(tr("16 B ($10)"), 16);
    _mapStepCombo->addItem(tr("1 B ($01)"), 1);
    _mapStepCombo->addItem(tr("64 B ($40)"), 64);
    _mapStepCombo->addItem(tr("256 B ($100)"), 256);
    _mapStepCombo->addItem(tr("1 KiB ($400)"), 1024);

    slider_row->addWidget(_mapPrevBtn);
    slider_row->addWidget(_mapAddrSpin);
    slider_row->addWidget(_mapNextBtn);
    slider_row->addWidget(_mapSlider, 1);
    slider_row->addWidget(new QLabel(tr("Step:"), _customMapControlsWidget));
    slider_row->addWidget(_mapStepCombo);
    custom_map_layout->addLayout(slider_row);

    // Custom Row B: Width / 1/2 W / 2x W / Height / Auto H / Layout / 16-bit LE.
    auto* const dimensions_row = new QHBoxLayout();
    dimensions_row->setSpacing(6);
    _mapWidthSpin = new QSpinBox(_customMapControlsWidget);
    _mapWidthSpin->setObjectName(QStringLiteral("mapWidthSpin"));
    _mapWidthSpin->setRange(1, kMaxUiMapDimension);
    _mapWidthSpin->setValue(16);
    _mapWidthSpin->setPrefix(tr("W:"));

    _mapWidthHalfBtn = new QPushButton(tr("1/2 W"), _customMapControlsWidget);
    _mapWidthHalfBtn->setObjectName(QStringLiteral("mapWidthHalfButton"));
    _mapWidthHalfBtn->setToolTip(tr("Halve map width"));
    _mapWidthDoubleBtn = new QPushButton(tr("2x W"), _customMapControlsWidget);
    _mapWidthDoubleBtn->setObjectName(QStringLiteral("mapWidthDoubleButton"));
    _mapWidthDoubleBtn->setToolTip(tr("Double map width"));

    _mapHeightSpin = new QSpinBox(_customMapControlsWidget);
    _mapHeightSpin->setObjectName(QStringLiteral("mapHeightSpin"));
    _mapHeightSpin->setRange(1, kMaxUiMapDimension);
    _mapHeightSpin->setValue(25);
    _mapHeightSpin->setPrefix(tr("H:"));

    _mapAutoHeightBtn = new QPushButton(tr("Auto H"), _customMapControlsWidget);
    _mapAutoHeightBtn->setObjectName(QStringLiteral("mapAutoHeightButton"));
    _mapAutoHeightBtn->setToolTip(
        tr("Auto-fit map height to contiguous valid tile indices starting at Map @"));

    _mapLayoutCombo = new QComboBox(_customMapControlsWidget);
    _mapLayoutCombo->setObjectName(QStringLiteral("mapLayoutCombo"));
    _mapLayoutCombo->addItem(tr("Row-Major"));
    _mapLayoutCombo->addItem(tr("Row-Major (Flip-Y)"));
    _mapLayoutCombo->addItem(tr("Column-Major"));

    _map16BitCheck = new QCheckBox(tr("16-bit LE"), _customMapControlsWidget);
    _map16BitCheck->setObjectName(QStringLiteral("map16BitCheck"));
    _map16BitCheck->setToolTip(tr("Read 2-byte little-endian tile indices instead of 1-byte indices"));

    dimensions_row->addWidget(_mapWidthSpin);
    dimensions_row->addWidget(_mapWidthHalfBtn);
    dimensions_row->addWidget(_mapWidthDoubleBtn);
    dimensions_row->addWidget(_mapHeightSpin);
    dimensions_row->addWidget(_mapAutoHeightBtn);
    dimensions_row->addWidget(new QLabel(tr("Layout:"), _customMapControlsWidget));
    dimensions_row->addWidget(_mapLayoutCombo);
    dimensions_row->addWidget(_map16BitCheck);
    dimensions_row->addStretch(1);
    custom_map_layout->addLayout(dimensions_row);

    _customMapControlsWidget->setVisible(false);
    main_layout->addWidget(_customMapControlsWidget);

    // Optional 1-click duplicate-half crop suggestion banner.
    _duplicateHalfBanner = new QFrame(this);
    _duplicateHalfBanner->setObjectName(QStringLiteral("duplicateHalfBannerWidget"));
    _duplicateHalfBanner->setFrameShape(QFrame::StyledPanel);
    auto* const banner_layout = new QHBoxLayout(_duplicateHalfBanner);
    banner_layout->setContentsMargins(8, 4, 8, 4);
    banner_layout->setSpacing(8);
    _duplicateHalfBannerLabel = new QLabel(_duplicateHalfBanner);
    _duplicateHalfBannerLabel->setObjectName(QStringLiteral("duplicateHalfBannerLabel"));
    _duplicateHalfBannerLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _applyDuplicateHalfCropBtn = new QPushButton(_duplicateHalfBanner);
    _applyDuplicateHalfCropBtn->setObjectName(QStringLiteral("applyDuplicateHalfCropButton"));
    banner_layout->addWidget(_duplicateHalfBannerLabel, 1);
    banner_layout->addWidget(_applyDuplicateHalfCropBtn);
    _duplicateHalfBanner->setVisible(false);
    main_layout->addWidget(_duplicateHalfBanner);

    // Header row: title + hover telemetry + sidebar shortcut when collapsed.
    auto* const map_header = new QHBoxLayout();
    map_header->setSpacing(6);
    _tab3MapTitleLabel = new QLabel(tr("Map Overview (40x25)"), this);
    _tab3MapTitleLabel->setObjectName(QStringLiteral("tab3MapTitleLabel"));
    _tab3MapTitleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _tab3MapHoverLabel = new QLabel(tr("Click cell to inspect tile"), this);
    _tab3MapHoverLabel->setObjectName(QStringLiteral("tab3MapHoverLabel"));
    _tab3MapHoverLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _tab3MapHoverLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    _tab3MapHoverLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));
    map_header->addWidget(_tab3MapTitleLabel, 1);
    map_header->addWidget(_tab3MapHoverLabel, 1);
    map_header->addWidget(_showDiscoveredMapsBtn);
    main_layout->addLayout(map_header);

    // Full-bleed free-camera World Map ViceViewportCanvas.
    _tab3MapPreview = new ViceViewportCanvas(this);
    _tab3MapPreview->setObjectName(QStringLiteral("tab3MapPreview"));
    _tab3MapPreview->setViewMode(ViceViewportCanvas::ViewMode::WorldMap);
    _tab3MapPreview->setAddressScrubEnabled(true);
    _tab3MapPreview->setMinimumSize(180, 120);
    main_layout->addWidget(_tab3MapPreview, 1);

    // Free-camera viewport and Crop toolbar.
    auto* const toolbar_row = new QHBoxLayout();
    toolbar_row->setSpacing(4);
    _zoomFitBtn = new QPushButton(tr("Fit"), this);
    _zoomFitBtn->setObjectName(QStringLiteral("mapZoomFitButton"));
    _zoomFitBtn->setStyleSheet(compact_button_style);
    _zoom100Btn = new QPushButton(tr("100%"), this);
    _zoom100Btn->setObjectName(QStringLiteral("mapZoom100Button"));
    _zoom100Btn->setStyleSheet(compact_button_style);
    _zoom200Btn = new QPushButton(tr("200%"), this);
    _zoom200Btn->setObjectName(QStringLiteral("mapZoom200Button"));
    _zoom200Btn->setStyleSheet(compact_button_style);

    _gridBtn = new QPushButton(tr("Grid"), this);
    _gridBtn->setObjectName(QStringLiteral("mapGridButton"));
    _gridBtn->setCheckable(true);
    _gridBtn->setStyleSheet(compact_button_style);

    _crtBtn = new QPushButton(tr("CRT"), this);
    _crtBtn->setObjectName(QStringLiteral("mapCrtButton"));
    _crtBtn->setCheckable(true);
    _crtBtn->setStyleSheet(compact_button_style);

    _cropToggleBtn = new QPushButton(tr("Crop"), this);
    _cropToggleBtn->setObjectName(QStringLiteral("mapCropToggleButton"));
    _cropToggleBtn->setCheckable(true);
    _cropToggleBtn->setStyleSheet(compact_button_style);
    _cropToggleBtn->setToolTip(
        tr("Drag on the map to select a non-destructive sub-region crop (right-click clears crop)"));

    _clearCropBtn = new QPushButton(tr("Clear Crop"), this);
    _clearCropBtn->setObjectName(QStringLiteral("mapClearCropButton"));
    _clearCropBtn->setStyleSheet(compact_button_style);
    _clearCropBtn->setEnabled(false);

    _inspectTileBtn = new QPushButton(tr("Inspect Tile in Tileset"), this);
    _inspectTileBtn->setObjectName(QStringLiteral("inspectTileButton"));
    _inspectTileBtn->setStyleSheet(compact_button_style);
    _inspectTileBtn->setEnabled(false);
    _inspectTileBtn->setToolTip(tr("Highlight the selected map cell's tile in the Tileset tab"));

    toolbar_row->addWidget(_zoomFitBtn);
    toolbar_row->addWidget(_zoom100Btn);
    toolbar_row->addWidget(_zoom200Btn);
    toolbar_row->addWidget(_gridBtn);
    toolbar_row->addWidget(_crtBtn);
    toolbar_row->addWidget(_cropToggleBtn);
    toolbar_row->addWidget(_clearCropBtn);
    toolbar_row->addStretch(1);
    toolbar_row->addWidget(_inspectTileBtn);
    main_layout->addLayout(toolbar_row);
}

void ViceMapTab::connectSignals()
{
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

    connect(_mapPrevBtn, &QPushButton::clicked, this, [this]() {
        const int step = std::max(1, _mapAddrSpin->singleStep());
        _mapAddrSpin->setValue(std::clamp(
            _mapAddrSpin->value() - step,
            _mapAddrSpin->minimum(),
            _mapAddrSpin->maximum()));
    });
    connect(_mapNextBtn, &QPushButton::clicked, this, [this]() {
        const int step = std::max(1, _mapAddrSpin->singleStep());
        _mapAddrSpin->setValue(std::clamp(
            _mapAddrSpin->value() + step,
            _mapAddrSpin->minimum(),
            _mapAddrSpin->maximum()));
    });
    connect(_mapAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        {
            const QSignalBlocker slider_blocker(_mapSlider);
            _mapSlider->setValue(value);
        }
        if (_mapSourceCustomRadio->isChecked()) {
            emit mapAddressChanged(value);
        }
    });
    connect(_mapSlider, &QSlider::sliderMoved, this, [this](int value) {
        const int step = std::max(1, _mapAddrSpin->singleStep());
        const int target = AlignAddressDown(value, step, _mapAddrSpin->maximum());
        {
            const QSignalBlocker spin_blocker(_mapAddrSpin);
            _mapAddrSpin->setValue(target);
        }
        if (_mapSourceCustomRadio->isChecked()) {
            emit mapAddressDragged(target);
        }
    });
    connect(_mapSlider, &QSlider::sliderReleased, this, [this]() {
        if (_mapSlider->value() != _mapAddrSpin->value()) {
            const QSignalBlocker slider_blocker(_mapSlider);
            _mapSlider->setValue(_mapAddrSpin->value());
        }
        emit addressDragFinished();
    });
    connect(_mapSlider, &QSlider::valueChanged, this, [this](int value) {
        if (_mapSlider->isSliderDown()) {
            return;
        }
        const int step = std::max(1, _mapAddrSpin->singleStep());
        const int target = AlignAddressDown(value, step, _mapAddrSpin->maximum());
        if (_mapSlider->value() != target) {
            const QSignalBlocker slider_blocker(_mapSlider);
            _mapSlider->setValue(target);
        }
        _mapAddrSpin->setValue(target);
    });
    connect(_mapStepCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ViceMapTab::onMapStepChanged);

    const auto emit_map_geometry = [this]() {
        if (_mapSourceCustomRadio->isChecked()) {
            emit mapGeometryChanged(
                QSize(_mapWidthSpin->value(), _mapHeightSpin->value()),
                MapLayoutForComboIndex(_mapLayoutCombo->currentIndex()),
                _map16BitCheck->isChecked());
        }
    };
    connect(_mapWidthSpin, qOverload<int>(&QSpinBox::valueChanged), this, [emit_map_geometry](int) {
        emit_map_geometry();
    });
    connect(_mapWidthHalfBtn, &QPushButton::clicked, this, [this]() {
        _mapWidthSpin->setValue(std::max(1, _mapWidthSpin->value() / 2));
    });
    connect(_mapWidthDoubleBtn, &QPushButton::clicked, this, [this]() {
        _mapWidthSpin->setValue(std::min(kMaxUiMapDimension, _mapWidthSpin->value() * 2));
    });
    connect(_mapHeightSpin, qOverload<int>(&QSpinBox::valueChanged), this, [emit_map_geometry](int) {
        emit_map_geometry();
    });
    connect(_mapAutoHeightBtn, &QPushButton::clicked, this, &ViceMapTab::autoHeightRequested);
    connect(_mapLayoutCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [emit_map_geometry](int) {
        emit_map_geometry();
    });
    connect(_map16BitCheck, &QCheckBox::toggled, this, [emit_map_geometry](bool) {
        emit_map_geometry();
    });

    connect(_scanMapsBtn, &QPushButton::clicked, this, &ViceMapTab::scanMapsRequested);
    connect(_showDiscoveredMapsBtn, &QPushButton::clicked, this, &ViceMapTab::showDiscoveredMapsRequested);
    connect(_applyDuplicateHalfCropBtn, &QPushButton::clicked, this, &ViceMapTab::onApplyDuplicateHalfBannerClicked);

    connect(_zoomFitBtn, &QPushButton::clicked, this, [this]() {
        _tab3MapPreview->zoomToFit();
    });
    connect(_zoom100Btn, &QPushButton::clicked, this, [this]() {
        _tab3MapPreview->setZoomFactor(1.0, std::nullopt);
    });
    connect(_zoom200Btn, &QPushButton::clicked, this, [this]() {
        _tab3MapPreview->setZoomFactor(2.0, std::nullopt);
    });
    connect(_gridBtn, &QPushButton::toggled, this, &ViceMapTab::gridToggled);
    connect(_crtBtn, &QPushButton::toggled, this, &ViceMapTab::crtPreviewToggled);
    connect(_cropToggleBtn, &QPushButton::toggled, this, [this](bool checked) {
        _tab3MapPreview->setCropModeEnabled(checked);
    });
    connect(_clearCropBtn, &QPushButton::clicked, this, [this]() {
        _tab3MapPreview->clearCropRect();
    });
    connect(_inspectTileBtn, &QPushButton::clicked, this, [this]() {
        if (_lastInspectedTileIndex >= 0) {
            emit inspectTileRequested(_lastInspectedTileIndex);
        }
    });

    connect(_tab3MapPreview, &ViceViewportCanvas::addressScrubStepped, this, &ViceMapTab::onMapScrubStepped);
    connect(_tab3MapPreview, &ViceViewportCanvas::hoveredCellChanged, this, &ViceMapTab::onMapHovered);
    connect(_tab3MapPreview, &ViceViewportCanvas::cellActivated, this, &ViceMapTab::onMapCellActivated);
    connect(_tab3MapPreview, &ViceViewportCanvas::cropRectChanged, this, &ViceMapTab::cropRectChanged);
}

void ViceMapTab::updateDuplicateHalfBannerUi()
{
    if (_duplicateHalfBanner == nullptr) {
        return;
    }
    const bool show_banner = _validSnapshot
        && !_hasActiveCrop
        && _suggestedDuplicateHalf.has_value()
        && _suggestedDuplicateHalf->isDuplicateHalf
        && _suggestedDuplicateHalf->suggestedUniqueCrop.has_value();
    if (!show_banner) {
        _duplicateHalfBanner->setVisible(false);
        return;
    }

    const vchar64::vice::MapDiscovery& discovery = *_suggestedDuplicateHalf;
    const QRect crop = *discovery.suggestedUniqueCrop;
    _duplicateHalfBannerLabel->setText(
        tr("Duplicate half detected at %1 (%2% match) — isolate unique %3x%4 map?")
            .arg(FormatHex4(discovery.address))
            .arg(static_cast<int>(discovery.nonDominantMatch * 100.0 + 0.5))
            .arg(crop.width())
            .arg(crop.height()));
    _applyDuplicateHalfCropBtn->setText(
        tr("Crop %1x%2").arg(crop.width()).arg(crop.height()));
    _duplicateHalfBanner->setVisible(true);
}
