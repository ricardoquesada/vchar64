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
#include <cstdint>
#include <functional>

#include <QAbstractSpinBox>
#include <QColor>
#include <QDialog>
#include <QEvent>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLatin1Char>
#include <QLineEdit>
#include <QObject>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QString>
#include <QWidget>
#include <Qt>

#include "selectcolordialog.h"
#include "state.h"

namespace {

// Consumes unmodified Return/Enter key events propagating from focused line
// edits or spin boxes to the enclosing QDialog so committing a field edit does
// not trigger the dialog's default button.
class InputReturnKeyGuard final : public QObject {
public:
    explicit InputReturnKeyGuard(QDialog* dialog)
        : QObject(dialog)
        , _dialog(dialog)
    {
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == _dialog && event != nullptr && event->type() == QEvent::KeyPress) {
            const auto* const key_event = static_cast<const QKeyEvent*>(event);
            const int key = key_event->key();
            const bool is_return_key = (key == Qt::Key_Return || key == Qt::Key_Enter);
            const bool has_submit_modifier = (key_event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)) != 0;
            if (is_return_key && !has_submit_modifier) {
                QWidget* const focused = _dialog->focusWidget();
                if (qobject_cast<QLineEdit*>(focused) != nullptr
                    || qobject_cast<QAbstractSpinBox*>(focused) != nullptr) {
                    event->accept();
                    return true;
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QDialog* _dialog = nullptr;
};

} // namespace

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
    const int char_count = state->activeCharCountForBank(resolved_bank);
    if (char_count <= 0 || char_index >= char_count) {
        return -1;
    }

    const State::TileProperties tile_properties = state->tilePropertiesForBank(resolved_bank);
    if (tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        const int target_effective_char = state->effectiveCharIndexForBank(resolved_bank, char_index);
        const int total_tiles = state->maxTilesForBank(resolved_bank);
        const int tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
        const int tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
        for (int tile_index = 0; tile_index < total_tiles; ++tile_index) {
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int sub_char = state->getTileCharIndexForBank(resolved_bank, tile_index, sub_x, sub_y);
                    if (sub_char >= 0
                        && state->effectiveCharIndexForBank(resolved_bank, sub_char) == target_effective_char) {
                        return tile_index;
                    }
                }
            }
        }
        return -1;
    }

    const int candidate = State::formulaTileFromCharIndex(tile_properties, char_index, char_count);
    if (candidate >= 0 && candidate < state->maxTilesForBank(resolved_bank)) {
        return candidate;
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

void InstallInputReturnKeyGuard(QDialog* dialog)
{
    if (dialog == nullptr) {
        return;
    }
    const QString guard_name = QStringLiteral("_vchar64InputReturnKeyGuard");
    if (dialog->findChild<QObject*>(guard_name, Qt::FindDirectChildrenOnly) != nullptr) {
        return;
    }
    auto* const guard = new InputReturnKeyGuard(dialog);
    guard->setObjectName(guard_name);
    dialog->installEventFilter(guard);
}

} // namespace vchar64::ui
