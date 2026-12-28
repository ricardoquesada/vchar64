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

// Implementation of the MDI MainWindow shell, DocumentSession RAII lifecycle,
// and ClipboardCodec integration.
//
// Key MDI invariants:
// - O(1) Active-Document Relay: wireActiveDocumentRelay() binds all global
//   docks, color swatches, QUndoView, and ServerPreview once to _activeRelay,
//   eliminating cross-tab repaint pollution and N x M signal growth.
// - 6-Way actionRotate Synchronization: Re-evaluates State::canRotateTile()
//   across active-document switches, tile selection changes, tile dimension
//   changes, Multicolor toggles, foreground color changes (bit-3 threshold >=
//   8), and project loads.
// - Target-Explicit Save/Close: saveDocument(State*), saveAsDocument(State*),
//   and closeAllDocuments() operate explicitly on the target session rather
//   than assuming activeSubWindow().

#include "mainwindow.h"
#include "ui_mainwindow.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QByteArray>
#include <QChar>
#include <QClipboard>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMimeData>
#include <QObject>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QTabBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUndoStack>
#include <QUndoView>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariant>
#include <QWidget>

#include "aboutdialog.h"
#include "animationeditordialog.h"
#include "autoupdater.h"
#include "bigcharwidget.h"
#include "charsetbanksdialog.h"
#include "charsetwidget.h"
#include "colorrectwidget.h"
#include "core/assetoptimizer.h"
#include "core/clipboardcodec.h"
#include "core/entitylayer.h"
#include "core/hardwareprofile.h"
#include "core/indexformat.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "entityeditordialog.h"
#include "exportdialog.h"
#include "exportimagedialog.h"
#include "externalcommand.h"
#include "externalcommanddialog.h"
#include "fileutils.h"
#include "fontkerningdialog.h"
#include "hardwareprofiledialog.h"
#include "iconfactory.h"
#include "importbinarydialog.h"
#include "importfontdialog.h"
#include "importimagedialog.h"
#include "importkoaladialog.h"
#include "importvicedialog.h"
#include "keymapeditordialog.h"
#include "mappropertiesdialog.h"
#include "mapwidget.h"
#include "materialpalettedialog.h"
#include "optimizedialog.h"
#include "palette.h"
#include "palettewidget.h"
#include "preferences.h"
#include "preferencesdialog.h"
#include "scrollareazoomcontroller.h"
#include "serverconnectdialog.h"
#include "serverpreview.h"
#include "shortcutsdialog.h"
#include "state.h"
#include "swappensdialog.h"
#include "terraineditordialog.h"
#include "tilepropertiesdialog.h"
#include "tilesetwidget.h"
#include "ui/activedocumentrelay.h"
#include "updatedialog.h"
#include "vice/vicemerge.h"
#include "welcomewidget.h"
#include "zoomableview.h"

namespace {

// Bumped to 14 when Tile Inspector moved to the left dock (Colors on the right,
// Tileset + Charset across the bottom) and windows default to maximized.
constexpr int kStateVersion = 14;
// Default dock extents (logical px).
constexpr int kDefaultTileDockWidth = 380;
constexpr int kDefaultColorsDockWidth = 260;
constexpr int kDefaultBottomDockHeight = 220;
constexpr int kTilePresetLeftWidth = 540;
constexpr int kCharsetPresetBottomHeight = 360;

// Built-in workspace layout preset indices.
constexpr int kLayoutPresetMapEditing = 0;
constexpr int kLayoutPresetTileDesign = 1;
constexpr int kLayoutPresetCharsetDesign = 2;

// Zoom presets (percent of one logical px per C64 px) offered by the dock zoom menus.
constexpr std::array<int, 5> kZoomPresetPercentages = { 50, 100, 200, 400, 800 };

// Caps full room-by-room UI enumeration so dense room grids (up to 4096x4096
// with 1x1 rooms) never freeze or exhaust memory in combo boxes or pickers.
constexpr int kMaxEnumeratedRoomComboItems = 512;

// Formats a magnification as a whole percentage, e.g. `2.0` -> `"200%"`.
[[nodiscard]] QString FormatZoomPercentage(qreal zoom)
{
    return QStringLiteral("%1%").arg(qRound(zoom * 100.0));
}

// Appends an expanding spacer widget to `toolbar` so subsequent controls align right.
void AddExpandingToolbarSpacer(QWidget* parent, QToolBar* toolbar)
{
    QWidget* const spacer = new QWidget(parent);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolbar->addWidget(spacer);
}

// Adds a compact zoom button (e.g. "200%") to `toolbar` whose menu offers zoom
// in/out, fit, actual size, and presets for `view`. The label tracks the view's
// `zoomChanged(qreal)` signal, so pinch and Cmd+scroll changes show up live.
// Returns the created `QToolButton`.
template <typename ViewWidget>
QToolButton* CreateZoomButton(QWidget* parent, ViewWidget* view, QToolBar* toolbar)
{
    auto* const button = new QToolButton(parent);
    button->setPopupMode(QToolButton::InstantPopup);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setText(FormatZoomPercentage(view->zoomFactor()));

    auto* const menu = new QMenu(button);
    QObject::connect(menu->addAction(MainWindow::tr("Zoom In")), &QAction::triggered, view, [view]() {
        view->zoomIn();
    });
    QObject::connect(menu->addAction(MainWindow::tr("Zoom Out")), &QAction::triggered, view, [view]() {
        view->zoomOut();
    });
    QObject::connect(menu->addAction(MainWindow::tr("Zoom to Fit")), &QAction::triggered, view, [view]() {
        view->zoomToFit();
    });
    QObject::connect(menu->addAction(MainWindow::tr("Actual Size")), &QAction::triggered, view, [view]() {
        view->zoomToActualSize();
    });
    menu->addSeparator();
    for (const int percentage : kZoomPresetPercentages) {
        QAction* const preset_action = menu->addAction(QStringLiteral("%1%").arg(percentage));
        QObject::connect(preset_action, &QAction::triggered, view, [view, percentage]() {
            view->setZoomFactor(static_cast<qreal>(percentage) / 100.0, std::nullopt);
        });
    }
    button->setMenu(menu);

    QObject::connect(view, &ViewWidget::zoomChanged, button, [button](qreal zoom) {
        button->setText(FormatZoomPercentage(zoom));
    });
    toolbar->addWidget(button);
    return button;
}

// Updates both the tooltip and status-bar tip on `action` to `tip`.
void SetActionTips(QAction* action, const QString& tip)
{
    action->setToolTip(tip);
    action->setStatusTip(tip);
}

// Returns the focused `QLineEdit` (including a `QSpinBox`'s internal editor)
// when text input has keyboard focus, or `nullptr` otherwise, so
// Cut/Copy/Paste/Undo/Redo act on the text field instead of mutating the C64
// document.
[[nodiscard]] QLineEdit* FocusedTextInput()
{
    QWidget* const focused = QApplication::focusWidget();
    if (auto* const line_edit = qobject_cast<QLineEdit*>(focused)) {
        return line_edit;
    }
    return nullptr;
}

} // namespace

MainWindow* MainWindow::_instance = nullptr;

MainWindow* MainWindow::getInstance()
{
    if (_instance == nullptr) {
        _instance = new MainWindow;
    }

    Q_ASSERT(_instance != nullptr);
    return _instance;
}

void MainWindow::deleteInstance()
{
    delete _instance;
    _instance = nullptr;
}

BigCharWidget* MainWindow::adoptDocument(std::unique_ptr<State> state)
{
    if (!state) {
        return nullptr;
    }

    State* const raw_state = state.get();
    raw_state->clearUndoStack();

    DocumentSession session;
    session.state = std::move(state);
    session.title = tr("(untitled)");
    session.sessionConnections.push_back(
        connect(raw_state->getUndoStack(), &QUndoStack::cleanChanged, this, [this](bool) {
            updateWindowModifiedFlag();
        }));

    _sessions.push_back(std::move(session));
    const int new_index = static_cast<int>(_sessions.size()) - 1;

    if (_documentTabBar != nullptr) {
        const QSignalBlocker blocker(_documentTabBar);
        _documentTabBar->addTab(_sessions.back().title);
        _documentTabBar->setCurrentIndex(new_index);
    }

    activateDocumentIndex(new_index);
    return _ui->tileEditorWidget;
}

bool MainWindow::saveDocument(State* target_state)
{
    if (target_state == nullptr) {
        return false;
    }

    if (target_state == getState()) {
        commitPendingMetadataEdits();
    }

    const QString filename = target_state->getSavedFilename();
    if (filename.isEmpty()) {
        return saveAsDocument(target_state);
    }

    const vchar64::Result<void> save_result = target_state->saveProject(filename);
    if (!save_result.isOk()) {
        statusBar()->showMessage(tr("Error saving file"), 2000);
        QMessageBox::warning(
            this,
            tr("Application"),
            tr("Error saving project file: ") + filename + QStringLiteral("\n") + save_result.errorMessage(),
            QMessageBox::Ok);
        return false;
    }

    statusBar()->showMessage(tr("File saved to %1").arg(target_state->getSavedFilename()), 2000);
    updateWindowModifiedFlag();
    return true;
}

bool MainWindow::saveAsDocument(State* target_state)
{
    QPointer<State> guarded_state(target_state);
    if (!isLiveSessionState(guarded_state)) {
        return false;
    }

    if (guarded_state.data() == getState()) {
        commitPendingMetadataEdits();
    }

    QString suggested_path = guarded_state->getSavedFilename();
    if (suggested_path.isEmpty()) {
        suggested_path = guarded_state->getLoadedFilename();
    }

    if (!suggested_path.isEmpty() && !suggested_path.startsWith(QLatin1String(":/"))) {
        const QFileInfo existing_info(suggested_path);
        if (existing_info.suffix() != QLatin1String("vchar64proj")) {
            suggested_path = FileUtils::replaceExtension(suggested_path, QStringLiteral("vchar64proj"));
        }
    } else {
        suggested_path = QDir(Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Project))
                             .filePath(QStringLiteral("untitled.vchar64proj"));
    }

    const QString filename = QFileDialog::getSaveFileName(
        this,
        tr("Save Project"),
        suggested_path,
        tr("VChar64 project(*.vchar64proj)"));
    if (filename.isEmpty() || !isLiveSessionState(guarded_state)) {
        return false;
    }

    const vchar64::Result<void> save_result = guarded_state->saveProject(filename);
    if (!save_result.isOk()) {
        QMessageBox::warning(
            this,
            tr("Application"),
            tr("Error saving project file: ") + filename + QStringLiteral("\n") + save_result.errorMessage(),
            QMessageBox::Ok);
        return false;
    }

    const QFileInfo saved_info(filename);
    Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Project, saved_info.absolutePath());
    setDocumentPathAndTitle(guarded_state.data(), saved_info.filePath(), saved_info.baseName());

    setRecentFile(filename);
    updateWindowModifiedFlag();
    return true;
}

bool MainWindow::closeDocument(int index)
{
    if (_isShuttingDown || index < 0 || index >= static_cast<int>(_sessions.size())) {
        return false;
    }

    const QPointer<State> closing_state(_sessions[static_cast<size_t>(index)].state.get());
    if (!maybeSaveDocument(closing_state.data())) {
        return false;
    }
    if (closing_state.isNull()) {
        return true;
    }

    // Re-locate by pointer in case saveAsDocument() or another event reordered tabs.
    const int current_index = findSessionIndexByState(closing_state.data());
    if (current_index < 0) {
        return true;
    }

    // Move the closing session out of _sessions before emitting activeStateChanged(nullptr)
    // so synchronous observers cannot see the dying session in _sessions while its State
    // remains alive on the stack until observers finish detaching.
    DocumentSession closing_session = std::move(_sessions[static_cast<size_t>(current_index)]);
    const bool was_active = (_activeRelay->activeState() == closing_session.state.get());
    _sessions.erase(_sessions.begin() + current_index);

    if (_documentTabBar != nullptr) {
        const QSignalBlocker blocker(_documentTabBar);
        _documentTabBar->removeTab(current_index);
    }

    for (const QMetaObject::Connection& connection : closing_session.sessionConnections) {
        QObject::disconnect(connection);
    }
    closing_session.sessionConnections.clear();

    if (was_active) {
        _activeRelay->setActiveState(nullptr);
    }

    closing_session.state.reset();

    if (_sessions.empty()) {
        activateDocumentIndex(-1);
    } else if (was_active) {
        const int next_index = std::min(current_index, static_cast<int>(_sessions.size()) - 1);
        if (_documentTabBar != nullptr) {
            const QSignalBlocker blocker(_documentTabBar);
            _documentTabBar->setCurrentIndex(next_index);
        }
        activateDocumentIndex(next_index);
    } else {
        updateMenus();
        updateWindowModifiedFlag();
    }
    return true;
}

bool MainWindow::closeAllDocuments()
{
    if (!confirmSaveAllDocuments()) {
        return false;
    }
    closeAllDocumentsWithoutPrompt();
    return true;
}

void MainWindow::openDefaultDocument()
{
    bool opened_any = false;

    if (Preferences::getInstance().getOpenLastFiles()) {
        const QStringList file_list = FileUtils::filterSessionRestorePaths(
            Preferences::getInstance().getSessionFiles());
        for (const QString& file_path : file_list) {
            opened_any = _openFile(file_path) || opened_any;
        }
    }

    if (!opened_any) {
        createUntitledProject(QStringLiteral(":/res/c64-chargen-uppercase.bin"));
    }
}

bool MainWindow::openExternalPaths(const QStringList& paths)
{
    if (paths.isEmpty()) {
        return false;
    }

    // Defer external open requests (e.g. macOS Finder QEvent::FileOpen) while
    // an application-modal dialog is executing so nested modal event loops
    // never open, switch, or destroy documents underneath active callers.
    if (QWidget* const active_modal = QApplication::activeModalWidget(); active_modal != nullptr) {
        for (const QString& raw_path : paths) {
            if (!raw_path.isEmpty() && !_deferredExternalPaths.contains(raw_path)) {
                _deferredExternalPaths.append(raw_path);
            }
        }
        watchActiveModalWidget(active_modal);
        return false;
    }

    QList<QUrl> urls;
    urls.reserve(paths.size());
    QStringList rejected_names;
    for (const QString& raw_path : paths) {
        const QFileInfo file_info(raw_path);
        if (!file_info.isFile()) {
            qWarning() << "Skipping missing or unreadable file:" << raw_path;
            const QString display_name = file_info.fileName().isEmpty() ? raw_path : file_info.fileName();
            if (!rejected_names.contains(display_name)) {
                rejected_names.append(display_name);
            }
            continue;
        }
        urls.append(QUrl::fromLocalFile(file_info.absoluteFilePath()));
    }

    const QList<FileUtils::DroppedFile> classified = FileUtils::classifyDroppedFiles(urls);
    for (const QUrl& url : urls) {
        const QString absolute_path = QFileInfo(url.toLocalFile()).absoluteFilePath();
        const bool is_supported = std::any_of(
            classified.cbegin(),
            classified.cend(),
            [&absolute_path](const FileUtils::DroppedFile& dropped_file) {
                return dropped_file.path == absolute_path;
            });
        if (!is_supported) {
            const QString file_name = QFileInfo(absolute_path).fileName();
            qWarning() << "Unsupported file format:" << absolute_path;
            if (!rejected_names.contains(file_name)) {
                rejected_names.append(file_name);
            }
        }
    }

    const size_t sessions_before = _sessions.size();
    const State* const active_before = getState();
    bool activated_existing = false;
    if (!classified.isEmpty()) {
        for (const FileUtils::DroppedFile& dropped_file : classified) {
            if (dropped_file.action != FileUtils::DropAction::Open) {
                continue;
            }
            const QString canonical = QFileInfo(dropped_file.path).canonicalFilePath();
            if (canonical.isEmpty()) {
                continue;
            }
            for (const DocumentSession& session : _sessions) {
                if (!session.filePath.isEmpty()
                    && QFileInfo(session.filePath).canonicalFilePath() == canonical) {
                    activated_existing = true;
                    break;
                }
            }
        }
        processDroppedFiles(classified);
    }

    if (!rejected_names.isEmpty()) {
        statusBar()->showMessage(
            tr("Unsupported or unreadable file(s): %1").arg(rejected_names.join(QStringLiteral(", "))),
            5000);
    }

    return (_sessions.size() > sessions_before)
        || (getState() != active_before && getState() != nullptr)
        || activated_existing;
}

void MainWindow::readSettings()
{
    const Preferences& preferences = Preferences::getInstance();

    const QByteArray geometry = preferences.getMainWindowGeometry();
    const QByteArray window_state = preferences.getMainWindowState();

    const bool has_saved_geometry = !geometry.isEmpty() && restoreGeometry(geometry);
    _startMaximized = !has_saved_geometry || isMaximized();
    if (!window_state.isEmpty()) {
        restoreState(window_state, kStateVersion);
    }

    const int palette_index = std::clamp(preferences.getPalette(), 0, Palette::kPaletteCount - 1);
    const QString custom_vpl_path = preferences.getCustomVplPath();
    // Apply the persisted built-in palette without triggering activatePalette(),
    // which clears `palette/customVplPath` for explicit user menu selections.
    Palette::setActivePalette(palette_index);

    const bool luminance_order = preferences.getPaletteLuminanceOrder();
    if (_actionPaletteLuminanceOrder != nullptr) {
        const QSignalBlocker blocker(_actionPaletteLuminanceOrder);
        _actionPaletteLuminanceOrder->setChecked(luminance_order);
    }
    _ui->paletteWidget->setLuminanceOrder(luminance_order);

    if (!custom_vpl_path.isEmpty() && QFileInfo(custom_vpl_path).isFile()) {
        static_cast<void>(Palette::loadVplFile(custom_vpl_path));
    }
    syncPaletteMenuActions();

    _ui->dockWidget_colors->update();
    _ui->tilesetWidget->update();
    _ui->charsetWidget->update();
    _ui->tileEditorWidget->update();
    _ui->mapWidget->update();

    const bool crt_preview = preferences.getCrtPreviewEnabled();
    if (_actionToggleCrtPreview != nullptr) {
        const QSignalBlocker blocker(_actionToggleCrtPreview);
        _actionToggleCrtPreview->setChecked(crt_preview);
    }
    _ui->mapWidget->enableCrtPreview(crt_preview);

    const bool charset_grid = preferences.getCharsetGridVisible();
    _ui->actionToggle_CharsetGrid->setChecked(charset_grid);
    _ui->charsetWidget->enableGrid(charset_grid);

    const bool tileset_grid = preferences.getTilesetGridVisible();
    _ui->actionToggle_TilesetGrid->setChecked(tileset_grid);
    _ui->tilesetWidget->enableGrid(tileset_grid);

    const bool map_grid = preferences.getMapGridVisible();
    _ui->actionToggle_MapGrid->setChecked(map_grid);
    _ui->mapWidget->enableGrid(map_grid);

    const bool map_screen_grid = preferences.getMapScreenGridVisible();
    if (_actionToggleMapScreenGrid != nullptr) {
        _actionToggleMapScreenGrid->setChecked(map_screen_grid);
    }
    _ui->mapWidget->enableScreenGrid(map_screen_grid);

    const bool map_minimap = preferences.getMapMinimapVisible();
    if (_actionToggleMapMinimap != nullptr) {
        _actionToggleMapMinimap->setChecked(map_minimap);
    }
    _ui->mapWidget->enableMinimap(map_minimap);

    _ui->charsetWidget->setZoomFactor(preferences.getCharsetZoomFactor(), std::nullopt);
    _ui->tilesetWidget->setZoomFactor(preferences.getTilesetZoomFactor(), std::nullopt);
    _ui->mapWidget->setZoomFactor(preferences.getMapZoomFactor(), std::nullopt);
    updateZoomStatus();
}

void MainWindow::applyPaletteColor(int pen, int color)
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const int masked_color = static_cast<int>(static_cast<unsigned int>(color) & 0x0FU);
    // When a Room Grid room is active in the Colors dock, clicking a swatch for
    // a room-register pen directly updates that room's per-room color override
    // (auto-seeding from inherited colors if needed) with full undo support.
    const int active_room = state->activeRoomIndex();
    if (active_room >= 0 && state->isRoomRegisterPen(pen)) {
        const uint8_t current_room_color = state->effectivePenColorForRoom(pen, active_room);
        const bool already_overridden = (state->roomColorOverride(-1, active_room) != nullptr);
        if (already_overridden && static_cast<int>(current_room_color) == masked_color) {
            return;
        }
        State::RoomColorOverride next_override;
        next_override.enabled = true;
        for (int p = 0; p < State::PEN_MAX; ++p) {
            next_override.penColors[static_cast<size_t>(p)] = state->effectivePenColorForRoom(p, active_room);
        }
        next_override.penColors[static_cast<size_t>(pen)] = static_cast<uint8_t>(masked_color);
        state->setRoomColorOverride(state->getMapIndex(), active_room, next_override);
        return;
    }

    // Only recolor map cells when clicking a per-cell pen swatch while MapWidget
    // is the active editor in selection mode under `One Per Char`.
    const bool is_bitmap_screen_pen = state->isBitmapMode()
        && (pen == State::PEN_MULTICOLOR1 || pen == State::PEN_MULTICOLOR2);
    const State::ForegroundColorMode foreground_mode = state->getForegroundColorMode();
    if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF
        && (pen == State::PEN_FOREGROUND || is_bitmap_screen_pen)) {
        const int char_index = state->getCharIndex();
        if (state->getColorForPenForChar(pen, char_index) != masked_color) {
            state->setColorForPenForChar(pen, masked_color, char_index);
        }
        return;
    }

    const bool can_recolor_map_cells = (pen == State::PEN_FOREGROUND || is_bitmap_screen_pen)
        && (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR)
        && (_lastFocusedEditorWidget == _ui->mapWidget)
        && (_ui->mapWidget->getMode() == MapWidget::SELECT_MODE);

    if (!can_recolor_map_cells) {
        const int tile_index = state->getTileIndex();
        if (state->getColorForPen(pen, tile_index) != masked_color) {
            state->setColorForPen(pen, masked_color, tile_index);
        }
        return;
    }

    const QRect rect = _ui->mapWidget->selectedCellRect();
    const QRect map_bounds(0, 0, state->getMapSize().width(), state->getMapSize().height());
    const QRect clipped = rect.normalized().intersected(map_bounds);
    const bool pen_changed = (state->getGlobalColorForPen(pen) != masked_color);

    bool any_cell_differs = false;
    for (int y = clipped.top(); y <= clipped.bottom() && !any_cell_differs; ++y) {
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const QPoint cell(x, y);
            if (is_bitmap_screen_pen) {
                const uint8_t current_screen = static_cast<uint8_t>(state->getScreenColorFromMap(cell));
                const int current_nibble = (pen == State::PEN_MULTICOLOR1)
                    ? static_cast<int>((current_screen >> 4U) & 0x0FU)
                    : static_cast<int>(current_screen & 0x0FU);
                if (current_nibble != masked_color) {
                    any_cell_differs = true;
                    break;
                }
            } else if (state->getColorFromMap(cell) != masked_color) {
                any_cell_differs = true;
                break;
            }
        }
    }

    // Guard against pushing an empty undo macro when both the active pen and
    // every selected cell already hold `masked_color`.
    if (!pen_changed && !any_cell_differs) {
        return;
    }

    // Group the pen update and cell-color paint into one undo entry
    // so a single Ctrl+Z reverts both.
    QUndoStack* const undo_stack = state->getUndoStack();
    undo_stack->beginMacro(tr("Set Cell Color"));
    if (pen_changed) {
        state->setColorForPen(pen, masked_color);
    }
    if (any_cell_differs) {
        if (is_bitmap_screen_pen) {
            const uint8_t nibble_mask = (pen == State::PEN_MULTICOLOR1) ? 0xF0U : 0x0FU;
            const uint8_t masked_value = (pen == State::PEN_MULTICOLOR1)
                ? static_cast<uint8_t>(static_cast<unsigned int>(masked_color) << 4U)
                : static_cast<uint8_t>(masked_color);
            state->screenColorMapPaint(clipped, masked_value, nibble_mask);
        } else {
            state->colorMapPaint(clipped, masked_color);
        }
    }
    undo_stack->endMacro();
}

void MainWindow::serverConnected()
{
    _previewErrorActive = false;
    _ui->actionServerConnection->setText(tr("Disconnect"));
    showMessageOnStatusBar(tr("Connected to live preview server"));
}

void MainWindow::serverDisconnected()
{
    _ui->actionServerConnection->setText(tr("Connect"));
    if (!_previewErrorActive) {
        showMessageOnStatusBar(tr("Disconnected from live preview server"));
    }
    _previewErrorActive = false;
}

void MainWindow::serverPreviewError(const QString& message)
{
    _previewErrorActive = true;
    _ui->actionServerConnection->setText(tr("Connect"));
    showMessageOnStatusBar(tr("Live preview error: %1").arg(message));
}

void MainWindow::onUpdateAvailable(const UpdateInfo& info)
{
    _manualUpdateCheckPending = false;
    Preferences::getInstance().setLastUpdateCheckDate(QDateTime::currentDateTime());
    showMessageOnStatusBar(tr("VChar64 v%1 is available on GitHub").arg(info.version));

    // When an application-modal dialog (such as Preferences) is active, parent
    // UpdateDialog to it as a modal dialog so the update window remains
    // interactive instead of opening frozen behind the modal input grab.
    QWidget* const active_modal = QApplication::activeModalWidget();
    QWidget* const dialog_parent = (active_modal != nullptr && active_modal != _updateDialog.data())
        ? active_modal
        : this;
    const bool open_modal = (active_modal != nullptr && active_modal != _updateDialog.data());

    if (!_updateDialog.isNull() && _updateDialog->parentWidget() != dialog_parent) {
        _updateDialog->close();
        _updateDialog.clear();
    }
    if (_updateDialog.isNull()) {
        auto* const dialog = new UpdateDialog(info, dialog_parent);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setModal(open_modal);
        _updateDialog = dialog;
    } else {
        _updateDialog->setUpdateInfo(info);
    }
    _updateDialog->show();
    _updateDialog->raise();
    _updateDialog->activateWindow();
}

void MainWindow::onUpdateUpToDate()
{
    Preferences::getInstance().setLastUpdateCheckDate(QDateTime::currentDateTime());
    if (_manualUpdateCheckPending) {
        _manualUpdateCheckPending = false;
        const QString message = tr("You are already using the latest version of VChar64 (v%1).")
                                    .arg(QStringLiteral(VCHAR64_VERSION));
        showMessageOnStatusBar(message);
        QWidget* const active_modal = QApplication::activeModalWidget();
        auto* const box = new QMessageBox(
            QMessageBox::Information,
            tr("Check for Updates"),
            message,
            QMessageBox::Ok,
            active_modal != nullptr ? active_modal : this);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setModal(active_modal != nullptr);
        box->show();
    }
}

void MainWindow::onUpdateCheckFailed(const QString& reason)
{
    qWarning() << "Update check failed:" << reason;
    if (_manualUpdateCheckPending) {
        _manualUpdateCheckPending = false;
        showMessageOnStatusBar(tr("Update check failed: %1").arg(reason));
        QWidget* const active_modal = QApplication::activeModalWidget();
        auto* const box = new QMessageBox(
            QMessageBox::Warning,
            tr("Check for Updates"),
            tr("Could not check GitHub for updates.\n\n%1").arg(reason),
            QMessageBox::Ok,
            active_modal != nullptr ? active_modal : this);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setModal(active_modal != nullptr);
        box->show();
    }
}

void MainWindow::onCheckForUpdatesRequested()
{
    AutoUpdater& updater = AutoUpdater::getInstance();
    _manualUpdateCheckPending = true;
    if (updater.isInProgress()) {
        showMessageOnStatusBar(tr("Already checking for updates..."));
        return;
    }

    showMessageOnStatusBar(tr("Checking GitHub for updates..."));
    updater.checkUpdate();
}

void MainWindow::documentWasModified()
{
    updateWindowModifiedFlag();
    updateUndoRedoActions(getState());
}

void MainWindow::onActiveStateChanged(State* state)
{
    if (state == nullptr) {
        if (_undoView != nullptr) {
            _undoView->setStack(nullptr);
        }
        updateUndoRedoActions(nullptr);
        updateTileTransformActions(nullptr);
        updateTileCompositionActions(nullptr);
        updateToolsActions(nullptr);
        syncEditModeAction(nullptr);
        rebuildCharsetMaterialPaletteCombo(nullptr);
        syncTilesetMetadataControls(nullptr);
        syncTerrainSelector(nullptr);
        syncEntityTypeSelector(nullptr);
        syncCharsetBankControls();
        updateCharsetBankActions();
        if (_labelSelection != nullptr) {
            _labelSelection->clear();
            _labelSelection->setVisible(false);
        }
        if (_labelCharIdx != nullptr) {
            _labelCharIdx->clear();
        }
        if (_labelTileIdx != nullptr) {
            _labelTileIdx->clear();
        }
        if (_labelSelectedColor != nullptr) {
            _labelSelectedColor->clear();
        }
        setWindowFilePath(QString());
        updateMenus();
        updateWindowModifiedFlag();
        return;
    }

    refresh();
    onTileIndexUpdated(state->getTileIndex());
    onCharIndexUpdated(state->getCharIndex());
    syncPenSelectionControls(state);
    documentWasModified();
    updateMenus();
    syncEditModeAction(getState());
}

void MainWindow::onCharIndexUpdated(int char_index)
{
    const State* const state = getState();
    if (state == nullptr) {
        return;
    }

    if (state->isExtendedColorMode()) {
        const int physical_glyph = state->effectiveCharIndex(char_index);
        const int background_bank = static_cast<int>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U);
        _labelCharIdx->setText(
            tr("Char: %1 (G:%2 BG#%3)")
                .arg(vchar64::formatIndexDecHex(char_index))
                .arg(physical_glyph)
                .arg(background_bank));
    } else {
        _labelCharIdx->setText(tr("Char: %1").arg(vchar64::formatIndexDecHex(char_index)));
    }

    if (!state->isArbitraryTileLayout()) {
        const int tile_index = state->getTileIndexFromCharIndex(char_index);
        _labelTileIdx->setText(tr("Tile: %1").arg(vchar64::formatIndexDecHex(tile_index)));
    }

    syncCharsetMetadataControls(state);
    if (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        onColorPropertiesUpdated(state->getSelectedPen());
        repaintColorDock();
    }
}

void MainWindow::onTileIndexUpdated(int tile_index)
{
    const State* const state = getState();
    {
        const QSignalBlocker blocker(_spinBoxTileIndex);
        _spinBoxTileIndex->setValue(tile_index);
    }
    _labelTileIdx->setText(tr("Tile: %1").arg(vchar64::formatIndexDecHex(tile_index)));
    syncTilesetMetadataControls(state);
    updateTileTransformActions(state);
    updateTileCompositionActions(state);
    if (state != nullptr && state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        onColorPropertiesUpdated(state->getSelectedPen());
        repaintColorDock();
    }
}

void MainWindow::onMapIndexUpdated(int map_index)
{
    syncMapTabs();
    updateMapActions();

    // Intentionally do not raise dockWidget_map here so undo/redo on a map
    // while editing in Charset or Tileset does not steal the active dock tab.
    const State* const state = getState();
    if (state == nullptr) {
        return;
    }

    statusBar()->showMessage(
        tr("Map %1 of %2").arg(map_index + 1).arg(state->getMapCount()),
        2000);
}

