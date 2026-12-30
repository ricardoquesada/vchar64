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

#include "optimizedialog.h"
#include "ui_optimizedialog.h"

#include <memory>
#include <optional>
#include <utility>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QString>
#include <QVariant>

#include "core/assetoptimizer.h"
#include "state.h"

namespace {

// Appends a labeled TileSortMode row to `model`, disabling it with `disabled_tooltip`
// when `enabled` is false.
void AppendSortModeRow(
    QStandardItemModel* model,
    const QString& label,
    vchar64::TileSortMode mode,
    bool enabled,
    const QString& disabled_tooltip)
{
    auto* item = new QStandardItem(label);
    item->setData(QVariant(static_cast<int>(mode)), Qt::UserRole);
    item->setEnabled(enabled);
    if (!enabled) {
        item->setToolTip(disabled_tooltip);
    }
    model->appendRow(item);
}

} // namespace

OptimizeDialog::OptimizeDialog(const State* state, QWidget* parent)
    : QDialog(parent)
    , _ui(std::make_unique<Ui::OptimizeDialog>())
    , _state(state)
{
    _ui->setupUi(this);

    populateSortComboBox();

    if (_state != nullptr && _state->bankCount() > 1) {
        _checkBoxAllBanks = new QCheckBox(
            tr("Optimize all %1 charset banks independently (unchecked = active bank only: %2)")
                .arg(_state->bankCount())
                .arg(_state->bankName(_state->activeBankIndex())),
            this);
        _checkBoxAllBanks->setObjectName(QStringLiteral("checkBoxOptimizeAllBanks"));
        _checkBoxAllBanks->setChecked(false);
        _ui->verticalLayout_options->addWidget(_checkBoxAllBanks);
        connect(_checkBoxAllBanks, &QCheckBox::toggled, this, [this](bool) {
            updateSortComboEnabledStates();
            updatePreview();
        });
    }

    connect(_ui->checkBoxRemoveUnusedTiles, &QCheckBox::toggled, this, [this](bool) {
        updatePreview();
    });
    connect(_ui->checkBoxRemoveDuplicateTiles, &QCheckBox::toggled, this, [this](bool) {
        updatePreview();
    });
    connect(_ui->checkBoxRemoveUnusedChars, &QCheckBox::toggled, this, [this](bool) {
        updatePreview();
    });
    connect(_ui->checkBoxRemoveDuplicateChars, &QCheckBox::toggled, this, [this](bool) {
        updatePreview();
    });
    connect(_ui->checkBoxKeepIndexZero, &QCheckBox::toggled, this, [this](bool) {
        updatePreview();
    });
    connect(_ui->comboBoxTileSort, &QComboBox::currentIndexChanged, this, [this](int) {
        updatePreview();
    });

    updatePreview();
}

OptimizeDialog::~OptimizeDialog() = default;

vchar64::AssetOptimizationOptions OptimizeDialog::options() const
{
    return currentOptions();
}

std::optional<vchar64::AssetOptimizationPlan> OptimizeDialog::takePlannedResult() noexcept
{
    std::optional<vchar64::AssetOptimizationPlan> result = std::move(_cachedPlan);
    _cachedPlan.reset();
    return result;
}

bool OptimizeDialog::supportsTileColorSort() const
{
    if (_state == nullptr) {
        return false;
    }
    if (_checkBoxAllBanks != nullptr && _checkBoxAllBanks->isChecked()) {
        const int bank_count = _state->bankCount();
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            if (_state->foregroundColorModeForBank(bank_index) == State::FOREGROUND_COLOR_PER_TILE) {
                return true;
            }
        }
        return false;
    }
    return _state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE;
}

