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

#include "ui/dialoghelpers.h"

#include <algorithm>

#include <QColor>
#include <QLabel>
#include <QLatin1Char>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QWidget>

#include "selectcolordialog.h"
#include "state.h"

namespace vchar64::ui {

void ApplyMutedLabelPalette(QLabel* label)
{
    if (label == nullptr) {
        return;
    }
    QPalette palette = label->palette();
    QColor muted = palette.color(QPalette::WindowText);
    muted.setAlpha(175);
    palette.setColor(QPalette::WindowText, muted);
    label->setPalette(palette);
}

QIcon BuildColorSwatchIcon(
    const QColor& color,
    int width_px,
    int height_px,
    bool transparent_returns_empty)
{
    if (transparent_returns_empty && color.alpha() == 0) {
        return QIcon();
    }
    QPixmap pixmap(std::max(1, width_px), std::max(1, height_px));
    if (color.isValid()) {
        pixmap.fill(QColor(color.red(), color.green(), color.blue(), 255));
    } else {
        pixmap.fill(QColor(128, 128, 128));
    }
    QPainter painter(&pixmap);
    painter.setPen(QColor(0, 0, 0, 120));
    painter.drawRect(0, 0, pixmap.width() - 1, pixmap.height() - 1);
    return QIcon(pixmap);
}

QString FormatHexIndex(int index)
{
    return QStringLiteral("$%1").arg(index, 2, 16, QLatin1Char('0')).toUpper();
}

int ResolveOwningTileIndex(const State* state, int char_index, int bank_index) noexcept
{
    if (state == nullptr || char_index < 0) {
        return -1;
    }
    const int bank_count = std::max(1, state->bankCount());
    const int resolved_bank = (bank_index >= 0 && bank_index < bank_count)
        ? bank_index
        : std::clamp(state->activeBankIndex(), 0, bank_count - 1);
    const State::TileProperties tile_properties = state->tilePropertiesForBank(resolved_bank);
    const int chars_per_tile = std::max(1, tile_properties.size.width()) * std::max(1, tile_properties.size.height());
    if (tile_properties.layoutMode == State::TILE_LAYOUT_FORMULA && tile_properties.interleaved == 1 && chars_per_tile > 0) {
        const int candidate = char_index / chars_per_tile;
        if (candidate < state->maxTilesForBank(resolved_bank)) {
            return candidate;
        }
    }
    return -1;
}

bool PickLiveColorSwatch(
    QWidget* parent,
    uint8_t& target_color,
    bool restrict_low_eight,
    const std::function<void()>& on_preview_changed,
    bool force_refresh_on_unchanged_accept,
    const std::function<void()>& on_cancel_restore)
{
    const uint8_t previous_color = target_color;
    const SelectColorDialog::LivePickResult pick = SelectColorDialog::pickLiveColor(
        parent,
        previous_color,
        restrict_low_eight,
        [&target_color, &on_preview_changed](uint8_t next_color) {
            target_color = next_color;
            if (on_preview_changed) {
                on_preview_changed();
            }
        });

    if (pick.accepted) {
        target_color = pick.color;
        if (!pick.previewChanged && force_refresh_on_unchanged_accept && on_preview_changed) {
            on_preview_changed();
        }
        return true;
    }

    target_color = previous_color;
    if (on_cancel_restore) {
        on_cancel_restore();
    }
    if (pick.previewChanged && on_preview_changed) {
        on_preview_changed();
    }
    return false;
}

} // namespace vchar64::ui
