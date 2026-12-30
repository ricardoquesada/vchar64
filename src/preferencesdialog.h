/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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

// Unified Preferences dialog covering General settings (startup, interface,
// updates) and External Build / Run Commands (`F5`).

#include <QColor>
#include <QDialog>
#include <QString>

#include "externalcommand.h"

struct UpdateInfo;

namespace Ui {
class PreferencesDialog;
}

class PreferencesDialog : public QDialog {
    Q_OBJECT

public:
    enum class Tab {
        General = 0,
        ExternalCommand = 1,
    };

    explicit PreferencesDialog(QWidget* parent = nullptr, Tab initialTab = Tab::General);
    ~PreferencesDialog() override;

    void selectTab(Tab tab);
    [[nodiscard]] Tab currentTab() const;

    [[nodiscard]] ExternalCommandConfig externalCommandConfig() const;
    void setExternalCommandConfig(const ExternalCommandConfig& config);

    void accept() override;

private slots:
    void onSelectColor();
    void onUpdateNow();
    void onUpdateAvailable(const UpdateInfo& info);
    void onUpdateUpToDate();
    void onUpdateCheckFailed(const QString& reason);
    void onUpdateCheckFinished();

private:
    void updateGridColorSwatch(const QColor& color);

    Ui::PreferencesDialog* ui = nullptr;
    QColor _selectedGridColor;
    bool _manualCheckPending = false;
};

#endif // VCHAR64_PREFERENCESDIALOG_H_