void MainWindow::onCharacterModeChanged(State::CharacterMode mode)
{
    Q_UNUSED(mode)

    State* const state = getState();
    if (state == nullptr) {
        updateTileTransformActions(nullptr);
        return;
    }

    const State::CharacterMode active_mode = state->characterMode();
    {
        const QSignalBlocker hires_radio_blocker(_ui->radioButton_modeHiRes);
        const QSignalBlocker multicolor_radio_blocker(_ui->radioButton_modeMulticolor);
        const QSignalBlocker ecm_radio_blocker(_ui->radioButton_modeExtendedColor);
        const QSignalBlocker bitmap_hires_radio_blocker(_ui->radioButton_modeBitmapHiRes);
        const QSignalBlocker bitmap_multicolor_radio_blocker(_ui->radioButton_modeBitmapMulticolor);
        const QSignalBlocker hires_action_blocker(_ui->actionMode_HiRes);
        const QSignalBlocker multicolor_action_blocker(_ui->actionMode_Multicolor);
        const QSignalBlocker ecm_action_blocker(_ui->actionMode_ExtendedColor);
        const QSignalBlocker bitmap_hires_action_blocker(_ui->actionMode_BitmapHiRes);
        const QSignalBlocker bitmap_multicolor_action_blocker(_ui->actionMode_BitmapMulticolor);

        _ui->radioButton_modeHiRes->setChecked(active_mode == State::CHARACTER_MODE_HIRES);
        _ui->radioButton_modeMulticolor->setChecked(active_mode == State::CHARACTER_MODE_MULTICOLOR);
        _ui->radioButton_modeExtendedColor->setChecked(active_mode == State::CHARACTER_MODE_EXTENDED_COLOR);
        _ui->radioButton_modeBitmapHiRes->setChecked(active_mode == State::CHARACTER_MODE_BITMAP_HIRES);
        _ui->radioButton_modeBitmapMulticolor->setChecked(active_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);

        _ui->actionMode_HiRes->setChecked(active_mode == State::CHARACTER_MODE_HIRES);
        _ui->actionMode_Multicolor->setChecked(active_mode == State::CHARACTER_MODE_MULTICOLOR);
        _ui->actionMode_ExtendedColor->setChecked(active_mode == State::CHARACTER_MODE_EXTENDED_COLOR);
        _ui->actionMode_BitmapHiRes->setChecked(active_mode == State::CHARACTER_MODE_BITMAP_HIRES);
        _ui->actionMode_BitmapMulticolor->setChecked(active_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    }

    std::array<QString, State::PEN_MAX> pen_labels;
    if (active_mode == State::CHARACTER_MODE_BITMAP_HIRES) {
        pen_labels = {
            tr("Background"),
            tr("FG (VmxHi)"),
            tr("BG (VmxLo)"),
            tr("Foreground"),
            tr("Background #3"),
        };
    } else if (active_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR) {
        pen_labels = {
            tr("BG ($D021)"),
            tr("VmxHi (01)"),
            tr("VmxLo (10)"),
            tr("CmxLo (11)"),
            tr("Background #3"),
        };
    } else if (active_mode == State::CHARACTER_MODE_EXTENDED_COLOR) {
        pen_labels = {
            tr("Background #0"),
            tr("Background #1"),
            tr("Background #2"),
            tr("Foreground"),
            tr("Background #3"),
        };
    } else {
        pen_labels = {
            tr("Background"),
            tr("Multicolor #1"),
            tr("Multicolor #2"),
            tr("Foreground"),
            tr("Background #3"),
        };
    }

    const std::array<QRadioButton*, State::PEN_MAX> pen_radios = {
        _ui->radioButton_background,
        _ui->radioButton_multicolor1,
        _ui->radioButton_multicolor2,
        _ui->radioButton_foreground,
        _ui->radioButton_background3,
    };
    const std::array<QAction*, State::PEN_MAX> pen_actions = {
        _ui->actionBackground,
        _ui->actionMulti_Color_1,
        _ui->actionMulti_Color_2,
        _ui->actionForeground,
        _ui->actionBackground_3,
    };
    for (size_t i = 0U; i < pen_labels.size(); ++i) {
        pen_radios[i]->setText(pen_labels[i]);
        pen_actions[i]->setText(pen_labels[i]);
    }

    static_cast<void>(updatePenControls(state));
    updateTileTransformActions(state);
    onCharIndexUpdated(state->getCharIndex());
    onColorPropertiesUpdated(state->getSelectedPen());
    syncCharsetBankControls();
    updateCharsetBankActions();
    _ui->paletteWidget->update();
}

void MainWindow::onMulticolorModeToggled(bool new_value)
{
    Q_UNUSED(new_value)

    State* const state = getState();
    if (state == nullptr) {
        updateTileTransformActions(nullptr);
        return;
    }

    static_cast<void>(updatePenControls(state));
    updateTileTransformActions(state);
    onColorPropertiesUpdated(state->getSelectedPen());
}

void MainWindow::onTilePropertiesUpdated()
{
    const State* const state = getState();
    if (state == nullptr) {
        updateTileTransformActions(nullptr);
        updateTileCompositionActions(nullptr);
        syncEditModeAction(nullptr);
        syncCharsetMetadataControls(nullptr);
        syncTilesetMetadataControls(nullptr);
        return;
    }

    {
        const QSignalBlocker blocker(_spinBoxTileIndex);
        _spinBoxTileIndex->setMaximum(std::max(0, state->maxTiles() - 1));
        _spinBoxTileIndex->setValue(
            std::clamp(state->getTileIndex(), 0, std::max(0, state->maxTiles() - 1)));
    }

    syncCharsetMetadataControls(state);
    syncTilesetMetadataControls(state);
    updateTileTransformActions(state);
    updateTileCompositionActions(state);
    syncEditModeAction(state);
    updatePasteActions();
}

void MainWindow::onTileCompositionUpdated(int tile_index)
{
    Q_UNUSED(tile_index)
    const State* const state = getState();
    updateTileTransformActions(state);
    updateTileCompositionActions(state);
}

bool MainWindow::openFile(const QString& file_name)
{
    const QFileInfo info(file_name);
    Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Project, info.absolutePath());

    if (activateIfAlreadyOpen(info.canonicalFilePath())) {
        return true;
    }

    const bool opened = _openFile(file_name);
    if (!opened) {
        QMessageBox::warning(
            this,
            tr("Application"),
            tr("Error loading '") + info.fileName() + QStringLiteral("'\n") + statusBar()->currentMessage(),
            QMessageBox::Ok);
    }

    return opened;
}

void MainWindow::showMessageOnStatusBar(const QString& message)
{
    statusBar()->showMessage(message, 3000);
}

void MainWindow::onColorPropertiesUpdated(int pen)
{
    _ui->dockWidget_colors->update();

    State* const state = getState();
    if (state == nullptr) {
        updateTileTransformActions(nullptr);
        updateToolsActions(nullptr);
        return;
    }

    const bool pen_fell_back = updatePenControls(state);
    updateTileTransformActions(state);
    updateToolsActions(state);
    // Avoid overwriting the status label with the stale pre-fallback pen; setSelectedPen()
    // already emitted selectedPenChanged / triggered a fresh update if needed.
    if (pen_fell_back && pen != state->getSelectedPen()) {
        return;
    }

    const bool is_per_char_def = (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    const int tile_index = state->getTileIndex();
    const int char_index = state->getCharIndex();
    int displayed_color = is_per_char_def
        ? state->getDisplayColorForPenForChar(pen, char_index)
        : state->getDisplayColorForPen(pen, tile_index);
    const int raw_color_number = displayed_color;
    const bool text_multicolor_enabled = state->isMulticolorMode()
        && (is_per_char_def
                ? state->shouldBeDisplayedInMulticolorForCharInActiveRoom(char_index)
                : state->shouldBeDisplayedInMulticolorInActiveRoom(tile_index));
    if (text_multicolor_enabled && pen == State::PEN_FOREGROUND) {
        displayed_color %= 8;
    }

    _labelSelectedColor->setText(
        tr("Color: %1 %2").arg(Palette::colorName(displayed_color), vchar64::formatIndexDecHex(raw_color_number)));

    {
        const QSignalBlocker global_blocker(_ui->radioButton_charColorGlobal);
        const QSignalBlocker per_tile_blocker(_ui->radioButton_charColorPerChar);
        const QSignalBlocker per_char_blocker(_ui->radioButton_charColorPerMapCell);
        const QSignalBlocker per_char_def_blocker(_ui->radioButton_charColorPerCharDef);
        const State::ForegroundColorMode foreground_mode = state->getForegroundColorMode();
        if (foreground_mode == State::FOREGROUND_COLOR_PER_TILE) {
            _ui->radioButton_charColorPerChar->setChecked(true);
        } else if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR) {
            _ui->radioButton_charColorPerMapCell->setChecked(true);
        } else if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            _ui->radioButton_charColorPerCharDef->setChecked(true);
        } else {
            _ui->radioButton_charColorGlobal->setChecked(true);
        }
    }
}

void MainWindow::onCharColorUpdated(int char_index)
{
    Q_UNUSED(char_index)

    const State* const state = getState();
    if (state == nullptr) {
        updateTileTransformActions(nullptr);
        return;
    }

    onColorPropertiesUpdated(state->getSelectedPen());
    repaintColorDock();
}

void MainWindow::onCharMaterialUpdated(int char_index)
{
    const State* const state = getState();
    if (state == nullptr) {
        syncCharsetMetadataControls(nullptr);
        return;
    }
    if (char_index < 0 || char_index == state->getCharIndex()) {
        syncCharsetMetadataControls(state);
    }
}

void MainWindow::onTileTagUpdated(int tile_index)
{
    const State* const state = getState();
    if (state == nullptr) {
        syncTilesetMetadataControls(nullptr);
        return;
    }
    if (tile_index < 0 || tile_index == state->getTileIndex()) {
        syncTilesetMetadataControls(state);
    }
}

void MainWindow::onTileNameUpdated(int tile_index)
{
    const State* const state = getState();
    if (state == nullptr) {
        syncTilesetMetadataControls(nullptr);
        return;
    }
    if (tile_index < 0 || tile_index == state->getTileIndex()) {
        syncTilesetMetadataControls(state);
    }
}

void MainWindow::onOpenRecentFileTriggered()
{
    const QAction* const action = qobject_cast<QAction*>(sender());
    if (action == nullptr) {
        return;
    }

    openRecentFile(action->data().toString());
}

void MainWindow::onSpinBoxValueChanged(int tile_index)
{
    commitPendingMetadataEdits();
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    state->setTileIndex(tile_index);

    if (_lastFocusedEditorWidget == _ui->mapWidget
        && _ui->mapWidget->getMode() == MapWidget::SELECT_MODE) {
        state->mapPaint(_ui->mapWidget->getCursorCoord(), tile_index, false);
    }
}

void MainWindow::onClipboardDataChanged()
{
    if (_lastCopiedMapBank >= 0) {
        const QClipboard* const clipboard = QApplication::clipboard();
        const QMimeData* const mime_data = (clipboard != nullptr) ? clipboard->mimeData() : nullptr;
        const bool matches_own_copy = (mime_data != nullptr)
            && mime_data->hasFormat(QString::fromLatin1(ClipboardCodec::kMimeType))
            && (mime_data->data(QString::fromLatin1(ClipboardCodec::kMimeType)) == _lastCopiedMapPayload);
        if (!matches_own_copy) {
            _lastCopiedMapSourceState.clear();
            _lastCopiedMapBank = -1;
            _lastCopiedMapBankName.clear();
            _lastCopiedMapPayload.clear();
        }
    }
    updatePasteActions();
}

bool MainWindow::on_actionSave_triggered()
{
    return saveDocument(getState());
}

void MainWindow::refresh()
{
    State* const state = getState();
    if (state == nullptr) {
        updateTileTransformActions(nullptr);
        return;
    }

    onTilePropertiesUpdated();
    onCharacterModeChanged(state->characterMode());
    rebuildCharsetMaterialPaletteCombo(state);
    syncTilesetMetadataControls(state);
    syncTerrainSelector(state);
    syncEntityTypeSelector(state);
    onMapSizeUpdated();
    syncMapTabs();
    updateMapActions();

    if (_undoView != nullptr) {
        _undoView->setStack(state->getUndoStack());
    }

    _ui->dockWidget_colors->update();
}

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
    , _activeRelay(std::make_unique<ActiveDocumentRelay>(this))
    , _ui(new Ui::MainWindow)
{
    setUnifiedTitleAndToolBarOnMac(true);
    // Child widgets that don't accept drops (MDI area, docks) forward drag
    // events up to this window.
    setAcceptDrops(true);

    _ui->setupUi(this);

    createActions();
    createDefaults();
    createUndoView();
    setupCharsetDock();
    setupTilesetDock();
    setupTileEditorDock();
    setupMapWorkspace();
    setupStatusBar();
    wireActiveDocumentRelay();
    // Defer the automatic startup update check until after the window is shown
    // and the event loop is running so launch stays responsive.
    QTimer::singleShot(1500, this, &MainWindow::checkForUpdates);

    _ui->charsetWidget->installEventFilter(this);
    _ui->tilesetWidget->installEventFilter(this);
    _ui->tileEditorWidget->installEventFilter(this);
    _ui->mapWidget->installEventFilter(this);

    updateMenus();
    syncEditModeAction(getState());
}

MainWindow::~MainWindow()
{
    _isShuttingDown = true;

    if (_observedModalWidget != nullptr) {
        _observedModalWidget->removeEventFilter(this);
        disconnect(_observedModalWidgetConnection);
        _observedModalWidget.clear();
    }
    _deferredExternalPaths.clear();

    if (_activeRelay) {
        _activeRelay->setActiveState(nullptr);
    }
    ServerPreview::getInstance()->setActiveState(nullptr);
    if (_undoView != nullptr) {
        _undoView->setStack(nullptr);
    }

    if (_documentTabBar != nullptr) {
        _documentTabBar->disconnect(this);
    }

    for (DocumentSession& session : _sessions) {
        for (const QMetaObject::Connection& connection : session.sessionConnections) {
            QObject::disconnect(connection);
        }
        session.sessionConnections.clear();
    }
    _sessions.clear();

    delete _ui;
    _ui = nullptr;

    if (_instance == this) {
        _instance = nullptr;
    }
}

bool MainWindow::_openFile(const QString& file_name)
{
    const QFileInfo info(file_name);
    auto state = std::make_unique<State>();
    const vchar64::Result<vchar64::ImportReport> result = state->openFile(file_name);
    if (!result.isOk()) {
        statusBar()->showMessage(result.errorMessage(), 5000);
        return false;
    }

    State* const raw_state = state.get();
    adoptDocument(std::move(state));
    setRecentFile(file_name);
    setDocumentPathAndTitle(raw_state, info.filePath(), info.baseName());

    if (!result.value().warnings.isEmpty()) {
        statusBar()->showMessage(result.value().warnings.join(QStringLiteral("; ")), 5000);
    }
    return true;
}

bool MainWindow::activateIfAlreadyOpen(const QString& file_name)
{
    if (file_name.isEmpty()) {
        return false;
    }

    for (int index = 0; index < static_cast<int>(_sessions.size()); ++index) {
        const DocumentSession& session = _sessions[static_cast<size_t>(index)];
        if (session.state == nullptr) {
            continue;
        }
        const QString loaded_canonical = QFileInfo(session.state->getLoadedFilename()).canonicalFilePath();
        const QString saved_canonical = QFileInfo(session.state->getSavedFilename()).canonicalFilePath();
        if ((!loaded_canonical.isEmpty() && file_name == loaded_canonical)
            || (!saved_canonical.isEmpty() && file_name == saved_canonical)) {
            if (_documentTabBar != nullptr) {
                const QSignalBlocker blocker(_documentTabBar);
                _documentTabBar->setCurrentIndex(index);
            }
            activateDocumentIndex(index);
            _ui->mapWidget->setFocus();
            return true;
        }
    }
    return false;
}

void MainWindow::saveSettings()
{
    Preferences& preferences = Preferences::getInstance();
    preferences.setMainWindowGeometry(saveGeometry());
    preferences.setMainWindowState(saveState(kStateVersion));
    if (!Palette::hasCustomPalette()) {
        preferences.setPalette(Palette::activePalette());
    }
    if (_actionPaletteLuminanceOrder != nullptr) {
        preferences.setPaletteLuminanceOrder(_actionPaletteLuminanceOrder->isChecked());
    }
    if (_actionToggleCrtPreview != nullptr) {
        preferences.setCrtPreviewEnabled(_actionToggleCrtPreview->isChecked());
    }
    preferences.setCharsetGridVisible(_ui->actionToggle_CharsetGrid->isChecked());
    preferences.setTilesetGridVisible(_ui->actionToggle_TilesetGrid->isChecked());
    preferences.setMapGridVisible(_ui->actionToggle_MapGrid->isChecked());
    if (_actionToggleMapScreenGrid != nullptr) {
        preferences.setMapScreenGridVisible(_actionToggleMapScreenGrid->isChecked());
    }
    if (_actionToggleMapMinimap != nullptr) {
        preferences.setMapMinimapVisible(_actionToggleMapMinimap->isChecked());
    }
    preferences.setCharsetZoomFactor(_ui->charsetWidget->zoomFactor());
    preferences.setTilesetZoomFactor(_ui->tilesetWidget->zoomFactor());
    preferences.setMapZoomFactor(_ui->mapWidget->zoomFactor());
}

