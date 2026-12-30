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

#include "keymapeditordialog.h"

#include <array>
#include <cstddef>
#include <cstdint>

#include <QByteArray>
#include <QChar>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDevice>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIODevice>
#include <QLabel>
#include <QLatin1Char>
#include <QLatin1StringView>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QString>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <Qt>
#include <QtGlobal>

#include "core/keymap.h"
#include "preferences.h"
#include "state.h"

namespace {

constexpr int kFirstPrintableAscii = 0x20;
constexpr int kLastPrintableAscii = 0x7E;
constexpr int kPrintableCount = kLastPrintableAscii - kFirstPrintableAscii + 1;
constexpr qint64 kMaxKeyMapFileBytes = 64 * 1024;
constexpr std::array<vchar64::KeyMapPreset, 7> kPresets = {
    vchar64::KeyMapPreset::kC64UpperScreen,
    vchar64::KeyMapPreset::kC64LowerScreen,
    vchar64::KeyMapPreset::kPetsciiUnshifted,
    vchar64::KeyMapPreset::kPetsciiShifted,
    vchar64::KeyMapPreset::kAtari8BitInternal,
    vchar64::KeyMapPreset::kAsciiIdentity,
    vchar64::KeyMapPreset::kUserCustom,
};

} // namespace

KeyMapEditorDialog::KeyMapEditorDialog(const State* state, QWidget* parent)
    : QDialog(parent)
    , _config(state != nullptr ? state->keyMapConfig() : vchar64::KeyMapConfig { })
{
    setWindowTitle(tr("Text Mode Key Map Editor"));
    resize(560, 520);

    QVBoxLayout* const root = new QVBoxLayout(this);

    QHBoxLayout* const top_row = new QHBoxLayout();
    top_row->addWidget(new QLabel(tr("Key Map Preset:"), this));
    _presetCombo = new QComboBox(this);
    int active_index = 0;
    for (size_t preset_index = 0U; preset_index < kPresets.size(); ++preset_index) {
        _presetCombo->addItem(
            QString::fromLatin1(vchar64::KeyMapPresetDisplayName(kPresets[preset_index])),
            static_cast<int>(kPresets[preset_index]));
        if (kPresets[preset_index] == _config.preset) {
            active_index = static_cast<int>(preset_index);
        }
    }
    _presetCombo->setCurrentIndex(active_index);
    top_row->addWidget(_presetCombo, 1);

    QPushButton* const load_button = new QPushButton(tr("Load .kmp..."), this);
    QPushButton* const save_button = new QPushButton(tr("Save .kmp..."), this);
    top_row->addWidget(load_button);
    top_row->addWidget(save_button);
    root->addLayout(top_row);

    _table = new QTableWidget(kPrintableCount, 3, this);
    _table->setHorizontalHeaderLabels({ tr("ASCII"), tr("Char"), tr("Screen Code ($XX or dec)") });
    _table->horizontalHeader()->setStretchLastSection(true);
    _table->verticalHeader()->setVisible(false);
    root->addWidget(_table, 1);

    QDialogButtonBox* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    connect(_presetCombo, &QComboBox::currentIndexChanged, this, &KeyMapEditorDialog::onPresetChanged);
    connect(_table, &QTableWidget::cellChanged, this, &KeyMapEditorDialog::onCellChanged);
    connect(load_button, &QPushButton::clicked, this, &KeyMapEditorDialog::onLoadKmp);
    connect(save_button, &QPushButton::clicked, this, &KeyMapEditorDialog::onSaveKmp);

    populateTable();
}

bool KeyMapEditorDialog::loadKmpFromFile(
    const QString& path,
    QString* error_message,
    bool* is_parse_error)
{
    if (is_parse_error != nullptr) {
        *is_parse_error = false;
    }
    if (path.isEmpty()) {
        if (error_message != nullptr) {
            *error_message = tr("Key map file path is empty.");
        }
        return false;
    }

    const QFileInfo file_info(path);
    if (!file_info.exists() || !file_info.isFile()) {
        if (error_message != nullptr) {
            *error_message = tr("Selected path is not a regular file.");
        }
        return false;
    }
    if (file_info.size() > kMaxKeyMapFileBytes) {
        if (error_message != nullptr) {
            *error_message = tr("Key map file exceeds the maximum supported size of 64 KiB.");
        }
        return false;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error_message != nullptr) {
            *error_message = file.errorString();
        }
        return false;
    }

    const QByteArray payload = file.read(kMaxKeyMapFileBytes + 1);
    const bool read_failed = (file.error() != QFileDevice::NoError);
    const QString read_error = file.errorString();
    file.close();
    if (read_failed) {
        if (error_message != nullptr) {
            *error_message = read_error;
        }
        return false;
    }
    if (payload.size() > kMaxKeyMapFileBytes) {
        if (error_message != nullptr) {
            *error_message = tr("Key map file exceeds the maximum supported size of 64 KiB.");
        }
        return false;
    }

    vchar64::KeyMapConfig parsed;
    QString parse_error;
    if (!vchar64::ParseKeyMapText(payload, &parsed, &parse_error)) {
        if (is_parse_error != nullptr) {
            *is_parse_error = true;
        }
        if (error_message != nullptr) {
            *error_message = parse_error;
        }
        return false;
    }

    _config = parsed;
    _updatingUi = true;
    const int preset_index = _presetCombo->findData(static_cast<int>(_config.preset));
    if (preset_index >= 0) {
        _presetCombo->setCurrentIndex(preset_index);
    }
    _updatingUi = false;
    populateTable();
    return true;
}

