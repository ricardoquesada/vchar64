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

#include "importbinarydialog.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDevice>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIODevice>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QObject>
#include <QPushButton>
#include <QSize>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "mainwindow.h"
#include "preferences.h"
#include "state.h"

namespace {

constexpr qint64 kMaxBinaryCharsetBytes = static_cast<qint64>(State::CHAR_BUFFER_SIZE);
constexpr qint64 kMaxBinaryMapBytes = static_cast<qint64>(40) * static_cast<qint64>(State::kMaxMapDim);

// Reads up to `max_bytes` from a regular file on disk into `out_data`, refusing
// directories and bounding allocations against arbitrarily large files. Returns
// true if the file was opened and read.
[[nodiscard]] bool ReadBoundedBinaryFile(
    const QString& path,
    qint64 max_bytes,
    QByteArray& out_data)
{
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    out_data = file.read(max_bytes);
    if (file.error() != QFileDevice::NoError) {
        out_data.clear();
        return false;
    }
    return true;
}

// Appends a labeled file-path input row with a Browse button to `form_layout`,
// wiring click and text-change signals back to `dialog`.
void AddFileRow(
    ImportBinaryDialog* dialog,
    QFormLayout* form_layout,
    const QString& label_text,
    const QString& browse_button_text,
    QLineEdit*& line_edit,
    void (ImportBinaryDialog::*browse_slot)(),
    void (ImportBinaryDialog::*text_changed_slot)())
{
    auto* row_layout = new QHBoxLayout();
    line_edit = new QLineEdit(dialog);
    auto* browse_button = new QPushButton(browse_button_text, dialog);
    row_layout->addWidget(line_edit);
    row_layout->addWidget(browse_button);
    form_layout->addRow(new QLabel(label_text, dialog), row_layout);

    QObject::connect(browse_button, &QPushButton::clicked, dialog, browse_slot);
    QObject::connect(line_edit, &QLineEdit::textChanged, dialog, text_changed_slot);
}

// Prompts the user to pick a file starting in the last used directory and stores
// any non-empty selection in `target_edit`.
void BrowseFileIntoLineEdit(
    QWidget* parent,
    const QString& dialog_title,
    const QString& file_filter,
    QLineEdit* target_edit)
{
    const QString selected_filename = QFileDialog::getOpenFileName(
        parent,
        dialog_title,
        Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Binary),
        file_filter);
    if (!selected_filename.isEmpty()) {
        target_edit->setText(selected_filename);
    }
}

} // namespace

ImportBinaryDialog::ImportBinaryDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Import Binary Files"));

    auto* main_layout = new QVBoxLayout(this);
    auto* form_layout = new QFormLayout();
    const QString browse_text = tr("Browse...");

    AddFileRow(
        this,
        form_layout,
        tr("Charset File:"),
        browse_text,
        _lineEditCharset,
        &ImportBinaryDialog::onBrowseCharset,
        &ImportBinaryDialog::onLineEditsChanged);
    AddFileRow(
        this,
        form_layout,
        tr("Tile Map File:"),
        browse_text,
        _lineEditMap,
        &ImportBinaryDialog::onBrowseMap,
        &ImportBinaryDialog::onLineEditsChanged);
    AddFileRow(
        this,
        form_layout,
        tr("Tile Colors File (Optional):"),
        browse_text,
        _lineEditColors,
        &ImportBinaryDialog::onBrowseColors,
        &ImportBinaryDialog::onLineEditsChanged);

    main_layout->addLayout(form_layout);

    auto* button_box = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        Qt::Horizontal,
        this);
    main_layout->addWidget(button_box);

    _btnImport = button_box->button(QDialogButtonBox::Ok);
    _btnImport->setText(tr("Import"));

    connect(button_box, &QDialogButtonBox::accepted, this, &ImportBinaryDialog::onImport);
    connect(button_box, &QDialogButtonBox::rejected, this, &QDialog::reject);

    updateImportButtonState();
}

ImportBinaryDialog::~ImportBinaryDialog() = default;

void ImportBinaryDialog::onBrowseCharset()
{
    BrowseFileIntoLineEdit(this, tr("Select Charset File"), tr("All files (*)"), _lineEditCharset);
}

void ImportBinaryDialog::onBrowseMap()
{
    BrowseFileIntoLineEdit(this, tr("Select Tile Map File"), tr("All files (*)"), _lineEditMap);
}

void ImportBinaryDialog::onBrowseColors()
{
    BrowseFileIntoLineEdit(this, tr("Select Tile Colors File"), tr("All files (*)"), _lineEditColors);
}

