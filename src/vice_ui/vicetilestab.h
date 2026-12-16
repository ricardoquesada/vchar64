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

#ifndef VCHAR64_VICE_UI_VICETILESTAB_H_
#define VCHAR64_VICE_UI_VICETILESTAB_H_

#include <QPoint>
#include <QSize>
#include <QWidget>

#include "vice/viceripper.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QRadioButton;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QToolButton;
class ViceViewportCanvas;

namespace vchar64::vice {
class ViceRipSession;
} // namespace vchar64::vice

// VICE Snapshot Studio Tab 2 hosting asset layout mode selection, Arbitrary
// Tile Table (1x1..16x16) controls, 40x25 Bitmap Picture Rip controls,
// collapsible Advanced RAM Options (Tile/Char Color RAM and Character
// Materials), and a free-camera ViceViewportCanvas ("tab2Preview").
//
// Passively synchronized from vchar64::vice::ViceRipSession under
// QSignalBlocker, keeping bitmapAddrSpin (0xF800/0xFFFF) and
// bitmapScreenAddrSpin (0xFC00/0xFFFF) upper bounds synchronized with Tab 1
// across initialization, VIC defaults, presets, Allow unaligned, and resets.
// Receives Map-to-Tileset cross-link highlights via highlightTileIndex(int).
class ViceTilesTab : public QWidget {
    Q_OBJECT

public:
    // High-level Tab 2 layout mode corresponding to the 3 layout radio buttons.
    enum class LayoutMode : int {
        kStandard = 0,
        kTileTable = 1,
        kBitmap = 2,
    };

    explicit ViceTilesTab(QWidget* parent = nullptr);
    ~ViceTilesTab() override;

    // Passively synchronizes all controls, bounds, and tab2Preview from
    // session.
    void syncFromSession(
        vchar64::vice::ViceRipSession& session,
        bool allowUnaligned,
        bool validSnapshot);

    // Highlights and scrolls tileIndex into view on tab2Preview for
    // Map-to-Tileset cross-linking.
    void highlightTileIndex(int tileIndex);

    // Syncs Grid visibility onto tab2Preview.
    void setGridVisible(bool visible);
    // Syncs CRT preview visibility onto tab2Preview.
    void setCrtPreviewEnabled(bool enabled);

    // Detaches preview sources when no valid snapshot is loaded.
    void clearPreview();

    // Returns the currently entered Tile Table address ($0000..$FFFF).
    [[nodiscard]] int rememberedTileTableAddress() const noexcept;
    // Returns the currently entered Tile dimensions (W, H).
    [[nodiscard]] QSize rememberedTileSize() const noexcept;
    // Returns the currently entered Tile count (1..1024).
    [[nodiscard]] int rememberedTileCount() const noexcept;
    // Returns the currently selected Tile layout enum.
    [[nodiscard]] vchar64::vice::ViceTileLayout rememberedTileLayout() const noexcept;
    // Returns true when bitmapMulticolorRadio is checked.
    [[nodiscard]] bool isBitmapMulticolorChecked() const noexcept;

signals:
    // Emitted when the user switches between Standard, Tile Table, and Bitmap
    // modes.
    void layoutModeChanged(ViceTilesTab::LayoutMode mode);
    // Emitted synchronously on discrete Tile Table address changes.
    void tileTableAddressChanged(int address);
    // Emitted continuously while dragging tileTableSlider.
    void tileTableAddressDragged(int address);
    // Emitted on slider release so pending syncs flush immediately.
    void addressDragFinished();
    // Emitted when tile width, height, count, or byte layout changes.
    void tileGeometryChanged(QSize tileSize, int tileCount, vchar64::vice::ViceTileLayout layout);

    // Emitted synchronously when bitmapAddrSpin changes.
    void bitmapAddressChanged(int address);
    // Emitted synchronously when bitmapScreenAddrSpin changes.
    void bitmapScreenAddressChanged(int address);
    // Emitted when switching between Bitmap Hi-Res and Bitmap Multicolor.
    void bitmapModeChanged(bool multicolor);

    // Emitted when Alt+wheel scrubs in Standard 1x1 mode (delegated to Screen
    // RAM).
    void standardScreenScrubStepped(int deltaSteps);

    // Emitted when the Tile/Char Color RAM checkbox or address changes.
    void tileColorRamChanged(bool enabled, int address);
    // Emitted when the Character Materials checkbox, address, or high-nibble
    // flag changes.
    void materialsRamChanged(bool enabled, int address, bool highNibble);

private slots:
    void onTab2ScrubStepped(int deltaSteps);
    void onTab2Hovered(const QPoint& cell);
    void onAdvancedToggleChanged(bool expanded);

private:
    void buildUi();
    void connectSignals();
    void setActiveLayoutStackPage(int pageIndex);
    void updateAdvancedDrawerUi(bool expanded);

    bool _allowUnaligned = false;
    bool _validSnapshot = false;
    bool _hadNonDefaultAdvanced = false;

    QRadioButton* _layoutStandardRadio = nullptr;
    QRadioButton* _layoutTileTableRadio = nullptr;
    QRadioButton* _layoutBitmapRadio = nullptr;
    QStackedWidget* _layoutControlsStack = nullptr;

    QPushButton* _tileTablePrevBtn = nullptr;
    QSpinBox* _tileTableAddrSpin = nullptr;
    QPushButton* _tileTableNextBtn = nullptr;
    QSpinBox* _tileWidthSpin = nullptr;
    QSpinBox* _tileHeightSpin = nullptr;
    QSpinBox* _tileCountSpin = nullptr;
    QComboBox* _tileLayoutCombo = nullptr;
    QSlider* _tileTableSlider = nullptr;

    QSpinBox* _bitmapAddrSpin = nullptr;
    QSpinBox* _bitmapScreenAddrSpin = nullptr;
    QRadioButton* _bitmapHiResRadio = nullptr;
    QRadioButton* _bitmapMulticolorRadio = nullptr;

    QToolButton* _advancedToggleBtn = nullptr;
    QWidget* _advancedDrawer = nullptr;
    QCheckBox* _tileColorRamCheck = nullptr;
    QSpinBox* _tileColorRamAddrSpin = nullptr;
    QCheckBox* _materialsRamCheck = nullptr;
    QSpinBox* _materialsRamAddrSpin = nullptr;
    QCheckBox* _materialsHighNibbleCheck = nullptr;

    QLabel* _tab2PreviewTitleLabel = nullptr;
    QLabel* _tab2HoverLabel = nullptr;
    ViceViewportCanvas* _tab2Preview = nullptr;
};

#endif // VCHAR64_VICE_UI_VICETILESTAB_H_
