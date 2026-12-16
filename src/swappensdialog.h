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

#ifndef VCHAR64_SWAPPENSDIALOG_H_
#define VCHAR64_SWAPPENSDIALOG_H_

#include <QComboBox>
#include <QDialog>

class State;

// Modal dialog for swapping pixel values between two VIC-II pens (`penA`,
// `penB`) across a target scope (`Active Tile`, `Selected Chars`, or
// `All Chars`).
class SwapPensDialog : public QDialog {
    Q_OBJECT

public:
    enum class Scope {
        kActiveTile = 0,
        kSelectedChars = 1,
        kAllChars = 2,
    };

    explicit SwapPensDialog(const State& state, bool hasCharSelection, QWidget* parent = nullptr);

    [[nodiscard]] int penA() const;
    [[nodiscard]] int penB() const;
    [[nodiscard]] Scope scope() const;

private:
    QComboBox* _comboPenA = nullptr;
    QComboBox* _comboPenB = nullptr;
    QComboBox* _comboScope = nullptr;
};

#endif // VCHAR64_SWAPPENSDIALOG_H_
