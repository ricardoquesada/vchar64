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

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include "preferences.h"
#include "state.h"

namespace {

constexpr int kFirstPrintableAscii = 0x20;
constexpr int kLastPrintableAscii = 0x7E;
constexpr int kPrintableCount = kLastPrintableAscii - kFirstPrintableAscii + 1;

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
    const vchar64::KeyMapPreset presets[] = {
        vchar64::KeyMapPreset::kC64UpperScreen,
        vchar64::KeyMapPreset::kC64LowerScreen,
        vchar64::KeyMapPreset::kPetsciiUnshifted,
        vchar64::KeyMapPreset::kPetsciiShifted,
        vchar64::KeyMapPreset::kAtari8BitInternal,
        vchar64::KeyMapPreset::kAsciiIdentity,
        vchar64::KeyMapPreset::kUserCustom,
    };
    int active_idx = 0;
    for (int i = 0; i < static_cast<int>(std::size(presets)); ++i) {
        _presetCombo->addItem(
            QString::fromLatin1(vchar64::KeyMapPresetDisplayName(presets[i])),
            static_cast<int>(presets[i]));
        if (presets[i] == _config.preset) {
            active_idx = i;
        }
    }
    _presetCombo->setCurrentIndex(active_idx);
    top_row->addWidget(_presetCombo, 1);

    QPushButton* const load_btn = new QPushButton(tr("Load .kmp..."), this);
    QPushButton* const save_btn = new QPushButton(tr("Save .kmp..."), this);
    top_row->addWidget(load_btn);
    top_row->addWidget(save_btn);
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

    connect(_presetCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &KeyMapEditorDialog::onPresetChanged);
    connect(_table, &QTableWidget::cellChanged, this, &KeyMapEditorDialog::onCellChanged);
    connect(load_btn, &QPushButton::clicked, this, &KeyMapEditorDialog::onLoadKmp);
    connect(save_btn, &QPushButton::clicked, this, &KeyMapEditorDialog::onSaveKmp);

    populateTable();
}

void KeyMapEditorDialog::onPresetChanged(int index)
{
    if (_updatingUi || index < 0) {
        return;
    }
    const auto preset = static_cast<vchar64::KeyMapPreset>(_presetCombo->itemData(index).toInt());
    _config.preset = preset;
    if (preset != vchar64::KeyMapPreset::kUserCustom) {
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
    const uint val = raw.toUInt(&ok, base);
    const int ascii = kFirstPrintableAscii + row;
    if (!ok || val > 0xFFU) {
        _updatingUi = true;
        const uint8_t prev = vchar64::MapAsciiWithKeyMap(_config, static_cast<uint8_t>(ascii));
        item->setText(QStringLiteral("$%1").arg(static_cast<int>(prev), 2, 16, QLatin1Char('0')).toUpper());
        _updatingUi = false;
        return;
    }

    if (_config.preset != vchar64::KeyMapPreset::kUserCustom) {
        _config.customTable = vchar64::BuildKeyMapPresetTable(_config.preset);
        _config.preset = vchar64::KeyMapPreset::kUserCustom;
        _updatingUi = true;
        const int custom_idx = _presetCombo->findData(static_cast<int>(vchar64::KeyMapPreset::kUserCustom));
        if (custom_idx >= 0) {
            _presetCombo->setCurrentIndex(custom_idx);
        }
        _updatingUi = false;
    }
    _config.customTable[static_cast<size_t>(ascii)] = static_cast<uint8_t>(val);
    _updatingUi = true;
    item->setText(QStringLiteral("$%1").arg(static_cast<int>(val), 2, 16, QLatin1Char('0')).toUpper());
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
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QMessageBox::warning(this, tr("Load Failed"), file.errorString());
        return;
    }
    vchar64::KeyMapConfig parsed;
    QString err;
    if (!vchar64::ParseKeyMapText(file.readAll(), &parsed, &err)) {
        QMessageBox::warning(this, tr("Invalid Key Map"), err);
        return;
    }
    _config = parsed;
    _updatingUi = true;
    const int idx = _presetCombo->findData(static_cast<int>(_config.preset));
    if (idx >= 0) {
        _presetCombo->setCurrentIndex(idx);
    }
    _updatingUi = false;
    populateTable();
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
    for (int i = 0; i < kPrintableCount; ++i) {
        const int ascii = kFirstPrintableAscii + i;
        const uint8_t code = vchar64::MapAsciiWithKeyMap(_config, static_cast<uint8_t>(ascii));

        QTableWidgetItem* const hex_item = new QTableWidgetItem(
            QStringLiteral("$%1 (%2)").arg(ascii, 2, 16, QLatin1Char('0')).toUpper().arg(ascii));
        hex_item->setFlags(hex_item->flags() & ~Qt::ItemIsEditable);

        QTableWidgetItem* const ch_item = new QTableWidgetItem(QString(QChar::fromLatin1(static_cast<char>(ascii))));
        ch_item->setFlags(ch_item->flags() & ~Qt::ItemIsEditable);
        ch_item->setTextAlignment(Qt::AlignCenter);

        QTableWidgetItem* const map_item = new QTableWidgetItem(
            QStringLiteral("$%1").arg(static_cast<int>(code), 2, 16, QLatin1Char('0')).toUpper());

        _table->setItem(i, 0, hex_item);
        _table->setItem(i, 1, ch_item);
        _table->setItem(i, 2, map_item);
    }
    _updatingUi = false;
}
