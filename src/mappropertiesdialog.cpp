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

#include "mappropertiesdialog.h"
#include "ui_mappropertiesdialog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>

#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QString>
#include <QUndoStack>
#include <QtGlobal>

#include "palette.h"
#include "state.h"

namespace {

constexpr std::array<int, State::PEN_MAX> kOverridePenIds {
    State::PEN_BACKGROUND,
    State::PEN_MULTICOLOR1,
    State::PEN_MULTICOLOR2,
    State::PEN_FOREGROUND,
    State::PEN_BACKGROUND3,
};

// Populates `combo` with the 16 C64 VIC-II color entries.
void PopulateColorCombo(QComboBox* combo)
{
    for (int color_index = 0; color_index < Palette::kColorCount; ++color_index) {
        combo->addItem(
            QStringLiteral("%1 — %2").arg(color_index).arg(Palette::colorName(color_index)),
            color_index);
    }
}

// Returns mode-appropriate labels for the 5 VIC-II pen slots so Bitmap and
// Character/ECM modes both present clear hardware register names.
[[nodiscard]] std::array<QString, State::PEN_MAX> BuildPenLabels(bool is_bitmap_mode)
{
    if (is_bitmap_mode) {
        return {
            MapPropertiesDialog::tr("$D021 (BG 0):"),
            MapPropertiesDialog::tr("Screen Hi (MC1 / Ink):"),
            MapPropertiesDialog::tr("Screen Lo (MC2 / Paper):"),
            MapPropertiesDialog::tr("Color RAM (FG Global):"),
            MapPropertiesDialog::tr("$D024 (BG 3):"),
        };
    }
    return {
        MapPropertiesDialog::tr("$D021 (BG 0):"),
        MapPropertiesDialog::tr("$D022 (MC1 / BG1):"),
        MapPropertiesDialog::tr("$D023 (MC2 / BG2):"),
        MapPropertiesDialog::tr("$D800 (FG Global):"),
        MapPropertiesDialog::tr("$D024 (BG 3 / ECM):"),
    };
}

} // namespace