void MainWindow::createActions()
{
    for (int i = 0; i < MAX_RECENT_FILES; ++i) {
        auto* action = new QAction(this);
        _ui->menuRecentFiles->insertAction(_ui->actionClearRecentFiles, action);
        action->setVisible(false);
        connect(action, &QAction::triggered, this, &MainWindow::onOpenRecentFileTriggered);

        _recentFiles.append(action);
    }
    _ui->menuRecentFiles->insertSeparator(_ui->actionClearRecentFiles);
    updateRecentFiles();

    _ui->colorRectWidget_0->setPen(State::PEN_BACKGROUND);
    _ui->colorRectWidget_1->setPen(State::PEN_FOREGROUND);
    _ui->colorRectWidget_2->setPen(State::PEN_MULTICOLOR1);
    _ui->colorRectWidget_3->setPen(State::PEN_MULTICOLOR2);
    _ui->colorRectWidget_4->setPen(State::PEN_BACKGROUND3);

    const std::array<ColorRectWidget*, State::PEN_MAX> color_swatches = {
        _ui->colorRectWidget_0,
        _ui->colorRectWidget_1,
        _ui->colorRectWidget_2,
        _ui->colorRectWidget_3,
        _ui->colorRectWidget_4,
    };
    for (ColorRectWidget* swatch : color_swatches) {
        connect(swatch, &ColorRectWidget::penClicked, this, &MainWindow::activateRadioButtonIndex);
    }
    setupColorRoomControls();

    _ui->actionPreferences->setMenuRole(QAction::PreferencesRole);
    _ui->actionPreferences->setShortcut(QKeySequence::Preferences);
    // Platform zoom keys plus Ctrl/Cmd+= so zooming in does not require Shift.
    _ui->actionZoom_In->setShortcuts({ QKeySequence(QKeySequence::ZoomIn), QKeySequence(Qt::CTRL | Qt::Key_Equal) });
    _ui->actionZoom_Out->setShortcuts(QKeySequence::ZoomOut);
    _ui->menuTile->setToolTipsVisible(true);
    _ui->menuTools->setToolTipsVisible(true);

    // Edit -> Paste Tile References Only (Arbitrary tile layout).
    _actionPasteTileRefsOnly = new QAction(tr("Paste Tile References Only"), this);
    _actionPasteTileRefsOnly->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_V));
    _actionPasteTileRefsOnly->setToolTip(
        tr("Paste copied tile character references and colors without modifying charset pixels"));
    const QList<QAction*> edit_actions = _ui->menuEdit->actions();
    const qsizetype paste_index = edit_actions.indexOf(_ui->actionPaste);
    if (paste_index >= 0 && paste_index + 1 < edit_actions.size()) {
        _ui->menuEdit->insertAction(edit_actions.at(paste_index + 1), _actionPasteTileRefsOnly);
    } else {
        _ui->menuEdit->addAction(_actionPasteTileRefsOnly);
    }
    connect(_actionPasteTileRefsOnly, &QAction::triggered, this, [this]() {
        pasteFromClipboard(true);
    });

    // Help -> Documentation & Examples tooltips, Keyboard Shortcuts dialog, and Check for Updates.
    _ui->actionDocumentation->setToolTip(QStringLiteral("https://retro.moe/vchar64/"));
    _ui->actionExamples->setToolTip(QStringLiteral("https://retro.moe/vchar64/examples/"));

    auto* const shortcuts_action = new QAction(tr("Keyboard Shortcuts..."), this);
    shortcuts_action->setObjectName(QStringLiteral("actionKeyboardShortcuts"));
    _ui->menuHelp->insertAction(_ui->actionReportBug, shortcuts_action);
    connect(shortcuts_action, &QAction::triggered, this, [this]() {
        ShortcutsDialog dialog(this);
        dialog.exec();
    });

    auto* const check_updates_action = new QAction(tr("Check for Updates..."), this);
    check_updates_action->setObjectName(QStringLiteral("actionCheckForUpdates"));
    _ui->menuHelp->addAction(check_updates_action);
    connect(check_updates_action, &QAction::triggered, this, &MainWindow::onCheckForUpdatesRequested);

    connect(&Preferences::getInstance(), &Preferences::gridColorChanged, this, [this](const QColor&) {
        _ui->charsetWidget->update();
        _ui->tilesetWidget->update();
        _ui->mapWidget->update();
    });

    auto* mode_action_group = new QActionGroup(this);
    mode_action_group->setExclusive(true);

    // Table-driven bindings for pen selection, VIC-II character modes, foreground
    // color modes, palettes, untitled project templates, tile transforms, map tools,
    // grid toggles, and quick asset optimizers.
    struct PenControlBinding {
        QRadioButton* radio;
        QAction* action;
        int pen;
    };
    const std::array<PenControlBinding, State::PEN_MAX> pen_bindings = { {
        { _ui->radioButton_background, _ui->actionBackground, State::PEN_BACKGROUND },
        { _ui->radioButton_foreground, _ui->actionForeground, State::PEN_FOREGROUND },
        { _ui->radioButton_multicolor1, _ui->actionMulti_Color_1, State::PEN_MULTICOLOR1 },
        { _ui->radioButton_multicolor2, _ui->actionMulti_Color_2, State::PEN_MULTICOLOR2 },
        { _ui->radioButton_background3, _ui->actionBackground_3, State::PEN_BACKGROUND3 },
    } };
    for (const PenControlBinding& binding : pen_bindings) {
        connect(binding.radio, &QRadioButton::toggled, this, [this, pen = binding.pen](bool checked) {
            if (checked) {
                activateRadioButtonIndex(pen);
            }
        });
        connect(binding.action, &QAction::triggered, this, [this, pen = binding.pen]() {
            activateRadioButtonIndex(pen);
        });
    }

    struct CharacterModeBinding {
        QRadioButton* radio;
        QAction* action;
        State::CharacterMode mode;
    };
    const std::array<CharacterModeBinding, 5> mode_bindings = { {
        { _ui->radioButton_modeHiRes, _ui->actionMode_HiRes, State::CHARACTER_MODE_HIRES },
        { _ui->radioButton_modeMulticolor, _ui->actionMode_Multicolor, State::CHARACTER_MODE_MULTICOLOR },
        { _ui->radioButton_modeExtendedColor, _ui->actionMode_ExtendedColor, State::CHARACTER_MODE_EXTENDED_COLOR },
        { _ui->radioButton_modeBitmapHiRes, _ui->actionMode_BitmapHiRes, State::CHARACTER_MODE_BITMAP_HIRES },
        { _ui->radioButton_modeBitmapMulticolor,
            _ui->actionMode_BitmapMulticolor,
            State::CHARACTER_MODE_BITMAP_MULTICOLOR },
    } };
    for (const CharacterModeBinding& binding : mode_bindings) {
        mode_action_group->addAction(binding.action);
        connect(binding.radio, &QRadioButton::toggled, this, [this, mode = binding.mode](bool checked) {
            if (!checked) {
                return;
            }
            requestCharacterModeChange(mode);
        });
        connect(binding.action, &QAction::triggered, this, [this, mode = binding.mode]() {
            requestCharacterModeChange(mode);
        });
    }

    struct ForegroundModeBinding {
        QRadioButton* radio;
        State::ForegroundColorMode mode;
    };
    const std::array<ForegroundModeBinding, 4> foreground_mode_bindings = { {
        { _ui->radioButton_charColorGlobal, State::FOREGROUND_COLOR_GLOBAL },
        { _ui->radioButton_charColorPerChar, State::FOREGROUND_COLOR_PER_TILE },
        { _ui->radioButton_charColorPerMapCell, State::FOREGROUND_COLOR_PER_CHAR },
        { _ui->radioButton_charColorPerCharDef, State::FOREGROUND_COLOR_PER_CHAR_DEF },
    } };
    for (const ForegroundModeBinding& binding : foreground_mode_bindings) {
        connect(binding.radio, &QRadioButton::toggled, this, [this, foreground_mode = binding.mode](bool checked) {
            if (!checked) {
                return;
            }
            if (State* const state = getState();
                state != nullptr && state->getForegroundColorMode() != foreground_mode) {
                state->setForegroundColorMode(foreground_mode);
            }
        });
    }

    const std::array<QAction*, Palette::kPaletteCount> palette_actions = {
        _ui->actionPalette_0,
        _ui->actionPalette_1,
        _ui->actionPalette_2,
        _ui->actionPalette_3,
        _ui->actionPalette_4,
        _ui->actionPalette_5,
    };
    for (size_t i = 0U; i < palette_actions.size(); ++i) {
        connect(palette_actions[i], &QAction::triggered, this, [this, palette_index = static_cast<int>(i)]() {
            activatePalette(palette_index);
        });
    }

    connect(_ui->actionEmptyProject, &QAction::triggered, this, [this]() {
        createUntitledProject();
    });
    connect(_ui->actionC64DefaultUppercase, &QAction::triggered, this, [this]() {
        createUntitledProject(QStringLiteral(":/res/c64-chargen-uppercase.bin"));
    });
    connect(_ui->actionC64DefaultLowercase, &QAction::triggered, this, [this]() {
        createUntitledProject(QStringLiteral(":/res/c64-chargen-lowercase.bin"));
    });

    struct TileTransformBinding {
        QAction* action;
        void (State::*transform)(int);
    };
    const std::array<TileTransformBinding, 9> tile_transform_bindings = { {
        { _ui->actionInvert, &State::tileInvert },
        { _ui->actionFlipHorizontally, &State::tileFlipHorizontally },
        { _ui->actionFlipVertically, &State::tileFlipVertically },
        { _ui->actionRotate, &State::tileRotate },
        { _ui->actionClearCharacter, &State::tileClear },
        { _ui->actionShiftLeft, &State::tileShiftLeft },
        { _ui->actionShiftRight, &State::tileShiftRight },
        { _ui->actionShiftUp, &State::tileShiftUp },
        { _ui->actionShiftDown, &State::tileShiftDown },
    } };
    for (const TileTransformBinding& binding : tile_transform_bindings) {
        connect(binding.action, &QAction::triggered, this, [this, transform = binding.transform]() {
            State* const state = getState();
            const BigCharWidget* const editor = getBigcharWidget();
            if (state != nullptr && editor != nullptr) {
                (state->*transform)(editor->getTileIndex());
            }
        });
    }

    struct MapModeBinding {
        QAction* action;
        MapWidget::MapMode mode;
    };
    const std::array<MapModeBinding, 3> map_mode_bindings = { {
        { _ui->actionSelect_Mode, MapWidget::SELECT_MODE },
        { _ui->actionPaint_Mode, MapWidget::PAINT_MODE },
        { _ui->actionFill_Map, MapWidget::FILL_MODE },
    } };
    for (const MapModeBinding& binding : map_mode_bindings) {
        connect(binding.action, &QAction::triggered, this, [this, mode = binding.mode]() {
            setMapMode(mode);
        });
    }

    connect(_ui->actionToggle_MapGrid, &QAction::triggered, this, [this](bool checked) {
        _ui->mapWidget->enableGrid(checked);
    });
    connect(_ui->actionToggle_CharsetGrid, &QAction::triggered, this, [this](bool checked) {
        _ui->charsetWidget->enableGrid(checked);
    });
    connect(_ui->actionToggle_TilesetGrid, &QAction::triggered, this, [this](bool checked) {
        _ui->tilesetWidget->enableGrid(checked);
    });

    connect(_ui->actionRemove_Duplicate_Chars, &QAction::triggered, this, [this]() {
        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateChars = true;
        applyOptimization(getState(), options, tr("Remove Duplicate Chars"));
    });
    connect(_ui->actionRemove_Duplicate_Tiles, &QAction::triggered, this, [this]() {
        vchar64::AssetOptimizationOptions options;
        options.removeDuplicateTiles = true;
        applyOptimization(getState(), options, tr("Remove Duplicate Tiles"));
    });
    connect(_ui->actionRemove_Unused_Chars, &QAction::triggered, this, [this]() {
        vchar64::AssetOptimizationOptions options;
        options.removeUnusedChars = true;
        applyOptimization(getState(), options, tr("Remove Unused Chars"));
    });
    connect(_ui->actionRemove_Unused_Tiles, &QAction::triggered, this, [this]() {
        vchar64::AssetOptimizationOptions options;
        options.removeUnusedTiles = true;
        applyOptimization(getState(), options, tr("Remove Unused Tiles"));
    });
    connect(_ui->actionSort_Tiles_By_Color, &QAction::triggered, this, [this]() {
        vchar64::AssetOptimizationOptions options;
        options.tileSortMode = vchar64::TileSortMode::kColorIndex;
        applyOptimization(getState(), options, tr("Sort Tiles by Color"));
    });

    ServerPreview* const server_preview = ServerPreview::getInstance();
    connect(server_preview, &ServerPreview::previewConnected, this, &MainWindow::serverConnected);
    connect(server_preview, &ServerPreview::previewDisconnected, this, &MainWindow::serverDisconnected);
    connect(server_preview, &ServerPreview::previewError, this, &MainWindow::serverPreviewError);

    AutoUpdater& auto_updater = AutoUpdater::getInstance();
    connect(&auto_updater, &AutoUpdater::updateAvailable, this, &MainWindow::onUpdateAvailable);
    connect(&auto_updater, &AutoUpdater::upToDate, this, &MainWindow::onUpdateUpToDate);
    connect(&auto_updater, &AutoUpdater::checkFailed, this, &MainWindow::onUpdateCheckFailed);

    if (QClipboard* const clipboard = QApplication::clipboard()) {
        connect(clipboard, &QClipboard::dataChanged, this, &MainWindow::onClipboardDataChanged);
    }

    _ui->menuView->insertAction(_ui->actionReset_Layout, _ui->dockWidget_charset->toggleViewAction());
    _ui->menuView->insertAction(_ui->actionReset_Layout, _ui->dockWidget_tileset->toggleViewAction());
    _ui->menuView->insertAction(_ui->actionReset_Layout, _ui->dockWidget_tileEditor->toggleViewAction());
    _ui->menuView->insertAction(_ui->actionReset_Layout, _ui->dockWidget_colors->toggleViewAction());

    _menuLayouts = new QMenu(tr("Layouts"), this);
    _ui->menuView->insertMenu(_ui->actionReset_Layout, _menuLayouts);
    rebuildLayoutsMenu();

    _actionToggleMapScreenGrid = new QAction(tr("Show Screen Grid (40x25)"), this);
    _actionToggleMapScreenGrid->setCheckable(true);
    _actionToggleMapScreenGrid->setToolTip(tr("Show 40x25 character C64 screen boundaries on the map"));
    connect(_actionToggleMapScreenGrid, &QAction::toggled, this, [this](bool checked) {
        _ui->mapWidget->enableScreenGrid(checked);
    });
    _ui->menuView->insertAction(_ui->actionReset_Layout, _actionToggleMapScreenGrid);

    _actionToggleMapMinimap = new QAction(tr("Show Map Minimap"), this);
    _actionToggleMapMinimap->setCheckable(true);
    _actionToggleMapMinimap->setChecked(true);
    _actionToggleMapMinimap->setToolTip(tr("Show interactive minimap overlay on the map canvas"));
    connect(_actionToggleMapMinimap, &QAction::toggled, this, [this](bool checked) {
        _ui->mapWidget->enableMinimap(checked);
    });
    _ui->menuView->insertAction(_ui->actionReset_Layout, _actionToggleMapMinimap);

    _actionToggleEntitiesOverlay = new QAction(tr("Show Entities && Trigger Zones"), this);
    _actionToggleEntitiesOverlay->setCheckable(true);
    _actionToggleEntitiesOverlay->setChecked(true);
    _actionToggleEntitiesOverlay->setToolTip(tr("Display grid-aligned 8-bit entities and trigger zones on the map"));
    connect(_actionToggleEntitiesOverlay, &QAction::toggled, this, [this](bool checked) {
        _ui->mapWidget->enableDisplayEntities(checked);
    });
    _ui->menuView->insertAction(_ui->actionReset_Layout, _actionToggleEntitiesOverlay);

    _actionToggleCrtPreview = new QAction(tr("CRT / PAL Preview"), this);
    _actionToggleCrtPreview->setCheckable(true);
    _actionToggleCrtPreview->setToolTip(tr("Apply PAL horizontal chroma bleed and CRT scanlines on the map canvas"));
    connect(_actionToggleCrtPreview, &QAction::toggled, this, [this](bool checked) {
        _ui->mapWidget->enableCrtPreview(checked);
        Preferences::getInstance().setCrtPreviewEnabled(checked);
    });
    _ui->menuView->insertAction(_ui->actionReset_Layout, _actionToggleCrtPreview);

    // Map editing tools: explicit Text mode alongside Select/Paint/Fill.
    _ui->actionSelect_Mode->setToolTip(tr("Select map cells (V)"));
    _ui->actionPaint_Mode->setToolTip(tr("Paint active tile onto the map (B)"));
    _ui->actionFill_Map->setToolTip(tr("Flood-fill contiguous map cells (G)"));

    _actionTextMode = new QAction(tr("Text Mode"), this);
    _actionTextMode->setCheckable(true);
    _actionTextMode->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_T));
    _actionTextMode->setToolTip(tr("Type characters directly onto the map (T)"));
    const QList<QAction*> map_actions = _ui->menuMap->actions();
    const qsizetype fill_index = map_actions.indexOf(_ui->actionFill_Map);
    if (fill_index >= 0 && fill_index + 1 < map_actions.size()) {
        _ui->menuMap->insertAction(map_actions.at(fill_index + 1), _actionTextMode);
    } else {
        _ui->menuMap->addAction(_actionTextMode);
    }
    connect(_actionTextMode, &QAction::triggered, this, [this]() {
        setMapMode(MapWidget::TEXT_MODE);
        _ui->mapWidget->setFocus();
    });

    // Map editing power actions: rename, incremental fill, and row/column insertion/deletion.
    _actionRenameMap = new QAction(tr("Rename Map..."), this);
    const QList<QAction*> map_menu_actions = _ui->menuMap->actions();
    const qsizetype delete_map_index = map_menu_actions.indexOf(_ui->actionDelete_Map);
    if (delete_map_index >= 0 && delete_map_index + 1 < map_menu_actions.size()) {
        _ui->menuMap->insertAction(map_menu_actions.at(delete_map_index + 1), _actionRenameMap);
    } else {
        _ui->menuMap->addAction(_actionRenameMap);
    }
    connect(_actionRenameMap, &QAction::triggered, this, [this]() {
        if (const State* const state = getState()) {
            promptRenameMap(state->getMapIndex());
        }
    });

    // `Map -> Room` submenu for Room Grid toggling, room selection/navigation,
    // and per-room VIC-II color override workflows.
    _menuRoom = new QMenu(tr("Room"), _ui->menuMap);
    _menuRoom->setObjectName(QStringLiteral("menuRoom"));
    connect(_menuRoom, &QMenu::aboutToShow, this, &MainWindow::updateRoomActions);

    _actionToggleRoomGrid = _menuRoom->addAction(tr("Enable Room Grid"));
    _actionToggleRoomGrid->setObjectName(QStringLiteral("actionToggleRoomGrid"));
    _actionToggleRoomGrid->setCheckable(true);
    connect(_actionToggleRoomGrid, &QAction::triggered, this, [this](bool checked) {
        State* const state = getState();
        if (state == nullptr) {
            return;
        }
        State::RoomGridConfig next_grid = state->roomGrid();
        if (next_grid.enabled == checked) {
            return;
        }
        next_grid.enabled = checked;
        state->setRoomGrid(next_grid);
        updateRoomActions();
    });

    _actionToggleRoomIndices = _menuRoom->addAction(tr("Show Room Indices (R0, R1, ...)"));
    _actionToggleRoomIndices->setObjectName(QStringLiteral("actionToggleRoomIndices"));
    _actionToggleRoomIndices->setCheckable(true);
    connect(_actionToggleRoomIndices, &QAction::triggered, this, [this](bool checked) {
        State* const state = getState();
        if (state == nullptr) {
            return;
        }
        State::RoomGridConfig next_grid = state->roomGrid();
        if (next_grid.showRoomIndices == checked) {
            return;
        }
        next_grid.showRoomIndices = checked;
        state->setRoomGrid(next_grid);
        updateRoomActions();
    });

    _menuRoom->addSeparator();

    _actionEditRoomColors = _menuRoom->addAction(tr("Edit Current Room Colors..."));
    _actionEditRoomColors->setObjectName(QStringLiteral("actionEditRoomColors"));
    connect(_actionEditRoomColors, &QAction::triggered, this, [this]() {
        editRoomColors(-1);
    });

    _menuRoomBank = _menuRoom->addMenu(tr("Charset Bank"));
    _menuRoomBank->setObjectName(QStringLiteral("menuRoomCharsetBank"));

    _actionSelectCurrentRoom = _menuRoom->addAction(tr("Select Current Room"));
    _actionSelectCurrentRoom->setObjectName(QStringLiteral("actionSelectCurrentRoom"));
    connect(_actionSelectCurrentRoom, &QAction::triggered, this, &MainWindow::selectCurrentRoom);

    _actionGoToRoom = _menuRoom->addAction(tr("Go to Room..."));
    _actionGoToRoom->setObjectName(QStringLiteral("actionGoToRoom"));
    connect(_actionGoToRoom, &QAction::triggered, this, &MainWindow::promptGoToRoom);

    _actionPreviousRoom = _menuRoom->addAction(tr("Previous Room"));
    _actionPreviousRoom->setObjectName(QStringLiteral("actionPreviousRoom"));
    connect(_actionPreviousRoom, &QAction::triggered, this, [this]() {
        navigateRoomBy(-1);
    });

    _actionNextRoom = _menuRoom->addAction(tr("Next Room"));
    _actionNextRoom->setObjectName(QStringLiteral("actionNextRoom"));
    connect(_actionNextRoom, &QAction::triggered, this, [this]() {
        navigateRoomBy(+1);
    });

    _menuRoom->addSeparator();

    _actionCopyRoomColors = _menuRoom->addAction(tr("Copy Room Colors"));
    _actionCopyRoomColors->setObjectName(QStringLiteral("actionCopyRoomColors"));
    connect(_actionCopyRoomColors, &QAction::triggered, this, &MainWindow::copyCurrentRoomColors);

    _actionPasteRoomColors = _menuRoom->addAction(tr("Paste Room Colors"));
    _actionPasteRoomColors->setObjectName(QStringLiteral("actionPasteRoomColors"));
    connect(_actionPasteRoomColors, &QAction::triggered, this, &MainWindow::pasteCurrentRoomColors);

    _actionResetRoomColors = _menuRoom->addAction(tr("Reset Room Colors"));
    _actionResetRoomColors->setObjectName(QStringLiteral("actionResetRoomColors"));
    connect(_actionResetRoomColors, &QAction::triggered, this, &MainWindow::resetCurrentRoomColors);

    const QList<QAction*> map_actions_for_room = _ui->menuMap->actions();
    const qsizetype map_props_index = map_actions_for_room.indexOf(_ui->actionMap_Properties);
    if (map_props_index >= 0 && map_props_index + 1 < map_actions_for_room.size()) {
        _ui->menuMap->insertMenu(map_actions_for_room.at(map_props_index + 1), _menuRoom);
    } else {
        _ui->menuMap->addMenu(_menuRoom);
    }

    _ui->menuMap->addSeparator();
    _actionIncrementalFillMap = _ui->menuMap->addAction(tr("Incremental Fill Selection"));
    connect(_actionIncrementalFillMap, &QAction::triggered, this, [this]() {
        State* const state = getState();
        if (state == nullptr) {
            return;
        }
        state->mapFillRectIncremental(_ui->mapWidget->selectedCellRect(), state->getTileIndex());
    });

    _ui->menuMap->addSeparator();
    _actionInsertMapRow = _ui->menuMap->addAction(tr("Insert Row"));
    connect(_actionInsertMapRow, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            state->mapInsertRow(_ui->mapWidget->getCursorCoord().y());
        }
    });
    _actionDeleteMapRow = _ui->menuMap->addAction(tr("Delete Row"));
    connect(_actionDeleteMapRow, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            state->mapDeleteRow(_ui->mapWidget->getCursorCoord().y());
        }
    });
    _actionInsertMapColumn = _ui->menuMap->addAction(tr("Insert Column"));
    connect(_actionInsertMapColumn, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            state->mapInsertColumn(_ui->mapWidget->getCursorCoord().x());
        }
    });
    _actionDeleteMapColumn = _ui->menuMap->addAction(tr("Delete Column"));
    connect(_actionDeleteMapColumn, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            state->mapDeleteColumn(_ui->mapWidget->getCursorCoord().x());
        }
    });

    // Tier 1: Map shape, terrain, random stamp, transforms, find usage, and Material Vision.
    _actionRectMode = new QAction(tr("Rectangle"), this);
    _actionRectMode->setCheckable(true);
    _actionRectMode->setToolTip(tr("Draw filled rectangle (hold Shift for hollow outline) (R)"));
    connect(_actionRectMode, &QAction::triggered, this, [this]() {
        setMapMode(MapWidget::RECT_MODE);
    });

    _actionTerrainMode = new QAction(tr("Terrain"), this);
    _actionTerrainMode->setCheckable(true);
    _actionTerrainMode->setToolTip(tr("Terrain / Autotile Brush (A) — Right-click erases"));
    connect(_actionTerrainMode, &QAction::triggered, this, [this]() {
        setMapMode(MapWidget::TERRAIN_MODE);
    });

    _actionEntityMode = new QAction(tr("Entities"), this);
    _actionEntityMode->setCheckable(true);
    _actionEntityMode->setToolTip(tr("Place 8-bit Entities (Click), Trigger Zones (Shift+Drag), or Delete (RMB) (N)"));
    connect(_actionEntityMode, &QAction::triggered, this, [this]() {
        setMapMode(MapWidget::ENTITY_MODE);
    });

    _actionRandomStamp = new QAction(tr("Random"), this);
    _actionRandomStamp->setCheckable(true);
    _actionRandomStamp->setToolTip(tr("Pick a random tile from the active multi-tile stamp while painting/filling"));
    connect(_actionRandomStamp, &QAction::toggled, this, [this](bool checked) {
        _ui->mapWidget->setRandomStampMode(checked);
    });

    _actionMaterialVision = new QAction(tr("Material Vision"), this);
    _actionMaterialVision->setCheckable(true);
    _actionMaterialVision->setToolTip(tr("Overlay 4-bit character collision materials across Map, Tileset, and Charset (M)"));
    connect(_actionMaterialVision, &QAction::toggled, this, &MainWindow::setMaterialVisionEnabled);
    _ui->menuView->insertAction(_ui->actionReset_Layout, _actionMaterialVision);

    _ui->menuMap->addSeparator();
    _actionMapFlipH = _ui->menuMap->addAction(tr("Flip Horizontally"));
    connect(_actionMapFlipH, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            const QRect selection = _ui->mapWidget->selectedCellRect();
            const QRect region = (selection.width() > 1 || selection.height() > 1) ? selection : QRect();
            state->mapFlipHorizontally(region);
        }
    });
    _actionMapFlipV = _ui->menuMap->addAction(tr("Flip Vertically"));
    connect(_actionMapFlipV, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            const QRect selection = _ui->mapWidget->selectedCellRect();
            const QRect region = (selection.width() > 1 || selection.height() > 1) ? selection : QRect();
            state->mapFlipVertically(region);
        }
    });
    _actionMapScrollLeft = _ui->menuMap->addAction(tr("Scroll Left"));
    connect(_actionMapScrollLeft, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            const QRect selection = _ui->mapWidget->selectedCellRect();
            const QRect region = (selection.width() > 1 || selection.height() > 1) ? selection : QRect();
            state->mapScroll(region, -1, 0);
        }
    });
    _actionMapScrollRight = _ui->menuMap->addAction(tr("Scroll Right"));
    connect(_actionMapScrollRight, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            const QRect selection = _ui->mapWidget->selectedCellRect();
            const QRect region = (selection.width() > 1 || selection.height() > 1) ? selection : QRect();
            state->mapScroll(region, +1, 0);
        }
    });
    _actionMapScrollUp = _ui->menuMap->addAction(tr("Scroll Up"));
    connect(_actionMapScrollUp, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            const QRect selection = _ui->mapWidget->selectedCellRect();
            const QRect region = (selection.width() > 1 || selection.height() > 1) ? selection : QRect();
            state->mapScroll(region, 0, -1);
        }
    });
    _actionMapScrollDown = _ui->menuMap->addAction(tr("Scroll Down"));
    connect(_actionMapScrollDown, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            const QRect selection = _ui->mapWidget->selectedCellRect();
            const QRect region = (selection.width() > 1 || selection.height() > 1) ? selection : QRect();
            state->mapScroll(region, 0, +1);
        }
    });
    _actionMapCrop = _ui->menuMap->addAction(tr("Crop to Selection"));
    connect(_actionMapCrop, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            state->mapCrop(_ui->mapWidget->selectedCellRect());
        }
    });

    _ui->menuMap->addSeparator();
    _actionSelectSameTile = _ui->menuMap->addAction(tr("Select Same Tile"));
    connect(_actionSelectSameTile, &QAction::triggered, this, &MainWindow::selectSameTileInMap);
    _actionFindTileInMap = _ui->menuMap->addAction(tr("Find Current Tile in Map"));
    connect(_actionFindTileInMap, &QAction::triggered, this, &MainWindow::findCurrentTileInMap);
    _actionFindCharUsage = _ui->menuMap->addAction(tr("Find Current Char in Tileset && Map"));
    connect(_actionFindCharUsage, &QAction::triggered, this, &MainWindow::findCurrentCharUsage);
    _ui->menuMap->addSeparator();
    _actionEditMaterials = _ui->menuMap->addAction(tr("Edit Materials..."));
    connect(_actionEditMaterials, &QAction::triggered, this, &MainWindow::runMaterialPaletteDialog);
    _actionEditTerrainSets = _ui->menuMap->addAction(tr("Edit Terrain Sets..."));
    _actionEditTerrainSets->setIconVisibleInMenu(false);
    _actionEditTerrainSets->setToolTip(tr("Edit Terrain Sets (Autotiling)..."));
    connect(_actionEditTerrainSets, &QAction::triggered, this, &MainWindow::runTerrainEditorDialog);
    _actionEditEntities = _ui->menuMap->addAction(tr("Edit Entities && Trigger Zones..."));
    connect(_actionEditEntities, &QAction::triggered, this, &MainWindow::runEntityEditorDialog);

    // Tile inspector pixel tools and charset slot actions.
    _actionPixelFillMode = new QAction(tr("Flood Fill"), this);
    _actionPixelFillMode->setCheckable(true);
    _actionPixelFillMode->setToolTip(tr("4-connected pixel flood fill in Tile Inspector"));
    connect(_actionPixelFillMode, &QAction::toggled, this, [this](bool checked) {
        BigCharWidget* const editor = getBigcharWidget();
        if (editor == nullptr) {
            return;
        }
        if (checked) {
            editor->setEditMode(BigCharWidget::PIXEL_FILL_MODE);
        } else if (editor->editMode() == BigCharWidget::PIXEL_FILL_MODE) {
            editor->setEditMode(BigCharWidget::PIXEL_PAINT_MODE);
        }
        syncEditModeAction(getState());
    });

    _actionBrushSize2 = new QAction(tr("2x2 Brush"), this);
    _actionBrushSize2->setCheckable(true);
    _actionBrushSize2->setToolTip(tr("Toggle 2x2 pixel brush in Tile Inspector"));
    connect(_actionBrushSize2, &QAction::toggled, this, [this](bool checked) {
        if (BigCharWidget* const editor = getBigcharWidget()) {
            editor->setBrushSize(checked ? 2 : 1);
        }
    });

    _ui->menuTile->addSeparator();
    _actionReflectH = _ui->menuTile->addAction(tr("Reflect Horizontally"));
    connect(_actionReflectH, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            state->tileReflectHorizontally(state->getTileIndex());
        }
    });
    _actionReflectV = _ui->menuTile->addAction(tr("Reflect Vertically"));
    connect(_actionReflectV, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            state->tileReflectVertically(state->getTileIndex());
        }
    });
    _actionSwapPens = _ui->menuTile->addAction(tr("Swap Pens..."));
    connect(_actionSwapPens, &QAction::triggered, this, &MainWindow::runSwapPensDialog);
    _ui->menuTile->addSeparator();
    _actionInsertCharSlot = _ui->menuTile->addAction(tr("Insert Char Slot"));
    connect(_actionInsertCharSlot, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            state->charInsertAt(state->getCharIndex());
        }
    });
    _actionDeleteCharSlot = _ui->menuTile->addAction(tr("Delete Char Slot"));
    connect(_actionDeleteCharSlot, &QAction::triggered, this, [this]() {
        if (State* const state = getState()) {
            state->charDeleteAt(state->getCharIndex());
        }
    });

    _ui->menuTile->addSeparator();
    _menuCharsetBanks = new QMenu(tr("Charset Banks"), _ui->menuTile);
    _menuCharsetBanks->setObjectName(QStringLiteral("menuCharsetBanks"));
    _menuCharsetBanks->setToolTipsVisible(true);
    _actionManageCharsetBanks = _menuCharsetBanks->addAction(tr("Manage Charset Banks..."));
    _actionManageCharsetBanks->setObjectName(QStringLiteral("actionManageCharsetBanks"));
    connect(_actionManageCharsetBanks, &QAction::triggered, this, &MainWindow::runCharsetBanksDialog);
    _menuCharsetBanks->addSeparator();
    _actionDuplicateCharsetBank = _menuCharsetBanks->addAction(tr("Duplicate Current Bank"));
    _actionDuplicateCharsetBank->setObjectName(QStringLiteral("actionDuplicateCharsetBank"));
    connect(_actionDuplicateCharsetBank, &QAction::triggered, this, &MainWindow::duplicateCurrentBankForContext);
    _actionNewBlankCharsetBank = _menuCharsetBanks->addAction(tr("New Blank Bank"));
    _actionNewBlankCharsetBank->setObjectName(QStringLiteral("actionNewBlankCharsetBank"));
    connect(_actionNewBlankCharsetBank, &QAction::triggered, this, &MainWindow::createBlankBankForContext);
    _actionImportCharsetBank = _menuCharsetBanks->addAction(tr("Import Charset as Bank..."));
    _actionImportCharsetBank->setObjectName(QStringLiteral("actionImportCharsetBank"));
    connect(_actionImportCharsetBank, &QAction::triggered, this, &MainWindow::importCharsetAsBankForContext);
    _ui->menuTile->addMenu(_menuCharsetBanks);

    // Colors -> Palette: Luminance order + Custom VICE .vpl import.
    _ui->menuPalette->addSeparator();
    _actionPaletteLuminanceOrder = _ui->menuPalette->addAction(tr("Sort by Luminance (Ramp)"));
    _actionPaletteLuminanceOrder->setCheckable(true);
    _actionPaletteLuminanceOrder->setToolTip(
        tr("Display C64 colors in perceptual dark-to-bright luminance ramp order"));
    connect(_actionPaletteLuminanceOrder, &QAction::toggled, this, [this](bool checked) {
        _ui->paletteWidget->setLuminanceOrder(checked);
        Preferences::getInstance().setPaletteLuminanceOrder(checked);
    });
    _actionLoadVplPalette = _ui->menuPalette->addAction(tr("Load Custom VICE Palette (.vpl)..."));
    connect(_actionLoadVplPalette, &QAction::triggered, this, &MainWindow::runLoadVplPaletteDialog);

    // Tools -> External Build / Run Commands (F5).
    _ui->menuTools->addSeparator();
    _actionRunExternalCommand = _ui->menuTools->addAction(tr("Run External Command"));
    _actionRunExternalCommand->setShortcut(QKeySequence(Qt::Key_F5));
    _actionRunExternalCommand->setToolTip(
        tr("Save/export and execute configured external assembler or emulator command (F5)"));
    connect(_actionRunExternalCommand, &QAction::triggered, this, &MainWindow::runExternalCommand);
    _actionConfigureExternalCommand = _ui->menuTools->addAction(tr("External Command Settings..."));
    _actionConfigureExternalCommand->setObjectName(QStringLiteral("actionExternalCommandSettings"));
    // Keep this action in Tools on macOS; Qt's TextHeuristicRole otherwise
    // treats "Settings"/"Configure" as PreferencesRole and hijacks Cmd+,.
    _actionConfigureExternalCommand->setMenuRole(QAction::NoRole);
    connect(
        _actionConfigureExternalCommand,
        &QAction::triggered,
        this,
        &MainWindow::runConfigureExternalCommandDialog);

    // Tier 3: Tile/Charset Animations, Hardware Profiles, and Key Maps.
    _ui->menuMap->addSeparator();
    _actionEditAnimations = _ui->menuMap->addAction(tr("Edit Animations..."));
    connect(_actionEditAnimations, &QAction::triggered, this, &MainWindow::runAnimationEditorDialog);
    _actionPlayAnimations = _ui->menuMap->addAction(tr("Play Animations"));
    _actionPlayAnimations->setCheckable(true);
    _actionPlayAnimations->setToolTip(tr("Play/pause tile frame-sequence and charset pixel-cycling animations (P)"));
    connect(_actionPlayAnimations, &QAction::toggled, this, [this](bool playing) {
        _ui->mapWidget->setAnimationPlaying(playing);
    });
    _actionKeyMapEditor = _ui->menuMap->addAction(tr("Text Mode Key Map..."));
    connect(_actionKeyMapEditor, &QAction::triggered, this, &MainWindow::runKeyMapEditorDialog);

    _ui->menuTools->addSeparator();
    _actionHardwareProfile = _ui->menuTools->addAction(tr("Target Hardware Profile..."));
    _actionHardwareProfile->setToolTip(tr("Select target 8-bit hardware profile (C64, Atari 8-bit, TED, VDC, ZX Spectrum)"));
    connect(_actionHardwareProfile, &QAction::triggered, this, &MainWindow::runHardwareProfileDialog);

    applySymbolicIcons();

    connect(_ui->actionImportImage, &QAction::triggered, this, [this]() {
        runImportImageDialog(QString());
    });
    connect(_ui->actionImportTTFFont, &QAction::triggered, this, [this]() {
        runImportFontDialog(QString());
    });
}

void MainWindow::createDefaults()
{
    applyLayoutPreset(kLayoutPresetMapEditing);
}

void MainWindow::createUndoView()
{
    auto* undo_dock = new QDockWidget(tr("Undo List"), this);
    undo_dock->setObjectName(QStringLiteral("undoDock"));

    State* const state = getState();
    if (state != nullptr) {
        _undoView = new QUndoView(state->getUndoStack(), undo_dock);
    } else {
        _undoView = new QUndoView(undo_dock);
    }

    _undoView->setObjectName(QStringLiteral("undoView"));

    undo_dock->setWidget(_undoView);
    undo_dock->setFloating(true);
    undo_dock->hide();

    _ui->menuView->insertAction(_ui->actionReset_Layout, undo_dock->toggleViewAction());
    _ui->menuView->insertSeparator(_ui->actionReset_Layout);
}

void MainWindow::wireActiveDocumentRelay()
{
    ActiveDocumentRelay* const relay = _activeRelay.get();

    connect(
        relay,
        &ActiveDocumentRelay::activeStateChanged,
        ServerPreview::getInstance(),
        &ServerPreview::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, _ui->charsetWidget, &CharsetWidget::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, _ui->tilesetWidget, &TilesetWidget::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, _ui->tileEditorWidget, &BigCharWidget::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, _ui->mapWidget, &MapWidget::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, _ui->paletteWidget, &PaletteWidget::setActiveState);
    const std::array<ColorRectWidget*, 5> color_rects = {
        _ui->colorRectWidget_0,
        _ui->colorRectWidget_1,
        _ui->colorRectWidget_2,
        _ui->colorRectWidget_3,
        _ui->colorRectWidget_4,
    };
    for (ColorRectWidget* const color_rect : color_rects) {
        connect(relay, &ActiveDocumentRelay::activeStateChanged, color_rect, &ColorRectWidget::setActiveState);
    }
    connect(relay, &ActiveDocumentRelay::activeStateChanged, this, &MainWindow::onActiveStateChanged);

    connect(relay, &ActiveDocumentRelay::fileLoaded, this, &MainWindow::refresh);
    connect(relay, &ActiveDocumentRelay::fileLoaded, _ui->tilesetWidget, &TilesetWidget::onFileLoaded);
    connect(relay, &ActiveDocumentRelay::fileLoaded, _ui->tileEditorWidget, &BigCharWidget::onFileLoaded);
    connect(relay, &ActiveDocumentRelay::fileLoaded, _ui->charsetWidget, &CharsetWidget::onCharsetUpdated);
    connect(relay, &ActiveDocumentRelay::fileLoaded, _ui->mapWidget, &MapWidget::onFileLoaded);

    connect(relay, &ActiveDocumentRelay::tilePropertiesUpdated, this, &MainWindow::onTilePropertiesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::tilePropertiesUpdated,
        _ui->tilesetWidget,
        &TilesetWidget::onTilePropertiesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::tilePropertiesUpdated,
        _ui->tileEditorWidget,
        &BigCharWidget::onTilePropertiesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::tilePropertiesUpdated,
        _ui->mapWidget,
        &MapWidget::onTilePropertiesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::tilePropertiesUpdated,
        _ui->charsetWidget,
        &CharsetWidget::onTilePropertiesUpdated);
    connect(relay, &ActiveDocumentRelay::tileCompositionUpdated, this, &MainWindow::onTileCompositionUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::charMaterialUpdated,
        _ui->mapWidget,
        &MapWidget::onCharMaterialUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::charMaterialUpdated,
        _ui->charsetWidget,
        &CharsetWidget::onCharMaterialUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::charMaterialUpdated,
        _ui->tilesetWidget,
        &TilesetWidget::onCharMaterialUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::materialPaletteUpdated,
        _ui->mapWidget,
        &MapWidget::onMaterialPaletteUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::materialPaletteUpdated,
        _ui->charsetWidget,
        &CharsetWidget::onMaterialPaletteUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::materialPaletteUpdated,
        _ui->tilesetWidget,
        &TilesetWidget::onMaterialPaletteUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::materialPaletteUpdated,
        this,
        [this]() { rebuildCharsetMaterialPaletteCombo(getState()); });
    connect(
        relay,
        &ActiveDocumentRelay::terrainSetsUpdated,
        this,
        [this]() { syncTerrainSelector(getState()); });
    connect(
        relay,
        &ActiveDocumentRelay::roomGridUpdated,
        _ui->mapWidget,
        &MapWidget::onRoomGridUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::roomGridUpdated,
        this,
        &MainWindow::onActiveRoomContextChanged);
    connect(
        relay,
        &ActiveDocumentRelay::roomColorOverridesUpdated,
        _ui->mapWidget,
        &MapWidget::onRoomColorOverridesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::roomColorOverridesUpdated,
        this,
        [this](int) { onActiveRoomContextChanged(); });
    connect(
        relay,
        &ActiveDocumentRelay::activeRoomChanged,
        this,
        [this](int) { onActiveRoomContextChanged(); });
    connect(
        relay,
        &ActiveDocumentRelay::charsetBanksUpdated,
        _ui->mapWidget,
        &MapWidget::onCharsetBanksUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::charsetBanksUpdated,
        this,
        &MainWindow::onCharsetBanksChanged);
    connect(
        relay,
        &ActiveDocumentRelay::activeBankChanged,
        _ui->mapWidget,
        &MapWidget::onActiveBankChanged);
    connect(
        relay,
        &ActiveDocumentRelay::activeBankChanged,
        this,
        [this](int) { onCharsetBanksChanged(); });
    connect(
        relay,
        &ActiveDocumentRelay::mapBankUpdated,
        _ui->mapWidget,
        &MapWidget::onCharsetBanksUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::mapBankUpdated,
        this,
        [this](int) { onCharsetBanksChanged(); });
    connect(
        relay,
        &ActiveDocumentRelay::roomBankOverridesUpdated,
        _ui->mapWidget,
        &MapWidget::onCharsetBanksUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::roomBankOverridesUpdated,
        this,
        [this](int) { onCharsetBanksChanged(); });
    connect(
        relay,
        &ActiveDocumentRelay::entityLayerUpdated,
        _ui->mapWidget,
        &MapWidget::onEntityLayerUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::entityLayerUpdated,
        this,
        [this]() { syncEntityTypeSelector(getState()); });
    connect(
        _ui->tilesetWidget,
        &TilesetWidget::stampSelected,
        _ui->mapWidget,
        &MapWidget::setActiveStamp);
    connect(
        relay,
        &ActiveDocumentRelay::tileCompositionUpdated,
        _ui->charsetWidget,
        &CharsetWidget::onTileCompositionUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::tileCompositionUpdated,
        _ui->tilesetWidget,
        &TilesetWidget::onTileCompositionUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::tileCompositionUpdated,
        _ui->tileEditorWidget,
        &BigCharWidget::onTileCompositionUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::tileCompositionUpdated,
        _ui->mapWidget,
        &MapWidget::onTileCompositionUpdated);

    connect(relay, &ActiveDocumentRelay::mapSizeUpdated, _ui->mapWidget, &MapWidget::onMapSizeUpdated);
    connect(relay, &ActiveDocumentRelay::mapSizeUpdated, this, &MainWindow::onMapSizeUpdated);
    connect(relay, &ActiveDocumentRelay::mapIndexUpdated, _ui->mapWidget, &MapWidget::onMapIndexUpdated);
    connect(relay, &ActiveDocumentRelay::mapIndexUpdated, this, &MainWindow::onMapIndexUpdated);
    connect(relay, &ActiveDocumentRelay::mapNamesUpdated, this, &MainWindow::syncMapTabs);
    connect(relay, &ActiveDocumentRelay::mapContentUpdated, _ui->mapWidget, &MapWidget::onMapContentUpdated);

    connect(relay, &ActiveDocumentRelay::bytesUpdated, _ui->charsetWidget, &CharsetWidget::onBytesUpdated);
    connect(relay, &ActiveDocumentRelay::bytesUpdated, _ui->tilesetWidget, &TilesetWidget::onBytesUpdated);
    connect(relay, &ActiveDocumentRelay::bytesUpdated, _ui->tileEditorWidget, &BigCharWidget::onBytesUpdated);
    connect(relay, &ActiveDocumentRelay::bytesUpdated, _ui->mapWidget, &MapWidget::onBytesUpdated);

    connect(relay, &ActiveDocumentRelay::tileUpdated, _ui->charsetWidget, &CharsetWidget::onTileUpdated);
    connect(relay, &ActiveDocumentRelay::tileUpdated, _ui->tilesetWidget, &TilesetWidget::onTileUpdated);
    connect(relay, &ActiveDocumentRelay::tileUpdated, _ui->tileEditorWidget, &BigCharWidget::onTileUpdated);
    connect(relay, &ActiveDocumentRelay::tileUpdated, _ui->mapWidget, &MapWidget::onTileUpdated);

    connect(relay, &ActiveDocumentRelay::charsetUpdated, _ui->charsetWidget, &CharsetWidget::onCharsetUpdated);
    connect(relay, &ActiveDocumentRelay::charsetUpdated, _ui->tilesetWidget, &TilesetWidget::onCharsetUpdated);
    connect(relay, &ActiveDocumentRelay::charsetUpdated, _ui->tileEditorWidget, &BigCharWidget::onCharsetUpdated);
    connect(relay, &ActiveDocumentRelay::charsetUpdated, _ui->mapWidget, &MapWidget::onCharsetUpdated);
    connect(relay, &ActiveDocumentRelay::charsetUpdated, this, [this]() {
        syncCharsetMetadataControls(getState());
    });

    connect(relay, &ActiveDocumentRelay::charIndexUpdated, this, &MainWindow::onCharIndexUpdated);
    connect(relay, &ActiveDocumentRelay::charIndexUpdated, _ui->charsetWidget, &CharsetWidget::onCharIndexUpdated);

    connect(relay, &ActiveDocumentRelay::tileIndexUpdated, _ui->tilesetWidget, &TilesetWidget::onTileIndexUpdated);
    connect(relay, &ActiveDocumentRelay::tileIndexUpdated, _ui->tileEditorWidget, &BigCharWidget::onTileIndexUpdated);
    connect(relay, &ActiveDocumentRelay::tileIndexUpdated, _ui->mapWidget, &MapWidget::onTileIndexUpdated);
    connect(relay, &ActiveDocumentRelay::tileIndexUpdated, this, &MainWindow::onTileIndexUpdated);

    connect(relay, &ActiveDocumentRelay::colorPropertiesUpdated, this, &MainWindow::onColorPropertiesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::colorPropertiesUpdated,
        _ui->charsetWidget,
        &CharsetWidget::onColorPropertiesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::colorPropertiesUpdated,
        _ui->tilesetWidget,
        &TilesetWidget::onColorPropertiesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::colorPropertiesUpdated,
        _ui->tileEditorWidget,
        &BigCharWidget::onColorPropertiesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::colorPropertiesUpdated,
        _ui->mapWidget,
        &MapWidget::onColorPropertiesUpdated);
    connect(relay, &ActiveDocumentRelay::colorPropertiesUpdated, this, &MainWindow::repaintColorDock);

    connect(
        relay,
        &ActiveDocumentRelay::tileColorUpdated,
        _ui->tilesetWidget,
        &TilesetWidget::onTileColorUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::tileColorUpdated,
        _ui->mapWidget,
        &MapWidget::onTileColorUpdated);

    connect(relay, &ActiveDocumentRelay::charColorUpdated, this, &MainWindow::onCharColorUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::charColorUpdated,
        _ui->charsetWidget,
        &CharsetWidget::onCharColorUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::charColorUpdated,
        _ui->tilesetWidget,
        &TilesetWidget::onCharColorUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::charColorUpdated,
        _ui->tileEditorWidget,
        &BigCharWidget::onCharColorUpdated);
    connect(relay, &ActiveDocumentRelay::charColorUpdated, _ui->mapWidget, &MapWidget::onCharColorUpdated);

    connect(relay, &ActiveDocumentRelay::charMaterialUpdated, this, &MainWindow::onCharMaterialUpdated);
    connect(relay, &ActiveDocumentRelay::tileTagUpdated, this, &MainWindow::onTileTagUpdated);
    connect(relay, &ActiveDocumentRelay::tileNameUpdated, this, &MainWindow::onTileNameUpdated);
    connect(relay, &ActiveDocumentRelay::animationsUpdated, _ui->mapWidget, &MapWidget::onAnimationsUpdated);

    connect(relay, &ActiveDocumentRelay::selectedPenChanged, this, &MainWindow::onColorPropertiesUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::selectedPenChanged,
        _ui->paletteWidget,
        qOverload<>(&QWidget::update));

    connect(
        relay,
        &ActiveDocumentRelay::characterModeChanged,
        _ui->charsetWidget,
        &CharsetWidget::onCharacterModeChanged);
    connect(
        relay,
        &ActiveDocumentRelay::characterModeChanged,
        _ui->tilesetWidget,
        &TilesetWidget::onCharacterModeChanged);
    connect(
        relay,
        &ActiveDocumentRelay::characterModeChanged,
        _ui->tileEditorWidget,
        &BigCharWidget::onCharacterModeChanged);
    connect(
        relay,
        &ActiveDocumentRelay::characterModeChanged,
        _ui->mapWidget,
        &MapWidget::onCharacterModeChanged);
    connect(
        relay,
        &ActiveDocumentRelay::characterModeChanged,
        _ui->paletteWidget,
        qOverload<>(&QWidget::update));
    connect(
        relay,
        &ActiveDocumentRelay::characterModeChanged,
        this,
        &MainWindow::onCharacterModeChanged);

    connect(
        relay,
        &ActiveDocumentRelay::multicolorModeToggled,
        _ui->charsetWidget,
        &CharsetWidget::onMulticolorModeToggled);
    connect(
        relay,
        &ActiveDocumentRelay::multicolorModeToggled,
        _ui->tilesetWidget,
        &TilesetWidget::onMulticolorModeToggled);
    connect(
        relay,
        &ActiveDocumentRelay::multicolorModeToggled,
        _ui->tileEditorWidget,
        &BigCharWidget::onMulticolorModeToggled);
    connect(relay, &ActiveDocumentRelay::multicolorModeToggled, _ui->mapWidget, &MapWidget::onMulticolorModeToggled);
    connect(relay, &ActiveDocumentRelay::multicolorModeToggled, this, &MainWindow::onMulticolorModeToggled);

    connect(relay, &ActiveDocumentRelay::contentsChanged, this, &MainWindow::documentWasModified);
    connect(relay, &ActiveDocumentRelay::undoIndexChanged, this, &MainWindow::documentWasModified);
    connect(relay, &ActiveDocumentRelay::undoCleanChanged, this, &MainWindow::documentWasModified);
    connect(relay, &ActiveDocumentRelay::canUndoChanged, this, &MainWindow::documentWasModified);
    connect(relay, &ActiveDocumentRelay::canRedoChanged, this, &MainWindow::documentWasModified);
    connect(relay, &ActiveDocumentRelay::undoTextChanged, this, &MainWindow::documentWasModified);
    connect(relay, &ActiveDocumentRelay::redoTextChanged, this, &MainWindow::documentWasModified);
}

