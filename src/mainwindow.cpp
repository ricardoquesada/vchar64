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
#include <QClipboard>
#include <QCloseEvent>
#include <QColor>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QList>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMimeData>
#include <QObject>
#include <QPoint>
#include <QRadioButton>
#include <QRect>
#include <QScreen>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QTabBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUndoStack>
#include <QUndoView>
#include <QUrl>
#include <QVariant>
#include <QWidget>

#include "aboutdialog.h"
#include "autoupdater.h"
#include "bigcharwidget.h"
#include "charsetwidget.h"
#include "colorrectwidget.h"
#include "core/assetoptimizer.h"
#include "core/clipboardcodec.h"
#include "core/indexformat.h"
#include "core/result.h"
#include "exportdialog.h"
#include "exportimagedialog.h"
#include "fileutils.h"
#include "importbinarydialog.h"
#include "importimagedialog.h"
#include "importkoaladialog.h"
#include "importvicedialog.h"
#include "mappropertiesdialog.h"
#include "mapwidget.h"
#include "optimizedialog.h"
#include "palette.h"
#include "palettewidget.h"
#include "preferences.h"
#include "preferencesdialog.h"
#include "preview/ilivepreviewsink.h"
#include "scrollareazoomcontroller.h"
#include "serverconnectdialog.h"
#include "serverpreview.h"
#include "state.h"
#include "tilepropertiesdialog.h"
#include "tilesetwidget.h"
#include "ui/activedocumentrelay.h"
#include "ui_mainwindow.h"
#include "updatedialog.h"

namespace {

// Bumped to 12 when the Tile Index dock was removed and the docks were
// untabified, so stale saved layouts are rejected by `restoreState()`.
constexpr int kStateVersion = 12;
// Default dock extents (logical px) for the 1280x800 default window.
constexpr int kDefaultMapDockWidth = 560;
constexpr int kDefaultBottomDockHeight = 220;

// Zoom presets (percent of one logical px per C64 px) offered by the dock zoom menus.
constexpr std::array<int, 5> kZoomPresetPercentages = { 50, 100, 200, 400, 800 };

// Formats a magnification as a whole percentage, e.g. `2.0` -> `"200%"`.
[[nodiscard]] QString FormatZoomPercentage(qreal zoom)
{
    return QStringLiteral("%1%").arg(qRound(zoom * 100.0));
}

void AddExpandingToolbarSpacer(QWidget* parent, QToolBar* toolbar)
{
    QWidget* const spacer = new QWidget(parent);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolbar->addWidget(spacer);
}

// Adds a compact zoom button (e.g. "200%") to `toolbar` whose menu offers zoom
// in/out, fit, actual size, and presets for `view`. The label tracks the view's
// `zoomChanged(qreal)` signal, so pinch and Cmd+scroll changes show up live.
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

// Returns `title` with Qt's `[*]` dirty-indicator placeholder appended once.
[[nodiscard]] QString FormatSubWindowTitle(const QString& title)
{
    return title.endsWith(QLatin1String("[*]")) ? title : (title + QStringLiteral("[*]"));
}

void ApplySubWindowPathAndTitle(
    MainWindow* window,
    QMdiSubWindow* sub_window,
    const QString& file_path,
    const QString& title)
{
    window->setWindowFilePath(file_path);
    if (sub_window != nullptr) {
        sub_window->setWindowFilePath(file_path);
        sub_window->setWindowTitle(FormatSubWindowTitle(title));
    }
}

} // namespace

MainWindow* MainWindow::getInstance()
{
    static MainWindow* instance = nullptr;
    if (instance == nullptr) {
        instance = new MainWindow;
    }

    Q_ASSERT(instance != nullptr);
    return instance;
}

State* MainWindow::getCurrentState()
{
    return getInstance()->getState();
}

BigCharWidget* MainWindow::adoptDocument(std::unique_ptr<State> state)
{
    if (!state) {
        return nullptr;
    }

    State* const raw_state = state.get();
    raw_state->clearUndoStack();

    BigCharWidget* const bigchar_widget = new BigCharWidget(raw_state, this);
    bigchar_widget->installEventFilter(this);
    QMdiSubWindow* const sub_window = _ui->mdiArea->addSubWindow(bigchar_widget, Qt::Widget);
    sub_window->setAttribute(Qt::WA_DeleteOnClose);

    DocumentSession session;
    session.state = std::move(state);
    session.subWindow = sub_window;
    session.rawSubWindow = sub_window;
    session.editorWidget = bigchar_widget;

    std::vector<QMetaObject::Connection>& connections = session.sessionConnections;
    connections.push_back(connect(raw_state, &State::fileLoaded, bigchar_widget, &BigCharWidget::onFileLoaded));
    connections.push_back(
        connect(
            raw_state,
            &State::tilePropertiesUpdated,
            bigchar_widget,
            &BigCharWidget::onTilePropertiesUpdated));
    connections.push_back(
        connect(
            raw_state,
            &State::tileCompositionUpdated,
            bigchar_widget,
            &BigCharWidget::onTileCompositionUpdated));
    connections.push_back(connect(raw_state, &State::tileUpdated, bigchar_widget, &BigCharWidget::onTileUpdated));
    connections.push_back(
        connect(raw_state, &State::charsetUpdated, bigchar_widget, &BigCharWidget::onCharsetUpdated));
    connections.push_back(connect(raw_state, &State::bytesUpdated, bigchar_widget, [bigchar_widget](int, int) {
        bigchar_widget->update();
    }));
    connections.push_back(
        connect(
            raw_state,
            &State::colorPropertiesUpdated,
            bigchar_widget,
            &BigCharWidget::onColorPropertiesUpdated));
    connections.push_back(
        connect(
            raw_state,
            &State::characterModeChanged,
            bigchar_widget,
            &BigCharWidget::onCharacterModeChanged));
    connections.push_back(
        connect(
            raw_state,
            &State::multicolorModeToggled,
            bigchar_widget,
            &BigCharWidget::onMulticolorModeToggled));
    connections.push_back(
        connect(raw_state, &State::tileIndexUpdated, bigchar_widget, &BigCharWidget::onTileIndexUpdated));
    connections.push_back(
        connect(bigchar_widget, &BigCharWidget::zoomChanged, this, &MainWindow::updateZoomStatus));
    connections.push_back(connect(raw_state->getUndoStack(), &QUndoStack::cleanChanged, this, [this](bool) {
        updateWindowModifiedFlag();
    }));
    connections.push_back(
        connect(sub_window, &QObject::destroyed, this, &MainWindow::teardownSessionForSubWindow));

    _sessions.push_back(std::move(session));

    sub_window->showMaximized();
    if (sub_window->layout() != nullptr) {
        sub_window->layout()->setContentsMargins(2, 2, 2, 2);
    }
    _ui->mdiArea->setActiveSubWindow(sub_window);

    // Ensure relay binds immediately even if QMdiArea coalesced
    // subWindowActivated in headless/test runs.
    if (_activeRelay->activeState() != raw_state) {
        _activeRelay->setActiveState(raw_state);
    }
    updateMenus();
    updateWindowModifiedFlag();

    return bigchar_widget;
}

BigCharWidget* MainWindow::createDocument(State* state)
{
    return adoptDocument(std::unique_ptr<State>(state));
}

