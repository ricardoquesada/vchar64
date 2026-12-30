/****************************************************************************
Copyright 2015 Ricardo Quesada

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

#ifndef VCHAR64_TILEPROPERTIESDIALOG_H_
#define VCHAR64_TILEPROPERTIESDIALOG_H_

#include <QDialog>
#include <QPointer>

#include "state.h"

namespace Ui {
class TilePropertiesDialog;
} // namespace Ui

// Modal editor for the active bank's tile geometry, Formulaic vs. Arbitrary
// layout mode, interleave/sheet stride, and tile count.
class TilePropertiesDialog : public QDialog {
    Q_OBJECT

public:
    explicit TilePropertiesDialog(State* state, QWidget* parent = nullptr);
    ~TilePropertiesDialog() override;

private slots:
    void on_buttonBox_accepted();

private:
    // Clamps `spinBoxInterleaved` range to the active glyph budget (`64` in
    // ECM, otherwise `activeCharCount()`) for Linear/Interleaved or 2D Sheet
    // mode.
    void updateInterleavedMax();
    // Updates enabled/read-only state of interleave/tile-count controls and
    // the clamp warning label.
    void updateModeControls();

    Ui::TilePropertiesDialog* ui = nullptr;
    QPointer<State> _state; // Non-owning reference.
    int _maxUsedMapTile = 0;
    int _arbitraryTileCount = 1;
    State::TileLayoutMode _lastLayoutMode = State::TILE_LAYOUT_FORMULA;
};

#endif // VCHAR64_TILEPROPERTIESDIALOG_H_
