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

// ViceSpritesTab implementation: Workspace Tab 4 hosting Active VIC-II (0..7)
// and RAM Bank (1..256) hardware sprite browsing, Shift-click range selection,
// visual-key icon caching, overlay pairing, and clickable $D025/$D026 swatches.

#include "vice_ui/vicespritestab.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QAbstractItemView>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QListView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QSignalBlocker>
#include <QSize>
#include <QSlider>
#include <QSpinBox>
#include <QString>
#include <QVBoxLayout>

#include "colorrectwidget.h"
#include "core/spritebank.h"
#include "palette.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice_ui/viceuicommon.h"

namespace {

using vchar64::vice::ui::FormatHex2;
using vchar64::vice::ui::FormatHex4;
using vchar64::vice::ui::MakeHexSpinBox;
using vchar64::vice::ui::MakeSwatchWidget;

constexpr int kSpriteIconWidthPx = vchar64::HardwareSprite::kWidthPx * 2; // 48
constexpr int kSpriteIconHeightPx = vchar64::HardwareSprite::kHeightPx * 2; // 42

// Renders a 2x nearest-neighbor (48x42) icon for one sprite in Tab 4's grid.
[[nodiscard]] QIcon RenderSpriteListIcon(
    const vchar64::SpriteBank& bank,
    size_t sprite_index,
    uint8_t bg_color_index)
{
    QPixmap pixmap(kSpriteIconWidthPx, kSpriteIconHeightPx);
    pixmap.fill(Palette::getColor(static_cast<int>(bg_color_index & 0x0FU)));

    const bool include_overlay = true;
    const QImage sprite_image = vchar64::RenderSpriteImage(
        bank,
        static_cast<int>(sprite_index),
        include_overlay);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(QRect(0, 0, kSpriteIconWidthPx, kSpriteIconHeightPx), sprite_image);
    painter.setPen(QColor(150, 165, 185, 160));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(0, 0, kSpriteIconWidthPx - 1, kSpriteIconHeightPx - 1);
    painter.end();

    return QIcon(pixmap);
}

} // namespace

ViceSpritesTab::ViceSpritesTab(bool sprites_only_mode, QWidget* parent)
    : QWidget(parent)
    , _spritesOnlyMode(sprites_only_mode)
{
    buildUi();
    connectSignals();
}

ViceSpritesTab::~ViceSpritesTab() = default;

