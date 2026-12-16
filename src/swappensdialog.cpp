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

// Modal dialog for swapping pixel values between two VIC-II pens.

#include "swappensdialog.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QString>
#include <QVBoxLayout>

#include "state.h"

SwapPensDialog::SwapPensDialog(const State& state, bool has_char_selection, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Swap Pens"));

    auto* const layout = new QVBoxLayout(this);
    auto* const form = new QFormLayout();

    _comboPenA = new QComboBox(this);
    _comboPenB = new QComboBox(this);

    const auto add_pen = [&](const QString& label, int pen_id) {
        _comboPenA->addItem(label, pen_id);
        _comboPenB->addItem(label, pen_id);
    };

    if (state.isAnyMulticolorMode()) {
        add_pen(tr("Background (00)"), State::PEN_BACKGROUND);
        add_pen(
            state.isBitmapMulticolorMode() ? tr("Screen Hi (01)") : tr("Multicolor #1 (01)"),
            State::PEN_MULTICOLOR1);
        add_pen(
            state.isBitmapMulticolorMode() ? tr("Screen Lo (10)") : tr("Multicolor #2 (10)"),
            State::PEN_MULTICOLOR2);
        add_pen(tr("Foreground (11)"), State::PEN_FOREGROUND);
        _comboPenA->setCurrentIndex(1);
        _comboPenB->setCurrentIndex(2);
    } else if (state.isBitmapHiResMode()) {
        add_pen(tr("Screen Lo / BG (0)"), State::PEN_MULTICOLOR2);
        add_pen(tr("Screen Hi / FG (1)"), State::PEN_MULTICOLOR1);
        _comboPenA->setCurrentIndex(0);
        _comboPenB->setCurrentIndex(1);
    } else {
        add_pen(tr("Background (0)"), State::PEN_BACKGROUND);
        add_pen(tr("Foreground (1)"), State::PEN_FOREGROUND);
        _comboPenA->setCurrentIndex(0);
        _comboPenB->setCurrentIndex(1);
    }

    _comboScope = new QComboBox(this);
    _comboScope->addItem(tr("Active Tile"), static_cast<int>(Scope::kActiveTile));
    if (has_char_selection) {
        _comboScope->addItem(tr("Selected Characters"), static_cast<int>(Scope::kSelectedChars));
    }
    _comboScope->addItem(tr("Entire Charset"), static_cast<int>(Scope::kAllChars));

    form->addRow(tr("Pen A:"), _comboPenA);
    form->addRow(tr("Pen B:"), _comboPenB);
    form->addRow(tr("Scope:"), _comboScope);
    layout->addLayout(form);

    auto* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

int SwapPensDialog::penA() const
{
    return _comboPenA->currentData().toInt();
}

int SwapPensDialog::penB() const
{
    return _comboPenB->currentData().toInt();
}

SwapPensDialog::Scope SwapPensDialog::scope() const
{
    return static_cast<Scope>(_comboScope->currentData().toInt());
}
