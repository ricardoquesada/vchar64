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

// Modal dialog for editing named & color-coded 16-entry C64 Material Vision definitions.

#include "materialpalettedialog.h"

#include <cstddef>

#include <QColor>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSize>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

namespace {

constexpr int kMaterialSwatchWidthPx = 32;
constexpr int kMaterialSwatchHeightPx = 14;

// Renders a solid color swatch icon for a native QPushButton, or returns an
// empty icon when `color` is transparent so the button displays "Off".
[[nodiscard]] QIcon BuildMaterialSwatchIcon(const QColor& color)
{
    if (color.alpha() == 0) {
        return QIcon();
    }
    QPixmap pixmap(kMaterialSwatchWidthPx, kMaterialSwatchHeightPx);
    pixmap.fill(QColor(color.red(), color.green(), color.blue(), 255));
    QPainter painter(&pixmap);
    painter.setPen(QColor(0, 0, 0, 120));
    painter.drawRect(0, 0, kMaterialSwatchWidthPx - 1, kMaterialSwatchHeightPx - 1);
    return QIcon(pixmap);
}

} // namespace

MaterialPaletteDialog::MaterialPaletteDialog(
    const vchar64::MaterialPalette& initial_palette,
    QWidget* parent)
    : QDialog(parent)
    , _workingPalette(initial_palette)
{
    setWindowTitle(tr("Material Definitions (0–15)"));
    resize(540, 520);

    auto* const main_layout = new QVBoxLayout(this);

    auto* const hint = new QLabel(
        tr("Assign names and Material Vision colors for character collision IDs 0–15. "
           "Named materials are exported as constants in 6502 ASM and ISO C17."),
        this);
    hint->setWordWrap(true);
    main_layout->addWidget(hint);

    auto* const scroll_area = new QScrollArea(this);
    scroll_area->setWidgetResizable(true);
    auto* const grid_host = new QWidget(scroll_area);
    auto* const grid = new QGridLayout(grid_host);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(4);

    grid->addWidget(new QLabel(tr("<b>ID</b>"), grid_host), 0, 0);
    grid->addWidget(new QLabel(tr("<b>Color</b>"), grid_host), 0, 1);
    grid->addWidget(new QLabel(tr("<b>Name</b>"), grid_host), 0, 2);
    grid->addWidget(new QLabel(tr("<b>Export Constant</b>"), grid_host), 0, 3);
    grid->setColumnStretch(2, 1);

    for (int material_id = 0; material_id < vchar64::MaterialPalette::kMaterialCount; ++material_id) {
        const int row = material_id + 1;
        auto* const id_label = new QLabel(
            QStringLiteral("%1 ($%2)").arg(material_id).arg(material_id, 1, 16).toUpper(),
            grid_host);
        grid->addWidget(id_label, row, 0);

        auto* const color_button = new QPushButton(grid_host);
        color_button->setAutoDefault(false);
        color_button->setAttribute(Qt::WA_MacSmallSize);
        color_button->setIconSize(QSize(kMaterialSwatchWidthPx, kMaterialSwatchHeightPx));
        color_button->setMinimumWidth(52);
        color_button->setToolTip(tr("Pick Material Vision overlay color (ID 0 supports transparent)"));
        _colorButtons[static_cast<size_t>(material_id)] = color_button;
        grid->addWidget(color_button, row, 1);

        auto* const name_edit = new QLineEdit(grid_host);
        name_edit->setMaxLength(vchar64::MaterialPalette::kMaxNameLength);
        name_edit->setPlaceholderText((material_id == 0) ? tr("(None / Air)") : tr("Unnamed"));
        _nameEdits[static_cast<size_t>(material_id)] = name_edit;
        grid->addWidget(name_edit, row, 2);

        auto* const macro_label = new QLabel(grid_host);
        macro_label->setMinimumWidth(130);
        _macroLabels[static_cast<size_t>(material_id)] = macro_label;
        grid->addWidget(macro_label, row, 3);

        connect(color_button, &QPushButton::clicked, this, [this, material_id]() {
            const QColor current_color = _workingPalette.entries[static_cast<size_t>(material_id)].color;
            const QColor picked_color = QColorDialog::getColor(
                current_color.alpha() == 0 ? QColor(128, 128, 128, 255) : current_color,
                this,
                tr("Material %1 Color").arg(material_id),
                QColorDialog::ShowAlphaChannel);
            if (picked_color.isValid()) {
                _workingPalette.entries[static_cast<size_t>(material_id)].color = picked_color;
                syncRow(material_id);
            }
        });

        connect(name_edit, &QLineEdit::textChanged, this, [this, material_id](const QString& text) {
            _workingPalette.entries[static_cast<size_t>(material_id)].name = vchar64::MaterialPalette::sanitizeName(text);
            const QString macro_identifier = _workingPalette.macroIdentifier(material_id);
            _macroLabels[static_cast<size_t>(material_id)]->setText(
                macro_identifier.isEmpty() ? QStringLiteral("—") : macro_identifier);
        });
    }

    scroll_area->setWidget(grid_host);
    main_layout->addWidget(scroll_area, 1);

    auto* const bottom_row = new QHBoxLayout();
    auto* const reset_button = new QPushButton(tr("Reset Defaults"), this);
    connect(reset_button, &QPushButton::clicked, this, [this]() {
        _workingPalette = vchar64::MaterialPalette::makeDefault();
        syncAllRows();
    });
    bottom_row->addWidget(reset_button);
    bottom_row->addStretch();

    auto* const button_box = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(button_box, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(button_box, &QDialogButtonBox::rejected, this, &QDialog::reject);
    bottom_row->addWidget(button_box);
    main_layout->addLayout(bottom_row);

    syncAllRows();
}

vchar64::MaterialPalette MaterialPaletteDialog::resultPalette() const
{
    vchar64::MaterialPalette result = _workingPalette;
    for (int material_id = 0; material_id < vchar64::MaterialPalette::kMaterialCount; ++material_id) {
        result.entries[static_cast<size_t>(material_id)].name = vchar64::MaterialPalette::sanitizeName(
            _nameEdits[static_cast<size_t>(material_id)]->text());
    }
    return result;
}

void MaterialPaletteDialog::syncRow(int material_id)
{
    const vchar64::MaterialDefinition& entry = _workingPalette.entries[static_cast<size_t>(material_id)];
    QPushButton* const color_button = _colorButtons[static_cast<size_t>(material_id)];
    color_button->setIcon(BuildMaterialSwatchIcon(entry.color));
    color_button->setText((entry.color.alpha() == 0) ? tr("Off") : QString());

    QLineEdit* const name_edit = _nameEdits[static_cast<size_t>(material_id)];
    if (name_edit->text() != entry.name) {
        const QSignalBlocker blocker(name_edit);
        name_edit->setText(entry.name);
    }

    const QString macro_identifier = _workingPalette.macroIdentifier(material_id);
    _macroLabels[static_cast<size_t>(material_id)]->setText(
        macro_identifier.isEmpty() ? QStringLiteral("—") : macro_identifier);
}

void MaterialPaletteDialog::syncAllRows()
{
    for (int material_id = 0; material_id < vchar64::MaterialPalette::kMaterialCount; ++material_id) {
        syncRow(material_id);
    }
}
