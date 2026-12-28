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

#ifndef VCHAR64_VICE_UI_VICESCANCOORDINATOR_H_
#define VCHAR64_VICE_UI_VICESCANCOORDINATOR_H_

// Asynchronous 3-pass VICE RAM scan coordinator owning a private 1-thread
// QThreadPool, generation counters, and cooperative cancellation tokens for
// Pass A (full analysis), Pass B Tileset discovery, and Pass B Map discovery.

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <QObject>
#include <QThreadPool>

#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"

namespace vchar64::vice {
class ViceSnapshot;
} // namespace vchar64::vice

class ViceScanCoordinator final : public QObject {
    Q_OBJECT

public:
    explicit ViceScanCoordinator(QObject* parent = nullptr);
    ~ViceScanCoordinator() override;

    // Cancels all queued/in-flight scans and invalidates pending callbacks.
    void cancelAll();
    // Cancels any in-flight Pass B tileset scan and invalidates its callback.
    void cancelPassBTileset();
    // Cancels any in-flight Pass B map scan and invalidates its callback.
    void cancelPassBMap();
    // Blocks until the private worker thread finishes any active scan.
    void waitForDone();

    [[nodiscard]] bool isPassAInFlight() const noexcept { return _passAInFlight; }
    [[nodiscard]] bool isPassBTilesetInFlight() const noexcept { return _passBTilesetInFlight; }
    [[nodiscard]] bool isPassBMapInFlight() const noexcept { return _passBMapInFlight; }

    // Schedules asynchronous Pass A full RAM analysis on `snapshot`.
    void startPassA(
        const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot,
        int ramBank);

    // Schedules asynchronous Pass B tileset discovery on `snapshot`.
    void startPassBTileset(
        const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot,
        int ramBank,
        uint16_t charsetAddress,
        uint16_t screenAddress,
        bool isMulticolor,
        std::vector<vchar64::vice::MapDiscovery> pairedMaps,
        std::vector<std::pair<int, int>> excludes,
        bool isEcm = false);

    // Schedules asynchronous Pass B map discovery on `snapshot`.
    void startPassBMap(
        const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot,
        vchar64::vice::ViceRipConfig config,
        int maxTileIndex,
        std::vector<std::pair<int, int>> excludes);

signals:
    void passAFinished(const vchar64::vice::ViceAnalysisResult& analysis);
    void passBTilesetFinished(const vchar64::vice::ViceTilesetScanResult& result);
    void passBMapFinished(const vchar64::vice::ViceMapScanResult& result);

private:
    QThreadPool _analysisPool;
    uint64_t _passAGeneration = 0U;
    uint64_t _passBTilesetGeneration = 0U;
    uint64_t _passBMapGeneration = 0U;
    std::shared_ptr<std::atomic<bool>> _activePassACancel;
    std::shared_ptr<std::atomic<bool>> _activePassBTilesetCancel;
    std::shared_ptr<std::atomic<bool>> _activePassBMapCancel;
    bool _passAInFlight = false;
    bool _passBTilesetInFlight = false;
    bool _passBMapInFlight = false;
};

#endif // VCHAR64_VICE_UI_VICESCANCOORDINATOR_H_
