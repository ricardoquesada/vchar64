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

// Room Grid menu, dock palette controls, and navigation actions for
// `MainWindow` (`vchar64_ui`).

#include "mainwindow.h"
#include "ui_mainwindow.h"

#include <algorithm>
#include <cstddef>
#include <vector>

#include <QAction>
#include <QComboBox>
#include <QFont>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QRect>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QString>
#include <QStringList>
#include <QToolButton>
#include <QVBoxLayout>
#include <Qt>
#include <QtGlobal>

#include "bigcharwidget.h"
#include "charsetwidget.h"
#include "mappropertiesdialog.h"
#include "mapwidget.h"
#include "state.h"
#include "tilesetwidget.h"

namespace {

constexpr int kMaxEnumeratedRoomComboItems = 512;

} // namespace

int MainWindow::resolveCurrentRoomIndex(const State* state) const
{
    if (state == nullptr || !state->roomGrid().enabled) {
        return -1;
    }
    const int active_room = state->activeRoomIndex();
    return (active_room >= 0) ? active_room : _ui->mapWidget->currentRoomIndex();
}

void MainWindow::updateRoomActions()
{
    const State* const state = getState();
    const bool has_state = (state != nullptr);
    const bool grid_enabled = has_state && state->roomGrid().enabled;
    const int room_count = grid_enabled ? state->roomCountForMap() : 0;
    const int current_room = resolveCurrentRoomIndex(state);
    const bool has_current_room = (current_room >= 0);
    const bool has_multiple_rooms = (room_count > 1);
    const bool current_room_has_override = has_current_room
        && (state->roomColorOverride(-1, current_room) != nullptr);

    if (_menuRoom != nullptr) {
        _menuRoom->setEnabled(has_state);
    }
    if (_actionToggleRoomGrid != nullptr) {
        _actionToggleRoomGrid->setEnabled(has_state);
        _actionToggleRoomGrid->setChecked(grid_enabled);
    }
    if (_actionToggleRoomIndices != nullptr) {
        _actionToggleRoomIndices->setEnabled(grid_enabled);
        _actionToggleRoomIndices->setChecked(grid_enabled && state->roomGrid().showRoomIndices);
    }
    if (_actionEditRoomColors != nullptr) {
        _actionEditRoomColors->setEnabled(has_current_room);
        _actionEditRoomColors->setText(
            has_current_room
                ? tr("Edit Room R%1 Colors...").arg(current_room)
                : tr("Edit Current Room Colors..."));
    }
    if (_actionSelectCurrentRoom != nullptr) {
        _actionSelectCurrentRoom->setEnabled(has_current_room);
        _actionSelectCurrentRoom->setText(
            has_current_room
                ? tr("Select Current Room (R%1)").arg(current_room)
                : tr("Select Current Room"));
    }
    if (_actionGoToRoom != nullptr) {
        _actionGoToRoom->setEnabled(grid_enabled && room_count > 0);
    }
    if (_actionPreviousRoom != nullptr) {
        _actionPreviousRoom->setEnabled(has_multiple_rooms);
    }
    if (_actionNextRoom != nullptr) {
        _actionNextRoom->setEnabled(has_multiple_rooms);
    }
    if (_actionCopyRoomColors != nullptr) {
        _actionCopyRoomColors->setEnabled(has_current_room);
        _actionCopyRoomColors->setText(
            has_current_room
                ? tr("Copy Room R%1 Colors").arg(current_room)
                : tr("Copy Room Colors"));
    }
    if (_actionPasteRoomColors != nullptr) {
        _actionPasteRoomColors->setEnabled(has_current_room && _copiedRoomColors.has_value());
        _actionPasteRoomColors->setText(
            has_current_room
                ? tr("Paste Colors to Room R%1").arg(current_room)
                : tr("Paste Room Colors"));
    }
    if (_actionResetRoomColors != nullptr) {
        _actionResetRoomColors->setEnabled(current_room_has_override);
        _actionResetRoomColors->setText(
            has_current_room
                ? tr("Reset Room R%1 Colors").arg(current_room)
                : tr("Reset Room Colors"));
    }
    if (_menuRoomBank != nullptr) {
        _menuRoomBank->clear();
        const bool can_set_room_bank = has_state && state->supportsCharsetBanks() && has_current_room;
        _menuRoomBank->setEnabled(can_set_room_bank);
        if (can_set_room_bank) {
            const int map_bank = state->mapBankIndex();
            const int room_bank_override = state->roomBankOverride(current_room);
            QAction* const inherit_action = _menuRoomBank->addAction(
                tr("Inherit Map Default (%1)").arg(state->bankName(map_bank)));
            inherit_action->setCheckable(true);
            inherit_action->setChecked(room_bank_override < 0);
            connect(
                inherit_action,
                &QAction::triggered,
                this,
                [this, current_room]() {
                    commitPendingMetadataEdits();
                    if (State* const target = getState(); target != nullptr && isLiveSessionState(target)) {
                        if (current_room >= 0 && current_room < target->roomCountForMap()) {
                            target->setRoomBankOverride(target->getMapIndex(), current_room, -1);
                        }
                    }
                },
                Qt::QueuedConnection);
            _menuRoomBank->addSeparator();
            const int active_map = state->getMapIndex();
            const int total_banks = state->bankCount();
            for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
                if (!state->isRoomBankCompatible(active_map, bank_index)) {
                    continue;
                }
                const QString custom = state->rawBankName(bank_index);
                const QString label = custom.isEmpty()
                    ? tr("Bank %1").arg(bank_index)
                    : tr("Bank %1: %2").arg(bank_index).arg(custom);
                QAction* const bank_action = _menuRoomBank->addAction(label);
                bank_action->setCheckable(true);
                bank_action->setChecked(room_bank_override == bank_index);
                connect(
                    bank_action,
                    &QAction::triggered,
                    this,
                    [this, current_room, bank_index]() {
                        commitPendingMetadataEdits();
                        if (State* const target = getState(); target != nullptr && isLiveSessionState(target)) {
                            if (current_room >= 0 && current_room < target->roomCountForMap()
                                && bank_index >= 0 && bank_index < target->bankCount()) {
                                target->setRoomBankOverride(target->getMapIndex(), current_room, bank_index);
                            }
                        }
                    },
                    Qt::QueuedConnection);
            }
            _menuRoomBank->addSeparator();
            QAction* const duplicate_room_bank = _menuRoomBank->addAction(
                tr("Duplicate Bank for Room R%1").arg(current_room));
            duplicate_room_bank->setEnabled(total_banks < State::kMaxCharsetBanks);
            connect(
                duplicate_room_bank,
                &QAction::triggered,
                this,
                [this, current_room]() {
                    commitPendingMetadataEdits();
                    if (State* const target = getState(); target != nullptr && isLiveSessionState(target)) {
                        if (current_room >= 0 && current_room < target->roomCountForMap()) {
                            const int source_bank = target->effectiveBankForRoom(current_room);
                            target->addCharsetBank(QString(), source_bank, nullptr, target->getMapIndex(), current_room);
                        }
                    }
                },
                Qt::QueuedConnection);
            QAction* const manage_banks_action = _menuRoomBank->addAction(tr("Manage Charset Banks..."));
            connect(
                manage_banks_action,
                &QAction::triggered,
                this,
                &MainWindow::runCharsetBanksDialog,
                Qt::QueuedConnection);
        }
    }
    syncRoomPaletteDockControls();
    syncCharsetBankControls();
    updateCharsetBankActions();
}

