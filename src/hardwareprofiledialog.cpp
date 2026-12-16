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

#include <cstddef>
#include <vector>

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QString>
#include <QVBoxLayout>

#include "core/hardwareprofile.h"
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

    int active_index = 0;
    const std::vector<vchar64::HardwareProfile>& profiles = vchar64::AllHardwareProfiles();
    for (size_t i = 0U; i < profiles.size(); ++i) {
        _platformCombo->addItem(
            QString::fromLatin1(profiles[i].displayName),
            static_cast<int>(profiles[i].platform));
        if (profiles[i].platform == active_platform) {
            active_index = static_cast<int>(i);
        }
    }
    _platformCombo->setCurrentIndex(active_index);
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
    onPlatformChanged(active_index);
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
    const vchar64::HardwarePlatform platform = static_cast<vchar64::HardwarePlatform>(
        _platformCombo->itemData(index).toInt());
    const vchar64::HardwareProfile& profile = vchar64::GetHardwareProfile(platform);

    _specsLabel->setText(
        tr("<b>CPU:</b> %1 &nbsp;|&nbsp; <b>Screen:</b> %2x%3 chars &nbsp;|&nbsp; "
           "<b>Charset:</b> %4 glyphs<br>"
           "<b>Native Palette:</b> %5 colors &nbsp;|&nbsp; "
           "<b>Bit-7 PF Select:</b> %6 &nbsp;|&nbsp; <b>Bit-3 MC Gate:</b> %7")
            .arg(QString::fromLatin1(profile.cpuFamily))
            .arg(profile.defaultScreenChars.width())
            .arg(profile.defaultScreenChars.height())
            .arg(profile.defaultCharsetSize)
            .arg(profile.nativePaletteSize)
            .arg(profile.usesBit7ColorSelect ? tr("Yes") : tr("No"))
            .arg(profile.supportsMulticolorBit3 ? tr("Yes") : tr("No")));

    constexpr int kSwatchWidth = 28;
    constexpr int kSwatchHeight = 28;
    QPixmap strip(16 * kSwatchWidth, kSwatchHeight);
    strip.fill(Qt::transparent);
    QPainter painter(&strip);
    for (int i = 0; i < 16; ++i) {
        painter.fillRect(
            i * kSwatchWidth,
            0,
            kSwatchWidth,
            kSwatchHeight,
            profile.previewPalette16[static_cast<size_t>(i)]);
        painter.setPen(QColor(30, 30, 30));
        painter.drawRect(i * kSwatchWidth, 0, kSwatchWidth - 1, kSwatchHeight - 1);
    }
    _palettePreviewLabel->setPixmap(strip);
}