void ViceSpritesTab::syncFromSession(
    const vchar64::vice::ViceRipSession& session,
    uint64_t snapshot_revision,
    bool valid_snapshot,
    bool tab_visible)
{
    _validSnapshot = valid_snapshot;

    const vchar64::vice::ViceRipConfig& cfg = session.config();
    const bool is_ram_bank = (cfg.spriteMode == vchar64::vice::ViceSpriteRipMode::kRamBank);

    {
        const QSignalBlocker b_act(_spriteSourceActiveRadio);
        const QSignalBlocker b_ram(_spriteSourceRamRadio);
        const QSignalBlocker b_addr(_spriteBankAddrSpin);
        const QSignalBlocker b_slider(_spriteBankSlider);
        const QSignalBlocker b_cnt(_spriteCountSpin);
        const QSignalBlocker b_mc(_spriteMulticolorCheck);
        const QSignalBlocker b_pair(_autoPairOverlaysCheck);

        _spriteSourceRamRadio->setChecked(is_ram_bank);
        _spriteSourceActiveRadio->setChecked(!is_ram_bank);
        _spriteBankAddrSpin->setValue(std::clamp(static_cast<int>(cfg.spriteBankAddress), 0, 0xFFFF));
        _spriteBankSlider->setValue(std::clamp(static_cast<int>(cfg.spriteBankAddress), 0, 0xFFFF));
        _spriteCountSpin->setValue(std::clamp(cfg.spriteCount, 1, 256));
        _spriteMulticolorCheck->setChecked(cfg.spriteBankMulticolor);
        _autoPairOverlaysCheck->setChecked(cfg.autoPairSpriteOverlays);
    }

    const std::array<uint8_t, 64> vic_regs = session.effectiveVicRegisters();
    const uint8_t bg_color = static_cast<uint8_t>(vic_regs[0x21U] & 0x0FU);
    const uint8_t mc0_color = static_cast<uint8_t>(vic_regs[0x25U] & 0x0FU);
    const uint8_t mc1_color = static_cast<uint8_t>(vic_regs[0x26U] & 0x0FU);
    _swatchSpriteMc0->setColorIndex(static_cast<int>(mc0_color));
    _swatchSpriteMc1->setColorIndex(static_cast<int>(mc1_color));

    const vchar64::SpriteBank& ripped_sprites = session.rippedSprites();
    const size_t sprite_count = ripped_sprites.sprites.size();
    const bool has_sprites = valid_snapshot && (sprite_count > 0U);

    _spriteSourceActiveRadio->setEnabled(valid_snapshot);
    _spriteSourceRamRadio->setEnabled(valid_snapshot);
    _spriteBankAddrSpin->setEnabled(valid_snapshot && is_ram_bank);
    _spriteCountSpin->setEnabled(valid_snapshot && is_ram_bank);
    _spriteMulticolorCheck->setEnabled(valid_snapshot && is_ram_bank);
    _spriteBankSlider->setEnabled(valid_snapshot && is_ram_bank);
    _spriteStepCombo->setEnabled(valid_snapshot && is_ram_bank);
    _selectAllSpritesBtn->setEnabled(has_sprites);
    _selectNonEmptySpritesBtn->setEnabled(has_sprites);
    _clearSpritesBtn->setEnabled(has_sprites);
    _autoPairOverlaysCheck->setEnabled(valid_snapshot && !is_ram_bank);
    _swatchSpriteMc0->setEnabled(valid_snapshot);
    _swatchSpriteMc1->setEnabled(valid_snapshot);

    if (!valid_snapshot) {
        clearSprites();
        return;
    }

    // Sync local selection mask and metadata snapshot from the session.
    const std::vector<bool>& session_mask = session.spriteSelectionMask();
    _selectionMask.assign(sprite_count, true);
    const size_t copy_count = std::min(sprite_count, session_mask.size());
    for (size_t sprite_index = 0U; sprite_index < copy_count; ++sprite_index) {
        _selectionMask[sprite_index] = session_mask[sprite_index];
    }
    _cachedMeta = session.rippedSpriteMeta();

    SpriteSourceKey source_key;
    source_key.snapshotRevision = snapshot_revision;
    source_key.ramBank = cfg.ramBank;
    source_key.sourceMode = is_ram_bank
        ? vchar64::vice::ViceSpriteRipMode::kRamBank
        : vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
    if (is_ram_bank) {
        source_key.bankAddr = cfg.spriteBankAddress;
        source_key.spriteCount = cfg.spriteCount;
    } else {
        source_key.screenRamAddr = cfg.screenRamAddress;
        source_key.autoPair = cfg.autoPairSpriteOverlays;
    }

    SpriteVisualKey next_visual_key;
    next_visual_key.sourceKey = source_key;
    next_visual_key.ramMulticolor = is_ram_bank && cfg.spriteBankMulticolor;
    next_visual_key.bgColor = bg_color;
    next_visual_key.spriteMc0 = mc0_color;
    next_visual_key.spriteMc1 = mc1_color;

    const bool source_changed = !_hasVisualKey || (_lastVisualKey.sourceKey != source_key);
    const bool list_count_matches = (_spriteListWidget->count() == static_cast<int>(sprite_count));

    if (_hasVisualKey && (_lastVisualKey == next_visual_key) && list_count_matches) {
        _visualRefreshDeferred = false;
        // Keep check states synced if changed externally (e.g. Undo Last Auto-Apply).
        const QSignalBlocker list_blocker(_spriteListWidget);
        for (size_t sprite_index = 0U; sprite_index < sprite_count; ++sprite_index) {
            if (QListWidgetItem* const item = _spriteListWidget->item(static_cast<int>(sprite_index))) {
                item->setCheckState(_selectionMask[sprite_index] ? Qt::Checked : Qt::Unchecked);
            }
        }
        return;
    }

    // Defer rebuilding up to 256 widget rows and QPixmap icons whenever Tab 4 is
    // hidden (even on source changes) while keeping _selectionMask and _cachedMeta
    // synchronized so footer counts and accept-without-opening-Tab-4 stay exact.
    if (!tab_visible) {
        if (source_changed) {
            _lastToggledSpriteRow = -1;
        }
        if (!source_changed && list_count_matches) {
            const QSignalBlocker list_blocker(_spriteListWidget);
            for (size_t sprite_index = 0U; sprite_index < sprite_count; ++sprite_index) {
                if (QListWidgetItem* const item = _spriteListWidget->item(static_cast<int>(sprite_index))) {
                    item->setCheckState(_selectionMask[sprite_index] ? Qt::Checked : Qt::Unchecked);
                }
            }
        }
        _visualRefreshDeferred = true;
        return;
    }

    if (source_changed) {
        _lastToggledSpriteRow = -1;
    }
    _lastVisualKey = next_visual_key;
    _hasVisualKey = true;
    _visualRefreshDeferred = false;
    rebuildSpriteListItems(session, bg_color);
}

