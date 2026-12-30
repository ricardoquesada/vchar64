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

// Charset Banks toolbar, menu, and mode-switch UI controllers for `MainWindow`
// (`vchar64_ui`).

#include "mainwindow.h"
#include "ui_mainwindow.h"

#include <algorithm>
#include <optional>

#include <QAction>
#include <QComboBox>
#include <QLabel>
#include <QMenu>
#include <QObject>
#include <QPointer>
#include <QSignalBlocker>
#include <QSize>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QString>
#include <QToolButton>
#include <QWidget>

#include "bigcharwidget.h"
#include "charsetbanksdialog.h"
#include "charsetwidget.h"
#include "mapwidget.h"
#include "state.h"
#include "tilesetwidget.h"

namespace {

// Returns a short human-readable mode badge for heterogeneous bank lists.
[[nodiscard]] QString ShortModeLabel(State::CharacterMode mode)
{
    switch (mode) {
    case State::CHARACTER_MODE_HIRES:
        return MainWindow::tr("Hi-Res");
    case State::CHARACTER_MODE_MULTICOLOR:
        return MainWindow::tr("Text MC");
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        return MainWindow::tr("ECM");
    case State::CHARACTER_MODE_BITMAP_HIRES:
        return MainWindow::tr("Bitmap Hi-Res");
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return MainWindow::tr("Bitmap MC");
    }
    return MainWindow::tr("Hi-Res");
}

// Returns true when any bank differs from Bank 0 in character mode,
// foreground color mode, or tile dimensions.
[[nodiscard]] bool HasHeterogeneousBanks(const State& state) noexcept
{
    const int total_banks = state.bankCount();
    if (total_banks <= 1) {
        return false;
    }
    const State::CharacterMode base_mode = state.characterModeForBank(0);
    const State::ForegroundColorMode base_fg = state.foregroundColorModeForBank(0);
    const QSize base_tile_size = state.tilePropertiesForBank(0).size;
    for (int bank_index = 1; bank_index < total_banks; ++bank_index) {
        if (state.characterModeForBank(bank_index) != base_mode
            || state.foregroundColorModeForBank(bank_index) != base_fg
            || state.tilePropertiesForBank(bank_index).size != base_tile_size) {
            return true;
        }
    }
    return false;
}

} // namespace

void MainWindow::runCharsetBanksDialog()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state) || !target_state->supportsCharsetBanks()) {
        return;
    }
    // Every mutator inside CharsetBanksDialog emits `charsetBanksUpdated` or
    // `activeBankChanged` synchronously via ActiveDocumentRelay, so closing
    // without edits needs no redundant cache invalidation or dock rebuild.
    CharsetBanksDialog dialog(target_state.data(), this);
    dialog.exec();
}

void MainWindow::createBankForContext(bool duplicate_current)
{
    commitPendingMetadataEdits();
    State* const state = getState();
    if (state == nullptr || !state->supportsCharsetBanks()) {
        return;
    }
    if (state->bankCount() >= State::kMaxCharsetBanks) {
        showMessageOnStatusBar(tr("Maximum of %1 charset banks reached").arg(State::kMaxCharsetBanks));
        return;
    }
    const int active_map = state->getMapIndex();
    const int active_room = (state->roomGrid().enabled && state->activeRoomIndex() >= 0)
        ? state->activeRoomIndex()
        : -1;
    const int source_bank = duplicate_current
        ? ((active_room >= 0) ? state->effectiveBankForActiveContext() : state->activeBankIndex())
        : -1;
    const std::optional<State::CharacterMode> blank_mode = (!duplicate_current && active_room >= 0)
        ? std::optional<State::CharacterMode>(state->characterModeForMap(active_map))
        : std::nullopt;
    const std::optional<State::ForegroundColorMode> blank_fg = (!duplicate_current && active_room >= 0)
        ? std::optional<State::ForegroundColorMode>(state->foregroundColorModeForMap(active_map))
        : std::nullopt;
    const std::optional<State::TileProperties> blank_tile_props = (!duplicate_current && active_room >= 0)
        ? std::optional<State::TileProperties>(state->tilePropertiesForMap(active_map))
        : std::nullopt;
    const int created = state->addCharsetBank(
        QString(),
        source_bank,
        nullptr,
        active_map,
        active_room,
        blank_mode,
        blank_fg,
        blank_tile_props);
    if (created >= 0) {
        if (duplicate_current) {
            showMessageOnStatusBar(
                active_room >= 0
                    ? tr("Created %1 and assigned to Room R%2").arg(state->bankName(created)).arg(active_room)
                    : tr("Created %1 and assigned to Map %2").arg(state->bankName(created)).arg(active_map + 1));
        } else {
            showMessageOnStatusBar(
                active_room >= 0
                    ? tr("Created blank %1 and assigned to Room R%2").arg(state->bankName(created)).arg(active_room)
                    : tr("Created blank %1 and assigned to Map %2").arg(state->bankName(created)).arg(active_map + 1));
        }
    }
}