void MainWindow::setupColorRoomControls()
{
    if (_ui == nullptr || _ui->verticalLayout_4 == nullptr) {
        return;
    }

    _roomPaletteGroup = new QGroupBox(tr("Room Palette"), _ui->dockWidgetContents_colors);
    _roomPaletteGroup->setObjectName(QStringLiteral("roomPaletteGroup"));
    _roomPaletteGroup->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto* const group_layout = new QVBoxLayout(_roomPaletteGroup);
    group_layout->setContentsMargins(6, 6, 6, 6);
    group_layout->setSpacing(4);

    // Row 1: [<] [ Map Default / Room R0 (Custom) v ] [>]
    auto* const picker_row = new QHBoxLayout();
    picker_row->setContentsMargins(0, 0, 0, 0);
    picker_row->setSpacing(3);

    _btnPrevColorRoom = new QToolButton(_roomPaletteGroup);
    _btnPrevColorRoom->setObjectName(QStringLiteral("btnPrevColorRoom"));
    _btnPrevColorRoom->setArrowType(Qt::LeftArrow);
    _btnPrevColorRoom->setFixedSize(22, 22);
    _btnPrevColorRoom->setToolTip(tr("Previous Room"));
    connect(_btnPrevColorRoom, &QToolButton::clicked, this, [this]() {
        navigateRoomBy(-1);
    });

    _comboBoxColorRoom = new QComboBox(_roomPaletteGroup);
    _comboBoxColorRoom->setObjectName(QStringLiteral("comboBoxColorRoom"));
    _comboBoxColorRoom->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    _comboBoxColorRoom->setToolTip(
        tr("Choose Map Default or a specific Room Grid room to preview and live-edit its VIC-II colors"));
    connect(
        _comboBoxColorRoom,
        &QComboBox::currentIndexChanged,
        this,
        [this](int combo_index) {
            State* const state = getState();
            if (state == nullptr || _comboBoxColorRoom == nullptr || combo_index < 0) {
                return;
            }
            const int chosen_room = _comboBoxColorRoom->itemData(combo_index).toInt();
            if (chosen_room < 0) {
                state->setActiveRoomIndex(-1);
                return;
            }
            _ui->mapWidget->selectRoom(chosen_room, true);
        });

    _btnNextColorRoom = new QToolButton(_roomPaletteGroup);
    _btnNextColorRoom->setObjectName(QStringLiteral("btnNextColorRoom"));
    _btnNextColorRoom->setArrowType(Qt::RightArrow);
    _btnNextColorRoom->setFixedSize(22, 22);
    _btnNextColorRoom->setToolTip(tr("Next Room"));
    connect(_btnNextColorRoom, &QToolButton::clicked, this, [this]() {
        navigateRoomBy(+1);
    });

    picker_row->addWidget(_btnPrevColorRoom);
    picker_row->addWidget(_comboBoxColorRoom, 1);
    picker_row->addWidget(_btnNextColorRoom);
    group_layout->addLayout(picker_row);

    // Row 2: Status + compact Copy / Paste / Reset buttons
    auto* const action_row = new QHBoxLayout();
    action_row->setContentsMargins(0, 0, 0, 0);
    action_row->setSpacing(3);

    _labelRoomPaletteStatus = new QLabel(_roomPaletteGroup);
    _labelRoomPaletteStatus->setObjectName(QStringLiteral("labelRoomPaletteStatus"));
    _labelRoomPaletteStatus->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    QFont status_font = _labelRoomPaletteStatus->font();
    status_font.setPointSize(std::max(8, status_font.pointSize() - 1));
    _labelRoomPaletteStatus->setFont(status_font);

    const auto make_action_button = [this](const QString& label, const QString& object_name, const QString& tooltip) {
        auto* const button = new QToolButton(_roomPaletteGroup);
        button->setObjectName(object_name);
        button->setText(label);
        button->setAutoRaise(true);
        button->setToolTip(tooltip);
        QFont button_font = button->font();
        button_font.setPointSize(std::max(8, button_font.pointSize() - 1));
        button->setFont(button_font);
        return button;
    };

    _btnCopyRoomColors = make_action_button(
        tr("Copy"),
        QStringLiteral("btnCopyRoomColors"),
        tr("Copy active room VIC-II colors"));
    connect(_btnCopyRoomColors, &QToolButton::clicked, this, &MainWindow::copyCurrentRoomColors);

    _btnPasteRoomColors = make_action_button(
        tr("Paste"),
        QStringLiteral("btnPasteRoomColors"),
        tr("Paste copied VIC-II colors onto active room"));
    connect(_btnPasteRoomColors, &QToolButton::clicked, this, &MainWindow::pasteCurrentRoomColors);

    _btnResetRoomColors = make_action_button(
        tr("Reset"),
        QStringLiteral("btnResetRoomColors"),
        tr("Reset active room colors to Map/Base default"));
    connect(_btnResetRoomColors, &QToolButton::clicked, this, &MainWindow::resetCurrentRoomColors);

    action_row->addWidget(_labelRoomPaletteStatus, 1);
    action_row->addWidget(_btnCopyRoomColors);
    action_row->addWidget(_btnPasteRoomColors);
    action_row->addWidget(_btnResetRoomColors);
    group_layout->addLayout(action_row);

    _roomPaletteGroup->setVisible(false);
    _ui->verticalLayout_4->insertWidget(0, _roomPaletteGroup);
}

