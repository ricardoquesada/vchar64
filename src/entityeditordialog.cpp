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

#include "entityeditordialog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QColor>
#include <QColorDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLatin1Char>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSize>
#include <QSpinBox>
#include <QString>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWidget>

#include "core/entitylayer.h"
#include "state.h"

namespace {

constexpr int kColorSwatchWidthPx = 16;
constexpr int kColorSwatchHeightPx = 14;

// Renders a solid color swatch icon for a native QPushButton without
// applying a stylesheet that overrides platform button chrome.
[[nodiscard]] QIcon BuildColorSwatchIcon(const QColor& color)
{
    QPixmap pixmap(kColorSwatchWidthPx, kColorSwatchHeightPx);
    pixmap.fill(color.isValid() ? color : QColor(128, 128, 128));
    QPainter painter(&pixmap);
    painter.setPen(QColor(0, 0, 0, 120));
    painter.drawRect(0, 0, kColorSwatchWidthPx - 1, kColorSwatchHeightPx - 1);
    return QIcon(pixmap);
}

} // namespace

EntityEditorDialog::EntityEditorDialog(State* state, QWidget* parent)
    : QDialog(parent)
    , _types(state != nullptr ? state->entityTypes() : std::vector<vchar64::EntityType> { })
    , _layer(state != nullptr ? state->entityLayer() : vchar64::MapEntityLayer { })
{
    setWindowTitle(tr("Entity & Trigger Zone Editor"));
    resize(660, 440);

    QVBoxLayout* const root = new QVBoxLayout(this);
    _tabs = new QTabWidget(this);

    // Tab 1: entity types.
    QWidget* const types_tab = new QWidget(_tabs);
    QHBoxLayout* const types_layout = new QHBoxLayout(types_tab);

    QVBoxLayout* const types_left_layout = new QVBoxLayout();
    _typesList = new QListWidget(types_tab);
    types_left_layout->addWidget(_typesList, 1);
    QHBoxLayout* const type_buttons_layout = new QHBoxLayout();
    QPushButton* const add_type_button = new QPushButton(tr("Add"), types_tab);
    QPushButton* const presets_button = new QPushButton(tr("Presets"), types_tab);
    QPushButton* const remove_type_button = new QPushButton(tr("Remove"), types_tab);
    type_buttons_layout->addWidget(add_type_button);
    type_buttons_layout->addWidget(presets_button);
    type_buttons_layout->addWidget(remove_type_button);
    types_left_layout->addLayout(type_buttons_layout);
    types_layout->addLayout(types_left_layout, 1);

    QFormLayout* const type_form = new QFormLayout();
    _typeIdSpin = new QSpinBox(types_tab);
    _typeIdSpin->setRange(0, 255);
    _typeIdSpin->setKeyboardTracking(false);
    _typeNameEdit = new QLineEdit(types_tab);
    _typeNameEdit->setMaxLength(vchar64::EntityType::kMaxNameLength);
    _typeColorBtn = new QPushButton(tr("Pick Color..."), types_tab);
    _typeColorBtn->setAutoDefault(false);
    _typeColorBtn->setIconSize(QSize(kColorSwatchWidthPx, kColorSwatchHeightPx));
    _typeParamCountSpin = new QSpinBox(types_tab);
    _typeParamCountSpin->setRange(0, vchar64::EntityType::kMaxParams);
    type_form->addRow(tr("Type ID (0..255):"), _typeIdSpin);
    type_form->addRow(tr("Name:"), _typeNameEdit);
    type_form->addRow(tr("Badge Color:"), _typeColorBtn);
    type_form->addRow(tr("Parameters (0..4):"), _typeParamCountSpin);
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        QHBoxLayout* const param_row = new QHBoxLayout();
        _paramNameEdits[param_index] = new QLineEdit(types_tab);
        _paramNameEdits[param_index]->setMaxLength(vchar64::EntityType::kMaxNameLength);
        _paramDefaultSpins[param_index] = new QSpinBox(types_tab);
        _paramDefaultSpins[param_index]->setRange(0, 255);
        param_row->addWidget(_paramNameEdits[param_index], 1);
        param_row->addWidget(new QLabel(tr("Default:"), types_tab));
        param_row->addWidget(_paramDefaultSpins[param_index]);
        type_form->addRow(tr("Param %1:").arg(param_index), param_row);
    }
    types_layout->addLayout(type_form, 1);
    _tabs->addTab(types_tab, tr("Entity Types"));

    // Tab 2: placed entities on active map.
    QWidget* const entities_tab = new QWidget(_tabs);
    QHBoxLayout* const entities_layout = new QHBoxLayout(entities_tab);
    QVBoxLayout* const entities_left_layout = new QVBoxLayout();
    _entitiesList = new QListWidget(entities_tab);
    entities_left_layout->addWidget(_entitiesList, 1);
    QPushButton* const remove_entity_button = new QPushButton(tr("Remove Selected Entity"), entities_tab);
    entities_left_layout->addWidget(remove_entity_button);
    entities_layout->addLayout(entities_left_layout, 1);

    const QSize map_size = (state != nullptr) ? state->getMapSize() : QSize(40, 25);
    QFormLayout* const entity_form = new QFormLayout();
    _entXSpin = new QSpinBox(entities_tab);
    _entXSpin->setRange(0, std::max(0, map_size.width() - 1));
    _entYSpin = new QSpinBox(entities_tab);
    _entYSpin->setRange(0, std::max(0, map_size.height() - 1));
    _entTypeSpin = new QSpinBox(entities_tab);
    _entTypeSpin->setRange(0, 255);
    entity_form->addRow(tr("X (tile):"), _entXSpin);
    entity_form->addRow(tr("Y (tile):"), _entYSpin);
    entity_form->addRow(tr("Type ID:"), _entTypeSpin);
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        _entParamLabels[param_index] = new QLabel(tr("Param %1:").arg(param_index), entities_tab);
        _entParamSpins[param_index] = new QSpinBox(entities_tab);
        _entParamSpins[param_index]->setRange(0, 255);
        entity_form->addRow(_entParamLabels[param_index], _entParamSpins[param_index]);
    }
    entities_layout->addLayout(entity_form, 1);
    _tabs->addTab(entities_tab, tr("Placed Entities"));

    // Tab 3: trigger zones on active map.
    QWidget* const zones_tab = new QWidget(_tabs);
    QHBoxLayout* const zones_layout = new QHBoxLayout(zones_tab);
    QVBoxLayout* const zones_left_layout = new QVBoxLayout();
    _zonesList = new QListWidget(zones_tab);
    zones_left_layout->addWidget(_zonesList, 1);
    QPushButton* const remove_zone_button = new QPushButton(tr("Remove Selected Zone"), zones_tab);
    zones_left_layout->addWidget(remove_zone_button);
    zones_layout->addLayout(zones_left_layout, 1);

    QFormLayout* const zone_form = new QFormLayout();
    _zoneNameEdit = new QLineEdit(zones_tab);
    _zoneNameEdit->setMaxLength(vchar64::EntityType::kMaxNameLength);
    _zoneXSpin = new QSpinBox(zones_tab);
    _zoneXSpin->setRange(0, std::max(0, map_size.width() - 1));
    _zoneYSpin = new QSpinBox(zones_tab);
    _zoneYSpin->setRange(0, std::max(0, map_size.height() - 1));
    _zoneWSpin = new QSpinBox(zones_tab);
    _zoneWSpin->setRange(1, std::max(1, map_size.width()));
    _zoneHSpin = new QSpinBox(zones_tab);
    _zoneHSpin->setRange(1, std::max(1, map_size.height()));
    _zoneTagSpin = new QSpinBox(zones_tab);
    _zoneTagSpin->setRange(0, 255);
    zone_form->addRow(tr("Name:"), _zoneNameEdit);
    zone_form->addRow(tr("X:"), _zoneXSpin);
    zone_form->addRow(tr("Y:"), _zoneYSpin);
    zone_form->addRow(tr("Width:"), _zoneWSpin);
    zone_form->addRow(tr("Height:"), _zoneHSpin);
    zone_form->addRow(tr("Tag (0..255):"), _zoneTagSpin);
    zones_layout->addLayout(zone_form, 1);
    _tabs->addTab(zones_tab, tr("Trigger Zones"));

    root->addWidget(_tabs, 1);

    QDialogButtonBox* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    connect(_typesList, &QListWidget::currentRowChanged, this, &EntityEditorDialog::onTypeSelectionChanged);
    connect(add_type_button, &QPushButton::clicked, this, &EntityEditorDialog::onAddType);
    connect(presets_button, &QPushButton::clicked, this, &EntityEditorDialog::onAddPresets);
    connect(remove_type_button, &QPushButton::clicked, this, &EntityEditorDialog::onRemoveType);
    connect(_typeColorBtn, &QPushButton::clicked, this, &EntityEditorDialog::onPickTypeColor);
    connect(_typeIdSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onTypeFieldEdited);
    connect(_typeNameEdit, &QLineEdit::textEdited, this, &EntityEditorDialog::onTypeFieldEdited);
    connect(_typeParamCountSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onTypeFieldEdited);
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        connect(_paramNameEdits[param_index], &QLineEdit::textEdited, this, &EntityEditorDialog::onTypeFieldEdited);
        connect(_paramDefaultSpins[param_index], qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onTypeFieldEdited);
    }

    connect(_entitiesList, &QListWidget::currentRowChanged, this, &EntityEditorDialog::onEntitySelectionChanged);
    connect(remove_entity_button, &QPushButton::clicked, this, &EntityEditorDialog::onRemoveEntity);
    connect(_entXSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onEntityFieldEdited);
    connect(_entYSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onEntityFieldEdited);
    connect(_entTypeSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onEntityFieldEdited);
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        connect(_entParamSpins[param_index], qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onEntityFieldEdited);
    }

    connect(_zonesList, &QListWidget::currentRowChanged, this, &EntityEditorDialog::onZoneSelectionChanged);
    connect(remove_zone_button, &QPushButton::clicked, this, &EntityEditorDialog::onRemoveZone);
    connect(_zoneNameEdit, &QLineEdit::textEdited, this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_zoneXSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_zoneYSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_zoneWSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_zoneHSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_zoneTagSpin, qOverload<int>(&QSpinBox::valueChanged), this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_tabs, &QTabWidget::currentChanged, this, &EntityEditorDialog::onTabChanged);

    refreshTypesList();
    refreshEntitiesList();
    refreshZonesList();
}

