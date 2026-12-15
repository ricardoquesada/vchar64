/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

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

// Implementation of the VICE .vsf snapshot interactive importer.
//
// Enforces hardware VIC-II alignment (2 KiB charset boundaries up to 0xF800,
// 1 KiB Screen RAM boundaries up to 0xFC00) unless arbitrary offsets are
// explicitly enabled, projects Color RAM nibbles onto referenced character tiles,
// and transfers _previewState ownership via MainWindow::adoptDocument().

#include "importvicedialog.h"
#include "ui_importvicedialog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDebug>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QVBoxLayout>

#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "mainwindow.h"
#include "palette.h"
#include "preferences.h"
#include "state.h"
#include "stateimport.h"

namespace {

constexpr size_t kRamSizeBytes = 64U * 1024U;
constexpr int kMaxCharsetOffset = 0xF800; // 65536 - 2048
constexpr int kMaxScreenRamOffset = 0xFC00; // 65536 - 1024

// Maps the foreground-color combo-box index (0: One Per Char, 1: One Per Tile,
// 2: Global) to its `State::ForegroundColorMode` enumerator.
[[nodiscard]] constexpr State::ForegroundColorMode ForegroundModeForComboIndex(int index) noexcept
{
    switch (index) {
    case 0:
        return State::FOREGROUND_COLOR_PER_CHAR;
    case 1:
        return State::FOREGROUND_COLOR_PER_TILE;
    default:
        return State::FOREGROUND_COLOR_GLOBAL;
    }
}

} // namespace

ImportVICEDialog::ImportVICEDialog(QWidget* parent)
    : QDialog(parent)
    , ui(std::make_unique<Ui::ImportVICEDialog>())
    , _memoryRAM(kRamSizeBytes, 0U)
    , _previewState(std::make_unique<State>())
{
    ui->setupUi(this);

    _previewState->setForegroundColorModeDirect(
        ForegroundModeForComboIndex(ui->comboBoxForegroundColor->currentIndex()));

    syncPreviewAtlas();

    ui->widgetCharset->setParentDialog(this);
    ui->widgetScreenRAM->setParentDialog(this);

    _labelError = new QLabel(this);
    _labelError->setStyleSheet(QStringLiteral("QLabel { color: red; }"));
    _labelError->setWordWrap(true);
    _labelError->setVisible(false);
    ui->horizontalLayout_6->addWidget(_labelError);

    buildAdvancedRipControls();

    const QString last_dir = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    ui->lineEdit->setText(last_dir);
    updateWidgets();

    ui->widgetCharset->update();
    ui->widgetScreenRAM->update();
}

ImportVICEDialog::~ImportVICEDialog() = default;

const QString& ImportVICEDialog::getFilepath() const noexcept
{
    return _filepath;
}

void ImportVICEDialog::setFilepath(const QString& filepath)
{
    if (filepath.isEmpty() || filepath == _filepath) {
        return;
    }

    _filepath = filepath;
    ui->lineEdit->setText(filepath);

    _validVICEFile = validateVICEFile(filepath);
    updateWidgets();
}

bool ImportVICEDialog::validateVICEFile(const QString& filepath)
{
    if (!_previewState) {
        return false;
    }

    const QFileInfo file_info(filepath);
    if (!file_info.exists() || !file_info.isFile()) {
        resetPreviewOnError(tr("Selected path is not a readable VICE snapshot file."));
        return false;
    }

    QFile file(filepath);

    uint16_t charset_address = 0U;
    uint16_t screen_ram_address = 0U;
    _vicRegisters.fill(0U);
    const vchar64::Result<vchar64::ImportReport> parse_result = StateImport::parseVICESnapshot(
        file,
        _memoryRAM.data(),
        &charset_address,
        &screen_ram_address,
        _colorRAM.data(),
        _vicRegisters.data());

    if (!parse_result.isOk()) {
        resetPreviewOnError(parse_result.errorMessage());
        return false;
    }

    if (_labelError != nullptr) {
        _labelError->clear();
        _labelError->setVisible(false);
    }

    _previewState->setPenColorDirect(State::PEN_BACKGROUND, _vicRegisters[0x21U] & 0x0FU);
    _previewState->setPenColorDirect(State::PEN_MULTICOLOR1, _vicRegisters[0x22U] & 0x0FU);
    _previewState->setPenColorDirect(State::PEN_MULTICOLOR2, _vicRegisters[0x23U] & 0x0FU);
    _previewState->setPenColorDirect(State::PEN_BACKGROUND3, _vicRegisters[0x24U] & 0x0FU);
    _vicColorsBackup[0] = static_cast<uint8_t>(_vicRegisters[0x21U] & 0x0FU);
    _vicColorsBackup[1] = static_cast<uint8_t>(_vicRegisters[0x22U] & 0x0FU);
    _vicColorsBackup[2] = static_cast<uint8_t>(_vicRegisters[0x23U] & 0x0FU);
    _vicColorsBackup[3] = static_cast<uint8_t>(_vicRegisters[0x24U] & 0x0FU);

    State::TileColorsBuffer default_colors = State::makeDefaultTileColorsBuffer();
    _previewState->setTileColorsDirect(default_colors.data(), default_colors.size());

    const int next_charset = static_cast<int>(charset_address);
    const int next_screen_ram = static_cast<int>(screen_ram_address);
    {
        const QSignalBlocker charset_blocker(ui->spinBoxCharset);
        const QSignalBlocker screen_ram_blocker(ui->spinBoxScreenRAM);
        ui->spinBoxCharset->setValue(next_charset);
        ui->spinBoxScreenRAM->setValue(next_screen_ram);
    }

    const bool is_ecm = ((_vicRegisters[0x11U] >> 6U) & 0x01U) != 0U;
    const bool is_bmm = ((_vicRegisters[0x11U] >> 5U) & 0x01U) != 0U;
    const bool is_mcm = ((_vicRegisters[0x16U] >> 4U) & 0x01U) != 0U;
    if (is_ecm && is_mcm) {
        qWarning() << "VICE snapshot has both ECM ($D011 bit 6) and MCM ($D016 bit 4) set; defaulting preview to ECM.";
    }
    State::CharacterMode detected_mode = State::CHARACTER_MODE_HIRES;
    if (is_ecm) {
        detected_mode = State::CHARACTER_MODE_EXTENDED_COLOR;
    } else if (is_mcm) {
        detected_mode = State::CHARACTER_MODE_MULTICOLOR;
    }
    {
        const QSignalBlocker mode_blocker(ui->comboBoxCharMode);
        ui->comboBoxCharMode->setCurrentIndex(static_cast<int>(detected_mode));
    }
    if (_pictureRipCheck != nullptr) {
        const QSignalBlocker pic_blocker(_pictureRipCheck);
        _pictureRipCheck->setChecked(is_bmm && !is_ecm);
    }
    if (_spriteModeCombo != nullptr) {
        const QSignalBlocker sm_blocker(_spriteModeCombo);
        const QSignalBlocker sa_blocker(_spriteBankAddrSpin);
        const uint8_t enable_mask = _vicRegisters[0x15U];
        const uint32_t vic_bank_base = static_cast<uint32_t>(next_screen_ram) & 0xC000U;
        if (enable_mask != 0U) {
            _spriteModeCombo->setCurrentIndex(static_cast<int>(ViceSpriteRipMode::kActiveVicSprites));
            for (int hw = 0; hw < 8; ++hw) {
                if ((enable_mask & static_cast<uint8_t>(1U << static_cast<unsigned int>(hw))) != 0U) {
                    const uint8_t ptr = _memoryRAM[(static_cast<uint32_t>(next_screen_ram) + 0x03F8U + static_cast<uint32_t>(hw)) & 0xFFFFU];
                    const uint32_t first_addr = (vic_bank_base + static_cast<uint32_t>(ptr) * 64U) & 0xFFFFU;
                    _spriteBankAddrSpin->setValue(static_cast<int>(first_addr));
                    break;
                }
            }
        } else {
            _spriteModeCombo->setCurrentIndex(static_cast<int>(ViceSpriteRipMode::kNone));
            _spriteBankAddrSpin->setValue(static_cast<int>((vic_bank_base + 0x2000U) & 0xFFFFU));
        }
    }
    _previewState->setCharacterModeDirect(detected_mode);

    _validVICEFile = true;
    rebuildPreviewFromConfig();
    return true;
}

