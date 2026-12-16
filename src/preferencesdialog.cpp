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

// PreferencesDialog implementation managing grid color, startup session, and update settings.

#include "preferencesdialog.h"
#include "ui_preferencesdialog.h"

#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QLocale>
#include <QPixmap>
#include <QPushButton>
#include <QSize>
#include <QString>
#include <QToolButton>

#include "autoupdater.h"
#include "preferences.h"

PreferencesDialog::PreferencesDialog(QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::PreferencesDialog)
{
    ui->setupUi(this);

    connect(ui->toolButtonSelectColor, &QToolButton::clicked, this, &PreferencesDialog::onSelectColor);
    connect(ui->checkBoxSnapZoom, &QCheckBox::toggled, this, &PreferencesDialog::onSnapZoomToPixels);
    connect(ui->pushButtonCheckNow, &QPushButton::clicked, this, &PreferencesDialog::onUpdateNow);
    connect(ui->checkBoxStartupFiles, &QCheckBox::toggled, this, &PreferencesDialog::onStartUpFiles);
    connect(ui->checkBoxAutoCheck, &QCheckBox::toggled, this, &PreferencesDialog::onAutoCheckUpdates);
    AutoUpdater& updater = AutoUpdater::getInstance();
    connect(&updater, &AutoUpdater::updateAvailable, this, &PreferencesDialog::onUpdateAvailable);
    connect(&updater, &AutoUpdater::upToDate, this, &PreferencesDialog::onUpdateUpToDate);
    connect(&updater, &AutoUpdater::checkFailed, this, &PreferencesDialog::onUpdateCheckFailed);
    connect(&updater, &AutoUpdater::updateCheckFinished, this, &PreferencesDialog::onUpdateCheckFinished);

    setGridColor(Preferences::getInstance().getGridColor());
    ui->checkBoxSnapZoom->setChecked(Preferences::getInstance().getSnapZoomToPixels());
    ui->checkBoxStartupFiles->setChecked(Preferences::getInstance().getOpenLastFiles());
    ui->checkBoxAutoCheck->setChecked(Preferences::getInstance().getCheckUpdates());

    if (updater.isInProgress()) {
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

void PreferencesDialog::onSelectColor()
{
    const QColor color = QColorDialog::getColor(
        Preferences::getInstance().getGridColor(),
        this,
        tr("Select Grid Color"));
    if (color.isValid()) {
        setGridColor(color);
    }
}

void PreferencesDialog::onSnapZoomToPixels(bool checked)
{
    Preferences::getInstance().setSnapZoomToPixels(checked);
}

void PreferencesDialog::onStartUpFiles(bool checked)
{
    Preferences::getInstance().setOpenLastFiles(checked);
}

void PreferencesDialog::onAutoCheckUpdates(bool checked)
{
    Preferences::getInstance().setCheckUpdates(checked);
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

void PreferencesDialog::onUpdateAvailable()
{
    ui->pushButtonCheckNow->setEnabled(true);
    _manualCheckPending = false;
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
void PreferencesDialog::setGridColor(const QColor& color)
{
    const QSize icon_size = ui->toolButtonSelectColor->iconSize();
    QPixmap swatch_pixmap(icon_size - QSize(2, 2));
    swatch_pixmap.fill(color);
    ui->toolButtonSelectColor->setIcon(swatch_pixmap);

    Preferences::getInstance().setGridColor(color);
}
