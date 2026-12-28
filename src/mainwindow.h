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

#ifndef VCHAR64_MAINWINDOW_H_
#define VCHAR64_MAINWINDOW_H_

#include <memory>
#include <optional>
#include <vector>

#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QGroupBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMetaObject>
#include <QPointer>
#include <QResizeEvent>
#include <QSize>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QTabBar>
#include <QToolButton>
#include <QUndoView>
#include <QVector>

#include "fileutils.h"
#include "mapwidget.h"
#include "state.h"

namespace Ui {
class MainWindow;
} // namespace Ui

class ActiveDocumentRelay;
class BigCharWidget;
class UpdateDialog;
class WelcomeWidget;
class ZoomableView;
struct UpdateInfo;

namespace vchar64 {
struct AssetOptimizationOptions;
struct AssetOptimizationPlan;
struct AssetOptimizationStats;
} // namespace vchar64

// Primary desktop application window owning open DocumentSession instances,
// docks, and actions.
//
// Ownership model:
// - Each open project lives in a DocumentSession owning std::unique_ptr<State>,
//   indexed 1:1 with _documentTabBar above the primary MapWidget canvas.
// - The central MapWidget and all dock canvases (BigCharWidget, CharsetWidget,
//   TilesetWidget, PaletteWidget) observe the active document exclusively
//   through ActiveDocumentRelay using non-owning QPointer<State> references.
// - Wires ClipboardCodec MIME Copy/Cut/Paste and manages target-explicit save
//   and close lifecycles.
class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    static MainWindow* getInstance();
    static void deleteInstance();

    // Adopts exclusive RAII ownership of state into a DocumentSession.
    BigCharWidget* adoptDocument(std::unique_ptr<State> state);

    // Saves targetState in place (or prompts Save As if never saved). Operates
    // explicitly on targetState even when its document tab is inactive. Returns
    // true if the document was saved cleanly, or false on user cancel or I/O
    // error.
    bool saveDocument(State* targetState);

    // Prompts for a destination path and saves targetState as a .vchar64proj
    // file. Returns true if saved cleanly, or false on user cancel or I/O error.
    bool saveAsDocument(State* targetState);

    // Prompts to save the document at index if modified, then closes its tab
    // and destroys its session. Returns true if the document closed cleanly, or
    // false if the user canceled or saving failed.
    bool closeDocument(int index);

    // Prompts to save every dirty document before closing any tab. Aborts with
    // all documents intact if any prompt is canceled or fails to save. Returns
    // true if all documents closed cleanly, or false if closing was canceled.
    bool closeAllDocuments();

    void openDefaultDocument();
    // Classifies external CLI or OS file-open paths via
    // FileUtils::classifyDroppedFiles() and routes them to open or import
    // dialogs, warning on unsupported or unreadable paths. Defers paths safely
    // while an application-modal widget is active and flushes them once modal
    // execution finishes. Returns true if at least one document was opened,
    // activated, or imported synchronously.
    bool openExternalPaths(const QStringList& paths);
    void readSettings();
    // Returns true when no persisted geometry exists or the restored window is
    // maximized.
    [[nodiscard]] bool shouldStartMaximized() const noexcept { return _startMaximized; }
    // Applies a palette swatch click to the active pen. When MapWidget is
    // focused in SELECT_MODE under FOREGROUND_COLOR_PER_CHAR, recolors the
    // selected map cells in a single undo macro.
    void applyPaletteColor(int pen, int color);