void ViceSpritesTab::flushDeferredVisualRefresh(
    const vchar64::vice::ViceRipSession& session,
    uint64_t snapshot_revision)
{
    if (!_visualRefreshDeferred || !_validSnapshot) {
        return;
    }
    const bool tab_visible = true;
    syncFromSession(session, snapshot_revision, _validSnapshot, tab_visible);
}

void ViceSpritesTab::setEntitiesCheckState(bool checked, bool enabled)
{
    if (_tab3EntitiesCheck == nullptr) {
        return;
    }
    const QSignalBlocker blocker(_tab3EntitiesCheck);
    _tab3EntitiesCheck->setChecked(checked);
    _tab3EntitiesCheck->setEnabled(enabled);
}

void ViceSpritesTab::setSelectionCount(size_t selected_count, size_t total_count)
{
    if (_spriteSelectionCountLabel != nullptr) {
        _spriteSelectionCountLabel->setText(
            tr("Selected: %1 / %2 sprites").arg(selected_count).arg(total_count));
    }
}

void ViceSpritesTab::clearSprites()
{
    _hasVisualKey = false;
    _visualRefreshDeferred = false;
    _selectionMask.clear();
    _cachedMeta.clear();
    _lastToggledSpriteRow = -1;
    if (_spriteListWidget != nullptr) {
        const QSignalBlocker list_blocker(_spriteListWidget);
        _spriteListWidget->clear();
    }
    setSelectionCount(0U, 0U);
}

void ViceSpritesTab::onSpriteStepChanged(int index)
{
    if (index < 0) {
        return;
    }
    const int step = _spriteStepCombo->itemData(index).toInt();
    if (step > 0) {
        _spriteBankAddrSpin->setSingleStep(step);
        _spriteBankSlider->setSingleStep(step);
    }
}

