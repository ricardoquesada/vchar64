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

#ifndef VCHAR64_OPTIMIZEDIALOG_H_
#define VCHAR64_OPTIMIZEDIALOG_H_

#include <memory>
#include <optional>

#include <QDialog>
#include <QPointer>

#include "core/assetoptimizer.h"

namespace Ui {
class OptimizeDialog;
}

class QCheckBox;
class State;

// Modal dialog for configuring and live-previewing lossless asset optimization.
class OptimizeDialog : public QDialog {
    Q_OBJECT

public:
    // Constructs the dialog and computes initial dry-run metrics from state.
    // state is a non-owning read-only document model; nullptr disables OK and
    // clears stats.
    explicit OptimizeDialog(const State* state, QWidget* parent = nullptr);
    ~OptimizeDialog() override;

    // Returns the user-selected optimization options, sanitized for the active
    // color mode.
    [[nodiscard]] vchar64::AssetOptimizationOptions options() const;
    // Moves out the latest dry-run optimization plan computed by the live
    // preview so MainWindow can apply the already-planned snapshot on
    // acceptance without running vchar64::planAssetOptimization() a second
    // time.
    [[nodiscard]] std::optional<vchar64::AssetOptimizationPlan> takePlannedResult() noexcept;

private:
    [[nodiscard]] bool supportsTileColorSort() const;
    void populateSortComboBox();
    void updateSortComboEnabledStates();
    [[nodiscard]] vchar64::AssetOptimizationOptions currentOptions() const;
    void updatePreview();

    std::unique_ptr<Ui::OptimizeDialog> _ui;
    QPointer<const State> _state; // Non-owning read-only document reference.
    QCheckBox* _checkBoxAllBanks = nullptr;
    std::optional<vchar64::AssetOptimizationPlan> _cachedPlan;
};

#endif // VCHAR64_OPTIMIZEDIALOG_H_
