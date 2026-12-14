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

/**
 * @file mainwindow.h
 * @brief Top-level desktop application shell and `DocumentSession` RAII owner (`vchar64` GUI target).
 *
 * Orchestrates multiple concurrent `State` documents via a central document tab bar
 * above the primary `MapWidget` canvas, routes active-document signals exclusively
 * through `ActiveDocumentRelay` (`O(1)` connections regardless of open tab count),
 * wires `ClipboardCodec` MIME Copy/Cut/Paste, and manages target-explicit save and
 * close lifecycles.
 */

#pragma once

#include <memory>
#include <vector>

#include <QColor>
#include <QMainWindow>
#include <QMetaObject>
#include <QPointer>
#include <QSize>
#include <QString>
#include <QVector>

#include "fileutils.h"
#include "mapwidget.h"
#include "state.h"

QT_BEGIN_NAMESPACE
class QUndoView;
class QComboBox;
class QLabel;
class QLineEdit;
class QMenu;
class QSpinBox;
class QStackedWidget;
class QTabBar;
class QToolButton;
class QEvent;
class QCloseEvent;
class QDragEnterEvent;
class QDragLeaveEvent;
class QDropEvent;
class QKeyEvent;
class QResizeEvent;
QT_END_NAMESPACE

namespace Ui {
class MainWindow;
}

class ActiveDocumentRelay;
class BigCharWidget;
class State;
class WelcomeWidget;
class ZoomableView;
struct UpdateInfo;

namespace vchar64 {
struct AssetOptimizationOptions;
struct AssetOptimizationPlan;
struct AssetOptimizationStats;
}

/**
 * @brief Primary application window owning open `DocumentSession` instances, docks, and actions.
 *
 * Ownership model:
 *
 * - Each open project lives in a `DocumentSession` owning `std::unique_ptr<State>`,
 *   indexed 1:1 with `_documentTabBar`.
 * - The central `MapWidget` and all dock canvases (`BigCharWidget`, `CharsetWidget`,
 *   `TilesetWidget`, `PaletteWidget`) observe the active document exclusively through
 *   `ActiveDocumentRelay` using non-owning `QPointer<State>` references.
 */
class MainWindow : public QMainWindow {
    Q_OBJECT

    static constexpr int MAX_RECENT_FILES = 20;

public:
    static MainWindow* getInstance();
    static void deleteInstance();

    /**
     * @brief Adopts exclusive RAII ownership of @p state into an MDI DocumentSession.
     */
    BigCharWidget* adoptDocument(std::unique_ptr<State> state);

    /**
     * @brief Saves @p targetState in place (or prompts Save As if never saved).
     *
     * Operates explicitly on @p targetState even when its MDI subwindow is inactive.
     * @return true if the document was saved cleanly; false on user cancel or I/O error.
     */
    bool saveDocument(State* targetState);

    /**
     * @brief Prompts for a destination path and saves @p targetState as a `.vchar64proj`.
     * @return true if saved cleanly; false on user cancel or I/O error.
     */
    bool saveAsDocument(State* targetState);

    /**
     * @brief Prompts to save @p targetState if modified, then closes its tab and destroys its session.
     * @return true if the document closed cleanly; false if the user canceled or saving failed.
     */
    bool closeDocument(int index);

    /**
     * @brief Prompts to save every dirty document before closing any tab; aborts with all
     *        documents intact if any prompt is canceled or fails to save.
     * @return true if all documents closed cleanly; false if closing was canceled.
     */
    bool closeAllDocuments();