void MainWindow::setupStatusBar()
{
    _labelSelectedColor = new QLabel(tr("Color: Black 0 ($00)"), this);
    statusBar()->addPermanentWidget(_labelSelectedColor);

    _labelCharIdx = new QLabel(tr("Char: 0 ($00)"), this);
    statusBar()->addPermanentWidget(_labelCharIdx);

    _labelTileIdx = new QLabel(tr("Tile: 0 ($00)"), this);
    statusBar()->addPermanentWidget(_labelTileIdx);

    _labelSelection = new QLabel(this);
    _labelSelection->setVisible(false);
    statusBar()->addPermanentWidget(_labelSelection);

    _labelZoom = new QLabel(this);
    statusBar()->addPermanentWidget(_labelZoom);

    if (const State* const state = getState()) {
        onColorPropertiesUpdated(state->getSelectedPen());
    }
}

void MainWindow::setupCharsetDock()
{
    auto* toolbar = new QToolBar(this);
    toolbar->setIconSize(QSize(18, 18));
    _ui->verticalLayout_charset->addWidget(toolbar);

    toolbar->addAction(_ui->actionToggle_CharsetGrid);
    toolbar->addSeparator();

    auto* material_label = new QLabel(tr("Material:"), toolbar);
    toolbar->addWidget(material_label);
    _comboBoxCharMaterial = new QComboBox(toolbar);
    _comboBoxCharMaterial->setMinimumWidth(115);
    _comboBoxCharMaterial->setMaximumWidth(160);
    _comboBoxCharMaterial->setFocusPolicy(Qt::NoFocus);
    _comboBoxCharMaterial->setToolTip(tr("Character material / collision ID (0–15) — toggle Material Vision (M) to visualize"));
    material_label->setBuddy(_comboBoxCharMaterial);
    toolbar->addWidget(_comboBoxCharMaterial);
    connect(
        _comboBoxCharMaterial,
        qOverload<int>(&QComboBox::currentIndexChanged),
        this,
        &MainWindow::onCharMaterialSpinBoxChanged);

    auto* edit_materials_button = new QToolButton(toolbar);
    edit_materials_button->setText(QStringLiteral("..."));
    edit_materials_button->setToolTip(tr("Edit Material Names & Colors (0–15)"));
    edit_materials_button->setAutoRaise(true);
    toolbar->addWidget(edit_materials_button);
    connect(edit_materials_button, &QToolButton::clicked, this, &MainWindow::runMaterialPaletteDialog);

    AddExpandingToolbarSpacer(toolbar, toolbar);

    new ScrollAreaZoomController(_ui->charsetWidget, _ui->charsetWidget);
    CreateZoomButton(this, _ui->charsetWidget, toolbar);
    connect(_ui->charsetWidget, &CharsetWidget::zoomChanged, this, &MainWindow::updateZoomStatus);

    // Progressive-disclosure Charset Bank bar (hidden when bankCount() <= 1).
    _charsetBankBar = new QWidget(_ui->dockWidgetContents_charset);
    _charsetBankBar->setObjectName(QStringLiteral("charsetBankBar"));
    auto* const charset_bank_layout = new QHBoxLayout(_charsetBankBar);
    charset_bank_layout->setContentsMargins(4, 2, 4, 2);
    charset_bank_layout->setSpacing(4);
    _labelCharsetBank = new QLabel(tr("Bank:"), _charsetBankBar);
    _labelCharsetBank->setObjectName(QStringLiteral("labelCharsetBank"));
    _comboBoxCharsetBank = new QComboBox(_charsetBankBar);
    _comboBoxCharsetBank->setObjectName(QStringLiteral("comboBoxCharsetBank"));
    _comboBoxCharsetBank->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    _comboBoxCharsetBank->setFocusPolicy(Qt::NoFocus);
    _comboBoxCharsetBank->setToolTip(
        tr("Assign a Charset/Tileset bank to the active Room (or Map). Undoable with Ctrl+Z."));
    _btnAddCharsetBank = new QToolButton(_charsetBankBar);
    _btnAddCharsetBank->setObjectName(QStringLiteral("btnAddCharsetBank"));
    _btnAddCharsetBank->setText(QStringLiteral("+"));
    _btnAddCharsetBank->setAutoRaise(true);
    _btnAddCharsetBank->setToolTip(tr("Duplicate current bank for this Room/Map"));
    _btnManageCharsetBanks = new QToolButton(_charsetBankBar);
    _btnManageCharsetBanks->setObjectName(QStringLiteral("btnManageCharsetBanks"));
    _btnManageCharsetBanks->setText(QStringLiteral("..."));
    _btnManageCharsetBanks->setAutoRaise(true);
    _btnManageCharsetBanks->setToolTip(tr("Manage Charset / Tileset Banks..."));
    charset_bank_layout->addWidget(_labelCharsetBank);
    charset_bank_layout->addWidget(_comboBoxCharsetBank, 1);
    charset_bank_layout->addWidget(_btnAddCharsetBank);
    charset_bank_layout->addWidget(_btnManageCharsetBanks);
    _charsetBankBar->setVisible(false);
    _ui->verticalLayout_charset->addWidget(_charsetBankBar);

    connect(
        _comboBoxCharsetBank,
        QOverload<int>::of(&QComboBox::currentIndexChanged),
        this,
        [this](int combo_index) {
            if (_comboBoxCharsetBank == nullptr || combo_index < 0) {
                return;
            }
            assignBankFromDockSelector(_comboBoxCharsetBank->itemData(combo_index).toInt());
        });
    connect(_btnAddCharsetBank, &QToolButton::clicked, this, &MainWindow::duplicateCurrentBankForContext);
    connect(_btnManageCharsetBanks, &QToolButton::clicked, this, &MainWindow::runCharsetBanksDialog);
}

void MainWindow::setupTilesetDock()
{
    auto* toolbar = new QToolBar(this);
    toolbar->setIconSize(QSize(18, 18));
    _ui->verticalLayout_tileset->addWidget(toolbar);

    toolbar->addAction(_ui->actionToggle_TilesetGrid);
    if (_actionEditTerrainSets != nullptr) {
        toolbar->addAction(_actionEditTerrainSets);
    }
    toolbar->addSeparator();

    // The tile index spin box lives in the Tileset toolbar (it used to own a
    // dedicated "Tile Index" dock that held nothing else).
    auto* tile_index_label = new QLabel(tr("Tile"), toolbar);
    toolbar->addWidget(tile_index_label);
    _spinBoxTileIndex = new QSpinBox(toolbar);
    // `refresh()` re-applies `State::maxTiles() - 1` once a document is active.
    _spinBoxTileIndex->setMaximum(255);
    tile_index_label->setBuddy(_spinBoxTileIndex);
    toolbar->addWidget(_spinBoxTileIndex);
    connect(_spinBoxTileIndex, &QSpinBox::valueChanged, this, &MainWindow::onSpinBoxValueChanged);

    AddExpandingToolbarSpacer(toolbar, toolbar);

    new ScrollAreaZoomController(_ui->tilesetWidget, _ui->tilesetWidget);
    CreateZoomButton(this, _ui->tilesetWidget, toolbar);
    connect(_ui->tilesetWidget, &TilesetWidget::zoomChanged, this, &MainWindow::updateZoomStatus);

    // Compact metadata row below the toolbar so Name and Tag stay visible in narrow docks.
    auto* metadata_row = new QWidget(_ui->dockWidgetContents_tileset);
    auto* metadata_layout = new QHBoxLayout(metadata_row);
    metadata_layout->setContentsMargins(4, 2, 4, 2);
    metadata_layout->setSpacing(4);

    auto* name_label = new QLabel(tr("Name:"), metadata_row);
    _lineEditTileName = new QLineEdit(metadata_row);
    _lineEditTileName->setMaxLength(State::kMaxTileNameLength);
    _lineEditTileName->setPlaceholderText(tr("Tile name"));
    _lineEditTileName->setClearButtonEnabled(true);
    _lineEditTileName->setToolTip(tr("Tile name (up to 32 ASCII characters)"));
    name_label->setBuddy(_lineEditTileName);

    auto* tag_label = new QLabel(tr("Tag:"), metadata_row);
    _spinBoxTileTag = new QSpinBox(metadata_row);
    _spinBoxTileTag->setRange(0, 255);
    _spinBoxTileTag->setKeyboardTracking(false);
    _spinBoxTileTag->setToolTip(tr("Tile tag byte (0–255)"));
    tag_label->setBuddy(_spinBoxTileTag);

    metadata_layout->addWidget(name_label);
    metadata_layout->addWidget(_lineEditTileName, 1);
    metadata_layout->addWidget(tag_label);
    metadata_layout->addWidget(_spinBoxTileTag);
    _ui->verticalLayout_tileset->addWidget(metadata_row);

    // Progressive-disclosure Tileset Bank bar (hidden when bankCount() <= 1).
    _tilesetBankBar = new QWidget(_ui->dockWidgetContents_tileset);
    _tilesetBankBar->setObjectName(QStringLiteral("tilesetBankBar"));
    auto* const tileset_bank_layout = new QHBoxLayout(_tilesetBankBar);
    tileset_bank_layout->setContentsMargins(4, 2, 4, 2);
    tileset_bank_layout->setSpacing(4);
    _labelTilesetBank = new QLabel(tr("Bank:"), _tilesetBankBar);
    _labelTilesetBank->setObjectName(QStringLiteral("labelTilesetBank"));
    _comboBoxTilesetBank = new QComboBox(_tilesetBankBar);
    _comboBoxTilesetBank->setObjectName(QStringLiteral("comboBoxTilesetBank"));
    _comboBoxTilesetBank->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    _comboBoxTilesetBank->setFocusPolicy(Qt::NoFocus);
    _comboBoxTilesetBank->setToolTip(
        tr("Assign a Charset/Tileset bank to the active Room (or Map). Undoable with Ctrl+Z."));
    _btnAddTilesetBank = new QToolButton(_tilesetBankBar);
    _btnAddTilesetBank->setObjectName(QStringLiteral("btnAddTilesetBank"));
    _btnAddTilesetBank->setText(QStringLiteral("+"));
    _btnAddTilesetBank->setAutoRaise(true);
    _btnAddTilesetBank->setToolTip(tr("Duplicate current bank for this Room/Map"));
    _btnManageTilesetBanks = new QToolButton(_tilesetBankBar);
    _btnManageTilesetBanks->setObjectName(QStringLiteral("btnManageTilesetBanks"));
    _btnManageTilesetBanks->setText(QStringLiteral("..."));
    _btnManageTilesetBanks->setAutoRaise(true);
    _btnManageTilesetBanks->setToolTip(tr("Manage Charset / Tileset Banks..."));
    tileset_bank_layout->addWidget(_labelTilesetBank);
    tileset_bank_layout->addWidget(_comboBoxTilesetBank, 1);
    tileset_bank_layout->addWidget(_btnAddTilesetBank);
    tileset_bank_layout->addWidget(_btnManageTilesetBanks);
    _tilesetBankBar->setVisible(false);
    _ui->verticalLayout_tileset->addWidget(_tilesetBankBar);

    connect(
        _comboBoxTilesetBank,
        QOverload<int>::of(&QComboBox::currentIndexChanged),
        this,
        [this](int combo_index) {
            if (_comboBoxTilesetBank == nullptr || combo_index < 0) {
                return;
            }
            assignBankFromDockSelector(_comboBoxTilesetBank->itemData(combo_index).toInt());
        });
    connect(_btnAddTilesetBank, &QToolButton::clicked, this, &MainWindow::duplicateCurrentBankForContext);
    connect(_btnManageTilesetBanks, &QToolButton::clicked, this, &MainWindow::runCharsetBanksDialog);

    connect(_lineEditTileName, &QLineEdit::editingFinished, this, &MainWindow::onTileNameEditingFinished);
    connect(_spinBoxTileTag, &QSpinBox::valueChanged, this, &MainWindow::onTileTagSpinBoxChanged);
}

void MainWindow::rebuildCharsetMaterialPaletteCombo(const State* state)
{
    if (_comboBoxCharMaterial == nullptr) {
        return;
    }

    const QSignalBlocker blocker(_comboBoxCharMaterial);
    _comboBoxCharMaterial->clear();
    if (state == nullptr) {
        _comboBoxCharMaterial->addItem(tr("0: (None)"), 0);
        _comboBoxCharMaterial->setCurrentIndex(0);
        _comboBoxCharMaterial->setEnabled(false);
        return;
    }

    const vchar64::MaterialPalette& material_palette = state->materialPalette();
    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        const QColor swatch_color = material_palette.colorForId(id);
        QPixmap swatch(12, 12);
        if (swatch_color.alpha() == 0) {
            swatch.fill(Qt::transparent);
            QPainter painter(&swatch);
            painter.setPen(QColor(130, 130, 130));
            painter.drawRect(0, 0, 11, 11);
        } else {
            swatch.fill(swatch_color);
        }
        const QString name = material_palette.nameForId(id);
        const QString label = name.isEmpty()
            ? ((id == 0) ? tr("0: (Air)") : QStringLiteral("%1").arg(id))
            : QStringLiteral("%1: %2").arg(id).arg(name);
        _comboBoxCharMaterial->addItem(QIcon(swatch), label, id);
    }

    _comboBoxCharMaterial->setEnabled(true);
    syncCharsetMetadataControls(state);
}

void MainWindow::syncCharsetMetadataControls(const State* state)
{
    if (_comboBoxCharMaterial == nullptr) {
        return;
    }

    if (state == nullptr) {
        rebuildCharsetMaterialPaletteCombo(nullptr);
        return;
    }
    if (_comboBoxCharMaterial->count() != vchar64::MaterialPalette::kMaterialCount) {
        rebuildCharsetMaterialPaletteCombo(state);
        return;
    }

    const QSignalBlocker blocker(_comboBoxCharMaterial);
    _comboBoxCharMaterial->setEnabled(true);
    const vchar64::MaterialPalette& material_palette = state->materialPalette();
    const uint8_t material_id = state->getCharMaterial(state->getCharIndex());
    _comboBoxCharMaterial->setCurrentIndex(static_cast<int>(material_id & 0x0FU));
    const QString material_name = material_palette.nameForId(material_id);
    _comboBoxCharMaterial->setToolTip(
        material_name.isEmpty()
            ? tr("Character material / collision ID (0–15) — press M for Material Vision")
            : tr("Character material: %1 (%2) — press M for Material Vision")
                  .arg(static_cast<int>(material_id))
                  .arg(material_name));
}

void MainWindow::syncTilesetMetadataControls(const State* state)
{
    if (_lineEditTileName == nullptr || _spinBoxTileTag == nullptr) {
        return;
    }

    const QSignalBlocker name_blocker(_lineEditTileName);
    const QSignalBlocker tag_blocker(_spinBoxTileTag);
    if (state == nullptr) {
        _lineEditTileName->clear();
        _lineEditTileName->setEnabled(false);
        _spinBoxTileTag->setValue(0);
        _spinBoxTileTag->setEnabled(false);
        return;
    }

    const int tile_index = state->getTileIndex();
    _lineEditTileName->setEnabled(true);
    _lineEditTileName->setText(state->getTileName(tile_index));
    _spinBoxTileTag->setEnabled(true);
    _spinBoxTileTag->setValue(static_cast<int>(state->getTileTag(tile_index)));
}

void MainWindow::syncTerrainSelector(const State* state)
{
    if (_comboBoxTerrain == nullptr) {
        return;
    }

    const QSignalBlocker blocker(_comboBoxTerrain);
    _comboBoxTerrain->clear();
    if (state == nullptr || !state->hasTerrainSets()) {
        _comboBoxTerrain->addItem(tr("(No Terrains)"));
        _comboBoxTerrain->setEnabled(false);
        _ui->mapWidget->setActiveTerrain(-1, 0U);
        return;
    }

    const std::vector<vchar64::TerrainSet>& sets = state->terrainSets();
    const int active_bank = state->activeBankIndex();
    const bool filter_by_bank = (state->bankCount() > 1);
    int restore_index = -1;
    const int current_set_index = _ui->mapWidget->activeTerrainSetIndex();
    const uint8_t current_terrain_id = _ui->mapWidget->activeTerrainId();

    for (size_t set_index = 0U; set_index < sets.size(); ++set_index) {
        const vchar64::TerrainSet& set = sets[set_index];
        if (filter_by_bank && set.bankIndex != active_bank) {
            continue;
        }
        for (size_t terrain_index = 0U; terrain_index < set.terrains.size(); ++terrain_index) {
            const uint8_t terrain_id = static_cast<uint8_t>(terrain_index + 1U);
            const QString label = QStringLiteral("%1: %2").arg(set.name, set.terrains[terrain_index].name);
            const int packed_terrain = (static_cast<int>(set_index) << 8) | static_cast<int>(terrain_id);
            _comboBoxTerrain->addItem(label, packed_terrain);
            if (static_cast<int>(set_index) == current_set_index && terrain_id == current_terrain_id) {
                restore_index = _comboBoxTerrain->count() - 1;
            }
        }
    }

    if (_comboBoxTerrain->count() == 0) {
        _comboBoxTerrain->addItem(tr("(Empty Set)"));
        _comboBoxTerrain->setEnabled(false);
        _ui->mapWidget->setActiveTerrain(-1, 0U);
        return;
    }

    _comboBoxTerrain->setEnabled(true);
    const int selected_index = (restore_index >= 0) ? restore_index : 0;
    _comboBoxTerrain->setCurrentIndex(selected_index);
    const int packed_terrain = _comboBoxTerrain->itemData(selected_index).toInt();
    _ui->mapWidget->setActiveTerrain(packed_terrain >> 8, static_cast<uint8_t>(packed_terrain & 0xFF));
}

void MainWindow::syncEntityTypeSelector(const State* state)
{
    if (_comboBoxEntityType == nullptr) {
        return;
    }

    const QSignalBlocker blocker(_comboBoxEntityType);
    _comboBoxEntityType->clear();
    if (state == nullptr) {
        _comboBoxEntityType->addItem(tr("(No Entities)"));
        _comboBoxEntityType->setEnabled(false);
        return;
    }

    const std::vector<vchar64::EntityType>& types = state->entityTypes();
    const uint8_t current_id = _ui->mapWidget->activeEntityTypeId();
    if (types.empty()) {
        const std::vector<vchar64::EntityType> defaults = vchar64::MakeDefaultEntityTypes();
        int restore_index = 0;
        for (size_t i = 0U; i < defaults.size(); ++i) {
            const vchar64::EntityType& entry = defaults[i];
            _comboBoxEntityType->addItem(
                QStringLiteral("%1: %2").arg(static_cast<int>(entry.typeId)).arg(entry.name),
                static_cast<int>(entry.typeId));
            if (entry.typeId == current_id) {
                restore_index = static_cast<int>(i);
            }
        }
        _comboBoxEntityType->setEnabled(true);
        _comboBoxEntityType->setCurrentIndex(restore_index);
        _ui->mapWidget->setActiveEntityTypeId(
            static_cast<uint8_t>(_comboBoxEntityType->itemData(restore_index).toInt()));
        return;
    }

    int restore_index = 0;
    for (size_t i = 0U; i < types.size(); ++i) {
        const vchar64::EntityType& entry = types[i];
        _comboBoxEntityType->addItem(
            QStringLiteral("%1: %2").arg(static_cast<int>(entry.typeId)).arg(entry.name),
            static_cast<int>(entry.typeId));
        if (entry.typeId == current_id) {
            restore_index = static_cast<int>(i);
        }
    }
    _comboBoxEntityType->setEnabled(true);
    _comboBoxEntityType->setCurrentIndex(restore_index);
    _ui->mapWidget->setActiveEntityTypeId(static_cast<uint8_t>(_comboBoxEntityType->itemData(restore_index).toInt()));
}

void MainWindow::setMaterialVisionEnabled(bool enabled)
{
    if (_actionMaterialVision != nullptr && _actionMaterialVision->isChecked() != enabled) {
        const QSignalBlocker blocker(_actionMaterialVision);
        _actionMaterialVision->setChecked(enabled);
    }
    _ui->mapWidget->enableMaterialVision(enabled);
    _ui->charsetWidget->enableMaterialVision(enabled);
    _ui->tilesetWidget->enableMaterialVision(enabled);
}

void MainWindow::runMaterialPaletteDialog()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    MaterialPaletteDialog dialog(target_state.data(), this);
    if (dialog.exec() == QDialog::Accepted && isLiveSessionState(target_state)) {
        const vchar64::MaterialPalette new_palette = dialog.resultPalette();
        const bool palette_changed = (new_palette != target_state->materialPalette());
        const bool materials_changed = dialog.hasEditedCharMaterials();
        if (palette_changed && materials_changed) {
            QUndoStack* const undo_stack = target_state->getUndoStack();
            undo_stack->beginMacro(tr("Edit Materials"));
            target_state->setMaterialPalette(new_palette);
            target_state->replaceCharMaterials(dialog.resultCharMaterials());
            undo_stack->endMacro();
        } else if (palette_changed) {
            target_state->setMaterialPalette(new_palette);
        } else if (materials_changed) {
            target_state->replaceCharMaterials(dialog.resultCharMaterials());
        }
    }
}

void MainWindow::runTerrainEditorDialog()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    TerrainEditorDialog dialog(*target_state, this);
    if (dialog.exec() == QDialog::Accepted && isLiveSessionState(target_state)) {
        target_state->setTerrainSets(dialog.resultTerrainSets());
        if (target_state.data() == getState()) {
            const int chosen_set = dialog.selectedTerrainSetIndex();
            const uint8_t chosen_terrain = dialog.selectedTerrainId();
            if (chosen_set >= 0 && chosen_terrain > 0U) {
                _ui->mapWidget->setActiveTerrain(chosen_set, chosen_terrain);
            }
            syncTerrainSelector(target_state.data());
            if (dialog.activateTerrainBrushRequested()) {
                setMapMode(MapWidget::TERRAIN_MODE);
            }
        }
    }
}

void MainWindow::runEntityEditorDialog()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    const int target_map_index = target_state->getMapIndex();
    EntityEditorDialog dialog(target_state.data(), this);
    if (dialog.exec() != QDialog::Accepted || !isLiveSessionState(target_state)) {
        return;
    }

    const bool map_index_valid = (target_map_index >= 0 && target_map_index < target_state->getMapCount());
    const bool types_changed = (dialog.entityTypes() != target_state->entityTypes());
    const bool layer_changed = map_index_valid
        && (dialog.editedLayer() != target_state->entityLayer(target_map_index));
    if (!types_changed && !layer_changed) {
        return;
    }

    QUndoStack* const undo_stack = target_state->getUndoStack();
    if (types_changed && layer_changed && undo_stack != nullptr) {
        undo_stack->beginMacro(tr("Edit Entities & Trigger Zones"));
        target_state->setEntityTypes(dialog.entityTypes());
        target_state->setMapEntityLayer(target_map_index, dialog.editedLayer());
        undo_stack->endMacro();
    } else if (types_changed) {
        target_state->setEntityTypes(dialog.entityTypes());
    } else {
        target_state->setMapEntityLayer(target_map_index, dialog.editedLayer());
    }
    if (target_state.data() == getState()) {
        syncEntityTypeSelector(target_state.data());
    }
}

void MainWindow::runAnimationEditorDialog()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    AnimationEditorDialog dialog(target_state.data(), this);
    if (dialog.exec() != QDialog::Accepted || !isLiveSessionState(target_state)) {
        return;
    }
    if (dialog.animationSet() != target_state->animationSet()) {
        target_state->setAnimationSet(dialog.animationSet());
    }
}

void MainWindow::runKeyMapEditorDialog()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    KeyMapEditorDialog dialog(target_state.data(), this);
    if (dialog.exec() != QDialog::Accepted || !isLiveSessionState(target_state)) {
        return;
    }
    if (dialog.keyMapConfig() != target_state->keyMapConfig()) {
        target_state->setKeyMapConfig(dialog.keyMapConfig());
        showMessageOnStatusBar(
            tr("Text Key Map set to %1")
                .arg(QString::fromLatin1(vchar64::KeyMapPresetDisplayName(dialog.keyMapConfig().preset))));
    }
}

void MainWindow::runHardwareProfileDialog()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    HardwareProfileDialog dialog(target_state.data(), this);
    if (dialog.exec() != QDialog::Accepted || !isLiveSessionState(target_state)) {
        return;
    }
    const vchar64::HardwarePlatform chosen = dialog.selectedPlatform();
    if (chosen != target_state->hardwarePlatform()) {
        target_state->setHardwarePlatform(chosen);
    }
    const vchar64::HardwareProfile& profile = vchar64::GetHardwareProfile(chosen);
    if (dialog.applyPaletteRequested()) {
        if (chosen == vchar64::HardwarePlatform::kC64VicII) {
            Palette::clearCustomPalette();
            Preferences::getInstance().setCustomVplPath(QString());
        } else {
            Palette::setCustomPalette(profile.previewPalette16);
        }
        syncPaletteMenuActions();
        _ui->dockWidget_colors->update();
        _ui->tilesetWidget->update();
        _ui->charsetWidget->update();
        _ui->tileEditorWidget->update();
        _ui->mapWidget->update();
    }
    showMessageOnStatusBar(
        tr("Target Hardware Profile: %1 (%2 colors)")
            .arg(QString::fromLatin1(profile.displayName))
            .arg(profile.nativePaletteSize));
}

void MainWindow::runSwapPensDialog()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    const std::vector<int> selected_chars = _ui->charsetWidget->selectedCharIndices();
    SwapPensDialog dialog(*target_state, selected_chars.size() > 1U, this);
    if (dialog.exec() != QDialog::Accepted || !isLiveSessionState(target_state)) {
        return;
    }
    const int pen_a = dialog.penA();
    const int pen_b = dialog.penB();
    if (pen_a == pen_b) {
        return;
    }
    switch (dialog.scope()) {
    case SwapPensDialog::Scope::kActiveTile:
        target_state->tileSwapPens(target_state->getTileIndex(), pen_a, pen_b);
        break;
    case SwapPensDialog::Scope::kSelectedChars:
        target_state->charsSwapPens(selected_chars, pen_a, pen_b);
        break;
    case SwapPensDialog::Scope::kAllChars: {
        std::vector<int> all_chars;
        const int count = target_state->isExtendedColorMode() ? State::ECM_CHAR_COUNT : target_state->activeCharCount();
        all_chars.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            all_chars.push_back(i);
        }
        target_state->charsSwapPens(all_chars, pen_a, pen_b);
        break;
    }
    }
}

void MainWindow::runCharsetBanksDialog()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state) || !target_state->supportsCharsetBanks()) {
        return;
    }
    CharsetBanksDialog dialog(target_state.data(), this);
    dialog.exec();
    onCharsetBanksChanged();
}

void MainWindow::duplicateCurrentBankForContext()
{
    State* const state = getState();
    if (state == nullptr || !state->supportsCharsetBanks()) {
        return;
    }
    if (state->bankCount() >= State::kMaxCharsetBanks) {
        showMessageOnStatusBar(tr("Maximum of %1 charset banks reached").arg(State::kMaxCharsetBanks));
        return;
    }
    const int active_map = state->getMapIndex();
    const int active_room = (state->roomGrid().enabled && state->activeRoomIndex() >= 0)
        ? state->activeRoomIndex()
        : -1;
    const int source_bank = state->activeBankIndex();
    const int created = state->addCharsetBank(
        QString(),
        source_bank,
        nullptr,
        active_map,
        active_room);
    if (created >= 0) {
        showMessageOnStatusBar(
            active_room >= 0
                ? tr("Created %1 and assigned to Room R%2").arg(state->bankName(created)).arg(active_room)
                : tr("Created %1 and assigned to Map %2").arg(state->bankName(created)).arg(active_map + 1));
    }
}

void MainWindow::createBlankBankForContext()
{
    State* const state = getState();
    if (state == nullptr || !state->supportsCharsetBanks()) {
        return;
    }
    if (state->bankCount() >= State::kMaxCharsetBanks) {
        showMessageOnStatusBar(tr("Maximum of %1 charset banks reached").arg(State::kMaxCharsetBanks));
        return;
    }
    const int active_map = state->getMapIndex();
    const int active_room = (state->roomGrid().enabled && state->activeRoomIndex() >= 0)
        ? state->activeRoomIndex()
        : -1;
    const int created = state->addCharsetBank(
        QString(),
        -1,
        nullptr,
        active_map,
        active_room);
    if (created >= 0) {
        showMessageOnStatusBar(
            active_room >= 0
                ? tr("Created blank %1 and assigned to Room R%2").arg(state->bankName(created)).arg(active_room)
                : tr("Created blank %1 and assigned to Map %2").arg(state->bankName(created)).arg(active_map + 1));
    }
}

void MainWindow::importCharsetAsBankForContext()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state) || !target_state->supportsCharsetBanks()) {
        return;
    }
    const int active_map = target_state->getMapIndex();
    const int active_room = (target_state->roomGrid().enabled && target_state->activeRoomIndex() >= 0)
        ? target_state->activeRoomIndex()
        : -1;
    const int created = CharsetBanksDialog::importCharsetAsBank(
        target_state.data(),
        this,
        active_map,
        active_room);
    if (created >= 0 && isLiveSessionState(target_state)) {
        showMessageOnStatusBar(
            tr("Imported charset as %1").arg(target_state->bankName(created)));
    }
}

