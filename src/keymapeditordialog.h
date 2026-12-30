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

#ifndef VCHAR64_KEYMAPEDITORDIALOG_H_
#define VCHAR64_KEYMAPEDITORDIALOG_H_

#include <QComboBox>
#include <QDialog>
#include <QString>
#include <QTableWidget>

#include "core/keymap.h"

class State;

// Configures a project's `vchar64::KeyMapConfig` with 7 built-in Text Mode
// presets, an editable 95-row printable ASCII (`0x20..0x7E`) to screen-code
// table, and `.kmp` text import/export.
class KeyMapEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit KeyMapEditorDialog(const State* state, QWidget* parent = nullptr);
    ~KeyMapEditorDialog() override = default;

    [[nodiscard]] const vchar64::KeyMapConfig& keyMapConfig() const noexcept { return _config; }
    // Loads and parses a `.kmp` file into this dialog with strict regular-file
    // and 64 KiB byte-cap validation. Returns false without modifying `_config`
    // if the file is missing, non-regular, oversized, unreadable, or malformed.
    [[nodiscard]] bool loadKmpFromFile(
        const QString& path,
        QString* errorMessage = nullptr,
        bool* isParseError = nullptr);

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

#endif // VCHAR64_KEYMAPEDITORDIALOG_H_
