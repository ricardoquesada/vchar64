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

#include "ui/activedocumentrelay.h"

#include <cstddef>

#include <QMetaObject>
#include <QObject>
#include <QUndoStack>

#include "state.h"

namespace {

// 35 State signals + 6 QUndoStack signals + 1 QObject::destroyed forwarder.
constexpr size_t kExpectedConnectionCount = 42U;

} // namespace

ActiveDocumentRelay::ActiveDocumentRelay(QObject* parent)
    : QObject(parent)
{
}

ActiveDocumentRelay::~ActiveDocumentRelay()
{
    detachConnections();
}

void ActiveDocumentRelay::setActiveState(State* next_state)
{
    if (_boundRawState == next_state) {
        return;
    }

    detachConnections();
    _activeState = next_state;
    _boundRawState = next_state;

    if (next_state == nullptr) {
        emit activeStateChanged(nullptr);
        return;
    }

    _activeConnections.reserve(kExpectedConnectionCount);

    _activeConnections.push_back(
        connect(next_state, &State::tilePropertiesUpdated, this, &ActiveDocumentRelay::tilePropertiesUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::tileCompositionUpdated, this, &ActiveDocumentRelay::tileCompositionUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::mapSizeUpdated, this, &ActiveDocumentRelay::mapSizeUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::mapContentUpdated, this, &ActiveDocumentRelay::mapContentUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::bytesUpdated, this, &ActiveDocumentRelay::bytesUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::tileUpdated, this, &ActiveDocumentRelay::tileUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::charsetUpdated, this, &ActiveDocumentRelay::charsetUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::colorPropertiesUpdated, this, &ActiveDocumentRelay::colorPropertiesUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::selectedPenChanged, this, &ActiveDocumentRelay::selectedPenChanged));
    _activeConnections.push_back(
        connect(next_state, &State::characterModeChanged, this, &ActiveDocumentRelay::characterModeChanged));
    _activeConnections.push_back(
        connect(next_state, &State::multicolorModeToggled, this, &ActiveDocumentRelay::multicolorModeToggled));
    _activeConnections.push_back(
        connect(next_state, &State::contentsChanged, this, &ActiveDocumentRelay::contentsChanged));
    _activeConnections.push_back(
        connect(next_state, &State::charIndexUpdated, this, &ActiveDocumentRelay::charIndexUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::tileIndexUpdated, this, &ActiveDocumentRelay::tileIndexUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::mapIndexUpdated, this, &ActiveDocumentRelay::mapIndexUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::mapNamesUpdated, this, &ActiveDocumentRelay::mapNamesUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::fontKerningUpdated, this, &ActiveDocumentRelay::fontKerningUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::tileColorUpdated, this, &ActiveDocumentRelay::tileColorUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::charColorUpdated, this, &ActiveDocumentRelay::charColorUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::charMaterialUpdated, this, &ActiveDocumentRelay::charMaterialUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::tileTagUpdated, this, &ActiveDocumentRelay::tileTagUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::tileNameUpdated, this, &ActiveDocumentRelay::tileNameUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::materialPaletteUpdated, this, &ActiveDocumentRelay::materialPaletteUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::terrainSetsUpdated, this, &ActiveDocumentRelay::terrainSetsUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::roomGridUpdated, this, &ActiveDocumentRelay::roomGridUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::roomColorOverridesUpdated, this, &ActiveDocumentRelay::roomColorOverridesUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::activeRoomChanged, this, &ActiveDocumentRelay::activeRoomChanged));
    _activeConnections.push_back(
        connect(next_state, &State::charsetBanksUpdated, this, &ActiveDocumentRelay::charsetBanksUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::activeBankChanged, this, &ActiveDocumentRelay::activeBankChanged));
    _activeConnections.push_back(
        connect(next_state, &State::mapBankUpdated, this, &ActiveDocumentRelay::mapBankUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::roomBankOverridesUpdated, this, &ActiveDocumentRelay::roomBankOverridesUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::entityLayerUpdated, this, &ActiveDocumentRelay::entityLayerUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::animationsUpdated, this, &ActiveDocumentRelay::animationsUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::hardwareProfileUpdated, this, &ActiveDocumentRelay::hardwareProfileUpdated));
    _activeConnections.push_back(
        connect(next_state, &State::keyMapUpdated, this, &ActiveDocumentRelay::keyMapUpdated));

    if (QUndoStack* undo_stack = next_state->getUndoStack()) {
        _activeConnections.push_back(
            connect(undo_stack, &QUndoStack::cleanChanged, this, &ActiveDocumentRelay::undoCleanChanged));
        _activeConnections.push_back(
            connect(undo_stack, &QUndoStack::canUndoChanged, this, &ActiveDocumentRelay::canUndoChanged));
        _activeConnections.push_back(
            connect(undo_stack, &QUndoStack::canRedoChanged, this, &ActiveDocumentRelay::canRedoChanged));
        _activeConnections.push_back(
            connect(undo_stack, &QUndoStack::indexChanged, this, &ActiveDocumentRelay::undoIndexChanged));
        _activeConnections.push_back(
            connect(undo_stack, &QUndoStack::undoTextChanged, this, &ActiveDocumentRelay::undoTextChanged));
        _activeConnections.push_back(
            connect(undo_stack, &QUndoStack::redoTextChanged, this, &ActiveDocumentRelay::redoTextChanged));
    }

    // Compare against _boundRawState because QPointer clears its internal weak reference
    // prior to QObject::destroyed slot invocation during ~QObject().
    _activeConnections.push_back(
        connect(next_state, &QObject::destroyed, this, [this, next_state]() {
            if (_boundRawState == next_state) {
                detachConnections();
                _activeState = nullptr;
                _boundRawState = nullptr;
                emit activeStateChanged(nullptr);
            }
        }));

    emit activeStateChanged(next_state);
}

void ActiveDocumentRelay::detachConnections() noexcept
{
    for (const QMetaObject::Connection& connection : _activeConnections) {
        QObject::disconnect(connection);
    }
    _activeConnections.clear();
}
