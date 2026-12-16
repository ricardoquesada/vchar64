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

// Two-column VICE Snapshot Studio dialog and destination enum (`vchar64_ui`).
//
// Thin Studio shell coordinating headless `vchar64::vice::ViceRipSession`, a
// private 1-thread cancelable `QThreadPool` for async Pass-A/Pass-B static RAM
// analysis (`ViceMemoryAnalyzer`), interactive 64 KiB `ViceMemoryMapBar`,
// collapsible `ViceDiscoverySidebar`, three workspace tabs (`ViceCharsetTab`,
// `ViceTilesTab`, `ViceMapTab`), C128 RAM bank switching, versioned
// `.vchar64vice.json` recipe export/import, and the destination footer.

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <QDialog>
#include <QRect>
#include <QSize>
#include <QString>
#include <QThreadPool>
#include <QTimer>

#include "core/result.h"
#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/vicetilestab.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QResizeEvent;
class QSplitter;
class QTabWidget;
class QWidget;
class ViceCharsetTab;
class ViceDiscoverySidebar;
class ViceMapTab;

// Selected destination when `ImportVICEDialog` is accepted.
enum class ViceImportTarget : uint8_t {
    kNewProject = 0, // Adopt `takeImportedState()` into a new untitled document tab.
    kCurrentProject = 1, // Merge `takeMergePayload()` into the active document.
};

// Interactive 2-column VICE Snapshot Studio dialog for inspecting, discovering,
// cropping, cherry-picking, and importing C64/C128 assets from a VICE `.vsf`
// snapshot.
class ImportVICEDialog : public QDialog {
    Q_OBJECT

public:
    // Constructs the VICE Snapshot Studio dialog.
    //
    // `activeState` optionally enables "Import into Current Project" and live
    // `CheckViceMergeCompatibility()` diagnostics, with `activeDocumentTitle`
    // displayed in target/plan labels. `preselectedPath` loads an explicit
    // `.vsf` file immediately; when empty, the dialog auto-loads
    // `Preferences::getLastViceSnapshotPath()` if that file still exists on
    // disk.
    explicit ImportVICEDialog(
        QWidget* parent = nullptr,
        const State* activeState = nullptr,
        const QString& activeDocumentTitle = QString(),
        const QString& preselectedPath = QString());
    // Stops coalesced drag timers, cancels queued/in-flight background analysis
    // (`_analysisPool.clear()` and `_analysisPool.waitForDone()`), and
    // disconnects child-widget signals before `~QWidget()` destroys children.
    ~ImportVICEDialog() override;

    // Returns the currently selected `.vsf` snapshot path.
    [[nodiscard]] const QString& getFilepath() const noexcept;

    // Loads and validates `filepath` synchronously, then starts async Pass-A
    // analysis. No-op when `filepath` is empty or matches the already-loaded
    // valid file.
    void setFilepath(const QString& filepath);

    // Flushes any coalesced drag sync and returns the live preview `State`, or
    // `nullptr` if no valid `.vsf` is loaded.
    [[nodiscard]] const State* previewState() const;

    // Returns whether the dialog targets a new project or the active project.
    [[nodiscard]] ViceImportTarget selectedTarget() const noexcept;

    // Transfers ownership of the finalized new-project `State` after
    // `Accepted`. Returns `nullptr` if canceled, Current Project was chosen, or
    // the state was already consumed.
    [[nodiscard]] std::unique_ptr<State> takeImportedState() noexcept;

    // Transfers the staged `ViceMergePayload` for Current Project merge.
    [[nodiscard]] vchar64::ViceMergePayload takeMergePayload() noexcept;

    // Returns the active `ViceMergeSelection` reflecting user checkboxes and
    // compatibility guards.
    [[nodiscard]] vchar64::ViceMergeSelection mergeSelection() const noexcept;

    // Writes the active `ViceRipRecipe` as indented schema-v2 JSON to
    // `filepath`.
    [[nodiscard]] bool exportRecipeToFile(const QString& filepath) const;