MapPropertiesDialog::MapPropertiesDialog(State* state, QWidget* parent, int initial_room_index)
    : QDialog(parent)
    , ui(new Ui::MapPropertiesDialog)
    , _state(state)
    , _stagedRoomOverrides(state->roomColorOverridesForMap())
    , _stagedRoomBankOverrides(state->roomBankOverridesForMap())
    , _stagedMapBankIndex(state->mapBankIndex())
{
    ui->setupUi(this);

    const QSize map_size = state->getMapSize();
    ui->spinBox_width->setMaximum(State::kMaxMapDim);
    ui->spinBox_height->setMaximum(State::kMaxMapDim);
    ui->spinBox_width->setValue(map_size.width());
    ui->spinBox_height->setValue(map_size.height());

    if (QBoxLayout* const root_layout = qobject_cast<QBoxLayout*>(layout())) {
        const int insert_index = std::max(0, root_layout->count() - 1);

        _resizeCurrentOnlyCheck = new QCheckBox(
            tr("Resize current map only (Map #%1)").arg(state->getMapIndex() + 1),
            this);
        _resizeCurrentOnlyCheck->setChecked(!state->hasUniformMapSizes());
        _resizeCurrentOnlyCheck->setVisible(state->getMapCount() > 1);
        root_layout->insertWidget(insert_index, _resizeCurrentOnlyCheck);

        int next_insert_index = insert_index + 1;
        if (state->supportsCharsetBanks()) {
            QGroupBox* const bank_group = new QGroupBox(tr("Map Charset / Tileset Bank"), this);
            QHBoxLayout* const bank_row = new QHBoxLayout(bank_group);
            _mapBankCombo = new QComboBox(bank_group);
            _mapBankCombo->setObjectName(QStringLiteral("mapBankCombo"));
            _duplicateMapBankButton = new QPushButton(tr("+ Duplicate"), bank_group);
            _duplicateMapBankButton->setObjectName(QStringLiteral("btnDuplicateMapBank"));
            _duplicateMapBankButton->setToolTip(
                tr("Duplicate the selected bank as a new bank for this map"));
            bank_row->addWidget(_mapBankCombo, 1);
            bank_row->addWidget(_duplicateMapBankButton);
            connect(_mapBankCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
                if (_updatingRoomUi || _mapBankCombo == nullptr || index < 0) {
                    return;
                }
                _stagedMapBankIndex = _mapBankCombo->itemData(index).toInt();
                for (auto it = _stagedRoomBankOverrides.begin(); it != _stagedRoomBankOverrides.end();) {
                    if (!isVirtualBankCompatibleWithStagedMap(it->second)) {
                        it = _stagedRoomBankOverrides.erase(it);
                    } else {
                        ++it;
                    }
                }
                updatePenLabels();
                populateBankCombos();
                syncRoomColorControls();
            });
            connect(_duplicateMapBankButton, &QPushButton::clicked, this, [this]() {
                if (_state.isNull() || totalVirtualBankCount() >= State::kMaxCharsetBanks) {
                    return;
                }
                const int created_virtual = totalVirtualBankCount();
                _pendingBankDuplicateSources.push_back(_stagedMapBankIndex);
                _stagedMapBankIndex = created_virtual;
                updatePenLabels();
                populateBankCombos();
                syncRoomColorControls();
            });
            root_layout->insertWidget(next_insert_index++, bank_group);
        }

        const std::array<QString, State::PEN_MAX> pen_labels = BuildPenLabels(
            state->isBitmapModeForBank(_stagedMapBankIndex));

        // Per-map VIC-II color overrides (BG, MC1, MC2, FG, BG3).
        QGroupBox* const color_group = new QGroupBox(tr("Per-Map VIC-II Color Override"), this);
        QFormLayout* const color_form = new QFormLayout(color_group);
        const State::MapColorOverride& color_override = state->mapColorOverride();
        _colorOverrideCheck = new QCheckBox(tr("Override VIC-II colors for this map"), color_group);
        _colorOverrideCheck->setObjectName(QStringLiteral("mapColorOverrideCheck"));
        _colorOverrideCheck->setChecked(color_override.enabled);
        color_form->addRow(_colorOverrideCheck);

        for (size_t pen_slot = 0U; pen_slot < kOverridePenIds.size(); ++pen_slot) {
            QLabel* const pen_label = new QLabel(pen_labels[pen_slot], color_group);
            pen_label->setObjectName(QStringLiteral("mapPenLabel_%1").arg(kOverridePenIds[pen_slot]));
            _overridePenLabels[pen_slot] = pen_label;
            QComboBox* const combo = new QComboBox(color_group);
            combo->setObjectName(QStringLiteral("mapPenCombo_%1").arg(kOverridePenIds[pen_slot]));
            PopulateColorCombo(combo);
            const uint8_t current_color = color_override.enabled
                ? color_override.penColors[static_cast<size_t>(kOverridePenIds[pen_slot])]
                : state->basePenColor(kOverridePenIds[pen_slot]);
            combo->setCurrentIndex(static_cast<int>(current_color & 0x0FU));
            combo->setEnabled(color_override.enabled);
            _overridePenCombos[pen_slot] = combo;
            color_form->addRow(pen_label, combo);
            connect(combo, &QComboBox::currentIndexChanged, this, [this](int) {
                syncRoomColorControls();
            });
        }
        connect(_colorOverrideCheck, &QCheckBox::toggled, this, [this](bool enabled) {
            for (QComboBox* const combo : _overridePenCombos) {
                if (combo != nullptr) {
                    combo->setEnabled(enabled);
                }
            }
            syncRoomColorControls();
        });
        root_layout->insertWidget(next_insert_index++, color_group);

        // Room Grid slicing, Per-Room Charset Bank, and Per-Room Color Overrides.
        QGroupBox* const room_grid_group = new QGroupBox(
            state->supportsCharsetBanks()
                ? tr("Room Grid, Per-Room Bank & Colors")
                : tr("Room Grid & Per-Room Colors"),
            this);
        QFormLayout* const room_grid_form = new QFormLayout(room_grid_group);
        const State::RoomGridConfig& room_grid = state->roomGrid();
        _roomGridCheck = new QCheckBox(tr("Enable room grid overlay"), room_grid_group);
        _roomGridCheck->setObjectName(QStringLiteral("roomGridCheck"));
        _roomGridCheck->setChecked(room_grid.enabled);
        _roomGridWSpin = new QSpinBox(room_grid_group);
        _roomGridWSpin->setObjectName(QStringLiteral("roomGridWSpin"));
        _roomGridWSpin->setRange(1, State::kMaxMapDim);
        _roomGridWSpin->setValue(room_grid.roomSize.width());
        _roomGridHSpin = new QSpinBox(room_grid_group);
        _roomGridHSpin->setObjectName(QStringLiteral("roomGridHSpin"));
        _roomGridHSpin->setRange(1, State::kMaxMapDim);
        _roomGridHSpin->setValue(room_grid.roomSize.height());
        _roomGridShowIndicesCheck = new QCheckBox(tr("Show room indices (R0, R1, ...)"), room_grid_group);
        _roomGridShowIndicesCheck->setObjectName(QStringLiteral("roomGridShowIndicesCheck"));
        _roomGridShowIndicesCheck->setChecked(room_grid.showRoomIndices);
        QHBoxLayout* const room_row = new QHBoxLayout();
        room_row->addWidget(_roomGridWSpin);
        room_row->addWidget(new QLabel(QStringLiteral("×"), room_grid_group));
        room_row->addWidget(_roomGridHSpin);
        room_grid_form->addRow(_roomGridCheck);
        room_grid_form->addRow(tr("Room Size (tiles):"), room_row);
        room_grid_form->addRow(_roomGridShowIndicesCheck);

        // Per-room color override controls.
        _roomIndexSpin = new QSpinBox(room_grid_group);
        _roomIndexSpin->setObjectName(QStringLiteral("roomIndexSpin"));
        _roomIndexSpin->setPrefix(QStringLiteral("R"));
        _roomIndexSpin->setMinimum(0);
        _roomStatusLabel = new QLabel(room_grid_group);
        _roomStatusLabel->setObjectName(QStringLiteral("roomStatusLabel"));
        _clearAllRoomColorsButton = new QPushButton(tr("Clear All"), room_grid_group);
        _clearAllRoomColorsButton->setObjectName(QStringLiteral("clearAllRoomColorsButton"));
        QHBoxLayout* const room_pick_row = new QHBoxLayout();
        room_pick_row->addWidget(_roomIndexSpin);
        room_pick_row->addWidget(_roomStatusLabel, 1);
        room_pick_row->addWidget(_clearAllRoomColorsButton);
        room_grid_form->addRow(tr("Room:"), room_pick_row);

        if (state->supportsCharsetBanks()) {
            _roomBankCombo = new QComboBox(room_grid_group);
            _roomBankCombo->setObjectName(QStringLiteral("roomBankCombo"));
            _duplicateRoomBankButton = new QPushButton(tr("+ Duplicate"), room_grid_group);
            _duplicateRoomBankButton->setObjectName(QStringLiteral("btnDuplicateRoomBank"));
            _duplicateRoomBankButton->setToolTip(
                tr("Duplicate this room's effective bank and assign it to the selected room"));
            _clearAllRoomBanksButton = new QPushButton(tr("Clear Banks"), room_grid_group);
            _clearAllRoomBanksButton->setObjectName(QStringLiteral("btnClearAllRoomBanks"));
            QHBoxLayout* const room_bank_row = new QHBoxLayout();
            room_bank_row->addWidget(_roomBankCombo, 1);
            room_bank_row->addWidget(_duplicateRoomBankButton);
            room_bank_row->addWidget(_clearAllRoomBanksButton);
            room_grid_form->addRow(tr("Charset Bank:"), room_bank_row);

            connect(_roomBankCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
                if (_updatingRoomUi || _roomBankCombo == nullptr || _roomIndexSpin == nullptr || index < 0) {
                    return;
                }
                const int room_index = _roomIndexSpin->value();
                const int chosen_bank = _roomBankCombo->itemData(index).toInt();
                if (chosen_bank < 0) {
                    _stagedRoomBankOverrides.erase(room_index);
                } else {
                    _stagedRoomBankOverrides[room_index] = chosen_bank;
                }
                updateRoomRangeAndSummary();
            });
            connect(_duplicateRoomBankButton, &QPushButton::clicked, this, [this]() {
                if (_state.isNull() || _roomIndexSpin == nullptr
                    || totalVirtualBankCount() >= State::kMaxCharsetBanks) {
                    return;
                }
                const int room_index = _roomIndexSpin->value();
                const State::RoomBankMap::const_iterator it = _stagedRoomBankOverrides.find(room_index);
                const int source_bank = (it != _stagedRoomBankOverrides.end())
                    ? it->second
                    : _stagedMapBankIndex;
                const int created_virtual = totalVirtualBankCount();
                _pendingBankDuplicateSources.push_back(source_bank);
                _stagedRoomBankOverrides[room_index] = created_virtual;
                populateBankCombos();
                syncRoomColorControls();
            });
            connect(_clearAllRoomBanksButton, &QPushButton::clicked, this, [this]() {
                _stagedRoomBankOverrides.clear();
                syncRoomColorControls();
            });
        }

        _roomColorOverrideCheck = new QCheckBox(tr("Override VIC-II colors for selected room"), room_grid_group);
        _roomColorOverrideCheck->setObjectName(QStringLiteral("roomColorOverrideCheck"));
        room_grid_form->addRow(_roomColorOverrideCheck);
        for (size_t pen_slot = 0U; pen_slot < kOverridePenIds.size(); ++pen_slot) {
            QLabel* const pen_label = new QLabel(pen_labels[pen_slot], room_grid_group);
            pen_label->setObjectName(QStringLiteral("roomPenLabel_%1").arg(kOverridePenIds[pen_slot]));
            _roomPenLabels[pen_slot] = pen_label;
            QComboBox* const combo = new QComboBox(room_grid_group);
            combo->setObjectName(QStringLiteral("roomPenCombo_%1").arg(kOverridePenIds[pen_slot]));
            PopulateColorCombo(combo);
            _roomPenCombos[pen_slot] = combo;
            room_grid_form->addRow(pen_label, combo);
            connect(combo, &QComboBox::currentIndexChanged, this, [this](int) {
                commitCurrentRoomControlValues();
            });
        }

        connect(_roomGridCheck, &QCheckBox::toggled, this, [this](bool) {
            updateRoomRangeAndSummary();
            syncRoomColorControls();
        });
        connect(_roomGridWSpin, &QSpinBox::valueChanged, this, [this](int) {
            updateRoomRangeAndSummary();
            syncRoomColorControls();
        });
        connect(_roomGridHSpin, &QSpinBox::valueChanged, this, [this](int) {
            updateRoomRangeAndSummary();
            syncRoomColorControls();
        });
        connect(ui->spinBox_width, &QSpinBox::valueChanged, this, [this](int) {
            updateRoomRangeAndSummary();
        });
        connect(ui->spinBox_height, &QSpinBox::valueChanged, this, [this](int) {
            updateRoomRangeAndSummary();
        });
        connect(_roomIndexSpin, &QSpinBox::valueChanged, this, [this](int) {
            syncRoomColorControls();
        });
        connect(_roomColorOverrideCheck, &QCheckBox::toggled, this, [this](bool) {
            commitCurrentRoomControlValues();
            syncRoomColorControls();
        });
        connect(_clearAllRoomColorsButton, &QPushButton::clicked, this, [this]() {
            _stagedRoomOverrides.clear();
            updateRoomRangeAndSummary();
            syncRoomColorControls();
        });

        populateBankCombos();
        updateRoomRangeAndSummary();
        if (initial_room_index >= 0 && room_grid.enabled) {
            _roomIndexSpin->setValue(std::clamp(initial_room_index, 0, _roomIndexSpin->maximum()));
        }
        syncRoomColorControls();
        if (initial_room_index >= 0 && room_grid.enabled && _roomColorOverrideCheck != nullptr) {
            _roomColorOverrideCheck->setFocus();
        }
        root_layout->insertWidget(next_insert_index++, room_grid_group);

        adjustSize();
    }
}