void EntityEditorDialog::onTypeSelectionChanged(int row)
{
    Q_UNUSED(row)
    syncTypeEditors();
}

void EntityEditorDialog::onAddType()
{
    if (_types.size() >= static_cast<size_t>(vchar64::EntityType::kMaxTypes)) {
        return;
    }
    std::array<bool, 256> used { };
    for (const vchar64::EntityType& entity_type : _types) {
        used[entity_type.typeId] = true;
    }
    int available_id = -1;
    for (int candidate = 0; candidate < 256; ++candidate) {
        if (!used[static_cast<size_t>(candidate)]) {
            available_id = candidate;
            break;
        }
    }
    if (available_id < 0) {
        return;
    }
    const uint8_t next_id = static_cast<uint8_t>(available_id);
    vchar64::EntityType created;
    created.typeId = next_id;
    created.name = tr("Entity%1").arg(static_cast<int>(next_id));
    created.color = vchar64::EntityType::defaultColor(next_id);
    _types.push_back(created);
    refreshTypesList();
    _typesList->setCurrentRow(static_cast<int>(_types.size()) - 1);
}

void EntityEditorDialog::onAddPresets()
{
    const std::vector<vchar64::EntityType> presets = vchar64::MakeDefaultEntityTypes();
    for (const vchar64::EntityType& preset : presets) {
        const bool exists = std::any_of(
            _types.begin(),
            _types.end(),
            [&preset](const vchar64::EntityType& entity_type) { return entity_type.typeId == preset.typeId; });
        if (!exists && _types.size() < static_cast<size_t>(vchar64::EntityType::kMaxTypes)) {
            _types.push_back(preset);
        }
    }
    refreshTypesList();
    if (!_types.empty()) {
        _typesList->setCurrentRow(0);
    }
}

