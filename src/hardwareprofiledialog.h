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

/**
 * @file hardwareprofiledialog.h
 * @brief Dialog for selecting a project's target 8-bit retro hardware profile
 *        (C64 VIC-II, Atari 8-bit ANTIC/GTIA, C16/Plus4 TED, C128 VDC, ZX Spectrum).
 */

#pragma once

#include <QDialog>

#include "core/hardwareprofile.h"

class QCheckBox;
class QComboBox;
class QLabel;
class State;

/**
 * @brief Displays hardware specifications and authentic palette previews for each
 *        supported 8-bit platform and allows binding the project's `HardwarePlatform`.
 */
class HardwareProfileDialog : public QDialog {
    Q_OBJECT

public:
    explicit HardwareProfileDialog(const State* state, QWidget* parent = nullptr);
    ~HardwareProfileDialog() override = default;

    [[nodiscard]] vchar64::HardwarePlatform selectedPlatform() const noexcept;
    [[nodiscard]] bool applyPaletteRequested() const noexcept;

private slots:
    void onPlatformChanged(int index);

private:
    QComboBox* _platformCombo = nullptr;
    QLabel* _specsLabel = nullptr;
    QLabel* _palettePreviewLabel = nullptr;
    QCheckBox* _applyPaletteCheck = nullptr;
};
