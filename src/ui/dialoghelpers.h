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

#ifndef VCHAR64_UI_DIALOGHELPERS_H_
#define VCHAR64_UI_DIALOGHELPERS_H_

// Shared dialog UI helper primitives for styling muted helper text, rendering
// native color swatch icons, formatting hexadecimal indices, resolving owning
// tile colors, running live-preview palette color pickers, and guarding input
// Return/Enter key propagation in modal dialogs (`vchar64_ui`).

#include <cstdint>
#include <functional>

#include <QColor>
#include <QIcon>
#include <QString>

QT_BEGIN_NAMESPACE
class QDialog;
class QLabel;
class QWidget;
QT_END_NAMESPACE

class State;

namespace vchar64::ui {

// Styles `label` with a readable secondary foreground color derived from the
// active palette's `WindowText` (high contrast on both dark and light themes).
void ApplyMutedLabelPalette(QLabel* label);

// Renders a bordered solid color swatch icon for a native `QPushButton` without
// overriding platform button chrome. When `transparentReturnsEmpty` is true and
// `color.alpha() == 0`, returns an empty `QIcon`.
[[nodiscard]] QIcon BuildColorSwatchIcon(
    const QColor& color,
    int widthPx,
    int heightPx,
    bool transparentReturnsEmpty = false);

// Formats a non-negative 8-bit or 16-bit index as uppercase `$XX` (at least 2
// hex digits).
[[nodiscard]] QString FormatHexIndex(int index);

// Resolves an owning tile index for `charIndex` on `bankIndex` (`-1` = active
// bank) so charset thumbnails and hover readouts reflect each tile's authentic
// Color RAM foreground color. For Formulaic linear, interleaved, and 2D Sheet
// layouts, delegates to `State::formulaTileFromCharIndex()` (clamping trailing
// non-multiple characters to the last tile, matching
// `DocumentImageRenderer::renderCharset()`). For Arbitrary layout, returns the
// lowest referencing tile matching the effective character slot, or `-1` when
// unreferenced or out of range.
[[nodiscard]] int ResolveOwningTileIndex(
    const State* state,
    int charIndex,
    int bankIndex = -1) noexcept;

// Opens `SelectColorDialog::pickLiveColor()` bound to `targetColor`, invoking
// `onPreviewChanged` on live swatch hover/clicks, restoring `targetColor` on
// cancel, and invoking `onCancelRestore` (if set) when canceled. Returns true
// when the user accepted the picked color.
bool PickLiveColorSwatch(
    QWidget* parent,
    uint8_t& targetColor,
    bool restrictLowEight,
    const std::function<void()>& onPreviewChanged,
    bool forceRefreshOnUnchangedAccept = false,
    const std::function<void()>& onCancelRestore = { });

// Installs an idempotent, dialog-owned event filter on `dialog` that consumes
// unmodified Return/Enter (including keypad Enter) key presses bubbling up from
// focused `QLineEdit` or `QAbstractSpinBox` children after they commit edits,
// preventing `QDialog` from activating its default accept button unexpectedly.
// Return/Enter with Control or Meta modifiers passes through unchanged.
void InstallInputReturnKeyGuard(QDialog* dialog);

} // namespace vchar64::ui

#endif // VCHAR64_UI_DIALOGHELPERS_H_