void OptimizeDialog::populateSortComboBox()
{
    auto* model = new QStandardItemModel(_ui->comboBoxTileSort);
    // Color RAM and Palette Luminance sorts read `_tileColors`, which is only active
    // in `FOREGROUND_COLOR_PER_TILE` mode; disable those rows when no target bank
    // uses `FOREGROUND_COLOR_PER_TILE`.
    const bool supports_tile_color_sort = supportsTileColorSort();
    const QString per_tile_tooltip = tr("Requires Per-Tile foreground color mode");

    AppendSortModeRow(
        model,
        tr("None"),
        vchar64::TileSortMode::kNone,
        true,
        QString());
    AppendSortModeRow(
        model,
        tr("Color RAM (0..15)"),
        vchar64::TileSortMode::kColorIndex,
        supports_tile_color_sort,
        per_tile_tooltip);
    AppendSortModeRow(
        model,
        tr("Palette Luminance"),
        vchar64::TileSortMode::kPaletteLuminance,
        supports_tile_color_sort,
        per_tile_tooltip);
    AppendSortModeRow(
        model,
        tr("Map Usage (most used first)"),
        vchar64::TileSortMode::kMapUsageDescending,
        true,
        QString());

    const QSignalBlocker blocker(_ui->comboBoxTileSort);
    _ui->comboBoxTileSort->setModel(model);
    _ui->comboBoxTileSort->setCurrentIndex(0);
}

void OptimizeDialog::updateSortComboEnabledStates()
{
    auto* const item_model = qobject_cast<QStandardItemModel*>(_ui->comboBoxTileSort->model());
    if (item_model == nullptr) {
        return;
    }

    const bool supports_tile_color_sort = supportsTileColorSort();
    const QString per_tile_tooltip = tr("Requires Per-Tile foreground color mode");
    for (int row = 0; row < item_model->rowCount(); ++row) {
        QStandardItem* const item = item_model->item(row);
        if (item == nullptr) {
            continue;
        }
        const auto mode = static_cast<vchar64::TileSortMode>(item->data(Qt::UserRole).toInt());
        if (mode == vchar64::TileSortMode::kColorIndex
            || mode == vchar64::TileSortMode::kPaletteLuminance) {
            item->setEnabled(supports_tile_color_sort);
            item->setToolTip(supports_tile_color_sort ? QString() : per_tile_tooltip);
        }
    }

    const int current_row = _ui->comboBoxTileSort->currentIndex();
    if (current_row >= 0 && current_row < item_model->rowCount()) {
        const QStandardItem* const current_item = item_model->item(current_row);
        if (current_item == nullptr || !current_item->isEnabled()) {
            const QSignalBlocker blocker(_ui->comboBoxTileSort);
            _ui->comboBoxTileSort->setCurrentIndex(0);
        }
    }
}

vchar64::AssetOptimizationOptions OptimizeDialog::currentOptions() const
{
    vchar64::AssetOptimizationOptions options;
    options.removeUnusedTiles = _ui->checkBoxRemoveUnusedTiles->isChecked();
    options.removeDuplicateTiles = _ui->checkBoxRemoveDuplicateTiles->isChecked();
    options.removeUnusedChars = _ui->checkBoxRemoveUnusedChars->isChecked();
    options.removeDuplicateChars = _ui->checkBoxRemoveDuplicateChars->isChecked();
    options.keepIndexZero = _ui->checkBoxKeepIndexZero->isChecked();

    vchar64::TileSortMode sort_mode = vchar64::TileSortMode::kNone;
    const int current_row = _ui->comboBoxTileSort->currentIndex();
    const auto* item_model = qobject_cast<const QStandardItemModel*>(_ui->comboBoxTileSort->model());
    if (item_model != nullptr && current_row >= 0 && current_row < item_model->rowCount()) {
        const QStandardItem* const item = item_model->item(current_row);
        if (item != nullptr && item->isEnabled()) {
            sort_mode = static_cast<vchar64::TileSortMode>(item->data(Qt::UserRole).toInt());
        }
    }

    if (!supportsTileColorSort()
        && (sort_mode == vchar64::TileSortMode::kColorIndex
            || sort_mode == vchar64::TileSortMode::kPaletteLuminance)) {
        sort_mode = vchar64::TileSortMode::kNone;
    }

    options.tileSortMode = sort_mode;
    options.optimizeAllBanks = (_checkBoxAllBanks != nullptr) && _checkBoxAllBanks->isChecked();
    return options;
}