bool MainWindow::saveDocument(State* target_state)
{
    if (target_state == nullptr) {
        return false;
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
    if (target_state == nullptr) {
        return false;
    }

    QString suggested_path = target_state->getSavedFilename();
    if (suggested_path.isEmpty()) {
        suggested_path = target_state->getLoadedFilename();
    }

    if (!suggested_path.isEmpty() && !suggested_path.startsWith(QLatin1String(":/"))) {
        const QFileInfo existing_info(suggested_path);
        if (existing_info.suffix() != QLatin1String("vchar64proj")) {
            suggested_path = FileUtils::replaceExtension(suggested_path, QStringLiteral("vchar64proj"));
        }
    } else {
        suggested_path = QDir(Preferences::getInstance().getLastUsedDirectory())
                             .filePath(QStringLiteral("untitled.vchar64proj"));
    }

    const QString filename = QFileDialog::getSaveFileName(
        this,
        tr("Save Project"),
        suggested_path,
        tr("VChar64 project(*.vchar64proj)"));
    if (filename.isEmpty()) {
        return false;
    }

    const vchar64::Result<void> save_result = target_state->saveProject(filename);
    if (!save_result.isOk()) {
        QMessageBox::warning(
            this,
            tr("Application"),
            tr("Error saving project file: ") + filename + QStringLiteral("\n") + save_result.errorMessage(),
            QMessageBox::Ok);
        return false;
    }

    const QFileInfo saved_info(filename);
    Preferences::getInstance().setLastUsedDirectory(saved_info.absolutePath());

    if (DocumentSession* const session = findSessionByState(target_state)) {
        if (session->subWindow != nullptr) {
            session->subWindow->setWindowFilePath(saved_info.filePath());
            session->subWindow->setWindowTitle(FormatSubWindowTitle(saved_info.baseName()));
        }
    }
    if (target_state == getState()) {
        setWindowFilePath(saved_info.filePath());
    }

    setRecentFile(filename);
    updateWindowModifiedFlag();
    return true;
}

void MainWindow::notifyEditorClosing(BigCharWidget* editor)
{
    if (_isShuttingDown || editor == nullptr) {
        return;
    }

    DocumentSession* const closing_session = findSessionByEditor(editor);
    if (closing_session == nullptr || closing_session->isClosing) {
        return;
    }

    closing_session->isClosing = true;

    if (_activeRelay->activeState() == closing_session->state.get()) {
        State* fallback_state = nullptr;
        QMdiSubWindow* fallback_sub_window = nullptr;
        const QList<QMdiSubWindow*> history = _ui->mdiArea->subWindowList(QMdiArea::ActivationHistoryOrder);
        for (auto it = history.crbegin(); it != history.crend(); ++it) {
            DocumentSession* const candidate = findSessionBySubWindow(*it);
            if (candidate != nullptr && !candidate->isClosing && candidate->state != nullptr) {
                fallback_state = candidate->state.get();
                fallback_sub_window = candidate->subWindow.data();
                break;
            }
        }

        if (fallback_sub_window != nullptr) {
            setWindowFilePath(fallback_sub_window->windowFilePath());
        } else {
            setWindowFilePath(QString());
        }
        _activeRelay->setActiveState(fallback_state);
    }

    updateMenus();
    updateWindowModifiedFlag();
}

bool MainWindow::closeAllDocuments()
{
    const QList<QMdiSubWindow*> sub_windows = _ui->mdiArea->subWindowList(QMdiArea::CreationOrder);
    for (QMdiSubWindow* sub_window : sub_windows) {
        if (sub_window == nullptr) {
            continue;
        }
        const DocumentSession* const session = findSessionBySubWindow(sub_window);
        if (session == nullptr || session->isClosing) {
            continue;
        }
        if (!sub_window->close()) {
            return false;
        }
    }
    return !hasOpenDocuments();
}

void MainWindow::openDefaultDocument()
{
    bool opened_any = false;

    if (Preferences::getInstance().getOpenLastFiles()) {
        const QStringList file_list = Preferences::getInstance().getSessionFiles();
        for (const QString& file_path : file_list) {
            opened_any = _openFile(file_path) || opened_any;
        }
    }

    if (!opened_any) {
        on_actionC64DefaultUppercase_triggered();
    }
}

void MainWindow::readSettings()
{
    Preferences& preferences = Preferences::getInstance();
    preferences.readSettings();
    preferences.setMainWindowDefaultGeometry(saveGeometry());
    preferences.setMainWindowDefaultState(saveState(kStateVersion));

    const QByteArray geometry = preferences.getMainWindowGeometry();
    const QByteArray window_state = preferences.getMainWindowState();

    restoreState(window_state, kStateVersion);
    restoreGeometry(geometry);

    const std::array<QAction*, Palette::kPaletteCount> actions = {
        _ui->actionPalette_0,
        _ui->actionPalette_1,
        _ui->actionPalette_2,
        _ui->actionPalette_3,
        _ui->actionPalette_4,
        _ui->actionPalette_5,
    };
    const int palette_index = std::clamp(preferences.getPalette(), 0, Palette::kPaletteCount - 1);
    actions[static_cast<size_t>(palette_index)]->trigger();

    const bool charset_grid = preferences.getCharsetGridVisible();
    _ui->actionToggle_CharsetGrid->setChecked(charset_grid);
    _ui->charsetWidget->enableGrid(charset_grid);

    const bool tileset_grid = preferences.getTilesetGridVisible();
    _ui->actionToggle_TilesetGrid->setChecked(tileset_grid);
    _ui->tilesetWidget->enableGrid(tileset_grid);

    const bool map_grid = preferences.getMapGridVisible();
    _ui->actionToggle_MapGrid->setChecked(map_grid);
    _ui->mapWidget->enableGrid(map_grid);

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
    // Only recolor map cells when clicking a per-cell pen swatch while MapWidget
    // is the active editor in selection mode under `One Per Char`.
    const bool is_bitmap_screen_pen = state->isBitmapMode()
        && (pen == State::PEN_MULTICOLOR1 || pen == State::PEN_MULTICOLOR2);
    const bool can_recolor_map_cells = (pen == State::PEN_FOREGROUND || is_bitmap_screen_pen)
        && (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR)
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
    _ui->actionServerConnection->setText(tr("Disconnect"));
    showMessageOnStatusBar(tr("Connected to live preview server"));
}

void MainWindow::serverDisconnected()
{
    _ui->actionServerConnection->setText(tr("Connect"));
    showMessageOnStatusBar(tr("Disconnected from live preview server"));
}

void MainWindow::serverPreviewError(const QString& message)
{
    _ui->actionServerConnection->setText(tr("Connect"));
    showMessageOnStatusBar(tr("Live preview error: %1").arg(message));
}

void MainWindow::onUpdateAvailable(const UpdateInfo& info)
{
    Preferences::getInstance().setLastUpdateCheckDate(QDateTime::currentDateTime());
    UpdateDialog dialog(info, this);
    dialog.exec();
}

void MainWindow::onUpdateUpToDate()
{
    Preferences::getInstance().setLastUpdateCheckDate(QDateTime::currentDateTime());
}

void MainWindow::onUpdateCheckFailed(const QString& reason)
{
    qWarning() << "Update check failed:" << reason;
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
        const int bg_bank = static_cast<int>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U);
        _labelCharIdx->setText(
            tr("Char: %1 (G:%2 BG#%3)")
                .arg(vchar64::formatIndexDecHex(char_index))
                .arg(physical_glyph)
                .arg(bg_bank));
    } else {
        _labelCharIdx->setText(tr("Char: %1").arg(vchar64::formatIndexDecHex(char_index)));
    }

    if (!state->isArbitraryTileLayout()) {
        const int tile_index = state->getTileIndexFromCharIndex(char_index);
        _labelTileIdx->setText(tr("Tile: %1").arg(vchar64::formatIndexDecHex(tile_index)));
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
    updateTileTransformActions(state);
    updateTileCompositionActions(state);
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
        const QSignalBlocker mcm_radio_blocker(_ui->radioButton_modeMulticolor);
        const QSignalBlocker ecm_radio_blocker(_ui->radioButton_modeExtendedColor);
        const QSignalBlocker bhr_radio_blocker(_ui->radioButton_modeBitmapHiRes);
        const QSignalBlocker bmc_radio_blocker(_ui->radioButton_modeBitmapMulticolor);
        const QSignalBlocker hires_action_blocker(_ui->actionMode_HiRes);
        const QSignalBlocker mcm_action_blocker(_ui->actionMode_Multicolor);
        const QSignalBlocker ecm_action_blocker(_ui->actionMode_ExtendedColor);
        const QSignalBlocker bhr_action_blocker(_ui->actionMode_BitmapHiRes);
        const QSignalBlocker bmc_action_blocker(_ui->actionMode_BitmapMulticolor);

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

    if (active_mode == State::CHARACTER_MODE_BITMAP_HIRES) {
        _ui->radioButton_background->setText(tr("Background"));
        _ui->radioButton_foreground->setText(tr("Foreground"));
        _ui->radioButton_multicolor1->setText(tr("FG (VmxHi)"));
        _ui->radioButton_multicolor2->setText(tr("BG (VmxLo)"));
        _ui->radioButton_background3->setText(tr("Background #3"));

        _ui->actionBackground->setText(tr("Background"));
        _ui->actionForeground->setText(tr("Foreground"));
        _ui->actionMulti_Color_1->setText(tr("FG (VmxHi)"));
        _ui->actionMulti_Color_2->setText(tr("BG (VmxLo)"));
        _ui->actionBackground_3->setText(tr("Background #3"));
    } else if (active_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR) {
        _ui->radioButton_background->setText(tr("BG ($D021)"));
        _ui->radioButton_foreground->setText(tr("CmxLo (11)"));
        _ui->radioButton_multicolor1->setText(tr("VmxHi (01)"));
        _ui->radioButton_multicolor2->setText(tr("VmxLo (10)"));
        _ui->radioButton_background3->setText(tr("Background #3"));

        _ui->actionBackground->setText(tr("BG ($D021)"));
        _ui->actionForeground->setText(tr("CmxLo (11)"));
        _ui->actionMulti_Color_1->setText(tr("VmxHi (01)"));
        _ui->actionMulti_Color_2->setText(tr("VmxLo (10)"));
        _ui->actionBackground_3->setText(tr("Background #3"));
    } else if (active_mode == State::CHARACTER_MODE_EXTENDED_COLOR) {
        _ui->radioButton_background->setText(tr("Background #0"));
        _ui->radioButton_foreground->setText(tr("Foreground"));
        _ui->radioButton_multicolor1->setText(tr("Background #1"));
        _ui->radioButton_multicolor2->setText(tr("Background #2"));
        _ui->radioButton_background3->setText(tr("Background #3"));

        _ui->actionBackground->setText(tr("Background #0"));
        _ui->actionForeground->setText(tr("Foreground"));
        _ui->actionMulti_Color_1->setText(tr("Background #1"));
        _ui->actionMulti_Color_2->setText(tr("Background #2"));
        _ui->actionBackground_3->setText(tr("Background #3"));
    } else {
        _ui->radioButton_background->setText(tr("Background"));
        _ui->radioButton_foreground->setText(tr("Foreground"));
        _ui->radioButton_multicolor1->setText(tr("Multicolor #1"));
        _ui->radioButton_multicolor2->setText(tr("Multicolor #2"));
        _ui->radioButton_background3->setText(tr("Background #3"));

        _ui->actionBackground->setText(tr("Background"));
        _ui->actionForeground->setText(tr("Foreground"));
        _ui->actionMulti_Color_1->setText(tr("Multicolor #1"));
        _ui->actionMulti_Color_2->setText(tr("Multicolor #2"));
        _ui->actionBackground_3->setText(tr("Background #3"));
    }

    static_cast<void>(updatePenControls(state));
    updateTileTransformActions(state);
    onCharIndexUpdated(state->getCharIndex());
    onColorPropertiesUpdated(state->getSelectedPen());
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
        return;
    }

    {
        const QSignalBlocker blocker(_spinBoxTileIndex);
        _spinBoxTileIndex->setMaximum(std::max(0, state->maxTiles() - 1));
        _spinBoxTileIndex->setValue(
            std::clamp(state->getTileIndex(), 0, std::max(0, state->maxTiles() - 1)));
    }

    updateTileTransformActions(state);
    updateTileCompositionActions(state);
    syncEditModeAction(state);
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
    Preferences::getInstance().setLastUsedDirectory(info.absolutePath());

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

    const int tile_index = state->getTileIndex();
    int displayed_color = state->getColorForPen(pen, tile_index);
    const int raw_color_number = displayed_color;
    const bool text_multicolor_enabled = state->isMulticolorMode()
        && state->shouldBeDisplayedInMulticolor2(tile_index);
    if (text_multicolor_enabled && pen == State::PEN_FOREGROUND) {
        displayed_color %= 8;
    }

    _labelSelectedColor->setText(
        tr("Color: %1 %2").arg(Palette::colorName(displayed_color), vchar64::formatIndexDecHex(raw_color_number)));

    {
        const QSignalBlocker global_blocker(_ui->radioButton_charColorGlobal);
        const QSignalBlocker per_tile_blocker(_ui->radioButton_charColorPerChar);
        const QSignalBlocker per_char_blocker(_ui->radioButton_charColorPerMapCell);
        const State::ForegroundColorMode fg_mode = state->getForegroundColorMode();
        if (fg_mode == State::FOREGROUND_COLOR_PER_TILE) {
            _ui->radioButton_charColorPerChar->setChecked(true);
        } else if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR) {
            _ui->radioButton_charColorPerMapCell->setChecked(true);
        } else {
            _ui->radioButton_charColorGlobal->setChecked(true);
        }
    }
}