void MainWindow::requestCharacterModeChange(State::CharacterMode mode)
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state) || target_state->characterMode() == mode) {
        return;
    }
    const bool switching_to_bitmap = (mode == State::CHARACTER_MODE_BITMAP_HIRES)
        || (mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    if (switching_to_bitmap && target_state->supportsCharsetBanks() && target_state->bankCount() > 1) {
        const QMessageBox::StandardButton choice = QMessageBox::question(
            this,
            tr("Switch to Bitmap Mode"),
            tr("This project uses %1 charset banks. Bitmap modes use a single charset buffer, so "
               "extra banks will be flattened to Bank 0 (undoable with Ctrl+Z).\n\nContinue?")
                .arg(target_state->bankCount()),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (!isLiveSessionState(target_state)) {
            return;
        }
        if (choice != QMessageBox::Yes) {
            onCharacterModeChanged(target_state->characterMode());
            return;
        }
    }
    target_state->setCharacterMode(mode);
}

void MainWindow::onCharsetBanksChanged()
{
    const State* const state = getState();
    syncCharsetBankControls();
    updateCharsetBankActions();
    updateRoomActions();
    syncTerrainSelector(state);
    onTilePropertiesUpdated();
    _ui->charsetWidget->onTilePropertiesUpdated();
    _ui->charsetWidget->onCharsetUpdated();
    _ui->tilesetWidget->onTilePropertiesUpdated();
    _ui->tilesetWidget->onCharsetUpdated();
    _ui->tileEditorWidget->onTilePropertiesUpdated();
    _ui->tileEditorWidget->onCharsetUpdated();
    _ui->mapWidget->update();
}

void MainWindow::syncCharsetBankControls()
{
    const State* const state = getState();
    const bool show_bars = (state != nullptr)
        && state->supportsCharsetBanks()
        && (state->bankCount() > 1);
    if (_charsetBankBar != nullptr) {
        _charsetBankBar->setVisible(show_bars);
    }
    if (_tilesetBankBar != nullptr) {
        _tilesetBankBar->setVisible(show_bars);
    }
    if (!show_bars) {
        return;
    }

    const int total_banks = state->bankCount();
    const int active_bank = state->activeBankIndex();
    const int context_bank = state->effectiveBankForActiveContext();
    const bool is_inspecting_other = (active_bank != context_bank);
    const int active_room = (state->roomGrid().enabled && state->activeRoomIndex() >= 0)
        ? state->activeRoomIndex()
        : -1;
    QString bar_label;
    if (is_inspecting_other) {
        bar_label = tr("Bank (Inspect):");
    } else if (active_room >= 0) {
        bar_label = tr("Bank (R%1):").arg(active_room);
    } else {
        bar_label = tr("Bank (Map %1):").arg(state->getMapIndex() + 1);
    }

    const auto sync_combo = [&](QLabel* label, QComboBox* combo, QToolButton* add_button) {
        if (label != nullptr) {
            label->setText(bar_label);
        }
        if (combo != nullptr) {
            const QSignalBlocker blocker(combo);
            combo->clear();
            for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
                const QString custom = state->rawBankName(bank_index);
                const QString text = custom.isEmpty()
                    ? tr("Bank %1").arg(bank_index)
                    : tr("Bank %1: %2").arg(bank_index).arg(custom);
                combo->addItem(text, bank_index);
            }
            combo->setCurrentIndex(std::clamp(active_bank, 0, total_banks - 1));
        }
        if (add_button != nullptr) {
            add_button->setEnabled(total_banks < State::kMaxCharsetBanks);
        }
    };
    sync_combo(_labelCharsetBank, _comboBoxCharsetBank, _btnAddCharsetBank);
    sync_combo(_labelTilesetBank, _comboBoxTilesetBank, _btnAddTilesetBank);
}

void MainWindow::updateCharsetBankActions()
{
    const State* const state = getState();
    const bool has_state = (state != nullptr);
    const bool supported = has_state && state->supportsCharsetBanks();
    const bool can_add = supported && (state->bankCount() < State::kMaxCharsetBanks);
    const QString disabled_tip = tr("Charset Banks are only available in Character modes (Hi-Res, Multicolor, ECM)");

    if (_menuCharsetBanks != nullptr) {
        _menuCharsetBanks->setEnabled(has_state);
        _menuCharsetBanks->setToolTip(supported ? QString() : disabled_tip);
    }
    if (_actionManageCharsetBanks != nullptr) {
        _actionManageCharsetBanks->setEnabled(supported);
        _actionManageCharsetBanks->setToolTip(supported ? QString() : disabled_tip);
    }
    if (_actionDuplicateCharsetBank != nullptr) {
        _actionDuplicateCharsetBank->setEnabled(can_add);
        _actionDuplicateCharsetBank->setToolTip(supported ? QString() : disabled_tip);
    }
    if (_actionNewBlankCharsetBank != nullptr) {
        _actionNewBlankCharsetBank->setEnabled(can_add);
        _actionNewBlankCharsetBank->setToolTip(supported ? QString() : disabled_tip);
    }
    if (_actionImportCharsetBank != nullptr) {
        _actionImportCharsetBank->setEnabled(can_add);
        _actionImportCharsetBank->setToolTip(supported ? QString() : disabled_tip);
    }
}

void MainWindow::assignBankFromDockSelector(int chosen_bank)
{
    commitPendingMetadataEdits();
    State* const state = getState();
    if (state == nullptr || !state->supportsCharsetBanks()
        || chosen_bank < 0 || chosen_bank >= state->bankCount()) {
        return;
    }
    const int active_map = state->getMapIndex();
    if (state->roomGrid().enabled && state->activeRoomIndex() >= 0) {
        const int active_room = state->activeRoomIndex();
        // Selecting the map's default bank clears an explicit room override so
        // the room cleanly inherits its map default again.
        const int override_value = (chosen_bank == state->mapBankIndex(active_map)) ? -1 : chosen_bank;
        state->setRoomBankOverride(active_map, active_room, override_value);
        state->setActiveBankIndex(chosen_bank);
        return;
    }
    state->setMapBankIndex(active_map, chosen_bank);
    state->setActiveBankIndex(chosen_bank);
}

void MainWindow::runLoadVplPaletteDialog()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Load VICE Palette (.vpl)"),
        Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Project),
        tr("VICE Palette (*.vpl);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }

    QString error_message;
    if (!Palette::loadVplFile(path, &error_message)) {
        QMessageBox::warning(this, tr("Load VICE Palette"), error_message);
        return;
    }

    Preferences::getInstance().setCustomVplPath(path);
    syncPaletteMenuActions();

    _ui->dockWidget_colors->update();
    _ui->tilesetWidget->update();
    _ui->charsetWidget->update();
    _ui->tileEditorWidget->update();
    _ui->mapWidget->update();
    showMessageOnStatusBar(tr("Loaded custom VICE palette: %1").arg(QFileInfo(path).fileName()));
}

void MainWindow::runConfigureExternalCommandDialog()
{
    PreferencesDialog dialog(this, PreferencesDialog::Tab::ExternalCommand);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const ExternalCommandConfig updated_config = dialog.externalCommandConfig();
    if (!updated_config.name.isEmpty()) {
        showMessageOnStatusBar(tr("Saved external command: %1").arg(updated_config.name));
    } else if (!updated_config.commandLine.isEmpty()) {
        showMessageOnStatusBar(tr("Saved external command."));
    }
}

void MainWindow::runExternalCommand()
{
    commitPendingMetadataEdits();
    Preferences& preferences = Preferences::getInstance();
    if (preferences.getExternalCommandLine().trimmed().isEmpty()) {
        runConfigureExternalCommandDialog();
        if (preferences.getExternalCommandLine().trimmed().isEmpty()) {
            return;
        }
    }

    const QPointer<State> target_state(getState());
    if (isLiveSessionState(target_state) && preferences.getExternalCommandSaveBefore() && target_state->isModified()) {
        if (!saveDocument(target_state.data())) {
            return;
        }
    }
    if (isLiveSessionState(target_state)
        && preferences.getExternalCommandExportBefore()
        && !target_state->getExportedFilename().isEmpty()) {
        const vchar64::Result<void> export_result = target_state->export_();
        if (!export_result.isOk()) {
            QMessageBox::warning(this, tr("External Command Export Failed"), export_result.errorMessage());
            return;
        }
    }

    const State* const live_state = isLiveSessionState(target_state) ? target_state.data() : nullptr;
    QString project_file = (live_state != nullptr)
        ? (!live_state->getSavedFilename().isEmpty() ? live_state->getSavedFilename() : live_state->getLoadedFilename())
        : QString();
    if (!FileUtils::isDirectlyOpenablePath(project_file)) {
        project_file.clear();
    }
    const QString export_file = (live_state != nullptr) ? live_state->getExportedFilename() : QString();
#ifdef Q_OS_WIN
    const QString cli_name = QStringLiteral("vchar64-cli.exe");
#else
    const QString cli_name = QStringLiteral("vchar64-cli");
#endif
    QString cli_binary_path = QDir(QCoreApplication::applicationDirPath()).filePath(cli_name);
#ifdef Q_OS_MAC
    if (!QFileInfo::exists(cli_binary_path)) {
        const QString bundle_sibling_cli = QDir::cleanPath(
            QCoreApplication::applicationDirPath() + QStringLiteral("/../../../vchar64-cli"));
        if (QFileInfo::exists(bundle_sibling_cli)) {
            cli_binary_path = bundle_sibling_cli;
        } else {
            cli_binary_path = cli_name;
        }
    }
#endif

    const QString expanded_command = ExternalCommand::expandMacros(
        preferences.getExternalCommandLine(),
        project_file,
        export_file,
        cli_binary_path,
        true);
    QString working_directory = ExternalCommand::expandMacros(
        preferences.getExternalCommandWorkDir(),
        project_file,
        export_file,
        cli_binary_path,
        false);
    if (working_directory.trimmed().isEmpty() && !project_file.isEmpty()) {
        working_directory = QFileInfo(project_file).absolutePath();
    }

    const QString command_name = preferences.getExternalCommandName().trimmed();
    const QString command_label = command_name.isEmpty() ? tr("External Command") : command_name;
    showMessageOnStatusBar(tr("Running %1...").arg(command_label));

    auto* const output_dialog = new ExternalCommandOutputDialog(
        command_label,
        expanded_command,
        working_directory,
        this);
    connect(
        output_dialog,
        &ExternalCommandOutputDialog::statusSummaryChanged,
        this,
        &MainWindow::showMessageOnStatusBar);
    output_dialog->show();
    output_dialog->raise();
    output_dialog->activateWindow();
}

void MainWindow::findCurrentTileInMap()
{
    const State* const state = getState();
    if (state == nullptr) {
        return;
    }
    const int tile_index = state->getTileIndex();
    _ui->tilesetWidget->clearHighlightedTiles();
    std::vector<QPoint> matches = state->findTileUsagesInMap(tile_index);
    const int in_map = static_cast<int>(matches.size());
    const int total = state->countTileUsagesAcrossMaps(tile_index);
    _ui->mapWidget->setHighlightedCells(std::move(matches));
    showMessageOnStatusBar(
        tr("Tile %1: %2 occurrence(s) in current map (%3 across all maps) — Esc to clear")
            .arg(vchar64::formatIndexDecHex(tile_index))
            .arg(in_map)
            .arg(total));
}

void MainWindow::findCurrentCharUsage()
{
    const State* const state = getState();
    if (state == nullptr) {
        return;
    }
    const int char_index = state->getCharIndex();
    std::vector<int> tiles = state->tilesReferencingChar(char_index);
    const int tile_hits = static_cast<int>(tiles.size());
    _ui->tilesetWidget->setHighlightedTiles(std::move(tiles));

    std::vector<QPoint> map_cells = state->findCharUsagesInMap(char_index);
    const int map_hits = static_cast<int>(map_cells.size());
    const int total_hits = state->countCharUsagesAcrossMaps(char_index);
    _ui->mapWidget->setHighlightedCells(std::move(map_cells));

    showMessageOnStatusBar(
        tr("Char %1: used in %2 tile(s), %3 cell(s) in current map (%4 across all maps) — Esc to clear")
            .arg(vchar64::formatIndexDecHex(char_index))
            .arg(tile_hits)
            .arg(map_hits)
            .arg(total_hits));
}

void MainWindow::selectSameTileInMap()
{
    const State* const state = getState();
    if (state == nullptr) {
        return;
    }
    const int tile_index = state->getTileIndex();
    const int count = _ui->mapWidget->selectSameTile(tile_index);
    showMessageOnStatusBar(
        tr("Selected %1 cell(s) matching Tile %2 — Space replaces with active tile, Esc clears")
            .arg(count)
            .arg(vchar64::formatIndexDecHex(tile_index)));
}

void MainWindow::setupTileEditorDock()
{
    auto* toolbar = new QToolBar(this);
    toolbar->setIconSize(QSize(18, 18));
    _ui->verticalLayout_tileEditor->addWidget(toolbar);

    toolbar->addAction(_actionPixelFillMode);
    toolbar->addAction(_actionBrushSize2);
    toolbar->addSeparator();
    toolbar->addAction(_ui->actionEditMode_Compose);
    AddExpandingToolbarSpacer(toolbar, toolbar);

    CreateZoomButton(this, _ui->tileEditorWidget, toolbar);
    connect(_ui->tileEditorWidget, &BigCharWidget::zoomChanged, this, &MainWindow::updateZoomStatus);
}

void MainWindow::setupMapWorkspace()
{
    // Wrap the map workspace and the empty-state WelcomeWidget in a QStackedWidget
    // inside centralWidget so closing all documents reveals the welcome screen.
    _centralStack = new QStackedWidget(_ui->centralWidget);

    _welcomeWidget = new WelcomeWidget(_centralStack);
    connect(_welcomeWidget, &WelcomeWidget::newEmptyProjectRequested, this, [this]() {
        createUntitledProject();
    });
    connect(_welcomeWidget, &WelcomeWidget::newUppercaseProjectRequested, this, [this]() {
        createUntitledProject(QStringLiteral(":/res/c64-chargen-uppercase.bin"));
    });
    connect(_welcomeWidget, &WelcomeWidget::newLowercaseProjectRequested, this, [this]() {
        createUntitledProject(QStringLiteral(":/res/c64-chargen-lowercase.bin"));
    });
    connect(_welcomeWidget, &WelcomeWidget::openFileRequested, this, &MainWindow::on_actionOpen_triggered);
    connect(_welcomeWidget, &WelcomeWidget::importImageRequested, this, [this]() {
        runImportImageDialog(QString());
    });
    connect(_welcomeWidget, &WelcomeWidget::importFontRequested, this, [this]() {
        runImportFontDialog(QString());
    });
    connect(_welcomeWidget, &WelcomeWidget::recentFileSelected, this, [this](const QString& path) {
        openRecentFile(path);
    });
    _welcomeWidget->setRecentFiles(Preferences::getInstance().getRecentFiles());

    _mapWorkspaceWidget = new QWidget(_centralStack);
    auto* workspace_layout = new QVBoxLayout(_mapWorkspaceWidget);
    workspace_layout->setContentsMargins(0, 0, 0, 0);
    workspace_layout->setSpacing(0);

    _documentTabBar = new QTabBar(_mapWorkspaceWidget);
    _documentTabBar->setObjectName(QStringLiteral("documentTabBar"));
    _documentTabBar->setDocumentMode(true);
    _documentTabBar->setTabsClosable(true);
    _documentTabBar->setMovable(true);
    _documentTabBar->setExpanding(false);
    _documentTabBar->setUsesScrollButtons(true);
    _documentTabBar->setElideMode(Qt::ElideRight);
    _documentTabBar->setFocusPolicy(Qt::NoFocus);
    workspace_layout->addWidget(_documentTabBar);

    connect(_documentTabBar, &QTabBar::currentChanged, this, &MainWindow::activateDocumentIndex);
    connect(_documentTabBar, &QTabBar::tabCloseRequested, this, &MainWindow::closeDocument);
    connect(_documentTabBar, &QTabBar::tabMoved, this, [this](int from, int to) {
        if (from < 0 || to < 0 || from == to
            || from >= static_cast<int>(_sessions.size())
            || to >= static_cast<int>(_sessions.size())) {
            return;
        }
        DocumentSession moved = std::move(_sessions[static_cast<size_t>(from)]);
        _sessions.erase(_sessions.begin() + from);
        _sessions.insert(_sessions.begin() + to, std::move(moved));
    });

    _mapTabBarContainer = new QWidget(_mapWorkspaceWidget);
    auto* tab_layout = new QHBoxLayout(_mapTabBarContainer);
    tab_layout->setContentsMargins(2, 2, 2, 0);
    tab_layout->setSpacing(2);

    // Use Qt::NoFocus on the tab bar, overflow menu, and '+' button so clicking a
    // map tab never steals keyboard focus from MapWidget or clears _lastFocusedEditorWidget.
    _mapTabBar = new QTabBar(_mapTabBarContainer);
    _mapTabBar->setDocumentMode(true);
    _mapTabBar->setMovable(true);
    _mapTabBar->setExpanding(false);
    _mapTabBar->setUsesScrollButtons(true);
    _mapTabBar->setDrawBase(false);
    _mapTabBar->setFocusPolicy(Qt::NoFocus);
    _mapTabBar->setContextMenuPolicy(Qt::CustomContextMenu);

    _mapOverflowButton = new QToolButton(_mapTabBarContainer);
    _mapOverflowButton->setText(QStringLiteral("\u25BE"));
    _mapOverflowButton->setToolTip(tr("Jump to Map"));
    _mapOverflowButton->setAutoRaise(true);
    _mapOverflowButton->setFocusPolicy(Qt::NoFocus);
    _mapOverflowButton->setPopupMode(QToolButton::InstantPopup);
    _mapOverflowMenu = new QMenu(_mapOverflowButton);
    _mapOverflowButton->setMenu(_mapOverflowMenu);
    connect(_mapOverflowMenu, &QMenu::aboutToShow, this, [this]() {
        _mapOverflowMenu->clear();
        State* const state = getState();
        if (state == nullptr) {
            return;
        }
        const int map_count = state->getMapCount();
        const int active_index = state->getMapIndex();
        for (int i = 0; i < map_count; ++i) {
            const QSize map_size = state->getMapSize(i);
            const QString custom_name = state->getMapName(i);
            const QString label = custom_name.isEmpty()
                ? tr("Map %1 (%2x%3)").arg(i + 1).arg(map_size.width()).arg(map_size.height())
                : tr("%1 \u2014 Map %2 (%3x%4)")
                      .arg(custom_name)
                      .arg(i + 1)
                      .arg(map_size.width())
                      .arg(map_size.height());
            QAction* const map_action = _mapOverflowMenu->addAction(label);
            map_action->setCheckable(true);
            map_action->setChecked(i == active_index);
            connect(map_action, &QAction::triggered, this, [this, i]() {
                if (State* const current_state = getState()) {
                    current_state->setMapIndex(i);
                }
            });
        }
    });

    auto* add_map_button = new QToolButton(_mapTabBarContainer);
    add_map_button->setText(QStringLiteral("+"));
    add_map_button->setToolTip(_ui->actionAdd_Map->toolTip());
    add_map_button->setAutoRaise(true);
    add_map_button->setFocusPolicy(Qt::NoFocus);
    add_map_button->setEnabled(_ui->actionAdd_Map->isEnabled());
    connect(add_map_button, &QToolButton::clicked, _ui->actionAdd_Map, &QAction::trigger);
    connect(_ui->actionAdd_Map, &QAction::changed, add_map_button, [add_map_button, add_action = _ui->actionAdd_Map]() {
        add_map_button->setEnabled(add_action->isEnabled());
    });

    tab_layout->addWidget(_mapTabBar, 1);
    tab_layout->addWidget(_mapOverflowButton, 0);
    tab_layout->addWidget(add_map_button, 0);
    _mapTabBarContainer->setVisible(false);
    workspace_layout->addWidget(_mapTabBarContainer);

    _ui->verticalLayout_map->removeWidget(_ui->mapWidget);
    _ui->mapWidget->setParent(_mapWorkspaceWidget);
    workspace_layout->addWidget(_ui->mapWidget, 1);

    connect(_mapTabBar, &QTabBar::currentChanged, this, [this](int index) {
        if (_reorderingMapTab) {
            return;
        }
        commitPendingMetadataEdits();
        if (State* const state = getState()) {
            state->setMapIndex(index);
        }
    });
    connect(_mapTabBar, &QTabBar::tabMoved, this, [this](int from, int to) {
        if (_reorderingMapTab || from == to) {
            return;
        }
        State* const state = getState();
        if (state == nullptr) {
            return;
        }
        _reorderingMapTab = true;
        state->mapMove(from, to);
        _reorderingMapTab = false;
        syncMapTabs();
    });
    connect(_mapTabBar, &QTabBar::tabBarDoubleClicked, this, [this](int index) {
        if (index >= 0) {
            promptRenameMap(index);
        }
    });
    connect(_mapTabBar, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        State* const state = getState();
        if (state == nullptr || _mapTabBar == nullptr) {
            return;
        }

        const int tab_index = _mapTabBar->tabAt(pos);
        if (tab_index >= 0) {
            state->setMapIndex(tab_index);
        }

        // Build ephemeral menu actions instead of mutating _ui->action*, and
        // only select/rename/duplicate/delete when right-clicking an actual tab.
        QMenu menu(this);
        QAction* const add_action = menu.addAction(_ui->actionAdd_Map->text());
        add_action->setEnabled(state->canAddMap());
        connect(add_action, &QAction::triggered, this, &MainWindow::on_actionAdd_Map_triggered);

        QAction* const rename_action = menu.addAction(tr("Rename Map..."));
        rename_action->setEnabled(tab_index >= 0);
        connect(rename_action, &QAction::triggered, this, [this, tab_index]() {
            promptRenameMap(tab_index);
        });

        QAction* const duplicate_action = menu.addAction(_ui->actionDuplicate_Map->text());
        duplicate_action->setEnabled(tab_index >= 0 && state->canAddMap());
        connect(duplicate_action, &QAction::triggered, this, &MainWindow::on_actionDuplicate_Map_triggered);

        QAction* const delete_action = menu.addAction(_ui->actionDelete_Map->text());
        delete_action->setEnabled(tab_index >= 0 && state->getMapCount() > 1);
        connect(delete_action, &QAction::triggered, this, &MainWindow::on_actionDelete_Map_triggered);

        menu.exec(_mapTabBar->mapToGlobal(pos));
    });

    auto* toolbar = new QToolBar(_mapWorkspaceWidget);
    toolbar->setIconSize(QSize(18, 18));
    workspace_layout->addWidget(toolbar);

    auto* label = new QLabel(tr("Map Size"), this);
    toolbar->addWidget(label);
    _spinBoxMapX = new QSpinBox(this);
    _spinBoxMapY = new QSpinBox(this);
    const std::array<QSpinBox*, 2> spin_boxes = { _spinBoxMapX, _spinBoxMapY };
    for (QSpinBox* spin_box : spin_boxes) {
        spin_box->setMinimum(1);
        spin_box->setMaximum(State::kMaxMapDim);
        toolbar->addWidget(spin_box);
        spin_box->setKeyboardTracking(false);
    }
    connect(_spinBoxMapX, &QSpinBox::valueChanged, this, [this](int new_value) {
        resizeMapDimension(true, new_value);
    });
    connect(_spinBoxMapY, &QSpinBox::valueChanged, this, [this](int new_value) {
        resizeMapDimension(false, new_value);
    });

    toolbar->addSeparator();
    toolbar->addAction(_ui->actionToggle_MapGrid);
    toolbar->addAction(_actionToggleMapScreenGrid);
    toolbar->addAction(_actionToggleMapMinimap);
    toolbar->addAction(_actionMaterialVision);
    toolbar->addAction(_actionToggleCrtPreview);
    toolbar->addAction(_actionPlayAnimations);
    toolbar->addSeparator();

    toolbar->addAction(_ui->actionSelect_Mode);
    toolbar->addAction(_ui->actionPaint_Mode);
    toolbar->addAction(_actionRectMode);
    toolbar->addAction(_ui->actionFill_Map);
    toolbar->addAction(_actionTerrainMode);
    toolbar->addAction(_actionEntityMode);
    toolbar->addAction(_actionTextMode);
    _ui->actionSelect_Mode->setChecked(true);
    connect(_ui->mapWidget, &MapWidget::modeChangeRequested, this, &MainWindow::setMapMode);
    connect(_ui->mapWidget, &MapWidget::roomColorEditRequested, this, &MainWindow::editRoomColors);

    toolbar->addSeparator();
    toolbar->addAction(_ui->actionClear_Map);
    toolbar->addSeparator();

    AddExpandingToolbarSpacer(toolbar, toolbar);

    CreateZoomButton(this, _ui->mapWidget, toolbar);
    connect(_ui->mapWidget, &MapWidget::zoomChanged, this, &MainWindow::updateZoomStatus);
    connect(_ui->mapWidget, &MapWidget::selectionSizeChanged, this, &MainWindow::onMapSelectionSizeChanged);

    // Contextual tool options bar beneath the Map toolbar so Terrain, Entity, and Stamp
    // controls stay directly visible without overflowing behind a '>>' toolbar chevron.
    _mapToolOptionsStack = new QStackedWidget(_mapWorkspaceWidget);
    _mapToolOptionsStack->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    // Page 0: Paint / Rect / Fill stamp options
    auto* paint_options = new QWidget(_mapToolOptionsStack);
    auto* paint_options_layout = new QHBoxLayout(paint_options);
    paint_options_layout->setContentsMargins(6, 2, 6, 2);
    paint_options_layout->setSpacing(6);
    auto* random_button = new QToolButton(paint_options);
    random_button->setDefaultAction(_actionRandomStamp);
    random_button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    random_button->setAutoRaise(true);
    random_button->setFocusPolicy(Qt::NoFocus);
    paint_options_layout->addWidget(random_button);
    paint_options_layout->addWidget(
        new QLabel(
            tr("RMB+Drag: Capture multi-tile stamp  \u2022  Shift+Click: Line  \u2022  Ctrl+1..9: Stamp slots"),
            paint_options),
        1);
    _mapToolOptionsStack->addWidget(paint_options);

    // Page 1: Terrain / Autotile Brush options
    auto* terrain_options = new QWidget(_mapToolOptionsStack);
    auto* terrain_options_layout = new QHBoxLayout(terrain_options);
    terrain_options_layout->setContentsMargins(6, 2, 6, 2);
    terrain_options_layout->setSpacing(6);
    terrain_options_layout->addWidget(new QLabel(tr("Terrain:"), terrain_options));
    _comboBoxTerrain = new QComboBox(terrain_options);
    _comboBoxTerrain->setMinimumWidth(160);
    _comboBoxTerrain->setMaximumWidth(250);
    _comboBoxTerrain->setFocusPolicy(Qt::NoFocus);
    _comboBoxTerrain->setToolTip(tr("Active Terrain for Terrain Brush (A)"));
    terrain_options_layout->addWidget(_comboBoxTerrain);
    connect(_comboBoxTerrain, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0 || !_comboBoxTerrain->isEnabled()) {
            return;
        }
        const int packed_terrain = _comboBoxTerrain->itemData(index).toInt();
        _ui->mapWidget->setActiveTerrain(packed_terrain >> 8, static_cast<uint8_t>(packed_terrain & 0xFF));
    });
    auto* edit_terrain_button = new QToolButton(terrain_options);
    edit_terrain_button->setText(tr("Edit Terrain Sets..."));
    edit_terrain_button->setToolTip(tr("Define Edge 4-bit or Corner 4-bit autotile sets and tag tiles"));
    edit_terrain_button->setAutoRaise(true);
    edit_terrain_button->setFocusPolicy(Qt::NoFocus);
    terrain_options_layout->addWidget(edit_terrain_button);
    connect(edit_terrain_button, &QToolButton::clicked, this, &MainWindow::runTerrainEditorDialog);
    terrain_options_layout->addWidget(
        new QLabel(tr("LMB: Paint autotile  \u2022  RMB: Erase"), terrain_options),
        1);
    _mapToolOptionsStack->addWidget(terrain_options);

    // Page 2: Entity & Trigger Zone options
    auto* entity_options = new QWidget(_mapToolOptionsStack);
    auto* entity_options_layout = new QHBoxLayout(entity_options);
    entity_options_layout->setContentsMargins(6, 2, 6, 2);
    entity_options_layout->setSpacing(6);
    entity_options_layout->addWidget(new QLabel(tr("Entity Type:"), entity_options));
    _comboBoxEntityType = new QComboBox(entity_options);
    _comboBoxEntityType->setMinimumWidth(140);
    _comboBoxEntityType->setMaximumWidth(210);
    _comboBoxEntityType->setFocusPolicy(Qt::NoFocus);
    _comboBoxEntityType->setToolTip(tr("Active 8-bit Entity Type for Entity Mode (N)"));
    entity_options_layout->addWidget(_comboBoxEntityType);
    connect(_comboBoxEntityType, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0 || !_comboBoxEntityType->isEnabled()) {
            return;
        }
        _ui->mapWidget->setActiveEntityTypeId(
            static_cast<uint8_t>(_comboBoxEntityType->itemData(index).toInt() & 0xFF));
    });
    auto* edit_entity_button = new QToolButton(entity_options);
    edit_entity_button->setText(tr("Edit Entities..."));
    edit_entity_button->setToolTip(tr("Configure Entity Types, placed entities, and trigger zones"));
    edit_entity_button->setAutoRaise(true);
    edit_entity_button->setFocusPolicy(Qt::NoFocus);
    entity_options_layout->addWidget(edit_entity_button);
    connect(edit_entity_button, &QToolButton::clicked, this, &MainWindow::runEntityEditorDialog);
    entity_options_layout->addWidget(
        new QLabel(tr("Click: Place  \u2022  Shift+Drag: Trigger Zone  \u2022  RMB: Delete"), entity_options),
        1);
    _mapToolOptionsStack->addWidget(entity_options);

    _mapToolOptionsStack->setVisible(false);
    workspace_layout->addWidget(_mapToolOptionsStack);

    _centralStack->addWidget(_welcomeWidget);
    _centralStack->addWidget(_mapWorkspaceWidget);
    _ui->verticalLayout_map->addWidget(_centralStack);
}

void MainWindow::rebuildLayoutsMenu()
{
    if (_menuLayouts == nullptr) {
        return;
    }

    _menuLayouts->clear();

    connect(_menuLayouts->addAction(tr("Map Editing")), &QAction::triggered, this, [this]() {
        applyLayoutPreset(kLayoutPresetMapEditing);
    });
    connect(_menuLayouts->addAction(tr("Tile Design")), &QAction::triggered, this, [this]() {
        applyLayoutPreset(kLayoutPresetTileDesign);
    });
    connect(_menuLayouts->addAction(tr("Charset Design")), &QAction::triggered, this, [this]() {
        applyLayoutPreset(kLayoutPresetCharsetDesign);
    });

    const QStringList saved_names = Preferences::getInstance().getSavedLayoutNames();
    if (!saved_names.isEmpty()) {
        _menuLayouts->addSeparator();
        for (const QString& layout_name : saved_names) {
            connect(_menuLayouts->addAction(layout_name), &QAction::triggered, this, [this, layout_name]() {
                const QByteArray saved_state = Preferences::getInstance().getNamedLayout(layout_name);
                if (!saved_state.isEmpty()) {
                    restoreState(saved_state, kStateVersion);
                }
            });
        }
    }

    _menuLayouts->addSeparator();
    connect(_menuLayouts->addAction(tr("Save Layout As...")), &QAction::triggered, this, [this]() {
        bool accepted = false;
        const QString name = QInputDialog::getText(
            this,
            tr("Save Layout"),
            tr("Layout name:"),
            QLineEdit::Normal,
            QString(),
            &accepted)
                                 .trimmed();
        if (!accepted || name.isEmpty()) {
            return;
        }
        if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) {
            QMessageBox::warning(
                this,
                tr("Save Layout"),
                tr("Layout names cannot contain '/' or '\\' characters."));
            return;
        }
        Preferences::getInstance().saveNamedLayout(name, saveState(kStateVersion));
        QMetaObject::invokeMethod(this, &MainWindow::rebuildLayoutsMenu, Qt::QueuedConnection);
    });

    QAction* const delete_action = _menuLayouts->addAction(tr("Delete Layout..."));
    delete_action->setEnabled(!saved_names.isEmpty());
    connect(delete_action, &QAction::triggered, this, [this]() {
        const QStringList names = Preferences::getInstance().getSavedLayoutNames();
        if (names.isEmpty()) {
            return;
        }
        bool accepted = false;
        const QString chosen = QInputDialog::getItem(
            this,
            tr("Delete Layout"),
            tr("Select layout to delete:"),
            names,
            0,
            false,
            &accepted);
        if (!accepted || chosen.isEmpty()) {
            return;
        }
        Preferences::getInstance().deleteNamedLayout(chosen);
        QMetaObject::invokeMethod(this, &MainWindow::rebuildLayoutsMenu, Qt::QueuedConnection);
    });
}

