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

#ifndef VCHAR64_MATERIALPALETTEDIALOG_H_
#define VCHAR64_MATERIALPALETTEDIALOG_H_

#include <array>
#include <cstdint>
#include <vector>

#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>

#include "core/materialpalette.h"

class State;

// Modal dialog for editing the 16-entry `vchar64::MaterialPalette` (names,
// Material Vision colors, and ASM/C macro preview) and, when opened with a
// live `State*`, painting 4-bit material IDs directly across the active
// charset with live usage counts.
class MaterialPaletteDialog : public QDialog {
    Q_OBJECT

public:
    // Definitions-only mode (no charset painter).
    explicit MaterialPaletteDialog(
        const vchar64::MaterialPalette& initialPalette,
        QWidget* parent = nullptr);

    // Full Material Editor mode with live Charset Material Painter and usage counts.
    explicit MaterialPaletteDialog(
        const State* state,
        QWidget* parent = nullptr);
    ~MaterialPaletteDialog() override;

    [[nodiscard]] vchar64::MaterialPalette resultPalette() const;
    [[nodiscard]] const std::vector<uint8_t>& resultCharMaterials() const noexcept { return _workingCharMaterials; }
    [[nodiscard]] bool hasEditedCharMaterials() const noexcept;

private:
    class CharsetPainterWidget;

    void buildUi();
    void setActiveMaterial(int materialId);
    void applyPresetPalette(const vchar64::MaterialPalette& preset);
    void paintCharMaterial(int charIndex, uint8_t materialId);
    void clearActiveMaterialFromCharset();
    void syncRow(int id);
    void syncAllRows();
    void syncUsageCountsAndDuplicates();
    void syncBrushBanner();
    void syncHoverStatus(int charIndex);

    QPointer<const State> _state;
    vchar64::MaterialPalette _workingPalette;
    std::vector<uint8_t> _initialCharMaterials;
    std::vector<uint8_t> _workingCharMaterials;
    int _activeMaterialId = 1;
    int _hoveredCharIndex = -1;

    std::array<QPushButton*, vchar64::MaterialPalette::kMaterialCount> _selectButtons { };
    std::array<QPushButton*, vchar64::MaterialPalette::kMaterialCount> _colorButtons { };
    std::array<QLineEdit*, vchar64::MaterialPalette::kMaterialCount> _nameEdits { };
    std::array<QLabel*, vchar64::MaterialPalette::kMaterialCount> _macroLabels { };
    std::array<QLabel*, vchar64::MaterialPalette::kMaterialCount> _countLabels { };

    QLabel* _brushSwatchLabel = nullptr;
    QLabel* _brushInfoLabel = nullptr;
    QCheckBox* _isolateCheck = nullptr;
    QPushButton* _clearBrushCharsBtn = nullptr;
    QLabel* _hoverStatusLabel = nullptr;
    CharsetPainterWidget* _charsetPainter = nullptr;
};

#endif // VCHAR64_MATERIALPALETTEDIALOG_H_