    // Reads and applies a v1/v2 `.vchar64vice.json` recipe from `filepath`.
    // When `errorMessage` is non-null, populates a diagnostic string on failure.
    [[nodiscard]] bool importRecipeFromFile(
        const QString& filepath,
        QString* errorMessage = nullptr);

    // Flushes pending syncs, finalizes the new-project `State` or merge
    // payload, persists snapshot preferences and dialog geometry, and accepts
    // the dialog.
    void accept() override;

    // Persists dialog geometry on close (`accept` or `reject`).
    void done(int resultCode) override;

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void buildUi();
    [[nodiscard]] QWidget* buildDestinationFooter();
    void connectSignals();
    void connectHeaderSignals();
    void connectWorkspaceSignals();
    void connectFooterSignals();
    void applyInitialGeometry();
    void applyResponsiveSidebarState();
    void setSidebarVisibleExplicit(bool visible, bool persistPreference);

    bool loadSnapshotFile(const QString& filepath);
    void resetPreviewOnError(const QString& message);
    void applyDetectedVicDefaults(int ramBank = 0);

    void scheduleCoalescedSync();
    void flushPendingSync();
    void flushPendingSyncInternal(bool keepDragActive);
    void onDragCoalesceTimeout();
    void requestSidebarThumbnailRefresh();
    void flushDeferredSidebarThumbnails();
    void applyConfigChange(const vchar64::vice::ViceRipConfig& cfg, bool fromDrag = false);
    void syncAllUiFromSession(uint32_t executedStages);
    void refreshTelemetryBar();
    void refreshMemoryMapBarPins();
    void refreshRamBankCombo();
    void refreshPresetCombo();
    void refreshMapDuplicateHalfBanner();
    void updateFooterSummaryAndButtons();

    void cancelAllAnalysis();
    void cancelPassBAnalysis();
    void restorePassAMapDiscoveries();
    void startPassAAnalysis();
    void startPassBMapScan();
    void onPassAAnalysisFinished(vchar64::vice::ViceAnalysisResult analysis);
    void onPassBMapScanFinished(vchar64::vice::ViceMapScanResult scanResult);

    [[nodiscard]] ViceMemoryMapBar::PinKind activePinForCurrentTab() const noexcept;
    [[nodiscard]] vchar64::vice::ViceRipRecipe captureCurrentRecipe() const;
    void applyRecipe(const vchar64::vice::ViceRipRecipe& recipe, bool recordUndo);
    void commitUndoAutoApplyIfChanged(const vchar64::vice::ViceRipRecipe& beforeRecipe);
    void applyAddressToPin(ViceMemoryMapBar::PinKind kind, uint16_t address, bool fromDrag);
    [[nodiscard]] vchar64::Result<void> finalizeAcceptedResult();

    void onBrowseClicked();
    void onFilepathEditingFinished();
    void onRamBankChanged(int index);
    void onTabChanged(int index);
    void onAllowUnalignedToggled(bool checked);
    void onGridToggled(bool checked);
    void onCrtPreviewToggled(bool checked);
    void onColorSwatchClicked(int swatchSlot);
    void onResetColorsClicked();
    void onResetToVicClicked();
    void onTargetRadioChanged();
    void onLoadRipPreset();
    void onSaveRipPreset();
    void onDeleteRipPreset();
    void onImportRecipeClicked();
    void onExportRecipeClicked();

    void onActiveVicDiscoveryActivated();
    void onCharsetDiscoveryActivated(const vchar64::vice::CharsetDiscovery& discovery);
    void onPaletteClusterActivated(const vchar64::vice::VicRegisterCluster& cluster);
    void onMapDiscoveryActivated(const vchar64::vice::MapDiscovery& discovery);
    void onMapDuplicateHalfCropActivated(const vchar64::vice::MapDiscovery& discovery, const QRect& crop);
    void onUndoAutoApplyRequested();

    void onMemoryMapRegionActivated(vchar64::vice::MemoryRegionKind kind, uint16_t address);
    void onMemoryMapPinClicked(ViceMemoryMapBar::PinKind kind, uint16_t address);
    void onMemoryMapPinDragged(ViceMemoryMapBar::PinKind kind, uint16_t address);
    void onMemoryMapPinDragFinished(ViceMemoryMapBar::PinKind kind, uint16_t address);

