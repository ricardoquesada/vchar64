/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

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

#ifndef VCHAR64_IMPORTVICEDIALOG_H_
#define VCHAR64_IMPORTVICEDIALOG_H_

// Guided-Stage 2-Pane VICE Snapshot Workbench dialog (`vchar64_ui`).
//
// Coordinates headless `vchar64::vice::ViceRipSession`, a private 1-thread
// cancelable `QThreadPool` running `ViceMemoryAnalyzer` (Pass A full analysis,
// Pass B interactive Tileset scan, and Pass B interactive Map scan), a single
// top header bar with segmented stages (`Charset | Tileset | Map | Bitmap`),
// a consolidated `Recipes` menu, an opt-in 64 KiB `ViceMemoryMapBar`, shared
// `ViceViewportToolbar`, 4 stage canvases (`ViceViewportCanvas`), right-hand
// `ViceInspectorPanel`, and a slim Destination & Asset Checklist footer.

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QSize>
#include <QSplitter>
#include <QStackedWidget>
#include <QString>
#include <QTabBar>
#include <QThreadPool>
#include <QTimer>
#include <QWidget>

#include "core/result.h"
#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/viceviewporttoolbar.h"

class ViceInspectorPanel;
class ViceViewportCanvas;

// Selected destination when `ImportVICEDialog` is accepted.
enum class ViceImportTarget : uint8_t {
    kNewProject = 0, // Adopt `takeImportedState()` into a new untitled document tab.
    kCurrentProject = 1, // Merge `takeMergePayload()` into the active document.
};

// Interactive 2-pane VICE Snapshot Workbench dialog for inspecting,
// auto-detecting, cropping, cherry-picking, and importing C64/C128 assets from
// a VICE `.vsf` snapshot.
class ImportVICEDialog : public QDialog {
    Q_OBJECT

public:
    explicit ImportVICEDialog(
        QWidget* parent = nullptr,
        const State* activeState = nullptr,
        const QString& activeDocumentTitle = QString(),
        const QString& preselectedPath = QString());
    ~ImportVICEDialog() override;

    // Returns the currently selected `.vsf` snapshot path.
    [[nodiscard]] const QString& getFilepath() const noexcept;

    // Loads and validates `filepath` synchronously, then starts async Pass-A
    // analysis. No-op when `filepath` is empty or matches the already-loaded
    // valid file.
    void setFilepath(const QString& filepath);

    // Flushes any coalesced drag sync and returns the live preview `State`, or
    // `nullptr` if no valid `.vsf` is loaded.
    [[nodiscard]] const State* previewState();

    // Returns whether the dialog targets a new project or the active project.
    [[nodiscard]] ViceImportTarget selectedTarget() const noexcept;

    // Transfers ownership of the finalized new-project `State` after `Accepted`.
    [[nodiscard]] std::unique_ptr<State> takeImportedState() noexcept;

    // Transfers the staged `ViceMergePayload` for Current Project merge.
    [[nodiscard]] vchar64::ViceMergePayload takeMergePayload() noexcept;

    // Returns the active `ViceMergeSelection` reflecting user checkboxes and
    // compatibility guards.
    [[nodiscard]] vchar64::ViceMergeSelection mergeSelection() const noexcept;

    // Writes the active `ViceRipRecipe` as indented schema-v2 JSON to `filepath`.
    [[nodiscard]] bool exportRecipeToFile(const QString& filepath) const;

    // Reads and applies a v1/v2 `.vchar64vice.json` recipe from `filepath`.
    [[nodiscard]] bool importRecipeFromFile(
        const QString& filepath,
        QString* errorMessage = nullptr);

    void accept() override;
    void done(int resultCode) override;

private:
    enum class ConfigSyncMode : uint8_t {
        kImmediate = 0,
        kCoalesceDrag = 1,
    };

    void buildUi();
    [[nodiscard]] QWidget* buildStageArea();
    [[nodiscard]] QWidget* buildDestinationFooter();
    void connectSignals();
    void connectCharsetSignals();
    void connectTilesetSignals();
    void connectMapSignals();
    void connectBitmapAndFooterSignals();
    void applyInitialGeometry();
    void rebuildRecipesMenu();

    bool loadSnapshotFile(const QString& filepath);
    void resetPreviewOnError(const QString& message);
    void applyDetectedVicDefaults(int ramBank = 0);

    void setActiveStage(ViceViewportToolbar::StageKind stage, bool syncModeConfig);
    [[nodiscard]] ViceViewportCanvas* primaryCanvasForCurrentStage() const noexcept;

