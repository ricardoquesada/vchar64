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

#ifndef VCHAR64_VICE_UI_VICEINSPECTORPANEL_H_
#define VCHAR64_VICE_UI_VICEINSPECTORPANEL_H_

// Right-hand scrollable Context Inspector for the VICE Snapshot Workbench
// (`vchar64_ui`).
//
// Pairs a top pinned "Detected Scenes" strip (1-click cross-linked asset
// bundles + Undo Last Auto-Apply) with a stage-scoped QStackedWidget
// (Charset | Tileset | Map | Bitmap). Each stage presents its auto-detected
// visual candidates directly above its fine-tune RAM and geometry controls.

#include <array>
#include <cstdint>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QScrollArea>
#include <QSize>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QToolButton>
#include <QWidget>

#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/viceviewporttoolbar.h"

class ColorRectWidget;

namespace vchar64::vice {
class ViceRipSession;
class ViceSnapshot;
} // namespace vchar64::vice

class ViceInspectorPanel : public QWidget {
    Q_OBJECT

public:
    // Clickable palette swatch identifiers ($D021..$D024 plus Global FG).
    enum class SwatchSlot : int {
        kBg = 0,
        kMc1 = 1,
        kMc2 = 2,
        kBg3 = 3,
        kFg = 4,
    };

    explicit ViceInspectorPanel(QWidget* parent = nullptr);
    ~ViceInspectorPanel() override;

    // Switches the active stage page (Charset, Tileset, Map, or Bitmap).
    void setStage(ViceViewportToolbar::StageKind stage);

    // Passively synchronizes all inspector controls from `session` under
    // QSignalBlocker.
    void syncFromSession(
        vchar64::vice::ViceRipSession& session,
        bool allowUnaligned,
        bool validSnapshot);

    // Populates the pinned Live VIC-II Scene #0 immediately on snapshot load
    // before Pass-A background analysis finishes.
    void setActiveVicSummary(
        const vchar64::vice::ActiveVicSummary& summary,
        bool isC128 = false,
        int ramBank = 0);

    // Populates all discovery lists (Scenes, Charsets, Palettes, Tilesets,
    // Maps, Bitmaps) from a completed Pass-A analysis result.
    void setAnalysisResult(const vchar64::vice::ViceAnalysisResult& result);

    // Replaces only the Tileset candidates (e.g., after Pass-B tileset scan).
    void setTilesetDiscoveries(const std::vector<vchar64::vice::TilesetDiscovery>& tilesets);

    // Replaces only the Map candidates (e.g., after Pass-B map scan).
    void setMapDiscoveries(
        const std::vector<vchar64::vice::MapDiscovery>& discoveries,
        bool isPassA = false);

    // Re-renders UI-thread thumbnails for Charset, Tileset, Map, and Bitmap
    // candidates against the active preview State and snapshot. Skips Map
    // thumbnails when `previewState` is in Bitmap mode and clears all stage
    // dirty bits.
    void refreshThumbnails(
        const State* previewState,
        const vchar64::vice::ViceSnapshot* snapshot,
        int ramBank,
        vchar64::vice::ViceMapLayout mapLayout = vchar64::vice::ViceMapLayout::kRowMajor,
        bool map16BitLE = false);

    // Re-renders UI-thread thumbnails only for `stage` and clears that stage's
    // dirty bit, leaving hidden stages dirty for lazy refresh upon stage switch.
    void refreshStageThumbnails(
        ViceViewportToolbar::StageKind stage,
        const State* previewState,
        const vchar64::vice::ViceSnapshot* snapshot,
        int ramBank,
        vchar64::vice::ViceMapLayout mapLayout = vchar64::vice::ViceMapLayout::kRowMajor,
        bool map16BitLE = false);

    // Marks all four stages (or a single stage) dirty for deferred thumbnail
    // refreshes when hidden stages become visible.
    void markAllThumbnailStagesDirty() noexcept;
    void markThumbnailStageDirty(ViceViewportToolbar::StageKind stage) noexcept;
    [[nodiscard]] bool isThumbnailStageDirty(ViceViewportToolbar::StageKind stage) const noexcept;
    [[nodiscard]] ViceViewportToolbar::StageKind currentStage() const noexcept { return _currentStage; }
    // Counts how many times each stage's thumbnails were actually rendered
    // (intended for headless regression tests).
    [[nodiscard]] int stageThumbnailRefreshCount(ViceViewportToolbar::StageKind stage) const noexcept;

    // Clears all discovered lists and resets scanning state.
    void clearAnalysis();

    // Displays or hides the non-blocking scanning status label.
    void setScanning(bool scanning, const QString& message = QString());
    [[nodiscard]] bool isScanning() const noexcept;

    // Enables or disables the 1-click Undo button on the Detected Scenes bar.
    void setCanUndoAutoApply(bool enabled);

