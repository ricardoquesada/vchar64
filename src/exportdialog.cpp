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

#include "exportdialog.h"
#include "ui_exportdialog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QBoxLayout>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLatin1Char>
#include <QLayout>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPalette>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "core/asmdialect.h"
#include "core/entitylayer.h"
#include "core/result.h"
#include "fileutils.h"
#include "mainwindow.h"
#include "preferences.h"
#include "state.h"

namespace {

constexpr int kDarkPaletteLightness = 128;
constexpr int kMaxFilenameDisplayPx = 240;
constexpr int kMaxTooltipFileEntries = 16;
constexpr size_t kPrgHeaderBytes = 2U;

// Maps a State::ExportFormat enum value to its canonical filename extension (without leading dot).
[[nodiscard]] QString ExtensionForFormat(int format)
{
    switch (format) {
    case State::EXPORT_FORMAT_ASM:
        return QStringLiteral("s");
    case State::EXPORT_FORMAT_RAW:
        return QStringLiteral("bin");
    case State::EXPORT_FORMAT_PRG:
        return QStringLiteral("prg");
    case State::EXPORT_FORMAT_C:
        return QStringLiteral("c");
    default:
        return QStringLiteral("bin");
    }
}

// Expands a leading "~" or "~/" home shortcut into an absolute directory path.
[[nodiscard]] QString ExpandHomePath(const QString& input_path)
{
    const QString trimmed = input_path.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }
    if (trimmed == QStringLiteral("~")) {
        return QDir::homePath();
    }
    if (trimmed.startsWith(QStringLiteral("~/")) || trimmed.startsWith(QStringLiteral("~\\"))) {
        return QDir::cleanPath(QDir::homePath() + QLatin1Char('/') + trimmed.mid(2));
    }
    return QDir::cleanPath(QDir::fromNativeSeparators(trimmed));
}

// Returns true when `base_name` is non-empty and safe to join as a single filename stem.
[[nodiscard]] bool IsValidBaseName(const QString& base_name)
{
    if (base_name.isEmpty()
        || base_name == QStringLiteral(".")
        || base_name == QStringLiteral("..")) {
        return false;
    }
    return !base_name.contains(QLatin1Char('/')) && !base_name.contains(QLatin1Char('\\'));
}

// Formats an unsigned 16-bit C64 address as uppercase "$XXXX".
[[nodiscard]] QString FormatHexAddress(uint32_t address)
{
    return QStringLiteral("$%1")
        .arg(address, 4, 16, QLatin1Char('0'))
        .toUpper();
}

// Formats an exact byte count with locale digit grouping (e.g. "2,048 B").
[[nodiscard]] QString FormatByteCount(size_t byte_count)
{
    return ExportDialog::tr("%1 B").arg(
        QLocale().toString(static_cast<qulonglong>(byte_count)));
}

// Formats a single-file or multi-map size cell (e.g. "1,000 B" or "3 × 1,000 B").
[[nodiscard]] QString FormatAssetSizeText(size_t payload_bytes, int file_count)
{
    const QString unit_size = FormatByteCount(payload_bytes);
    if (file_count <= 1) {
        return unit_size;
    }
    return QStringLiteral("%1 × %2").arg(file_count).arg(unit_size);
}

// Formats a PRG C64 memory range tooltip for `load_address` and `payload_bytes`,
// warning if the payload extends past $FFFF (or noting variable RLE output size
// when `is_rle_compressed` is true).
[[nodiscard]] QString FormatPrgRangeTooltip(
    uint16_t load_address,
    size_t payload_bytes,
    bool is_rle_compressed = false)
{
    const QString start_hex = FormatHexAddress(load_address);
    const QString payload_text = FormatByteCount(payload_bytes);
    if (payload_bytes == 0U) {
        return ExportDialog::tr("Loads at %1 (2-byte PRG header)").arg(start_hex);
    }

    if (is_rle_compressed) {
        return ExportDialog::tr("Loads at %1 (%2 uncompressed; RLE output size may vary + %3 PRG header)")
            .arg(start_hex, payload_text, FormatByteCount(kPrgHeaderBytes));
    }

    const uint64_t end_address = static_cast<uint64_t>(load_address) + static_cast<uint64_t>(payload_bytes) - 1ULL;
    if (end_address > 0xFFFFULL) {
        return ExportDialog::tr("Loads at %1 (%2 + %3 PRG header — exceeds $FFFF)")
            .arg(start_hex, payload_text, FormatByteCount(kPrgHeaderBytes));
    }

    const QString end_hex = FormatHexAddress(static_cast<uint32_t>(end_address));
    return ExportDialog::tr("Loads at %1–%2 (%3 + %4 PRG header)")
        .arg(start_hex, end_hex, payload_text, FormatByteCount(kPrgHeaderBytes));
}

// Builds a compact range filename such as "game-charset_b0..b2.bin" for
// multi-bank per-bank asset exports.
[[nodiscard]] QString FormatMultiBankDisplayName(
    const QString& base_path,
    State::ExportFeature feature,
    int bank_count)
{
    const QString first_path = FileUtils::appendSuffixBeforeExtension(
        State::filenameFixSuffix(base_path, feature),
        QStringLiteral("_b0"));
    const QFileInfo first_info(first_path);
    const QString last_tag = QStringLiteral("..b%1").arg(bank_count - 1);
    const QString extension = first_info.suffix();
    if (extension.isEmpty()) {
        return first_info.completeBaseName() + last_tag;
    }
    return first_info.completeBaseName()
        + last_tag
        + QLatin1Char('.')
        + extension;
}

// Builds a compact range filename such as "rambo-map01..04.bin" for multi-map exports.
[[nodiscard]] QString FormatMultiMapDisplayName(
    const QString& base_path,
    State::ExportFeature feature,
    int map_count)
{
    const QString first_path = State::mapFilenameFixSuffix(base_path, 0, map_count, feature);
    const QFileInfo first_info(first_path);
    const QString last_index = QStringLiteral("%1").arg(map_count, 2, 10, QLatin1Char('0'));
    const QString extension = first_info.suffix();
    if (extension.isEmpty()) {
        return first_info.completeBaseName() + QStringLiteral("..") + last_index;
    }
    return first_info.completeBaseName()
        + QStringLiteral("..")
        + last_index
        + QLatin1Char('.')
        + extension;
}

// Returns the human-readable name of `mode` for contextual color checkbox tooltips.
[[nodiscard]] QString ForegroundModeDisplayName(State::ForegroundColorMode mode)
{
    switch (mode) {
    case State::FOREGROUND_COLOR_GLOBAL:
        return ExportDialog::tr("Global");
    case State::FOREGROUND_COLOR_PER_TILE:
        return ExportDialog::tr("One Per Tile");
    case State::FOREGROUND_COLOR_PER_CHAR:
        return ExportDialog::tr("One Per Char");
    case State::FOREGROUND_COLOR_PER_CHAR_DEF:
        return ExportDialog::tr("Per Char (Charset)");
    }
    return ExportDialog::tr("Global");
}

// Holds per-asset row widgets and computed preview values updated together in updatePreview().
struct AssetRowPreview {
    QCheckBox* check_box = nullptr;
    QLabel* file_label = nullptr;
    QLabel* size_label = nullptr;
    HexAddressSpinBox* address_spin = nullptr;
    State::ExportFeature feature = State::EXPORT_FEATURE_NONE;
    bool row_visible = true;
    bool per_map_multi_file = false;
    bool per_bank_multi_file = false;
    bool total_bytes_summed = false;
    size_t payload_bytes = 0U;
    size_t max_single_file_bytes = 0U;
    QString extra_address_tooltip;
};