void ImportVICEDialog::applyCharsetAddress(int address)
{
    if (!_previewState || address < 0 || address > kMaxCharsetOffset) {
        return;
    }

    _previewState->setCharsetBytes(
        _memoryRAM.data() + static_cast<size_t>(address),
        State::CHAR_BUFFER_SIZE);
}

void ImportVICEDialog::applyScreenRamAddress(int address)
{
    if (!_previewState || address < 0 || address > kMaxScreenRamOffset) {
        return;
    }

    const uint8_t* screen_base = _memoryRAM.data() + static_cast<size_t>(address);
    State::MapBuffer map_cells(screen_base, screen_base + (40 * 25));
    // Populate both exact `$D800` per-cell colors and reverse-scanned guessed
    // tile colors so switching between `One Per Char` and `One Per Tile` previews
    // updates immediately without re-reading RAM.
    State::ColorMapBuffer color_cells(40 * 25, State::TILE_COLORS_DEFAULT);
    for (size_t offset = 0U; offset < color_cells.size(); ++offset) {
        color_cells[offset] = static_cast<uint8_t>(_colorRAM[offset] & 0x0FU);
    }
    static_cast<void>(_previewState->replaceMap(
        QSize(40, 25),
        std::move(map_cells),
        std::move(color_cells)));

    // Reset tile colors before re-scanning `$D800` so tiles unreferenced at the new
    // Screen RAM offset never retain stale guessed colors from a previous offset.
    const State::TileColorsBuffer default_colors = State::makeDefaultTileColorsBuffer();
    _previewState->setTileColorsDirect(default_colors.data(), default_colors.size());

    const State::MapBuffer& map_buffer = _previewState->map();
    for (int cell_index = 40 * 25 - 1; cell_index >= 0; --cell_index) {
        const size_t offset = static_cast<size_t>(cell_index);
        const uint8_t tile_color = static_cast<uint8_t>(_colorRAM[offset] & 0x0FU);
        const int tile_index = static_cast<int>(map_buffer[offset]);
        _previewState->setTileColorDirect(tile_index, tile_color);
    }
}

void ImportVICEDialog::resetPreviewOnError(const QString& message)
{
    _validVICEFile = false;
    _previewState = std::make_unique<State>();
    _previewState->setForegroundColorModeDirect(
        ForegroundModeForComboIndex(ui->comboBoxForegroundColor->currentIndex()));
    syncPreviewAtlas();
    refreshSpritePreview();
    ui->widgetCharset->update();
    ui->widgetScreenRAM->update();
    if (_labelError != nullptr) {
        _labelError->setText(message);
        _labelError->setVisible(!message.isEmpty());
    }
}

