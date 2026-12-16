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

#ifndef VCHAR64_VICE_UI_VICEMAPTAB_H_
#define VCHAR64_VICE_UI_VICEMAPTAB_H_

#include <cstdint>
#include <optional>

#include <QPoint>
#include <QRect>
#include <QSize>
#include <QWidget>

#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"

class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QPushButton;
class QRadioButton;
class QSlider;
class QSpinBox;
class ViceViewportCanvas;

namespace vchar64::vice {
class ViceRipSession;
} // namespace vchar64::vice

// VICE Snapshot Studio Tab 3 hosting custom RAM map controls, free-camera zoom,
// Grid, CRT, and non-destructive interactive Crop toolbar, 1-click
// duplicate-half crop banner, Map-to-Tileset click cross-link, and full-bleed
// ViceViewportCanvas ("tab3MapPreview").
//
// Passively synchronized from vchar64::vice::ViceRipSession under
// QSignalBlocker. Discovered map candidates live canonically inside
// ViceDiscoverySidebar ("mapCandidateListWidget"); when the sidebar is
// collapsed, Tab 3 exposes "Show Discovered Maps" ("showDiscoveredMapsButton")
// so candidates remain one click away.
class ViceMapTab : public QWidget {
    Q_OBJECT

public:
    explicit ViceMapTab(QWidget* parent = nullptr);
    ~ViceMapTab() override;

    // Passively synchronizes all controls, crop overlay, and tab3MapPreview
    // from session.
    void syncFromSession(
        vchar64::vice::ViceRipSession& session,
        bool validSnapshot);

    // Shows "Show Discovered Maps" whenever the left ViceDiscoverySidebar is
    // collapsed.
    void setSidebarVisible(bool sidebarVisible);

    // Updates the 1-click duplicate-half crop banner for the currently active
    // map.
    void setSuggestedDuplicateHalfDiscovery(
        const std::optional<vchar64::vice::MapDiscovery>& discovery,
        bool hasActiveCrop);

    // Syncs the Grid toggle button and tab3MapPreview programmatically without
    // emitting signals.
    void setGridVisible(bool visible);
    // Syncs the CRT toggle button and tab3MapPreview programmatically without
    // emitting signals.
    void setCrtPreviewEnabled(bool enabled);

    // Detaches preview sources and hides banners when no valid snapshot is
    // loaded.
    void clearPreview();

    // Returns the last entered Custom Map RAM address ($0000..$FFFF).
    [[nodiscard]] int rememberedCustomMapAddress() const noexcept;
    // Returns the last entered Custom Map dimensions (W, H).
    [[nodiscard]] QSize rememberedCustomMapSize() const noexcept;
    // Returns the selected ViceMapLayout.
    [[nodiscard]] vchar64::vice::ViceMapLayout rememberedMapLayout() const noexcept;
    // Returns true when map16BitCheck is checked.
    [[nodiscard]] bool isMap16BitChecked() const noexcept;

signals:
    // Emitted when switching between Live Screen RAM (false) and Custom RAM Map
    // (true).
    void mapSourceChanged(bool customMap);
    // Emitted synchronously on discrete Custom Map address changes.
    void mapAddressChanged(int address);
    // Emitted continuously while dragging mapSlider.
    void mapAddressDragged(int address);
    // Emitted when slider dragging finishes so pending syncs flush immediately.
    void addressDragFinished();
    // Emitted when Custom Map width, height, layout, or 16-bit LE changes.
    void mapGeometryChanged(QSize mapSize, vchar64::vice::ViceMapLayout layout, bool map16BitLE);

    // Emitted when Auto H is clicked.
    void autoHeightRequested();
    // Emitted when Scan Maps is clicked.
    void scanMapsRequested();
    // Emitted when "Show Discovered Maps" is clicked to reopen the sidebar.
    void showDiscoveredMapsRequested();

    // Emitted when Alt+wheel scrubs in Live Screen RAM mode (delegated to
    // Screen RAM).
    void screenScrubStepped(int deltaSteps);

    // Emitted when interactive Crop dragging or Clear Crop updates the crop
    // rect.
    void cropRectChanged(std::optional<QRect> cropRect);
    // Emitted when the 1-click duplicate-half banner button is clicked.
    void applySuggestedCropRequested(const QRect& suggestedCrop);

    // Emitted when a map cell or "Inspect Tile $XX in Tileset" is clicked.
    void inspectTileRequested(int tileIndex);

    // Emitted when the Map toolbar Grid button toggles.
    void gridToggled(bool visible);
    // Emitted when the Map toolbar CRT button toggles.
    void crtPreviewToggled(bool enabled);

private slots:
    void onMapStepChanged(int index);
    void onMapScrubStepped(int deltaSteps);
    void onMapHovered(const QPoint& cell);
    void onMapCellActivated(const QPoint& cell);
    void onApplyDuplicateHalfBannerClicked();

private:
    void buildUi();
    void connectSignals();
    void updateDuplicateHalfBannerUi();

    bool _validSnapshot = false;
    bool _sidebarVisible = true;
    bool _hasActiveCrop = false;
    uint16_t _screenRamAddress = 0x0400U;
    int _lastInspectedTileIndex = -1;
    std::optional<vchar64::vice::MapDiscovery> _suggestedDuplicateHalf;

    QRadioButton* _mapSourceScreenRadio = nullptr;
    QRadioButton* _mapSourceCustomRadio = nullptr;
    QLabel* _liveScreenHintLabel = nullptr;
    QWidget* _customMapControlsWidget = nullptr;
    QPushButton* _mapPrevBtn = nullptr;
    QSpinBox* _mapAddrSpin = nullptr;
    QPushButton* _mapNextBtn = nullptr;
    QComboBox* _mapStepCombo = nullptr;
    QSlider* _mapSlider = nullptr;
    QPushButton* _scanMapsBtn = nullptr;
    QPushButton* _showDiscoveredMapsBtn = nullptr;

    QSpinBox* _mapWidthSpin = nullptr;
    QPushButton* _mapWidthHalfBtn = nullptr;
    QPushButton* _mapWidthDoubleBtn = nullptr;
    QSpinBox* _mapHeightSpin = nullptr;
    QPushButton* _mapAutoHeightBtn = nullptr;
    QComboBox* _mapLayoutCombo = nullptr;
    QCheckBox* _map16BitCheck = nullptr;

    QFrame* _duplicateHalfBanner = nullptr;
    QLabel* _duplicateHalfBannerLabel = nullptr;
    QPushButton* _applyDuplicateHalfCropBtn = nullptr;

    QLabel* _tab3MapTitleLabel = nullptr;
    QLabel* _tab3MapHoverLabel = nullptr;
    ViceViewportCanvas* _tab3MapPreview = nullptr;

    QPushButton* _zoomFitBtn = nullptr;
    QPushButton* _zoom100Btn = nullptr;
    QPushButton* _zoom200Btn = nullptr;
    QPushButton* _gridBtn = nullptr;
    QPushButton* _crtBtn = nullptr;
    QPushButton* _cropToggleBtn = nullptr;
    QPushButton* _clearCropBtn = nullptr;
    QPushButton* _inspectTileBtn = nullptr;
};

#endif // VCHAR64_VICE_UI_VICEMAPTAB_H_