    void openDefaultDocument();
    void readSettings();
    /** @brief Returns true when no persisted geometry exists or the restored window is maximized. */
    [[nodiscard]] bool shouldStartMaximized() const noexcept { return _startMaximized; }
    /**
     * @brief Applies a palette swatch click to the active pen and, when `MapWidget`
     *        is focused in `SELECT_MODE` under `FOREGROUND_COLOR_PER_CHAR`, recolors
     *        the selected map cells in a single undo macro.
     */
    void applyPaletteColor(int pen, int color);

public slots:
    void serverConnected();
    void serverDisconnected();
    void serverPreviewError(const QString& message);
    void viceMonitorConnected();
    void viceMonitorDisconnected();
    void viceMonitorPreviewError(const QString& message);
    void onUpdateAvailable(const UpdateInfo& info);
    void onUpdateUpToDate();
    void onUpdateCheckFailed(const QString& reason);
    void documentWasModified();
    void onActiveStateChanged(State* state);
    void onCharIndexUpdated(int charIndex);
    void onTileIndexUpdated(int tileIndex);
    /** @brief Synchronizes map tabs, map menu actions, and the status bar when the active map changes. */
    void onMapIndexUpdated(int mapIndex);
    /** @brief Synchronizes mode controls, pen labels/enables, status bar, and tile transforms with `mode`. */
    void onCharacterModeChanged(State::CharacterMode mode);
    /** @brief Refreshes pen enables, tile transforms, and color UI when Multicolor status changes. */
    void onMulticolorModeToggled(bool newvalue);
    void onTilePropertiesUpdated();
    void onTileCompositionUpdated(int tileIndex);
    bool openFile(const QString& fileName);
    void showMessageOnStatusBar(const QString& message);
    void onColorPropertiesUpdated(int pen);
    void onCharColorUpdated(int charIndex);
    void onCharMaterialUpdated(int charIndex);
    void onTileTagUpdated(int tileIndex);
    void onTileNameUpdated(int tileIndex);
    void onOpenRecentFileTriggered();
    void onSpinBoxValueChanged(int tileIndex);
    void onClipboardDataChanged();
    bool on_actionSave_triggered();
    void refresh();

protected:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    bool _openFile(const QString& fileName);
    bool activateIfAlreadyOpen(const QString& fileName);
    void saveSettings();
    void createActions();
    void createDefaults();
    void createUndoView();
    void wireActiveDocumentRelay();
    void setupStatusBar();
    void setupCharsetDock();
    void setupTilesetDock();
    void syncCharsetMetadataControls(const State* state);
    void syncTilesetMetadataControls(const State* state);
    void syncTerrainSelector(const State* state);
    void syncEntityTypeSelector(const State* state);
    void setMaterialVisionEnabled(bool enabled);
    void runMaterialPaletteDialog();
    void runTerrainEditorDialog();
    void runEntityEditorDialog();
    void runAnimationEditorDialog();
    void runSpriteEditorDialog();
    void runKeyMapEditorDialog();
    void runHardwareProfileDialog();
    void runSwapPensDialog();
    void runImportArtStudioDialog();
    void runExportJsonDialog();
    void runExportKoalaDialog();
    void runExportArtStudioDialog(bool advancedOcp);
    void runExportCTM9Dialog();
    void runLoadVplPaletteDialog();
    void runConfigureExternalCommandDialog();
    void runExternalCommand();
    void toggleViceMonitorConnection();
    void findCurrentTileInMap();
    void findCurrentCharUsage();
    void selectSameTileInMap();
    void setupTileEditorDock();
    void setupMapWorkspace();
    /** @brief Rebuilds `View -> Layouts` with built-in presets and user-saved layouts. */
    void rebuildLayoutsMenu();
    /** @brief Applies one of the built-in workspace layout presets (`Map`, `Tile`, `Charset`). */
    void applyLayoutPreset(int presetIndex);
    /** @brief Prompts before discarding unsaved edits on `state`. Returns true if closing may proceed. */
    [[nodiscard]] bool maybeSaveDocument(State* state);
    /** @brief Confirms save/discard for every dirty session without closing any tab. */
    [[nodiscard]] bool confirmSaveAllDocuments();
    /** @brief Tears down all open sessions and tabs without prompting. */
    void closeAllDocumentsWithoutPrompt();
    /** @brief Opens an untitled project, optionally seeded from embedded resource @p resourcePath. */
    void createUntitledProject(const QString& resourcePath = QString());
    /** @brief Resizes the active document's map width (`isWidth == true`) or height and reverts spinboxes on rejection. */
    void resizeMapDimension(bool isWidth, int newValue);
    /** @brief Schedules repaints for the palette grid and all 5 pen color swatches. */
    void repaintColorDock();
    /** @brief Activates the document at `index` in `_sessions` (or clears the relay when `-1`). */
    void activateDocumentIndex(int index);
    /** @brief Updates the active session's file path, display title, and tab label/tooltip. */
    void setDocumentPathAndTitle(State* targetState, const QString& filePath, const QString& title);
    /** @brief Refreshes tab titles (`*` dirty suffix) and tooltips from `_sessions`. */
    void syncDocumentTabs();
    /** @brief Updates `_mapTabBar` tab count, custom names, tooltips, and selection from `State` with signals blocked. */
    void syncMapTabs();
    /** @brief Prompts to rename map `mapIndex` (clearing the input resets to the default `Map N` label). */
    void promptRenameMap(int mapIndex);
    /** @brief Enables or disables map add, duplicate, delete, and navigation actions for the active document. */
    void updateMapActions();
    void checkForUpdates();