public slots:
    void serverConnected();
    void serverDisconnected();
    void serverPreviewError(const QString& message);
    void onUpdateAvailable(const UpdateInfo& info);
    void onUpdateUpToDate();
    void onUpdateCheckFailed(const QString& reason);
    void onCheckForUpdatesRequested();
    void documentWasModified();
    void onActiveStateChanged(State* state);
    void onCharIndexUpdated(int charIndex);
    void onTileIndexUpdated(int tileIndex);
    // Synchronizes map tabs, map menu actions, and the status bar when the
    // active map changes.
    void onMapIndexUpdated(int mapIndex);
    // Synchronizes mode controls, pen labels and enables, the status bar, and
    // tile transforms with mode.
    void onCharacterModeChanged(State::CharacterMode mode);
    // Refreshes pen enables, tile transforms, and color UI when Multicolor
    // status changes.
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
    void rebuildCharsetMaterialPaletteCombo(const State* state);
    void syncCharsetMetadataControls(const State* state);
    void syncTilesetMetadataControls(const State* state);
    void syncTerrainSelector(const State* state);
    void syncEntityTypeSelector(const State* state);
    void setMaterialVisionEnabled(bool enabled);
    void runMaterialPaletteDialog();
    void runTerrainEditorDialog();
    void runEntityEditorDialog();
    void runAnimationEditorDialog();
    void runKeyMapEditorDialog();
    void runHardwareProfileDialog();
    void runSwapPensDialog();
    void runCharsetBanksDialog();
    void duplicateCurrentBankForContext();
    void createBlankBankForContext();
    void importCharsetAsBankForContext();
    void requestCharacterModeChange(State::CharacterMode mode);
    void onCharsetBanksChanged();
    void syncCharsetBankControls();
    void updateCharsetBankActions();
    void assignBankFromDockSelector(int chosenBank);
    void runLoadVplPaletteDialog();
    void runConfigureExternalCommandDialog();
    void runExternalCommand();
    void findCurrentTileInMap();
    void findCurrentCharUsage();
    void selectSameTileInMap();
    void setupTileEditorDock();
    void setupMapWorkspace();
    // Rebuilds View -> Layouts with built-in presets and user-saved layouts.
    void rebuildLayoutsMenu();
    // Applies one of the built-in workspace layout presets (Map, Tile,
    // Charset).
    void applyLayoutPreset(int presetIndex);
    // Prompts before discarding unsaved edits on state. Returns true if closing
    // may proceed.
    [[nodiscard]] bool maybeSaveDocument(State* state);
    // Confirms save or discard for every dirty session without closing any tab.
    [[nodiscard]] bool confirmSaveAllDocuments();
    // Tears down all open sessions and tabs without prompting.
    void closeAllDocumentsWithoutPrompt();
    // Opens an untitled project, optionally seeded from embedded resource
    // resourcePath.
    void createUntitledProject(const QString& resourcePath = QString());
    // Resizes the active document's map width (when isWidth is true) or height
    // and reverts spinboxes on rejection.
    void resizeMapDimension(bool isWidth, int newValue);
    // Schedules repaints for the palette grid and all 5 pen color swatches.
    void repaintColorDock();
    // Activates the document at index in _sessions (or clears the relay when
    // index is -1).
    void activateDocumentIndex(int index);
    // Updates the target session's file path, display title, and tab
    // label/tooltip.
    void setDocumentPathAndTitle(State* targetState, const QString& filePath, const QString& title);
    // Refreshes tab titles (with * dirty suffix) and tooltips from _sessions.
    void syncDocumentTabs();
    // Updates _mapTabBar tab count, custom names, tooltips, and selection from
    // State with signals blocked.
    void syncMapTabs();
    // Prompts to rename map mapIndex; clearing the input resets to the default
    // "Map N" label.
    void promptRenameMap(int mapIndex);
    // Enables or disables map add, duplicate, delete, and navigation actions
    // for the active document.
    void updateMapActions();
    // Resolves the current room index for `state`, preferring `state->activeRoomIndex()`
    // when active and falling back to the Map view's cursor room.
    [[nodiscard]] int resolveCurrentRoomIndex(const State* state) const;
    // Synchronizes the `Map -> Room` submenu labels, checked toggles, and
    // enabled states with the active document and map cursor room.
    void updateRoomActions();
    // Builds the compact Room Palette scope bar inside the Colors dock.
    void setupColorRoomControls();
    // Refreshes the Colors dock Room Palette selector, status text, and action
    // buttons for the active document.
    void syncRoomPaletteDockControls();
    // Repaints Colors, Tile Inspector, Tileset, Charset, and Map badge
    // highlights when the active room or per-room overrides change.
    void onActiveRoomContextChanged();
    // Opens Map Properties focused on Room Grid room `roomIndex` (or the room
    // under the map cursor when `roomIndex < 0`).
    void editRoomColors(int roomIndex = -1);
    // Selects the full cell rectangle of the room under the map cursor.
    void selectCurrentRoom();
    // Prompts for a room index `R0..R{N-1}` and selects/frames it on the map.
    void promptGoToRoom();
    // Advances or steps back by `delta` rooms (wrapping cleanly) and frames it.
    void navigateRoomBy(int delta);
    // Copies the current room's 5 effective VIC-II pen colors to the room
    // palette clipboard.
    void copyCurrentRoomColors();
    // Pastes the copied room palette onto the current room via an undoable
    // command.
    void pasteCurrentRoomColors();
    // Clears the current room's custom override so it inherits Map/Base colors.
    void resetCurrentRoomColors();
    void checkForUpdates();

    void updateRecentFiles();
    void setRecentFile(const QString& fileName);
    void openRecentFile(const QString& filePath);
    void commitPendingMetadataEdits();
    void setSessionFiles();

    void activateRadioButtonIndex(int pen);
    void syncPenSelectionControls(const State* state);
    // Enables pen controls valid for the active mode/tile and falls back to
    // PEN_FOREGROUND if needed. Returns true if the selected pen fell back to
    // PEN_FOREGROUND.
    bool updatePenControls(State* state);
    // Enables or disables tile rotation and spatial transform actions based on
    // mode and ECM/arbitrary glyph aliasing.
    void updateTileTransformActions(const State* state);
    // Enables or disables arbitrary tile composition management actions (Add,
    // Duplicate, Delete, Detach).
    void updateTileCompositionActions(const State* state);
    // Enables or disables Tools menu actions (such as Sort Tiles by Color) for
    // state.
    void updateToolsActions(const State* state);
    // Applies lossless asset optimization options to targetState and updates
    // the status bar.
    void applyOptimization(
        State* targetState,
        const vchar64::AssetOptimizationOptions& options,
        const QString& undoText);
    // Applies a precomputed optimization plan to targetState and updates the
    // status bar.
    void applyOptimizationPlan(
        State* targetState,
        vchar64::AssetOptimizationPlan plan,
        const QString& undoText);
    // Displays a human-readable status-bar summary for completed asset
    // optimization stats.
    void reportOptimizationStats(const vchar64::AssetOptimizationStats& stats);
    // Synchronizes actionEditMode_Compose checked/enabled state with the active
    // document and editor.
    void syncEditModeAction(const State* state);
    // Synchronizes built-in Colors -> Palette menu checkmarks against Palette's
    // active preset vs custom palette state.
    void syncPaletteMenuActions();
    void activatePalette(int paletteIndex);

    void updateMenus();
    void updateUndoRedoActions(const State* state);
    void updateWindowModifiedFlag();
    // Returns the last-focused canvas as a ZoomableView, falling back to the
    // map.
    [[nodiscard]] ZoomableView* activeZoomableView() const;
    // Refreshes the status-bar zoom label from activeZoomableView().
    void updateZoomStatus();

    // Synchronizes the map tool options bar with mode.
    void syncMapToolOptionsBar(MapWidget::MapMode mode);
    // Switches the active map tool and synchronizes menu/toolbar check states.
    void setMapMode(MapWidget::MapMode mode);
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    // Applies crisp HiDPI palette-tinted vector icons to toolbar and menu
    // actions.
    void applySymbolicIcons();
    // Accepts drags carrying at least one file allowed by
    // FileUtils::classifyDroppedFiles().
    void dragEnterEvent(QDragEnterEvent* event) override;
    // Hides the drag-and-drop overlay when a drag leaves the window.
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    // Accepts the drop and queues processDroppedFiles() so modal UI never runs
    // inside the drop handler.
    void dropEvent(QDropEvent* event) override;
    // Displays a translucent drop-target overlay describing what the dragged
    // files will do.
    void showDropOverlay(const QList<FileUtils::DroppedFile>& files);
    // Hides the drag-and-drop overlay.
    void hideDropOverlay();
    // Opens or imports each classified dropped file in order.
    void processDroppedFiles(const QList<FileUtils::DroppedFile>& files);
    // Runs the VICE snapshot import dialog, pre-loaded with preselectedPath if
    // non-empty.
    void runImportVICEDialog(const QString& preselectedPath);
    // Runs the Koala import dialog, pre-loaded with preselectedPath if
    // non-empty.
    void runImportKoalaDialog(const QString& preselectedPath);
    // Runs the modal image import dialog, optionally pre-loaded with
    // preselectedPath, and adopts the resulting State into a new document on
    // acceptance.
    void runImportImageDialog(const QString& preselectedPath = QString());
    // Runs the modal TTF/OTF font import dialog, optionally pre-loaded with
    // preselectedPath, and adopts the resulting untitled State into a new
    // document on acceptance.
    void runImportFontDialog(const QString& preselectedPath = QString());
    bool eventFilter(QObject* watched, QEvent* event) override;

    [[nodiscard]] BigCharWidget* getBigcharWidget() const;
    [[nodiscard]] State* getState() const;

    [[nodiscard]] State::CopyRange copySelectionToClipboard(const State* state);
    [[nodiscard]] bool hasValidClipboardPayload() const;
    // Pastes VChar64 clipboard data; when tileRefsOnly is true, pastes only
    // tile character references and colors.
    void pasteFromClipboard(bool tileRefsOnly);
    // Synchronizes enabled state of Paste and Paste Tile References Only.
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
    void on_actionExamples_triggered();
    void on_actionNext_Tile_triggered();
    void on_actionPrevious_Tile_triggered();
    void on_actionImportVICESnapshot_triggered();
    void on_actionReset_Layout_triggered();
    // Zooms the last-focused canvas in by one 1.25x step.
    void on_actionZoom_In_triggered();
    // Zooms the last-focused canvas out by one 1.25x step.
    void on_actionZoom_Out_triggered();
    // Fits the last-focused canvas's content into its visible area.
    void on_actionZoom_To_Fit_triggered();
    // Resets the last-focused canvas to one logical px per C64 px (100%).
    void on_actionZoom_Actual_Size_triggered();
    // Shows "Selection: WxH" in the status bar for multi-cell map selections.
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
    // Appends a blank map via State::mapAdd().
    void on_actionAdd_Map_triggered();
    // Duplicates the active map via State::mapDuplicate().
    void on_actionDuplicate_Map_triggered();
    // Deletes the active map via State::mapDelete().
    void on_actionDelete_Map_triggered();
    // Advances to the next map, wrapping around.
    void on_actionNext_Map_triggered();
    // Moves to the previous map, wrapping around.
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

    static constexpr int MAX_RECENT_FILES = 20;

    [[nodiscard]] DocumentSession* findSessionByState(const State* targetState) noexcept;
    [[nodiscard]] const DocumentSession* findSessionByState(const State* targetState) const noexcept;
    [[nodiscard]] int findSessionIndexByState(const State* targetState) const noexcept;
    [[nodiscard]] bool hasOpenDocuments() const noexcept;
    [[nodiscard]] bool isLiveSessionState(const QPointer<State>& targetState) const noexcept;
    void watchActiveModalWidget(QWidget* modalWidget);
    void scheduleDeferredExternalPathsFlush();
    void flushDeferredExternalPaths();

    static MainWindow* _instance;

    std::unique_ptr<ActiveDocumentRelay> _activeRelay;
    std::vector<DocumentSession> _sessions;
    bool _isShuttingDown = false;
    bool _startMaximized = true;
    bool _previewErrorActive = false;
    bool _manualUpdateCheckPending = false;
    QPointer<UpdateDialog> _updateDialog;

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
    QAction* _actionRunExternalCommand = nullptr;
    QAction* _actionConfigureExternalCommand = nullptr;
    QAction* _actionEditAnimations = nullptr;
    QAction* _actionPlayAnimations = nullptr;
    QAction* _actionKeyMapEditor = nullptr;
    QAction* _actionHardwareProfile = nullptr;
    QComboBox* _comboBoxTerrain = nullptr;
    QComboBox* _comboBoxEntityType = nullptr;
    QStackedWidget* _mapToolOptionsStack = nullptr;
    QAction* _actionRenameMap = nullptr;
    QMenu* _menuRoom = nullptr; // `Map -> Room` submenu for Room Grid navigation and per-room colors.
    QMenu* _menuRoomBank = nullptr; // `Map -> Room -> Charset Bank` dynamic submenu.
    QMenu* _menuCharsetBanks = nullptr; // `Tile -> Charset Banks` submenu.
    QAction* _actionManageCharsetBanks = nullptr;
    QAction* _actionDuplicateCharsetBank = nullptr;
    QAction* _actionNewBlankCharsetBank = nullptr;
    QAction* _actionImportCharsetBank = nullptr;
    QWidget* _charsetBankBar = nullptr;
    QLabel* _labelCharsetBank = nullptr;
    QComboBox* _comboBoxCharsetBank = nullptr;
    QToolButton* _btnAddCharsetBank = nullptr;
    QToolButton* _btnManageCharsetBanks = nullptr;
    QWidget* _tilesetBankBar = nullptr;
    QLabel* _labelTilesetBank = nullptr;
    QComboBox* _comboBoxTilesetBank = nullptr;
    QToolButton* _btnAddTilesetBank = nullptr;
    QToolButton* _btnManageTilesetBanks = nullptr;
    QPointer<const State> _lastCopiedMapSourceState;
    int _lastCopiedMapBank = -1;
    QString _lastCopiedMapBankName;
    QByteArray _lastCopiedMapPayload;
    QAction* _actionToggleRoomGrid = nullptr;
    QAction* _actionToggleRoomIndices = nullptr;
    QAction* _actionEditRoomColors = nullptr;
    QAction* _actionSelectCurrentRoom = nullptr;
    QAction* _actionGoToRoom = nullptr;
    QAction* _actionPreviousRoom = nullptr;
    QAction* _actionNextRoom = nullptr;
    QAction* _actionCopyRoomColors = nullptr;
    QAction* _actionPasteRoomColors = nullptr;
    QAction* _actionResetRoomColors = nullptr;
    QGroupBox* _roomPaletteGroup = nullptr;
    QToolButton* _btnPrevColorRoom = nullptr;
    QComboBox* _comboBoxColorRoom = nullptr;
    QToolButton* _btnNextColorRoom = nullptr;
    QLabel* _labelRoomPaletteStatus = nullptr;
    QToolButton* _btnCopyRoomColors = nullptr;
    QToolButton* _btnPasteRoomColors = nullptr;
    QToolButton* _btnResetRoomColors = nullptr;
    std::optional<State::RoomColorOverride> _copiedRoomColors;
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
    QStringList _deferredExternalPaths;
    QPointer<QWidget> _observedModalWidget;
    QMetaObject::Connection _observedModalWidgetConnection;
    bool _deferredExternalPathsFlushScheduled = false;
    QColor _lastIconNormalColor;
    QColor _lastIconDisabledColor;
};

#endif // VCHAR64_MAINWINDOW_H_
