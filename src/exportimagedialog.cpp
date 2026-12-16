/****************************************************************************
Copyright 2024-2026 Ricardo Quesada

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

// Modal PNG image export dialog for tileset and screen-map rendering.
//
// Pre-populates target .png paths via FileUtils::replaceExtension(), invokes
// State::exportPNG() (delegating to headless DocumentImageRenderer), and
// reports Result<void> status or failure diagnostics on MainWindow::statusBar().

#include "exportimagedialog.h"
#include "ui_exportimagedialog.h"

#include <QCheckBox>
#include <QDebug>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QLatin1Char>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QWidget>

#include "core/result.h"
#include "fileutils.h"
#include "mainwindow.h"
#include "preferences.h"
#include "state.h"

namespace {

constexpr qsizetype kMaxListedOverwriteFiles = 6;

// Collects every concrete PNG path that `State::exportPNG()` will write for the active options.
[[nodiscard]] QStringList CollectTargetPngPaths(
    const State& state,
    const QString& base_filename,
    bool export_tileset,
    bool export_map,
    bool export_all_maps)
{
    QStringList targets;
    if (export_tileset) {
        targets.append(State::filenameFixSuffix(base_filename, State::EXPORT_FEATURE_CHARSET));
    }
    if (export_map) {
        const int map_count = state.getMapCount();
        if (!export_all_maps || map_count <= 1) {
            targets.append(State::filenameFixSuffix(base_filename, State::EXPORT_FEATURE_MAP));
        } else {
            for (int map_index = 0; map_index < map_count; ++map_index) {
                targets.append(State::mapFilenameFixSuffix(base_filename, map_index, map_count));
            }
        }
    }
    return targets;
}

} // namespace

ExportImageDialog::ExportImageDialog(State* state, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::ExportImageDialog)
    , _state(state)
{
    ui->setupUi(this);

    const QString last_directory = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Image);

    QString initial_filename = _state->getExportedFilename();
    if (initial_filename.isEmpty()) {
        initial_filename = state->getLoadedFilename();
    }

    if (!initial_filename.isEmpty()) {
        initial_filename = FileUtils::replaceExtension(initial_filename, QStringLiteral("png"));
    } else {
        initial_filename = QDir(last_directory).filePath(QStringLiteral("untitled.png"));
    }

    ui->editFilename->setText(initial_filename);

    ui->widget_mapExportScope->setVisible(_state->getMapCount() > 1);
    connect(ui->editFilename, &QLineEdit::textChanged, this, [this](const QString&) {
        updateButtons();
    });
    connect(ui->checkBox_map, &QCheckBox::toggled, this, [this](bool) {
        updateButtons();
    });
    connect(ui->checkBox_tileset, &QCheckBox::toggled, this, [this](bool) {
        updateButtons();
    });
    updateButtons();
}

ExportImageDialog::~ExportImageDialog()
{
    delete ui;
}

void ExportImageDialog::on_pushBrowse_clicked()
{
    QString png_filter = tr("PNG files (*.png)");

    const QString filename = QFileDialog::getSaveFileName(
        this,
        tr("Select filename"),
        ui->editFilename->text(),
        tr("PNG files (*.png);;Any file (*)"),
        &png_filter,
        QFileDialog::DontConfirmOverwrite);

    if (!filename.isEmpty()) {
        ui->editFilename->setText(filename);
    }
}

void ExportImageDialog::accept()
{
    QString filename = ui->editFilename->text().trimmed();
    if (filename.isEmpty() || QFileInfo(filename).isDir()) {
        QMessageBox::warning(this, tr("Export Failed"), tr("Please enter a valid destination filename."));
        return;
    }
    if (QFileInfo(filename).suffix().isEmpty()) {
        filename += QStringLiteral(".png");
    }

    const bool export_tileset = ui->checkBox_tileset->isChecked();
    const bool export_map = ui->checkBox_map->isChecked();
    const bool export_all_maps = ui->radioButton_exportAllMaps->isChecked();

    const QStringList target_paths = CollectTargetPngPaths(
        *_state, filename, export_tileset, export_map, export_all_maps);
    QStringList existing_names;
    for (const QString& path : target_paths) {
        if (QFileInfo::exists(path)) {
            existing_names.append(QFileInfo(path).fileName());
        }
    }
    if (!existing_names.isEmpty()) {
        QStringList listed = existing_names.mid(0, kMaxListedOverwriteFiles);
        if (existing_names.size() > kMaxListedOverwriteFiles) {
            listed.append(tr("... and %1 more").arg(existing_names.size() - kMaxListedOverwriteFiles));
        }
        const QMessageBox::StandardButton choice = QMessageBox::question(
            this,
            tr("Overwrite Existing Files"),
            tr("The following file(s) already exist and will be overwritten:\n\n%1\n\nContinue?")
                .arg(listed.join(QLatin1Char('\n'))),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (choice != QMessageBox::Yes) {
            return;
        }
    }

    auto* main_window = qobject_cast<MainWindow*>(parent());

    const vchar64::Result<void> result = _state->exportPNG(
        filename,
        export_tileset,
        export_map,
        true,
        export_all_maps);

    if (!result.isOk()) {
        // Keep the dialog open so the user can fix the target path or options and retry.
        qDebug() << "Error saving file:" << filename << result.errorMessage();
        QMessageBox::warning(this, tr("Export Failed"), result.errorMessage());
        return;
    }

    const QFileInfo file_info(filename);
    Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Image, file_info.absolutePath());
    if (main_window != nullptr) {
        main_window->statusBar()->showMessage(tr("File exported to %1").arg(filename), 2000);
    }

    QDialog::accept();
}

void ExportImageDialog::updateButtons()
{
    const bool map_checked = ui->checkBox_map->isChecked();
    const bool tileset_checked = ui->checkBox_tileset->isChecked();
    const bool has_filename = !ui->editFilename->text().trimmed().isEmpty();
    ui->widget_mapExportScope->setEnabled(map_checked);
    ui->buttonBox->button(QDialogButtonBox::Save)->setEnabled(has_filename && (map_checked || tileset_checked));
}