void MainWindow::syncRoomPaletteDockControls()
{
    if (_roomPaletteGroup == nullptr || _comboBoxColorRoom == nullptr) {
        return;
    }
    const State* const state = getState();
    const bool show_room_palette = (state != nullptr) && state->roomGrid().enabled;
    _roomPaletteGroup->setVisible(show_room_palette);
    if (!show_room_palette) {
        return;
    }

    const int room_count = state->roomCountForMap();
    const int active_room = state->activeRoomIndex();
    int custom_count = 0;
    for (const auto& [room_id, entry] : state->roomColorOverridesForMap()) {
        if (entry.enabled && room_id >= 0 && room_id < room_count) {
            ++custom_count;
        }
    }

    {
        const QSignalBlocker blocker(_comboBoxColorRoom);
        _comboBoxColorRoom->clear();
        const QString default_label = (custom_count > 0)
            ? tr("Map Default (%1 custom)").arg(custom_count)
            : tr("Map Default");
        _comboBoxColorRoom->addItem(default_label, -1);

        int target_combo_index = 0;
        if (room_count <= kMaxEnumeratedRoomComboItems) {
            for (int room_index = 0; room_index < room_count; ++room_index) {
                const bool has_custom = (state->roomColorOverride(-1, room_index) != nullptr);
                _comboBoxColorRoom->addItem(
                    has_custom
                        ? tr("Room R%1 (Custom)").arg(room_index)
                        : tr("Room R%1").arg(room_index),
                    room_index);
            }
            if (active_room >= 0 && active_room < room_count) {
                target_combo_index = active_room + 1;
            }
        } else {
            // Avoid O(room_count) UI population on huge room grids: list only
            // the active room plus up to `kMaxEnumeratedRoomComboItems` rooms
            // carrying custom color or bank overrides.
            const bool has_active_room = (active_room >= 0 && active_room < room_count);
            std::vector<int> listed_rooms;
            const State::RoomColorMap& color_overrides = state->roomColorOverridesForMap();
            const State::RoomBankMap& bank_overrides = state->roomBankOverridesForMap();
            listed_rooms.reserve(
                std::min<size_t>(
                    color_overrides.size() + bank_overrides.size() + 1U,
                    static_cast<size_t>(kMaxEnumeratedRoomComboItems)));
            for (const auto& [room_id, entry] : color_overrides) {
                if (entry.enabled && room_id >= 0 && room_id < room_count && room_id != active_room) {
                    listed_rooms.push_back(room_id);
                }
            }
            for (const auto& [room_id, bank_id] : bank_overrides) {
                Q_UNUSED(bank_id)
                if (room_id >= 0 && room_id < room_count && room_id != active_room) {
                    listed_rooms.push_back(room_id);
                }
            }
            std::sort(listed_rooms.begin(), listed_rooms.end());
            listed_rooms.erase(std::unique(listed_rooms.begin(), listed_rooms.end()), listed_rooms.end());

            const size_t max_override_items = static_cast<size_t>(
                std::max(0, kMaxEnumeratedRoomComboItems - (has_active_room ? 1 : 0)));
            if (listed_rooms.size() > max_override_items) {
                listed_rooms.resize(max_override_items);
            }
            if (has_active_room) {
                const auto insert_pos = std::lower_bound(listed_rooms.begin(), listed_rooms.end(), active_room);
                listed_rooms.insert(insert_pos, active_room);
            }

            for (const int room_index : listed_rooms) {
                const bool has_custom = (state->roomColorOverride(-1, room_index) != nullptr);
                _comboBoxColorRoom->addItem(
                    has_custom
                        ? tr("Room R%1 (Custom)").arg(room_index)
                        : tr("Room R%1").arg(room_index),
                    room_index);
                if (room_index == active_room) {
                    target_combo_index = _comboBoxColorRoom->count() - 1;
                }
            }
        }
        _comboBoxColorRoom->setCurrentIndex(target_combo_index);
    }

    const bool has_rooms = (room_count > 0);
    if (_btnPrevColorRoom != nullptr) {
        _btnPrevColorRoom->setEnabled(has_rooms);
    }
    if (_btnNextColorRoom != nullptr) {
        _btnNextColorRoom->setEnabled(has_rooms);
    }

    const bool room_selected = (active_room >= 0);
    const bool has_custom_override = room_selected
        && (state->roomColorOverride(-1, active_room) != nullptr);
    if (_labelRoomPaletteStatus != nullptr) {
        QFont status_font = _labelRoomPaletteStatus->font();
        status_font.setBold(has_custom_override);
        _labelRoomPaletteStatus->setFont(status_font);
        if (!room_selected) {
            _labelRoomPaletteStatus->setText(
                state->mapColorOverride().enabled
                    ? tr("Per-Map override")
                    : tr("Base palette"));
        } else if (has_custom_override) {
            _labelRoomPaletteStatus->setText(tr("Custom room"));
        } else {
            _labelRoomPaletteStatus->setText(tr("Inherited"));
        }
    }
    if (_btnCopyRoomColors != nullptr) {
        _btnCopyRoomColors->setEnabled(room_selected);
    }
    if (_btnPasteRoomColors != nullptr) {
        _btnPasteRoomColors->setEnabled(room_selected && _copiedRoomColors.has_value());
    }
    if (_btnResetRoomColors != nullptr) {
        _btnResetRoomColors->setEnabled(has_custom_override);
    }
}