void ImportVICEDialog::updateWidgets()
{
    const std::array<QWidget*, 7> widgets = {
        ui->comboBoxCharMode,
        ui->comboBoxForegroundColor,
        ui->checkBoxDisplayGrid,
        ui->checkBoxInvalidAddresses,
        ui->spinBoxCharset,
        ui->spinBoxScreenRAM,
        ui->pushButtonImport,
    };

    for (QWidget* widget : widgets) {
        widget->setEnabled(_validVICEFile);
    }

    const bool adv_enabled = _validVICEFile;
    if (_stepCombo != nullptr) {
        _stepCombo->setEnabled(adv_enabled);
        _pictureRipCheck->setEnabled(adv_enabled);
        _customColorRamCheck->setEnabled(adv_enabled);
        _colorRamAddrSpin->setEnabled(adv_enabled && _customColorRamCheck->isChecked());
        const bool tile_scan_ok = adv_enabled && !_pictureRipCheck->isChecked();
        _tileTableCheck->setEnabled(tile_scan_ok);
        const bool tile_fields_ok = tile_scan_ok && _tileTableCheck->isChecked();
        _tileTableAddrSpin->setEnabled(tile_fields_ok);
        _tileWidthSpin->setEnabled(tile_fields_ok);
        _tileHeightSpin->setEnabled(tile_fields_ok);
        _tileCountSpin->setEnabled(tile_fields_ok);
        if (_spriteModeCombo != nullptr) {
            const auto sprite_mode = static_cast<ViceSpriteRipMode>(_spriteModeCombo->currentData().toInt());
            const bool is_ram_bank = adv_enabled && (sprite_mode == ViceSpriteRipMode::kRamBank);
            const bool is_active_vic = adv_enabled && (sprite_mode == ViceSpriteRipMode::kActiveVicSprites);
            _spriteModeCombo->setEnabled(adv_enabled);
            _spriteBankAddrSpin->setEnabled(is_ram_bank);
            _spriteCountSpin->setEnabled(is_ram_bank);
            _spriteMulticolorCheck->setEnabled(is_ram_bank);
            _spriteEntitiesCheck->setEnabled(is_active_vic);
        }
        _presetCombo->setEnabled(adv_enabled);
        _loadPresetBtn->setEnabled(adv_enabled && _presetCombo->count() > 0);
        _savePresetBtn->setEnabled(adv_enabled);
        _delPresetBtn->setEnabled(adv_enabled && _presetCombo->count() > 0);
    }
}

void ImportVICEDialog::syncPreviewAtlas()
{
    if (_previewState) {
        _atlasCache.markAllDirty();
        _atlasCache.sync(*_previewState);
    }
}

void ImportVICEDialog::on_pushButtonImport_clicked()
{
    if (_previewState) {
        MainWindow::getInstance()->adoptDocument(std::move(_previewState));
    }

    const QFileInfo file_info(ui->lineEdit->text());
    Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Snapshot, file_info.absolutePath());
    accept();
}

void ImportVICEDialog::on_pushButtonCancel_clicked()
{
    reject();
}

void ImportVICEDialog::on_pushButtonBrowse_clicked()
{
    QString filter = tr("VICE snapshot files (*.vsf)");
    const QString selected_file = QFileDialog::getOpenFileName(
        this,
        tr("Select VICE Snapshot File"),
        ui->lineEdit->text(),
        tr("All files (*);;VICE snapshot files (*.vsf)"),
        &filter);

    setFilepath(selected_file);
}

void ImportVICEDialog::on_lineEdit_editingFinished()
{
    const QString filename = ui->lineEdit->text().trimmed();
    if (filename.isEmpty() || filename == _filepath) {
        return;
    }
    if (_filepath.isEmpty() && QFileInfo(filename).isDir()) {
        return;
    }

    _filepath = filename;
    _validVICEFile = validateVICEFile(filename);
    updateWidgets();
}

void ImportVICEDialog::on_spinBoxCharset_editingFinished()
{
    const int old_value = ui->spinBoxCharset->value();
    int new_value = 0;
    if (_supportInvalidVICAddresses) {
        new_value = std::clamp(old_value, 0, kMaxCharsetOffset);
    } else {
        new_value = std::clamp((old_value / 2048) * 2048, 0, kMaxCharsetOffset);
        if (new_value != old_value) {
            ui->spinBoxCharset->setValue(new_value);
        }
    }

    on_spinBoxCharset_valueChanged(new_value);
}

void ImportVICEDialog::on_spinBoxScreenRAM_editingFinished()
{
    const int old_value = ui->spinBoxScreenRAM->value();
    int new_value = 0;
    if (_supportInvalidVICAddresses) {
        new_value = std::clamp(old_value, 0, kMaxScreenRamOffset);
    } else {
        new_value = std::clamp((old_value / 1024) * 1024, 0, kMaxScreenRamOffset);
        if (new_value != old_value) {
            ui->spinBoxScreenRAM->setValue(new_value);
        }
    }

    on_spinBoxScreenRAM_valueChanged(new_value);
}

void ImportVICEDialog::on_spinBoxCharset_valueChanged(int address)
{
    if (!_previewState || !_validVICEFile || address < 0 || address > 0xFFFF) {
        return;
    }

    rebuildPreviewFromConfig();
}

void ImportVICEDialog::on_spinBoxScreenRAM_valueChanged(int address)
{
    if (!_previewState || !_validVICEFile || address < 0 || address > 0xFFFF) {
        return;
    }

    rebuildPreviewFromConfig();
}

void ImportVICEDialog::on_comboBoxCharMode_currentIndexChanged(int index)
{
    Q_UNUSED(index)
    if (!_previewState || !_validVICEFile) {
        return;
    }

    rebuildPreviewFromConfig();
}

