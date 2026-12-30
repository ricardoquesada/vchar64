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

#include "tilepropertiesdialog.h"
#include "ui_tilepropertiesdialog.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLatin1Char>
#include <QPoint>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QString>
#include <QVariant>

#include "state.h"

namespace {

// Returns the highest tile index referenced by any map cell belonging to
// `state->activeBankIndex()`, or 0 if no cell references that bank.
[[nodiscard]] int ComputeMaxMapTileIndex(const State* state) noexcept
{
    if (state == nullptr) {
        return 0;
    }

    const int active_bank = state->activeBankIndex();
    const uint16_t max_allowed_index = static_cast<uint16_t>(std::max(1, state->maxAllowedTiles()) - 1);
    uint16_t max_tile = 0U;
    const int map_count = state->getMapCount();
    for (int map_index = 0; map_index < map_count; ++map_index) {
        const State::MapBuffer& map_plane = state->mapAt(map_index);
        if (!state->hasRoomBankOverrides(map_index)) {
            if (state->mapBankIndex(map_index) != active_bank) {
                continue;
            }
            for (const uint16_t cell : map_plane) {
                if (cell > max_tile) {
                    max_tile = cell;
                    if (max_tile >= max_allowed_index) {
                        return static_cast<int>(max_tile);
                    }
                }
            }
            continue;
        }
        const QSize map_size = state->getMapSize(map_index);
        const int map_width = map_size.width();
        const int map_height = map_size.height();
        for (int y = 0; y < map_height; ++y) {
            const size_t row_base = static_cast<size_t>(y) * static_cast<size_t>(map_width);
            for (int x = 0; x < map_width; ++x) {
                const size_t linear = row_base + static_cast<size_t>(x);
                if (linear >= map_plane.size()) {
                    continue;
                }
                if (state->effectiveBankForCell(QPoint(x, y), map_index) != active_bank) {
                    continue;
                }
                const uint16_t cell = map_plane[linear];
                if (cell > max_tile) {
                    max_tile = cell;
                    if (max_tile >= max_allowed_index) {
                        return static_cast<int>(max_tile);
                    }
                }
            }
        }
    }
    return static_cast<int>(max_tile);
}

// Returns the tile layout mode stored in `combo`'s current item user data,
// defaulting to `TILE_LAYOUT_FORMULA` when `combo` is null or unset.
[[nodiscard]] State::TileLayoutMode SelectedTileLayoutMode(const QComboBox* combo)
{
    if (combo == nullptr) {
        return State::TILE_LAYOUT_FORMULA;
    }
    const QVariant data = combo->currentData();
    if (!data.isValid()) {
        return State::TILE_LAYOUT_FORMULA;
    }
    return static_cast<State::TileLayoutMode>(data.toInt());
}

} // namespace