void ViceSpritesTab::onSpriteItemChanged(QListWidgetItem* item)
{
    if (item == nullptr) {
        return;
    }
    const int row = _spriteListWidget->row(item);
    if (row < 0 || static_cast<size_t>(row) >= _selectionMask.size()) {
        return;
    }

    const bool checked = (item->checkState() == Qt::Checked);
    _selectionMask[static_cast<size_t>(row)] = checked;

    // Support Shift+click range toggling across consecutive grid items without
    // re-entering onSpriteItemChanged() for each intermediate row.
    if ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0
        && _lastToggledSpriteRow >= 0
        && _lastToggledSpriteRow != row
        && _lastToggledSpriteRow < _spriteListWidget->count()) {
        const int first_row = std::min(_lastToggledSpriteRow, row);
        const int last_row = std::max(_lastToggledSpriteRow, row);
        const QSignalBlocker list_blocker(_spriteListWidget);
        for (int range_row = first_row; range_row <= last_row; ++range_row) {
            _selectionMask[static_cast<size_t>(range_row)] = checked;
            if (QListWidgetItem* const range_item = _spriteListWidget->item(range_row)) {
                range_item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
            }
        }
    }

    _lastToggledSpriteRow = row;
    emit spriteSelectionMaskChanged(_selectionMask);
}

void ViceSpritesTab::onSelectAllSprites()
{
    const QSignalBlocker list_blocker(_spriteListWidget);
    const int list_count = _spriteListWidget->count();
    for (size_t sprite_index = 0U; sprite_index < _selectionMask.size(); ++sprite_index) {
        _selectionMask[sprite_index] = true;
        const int row = static_cast<int>(sprite_index);
        if (row < list_count) {
            if (QListWidgetItem* const item = _spriteListWidget->item(row)) {
                item->setCheckState(Qt::Checked);
            }
        }
    }
    _lastToggledSpriteRow = -1;
    emit spriteSelectionMaskChanged(_selectionMask);
}

void ViceSpritesTab::onSelectNonEmptySprites()
{
    const QSignalBlocker list_blocker(_spriteListWidget);
    const int list_count = _spriteListWidget->count();
    for (size_t sprite_index = 0U; sprite_index < _selectionMask.size(); ++sprite_index) {
        const bool non_empty = (sprite_index < _cachedMeta.size())
            ? !_cachedMeta[sprite_index].isEmpty
            : true;
        _selectionMask[sprite_index] = non_empty;
        const int row = static_cast<int>(sprite_index);
        if (row < list_count) {
            if (QListWidgetItem* const item = _spriteListWidget->item(row)) {
                item->setCheckState(non_empty ? Qt::Checked : Qt::Unchecked);
            }
        }
    }
    _lastToggledSpriteRow = -1;
    emit spriteSelectionMaskChanged(_selectionMask);
}

void ViceSpritesTab::onClearSprites()
{
    const QSignalBlocker list_blocker(_spriteListWidget);
    const int list_count = _spriteListWidget->count();
    for (size_t sprite_index = 0U; sprite_index < _selectionMask.size(); ++sprite_index) {
        _selectionMask[sprite_index] = false;
        const int row = static_cast<int>(sprite_index);
        if (row < list_count) {
            if (QListWidgetItem* const item = _spriteListWidget->item(row)) {
                item->setCheckState(Qt::Unchecked);
            }
        }
    }
    _lastToggledSpriteRow = -1;
    emit spriteSelectionMaskChanged(_selectionMask);
}

