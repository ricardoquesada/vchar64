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

#ifndef VCHAR64_IMPORTBINARYDIALOG_H_
#define VCHAR64_IMPORTBINARYDIALOG_H_

#include <QDialog>
#include <QLineEdit>
#include <QPushButton>

// Modal dialog for importing raw binary charset, screen-map, and per-tile color
// dumps into a new 40-column document.
class ImportBinaryDialog : public QDialog {
    Q_OBJECT

public:
    explicit ImportBinaryDialog(QWidget* parent = nullptr);
    ~ImportBinaryDialog() override;

private slots:
    void onBrowseCharset();
    void onBrowseMap();
    void onBrowseColors();
    void onImport();
    void onLineEditsChanged();

private:
    void updateImportButtonState();

    QLineEdit* _lineEditCharset = nullptr;
    QLineEdit* _lineEditMap = nullptr;
    QLineEdit* _lineEditColors = nullptr;
    QPushButton* _btnImport = nullptr;
};

#endif // VCHAR64_IMPORTBINARYDIALOG_H_
