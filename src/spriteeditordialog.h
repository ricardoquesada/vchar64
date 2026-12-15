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
 * @file spriteeditordialog.h
 * @brief Interactive Commodore 64 hardware sprite editor (`24x21` Hi-Res / `12x21` Multicolor).
 */

#pragma once

#include <cstdint>

#include <QDialog>
#include <QTimer>
#include <QWidget>

#include "core/spritebank.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class State;

/**
 * @brief Interactive pixel-editing canvas for a single `vchar64::HardwareSprite`
 *        with live overlay compositing (`overlaySpriteIndex`) and pixel grid.
 */
class SpriteCanvasWidget : public QWidget {
    Q_OBJECT

public:
    explicit SpriteCanvasWidget(QWidget* parent = nullptr);

    void setSpriteBank(vchar64::SpriteBank* bank, int spriteIndex);
    void setActivePen(uint8_t pen);

signals:
    void spriteModified();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    void paintAtPosition(const QPoint& pos, bool erase);

    vchar64::SpriteBank* _bank = nullptr;
    int _spriteIndex = -1;
    uint8_t _activePen = 1U;
    bool _painting = false;
    bool _erasing = false;
};

/**
 * @brief Modal editor for a project's `vchar64::SpriteBank` (64-byte aligned C64
 *        hardware sprites, `$D025`/`$D026`/`$D027` colors, overlays, animations,
 *        direct VICE `.vsf` sprite import, and RAW/PRG/ASM/C export).
 */
class SpriteEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit SpriteEditorDialog(const State* state, QWidget* parent = nullptr);
    ~SpriteEditorDialog() override = default;

    [[nodiscard]] const vchar64::SpriteBank& spriteBank() const noexcept { return _bank; }

private slots:
    void onSpriteSelected(int row);
    void onAddSprite();
    void onDuplicateSprite();
    void onRemoveSprite();
    /** @brief Launches `ImportVICEDialog` in `kSpritesOnly` mode against the live bank and merges selected sprites. */
    void onImportFromVice();
    void onSpriteFieldEdited();
    void onSharedColorChanged();
    void onSpriteCanvasModified();

    void onFlipH();
    void onFlipV();
    void onShiftLeft();
    void onShiftRight();
    void onShiftUp();
    void onShiftDown();
    void onClearSprite();

    void onAnimSelected(int row);
    void onAddAnim();
    void onRemoveAnim();
    void onAnimFieldEdited();
    void onAnimPlayToggled(bool playing);
    void onAnimTimerTick();

    void onExportRaw();
    void onExportPrg();
    void onExportAsm();
    void onExportC();

private:
    void refreshSpriteList();
    void syncSpriteEditors();
    void updatePenButtons();
    void refreshAnimList();
    void syncAnimEditors();
    void updateAnimPreview();

    const State* _state = nullptr;
    vchar64::SpriteBank _bank;

    QListWidget* _spriteList = nullptr;
    SpriteCanvasWidget* _canvas = nullptr;

    QComboBox* _mc0Combo = nullptr;
    QComboBox* _mc1Combo = nullptr;
    QLineEdit* _nameEdit = nullptr;
    QCheckBox* _mcCheck = nullptr;
    QComboBox* _colorCombo = nullptr;
    QComboBox* _overlayCombo = nullptr;
    QPushButton* _penButtons[4] { nullptr, nullptr, nullptr, nullptr };

    QListWidget* _animList = nullptr;
    QLineEdit* _animNameEdit = nullptr;
    QLineEdit* _animFramesEdit = nullptr;
    QSpinBox* _animDurationSpin = nullptr;
    QCheckBox* _animPingPongCheck = nullptr;
    QPushButton* _animPlayBtn = nullptr;
    QLabel* _animPreviewLabel = nullptr;

    QTimer _animTimer;
    uint64_t _animTick = 0ULL;
    uint8_t _activePen = 1U;
    bool _updatingUi = false;
    // True when opening an empty bank seeded an unedited placeholder Sprite 0
    // that an immediate VICE import should replace cleanly at slot #0.
    bool _hasUntouchedPlaceholder = false;
};