void ViceSpritesTab::buildUi()
{
    auto* const main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(6, 6, 6, 6);
    main_layout->setSpacing(6);

    // Source selection row.
    auto* const source_row = new QHBoxLayout();
    source_row->setSpacing(6);
    source_row->addWidget(new QLabel(tr("Source:"), this));

    auto* const source_group = new QButtonGroup(this);
    _spriteSourceActiveRadio = new QRadioButton(tr("Active VIC (0-7)"), this);
    _spriteSourceActiveRadio->setObjectName(QStringLiteral("spriteSourceActiveRadio"));
    _spriteSourceRamRadio = new QRadioButton(tr("RAM Bank @"), this);
    _spriteSourceRamRadio->setObjectName(QStringLiteral("spriteSourceRamRadio"));
    _spriteSourceActiveRadio->setChecked(true);
    source_group->addButton(_spriteSourceActiveRadio, 0);
    source_group->addButton(_spriteSourceRamRadio, 1);

    _spriteBankAddrSpin = MakeHexSpinBox(this, QStringLiteral("spriteBankAddrSpin"), 0xFFFF, 64, 0x2000);
    _spriteCountSpin = new QSpinBox(this);
    _spriteCountSpin->setObjectName(QStringLiteral("spriteCountSpin"));
    _spriteCountSpin->setRange(1, 256);
    _spriteCountSpin->setValue(16);
    _spriteCountSpin->setPrefix(tr("N:"));
    _spriteMulticolorCheck = new QCheckBox(tr("Multicolor"), this);
    _spriteMulticolorCheck->setObjectName(QStringLiteral("spriteMulticolorCheck"));
    _spriteMulticolorCheck->setToolTip(
        tr("Decode RAM Bank sprites as 12x21 Multicolor using shared VIC $D025/$D026"));

    source_row->addWidget(_spriteSourceActiveRadio);
    source_row->addWidget(_spriteSourceRamRadio);
    source_row->addWidget(_spriteBankAddrSpin);
    source_row->addWidget(_spriteCountSpin);
    source_row->addWidget(_spriteMulticolorCheck);
    source_row->addStretch(1);
    main_layout->addLayout(source_row);

    // RAM Bank scrub slider + bulk selection actions.
    auto* const scrub_row = new QHBoxLayout();
    scrub_row->setSpacing(6);
    _spriteBankSlider = new QSlider(Qt::Horizontal, this);
    _spriteBankSlider->setObjectName(QStringLiteral("spriteBankSlider"));
    _spriteBankSlider->setRange(0, 0xFFFF);
    _spriteBankSlider->setSingleStep(64);
    _spriteBankSlider->setPageStep(0x0400);
    _spriteBankSlider->setValue(0x2000);
    _spriteStepCombo = new QComboBox(this);
    _spriteStepCombo->setObjectName(QStringLiteral("spriteStepCombo"));
    _spriteStepCombo->addItem(tr("64 B ($40)"), 64);
    _spriteStepCombo->addItem(tr("8 B ($08)"), 8);
    _spriteStepCombo->addItem(tr("1 B ($01)"), 1);

    _selectAllSpritesBtn = new QPushButton(tr("Select All"), this);
    _selectAllSpritesBtn->setObjectName(QStringLiteral("selectAllSpritesButton"));
    _selectNonEmptySpritesBtn = new QPushButton(tr("Select Non-Empty"), this);
    _selectNonEmptySpritesBtn->setObjectName(QStringLiteral("selectNonEmptySpritesButton"));
    _clearSpritesBtn = new QPushButton(tr("Clear"), this);
    _clearSpritesBtn->setObjectName(QStringLiteral("clearSpritesButton"));

    scrub_row->addWidget(_spriteBankSlider, 1);
    scrub_row->addWidget(new QLabel(tr("Step:"), this));
    scrub_row->addWidget(_spriteStepCombo);
    scrub_row->addWidget(_selectAllSpritesBtn);
    scrub_row->addWidget(_selectNonEmptySpritesBtn);
    scrub_row->addWidget(_clearSpritesBtn);
    main_layout->addLayout(scrub_row);

    // Scrollable 1..256 icon grid with native per-sprite checkboxes.
    _spriteListWidget = new QListWidget(this);
    _spriteListWidget->setObjectName(QStringLiteral("spriteListWidget"));
    _spriteListWidget->setViewMode(QListView::IconMode);
    _spriteListWidget->setMovement(QListView::Static);
    _spriteListWidget->setWrapping(true);
    _spriteListWidget->setResizeMode(QListView::Adjust);
    _spriteListWidget->setUniformItemSizes(true);
    _spriteListWidget->setIconSize(QSize(kSpriteIconWidthPx, kSpriteIconHeightPx));
    _spriteListWidget->setGridSize(QSize(92, 72));
    _spriteListWidget->setSpacing(4);
    _spriteListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    main_layout->addWidget(_spriteListWidget, 1);

    // Active VIC options row.
    auto* const options_row = new QHBoxLayout();
    options_row->setSpacing(8);
    _autoPairOverlaysCheck = new QCheckBox(tr("Auto-pair Hi-Res Overlays"), this);
    _autoPairOverlaysCheck->setObjectName(QStringLiteral("autoPairOverlaysCheck"));
    _autoPairOverlaysCheck->setChecked(true);
    _tab3EntitiesCheck = new QCheckBox(tr("Import as Map Entities"), this);
    _tab3EntitiesCheck->setObjectName(QStringLiteral("tab3EntitiesCheck"));
    if (_spritesOnlyMode) {
        _tab3EntitiesCheck->setVisible(false);
    }

    options_row->addWidget(_autoPairOverlaysCheck);
    options_row->addWidget(_tab3EntitiesCheck);
    options_row->addStretch(1);
    _spriteSelectionCountLabel = new QLabel(tr("Selected: 0 / 0 sprites"), this);
    _spriteSelectionCountLabel->setObjectName(QStringLiteral("spriteSelectionCountLabel"));
    options_row->addWidget(_spriteSelectionCountLabel);
    main_layout->addLayout(options_row);

    // Shared $D025/$D026 multicolor swatch overrides row.
    auto* const swatch_row = new QHBoxLayout();
    swatch_row->setSpacing(8);
    swatch_row->addWidget(new QLabel(tr("$D025 MC0:"), this));
    _swatchSpriteMc0 = MakeSwatchWidget(
        this,
        QStringLiteral("swatchSpriteMc0"),
        tr("Shared Sprite Multicolor 0 ($D025). Click to override."));
    swatch_row->addWidget(_swatchSpriteMc0);

    swatch_row->addWidget(new QLabel(tr("$D026 MC1:"), this));
    _swatchSpriteMc1 = MakeSwatchWidget(
        this,
        QStringLiteral("swatchSpriteMc1"),
        tr("Shared Sprite Multicolor 1 ($D026). Click to override."));
    swatch_row->addWidget(_swatchSpriteMc1);
    swatch_row->addStretch(1);
    main_layout->addLayout(swatch_row);
}

