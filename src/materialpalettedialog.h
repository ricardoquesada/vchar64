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
 * @file materialpalettedialog.h
 * @brief Modal dialog for editing the 16 named & color-coded C64 character material definitions.
 */

#pragma once

#include <array>

#include <QDialog>

#include "core/materialpalette.h"

class QLabel;
class QLineEdit;
class QPushButton;

/**
 * @brief Edits the 16-entry `vchar64::MaterialPalette` (names, Material Vision colors, and ASM/C macro preview).
 */
class MaterialPaletteDialog : public QDialog {
    Q_OBJECT

public:
    explicit MaterialPaletteDialog(
        const vchar64::MaterialPalette& initialPalette,
        QWidget* parent = nullptr);

    [[nodiscard]] vchar64::MaterialPalette resultPalette() const;

private:
    void syncRow(int id);
    void syncAllRows();

    vchar64::MaterialPalette _workingPalette;
    std::array<QPushButton*, vchar64::MaterialPalette::kMaterialCount> _colorButtons { };
    std::array<QLineEdit*, vchar64::MaterialPalette::kMaterialCount> _nameEdits { };
    std::array<QLabel*, vchar64::MaterialPalette::kMaterialCount> _macroLabels { };
};