void MainWindow::onOpenRecentFileTriggered()
{
    const QAction* const action = qobject_cast<QAction*>(sender());
    if (action == nullptr) {
        return;
    }

    const QString path = action->data().toString();
    if (!openFile(path)) {
        Preferences& preferences = Preferences::getInstance();
        QStringList files = preferences.getRecentFiles();
        files.removeAll(path);
        preferences.setRecentFiles(files);
        updateRecentFiles();
    }
}

void MainWindow::onSubWindowActivated(QMdiSubWindow* subwindow)
{
    if (_isShuttingDown) {
        return;
    }

    DocumentSession* session = findSessionBySubWindow(subwindow);
    if (session == nullptr) {
        // Fallback to most recent non-closing session if any remain open.
        const QList<QMdiSubWindow*> history = _ui->mdiArea->subWindowList(QMdiArea::ActivationHistoryOrder);
        for (auto it = history.crbegin(); it != history.crend(); ++it) {
            DocumentSession* const candidate = findSessionBySubWindow(*it);
            if (candidate != nullptr && !candidate->isClosing && candidate->state != nullptr) {
                session = candidate;
                break;
            }
        }
    }

    if (session != nullptr && session->state != nullptr) {
        if (session->subWindow != nullptr) {
            setWindowFilePath(session->subWindow->windowFilePath());
        }
        _activeRelay->setActiveState(session->state.get());
    } else {
        setWindowFilePath(QString());
        _activeRelay->setActiveState(nullptr);
    }

    updateMenus();
    syncEditModeAction(getState());
}

void MainWindow::onSpinBoxValueChanged(int tile_index)
{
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
    _ui->actionPaste->setEnabled(hasOpenDocuments() && hasValidClipboardPayload());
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
    onColorPropertiesUpdated(State::PEN_BACKGROUND);
    onColorPropertiesUpdated(State::PEN_FOREGROUND);
    onColorPropertiesUpdated(State::PEN_MULTICOLOR1);
    onColorPropertiesUpdated(State::PEN_MULTICOLOR2);
    onColorPropertiesUpdated(State::PEN_BACKGROUND3);
    onColorPropertiesUpdated(state->getSelectedPen());

    onCharacterModeChanged(state->characterMode());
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
    setupMapDock();
    setupStatusBar();
    wireActiveDocumentRelay();
    checkForUpdates();

    _ui->charsetWidget->installEventFilter(this);
    _ui->tilesetWidget->installEventFilter(this);
    _ui->mapWidget->installEventFilter(this);

    updateMenus();
    syncEditModeAction(getState());
}