MapPropertiesDialog::~MapPropertiesDialog()
{
    delete ui;
}

void MapPropertiesDialog::updateRoomRangeAndSummary()
{
    if (_roomIndexSpin == nullptr || _roomGridWSpin == nullptr || _roomGridHSpin == nullptr) {
        return;
    }
    const int map_width = std::max(1, ui->spinBox_width->value());
    const int map_height = std::max(1, ui->spinBox_height->value());
    const int room_width = std::max(1, _roomGridWSpin->value());
    const int room_height = std::max(1, _roomGridHSpin->value());
    const int rooms_x = std::max(1, (map_width + room_width - 1) / room_width);
    const int rooms_y = std::max(1, (map_height + room_height - 1) / room_height);
    const int room_count = std::max(1, rooms_x * rooms_y);
    _roomIndexSpin->setMaximum(room_count - 1);

    const bool grid_enabled = (_roomGridCheck != nullptr) && _roomGridCheck->isChecked();
    _roomIndexSpin->setEnabled(grid_enabled);
    if (_roomColorOverrideCheck != nullptr) {
        _roomColorOverrideCheck->setEnabled(grid_enabled);
    }

    int custom_count = 0;
    for (const auto& [room_id, entry] : _stagedRoomOverrides) {
        static_cast<void>(room_id);
        if (entry.enabled) {
            ++custom_count;
        }
    }
    if (_clearAllRoomColorsButton != nullptr) {
        _clearAllRoomColorsButton->setEnabled(grid_enabled && custom_count > 0);
    }
    if (_roomBankCombo != nullptr) {
        _roomBankCombo->setEnabled(grid_enabled);
    }
    if (_duplicateRoomBankButton != nullptr) {
        const bool can_add = !_state.isNull() && (totalVirtualBankCount() < State::kMaxCharsetBanks);
        _duplicateRoomBankButton->setEnabled(grid_enabled && can_add);
    }
    if (_clearAllRoomBanksButton != nullptr) {
        _clearAllRoomBanksButton->setEnabled(grid_enabled && !_stagedRoomBankOverrides.empty());
    }
    if (_roomStatusLabel != nullptr) {
        const int room_index = _roomIndexSpin->value();
        const State::RoomColorMap::const_iterator it = _stagedRoomOverrides.find(room_index);
        const bool current_custom = (it != _stagedRoomOverrides.end() && it->second.enabled);
        _roomStatusLabel->setText(
            tr("%1 (%2 custom)")
                .arg(current_custom ? tr("Custom") : tr("Inherited"))
                .arg(custom_count));
    }
}

