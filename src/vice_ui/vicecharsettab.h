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

#ifndef VCHAR64_VICE_UI_VICECHARSETTAB_H_
#define VCHAR64_VICE_UI_VICECHARSETTAB_H_

#include <array>
#include <vector>

#include <QPoint>
#include <QWidget>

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

// VICE Snapshot Studio Tab 1 hosting side-by-side ViceViewportCanvas previews
// for the 16x16 Charset and active Screen RAM (40x25 or Tile Map), VIC Bank
// quick pills, clickable palette override swatches, and a collapsible Advanced
// RAM Options drawer.
//
// Passively synchronized from vchar64::vice::ViceRipSession under
// QSignalBlocker, emitting intent signals back to ImportVICEDialog. Preserves
// all required objectNames and keeps Allow unaligned and custom Color RAM
// controls instantiated inside the drawer for findChild lookup, auto-expanding
// whenever a non-default advanced setting is active.
class ViceCharsetTab : public QWidget {
    Q_OBJECT

public:
    // Clickable Tab 1 palette swatch identifiers ($D021..$D024 plus Global FG).
    enum class SwatchSlot : int {
        kBg = 0,
        kMc1 = 1,
        kMc2 = 2,
        kBg3 = 3,
        kFg = 4,
    };

    explicit ViceCharsetTab(QWidget* parent = nullptr);
    ~ViceCharsetTab() override;

    // Passively synchronizes all controls, swatches, and canvases from session.
    void syncFromSession(
        vchar64::vice::ViceRipSession& session,
        bool allowUnaligned,
        bool validSnapshot);

    // Syncs the Grid checkbox and both Tab 1 canvases programmatically without
    // emitting signals.
    void setGridVisible(bool visible);
    // Syncs the CRT preview checkbox and both Tab 1 canvases programmatically
    // without emitting signals.
    void setCrtPreviewEnabled(bool enabled);

    // Highlights a character index (0..255) inside charsetPreview and scrolls
    // it into view.
    void highlightCharIndex(int charIndex);

    // Detaches preview sources when no valid snapshot is loaded.
    void clearPreviews();

signals:
    // Emitted synchronously on discrete Charset address changes.
    void charsetAddressChanged(int address);
    // Emitted continuously during charsetSlider drags (routed through 16 ms
    // coalescing).
    void charsetAddressDragged(int address);
    // Emitted synchronously on discrete Screen RAM address changes.
    void screenAddressChanged(int address);
    // Emitted continuously during screenSlider drags (routed through 16 ms
    // coalescing).
    void screenAddressDragged(int address);
    // Emitted when a slider drag finishes so pending syncs flush immediately.
    void addressDragFinished();

    // Emitted when allowUnalignedCheck or a fine address step toggles unaligned
    // addressing.
    void allowUnalignedToggled(bool enabled);
    // Emitted when one of the 4 VIC Bank quick buttons (0..3) is clicked.
    void vicBankSelected(int bankIndex);
    // Emitted when charModeCombo changes (0=Hi-Res, 1=Multicolor, 2=ECM).
    void charModeChanged(int comboIndex);
    // Emitted when fgModeCombo changes (0..3 legacy combo index order).
    void fgModeChanged(int comboIndex);
    // Emitted when the custom Color RAM checkbox or address spinbox changes.
    void customColorRamChanged(bool enabled, int address);

    // Emitted when displayGridCheck toggles.
    void gridToggled(bool visible);
    // Emitted when displayCrtCheck toggles.
    void crtPreviewToggled(bool enabled);

    // Emitted when a clickable palette swatch (SwatchSlot) is clicked.
    void swatchClicked(int swatchSlot);
    // Emitted when resetColorsButton is clicked.
    void resetColorsRequested();

    // Emitted when the user focuses or edits Charset versus Screen controls for
    // Memory Map Bar routing.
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
    QComboBox* _charModeCombo = nullptr;
    QComboBox* _fgModeCombo = nullptr;
    std::array<QPushButton*, 4> _vicBankBtns { };

    QLabel* _labelBg = nullptr;
    ColorRectWidget* _swatchBg = nullptr;
    QLabel* _labelMc1 = nullptr;
    ColorRectWidget* _swatchMc1 = nullptr;
    QLabel* _labelMc2 = nullptr;
    ColorRectWidget* _swatchMc2 = nullptr;
    QLabel* _labelBg3 = nullptr;
    ColorRectWidget* _swatchBg3 = nullptr;
    QLabel* _labelFg = nullptr;
    ColorRectWidget* _swatchFg = nullptr;
    QPushButton* _resetColorsBtn = nullptr;

    QToolButton* _advancedToggleBtn = nullptr;
    QWidget* _advancedDrawer = nullptr;
    QCheckBox* _allowUnalignedCheck = nullptr;
    QCheckBox* _customColorRamCheck = nullptr;
    QSpinBox* _colorRamAddrSpin = nullptr;
};

#endif // VCHAR64_VICE_UI_VICECHARSETTAB_H_