TilePropertiesDialog::TilePropertiesDialog(State* state, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::TilePropertiesDialog)
    , _state(state)
    , _maxUsedMapTile(ComputeMaxMapTileIndex(state))
{
    ui->setupUi(this);
    if (_state != nullptr && _state->bankCount() > 1) {
        setWindowTitle(
            tr("Tile Properties — %1").arg(_state->bankName(_state->activeBankIndex())));
    }

    ui->comboBoxLayoutMode->addItem(
        tr("Formulaic (Linear / Interleaved)"),
        QVariant(static_cast<int>(State::TILE_LAYOUT_FORMULA)));
    if (_state == nullptr || !_state->isBitmapMode()) {
        ui->comboBoxLayoutMode->addItem(
            tr("Formulaic (2D Charset Sheet)"),
            QVariant(static_cast<int>(State::TILE_LAYOUT_FORMULA_SHEET)));
    }
    ui->comboBoxLayoutMode->addItem(
        tr("Arbitrary Composition"),
        QVariant(static_cast<int>(State::TILE_LAYOUT_ARBITRARY)));

    // Synchronize spinbox maxima with core limits so UI forms and model stay aligned.
    ui->spinBoxSizeX->setMaximum(State::MAX_TILE_WIDTH);
    ui->spinBoxSizeY->setMaximum(State::MAX_TILE_HEIGHT);

    const State::TileProperties properties = (_state != nullptr)
        ? _state->getTileProperties()
        : State::TileProperties { };
    _lastLayoutMode = properties.layoutMode;
    const int mode_index = ui->comboBoxLayoutMode->findData(QVariant(static_cast<int>(properties.layoutMode)));
    if (mode_index >= 0) {
        ui->comboBoxLayoutMode->setCurrentIndex(mode_index);
    }
    ui->spinBoxSizeX->setValue(properties.size.width());
    ui->spinBoxSizeY->setValue(properties.size.height());
    updateInterleavedMax();
    ui->spinBoxInterleaved->setValue(properties.interleaved);

    const int max_allowed_tiles = (_state != nullptr) ? _state->maxAllowedTiles() : State::kMaxArbitraryTiles;
    const int initial_tile_count = (_state != nullptr) ? _state->maxTiles() : 1;
    _arbitraryTileCount = std::clamp(initial_tile_count, 1, max_allowed_tiles);
    ui->spinBoxTileCount->setMinimum(1);
    ui->spinBoxTileCount->setMaximum(max_allowed_tiles);
    ui->spinBoxTileCount->setValue(_arbitraryTileCount);
    if (QPushButton* const ok_button = ui->buttonBox->button(QDialogButtonBox::Ok)) {
        ok_button->setEnabled(!_state.isNull());
    }

    updateModeControls();

    connect(ui->spinBoxSizeX, &QSpinBox::valueChanged, this, [this](int) {
        updateModeControls();
    });
    connect(ui->spinBoxSizeY, &QSpinBox::valueChanged, this, [this](int) {
        updateModeControls();
    });
    connect(ui->comboBoxLayoutMode, &QComboBox::currentIndexChanged, this, [this](int) {
        const State::TileLayoutMode previous_mode = _lastLayoutMode;
        const int previous_interleaved = ui->spinBoxInterleaved->value();
        const State::TileLayoutMode next_mode = SelectedTileLayoutMode(ui->comboBoxLayoutMode);
        _lastLayoutMode = next_mode;
        updateInterleavedMax();
        {
            const QSignalBlocker interleaved_blocker(ui->spinBoxInterleaved);
            if (next_mode == State::TILE_LAYOUT_FORMULA_SHEET && ui->spinBoxInterleaved->value() < 16) {
                const int default_columns = std::clamp(16, ui->spinBoxInterleaved->minimum(), ui->spinBoxInterleaved->maximum());
                ui->spinBoxInterleaved->setValue(default_columns);
            } else if (next_mode == State::TILE_LAYOUT_FORMULA
                && (previous_mode == State::TILE_LAYOUT_FORMULA_SHEET
                    || previous_interleaved > ui->spinBoxInterleaved->maximum())) {
                ui->spinBoxInterleaved->setValue(1);
            }
        }
        if (next_mode == State::TILE_LAYOUT_ARBITRARY) {
            const QSignalBlocker tile_count_blocker(ui->spinBoxTileCount);
            ui->spinBoxTileCount->setValue(
                std::clamp(_arbitraryTileCount, ui->spinBoxTileCount->minimum(), ui->spinBoxTileCount->maximum()));
        }
        updateModeControls();
    });
    connect(ui->spinBoxInterleaved, &QSpinBox::valueChanged, this, [this](int) {
        updateModeControls();
    });
    connect(ui->spinBoxTileCount, &QSpinBox::valueChanged, this, [this](int value) {
        if (SelectedTileLayoutMode(ui->comboBoxLayoutMode) == State::TILE_LAYOUT_ARBITRARY) {
            _arbitraryTileCount = value;
        }
        updateModeControls();
    });
}

TilePropertiesDialog::~TilePropertiesDialog()
{
    delete ui;
}