void MapPropertiesDialog::syncRoomColorControls()
{
    if (_state.isNull() || _roomIndexSpin == nullptr || _roomColorOverrideCheck == nullptr) {
        return;
    }
    _updatingRoomUi = true;
    const bool grid_enabled = (_roomGridCheck != nullptr) && _roomGridCheck->isChecked();
    const int room_index = _roomIndexSpin->value();
    const State::RoomColorMap::const_iterator it = _stagedRoomOverrides.find(room_index);
    const bool room_enabled = (it != _stagedRoomOverrides.end() && it->second.enabled);

    _roomColorOverrideCheck->setChecked(room_enabled);
    const bool map_override_enabled = (_colorOverrideCheck != nullptr) && _colorOverrideCheck->isChecked();
    for (size_t pen_slot = 0U; pen_slot < kOverridePenIds.size(); ++pen_slot) {
        QComboBox* const combo = _roomPenCombos[pen_slot];
        if (combo == nullptr) {
            continue;
        }
        uint8_t color_value = _state->basePenColor(kOverridePenIds[pen_slot]);
        if (room_enabled) {
            color_value = it->second.penColors[static_cast<size_t>(kOverridePenIds[pen_slot])];
        } else if (map_override_enabled && _overridePenCombos[pen_slot] != nullptr) {
            color_value = static_cast<uint8_t>(_overridePenCombos[pen_slot]->currentIndex() & 0x0F);
        }
        combo->setCurrentIndex(static_cast<int>(color_value & 0x0FU));
        combo->setEnabled(grid_enabled && room_enabled);
    }
    if (_roomBankCombo != nullptr) {
        const State::RoomBankMap::const_iterator bank_it = _stagedRoomBankOverrides.find(room_index);
        int target_combo_index = 0;
        if (bank_it != _stagedRoomBankOverrides.end() && bank_it->second >= 0) {
            const int found_index = _roomBankCombo->findData(bank_it->second);
            if (found_index >= 0) {
                target_combo_index = found_index;
            }
        }
        _roomBankCombo->setCurrentIndex(target_combo_index);
        _roomBankCombo->setEnabled(grid_enabled);
    }
    _updatingRoomUi = false;
    updateRoomRangeAndSummary();
}