    const State* _activeState = nullptr;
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
    bool _pendingUiRefresh = false;
    bool _dragInProgress = false;
    bool _sidebarThumbnailsDirty = false;
    bool _sidebarPrefVisible = true;
    bool _userToggledSidebarInSession = false;
    ViceMemoryMapBar::PinKind _focusedTab1Pin = ViceMemoryMapBar::PinKind::kCharset;

    uint64_t _passAGeneration = 0U;
    uint64_t _passBGeneration = 0U;
    std::shared_ptr<std::atomic<bool>> _activePassACancel;
    std::shared_ptr<std::atomic<bool>> _activePassBCancel;
    bool _passAInFlight = false;
    bool _passBInFlight = false;
    bool _hasPassBMapResults = false;
    std::optional<vchar64::vice::ViceAnalysisResult> _lastAnalysisResult;
    std::vector<vchar64::vice::MapDiscovery> _lastPassBMapDiscoveries;
    std::optional<vchar64::vice::ViceRipRecipe> _undoAutoApplyRecipe;

    std::unique_ptr<State> _finalizedImportedState;
    vchar64::ViceMergePayload _finalizedMergePayload;
    vchar64::ViceMergeSelection _finalizedMergeSelection;

    // Top bar, telemetry, collapsible Presets/Recipes & 64 KiB Memory Map Bar.
    QLineEdit* _filepathEdit = nullptr;
    QPushButton* _browseBtn = nullptr;
    QLabel* _ramBankLabel = nullptr;
    QComboBox* _ramBankCombo = nullptr;
    QPushButton* _toggleSidebarBtn = nullptr;
    QPushButton* _toggleMemoryMapBtn = nullptr;
    QPushButton* _togglePresetsBtn = nullptr;
    QWidget* _presetsDrawer = nullptr;
    QComboBox* _presetCombo = nullptr;
    QPushButton* _loadPresetBtn = nullptr;
    QPushButton* _savePresetBtn = nullptr;
    QPushButton* _delPresetBtn = nullptr;
    QPushButton* _importRecipeBtn = nullptr;
    QPushButton* _exportRecipeBtn = nullptr;
    QPushButton* _resetVicBtn = nullptr;
    QLabel* _labelError = nullptr;
    QLabel* _telemetryLine1 = nullptr;
    QLabel* _telemetryLine2 = nullptr;
    QWidget* _memoryMapPanel = nullptr;
    ViceMemoryMapBar* _memoryMapBar = nullptr;

    // Two-column Studio Splitter (Discovery Sidebar + 3 Workspace Tabs).
    QSplitter* _studioSplitter = nullptr;
    ViceDiscoverySidebar* _discoverySidebar = nullptr;
    QTabWidget* _tabWidget = nullptr;
    ViceCharsetTab* _charsetTab = nullptr;
    ViceTilesTab* _tilesTab = nullptr;
    ViceMapTab* _mapTab = nullptr;

    // Footer: Destination & Asset Checklist.
    QWidget* _targetRowWidget = nullptr;
    QRadioButton* _targetNewProjectRadio = nullptr;
    QRadioButton* _targetCurrentProjectRadio = nullptr;
    QCheckBox* _footerCharsetCheck = nullptr;
    QCheckBox* _footerTilesetCheck = nullptr;
    QCheckBox* _footerMaterialsCheck = nullptr;
    QCheckBox* _footerMapCheck = nullptr;
    QWidget* _mapMergeModeWidget = nullptr;
    QRadioButton* _mapAddTabRadio = nullptr;
    QRadioButton* _mapReplaceActiveRadio = nullptr;
    QCheckBox* _footerVicColorsCheck = nullptr;
    QLabel* _incompatibilityLabel = nullptr;
    QLabel* _actionPlanLabel = nullptr;
    QPushButton* _cancelBtn = nullptr;
    QPushButton* _importBtn = nullptr;
};

#endif // VCHAR64_IMPORTVICEDIALOG_H_