    void scheduleCoalescedSync();
    void flushPendingSync();
    void flushPendingSyncInternal(bool keepDragActive);
    void onDragCoalesceTimeout();
    void requestInspectorThumbnailRefresh();
    void flushDeferredThumbnails();
    void applyConfigChange(
        const vchar64::vice::ViceRipConfig& config,
        ConfigSyncMode syncMode = ConfigSyncMode::kImmediate);
    void syncAllUiFromSession(uint32_t executedStages);
    void syncCanvasesFromSession();
    void clearAllCanvases();
    void refreshHeaderTelemetry();
    void refreshMemoryMapBarPins();
    void refreshRamBankCombo();
    void refreshMapDuplicateHalfBanner();
    void updateFooterSummaryAndButtons();

    void cancelAllAnalysis();
    void cancelPassBTilesetAnalysis();
    void cancelPassBMapAnalysis();
    void restorePassAMapDiscoveries();
    void startPassAAnalysis();
    void startPassBTilesetScan();
    void startPassBMapScan();
    void onPassAAnalysisFinished(vchar64::vice::ViceAnalysisResult analysis);
    void onPassBTilesetScanFinished(vchar64::vice::ViceTilesetScanResult scanResult);
    void onPassBMapScanFinished(vchar64::vice::ViceMapScanResult scanResult);

    [[nodiscard]] ViceMemoryMapBar::PinKind activePinForCurrentStage() const noexcept;
    [[nodiscard]] vchar64::vice::ViceRipRecipe captureCurrentRecipe() const;
    void applyRecipe(const vchar64::vice::ViceRipRecipe& recipe, bool recordUndo);
    void commitUndoAutoApplyIfChanged(const vchar64::vice::ViceRipRecipe& beforeRecipe);
    void applyAddressToPin(
        ViceMemoryMapBar::PinKind kind,
        uint16_t address,
        ConfigSyncMode syncMode = ConfigSyncMode::kImmediate);
    void applyMapDiscovery(
        const vchar64::vice::MapDiscovery& discovery,
        std::optional<QRect> crop);
    [[nodiscard]] vchar64::Result<void> finalizeAcceptedResult();

    void onBrowseClicked();
    void onFilepathEditingFinished();
    void onRamBankChanged(int index);
    void onAllowUnalignedToggled(bool checked);
    void onGridToggled(bool checked);
    void onCrtPreviewToggled(bool checked);
    void onColorSwatchClicked(int swatchSlot);
    void onResetColorsClicked();
    void onResetToVicClicked();
    void onTargetRadioChanged();
    void onLoadNamedPreset(const QString& presetName);
    void onSaveRipPreset();
    void onDeleteNamedPreset(const QString& presetName);
    void onImportRecipeClicked();
    void onExportRecipeClicked();

    void onSceneActivated(const vchar64::vice::ViceSceneDiscovery& scene);
    void onCharsetDiscoveryActivated(const vchar64::vice::CharsetDiscovery& discovery);
    void onPaletteClusterActivated(const vchar64::vice::VicRegisterCluster& cluster);
    void onTilesetDiscoveryActivated(const vchar64::vice::TilesetDiscovery& discovery);
    void onMapDiscoveryActivated(const vchar64::vice::MapDiscovery& discovery);
    void onMapDuplicateHalfCropActivated(const vchar64::vice::MapDiscovery& discovery, const QRect& crop);
    void onBitmapDiscoveryActivated(const vchar64::vice::BitmapDiscovery& discovery);
    void onUndoAutoApplyRequested();

    void onMemoryMapRegionActivated(vchar64::vice::MemoryRegionKind kind, uint16_t address);
    void onMemoryMapPinClicked(ViceMemoryMapBar::PinKind kind, uint16_t address);
    void onMemoryMapPinDragged(ViceMemoryMapBar::PinKind kind, uint16_t address);
    void onMemoryMapPinDragFinished(ViceMemoryMapBar::PinKind kind, uint16_t address);

    void onCharsetCanvasHovered(const QPoint& cell);
    void onScreenCanvasHovered(const QPoint& cell);
    void onScreenCanvasCellActivated(const QPoint& cell);
    void onTilesetCanvasHovered(const QPoint& cell);
    void onMapCanvasHovered(const QPoint& cell);
    void onMapCanvasCellActivated(const QPoint& cell);

    QPointer<const State> _activeState;
    QString _activeDocumentTitle;

    vchar64::vice::ViceRipSession _session;
    QThreadPool _analysisPool;
    QTimer _dragCoalesceTimer;