void ImportVICEDialog::on_comboBoxForegroundColor_currentIndexChanged(int index)
{
    if (!_previewState) {
        return;
    }

    const State::ForegroundColorMode prev_mode = _previewState->getForegroundColorMode();
    const State::ForegroundColorMode next_mode = ForegroundModeForComboIndex(index);
    if (prev_mode == next_mode) {
        return;
    }

    _previewState->setForegroundColorModeDirect(next_mode);

    // Only back up or restore the snapshot's VIC background/multicolor registers
    // when crossing between `Global` and a per-color mode (`One Per Char` /
    // `One Per Tile`); switching between the two non-global modes leaves those
    // registers untouched so `_vicColorsBackup` is not overwritten with defaults.
    if (prev_mode != State::FOREGROUND_COLOR_GLOBAL && next_mode == State::FOREGROUND_COLOR_GLOBAL) {
        _vicColorsBackup[0] = static_cast<uint8_t>(_previewState->getGlobalColorForPen(State::PEN_BACKGROUND));
        _vicColorsBackup[1] = static_cast<uint8_t>(_previewState->getGlobalColorForPen(State::PEN_MULTICOLOR1));
        _vicColorsBackup[2] = static_cast<uint8_t>(_previewState->getGlobalColorForPen(State::PEN_MULTICOLOR2));
        _vicColorsBackup[3] = static_cast<uint8_t>(_previewState->getGlobalColorForPen(State::PEN_BACKGROUND3));

        _previewState->setPenColorDirect(State::PEN_BACKGROUND, 1U);
        _previewState->setPenColorDirect(State::PEN_MULTICOLOR1, 5U);
        _previewState->setPenColorDirect(State::PEN_MULTICOLOR2, 7U);
        _previewState->setPenColorDirect(State::PEN_FOREGROUND, 11U);
        _previewState->setPenColorDirect(State::PEN_BACKGROUND3, 6U);
    } else if (prev_mode == State::FOREGROUND_COLOR_GLOBAL && next_mode != State::FOREGROUND_COLOR_GLOBAL) {
        _previewState->setPenColorDirect(State::PEN_BACKGROUND, _vicColorsBackup[0]);
        _previewState->setPenColorDirect(State::PEN_MULTICOLOR1, _vicColorsBackup[1]);
        _previewState->setPenColorDirect(State::PEN_MULTICOLOR2, _vicColorsBackup[2]);
        _previewState->setPenColorDirect(State::PEN_BACKGROUND3, _vicColorsBackup[3]);
    }

    syncPreviewAtlas();
    refreshSpritePreview();
    ui->widgetCharset->update();
    ui->widgetScreenRAM->update();
}

void ImportVICEDialog::on_checkBoxDisplayGrid_toggled(bool checked)
{
    ui->widgetCharset->setDisplayGrid(checked);
    ui->widgetScreenRAM->setDisplayGrid(checked);
}

void ImportVICEDialog::on_checkBoxInvalidAddresses_toggled(bool checked)
{
    if (_supportInvalidVICAddresses == checked) {
        return;
    }

    _supportInvalidVICAddresses = checked;
    ui->spinBoxCharset->setMaximum(_supportInvalidVICAddresses ? 0xFFFF : kMaxCharsetOffset);
    ui->spinBoxScreenRAM->setMaximum(_supportInvalidVICAddresses ? 0xFFFF : kMaxScreenRamOffset);
    if (!_supportInvalidVICAddresses) {
        on_spinBoxCharset_editingFinished();
        on_spinBoxScreenRAM_editingFinished();
    }
}

void ImportVICEDialog::onAdvancedRipChanged()
{
    updateWidgets();
    if (_validVICEFile) {
        rebuildPreviewFromConfig();
    }
}

void ImportVICEDialog::onAddressStepChanged(int index)
{
    if (_stepCombo == nullptr || index < 0) {
        return;
    }
    const int step = _stepCombo->itemData(index).toInt();
    if (step > 0) {
        ui->spinBoxCharset->setSingleStep(step);
        ui->spinBoxScreenRAM->setSingleStep(step);
        if (_spriteBankAddrSpin != nullptr) {
            _spriteBankAddrSpin->setSingleStep(std::min(step, 256));
        }
        if (step < 1024 && !_supportInvalidVICAddresses) {
            ui->checkBoxInvalidAddresses->setChecked(true);
        }
    }
}