void ViceSpritesTab::connectSignals()
{
    connect(_spriteSourceActiveRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit spriteSourceChanged(vchar64::vice::ViceSpriteRipMode::kActiveVicSprites);
        }
    });
    connect(_spriteSourceRamRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit spriteSourceChanged(vchar64::vice::ViceSpriteRipMode::kRamBank);
        }
    });

    connect(_spriteBankAddrSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        {
            const QSignalBlocker slider_blocker(_spriteBankSlider);
            _spriteBankSlider->setValue(value);
        }
        emit spriteBankAddressChanged(value);
    });
    connect(_spriteBankSlider, &QSlider::sliderMoved, this, [this](int value) {
        {
            const QSignalBlocker spin_blocker(_spriteBankAddrSpin);
            _spriteBankAddrSpin->setValue(value);
        }
        emit spriteBankAddressDragged(value);
    });
    connect(_spriteBankSlider, &QSlider::sliderReleased, this, &ViceSpritesTab::addressDragFinished);
    connect(_spriteBankSlider, &QSlider::valueChanged, this, [this](int value) {
        if (_spriteBankSlider->isSliderDown()) {
            return;
        }
        _spriteBankAddrSpin->setValue(value);
    });

    connect(_spriteCountSpin, qOverload<int>(&QSpinBox::valueChanged), this, &ViceSpritesTab::spriteCountChanged);
    connect(_spriteMulticolorCheck, &QCheckBox::toggled, this, &ViceSpritesTab::spriteMulticolorToggled);
    connect(_spriteStepCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ViceSpritesTab::onSpriteStepChanged);
    connect(_selectAllSpritesBtn, &QPushButton::clicked, this, &ViceSpritesTab::onSelectAllSprites);
    connect(_selectNonEmptySpritesBtn, &QPushButton::clicked, this, &ViceSpritesTab::onSelectNonEmptySprites);
    connect(_clearSpritesBtn, &QPushButton::clicked, this, &ViceSpritesTab::onClearSprites);
    connect(_spriteListWidget, &QListWidget::itemChanged, this, &ViceSpritesTab::onSpriteItemChanged);
    connect(_autoPairOverlaysCheck, &QCheckBox::toggled, this, &ViceSpritesTab::autoPairOverlaysToggled);
    connect(_tab3EntitiesCheck, &QCheckBox::toggled, this, &ViceSpritesTab::entitiesCheckToggled);
    connect(_swatchSpriteMc0, &ColorRectWidget::clicked, this, [this]() {
        emit spriteSwatchClicked(0);
    });
    connect(_swatchSpriteMc1, &ColorRectWidget::clicked, this, [this]() {
        emit spriteSwatchClicked(1);
    });
}

