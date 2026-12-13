/****************************************************************************
Copyright 2015 Ricardo Quesada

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

// TilePropertiesDialog implementation for editing tile dimensions and interleave distance.

#include "tilepropertiesdialog.h"
#include "ui_tilepropertiesdialog.h"

#include <algorithm>
#include <cstdint>

#include <QComboBox>
#include <QLabel>
#include <QLatin1Char>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QString>
#include <QVariant>

#include "state.h"

namespace {

// Returns the highest tile index referenced in any project map, or 0 if empty.
[[nodiscard]] int ComputeMaxMapTileIndex(const State* state) noexcept
{
    if (state == nullptr) {
        return 0;
    }

    const uint16_t max_allowed_index = static_cast<uint16_t>(std::max(1, state->maxAllowedTiles()) - 1);
    uint16_t max_tile = 0U;
    for (const State::MapBuffer& map_plane : state->maps()) {
        for (const uint16_t cell : map_plane) {
            if (cell > max_tile) {
                max_tile = cell;
                if (max_tile >= max_allowed_index) {
                    return static_cast<int>(max_tile);
                }
            }
        }
    }
    return static_cast<int>(max_tile);
}

} // namespace

TilePropertiesDialog::TilePropertiesDialog(State* state, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::TilePropertiesDialog)
    , _state(state)
    , _maxUsedMapTile(ComputeMaxMapTileIndex(state))
{
    ui->setupUi(this);

    ui->comboBoxLayoutMode->addItem(
        tr("Formulaic (Linear / Interleaved)"),
        QVariant(static_cast<int>(State::TILE_LAYOUT_FORMULA)));
    ui->comboBoxLayoutMode->addItem(
        tr("Arbitrary Composition"),
        QVariant(static_cast<int>(State::TILE_LAYOUT_ARBITRARY)));

    // Synchronize spinbox maxima with core limits so UI forms and model stay aligned.
    ui->spinBoxSizeX->setMaximum(State::MAX_TILE_WIDTH);
    ui->spinBoxSizeY->setMaximum(State::MAX_TILE_HEIGHT);

    const State::TileProperties properties = _state->getTileProperties();
    ui->spinBoxSizeX->setValue(properties.size.width());
    ui->spinBoxSizeY->setValue(properties.size.height());
    updateInterleavedMax();
    ui->spinBoxInterleaved->setValue(properties.interleaved);

    const int mode_index = ui->comboBoxLayoutMode->findData(QVariant(static_cast<int>(properties.layoutMode)));
    if (mode_index >= 0) {
        ui->comboBoxLayoutMode->setCurrentIndex(mode_index);
    }

    const int max_allowed_tiles = (_state != nullptr) ? _state->maxAllowedTiles() : State::kMaxArbitraryTiles;
    ui->spinBoxTileCount->setMinimum(1);
    ui->spinBoxTileCount->setMaximum(max_allowed_tiles);
    ui->spinBoxTileCount->setValue(std::clamp(_state->maxTiles(), 1, max_allowed_tiles));

    updateModeControls();

    connect(ui->spinBoxSizeX, &QSpinBox::valueChanged, this, [this](int) {
        updateModeControls();
    });
    connect(ui->spinBoxSizeY, &QSpinBox::valueChanged, this, [this](int) {
        updateModeControls();
    });
    connect(ui->comboBoxLayoutMode, &QComboBox::currentIndexChanged, this, [this](int) {
        updateModeControls();
    });
    connect(ui->spinBoxTileCount, &QSpinBox::valueChanged, this, [this](int) {
        updateModeControls();
    });
}

TilePropertiesDialog::~TilePropertiesDialog()
{
    delete ui;
}

void TilePropertiesDialog::on_buttonBox_accepted()
{
    const int tile_width = ui->spinBoxSizeX->value();
    const int tile_height = ui->spinBoxSizeY->value();
    const auto layout_mode = static_cast<State::TileLayoutMode>(ui->comboBoxLayoutMode->currentData().toInt());

    State::TileProperties properties;
    properties.size = QSize(tile_width, tile_height);
    properties.layoutMode = layout_mode;
    if (layout_mode == State::TILE_LAYOUT_ARBITRARY) {
        // Force interleaved = 1 because the disabled spinbox may retain an earlier > 1 stride.
        properties.interleaved = 1;
        properties.tileCount = ui->spinBoxTileCount->value();
    } else {
        properties.interleaved = ui->spinBoxInterleaved->value();
        properties.tileCount = 0;
    }

    _state->setTileProperties(properties);
}

void TilePropertiesDialog::on_spinBoxSizeX_editingFinished()
{
    updateModeControls();
}

void TilePropertiesDialog::on_spinBoxSizeY_editingFinished()
{
    updateModeControls();
}

void TilePropertiesDialog::updateInterleavedMax()
{
    const int tile_width = std::max(1, ui->spinBoxSizeX->value());
    const int tile_height = std::max(1, ui->spinBoxSizeY->value());
    const int char_budget = (_state != nullptr)
        ? (_state->isExtendedColorMode() ? State::ECM_CHAR_COUNT : _state->activeCharCount())
        : 256;
    const int max_interleaved = std::clamp(
        char_budget / (tile_width * tile_height),
        1,
        State::kMaxInterleaved);
    ui->spinBoxInterleaved->setMaximum(max_interleaved);
}

void TilePropertiesDialog::updateModeControls()
{
    const int tile_width = std::max(1, ui->spinBoxSizeX->value());
    const int tile_height = std::max(1, ui->spinBoxSizeY->value());
    const auto layout_mode = static_cast<State::TileLayoutMode>(ui->comboBoxLayoutMode->currentData().toInt());
    const bool is_arbitrary = (layout_mode == State::TILE_LAYOUT_ARBITRARY);

    ui->spinBoxInterleaved->setEnabled(!is_arbitrary);
    ui->spinBoxTileCount->setEnabled(is_arbitrary);
    ui->spinBoxTileCount->setReadOnly(!is_arbitrary);

    const int active_chars = (_state != nullptr) ? _state->activeCharCount() : 256;
    const int tile_area = tile_width * tile_height;
    const int formula_tiles = std::max(1, active_chars / tile_area);
    if (!is_arbitrary) {
        const QSignalBlocker blocker(ui->spinBoxTileCount);
        ui->spinBoxTileCount->setValue(formula_tiles);
    }

    updateInterleavedMax();

    const int target_max_tiles = is_arbitrary ? ui->spinBoxTileCount->value() : formula_tiles;
    const bool drops_arbitrary = (_state != nullptr && _state->isArbitraryTileLayout() && !is_arbitrary);
    const bool clamps_maps = (_maxUsedMapTile >= target_max_tiles);
    const bool exceeds_formula_chars = (!is_arbitrary && tile_area > active_chars);

    QString warning_text;
    if (drops_arbitrary && clamps_maps) {
        warning_text = tr("Warning: Switching to Formulaic mode drops custom tile composition and clamps map indices >= %1 to %2 (Undo restores both).")
                           .arg(target_max_tiles)
                           .arg(target_max_tiles - 1);
    } else if (drops_arbitrary) {
        warning_text = tr("Warning: Switching to Formulaic mode drops custom tile composition (Undo restores it).");
    } else if (clamps_maps) {
        warning_text = tr("Warning: Reducing tile count to %1 will clamp map indices >= %1 to %2 (Undo restores them).")
                           .arg(target_max_tiles)
                           .arg(target_max_tiles - 1);
    }

    if (exceeds_formula_chars) {
        const QString overflow_warning = tr("Warning: A %1x%2 tile requires %3 chars, exceeding the %4-char active charset in Formulaic mode. Switch to Arbitrary Composition to reuse characters.")
                                             .arg(tile_width)
                                             .arg(tile_height)
                                             .arg(tile_area)
                                             .arg(active_chars);
        if (!warning_text.isEmpty()) {
            warning_text += QLatin1Char('\n');
        }
        warning_text += overflow_warning;
    }

    if (!warning_text.isEmpty()) {
        ui->labelClampWarning->setText(warning_text);
        ui->labelClampWarning->setVisible(true);
    } else {
        ui->labelClampWarning->clear();
        ui->labelClampWarning->setVisible(false);
    }
}