    void updateRecentFiles();
    void setRecentFile(const QString& fileName);
    void openRecentFile(const QString& filePath);
    void commitPendingMetadataEdits();
    void setSessionFiles();

    void activateRadioButtonIndex(int pen);
    void syncPenSelectionControls(const State* state);
    /**
     * @brief Enables pen controls valid for the active mode/tile and falls back to `PEN_FOREGROUND` if needed.
     * @return `true` if the selected pen fell back to `PEN_FOREGROUND`; `false` otherwise.
     */
    bool updatePenControls(State* state);
    /** @brief Enables or disables tile rotation and spatial transform actions based on mode and ECM/arbitrary glyph aliasing. */
    void updateTileTransformActions(const State* state);
    /** @brief Enables or disables arbitrary tile composition management actions (`Add`, `Duplicate`, `Delete`, `Detach`). */
    void updateTileCompositionActions(const State* state);
    /** @brief Enables or disables `Tools` menu actions (such as `Sort Tiles by Color`) for `state`. */
    void updateToolsActions(const State* state);
    /** @brief Applies lossless asset optimization options to the active document and updates the status bar. */
    void applyOptimization(const vchar64::AssetOptimizationOptions& options, const QString& undoText);
    /** @brief Applies a precomputed optimization plan to the active document and updates the status bar. */
    void applyOptimizationPlan(vchar64::AssetOptimizationPlan plan, const QString& undoText);
    /** @brief Displays a human-readable status-bar summary for completed asset optimization stats. */
    void reportOptimizationStats(const vchar64::AssetOptimizationStats& stats);
    /** @brief Synchronizes `actionEditMode_Compose` checked/enabled state with the active document and editor. */
    void syncEditModeAction(const State* state);
    void activatePalette(int paletteIndex);

    void updateMenus();
    void updateUndoRedoActions(const State* state);
    void updateWindowModifiedFlag();
    /** @brief Returns the last-focused canvas as a `ZoomableView`, falling back to the map. */
    [[nodiscard]] ZoomableView* activeZoomableView() const;
    /** @brief Refreshes the status-bar zoom label from `activeZoomableView()`. */
    void updateZoomStatus();