void MainWindow::importCharsetAsBankForContext()
{
    commitPendingMetadataEdits();
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state) || !target_state->supportsCharsetBanks()) {
        return;
    }
    const int active_map = target_state->getMapIndex();
    const int active_room = (target_state->roomGrid().enabled && target_state->activeRoomIndex() >= 0)
        ? target_state->activeRoomIndex()
        : -1;
    const bool is_bitmap_room_target = (active_room >= 0)
        && target_state->isBitmapModeForMap(active_map);
    const int created = CharsetBanksDialog::importCharsetAsBank(
        target_state.data(),
        this,
        is_bitmap_room_target ? -1 : active_map,
        is_bitmap_room_target ? -1 : active_room);
    if (created >= 0 && isLiveSessionState(target_state)) {
        if (is_bitmap_room_target) {
            showMessageOnStatusBar(
                tr("Imported Text charset as %1 (Bitmap Room R%2 unchanged)")
                    .arg(target_state->bankName(created))
                    .arg(active_room));
        } else {
            showMessageOnStatusBar(
                tr("Imported charset as %1").arg(target_state->bankName(created)));
        }
    }
}

void MainWindow::requestCharacterModeChange(State::CharacterMode mode)
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state) || target_state->characterMode() == mode) {
        return;
    }
    target_state->setCharacterMode(mode);
}

void MainWindow::onCharsetBanksChanged()
{
    const State* const state = getState();
    updateRoomActions();
    syncTerrainSelector(state);
    onTilePropertiesUpdated();
    _ui->charsetWidget->onTilePropertiesUpdated();
    _ui->tilesetWidget->onTilePropertiesUpdated();
    _ui->tileEditorWidget->onTilePropertiesUpdated();
    _ui->mapWidget->update();
}