void MainWindow::applyLayoutPreset(int preset_index)
{
    const std::array<QDockWidget*, 4> docks = {
        _ui->dockWidget_tileEditor,
        _ui->dockWidget_colors,
        _ui->dockWidget_tileset,
        _ui->dockWidget_charset,
    };
    for (QDockWidget* const dock : docks) {
        dock->setFloating(false);
        dock->show();
    }

    // Corner policy: Tileset and Charset span the full bottom row from left edge
    // to right edge, sitting beneath Tile Inspector, Map, and Colors.
    setCorner(Qt::BottomLeftCorner, Qt::BottomDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::BottomDockWidgetArea);

    // Map occupies the central workspace, Tile Inspector sits on the left,
    // Colors sits on the right, and Tileset + Charset sit side by side along the bottom.
    addDockWidget(Qt::LeftDockWidgetArea, _ui->dockWidget_tileEditor);
    addDockWidget(Qt::RightDockWidgetArea, _ui->dockWidget_colors);
    addDockWidget(Qt::BottomDockWidgetArea, _ui->dockWidget_tileset);
    splitDockWidget(_ui->dockWidget_tileset, _ui->dockWidget_charset, Qt::Horizontal);

    const int left_width = (preset_index == kLayoutPresetTileDesign)
        ? kTilePresetLeftWidth
        : kDefaultTileDockWidth;
    const int bottom_height = (preset_index == kLayoutPresetCharsetDesign)
        ? kCharsetPresetBottomHeight
        : kDefaultBottomDockHeight;

    resizeDocks({ _ui->dockWidget_tileEditor }, { left_width }, Qt::Horizontal);
    resizeDocks({ _ui->dockWidget_colors }, { kDefaultColorsDockWidth }, Qt::Horizontal);
    resizeDocks({ _ui->dockWidget_tileset, _ui->dockWidget_charset }, { bottom_height, bottom_height }, Qt::Vertical);
    _ui->tileEditorWidget->zoomToFit();
}

bool MainWindow::maybeSaveDocument(State* state)
{
    const QPointer<State> guarded_state(state);
    if (!isLiveSessionState(guarded_state)) {
        return true;
    }
    if (guarded_state.data() == getState()) {
        commitPendingMetadataEdits();
    }
    if (!guarded_state->isModified()) {
        return true;
    }

    QString document_path = guarded_state->getSavedFilename();
    if (document_path.isEmpty()) {
        document_path = guarded_state->getLoadedFilename();
    }
    QString document_name;
    if (!document_path.isEmpty()
        && document_path != QLatin1String("untitled")
        && !document_path.startsWith(QLatin1String(":/"))) {
        document_name = QFileInfo(document_path).fileName();
    } else if (const DocumentSession* const session = findSessionByState(guarded_state.data());
        session != nullptr && !session->title.isEmpty()) {
        document_name = session->title;
    } else {
        document_name = tr("(untitled)");
    }

    const QMessageBox::StandardButton choice = QMessageBox::warning(
        this,
        tr("Unsaved Changes"),
        tr("'%1' has unsaved changes.\nDo you want to save your changes?").arg(document_name),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);

    if (choice == QMessageBox::Save) {
        if (!isLiveSessionState(guarded_state)) {
            return true;
        }
        return saveDocument(guarded_state.data());
    }
    return choice == QMessageBox::Discard;
}

bool MainWindow::confirmSaveAllDocuments()
{
    if (_isShuttingDown) {
        return false;
    }

    std::vector<QPointer<State>> pending_states;
    pending_states.reserve(_sessions.size());
    for (const DocumentSession& session : _sessions) {
        if (session.state != nullptr) {
            pending_states.emplace_back(session.state.get());
        }
    }

    for (const QPointer<State>& state_ptr : pending_states) {
        State* const state = state_ptr.data();
        if (state == nullptr) {
            continue;
        }
        const int session_index = findSessionIndexByState(state);
        if (session_index < 0) {
            continue;
        }
        if (state->isModified() && _documentTabBar != nullptr && _documentTabBar->currentIndex() != session_index) {
            const QSignalBlocker blocker(_documentTabBar);
            _documentTabBar->setCurrentIndex(session_index);
            activateDocumentIndex(session_index);
        }
        if (!maybeSaveDocument(state)) {
            return false;
        }
    }
    return true;
}

void MainWindow::closeAllDocumentsWithoutPrompt()
{
    std::vector<DocumentSession> closing_sessions = std::move(_sessions);
    _sessions.clear();

    if (_documentTabBar != nullptr) {
        const QSignalBlocker blocker(_documentTabBar);
        while (_documentTabBar->count() > 0) {
            _documentTabBar->removeTab(_documentTabBar->count() - 1);
        }
    }

    for (DocumentSession& session : closing_sessions) {
        for (const QMetaObject::Connection& connection : session.sessionConnections) {
            QObject::disconnect(connection);
        }
        session.sessionConnections.clear();
    }

    _activeRelay->setActiveState(nullptr);
    closing_sessions.clear();

    activateDocumentIndex(-1);
}

void MainWindow::createUntitledProject(const QString& resource_path)
{
    auto state = std::make_unique<State>();
    if (!resource_path.isEmpty() && !state->openFile(resource_path).isOk()) {
        return;
    }

    State* const raw_state = state.get();
    adoptDocument(std::move(state));
    setDocumentPathAndTitle(raw_state, QString(), tr("(untitled)"));
}

void MainWindow::resizeMapDimension(bool is_width, int new_value)
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const QSize current_size = state->getMapSize();
    const QSize new_size = is_width
        ? QSize(new_value, current_size.height())
        : QSize(current_size.width(), new_value);
    if (new_size == current_size) {
        return;
    }

    const bool uniform_maps = state->hasUniformMapSizes();
    if (uniform_maps) {
        state->setMapSize(new_size);
    } else {
        state->setActiveMapSize(new_size);
    }
    if (state->getMapSize() != new_size) {
        // Snap the spinbox back when canResizeMapsTo() / canResizeActiveMapTo() rejects the resize.
        onMapSizeUpdated();
        statusBar()->showMessage(
            uniform_maps
                ? tr("Cannot resize maps: total cells across all maps would exceed 64 MiB.")
                : tr("Cannot resize active map: total cells across all maps would exceed 64 MiB."),
            4000);
    }
}

void MainWindow::repaintColorDock()
{
    _ui->paletteWidget->update();
    _ui->colorRectWidget_0->update();
    _ui->colorRectWidget_1->update();
    _ui->colorRectWidget_2->update();
    _ui->colorRectWidget_3->update();
    _ui->colorRectWidget_4->update();
}

void MainWindow::activateDocumentIndex(int index)
{
    if (_isShuttingDown) {
        return;
    }

    commitPendingMetadataEdits();

    if (index >= 0 && index < static_cast<int>(_sessions.size())) {
        const DocumentSession& session = _sessions[static_cast<size_t>(index)];
        setWindowFilePath(session.filePath);
        _activeRelay->setActiveState(session.state.get());
    } else {
        setWindowFilePath(QString());
        _activeRelay->setActiveState(nullptr);
    }

    updateMenus();
    syncEditModeAction(getState());
    updateWindowModifiedFlag();
    updateZoomStatus();
}

void MainWindow::setDocumentPathAndTitle(State* target_state, const QString& file_path, const QString& title)
{
    DocumentSession* const session = findSessionByState(target_state);
    if (session == nullptr) {
        return;
    }

    session->filePath = file_path;
    session->title = title.isEmpty() ? tr("(untitled)") : title;
    if (target_state == getState()) {
        setWindowFilePath(file_path);
    }
    syncDocumentTabs();
}

void MainWindow::syncDocumentTabs()
{
    if (_documentTabBar == nullptr) {
        return;
    }

    const QSignalBlocker blocker(_documentTabBar);
    for (int index = 0; index < static_cast<int>(_sessions.size()) && index < _documentTabBar->count(); ++index) {
        const DocumentSession& session = _sessions[static_cast<size_t>(index)];
        const bool is_modified = (session.state != nullptr) && session.state->isModified();
        const QString tab_label = is_modified ? (session.title + QStringLiteral(" *")) : session.title;
        _documentTabBar->setTabText(index, tab_label);
        _documentTabBar->setTabToolTip(index, session.filePath.isEmpty() ? session.title : session.filePath);
    }
}

void MainWindow::syncMapTabs()
{
    if (_mapTabBar == nullptr || _mapTabBarContainer == nullptr) {
        return;
    }

    // Block QTabBar signals before adding, removing, or selecting tabs so
    // intermediate index changes never feed back into State::setMapIndex().
    const QSignalBlocker blocker(_mapTabBar);
    const State* const state = getState();
    if (state == nullptr) {
        while (_mapTabBar->count() > 0) {
            _mapTabBar->removeTab(_mapTabBar->count() - 1);
        }
        _mapTabBarContainer->setVisible(false);
        return;
    }

    const int map_count = state->getMapCount();
    while (_mapTabBar->count() < map_count) {
        _mapTabBar->addTab(QString());
    }
    while (_mapTabBar->count() > map_count) {
        _mapTabBar->removeTab(_mapTabBar->count() - 1);
    }

    for (int i = 0; i < map_count; ++i) {
        const QSize map_size = state->getMapSize(i);
        const int total_cells = map_size.width() * map_size.height();
        const QString custom_name = state->getMapName(i);
        const QString tab_text = custom_name.isEmpty() ? tr("Map %1").arg(i + 1) : custom_name;
        const QString tooltip = custom_name.isEmpty()
            ? tr("Map %1 \u2014 %2x%3 (%4 cells)")
                  .arg(i + 1)
                  .arg(map_size.width())
                  .arg(map_size.height())
                  .arg(total_cells)
            : tr("%1 (Map %2) \u2014 %3x%4 (%5 cells)")
                  .arg(custom_name)
                  .arg(i + 1)
                  .arg(map_size.width())
                  .arg(map_size.height())
                  .arg(total_cells);
        _mapTabBar->setTabText(i, tab_text);
        _mapTabBar->setTabToolTip(i, tooltip);
    }

    _mapTabBar->setCurrentIndex(state->getMapIndex());
    _mapTabBarContainer->setVisible(map_count > 1 || state->hasCustomMapNames());
}

void MainWindow::promptRenameMap(int map_index)
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state) || map_index < 0 || map_index >= target_state->getMapCount()) {
        return;
    }

    bool accepted = false;
    const QString current_name = target_state->getMapName(map_index);
    const QString new_name = QInputDialog::getText(
        this,
        tr("Rename Map %1").arg(map_index + 1),
        tr("Map name (leave empty for default \"Map %1\"):").arg(map_index + 1),
        QLineEdit::Normal,
        current_name,
        &accepted);
    if (!accepted || !isLiveSessionState(target_state) || map_index >= target_state->getMapCount()) {
        return;
    }
    target_state->mapRename(map_index, new_name);
}

void MainWindow::updateMapActions()
{
    const State* const state = getState();
    const bool has_state = (state != nullptr);
    const int map_count = has_state ? state->getMapCount() : 0;
    const bool can_add = has_state && state->canAddMap();
    const bool has_multiple = map_count > 1;

    _ui->actionAdd_Map->setEnabled(can_add);
    _ui->actionDuplicate_Map->setEnabled(can_add);
    _ui->actionDelete_Map->setEnabled(has_multiple);
    _ui->actionNext_Map->setEnabled(has_multiple);
    _ui->actionPrevious_Map->setEnabled(has_multiple);
    if (_actionRenameMap != nullptr) {
        _actionRenameMap->setEnabled(has_state);
    }

    const QSize map_size = has_state ? state->getMapSize() : QSize(0, 0);
    const bool uniform_maps = has_state && state->hasUniformMapSizes();
    if (_actionIncrementalFillMap != nullptr) {
        _actionIncrementalFillMap->setEnabled(has_state);
    }
    if (_actionInsertMapRow != nullptr) {
        const QSize next_row_size(map_size.width(), map_size.height() + 1);
        const bool can_insert_row = has_state
            && (uniform_maps ? state->canResizeMapsTo(next_row_size) : state->canResizeActiveMapTo(next_row_size));
        _actionInsertMapRow->setEnabled(can_insert_row);
    }
    if (_actionDeleteMapRow != nullptr) {
        _actionDeleteMapRow->setEnabled(has_state && map_size.height() > 1);
    }
    if (_actionInsertMapColumn != nullptr) {
        const QSize next_col_size(map_size.width() + 1, map_size.height());
        const bool can_insert_col = has_state
            && (uniform_maps ? state->canResizeMapsTo(next_col_size) : state->canResizeActiveMapTo(next_col_size));
        _actionInsertMapColumn->setEnabled(can_insert_col);
    }
    if (_actionDeleteMapColumn != nullptr) {
        _actionDeleteMapColumn->setEnabled(has_state && map_size.width() > 1);
    }
    updateRoomActions();
}

int MainWindow::resolveCurrentRoomIndex(const State* state) const
{
    if (state == nullptr || !state->roomGrid().enabled) {
        return -1;
    }
    const int active_room = state->activeRoomIndex();
    return (active_room >= 0) ? active_room : _ui->mapWidget->currentRoomIndex();
}

void MainWindow::updateRoomActions()
{
    if (_menuRoom == nullptr) {
        return;
    }
    const State* const state = getState();
    const bool has_state = (state != nullptr);
    const bool grid_enabled = has_state && state->roomGrid().enabled;
    const int room_count = grid_enabled ? state->roomCountForMap() : 0;
    const int current_room = resolveCurrentRoomIndex(state);
    const bool has_current_room = (current_room >= 0);
    const bool has_multiple_rooms = (room_count > 1);
    const bool current_room_has_override = has_current_room
        && (state->roomColorOverride(-1, current_room) != nullptr);

    _menuRoom->setEnabled(has_state);
    if (_actionToggleRoomGrid != nullptr) {
        _actionToggleRoomGrid->setEnabled(has_state);
        _actionToggleRoomGrid->setChecked(grid_enabled);
    }
    if (_actionToggleRoomIndices != nullptr) {
        _actionToggleRoomIndices->setEnabled(grid_enabled);
        _actionToggleRoomIndices->setChecked(grid_enabled && state->roomGrid().showRoomIndices);
    }
    if (_actionEditRoomColors != nullptr) {
        _actionEditRoomColors->setEnabled(has_current_room);
        _actionEditRoomColors->setText(
            has_current_room
                ? tr("Edit Room R%1 Colors...").arg(current_room)
                : tr("Edit Current Room Colors..."));
    }
    if (_actionSelectCurrentRoom != nullptr) {
        _actionSelectCurrentRoom->setEnabled(has_current_room);
        _actionSelectCurrentRoom->setText(
            has_current_room
                ? tr("Select Current Room (R%1)").arg(current_room)
                : tr("Select Current Room"));
    }
    if (_actionGoToRoom != nullptr) {
        _actionGoToRoom->setEnabled(grid_enabled && room_count > 0);
    }
    if (_actionPreviousRoom != nullptr) {
        _actionPreviousRoom->setEnabled(has_multiple_rooms);
    }
    if (_actionNextRoom != nullptr) {
        _actionNextRoom->setEnabled(has_multiple_rooms);
    }
    if (_actionCopyRoomColors != nullptr) {
        _actionCopyRoomColors->setEnabled(has_current_room);
        _actionCopyRoomColors->setText(
            has_current_room
                ? tr("Copy Room R%1 Colors").arg(current_room)
                : tr("Copy Room Colors"));
    }
    if (_actionPasteRoomColors != nullptr) {
        _actionPasteRoomColors->setEnabled(has_current_room && _copiedRoomColors.has_value());
        _actionPasteRoomColors->setText(
            has_current_room
                ? tr("Paste Colors to Room R%1").arg(current_room)
                : tr("Paste Room Colors"));
    }
    if (_actionResetRoomColors != nullptr) {
        _actionResetRoomColors->setEnabled(current_room_has_override);
        _actionResetRoomColors->setText(
            has_current_room
                ? tr("Reset Room R%1 Colors").arg(current_room)
                : tr("Reset Room Colors"));
    }
    if (_menuRoomBank != nullptr) {
        _menuRoomBank->clear();
        const bool can_set_room_bank = has_state && state->supportsCharsetBanks() && has_current_room;
        _menuRoomBank->setEnabled(can_set_room_bank);
        if (can_set_room_bank) {
            const int map_bank = state->mapBankIndex();
            const int room_bank_override = state->roomBankOverride(current_room);
            QAction* const inherit_action = _menuRoomBank->addAction(
                tr("Inherit Map Default (%1)").arg(state->bankName(map_bank)));
            inherit_action->setCheckable(true);
            inherit_action->setChecked(room_bank_override < 0);
            connect(
                inherit_action,
                &QAction::triggered,
                this,
                [this, current_room]() {
                    commitPendingMetadataEdits();
                    if (State* const target = getState(); target != nullptr && isLiveSessionState(target)) {
                        if (current_room >= 0 && current_room < target->roomCountForMap()) {
                            target->setRoomBankOverride(target->getMapIndex(), current_room, -1);
                        }
                    }
                },
                Qt::QueuedConnection);
            _menuRoomBank->addSeparator();
            const int total_banks = state->bankCount();
            for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
                const QString custom = state->rawBankName(bank_index);
                const QString label = custom.isEmpty()
                    ? tr("Bank %1").arg(bank_index)
                    : tr("Bank %1: %2").arg(bank_index).arg(custom);
                QAction* const bank_action = _menuRoomBank->addAction(label);
                bank_action->setCheckable(true);
                bank_action->setChecked(room_bank_override == bank_index);
                connect(
                    bank_action,
                    &QAction::triggered,
                    this,
                    [this, current_room, bank_index]() {
                        commitPendingMetadataEdits();
                        if (State* const target = getState(); target != nullptr && isLiveSessionState(target)) {
                            if (current_room >= 0 && current_room < target->roomCountForMap()
                                && bank_index >= 0 && bank_index < target->bankCount()) {
                                target->setRoomBankOverride(target->getMapIndex(), current_room, bank_index);
                            }
                        }
                    },
                    Qt::QueuedConnection);
            }
            _menuRoomBank->addSeparator();
            QAction* const duplicate_room_bank = _menuRoomBank->addAction(
                tr("Duplicate Bank for Room R%1").arg(current_room));
            duplicate_room_bank->setEnabled(total_banks < State::kMaxCharsetBanks);
            connect(
                duplicate_room_bank,
                &QAction::triggered,
                this,
                [this, current_room]() {
                    commitPendingMetadataEdits();
                    if (State* const target = getState(); target != nullptr && isLiveSessionState(target)) {
                        if (current_room >= 0 && current_room < target->roomCountForMap()) {
                            const int src_bank = target->effectiveBankForRoom(current_room);
                            target->addCharsetBank(QString(), src_bank, nullptr, target->getMapIndex(), current_room);
                        }
                    }
                },
                Qt::QueuedConnection);
            QAction* const manage_banks_action = _menuRoomBank->addAction(tr("Manage Charset Banks..."));
            connect(
                manage_banks_action,
                &QAction::triggered,
                this,
                &MainWindow::runCharsetBanksDialog,
                Qt::QueuedConnection);
        }
    }
    syncRoomPaletteDockControls();
    syncCharsetBankControls();
    updateCharsetBankActions();
}

void MainWindow::setupColorRoomControls()
{
    if (_ui == nullptr || _ui->verticalLayout_4 == nullptr) {
        return;
    }

    _roomPaletteGroup = new QGroupBox(tr("Room Palette"), _ui->dockWidgetContents_colors);
    _roomPaletteGroup->setObjectName(QStringLiteral("roomPaletteGroup"));
    _roomPaletteGroup->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto* const group_layout = new QVBoxLayout(_roomPaletteGroup);
    group_layout->setContentsMargins(6, 6, 6, 6);
    group_layout->setSpacing(4);

    // Row 1: [<] [ Map Default / Room R0 (Custom) v ] [>]
    auto* const picker_row = new QHBoxLayout();
    picker_row->setContentsMargins(0, 0, 0, 0);
    picker_row->setSpacing(3);

    _btnPrevColorRoom = new QToolButton(_roomPaletteGroup);
    _btnPrevColorRoom->setObjectName(QStringLiteral("btnPrevColorRoom"));
    _btnPrevColorRoom->setArrowType(Qt::LeftArrow);
    _btnPrevColorRoom->setFixedSize(22, 22);
    _btnPrevColorRoom->setToolTip(tr("Previous Room"));
    connect(_btnPrevColorRoom, &QToolButton::clicked, this, [this]() {
        navigateRoomBy(-1);
    });

    _comboBoxColorRoom = new QComboBox(_roomPaletteGroup);
    _comboBoxColorRoom->setObjectName(QStringLiteral("comboBoxColorRoom"));
    _comboBoxColorRoom->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    _comboBoxColorRoom->setToolTip(
        tr("Choose Map Default or a specific Room Grid room to preview and live-edit its VIC-II colors"));
    connect(
        _comboBoxColorRoom,
        QOverload<int>::of(&QComboBox::currentIndexChanged),
        this,
        [this](int combo_index) {
            State* const state = getState();
            if (state == nullptr || _comboBoxColorRoom == nullptr || combo_index < 0) {
                return;
            }
            const int chosen_room = _comboBoxColorRoom->itemData(combo_index).toInt();
            if (chosen_room < 0) {
                state->setActiveRoomIndex(-1);
                return;
            }
            _ui->mapWidget->selectRoom(chosen_room, true);
        });

    _btnNextColorRoom = new QToolButton(_roomPaletteGroup);
    _btnNextColorRoom->setObjectName(QStringLiteral("btnNextColorRoom"));
    _btnNextColorRoom->setArrowType(Qt::RightArrow);
    _btnNextColorRoom->setFixedSize(22, 22);
    _btnNextColorRoom->setToolTip(tr("Next Room"));
    connect(_btnNextColorRoom, &QToolButton::clicked, this, [this]() {
        navigateRoomBy(+1);
    });

    picker_row->addWidget(_btnPrevColorRoom);
    picker_row->addWidget(_comboBoxColorRoom, 1);
    picker_row->addWidget(_btnNextColorRoom);
    group_layout->addLayout(picker_row);

    // Row 2: Status + compact Copy / Paste / Reset buttons
    auto* const action_row = new QHBoxLayout();
    action_row->setContentsMargins(0, 0, 0, 0);
    action_row->setSpacing(3);

    _labelRoomPaletteStatus = new QLabel(_roomPaletteGroup);
    _labelRoomPaletteStatus->setObjectName(QStringLiteral("labelRoomPaletteStatus"));
    _labelRoomPaletteStatus->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    QFont status_font = _labelRoomPaletteStatus->font();
    status_font.setPointSize(std::max(8, status_font.pointSize() - 1));
    _labelRoomPaletteStatus->setFont(status_font);

    const auto make_action_button = [this](const QString& label, const QString& object_name, const QString& tooltip) {
        auto* const button = new QToolButton(_roomPaletteGroup);
        button->setObjectName(object_name);
        button->setText(label);
        button->setAutoRaise(true);
        button->setToolTip(tooltip);
        QFont button_font = button->font();
        button_font.setPointSize(std::max(8, button_font.pointSize() - 1));
        button->setFont(button_font);
        return button;
    };

    _btnCopyRoomColors = make_action_button(
        tr("Copy"),
        QStringLiteral("btnCopyRoomColors"),
        tr("Copy active room VIC-II colors"));
    connect(_btnCopyRoomColors, &QToolButton::clicked, this, &MainWindow::copyCurrentRoomColors);

    _btnPasteRoomColors = make_action_button(
        tr("Paste"),
        QStringLiteral("btnPasteRoomColors"),
        tr("Paste copied VIC-II colors onto active room"));
    connect(_btnPasteRoomColors, &QToolButton::clicked, this, &MainWindow::pasteCurrentRoomColors);

    _btnResetRoomColors = make_action_button(
        tr("Reset"),
        QStringLiteral("btnResetRoomColors"),
        tr("Reset active room colors to Map/Base default"));
    connect(_btnResetRoomColors, &QToolButton::clicked, this, &MainWindow::resetCurrentRoomColors);

    action_row->addWidget(_labelRoomPaletteStatus, 1);
    action_row->addWidget(_btnCopyRoomColors);
    action_row->addWidget(_btnPasteRoomColors);
    action_row->addWidget(_btnResetRoomColors);
    group_layout->addLayout(action_row);

    _roomPaletteGroup->setVisible(false);
    _ui->verticalLayout_4->insertWidget(0, _roomPaletteGroup);
}

void MainWindow::syncRoomPaletteDockControls()
{
    if (_roomPaletteGroup == nullptr || _comboBoxColorRoom == nullptr) {
        return;
    }
    const State* const state = getState();
    const bool show_room_palette = (state != nullptr) && state->roomGrid().enabled;
    _roomPaletteGroup->setVisible(show_room_palette);
    if (!show_room_palette) {
        return;
    }

    const int room_count = state->roomCountForMap();
    const int active_room = state->activeRoomIndex();
    int custom_count = 0;
    for (const auto& [room_id, entry] : state->roomColorOverridesForMap()) {
        (void)room_id;
        if (entry.enabled) {
            ++custom_count;
        }
    }

    {
        const QSignalBlocker blocker(_comboBoxColorRoom);
        _comboBoxColorRoom->clear();
        const QString default_label = (custom_count > 0)
            ? tr("Map Default (%1 custom)").arg(custom_count)
            : tr("Map Default");
        _comboBoxColorRoom->addItem(default_label, -1);

        int target_combo_index = 0;
        if (room_count <= kMaxEnumeratedRoomComboItems) {
            for (int room_index = 0; room_index < room_count; ++room_index) {
                const bool has_custom = (state->roomColorOverride(-1, room_index) != nullptr);
                _comboBoxColorRoom->addItem(
                    has_custom
                        ? tr("Room R%1 (Custom)").arg(room_index)
                        : tr("Room R%1").arg(room_index),
                    room_index);
            }
            if (active_room >= 0 && active_room < room_count) {
                target_combo_index = active_room + 1;
            }
        } else {
            // Avoid O(room_count) UI population on huge room grids: list only
            // the active room plus up to `kMaxEnumeratedRoomComboItems` rooms
            // carrying custom color or bank overrides.
            const bool has_active_room = (active_room >= 0 && active_room < room_count);
            std::vector<int> listed_rooms;
            const State::RoomColorMap& color_overrides = state->roomColorOverridesForMap();
            const State::RoomBankMap& bank_overrides = state->roomBankOverridesForMap();
            listed_rooms.reserve(
                std::min<size_t>(
                    color_overrides.size() + bank_overrides.size() + 1U,
                    static_cast<size_t>(kMaxEnumeratedRoomComboItems)));
            for (const auto& [room_id, entry] : color_overrides) {
                if (entry.enabled && room_id >= 0 && room_id < room_count && room_id != active_room) {
                    listed_rooms.push_back(room_id);
                }
            }
            for (const auto& [room_id, bank_id] : bank_overrides) {
                (void)bank_id;
                if (room_id >= 0 && room_id < room_count && room_id != active_room) {
                    listed_rooms.push_back(room_id);
                }
            }
            std::sort(listed_rooms.begin(), listed_rooms.end());
            listed_rooms.erase(std::unique(listed_rooms.begin(), listed_rooms.end()), listed_rooms.end());

            const size_t max_override_items = static_cast<size_t>(
                std::max(0, kMaxEnumeratedRoomComboItems - (has_active_room ? 1 : 0)));
            if (listed_rooms.size() > max_override_items) {
                listed_rooms.resize(max_override_items);
            }
            if (has_active_room) {
                const auto insert_pos = std::lower_bound(listed_rooms.begin(), listed_rooms.end(), active_room);
                listed_rooms.insert(insert_pos, active_room);
            }

            for (const int room_index : listed_rooms) {
                const bool has_custom = (state->roomColorOverride(-1, room_index) != nullptr);
                _comboBoxColorRoom->addItem(
                    has_custom
                        ? tr("Room R%1 (Custom)").arg(room_index)
                        : tr("Room R%1").arg(room_index),
                    room_index);
                if (room_index == active_room) {
                    target_combo_index = _comboBoxColorRoom->count() - 1;
                }
            }
        }
        _comboBoxColorRoom->setCurrentIndex(target_combo_index);
    }

    const bool has_rooms = (room_count > 0);
    if (_btnPrevColorRoom != nullptr) {
        _btnPrevColorRoom->setEnabled(has_rooms);
    }
    if (_btnNextColorRoom != nullptr) {
        _btnNextColorRoom->setEnabled(has_rooms);
    }

    const bool room_selected = (active_room >= 0);
    const bool has_custom_override = room_selected
        && (state->roomColorOverride(-1, active_room) != nullptr);
    if (_labelRoomPaletteStatus != nullptr) {
        QFont status_font = _labelRoomPaletteStatus->font();
        status_font.setBold(has_custom_override);
        _labelRoomPaletteStatus->setFont(status_font);
        if (!room_selected) {
            _labelRoomPaletteStatus->setText(
                state->mapColorOverride().enabled
                    ? tr("Per-Map override")
                    : tr("Base palette"));
        } else if (has_custom_override) {
            _labelRoomPaletteStatus->setText(tr("Custom room"));
        } else {
            _labelRoomPaletteStatus->setText(tr("Inherited"));
        }
    }
    if (_btnCopyRoomColors != nullptr) {
        _btnCopyRoomColors->setEnabled(room_selected);
    }
    if (_btnPasteRoomColors != nullptr) {
        _btnPasteRoomColors->setEnabled(room_selected && _copiedRoomColors.has_value());
    }
    if (_btnResetRoomColors != nullptr) {
        _btnResetRoomColors->setEnabled(has_custom_override);
    }
}

void MainWindow::onActiveRoomContextChanged()
{
    State* const state = getState();
    const int selected_pen = (state != nullptr) ? state->getSelectedPen() : State::PEN_BACKGROUND;
    updateRoomActions();
    onColorPropertiesUpdated(selected_pen);
    repaintColorDock();
    _ui->tileEditorWidget->onColorPropertiesUpdated(selected_pen);
    _ui->tilesetWidget->update();
    _ui->charsetWidget->update();
    _ui->mapWidget->update();
}

void MainWindow::editRoomColors(int room_index)
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    int resolved_room = room_index;
    if (resolved_room < 0) {
        resolved_room = resolveCurrentRoomIndex(target_state.data());
    }
    MapPropertiesDialog dialog(target_state.data(), this, resolved_room);
    dialog.exec();
    updateRoomActions();
}

void MainWindow::selectCurrentRoom()
{
    const State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled) {
        return;
    }
    const int room_index = resolveCurrentRoomIndex(state);
    if (room_index < 0) {
        return;
    }
    if (_ui->mapWidget->selectRoom(room_index, false)) {
        const QRect room_rect = state->roomRect(room_index);
        showMessageOnStatusBar(
            tr("Selected Room R%1 (%2×%3 tiles)")
                .arg(room_index)
                .arg(room_rect.width())
                .arg(room_rect.height()));
    }
}

void MainWindow::promptGoToRoom()
{
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state) || !target_state->roomGrid().enabled) {
        return;
    }
    const int room_count = target_state->roomCountForMap();
    if (room_count <= 0) {
        return;
    }
    const int current_room = std::clamp(resolveCurrentRoomIndex(target_state.data()), 0, room_count - 1);
    int chosen_index = -1;
    if (room_count > kMaxEnumeratedRoomComboItems) {
        bool accepted = false;
        const int picked_room = QInputDialog::getInt(
            this,
            tr("Go to Room"),
            tr("Room index (0-%1):").arg(room_count - 1),
            current_room,
            0,
            room_count - 1,
            1,
            &accepted);
        if (!accepted || !isLiveSessionState(target_state)) {
            return;
        }
        chosen_index = picked_room;
    } else {
        QStringList items;
        items.reserve(room_count);
        for (int room_index = 0; room_index < room_count; ++room_index) {
            const bool has_custom = (target_state->roomColorOverride(-1, room_index) != nullptr);
            items.append(
                has_custom
                    ? tr("R%1 (Custom colors)").arg(room_index)
                    : tr("R%1").arg(room_index));
        }
        bool accepted = false;
        const QString chosen = QInputDialog::getItem(
            this,
            tr("Go to Room"),
            tr("Select room:"),
            items,
            current_room,
            false,
            &accepted);
        if (!accepted || !isLiveSessionState(target_state)) {
            return;
        }
        chosen_index = static_cast<int>(items.indexOf(chosen));
    }
    if (chosen_index >= 0 && _ui->mapWidget->selectRoom(chosen_index, true)) {
        showMessageOnStatusBar(tr("Jumped to Room R%1").arg(chosen_index));
        updateRoomActions();
    }
}

void MainWindow::navigateRoomBy(int delta)
{
    const State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled) {
        return;
    }
    const int room_count = state->roomCountForMap();
    if (room_count <= 0) {
        return;
    }
    const int active_room = state->activeRoomIndex();
    int next_room = 0;
    if (active_room < 0) {
        next_room = (delta >= 0) ? 0 : (room_count - 1);
    } else {
        next_room = (active_room + delta + room_count) % room_count;
    }
    if (_ui->mapWidget->selectRoom(next_room, true)) {
        showMessageOnStatusBar(tr("Room R%1 of %2").arg(next_room).arg(room_count));
        updateRoomActions();
    }
}

