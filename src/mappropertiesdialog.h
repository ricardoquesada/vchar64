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
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QString>

#include "state.h"

namespace Ui {
class MapPropertiesDialog;
} // namespace Ui

// Modal editor for map dimensions, per-map VIC-II color overrides, Room Grid
// slicing, per-room colors, and staged Charset/Tileset bank assignments.
class MapPropertiesDialog : public QDialog {
    Q_OBJECT

public:
    explicit MapPropertiesDialog(State* state, QWidget* parent = nullptr, int initialRoomIndex = -1);
    ~MapPropertiesDialog() override;

private:
    // Updates `_roomIndexSpin` upper bound and status summary when Room Grid
    // dimensions or overrides change.
    void updateRoomRangeAndSummary();

    // Refreshes the per-room color and bank editor controls for the currently
    // selected room index in `_roomIndexSpin`.
    void syncRoomColorControls();

    // Repopulates `_mapBankCombo` and `_roomBankCombo` after adding a new bank.
    void populateBankCombos();

    // Updates per-map and per-room VIC-II register labels to match the staged
    // map bank's Bitmap vs. Text/ECM mode.
    void updatePenLabels();

    // Resolves a real or staged-duplicate virtual bank index back to its
    // underlying bank index on `_state` (`0..bankCount()-1`).
    [[nodiscard]] int resolveVirtualBankSource(int bankIndex) const noexcept;

    // Returns true when `bankIndex` (real or staged duplicate) shares
    // `(characterMode, foregroundColorMode, tileProperties.size)` with
    // `_stagedMapBankIndex`.
    [[nodiscard]] bool isVirtualBankCompatibleWithStagedMap(int bankIndex) const noexcept;

    // Returns the total number of banks visible in the dialog (existing banks
    // plus staged bank duplications not yet committed to `_state`).
    [[nodiscard]] int totalVirtualBankCount() const noexcept;
    // Returns the display label for existing or staged virtual bank `bankIndex`.
    [[nodiscard]] QString virtualBankLabel(int bankIndex) const;

    // Captures the current per-room color control values into
    // `_stagedRoomOverrides`.
    void commitCurrentRoomControlValues();

    // Validates map dimensions, per-map and per-room VIC-II color overrides,
    // and Room Grid settings before accepting.
    void accept() override;

    Ui::MapPropertiesDialog* ui = nullptr;

    QPointer<State> _state;
    QCheckBox* _resizeCurrentOnlyCheck = nullptr;
    QCheckBox* _colorOverrideCheck = nullptr;
    std::array<QLabel*, State::PEN_MAX> _overridePenLabels { nullptr, nullptr, nullptr, nullptr, nullptr };
    std::array<QComboBox*, State::PEN_MAX> _overridePenCombos { nullptr, nullptr, nullptr, nullptr, nullptr };
    QCheckBox* _roomGridCheck = nullptr;
    QSpinBox* _roomGridWSpin = nullptr;
    QSpinBox* _roomGridHSpin = nullptr;
    QCheckBox* _roomGridShowIndicesCheck = nullptr;
    QSpinBox* _roomIndexSpin = nullptr;
    QLabel* _roomStatusLabel = nullptr;
    QCheckBox* _roomColorOverrideCheck = nullptr;
    std::array<QLabel*, State::PEN_MAX> _roomPenLabels { nullptr, nullptr, nullptr, nullptr, nullptr };
    std::array<QComboBox*, State::PEN_MAX> _roomPenCombos { nullptr, nullptr, nullptr, nullptr, nullptr };
    QPushButton* _clearAllRoomColorsButton = nullptr;
    QComboBox* _mapBankCombo = nullptr;
    QPushButton* _duplicateMapBankButton = nullptr;
    QComboBox* _roomBankCombo = nullptr;
    QPushButton* _duplicateRoomBankButton = nullptr;
    QPushButton* _clearAllRoomBanksButton = nullptr;
    State::RoomColorMap _stagedRoomOverrides;
    State::RoomBankMap _stagedRoomBankOverrides;
    std::vector<int> _pendingBankDuplicateSources;
    int _stagedMapBankIndex = 0;
    bool _updatingRoomUi = false;
};

#endif // VCHAR64_MAPPROPERTIESDIALOG_H_
