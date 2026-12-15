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
 * @file vicecharsettab.h
 * @brief VICE Snapshot Studio Tab 1: side-by-side Charset (`16x16`) & Screen RAM
 *        (`40x25` / Tile Map) free-camera inspector (`vchar64_ui`).
 *
 * Passively synchronized from `vchar64::vice::ViceRipSession` under
 * `QSignalBlocker`, emitting clean intent signals back to `ImportVICEDialog`.
 * Preserves all required `objectName`s and houses `Allow unaligned` and custom
 * `Color RAM @` inside a collapsible `Advanced RAM Options` drawer that stays
 * instantiated for `findChild` lookup and auto-expands whenever a non-default
 * advanced setting is active.
 */

#pragma once

#include <array>
#include <vector>

#include <QPoint>
#include <QWidget>

#include "core/spritebank.h"
#include "vice/viceripper.h"
#include "vice_ui/vicememorymapbar.h"

class ColorRectWidget;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QToolButton;
class ViceViewportCanvas;

namespace vchar64::vice {
class ViceRipSession;
} // namespace vchar64::vice

/**
 * @brief Workspace Tab 1 hosting side-by-side `ViceViewportCanvas` previews for
 *        the `16x16` Charset and active Screen RAM (with optional Active VIC-II
 *        Sprite Overlay), VIC Bank quick pills, clickable palette override
 *        swatches, and a collapsible `Advanced RAM Options` drawer.
 */
class ViceCharsetTab : public QWidget {
    Q_OBJECT

public:
    /** @brief Clickable Tab 1 palette swatch identifiers (`$D021`–`$D024` + Global FG). */
    enum class SwatchSlot : int {
        kBg = 0,
        kMc1 = 1,
        kMc2 = 2,
        kBg3 = 3,
        kFg = 4,
    };

    explicit ViceCharsetTab(QWidget* parent = nullptr);
    ~ViceCharsetTab() override;

    /** @brief Passively synchronizes all controls, swatches, and canvases from `session`. */
    void syncFromSession(
        vchar64::vice::ViceRipSession& session,
        bool allowUnaligned,
        bool validSnapshot);

    /** @brief Supplies active VIC-II sprites and hardware metadata for the Screen RAM overlay. */
    void setActiveVicOverlaySprites(
        const vchar64::SpriteBank& sprites,
        const std::vector<vchar64::vice::ViceSpriteMeta>& spriteMeta);
    /** @brief Clears active VIC-II overlay sprites on the Screen RAM canvas. */
    void clearActiveVicOverlaySprites();

    /** @brief Sets the `Show Sprites` overlay checkbox programmatically without emitting signals. */
    void setShowSpritesOverlay(bool enabled);
    /** @brief Returns `true` when `showSpritesOverlayCheck` is checked. */
    [[nodiscard]] bool isShowSpritesOverlayChecked() const noexcept;

    /** @brief Syncs Grid checkbox and both Tab 1 canvases programmatically without emitting signals. */
    void setGridVisible(bool visible);
    /** @brief Syncs CRT preview checkbox and both Tab 1 canvases programmatically without emitting signals. */
    void setCrtPreviewEnabled(bool enabled);

    /** @brief Highlights a character index (`0..255`) inside `charsetPreview` and scrolls it into view. */
    void highlightCharIndex(int charIndex);

    /** @brief Detaches preview sources when no valid snapshot is loaded. */
    void clearPreviews();

signals:
    /** @brief Emitted synchronously on discrete Charset address changes. */
    void charsetAddressChanged(int address);
    /** @brief Emitted continuously during `charsetSlider` drags (routed through 16 ms coalescing). */
    void charsetAddressDragged(int address);
    /** @brief Emitted synchronously on discrete Screen RAM address changes. */
    void screenAddressChanged(int address);
    /** @brief Emitted continuously during `screenSlider` drags (routed through 16 ms coalescing). */
    void screenAddressDragged(int address);
    /** @brief Emitted when a slider drag finishes so pending syncs flush immediately. */
    void addressDragFinished();

