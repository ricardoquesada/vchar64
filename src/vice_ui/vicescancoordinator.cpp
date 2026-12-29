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

#include "vice_ui/vicescancoordinator.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QThreadPool>
#include <Qt>

#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"
#include "vice/vicesnapshot.h"

namespace {

constexpr int kMaxPassBMapCandidates = 12;

} // namespace

ViceScanCoordinator::ViceScanCoordinator(QObject* parent)
    : QObject(parent)
{
    _analysisPool.setMaxThreadCount(1);
}

ViceScanCoordinator::~ViceScanCoordinator()
{
    cancelAll();
    _analysisPool.waitForDone();
}

void ViceScanCoordinator::cancelAll()
{
    ++_passAGeneration;
    ++_passBTilesetGeneration;
    ++_passBMapGeneration;
    if (_activePassACancel) {
        _activePassACancel->store(true, std::memory_order_relaxed);
    }
    if (_activePassBTilesetCancel) {
        _activePassBTilesetCancel->store(true, std::memory_order_relaxed);
    }
    if (_activePassBMapCancel) {
        _activePassBMapCancel->store(true, std::memory_order_relaxed);
    }
    _passAInFlight = false;
    _passBTilesetInFlight = false;
    _passBMapInFlight = false;
    _analysisPool.clear();
}

void ViceScanCoordinator::cancelPassBTileset()
{
    ++_passBTilesetGeneration;
    if (_activePassBTilesetCancel) {
        _activePassBTilesetCancel->store(true, std::memory_order_relaxed);
    }
    _passBTilesetInFlight = false;
}

void ViceScanCoordinator::cancelPassBMap()
{
    ++_passBMapGeneration;
    if (_activePassBMapCancel) {
        _activePassBMapCancel->store(true, std::memory_order_relaxed);
    }
    _passBMapInFlight = false;
}

void ViceScanCoordinator::waitForDone()
{
    _analysisPool.waitForDone();
}

void ViceScanCoordinator::startPassA(
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot,
    int ram_bank)
{
    if (!snapshot) {
        return;
    }

    cancelAll();
    const uint64_t generation = _passAGeneration;
    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    _activePassACancel = cancel_flag;
    _passAInFlight = true;

    QObject* const receiver = this;
    QPointer<ViceScanCoordinator> weak_self(this);
    _analysisPool.start([receiver, weak_self, snapshot, ram_bank, generation, cancel_flag]() {
        if (cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        vchar64::vice::ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(
            *snapshot,
            ram_bank,
            cancel_flag.get());
        if (analysis.wasCanceled || cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        QMetaObject::invokeMethod(
            receiver,
            [weak_self, generation, analysis = std::move(analysis)]() mutable {
                if (weak_self.isNull() || weak_self->_passAGeneration != generation) {
                    return;
                }
                weak_self->_passAInFlight = false;
                emit weak_self->passAFinished(analysis);
            },
            Qt::QueuedConnection);
    });
}

void ViceScanCoordinator::startPassBTileset(
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot,
    int ram_bank,
    uint16_t charset_address,
    uint16_t screen_address,
    bool is_multicolor,
    std::vector<vchar64::vice::MapDiscovery> paired_maps,
    std::vector<std::pair<int, int>> excludes,
    bool is_ecm)
{
    if (!snapshot) {
        return;
    }

    cancelPassBTileset();
    const uint64_t generation = _passBTilesetGeneration;
    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    _activePassBTilesetCancel = cancel_flag;
    _passBTilesetInFlight = true;

    QObject* const receiver = this;
    QPointer<ViceScanCoordinator> weak_self(this);
    _analysisPool.start([receiver, weak_self, snapshot, ram_bank, charset_address, screen_address, is_multicolor, is_ecm, paired_maps = std::move(paired_maps), excludes = std::move(excludes), generation, cancel_flag]() {
        if (cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        vchar64::vice::ViceTilesetScanResult tileset_scan_result = vchar64::vice::ScanViceTilesetDiscoveries(
            *snapshot,
            ram_bank,
            charset_address,
            screen_address,
            is_multicolor,
            paired_maps,
            excludes,
            cancel_flag.get(),
            8,
            is_ecm);
        if (tileset_scan_result.wasCanceled || cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        QMetaObject::invokeMethod(
            receiver,
            [weak_self, generation, tileset_scan_result = std::move(tileset_scan_result)]() mutable {
                if (weak_self.isNull() || weak_self->_passBTilesetGeneration != generation) {
                    return;
                }
                weak_self->_passBTilesetInFlight = false;
                emit weak_self->passBTilesetFinished(tileset_scan_result);
            },
            Qt::QueuedConnection);
    });
}

void ViceScanCoordinator::startPassBMap(
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot,
    vchar64::vice::ViceRipConfig config,
    int max_tile_index,
    std::vector<std::pair<int, int>> excludes)
{
    if (!snapshot) {
        return;
    }

    cancelPassBMap();
    const uint64_t generation = _passBMapGeneration;
    const int ram_bank = config.ramBank;
    const vchar64::vice::ViceMapLayout map_layout = config.mapLayout;
    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    _activePassBMapCancel = cancel_flag;
    _passBMapInFlight = true;

    // Capture a value snapshot of `config` so the worker runs screen-anchored
    // matching safely off the UI thread.
    QObject* const receiver = this;
    QPointer<ViceScanCoordinator> weak_self(this);
    _analysisPool.start([receiver, weak_self, snapshot, config = std::move(config), ram_bank, max_tile_index, map_layout, excludes = std::move(excludes), generation, cancel_flag]() {
        if (cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        vchar64::vice::ViceMapScanResult scan_result = vchar64::vice::ScanViceMapDiscoveries(
            *snapshot,
            ram_bank,
            max_tile_index,
            map_layout,
            excludes,
            cancel_flag.get(),
            kMaxPassBMapCandidates,
            &config);
        if (scan_result.wasCanceled || cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        QMetaObject::invokeMethod(
            receiver,
            [weak_self, generation, scan_result = std::move(scan_result)]() mutable {
                if (weak_self.isNull() || weak_self->_passBMapGeneration != generation) {
                    return;
                }
                weak_self->_passBMapInFlight = false;
                emit weak_self->passBMapFinished(scan_result);
            },
            Qt::QueuedConnection);
    });
}
