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

#ifndef VCHAR64_EXTERNALCOMMANDSDIALOG_H_
#define VCHAR64_EXTERNALCOMMANDSDIALOG_H_

// Dialog and configuration for Tiled-style External Build/Run Commands (`F5`).

#include <QDialog>
#include <QString>

class QCheckBox;
class QLineEdit;

// Persisted external command specification (`F5` Build & Run integration).
struct ExternalCommandConfig {
    QString name;
    QString commandLine;
    QString workingDirectory;
    bool saveBeforeRun = true;
    bool exportBeforeRun = true;
};

// Configures the active external command (`%projectfile`, `%projectdir`,
// `%projectname`, `%exportfile`, `%exportdir`, `%clibin`) and displays command
// stdout/stderr output.
class ExternalCommandsDialog : public QDialog {
    Q_OBJECT

public:
    explicit ExternalCommandsDialog(const ExternalCommandConfig& initial, QWidget* parent = nullptr);
    ~ExternalCommandsDialog() override = default;

    [[nodiscard]] ExternalCommandConfig commandConfig() const;

    // Expands `%projectfile`, `%projectdir`, `%projectname`, `%exportfile`,
    // `%exportdir`, and `%clibin` in a single left-to-right scan. When
    // `shellQuote` is true, shell-quotes each expanded value safely for the
    // host command shell.
    [[nodiscard]] static QString expandMacros(
        const QString& commandTemplate,
        const QString& projectFile,
        const QString& exportFile,
        const QString& cliBinary,
        bool shellQuote = false);

private:
    QLineEdit* _nameEdit = nullptr;
    QLineEdit* _commandEdit = nullptr;
    QLineEdit* _workDirEdit = nullptr;
    QCheckBox* _saveBeforeCheck = nullptr;
    QCheckBox* _exportBeforeCheck = nullptr;
};

#endif // VCHAR64_EXTERNALCOMMANDSDIALOG_H_