void ImportVICEDialog::onLoadRipPreset()
{
    if (_presetCombo == nullptr || _presetCombo->count() == 0) {
        return;
    }
    const QString name = _presetCombo->currentText();
    const QByteArray payload = Preferences::getInstance().getViceRipPreset(name);
    if (payload.isEmpty()) {
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(payload);
    if (!doc.isObject()) {
        return;
    }
    const QJsonObject obj = doc.object();

    const QSignalBlocker b1(ui->spinBoxCharset);
    const QSignalBlocker b2(ui->spinBoxScreenRAM);
    const QSignalBlocker b3(ui->comboBoxCharMode);
    const QSignalBlocker b4(ui->comboBoxForegroundColor);
    const QSignalBlocker b5(_pictureRipCheck);
    const QSignalBlocker b6(_customColorRamCheck);
    const QSignalBlocker b7(_colorRamAddrSpin);
    const QSignalBlocker b8(_tileTableCheck);
    const QSignalBlocker b9(_tileTableAddrSpin);
    const QSignalBlocker b10(_tileWidthSpin);
    const QSignalBlocker b11(_tileHeightSpin);
    const QSignalBlocker b12(_tileCountSpin);
    const QSignalBlocker b13(_spriteModeCombo);
    const QSignalBlocker b14(_spriteBankAddrSpin);
    const QSignalBlocker b15(_spriteCountSpin);
    const QSignalBlocker b16(_spriteMulticolorCheck);
    const QSignalBlocker b17(_spriteEntitiesCheck);

    ui->checkBoxInvalidAddresses->setChecked(true);
    ui->spinBoxCharset->setValue(std::clamp(obj.value(QStringLiteral("charsetAddr")).toInt(0x2000), 0, 0xFFFF));
    ui->spinBoxScreenRAM->setValue(std::clamp(obj.value(QStringLiteral("screenAddr")).toInt(0x0400), 0, 0xFFFF));
    ui->comboBoxCharMode->setCurrentIndex(std::clamp(obj.value(QStringLiteral("charMode")).toInt(0), 0, 2));
    ui->comboBoxForegroundColor->setCurrentIndex(std::clamp(obj.value(QStringLiteral("fgMode")).toInt(0), 0, 2));
    _pictureRipCheck->setChecked(obj.value(QStringLiteral("pictureRip")).toBool(false));
    const int color_addr = obj.value(QStringLiteral("colorAddr")).toInt(-1);
    _customColorRamCheck->setChecked(color_addr >= 0);
    if (color_addr >= 0) {
        _colorRamAddrSpin->setValue(std::clamp(color_addr, 0, 0xFFFF));
    }
    _tileTableCheck->setChecked(obj.value(QStringLiteral("useTileTable")).toBool(false));
    _tileTableAddrSpin->setValue(std::clamp(obj.value(QStringLiteral("tileTableAddr")).toInt(0), 0, 0xFFFF));
    _tileWidthSpin->setValue(std::clamp(obj.value(QStringLiteral("tileW")).toInt(2), 1, 4));
    _tileHeightSpin->setValue(std::clamp(obj.value(QStringLiteral("tileH")).toInt(2), 1, 4));
    _tileCountSpin->setValue(std::clamp(obj.value(QStringLiteral("tileCount")).toInt(64), 1, 256));
    _spriteModeCombo->setCurrentIndex(std::clamp(obj.value(QStringLiteral("spriteMode")).toInt(0), 0, 2));
    _spriteBankAddrSpin->setValue(std::clamp(obj.value(QStringLiteral("spriteBankAddr")).toInt(0x2000), 0, 0xFFFF));
    _spriteCountSpin->setValue(std::clamp(obj.value(QStringLiteral("spriteCount")).toInt(16), 1, 256));
    _spriteMulticolorCheck->setChecked(obj.value(QStringLiteral("spriteMulticolor")).toBool(false));
    _spriteEntitiesCheck->setChecked(obj.value(QStringLiteral("spriteEntities")).toBool(false));

    updateWidgets();
    if (_validVICEFile) {
        rebuildPreviewFromConfig();
    }
}

void ImportVICEDialog::onSaveRipPreset()
{
    bool ok = false;
    const QString name = QInputDialog::getText(
        this,
        tr("Save VICE Rip Preset"),
        tr("Preset name (e.g. game title):"),
        QLineEdit::Normal,
        _presetCombo != nullptr ? _presetCombo->currentText() : QString(),
        &ok)
                             .trimmed();
    if (!ok || name.isEmpty()) {
        return;
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("charsetAddr"), ui->spinBoxCharset->value());
    obj.insert(QStringLiteral("screenAddr"), ui->spinBoxScreenRAM->value());
    obj.insert(QStringLiteral("charMode"), ui->comboBoxCharMode->currentIndex());
    obj.insert(QStringLiteral("fgMode"), ui->comboBoxForegroundColor->currentIndex());
    obj.insert(QStringLiteral("pictureRip"), _pictureRipCheck->isChecked());
    obj.insert(QStringLiteral("colorAddr"), _customColorRamCheck->isChecked() ? _colorRamAddrSpin->value() : -1);
    obj.insert(QStringLiteral("useTileTable"), _tileTableCheck->isChecked());
    obj.insert(QStringLiteral("tileTableAddr"), _tileTableAddrSpin->value());
    obj.insert(QStringLiteral("tileW"), _tileWidthSpin->value());
    obj.insert(QStringLiteral("tileH"), _tileHeightSpin->value());
    obj.insert(QStringLiteral("tileCount"), _tileCountSpin->value());
    obj.insert(QStringLiteral("spriteMode"), _spriteModeCombo->currentData().toInt());
    obj.insert(QStringLiteral("spriteBankAddr"), _spriteBankAddrSpin->value());
    obj.insert(QStringLiteral("spriteCount"), _spriteCountSpin->value());
    obj.insert(QStringLiteral("spriteMulticolor"), _spriteMulticolorCheck->isChecked());
    obj.insert(QStringLiteral("spriteEntities"), _spriteEntitiesCheck->isChecked());

    Preferences::getInstance().saveViceRipPreset(
        name,
        QJsonDocument(obj).toJson(QJsonDocument::Compact));
    refreshPresetCombo();
    const int idx = _presetCombo->findText(name);
    if (idx >= 0) {
        _presetCombo->setCurrentIndex(idx);
    }
    updateWidgets();
}

void ImportVICEDialog::onDeleteRipPreset()
{
    if (_presetCombo == nullptr || _presetCombo->count() == 0) {
        return;
    }
    Preferences::getInstance().deleteViceRipPreset(_presetCombo->currentText());
    refreshPresetCombo();
    updateWidgets();
}

void ImportVICEDialog::buildAdvancedRipControls()
{
    // Row 0: Step increment + Picture Rip Mode + Custom Color RAM
    QGroupBox* const adv_box = new QGroupBox(tr("Advanced Ripper (Byte Step, Picture Rip, Tiles, Sprites && Presets)"), this);
    QGridLayout* const grid = new QGridLayout(adv_box);

    grid->addWidget(new QLabel(tr("Addr Step:"), adv_box), 0, 0);
    _stepCombo = new QComboBox(adv_box);
    _stepCombo->addItem(tr("+2048 ($800)"), 2048);
    _stepCombo->addItem(tr("+256 ($100)"), 256);
    _stepCombo->addItem(tr("+64 ($40)"), 64);
    _stepCombo->addItem(tr("+8 ($08)"), 8);
    _stepCombo->addItem(tr("+1 ($01)"), 1);
    grid->addWidget(_stepCombo, 0, 1);

    _pictureRipCheck = new QCheckBox(tr("Picture Rip Mode (40x25 Bitmap)"), adv_box);
    grid->addWidget(_pictureRipCheck, 0, 2, 1, 2);

    _customColorRamCheck = new QCheckBox(tr("Color RAM @"), adv_box);
    _colorRamAddrSpin = new QSpinBox(adv_box);
    _colorRamAddrSpin->setRange(0, 0xFFFF);
    _colorRamAddrSpin->setDisplayIntegerBase(16);
    _colorRamAddrSpin->setPrefix(QStringLiteral("$"));
    _colorRamAddrSpin->setValue(0xD800);
    grid->addWidget(_customColorRamCheck, 0, 4);
    grid->addWidget(_colorRamAddrSpin, 0, 5);

    // Row 1: Arbitrary Tile Table scanner (1x1..4x4)
    _tileTableCheck = new QCheckBox(tr("Tile Table @"), adv_box);
    _tileTableAddrSpin = new QSpinBox(adv_box);
    _tileTableAddrSpin->setRange(0, 0xFFFF);
    _tileTableAddrSpin->setDisplayIntegerBase(16);
    _tileTableAddrSpin->setPrefix(QStringLiteral("$"));
    _tileTableAddrSpin->setValue(0x3000);
    _tileWidthSpin = new QSpinBox(adv_box);
    _tileWidthSpin->setRange(1, 4);
    _tileWidthSpin->setValue(2);
    _tileWidthSpin->setPrefix(tr("W:"));
    _tileHeightSpin = new QSpinBox(adv_box);
    _tileHeightSpin->setRange(1, 4);
    _tileHeightSpin->setValue(2);
    _tileHeightSpin->setPrefix(tr("H:"));
    _tileCountSpin = new QSpinBox(adv_box);
    _tileCountSpin->setRange(1, 256);
    _tileCountSpin->setValue(64);
    _tileCountSpin->setPrefix(tr("N:"));
    grid->addWidget(_tileTableCheck, 1, 0);
    grid->addWidget(_tileTableAddrSpin, 1, 1);
    grid->addWidget(_tileWidthSpin, 1, 2);
    grid->addWidget(_tileHeightSpin, 1, 3);
    grid->addWidget(_tileCountSpin, 1, 4, 1, 2);

    // Row 2: C64 Hardware Sprite Ripper (Active VIC-II 0-7 or RAM Bank)
    grid->addWidget(new QLabel(tr("Sprites:"), adv_box), 2, 0);
    _spriteModeCombo = new QComboBox(adv_box);
    _spriteModeCombo->addItem(tr("Off"), static_cast<int>(ViceSpriteRipMode::kNone));
    _spriteModeCombo->addItem(tr("Active VIC (0-7)"), static_cast<int>(ViceSpriteRipMode::kActiveVicSprites));
    _spriteModeCombo->addItem(tr("RAM Bank @"), static_cast<int>(ViceSpriteRipMode::kRamBank));
    _spriteBankAddrSpin = new QSpinBox(adv_box);
    _spriteBankAddrSpin->setRange(0, 0xFFFF);
    _spriteBankAddrSpin->setSingleStep(64);
    _spriteBankAddrSpin->setDisplayIntegerBase(16);
    _spriteBankAddrSpin->setPrefix(QStringLiteral("$"));
    _spriteBankAddrSpin->setValue(0x2000);
    _spriteCountSpin = new QSpinBox(adv_box);
    _spriteCountSpin->setRange(1, 256);
    _spriteCountSpin->setValue(16);
    _spriteCountSpin->setPrefix(tr("N:"));
    _spriteMulticolorCheck = new QCheckBox(tr("MC"), adv_box);
    _spriteMulticolorCheck->setToolTip(tr("Decode RAM Bank sprites as 12x21 Multicolor using VIC $D025/$D026"));
    _spriteEntitiesCheck = new QCheckBox(tr("Entities"), adv_box);
    _spriteEntitiesCheck->setToolTip(tr("Place Active VIC sprites on the map as linked entities at their screen positions"));
    grid->addWidget(_spriteModeCombo, 2, 1);
    grid->addWidget(_spriteBankAddrSpin, 2, 2);
    grid->addWidget(_spriteCountSpin, 2, 3);
    grid->addWidget(_spriteMulticolorCheck, 2, 4);
    grid->addWidget(_spriteEntitiesCheck, 2, 5);

    // Row 3: Live Sprite Preview Filmstrip
    _spriteSummaryLabel = new QLabel(tr("Sprites: Off"), adv_box);
    _spritePreviewScroll = new QScrollArea(adv_box);
    _spritePreviewScroll->setFixedHeight(62);
    _spritePreviewScroll->setWidgetResizable(false);
    _spritePreviewScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _spritePreviewScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _spritePreviewLabel = new QLabel(_spritePreviewScroll);
    _spritePreviewLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    _spritePreviewScroll->setWidget(_spritePreviewLabel);
    grid->addWidget(_spriteSummaryLabel, 3, 0, 1, 6);
    grid->addWidget(_spritePreviewScroll, 4, 0, 1, 6);

    // Row 5: Saveable Rip Presets
    grid->addWidget(new QLabel(tr("Preset:"), adv_box), 5, 0);
    _presetCombo = new QComboBox(adv_box);
    _loadPresetBtn = new QPushButton(tr("Load"), adv_box);
    _savePresetBtn = new QPushButton(tr("Save..."), adv_box);
    _delPresetBtn = new QPushButton(tr("Delete"), adv_box);
    grid->addWidget(_presetCombo, 5, 1, 1, 2);
    grid->addWidget(_loadPresetBtn, 5, 3);
    grid->addWidget(_savePresetBtn, 5, 4);
    grid->addWidget(_delPresetBtn, 5, 5);

    if (ui->verticalLayout->count() > 0) {
        ui->verticalLayout->insertWidget(ui->verticalLayout->count() - 1, adv_box);
    } else {
        ui->verticalLayout->addWidget(adv_box);
    }

    connect(_stepCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ImportVICEDialog::onAddressStepChanged);
    connect(_pictureRipCheck, &QCheckBox::toggled, this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_customColorRamCheck, &QCheckBox::toggled, this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_colorRamAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_tileTableCheck, &QCheckBox::toggled, this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_tileTableAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_tileWidthSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_tileHeightSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_tileCountSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_spriteModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_spriteBankAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_spriteCountSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_spriteMulticolorCheck, &QCheckBox::toggled, this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_spriteEntitiesCheck, &QCheckBox::toggled, this, &ImportVICEDialog::onAdvancedRipChanged);
    connect(_loadPresetBtn, &QPushButton::clicked, this, &ImportVICEDialog::onLoadRipPreset);
    connect(_savePresetBtn, &QPushButton::clicked, this, &ImportVICEDialog::onSaveRipPreset);
    connect(_delPresetBtn, &QPushButton::clicked, this, &ImportVICEDialog::onDeleteRipPreset);

    refreshPresetCombo();
}

ViceRipConfig ImportVICEDialog::currentRipConfig() const
{
    ViceRipConfig cfg;
    cfg.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(ui->spinBoxCharset->value(), 0, 0xFFFF));
    cfg.screenRamAddress = static_cast<uint16_t>(std::clamp(ui->spinBoxScreenRAM->value(), 0, 0xFFFF));
    cfg.colorRamAddress = (_customColorRamCheck != nullptr && _customColorRamCheck->isChecked())
        ? _colorRamAddrSpin->value()
        : -1;
    cfg.pictureRipMode = (_pictureRipCheck != nullptr) && _pictureRipCheck->isChecked();
    cfg.useTileTable = !cfg.pictureRipMode && (_tileTableCheck != nullptr) && _tileTableCheck->isChecked();
    if (_tileTableAddrSpin != nullptr) {
        cfg.tileTableAddress = static_cast<uint16_t>(_tileTableAddrSpin->value());
        cfg.tileSize = QSize(_tileWidthSpin->value(), _tileHeightSpin->value());
        cfg.tileCount = _tileCountSpin->value();
    }
    if (_spriteModeCombo != nullptr) {
        cfg.spriteMode = static_cast<ViceSpriteRipMode>(_spriteModeCombo->currentData().toInt());
        cfg.spriteBankAddress = static_cast<uint16_t>(std::clamp(_spriteBankAddrSpin->value(), 0, 0xFFFF));
        cfg.spriteCount = std::clamp(_spriteCountSpin->value(), 1, 256);
        cfg.spriteBankMulticolor = _spriteMulticolorCheck->isChecked();
        cfg.placeActiveSpritesAsEntities = (cfg.spriteMode == ViceSpriteRipMode::kActiveVicSprites)
            && _spriteEntitiesCheck->isChecked();
    }
    const int mode_idx = ui->comboBoxCharMode->currentIndex();
    if (cfg.pictureRipMode) {
        cfg.characterMode = static_cast<uint8_t>(
            (mode_idx == static_cast<int>(State::CHARACTER_MODE_MULTICOLOR))
                ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                : State::CHARACTER_MODE_BITMAP_HIRES);
    } else if (mode_idx == static_cast<int>(State::CHARACTER_MODE_MULTICOLOR)) {
        cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    } else if (mode_idx == static_cast<int>(State::CHARACTER_MODE_EXTENDED_COLOR)) {
        cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
    } else {
        cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
    }
    cfg.foregroundColorMode = static_cast<uint8_t>(
        ForegroundModeForComboIndex(ui->comboBoxForegroundColor->currentIndex()));
    if (cfg.useTileTable) {
        const int tw = std::max(1, cfg.tileSize.width());
        const int th = std::max(1, cfg.tileSize.height());
        cfg.mapSize = QSize(std::max(1, 40 / tw), std::max(1, 25 / th));
    } else {
        cfg.mapSize = QSize(40, 25);
    }
    return cfg;
}