void MainWindow::onActiveRoomContextChanged()
{
    State* const state = getState();
    const int selected_pen = (state != nullptr) ? state->getSelectedPen() : State::PEN_BACKGROUND;
    updateRoomActions();
    onColorPropertiesUpdated(selected_pen);
    repaintColorDock();
    _ui->tileEditorWidget->onColorPropertiesUpdated(selected_pen);
    _ui->tilesetWidget->update();
    _ui->charsetWidget->update();
    _ui->mapWidget->update();
}

void MainWindow::editRoomColors(int room_index)
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    int resolved_room = room_index;
    if (resolved_room < 0) {
        resolved_room = resolveCurrentRoomIndex(target_state.data());
    }
    MapPropertiesDialog dialog(target_state.data(), this, resolved_room);
    dialog.exec();
    updateRoomActions();
}

void MainWindow::selectCurrentRoom()
{
    const State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled) {
        return;
    }
    const int room_index = resolveCurrentRoomIndex(state);
    if (room_index < 0) {
        return;
    }
    if (_ui->mapWidget->selectRoom(room_index, false)) {
        const QRect room_rect = state->roomRect(room_index);
        showMessageOnStatusBar(
            tr("Selected Room R%1 (%2×%3 tiles)")
                .arg(room_index)
                .arg(room_rect.width())
                .arg(room_rect.height()));
    }
}