void EntityEditorDialog::onRemoveType()
{
    const int row = _typesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _types.size()) {
        return;
    }
    _types.erase(_types.begin() + static_cast<std::ptrdiff_t>(row));
    refreshTypesList();
}

void EntityEditorDialog::onPickTypeColor()
{
    const int row = _typesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _types.size()) {
        return;
    }
    vchar64::EntityType& entity_type = _types[static_cast<size_t>(row)];
    const QColor chosen_color = QColorDialog::getColor(entity_type.color, this, tr("Select Entity Badge Color"));
    if (chosen_color.isValid()) {
        entity_type.color = chosen_color;
        syncTypeEditors();
    }
}

void EntityEditorDialog::onTypeFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _typesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _types.size()) {
        return;
    }
    vchar64::EntityType& entity_type = _types[static_cast<size_t>(row)];
    const uint8_t requested_id = static_cast<uint8_t>(_typeIdSpin->value());
    bool duplicate_id = false;
    for (size_t i = 0U; i < _types.size(); ++i) {
        if (static_cast<int>(i) != row && _types[i].typeId == requested_id) {
            duplicate_id = true;
            break;
        }
    }
    if (duplicate_id) {
        _updatingUi = true;
        _typeIdSpin->setValue(static_cast<int>(entity_type.typeId));
        _updatingUi = false;
    } else {
        entity_type.typeId = requested_id;
    }
    entity_type.name = vchar64::EntityType::sanitizeName(_typeNameEdit->text());
    entity_type.paramCount = static_cast<uint8_t>(_typeParamCountSpin->value());
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        entity_type.paramNames[static_cast<size_t>(param_index)] = vchar64::EntityType::sanitizeName(_paramNameEdits[param_index]->text());
        entity_type.defaultParams[static_cast<size_t>(param_index)] = static_cast<uint8_t>(_paramDefaultSpins[param_index]->value());
    }
    if (QListWidgetItem* const item = _typesList->item(row)) {
        item->setText(QStringLiteral("$%1  %2 (%3)")
                .arg(static_cast<int>(entity_type.typeId), 2, 16, QLatin1Char('0'))
                .arg(entity_type.name.isEmpty() ? tr("<unnamed>") : entity_type.name, entity_type.macroIdentifier()));
    }
}

