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
 * @file vicetilestab.h
 * @brief VICE Snapshot Studio Tab 2: Standard / Arbitrary Tile Table (`1x1..16x16`)
 *        and `40x25` Bitmap Picture Rip inspector (`vchar64_ui`).
 *
 * Passively synchronized from `vchar64::vice::ViceRipSession` under
 * `QSignalBlocker`, keeping `bitmapAddrSpin` (`0xF800`/`0xFFFF`) and
 * `bitmapScreenAddrSpin` (`0xFC00`/`0xFFFF`) upper bounds strictly synchronized
 * with Tab 1 across init, VIC defaults, presets, `Allow unaligned`, and resets.
 * Receives Map -> Tileset cross-link highlights via `highlightTileIndex(int)`.
 */

#pragma once

#include <QPoint>
#include <QSize>
#include <QWidget>

#include "vice/viceripper.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QRadioButton;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QToolButton;
class ViceViewportCanvas;

namespace vchar64::vice {
class ViceRipSession;
} // namespace vchar64::vice

/**
 * @brief Workspace Tab 2 hosting asset layout mode selection, Arbitrary Tile
 *        Table controls, 40x25 Bitmap Picture Rip controls, collapsible
 *        `Advanced RAM Options` (Tile/Char Color RAM & Character Materials),
 *        and a free-camera `ViceViewportCanvas` (`"tab2Preview"`).
 */
class ViceTilesTab : public QWidget {
    Q_OBJECT

public:
    /** @brief High-level Tab 2 layout mode corresponding to the 3 layout radio buttons. */
    enum class LayoutMode : int {
        kStandard = 0,
        kTileTable = 1,
        kBitmap = 2,
    };

    explicit ViceTilesTab(QWidget* parent = nullptr);
    ~ViceTilesTab() override;

    /** @brief Passively synchronizes all controls, bounds, and `tab2Preview` from `session`. */
    void syncFromSession(
        vchar64::vice::ViceRipSession& session,
        bool allowUnaligned,
        bool validSnapshot);

    /** @brief Highlights and scrolls `tileIndex` into view on `tab2Preview` (Map -> Tileset cross-link). */
    void highlightTileIndex(int tileIndex);

    /** @brief Syncs Grid visibility onto `tab2Preview`. */
    void setGridVisible(bool visible);
    /** @brief Syncs CRT preview visibility onto `tab2Preview`. */
    void setCrtPreviewEnabled(bool enabled);

    /** @brief Detaches preview sources when no valid snapshot is loaded. */
    void clearPreview();

    /** @brief Returns the currently entered Tile Table address (`$0000`–`$FFFF`). */
    [[nodiscard]] int rememberedTileTableAddress() const noexcept;
    /** @brief Returns the currently entered Tile dimensions `(W, H)`. */
    [[nodiscard]] QSize rememberedTileSize() const noexcept;
    /** @brief Returns the currently entered Tile count (`1..1024`). */
    [[nodiscard]] int rememberedTileCount() const noexcept;
    /** @brief Returns the currently selected Tile layout enum. */
    [[nodiscard]] vchar64::vice::ViceTileLayout rememberedTileLayout() const noexcept;
    /** @brief Returns `true` when `bitmapMulticolorRadio` is checked. */
    [[nodiscard]] bool isBitmapMulticolorChecked() const noexcept;

signals:
    /** @brief Emitted when the user switches between Standard, Tile Table, and Bitmap modes. */
    void layoutModeChanged(ViceTilesTab::LayoutMode mode);
    /** @brief Emitted synchronously on discrete Tile Table address changes. */
    void tileTableAddressChanged(int address);
    /** @brief Emitted continuously while dragging `tileTableSlider`. */
    void tileTableAddressDragged(int address);
    /** @brief Emitted on slider release so pending syncs flush immediately. */
    void addressDragFinished();
    /** @brief Emitted when tile width, height, count, or byte layout changes. */
    void tileGeometryChanged(QSize tileSize, int tileCount, vchar64::vice::ViceTileLayout layout);

    /** @brief Emitted synchronously when `bitmapAddrSpin` changes. */
    void bitmapAddressChanged(int address);
    /** @brief Emitted synchronously when `bitmapScreenAddrSpin` changes. */
    void bitmapScreenAddressChanged(int address);
    /** @brief Emitted when switching between Bitmap Hi-Res and Bitmap Multicolor. */
    void bitmapModeChanged(bool multicolor);

    /** @brief Emitted when `Alt`+wheel scrubs in Standard 1x1 mode (delegated to Screen RAM). */
    void standardScreenScrubStepped(int deltaSteps);

    /** @brief Emitted when Tile/Char Color RAM checkbox or address changes. */
    void tileColorRamChanged(bool enabled, int address);
    /** @brief Emitted when Character Materials checkbox, address, or high-nibble flag changes. */
    void materialsRamChanged(bool enabled, int address, bool highNibble);

private slots:
    void onTab2ScrubStepped(int deltaSteps);
    void onTab2Hovered(const QPoint& cell);
    void onAdvancedToggleChanged(bool expanded);

private:
    void buildUi();
    void connectSignals();
    void updateAdvancedDrawerUi(bool expanded);

    bool _allowUnaligned = false;
    bool _validSnapshot = false;
    bool _hadNonDefaultAdvanced = false;

    QRadioButton* _layoutStandardRadio = nullptr;
    QRadioButton* _layoutTileTableRadio = nullptr;
    QRadioButton* _layoutBitmapRadio = nullptr;
    QStackedWidget* _layoutControlsStack = nullptr;

    QSpinBox* _tileTableAddrSpin = nullptr;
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