// Summarizes per-bank or per-map byte totals, noting whether every file
// produces the exact same payload size so homogeneous projects keep "N × X B"
// formatting while heterogeneous projects show the exact summed byte total
// across all files and check PRG load ranges against `max_single_file_bytes`.
struct BankByteTotals {
    size_t first_bank_bytes = 0U;
    size_t total_bytes = 0U;
    size_t max_single_file_bytes = 0U;
    bool all_banks_uniform = true;
};

template <typename SizeForBankFn>
[[nodiscard]] BankByteTotals ComputeBankByteTotals(int bank_count, SizeForBankFn&& size_for_bank)
{
    BankByteTotals totals;
    const int safe_banks = std::max(1, bank_count);
    for (int bank_index = 0; bank_index < safe_banks; ++bank_index) {
        const size_t bank_bytes = size_for_bank(bank_index);
        if (bank_index == 0) {
            totals.first_bank_bytes = bank_bytes;
        } else if (bank_bytes != totals.first_bank_bytes) {
            totals.all_banks_uniform = false;
        }
        totals.total_bytes += bank_bytes;
        totals.max_single_file_bytes = std::max(totals.max_single_file_bytes, bank_bytes);
    }
    return totals;
}

// Accumulates total output file count, existing overwrite count, and tooltip lines.
struct OutputSummary {
    int total_files = 0;
    int overwrite_files = 0;
    QStringList tooltip_lines;
};

// Records one concrete output target path in `summary`, incrementing overwrite
// count when the file already exists on disk and appending its leaf filename to
// the summary tooltip up to `kMaxTooltipFileEntries`.
void RecordOutputFile(
    const QString& target_path,
    bool has_valid_destination,
    OutputSummary& summary)
{
    ++summary.total_files;
    const bool exists = has_valid_destination && QFileInfo::exists(target_path);
    if (exists) {
        ++summary.overwrite_files;
    }
    if (summary.tooltip_lines.size() < kMaxTooltipFileEntries) {
        const QString leaf_name = QFileInfo(target_path).fileName();
        summary.tooltip_lines.append(
            exists
                ? ExportDialog::tr("%1 (overwrite)").arg(leaf_name)
                : leaf_name);
    }
}

// Updates one asset row's filename, size, enabled state, PRG range tooltip, and
// appends its concrete target paths into `summary` when selected.
void UpdateAssetRow(
    const AssetRowPreview& row,
    const QString& preview_base_path,
    const QString& actual_base_path,
    bool has_valid_destination,
    bool is_prg,
    bool rle_enabled,
    int map_count,
    bool export_all_maps,
    int bank_count,
    OutputSummary& summary)
{
    const bool is_checked = row.row_visible && row.check_box->isChecked();
    const bool is_multi_map = row.per_map_multi_file && export_all_maps && (map_count > 1);
    const bool is_multi_bank = !is_multi_map && row.per_bank_multi_file && (bank_count > 1);
    const int file_count = is_multi_map ? map_count : (is_multi_bank ? bank_count : 1);
    const bool row_uses_rle = rle_enabled && row.per_map_multi_file;

    const QString display_filename = is_multi_map
        ? FormatMultiMapDisplayName(preview_base_path, row.feature, map_count)
        : (is_multi_bank
                  ? FormatMultiBankDisplayName(preview_base_path, row.feature, bank_count)
                  : QFileInfo(State::filenameFixSuffix(preview_base_path, row.feature)).fileName());
    const QFontMetrics metrics(row.file_label->font());
    row.file_label->setText(metrics.elidedText(display_filename, Qt::ElideMiddle, kMaxFilenameDisplayPx));
    row.file_label->setEnabled(is_checked);

    QString size_text;
    if (row.total_bytes_summed && file_count > 1) {
        size_text = ExportDialog::tr("%1 (%2 files)")
                        .arg(FormatByteCount(row.payload_bytes))
                        .arg(file_count);
    } else {
        size_text = FormatAssetSizeText(row.payload_bytes, file_count);
    }
    if (row_uses_rle) {
        size_text += ExportDialog::tr(" (uncompressed)");
    }
    row.size_label->setText(size_text);
    row.size_label->setEnabled(is_checked);

    const uint16_t load_address = static_cast<uint16_t>(row.address_spin->value());
    const QString prg_tooltip = FormatPrgRangeTooltip(load_address, row.max_single_file_bytes, row_uses_rle);
    if (is_prg) {
        row.size_label->setToolTip(prg_tooltip);
    } else {
        row.size_label->setToolTip(QString());
    }

    row.address_spin->setEnabled(is_prg && is_checked);
    if (!row.extra_address_tooltip.isEmpty()) {
        row.address_spin->setToolTip(prg_tooltip + QLatin1Char('\n') + row.extra_address_tooltip);
    } else {
        row.address_spin->setToolTip(prg_tooltip);
    }

    if (has_valid_destination) {
        if (is_multi_map) {
            const QString first_path = State::mapFilenameFixSuffix(actual_base_path, 0, map_count, row.feature);
            const QString last_path = State::mapFilenameFixSuffix(actual_base_path, map_count - 1, map_count, row.feature);
            row.file_label->setToolTip(
                QDir::toNativeSeparators(first_path)
                + QStringLiteral("\n...\n")
                + QDir::toNativeSeparators(last_path));
        } else if (is_multi_bank) {
            const QString base_feature_path = State::filenameFixSuffix(actual_base_path, row.feature);
            const QString first_path = FileUtils::appendSuffixBeforeExtension(base_feature_path, QStringLiteral("_b0"));
            const QString last_path = FileUtils::appendSuffixBeforeExtension(
                base_feature_path,
                QStringLiteral("_b%1").arg(bank_count - 1));
            row.file_label->setToolTip(
                QDir::toNativeSeparators(first_path)
                + QStringLiteral("\n...\n")
                + QDir::toNativeSeparators(last_path));
        } else {
            row.file_label->setToolTip(
                QDir::toNativeSeparators(State::filenameFixSuffix(actual_base_path, row.feature)));
        }
    } else {
        row.file_label->setToolTip(display_filename);
    }

    if (!is_checked) {
        return;
    }

    const QString effective_base = has_valid_destination ? actual_base_path : preview_base_path;
    if (is_multi_map) {
        for (int map_index = 0; map_index < map_count; ++map_index) {
            RecordOutputFile(
                State::mapFilenameFixSuffix(effective_base, map_index, map_count, row.feature),
                has_valid_destination,
                summary);
        }
    } else if (is_multi_bank) {
        const QString base_feature_path = State::filenameFixSuffix(effective_base, row.feature);
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            RecordOutputFile(
                FileUtils::appendSuffixBeforeExtension(base_feature_path, QStringLiteral("_b%1").arg(bank_index)),
                has_valid_destination,
                summary);
        }
    } else {
        RecordOutputFile(
            State::filenameFixSuffix(effective_base, row.feature),
            has_valid_destination,
            summary);
    }
}

} // namespace

HexAddressSpinBox::HexAddressSpinBox(QWidget* parent)
    : QSpinBox(parent)
{
    setRange(0, 0xFFFF);
    setDisplayIntegerBase(16);
    setPrefix(QStringLiteral("$"));

    QFont fixed_font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (font().pointSizeF() > 0.0) {
        fixed_font.setPointSizeF(font().pointSizeF());
    }
    setFont(fixed_font);
}

QString HexAddressSpinBox::textFromValue(int value) const
{
    const unsigned int clamped = static_cast<unsigned int>(std::clamp(value, 0, 0xFFFF));
    return QStringLiteral("%1").arg(clamped, 4, 16, QLatin1Char('0')).toUpper();
}