    // Remembered parameter helpers used when toggling modes or scrubbing.
    [[nodiscard]] int rememberedCharsetStep() const noexcept;
    [[nodiscard]] int rememberedScreenStep() const noexcept;
    [[nodiscard]] int rememberedTileTableAddress() const noexcept;
    [[nodiscard]] QSize rememberedTileSize() const noexcept;
    [[nodiscard]] int rememberedTileCount() const noexcept;
    [[nodiscard]] vchar64::vice::ViceTileLayout rememberedTileLayout() const noexcept;
    [[nodiscard]] State::TileLayoutMode rememberedFormulaicLayoutMode() const noexcept;
    [[nodiscard]] int rememberedTileInterleaved() const noexcept;
    [[nodiscard]] int rememberedCustomMapAddress() const noexcept;
    [[nodiscard]] QSize rememberedCustomMapSize() const noexcept;
    [[nodiscard]] vchar64::vice::ViceMapLayout rememberedMapLayout() const noexcept;
    [[nodiscard]] int rememberedMapStep() const noexcept;
    [[nodiscard]] bool isMap16BitChecked() const noexcept;
    [[nodiscard]] bool isBitmapMulticolorChecked() const noexcept;

    // Accessors for candidate lists & state (used by dialog & tests).
    [[nodiscard]] QListWidget* charsetCandidateListWidget() const noexcept;
    [[nodiscard]] QListWidget* tilesetCandidateListWidget() const noexcept;
    [[nodiscard]] QListWidget* mapCandidateListWidget() const noexcept;
    [[nodiscard]] const std::vector<vchar64::vice::MapDiscovery>& mapDiscoveries() const noexcept;

    [[nodiscard]] QSize sizeHint() const override;

signals:
    // Detected Scenes & Discovery activations.
    void sceneActivated(const vchar64::vice::ViceSceneDiscovery& scene);
    void undoAutoApplyRequested();
    void charsetDiscoveryActivated(const vchar64::vice::CharsetDiscovery& discovery);
    void extraCharsetAddressesChanged(const std::vector<uint16_t>& addresses);
    void paletteClusterActivated(const vchar64::vice::VicRegisterCluster& cluster);
    void tilesetDiscoveryActivated(const vchar64::vice::TilesetDiscovery& discovery);
    void mapDiscoveryActivated(const vchar64::vice::MapDiscovery& discovery);
    void mapDuplicateHalfCropActivated(
        const vchar64::vice::MapDiscovery& discovery,
        const QRect& suggestedCrop);
    void bitmapDiscoveryActivated(const vchar64::vice::BitmapDiscovery& discovery);

    // Stage 1: Charset & Screen parameters.
    void charsetAddressChanged(int address);
    void charsetAddressDragged(int address);
    void screenAddressChanged(int address);
    void screenAddressDragged(int address);
    void addressDragFinished();
    void allowUnalignedToggled(bool enabled);
    void vicBankSelected(int bankIndex);
    void charModeChanged(int comboIndex);
    void fgModeChanged(int comboIndex);
    void customColorRamChanged(bool enabled, int address);
    void swatchClicked(int swatchSlot);
    void resetColorsRequested();
    void focusedPointerChanged(ViceMemoryMapBar::PinKind kind);

    // Stage 2: Tileset parameters.
    void tilesetModeChanged(vchar64::vice::ViceTilesetMode mode);
    void formulaicGeometryChanged(QSize tileSize, State::TileLayoutMode layoutMode, int interleaved);
    void tileTableAddressChanged(int address);
    void tileTableAddressDragged(int address);
    void tileGeometryChanged(QSize tileSize, int tileCount, vchar64::vice::ViceTileLayout layout);
    void tileColorRamChanged(bool enabled, int address);
    void materialsRamChanged(bool enabled, int address, bool highNibble);
    void scanTilesetsRequested();

    // Stage 3: Map parameters.
    void mapSourceChanged(bool customMap);
    void mapAddressChanged(int address);
    void mapAddressDragged(int address);
    void mapGeometryChanged(QSize mapSize, vchar64::vice::ViceMapLayout layout, bool map16BitLE);
    void autoHeightRequested();
    void scanMapsRequested();

    // Stage 4: Bitmap parameters.
    void bitmapAddressChanged(int address);
    void bitmapAddressDragged(int address);
    void bitmapScreenAddressChanged(int address);
    void bitmapModeChanged(bool multicolor);

private:
    void buildUi();
    [[nodiscard]] QWidget* buildCharsetPage();
    [[nodiscard]] QWidget* buildTilesetPage();
    [[nodiscard]] QWidget* buildMapPage();
    [[nodiscard]] QWidget* buildBitmapPage();
    void connectSignals();
    void connectCharsetSignals();
    void connectTilesetSignals();
    void connectMapSignals();
    void connectBitmapSignals();