MainWindow::~MainWindow()
{
    // Latch _isShuttingDown first so child QMdiSubWindow::destroyed signals
    // fired during delete _ui cannot re-enter teardownSessionForSubWindow().
    _isShuttingDown = true;

    if (_activeRelay) {
        _activeRelay->setActiveState(nullptr);
    }
    ServerPreview::getInstance()->setActiveState(nullptr);
    if (_undoView != nullptr) {
        _undoView->setStack(nullptr);
    }

    if (_ui != nullptr && _ui->mdiArea != nullptr) {
        _ui->mdiArea->disconnect(this);
    }

    for (DocumentSession& session : _sessions) {
        for (const QMetaObject::Connection& conn : session.sessionConnections) {
            QObject::disconnect(conn);
        }
        session.sessionConnections.clear();
    }
    _sessions.clear();

    delete _ui;
    _ui = nullptr;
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

    adoptDocument(std::move(state));
    setRecentFile(file_name);

    ApplySubWindowPathAndTitle(
        this,
        _ui->mdiArea->currentSubWindow(),
        info.filePath(),
        info.baseName());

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

    for (const DocumentSession& session : _sessions) {
        if (session.isClosing || session.state == nullptr || session.subWindow == nullptr) {
            continue;
        }
        const QString loaded_canonical = QFileInfo(session.state->getLoadedFilename()).canonicalFilePath();
        const QString saved_canonical = QFileInfo(session.state->getSavedFilename()).canonicalFilePath();
        if ((!loaded_canonical.isEmpty() && file_name == loaded_canonical)
            || (!saved_canonical.isEmpty() && file_name == saved_canonical)) {
            _ui->mdiArea->setActiveSubWindow(session.subWindow.data());
            session.subWindow->setFocus();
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
    preferences.setPalette(Palette::getActivePalette());
    preferences.setCharsetGridVisible(_ui->actionToggle_CharsetGrid->isChecked());
    preferences.setTilesetGridVisible(_ui->actionToggle_TilesetGrid->isChecked());
    preferences.setMapGridVisible(_ui->actionToggle_MapGrid->isChecked());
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

    _ui->actionPreferences->setShortcut(QKeySequence::Preferences);
    // Platform zoom keys plus Ctrl/Cmd+= so zooming in does not require Shift.
    _ui->actionZoom_In->setShortcuts({ QKeySequence(QKeySequence::ZoomIn), QKeySequence(Qt::CTRL | Qt::Key_Equal) });
    _ui->actionZoom_Out->setShortcuts(QKeySequence::ZoomOut);
    _ui->menuTile->setToolTipsVisible(true);
    _ui->menuTools->setToolTipsVisible(true);

    connect(&Preferences::getInstance(), &Preferences::gridColorChanged, this, [this](const QColor&) {
        _ui->charsetWidget->update();
        _ui->tilesetWidget->update();
        _ui->mapWidget->update();
    });

    auto* mode_action_group = new QActionGroup(this);
    mode_action_group->setExclusive(true);
    mode_action_group->addAction(_ui->actionMode_HiRes);
    mode_action_group->addAction(_ui->actionMode_Multicolor);
    mode_action_group->addAction(_ui->actionMode_ExtendedColor);
    mode_action_group->addAction(_ui->actionMode_BitmapHiRes);
    mode_action_group->addAction(_ui->actionMode_BitmapMulticolor);

    ServerPreview* const server_preview = ServerPreview::getInstance();
    connect(server_preview, &ILivePreviewSink::previewConnected, this, &MainWindow::serverConnected);
    connect(server_preview, &ILivePreviewSink::previewDisconnected, this, &MainWindow::serverDisconnected);
    connect(server_preview, &ILivePreviewSink::previewError, this, &MainWindow::serverPreviewError);

    AutoUpdater& auto_updater = AutoUpdater::getInstance();
    connect(&auto_updater, &AutoUpdater::updateAvailable, this, &MainWindow::onUpdateAvailable);
    connect(&auto_updater, &AutoUpdater::upToDate, this, &MainWindow::onUpdateUpToDate);
    connect(&auto_updater, &AutoUpdater::checkFailed, this, &MainWindow::onUpdateCheckFailed);

    connect(_ui->mdiArea, &QMdiArea::subWindowActivated, this, &MainWindow::onSubWindowActivated);
    if (QClipboard* const clipboard = QApplication::clipboard()) {
        connect(clipboard, &QClipboard::dataChanged, this, &MainWindow::onClipboardDataChanged);
    }

    _ui->menuView->insertAction(_ui->actionReset_Layout, _ui->dockWidget_charset->toggleViewAction());
    _ui->menuView->insertAction(_ui->actionReset_Layout, _ui->dockWidget_tileset->toggleViewAction());
    _ui->menuView->insertAction(_ui->actionReset_Layout, _ui->dockWidget_map->toggleViewAction());
    _ui->menuView->insertAction(_ui->actionReset_Layout, _ui->dockWidget_colors->toggleViewAction());

    _ui->mdiArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _ui->mdiArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    connect(_ui->actionImportImage, &QAction::triggered, this, [this]() {
        runImportImageDialog(QString());
    });
}

void MainWindow::createDefaults()
{
    // Default "level editor" layout: Map on the left, Tileset and Charset side by
    // side along the bottom, Colors on the right, and the tile editor (MDI) in the
    // center. The docks used to be tabified into one stack, which made it
    // impossible to see the map and the tileset at the same time.
    addDockWidget(Qt::LeftDockWidgetArea, _ui->dockWidget_map);
    addDockWidget(Qt::BottomDockWidgetArea, _ui->dockWidget_tileset);
    splitDockWidget(_ui->dockWidget_tileset, _ui->dockWidget_charset, Qt::Horizontal);
    addDockWidget(Qt::RightDockWidgetArea, _ui->dockWidget_colors);

    resizeDocks({ _ui->dockWidget_map }, { kDefaultMapDockWidth }, Qt::Horizontal);
    resizeDocks(
        { _ui->dockWidget_tileset, _ui->dockWidget_charset },
        { kDefaultBottomDockHeight, kDefaultBottomDockHeight },
        Qt::Vertical);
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
        &ILivePreviewSink::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, _ui->charsetWidget, &CharsetWidget::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, _ui->tilesetWidget, &TilesetWidget::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, _ui->mapWidget, &MapWidget::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, _ui->paletteWidget, &PaletteWidget::setActiveState);
    connect(
        relay,
        &ActiveDocumentRelay::activeStateChanged,
        _ui->colorRectWidget_0,
        &ColorRectWidget::setActiveState);
    connect(
        relay,
        &ActiveDocumentRelay::activeStateChanged,
        _ui->colorRectWidget_1,
        &ColorRectWidget::setActiveState);
    connect(
        relay,
        &ActiveDocumentRelay::activeStateChanged,
        _ui->colorRectWidget_2,
        &ColorRectWidget::setActiveState);
    connect(
        relay,
        &ActiveDocumentRelay::activeStateChanged,
        _ui->colorRectWidget_3,
        &ColorRectWidget::setActiveState);
    connect(
        relay,
        &ActiveDocumentRelay::activeStateChanged,
        _ui->colorRectWidget_4,
        &ColorRectWidget::setActiveState);
    connect(relay, &ActiveDocumentRelay::activeStateChanged, this, &MainWindow::onActiveStateChanged);

    connect(relay, &ActiveDocumentRelay::fileLoaded, this, &MainWindow::refresh);
    connect(relay, &ActiveDocumentRelay::fileLoaded, _ui->tilesetWidget, &TilesetWidget::onFileLoaded);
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
        &ActiveDocumentRelay::tileCompositionUpdated,
        _ui->tilesetWidget,
        &TilesetWidget::onTileCompositionUpdated);
    connect(
        relay,
        &ActiveDocumentRelay::tileCompositionUpdated,
        _ui->mapWidget,
        &MapWidget::onTileCompositionUpdated);

    connect(relay, &ActiveDocumentRelay::mapSizeUpdated, _ui->mapWidget, &MapWidget::onMapSizeUpdated);
    connect(relay, &ActiveDocumentRelay::mapSizeUpdated, this, &MainWindow::onMapSizeUpdated);
    connect(relay, &ActiveDocumentRelay::mapIndexUpdated, _ui->mapWidget, &MapWidget::onMapIndexUpdated);
    connect(relay, &ActiveDocumentRelay::mapIndexUpdated, this, &MainWindow::onMapIndexUpdated);
    connect(relay, &ActiveDocumentRelay::mapContentUpdated, _ui->mapWidget, &MapWidget::onMapContentUpdated);

    connect(relay, &ActiveDocumentRelay::bytesUpdated, _ui->charsetWidget, &CharsetWidget::onBytesUpdated);
    connect(relay, &ActiveDocumentRelay::bytesUpdated, _ui->tilesetWidget, &TilesetWidget::onBytesUpdated);
    connect(relay, &ActiveDocumentRelay::bytesUpdated, _ui->mapWidget, &MapWidget::onBytesUpdated);

    connect(relay, &ActiveDocumentRelay::tileUpdated, _ui->charsetWidget, &CharsetWidget::onTileUpdated);
    connect(relay, &ActiveDocumentRelay::tileUpdated, _ui->tilesetWidget, &TilesetWidget::onTileUpdated);
    connect(relay, &ActiveDocumentRelay::tileUpdated, _ui->mapWidget, &MapWidget::onTileUpdated);

    connect(relay, &ActiveDocumentRelay::charsetUpdated, _ui->charsetWidget, &CharsetWidget::onCharsetUpdated);
    connect(relay, &ActiveDocumentRelay::charsetUpdated, _ui->tilesetWidget, &TilesetWidget::onCharsetUpdated);
    connect(relay, &ActiveDocumentRelay::charsetUpdated, _ui->mapWidget, &MapWidget::onCharsetUpdated);

    connect(relay, &ActiveDocumentRelay::charIndexUpdated, this, &MainWindow::onCharIndexUpdated);
    connect(relay, &ActiveDocumentRelay::charIndexUpdated, _ui->charsetWidget, &CharsetWidget::onCharIndexUpdated);

    connect(relay, &ActiveDocumentRelay::tileIndexUpdated, _ui->tilesetWidget, &TilesetWidget::onTileIndexUpdated);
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
        _ui->mapWidget,
        &MapWidget::onColorPropertiesUpdated);
    connect(relay, &ActiveDocumentRelay::colorPropertiesUpdated, _ui->paletteWidget, [this](int) {
        _ui->paletteWidget->update();
    });
    connect(relay, &ActiveDocumentRelay::colorPropertiesUpdated, this, [this](int) {
        _ui->colorRectWidget_0->update();
        _ui->colorRectWidget_1->update();
        _ui->colorRectWidget_2->update();
        _ui->colorRectWidget_3->update();
        _ui->colorRectWidget_4->update();
    });

    connect(relay, &ActiveDocumentRelay::selectedPenChanged, this, &MainWindow::onColorPropertiesUpdated);
    connect(relay, &ActiveDocumentRelay::selectedPenChanged, _ui->paletteWidget, [this](int) {
        _ui->paletteWidget->update();
    });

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
        _ui->mapWidget,
        &MapWidget::onCharacterModeChanged);
    connect(
        relay,
        &ActiveDocumentRelay::characterModeChanged,
        _ui->paletteWidget,
        [this](State::CharacterMode) {
            _ui->paletteWidget->update();
        });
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
    connect(relay, &ActiveDocumentRelay::multicolorModeToggled, _ui->mapWidget, &MapWidget::onMulticolorModeToggled);
    connect(relay, &ActiveDocumentRelay::multicolorModeToggled, this, &MainWindow::onMulticolorModeToggled);

    connect(relay, &ActiveDocumentRelay::contentsChanged, this, &MainWindow::documentWasModified);
    connect(relay, &ActiveDocumentRelay::undoIndexChanged, this, [this](int) {
        documentWasModified();
    });
    connect(relay, &ActiveDocumentRelay::undoCleanChanged, this, [this](bool) {
        documentWasModified();
    });
    connect(relay, &ActiveDocumentRelay::canUndoChanged, this, [this](bool) {
        documentWasModified();
    });
    connect(relay, &ActiveDocumentRelay::canRedoChanged, this, [this](bool) {
        documentWasModified();
    });
    connect(relay, &ActiveDocumentRelay::undoTextChanged, this, [this](const QString&) {
        documentWasModified();
    });
    connect(relay, &ActiveDocumentRelay::redoTextChanged, this, [this](const QString&) {
        documentWasModified();
    });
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
    toolbar->setIconSize(QSize(16, 16));
    _ui->verticalLayout_charset->addWidget(toolbar);

    toolbar->addAction(_ui->actionToggle_CharsetGrid);
    toolbar->addSeparator();
    AddExpandingToolbarSpacer(toolbar, toolbar);

    new ScrollAreaZoomController(_ui->charsetWidget, _ui->charsetWidget);
    CreateZoomButton(this, _ui->charsetWidget, toolbar);
    connect(_ui->charsetWidget, &CharsetWidget::zoomChanged, this, &MainWindow::updateZoomStatus);
}

