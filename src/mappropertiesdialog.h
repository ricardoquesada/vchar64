/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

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

#ifndef VCHAR64_MAPPROPERTIESDIALOG_H_
#define VCHAR64_MAPPROPERTIESDIALOG_H_

#include <array>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>

#include "state.h"

namespace Ui {
class MapPropertiesDialog;
} // namespace Ui

class MapPropertiesDialog : public QDialog {
    Q_OBJECT

public:
    explicit MapPropertiesDialog(State* state, QWidget* parent = nullptr, int initialRoomIndex = -1);
    ~MapPropertiesDialog() override;

private:
    // Updates `_roomIndexSpin` upper bound and status summary when Room Grid
    // dimensions or overrides change.
    void updateRoomRangeAndSummary();

    // Refreshes the per-room color editor controls for the currently selected
    // room index in `_roomIndexSpin`.
    void syncRoomColorControls();

    // Captures the current per-room color control values into
    // `_stagedRoomOverrides`.
    void commitCurrentRoomControlValues();

    // Validates map dimensions, per-map and per-room VIC-II color overrides,
    // and Room Grid settings before accepting.
    void accept() override;

    Ui::MapPropertiesDialog* ui;

    QPointer<State> _state;
    QCheckBox* _resizeCurrentOnlyCheck = nullptr;
    QCheckBox* _colorOverrideCheck = nullptr;
    std::array<QComboBox*, State::PEN_MAX> _overridePenCombos { nullptr, nullptr, nullptr, nullptr, nullptr };
    QCheckBox* _roomGridCheck = nullptr;
    QSpinBox* _roomGridWSpin = nullptr;
    QSpinBox* _roomGridHSpin = nullptr;
    QCheckBox* _roomGridShowIndicesCheck = nullptr;
    QSpinBox* _roomIndexSpin = nullptr;
    QLabel* _roomStatusLabel = nullptr;
    QCheckBox* _roomColorOverrideCheck = nullptr;
    std::array<QComboBox*, State::PEN_MAX> _roomPenCombos { nullptr, nullptr, nullptr, nullptr, nullptr };
    QPushButton* _clearAllRoomColorsButton = nullptr;
    State::RoomColorMap _stagedRoomOverrides;
    bool _updatingRoomUi = false;
};

#endif // VCHAR64_MAPPROPERTIESDIALOG_H_