void ImportVICEDialog::rebuildPreviewFromConfig()
{
    if (!_previewState || _memoryRAM.size() < kRamSizeBytes) {
        return;
    }
    const ViceRipConfig cfg = currentRipConfig();
    if (!cfg.pictureRipMode
        && !cfg.useTileTable
        && cfg.colorRamAddress < 0
        && cfg.charsetOrBitmapAddress <= kMaxCharsetOffset
        && cfg.screenRamAddress <= kMaxScreenRamOffset) {
        if (_previewState->isBitmapMode() || _previewState->isArbitraryTileLayout()) {
            static_cast<void>(StateImport::ripFromViceSnapshot(
                *_previewState,
                _memoryRAM.data(),
                _colorRAM.data(),
                _vicRegisters.data(),
                cfg));
        } else {
            _previewState->setCharacterModeDirect(static_cast<State::CharacterMode>(cfg.characterMode));
            _previewState->setForegroundColorModeDirect(static_cast<State::ForegroundColorMode>(cfg.foregroundColorMode));
            applyCharsetAddress(static_cast<int>(cfg.charsetOrBitmapAddress));
            applyScreenRamAddress(static_cast<int>(cfg.screenRamAddress));
            std::vector<vchar64::EntityType> ripped_types;
            vchar64::MapEntityLayer ripped_layer;
            vchar64::SpriteBank ripped_sprites = StateImport::ripSpritesFromViceSnapshot(
                _memoryRAM.data(),
                _vicRegisters.data(),
                cfg,
                cfg.placeActiveSpritesAsEntities ? &ripped_types : nullptr,
                cfg.placeActiveSpritesAsEntities ? &ripped_layer : nullptr);
            _previewState->setSpriteBankDirect(std::move(ripped_sprites));
            if (cfg.placeActiveSpritesAsEntities && !ripped_types.empty()) {
                _previewState->setEntityDataDirect(
                    std::move(ripped_types),
                    std::vector<vchar64::MapEntityLayer> { std::move(ripped_layer) });
            } else {
                _previewState->setEntityDataDirect({ }, { });
            }
        }
    } else {
        static_cast<void>(StateImport::ripFromViceSnapshot(
            *_previewState,
            _memoryRAM.data(),
            _colorRAM.data(),
            _vicRegisters.data(),
            cfg));
    }

    syncPreviewAtlas();
    refreshSpritePreview();
    ui->widgetCharset->update();
    ui->widgetScreenRAM->update();
}

