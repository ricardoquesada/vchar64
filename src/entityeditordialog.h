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
 * @file entityeditordialog.h
 * @brief Dialog for defining 8-bit Entity Types and editing placed map entities & trigger zones (`vchar64`).
 */

#pragma once

#include <vector>

#include <QDialog>

#include "core/entitylayer.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QTabWidget;
class State;

/**
 * @brief Configures project-wide 8-bit `EntityType` archetypes and edits entities & trigger zones on the active map.
 */
class EntityEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit EntityEditorDialog(State* state, QWidget* parent = nullptr);
    ~EntityEditorDialog() override = default;

    [[nodiscard]] const std::vector<vchar64::EntityType>& entityTypes() const noexcept { return _types; }
    [[nodiscard]] const vchar64::MapEntityLayer& editedLayer() const noexcept { return _layer; }

private slots:
    void onTypeSelectionChanged(int row);
    void onAddType();
    void onAddPresets();
    void onRemoveType();
    void onPickTypeColor();
    void onTypeFieldEdited();

    void onEntitySelectionChanged(int row);
    void onRemoveEntity();
    void onEntityFieldEdited();

    void onZoneSelectionChanged(int row);
    void onRemoveZone();
    void onZoneFieldEdited();
    void onTabChanged(int index);

private:
    [[nodiscard]] const vchar64::EntityType* findTypeById(uint8_t typeId) const noexcept;
    [[nodiscard]] QString formatEntityListItem(const vchar64::MapEntity& entity) const;
    void refreshTypesList();
    void refreshEntitiesList();
    void refreshZonesList();
    void syncTypeEditors();
    void syncEntityEditors();
    void syncZoneEditors();

    State* _state = nullptr;
    std::vector<vchar64::EntityType> _types;
    vchar64::MapEntityLayer _layer;

    QTabWidget* _tabs = nullptr;

    // Entity Types tab controls
    QListWidget* _typesList = nullptr;
    QSpinBox* _typeIdSpin = nullptr;
    QLineEdit* _typeNameEdit = nullptr;
    QPushButton* _typeColorBtn = nullptr;
    QComboBox* _typeSpriteCombo = nullptr;
    QSpinBox* _typeParamCountSpin = nullptr;
    QLineEdit* _paramNameEdits[4] { nullptr, nullptr, nullptr, nullptr };
    QSpinBox* _paramDefaultSpins[4] { nullptr, nullptr, nullptr, nullptr };

    // Placed Entities tab controls
    QListWidget* _entitiesList = nullptr;
    QSpinBox* _entXSpin = nullptr;
    QSpinBox* _entYSpin = nullptr;
    QSpinBox* _entTypeSpin = nullptr;
    QLabel* _entParamLabels[4] { nullptr, nullptr, nullptr, nullptr };
    QSpinBox* _entParamSpins[4] { nullptr, nullptr, nullptr, nullptr };

    // Trigger Zones tab controls
    QListWidget* _zonesList = nullptr;
    QLineEdit* _zoneNameEdit = nullptr;
    QSpinBox* _zoneXSpin = nullptr;
    QSpinBox* _zoneYSpin = nullptr;
    QSpinBox* _zoneWSpin = nullptr;
    QSpinBox* _zoneHSpin = nullptr;
    QSpinBox* _zoneTagSpin = nullptr;

    bool _updatingUi = false;
};