void MainWindow::setupTilesetDock()
{
    auto* toolbar = new QToolBar(this);
    toolbar->setIconSize(QSize(16, 16));
    _ui->verticalLayout_tileset->addWidget(toolbar);

    toolbar->addAction(_ui->actionToggle_TilesetGrid);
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
}

void MainWindow::setupMapDock()
{
    _mapTabBarContainer = new QWidget(this);
    auto* tab_layout = new QHBoxLayout(_mapTabBarContainer);
    tab_layout->setContentsMargins(2, 2, 2, 0);
    tab_layout->setSpacing(2);

    // Use Qt::NoFocus on the tab bar and '+' button so clicking a map tab never
    // steals keyboard focus from MapWidget or clears _lastFocusedEditorWidget.
    _mapTabBar = new QTabBar(_mapTabBarContainer);
    _mapTabBar->setDocumentMode(true);
    _mapTabBar->setExpanding(false);
    _mapTabBar->setUsesScrollButtons(true);
    _mapTabBar->setDrawBase(false);
    _mapTabBar->setFocusPolicy(Qt::NoFocus);
    _mapTabBar->setContextMenuPolicy(Qt::CustomContextMenu);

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
    tab_layout->addWidget(add_map_button, 0);
    _mapTabBarContainer->setVisible(false);
    _ui->verticalLayout_map->insertWidget(0, _mapTabBarContainer);

    connect(_mapTabBar, &QTabBar::currentChanged, this, [this](int index) {
        if (State* const state = getState()) {
            state->setMapIndex(index);
        }
    });
    connect(_mapTabBar, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        State* const state = getState();
        if (state == nullptr || _mapTabBar == nullptr) {
            return;
        }

        const int tab_idx = _mapTabBar->tabAt(pos);
        if (tab_idx >= 0) {
            state->setMapIndex(tab_idx);
        }

        // Build ephemeral menu actions instead of mutating _ui->action*, and
        // only select/duplicate/delete when right-clicking an actual tab.
        QMenu menu(this);
        QAction* const add_action = menu.addAction(_ui->actionAdd_Map->text());
        add_action->setEnabled(state->canAddMap());
        connect(add_action, &QAction::triggered, this, &MainWindow::on_actionAdd_Map_triggered);

        QAction* const duplicate_action = menu.addAction(_ui->actionDuplicate_Map->text());
        duplicate_action->setEnabled(tab_idx >= 0 && state->canAddMap());
        connect(duplicate_action, &QAction::triggered, this, &MainWindow::on_actionDuplicate_Map_triggered);

        QAction* const delete_action = menu.addAction(_ui->actionDelete_Map->text());
        delete_action->setEnabled(tab_idx >= 0 && state->getMapCount() > 1);
        connect(delete_action, &QAction::triggered, this, &MainWindow::on_actionDelete_Map_triggered);

        menu.exec(_mapTabBar->mapToGlobal(pos));
    });

    auto* toolbar = new QToolBar(this);
    toolbar->setIconSize(QSize(16, 16));
    _ui->verticalLayout_map->addWidget(toolbar);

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
    connect(_spinBoxMapX, &QSpinBox::valueChanged, this, &MainWindow::onSpinBoxMapSizeX_valueChanged);
    connect(_spinBoxMapY, &QSpinBox::valueChanged, this, &MainWindow::onSpinBoxMapSizeY_valueChanged);

    toolbar->addSeparator();
    toolbar->addAction(_ui->actionToggle_MapGrid);
    toolbar->addSeparator();

    toolbar->addAction(_ui->actionSelect_Mode);
    toolbar->addAction(_ui->actionPaint_Mode);
    toolbar->addAction(_ui->actionFill_Map);
    _ui->actionSelect_Mode->setChecked(true);

    toolbar->addSeparator();
    toolbar->addAction(_ui->actionClear_Map);
    toolbar->addSeparator();

    AddExpandingToolbarSpacer(toolbar, toolbar);

    CreateZoomButton(this, _ui->mapWidget, toolbar);
    connect(_ui->mapWidget, &MapWidget::zoomChanged, this, &MainWindow::updateZoomStatus);
    connect(_ui->mapWidget, &MapWidget::selectionSizeChanged, this, &MainWindow::onMapSelectionSizeChanged);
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
        const int index = _mapTabBar->count();
        _mapTabBar->addTab(tr("Map %1").arg(index + 1));
    }
    while (_mapTabBar->count() > map_count) {
        _mapTabBar->removeTab(_mapTabBar->count() - 1);
    }

    _mapTabBar->setCurrentIndex(state->getMapIndex());
    _mapTabBarContainer->setVisible(map_count > 1);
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

void MainWindow::setSessionFiles()
{
    QStringList file_list;
    const QList<QMdiSubWindow*> mdi_list = _ui->mdiArea->subWindowList(
        QMdiArea::WindowOrder::StackingOrder);
    for (QMdiSubWindow* sub_window : mdi_list) {
        const DocumentSession* const session = findSessionBySubWindow(sub_window);
        if (session == nullptr || session->isClosing || session->state == nullptr) {
            continue;
        }

        QString filename = session->state->getSavedFilename();
        if (filename.isEmpty()) {
            filename = session->state->getLoadedFilename();
        }
        if (!filename.isEmpty()
            && filename != QLatin1String("untitled")
            && !filename.startsWith(QLatin1String(":/"))) {
            file_list.append(filename);
        }
    }

    Preferences::getInstance().setSessionFiles(file_list);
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

    const int tile_index = state->getTileIndex();
    const bool is_ecm = state->isExtendedColorMode();
    const bool is_bitmap = state->isBitmapMode();
    const bool is_bitmap_hr = state->isBitmapHiResMode();
    const bool enable_bg_and_fg = !is_bitmap_hr;
    const bool enable_mc_or_ecm_pens = state->shouldBeDisplayedInMulticolor2(tile_index) || is_ecm || is_bitmap_hr;
    const bool show_bg3 = !is_bitmap;

    _ui->radioButton_background->setVisible(enable_bg_and_fg);
    _ui->radioButton_background->setEnabled(enable_bg_and_fg);
    _ui->colorRectWidget_0->setVisible(enable_bg_and_fg);
    _ui->colorRectWidget_0->setEnabled(enable_bg_and_fg);
    _ui->actionBackground->setEnabled(enable_bg_and_fg);

    _ui->radioButton_foreground->setVisible(enable_bg_and_fg);
    _ui->radioButton_foreground->setEnabled(enable_bg_and_fg);
    _ui->colorRectWidget_1->setVisible(enable_bg_and_fg);
    _ui->colorRectWidget_1->setEnabled(enable_bg_and_fg);
    _ui->actionForeground->setEnabled(enable_bg_and_fg);

    _ui->radioButton_multicolor1->setVisible(true);
    _ui->radioButton_multicolor1->setEnabled(enable_mc_or_ecm_pens);
    _ui->radioButton_multicolor2->setVisible(true);
    _ui->radioButton_multicolor2->setEnabled(enable_mc_or_ecm_pens);
    _ui->colorRectWidget_2->setVisible(true);
    _ui->colorRectWidget_2->setEnabled(enable_mc_or_ecm_pens);
    _ui->colorRectWidget_3->setVisible(true);
    _ui->colorRectWidget_3->setEnabled(enable_mc_or_ecm_pens);
    _ui->actionMulti_Color_1->setEnabled(enable_mc_or_ecm_pens);
    _ui->actionMulti_Color_2->setEnabled(enable_mc_or_ecm_pens);

    _ui->radioButton_background3->setVisible(show_bg3);
    _ui->radioButton_background3->setEnabled(is_ecm);
    _ui->colorRectWidget_4->setVisible(show_bg3);
    _ui->colorRectWidget_4->setEnabled(is_ecm);
    _ui->actionBackground_3->setEnabled(is_ecm);

    const int selected_pen = state->getSelectedPen();
    const bool selected_pen_invalid = ((selected_pen == State::PEN_MULTICOLOR1 || selected_pen == State::PEN_MULTICOLOR2)
                                          && !enable_mc_or_ecm_pens)
        || (selected_pen == State::PEN_BACKGROUND3 && !is_ecm)
        || (is_bitmap_hr && (selected_pen == State::PEN_BACKGROUND || selected_pen == State::PEN_FOREGROUND));

    bool fell_back = false;
    if (selected_pen_invalid) {
        const int fallback_pen = is_bitmap_hr ? State::PEN_MULTICOLOR1 : State::PEN_FOREGROUND;
        state->setSelectedPen(fallback_pen);
        fell_back = true;
    }
    syncPenSelectionControls(state);
    return fell_back;
}

