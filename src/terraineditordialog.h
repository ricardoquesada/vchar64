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
#include <vector>

#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QSpinBox>

#include "core/terrainset.h"

class State;
class TerrainTilesetCanvas;

// Interactive dialog for authoring editor-only C64 4-bit Edge (NESW) and
// Corner (Wang) Terrain Sets and tagging tile edges and corners visually.
class TerrainEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit TerrainEditorDialog(const State& state, QWidget* parent = nullptr);

    [[nodiscard]] const std::vector<vchar64::TerrainSet>& resultTerrainSets() const noexcept
    {
        return _workingSets;
    }

private:
    void rebuildSetList(int selectIndex);
    void rebuildTerrainList(int selectTerrainIndex);
    void updateCoverageLabel();
    [[nodiscard]] vchar64::TerrainSet* currentSet() noexcept;
    [[nodiscard]] int currentTerrainId() const noexcept;

    const State& _state;
    std::vector<vchar64::TerrainSet> _workingSets;
    QListWidget* _setList = nullptr;
    QListWidget* _terrainList = nullptr;
    QSpinBox* _emptyTileSpin = nullptr;
    QLabel* _coverageLabel = nullptr;
    TerrainTilesetCanvas* _canvas = nullptr;
};

#endif // VCHAR64_TERRAINEDITORDIALOG_H_