void MainWindow::promptGoToRoom()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state) || !target_state->roomGrid().enabled) {
        return;
    }
    const int room_count = target_state->roomCountForMap();
    if (room_count <= 0) {
        return;
    }
    const int current_room = std::clamp(resolveCurrentRoomIndex(target_state.data()), 0, room_count - 1);
    int chosen_index = -1;
    if (room_count > kMaxEnumeratedRoomComboItems) {
        bool accepted = false;
        const int picked_room = QInputDialog::getInt(
            this,
            tr("Go to Room"),
            tr("Room index (0-%1):").arg(room_count - 1),
            current_room,
            0,
            room_count - 1,
            1,
            &accepted);
        if (!accepted || !isLiveSessionState(target_state)) {
            return;
        }
        chosen_index = picked_room;
    } else {
        QStringList items;
        items.reserve(room_count);
        for (int room_index = 0; room_index < room_count; ++room_index) {
            const bool has_custom = (target_state->roomColorOverride(-1, room_index) != nullptr);
            items.append(
                has_custom
                    ? tr("R%1 (Custom colors)").arg(room_index)
                    : tr("R%1").arg(room_index));
        }
        bool accepted = false;
        const QString chosen = QInputDialog::getItem(
            this,
            tr("Go to Room"),
            tr("Select room:"),
            items,
            current_room,
            false,
            &accepted);
        if (!accepted || !isLiveSessionState(target_state)) {
            return;
        }
        chosen_index = static_cast<int>(items.indexOf(chosen));
    }
    if (chosen_index >= 0 && _ui->mapWidget->selectRoom(chosen_index, true)) {
        showMessageOnStatusBar(tr("Jumped to Room R%1").arg(chosen_index));
        updateRoomActions();
    }
}

