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

// Shared single-row viewport toolbar for all 4 stages of the VICE Snapshot
// Workbench.

#include "vice_ui/viceviewporttoolbar.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QString>

#include "vice_ui/viceuicommon.h"

namespace {

using ::vchar64::vice::ui::FormatHex2;
using ::vchar64::vice::ui::FormatHex4;

[[nodiscard]] QFrame* MakeVerticalDivider(QWidget* parent)
{
    auto* const divider = new QFrame(parent);
    divider->setFrameShape(QFrame::VLine);
    divider->setFrameShadow(QFrame::Sunken);
    return divider;
}

} // namespace

ViceViewportToolbar::ViceViewportToolbar(QWidget* parent)
    : QWidget(parent)
{
    buildUi();
    connectSignals();
    setStage(StageKind::kCharset);
    setControlsEnabled(false);
}

ViceViewportToolbar::~ViceViewportToolbar() = default;

void ViceViewportToolbar::setStage(StageKind stage)
{
    _stage = stage;
    const bool is_tileset = (stage == StageKind::kTileset);
    const bool is_map = (stage == StageKind::kMap);

    _splitMapBtn->setVisible(is_tileset);
    _cropToggleBtn->setVisible(is_map);
    _clearCropBtn->setVisible(is_map);
    _inspectTileBtn->setVisible(is_map);

    if (!is_map && _cropToggleBtn->isChecked()) {
        const QSignalBlocker blocker(_cropToggleBtn);
        _cropToggleBtn->setChecked(false);
    }
}

void ViceViewportToolbar::setControlsEnabled(bool enabled)
{
    _controlsEnabled = enabled;
    _zoomFitBtn->setEnabled(enabled);
    _zoom100Btn->setEnabled(enabled);
    _zoom200Btn->setEnabled(enabled);
    _gridBtn->setEnabled(enabled);
    _crtBtn->setEnabled(enabled);
    _splitMapBtn->setEnabled(enabled);
    _cropToggleBtn->setEnabled(enabled);
    _clearCropBtn->setEnabled(enabled && _hasActiveCrop);
    _inspectTileBtn->setEnabled(enabled && _inspectedTileIndex >= 0);
}

void ViceViewportToolbar::setGridVisible(bool visible)
{
    const QSignalBlocker blocker(_gridBtn);
    _gridBtn->setChecked(visible);
}

void ViceViewportToolbar::setCrtPreviewEnabled(bool enabled)
{
    const QSignalBlocker blocker(_crtBtn);
    _crtBtn->setChecked(enabled);
}

void ViceViewportToolbar::setSplitMapEnabled(bool enabled)
{
    const QSignalBlocker blocker(_splitMapBtn);
    _splitMapBtn->setChecked(enabled);
}

void ViceViewportToolbar::setCropModeEnabled(bool enabled)
{
    const QSignalBlocker blocker(_cropToggleBtn);
    _cropToggleBtn->setChecked(enabled);
}

void ViceViewportToolbar::setHasActiveCrop(bool has_crop)
{
    _hasActiveCrop = has_crop;
    _clearCropBtn->setEnabled(_controlsEnabled && _hasActiveCrop);
}

void ViceViewportToolbar::setInspectedTile(int tile_index)
{
    _inspectedTileIndex = tile_index;
    if (tile_index < 0) {
        _inspectTileBtn->setText(tr("Inspect Tile"));
        _inspectTileBtn->setEnabled(false);
    } else {
        const QString hex = (tile_index > 0xFF)
            ? FormatHex4(static_cast<unsigned int>(tile_index))
            : FormatHex2(static_cast<unsigned int>(tile_index));
        _inspectTileBtn->setText(tr("Inspect Tile %1").arg(hex));
        _inspectTileBtn->setEnabled(_controlsEnabled);
    }
}

void ViceViewportToolbar::setHoverText(const QString& text)
{
    _hoverLabel->setText(text);
}