void MainWindow::updateTileTransformActions(const State* state)
{
    const std::array<QAction*, 6> spatial_actions = {
        _ui->actionFlipHorizontally,
        _ui->actionFlipVertically,
        _ui->actionShiftLeft,
        _ui->actionShiftRight,
        _ui->actionShiftUp,
        _ui->actionShiftDown,
    };

    if (state == nullptr) {
        _ui->actionRotate->setEnabled(false);
        const QString no_doc_tip = tr("Open a project to transform tiles");
        SetActionTips(_ui->actionRotate, no_doc_tip);
        for (QAction* action : spatial_actions) {
            action->setEnabled(false);
            SetActionTips(action, no_doc_tip);
        }
        return;
    }

    const int tile_index = state->getTileIndex();
    const bool has_aliased_sub_chars = state->hasAliasedSubChars(tile_index);
    const bool can_spatial_transform = !has_aliased_sub_chars;
    const bool can_rotate = state->canRotateTile(tile_index);

    _ui->actionRotate->setEnabled(can_rotate);
    for (QAction* action : spatial_actions) {
        action->setEnabled(can_spatial_transform);
    }

    const QString aliased_tip = tr("Disabled: tile reuses the same character in multiple cells");
    if (can_rotate) {
        SetActionTips(_ui->actionRotate, tr("Rotate Character 90 degrees"));
    } else if (has_aliased_sub_chars) {
        SetActionTips(_ui->actionRotate, aliased_tip);
    } else if (state->getTileProperties().size.width() != state->getTileProperties().size.height()) {
        SetActionTips(_ui->actionRotate, tr("Disabled: Rotate requires a square tile"));
    } else if (state->shouldBeDisplayedInMulticolor2(tile_index)) {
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
    } else {
        for (QAction* action : spatial_actions) {
            SetActionTips(action, aliased_tip);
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

void MainWindow::applyOptimization(const vchar64::AssetOptimizationOptions& options, const QString& undo_text)
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const vchar64::AssetOptimizationStats stats = state->optimizeAssets(options, undo_text);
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
    if (!is_arbitrary && editor != nullptr && editor->editMode() != BigCharWidget::PIXEL_PAINT_MODE) {
        editor->setEditMode(BigCharWidget::PIXEL_PAINT_MODE);
    }
    _ui->actionEditMode_Compose->setEnabled(is_arbitrary);
    _ui->actionEditMode_Compose->setChecked(
        is_arbitrary && editor != nullptr && editor->editMode() == BigCharWidget::TILE_COMPOSE_MODE);
}

void MainWindow::activatePalette(int palette_index)
{
    const std::array<QAction*, Palette::kPaletteCount> actions = {
        _ui->actionPalette_0,
        _ui->actionPalette_1,
        _ui->actionPalette_2,
        _ui->actionPalette_3,
        _ui->actionPalette_4,
        _ui->actionPalette_5,
    };

    const int clamped_index = std::clamp(palette_index, 0, Palette::kPaletteCount - 1);
    Palette::setActivePalette(clamped_index);

    for (size_t i = 0U; i < actions.size(); ++i) {
        actions[i]->setChecked(static_cast<int>(i) == clamped_index);
    }

    _ui->dockWidget_colors->update();
    _ui->tilesetWidget->update();
    _ui->charsetWidget->update();
    _ui->mapWidget->update();
    for (const DocumentSession& session : _sessions) {
        if (!session.isClosing && session.editorWidget != nullptr) {
            session.editorWidget->update();
        }
    }
}

void MainWindow::updateMenus()
{
    const bool has_documents = hasOpenDocuments();

    _ui->dockWidget_colors->setEnabled(has_documents);
    _ui->dockWidget_charset->setEnabled(has_documents);
    _ui->dockWidget_tileset->setEnabled(has_documents);
    _ui->dockWidget_map->setEnabled(has_documents);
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
    _ui->menuMap->setEnabled(has_documents);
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
        action->setEnabled(has_documents);
    }

    _ui->actionPaste->setEnabled(has_documents && hasValidClipboardPayload());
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
        if (session.isClosing || session.state == nullptr) {
            continue;
        }
        const bool is_modified = session.state->isModified();
        if (session.subWindow != nullptr) {
            session.subWindow->setWindowModified(is_modified);
        }
        if (is_modified) {
            any_modified = true;
        }
    }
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

void MainWindow::closeEvent(QCloseEvent* event)
{
    setSessionFiles();
    if (!closeAllDocuments()) {
        event->ignore();
        return;
    }

    event->accept();
    saveSettings();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    // Only show the "copy" drop cursor when at least one dragged file can be
    // opened or imported.
    if (event->mimeData()->hasUrls()
        && !FileUtils::classifyDroppedFiles(event->mimeData()->urls()).isEmpty()) {
        event->acceptProposedAction();
        return;
    }
    event->ignore();
}

void MainWindow::dropEvent(QDropEvent* event)
{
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
        }
    }
}

void MainWindow::runImportVICEDialog(const QString& preselected_path)
{
    ImportVICEDialog dialog(this);
    dialog.setFilepath(preselected_path);
    if (dialog.exec() == QDialog::Accepted) {
        ApplySubWindowPathAndTitle(
            this,
            _ui->mdiArea->currentSubWindow(),
            dialog.getFilepath(),
            QFileInfo(dialog.getFilepath()).baseName());
    }
}

void MainWindow::runImportKoalaDialog(const QString& preselected_path)
{
    ImportKoalaDialog dialog(this);
    dialog.setFilepath(preselected_path);
    if (dialog.exec() == QDialog::Accepted) {
        ApplySubWindowPathAndTitle(
            this,
            _ui->mdiArea->currentSubWindow(),
            dialog.getFilepath(),
            QFileInfo(dialog.getFilepath()).baseName());
    }
}

// Opens ImportImageDialog modally (optionally pre-loaded via drag-and-drop), transfers
// ownership of the converted State into an MDI DocumentSession on accept, and syncs
// the subwindow path and title from the imported image filename.
void MainWindow::runImportImageDialog(const QString& preselected_path)
{
    ImportImageDialog dialog(this);
    dialog.setFilepath(preselected_path);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    std::unique_ptr<State> imported_state = dialog.takeImportedState();
    if (adoptDocument(std::move(imported_state)) == nullptr) {
        return;
    }

    const QString filepath = dialog.getFilepath();
    ApplySubWindowPathAndTitle(
        this,
        _ui->mdiArea->currentSubWindow(),
        filepath,
        QFileInfo(filepath).baseName());
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::FocusIn
        && (watched == _ui->charsetWidget
            || watched == _ui->tilesetWidget
            || watched == _ui->mapWidget
            || qobject_cast<BigCharWidget*>(watched) != nullptr)) {
        _lastFocusedEditorWidget = qobject_cast<QWidget*>(watched);
        updateZoomStatus();
    }
    return QMainWindow::eventFilter(watched, event);
}

BigCharWidget* MainWindow::getBigcharWidget() const
{
    if (_activeRelay != nullptr && _activeRelay->activeState() != nullptr) {
        if (const DocumentSession* const session = findSessionByState(_activeRelay->activeState())) {
            if (!session->isClosing && session->editorWidget != nullptr) {
                return session->editorWidget.data();
            }
        }
    }

    const QList<QMdiSubWindow*> history = _ui->mdiArea->subWindowList(
        QMdiArea::WindowOrder::ActivationHistoryOrder);
    for (auto it = history.crbegin(); it != history.crend(); ++it) {
        const DocumentSession* const session = findSessionBySubWindow(*it);
        if (session != nullptr && !session->isClosing && session->editorWidget != nullptr) {
            return session->editorWidget.data();
        }
    }

    return nullptr;
}

State* MainWindow::getState() const
{
    if (_activeRelay != nullptr && _activeRelay->activeState() != nullptr) {
        if (const DocumentSession* const session = findSessionByState(_activeRelay->activeState())) {
            if (!session->isClosing) {
                return session->state.get();
            }
        }
    }

    if (BigCharWidget* const editor = getBigcharWidget()) {
        return editor->getState();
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

void MainWindow::teardownSessionForSubWindow(QObject* sub_window_obj)
{
    if (_isShuttingDown || sub_window_obj == nullptr) {
        return;
    }

    const auto it = std::find_if(
        _sessions.begin(),
        _sessions.end(),
        [sub_window_obj](const DocumentSession& session) {
            return static_cast<const QObject*>(session.rawSubWindow) == sub_window_obj;
        });
    if (it == _sessions.end()) {
        return;
    }

    const bool was_active = (_activeRelay->activeState() == it->state.get());
    for (const QMetaObject::Connection& conn : it->sessionConnections) {
        QObject::disconnect(conn);
    }
    it->sessionConnections.clear();

    if (was_active) {
        _activeRelay->setActiveState(nullptr);
    }

    _sessions.erase(it);

    if (was_active) {
        onSubWindowActivated(_ui->mdiArea->currentSubWindow());
    } else {
        updateMenus();
        updateWindowModifiedFlag();
    }
}

void MainWindow::on_actionExit_triggered()
{
    setSessionFiles();
    if (closeAllDocuments()) {
        saveSettings();
        QApplication::exit();
    }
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
        preferences.getLastUsedDirectory(),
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
    State* const state = getState();
    if (state == nullptr) {
        return;
    }
    ExportDialog dialog(state, this);
    dialog.exec();
}

void MainWindow::on_actionExportAsImage_triggered()
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }
    ExportImageDialog dialog(state, this);
    dialog.exec();
}