void EntityEditorDialog::onEntitySelectionChanged(int row)
{
    Q_UNUSED(row)
    syncEntityEditors();
}

void EntityEditorDialog::onRemoveEntity()
{
    const int row = _entitiesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _layer.entities.size()) {
        return;
    }
    _layer.entities.erase(_layer.entities.begin() + static_cast<std::ptrdiff_t>(row));
    refreshEntitiesList();
}

void EntityEditorDialog::onEntityFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _entitiesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _layer.entities.size()) {
        return;
    }
    vchar64::MapEntity& entity = _layer.entities[static_cast<size_t>(row)];
    entity.x = static_cast<uint16_t>(_entXSpin->value());
    entity.y = static_cast<uint16_t>(_entYSpin->value());
    entity.typeId = static_cast<uint8_t>(_entTypeSpin->value());
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        entity.params[static_cast<size_t>(param_index)] = static_cast<uint8_t>(_entParamSpins[param_index]->value());
    }
    if (QListWidgetItem* const item = _entitiesList->item(row)) {
        item->setText(formatEntityListItem(entity));
    }
    syncEntityEditors();
}

void EntityEditorDialog::onZoneSelectionChanged(int row)
{
    Q_UNUSED(row)
    syncZoneEditors();
}

void EntityEditorDialog::onRemoveZone()
{
    const int row = _zonesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _layer.zones.size()) {
        return;
    }
    _layer.zones.erase(_layer.zones.begin() + static_cast<std::ptrdiff_t>(row));
    refreshZonesList();
}