    void syncCharsetControls(vchar64::vice::ViceRipSession& session);
    void syncTilesetControls(const vchar64::vice::ViceRipConfig& config);
    void syncMapControls(const vchar64::vice::ViceRipConfig& config);
    void syncBitmapControls(vchar64::vice::ViceRipSession& session);

    void rebuildSceneList();
    void rebuildCharsetList();
    void syncCharsetListRowStates();
    void toggleExtraCharsetAddress(uint16_t address, bool include);
    void rebuildPaletteList();
    void rebuildTilesetList();
    void rebuildMapList();
    void rebuildBitmapList();
    void refreshCharsetThumbnails(const uint8_t* ram64k, const State* previewState);
    void refreshTilesetThumbnails(const uint8_t* ram64k, const State* previewState);
    void refreshMapThumbnails(
        const uint8_t* ram64k,
        const State* previewState,
        vchar64::vice::ViceMapLayout mapLayout,
        bool map16BitLE);
    void refreshBitmapThumbnails(const uint8_t* ram64k, const uint8_t* colorRam);
    void updateDuplicateHalfCropChip();
    void updateFormulaicControlsUi(uint8_t characterMode);

    struct CharsetRowWidgets {
        QLabel* thumbLabel = nullptr;
        QLabel* addressLabel = nullptr;
        QLabel* tagsLabel = nullptr;
        QLabel* primaryBadge = nullptr;
        QPushButton* bankToggleBtn = nullptr;
    };

    uint8_t _cachedCharacterMode = 0U;
    uint16_t _primaryCharsetAddress = 0x1000U;
    bool _multiCharsetEnabled = true;
    std::vector<uint16_t> _extraCharsetAddresses;
    std::vector<CharsetRowWidgets> _charsetRowWidgets;
    bool _allowUnaligned = false;
    bool _validSnapshot = false;
    bool _hadNonDefaultCharsetAdvanced = false;
    bool _hadNonDefaultTilesAdvanced = false;

    vchar64::vice::ActiveVicSummary _activeVic { };
    bool _isC128 = false;
    int _ramBank = 0;

    std::vector<vchar64::vice::ViceSceneDiscovery> _scenes;
    std::vector<vchar64::vice::CharsetDiscovery> _charsets;
    std::vector<vchar64::vice::VicRegisterCluster> _paletteClusters;
    std::vector<vchar64::vice::TilesetDiscovery> _tilesets;
    std::vector<vchar64::vice::MapDiscovery> _mapDiscoveries;
    std::vector<vchar64::vice::BitmapDiscovery> _bitmaps;

    bool _scanning = false;
    int _cropCandidateIndex = -1;
    ViceViewportToolbar::StageKind _currentStage = ViceViewportToolbar::StageKind::kCharset;
    uint32_t _dirtyThumbnailStages = 0U;
    std::array<int, 4> _stageThumbnailRefreshCounts { };

    // Top pinned Detected Scenes section.
    QLabel* _scanStatusLabel = nullptr;
    QPushButton* _undoAutoApplyBtn = nullptr;
    QListWidget* _sceneListWidget = nullptr;

    QScrollArea* _scrollArea = nullptr;
    QStackedWidget* _stageStack = nullptr;

    // Stage 0: Charset & Screen.
    QPushButton* _selectAllCharsetsBtn = nullptr;
    QPushButton* _clearExtraCharsetsBtn = nullptr;
    QLabel* _charsetsMultiHint = nullptr;
    QListWidget* _charsetListWidget = nullptr;
    QWidget* _palettesSection = nullptr;
    QListWidget* _paletteListWidget = nullptr;
    QToolButton* _charsetPrevBtn = nullptr;
    QSpinBox* _charsetAddrSpin = nullptr;
    QToolButton* _charsetNextBtn = nullptr;
    QSlider* _charsetSlider = nullptr;
    QToolButton* _screenPrevBtn = nullptr;
    QSpinBox* _screenAddrSpin = nullptr;
    QToolButton* _screenNextBtn = nullptr;
    QSlider* _screenSlider = nullptr;
    QComboBox* _charModeCombo = nullptr;
    QComboBox* _fgModeCombo = nullptr;
    QLabel* _labelBg = nullptr;
    ColorRectWidget* _swatchBg = nullptr;
    QLabel* _labelMc1 = nullptr;
    ColorRectWidget* _swatchMc1 = nullptr;
    QLabel* _labelMc2 = nullptr;
    ColorRectWidget* _swatchMc2 = nullptr;
    QLabel* _labelBg3 = nullptr;
    ColorRectWidget* _swatchBg3 = nullptr;
    QLabel* _labelFg = nullptr;
    ColorRectWidget* _swatchFg = nullptr;
    QPushButton* _resetColorsBtn = nullptr;
    QToolButton* _charsetAdvancedToggle = nullptr;
    QWidget* _charsetAdvancedDrawer = nullptr;
    std::array<QPushButton*, 4> _vicBankBtns { };
    QCheckBox* _allowUnalignedCheck = nullptr;
    QComboBox* _charsetStepCombo = nullptr;
    QComboBox* _screenStepCombo = nullptr;
    QCheckBox* _customColorRamCheck = nullptr;
    QSpinBox* _colorRamAddrSpin = nullptr;