void MainWindow::on_actionInvert_triggered()
{
    State* const state = getState();
    const BigCharWidget* const editor = getBigcharWidget();
    if (state != nullptr && editor != nullptr) {
        state->tileInvert(editor->getTileIndex());
    }
}

void MainWindow::on_actionFlipHorizontally_triggered()
{
    State* const state = getState();
    const BigCharWidget* const editor = getBigcharWidget();
    if (state != nullptr && editor != nullptr) {
        state->tileFlipHorizontally(editor->getTileIndex());
    }
}

void MainWindow::on_actionFlipVertically_triggered()
{
    State* const state = getState();
    const BigCharWidget* const editor = getBigcharWidget();
    if (state != nullptr && editor != nullptr) {
        state->tileFlipVertically(editor->getTileIndex());
    }
}

void MainWindow::on_actionRotate_triggered()
{
    State* const state = getState();
    const BigCharWidget* const editor = getBigcharWidget();
    if (state != nullptr && editor != nullptr) {
        state->tileRotate(editor->getTileIndex());
    }
}

void MainWindow::on_actionClearCharacter_triggered()
{
    State* const state = getState();
    const BigCharWidget* const editor = getBigcharWidget();
    if (state != nullptr && editor != nullptr) {
        state->tileClear(editor->getTileIndex());
    }
}

void MainWindow::on_actionShiftLeft_triggered()
{
    State* const state = getState();
    const BigCharWidget* const editor = getBigcharWidget();
    if (state != nullptr && editor != nullptr) {
        state->tileShiftLeft(editor->getTileIndex());
    }
}

void MainWindow::on_actionShiftRight_triggered()
{
    State* const state = getState();
    const BigCharWidget* const editor = getBigcharWidget();
    if (state != nullptr && editor != nullptr) {
        state->tileShiftRight(editor->getTileIndex());
    }
}

void MainWindow::on_actionShiftUp_triggered()
{
    State* const state = getState();
    const BigCharWidget* const editor = getBigcharWidget();
    if (state != nullptr && editor != nullptr) {
        state->tileShiftUp(editor->getTileIndex());
    }
}

void MainWindow::on_actionShiftDown_triggered()
{
    State* const state = getState();
    const BigCharWidget* const editor = getBigcharWidget();
    if (state != nullptr && editor != nullptr) {
        state->tileShiftDown(editor->getTileIndex());
    }
}

void MainWindow::on_actionCut_triggered()
{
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
    State* const state = getState();
    if (state == nullptr) {
        return;
    }
    static_cast<void>(copySelectionToClipboard(state));
}

void MainWindow::on_actionPaste_triggered()
{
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
        state->paste(_ui->mapWidget->getCursorPos(), payload);
        return;
    }

    if (range.type == State::CopyRange::TILES) {
        state->paste(state->getTileIndex(), payload);
        return;
    }

    const int paste_char_pos = (_lastFocusedEditorWidget == _ui->charsetWidget)
        ? _ui->charsetWidget->getCursorPos()
        : state->getCharIndex();
    state->paste(paste_char_pos, payload);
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

void MainWindow::on_actionEmptyProject_triggered()
{
    auto state = std::make_unique<State>();
    adoptDocument(std::move(state));

    const QString untitled_title = tr("(untitled)");
    ApplySubWindowPathAndTitle(
        this,
        _ui->mdiArea->currentSubWindow(),
        untitled_title,
        untitled_title);
}

void MainWindow::on_actionC64DefaultUppercase_triggered()
{
    auto state = std::make_unique<State>();
    if (!state->openFile(QStringLiteral(":/res/c64-chargen-uppercase.bin")).isOk()) {
        return;
    }

    adoptDocument(std::move(state));
    const QString untitled_title = tr("(untitled)");
    ApplySubWindowPathAndTitle(
        this,
        _ui->mdiArea->currentSubWindow(),
        untitled_title,
        untitled_title);
}

void MainWindow::on_actionC64DefaultLowercase_triggered()
{
    auto state = std::make_unique<State>();
    if (!state->openFile(QStringLiteral(":/res/c64-chargen-lowercase.bin")).isOk()) {
        return;
    }

    adoptDocument(std::move(state));
    const QString untitled_title = tr("(untitled)");
    ApplySubWindowPathAndTitle(
        this,
        _ui->mdiArea->currentSubWindow(),
        untitled_title,
        untitled_title);
}

void MainWindow::on_actionTilesProperties_triggered()
{
    if (State* const state = getState()) {
        TilePropertiesDialog dialog(state, this);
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
    if (State* const state = getState()) {
        state->undo();
    }
}

void MainWindow::on_actionRedo_triggered()
{
    if (State* const state = getState()) {
        state->redo();
    }
}

void MainWindow::on_radioButton_background_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    activateRadioButtonIndex(State::PEN_BACKGROUND);
}

void MainWindow::on_radioButton_foreground_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    activateRadioButtonIndex(State::PEN_FOREGROUND);
}

void MainWindow::on_radioButton_multicolor1_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    activateRadioButtonIndex(State::PEN_MULTICOLOR1);
}

void MainWindow::on_radioButton_multicolor2_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    activateRadioButtonIndex(State::PEN_MULTICOLOR2);
}

void MainWindow::on_radioButton_background3_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    activateRadioButtonIndex(State::PEN_BACKGROUND3);
}

void MainWindow::on_actionBackground_triggered()
{
    activateRadioButtonIndex(State::PEN_BACKGROUND);
}

void MainWindow::on_actionForeground_triggered()
{
    activateRadioButtonIndex(State::PEN_FOREGROUND);
}

void MainWindow::on_actionMulti_Color_1_triggered()
{
    activateRadioButtonIndex(State::PEN_MULTICOLOR1);
}

void MainWindow::on_actionMulti_Color_2_triggered()
{
    activateRadioButtonIndex(State::PEN_MULTICOLOR2);
}

void MainWindow::on_actionBackground_3_triggered()
{
    activateRadioButtonIndex(State::PEN_BACKGROUND3);
}

void MainWindow::on_radioButton_modeHiRes_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_HIRES);
    }
}

void MainWindow::on_radioButton_modeMulticolor_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    }
}

void MainWindow::on_radioButton_modeExtendedColor_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    }
}

void MainWindow::on_radioButton_modeBitmapHiRes_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
    }
}

void MainWindow::on_radioButton_modeBitmapMulticolor_toggled(bool checked)
{
    if (!checked) {
        return;
    }
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    }
}

void MainWindow::on_actionMode_HiRes_triggered()
{
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_HIRES);
    }
}

void MainWindow::on_actionMode_Multicolor_triggered()
{
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_MULTICOLOR);
    }
}

void MainWindow::on_actionMode_ExtendedColor_triggered()
{
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_EXTENDED_COLOR);
    }
}

void MainWindow::on_actionMode_BitmapHiRes_triggered()
{
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_BITMAP_HIRES);
    }
}

