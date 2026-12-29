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

#ifndef VCHAR64_CHARSETBANKSDIALOG_H_
#define VCHAR64_CHARSETBANKSDIALOG_H_

#include <QDialog>
#include <QPointer>
#include <QString>

class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QWidget;
class State;

// Modal manager dialog for inspecting, creating, duplicating, importing,
// renaming, reordering, and deleting shared Charset/Tileset banks without
// reassigning rooms or maps.
class CharsetBanksDialog : public QDialog {
    Q_OBJECT

public:
    explicit CharsetBanksDialog(State* state, QWidget* parent = nullptr);
    ~CharsetBanksDialog() override = default;

    // Prompts for a `.raw`, `.bin`, `.chr`, `.64c`, or `.prg` charset file and
    // imports it as a new bank on `state` (optionally assigning it to
    // `assignToMap` / `assignToRoom`). Returns the created bank index, or -1 if
    // cancelled or failed.
    static int importCharsetAsBank(
        State* state,
        QWidget* parent = nullptr,
        int assignToMap = -1,
        int assignToRoom = -1);

    // Imports `filename` directly as a new Text charset bank on `state`
    // (without opening a file dialog), guaranteeing Bitmap active banks never
    // leak Bitmap mode onto imported 8x8 charsets. Returns the created bank
    // index, or -1 on error.
    static int importCharsetFileAsBank(
        State* state,
        const QString& filename,
        QWidget* parent = nullptr,
        int assignToMap = -1,
        int assignToRoom = -1);

private:
    void rebuildBankList(int selectRow = -1);
    void updateButtonStates();
    void onInspectSelected();
    void onDuplicateSelected();
    void onNewBlank();
    void onImportCharset();
    void onRenameSelected();
    void onMoveUp();
    void onMoveDown();
    void onDeleteSelected();

    QPointer<State> _state;
    QListWidget* _bankList = nullptr;
    QLabel* _summaryLabel = nullptr;
    QComboBox* _newBankModeCombo = nullptr;
    QPushButton* _btnInspect = nullptr;
    QPushButton* _btnDuplicate = nullptr;
    QPushButton* _btnNewBlank = nullptr;
    QPushButton* _btnImport = nullptr;
    QPushButton* _btnRename = nullptr;
    QPushButton* _btnMoveUp = nullptr;
    QPushButton* _btnMoveDown = nullptr;
    QPushButton* _btnDelete = nullptr;
};

#endif // VCHAR64_CHARSETBANKSDIALOG_H_