void OptimizeDialog::updatePreview()
{
    // If a disabled sort mode row somehow became active, reset the combo box to None.
    const int current_row = _ui->comboBoxTileSort->currentIndex();
    const auto* item_model = qobject_cast<const QStandardItemModel*>(_ui->comboBoxTileSort->model());
    if (item_model != nullptr && current_row >= 0 && current_row < item_model->rowCount()) {
        const QStandardItem* const item = item_model->item(current_row);
        if (item == nullptr || !item->isEnabled()) {
            const QSignalBlocker blocker(_ui->comboBoxTileSort);
            _ui->comboBoxTileSort->setCurrentIndex(0);
        }
    }

    QPushButton* const ok_button = _ui->buttonBox->button(QDialogButtonBox::Ok);
    if (_state == nullptr) {
        _cachedPlan.reset();
        _ui->labelCharsPreview->clear();
        _ui->labelTilesPreview->clear();
        _ui->labelLayoutWarning->clear();
        _ui->labelLayoutWarning->setVisible(false);
        if (ok_button != nullptr) {
            ok_button->setEnabled(false);
            ok_button->setToolTip(tr("No optimization changes with current options"));
        }
        return;
    }

    _cachedPlan = vchar64::planAssetOptimization(*_state, currentOptions());
    const vchar64::AssetOptimizationPlan& plan = *_cachedPlan;

    const int chars_freed = plan.stats.activeCharsBefore - plan.stats.activeCharsAfter;
    if (chars_freed > 0) {
        _ui->labelCharsPreview->setText(
            tr("Chars: %1 -> %2 (-%3 freed: %4 duplicate, %5 unused)")
                .arg(plan.stats.activeCharsBefore)
                .arg(plan.stats.activeCharsAfter)
                .arg(chars_freed)
                .arg(plan.stats.duplicateCharsRemoved)
                .arg(plan.stats.unusedCharsRemoved));
    } else {
        _ui->labelCharsPreview->setText(
            tr("Chars: %1 -> %2 (0 freed)")
                .arg(plan.stats.activeCharsBefore)
                .arg(plan.stats.activeCharsAfter));
    }

    const int tiles_removed = plan.stats.tilesBefore - plan.stats.tilesAfter;
    if (tiles_removed > 0) {
        _ui->labelTilesPreview->setText(
            tr("Tiles: %1 -> %2 (-%3 removed: %4 duplicate, %5 unused)")
                .arg(plan.stats.tilesBefore)
                .arg(plan.stats.tilesAfter)
                .arg(tiles_removed)
                .arg(plan.stats.duplicateTilesRemoved)
                .arg(plan.stats.unusedTilesRemoved));
    } else if (plan.stats.tilesReordered) {
        _ui->labelTilesPreview->setText(
            tr("Tiles: %1 -> %2 (reordered)")
                .arg(plan.stats.tilesBefore)
                .arg(plan.stats.tilesAfter));
    } else {
        _ui->labelTilesPreview->setText(
            tr("Tiles: %1 -> %2 (0 removed)")
                .arg(plan.stats.tilesBefore)
                .arg(plan.stats.tilesAfter));
    }

    if (plan.stats.convertedToArbitrary) {
        _ui->labelLayoutWarning->setText(
            tr("Note: Converts tile layout from Formula to Arbitrary (undoable)."));
        _ui->labelLayoutWarning->setVisible(true);
    } else {
        _ui->labelLayoutWarning->clear();
        _ui->labelLayoutWarning->setVisible(false);
    }

    if (ok_button != nullptr) {
        ok_button->setEnabled(plan.stats.changed);
        ok_button->setToolTip(
            plan.stats.changed
                ? QString()
                : tr("No optimization changes with current options"));
    }
}
