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

#ifndef VCHAR64_ENTITYEDITORDIALOG_H_
#define VCHAR64_ENTITYEDITORDIALOG_H_

#include <cstdint>
#include <vector>

#include <QComboBox>
#include <QDialog>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRect>
#include <QSize>
#include <QSpinBox>
#include <QString>
#include <QTabWidget>

#include "core/entitylayer.h"
#include "state.h"

// Configures project-wide 8-bit `EntityType` archetypes and edits placed map
// entities and trigger zones on the active map with live map previews.
class EntityEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit EntityEditorDialog(State* state, QWidget* parent = nullptr);
    ~EntityEditorDialog() override;

    [[nodiscard]] const std::vector<vchar64::EntityType>& entityTypes() const noexcept { return _types; }
    [[nodiscard]] const vchar64::MapEntityLayer& editedLayer() const noexcept { return _layer; }
    [[nodiscard]] const QImage& mapSnapshot() const noexcept { return _mapSnapshot; }

private slots:
    void onTypeSelectionChanged(int row);
    void onAddType();
    void onAddPresets();
    void onRemoveType();
    void onPickTypeColor();
    void onTypeNameTextEdited();
    void onTypeNameEditingFinished();
    void onTypeFieldEdited();

    void onEntityFilterOrSortChanged();
    void onEntitySelectionChanged(int row);
    void onAddEntity();
    void onDuplicateEntity();
    void onRemoveEntity();
    void onEntityTypeComboChanged(int comboIndex);
    void onApplyEntityTypeDefaults();
    void onEntityFieldEdited();

    void onZoneSelectionChanged(int row);
    void onAddZone();
    void onDuplicateZone();
    void onRemoveZone();
    void onZoneNameTextEdited();
    void onZoneNameEditingFinished();
    void onZoneFieldEdited();
    void onTabChanged(int index);

protected:
    void accept() override;

private:
    class BadgePreviewWidget;
    class MapPreviewWidget;

    [[nodiscard]] const vchar64::EntityType* findTypeById(uint8_t typeId) const noexcept;
    [[nodiscard]] int countEntitiesOfType(uint8_t typeId) const noexcept;
    [[nodiscard]] int countEntitiesInZone(const vchar64::MapTriggerZone& zone) const noexcept;
    [[nodiscard]] int selectedEntityIndex() const noexcept;
    [[nodiscard]] QString formatTypeListItem(const vchar64::EntityType& entityType) const;
    [[nodiscard]] QString formatEntityListItem(const vchar64::MapEntity& entity) const;
    [[nodiscard]] QString formatZoneListItem(const vchar64::MapTriggerZone& zone) const;
    [[nodiscard]] QString formatRoomLabel(int x, int y) const;
    void updateTabTitles();
    void refreshTypesList(int selectRow = 0);
    void refreshEntityFilterCombo();
    void refreshEntityTypeCombo();
    void refreshEntitiesList(int selectEntityIndex = -1);
    void refreshZonesList(int selectRow = 0);
    void syncTypeEditors();
    void syncEntityEditors();
    void syncZoneEditors();
    void updateMapPreviews();
    void selectEntityByIndex(int entityIndex);
    void selectZoneByIndex(int zoneIndex);
    void addEntityAt(int x, int y);
    void addZoneWithRect(const QRect& zoneRect);
    void applyZoneRectToSelected(const QRect& zoneRect);

    std::vector<vchar64::EntityType> _types;
    vchar64::MapEntityLayer _layer;
    QSize _mapSize { 40, 25 };
    State::RoomGridConfig _roomGrid;
    QImage _mapSnapshot;

    QTabWidget* _tabs = nullptr;

    // Entity Types tab controls.
    QListWidget* _typesList = nullptr;
    QPushButton* _removeTypeBtn = nullptr;
    BadgePreviewWidget* _badgePreview = nullptr;
    QLabel* _typeMacroLabel = nullptr;
    QLabel* _typeByteLayoutLabel = nullptr;
    QLabel* _typeIdHexLabel = nullptr;
    QLabel* _typeIdWarningLabel = nullptr;
    QSpinBox* _typeIdSpin = nullptr;
    QLineEdit* _typeNameEdit = nullptr;
    QPushButton* _typeColorBtn = nullptr;
    QSpinBox* _typeParamCountSpin = nullptr;
    QLabel* _paramRowLabels[4] { nullptr, nullptr, nullptr, nullptr };
    QLabel* _paramDefaultLabels[4] { nullptr, nullptr, nullptr, nullptr };
    QLineEdit* _paramNameEdits[4] { nullptr, nullptr, nullptr, nullptr };
    QSpinBox* _paramDefaultSpins[4] { nullptr, nullptr, nullptr, nullptr };

    // Placed Entities tab controls.
    QComboBox* _entityFilterCombo = nullptr;
    QComboBox* _entitySortCombo = nullptr;
    QListWidget* _entitiesList = nullptr;
    QPushButton* _duplicateEntityBtn = nullptr;
    QPushButton* _removeEntityBtn = nullptr;
    MapPreviewWidget* _entityMapPreview = nullptr;
    QComboBox* _entTypeCombo = nullptr;
    QPushButton* _entApplyDefaultsBtn = nullptr;
    QSpinBox* _entXSpin = nullptr;
    QSpinBox* _entYSpin = nullptr;
    QLabel* _entRoomLabel = nullptr;
    QLabel* _entParamLabels[4] { nullptr, nullptr, nullptr, nullptr };
    QSpinBox* _entParamSpins[4] { nullptr, nullptr, nullptr, nullptr };

    // Trigger Zones tab controls.
    QListWidget* _zonesList = nullptr;
    QPushButton* _duplicateZoneBtn = nullptr;
    QPushButton* _removeZoneBtn = nullptr;
    MapPreviewWidget* _zoneMapPreview = nullptr;
    QLineEdit* _zoneNameEdit = nullptr;
    QSpinBox* _zoneXSpin = nullptr;
    QSpinBox* _zoneYSpin = nullptr;
    QSpinBox* _zoneWSpin = nullptr;
    QSpinBox* _zoneHSpin = nullptr;
    QSpinBox* _zoneTagSpin = nullptr;
    QLabel* _zoneTagHexLabel = nullptr;
    QLabel* _zoneSummaryLabel = nullptr;

    bool _updatingUi = false;
};

#endif // VCHAR64_ENTITYEDITORDIALOG_H_