void TilePropertiesDialog::on_buttonBox_accepted()
{
    if (_state.isNull()) {
        return;
    }
    const int tile_width = ui->spinBoxSizeX->value();
    const int tile_height = ui->spinBoxSizeY->value();
    const State::TileLayoutMode layout_mode = SelectedTileLayoutMode(ui->comboBoxLayoutMode);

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

void TilePropertiesDialog::updateInterleavedMax()
{
    const QSignalBlocker blocker(ui->spinBoxInterleaved);
    const int tile_width = std::max(1, ui->spinBoxSizeX->value());
    const int tile_height = std::max(1, ui->spinBoxSizeY->value());
    const State::TileLayoutMode layout_mode = SelectedTileLayoutMode(ui->comboBoxLayoutMode);
    const int char_budget = (_state != nullptr)
        ? (_state->isExtendedColorMode() ? State::ECM_CHAR_COUNT : _state->activeCharCount())
        : 256;
    if (layout_mode == State::TILE_LAYOUT_FORMULA_SHEET) {
        const int max_stride = std::clamp(char_budget, tile_width, State::kMaxInterleaved);
        ui->spinBoxInterleaved->setMinimum(tile_width);
        ui->spinBoxInterleaved->setMaximum(max_stride);
        return;
    }
    const int max_interleaved = std::clamp(
        char_budget / (tile_width * tile_height),
        1,
        State::kMaxInterleaved);
    ui->spinBoxInterleaved->setMinimum(1);
    ui->spinBoxInterleaved->setMaximum(max_interleaved);
}

void TilePropertiesDialog::updateModeControls()
{
    const int tile_width = std::max(1, ui->spinBoxSizeX->value());
    const int tile_height = std::max(1, ui->spinBoxSizeY->value());
    const State::TileLayoutMode layout_mode = SelectedTileLayoutMode(ui->comboBoxLayoutMode);
    const bool is_arbitrary = (layout_mode == State::TILE_LAYOUT_ARBITRARY);
    const bool is_sheet = (layout_mode == State::TILE_LAYOUT_FORMULA_SHEET);

    ui->label_2->setText(is_sheet ? tr("Sheet width (chars)") : tr("Distance between chars"));
    ui->spinBoxInterleaved->setEnabled(!is_arbitrary);
    ui->spinBoxTileCount->setEnabled(is_arbitrary);
    ui->spinBoxTileCount->setReadOnly(!is_arbitrary);

    updateInterleavedMax();

    const int active_chars = (_state != nullptr) ? _state->activeCharCount() : 256;
    const int tile_area = tile_width * tile_height;
    const State::TileProperties preview_properties {
        QSize(tile_width, tile_height),
        ui->spinBoxInterleaved->value(),
        layout_mode,
        0
    };
    const int formula_tiles = State::formulaMaxTiles(preview_properties, active_chars);
    if (!is_arbitrary) {
        const QSignalBlocker blocker(ui->spinBoxTileCount);
        ui->spinBoxTileCount->setValue(formula_tiles);
    }

    const int target_max_tiles = is_arbitrary ? ui->spinBoxTileCount->value() : formula_tiles;
    const bool drops_arbitrary = (_state != nullptr && _state->isArbitraryTileLayout() && !is_arbitrary);
    const bool clamps_maps = (_maxUsedMapTile >= target_max_tiles);
    const int stride = std::max(tile_width, ui->spinBoxInterleaved->value());
    const bool exceeds_formula_chars = !is_arbitrary
        && (is_sheet ? ((active_chars / stride) < tile_height)
                     : (tile_area > active_chars));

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
        const QString overflow_warning = (is_sheet && tile_area <= active_chars)
            ? tr("A %1x%2 tile exceeds the %3-row 2D sheet height (stride %4 across %5 chars).")
                  .arg(tile_width)
                  .arg(tile_height)
                  .arg(active_chars / stride)
                  .arg(stride)
                  .arg(active_chars)
            : tr("Warning: A %1x%2 tile requires %3 chars, exceeding the %4-char active charset in Formulaic mode. Switch to Arbitrary Composition to reuse characters.")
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
