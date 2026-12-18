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
#include <QPointer>
#include <QSpinBox>

class State;

namespace Ui {
class MapPropertiesDialog;
} // namespace Ui

class MapPropertiesDialog : public QDialog {
    Q_OBJECT

public:
    explicit MapPropertiesDialog(State* state, QWidget* parent = nullptr);
    ~MapPropertiesDialog() override;

private:
    // Validates map dimensions, per-map $D021-$D024 override, and Flexi-Grid
    // settings before accepting.
    void accept() override;

    Ui::MapPropertiesDialog* ui;

    QPointer<State> _state;
    QCheckBox* _resizeCurrentOnlyCheck = nullptr;
    QCheckBox* _colorOverrideCheck = nullptr;
    std::array<QComboBox*, 4> _overridePenCombos { nullptr, nullptr, nullptr, nullptr };
    QCheckBox* _flexiGridCheck = nullptr;
    QSpinBox* _flexiRoomWSpin = nullptr;
    QSpinBox* _flexiRoomHSpin = nullptr;
    QCheckBox* _flexiShowIndicesCheck = nullptr;
};

#endif // VCHAR64_MAPPROPERTIESDIALOG_H_
