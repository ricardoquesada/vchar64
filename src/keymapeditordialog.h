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

/**
 * @file keymapeditordialog.h
 * @brief Dialog for selecting built-in Text Mode key-map presets, editing custom
 *        128-entry ASCII-to-screen-code tables, and importing/exporting `.kmp` files.
 */

#pragma once

#include <QDialog>

#include "core/keymap.h"

class QComboBox;
class QTableWidget;
class State;

/**
 * @brief Configures a project's `vchar64::KeyMapConfig` with 7 presets, editable
 *        ASCII->ScreenCode table, and `.kmp` text import/export.
 */
class KeyMapEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit KeyMapEditorDialog(const State* state, QWidget* parent = nullptr);
    ~KeyMapEditorDialog() override = default;

    [[nodiscard]] const vchar64::KeyMapConfig& keyMapConfig() const noexcept { return _config; }

private slots:
    void onPresetChanged(int index);
    void onCellChanged(int row, int column);
    void onLoadKmp();
    void onSaveKmp();

private:
    void populateTable();

    vchar64::KeyMapConfig _config;
    QComboBox* _presetCombo = nullptr;
    QTableWidget* _table = nullptr;
    bool _updatingUi = false;
};