void MainWindow::copyCurrentRoomColors()
{
    const State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled) {
        return;
    }
    const int room_index = resolveCurrentRoomIndex(state);
    if (room_index < 0) {
        return;
    }
    State::RoomColorOverride copied;
    copied.enabled = true;
    for (int pen = 0; pen < State::PEN_MAX; ++pen) {
        copied.penColors[static_cast<size_t>(pen)] = state->effectivePenColorForRoom(pen, room_index);
    }
    _copiedRoomColors = copied;
    updateRoomActions();
    showMessageOnStatusBar(tr("Copied Room R%1 colors").arg(room_index));
}

void MainWindow::pasteCurrentRoomColors()
{
    State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled || !_copiedRoomColors.has_value()) {
        return;
    }
    const int room_index = resolveCurrentRoomIndex(state);
    if (room_index < 0) {
        return;
    }
    state->setRoomColorOverride(state->getMapIndex(), room_index, *_copiedRoomColors);
    updateRoomActions();
    showMessageOnStatusBar(tr("Pasted colors to Room R%1").arg(room_index));
}

void MainWindow::resetCurrentRoomColors()
{
    State* const state = getState();
    if (state == nullptr || !state->roomGrid().enabled) {
        return;
    }
    const int room_index = resolveCurrentRoomIndex(state);
    if (room_index < 0 || state->roomColorOverride(-1, room_index) == nullptr) {
        return;
    }
    State::RoomColorOverride disabled;
    disabled.enabled = false;
    state->setRoomColorOverride(state->getMapIndex(), room_index, disabled);
    updateRoomActions();
    showMessageOnStatusBar(tr("Reset Room R%1 colors to Map/Base default").arg(room_index));
}

void MainWindow::checkForUpdates()
{
    Preferences& preferences = Preferences::getInstance();
    if (preferences.getCheckUpdates() && preferences.getLastTimeUpdateCheck() >= 7) {
        AutoUpdater::getInstance().checkUpdate();
    }
}

void MainWindow::updateRecentFiles()
{
    const QStringList files = Preferences::getInstance().getRecentFiles();
    const int num_recent_files = std::min(static_cast<int>(files.size()), MAX_RECENT_FILES);

    for (int i = 0; i < num_recent_files; ++i) {
        const qsizetype list_index = static_cast<qsizetype>(i);
        _recentFiles[list_index]->setText(FileUtils::getShortNativePath(files[list_index]));
        _recentFiles[list_index]->setData(files[list_index]);
        _recentFiles[list_index]->setVisible(true);
        _recentFiles[list_index]->setEnabled(QFileInfo::exists(files[list_index]));
    }
    for (int j = num_recent_files; j < MAX_RECENT_FILES; ++j) {
        _recentFiles[static_cast<qsizetype>(j)]->setVisible(false);
    }
    _ui->menuRecentFiles->setEnabled(num_recent_files > 0);
    if (_welcomeWidget != nullptr) {
        _welcomeWidget->setRecentFiles(files);
    }
}

void MainWindow::setRecentFile(const QString& file_name)
{
    const QString canonical_file_path = QFileInfo(file_name).canonicalFilePath();
    if (canonical_file_path.isEmpty()) {
        return;
    }

    Preferences& preferences = Preferences::getInstance();
    QStringList files = preferences.getRecentFiles();
    files.removeAll(canonical_file_path);
    files.prepend(canonical_file_path);
    while (files.size() > static_cast<qsizetype>(MAX_RECENT_FILES)) {
        files.removeLast();
    }

    preferences.setRecentFiles(files);
    updateRecentFiles();
}

void MainWindow::openRecentFile(const QString& file_path)
{
    if (file_path.isEmpty()) {
        return;
    }
    if (!openFile(file_path)) {
        Preferences& preferences = Preferences::getInstance();
        QStringList files = preferences.getRecentFiles();
        files.removeAll(file_path);
        preferences.setRecentFiles(files);
        updateRecentFiles();
    }
}

void MainWindow::commitPendingMetadataEdits()
{
    if (_lineEditTileName != nullptr && _lineEditTileName->hasFocus()) {
        onTileNameEditingFinished();
    }
    if (_spinBoxTileTag != nullptr && _spinBoxTileTag->hasFocus()) {
        _spinBoxTileTag->interpretText();
    }
    if (_spinBoxMapX != nullptr && _spinBoxMapX->hasFocus()) {
        _spinBoxMapX->interpretText();
    }
    if (_spinBoxMapY != nullptr && _spinBoxMapY->hasFocus()) {
        _spinBoxMapY->interpretText();
    }
}

void MainWindow::setSessionFiles()
{
    QStringList raw_paths;
    for (const DocumentSession& session : _sessions) {
        if (session.state == nullptr) {
            continue;
        }

        QString filename = session.state->getSavedFilename();
        if (filename.isEmpty()) {
            filename = session.state->getLoadedFilename();
        }
        if (!filename.isEmpty()) {
            raw_paths.append(filename);
        }
    }

    Preferences::getInstance().setSessionFiles(FileUtils::filterSessionRestorePaths(raw_paths));
}

void MainWindow::activateRadioButtonIndex(int pen)
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    state->setSelectedPen(pen);
    syncPenSelectionControls(state);
}

void MainWindow::syncPenSelectionControls(const State* state)
{
    if (state == nullptr) {
        return;
    }

    const int pen = std::clamp(state->getSelectedPen(), 0, State::PEN_MAX - 1);

    const std::array<QAction*, State::PEN_MAX> actions = {
        _ui->actionBackground,
        _ui->actionMulti_Color_1,
        _ui->actionMulti_Color_2,
        _ui->actionForeground,
        _ui->actionBackground_3,
    };
    const std::array<QRadioButton*, State::PEN_MAX> radios = {
        _ui->radioButton_background,
        _ui->radioButton_multicolor1,
        _ui->radioButton_multicolor2,
        _ui->radioButton_foreground,
        _ui->radioButton_background3,
    };

    for (size_t i = 0U; i < actions.size(); ++i) {
        const QSignalBlocker action_blocker(actions[i]);
        actions[i]->setChecked(static_cast<int>(i) == pen);
    }

    for (size_t i = 0U; i < radios.size(); ++i) {
        const QSignalBlocker radio_blocker(radios[i]);
        radios[i]->setChecked(static_cast<int>(i) == pen);
    }
}

bool MainWindow::updatePenControls(State* state)
{
    if (state == nullptr) {
        return false;
    }

    const bool is_per_char_def = (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    const int tile_index = state->getTileIndex();
    const bool is_ecm = state->isExtendedColorMode();
    const bool is_bitmap = state->isBitmapMode();
    const bool is_bitmap_hires = state->isBitmapHiResMode();
    const bool enable_background_and_foreground = !is_bitmap_hires;
    const bool is_displayed_multicolor = is_per_char_def
        ? state->shouldBeDisplayedInMulticolorForCharInActiveRoom(state->getCharIndex())
        : state->shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
    const bool enable_multicolor_or_ecm_pens = is_displayed_multicolor || is_ecm || is_bitmap_hires;
    const bool show_background3 = !is_bitmap;

    _ui->radioButton_background->setVisible(enable_background_and_foreground);
    _ui->radioButton_background->setEnabled(enable_background_and_foreground);
    _ui->colorRectWidget_0->setVisible(enable_background_and_foreground);
    _ui->colorRectWidget_0->setEnabled(enable_background_and_foreground);
    _ui->actionBackground->setEnabled(enable_background_and_foreground);

    _ui->radioButton_foreground->setVisible(enable_background_and_foreground);
    _ui->radioButton_foreground->setEnabled(enable_background_and_foreground);
    _ui->colorRectWidget_1->setVisible(enable_background_and_foreground);
    _ui->colorRectWidget_1->setEnabled(enable_background_and_foreground);
    _ui->actionForeground->setEnabled(enable_background_and_foreground);

    _ui->radioButton_multicolor1->setVisible(true);
    _ui->radioButton_multicolor1->setEnabled(enable_multicolor_or_ecm_pens);
    _ui->radioButton_multicolor2->setVisible(true);
    _ui->radioButton_multicolor2->setEnabled(enable_multicolor_or_ecm_pens);
    _ui->colorRectWidget_2->setVisible(true);
    _ui->colorRectWidget_2->setEnabled(enable_multicolor_or_ecm_pens);
    _ui->colorRectWidget_3->setVisible(true);
    _ui->colorRectWidget_3->setEnabled(enable_multicolor_or_ecm_pens);
    _ui->actionMulti_Color_1->setEnabled(enable_multicolor_or_ecm_pens);
    _ui->actionMulti_Color_2->setEnabled(enable_multicolor_or_ecm_pens);

    _ui->radioButton_background3->setVisible(show_background3);
    _ui->radioButton_background3->setEnabled(is_ecm);
    _ui->colorRectWidget_4->setVisible(show_background3);
    _ui->colorRectWidget_4->setEnabled(is_ecm);
    _ui->actionBackground_3->setEnabled(is_ecm);

    const int selected_pen = state->getSelectedPen();
    const bool selected_pen_invalid = ((selected_pen == State::PEN_MULTICOLOR1 || selected_pen == State::PEN_MULTICOLOR2)
                                          && !enable_multicolor_or_ecm_pens)
        || (selected_pen == State::PEN_BACKGROUND3 && !is_ecm)
        || (is_bitmap_hires && (selected_pen == State::PEN_BACKGROUND || selected_pen == State::PEN_FOREGROUND));

    bool fell_back = false;
    if (selected_pen_invalid) {
        const int fallback_pen = is_bitmap_hires ? State::PEN_MULTICOLOR1 : State::PEN_FOREGROUND;
        state->setSelectedPen(fallback_pen);
        fell_back = true;
    }
    syncPenSelectionControls(state);
    return fell_back;
}

void MainWindow::updateTileTransformActions(const State* state)
{
    const std::array<QAction*, 8> spatial_actions = {
        _ui->actionFlipHorizontally,
        _ui->actionFlipVertically,
        _ui->actionShiftLeft,
        _ui->actionShiftRight,
        _ui->actionShiftUp,
        _ui->actionShiftDown,
        _actionReflectH,
        _actionReflectV,
    };

    if (state == nullptr) {
        _ui->actionRotate->setEnabled(false);
        const QString no_document_tip = tr("Open a project to transform tiles");
        SetActionTips(_ui->actionRotate, no_document_tip);
        for (QAction* action : spatial_actions) {
            if (action != nullptr) {
                action->setEnabled(false);
                SetActionTips(action, no_document_tip);
            }
        }
        return;
    }

    const int tile_index = state->getTileIndex();
    const bool has_aliased_sub_chars = state->hasAliasedSubChars(tile_index);
    const bool can_spatial_transform = !has_aliased_sub_chars;
    const bool can_rotate = state->canRotateTile(tile_index);

    _ui->actionRotate->setEnabled(can_rotate);
    for (QAction* action : spatial_actions) {
        if (action != nullptr) {
            action->setEnabled(can_spatial_transform);
        }
    }

    const QString aliased_tip = tr("Disabled: tile reuses the same character in multiple cells");
    if (can_rotate) {
        SetActionTips(_ui->actionRotate, tr("Rotate Character 90 degrees"));
    } else if (has_aliased_sub_chars) {
        SetActionTips(_ui->actionRotate, aliased_tip);
    } else if (state->getTileProperties().size.width() != state->getTileProperties().size.height()) {
        SetActionTips(_ui->actionRotate, tr("Disabled: Rotate requires a square tile"));
    } else if (state->shouldBeDisplayedInMulticolor2(tile_index)
        || state->isMulticolorMode()
        || state->isBitmapMulticolorMode()) {
        SetActionTips(_ui->actionRotate, tr("Disabled: Rotate is unavailable in Multicolor mode (2:1 pixels)"));
    } else {
        SetActionTips(_ui->actionRotate, tr("Disabled: Rotate is unavailable for this tile"));
    }

    if (can_spatial_transform) {
        SetActionTips(_ui->actionFlipHorizontally, tr("Flip Character horizontally"));
        SetActionTips(_ui->actionFlipVertically, tr("Flip character vertically"));
        SetActionTips(_ui->actionShiftLeft, tr("Shift one bit to the left"));
        SetActionTips(_ui->actionShiftRight, tr("Shift one bit to the right"));
        SetActionTips(_ui->actionShiftUp, tr("Shift Character Up"));
        SetActionTips(_ui->actionShiftDown, tr("Shift Character Down"));
        if (_actionReflectH != nullptr) {
            SetActionTips(_actionReflectH, tr("Reflect tile horizontally across vertical axis"));
        }
        if (_actionReflectV != nullptr) {
            SetActionTips(_actionReflectV, tr("Reflect tile vertically across horizontal axis"));
        }
    } else {
        for (QAction* action : spatial_actions) {
            if (action != nullptr) {
                SetActionTips(action, aliased_tip);
            }
        }
    }
}

void MainWindow::updateTileCompositionActions(const State* state)
{
    const bool is_arbitrary = (state != nullptr) && state->isArbitraryTileLayout();
    const int tile_count = (state != nullptr) ? state->maxTiles() : 0;
    const int max_allowed = (state != nullptr) ? state->maxAllowedTiles() : State::kMaxArbitraryTiles;

    _ui->actionAdd_Tile->setEnabled(is_arbitrary && tile_count < max_allowed);
    _ui->actionDuplicate_Tile->setEnabled(is_arbitrary && tile_count < max_allowed);
    _ui->actionDelete_Tile->setEnabled(is_arbitrary && tile_count > 1);
    _ui->actionDetach_Shared_Chars->setEnabled(is_arbitrary);
}

void MainWindow::updateToolsActions(const State* state)
{
    // Color RAM sorting requires active per-tile foreground colors; in `GLOBAL` and
    // `PER_CHAR` modes `_tileColors` is dormant.
    const bool supports_tile_color_sort = (state != nullptr)
        && (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE);

    _ui->actionSort_Tiles_By_Color->setEnabled(supports_tile_color_sort);
    if (supports_tile_color_sort) {
        SetActionTips(_ui->actionSort_Tiles_By_Color, tr("Sort tiles by Color RAM index (0..15)"));
    } else {
        SetActionTips(_ui->actionSort_Tiles_By_Color, tr("Requires Per-Tile foreground color mode"));
    }
}

void MainWindow::applyOptimization(
    State* target_state,
    const vchar64::AssetOptimizationOptions& options,
    const QString& undo_text)
{
    if (target_state == nullptr || findSessionByState(target_state) == nullptr) {
        return;
    }

    reportOptimizationStats(target_state->optimizeAssets(options, undo_text));
}

void MainWindow::applyOptimizationPlan(
    State* target_state,
    vchar64::AssetOptimizationPlan plan,
    const QString& undo_text)
{
    if (target_state == nullptr || findSessionByState(target_state) == nullptr) {
        return;
    }

    reportOptimizationStats(target_state->applyOptimizationPlan(std::move(plan), undo_text));
}

void MainWindow::reportOptimizationStats(const vchar64::AssetOptimizationStats& stats)
{
    if (!stats.changed) {
        showMessageOnStatusBar(tr("No changes needed."));
        return;
    }

    // Summarize every mutation applied (removed tiles/chars, sort, and layout conversion).
    QStringList parts;
    if (stats.unusedTilesRemoved > 0) {
        parts.append(tr("%1 unused tile(s) removed").arg(stats.unusedTilesRemoved));
    }
    if (stats.duplicateTilesRemoved > 0) {
        parts.append(tr("%1 duplicate tile(s) removed").arg(stats.duplicateTilesRemoved));
    }
    if (stats.unusedCharsRemoved > 0) {
        parts.append(tr("%1 unused char(s) removed").arg(stats.unusedCharsRemoved));
    }
    if (stats.duplicateCharsRemoved > 0) {
        parts.append(tr("%1 duplicate char(s) removed").arg(stats.duplicateCharsRemoved));
    }
    if (stats.tilesReordered) {
        parts.append(tr("tiles sorted"));
    }
    if (stats.convertedToArbitrary) {
        parts.append(tr("converted to Arbitrary layout"));
    }

    showMessageOnStatusBar(
        parts.isEmpty() ? tr("Optimization applied.") : parts.join(QStringLiteral(", ")));
}

void MainWindow::syncEditModeAction(const State* state)
{
    const QSignalBlocker blocker(_ui->actionEditMode_Compose);
    const bool is_arbitrary = (state != nullptr) && state->isArbitraryTileLayout();
    BigCharWidget* const editor = getBigcharWidget();
    if (!is_arbitrary && editor != nullptr && editor->editMode() == BigCharWidget::TILE_COMPOSE_MODE) {
        editor->setEditMode(BigCharWidget::PIXEL_PAINT_MODE);
    }
    _ui->actionEditMode_Compose->setEnabled(is_arbitrary);
    _ui->actionEditMode_Compose->setChecked(
        is_arbitrary && editor != nullptr && editor->editMode() == BigCharWidget::TILE_COMPOSE_MODE);
    if (_actionPixelFillMode != nullptr) {
        const QSignalBlocker fill_blocker(_actionPixelFillMode);
        _actionPixelFillMode->setEnabled(state != nullptr);
        _actionPixelFillMode->setChecked(
            state != nullptr && editor != nullptr && editor->editMode() == BigCharWidget::PIXEL_FILL_MODE);
    }
    if (_actionBrushSize2 != nullptr) {
        _actionBrushSize2->setEnabled(state != nullptr);
    }
}

void MainWindow::syncPaletteMenuActions()
{
    const std::array<QAction*, Palette::kPaletteCount> actions = {
        _ui->actionPalette_0,
        _ui->actionPalette_1,
        _ui->actionPalette_2,
        _ui->actionPalette_3,
        _ui->actionPalette_4,
        _ui->actionPalette_5,
    };
    const bool has_custom = Palette::hasCustomPalette();
    const int active_index = Palette::activePalette();
    for (size_t i = 0U; i < actions.size(); ++i) {
        const QSignalBlocker blocker(actions[i]);
        actions[i]->setChecked(!has_custom && static_cast<int>(i) == active_index);
    }
}

void MainWindow::activatePalette(int palette_index)
{
    const int clamped_index = std::clamp(palette_index, 0, Palette::kPaletteCount - 1);
    Palette::setActivePalette(clamped_index);
    Preferences::getInstance().setCustomVplPath(QString());
    syncPaletteMenuActions();

    _ui->dockWidget_colors->update();
    _ui->tilesetWidget->update();
    _ui->charsetWidget->update();
    _ui->tileEditorWidget->update();
    _ui->mapWidget->update();
}

void MainWindow::updateMenus()
{
    const bool has_documents = hasOpenDocuments();

    _ui->dockWidget_colors->setEnabled(has_documents);
    _ui->dockWidget_charset->setEnabled(has_documents);
    _ui->dockWidget_tileset->setEnabled(has_documents);
    _ui->dockWidget_tileEditor->setEnabled(has_documents);
    if (_mapWorkspaceWidget != nullptr) {
        _mapWorkspaceWidget->setEnabled(has_documents);
    }
    if (_centralStack != nullptr && _welcomeWidget != nullptr && _mapWorkspaceWidget != nullptr) {
        _centralStack->setCurrentWidget(has_documents ? _mapWorkspaceWidget : _welcomeWidget);
    }
    const std::array<QAction*, 4> zoom_actions = {
        _ui->actionZoom_In,
        _ui->actionZoom_Out,
        _ui->actionZoom_To_Fit,
        _ui->actionZoom_Actual_Size,
    };
    for (QAction* const zoom_action : zoom_actions) {
        zoom_action->setEnabled(has_documents);
    }
    if (_undoView != nullptr) {
        _undoView->setEnabled(has_documents);
    }

    _ui->menuTile->setEnabled(has_documents);
    _ui->actionFontKerning->setEnabled(has_documents);
    _ui->menuMap->setEnabled(has_documents);
    if (_actionEditTerrainSets != nullptr) {
        _actionEditTerrainSets->setEnabled(has_documents);
    }
    _ui->menuColors->setEnabled(has_documents);
    _ui->menuTools->setEnabled(has_documents);

    if (_spinBoxMapX != nullptr) {
        _spinBoxMapX->setEnabled(has_documents);
    }
    if (_spinBoxMapY != nullptr) {
        _spinBoxMapY->setEnabled(has_documents);
    }

    const std::array<QAction*, 10> actions = {
        _ui->actionExport,
        _ui->actionExportAs,
        _ui->actionExportAsImage,
        _ui->actionSave,
        _ui->actionSaveAs,
        _ui->actionClose,
        _ui->actionClose_All,
        _ui->actionCloneCurrentProject,
        _ui->actionCopy,
        _ui->actionCut,
    };
    for (QAction* action : actions) {
        if (action != nullptr) {
            action->setEnabled(has_documents);
        }
    }

    updatePasteActions();
    updateUndoRedoActions(getState());
    if (!has_documents) {
        updateTileTransformActions(nullptr);
        updateTileCompositionActions(nullptr);
        updateToolsActions(nullptr);
        syncEditModeAction(nullptr);
    } else {
        const State* const active_state = getState();
        updateTileCompositionActions(active_state);
        updateToolsActions(active_state);
        syncEditModeAction(active_state);
    }
    syncMapTabs();
    syncTerrainSelector(getState());
    syncEntityTypeSelector(getState());
    updateMapActions();
}

void MainWindow::updateUndoRedoActions(const State* state)
{
    const QUndoStack* const undo_stack = (state != nullptr) ? state->getUndoStack() : nullptr;
    const bool can_undo = (undo_stack != nullptr) && undo_stack->canUndo();
    const bool can_redo = (undo_stack != nullptr) && undo_stack->canRedo();

    _ui->actionUndo->setEnabled(can_undo);
    _ui->actionRedo->setEnabled(can_redo);

    const QString undo_text = can_undo ? undo_stack->undoText() : QString();
    const QString redo_text = can_redo ? undo_stack->redoText() : QString();

    const QString undo_label = undo_text.isEmpty() ? tr("Undo") : tr("Undo %1").arg(undo_text);
    const QString redo_label = redo_text.isEmpty() ? tr("Redo") : tr("Redo %1").arg(redo_text);

    _ui->actionUndo->setText(undo_label);
    _ui->actionUndo->setToolTip(undo_label);
    _ui->actionRedo->setText(redo_label);
    _ui->actionRedo->setToolTip(redo_label);
}

void MainWindow::updateWindowModifiedFlag()
{
    bool any_modified = false;
    for (const DocumentSession& session : _sessions) {
        if (session.state != nullptr && session.state->isModified()) {
            any_modified = true;
            break;
        }
    }
    syncDocumentTabs();
    setWindowModified(any_modified);
}

ZoomableView* MainWindow::activeZoomableView() const
{
    if (auto* const focused_view = dynamic_cast<ZoomableView*>(_lastFocusedEditorWidget.data())) {
        return focused_view;
    }
    // Nothing focused yet: the map is the primary canvas.
    return _ui->mapWidget;
}

void MainWindow::updateZoomStatus()
{
    if (_labelZoom == nullptr) {
        return;
    }
    const ZoomableView* const view = activeZoomableView();
    _labelZoom->setText(tr("Zoom: %1%").arg(qRound(view->zoomFactor() * 100.0)));
}

void MainWindow::syncMapToolOptionsBar(MapWidget::MapMode mode)
{
    if (_mapToolOptionsStack == nullptr) {
        return;
    }
    if (mode == MapWidget::TERRAIN_MODE) {
        _mapToolOptionsStack->setCurrentIndex(1);
        _mapToolOptionsStack->setVisible(true);
    } else if (mode == MapWidget::ENTITY_MODE) {
        _mapToolOptionsStack->setCurrentIndex(2);
        _mapToolOptionsStack->setVisible(true);
    } else if (mode == MapWidget::PAINT_MODE || mode == MapWidget::RECT_MODE || mode == MapWidget::FILL_MODE) {
        _mapToolOptionsStack->setCurrentIndex(0);
        _mapToolOptionsStack->setVisible(true);
    } else {
        _mapToolOptionsStack->setVisible(false);
    }
}

void MainWindow::setMapMode(MapWidget::MapMode mode)
{
    _ui->actionSelect_Mode->setChecked(mode == MapWidget::SELECT_MODE);
    _ui->actionPaint_Mode->setChecked(mode == MapWidget::PAINT_MODE);
    _ui->actionFill_Map->setChecked(mode == MapWidget::FILL_MODE);
    if (_actionRectMode != nullptr) {
        _actionRectMode->setChecked(mode == MapWidget::RECT_MODE);
    }
    if (_actionTerrainMode != nullptr) {
        _actionTerrainMode->setChecked(mode == MapWidget::TERRAIN_MODE);
    }
    if (_actionEntityMode != nullptr) {
        _actionEntityMode->setChecked(mode == MapWidget::ENTITY_MODE);
    }
    if (_actionTextMode != nullptr) {
        _actionTextMode->setChecked(mode == MapWidget::TEXT_MODE);
    }
    _ui->mapWidget->setMode(mode);
    syncMapToolOptionsBar(mode);
    if (mode == MapWidget::TERRAIN_MODE) {
        const State* const state = getState();
        if (state != nullptr && !state->hasTerrainSets()) {
            showMessageOnStatusBar(
                tr("No Terrain Sets defined yet — click 'Edit Terrain Sets...' to set up autotiling."));
        }
    }
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (!confirmSaveAllDocuments()) {
        event->ignore();
        return;
    }

    // Record open session paths after Save/Save As prompts finish so newly saved
    // projects are captured, and before tearing down _sessions.
    setSessionFiles();
    closeAllDocumentsWithoutPrompt();

    event->accept();
    saveSettings();
}

void MainWindow::changeEvent(QEvent* event)
{
    QMainWindow::changeEvent(event);
    if (event != nullptr
        && (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)) {
        applySymbolicIcons();
    }
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    if (_dropOverlay != nullptr && _dropOverlay->isVisible()) {
        _dropOverlay->setGeometry(rect());
    }
}

void MainWindow::keyPressEvent(QKeyEvent* event)
{
    if (event != nullptr && hasOpenDocuments() && FocusedTextInput() == nullptr
        && _ui->mapWidget->getMode() != MapWidget::TEXT_MODE
        && (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier)) == 0) {
        switch (event->key()) {
        case Qt::Key_V:
            setMapMode(MapWidget::SELECT_MODE);
            event->accept();
            return;
        case Qt::Key_B:
            setMapMode(MapWidget::PAINT_MODE);
            event->accept();
            return;
        case Qt::Key_R:
            setMapMode(MapWidget::RECT_MODE);
            event->accept();
            return;
        case Qt::Key_G:
            setMapMode(MapWidget::FILL_MODE);
            event->accept();
            return;
        case Qt::Key_A:
            setMapMode(MapWidget::TERRAIN_MODE);
            event->accept();
            return;
        case Qt::Key_N:
            setMapMode(MapWidget::ENTITY_MODE);
            event->accept();
            return;
        case Qt::Key_T:
            setMapMode(MapWidget::TEXT_MODE);
            _ui->mapWidget->setFocus();
            event->accept();
            return;
        case Qt::Key_M:
            setMaterialVisionEnabled(!_ui->mapWidget->isMaterialVisionEnabled());
            event->accept();
            return;
        case Qt::Key_S:
            selectSameTileInMap();
            event->accept();
            return;
        case Qt::Key_P:
            if (_actionPlayAnimations != nullptr) {
                _actionPlayAnimations->toggle();
            }
            event->accept();
            return;
        default:
            break;
        }
    }
    QMainWindow::keyPressEvent(event);
}