void ViceSpritesTab::rebuildSpriteListItems(
    const vchar64::vice::ViceRipSession& session,
    uint8_t bg_color)
{
    const vchar64::SpriteBank& ripped_sprites = session.rippedSprites();
    const std::vector<vchar64::vice::ViceSpriteMeta>& ripped_meta = session.rippedSpriteMeta();
    const size_t sprite_count = ripped_sprites.sprites.size();

    const QSignalBlocker list_blocker(_spriteListWidget);
    _spriteListWidget->clear();

    for (size_t sprite_index = 0U; sprite_index < sprite_count; ++sprite_index) {
        const vchar64::HardwareSprite& sprite = ripped_sprites.sprites[sprite_index];
        const vchar64::vice::ViceSpriteMeta meta = (sprite_index < ripped_meta.size())
            ? ripped_meta[sprite_index]
            : vchar64::vice::ViceSpriteMeta { };

        const QString item_label = QStringLiteral("#%1 %2")
                                       .arg(sprite_index)
                                       .arg(FormatHex4(meta.ramAddress));
        auto* const item = new QListWidgetItem(
            RenderSpriteListIcon(ripped_sprites, sprite_index, bg_color),
            item_label);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(_selectionMask[sprite_index] ? Qt::Checked : Qt::Unchecked);

        QString tooltip;
        if (meta.hwIndex >= 0) {
            const QString overlay_text = (sprite.overlaySpriteIndex >= 0)
                ? tr("#%1").arg(sprite.overlaySpriteIndex)
                : tr("None");
            tooltip = tr("VIC Sprite #%1 @ %2\nMode: %3 | Color: %4\nPosition: X=%5, Y=%6 | Expand: X=%7 Y=%8\nOverlay: %9 | Empty: %10")
                          .arg(meta.hwIndex)
                          .arg(FormatHex4(meta.ramAddress))
                          .arg(sprite.multicolor ? tr("Multicolor") : tr("Hi-Res"))
                          .arg(FormatHex2(sprite.color))
                          .arg(meta.vicX)
                          .arg(meta.vicY)
                          .arg(meta.expandX ? tr("2x") : tr("1x"))
                          .arg(meta.expandY ? tr("2x") : tr("1x"))
                          .arg(overlay_text)
                          .arg(meta.isEmpty ? tr("Yes") : tr("No"));
        } else {
            tooltip = tr("RAM Sprite #%1 @ %2\nMode: %3 | Color: %4 | Empty: %5")
                          .arg(sprite_index)
                          .arg(FormatHex4(meta.ramAddress))
                          .arg(sprite.multicolor ? tr("Multicolor") : tr("Hi-Res"))
                          .arg(FormatHex2(sprite.color))
                          .arg(meta.isEmpty ? tr("Yes") : tr("No"));
        }
        item->setToolTip(tooltip);
        _spriteListWidget->addItem(item);
    }
}