ExportDialog::ExportDialog(State* state, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::ExportDialog)
    , _state(state)
{
    ui->setupUi(this);

    _exportButton = ui->buttonBox->addButton(tr("Export"), QDialogButtonBox::AcceptRole);
    _exportButton->setDefault(true);

    _kerningPayloadBytes = _state->exportKerningByteCount();

    // Resolve initial folder and base name from the previous export or loaded project path.
    const QString last_dir = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Export);
    QString initial_path = _state->getExportedFilename();
    if (initial_path.isEmpty()) {
        initial_path = _state->getLoadedFilename();
    }

    QString initial_folder = last_dir;
    QString initial_base_name = QStringLiteral("untitled");
    if (!initial_path.isEmpty()) {
        const QFileInfo initial_info(initial_path);
        const QString parent_dir = initial_info.absolutePath();
        if (!parent_dir.isEmpty()) {
            initial_folder = parent_dir;
        }
        const QString cleaned_stem = State::stripExportSuffix(initial_info.completeBaseName());
        if (!cleaned_stem.isEmpty()) {
            initial_base_name = cleaned_stem;
        }
    }
    if (initial_folder.isEmpty()) {
        initial_folder = QDir::homePath();
    }

    ui->editFolder->setText(FileUtils::getShortNativePath(initial_folder));
    ui->editBaseName->setText(initial_base_name);

    const State::ExportProperties export_properties = _state->getExportProperties();
    const bool has_bitmap_bank = _state->anyBankIsBitmapMode();
    const bool has_kerning = _state->hasFontKerning();
    const bool has_ecm_bank = _state->anyBankIsExtendedColorMode();
    const bool has_multiple_maps = _state->getMapCount() > 1;

    uint16_t initial_features = static_cast<uint16_t>(
        export_properties.features & State::EXPORT_FEATURE_SELECTABLE_MASK);
    if (!has_bitmap_bank) {
        initial_features = static_cast<uint16_t>(initial_features & ~State::EXPORT_FEATURE_SCREEN_COLORS);
    }
    if (!has_kerning) {
        initial_features = static_cast<uint16_t>(initial_features & ~State::EXPORT_FEATURE_KERNING);
    }

    ui->checkBox_charset->setChecked((initial_features & State::EXPORT_FEATURE_CHARSET) != 0U);
    ui->checkBox_map->setChecked((initial_features & State::EXPORT_FEATURE_MAP) != 0U);
    ui->checkBox_tileColors->setChecked((initial_features & State::EXPORT_FEATURE_COLORS) != 0U);
    ui->checkBox_charColors->setChecked((initial_features & State::EXPORT_FEATURE_CHAR_COLORS) != 0U);
    ui->checkBox_tiles->setChecked((initial_features & State::EXPORT_FEATURE_TILES) != 0U);
    ui->checkBox_screenColors->setChecked(
        has_bitmap_bank && ((initial_features & State::EXPORT_FEATURE_SCREEN_COLORS) != 0U));
    ui->checkBox_kerning->setChecked(
        has_kerning && ((initial_features & State::EXPORT_FEATURE_KERNING) != 0U));
    ui->checkBox_charMaterials->setChecked((initial_features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U);
    ui->checkBox_tileTags->setChecked((initial_features & State::EXPORT_FEATURE_TILE_TAGS) != 0U);

    // Contextual tooltips for color planes based on the document's active foreground color mode.
    const State::ForegroundColorMode foreground_mode = _state->getForegroundColorMode();
    const QString active_mode_name = ForegroundModeDisplayName(foreground_mode);
    if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        ui->checkBox_tileColors->setText(tr("Charset Colors"));
        ui->checkBox_tileColors->setToolTip(tr("Per-character foreground colors (active document color mode)"));
    } else if (foreground_mode == State::FOREGROUND_COLOR_PER_TILE) {
        ui->checkBox_tileColors->setToolTip(tr("Per-tile foreground colors (active document color mode)"));
    } else {
        ui->checkBox_tileColors->setToolTip(
            tr("Per-tile foreground colors (document currently uses %1 color mode)").arg(active_mode_name));
    }
    if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR) {
        ui->checkBox_charColors->setToolTip(tr("Per-map cell Color RAM ($D800) values (active document color mode)"));
    } else {
        ui->checkBox_charColors->setToolTip(
            tr("Per-map cell Color RAM ($D800) values (document currently uses %1 color mode)").arg(active_mode_name));
    }
    ui->checkBox_charMaterials->setToolTip(tr("Per-character 4-bit material / collision IDs (0–15)"));
    ui->checkBox_tileTags->setToolTip(tr("Per-tile 8-bit tag bytes (0–255)"));

    // Hide inapplicable rows so every conditional option follows one visibility rule.
    ui->checkBox_screenColors->setVisible(has_bitmap_bank);
    ui->label_screenColorsFile->setVisible(has_bitmap_bank);
    ui->label_screenColorsSize->setVisible(has_bitmap_bank);
    ui->checkBox_kerning->setVisible(has_kerning);
    ui->label_kerningFile->setVisible(has_kerning);
    ui->label_kerningSize->setVisible(has_kerning);

    // Populate Map Cell Width with an explicit resolved Auto hint.
    const QString auto_label = (_state->maxTilesAcrossBanks() > 256)
        ? tr("Auto (16-bit LE)")
        : tr("Auto (8-bit)");
    ui->comboBox_mapWidth->addItem(auto_label, QVariant(static_cast<int>(State::MapExportWidth::kAuto)));
    ui->comboBox_mapWidth->addItem(tr("8-bit"), QVariant(static_cast<int>(State::MapExportWidth::k8Bit)));
    ui->comboBox_mapWidth->addItem(tr("16-bit LE"), QVariant(static_cast<int>(State::MapExportWidth::k16Bit)));
    const int map_width_index = ui->comboBox_mapWidth->findData(
        QVariant(static_cast<int>(export_properties.mapWidth)));
    if (map_width_index >= 0) {
        ui->comboBox_mapWidth->setCurrentIndex(map_width_index);
    }

    const bool export_full_ecm_charset = (export_properties.features & State::EXPORT_FEATURE_ECM_FULL_CHARSET) != 0U;
    ui->widget_ecmCharsetSize->setVisible(has_ecm_bank);
    ui->radioButton_ecm256Chars->setChecked(export_full_ecm_charset);
    ui->radioButton_ecm64Chars->setChecked(!export_full_ecm_charset);

    const bool export_current_map_only = (export_properties.features & State::EXPORT_FEATURE_CURRENT_MAP_ONLY) != 0U;
    ui->widget_mapExportScope->setVisible(has_multiple_maps);
    ui->radioButton_exportCurrentMap->setChecked(export_current_map_only);
    ui->radioButton_exportAllMaps->setChecked(!export_current_map_only);

    // Populate persisted PRG load addresses (Tile Colors and Char Colors share addresses[2]).
    ui->spinBox_charsetAddress->setValue(static_cast<int>(export_properties.addresses[0]));
    ui->spinBox_mapAddress->setValue(static_cast<int>(export_properties.addresses[1]));
    ui->spinBox_attribAddress->setValue(static_cast<int>(export_properties.addresses[2]));
    ui->spinBox_charColorsAddress->setValue(static_cast<int>(export_properties.addresses[2]));
    ui->spinBox_tilesAddress->setValue(static_cast<int>(export_properties.addresses[3]));
    ui->spinBox_screenColorsAddress->setValue(static_cast<int>(export_properties.addresses[4]));
    ui->spinBox_kerningAddress->setValue(static_cast<int>(export_properties.addresses[5]));
    ui->spinBox_charMaterialsAddress->setValue(static_cast<int>(export_properties.addresses[6]));
    ui->spinBox_tileTagsAddress->setValue(static_cast<int>(export_properties.addresses[7]));

    // Must honor the order from State::ExportFormat.
    const int format = std::clamp(static_cast<int>(export_properties.format), 0, 3);
    const std::array<QRadioButton*, 4> format_radios = {
        ui->radioButton_raw,
        ui->radioButton_prg,
        ui->radioButton_asm,
        ui->radioButton_c,
    };
    format_radios[static_cast<size_t>(format)]->setChecked(true);

    // Wire all interactive signals before the initial preview refresh.
    connect(ui->pushBrowse, &QPushButton::clicked, this, &ExportDialog::onBrowseClicked);
    connect(ui->editFolder, &QLineEdit::textChanged, this, &ExportDialog::updatePreview);
    connect(ui->editBaseName, &QLineEdit::textChanged, this, &ExportDialog::updatePreview);

    for (QRadioButton* format_radio : format_radios) {
        connect(format_radio, &QRadioButton::toggled, this, [this](bool checked) {
            if (checked) {
                onFormatChanged();
            }
        });
    }

    const std::array<QCheckBox*, 9> asset_checkboxes = {
        ui->checkBox_charset,
        ui->checkBox_map,
        ui->checkBox_tileColors,
        ui->checkBox_charColors,
        ui->checkBox_tiles,
        ui->checkBox_screenColors,
        ui->checkBox_kerning,
        ui->checkBox_charMaterials,
        ui->checkBox_tileTags,
    };
    for (QCheckBox* check_box : asset_checkboxes) {
        connect(check_box, &QCheckBox::toggled, this, &ExportDialog::updatePreview);
    }

    connect(
        ui->comboBox_mapWidth,
        &QComboBox::currentIndexChanged,
        this,
        &ExportDialog::updatePreview);
    connect(ui->radioButton_exportAllMaps, &QRadioButton::toggled, this, &ExportDialog::updatePreview);
    connect(ui->radioButton_ecm64Chars, &QRadioButton::toggled, this, &ExportDialog::updatePreview);

    connect(
        ui->spinBox_attribAddress,
        &QSpinBox::valueChanged,
        this,
        &ExportDialog::onTileColorsAddressChanged);
    connect(
        ui->spinBox_charColorsAddress,
        &QSpinBox::valueChanged,
        this,
        &ExportDialog::onCharColorsAddressChanged);

    const std::array<QSpinBox*, 7> independent_address_spins = {
        ui->spinBox_charsetAddress,
        ui->spinBox_mapAddress,
        ui->spinBox_tilesAddress,
        ui->spinBox_screenColorsAddress,
        ui->spinBox_kerningAddress,
        ui->spinBox_charMaterialsAddress,
        ui->spinBox_tileTagsAddress,
    };
    for (QSpinBox* spin_box : independent_address_spins) {
        connect(spin_box, &QSpinBox::valueChanged, this, &ExportDialog::updatePreview);
    }

    // Pipeline options: ASM dialect, map layout ordering, RLE, single-file bundle, and entities.
    if (QBoxLayout* const root_layout = qobject_cast<QBoxLayout*>(layout())) {
        const State::ExportProperties& saved = _state->exportProperties();
        QGroupBox* const pipeline_group = new QGroupBox(tr("Dialect, Map Layout & Entities"), this);
        QFormLayout* const pipeline_form = new QFormLayout(pipeline_group);

        _asmDialectCombo = new QComboBox(pipeline_group);
        for (int dialect_index = 0; dialect_index <= static_cast<int>(vchar64::AsmDialect::kDasm); ++dialect_index) {
            const vchar64::AsmDialectSpec& spec = vchar64::GetAsmDialectSpec(static_cast<vchar64::AsmDialect>(dialect_index));
            _asmDialectCombo->addItem(QString::fromLatin1(spec.displayName), dialect_index);
        }
        _asmDialectCombo->setCurrentIndex(static_cast<int>(saved.asmDialect));

        _mapOrderCombo = new QComboBox(pipeline_group);
        _mapOrderCombo->addItem(tr("Row-Major (Standard)"), static_cast<int>(vchar64::MapExportOrder::kRowMajor));
        _mapOrderCombo->addItem(tr("Column-Major (Horizontal Scroller)"), static_cast<int>(vchar64::MapExportOrder::kColumnMajor));
        _mapOrderCombo->addItem(tr("Room-Sliced (Room Grid)"), static_cast<int>(vchar64::MapExportOrder::kRoomSliced));
        _mapOrderCombo->setCurrentIndex(static_cast<int>(saved.mapExportOrder));

        QHBoxLayout* const flags_row = new QHBoxLayout();
        _rleCheck = new QCheckBox(tr("RLE Compress Map/Colors"), pipeline_group);
        _rleCheck->setChecked(saved.rleCompressMap);
        _bundleCheck = new QCheckBox(tr("Single-File Bundle (ASM/C)"), pipeline_group);
        _bundleCheck->setChecked(saved.bundleSingleFile);
        flags_row->addWidget(_rleCheck);
        flags_row->addWidget(_bundleCheck);

        QHBoxLayout* const entities_row = new QHBoxLayout();
        _entitiesCheck = new QCheckBox(tr("Export Entities (-entities)"), pipeline_group);
        _entitiesCheck->setChecked((saved.features & State::EXPORT_FEATURE_ENTITIES) != 0U);
        _entitySortCombo = new QComboBox(pipeline_group);
        _entitySortCombo->addItem(tr("Authoring Order"), static_cast<int>(vchar64::EntitySortOrder::kNone));
        _entitySortCombo->addItem(tr("Sort by X"), static_cast<int>(vchar64::EntitySortOrder::kByX));
        _entitySortCombo->addItem(tr("Sort by Y"), static_cast<int>(vchar64::EntitySortOrder::kByY));
        _entitySortCombo->addItem(tr("Group by Room"), static_cast<int>(vchar64::EntitySortOrder::kByRoom));
        _entitySortCombo->setCurrentIndex(static_cast<int>(saved.entitySortOrder));
        _entitiesAddressSpin = new HexAddressSpinBox(pipeline_group);
        _entitiesAddressSpin->setValue(saved.entitiesAddress);
        entities_row->addWidget(_entitiesCheck);
        entities_row->addWidget(_entitySortCombo);
        entities_row->addWidget(_entitiesAddressSpin);

        pipeline_form->addRow(tr("ASM Dialect:"), _asmDialectCombo);
        pipeline_form->addRow(tr("Map Order:"), _mapOrderCombo);
        pipeline_form->addRow(tr("Options:"), flags_row);
        pipeline_form->addRow(tr("Entities:"), entities_row);

        connect(_rleCheck, &QCheckBox::toggled, this, &ExportDialog::updatePreview);
        connect(_entitiesCheck, &QCheckBox::toggled, this, &ExportDialog::updatePreview);
        connect(_bundleCheck, &QCheckBox::toggled, this, &ExportDialog::updatePreview);

        const int insert_pos = std::max(0, root_layout->count() - 2);
        root_layout->insertWidget(insert_pos, pipeline_group);
    }

    applyHeaderStyling();
    updateAddressColumnVisibility(false);
    updatePreview();

    if (layout() != nullptr) {
        layout()->activate();
    }
    adjustSize();

    // Place initial focus on Base name so users can rename and press Enter immediately.
    ui->editBaseName->setFocus();
    ui->editBaseName->selectAll();
}