void ImportVICEDialog::refreshSpritePreview()
{
    if (_spritePreviewLabel == nullptr || _spriteSummaryLabel == nullptr || !_previewState) {
        return;
    }

    const ViceRipConfig cfg = currentRipConfig();
    if (!_validVICEFile || cfg.spriteMode == ViceSpriteRipMode::kNone) {
        _spriteSummaryLabel->setText(tr("Sprites: Off (select Active VIC or RAM Bank to preview and import hardware sprites)"));
        _spritePreviewLabel->setPixmap(QPixmap());
        _spritePreviewLabel->setText(QString());
        _spritePreviewLabel->resize(10, 44);
        return;
    }

    const vchar64::SpriteBank& bank = _previewState->spriteBank();
    if (bank.sprites.empty()) {
        _spriteSummaryLabel->setText(
            tr("Sprites: 0 enabled ($D015 = $%1) — switch to RAM Bank @ to browse memory")
                .arg(static_cast<int>(_vicRegisters[0x15U]), 2, 16, QLatin1Char('0')));
        _spritePreviewLabel->setPixmap(QPixmap());
        _spritePreviewLabel->setText(QString());
        _spritePreviewLabel->resize(10, 44);
        return;
    }

    if (cfg.spriteMode == ViceSpriteRipMode::kActiveVicSprites) {
        const size_t ent_count = _previewState->entityLayer().entities.size();
        const QString ent_suffix = cfg.placeActiveSpritesAsEntities
            ? tr(", %1 map entities").arg(ent_count)
            : QString();
        _spriteSummaryLabel->setText(
            tr("Sprites: %1 active VIC ($D015=$%2, $D025=$%3, $D026=$%4%5)")
                .arg(bank.sprites.size())
                .arg(static_cast<int>(_vicRegisters[0x15U]), 2, 16, QLatin1Char('0'))
                .arg(static_cast<int>(bank.multicolor0), 2, 16, QLatin1Char('0'))
                .arg(static_cast<int>(bank.multicolor1), 2, 16, QLatin1Char('0'))
                .arg(ent_suffix));
    } else {
        _spriteSummaryLabel->setText(
            tr("Sprites: %1 RAM blocks @ $%2 (%3, $D025=$%4, $D026=$%5)")
                .arg(bank.sprites.size())
                .arg(static_cast<int>(cfg.spriteBankAddress), 4, 16, QLatin1Char('0'))
                .arg(cfg.spriteBankMulticolor ? tr("Multicolor") : tr("Hi-Res"))
                .arg(static_cast<int>(bank.multicolor0), 2, 16, QLatin1Char('0'))
                .arg(static_cast<int>(bank.multicolor1), 2, 16, QLatin1Char('0')));
    }

    constexpr int kPreviewScale = 2;
    constexpr int kCellW = vchar64::HardwareSprite::kWidthPx * kPreviewScale; // 48
    constexpr int kCellH = vchar64::HardwareSprite::kHeightPx * kPreviewScale; // 42
    constexpr int kPad = 4;
    const size_t shown = std::min<size_t>(bank.sprites.size(), 32U);
    const int strip_w = static_cast<int>(shown) * (kCellW + kPad) + kPad;
    const int strip_h = kCellH + kPad * 2;

    QPixmap strip(strip_w, strip_h);
    const QColor bg_color = Palette::getColor(static_cast<int>(_vicRegisters[0x21U] & 0x0FU));
    strip.fill(bg_color);

    QPainter painter(&strip);
    QFont badge_font = painter.font();
    badge_font.setPixelSize(9);
    badge_font.setBold(true);
    painter.setFont(badge_font);

    for (size_t i = 0U; i < shown; ++i) {
        const int x = kPad + static_cast<int>(i) * (kCellW + kPad);
        const int y = kPad;
        const QImage sprite_img = vchar64::RenderSpriteImage(bank, static_cast<int>(i), true);
        painter.drawImage(QRect(x, y, kCellW, kCellH), sprite_img);
        painter.setPen(QColor(160, 175, 195, 160));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(QRect(x, y, kCellW - 1, kCellH - 1));

        // Crisp small index badge in the top-left corner of each preview slot.
        const QString idx_str = QString::number(static_cast<int>(i));
        const QRect badge_rect(x + 1, y + 1, 16, 11);
        painter.fillRect(badge_rect, QColor(0, 0, 0, 170));
        painter.setPen(QColor(235, 240, 250));
        painter.drawText(badge_rect, Qt::AlignCenter, idx_str);
    }
    painter.end();

    _spritePreviewLabel->setPixmap(strip);
    _spritePreviewLabel->resize(strip.size());
}

void ImportVICEDialog::refreshPresetCombo()
{
    if (_presetCombo == nullptr) {
        return;
    }
    _presetCombo->clear();
    _presetCombo->addItems(Preferences::getInstance().getViceRipPresetNames());
}
