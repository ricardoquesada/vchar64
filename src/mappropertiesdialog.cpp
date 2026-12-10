// MapPropertiesDialog implementation for editing the document's tile map dimensions.

#include "mappropertiesdialog.h"
#include "ui_mappropertiesdialog.h"

#include <QMessageBox>
#include <QSize>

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
}

MapPropertiesDialog::~MapPropertiesDialog()
{
    delete ui;
}

void MapPropertiesDialog::accept()
{
    const QSize new_size(ui->spinBox_width->value(), ui->spinBox_height->value());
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
    QDialog::accept();
}
