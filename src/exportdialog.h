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

#ifndef VCHAR64_EXPORTDIALOG_H_
#define VCHAR64_EXPORTDIALOG_H_

// Export dialog and hexadecimal address spin box for C64 project assets.

#include <cstddef>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QEvent>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QString>

namespace Ui {
class ExportDialog;
} // namespace Ui

class State;

// Hexadecimal 16-bit C64 address spin box displaying 4-digit uppercase hex
// (for example, `$4C00`).
class HexAddressSpinBox : public QSpinBox {
    Q_OBJECT

public:
    explicit HexAddressSpinBox(QWidget* parent = nullptr);

protected:
    [[nodiscard]] QString textFromValue(int value) const override;
};

class ExportDialog : public QDialog {
    Q_OBJECT

public:
    explicit ExportDialog(State* state, QWidget* parent = nullptr);
    ~ExportDialog() override;

protected:
    void changeEvent(QEvent* event) override;

private slots:
    void onBrowseClicked();
    void onFormatChanged();
    void onTileColorsAddressChanged(int value);
    void onCharColorsAddressChanged(int value);

private:
    void accept() override;
    void applyHeaderStyling();
    void updateAddressColumnVisibility(bool adjustDialogSize);
    void updatePreview();
    [[nodiscard]] int selectedFormat() const;
    [[nodiscard]] QString buildBaseFilePath() const;

    Ui::ExportDialog* ui = nullptr;
    QPointer<State> _state; // Non-owning.
    QPushButton* _exportButton = nullptr;
    size_t _kerningPayloadBytes = 0U;
    QComboBox* _asmDialectCombo = nullptr;
    QComboBox* _mapOrderCombo = nullptr;
    QCheckBox* _rleCheck = nullptr;
    QCheckBox* _bundleCheck = nullptr;
    QCheckBox* _entitiesCheck = nullptr;
    QComboBox* _entitySortCombo = nullptr;
    HexAddressSpinBox* _entitiesAddressSpin = nullptr;
};

#endif // VCHAR64_EXPORTDIALOG_H_
