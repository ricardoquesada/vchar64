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
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QString>
#include <QToolButton>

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

// Builds a native auto-raise toolbar button (no stylesheet so QMacStyle and
// Fusion draw clean native hover/checked states).
[[nodiscard]] QToolButton* MakeToolbarButton(
    const QString& text,
    QWidget* parent,
    const QString& object_name,
    bool checkable = false)
{
    auto* const btn = new QToolButton(parent);
    btn->setObjectName(object_name);
    btn->setText(text);
    btn->setAutoRaise(true);
    btn->setCheckable(checkable);
    btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    btn->setAttribute(Qt::WA_MacSmallSize);
    return btn;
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
    row->setSpacing(3);

    _zoomFitBtn = MakeToolbarButton(tr("Fit"), this, QStringLiteral("viewportZoomFitButton"));
    _zoom100Btn = MakeToolbarButton(tr("100%"), this, QStringLiteral("viewportZoom100Button"));
    _zoom200Btn = MakeToolbarButton(tr("200%"), this, QStringLiteral("viewportZoom200Button"));
    _gridBtn = MakeToolbarButton(tr("Grid"), this, QStringLiteral("viewportGridButton"), true);
    _crtBtn = MakeToolbarButton(tr("CRT"), this, QStringLiteral("viewportCrtButton"), true);
    _crtBtn->setToolTip(tr("Preview PAL chroma bleed and CRT scanlines"));

    _splitMapBtn = MakeToolbarButton(tr("Split Map"), this, QStringLiteral("tilesetSplitMapButton"), true);
    _splitMapBtn->setToolTip(tr("Show live Map preview beside the Tileset while adjusting tile parameters"));

    _cropToggleBtn = MakeToolbarButton(tr("Crop"), this, QStringLiteral("mapCropToggleButton"), true);
    _cropToggleBtn->setToolTip(tr("Drag on the map to select a non-destructive sub-region crop (right-click clears crop)"));

    _clearCropBtn = MakeToolbarButton(tr("Clear Crop"), this, QStringLiteral("mapClearCropButton"));

    _inspectTileBtn = MakeToolbarButton(tr("Inspect Tile"), this, QStringLiteral("inspectTileButton"));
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
    connect(_zoomFitBtn, &QToolButton::clicked, this, &ViceViewportToolbar::zoomFitRequested);
    connect(_zoom100Btn, &QToolButton::clicked, this, &ViceViewportToolbar::zoom100Requested);
    connect(_zoom200Btn, &QToolButton::clicked, this, &ViceViewportToolbar::zoom200Requested);
    connect(_gridBtn, &QToolButton::toggled, this, &ViceViewportToolbar::gridToggled);
    connect(_crtBtn, &QToolButton::toggled, this, &ViceViewportToolbar::crtPreviewToggled);
    connect(_splitMapBtn, &QToolButton::toggled, this, &ViceViewportToolbar::splitMapToggled);
    connect(_cropToggleBtn, &QToolButton::toggled, this, &ViceViewportToolbar::cropModeToggled);
    connect(_clearCropBtn, &QToolButton::clicked, this, &ViceViewportToolbar::clearCropRequested);
    connect(_inspectTileBtn, &QToolButton::clicked, this, [this]() {
        if (_inspectedTileIndex >= 0) {
            emit inspectTileRequested(_inspectedTileIndex);
        }
    });
}