    /** @brief Emitted when `allowUnalignedCheck` or a fine address step toggles unaligned addressing. */
    void allowUnalignedToggled(bool enabled);
    /** @brief Emitted when one of the 4 VIC Bank quick buttons (`0..3`) is clicked. */
    void vicBankSelected(int bankIndex);
    /** @brief Emitted when `charModeCombo` changes (`0=Hi-Res, 1=Multicolor, 2=ECM`). */
    void charModeChanged(int comboIndex);
    /** @brief Emitted when `fgModeCombo` changes (`0..3` legacy combo index order). */
    void fgModeChanged(int comboIndex);
    /** @brief Emitted when custom `Color RAM @` checkbox or address spinbox changes. */
    void customColorRamChanged(bool enabled, int address);

    /** @brief Emitted when `displayGridCheck` toggles. */
    void gridToggled(bool visible);
    /** @brief Emitted when `displayCrtCheck` toggles. */
    void crtPreviewToggled(bool enabled);
    /** @brief Emitted when `showSpritesOverlayCheck` toggles. */
    void showSpritesOverlayToggled(bool enabled);

    /** @brief Emitted when a clickable palette swatch (`SwatchSlot`) is clicked. */
    void swatchClicked(int swatchSlot);
    /** @brief Emitted when `resetColorsButton` is clicked. */
    void resetColorsRequested();

    /** @brief Emitted when the user focuses/edits Charset vs Screen controls (for Memory Map Bar routing). */
    void focusedPointerChanged(ViceMemoryMapBar::PinKind kind);

private slots:
    void onCharsetStepChanged(int index);
    void onScreenStepChanged(int index);
    void onCharsetScrubStepped(int deltaSteps);
    void onScreenScrubStepped(int deltaSteps);
    void onCharsetHovered(const QPoint& cell);
    void onScreenHovered(const QPoint& cell);
    void onScreenCellActivated(const QPoint& cell);
    void onAdvancedToggleChanged(bool expanded);

private:
    void buildUi();
    void connectSignals();
    void updateAdvancedDrawerUi(bool expanded);

    bool _allowUnaligned = false;
    bool _validSnapshot = false;
    bool _hadNonDefaultAdvanced = false;

    ViceViewportCanvas* _charsetPreview = nullptr;
    ViceViewportCanvas* _screenPreview = nullptr;
    QLabel* _charsetHoverLabel = nullptr;
    QLabel* _bitmapCharsetHintLabel = nullptr;
    QLabel* _screenTitleLabel = nullptr;
    QLabel* _screenHoverLabel = nullptr;

    QPushButton* _charsetPrevBtn = nullptr;
    QSpinBox* _charsetAddrSpin = nullptr;
    QPushButton* _charsetNextBtn = nullptr;
    QComboBox* _charsetStepCombo = nullptr;
    QSlider* _charsetSlider = nullptr;

    QPushButton* _screenPrevBtn = nullptr;
    QSpinBox* _screenAddrSpin = nullptr;
    QPushButton* _screenNextBtn = nullptr;
    QComboBox* _screenStepCombo = nullptr;
    QSlider* _screenSlider = nullptr;

    QCheckBox* _displayGridCheck = nullptr;
    QCheckBox* _displayCrtCheck = nullptr;
    QCheckBox* _showSpritesOverlayCheck = nullptr;
    QComboBox* _charModeCombo = nullptr;
    QComboBox* _fgModeCombo = nullptr;
    std::array<QPushButton*, 4> _vicBankBtns { };

    ColorRectWidget* _swatchBg = nullptr;
    ColorRectWidget* _swatchMc1 = nullptr;
    ColorRectWidget* _swatchMc2 = nullptr;
    ColorRectWidget* _swatchBg3 = nullptr;
    ColorRectWidget* _swatchFg = nullptr;
    QPushButton* _resetColorsBtn = nullptr;

    QToolButton* _advancedToggleBtn = nullptr;
    QWidget* _advancedDrawer = nullptr;
    QCheckBox* _allowUnalignedCheck = nullptr;
    QCheckBox* _customColorRamCheck = nullptr;
    QSpinBox* _colorRamAddrSpin = nullptr;
};