ExportDialog::~ExportDialog()
{
    delete ui;
}

void ExportDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event != nullptr && event->type() == QEvent::PaletteChange) {
        applyHeaderStyling();
        updatePreview();
    }
}

void ExportDialog::onBrowseClicked()
{
    QString start_dir = ExpandHomePath(ui->editFolder->text());
    if (start_dir.isEmpty() || !QFileInfo(start_dir).isDir()) {
        start_dir = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Export);
    }
    if (start_dir.isEmpty() || !QFileInfo(start_dir).isDir()) {
        start_dir = QDir::homePath();
    }

    const QString selected_dir = QFileDialog::getExistingDirectory(
        this,
        tr("Select Export Folder"),
        start_dir,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);

    if (!selected_dir.isEmpty()) {
        ui->editFolder->setText(FileUtils::getShortNativePath(selected_dir));
    }
}

void ExportDialog::onFormatChanged()
{
    updateAddressColumnVisibility(true);
    updatePreview();
}

void ExportDialog::onTileColorsAddressChanged(int value)
{
    const QSignalBlocker blocker(ui->spinBox_charColorsAddress);
    ui->spinBox_charColorsAddress->setValue(value);
    updatePreview();
}

void ExportDialog::onCharColorsAddressChanged(int value)
{
    const QSignalBlocker blocker(ui->spinBox_attribAddress);
    ui->spinBox_attribAddress->setValue(value);
    updatePreview();
}