void KeyMapEditorDialog::onPresetChanged(int index)
{
    if (_updatingUi || index < 0) {
        return;
    }
    const vchar64::KeyMapPreset preset = static_cast<vchar64::KeyMapPreset>(
        _presetCombo->itemData(index).toInt());
    _config.preset = preset;
    if (preset != vchar64::KeyMapPreset::kUserCustom) {
        _config.customName.clear();
        _config.customTable = vchar64::BuildKeyMapPresetTable(preset);
    }
    populateTable();
}

void KeyMapEditorDialog::onCellChanged(int row, int column)
{
    if (_updatingUi || column != 2 || row < 0 || row >= kPrintableCount) {
        return;
    }
    QTableWidgetItem* const item = _table->item(row, column);
    if (item == nullptr) {
        return;
    }
    QString raw = item->text().trimmed();
    int base = 10;
    if (raw.startsWith(QLatin1Char('$'))) {
        raw = raw.mid(1);
        base = 16;
    } else if (raw.startsWith(QLatin1StringView("0x"), Qt::CaseInsensitive)) {
        raw = raw.mid(2);
        base = 16;
    }
    bool ok = false;
    const uint parsed_code = raw.toUInt(&ok, base);
    const int ascii = kFirstPrintableAscii + row;
    if (!ok || parsed_code > 0xFFU) {
        _updatingUi = true;
        const uint8_t previous_code = vchar64::MapAsciiWithKeyMap(_config, static_cast<uint8_t>(ascii));
        item->setText(QStringLiteral("$%1").arg(static_cast<int>(previous_code), 2, 16, QLatin1Char('0')).toUpper());
        _updatingUi = false;
        return;
    }

    if (_config.preset != vchar64::KeyMapPreset::kUserCustom) {
        _config.customTable = vchar64::BuildKeyMapPresetTable(_config.preset);
        _config.preset = vchar64::KeyMapPreset::kUserCustom;
        _updatingUi = true;
        const int custom_index = _presetCombo->findData(static_cast<int>(vchar64::KeyMapPreset::kUserCustom));
        if (custom_index >= 0) {
            _presetCombo->setCurrentIndex(custom_index);
        }
        _updatingUi = false;
    }
    _config.customTable[static_cast<size_t>(ascii)] = static_cast<uint8_t>(parsed_code);
    _updatingUi = true;
    item->setText(QStringLiteral("$%1").arg(static_cast<int>(parsed_code), 2, 16, QLatin1Char('0')).toUpper());
    _updatingUi = false;
}

void KeyMapEditorDialog::onLoadKmp()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Load Key Map (.kmp)"),
        Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Project),
        tr("Key Map files (*.kmp *.txt);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QString error_message;
    bool is_parse_error = false;
    if (!loadKmpFromFile(path, &error_message, &is_parse_error)) {
        QMessageBox::warning(
            this,
            is_parse_error ? tr("Invalid Key Map") : tr("Load Failed"),
            error_message);
    }
}

void KeyMapEditorDialog::onSaveKmp()
{
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Save Key Map (.kmp)"),
        Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Project),
        tr("Key Map files (*.kmp);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, tr("Save Failed"), file.errorString());
        return;
    }
    const QByteArray bytes = vchar64::FormatKeyMapText(_config);
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        file.cancelWriting();
        QMessageBox::warning(this, tr("Save Failed"), file.errorString());
    }
}

void KeyMapEditorDialog::populateTable()
{
    _updatingUi = true;
    for (int row_index = 0; row_index < kPrintableCount; ++row_index) {
        const int ascii = kFirstPrintableAscii + row_index;
        const uint8_t code = vchar64::MapAsciiWithKeyMap(_config, static_cast<uint8_t>(ascii));

        QTableWidgetItem* const hex_item = new QTableWidgetItem(
            QStringLiteral("$%1 (%2)").arg(ascii, 2, 16, QLatin1Char('0')).toUpper().arg(ascii));
        hex_item->setFlags(hex_item->flags() & ~Qt::ItemIsEditable);

        QTableWidgetItem* const char_item = new QTableWidgetItem(QString(QChar::fromLatin1(static_cast<char>(ascii))));
        char_item->setFlags(char_item->flags() & ~Qt::ItemIsEditable);
        char_item->setTextAlignment(Qt::AlignCenter);

        QTableWidgetItem* const map_item = new QTableWidgetItem(
            QStringLiteral("$%1").arg(static_cast<int>(code), 2, 16, QLatin1Char('0')).toUpper());

        _table->setItem(row_index, 0, hex_item);
        _table->setItem(row_index, 1, char_item);
        _table->setItem(row_index, 2, map_item);
    }
    _updatingUi = false;
}
