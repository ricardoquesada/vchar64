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

#include "externalcommandsdialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QVBoxLayout>

ExternalCommandsDialog::ExternalCommandsDialog(const ExternalCommandConfig& initial, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("External Build / Run Command (F5)"));
    resize(560, 260);

    QVBoxLayout* const root = new QVBoxLayout(this);
    QFormLayout* const form = new QFormLayout();

    _nameEdit = new QLineEdit(initial.name, this);
    _nameEdit->setPlaceholderText(tr("Build & Run in VICE"));

    _commandEdit = new QLineEdit(initial.commandLine, this);
    _commandEdit->setPlaceholderText(QStringLiteral("make run"));

    _workDirEdit = new QLineEdit(initial.workingDirectory, this);
    _workDirEdit->setPlaceholderText(QStringLiteral("%projectdir"));

    _saveBeforeCheck = new QCheckBox(tr("Save project before running"), this);
    _saveBeforeCheck->setChecked(initial.saveBeforeRun);

    _exportBeforeCheck = new QCheckBox(tr("Run quick export before running"), this);
    _exportBeforeCheck->setChecked(initial.exportBeforeRun);

    form->addRow(tr("Label:"), _nameEdit);
    form->addRow(tr("Command:"), _commandEdit);
    form->addRow(tr("Working Dir:"), _workDirEdit);
    form->addRow(QString(), _saveBeforeCheck);
    form->addRow(QString(), _exportBeforeCheck);
    root->addLayout(form);

    QLabel* const help = new QLabel(
        tr("Available macros: %projectfile, %projectdir, %projectname, %exportfile, %exportdir, %clibin"),
        this);
    help->setWordWrap(true);
    root->addWidget(help);

    QDialogButtonBox* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

ExternalCommandConfig ExternalCommandsDialog::commandConfig() const
{
    ExternalCommandConfig cfg;
    cfg.name = _nameEdit->text().trimmed();
    cfg.commandLine = _commandEdit->text().trimmed();
    cfg.workingDirectory = _workDirEdit->text().trimmed();
    cfg.saveBeforeRun = _saveBeforeCheck->isChecked();
    cfg.exportBeforeRun = _exportBeforeCheck->isChecked();
    return cfg;
}

QString ExternalCommandsDialog::expandMacros(
    const QString& command_template,
    const QString& project_file,
    const QString& export_file,
    const QString& cli_binary)
{
    const QFileInfo proj_info(project_file);
    const QFileInfo exp_info(export_file);
    QString expanded = command_template;
    expanded.replace(QStringLiteral("%projectfile"), project_file);
    expanded.replace(QStringLiteral("%projectdir"), proj_info.absolutePath());
    expanded.replace(QStringLiteral("%projectname"), proj_info.completeBaseName());
    expanded.replace(QStringLiteral("%exportfile"), export_file);
    expanded.replace(QStringLiteral("%exportdir"), exp_info.absolutePath());
    expanded.replace(QStringLiteral("%clibin"), cli_binary);
    return expanded;
}
