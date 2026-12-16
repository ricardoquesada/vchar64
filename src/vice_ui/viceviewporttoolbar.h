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

#ifndef VCHAR64_VICE_UI_VICEVIEWPORTTOOLBAR_H_
#define VCHAR64_VICE_UI_VICEVIEWPORTTOOLBAR_H_

// Shared single-row viewport toolbar rendered directly above the active preview
// stage in the VICE Snapshot Workbench (`vchar64_ui`).
//
// Consolidates zoom presets (Fit / 100% / 200%), Grid and CRT display toggles,
// contextual stage tools (Split Map on Tileset; Crop / Clear Crop / Inspect
// Tile on Map), and the right-aligned hover coordinate / hex readout.

#include <QLabel>
#include <QString>
#include <QToolButton>
#include <QWidget>

class ViceViewportToolbar : public QWidget {
    Q_OBJECT

public:
    enum class StageKind : int {
        kCharset = 0,
        kTileset = 1,
        kMap = 2,
        kBitmap = 3,
    };

    explicit ViceViewportToolbar(QWidget* parent = nullptr);
    ~ViceViewportToolbar() override;

    // Shows only the contextual tool buttons appropriate for `stage`.
    void setStage(StageKind stage);

    // Enables or disables all interactive viewport buttons.
    void setControlsEnabled(bool enabled);

    // Programmatically syncs toggle buttons without emitting signals.
    void setGridVisible(bool visible);
    void setCrtPreviewEnabled(bool enabled);
    void setSplitMapEnabled(bool enabled);
    void setCropModeEnabled(bool enabled);
    void setHasActiveCrop(bool hasCrop);

    // Updates the Inspect Tile button text and enabled state on the Map stage.
    void setInspectedTile(int tileIndex);

    // Updates the right-aligned hover coordinate / hex readout.
    void setHoverText(const QString& text);

signals:
    void zoomFitRequested();
    void zoom100Requested();
    void zoom200Requested();
    void gridToggled(bool visible);
    void crtPreviewToggled(bool enabled);
    void splitMapToggled(bool enabled);
    void cropModeToggled(bool enabled);
    void clearCropRequested();
    void inspectTileRequested(int tileIndex);

private:
    void buildUi();
    void connectSignals();

    StageKind _stage = StageKind::kCharset;
    bool _controlsEnabled = false;
    bool _hasActiveCrop = false;
    int _inspectedTileIndex = -1;

    QToolButton* _zoomFitBtn = nullptr;
    QToolButton* _zoom100Btn = nullptr;
    QToolButton* _zoom200Btn = nullptr;
    QToolButton* _gridBtn = nullptr;
    QToolButton* _crtBtn = nullptr;

    QToolButton* _splitMapBtn = nullptr;
    QToolButton* _cropToggleBtn = nullptr;
    QToolButton* _clearCropBtn = nullptr;
    QToolButton* _inspectTileBtn = nullptr;

    QLabel* _hoverLabel = nullptr;
};

#endif // VCHAR64_VICE_UI_VICEVIEWPORTTOOLBAR_H_