    /** @brief Switches the active map tool and synchronizes menu/toolbar check states. */
    void syncMapToolOptionsBar(MapWidget::MapMode mode);
    void setMapMode(MapWidget::MapMode mode);
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    /** @brief Applies crisp HiDPI palette-tinted vector icons to toolbar and menu actions. */
    void applySymbolicIcons();
    /** @brief Accepts drags carrying at least one file `FileUtils::classifyDroppedFiles()` allows. */
    void dragEnterEvent(QDragEnterEvent* event) override;
    /** @brief Hides the drag-and-drop overlay when a drag leaves the window. */
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    /** @brief Accepts the drop and queues `processDroppedFiles()` so modal UI never runs inside the drop. */
    void dropEvent(QDropEvent* event) override;
    /** @brief Displays a translucent drop-target overlay describing what the dragged files will do. */
    void showDropOverlay(const QList<FileUtils::DroppedFile>& files);
    /** @brief Hides the drag-and-drop overlay. */
    void hideDropOverlay();
    /** @brief Opens or imports each classified dropped file, in order. */
    void processDroppedFiles(const QList<FileUtils::DroppedFile>& files);
    /** @brief Runs the VICE snapshot import dialog, pre-loaded with @p preselectedPath if non-empty. */
    void runImportVICEDialog(const QString& preselectedPath);
    /** @brief Runs the Koala import dialog, pre-loaded with @p preselectedPath if non-empty. */
    void runImportKoalaDialog(const QString& preselectedPath);
    /**
     * @brief Runs the modal image import dialog, optionally pre-loaded with @p preselectedPath,
     *        and adopts the resulting `State` into a new MDI document on acceptance.
     */
    void runImportImageDialog(const QString& preselectedPath = QString());
    /**
     * @brief Runs the modal TTF/OTF font import dialog, optionally pre-loaded with @p preselectedPath,
     *        and adopts the resulting untitled `State` into a new MDI document on acceptance.
     */
    void runImportFontDialog(const QString& preselectedPath = QString());
    bool eventFilter(QObject* watched, QEvent* event) override;

    [[nodiscard]] BigCharWidget* getBigcharWidget() const;
    [[nodiscard]] State* getState() const;

    [[nodiscard]] State::CopyRange copySelectionToClipboard(const State* state);
    [[nodiscard]] bool hasValidClipboardPayload() const;
    /** @brief Pastes VChar64 clipboard data; when `tileRefsOnly` is true, pastes only tile char references/colors. */
    void pasteFromClipboard(bool tileRefsOnly);
    /** @brief Synchronizes enabled state of `Paste` and `Paste Tile References Only`. */
    void updatePasteActions();

private slots:
    void on_actionExit_triggered();
    void on_actionOpen_triggered();
    bool on_actionSaveAs_triggered();
    void on_actionExport_triggered();
    void on_actionExportAs_triggered();
    void on_actionExportAsImage_triggered();
    void on_actionCut_triggered();
    void on_actionCopy_triggered();
    void on_actionPaste_triggered();
    void on_actionReportBug_triggered();
    void on_actionAbout_triggered();
    void on_actionAboutQt_triggered();
    void on_actionClearRecentFiles_triggered();
    void on_actionTilesProperties_triggered();
    void on_actionFontKerning_triggered();
    void on_actionEditMode_Compose_toggled(bool checked);
    void on_actionAdd_Tile_triggered();
    void on_actionDuplicate_Tile_triggered();
    void on_actionDelete_Tile_triggered();
    void on_actionDetach_Shared_Chars_triggered();
    void on_actionUndo_triggered();
    void on_actionRedo_triggered();
    void on_actionDocumentation_triggered();
    void on_actionNext_Tile_triggered();
    void on_actionPrevious_Tile_triggered();
    void on_actionImportVICESnapshot_triggered();
    void on_actionReset_Layout_triggered();
    /** @brief Zooms the last-focused canvas in by one 1.25x step. */
    void on_actionZoom_In_triggered();
    /** @brief Zooms the last-focused canvas out by one 1.25x step. */
    void on_actionZoom_Out_triggered();
    /** @brief Fits the last-focused canvas's content into its visible area. */
    void on_actionZoom_To_Fit_triggered();
    /** @brief Resets the last-focused canvas to one logical px per C64 px (100%). */
    void on_actionZoom_Actual_Size_triggered();
    /** @brief Shows `Selection: WxH` in the status bar for multi-cell map selections. */
    void onMapSelectionSizeChanged(QSize selectionSize);
    void on_actionClose_triggered();
    void on_actionClose_All_triggered();

