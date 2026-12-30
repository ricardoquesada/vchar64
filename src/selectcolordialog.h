/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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

#ifndef VCHAR64_SELECTCOLORDIALOG_H_
#define VCHAR64_SELECTCOLORDIALOG_H_

#include <array>
#include <cstdint>
#include <functional>

#include <QDialog>

namespace Ui {
class SelectColorDialog;
}

class ColorRectWidget;

// Modal 16-swatch C64 color picker dialog presenting all 16 VIC-II palette
// colors (0..15), used during Koala $D02x overrides.
//
// Displays 16 ColorRectWidget swatches rendered with the active VIC-II palette
// and emits live colorSelected(int) previews whenever the user clicks a swatch.
class SelectColorDialog : public QDialog {
    Q_OBJECT

public:
    // Outcome of pickLiveColor() describing whether OK was pressed and whether
    // preview ran.
    struct LivePickResult {
        bool accepted = false;
        uint8_t color = 0U;
        bool previewChanged = false;
    };

    explicit SelectColorDialog(QWidget* parent = nullptr);
    ~SelectColorDialog() override;

    // Restricts selectable swatches to `[0, count)` (clamped to `[1, 16]`),
    // disabling and dimming out-of-range swatches.
    void setMaxSelectableColors(int count);

    // Highlights colorIndex (`0.._maxSelectableColors - 1`) and emits
    // colorSelected() when changed.
    void setCurrentColor(int colorIndex);

    // Returns the currently highlighted C64 color index (0..15, or -1 if
    // unset).
    [[nodiscard]] int getSelectedColor() const noexcept;

    // Runs a modal color picker with deduplicated live preview callbacks.
    // Masks selections to 0..7 when maskToTextMulticolor is true (or 0..15
    // otherwise) and invokes onPreview(color) only when the effective masked
    // color actually changes.
    [[nodiscard]] static LivePickResult pickLiveColor(
        QWidget* parent,
        uint8_t initialColor,
        bool maskToTextMulticolor,
        const std::function<void(uint8_t)>& onPreview);

signals:
    void colorSelected(int colorIndex);

protected:
    void mousePressEvent(QMouseEvent* event) override;

private:
    Ui::SelectColorDialog* ui = nullptr;
    int _selectedColor = -1;
    int _maxSelectableColors = 16;
    std::array<ColorRectWidget*, 16> _widgets { };
};

#endif // VCHAR64_SELECTCOLORDIALOG_H_
