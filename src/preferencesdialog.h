/****************************************************************************
Copyright 2016 Ricardo Quesada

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

#ifndef VCHAR64_PREFERENCESDIALOG_H_
#define VCHAR64_PREFERENCESDIALOG_H_

#include <QDialog>

namespace Ui {
class PreferencesDialog;
}

class PreferencesDialog : public QDialog {
    Q_OBJECT

public:
    explicit PreferencesDialog(QWidget* parent = nullptr);
    ~PreferencesDialog() override;

private slots:
    void onSelectColor();
    void onSnapZoomToPixels(bool checked);
    void onStartUpFiles(bool checked);
    void onAutoCheckUpdates(bool checked);
    void onUpdateNow();
    void onUpdateAvailable();
    void onUpdateUpToDate();
    void onUpdateCheckFailed(const QString& reason);
    void onUpdateCheckFinished();

private:
    void setGridColor(const QColor& color);

    Ui::PreferencesDialog* ui;
    bool _manualCheckPending = false;
};

#endif // VCHAR64_PREFERENCESDIALOG_H_