    void on_actionServerConnection_triggered();

    void on_actionImportKoalaImage_triggered();
    void on_actionImportBinary_triggered();

    void onCharMaterialSpinBoxChanged(int material);
    void onTileTagSpinBoxChanged(int tag);
    void onTileNameEditingFinished();

    void on_actionMap_Properties_triggered();
    /** @brief Appends a blank map via `State::mapAdd()`. */
    void on_actionAdd_Map_triggered();
    /** @brief Duplicates the active map via `State::mapDuplicate()`. */
    void on_actionDuplicate_Map_triggered();
    /** @brief Deletes the active map via `State::mapDelete()`. */
    void on_actionDelete_Map_triggered();
    /** @brief Advances to the next map (wrapping around). */
    void on_actionNext_Map_triggered();
    /** @brief Moves to the previous map (wrapping around). */
    void on_actionPrevious_Map_triggered();

    void onMapSizeUpdated();

    void on_actionClear_Map_triggered();
    void on_actionCloneCurrentProject_triggered();
    void on_actionPreferences_triggered();
    void on_actionOptimize_Compress_triggered();

private:
    struct DocumentSession {
        std::unique_ptr<State> state;
        QString filePath;
        QString title;
        std::vector<QMetaObject::Connection> sessionConnections;
    };

    [[nodiscard]] DocumentSession* findSessionByState(const State* targetState) noexcept;
    [[nodiscard]] const DocumentSession* findSessionByState(const State* targetState) const noexcept;
    [[nodiscard]] int findSessionIndexByState(const State* targetState) const noexcept;
    [[nodiscard]] bool hasOpenDocuments() const noexcept;

    static MainWindow* _instance;

    std::unique_ptr<ActiveDocumentRelay> _activeRelay;
    std::vector<DocumentSession> _sessions;
    bool _isShuttingDown = false;
    bool _startMaximized = true;
    bool _previewErrorActive = false;

    QVector<QAction*> _recentFiles;

    Ui::MainWindow* _ui = nullptr;
    QLabel* _labelCharIdx = nullptr;
    QLabel* _labelTileIdx = nullptr;
    QLabel* _labelSelectedColor = nullptr;
    QLabel* _labelSelection = nullptr; // Map selection size; hidden when nothing is selected.
    QLabel* _labelZoom = nullptr; // Zoom of `activeZoomableView()`.
    QUndoView* _undoView = nullptr;
    QMenu* _menuLayouts = nullptr; // `View -> Layouts` presets and user-saved layouts.