void EntityEditorDialog::onZoneFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _zonesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _layer.zones.size()) {
        return;
    }
    vchar64::MapTriggerZone& zone = _layer.zones[static_cast<size_t>(row)];
    zone.name = vchar64::EntityType::sanitizeName(_zoneNameEdit->text());
    zone.x = static_cast<uint16_t>(_zoneXSpin->value());
    zone.y = static_cast<uint16_t>(_zoneYSpin->value());
    zone.width = static_cast<uint16_t>(_zoneWSpin->value());
    zone.height = static_cast<uint16_t>(_zoneHSpin->value());
    zone.tag = static_cast<uint8_t>(_zoneTagSpin->value());
    if (QListWidgetItem* const item = _zonesList->item(row)) {
        item->setText(QStringLiteral("(%1,%2 %3x%4) tag=%5 %6")
                .arg(zone.x)
                .arg(zone.y)
                .arg(zone.width)
                .arg(zone.height)
                .arg(static_cast<int>(zone.tag))
                .arg(zone.name));
    }
}

void EntityEditorDialog::onTabChanged(int index)
{
    if (index == 1) {
        const int previous_row = _entitiesList->currentRow();
        refreshEntitiesList();
        if (previous_row >= 0 && previous_row < _entitiesList->count()) {
            _entitiesList->setCurrentRow(previous_row);
        }
    }
}

const vchar64::EntityType* EntityEditorDialog::findTypeById(uint8_t type_id) const noexcept
{
    for (const vchar64::EntityType& entity_type : _types) {
        if (entity_type.typeId == type_id) {
            return &entity_type;
        }
    }
    return nullptr;
}

QString EntityEditorDialog::formatEntityListItem(const vchar64::MapEntity& entity) const
{
    const QString hex_id = QStringLiteral("$%1").arg(static_cast<int>(entity.typeId), 2, 16, QLatin1Char('0'));
    const vchar64::EntityType* const entity_type = findTypeById(entity.typeId);
    if (entity_type != nullptr && !entity_type->name.isEmpty()) {
        return QStringLiteral("(%1, %2)  %3 (%4)").arg(entity.x).arg(entity.y).arg(entity_type->name, hex_id);
    }
    return QStringLiteral("(%1, %2)  Type %3").arg(entity.x).arg(entity.y).arg(hex_id);
}

void EntityEditorDialog::refreshTypesList()
{
    _updatingUi = true;
    _typesList->clear();
    for (const vchar64::EntityType& entity_type : _types) {
        _typesList->addItem(QStringLiteral("$%1  %2 (%3)")
                .arg(static_cast<int>(entity_type.typeId), 2, 16, QLatin1Char('0'))
                .arg(entity_type.name.isEmpty() ? tr("<unnamed>") : entity_type.name, entity_type.macroIdentifier()));
    }
    _updatingUi = false;
    if (!_types.empty()) {
        _typesList->setCurrentRow(0);
    } else {
        syncTypeEditors();
    }
}

void EntityEditorDialog::refreshEntitiesList()
{
    _updatingUi = true;
    _entitiesList->clear();
    for (const vchar64::MapEntity& entity : _layer.entities) {
        _entitiesList->addItem(formatEntityListItem(entity));
    }
    _updatingUi = false;
    if (!_layer.entities.empty()) {
        _entitiesList->setCurrentRow(0);
    } else {
        syncEntityEditors();
    }
}

void EntityEditorDialog::refreshZonesList()
{
    _updatingUi = true;
    _zonesList->clear();
    for (const vchar64::MapTriggerZone& zone : _layer.zones) {
        _zonesList->addItem(QStringLiteral("(%1,%2 %3x%4) tag=%5 %6")
                .arg(zone.x)
                .arg(zone.y)
                .arg(zone.width)
                .arg(zone.height)
                .arg(static_cast<int>(zone.tag))
                .arg(zone.name));
    }
    _updatingUi = false;
    if (!_layer.zones.empty()) {
        _zonesList->setCurrentRow(0);
    } else {
        syncZoneEditors();
    }
}