void ImportBinaryDialog::onImport()
{
    const QString charset_path = _lineEditCharset->text().trimmed();
    const QString map_path = _lineEditMap->text().trimmed();
    const QString colors_path = _lineEditColors->text().trimmed();

    QByteArray charset_data;
    if (!ReadBoundedBinaryFile(charset_path, kMaxBinaryCharsetBytes, charset_data)) {
        QMessageBox::critical(this, tr("Error"), tr("Could not open charset file."));
        return;
    }
    if (charset_data.isEmpty()) {
        QMessageBox::critical(this, tr("Error"), tr("Charset file is empty."));
        return;
    }

    QByteArray map_data;
    if (!ReadBoundedBinaryFile(map_path, kMaxBinaryMapBytes, map_data)) {
        QMessageBox::critical(this, tr("Error"), tr("Could not open map file."));
        return;
    }
    if (map_data.isEmpty()) {
        QMessageBox::critical(this, tr("Error"), tr("Map file is empty."));
        return;
    }

    QByteArray colors_data;
    if (!colors_path.isEmpty()) {
        if (!ReadBoundedBinaryFile(colors_path, kMaxBinaryMapBytes, colors_data)) {
            QMessageBox::critical(this, tr("Error"), tr("Could not open colors file."));
            return;
        }
    }

    const QFileInfo file_info(charset_path);
    Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Binary, file_info.absolutePath());

    // Compute ceiling row count so trailing map bytes are preserved and clamp against kMaxMapDim.
    const int rows = std::clamp(
        static_cast<int>((map_data.size() + 39) / 40),
        1,
        State::kMaxMapDim);
    const QSize map_size(40, rows);

    // Keep the loaded path empty because this project merges multiple raw dumps and
    // cannot be reconstructed by reopening the charset file alone during session restore.
    auto state = std::make_unique<State>(QString(), map_size);

    state->resetCharsetBuffer();
    state->setCharsetBytes(
        reinterpret_cast<const uint8_t*>(charset_data.constData()),
        static_cast<size_t>(charset_data.size()));

    const size_t expected_cells = static_cast<size_t>(map_size.width() * map_size.height());
    State::MapBuffer map_cells(expected_cells, uint16_t { 0U });
    const size_t copy_map_bytes = std::min(static_cast<size_t>(map_data.size()), map_cells.size());
    for (size_t i = 0U; i < copy_map_bytes; ++i) {
        map_cells[i] = static_cast<uint8_t>(map_data[static_cast<qsizetype>(i)]);
    }

    // Treat the optional colors file as a `$D800` per-cell color map only when
    // it exceeds the 256-byte tile-color table and covers at least `map_data`;
    // smaller files (such as 256-byte tile-color dumps on 40x5 maps) load as
    // `One Per Tile` colors.
    const bool is_per_char_colors = !colors_data.isEmpty()
        && colors_data.size() >= map_data.size()
        && static_cast<size_t>(colors_data.size()) > static_cast<size_t>(State::kLegacyTileColorsCount);

    if (is_per_char_colors) {
        State::ColorMapBuffer color_cells(expected_cells, State::TILE_COLORS_DEFAULT);
        const size_t copy_color_bytes = std::min(static_cast<size_t>(colors_data.size()), color_cells.size());
        for (size_t i = 0U; i < copy_color_bytes; ++i) {
            color_cells[i] = static_cast<uint8_t>(static_cast<uint8_t>(colors_data[static_cast<qsizetype>(i)]) & 0x0FU);
        }
        static_cast<void>(state->replaceMap(map_size, std::move(map_cells), std::move(color_cells)));
        state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    } else {
        static_cast<void>(state->replaceMap(map_size, std::move(map_cells)));

        State::TileColorsBuffer colors = State::makeDefaultTileColorsBuffer();
        const size_t copy_color_bytes = std::min(
            static_cast<size_t>(colors_data.size()),
            static_cast<size_t>(State::kLegacyTileColorsCount));
        for (size_t i = 0U; i < copy_color_bytes; ++i) {
            colors[i] = static_cast<uint8_t>(static_cast<uint8_t>(colors_data[static_cast<qsizetype>(i)]) & 0x0FU);
        }
        state->setTileColorsDirect(colors.data(), colors.size());
        state->setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_TILE);
    }

    state->setMulticolorModeDirect(false);

    MainWindow::getInstance()->adoptDocument(std::move(state), /*markDirty=*/true);
    accept();
}

void ImportBinaryDialog::onLineEditsChanged()
{
    updateImportButtonState();
}

void ImportBinaryDialog::updateImportButtonState()
{
    const bool can_import = !_lineEditCharset->text().trimmed().isEmpty()
        && !_lineEditMap->text().trimmed().isEmpty();
    _btnImport->setEnabled(can_import);
}