void ViceViewportToolbar::buildUi()
{
    auto* const row = new QHBoxLayout(this);
    row->setContentsMargins(2, 2, 2, 2);
    row->setSpacing(4);

    const QString btn_style = QStringLiteral(
        "QPushButton { min-width: 0px; padding: 2px 8px; border: 1px solid rgba(150, 156, 168, 70); border-radius: 4px; }"
        "QPushButton:checked { background-color: rgba(110, 145, 200, 80); border-color: rgba(150, 185, 235, 180); }");

    _zoomFitBtn = new QPushButton(tr("Fit"), this);
    _zoomFitBtn->setObjectName(QStringLiteral("viewportZoomFitButton"));
    _zoomFitBtn->setStyleSheet(btn_style);

    _zoom100Btn = new QPushButton(tr("100%"), this);
    _zoom100Btn->setObjectName(QStringLiteral("viewportZoom100Button"));
    _zoom100Btn->setStyleSheet(btn_style);

    _zoom200Btn = new QPushButton(tr("200%"), this);
    _zoom200Btn->setObjectName(QStringLiteral("viewportZoom200Button"));
    _zoom200Btn->setStyleSheet(btn_style);

    _gridBtn = new QPushButton(tr("Grid"), this);
    _gridBtn->setObjectName(QStringLiteral("viewportGridButton"));
    _gridBtn->setCheckable(true);
    _gridBtn->setStyleSheet(btn_style);

    _crtBtn = new QPushButton(tr("CRT"), this);
    _crtBtn->setObjectName(QStringLiteral("viewportCrtButton"));
    _crtBtn->setCheckable(true);
    _crtBtn->setStyleSheet(btn_style);
    _crtBtn->setToolTip(tr("Preview PAL chroma bleed and CRT scanlines"));

    _splitMapBtn = new QPushButton(tr("Split Map"), this);
    _splitMapBtn->setObjectName(QStringLiteral("tilesetSplitMapButton"));
    _splitMapBtn->setCheckable(true);
    _splitMapBtn->setStyleSheet(btn_style);
    _splitMapBtn->setToolTip(tr("Show live Map preview beside the Tileset while adjusting tile parameters"));

    _cropToggleBtn = new QPushButton(tr("Crop"), this);
    _cropToggleBtn->setObjectName(QStringLiteral("mapCropToggleButton"));
    _cropToggleBtn->setCheckable(true);
    _cropToggleBtn->setStyleSheet(btn_style);
    _cropToggleBtn->setToolTip(tr("Drag on the map to select a non-destructive sub-region crop (right-click clears crop)"));

    _clearCropBtn = new QPushButton(tr("Clear Crop"), this);
    _clearCropBtn->setObjectName(QStringLiteral("mapClearCropButton"));
    _clearCropBtn->setStyleSheet(btn_style);

    _inspectTileBtn = new QPushButton(tr("Inspect Tile"), this);
    _inspectTileBtn->setObjectName(QStringLiteral("inspectTileButton"));
    _inspectTileBtn->setStyleSheet(btn_style);
    _inspectTileBtn->setToolTip(tr("Jump to the Tileset stage and highlight the clicked map tile"));

    _hoverLabel = new QLabel(tr("Alt+Wheel: scrub RAM"), this);
    _hoverLabel->setObjectName(QStringLiteral("viewportHoverLabel"));
    _hoverLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _hoverLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    _hoverLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));

    row->addWidget(_zoomFitBtn);
    row->addWidget(_zoom100Btn);
    row->addWidget(_zoom200Btn);
    row->addWidget(MakeVerticalDivider(this));
    row->addWidget(_gridBtn);
    row->addWidget(_crtBtn);
    row->addWidget(MakeVerticalDivider(this));
    row->addWidget(_splitMapBtn);
    row->addWidget(_cropToggleBtn);
    row->addWidget(_clearCropBtn);
    row->addWidget(_inspectTileBtn);
    row->addWidget(_hoverLabel, 1);
}

void ViceViewportToolbar::connectSignals()
{
    connect(_zoomFitBtn, &QPushButton::clicked, this, &ViceViewportToolbar::zoomFitRequested);
    connect(_zoom100Btn, &QPushButton::clicked, this, &ViceViewportToolbar::zoom100Requested);
    connect(_zoom200Btn, &QPushButton::clicked, this, &ViceViewportToolbar::zoom200Requested);
    connect(_gridBtn, &QPushButton::toggled, this, &ViceViewportToolbar::gridToggled);
    connect(_crtBtn, &QPushButton::toggled, this, &ViceViewportToolbar::crtPreviewToggled);
    connect(_splitMapBtn, &QPushButton::toggled, this, &ViceViewportToolbar::splitMapToggled);
    connect(_cropToggleBtn, &QPushButton::toggled, this, &ViceViewportToolbar::cropModeToggled);
    connect(_clearCropBtn, &QPushButton::clicked, this, &ViceViewportToolbar::clearCropRequested);
    connect(_inspectTileBtn, &QPushButton::clicked, this, [this]() {
        if (_inspectedTileIndex >= 0) {
            emit inspectTileRequested(_inspectedTileIndex);
        }
    });
}