void MapPropertiesDialog::populateBankCombos()
{
    if (_state.isNull() || !_state->supportsCharsetBanks()) {
        return;
    }
    const int total_banks = totalVirtualBankCount();
    _stagedMapBankIndex = std::clamp(_stagedMapBankIndex, 0, total_banks - 1);

    if (_mapBankCombo != nullptr) {
        const QSignalBlocker blocker(_mapBankCombo);
        _mapBankCombo->clear();
        for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
            _mapBankCombo->addItem(virtualBankLabel(bank_index), bank_index);
        }
        _mapBankCombo->setCurrentIndex(_stagedMapBankIndex);
    }
    if (_duplicateMapBankButton != nullptr) {
        _duplicateMapBankButton->setEnabled(total_banks < State::kMaxCharsetBanks);
    }
    if (_roomBankCombo != nullptr) {
        const QSignalBlocker blocker(_roomBankCombo);
        _roomBankCombo->clear();
        const QString default_bank_name = (_stagedMapBankIndex < _state->bankCount())
            ? _state->bankName(_stagedMapBankIndex)
            : tr("Bank %1 (new)").arg(_stagedMapBankIndex);
        _roomBankCombo->addItem(
            tr("Inherit Map Default (%1)").arg(default_bank_name),
            -1);
        for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
            if (!isVirtualBankCompatibleWithStagedMap(bank_index)) {
                continue;
            }
            _roomBankCombo->addItem(virtualBankLabel(bank_index), bank_index);
        }
    }
}