void MainWindow::syncCharsetBankControls()
{
    const State* const state = getState();
    const bool show_bars = (state != nullptr)
        && state->supportsCharsetBanks()
        && (state->bankCount() > 1);
    if (_charsetBankBar != nullptr) {
        _charsetBankBar->setVisible(show_bars);
    }
    if (_tilesetBankBar != nullptr) {
        _tilesetBankBar->setVisible(show_bars);
    }
    if (!show_bars) {
        return;
    }

    const int total_banks = state->bankCount();
    const int active_bank = state->activeBankIndex();
    const int active_map = state->getMapIndex();
    const int context_bank = state->effectiveBankForActiveContext();
    const bool is_inspecting_other = (active_bank != context_bank);
    const int active_room = (state->roomGrid().enabled && state->activeRoomIndex() >= 0)
        ? state->activeRoomIndex()
        : -1;
    const bool heterogeneous = HasHeterogeneousBanks(*state);
    QString bar_label;
    if (is_inspecting_other) {
        bar_label = tr("Bank (Inspect):");
    } else if (active_room >= 0) {
        bar_label = tr("Bank (R%1):").arg(active_room);
    } else {
        bar_label = tr("Bank (Map %1):").arg(active_map + 1);
    }

    const auto sync_combo = [&](QLabel* label, QComboBox* combo, QToolButton* add_button) {
        if (label != nullptr) {
            label->setText(bar_label);
        }
        if (combo != nullptr) {
            const QSignalBlocker blocker(combo);
            combo->clear();
            auto* const item_model = qobject_cast<QStandardItemModel*>(combo->model());
            for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
                const QString custom = state->rawBankName(bank_index);
                QString text = custom.isEmpty()
                    ? tr("Bank %1").arg(bank_index)
                    : tr("Bank %1: %2").arg(bank_index).arg(custom);
                if (heterogeneous) {
                    const QSize tile_size = state->tilePropertiesForBank(bank_index).size;
                    text += QStringLiteral(" [%1, %2x%3]")
                                .arg(ShortModeLabel(state->characterModeForBank(bank_index)))
                                .arg(tile_size.width())
                                .arg(tile_size.height());
                }
                combo->addItem(text, bank_index);
                if (active_room >= 0 && item_model != nullptr) {
                    const bool compatible = state->isRoomBankCompatible(active_map, bank_index);
                    if (QStandardItem* const item = item_model->item(bank_index)) {
                        item->setEnabled(compatible);
                    }
                }
            }
            combo->setCurrentIndex(std::clamp(active_bank, 0, total_banks - 1));
        }
        if (add_button != nullptr) {
            add_button->setEnabled(total_banks < State::kMaxCharsetBanks);
        }
    };
    sync_combo(_labelCharsetBank, _comboBoxCharsetBank, _btnAddCharsetBank);
    sync_combo(_labelTilesetBank, _comboBoxTilesetBank, _btnAddTilesetBank);
}

void MainWindow::updateCharsetBankActions()
{
    const State* const state = getState();
    const bool has_state = (state != nullptr);
    const bool supported = has_state && state->supportsCharsetBanks();
    const bool can_add = supported && (state->bankCount() < State::kMaxCharsetBanks);

    if (_menuCharsetBanks != nullptr) {
        _menuCharsetBanks->setEnabled(has_state);
        _menuCharsetBanks->setToolTip(QString());
    }
    if (_actionManageCharsetBanks != nullptr) {
        _actionManageCharsetBanks->setEnabled(supported);
        _actionManageCharsetBanks->setToolTip(QString());
    }
    if (_actionDuplicateCharsetBank != nullptr) {
        _actionDuplicateCharsetBank->setEnabled(can_add);
        _actionDuplicateCharsetBank->setToolTip(QString());
    }
    if (_actionNewBlankCharsetBank != nullptr) {
        _actionNewBlankCharsetBank->setEnabled(can_add);
        _actionNewBlankCharsetBank->setToolTip(QString());
    }
    if (_actionImportCharsetBank != nullptr) {
        _actionImportCharsetBank->setEnabled(can_add);
        _actionImportCharsetBank->setToolTip(QString());
    }
}

void MainWindow::assignBankFromDockSelector(int chosen_bank)
{
    commitPendingMetadataEdits();
    State* const state = getState();
    if (state == nullptr || !state->supportsCharsetBanks()
        || chosen_bank < 0 || chosen_bank >= state->bankCount()) {
        return;
    }
    const int active_map = state->getMapIndex();
    if (state->roomGrid().enabled && state->activeRoomIndex() >= 0) {
        if (!state->isRoomBankCompatible(active_map, chosen_bank)) {
            syncCharsetBankControls();
            return;
        }
        const int active_room = state->activeRoomIndex();
        // Selecting the map's default bank clears an explicit room override so
        // the room cleanly inherits its map default again.
        const int override_value = (chosen_bank == state->mapBankIndex(active_map)) ? -1 : chosen_bank;
        state->setRoomBankOverride(active_map, active_room, override_value);
        state->setActiveBankIndex(chosen_bank);
        return;
    }
    state->setMapBankIndex(active_map, chosen_bank);
    state->setActiveBankIndex(chosen_bank);
}