    bool _validVICEFile = false;
    QString _filepath;
    uint64_t _snapshotLoadRevision = 0U;
    bool _allowUnaligned = false;
    bool _gridVisible = false;
    bool _crtPreviewEnabled = false;
    bool _splitMapVisible = false;
    bool _pendingUiRefresh = false;
    bool _dragInProgress = false;
    bool _thumbnailsDirty = false;
    ViceViewportToolbar::StageKind _activeStage = ViceViewportToolbar::StageKind::kCharset;
    ViceMemoryMapBar::PinKind _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;

    uint64_t _passAGeneration = 0U;
    uint64_t _passBTilesetGeneration = 0U;
    uint64_t _passBMapGeneration = 0U;
    std::shared_ptr<std::atomic<bool>> _activePassACancel;
    std::shared_ptr<std::atomic<bool>> _activePassBTilesetCancel;
    std::shared_ptr<std::atomic<bool>> _activePassBMapCancel;
    bool _passAInFlight = false;
    bool _passBTilesetInFlight = false;
    bool _passBMapInFlight = false;
    bool _pendingPassBMapScanAfterPassA = false;
    bool _hasPassBMapResults = false;
    std::optional<vchar64::vice::ViceAnalysisResult> _lastAnalysisResult;
    std::vector<vchar64::vice::TilesetDiscovery> _lastPassBTilesets;
    std::vector<vchar64::vice::MapDiscovery> _lastPassBMapDiscoveries;
    std::optional<vchar64::vice::ViceRipRecipe> _undoAutoApplyRecipe;
    std::optional<vchar64::vice::MapDiscovery> _activeDuplicateHalfBanner;

    std::unique_ptr<State> _finalizedImportedState;
    vchar64::ViceMergePayload _finalizedMergePayload;
    vchar64::ViceMergeSelection _finalizedMergeSelection;

    // 1. Single-row Top Header Bar.
    QPushButton* _browseBtn = nullptr;
    QLineEdit* _filepathEdit = nullptr;
    QLabel* _hardwarePillLabel = nullptr;
    QComboBox* _ramBankCombo = nullptr;
    QTabBar* _stageTabBar = nullptr;
    QPushButton* _toggleMemoryMapBtn = nullptr;
    QPushButton* _recipesMenuBtn = nullptr;
    QMenu* _recipesMenu = nullptr;
    QLabel* _labelError = nullptr;

    // 2. Collapsible 64 KiB Memory Map Strip.
    QWidget* _memoryMapPanel = nullptr;
    ViceMemoryMapBar* _memoryMapBar = nullptr;

    // 3. 2-Pane Workbench Splitter (Left/Center Stage + Right Inspector).
    QSplitter* _workbenchSplitter = nullptr;
    ViceViewportToolbar* _viewportToolbar = nullptr;
    QStackedWidget* _stageCanvasStack = nullptr;
    ViceViewportCanvas* _charsetCanvas = nullptr;
    ViceViewportCanvas* _screenCanvas = nullptr;
    ViceViewportCanvas* _tilesetCanvas = nullptr;
    ViceViewportCanvas* _tilesetSplitMapCanvas = nullptr;
    QFrame* _duplicateHalfBanner = nullptr;
    QLabel* _duplicateHalfBannerLabel = nullptr;
    QPushButton* _applyDuplicateHalfCropBtn = nullptr;
    ViceViewportCanvas* _mapCanvas = nullptr;
    ViceViewportCanvas* _bitmapCanvas = nullptr;
    ViceInspectorPanel* _inspectorPanel = nullptr;

    // 4. Slim Destination & Asset Checklist Footer.
    QWidget* _targetRowWidget = nullptr;
    QRadioButton* _targetNewProjectRadio = nullptr;
    QRadioButton* _targetCurrentProjectRadio = nullptr;
    QCheckBox* _footerCharsetCheck = nullptr;
    QCheckBox* _footerTilesetCheck = nullptr;
    QCheckBox* _footerMaterialsCheck = nullptr;
    QCheckBox* _footerMapCheck = nullptr;
    QComboBox* _mapMergeModeCombo = nullptr;
    QCheckBox* _footerVicColorsCheck = nullptr;
    QLabel* _incompatibilityLabel = nullptr;
    QLabel* _actionPlanLabel = nullptr;
    QPushButton* _cancelBtn = nullptr;
    QPushButton* _importBtn = nullptr;
};

#endif // VCHAR64_IMPORTVICEDIALOG_H_