void MapPropertiesDialog::updatePenLabels()
{
    if (_state.isNull()) {
        return;
    }
    const int source_bank = resolveVirtualBankSource(_stagedMapBankIndex);
    const std::array<QString, State::PEN_MAX> labels = BuildPenLabels(
        _state->isBitmapModeForBank(source_bank));
    for (size_t pen_slot = 0U; pen_slot < kOverridePenIds.size(); ++pen_slot) {
        if (_overridePenLabels[pen_slot] != nullptr) {
            _overridePenLabels[pen_slot]->setText(labels[pen_slot]);
        }
        if (_roomPenLabels[pen_slot] != nullptr) {
            _roomPenLabels[pen_slot]->setText(labels[pen_slot]);
        }
    }
}

int MapPropertiesDialog::resolveVirtualBankSource(int bank_index) const noexcept
{
    if (_state.isNull()) {
        return 0;
    }
    const int real_count = _state->bankCount();
    int resolved = bank_index;
    int guard = 0;
    while (resolved >= real_count && guard <= static_cast<int>(_pendingBankDuplicateSources.size())) {
        const size_t pending_offset = static_cast<size_t>(resolved - real_count);
        if (pending_offset >= _pendingBankDuplicateSources.size()) {
            return 0;
        }
        resolved = _pendingBankDuplicateSources[pending_offset];
        ++guard;
    }
    return (resolved >= 0 && resolved < real_count) ? resolved : 0;
}

bool MapPropertiesDialog::isVirtualBankCompatibleWithStagedMap(int bank_index) const noexcept
{
    if (_state.isNull()) {
        return false;
    }
    const int map_source = resolveVirtualBankSource(_stagedMapBankIndex);
    const int candidate_source = resolveVirtualBankSource(bank_index);
    return (_state->characterModeForBank(candidate_source) == _state->characterModeForBank(map_source))
        && (_state->foregroundColorModeForBank(candidate_source) == _state->foregroundColorModeForBank(map_source))
        && (_state->tilePropertiesForBank(candidate_source).size == _state->tilePropertiesForBank(map_source).size);
}

int MapPropertiesDialog::totalVirtualBankCount() const noexcept
{
    if (_state.isNull()) {
        return 0;
    }
    return _state->bankCount() + static_cast<int>(_pendingBankDuplicateSources.size());
}

QString MapPropertiesDialog::virtualBankLabel(int bank_index) const
{
    if (_state.isNull()) {
        return tr("Bank %1").arg(bank_index);
    }
    if (bank_index < _state->bankCount()) {
        const QString custom = _state->rawBankName(bank_index);
        return custom.isEmpty()
            ? tr("Bank %1").arg(bank_index)
            : tr("Bank %1: %2").arg(bank_index).arg(custom);
    }
    return tr("Bank %1 (new)").arg(bank_index);
}

void MapPropertiesDialog::commitCurrentRoomControlValues()
{
    if (_updatingRoomUi || _roomIndexSpin == nullptr || _roomColorOverrideCheck == nullptr) {
        return;
    }
    const int room_index = _roomIndexSpin->value();
    if (!_roomColorOverrideCheck->isChecked()) {
        _stagedRoomOverrides.erase(room_index);
        updateRoomRangeAndSummary();
        return;
    }
    State::RoomColorOverride entry;
    entry.enabled = true;
    for (size_t pen_slot = 0U; pen_slot < kOverridePenIds.size(); ++pen_slot) {
        if (_roomPenCombos[pen_slot] != nullptr) {
            entry.penColors[static_cast<size_t>(kOverridePenIds[pen_slot])] = static_cast<uint8_t>(_roomPenCombos[pen_slot]->currentIndex() & 0x0F);
        }
    }
    _stagedRoomOverrides[room_index] = entry;
    updateRoomRangeAndSummary();
}