void ExportDialog::accept()
{
    if (_state.isNull()) {
        reject();
        return;
    }
    const QString folder = ExpandHomePath(ui->editFolder->text());
    const QString base_name = ui->editBaseName->text().trimmed();
    if (folder.isEmpty() || !QFileInfo(folder).isDir()) {
        QMessageBox::warning(this, tr("Export Failed"), tr("Destination folder does not exist."));
        return;
    }
    if (!IsValidBaseName(base_name)) {
        QMessageBox::warning(this, tr("Export Failed"), tr("Please enter a valid base name."));
        return;
    }

    const QString target_filename = buildBaseFilePath();
    auto* main_window = qobject_cast<MainWindow*>(parent());

    State::ExportProperties properties = _state->getExportProperties();
    uint16_t feature_mask = State::EXPORT_FEATURE_NONE;
    if (ui->checkBox_charset->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_CHARSET);
    }
    if (ui->checkBox_map->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_MAP);
    }
    if (ui->checkBox_tileColors->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_COLORS);
    }
    if (ui->checkBox_charColors->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_CHAR_COLORS);
    }
    if (ui->checkBox_tiles->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_TILES);
    }
    if (_state->anyBankIsBitmapMode() && ui->checkBox_screenColors->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_SCREEN_COLORS);
    }
    if (_state->hasFontKerning() && ui->checkBox_kerning->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_KERNING);
    }
    if (ui->checkBox_charMaterials->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_CHAR_MATERIALS);
    }
    if (ui->checkBox_tileTags->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_TILE_TAGS);
    }
    if (_entitiesCheck != nullptr && _entitiesCheck->isChecked()) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_ENTITIES);
    }

    properties.mapWidth = static_cast<State::MapExportWidth>(ui->comboBox_mapWidth->currentData().toInt());
    if (_asmDialectCombo != nullptr) {
        properties.asmDialect = static_cast<vchar64::AsmDialect>(_asmDialectCombo->currentData().toInt());
    }
    if (_mapOrderCombo != nullptr) {
        properties.mapExportOrder = static_cast<vchar64::MapExportOrder>(_mapOrderCombo->currentData().toInt());
    }
    if (_rleCheck != nullptr) {
        properties.rleCompressMap = _rleCheck->isChecked();
    }
    if (_bundleCheck != nullptr) {
        properties.bundleSingleFile = _bundleCheck->isChecked();
    }
    if (_entitySortCombo != nullptr) {
        properties.entitySortOrder = static_cast<vchar64::EntitySortOrder>(_entitySortCombo->currentData().toInt());
    }
    if (_entitiesAddressSpin != nullptr) {
        properties.entitiesAddress = static_cast<uint16_t>(_entitiesAddressSpin->value());
    }

    const bool keep_full_ecm_charset = _state->anyBankIsExtendedColorMode()
        ? ui->radioButton_ecm256Chars->isChecked()
        : ((properties.features & State::EXPORT_FEATURE_ECM_FULL_CHARSET) != 0U);
    if (keep_full_ecm_charset) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_ECM_FULL_CHARSET);
    }

    // Preserve any stored EXPORT_FEATURE_CURRENT_MAP_ONLY preference when the
    // scope radio buttons are hidden for a single-map project.
    const bool keep_current_map_only = (_state->getMapCount() > 1)
        ? ui->radioButton_exportCurrentMap->isChecked()
        : ((properties.features & State::EXPORT_FEATURE_CURRENT_MAP_ONLY) != 0U);
    if (keep_current_map_only) {
        feature_mask = static_cast<uint16_t>(feature_mask | State::EXPORT_FEATURE_CURRENT_MAP_ONLY);
    }
    properties.features = feature_mask;

    // Persist edited PRG addresses regardless of active format so changes survive format switches.
    properties.addresses[0] = static_cast<quint16>(ui->spinBox_charsetAddress->value());
    properties.addresses[1] = static_cast<quint16>(ui->spinBox_mapAddress->value());
    properties.addresses[2] = static_cast<quint16>(ui->spinBox_attribAddress->value());
    properties.addresses[3] = static_cast<quint16>(ui->spinBox_tilesAddress->value());
    properties.addresses[4] = static_cast<quint16>(ui->spinBox_screenColorsAddress->value());
    properties.addresses[5] = static_cast<quint16>(ui->spinBox_kerningAddress->value());
    properties.addresses[6] = static_cast<quint16>(ui->spinBox_charMaterialsAddress->value());
    properties.addresses[7] = static_cast<quint16>(ui->spinBox_tileTagsAddress->value());

    vchar64::Result<void> result = vchar64::Result<void>::err(
        vchar64::ErrorCode::InvalidExportFormat,
        tr("No export format selected."));

    const int format = selectedFormat();
    if (format == State::EXPORT_FORMAT_RAW) {
        result = _state->exportRaw(target_filename, properties);
    } else if (format == State::EXPORT_FORMAT_PRG) {
        result = _state->exportPRG(target_filename, properties);
    } else if (format == State::EXPORT_FORMAT_ASM) {
        result = _state->exportAsm(target_filename, properties);
    } else if (format == State::EXPORT_FORMAT_C) {
        result = _state->exportC(target_filename, properties);
    }

    if (!result.isOk()) {
        // Keep the dialog open so the user can correct the path or options and retry.
        QMessageBox::warning(this, tr("Export Failed"), result.errorMessage());
        return;
    }

    const QString absolute_folder = QDir(folder).absolutePath();
    Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Export, absolute_folder);
    if (main_window != nullptr) {
        main_window->statusBar()->showMessage(
            tr("Exported assets to %1").arg(FileUtils::getShortNativePath(absolute_folder)),
            2000);
    }

    QDialog::accept();
}

void ExportDialog::applyHeaderStyling()
{
    QFont header_font = font();
    if (header_font.pointSizeF() > 0.0) {
        header_font.setPointSizeF(std::max(9.0, header_font.pointSizeF() - 1.5));
    }
    header_font.setBold(true);

    QPalette muted_palette = palette();
    muted_palette.setColor(QPalette::WindowText, palette().color(QPalette::PlaceholderText));

    const std::array<QLabel*, 4> headers = {
        ui->labelHeaderAsset,
        ui->labelHeaderFile,
        ui->labelHeaderSize,
        ui->labelHeaderAddress,
    };
    for (QLabel* header : headers) {
        header->setFont(header_font);
        header->setPalette(muted_palette);
    }
}