    QTabBar* _documentTabBar = nullptr; // Top-of-central-area open document tabs (1:1 with `_sessions`).
    QStackedWidget* _centralStack = nullptr; // Switches between `_welcomeWidget` and `_mapWorkspaceWidget`.
    WelcomeWidget* _welcomeWidget = nullptr;
    QWidget* _mapWorkspaceWidget = nullptr;
    QLabel* _dropOverlay = nullptr;
    QAction* _actionPasteTileRefsOnly = nullptr;
    QAction* _actionTextMode = nullptr;
    QAction* _actionRectMode = nullptr;
    QAction* _actionTerrainMode = nullptr;
    QAction* _actionRandomStamp = nullptr;
    QAction* _actionMaterialVision = nullptr;
    QAction* _actionPixelFillMode = nullptr;
    QAction* _actionBrushSize2 = nullptr;
    QAction* _actionReflectH = nullptr;
    QAction* _actionReflectV = nullptr;
    QAction* _actionSwapPens = nullptr;
    QAction* _actionInsertCharSlot = nullptr;
    QAction* _actionDeleteCharSlot = nullptr;
    QAction* _actionMapFlipH = nullptr;
    QAction* _actionMapFlipV = nullptr;
    QAction* _actionMapScrollLeft = nullptr;
    QAction* _actionMapScrollRight = nullptr;
    QAction* _actionMapScrollUp = nullptr;
    QAction* _actionMapScrollDown = nullptr;
    QAction* _actionMapCrop = nullptr;
    QAction* _actionSelectSameTile = nullptr;
    QAction* _actionFindTileInMap = nullptr;
    QAction* _actionFindCharUsage = nullptr;
    QAction* _actionEditTerrainSets = nullptr;
    QAction* _actionEditMaterials = nullptr;
    QAction* _actionToggleMapScreenGrid = nullptr;
    QAction* _actionToggleMapMinimap = nullptr;
    QAction* _actionToggleEntitiesOverlay = nullptr;
    QAction* _actionToggleCrtPreview = nullptr;
    QAction* _actionEntityMode = nullptr;
    QAction* _actionEditEntities = nullptr;
    QAction* _actionPaletteLuminanceOrder = nullptr;
    QAction* _actionLoadVplPalette = nullptr;
    QAction* _actionImportArtStudio = nullptr;
    QAction* _actionExportJson = nullptr;
    QAction* _actionExportKoala = nullptr;
    QAction* _actionExportArtStudioHires = nullptr;
    QAction* _actionExportArtStudioAdvanced = nullptr;
    QAction* _actionExportCTM9 = nullptr;
    QAction* _actionRunExternalCommand = nullptr;
    QAction* _actionConfigureExternalCommand = nullptr;
    QAction* _actionViceMonitorConnection = nullptr;
    QAction* _actionEditAnimations = nullptr;
    QAction* _actionPlayAnimations = nullptr;
    QAction* _actionSpriteEditor = nullptr;
    QAction* _actionKeyMapEditor = nullptr;
    QAction* _actionHardwareProfile = nullptr;
    QComboBox* _comboBoxTerrain = nullptr;
    QComboBox* _comboBoxEntityType = nullptr;
    QStackedWidget* _mapToolOptionsStack = nullptr;
    QAction* _actionRenameMap = nullptr;
    QAction* _actionIncrementalFillMap = nullptr;
    QAction* _actionInsertMapRow = nullptr;
    QAction* _actionDeleteMapRow = nullptr;
    QAction* _actionInsertMapColumn = nullptr;
    QAction* _actionDeleteMapColumn = nullptr;
    QSpinBox* _spinBoxMapX = nullptr;
    QSpinBox* _spinBoxMapY = nullptr;
    QSpinBox* _spinBoxTileIndex = nullptr; // Tileset dock toolbar; mirrors `State::getTileIndex()`.
    QComboBox* _comboBoxCharMaterial = nullptr; // Charset dock toolbar; edits `State::getCharMaterial()`.
    QLineEdit* _lineEditTileName = nullptr; // Tileset dock inspector; edits `State::getTileName()`.
    QSpinBox* _spinBoxTileTag = nullptr; // Tileset dock inspector; edits `State::getTileTag()`.
    QWidget* _mapTabBarContainer = nullptr; // Holds `_mapTabBar`, overflow picker, and '+'; hidden when `getMapCount() <= 1`.
    QTabBar* _mapTabBar = nullptr; // In-workspace tab strip for switching and reordering project maps.
    QToolButton* _mapOverflowButton = nullptr; // Dropdown listing all maps when the project has many maps.
    QMenu* _mapOverflowMenu = nullptr;
    bool _reorderingMapTab = false;

    QPointer<QWidget> _lastFocusedEditorWidget;
    QColor _lastIconNormalColor;
    QColor _lastIconDisabledColor;
};
