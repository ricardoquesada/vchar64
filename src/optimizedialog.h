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

#pragma once

#include <memory>
#include <optional>

#include <QDialog>

#include "core/assetoptimizer.h"

namespace Ui {
class OptimizeDialog;
}

class State;

/**
 * @brief Modal dialog for configuring and live-previewing lossless asset optimization.
 */
class OptimizeDialog : public QDialog {
    Q_OBJECT

public:
    /**
     * @brief Constructs the dialog and computes initial dry-run metrics from `state`.
     * @param state Non-owning read-only document model (`nullptr` disables `OK` and clears stats).
     * @param parent Optional parent widget.
     */
    explicit OptimizeDialog(const State* state, QWidget* parent = nullptr);
    ~OptimizeDialog() override;

    /** @brief Returns the user-selected optimization options (sanitized for the active color mode). */
    [[nodiscard]] vchar64::AssetOptimizationOptions options() const;
    /**
     * @brief Moves out the latest dry-run optimization plan computed by the live preview.
     *
     * Allows `MainWindow` to apply the already-planned snapshot on acceptance without
     * running `vchar64::planAssetOptimization()` a second time.
     */
    [[nodiscard]] std::optional<vchar64::AssetOptimizationPlan> takePlannedResult() noexcept;

private:
    void populateSortComboBox();
    [[nodiscard]] vchar64::AssetOptimizationOptions currentOptions() const;
    void updatePreview();

    std::unique_ptr<Ui::OptimizeDialog> _ui;
    const State* _state = nullptr; // non-owning read-only document ref
    std::optional<vchar64::AssetOptimizationPlan> _cachedPlan;
};