void EntityEditorDialog::syncTypeEditors()
{
    _updatingUi = true;
    const int row = _typesList->currentRow();
    const bool is_valid = (row >= 0 && static_cast<size_t>(row) < _types.size());
    _typeIdSpin->setEnabled(is_valid);
    _typeNameEdit->setEnabled(is_valid);
    _typeColorBtn->setEnabled(is_valid);
    _typeParamCountSpin->setEnabled(is_valid);
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        _paramNameEdits[param_index]->setEnabled(is_valid);
        _paramDefaultSpins[param_index]->setEnabled(is_valid);
    }
    if (is_valid) {
        const vchar64::EntityType& entity_type = _types[static_cast<size_t>(row)];
        _typeIdSpin->setValue(static_cast<int>(entity_type.typeId));
        _typeNameEdit->setText(entity_type.name);
        _typeColorBtn->setIcon(BuildColorSwatchIcon(entity_type.color));
        _typeParamCountSpin->setValue(static_cast<int>(entity_type.paramCount));
        for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
            _paramNameEdits[param_index]->setText(entity_type.paramNames[static_cast<size_t>(param_index)]);
            _paramDefaultSpins[param_index]->setValue(static_cast<int>(entity_type.defaultParams[static_cast<size_t>(param_index)]));
        }
    } else {
        _typeColorBtn->setIcon(QIcon());
    }
    _updatingUi = false;
}

void EntityEditorDialog::syncEntityEditors()
{
    _updatingUi = true;
    const int row = _entitiesList->currentRow();
    const bool is_valid = (row >= 0 && static_cast<size_t>(row) < _layer.entities.size());
    _entXSpin->setEnabled(is_valid);
    _entYSpin->setEnabled(is_valid);
    _entTypeSpin->setEnabled(is_valid);
    const vchar64::EntityType* const entity_type = is_valid
        ? findTypeById(_layer.entities[static_cast<size_t>(row)].typeId)
        : nullptr;
    const int active_params = (entity_type != nullptr)
        ? std::clamp(static_cast<int>(entity_type->paramCount), 0, vchar64::EntityType::kMaxParams)
        : vchar64::EntityType::kMaxParams;
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        const bool param_active = is_valid && (param_index < active_params);
        _entParamSpins[param_index]->setEnabled(param_active);
        if (_entParamLabels[param_index] != nullptr) {
            if (entity_type != nullptr && !entity_type->paramNames[static_cast<size_t>(param_index)].isEmpty()) {
                _entParamLabels[param_index]->setText(
                    param_active
                        ? tr("%1 (p%2):").arg(entity_type->paramNames[static_cast<size_t>(param_index)]).arg(param_index)
                        : tr("%1 (unused):").arg(entity_type->paramNames[static_cast<size_t>(param_index)]));
            } else {
                _entParamLabels[param_index]->setText(
                    param_active ? tr("Param %1:").arg(param_index) : tr("Param %1 (unused):").arg(param_index));
            }
        }
    }
    if (is_valid) {
        const vchar64::MapEntity& entity = _layer.entities[static_cast<size_t>(row)];
        _entXSpin->setValue(static_cast<int>(entity.x));
        _entYSpin->setValue(static_cast<int>(entity.y));
        _entTypeSpin->setValue(static_cast<int>(entity.typeId));
        for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
            _entParamSpins[param_index]->setValue(static_cast<int>(entity.params[static_cast<size_t>(param_index)]));
        }
    }
    _updatingUi = false;
}

void EntityEditorDialog::syncZoneEditors()
{
    _updatingUi = true;
    const int row = _zonesList->currentRow();
    const bool is_valid = (row >= 0 && static_cast<size_t>(row) < _layer.zones.size());
    _zoneNameEdit->setEnabled(is_valid);
    _zoneXSpin->setEnabled(is_valid);
    _zoneYSpin->setEnabled(is_valid);
    _zoneWSpin->setEnabled(is_valid);
    _zoneHSpin->setEnabled(is_valid);
    _zoneTagSpin->setEnabled(is_valid);
    if (is_valid) {
        const vchar64::MapTriggerZone& zone = _layer.zones[static_cast<size_t>(row)];
        _zoneNameEdit->setText(zone.name);
        _zoneXSpin->setValue(static_cast<int>(zone.x));
        _zoneYSpin->setValue(static_cast<int>(zone.y));
        _zoneWSpin->setValue(static_cast<int>(zone.width));
        _zoneHSpin->setValue(static_cast<int>(zone.height));
        _zoneTagSpin->setValue(static_cast<int>(zone.tag));
    }
    _updatingUi = false;
}