void ExportDialog::updateAddressColumnVisibility(bool adjust_dialog_size)
{
    if (_state.isNull()) {
        return;
    }
    const bool is_prg = ui->radioButton_prg->isChecked();
    const bool has_bitmap_bank = _state->anyBankIsBitmapMode();
    const bool has_kerning = _state->hasFontKerning();

    ui->labelHeaderAddress->setVisible(is_prg);
    ui->spinBox_charsetAddress->setVisible(is_prg);
    ui->spinBox_mapAddress->setVisible(is_prg);
    ui->spinBox_attribAddress->setVisible(is_prg);
    ui->spinBox_charColorsAddress->setVisible(is_prg);
    ui->spinBox_tilesAddress->setVisible(is_prg);
    ui->spinBox_screenColorsAddress->setVisible(is_prg && has_bitmap_bank);
    ui->spinBox_kerningAddress->setVisible(is_prg && has_kerning);
    ui->spinBox_charMaterialsAddress->setVisible(is_prg);
    ui->spinBox_tileTagsAddress->setVisible(is_prg);
    if (_entitiesAddressSpin != nullptr) {
        _entitiesAddressSpin->setVisible(is_prg);
    }

    if (adjust_dialog_size) {
        if (layout() != nullptr) {
            layout()->activate();
        }
        adjustSize();
    }
}

