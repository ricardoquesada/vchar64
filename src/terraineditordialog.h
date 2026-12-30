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

#ifndef VCHAR64_TERRAINEDITORDIALOG_H_
#define VCHAR64_TERRAINEDITORDIALOG_H_

#include <cstdint>
#include <memory>
#include <vector>

#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>

#include "core/terrainset.h"

class State;
class TerrainPatternMatrixWidget;
class TerrainSandboxWidget;
class TerrainTileThumbnails;
class TerrainTilesetCanvas;

// Interactive dialog for authoring editor-only C64 4-bit Edge (NESW) and
// Corner (Wang) Terrain Sets with a zoomable tileset canvas, a 16-pattern
// visual checklist/slot assigner, and a live 6x6 test-paint sandbox.
class TerrainEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit TerrainEditorDialog(const State& state, QWidget* parent = nullptr);
    ~TerrainEditorDialog() override;

    [[nodiscard]] const std::vector<vchar64::TerrainSet>& resultTerrainSets() const noexcept
    {
        return _workingSets;
    }

    // Returns true when the user wants MainWindow to activate Terrain Brush (A)
    // immediately after accepting the dialog.
    [[nodiscard]] bool activateTerrainBrushRequested() const noexcept;

    // Returns the 0-based Terrain Set index currently selected in the dialog
    // (or -1 when no set exists).
    [[nodiscard]] int selectedTerrainSetIndex() const noexcept;

    // Returns the 1-based Terrain ID currently selected in the dialog (or 0
    // when no terrain is selected).
    [[nodiscard]] uint8_t selectedTerrainId() const noexcept;

private:
    void addTerrainSet(vchar64::TerrainMatchType matchType);
    void renameCurrentSet();
    void renameCurrentTerrain();
    void rebuildSetList(int selectIndex, int selectTerrainIndex = 0);
    void rebuildTerrainList(int selectTerrainIndex);
    void refreshMasksInPlace();
    void syncContextWidgets();
    void updateEmptyTilePreview();
    void updateCoverageLabel();
    void updateActionStates();
    void setPickEmptyTileMode(bool enabled);
    void autoTagSixteenFromSelected();
    void clearCurrentTerrainMasks();
    [[nodiscard]] vchar64::TerrainSet* currentSet() noexcept;
    [[nodiscard]] const vchar64::TerrainSet* currentSet() const noexcept;
    [[nodiscard]] int currentTerrainId() const noexcept;
    [[nodiscard]] int resolveSetBankIndex(const vchar64::TerrainSet* set) const noexcept;
    [[nodiscard]] int maxTilesForSet(const vchar64::TerrainSet* set) const noexcept;

    QPointer<const State> _state;
    int _maxTiles = 1;
    int _activeBankIndex = 0;
    std::vector<vchar64::TerrainSet> _workingSets;
    std::unique_ptr<TerrainTileThumbnails> _thumbnails;

    QListWidget* _setList = nullptr;
    QPushButton* _renameSetButton = nullptr;
    QPushButton* _removeSetButton = nullptr;

    QLabel* _emptyTilePreview = nullptr;
    QSpinBox* _emptyTileSpin = nullptr;
    QPushButton* _pickEmptyTileButton = nullptr;

    QListWidget* _terrainList = nullptr;
    QPushButton* _addTerrainButton = nullptr;
    QPushButton* _renameTerrainButton = nullptr;
    QPushButton* _colorTerrainButton = nullptr;
    QPushButton* _removeTerrainButton = nullptr;

    QStackedWidget* _centerStack = nullptr;
    QSlider* _zoomSlider = nullptr;
    QLabel* _zoomValueLabel = nullptr;
    QCheckBox* _strongTintCheck = nullptr;
    QPushButton* _autoTagButton = nullptr;
    QPushButton* _clearTerrainButton = nullptr;
    QScrollArea* _tilesetScrollArea = nullptr;
    TerrainTilesetCanvas* _canvas = nullptr;
    QLabel* _hoverHintLabel = nullptr;

    TerrainPatternMatrixWidget* _patternMatrix = nullptr;
    QLabel* _coverageLabel = nullptr;
    TerrainSandboxWidget* _sandbox = nullptr;
    QPushButton* _sandboxSampleButton = nullptr;
    QPushButton* _sandboxClearButton = nullptr;

    QCheckBox* _activateBrushCheck = nullptr;
};

#endif // VCHAR64_TERRAINEDITORDIALOG_H_
