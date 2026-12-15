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
 * @file vicespritestab.h
 * @brief VICE Snapshot Studio Tab 4: Active VIC-II (`0..7`) & RAM Bank
 *        (`1..256`) Hardware Sprites browser (`vchar64_ui`).
 *
 * Passively synchronized from `vchar64::vice::ViceRipSession` under
 * `QSignalBlocker`, preserving `spriteListWidget` (`QListView::Static`),
 * Shift-click range toggling, visual-key icon caching, bulk selection buttons,
 * overlay pairing, linked map entities toggle (hidden in `kSpritesOnly`), and
 * clickable `$D025`/`$D026` multicolor swatches.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <QWidget>

#include "vice/viceripper.h"

class ColorRectWidget;
class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QRadioButton;
class QSlider;
class QSpinBox;

namespace vchar64::vice {
class ViceRipSession;
} // namespace vchar64::vice

/**
 * @brief Workspace Tab 4 hosting Active VIC-II / RAM Bank sprite source controls,
 *        scrollable 1..256 sprite icon grid with checkboxes & Shift-click range
 *        select, and clickable `$D025`/`$D026` swatches.
 */
class ViceSpritesTab : public QWidget {
    Q_OBJECT

public:
    explicit ViceSpritesTab(bool spritesOnlyMode, QWidget* parent = nullptr);
    ~ViceSpritesTab() override;

    /**
     * @brief Passively synchronizes controls, swatches, and `spriteListWidget` from `session`.
     *
     * Always synchronizes `_selectionMask` and `_cachedMeta` so footer counts and
     * accept-without-opening-Tab-4 remain exact, while deferring widget row and
     * `QPixmap` icon rebuilds whenever `tabVisible == false` until
     * `flushDeferredVisualRefresh()` is invoked.
     */
    void syncFromSession(
        const vchar64::vice::ViceRipSession& session,
        uint64_t snapshotRevision,
        bool validSnapshot,
        bool tabVisible);

    /** @brief Flushes any deferred sprite row/icon rebuild when Tab 4 becomes active. */
    void flushDeferredVisualRefresh(
        const vchar64::vice::ViceRipSession& session,
        uint64_t snapshotRevision);

    /** @brief Syncs `tab3EntitiesCheck` checked/enabled state with the footer checkbox. */
    void setEntitiesCheckState(bool checked, bool enabled);

    /** @brief Updates the `"Selected: X / Y sprites"` summary counter label. */
    void setSelectionCount(size_t selectedCount, size_t totalCount);

    /** @brief Clears the sprite grid and visual cache when no valid snapshot is loaded. */
    void clearSprites();

signals:
    /** @brief Emitted when switching between Active VIC (`kActiveVicSprites`) and RAM Bank (`kRamBank`). */
    void spriteSourceChanged(vchar64::vice::ViceSpriteRipMode mode);
    /** @brief Emitted synchronously on discrete RAM Bank address changes. */
    void spriteBankAddressChanged(int address);
    /** @brief Emitted continuously while dragging `spriteBankSlider`. */
    void spriteBankAddressDragged(int address);
    /** @brief Emitted on slider release so pending syncs flush immediately. */
    void addressDragFinished();
    /** @brief Emitted when RAM Bank sprite count (`1..256`) changes. */
    void spriteCountChanged(int count);
    /** @brief Emitted when RAM Bank Multicolor checkbox toggles. */
    void spriteMulticolorToggled(bool multicolor);
    /** @brief Emitted when `autoPairOverlaysCheck` toggles. */
    void autoPairOverlaysToggled(bool enabled);
    /** @brief Emitted when `tab3EntitiesCheck` toggles. */
    void entitiesCheckToggled(bool checked);
    /** @brief Emitted whenever the user checks/unchecks sprites or uses bulk selection buttons. */
    void spriteSelectionMaskChanged(const std::vector<bool>& mask);
    /** @brief Emitted when `$D025` (`0`) or `$D026` (`1`) swatch is clicked. */
    void spriteSwatchClicked(int mcSlot);

private slots:
    void onSpriteStepChanged(int index);
    void onSpriteItemChanged(QListWidgetItem* item);
    void onSelectAllSprites();
    void onSelectNonEmptySprites();
    void onClearSprites();

private:
    struct SpriteSourceKey {
        uint64_t snapshotRevision = 0U;
        int ramBank = 0;
        vchar64::vice::ViceSpriteRipMode sourceMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
        uint16_t screenRamAddr = 0x0400U;
        uint16_t bankAddr = 0x2000U;
        int spriteCount = 16;
        bool autoPair = true;

        [[nodiscard]] bool operator==(const SpriteSourceKey&) const = default;
    };

    struct SpriteVisualKey {
        SpriteSourceKey sourceKey;
        bool ramMulticolor = false;
        uint8_t bgColor = 0U;
        uint8_t spriteMc0 = 0U;
        uint8_t spriteMc1 = 0U;

        [[nodiscard]] bool operator==(const SpriteVisualKey&) const = default;
    };

    void buildUi();
    void connectSignals();
    void rebuildSpriteListItems(const vchar64::vice::ViceRipSession& session, uint8_t bgColor);

    bool _spritesOnlyMode = false;
    bool _validSnapshot = false;
    bool _hasVisualKey = false;
    bool _visualRefreshDeferred = false;
    SpriteVisualKey _lastVisualKey { };
    std::vector<bool> _selectionMask;
    std::vector<vchar64::vice::ViceSpriteMeta> _cachedMeta;
    int _lastToggledSpriteRow = -1;

    QRadioButton* _spriteSourceActiveRadio = nullptr;
    QRadioButton* _spriteSourceRamRadio = nullptr;
    QSpinBox* _spriteBankAddrSpin = nullptr;
    QSpinBox* _spriteCountSpin = nullptr;
    QCheckBox* _spriteMulticolorCheck = nullptr;
    QSlider* _spriteBankSlider = nullptr;
    QComboBox* _spriteStepCombo = nullptr;
    QPushButton* _selectAllSpritesBtn = nullptr;
    QPushButton* _selectNonEmptySpritesBtn = nullptr;
    QPushButton* _clearSpritesBtn = nullptr;
    QListWidget* _spriteListWidget = nullptr;
    QCheckBox* _autoPairOverlaysCheck = nullptr;
    QCheckBox* _tab3EntitiesCheck = nullptr;
    ColorRectWidget* _swatchSpriteMc0 = nullptr;
    ColorRectWidget* _swatchSpriteMc1 = nullptr;
    QLabel* _spriteSelectionCountLabel = nullptr;
};
