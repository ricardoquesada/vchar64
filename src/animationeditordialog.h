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

#ifndef VCHAR64_ANIMATIONEDITORDIALOG_H_
#define VCHAR64_ANIMATIONEDITORDIALOG_H_

#include <cstdint>

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QString>
#include <QTabWidget>
#include <QTimer>

#include "core/animation.h"

class State;

// Edits a project's `vchar64::AnimationSet` (PAL/NTSC timing, tile frame
// sequences, and zero-extra-char charset pixel-cycling animations) with a
// visual filmstrip, playback transport, and inline Tileset/Charset pickers.
class AnimationEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit AnimationEditorDialog(const State* state, QWidget* parent = nullptr);
    ~AnimationEditorDialog() override;

    [[nodiscard]] const vchar64::AnimationSet& animationSet() const noexcept { return _animSet; }

protected:
    void accept() override;

private slots:
    void onVideoStandardChanged(int index);
    void onPreviewTick();
    void onTogglePlayPause();
    void onStepBackward();
    void onStepForward();
    void onSpeedChanged(int index);

    void onTileAnimSelected(int row);
    void onAddTileAnim();
    void onDuplicateTileAnim();
    void onRemoveTileAnim();
    void onTileAnimNameEdited(const QString& text);
    void onTileAnimNameFinished();
    void onTileAnimFieldEdited();
    void onAddFrame();
    void onDuplicateFrame();
    void onRemoveFrame();
    void onMoveFrameLeft();
    void onMoveFrameRight();
    void onApplyDurationToAllFrames();
    void onFrameSelected(int row);
    void onFrameFieldEdited();

    void onCycleSelected(int row);
    void onAddCycle();
    void onDuplicateCycle();
    void onRemoveCycle();
    void onCycleNameEdited(const QString& text);
    void onCycleNameFinished();
    void onCycleFieldEdited();
    void onCycleDirectionClicked(int dirId);

private:
    class TileGridPickerWidget;
    class CharGridPickerWidget;
    struct PendingTilePickerClick {
        bool valid = false;
        int animRow = -1;
        int frameRow = -1;
        int clickedTile = -1;
        uint16_t previousTile = 0U;
        bool wasAppended = false;
    };

    [[nodiscard]] int activeFrameIntervalMs() const noexcept;
    [[nodiscard]] int maxTileIndexForBank(int bankIndex) const noexcept;
    void restartPreviewTimer();
    void updateTabTitles();
    void refreshTileAnimList(int selectRow = -1);
    void syncTileAnimEditors();
    void refreshFramesList(int selectRow = -1);
    void syncFrameEditors();
    void refreshCycleList(int selectRow = -1);
    void syncCycleEditors();
    void updateTilePickerHighlights();
    void updateCharPickerHighlights();
    void ensureActiveTileVisible();
    void ensureActiveCharVisible();
    void updateTileAnimLoopSummary(int animRow);
    void updatePreviewPixmap();
    void handleTilePickerSingleClick(int tileIndex);
    void handleTilePickerDoubleClick(int tileIndex);
    void appendFrameWithTile(uint16_t tileIndex);
    void addCycleForChar(uint16_t charIndex, int bankIndex = -1);

    QPointer<const State> _state;
    vchar64::AnimationSet _animSet;

    // Top playback & video standard controls.
    QComboBox* _videoStandardCombo = nullptr;
    QLabel* _previewLabel = nullptr;
    QLabel* _previewTitleLabel = nullptr;
    QLabel* _previewTimingLabel = nullptr;
    QPushButton* _playPauseBtn = nullptr;
    QComboBox* _speedCombo = nullptr;
    QTabWidget* _tabs = nullptr;

    // Tab 1: Tile animation controls.
    QListWidget* _tileAnimList = nullptr;
    QPushButton* _dupTileAnimBtn = nullptr;
    QPushButton* _removeTileAnimBtn = nullptr;
    QLineEdit* _tileAnimNameEdit = nullptr;
    QSpinBox* _tileAnimSourceSpin = nullptr;
    QLabel* _tileAnimSourceIcon = nullptr;
    QLabel* _tileAnimSourceNameLabel = nullptr;
    QCheckBox* _tileAnimPingPongCheck = nullptr;
    QLabel* _tileAnimLoopLabel = nullptr;
    QListWidget* _framesList = nullptr;
    QSpinBox* _frameTileSpin = nullptr;
    QSpinBox* _frameDurationSpin = nullptr;
    QPushButton* _applyDurationAllBtn = nullptr;
    QPushButton* _addFrameBtn = nullptr;
    QPushButton* _dupFrameBtn = nullptr;
    QPushButton* _moveFrameLeftBtn = nullptr;
    QPushButton* _moveFrameRightBtn = nullptr;
    QPushButton* _removeFrameBtn = nullptr;
    QScrollArea* _tilePickerScroll = nullptr;
    TileGridPickerWidget* _tilePicker = nullptr;

    // Tab 2: Char cycle controls.
    QListWidget* _cycleList = nullptr;
    QPushButton* _dupCycleBtn = nullptr;
    QPushButton* _removeCycleBtn = nullptr;
    QLineEdit* _cycleNameEdit = nullptr;
    QSpinBox* _cycleCharSpin = nullptr;
    QLabel* _cycleCharHexLabel = nullptr;
    QLabel* _cycleCharIcon = nullptr;
    QButtonGroup* _cycleDirGroup = nullptr;
    QPushButton* _cycleDirButtons[4] { nullptr, nullptr, nullptr, nullptr };
    QSpinBox* _cycleIntervalSpin = nullptr;
    QLabel* _cycleTimingLabel = nullptr;
    QCheckBox* _cycleMcCheck = nullptr;
    QScrollArea* _charPickerScroll = nullptr;
    CharGridPickerWidget* _charPicker = nullptr;

    QTimer _previewTimer;
    uint64_t _previewTick = 0ULL;
    bool _playing = true;
    int _lastPlayingFrameIndex = -1;
    bool _updatingUi = false;
    PendingTilePickerClick _pendingTilePickerClick;
};

#endif // VCHAR64_ANIMATIONEDITORDIALOG_H_