void ExportDialog::updatePreview()
{
    if (_state.isNull()) {
        if (_exportButton != nullptr) {
            _exportButton->setEnabled(false);
        }
        return;
    }
    const QString resolved_folder = ExpandHomePath(ui->editFolder->text());
    const bool folder_exists = !resolved_folder.isEmpty() && QFileInfo(resolved_folder).isDir();
    ui->editFolder->setToolTip(
        resolved_folder.isEmpty() ? QString() : QDir::toNativeSeparators(resolved_folder));

    const QString base_name = ui->editBaseName->text().trimmed();
    const bool valid_base_name = IsValidBaseName(base_name);
    const bool has_valid_destination = folder_exists && valid_base_name;

    const int format = selectedFormat();
    const bool is_prg = (format == State::EXPORT_FORMAT_PRG);
    const QString extension = ExtensionForFormat(format);
    const QString preview_stem = valid_base_name ? base_name : QStringLiteral("untitled");
    const QString preview_base_path = preview_stem + QLatin1Char('.') + extension;
    const QString actual_base_path = has_valid_destination
        ? QDir(resolved_folder).filePath(base_name + QLatin1Char('.') + extension)
        : QString();

    const bool has_bitmap_bank = _state->anyBankIsBitmapMode();
    const bool has_ecm_bank = _state->anyBankIsExtendedColorMode();
    const bool has_kerning = _state->hasFontKerning();
    const int map_count = _state->getMapCount();
    const bool export_all_maps = (map_count > 1) && ui->radioButton_exportAllMaps->isChecked();
    const bool rle_enabled = (_rleCheck != nullptr) && _rleCheck->isChecked();

    State::ExportProperties preview_properties = _state->getExportProperties();
    if (has_ecm_bank) {
        if (ui->radioButton_ecm256Chars->isChecked()) {
            preview_properties.features = static_cast<uint16_t>(
                preview_properties.features | State::EXPORT_FEATURE_ECM_FULL_CHARSET);
        } else {
            preview_properties.features = static_cast<uint16_t>(
                preview_properties.features & ~State::EXPORT_FEATURE_ECM_FULL_CHARSET);
        }
    }
    const State::MapExportWidth map_width = static_cast<State::MapExportWidth>(ui->comboBox_mapWidth->currentData().toInt());
    const bool use_16bit_map = (map_width == State::MapExportWidth::k16Bit)
        || (map_width == State::MapExportWidth::kAuto && _state->maxTilesAcrossBanks() > 256);
    const size_t map_cell_stride = use_16bit_map ? 2U : 1U;
    const int bank_count = _state->supportsCharsetBanks() ? _state->bankCount() : 1;

    const BankByteTotals charset_totals = ComputeBankByteTotals(
        bank_count,
        [this, &preview_properties](int bank_index) {
            return _state->exportCharsetByteCountForBank(bank_index, preview_properties);
        });
    const BankByteTotals colors_totals = ComputeBankByteTotals(
        bank_count,
        [this](int bank_index) {
            return (_state->foregroundColorModeForBank(bank_index) == State::FOREGROUND_COLOR_PER_CHAR_DEF)
                ? static_cast<size_t>(_state->activeCharCountForBank(bank_index))
                : _state->exportTileColorsByteCountForBank(bank_index);
        });
    const BankByteTotals tiles_totals = ComputeBankByteTotals(
        bank_count,
        [this](int bank_index) {
            return _state->exportTilesByteCountForBank(bank_index);
        });
    const BankByteTotals char_materials_totals = ComputeBankByteTotals(
        bank_count,
        [this](int bank_index) {
            return static_cast<size_t>(_state->activeCharCountForBank(bank_index));
        });
    const BankByteTotals tile_tags_totals = ComputeBankByteTotals(
        bank_count,
        [this](int bank_index) {
            return static_cast<size_t>(_state->maxTilesForBank(bank_index));
        });

    const size_t active_map_bytes = _state->map().size() * map_cell_stride;
    const size_t active_char_colors_bytes = _state->colorMap().size();
    const BankByteTotals map_totals = export_all_maps
        ? ComputeBankByteTotals(
              map_count,
              [this, map_cell_stride](int map_index) {
                  return _state->mapAt(map_index).size() * map_cell_stride;
              })
        : BankByteTotals { active_map_bytes, active_map_bytes, active_map_bytes, true };
    const BankByteTotals char_colors_totals = export_all_maps
        ? ComputeBankByteTotals(
              map_count,
              [this](int map_index) {
                  return _state->colorMapAt(map_index).size();
              })
        : BankByteTotals { active_char_colors_bytes, active_char_colors_bytes, active_char_colors_bytes, true };

    bool any_bitmap_per_char_map = false;
    bool multi_bank_has_rle_screen_plane = false;
    size_t multi_bank_screen_color_bytes = 0U;
    size_t multi_bank_screen_color_max_bytes = 0U;
    std::vector<QString> multi_bank_screen_color_paths;
    if (has_bitmap_bank && bank_count > 1) {
        const QString effective_base = has_valid_destination ? actual_base_path : preview_base_path;
        const QString base_screen_path = State::filenameFixSuffix(effective_base, State::EXPORT_FEATURE_SCREEN_COLORS);
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            if (!_state->isBitmapModeForBank(bank_index)) {
                continue;
            }
            const State::ForegroundColorMode bank_foreground_mode = _state->foregroundColorModeForBank(bank_index);
            if (bank_foreground_mode == State::FOREGROUND_COLOR_PER_CHAR) {
                continue;
            }
            const size_t bank_screen_bytes = (bank_foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF)
                ? static_cast<size_t>(_state->activeCharCountForBank(bank_index))
                : _state->exportTileColorsByteCountForBank(bank_index);
            multi_bank_screen_color_bytes += bank_screen_bytes;
            multi_bank_screen_color_max_bytes = std::max(multi_bank_screen_color_max_bytes, bank_screen_bytes);
            multi_bank_screen_color_paths.push_back(
                FileUtils::appendSuffixBeforeExtension(
                    base_screen_path,
                    QStringLiteral("_b%1").arg(bank_index)));
        }
        // Scan all project maps for `any_bitmap_per_char_map` so viewing a Text
        // map in "Current Map Only" mode never disables the "All Maps" toggle
        // when another map is Bitmap `PER_CHAR`, while accumulating byte/file
        // totals strictly for `[first_map, last_map]`.
        const int first_map = export_all_maps ? 0 : _state->getMapIndex();
        const int last_map = export_all_maps ? (map_count - 1) : _state->getMapIndex();
        for (int map_index = 0; map_index < map_count; ++map_index) {
            if (!_state->isBitmapModeForMap(map_index)
                || _state->foregroundColorModeForMap(map_index) != State::FOREGROUND_COLOR_PER_CHAR) {
                continue;
            }
            if (const State::ScreenColorMapBuffer* const plane = _state->screenColorMapAt(map_index)) {
                any_bitmap_per_char_map = true;
                if (map_index >= first_map && map_index <= last_map) {
                    const size_t map_screen_bytes = plane->size();
                    multi_bank_screen_color_bytes += map_screen_bytes;
                    multi_bank_screen_color_max_bytes = std::max(multi_bank_screen_color_max_bytes, map_screen_bytes);
                    multi_bank_has_rle_screen_plane = true;
                    multi_bank_screen_color_paths.push_back(
                        export_all_maps
                            ? State::mapFilenameFixSuffix(effective_base, map_index, map_count, State::EXPORT_FEATURE_SCREEN_COLORS)
                            : base_screen_path);
                }
            }
        }
    }

    const bool single_bank_screen_colors_per_map = (bank_count == 1)
        && has_bitmap_bank
        && (_state->foregroundColorModeForBank(0) == State::FOREGROUND_COLOR_PER_CHAR)
        && _state->hasAnyScreenColorMap();
    const bool screen_colors_per_map = (bank_count > 1)
        ? any_bitmap_per_char_map
        : single_bank_screen_colors_per_map;
    const size_t single_bank_active_screen_bytes = _state->exportScreenColorsByteCount();
    const BankByteTotals single_bank_screen_totals = (single_bank_screen_colors_per_map && export_all_maps)
        ? ComputeBankByteTotals(
              map_count,
              [this](int map_index) {
                  const State::ScreenColorMapBuffer* const plane = _state->screenColorMapAt(map_index);
                  return (plane != nullptr) ? plane->size() : 0U;
              })
        : BankByteTotals {
              single_bank_active_screen_bytes,
              single_bank_active_screen_bytes,
              single_bank_active_screen_bytes,
              true,
          };

    const QString shared_color_note = tr("Shared with Tile Colors / Char Colors in .vchar64proj");
    const std::array<AssetRowPreview, 9> rows = { {
        {
            ui->checkBox_charset,
            ui->label_charsetFile,
            ui->label_charsetSize,
            ui->spinBox_charsetAddress,
            State::EXPORT_FEATURE_CHARSET,
            true,
            false,
            true,
            !charset_totals.all_banks_uniform,
            charset_totals.all_banks_uniform ? charset_totals.first_bank_bytes : charset_totals.total_bytes,
            charset_totals.max_single_file_bytes,
            QString(),
        },
        {
            ui->checkBox_map,
            ui->label_mapFile,
            ui->label_mapSize,
            ui->spinBox_mapAddress,
            State::EXPORT_FEATURE_MAP,
            true,
            true,
            false,
            !map_totals.all_banks_uniform,
            map_totals.all_banks_uniform ? map_totals.first_bank_bytes : map_totals.total_bytes,
            map_totals.max_single_file_bytes,
            QString(),
        },
        {
            ui->checkBox_tileColors,
            ui->label_tileColorsFile,
            ui->label_tileColorsSize,
            ui->spinBox_attribAddress,
            State::EXPORT_FEATURE_COLORS,
            true,
            false,
            true,
            !colors_totals.all_banks_uniform,
            colors_totals.all_banks_uniform ? colors_totals.first_bank_bytes : colors_totals.total_bytes,
            colors_totals.max_single_file_bytes,
            shared_color_note,
        },
        {
            ui->checkBox_charColors,
            ui->label_charColorsFile,
            ui->label_charColorsSize,
            ui->spinBox_charColorsAddress,
            State::EXPORT_FEATURE_CHAR_COLORS,
            true,
            true,
            false,
            !char_colors_totals.all_banks_uniform,
            char_colors_totals.all_banks_uniform ? char_colors_totals.first_bank_bytes : char_colors_totals.total_bytes,
            char_colors_totals.max_single_file_bytes,
            shared_color_note,
        },
        {
            ui->checkBox_tiles,
            ui->label_tilesFile,
            ui->label_tilesSize,
            ui->spinBox_tilesAddress,
            State::EXPORT_FEATURE_TILES,
            true,
            false,
            true,
            !tiles_totals.all_banks_uniform,
            tiles_totals.all_banks_uniform ? tiles_totals.first_bank_bytes : tiles_totals.total_bytes,
            tiles_totals.max_single_file_bytes,
            QString(),
        },
        {
            ui->checkBox_screenColors,
            ui->label_screenColorsFile,
            ui->label_screenColorsSize,
            ui->spinBox_screenColorsAddress,
            State::EXPORT_FEATURE_SCREEN_COLORS,
            has_bitmap_bank && (bank_count == 1),
            single_bank_screen_colors_per_map,
            false,
            !single_bank_screen_totals.all_banks_uniform,
            single_bank_screen_totals.all_banks_uniform
                ? single_bank_screen_totals.first_bank_bytes
                : single_bank_screen_totals.total_bytes,
            single_bank_screen_totals.max_single_file_bytes,
            QString(),
        },
        {
            ui->checkBox_kerning,
            ui->label_kerningFile,
            ui->label_kerningSize,
            ui->spinBox_kerningAddress,
            State::EXPORT_FEATURE_KERNING,
            has_kerning,
            false,
            false,
            false,
            _kerningPayloadBytes,
            _kerningPayloadBytes,
            QString(),
        },
        {
            ui->checkBox_charMaterials,
            ui->label_charMaterialsFile,
            ui->label_charMaterialsSize,
            ui->spinBox_charMaterialsAddress,
            State::EXPORT_FEATURE_CHAR_MATERIALS,
            true,
            false,
            true,
            !char_materials_totals.all_banks_uniform,
            char_materials_totals.all_banks_uniform ? char_materials_totals.first_bank_bytes : char_materials_totals.total_bytes,
            char_materials_totals.max_single_file_bytes,
            QString(),
        },
        {
            ui->checkBox_tileTags,
            ui->label_tileTagsFile,
            ui->label_tileTagsSize,
            ui->spinBox_tileTagsAddress,
            State::EXPORT_FEATURE_TILE_TAGS,
            true,
            false,
            true,
            !tile_tags_totals.all_banks_uniform,
            tile_tags_totals.all_banks_uniform ? tile_tags_totals.first_bank_bytes : tile_tags_totals.total_bytes,
            tile_tags_totals.max_single_file_bytes,
            QString(),
        },
    } };

    OutputSummary summary;
    for (const AssetRowPreview& row : rows) {
        if (!row.row_visible) {
            continue;
        }
        UpdateAssetRow(
            row,
            preview_base_path,
            actual_base_path,
            has_valid_destination,
            is_prg,
            rle_enabled,
            map_count,
            export_all_maps,
            bank_count,
            summary);
    }

    if (has_bitmap_bank && bank_count > 1) {
        const bool is_checked = ui->checkBox_screenColors->isChecked();
        const int screen_color_file_count = static_cast<int>(multi_bank_screen_color_paths.size());
        const bool multi_bank_screen_rle = rle_enabled && multi_bank_has_rle_screen_plane;
        const QString display_name = (screen_color_file_count == 1)
            ? QFileInfo(multi_bank_screen_color_paths.front()).fileName()
            : ((screen_color_file_count > 1)
                      ? tr("%1 (+%2)").arg(QFileInfo(multi_bank_screen_color_paths.front()).fileName()).arg(screen_color_file_count - 1)
                      : QFileInfo(State::filenameFixSuffix(preview_base_path, State::EXPORT_FEATURE_SCREEN_COLORS)).fileName());
        const QFontMetrics metrics(ui->label_screenColorsFile->font());
        ui->label_screenColorsFile->setText(metrics.elidedText(display_name, Qt::ElideMiddle, kMaxFilenameDisplayPx));
        ui->label_screenColorsFile->setEnabled(is_checked);
        if (has_valid_destination && !multi_bank_screen_color_paths.empty()) {
            if (screen_color_file_count == 1) {
                ui->label_screenColorsFile->setToolTip(
                    QDir::toNativeSeparators(multi_bank_screen_color_paths.front()));
            } else {
                ui->label_screenColorsFile->setToolTip(
                    QDir::toNativeSeparators(multi_bank_screen_color_paths.front())
                    + QStringLiteral("\n...\n")
                    + QDir::toNativeSeparators(multi_bank_screen_color_paths.back()));
            }
        } else {
            ui->label_screenColorsFile->setToolTip(display_name);
        }

        QString screen_size_text = (screen_color_file_count > 1)
            ? tr("%1 (%2 files)").arg(FormatByteCount(multi_bank_screen_color_bytes)).arg(screen_color_file_count)
            : FormatByteCount(multi_bank_screen_color_bytes);
        if (multi_bank_screen_rle) {
            screen_size_text += tr(" (uncompressed)");
        }
        ui->label_screenColorsSize->setText(screen_size_text);
        ui->label_screenColorsSize->setEnabled(is_checked);

        const uint16_t screen_load_address = static_cast<uint16_t>(ui->spinBox_screenColorsAddress->value());
        const QString screen_prg_tooltip = FormatPrgRangeTooltip(
            screen_load_address,
            multi_bank_screen_color_max_bytes,
            multi_bank_screen_rle);
        ui->label_screenColorsSize->setToolTip(is_prg ? screen_prg_tooltip : QString());
        ui->spinBox_screenColorsAddress->setToolTip(screen_prg_tooltip);
        ui->spinBox_screenColorsAddress->setEnabled(is_prg && is_checked);
        if (is_checked) {
            for (const QString& target_path : multi_bank_screen_color_paths) {
                RecordOutputFile(target_path, has_valid_destination, summary);
            }
        }
    }

    const bool entities_checked = (_entitiesCheck != nullptr) && _entitiesCheck->isChecked();
    ui->widget_mapWidth->setEnabled(ui->checkBox_map->isChecked());
    ui->widget_mapExportScope->setEnabled(
        ui->checkBox_map->isChecked()
        || ui->checkBox_charColors->isChecked()
        || (screen_colors_per_map && ui->checkBox_screenColors->isChecked())
        || entities_checked);
    ui->widget_ecmCharsetSize->setEnabled(ui->checkBox_charset->isChecked());

    const bool supports_bundle = (format == State::EXPORT_FORMAT_ASM || format == State::EXPORT_FORMAT_C);
    if (_asmDialectCombo != nullptr) {
        _asmDialectCombo->setEnabled(format == State::EXPORT_FORMAT_ASM);
    }
    if (_bundleCheck != nullptr) {
        _bundleCheck->setEnabled(supports_bundle);
    }
    if (_entitiesAddressSpin != nullptr && _entitiesCheck != nullptr) {
        _entitiesAddressSpin->setEnabled(is_prg && entities_checked);
        _entitySortCombo->setEnabled(entities_checked);
    }

    const bool is_bundled = (_bundleCheck != nullptr) && _bundleCheck->isChecked() && supports_bundle;
    if (is_bundled) {
        const bool any_asset_selected = (summary.total_files > 0) || entities_checked;
        summary = OutputSummary { };
        if (any_asset_selected) {
            const QString effective_bundle_path = has_valid_destination ? actual_base_path : preview_base_path;
            RecordOutputFile(effective_bundle_path, has_valid_destination, summary);
        }
    } else {
        const QString effective_base = has_valid_destination ? actual_base_path : preview_base_path;
        if (ui->checkBox_map->isChecked()
            && bank_count > 1
            && supports_bundle) {
            const QString base_map_path = State::filenameFixSuffix(effective_base, State::EXPORT_FEATURE_MAP);
            if (_state->hasNonDefaultMapBanks()) {
                RecordOutputFile(
                    FileUtils::appendSuffixBeforeExtension(base_map_path, QStringLiteral("_banks")),
                    has_valid_destination,
                    summary);
            }
            if (_state->hasHeterogeneousBankModes()) {
                RecordOutputFile(
                    FileUtils::appendSuffixBeforeExtension(base_map_path, QStringLiteral("_bank_modes")),
                    has_valid_destination,
                    summary);
            }
        }
        if (entities_checked) {
            if (export_all_maps) {
                for (int map_index = 0; map_index < map_count; ++map_index) {
                    RecordOutputFile(
                        State::mapFilenameFixSuffix(effective_base, map_index, map_count, State::EXPORT_FEATURE_ENTITIES),
                        has_valid_destination,
                        summary);
                }
            } else {
                RecordOutputFile(
                    State::filenameFixSuffix(effective_base, State::EXPORT_FEATURE_ENTITIES),
                    has_valid_destination,
                    summary);
            }
        }
    }

    const bool is_dark = palette().color(QPalette::Window).lightness() < kDarkPaletteLightness;
    const QColor error_color = is_dark ? QColor(QStringLiteral("#f87171")) : QColor(QStringLiteral("#b91c1c"));
    const QColor warning_color = is_dark ? QColor(QStringLiteral("#f59e0b")) : QColor(QStringLiteral("#b45309"));
    const QColor muted_color = palette().color(QPalette::PlaceholderText);

    QPalette summary_palette = palette();
    bool can_export = false;
    if (!folder_exists) {
        summary_palette.setColor(QPalette::WindowText, error_color);
        ui->labelSummary->setText(tr("Destination folder does not exist."));
        ui->labelSummary->setToolTip(QString());
    } else if (!valid_base_name) {
        summary_palette.setColor(QPalette::WindowText, error_color);
        ui->labelSummary->setText(tr("Enter a valid base name without path separators."));
        ui->labelSummary->setToolTip(QString());
    } else if (summary.total_files == 0) {
        summary_palette.setColor(QPalette::WindowText, muted_color);
        ui->labelSummary->setText(tr("Select at least one asset to export."));
        ui->labelSummary->setToolTip(QString());
    } else {
        can_export = true;
        if (summary.overwrite_files > 0) {
            summary_palette.setColor(QPalette::WindowText, warning_color);
            const QString summary_text = (summary.total_files == 1)
                ? tr("1 file will be written (will overwrite existing file).")
                : tr("%1 files will be written (%2 existing will be overwritten).")
                      .arg(summary.total_files)
                      .arg(summary.overwrite_files);
            ui->labelSummary->setText(summary_text);
        } else {
            summary_palette.setColor(QPalette::WindowText, muted_color);
            const QString summary_text = (summary.total_files == 1)
                ? tr("1 file will be written.")
                : tr("%1 files will be written.").arg(summary.total_files);
            ui->labelSummary->setText(summary_text);
        }

        if (summary.total_files > kMaxTooltipFileEntries) {
            summary.tooltip_lines.append(
                tr("... and %1 more").arg(summary.total_files - kMaxTooltipFileEntries));
        }
        ui->labelSummary->setToolTip(summary.tooltip_lines.join(QLatin1Char('\n')));
    }

    ui->labelSummary->setPalette(summary_palette);
    if (_exportButton != nullptr) {
        _exportButton->setEnabled(can_export);
    }
}

int ExportDialog::selectedFormat() const
{
    if (ui->radioButton_prg->isChecked()) {
        return State::EXPORT_FORMAT_PRG;
    }
    if (ui->radioButton_asm->isChecked()) {
        return State::EXPORT_FORMAT_ASM;
    }
    if (ui->radioButton_c->isChecked()) {
        return State::EXPORT_FORMAT_C;
    }
    return State::EXPORT_FORMAT_RAW;
}

QString ExportDialog::buildBaseFilePath() const
{
    const QString folder = ExpandHomePath(ui->editFolder->text());
    const QString base_name = ui->editBaseName->text().trimmed();
    const QString extension = ExtensionForFormat(selectedFormat());
    return QDir(folder).filePath(base_name + QLatin1Char('.') + extension);
}