    // Stage 1: Tileset.
    QPushButton* _scanTilesetsBtn = nullptr;
    QLabel* _tilesetsEmptyHint = nullptr;
    QListWidget* _tilesetListWidget = nullptr;
    QRadioButton* _layoutStandardRadio = nullptr;
    QRadioButton* _layoutFormulaicRadio = nullptr;
    QRadioButton* _layoutTileTableRadio = nullptr;
    QWidget* _tileGeometryWidget = nullptr;
    QWidget* _formulaicControlsWidget = nullptr;
    QComboBox* _formulaicPatternCombo = nullptr;
    QLabel* _tileInterleavedLabel = nullptr;
    QSpinBox* _tileInterleavedSpin = nullptr;
    QLabel* _formulaicSummaryLabel = nullptr;
    QWidget* _tileTableControlsWidget = nullptr;
    QToolButton* _tileTablePrevBtn = nullptr;
    QSpinBox* _tileTableAddrSpin = nullptr;
    QToolButton* _tileTableNextBtn = nullptr;
    QSlider* _tileTableSlider = nullptr;
    QSpinBox* _tileWidthSpin = nullptr;
    QSpinBox* _tileHeightSpin = nullptr;
    QSpinBox* _tileCountSpin = nullptr;
    QComboBox* _tileLayoutCombo = nullptr;
    QToolButton* _tilesAdvancedToggle = nullptr;
    QWidget* _tilesAdvancedDrawer = nullptr;
    QCheckBox* _tileColorRamCheck = nullptr;
    QSpinBox* _tileColorRamAddrSpin = nullptr;
    QCheckBox* _materialsRamCheck = nullptr;
    QSpinBox* _materialsRamAddrSpin = nullptr;
    QCheckBox* _materialsHighNibbleCheck = nullptr;

    // Stage 2: Map.
    QPushButton* _scanMapsBtn = nullptr;
    QLabel* _mapsEmptyHint = nullptr;
    QListWidget* _mapCandidateListWidget = nullptr;
    QPushButton* _duplicateHalfCropBtn = nullptr;
    QRadioButton* _mapSourceScreenRadio = nullptr;
    QRadioButton* _mapSourceCustomRadio = nullptr;
    QWidget* _customMapControlsWidget = nullptr;
    QToolButton* _mapPrevBtn = nullptr;
    QSpinBox* _mapAddrSpin = nullptr;
    QToolButton* _mapNextBtn = nullptr;
    QSlider* _mapSlider = nullptr;
    QComboBox* _mapStepCombo = nullptr;
    QSpinBox* _mapWidthSpin = nullptr;
    QPushButton* _mapWidthHalfBtn = nullptr;
    QPushButton* _mapWidthDoubleBtn = nullptr;
    QSpinBox* _mapHeightSpin = nullptr;
    QPushButton* _mapAutoHeightBtn = nullptr;
    QComboBox* _mapLayoutCombo = nullptr;
    QCheckBox* _map16BitCheck = nullptr;

    // Stage 3: Bitmap.
    QLabel* _bitmapsEmptyHint = nullptr;
    QListWidget* _bitmapListWidget = nullptr;
    QToolButton* _bitmapPrevBtn = nullptr;
    QSpinBox* _bitmapAddrSpin = nullptr;
    QToolButton* _bitmapNextBtn = nullptr;
    QSlider* _bitmapSlider = nullptr;
    QToolButton* _bitmapScreenPrevBtn = nullptr;
    QSpinBox* _bitmapScreenAddrSpin = nullptr;
    QToolButton* _bitmapScreenNextBtn = nullptr;
    QRadioButton* _bitmapHiResRadio = nullptr;
    QRadioButton* _bitmapMulticolorRadio = nullptr;
    QWidget* _bitmapBgRowWidget = nullptr;
    ColorRectWidget* _bitmapSwatchBg = nullptr;
    QToolButton* _bitmapAdvancedToggle = nullptr;
    QWidget* _bitmapAdvancedDrawer = nullptr;
    QCheckBox* _bitmapAllowUnalignedCheck = nullptr;
    QCheckBox* _bitmapCustomColorRamCheck = nullptr;
    QSpinBox* _bitmapColorRamAddrSpin = nullptr;
};

#endif // VCHAR64_VICE_UI_VICEINSPECTORPANEL_H_