void MainWindow::on_actionMode_BitmapMulticolor_triggered()
{
    if (State* const state = getState()) {
        state->setCharacterMode(State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    }
}

void MainWindow::on_actionPalette_0_triggered()
{
    activatePalette(0);
}

void MainWindow::on_actionPalette_1_triggered()
{
    activatePalette(1);
}

void MainWindow::on_actionPalette_2_triggered()
{
    activatePalette(2);
}

void MainWindow::on_actionPalette_3_triggered()
{
    activatePalette(3);
}

void MainWindow::on_actionPalette_4_triggered()
{
    activatePalette(4);
}

void MainWindow::on_actionDocumentation_triggered()
{
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/ricardoquesada/vchar64/wiki/Documentation")));
}

void MainWindow::on_actionNext_Tile_triggered()
{
    int value = _spinBoxTileIndex->value() + 1;
    if (value > _spinBoxTileIndex->maximum()) {
        value = 0;
    }
    _spinBoxTileIndex->setValue(value);
}

void MainWindow::on_actionPrevious_Tile_triggered()
{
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
    Preferences& preferences = Preferences::getInstance();
    const QByteArray geometry = preferences.getMainWindowDefaultGeometry();
    const QByteArray window_state = preferences.getMainWindowDefaultState();
    restoreState(window_state, kStateVersion);
    restoreGeometry(geometry);

    if (const QScreen* const screen = QGuiApplication::primaryScreen()) {
        setGeometry(QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, size(), screen->geometry()));
    }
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
    _ui->mdiArea->closeActiveSubWindow();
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

void MainWindow::on_radioButton_charColorGlobal_toggled(bool checked)
{
    if (!checked) {
        return;
    }

    if (State* const state = getState()) {
        if (state->getForegroundColorMode() != State::FOREGROUND_COLOR_GLOBAL) {
            state->setForegroundColorMode(State::FOREGROUND_COLOR_GLOBAL);
        }
    }
}

void MainWindow::on_radioButton_charColorPerChar_toggled(bool checked)
{
    if (!checked) {
        return;
    }

    if (State* const state = getState()) {
        if (state->getForegroundColorMode() != State::FOREGROUND_COLOR_PER_TILE) {
            state->setForegroundColorMode(State::FOREGROUND_COLOR_PER_TILE);
        }
    }
}

void MainWindow::on_radioButton_charColorPerMapCell_toggled(bool checked)
{
    if (!checked) {
        return;
    }

    if (State* const state = getState()) {
        if (state->getForegroundColorMode() != State::FOREGROUND_COLOR_PER_CHAR) {
            state->setForegroundColorMode(State::FOREGROUND_COLOR_PER_CHAR);
        }
    }
}

void MainWindow::on_actionMap_Properties_triggered()
{
    if (State* const state = getState()) {
        MapPropertiesDialog dialog(state, this);
        dialog.exec();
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
    _ui->dockWidget_map->raise();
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
    _ui->dockWidget_map->raise();
}

void MainWindow::on_actionDelete_Map_triggered()
{
    State* const state = getState();
    if (state == nullptr || state->getMapCount() <= 1) {
        return;
    }

    state->mapDelete();
    _ui->dockWidget_map->raise();
}

void MainWindow::on_actionNext_Map_triggered()
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const int map_count = state->getMapCount();
    if (map_count <= 1) {
        return;
    }

    state->setMapIndex((state->getMapIndex() + 1) % map_count);
    _ui->dockWidget_map->raise();
}

void MainWindow::on_actionPrevious_Map_triggered()
{
    State* const state = getState();
    if (state == nullptr) {
        return;
    }

    const int map_count = state->getMapCount();
    if (map_count <= 1) {
        return;
    }

    state->setMapIndex((state->getMapIndex() + map_count - 1) % map_count);
    _ui->dockWidget_map->raise();
}

void MainWindow::onSpinBoxMapSizeX_valueChanged(int new_value)
{
    if (State* const state = getState()) {
        const QSize current_size = state->getMapSize();
        const QSize new_size(new_value, current_size.height());
        if (new_size != current_size) {
            state->setMapSize(new_size);
            if (state->getMapSize() != new_size) {
                // Snap the spinbox back when canResizeMapsTo() rejects the resize.
                onMapSizeUpdated();
                statusBar()->showMessage(
                    tr("Cannot resize maps: total cells across all maps would exceed 64 MiB."),
                    4000);
            }
        }
    }
}

void MainWindow::onSpinBoxMapSizeY_valueChanged(int new_value)
{
    if (State* const state = getState()) {
        const QSize current_size = state->getMapSize();
        const QSize new_size(current_size.width(), new_value);
        if (new_size != current_size) {
            state->setMapSize(new_size);
            if (state->getMapSize() != new_size) {
                // Snap the spinbox back when canResizeMapsTo() rejects the resize.
                onMapSizeUpdated();
                statusBar()->showMessage(
                    tr("Cannot resize maps: total cells across all maps would exceed 64 MiB."),
                    4000);
            }
        }
    }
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
        const QSignalBlocker block_x(_spinBoxMapX);
        const QSignalBlocker block_y(_spinBoxMapY);
        _spinBoxMapX->setValue(map_size.width());
        _spinBoxMapY->setValue(map_size.height());
    }

    updateMapActions();
}

void MainWindow::on_actionFill_Map_triggered()
{
    _ui->actionPaint_Mode->setChecked(false);
    _ui->actionFill_Map->setChecked(true);
    _ui->actionSelect_Mode->setChecked(false);

    _ui->mapWidget->setMode(MapWidget::FILL_MODE);
}

void MainWindow::on_actionPaint_Mode_triggered()
{
    _ui->actionPaint_Mode->setChecked(true);
    _ui->actionFill_Map->setChecked(false);
    _ui->actionSelect_Mode->setChecked(false);

    _ui->mapWidget->setMode(MapWidget::PAINT_MODE);
}

void MainWindow::on_actionSelect_Mode_triggered()
{
    _ui->actionPaint_Mode->setChecked(false);
    _ui->actionFill_Map->setChecked(false);
    _ui->actionSelect_Mode->setChecked(true);

    _ui->mapWidget->setMode(MapWidget::SELECT_MODE);
}

void MainWindow::on_actionClear_Map_triggered()
{
    if (State* const state = getState()) {
        state->mapClear(state->getTileIndex());
    }
}

void MainWindow::on_actionToggle_MapGrid_triggered()
{
    _ui->mapWidget->enableGrid(_ui->actionToggle_MapGrid->isChecked());
}

void MainWindow::on_actionToggle_CharsetGrid_triggered()
{
    _ui->charsetWidget->enableGrid(_ui->actionToggle_CharsetGrid->isChecked());
}

void MainWindow::on_actionToggle_TilesetGrid_triggered()
{
    _ui->tilesetWidget->enableGrid(_ui->actionToggle_TilesetGrid->isChecked());
}

void MainWindow::on_actionCloneCurrentProject_triggered()
{
    const State* const current_state = getState();
    if (current_state == nullptr) {
        return;
    }

    auto new_state = std::make_unique<State>();
    new_state->copyState(*current_state);
    adoptDocument(std::move(new_state));

    const QString untitled_title = tr("(untitled)");
    ApplySubWindowPathAndTitle(
        this,
        _ui->mdiArea->currentSubWindow(),
        untitled_title,
        untitled_title);
}

void MainWindow::on_actionPreferences_triggered()
{
    PreferencesDialog dialog(this);
    dialog.exec();
}

void MainWindow::on_actionPalette_5_triggered()
{
    activatePalette(5);
}

void MainWindow::on_actionRemove_Duplicate_Chars_triggered()
{
    vchar64::AssetOptimizationOptions options;
    options.removeDuplicateChars = true;
    applyOptimization(options, tr("Remove Duplicate Chars"));
}

void MainWindow::on_actionRemove_Duplicate_Tiles_triggered()
{
    vchar64::AssetOptimizationOptions options;
    options.removeDuplicateTiles = true;
    applyOptimization(options, tr("Remove Duplicate Tiles"));
}

void MainWindow::on_actionRemove_Unused_Chars_triggered()
{
    vchar64::AssetOptimizationOptions options;
    options.removeUnusedChars = true;
    applyOptimization(options, tr("Remove Unused Chars"));
}

void MainWindow::on_actionRemove_Unused_Tiles_triggered()
{
    vchar64::AssetOptimizationOptions options;
    options.removeUnusedTiles = true;
    applyOptimization(options, tr("Remove Unused Tiles"));
}

void MainWindow::on_actionSort_Tiles_By_Color_triggered()
{
    vchar64::AssetOptimizationOptions options;
    options.tileSortMode = vchar64::TileSortMode::kColorIndex;
    applyOptimization(options, tr("Sort Tiles by Color"));
}

void MainWindow::on_actionOptimize_Compress_triggered()
{
    const State* const state = getState();
    if (state == nullptr) {
        return;
    }

    OptimizeDialog dialog(state, this);
    if (dialog.exec() == QDialog::Accepted) {
        applyOptimization(dialog.options(), tr("Optimize Assets"));
    }
}

MainWindow::DocumentSession* MainWindow::findSessionByState(const State* target_state) noexcept
{
    if (target_state == nullptr) {
        return nullptr;
    }

    for (DocumentSession& session : _sessions) {
        if (session.state.get() == target_state) {
            return &session;
        }
    }
    return nullptr;
}

const MainWindow::DocumentSession* MainWindow::findSessionByState(
    const State* target_state) const noexcept
{
    if (target_state == nullptr) {
        return nullptr;
    }

    for (const DocumentSession& session : _sessions) {
        if (session.state.get() == target_state) {
            return &session;
        }
    }
    return nullptr;
}

MainWindow::DocumentSession* MainWindow::findSessionBySubWindow(
    const QMdiSubWindow* sub_window) noexcept
{
    if (sub_window == nullptr) {
        return nullptr;
    }

    for (DocumentSession& session : _sessions) {
        if (session.rawSubWindow == sub_window && !session.isClosing) {
            return &session;
        }
    }
    return nullptr;
}

const MainWindow::DocumentSession* MainWindow::findSessionBySubWindow(
    const QMdiSubWindow* sub_window) const noexcept
{
    if (sub_window == nullptr) {
        return nullptr;
    }

    for (const DocumentSession& session : _sessions) {
        if (session.rawSubWindow == sub_window && !session.isClosing) {
            return &session;
        }
    }
    return nullptr;
}

MainWindow::DocumentSession* MainWindow::findSessionByEditor(const BigCharWidget* editor) noexcept
{
    if (editor == nullptr) {
        return nullptr;
    }

    for (DocumentSession& session : _sessions) {
        if (session.editorWidget.data() == editor) {
            return &session;
        }
    }
    return nullptr;
}

bool MainWindow::hasOpenDocuments() const noexcept
{
    for (const DocumentSession& session : _sessions) {
        if (!session.isClosing && session.state != nullptr) {
            return true;
        }
    }
    return false;
}