void MapPropertiesDialog::accept()
{
    if (_state.isNull()) {
        reject();
        return;
    }
    const QSize new_size(ui->spinBox_width->value(), ui->spinBox_height->value());
    const bool resize_current_only = (_resizeCurrentOnlyCheck != nullptr) && _resizeCurrentOnlyCheck->isChecked();
    const bool size_changed = (new_size != _state->getMapSize())
        || (!resize_current_only && !_state->hasUniformMapSizes());
    if (size_changed) {
        if (resize_current_only) {
            if (!_state->canResizeActiveMapTo(new_size)) {
                QMessageBox::warning(
                    this,
                    tr("Map Properties"),
                    tr("Cannot resize map to %1 x %2: total cells across all maps would exceed the 64 MiB limit.")
                        .arg(new_size.width())
                        .arg(new_size.height()));
                return;
            }
        } else if (!_state->canResizeMapsTo(new_size)) {
            QMessageBox::warning(
                this,
                tr("Map Properties"),
                tr("Cannot resize %1 maps to %2 x %3: total cells across all maps would exceed the 64 MiB limit.")
                    .arg(_state->getMapCount())
                    .arg(new_size.width())
                    .arg(new_size.height()));
            return;
        }
    }

    bool color_override_changed = false;
    State::MapColorOverride next_color_override = _state->mapColorOverride();
    if (_colorOverrideCheck != nullptr) {
        next_color_override.enabled = _colorOverrideCheck->isChecked();
        if (next_color_override.enabled) {
            for (size_t pen_slot = 0U; pen_slot < kOverridePenIds.size(); ++pen_slot) {
                if (_overridePenCombos[pen_slot] != nullptr) {
                    next_color_override.penColors[static_cast<size_t>(kOverridePenIds[pen_slot])] = static_cast<uint8_t>(_overridePenCombos[pen_slot]->currentIndex() & 0x0F);
                }
            }
        }
        for (uint8_t& pen_color : next_color_override.penColors) {
            pen_color &= 0x0FU;
        }
        color_override_changed = (next_color_override != _state->mapColorOverride());
    }

    bool room_grid_changed = false;
    State::RoomGridConfig next_room_grid = _state->roomGrid();
    if (_roomGridCheck != nullptr) {
        next_room_grid.enabled = _roomGridCheck->isChecked();
        next_room_grid.roomSize = QSize(
            std::clamp(_roomGridWSpin->value(), 1, State::kMaxMapDim),
            std::clamp(_roomGridHSpin->value(), 1, State::kMaxMapDim));
        next_room_grid.showRoomIndices = _roomGridShowIndicesCheck->isChecked();
        room_grid_changed = (next_room_grid != _state->roomGrid());
    }

    const int active_map = _state->getMapIndex();
    const State::RoomColorMap existing_room_overrides = _state->roomColorOverridesForMap(active_map);
    const bool room_colors_changed = (_stagedRoomOverrides != existing_room_overrides);
    const int initial_bank_count = _state->bankCount();
    std::set<int> referenced_virtual_banks;
    std::map<int, int> virtual_root_sources;
    if (_state->supportsCharsetBanks() && !_pendingBankDuplicateSources.empty()) {
        const auto collect_virtual_chain = [&](int bank_index) {
            int current = bank_index;
            size_t guard = 0U;
            while (current >= initial_bank_count && guard <= _pendingBankDuplicateSources.size()) {
                const size_t offset = static_cast<size_t>(current - initial_bank_count);
                if (offset >= _pendingBankDuplicateSources.size()) {
                    break;
                }
                if (!referenced_virtual_banks.insert(current).second) {
                    break;
                }
                current = _pendingBankDuplicateSources[offset];
                ++guard;
            }
        };
        collect_virtual_chain(_stagedMapBankIndex);
        for (const auto& [room_id, room_bank] : _stagedRoomBankOverrides) {
            static_cast<void>(room_id);
            collect_virtual_chain(room_bank);
        }
        // Snapshot each referenced virtual bank's root real source before any
        // `addCharsetBank()` call shifts `_state->bankCount()`.
        for (const int virtual_bank : referenced_virtual_banks) {
            virtual_root_sources[virtual_bank] = resolveVirtualBankSource(virtual_bank);
        }
    }
    const bool pending_banks_added = !referenced_virtual_banks.empty();
    const bool map_bank_changed = _state->supportsCharsetBanks()
        && (_stagedMapBankIndex != _state->mapBankIndex(active_map));
    const State::RoomBankMap existing_room_banks = _state->roomBankOverridesForMap(active_map);
    const bool room_banks_changed = _state->supportsCharsetBanks()
        && (_stagedRoomBankOverrides != existing_room_banks);

    if (size_changed || color_override_changed || room_grid_changed || room_colors_changed
        || pending_banks_added || map_bank_changed || room_banks_changed) {
        QUndoStack* const undo_stack = _state->getUndoStack();
        if (undo_stack != nullptr) {
            undo_stack->beginMacro(tr("Map Properties"));
        }
        std::map<int, int> virtual_to_real;
        if (pending_banks_added) {
            for (const int virtual_bank : referenced_virtual_banks) {
                const size_t offset = static_cast<size_t>(virtual_bank - initial_bank_count);
                const int raw_source = _pendingBankDuplicateSources[offset];
                int resolved_source = raw_source;
                if (raw_source >= initial_bank_count) {
                    const std::map<int, int>::const_iterator mapped_it = virtual_to_real.find(raw_source);
                    resolved_source = (mapped_it != virtual_to_real.end())
                        ? mapped_it->second
                        : virtual_root_sources[virtual_bank];
                }
                int created_real = -1;
                if (_state->bankCount() < State::kMaxCharsetBanks) {
                    created_real = _state->addCharsetBank(QString(), resolved_source);
                }
                virtual_to_real[virtual_bank] = (created_real >= 0)
                    ? created_real
                    : virtual_root_sources[virtual_bank];
            }
        }
        const auto remap_virtual_bank = [&](int bank_index) -> int {
            if (bank_index < initial_bank_count) {
                return bank_index;
            }
            const std::map<int, int>::const_iterator mapped_it = virtual_to_real.find(bank_index);
            return (mapped_it != virtual_to_real.end()) ? mapped_it->second : 0;
        };
        const int resolved_map_bank = remap_virtual_bank(_stagedMapBankIndex);
        State::RoomBankMap resolved_room_banks;
        for (const auto& [room_id, room_bank] : _stagedRoomBankOverrides) {
            resolved_room_banks[room_id] = remap_virtual_bank(room_bank);
        }

        // Apply Room Grid before map resize so out-of-range room override
        // pruning and subsequent `effectiveBankForCell()` lookups use the
        // updated room boundaries.
        if (room_grid_changed) {
            _state->setRoomGrid(next_room_grid);
        }
        if (size_changed) {
            if (resize_current_only) {
                _state->setActiveMapSize(new_size);
            } else {
                _state->setMapSize(new_size);
            }
        }
        if (color_override_changed) {
            _state->setMapColorOverride(active_map, next_color_override);
        }
        // Pass 1: When switching to a compatible map bank, install added or
        // modified room bank overrides before `setMapBankIndex()` so rooms
        // retaining a larger-tile-count bank are not prematurely clamped.
        if (room_banks_changed && map_bank_changed
            && _state->isRoomBankCompatible(active_map, resolved_map_bank)) {
            for (const auto& [room_id, new_bank] : resolved_room_banks) {
                const State::RoomBankMap::const_iterator old_it = existing_room_banks.find(room_id);
                if (old_it == existing_room_banks.end() || old_it->second != new_bank) {
                    _state->setRoomBankOverride(active_map, room_id, new_bank);
                }
            }
        }
        if (map_bank_changed) {
            _state->setMapBankIndex(active_map, resolved_map_bank);
        }
        // Pass 2: Remove dropped overrides and install overrides compatible
        // with the final map bank class (idempotent for Pass 1 entries).
        if (room_banks_changed) {
            for (const auto& [room_id, old_bank] : existing_room_banks) {
                static_cast<void>(old_bank);
                if (resolved_room_banks.find(room_id) == resolved_room_banks.end()) {
                    _state->setRoomBankOverride(active_map, room_id, -1);
                }
            }
            for (const auto& [room_id, new_bank] : resolved_room_banks) {
                const State::RoomBankMap::const_iterator old_it = existing_room_banks.find(room_id);
                if (old_it == existing_room_banks.end() || old_it->second != new_bank) {
                    _state->setRoomBankOverride(active_map, room_id, new_bank);
                }
            }
        }
        if (room_colors_changed) {
            // Disable removed room overrides first, then apply added/modified overrides.
            for (const auto& [room_id, old_entry] : existing_room_overrides) {
                if (!old_entry.enabled) {
                    continue;
                }
                const State::RoomColorMap::const_iterator next_it = _stagedRoomOverrides.find(room_id);
                if (next_it == _stagedRoomOverrides.end() || !next_it->second.enabled) {
                    State::RoomColorOverride disabled = old_entry;
                    disabled.enabled = false;
                    _state->setRoomColorOverride(active_map, room_id, disabled);
                }
            }
            for (const auto& [room_id, new_entry] : _stagedRoomOverrides) {
                if (new_entry.enabled) {
                    _state->setRoomColorOverride(active_map, room_id, new_entry);
                }
            }
        }
        if (undo_stack != nullptr) {
            undo_stack->endMacro();
        }
    }

    QDialog::accept();
}