void MainWindow::applySymbolicIcons()
{
    using vchar64::icons::CreateSymbolicIcon;
    using vchar64::icons::Glyph;

    const QPalette current_palette = palette();
    const QColor normal_color = current_palette.color(QPalette::Active, QPalette::WindowText);
    const QColor disabled_color = current_palette.color(QPalette::Disabled, QPalette::WindowText);
    if (_lastIconNormalColor == normal_color && _lastIconDisabledColor == disabled_color) {
        return;
    }
    _lastIconNormalColor = normal_color;
    _lastIconDisabledColor = disabled_color;

    _ui->mainToolBar->setIconSize(QSize(18, 18));

    const QIcon save_icon = CreateSymbolicIcon(Glyph::SaveDocument, current_palette);
    const QIcon clear_icon = CreateSymbolicIcon(Glyph::Clear, current_palette);
    const QIcon grid_icon = CreateSymbolicIcon(Glyph::Grid, current_palette);

    _ui->actionEmptyProject->setIcon(CreateSymbolicIcon(Glyph::NewDocument, current_palette));
    _ui->actionOpen->setIcon(CreateSymbolicIcon(Glyph::OpenDocument, current_palette));
    _ui->actionSave->setIcon(save_icon);
    _ui->actionSaveAs->setIcon(save_icon);
    _ui->actionUndo->setIcon(CreateSymbolicIcon(Glyph::Undo, current_palette));
    _ui->actionRedo->setIcon(CreateSymbolicIcon(Glyph::Redo, current_palette));
    _ui->actionCut->setIcon(CreateSymbolicIcon(Glyph::Cut, current_palette));
    _ui->actionCopy->setIcon(CreateSymbolicIcon(Glyph::Copy, current_palette));
    _ui->actionPaste->setIcon(CreateSymbolicIcon(Glyph::Paste, current_palette));
    _ui->actionClearCharacter->setIcon(clear_icon);
    _ui->actionClear_Map->setIcon(clear_icon);
    _ui->actionClearRecentFiles->setIcon(clear_icon);
    _ui->actionSelect_Mode->setIcon(CreateSymbolicIcon(Glyph::SelectRect, current_palette));
    _ui->actionPaint_Mode->setIcon(CreateSymbolicIcon(Glyph::PaintBrush, current_palette));
    _ui->actionFill_Map->setIcon(CreateSymbolicIcon(Glyph::BucketFill, current_palette));
    if (_actionTextMode != nullptr) {
        _actionTextMode->setIcon(CreateSymbolicIcon(Glyph::TextCursor, current_palette));
    }
    _ui->actionToggle_MapGrid->setIcon(grid_icon);
    _ui->actionToggle_CharsetGrid->setIcon(grid_icon);
    _ui->actionToggle_TilesetGrid->setIcon(grid_icon);
    _ui->actionEditMode_Compose->setIcon(CreateSymbolicIcon(Glyph::ComposeTile, current_palette));
    if (_actionToggleMapScreenGrid != nullptr) {
        _actionToggleMapScreenGrid->setIcon(CreateSymbolicIcon(Glyph::ScreenGrid, current_palette));
    }
    if (_actionToggleMapMinimap != nullptr) {
        _actionToggleMapMinimap->setIcon(CreateSymbolicIcon(Glyph::Minimap, current_palette));
    }
    if (_actionRectMode != nullptr) {
        _actionRectMode->setIcon(CreateSymbolicIcon(Glyph::RectShape, current_palette));
    }
    if (_actionTerrainMode != nullptr) {
        _actionTerrainMode->setIcon(CreateSymbolicIcon(Glyph::TerrainBrush, current_palette));
    }
    if (_actionEditTerrainSets != nullptr) {
        _actionEditTerrainSets->setIcon(CreateSymbolicIcon(Glyph::TerrainBrush, current_palette));
    }
    if (_actionRandomStamp != nullptr) {
        _actionRandomStamp->setIcon(CreateSymbolicIcon(Glyph::RandomDice, current_palette));
    }
    if (_actionMaterialVision != nullptr) {
        _actionMaterialVision->setIcon(CreateSymbolicIcon(Glyph::MaterialVision, current_palette));
    }
    if (_actionPixelFillMode != nullptr) {
        _actionPixelFillMode->setIcon(CreateSymbolicIcon(Glyph::BucketFill, current_palette));
    }
    if (_actionBrushSize2 != nullptr) {
        _actionBrushSize2->setIcon(CreateSymbolicIcon(Glyph::BrushSize2, current_palette));
    }
    if (_actionEntityMode != nullptr) {
        _actionEntityMode->setIcon(CreateSymbolicIcon(Glyph::EntityPin, current_palette));
    }
    if (_actionToggleCrtPreview != nullptr) {
        _actionToggleCrtPreview->setIcon(CreateSymbolicIcon(Glyph::CrtScreen, current_palette));
    }
    if (_actionRunExternalCommand != nullptr) {
        _actionRunExternalCommand->setIcon(CreateSymbolicIcon(Glyph::PlayCommand, current_palette));
    }
    if (_actionPlayAnimations != nullptr) {
        _actionPlayAnimations->setIcon(CreateSymbolicIcon(Glyph::PlayAnim, current_palette));
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    // Only show the "copy" drop cursor and overlay when at least one dragged file
    // can be opened or imported.
    if (event->mimeData()->hasUrls()) {
        const QList<FileUtils::DroppedFile> files = FileUtils::classifyDroppedFiles(event->mimeData()->urls());
        if (!files.isEmpty()) {
            showDropOverlay(files);
            event->acceptProposedAction();
            return;
        }
    }
    hideDropOverlay();
    event->ignore();
}

void MainWindow::dragLeaveEvent(QDragLeaveEvent* event)
{
    hideDropOverlay();
    QMainWindow::dragLeaveEvent(event);
}

void MainWindow::dropEvent(QDropEvent* event)
{
    hideDropOverlay();
    const QList<FileUtils::DroppedFile> files = FileUtils::classifyDroppedFiles(
        event->mimeData()->urls());
    if (files.isEmpty()) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();

    // Defer processing until the drop completes: error boxes and import
    // dialogs are modal, and running them inside dropEvent() blocks the drag
    // source (Finder/Explorer) until they close.
    QTimer::singleShot(0, this, [this, files]() {
        processDroppedFiles(files);
    });
}

void MainWindow::showDropOverlay(const QList<FileUtils::DroppedFile>& files)
{
    if (_dropOverlay == nullptr) {
        _dropOverlay = new QLabel(this);
        _dropOverlay->setAlignment(Qt::AlignCenter);
        _dropOverlay->setAttribute(Qt::WA_TransparentForMouseEvents);
        _dropOverlay->setWordWrap(true);
        _dropOverlay->setStyleSheet(QStringLiteral(
            "QLabel {"
            "  background-color: rgba(20, 24, 32, 205);"
            "  color: #f0f4fa;"
            "  border: 2px dashed #95c3f4;"
            "  border-radius: 10px;"
            "  margin: 16px;"
            "  padding: 24px;"
            "  font-size: 16px;"
            "  font-weight: 600;"
            "}"));
    }

    QString summary;
    if (files.size() == 1) {
        const FileUtils::DroppedFile& file = files.first();
        const QString file_name = QFileInfo(file.path).fileName();
        switch (file.action) {
        case FileUtils::DropAction::Open:
            summary = tr("Drop to open file:\n%1").arg(file_name);
            break;
        case FileUtils::DropAction::ImportKoala:
            summary = tr("Drop to import Koala image:\n%1").arg(file_name);
            break;
        case FileUtils::DropAction::ImportViceSnapshot:
            summary = tr("Drop to import VICE snapshot:\n%1").arg(file_name);
            break;
        case FileUtils::DropAction::ImportImage:
            summary = tr("Drop to import image:\n%1").arg(file_name);
            break;
        case FileUtils::DropAction::ImportFont:
            summary = tr("Drop to import font:\n%1").arg(file_name);
            break;
        }
    } else {
        QStringList preview_names;
        const qsizetype limit = std::min<qsizetype>(files.size(), 3);
        for (qsizetype i = 0; i < limit; ++i) {
            preview_names.append(QFileInfo(files.at(i).path).fileName());
        }
        if (files.size() > limit) {
            preview_names.append(tr("...and %1 more").arg(files.size() - limit));
        }
        summary = tr("Drop to open or import %1 files:\n%2")
                      .arg(files.size())
                      .arg(preview_names.join(QStringLiteral("\n")));
    }

    _dropOverlay->setText(summary);
    _dropOverlay->setGeometry(rect());
    _dropOverlay->raise();
    _dropOverlay->show();
}

void MainWindow::hideDropOverlay()
{
    if (_dropOverlay != nullptr) {
        _dropOverlay->hide();
    }
}

void MainWindow::processDroppedFiles(const QList<FileUtils::DroppedFile>& files)
{
    // Bring the window forward so newly opened documents and import dialogs are
    // visible.
    raise();
    activateWindow();

    for (const FileUtils::DroppedFile& file : files) {
        switch (file.action) {
        case FileUtils::DropAction::Open:
            // Activates already-open documents, reports errors, and updates
            // recent files.
            openFile(file.path);
            break;
        case FileUtils::DropAction::ImportKoala:
            runImportKoalaDialog(file.path);
            break;
        case FileUtils::DropAction::ImportViceSnapshot:
            runImportVICEDialog(file.path);
            break;
        case FileUtils::DropAction::ImportImage:
            runImportImageDialog(file.path);
            break;
        case FileUtils::DropAction::ImportFont:
            runImportFontDialog(file.path);
            break;
        }
    }
}

// Opens ImportVICEDialog modally (optionally pre-loaded via drag-and-drop) and
// either adopts the finalized new-project State into an untitled DocumentSession
// or merges selected assets into the active State in one atomic Undo macro.
void MainWindow::runImportVICEDialog(const QString& preselected_path)
{
    const QPointer<State> target_state(getState());
    QString active_title;
    if (const DocumentSession* const session = findSessionByState(target_state.data())) {
        active_title = session->title;
    }

    ImportVICEDialog dialog(
        this,
        target_state.data(),
        active_title,
        preselected_path);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    if (dialog.selectedTarget() == ViceImportTarget::kNewProject) {
        std::unique_ptr<State> imported_state = dialog.takeImportedState();
        State* const raw_state = imported_state.get();
        if (adoptDocument(std::move(imported_state)) == nullptr) {
            return;
        }
        const QString filepath = dialog.getFilepath();
        setDocumentPathAndTitle(raw_state, QString(), QFileInfo(filepath).baseName());
        return;
    }

    if (!isLiveSessionState(target_state)) {
        return;
    }

    const vchar64::ViceMergePayload payload = dialog.takeMergePayload();
    const vchar64::ViceMergeSelection selection = dialog.mergeSelection();
    const vchar64::Result<vchar64::ImportReport> merge_result = vchar64::ApplyViceMergeToState(
        *target_state,
        payload,
        selection);
    if (!merge_result.isOk()) {
        QMessageBox::warning(
            this,
            tr("Import VICE Snapshot"),
            merge_result.errorMessage());
        return;
    }

    if (!merge_result.value().warnings.isEmpty()) {
        showMessageOnStatusBar(merge_result.value().warnings.join(QStringLiteral(" ")));
    } else {
        showMessageOnStatusBar(tr("Imported selected assets from VICE snapshot."));
    }
}

void MainWindow::runImportKoalaDialog(const QString& preselected_path)
{
    ImportKoalaDialog dialog(this);
    dialog.setFilepath(preselected_path);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    std::unique_ptr<State> imported_state = dialog.takeImportedState();
    State* const raw_state = imported_state.get();
    if (adoptDocument(std::move(imported_state)) == nullptr) {
        return;
    }

    const QString filepath = dialog.getFilepath();
    setDocumentPathAndTitle(raw_state, QString(), QFileInfo(filepath).baseName());
}

// Opens ImportImageDialog modally (optionally pre-loaded via drag-and-drop), transfers
// ownership of the converted State into an untitled DocumentSession on accept, and
// sets the tab title from the imported image filename without binding the source path.
void MainWindow::runImportImageDialog(const QString& preselected_path)
{
    ImportImageDialog dialog(this);
    dialog.setFilepath(preselected_path);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    std::unique_ptr<State> imported_state = dialog.takeImportedState();
    State* const raw_state = imported_state.get();
    if (adoptDocument(std::move(imported_state)) == nullptr) {
        return;
    }

    const QString filepath = dialog.getFilepath();
    setDocumentPathAndTitle(raw_state, QString(), QFileInfo(filepath).baseName());
}

// Runs ImportFontDialog modally (optionally pre-loaded via drag-and-drop) and adopts
// the converted State into an untitled DocumentSession. Leaves both State::_loadedFilename
// and session->filePath empty so session restore and Save As never reference a .ttf/.otf path.
void MainWindow::runImportFontDialog(const QString& preselected_path)
{
    ImportFontDialog dialog(this);
    if (!preselected_path.isEmpty()) {
        dialog.setFontFilepath(preselected_path);
    }
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    std::unique_ptr<State> imported_state = dialog.takeImportedState();
    State* const raw_state = imported_state.get();
    if (adoptDocument(std::move(imported_state)) == nullptr) {
        return;
    }

    setDocumentPathAndTitle(raw_state, QString(), dialog.documentTitle());
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (_observedModalWidget != nullptr
        && watched == _observedModalWidget
        && (event->type() == QEvent::Hide || event->type() == QEvent::Close)) {
        _observedModalWidget->removeEventFilter(this);
        disconnect(_observedModalWidgetConnection);
        _observedModalWidget.clear();
        scheduleDeferredExternalPathsFlush();
    }
    if (event->type() == QEvent::FocusIn
        && (watched == _ui->charsetWidget
            || watched == _ui->tilesetWidget
            || watched == _ui->tileEditorWidget
            || watched == _ui->mapWidget)) {
        _lastFocusedEditorWidget = qobject_cast<QWidget*>(watched);
        updateZoomStatus();
    }
    return QMainWindow::eventFilter(watched, event);
}

BigCharWidget* MainWindow::getBigcharWidget() const
{
    return hasOpenDocuments() ? _ui->tileEditorWidget : nullptr;
}

State* MainWindow::getState() const
{
    if (_activeRelay != nullptr && _activeRelay->activeState() != nullptr) {
        if (findSessionByState(_activeRelay->activeState()) != nullptr) {
            return _activeRelay->activeState();
        }
    }
    return nullptr;
}

State::CopyRange MainWindow::copySelectionToClipboard(const State* state)
{
    State::CopyRange copy_range { };
    copy_range.offset = -1;
    if (state == nullptr) {
        return copy_range;
    }

    if (_lastFocusedEditorWidget == _ui->charsetWidget) {
        _ui->charsetWidget->getSelectionRange(&copy_range);
    } else if (_lastFocusedEditorWidget == _ui->tilesetWidget) {
        _ui->tilesetWidget->getSelectionRange(&copy_range);
    } else if (_lastFocusedEditorWidget == _ui->mapWidget) {
        _ui->mapWidget->getSelectionRange(&copy_range);
    } else {
        copy_range.offset = state->getTileIndex();
        copy_range.blockSize = 1;
        copy_range.count = 1;
        copy_range.skip = 0;
        copy_range.sourceRowWidth = 1;
        copy_range.type = State::CopyRange::TILES;
        copy_range.tileProperties = state->getTileProperties();
        copy_range.bufferSize = static_cast<int>(state->getCharsetBuffer().size())
            + static_cast<int>(state->getTileColors().size());
    }

    const ClipboardPayload payload = ClipboardCodec::fromStateSelection(*state, copy_range);
    const QByteArray encoded = ClipboardCodec::serialize(payload);

    if (copy_range.type == State::CopyRange::MAP) {
        const int source_bank = state->effectiveBankForCell(_ui->mapWidget->getCursorCoord());
        _lastCopiedMapSourceState = state;
        _lastCopiedMapBank = source_bank;
        _lastCopiedMapBankName = state->bankName(source_bank);
        _lastCopiedMapPayload = encoded;
    } else {
        _lastCopiedMapSourceState.clear();
        _lastCopiedMapBank = -1;
        _lastCopiedMapBankName.clear();
        _lastCopiedMapPayload.clear();
    }

    auto* mime_data = new QMimeData();
    mime_data->setData(QString::fromLatin1(ClipboardCodec::kMimeType), encoded);
    if (QClipboard* const clipboard = QApplication::clipboard()) {
        clipboard->setMimeData(mime_data);
    } else {
        delete mime_data;
    }

    onClipboardDataChanged();
    return copy_range;
}

bool MainWindow::hasValidClipboardPayload() const
{
    const QClipboard* const clipboard = QApplication::clipboard();
    if (clipboard == nullptr) {
        return false;
    }

    const QMimeData* const mime_data = clipboard->mimeData();
    return mime_data != nullptr
        && mime_data->hasFormat(QString::fromLatin1(ClipboardCodec::kMimeType));
}

void MainWindow::pasteFromClipboard(bool tile_refs_only)
{
    if (QLineEdit* const text_input = FocusedTextInput()) {
        if (!tile_refs_only) {
            text_input->paste();
        }
        return;
    }

    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const QClipboard* const clipboard = QApplication::clipboard();
    const QMimeData* const mime_data = (clipboard != nullptr) ? clipboard->mimeData() : nullptr;
    if (mime_data == nullptr || !mime_data->hasFormat(QString::fromLatin1(ClipboardCodec::kMimeType))) {
        QApplication::beep();
        showMessageOnStatusBar(tr("Clipboard does not contain valid VChar64 data"));
        return;
    }

    const QByteArray raw_bytes = mime_data->data(QString::fromLatin1(ClipboardCodec::kMimeType));
    const vchar64::Result<ClipboardPayload> decoded = ClipboardCodec::deserialize(raw_bytes);
    if (!decoded.isOk()) {
        qWarning() << "Rejected clipboard payload:" << decoded.errorMessage();
        QApplication::beep();
        showMessageOnStatusBar(tr("Clipboard does not contain valid VChar64 data"));
        return;
    }

    const ClipboardPayload& payload = decoded.value();
    const State::CopyRange range = payload.toCopyRange();

    if (tile_refs_only) {
        if (range.type != State::CopyRange::TILES) {
            QApplication::beep();
            showMessageOnStatusBar(tr("Paste Tile References Only requires copied tiles"));
            return;
        }
        if (!state->isArbitraryTileLayout()) {
            QApplication::beep();
            showMessageOnStatusBar(tr("Paste Tile References Only is only available in Arbitrary tile layout"));
            return;
        }
    }

    const bool target_accepts_chars_or_tiles = (_lastFocusedEditorWidget == nullptr
        || _lastFocusedEditorWidget == _ui->charsetWidget
        || _lastFocusedEditorWidget == _ui->tilesetWidget
        || qobject_cast<BigCharWidget*>(_lastFocusedEditorWidget.data()) != nullptr);
    const bool target_accepts_map = (_lastFocusedEditorWidget == _ui->mapWidget);
    const bool compatible_destination = ((range.type == State::CopyRange::CHARS || range.type == State::CopyRange::TILES)
                                            && target_accepts_chars_or_tiles)
        || (range.type == State::CopyRange::MAP && target_accepts_map);
    if (!compatible_destination) {
        QApplication::beep();
        if (range.type == State::CopyRange::MAP) {
            showMessageOnStatusBar(tr("Cannot paste map cells outside the Map view"));
        } else {
            showMessageOnStatusBar(tr("Cannot paste chars/tiles into the Map view"));
        }
        return;
    }

    if (range.type == State::CopyRange::TILES
        && state->getTileProperties().size != range.tileProperties.size) {
        QApplication::beep();
        QMessageBox warning_box(
            QMessageBox::Warning,
            tr("Application"),
            tr("Could not paste tiles when their sizes are different. Change the tile properties to {%1, %2}")
                .arg(range.tileProperties.size.width())
                .arg(range.tileProperties.size.height()),
            QMessageBox::Ok,
            this);
        warning_box.exec();
        return;
    }

    if (range.type == State::CopyRange::MAP) {
        if (payload.mapCells.empty()) {
            return;
        }
        const int target_bank = state->effectiveBankForCell(_ui->mapWidget->getCursorCoord());
        state->paste(_ui->mapWidget->getCursorPos(), payload);
        if (state->bankCount() > 1
            && _lastCopiedMapSourceState == state
            && _lastCopiedMapBank >= 0
            && target_bank != _lastCopiedMapBank) {
            const QString source_bank_name = (_lastCopiedMapBank < state->bankCount())
                ? state->bankName(_lastCopiedMapBank)
                : _lastCopiedMapBankName;
            showMessageOnStatusBar(
                tr("Pasted raw tile indices from %1 into %2")
                    .arg(source_bank_name, state->bankName(target_bank)));
        }
        return;
    }

    if (range.type == State::CopyRange::TILES) {
        state->paste(state->getTileIndex(), payload, tile_refs_only);
        return;
    }

    const int paste_char_pos = (_lastFocusedEditorWidget == _ui->charsetWidget)
        ? _ui->charsetWidget->getCursorPos()
        : state->getCharIndex();
    state->paste(paste_char_pos, payload);
}

void MainWindow::updatePasteActions()
{
    const bool has_payload = hasOpenDocuments() && hasValidClipboardPayload();
    _ui->actionPaste->setEnabled(has_payload);
    if (_actionPasteTileRefsOnly != nullptr) {
        const State* const state = getState();
        _actionPasteTileRefsOnly->setEnabled(has_payload && state != nullptr && state->isArbitraryTileLayout());
    }
}

void MainWindow::on_actionExit_triggered()
{
    close();
}

void MainWindow::on_actionOpen_triggered()
{
    Preferences& preferences = Preferences::getInstance();
    const QString filters = tr(
        "All supported files (*.vchar64proj *.raw *.bin *.fnt *.prg *.64c *.ctm);;"
        "VChar64 Project (*.vchar64proj);;"
        "Raw (*.raw *.bin *.fnt);;"
        "PRG (*.prg *.64c);;"
        "CharPad (*.ctm);;"
        "All files (*)");
    const QStringList filter_list = filters.split(QStringLiteral(";;"));
    QString filter = preferences.getLastUsedOpenFilter();
    if (!filter_list.contains(filter)) {
        filter = filter_list.first();
    }

    const QString selected_file = QFileDialog::getOpenFileName(
        this,
        tr("Select File"),
        preferences.getLastDirectory(Preferences::FileDialogKind::Project),
        filters,
        &filter);

    if (!selected_file.isEmpty()) {
        preferences.setLastUsedOpenFilter(filter);
        openFile(selected_file);
    }
}

bool MainWindow::on_actionSaveAs_triggered()
{
    return saveAsDocument(getState());
}

void MainWindow::on_actionExport_triggered()
{
    commitPendingMetadataEdits();
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const QString exported_filename = state->getExportedFilename();
    if (exported_filename.isEmpty()) {
        on_actionExportAs_triggered();
        return;
    }

    const vchar64::Result<void> export_result = state->export_();
    if (export_result.isOk()) {
        statusBar()->showMessage(tr("Export: Ok"), 2000);
    } else {
        statusBar()->showMessage(tr("Export: Error"), 2000);
        QApplication::beep();
        QMessageBox::warning(
            this,
            tr("Application"),
            tr("Error exporting file: ") + exported_filename + QStringLiteral("\n") + export_result.errorMessage(),
            QMessageBox::Ok);
    }
}

void MainWindow::on_actionExportAs_triggered()
{
    commitPendingMetadataEdits();
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    ExportDialog dialog(target_state.data(), this);
    dialog.exec();
}

void MainWindow::on_actionExportAsImage_triggered()
{
    commitPendingMetadataEdits();
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }
    ExportImageDialog dialog(target_state.data(), this);
    dialog.exec();
}

void MainWindow::on_actionCut_triggered()
{
    if (QLineEdit* const text_input = FocusedTextInput()) {
        text_input->cut();
        return;
    }

    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const State::CopyRange range = copySelectionToClipboard(state);
    if (range.offset != -1) {
        state->cut(range);
    }
}

void MainWindow::on_actionCopy_triggered()
{
    if (QLineEdit* const text_input = FocusedTextInput()) {
        text_input->copy();
        return;
    }

    State* const state = getState();
    if (state == nullptr) {
        return;
    }
    static_cast<void>(copySelectionToClipboard(state));
}

void MainWindow::on_actionPaste_triggered()
{
    pasteFromClipboard(false);
}

void MainWindow::on_actionReportBug_triggered()
{
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/ricardoquesada/vchar64/issues")));
}

void MainWindow::on_actionAbout_triggered()
{
    AboutDialog about_dialog(this);
    about_dialog.exec();
}

void MainWindow::on_actionAboutQt_triggered()
{
    QApplication::aboutQt();
}

void MainWindow::on_actionClearRecentFiles_triggered()
{
    Preferences::getInstance().setRecentFiles(QStringList());
    updateRecentFiles();
}

void MainWindow::on_actionTilesProperties_triggered()
{
    const QPointer<State> target_state(getState());
    if (isLiveSessionState(target_state)) {
        TilePropertiesDialog dialog(target_state.data(), this);
        dialog.exec();
    }
}

void MainWindow::on_actionFontKerning_triggered()
{
    const QPointer<State> target_state(getState());
    if (isLiveSessionState(target_state)) {
        FontKerningDialog dialog(target_state.data(), this);
        dialog.exec();
    }
}

void MainWindow::on_actionEditMode_Compose_toggled(bool checked)
{
    const State* const state = getState();
    BigCharWidget* const editor = getBigcharWidget();
    if (editor == nullptr) {
        return;
    }

    const bool can_compose = (state != nullptr) && state->isArbitraryTileLayout();
    editor->setEditMode(
        (checked && can_compose)
            ? BigCharWidget::TILE_COMPOSE_MODE
            : BigCharWidget::PIXEL_PAINT_MODE);
    syncEditModeAction(state);
}

void MainWindow::on_actionAdd_Tile_triggered()
{
    if (State* const state = getState()) {
        state->tileAdd();
    }
}

void MainWindow::on_actionDuplicate_Tile_triggered()
{
    if (State* const state = getState()) {
        state->tileDuplicate(state->getTileIndex());
    }
}

void MainWindow::on_actionDelete_Tile_triggered()
{
    if (State* const state = getState()) {
        state->tileDelete(state->getTileIndex());
    }
}

void MainWindow::on_actionDetach_Shared_Chars_triggered()
{
    if (State* const state = getState()) {
        const int detached_count = state->tileDetachSharedChars(state->getTileIndex());
        if (detached_count > 0) {
            showMessageOnStatusBar(tr("Detached %1 shared character(s)").arg(detached_count));
        } else {
            showMessageOnStatusBar(tr("No shared characters to detach"));
        }
    }
}

void MainWindow::on_actionUndo_triggered()
{
    if (QLineEdit* const text_input = FocusedTextInput(); text_input != nullptr && text_input->isUndoAvailable()) {
        text_input->undo();
        return;
    }
    if (State* const state = getState()) {
        state->undo();
    }
}

void MainWindow::on_actionRedo_triggered()
{
    if (QLineEdit* const text_input = FocusedTextInput(); text_input != nullptr && text_input->isRedoAvailable()) {
        text_input->redo();
        return;
    }
    if (State* const state = getState()) {
        state->redo();
    }
}

void MainWindow::on_actionDocumentation_triggered()
{
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://retro.moe/vchar64/")));
}

void MainWindow::on_actionExamples_triggered()
{
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://retro.moe/vchar64/examples/")));
}

void MainWindow::on_actionNext_Tile_triggered()
{
    commitPendingMetadataEdits();
    int value = _spinBoxTileIndex->value() + 1;
    if (value > _spinBoxTileIndex->maximum()) {
        value = 0;
    }
    _spinBoxTileIndex->setValue(value);
}

void MainWindow::on_actionPrevious_Tile_triggered()
{
    commitPendingMetadataEdits();
    int value = _spinBoxTileIndex->value() - 1;
    if (value < 0) {
        value = _spinBoxTileIndex->maximum();
    }
    _spinBoxTileIndex->setValue(value);
}

void MainWindow::on_actionImportVICESnapshot_triggered()
{
    runImportVICEDialog(QString());
}

void MainWindow::on_actionReset_Layout_triggered()
{
    showMaximized();
    applyLayoutPreset(kLayoutPresetMapEditing);
    // Re-apply dock proportions after the window finishes maximizing so the
    // Tile Inspector auto-fits the full maximized height.
    QTimer::singleShot(0, this, [this]() {
        applyLayoutPreset(kLayoutPresetMapEditing);
    });
}

void MainWindow::on_actionZoom_In_triggered()
{
    if (ZoomableView* const view = activeZoomableView()) {
        view->zoomIn();
    }
}

void MainWindow::on_actionZoom_Out_triggered()
{
    if (ZoomableView* const view = activeZoomableView()) {
        view->zoomOut();
    }
}

void MainWindow::on_actionZoom_To_Fit_triggered()
{
    if (ZoomableView* const view = activeZoomableView()) {
        view->zoomToFit();
    }
}

void MainWindow::on_actionZoom_Actual_Size_triggered()
{
    if (ZoomableView* const view = activeZoomableView()) {
        view->zoomToActualSize();
    }
}

void MainWindow::onMapSelectionSizeChanged(QSize selection_size)
{
    if (_labelSelection == nullptr) {
        return;
    }
    // Only multi-cell selections are interesting; a single cell is just the cursor.
    const bool show_selection = selection_size.isValid()
        && (selection_size.width() > 1 || selection_size.height() > 1);
    _labelSelection->setVisible(show_selection);
    if (show_selection) {
        _labelSelection->setText(tr("Selection: %1×%2").arg(selection_size.width()).arg(selection_size.height()));
    }
}

void MainWindow::on_actionClose_triggered()
{
    if (_documentTabBar != nullptr) {
        static_cast<void>(closeDocument(_documentTabBar->currentIndex()));
    }
}

void MainWindow::on_actionClose_All_triggered()
{
    static_cast<void>(closeAllDocuments());
}

void MainWindow::on_actionServerConnection_triggered()
{
    ServerPreview* const preview = ServerPreview::getInstance();
    if (preview->isConnected() || preview->isConnecting()) {
        preview->disconnectPreview();
        return;
    }

    ServerConnectDialog dialog(this);
    if (dialog.exec() == QDialog::Accepted) {
        const QString ip_address = dialog.getIPAddress();
        _previewErrorActive = false;
        _ui->actionServerConnection->setText(tr("Cancel Connection"));
        preview->setActiveState(getState());
        showMessageOnStatusBar(tr("Connecting to %1...").arg(ip_address));
        preview->connectPreview(ip_address);
    }
}

void MainWindow::on_actionImportKoalaImage_triggered()
{
    runImportKoalaDialog(QString());
}

void MainWindow::on_actionImportBinary_triggered()
{
    ImportBinaryDialog dialog(this);
    dialog.exec();
}

void MainWindow::onCharMaterialSpinBoxChanged(int material)
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const int char_index = state->getCharIndex();
    const uint8_t clamped_material = static_cast<uint8_t>(
        std::clamp(material, 0, static_cast<int>(State::kMaxCharMaterial)));
    if (state->getCharMaterial(char_index) != clamped_material) {
        state->setCharMaterial(char_index, clamped_material);
    }
}

void MainWindow::onTileTagSpinBoxChanged(int tag)
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const int tile_index = state->getTileIndex();
    const uint8_t clamped_tag = static_cast<uint8_t>(std::clamp(tag, 0, 255));
    if (state->getTileTag(tile_index) != clamped_tag) {
        state->setTileTag(tile_index, clamped_tag);
    }
}

void MainWindow::onTileNameEditingFinished()
{
    State* const state = getState();
    if (state == nullptr || _lineEditTileName == nullptr) {
        return;
    }

    const int tile_index = state->getTileIndex();
    const QString edited_name = _lineEditTileName->text();
    if (state->getTileName(tile_index) != edited_name) {
        state->setTileName(tile_index, edited_name);
    }
    // Re-sync in case State::setTileName() sanitized non-ASCII characters.
    syncTilesetMetadataControls(state);
}

void MainWindow::on_actionMap_Properties_triggered()
{
    commitPendingMetadataEdits();
    const QPointer<State> target_state(getState());
    if (isLiveSessionState(target_state)) {
        const int initial_room = (target_state->activeRoomIndex() >= 0)
            ? target_state->activeRoomIndex()
            : _ui->mapWidget->currentRoomIndex();
        MapPropertiesDialog dialog(target_state.data(), this, initial_room);
        dialog.exec();
        updateRoomActions();
    }
}

void MainWindow::on_actionAdd_Map_triggered()
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }
    if (!state->canAddMap()) {
        statusBar()->showMessage(
            tr("Cannot add map: limit of %1 maps or 64 MiB total cells reached.").arg(State::kMaxMaps),
            4000);
        return;
    }

    state->mapAdd();
}

void MainWindow::on_actionDuplicate_Map_triggered()
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }
    if (!state->canAddMap()) {
        statusBar()->showMessage(
            tr("Cannot duplicate map: limit of %1 maps or 64 MiB total cells reached.").arg(State::kMaxMaps),
            4000);
        return;
    }

    state->mapDuplicate();
}

void MainWindow::on_actionDelete_Map_triggered()
{
    State* const state = getState();
    if (state == nullptr || state->getMapCount() <= 1) {
        return;
    }

    state->mapDelete();
}

void MainWindow::on_actionNext_Map_triggered()
{
    commitPendingMetadataEdits();
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const int map_count = state->getMapCount();
    if (map_count <= 1) {
        return;
    }

    state->setMapIndex((state->getMapIndex() + 1) % map_count);
}

void MainWindow::on_actionPrevious_Map_triggered()
{
    commitPendingMetadataEdits();
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const int map_count = state->getMapCount();
    if (map_count <= 1) {
        return;
    }

    state->setMapIndex((state->getMapIndex() + map_count - 1) % map_count);
}

void MainWindow::onMapSizeUpdated()
{
    const State* const state = getState();
    if (state == nullptr) {
        updateMapActions();
        return;
    }

    if (_spinBoxMapX != nullptr && _spinBoxMapY != nullptr) {
        const QSize map_size = state->getMapSize();
        const QSignalBlocker width_blocker(_spinBoxMapX);
        const QSignalBlocker height_blocker(_spinBoxMapY);
        _spinBoxMapX->setValue(map_size.width());
        _spinBoxMapY->setValue(map_size.height());
    }

    syncMapTabs();
    syncTerrainSelector(getState());
    syncEntityTypeSelector(getState());
    updateMapActions();
}

void MainWindow::on_actionClear_Map_triggered()
{
    if (State* const state = getState()) {
        state->mapClear(state->getTileIndex());
    }
}

void MainWindow::on_actionCloneCurrentProject_triggered()
{
    commitPendingMetadataEdits();
    const State* const current_state = getState();
    if (current_state == nullptr) {
        return;
    }

    auto new_state = std::make_unique<State>();
    new_state->copyState(*current_state);
    State* const raw_state = new_state.get();
    adoptDocument(std::move(new_state));
    setDocumentPathAndTitle(raw_state, QString(), tr("(untitled)"));
}

void MainWindow::on_actionPreferences_triggered()
{
    PreferencesDialog dialog(this, PreferencesDialog::Tab::General);
    dialog.exec();
}

void MainWindow::on_actionOptimize_Compress_triggered()
{
    commitPendingMetadataEdits();
    const QPointer<State> target_state(getState());
    if (!isLiveSessionState(target_state)) {
        return;
    }

    OptimizeDialog dialog(target_state.data(), this);
    if (dialog.exec() == QDialog::Accepted && isLiveSessionState(target_state)) {
        if (std::optional<vchar64::AssetOptimizationPlan> plan = dialog.takePlannedResult();
            plan.has_value()) {
            applyOptimizationPlan(target_state.data(), std::move(*plan), tr("Optimize Assets"));
        } else {
            applyOptimization(target_state.data(), dialog.options(), tr("Optimize Assets"));
        }
    }
}

MainWindow::DocumentSession* MainWindow::findSessionByState(const State* target_state) noexcept
{
    const int index = findSessionIndexByState(target_state);
    return (index >= 0) ? &_sessions[static_cast<size_t>(index)] : nullptr;
}

const MainWindow::DocumentSession* MainWindow::findSessionByState(
    const State* target_state) const noexcept
{
    const int index = findSessionIndexByState(target_state);
    return (index >= 0) ? &_sessions[static_cast<size_t>(index)] : nullptr;
}

int MainWindow::findSessionIndexByState(const State* target_state) const noexcept
{
    if (target_state == nullptr) {
        return -1;
    }

    for (int index = 0; index < static_cast<int>(_sessions.size()); ++index) {
        if (_sessions[static_cast<size_t>(index)].state.get() == target_state) {
            return index;
        }
    }
    return -1;
}

bool MainWindow::hasOpenDocuments() const noexcept
{
    return !_sessions.empty();
}

bool MainWindow::isLiveSessionState(const QPointer<State>& target_state) const noexcept
{
    return !target_state.isNull() && findSessionByState(target_state.data()) != nullptr;
}

void MainWindow::watchActiveModalWidget(QWidget* modal_widget)
{
    if (modal_widget == nullptr || _observedModalWidget == modal_widget) {
        return;
    }
    if (_observedModalWidget != nullptr) {
        _observedModalWidget->removeEventFilter(this);
        disconnect(_observedModalWidgetConnection);
    }
    _observedModalWidget = modal_widget;
    modal_widget->installEventFilter(this);
    _observedModalWidgetConnection = connect(
        modal_widget,
        &QObject::destroyed,
        this,
        [this]() {
            _observedModalWidget.clear();
            scheduleDeferredExternalPathsFlush();
        });
}

void MainWindow::scheduleDeferredExternalPathsFlush()
{
    if (_deferredExternalPathsFlushScheduled || _deferredExternalPaths.isEmpty()) {
        return;
    }
    _deferredExternalPathsFlushScheduled = true;
    QTimer::singleShot(0, this, [this]() {
        _deferredExternalPathsFlushScheduled = false;
        flushDeferredExternalPaths();
    });
}

void MainWindow::flushDeferredExternalPaths()
{
    if (_isShuttingDown || _deferredExternalPaths.isEmpty()) {
        return;
    }
    if (QWidget* const active_modal = QApplication::activeModalWidget(); active_modal != nullptr) {
        watchActiveModalWidget(active_modal);
        return;
    }
    if (_observedModalWidget != nullptr) {
        _observedModalWidget->removeEventFilter(this);
        disconnect(_observedModalWidgetConnection);
        _observedModalWidget.clear();
    }
    QStringList queued_paths;
    queued_paths.swap(_deferredExternalPaths);
    static_cast<void>(openExternalPaths(queued_paths));
}
