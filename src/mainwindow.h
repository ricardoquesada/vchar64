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
    static State* getCurrentState();

    [[nodiscard]] Ui::MainWindow* getUi() const noexcept
    {
        return _ui;
    }

    /**
     * @brief Adopts exclusive RAII ownership of @p state into an MDI DocumentSession.
     */
    BigCharWidget* adoptDocument(std::unique_ptr<State> state);

    /**
     * @brief Compatibility wrapper forwarding raw heap State* into adoptDocument.
     */
    BigCharWidget* createDocument(State* state);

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
     * @brief Iteratively closes all open document tabs, stopping immediately
     *        if any dirty document cancels or fails its save prompt.
     * @return true if all documents closed cleanly; false if any document remained open.
     */
    bool closeAllDocuments();

    [[nodiscard]] ActiveDocumentRelay* activeDocumentRelay() const noexcept
    {
        return _activeRelay.get();
    }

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
    void setupTileEditorDock();
    void setupMapWorkspace();
    /** @brief Rebuilds `View -> Layouts` with built-in presets and user-saved layouts. */
    void rebuildLayoutsMenu();
    /** @brief Applies one of the built-in workspace layout presets (`Map`, `Tile`, `Charset`). */
    void applyLayoutPreset(int presetIndex);
    /** @brief Prompts before discarding unsaved edits on `state`. Returns true if closing may proceed. */
    [[nodiscard]] bool maybeSaveDocument(State* state);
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
    void on_actionInvert_triggered();
    void on_actionFlipHorizontally_triggered();
    void on_actionFlipVertically_triggered();
    void on_actionRotate_triggered();
    void on_actionClearCharacter_triggered();
    void on_actionShiftLeft_triggered();
    void on_actionShiftRight_triggered();
    void on_actionShiftUp_triggered();
    void on_actionShiftDown_triggered();
    void on_actionCut_triggered();
    void on_actionCopy_triggered();
    void on_actionPaste_triggered();
    void on_actionReportBug_triggered();
    void on_actionAbout_triggered();
    void on_actionAboutQt_triggered();
    void on_actionClearRecentFiles_triggered();
    void on_actionEmptyProject_triggered();
    void on_actionC64DefaultUppercase_triggered();
    void on_actionC64DefaultLowercase_triggered();
    void on_actionTilesProperties_triggered();
    void on_actionFontKerning_triggered();
    void on_actionEditMode_Compose_toggled(bool checked);
    void on_actionAdd_Tile_triggered();
    void on_actionDuplicate_Tile_triggered();
    void on_actionDelete_Tile_triggered();
    void on_actionDetach_Shared_Chars_triggered();
    void on_actionUndo_triggered();
    void on_actionRedo_triggered();
    void on_radioButton_background_toggled(bool checked);
    void on_radioButton_foreground_toggled(bool checked);
    void on_radioButton_multicolor1_toggled(bool checked);
    void on_radioButton_multicolor2_toggled(bool checked);
    void on_radioButton_background3_toggled(bool checked);
    void on_actionBackground_triggered();
    void on_actionForeground_triggered();
    void on_actionMulti_Color_1_triggered();
    void on_actionMulti_Color_2_triggered();
    void on_actionBackground_3_triggered();
    void on_radioButton_modeHiRes_toggled(bool checked);
    void on_radioButton_modeMulticolor_toggled(bool checked);
    void on_radioButton_modeExtendedColor_toggled(bool checked);
    void on_radioButton_modeBitmapHiRes_toggled(bool checked);
    void on_radioButton_modeBitmapMulticolor_toggled(bool checked);
    void on_actionMode_HiRes_triggered();
    void on_actionMode_Multicolor_triggered();
    void on_actionMode_ExtendedColor_triggered();
    void on_actionMode_BitmapHiRes_triggered();
    void on_actionMode_BitmapMulticolor_triggered();
    void on_actionPalette_0_triggered();
    void on_actionPalette_1_triggered();
    void on_actionPalette_2_triggered();
    void on_actionPalette_3_triggered();
    void on_actionPalette_4_triggered();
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

    void on_radioButton_charColorGlobal_toggled(bool checked);
    void on_radioButton_charColorPerChar_toggled(bool checked);
    void on_radioButton_charColorPerMapCell_toggled(bool checked);
    void on_radioButton_charColorPerCharDef_toggled(bool checked);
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

    void onSpinBoxMapSizeX_valueChanged(int newValue);
    void onSpinBoxMapSizeY_valueChanged(int newValue);
    void onMapSizeUpdated();

    void on_actionFill_Map_triggered();
    void on_actionPaint_Mode_triggered();
    void on_actionSelect_Mode_triggered();
    void on_actionClear_Map_triggered();
    void on_actionToggle_MapGrid_triggered();
    void on_actionToggle_CharsetGrid_triggered();
    void on_actionToggle_TilesetGrid_triggered();
    void on_actionCloneCurrentProject_triggered();
    void on_actionPreferences_triggered();
    void on_actionPalette_5_triggered();
    void on_actionRemove_Duplicate_Chars_triggered();
    void on_actionRemove_Duplicate_Tiles_triggered();
    void on_actionRemove_Unused_Chars_triggered();
    void on_actionRemove_Unused_Tiles_triggered();
    void on_actionSort_Tiles_By_Color_triggered();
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

    std::unique_ptr<ActiveDocumentRelay> _activeRelay;
    std::vector<DocumentSession> _sessions;
    bool _isShuttingDown = false;
    bool _startMaximized = true;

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
    QAction* _actionToggleMapScreenGrid = nullptr;
    QAction* _actionToggleMapMinimap = nullptr;
    QAction* _actionRenameMap = nullptr;
    QAction* _actionIncrementalFillMap = nullptr;
    QAction* _actionInsertMapRow = nullptr;
    QAction* _actionDeleteMapRow = nullptr;
    QAction* _actionInsertMapColumn = nullptr;
    QAction* _actionDeleteMapColumn = nullptr;
    QSpinBox* _spinBoxMapX = nullptr;
    QSpinBox* _spinBoxMapY = nullptr;
    QSpinBox* _spinBoxTileIndex = nullptr; // Tileset dock toolbar; mirrors `State::getTileIndex()`.
    QSpinBox* _spinBoxCharMaterial = nullptr; // Charset dock toolbar; edits `State::getCharMaterial()`.
    QLineEdit* _lineEditTileName = nullptr; // Tileset dock inspector; edits `State::getTileName()`.
    QSpinBox* _spinBoxTileTag = nullptr; // Tileset dock inspector; edits `State::getTileTag()`.
    QWidget* _mapTabBarContainer = nullptr; // Holds `_mapTabBar`, overflow picker, and '+'; hidden when `getMapCount() <= 1`.
    QTabBar* _mapTabBar = nullptr; // In-workspace tab strip for switching and reordering project maps.
    QToolButton* _mapOverflowButton = nullptr; // Dropdown listing all maps when the project has many maps.
    QMenu* _mapOverflowMenu = nullptr;
    bool _reorderingMapTab = false;

    QPointer<QWidget> _lastFocusedEditorWidget;
};
