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

#include "hardwareprofiledialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QVBoxLayout>

#include "state.h"

HardwareProfileDialog::HardwareProfileDialog(const State* state, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Target Hardware Profile"));
    resize(480, 260);

    QVBoxLayout* const root = new QVBoxLayout(this);

    QHBoxLayout* const row = new QHBoxLayout();
    row->addWidget(new QLabel(tr("Target Machine:"), this));
    _platformCombo = new QComboBox(this);
    const vchar64::HardwarePlatform active_platform = (state != nullptr)
        ? state->hardwarePlatform()
        : vchar64::HardwarePlatform::kC64VicII;

    int active_idx = 0;
    const std::vector<vchar64::HardwareProfile>& profiles = vchar64::AllHardwareProfiles();
    for (size_t i = 0U; i < profiles.size(); ++i) {
        _platformCombo->addItem(
            QString::fromLatin1(profiles[i].displayName),
            static_cast<int>(profiles[i].platform));
        if (profiles[i].platform == active_platform) {
            active_idx = static_cast<int>(i);
        }
    }
    _platformCombo->setCurrentIndex(active_idx);
    row->addWidget(_platformCombo, 1);
    root->addLayout(row);

    _specsLabel = new QLabel(this);
    _specsLabel->setWordWrap(true);
    root->addWidget(_specsLabel);

    _palettePreviewLabel = new QLabel(this);
    _palettePreviewLabel->setFixedHeight(36);
    root->addWidget(_palettePreviewLabel);

    _applyPaletteCheck = new QCheckBox(
        tr("Apply target machine's 16-color preview palette immediately"),
        this);
    _applyPaletteCheck->setChecked(true);
    root->addWidget(_applyPaletteCheck);

    QDialogButtonBox* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    connect(_platformCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &HardwareProfileDialog::onPlatformChanged);
    onPlatformChanged(active_idx);
}

vchar64::HardwarePlatform HardwareProfileDialog::selectedPlatform() const noexcept
{
    return static_cast<vchar64::HardwarePlatform>(_platformCombo->currentData().toInt());
}

bool HardwareProfileDialog::applyPaletteRequested() const noexcept
{
    return _applyPaletteCheck->isChecked();
}

void HardwareProfileDialog::onPlatformChanged(int index)
{
    if (index < 0) {
        return;
    }
    const auto platform = static_cast<vchar64::HardwarePlatform>(_platformCombo->itemData(index).toInt());
    const vchar64::HardwareProfile& p = vchar64::GetHardwareProfile(platform);

    _specsLabel->setText(
        tr("<b>CPU:</b> %1 &nbsp;|&nbsp; <b>Screen:</b> %2x%3 chars &nbsp;|&nbsp; "
           "<b>Charset:</b> %4 glyphs<br>"
           "<b>Native Palette:</b> %5 colors &nbsp;|&nbsp; "
           "<b>Bit-7 PF Select:</b> %6 &nbsp;|&nbsp; <b>Bit-3 MC Gate:</b> %7")
            .arg(QString::fromLatin1(p.cpuFamily))
            .arg(p.defaultScreenChars.width())
            .arg(p.defaultScreenChars.height())
            .arg(p.defaultCharsetSize)
            .arg(p.nativePaletteSize)
            .arg(p.usesBit7ColorSelect ? tr("Yes") : tr("No"))
            .arg(p.supportsMulticolorBit3 ? tr("Yes") : tr("No")));

    constexpr int kSwatchW = 28;
    constexpr int kSwatchH = 28;
    QPixmap strip(16 * kSwatchW, kSwatchH);
    strip.fill(Qt::transparent);
    QPainter painter(&strip);
    for (int i = 0; i < 16; ++i) {
        painter.fillRect(i * kSwatchW, 0, kSwatchW, kSwatchH, p.previewPalette16[static_cast<size_t>(i)]);
        painter.setPen(QColor(30, 30, 30));
        painter.drawRect(i * kSwatchW, 0, kSwatchW - 1, kSwatchH - 1);
    }
    _palettePreviewLabel->setPixmap(strip);
}