void MainWindow::navigateRoomBy(int delta)
{
    commitPendingMetadataEdits();
    const State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled) {
        return;
    }
    const int room_count = state->roomCountForMap();
    if (room_count <= 0) {
        return;
    }
    const int active_room = state->activeRoomIndex();
    int next_room = 0;
    if (active_room < 0) {
        next_room = (delta >= 0) ? 0 : (room_count - 1);
    } else {
        next_room = (active_room + delta + room_count) % room_count;
    }
    if (_ui->mapWidget->selectRoom(next_room, true)) {
        showMessageOnStatusBar(tr("Room R%1 of %2").arg(next_room).arg(room_count));
        updateRoomActions();
    }
}

void MainWindow::copyCurrentRoomColors()
{
    const State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled) {
        return;
    }
    const int room_index = resolveCurrentRoomIndex(state);
    if (room_index < 0) {
        return;
    }
    State::RoomColorOverride copied;
    copied.enabled = true;
    for (int pen = 0; pen < State::PEN_MAX; ++pen) {
        copied.penColors[static_cast<size_t>(pen)] = state->effectivePenColorForRoom(pen, room_index);
    }
    _copiedRoomColors = copied;
    updateRoomActions();
    showMessageOnStatusBar(tr("Copied Room R%1 colors").arg(room_index));
}

void MainWindow::pasteCurrentRoomColors()
{
    State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled || !_copiedRoomColors.has_value()) {
        return;
    }
    const int room_index = resolveCurrentRoomIndex(state);
    if (room_index < 0) {
        return;
    }
    state->setRoomColorOverride(state->getMapIndex(), room_index, *_copiedRoomColors);
    updateRoomActions();
    showMessageOnStatusBar(tr("Pasted colors to Room R%1").arg(room_index));
}

void MainWindow::resetCurrentRoomColors()
{
    State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled) {
        return;
    }
    const int room_index = resolveCurrentRoomIndex(state);
    if (room_index < 0 || state->roomColorOverride(-1, room_index) == nullptr) {
        return;
    }
    State::RoomColorOverride disabled;
    disabled.enabled = false;
    state->setRoomColorOverride(state->getMapIndex(), room_index, disabled);
    updateRoomActions();
    showMessageOnStatusBar(tr("Reset Room R%1 colors to Map/Base default").arg(room_index));
}
