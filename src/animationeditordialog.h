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
 * @file animationeditordialog.h
 * @brief Dialog for configuring C64 tile frame-sequence and charset pixel-cycling animations.
 */

#pragma once

#include <cstdint>

#include <QDialog>
#include <QTimer>

#include "core/animation.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QSpinBox;
class QTabWidget;
class State;

/**
 * @brief Edits a project's `vchar64::AnimationSet` (PAL/NTSC timing, tile frame sequences,
 *        and zero-extra-char charset pixel-cycling animations) with live preview.
 */
class AnimationEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit AnimationEditorDialog(const State* state, QWidget* parent = nullptr);
    ~AnimationEditorDialog() override = default;

    [[nodiscard]] const vchar64::AnimationSet& animationSet() const noexcept { return _animSet; }

private slots:
    void onVideoStandardChanged(int index);
    void onPreviewTick();

    void onTileAnimSelected(int row);
    void onAddTileAnim();
    void onRemoveTileAnim();
    void onTileAnimFieldEdited();
    void onAddFrame();
    void onRemoveFrame();
    void onFrameSelected(int row);
    void onFrameFieldEdited();

    void onCycleSelected(int row);
    void onAddCycle();
    void onRemoveCycle();
    void onCycleFieldEdited();

private:
    void refreshTileAnimList();
    void syncTileAnimEditors();
    void refreshFramesList();
    void syncFrameEditors();
    void refreshCycleList();
    void syncCycleEditors();
    void updatePreviewPixmap();

    const State* _state = nullptr;
    vchar64::AnimationSet _animSet;

    QComboBox* _videoStandardCombo = nullptr;
    QLabel* _previewLabel = nullptr;
    QTabWidget* _tabs = nullptr;

    // Tile animation controls
    QListWidget* _tileAnimList = nullptr;
    QLineEdit* _tileAnimNameEdit = nullptr;
    QSpinBox* _tileAnimSourceSpin = nullptr;
    QCheckBox* _tileAnimPingPongCheck = nullptr;
    QListWidget* _framesList = nullptr;
    QSpinBox* _frameTileSpin = nullptr;
    QSpinBox* _frameDurationSpin = nullptr;

    // Char cycle controls
    QListWidget* _cycleList = nullptr;
    QLineEdit* _cycleNameEdit = nullptr;
    QSpinBox* _cycleCharSpin = nullptr;
    QComboBox* _cycleDirCombo = nullptr;
    QSpinBox* _cycleIntervalSpin = nullptr;
    QCheckBox* _cycleMcCheck = nullptr;

    QTimer _previewTimer;
    uint64_t _previewTick = 0ULL;
    bool _updatingUi = false;
};
