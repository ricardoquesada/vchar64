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

/**
 * @file vicemaptab.h
 * @brief VICE Snapshot Studio Tab 3: full-bleed World Map free-camera inspector,
 *        non-destructive interactive Crop tool, 1-click duplicate-half crop
 *        banner, and Map -> Tileset click cross-link (`vchar64_ui`).
 *
 * Passively synchronized from `vchar64::vice::ViceRipSession` under
 * `QSignalBlocker`. Discovered map candidates live canonically inside
 * `ViceDiscoverySidebar` (`"mapCandidateListWidget"`); when the sidebar is
 * collapsed, Tab 3 exposes `"Show Discovered Maps"` (`"showDiscoveredMapsButton"`)
 * so candidates are always one click away.
 */

#pragma once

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

/**
 * @brief Workspace Tab 3 hosting custom RAM map controls, free-camera zoom /
 *        Grid / CRT / Crop toolbar, 1-click duplicate-half crop banner, and
 *        full-bleed `ViceViewportCanvas` (`"tab3MapPreview"`).
 */
class ViceMapTab : public QWidget {
    Q_OBJECT

public:
    explicit ViceMapTab(QWidget* parent = nullptr);
    ~ViceMapTab() override;

    /** @brief Passively synchronizes all controls, crop overlay, and `tab3MapPreview` from `session`. */
    void syncFromSession(
        vchar64::vice::ViceRipSession& session,
        bool validSnapshot);

    /** @brief Shows `"Show Discovered Maps"` whenever the left `ViceDiscoverySidebar` is collapsed. */
    void setSidebarVisible(bool sidebarVisible);

    /** @brief Updates the 1-click duplicate-half crop banner for the currently active map. */
    void setSuggestedDuplicateHalfDiscovery(
        const std::optional<vchar64::vice::MapDiscovery>& discovery,
        bool hasActiveCrop);

    /** @brief Syncs Grid toggle button and `tab3MapPreview` programmatically without emitting signals. */
    void setGridVisible(bool visible);
    /** @brief Syncs CRT toggle button and `tab3MapPreview` programmatically without emitting signals. */
    void setCrtPreviewEnabled(bool enabled);

    /** @brief Detaches preview sources and hides banners when no valid snapshot is loaded. */
    void clearPreview();

    /** @brief Returns the last entered Custom Map RAM address (`$0000`–`$FFFF`). */
    [[nodiscard]] int rememberedCustomMapAddress() const noexcept;
    /** @brief Returns the last entered Custom Map dimensions `(W, H)`. */
    [[nodiscard]] QSize rememberedCustomMapSize() const noexcept;
    /** @brief Returns the selected `ViceMapLayout`. */
    [[nodiscard]] vchar64::vice::ViceMapLayout rememberedMapLayout() const noexcept;
    /** @brief Returns `true` when `map16BitCheck` is checked. */
    [[nodiscard]] bool isMap16BitChecked() const noexcept;

signals:
    /** @brief Emitted when switching between Live Screen RAM (`false`) and Custom RAM Map (`true`). */
    void mapSourceChanged(bool customMap);
    /** @brief Emitted synchronously on discrete Custom Map address changes. */
    void mapAddressChanged(int address);
    /** @brief Emitted continuously while dragging `mapSlider`. */
    void mapAddressDragged(int address);
    /** @brief Emitted when slider dragging finishes so pending syncs flush immediately. */
    void addressDragFinished();
    /** @brief Emitted when Custom Map width, height, layout, or 16-bit LE changes. */
    void mapGeometryChanged(QSize mapSize, vchar64::vice::ViceMapLayout layout, bool map16BitLE);

    /** @brief Emitted when `Auto H` is clicked. */
    void autoHeightRequested();
    /** @brief Emitted when `Scan Maps` is clicked. */
    void scanMapsRequested();
    /** @brief Emitted when `"Show Discovered Maps"` is clicked (re-opens sidebar). */
    void showDiscoveredMapsRequested();

    /** @brief Emitted when `Alt`+wheel scrubs in Live Screen RAM mode (delegated to Screen RAM). */
    void screenScrubStepped(int deltaSteps);

    /** @brief Emitted when interactive Crop dragging or Clear Crop updates the crop rect. */
    void cropRectChanged(std::optional<QRect> cropRect);
    /** @brief Emitted when the 1-click duplicate-half banner button is clicked. */
    void applySuggestedCropRequested(const QRect& suggestedCrop);

    /** @brief Emitted when a map cell is clicked (or `"Inspect Tile $XX in Tileset"` is clicked). */
    void inspectTileRequested(int tileIndex);

    /** @brief Emitted when the Map toolbar `Grid` button toggles. */
    void gridToggled(bool visible);
    /** @brief Emitted when the Map toolbar `CRT` button toggles. */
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
    QSpinBox* _mapAddrSpin = nullptr;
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
