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

#include "preferencesdialog.h"
#include "ui_preferencesdialog.h"

#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QLineEdit>
#include <QLocale>
#include <QPixmap>
#include <QPushButton>
#include <QSize>
#include <QString>
#include <QTabWidget>
#include <QToolButton>

#include "autoupdater.h"
#include "externalcommand.h"
#include "preferences.h"

PreferencesDialog::PreferencesDialog(QWidget* parent, Tab initial_tab)
    : QDialog(parent)
    , ui(new Ui::PreferencesDialog)
{
    ui->setupUi(this);
    ui->labelLastCheck->setTextFormat(Qt::PlainText);

    connect(ui->toolButtonSelectColor, &QToolButton::clicked, this, &PreferencesDialog::onSelectColor);
    connect(ui->pushButtonCheckNow, &QPushButton::clicked, this, &PreferencesDialog::onUpdateNow);

    AutoUpdater& updater = AutoUpdater::getInstance();
    connect(&updater, &AutoUpdater::updateAvailable, this, &PreferencesDialog::onUpdateAvailable);
    connect(&updater, &AutoUpdater::upToDate, this, &PreferencesDialog::onUpdateUpToDate);
    connect(&updater, &AutoUpdater::checkFailed, this, &PreferencesDialog::onUpdateCheckFailed);
    connect(&updater, &AutoUpdater::updateCheckFinished, this, &PreferencesDialog::onUpdateCheckFinished);

    const Preferences& preferences = Preferences::getInstance();
    _selectedGridColor = preferences.getGridColor();
    updateGridColorSwatch(_selectedGridColor);
    ui->checkBoxSnapZoom->setChecked(preferences.getSnapZoomToPixels());
    ui->checkBoxStartupFiles->setChecked(preferences.getOpenLastFiles());
    ui->checkBoxAutoCheck->setChecked(preferences.getCheckUpdates());

    ExternalCommandConfig external_config;
    external_config.name = preferences.getExternalCommandName();
    external_config.commandLine = preferences.getExternalCommandLine();
    external_config.workingDirectory = preferences.getExternalCommandWorkDir();
    external_config.saveBeforeRun = preferences.getExternalCommandSaveBefore();
    external_config.exportBeforeRun = preferences.getExternalCommandExportBefore();
    setExternalCommandConfig(external_config);

    selectTab(initial_tab);

    if (updater.isInProgress()) {
        _manualCheckPending = true;
        ui->pushButtonCheckNow->setEnabled(false);
        ui->labelLastCheck->setText(tr("Checking for updates..."));
    } else {
        onUpdateCheckFinished();
    }
}

PreferencesDialog::~PreferencesDialog()
{
    delete ui;
}

void PreferencesDialog::selectTab(Tab tab)
{
    const int tab_index = static_cast<int>(tab);
    if (tab_index >= 0 && tab_index < ui->tabWidget->count()) {
        ui->tabWidget->setCurrentIndex(tab_index);
    }
}

PreferencesDialog::Tab PreferencesDialog::currentTab() const
{
    return ui->tabWidget->currentIndex() == static_cast<int>(Tab::ExternalCommand)
        ? Tab::ExternalCommand
        : Tab::General;
}

ExternalCommandConfig PreferencesDialog::externalCommandConfig() const
{
    ExternalCommandConfig config;
    config.name = ui->lineEditExternalName->text().trimmed();
    config.commandLine = ui->lineEditExternalCommand->text().trimmed();
    config.workingDirectory = ui->lineEditExternalWorkDir->text().trimmed();
    config.saveBeforeRun = ui->checkBoxExternalSaveBefore->isChecked();
    config.exportBeforeRun = ui->checkBoxExternalExportBefore->isChecked();
    return config;
}

void PreferencesDialog::setExternalCommandConfig(const ExternalCommandConfig& config)
{
    ui->lineEditExternalName->setText(config.name);
    ui->lineEditExternalCommand->setText(config.commandLine);
    ui->lineEditExternalWorkDir->setText(config.workingDirectory);
    ui->checkBoxExternalSaveBefore->setChecked(config.saveBeforeRun);
    ui->checkBoxExternalExportBefore->setChecked(config.exportBeforeRun);
}

void PreferencesDialog::accept()
{
    Preferences& preferences = Preferences::getInstance();
    preferences.setGridColor(_selectedGridColor);
    preferences.setSnapZoomToPixels(ui->checkBoxSnapZoom->isChecked());
    preferences.setOpenLastFiles(ui->checkBoxStartupFiles->isChecked());
    preferences.setCheckUpdates(ui->checkBoxAutoCheck->isChecked());

    const ExternalCommandConfig external_config = externalCommandConfig();
    preferences.setExternalCommandName(external_config.name);
    preferences.setExternalCommandLine(external_config.commandLine);
    preferences.setExternalCommandWorkDir(external_config.workingDirectory);
    preferences.setExternalCommandSaveBefore(external_config.saveBeforeRun);
    preferences.setExternalCommandExportBefore(external_config.exportBeforeRun);

    QDialog::accept();
}

void PreferencesDialog::onSelectColor()
{
    const QColor color = QColorDialog::getColor(
        _selectedGridColor,
        this,
        tr("Select Grid Color"));
    if (color.isValid()) {
        _selectedGridColor = color;
        updateGridColorSwatch(color);
    }
}

void PreferencesDialog::onUpdateNow()
{
    AutoUpdater& updater = AutoUpdater::getInstance();
    if (updater.isInProgress()) {
        return;
    }

    _manualCheckPending = true;
    ui->pushButtonCheckNow->setEnabled(false);
    ui->labelLastCheck->setText(tr("Checking for updates..."));
    updater.checkUpdate();
}

void PreferencesDialog::onUpdateAvailable(const UpdateInfo& info)
{
    ui->pushButtonCheckNow->setEnabled(true);
    if (_manualCheckPending) {
        ui->labelLastCheck->setText(tr("Update available: v%1").arg(info.version));
    }
}

void PreferencesDialog::onUpdateUpToDate()
{
    ui->pushButtonCheckNow->setEnabled(true);
    if (_manualCheckPending) {
        ui->labelLastCheck->setText(
            tr("You are up to date (v%1).").arg(QCoreApplication::applicationVersion()));
    }
}

void PreferencesDialog::onUpdateCheckFailed(const QString& reason)
{
    ui->pushButtonCheckNow->setEnabled(true);
    if (_manualCheckPending) {
        ui->labelLastCheck->setText(tr("Update check failed: %1").arg(reason));
    }
}

void PreferencesDialog::onUpdateCheckFinished()
{
    ui->pushButtonCheckNow->setEnabled(true);
    if (_manualCheckPending) {
        _manualCheckPending = false;
        return;
    }

    const Preferences& preferences = Preferences::getInstance();
    if (!preferences.hasCheckedForUpdates()) {
        ui->labelLastCheck->setText(tr("Last check: Never"));
        return;
    }

    const QDateTime last_check = preferences.getLastUpdateCheckDate();
    ui->labelLastCheck->setText(
        tr("Last check: %1").arg(QLocale::system().toString(last_check, QLocale::ShortFormat)));
}

// Color swatch icon recipe adapted from http://stackoverflow.com/a/15081186.
void PreferencesDialog::updateGridColorSwatch(const QColor& color)
{
    const QSize icon_size = ui->toolButtonSelectColor->iconSize();
    QPixmap swatch_pixmap(icon_size - QSize(2, 2));
    swatch_pixmap.fill(color);
    ui->toolButtonSelectColor->setIcon(swatch_pixmap);
}
