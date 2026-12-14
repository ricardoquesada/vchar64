// MapPropertiesDialog implementation for per-map dimensions, $D021-$D024 overrides, and Flexi-Grid.

#include "mappropertiesdialog.h"
#include "ui_mappropertiesdialog.h"

#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QSize>
#include <QSpinBox>

#include "palette.h"
#include "state.h"

MapPropertiesDialog::MapPropertiesDialog(State* state, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::MapPropertiesDialog)
    , _state(state)
{
    ui->setupUi(this);

    const QSize map_size = state->getMapSize();
    ui->spinBox_width->setMaximum(State::kMaxMapDim);
    ui->spinBox_height->setMaximum(State::kMaxMapDim);
    ui->spinBox_width->setValue(map_size.width());
    ui->spinBox_height->setValue(map_size.height());

    if (QBoxLayout* const root_layout = qobject_cast<QBoxLayout*>(layout())) {
        const int insert_pos = std::max(0, root_layout->count() - 1);

        _resizeCurrentOnlyCheck = new QCheckBox(
            tr("Resize current map only (Map #%1)").arg(state->getMapIndex() + 1),
            this);
        _resizeCurrentOnlyCheck->setChecked(!state->hasUniformMapSizes());
        _resizeCurrentOnlyCheck->setVisible(state->getMapCount() > 1);
        root_layout->insertWidget(insert_pos, _resizeCurrentOnlyCheck);

        // Per-map $D021-$D024 register overrides.
        QGroupBox* const color_group = new QGroupBox(tr("Per-Map VIC-II Color Override"), this);
        QFormLayout* const color_form = new QFormLayout(color_group);
        const State::MapColorOverride& ov = state->mapColorOverride();
        _colorOverrideCheck = new QCheckBox(tr("Override $D021–$D024 for this map"), color_group);
        _colorOverrideCheck->setChecked(ov.enabled);
        color_form->addRow(_colorOverrideCheck);

        const std::array<QString, 4> pen_labels {
            tr("$D021 (BG 0):"),
            tr("$D022 (MC1 / BG1):"),
            tr("$D023 (MC2 / BG2):"),
            tr("$D024 (BG 3):"),
        };
        const std::array<int, 4> pen_ids {
            State::PEN_BACKGROUND,
            State::PEN_MULTICOLOR1,
            State::PEN_MULTICOLOR2,
            State::PEN_BACKGROUND3,
        };
        for (size_t i = 0U; i < 4U; ++i) {
            QComboBox* const combo = new QComboBox(color_group);
            for (int c = 0; c < Palette::kColorCount; ++c) {
                combo->addItem(QStringLiteral("%1 — %2").arg(c).arg(Palette::colorName(c)), c);
            }
            const uint8_t cur_col = ov.enabled
                ? ov.penColors[static_cast<size_t>(pen_ids[i])]
                : state->basePenColor(pen_ids[i]);
            combo->setCurrentIndex(static_cast<int>(cur_col & 0x0FU));
            combo->setEnabled(ov.enabled);
            _overridePenCombos[i] = combo;
            color_form->addRow(pen_labels[i], combo);
        }
        connect(_colorOverrideCheck, &QCheckBox::toggled, this, [this](bool enabled) {
            for (QComboBox* const combo : _overridePenCombos) {
                if (combo != nullptr) {
                    combo->setEnabled(enabled);
                }
            }
        });
        root_layout->insertWidget(insert_pos + 1, color_group);

        // Flexi-Grid room slicing settings.
        QGroupBox* const flexi_group = new QGroupBox(tr("Flexi-Grid / Room Slicing"), this);
        QFormLayout* const flexi_form = new QFormLayout(flexi_group);
        const State::FlexiGridConfig& fg = state->flexiGrid();
        _flexiGridCheck = new QCheckBox(tr("Enable Flexi-Grid room overlay"), flexi_group);
        _flexiGridCheck->setChecked(fg.enabled);
        _flexiRoomWSpin = new QSpinBox(flexi_group);
        _flexiRoomWSpin->setRange(1, State::kMaxMapDim);
        _flexiRoomWSpin->setValue(fg.roomSize.width());
        _flexiRoomHSpin = new QSpinBox(flexi_group);
        _flexiRoomHSpin->setRange(1, State::kMaxMapDim);
        _flexiRoomHSpin->setValue(fg.roomSize.height());
        _flexiShowIndicesCheck = new QCheckBox(tr("Show room indices (R0, R1, ...)"), flexi_group);
        _flexiShowIndicesCheck->setChecked(fg.showRoomIndices);
        QHBoxLayout* const room_row = new QHBoxLayout();
        room_row->addWidget(_flexiRoomWSpin);
        room_row->addWidget(new QLabel(QStringLiteral("×"), flexi_group));
        room_row->addWidget(_flexiRoomHSpin);
        flexi_form->addRow(_flexiGridCheck);
        flexi_form->addRow(tr("Room Size (tiles):"), room_row);
        flexi_form->addRow(_flexiShowIndicesCheck);
        root_layout->insertWidget(insert_pos + 2, flexi_group);

        adjustSize();
    }
}

MapPropertiesDialog::~MapPropertiesDialog()
{
    delete ui;
}

void MapPropertiesDialog::accept()
{
    const QSize new_size(ui->spinBox_width->value(), ui->spinBox_height->value());
    const bool current_only = (_resizeCurrentOnlyCheck != nullptr) && _resizeCurrentOnlyCheck->isChecked();
    if (current_only) {
        if (!_state->canResizeActiveMapTo(new_size)) {
            QMessageBox::warning(
                this,
                tr("Map Properties"),
                tr("Cannot resize map to %1 x %2: total cells across all maps would exceed the 64 MiB limit.")
                    .arg(new_size.width())
                    .arg(new_size.height()));
            return;
        }
        _state->setActiveMapSize(new_size);
    } else {
        if (!_state->canResizeMapsTo(new_size)) {
            QMessageBox::warning(
                this,
                tr("Map Properties"),
                tr("Cannot resize %1 maps to %2 x %3: total cells across all maps would exceed the 64 MiB limit.")
                    .arg(_state->getMapCount())
                    .arg(new_size.width())
                    .arg(new_size.height()));
            return;
        }
        _state->setMapSize(new_size);
    }

    if (_colorOverrideCheck != nullptr) {
        State::MapColorOverride ov = _state->mapColorOverride();
        ov.enabled = _colorOverrideCheck->isChecked();
        const std::array<int, 4> pen_ids {
            State::PEN_BACKGROUND,
            State::PEN_MULTICOLOR1,
            State::PEN_MULTICOLOR2,
            State::PEN_BACKGROUND3,
        };
        for (size_t i = 0U; i < 4U; ++i) {
            if (_overridePenCombos[i] != nullptr) {
                ov.penColors[static_cast<size_t>(pen_ids[i])] = static_cast<uint8_t>(_overridePenCombos[i]->currentIndex() & 0x0F);
            }
        }
        ov.penColors[State::PEN_FOREGROUND] = _state->basePenColor(State::PEN_FOREGROUND);
        _state->setMapColorOverride(_state->getMapIndex(), ov);
    }

    if (_flexiGridCheck != nullptr) {
        State::FlexiGridConfig fg;
        fg.enabled = _flexiGridCheck->isChecked();
        fg.roomSize = QSize(_flexiRoomWSpin->value(), _flexiRoomHSpin->value());
        fg.showRoomIndices = _flexiShowIndicesCheck->isChecked();
        _state->setFlexiGrid(fg);
    }

    QDialog::accept();
}
