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
 * @file bigcharwidget.h
 * @brief Per-document MDI subwindow magnified tile pixel editor (`vchar64` GUI target).
 */

#pragma once

#include <QPoint>
#include <QPointer>
#include <QSize>
#include <QWidget>

#include "state.h"

QT_BEGIN_NAMESPACE
class QDragEnterEvent;
class QDragLeaveEvent;
class QDragMoveEvent;
class QDropEvent;
class QEvent;
QT_END_NAMESPACE

/**
 * @brief Per-subwindow MDI tile pixel and composition editor view.
 *
 * Holds a non-owning reference to its document `State` (owned via RAII inside
 * `MainWindow::DocumentSession`). Supports both pixel bitmap painting (`PIXEL_PAINT_MODE`)
 * and Arbitrary tile sub-character stamping/drag-and-drop (`TILE_COMPOSE_MODE`).
 */
class BigCharWidget : public QWidget {
    Q_OBJECT

public:
    /** @brief Interactive edit mode: per-pixel bitmap painting or arbitrary tile sub-char composition. */
    enum EditMode {
        PIXEL_PAINT_MODE = 0,
        TILE_COMPOSE_MODE = 1,
    };

    /** @brief MIME type carrying a `0..4095` char index (4-byte LE `qint32` or decimal ASCII) for drag-and-drop into `BigCharWidget`. */
    static constexpr const char* kCharIndexMimeType = "application/x-vchar64-char-index";

    explicit BigCharWidget(State* state, QWidget* parent = nullptr);
    ~BigCharWidget() override;

    /** @brief Returns the tile index (`0 .. maxTiles() - 1`) currently magnified in this subwindow. */
    [[nodiscard]] int getTileIndex() const noexcept;
    /** @brief Returns the cached `[width x height]` character dimensions of a single tile. */
    [[nodiscard]] QSize getTileSize() const noexcept;
    /** @brief Returns the non-owning `State*` bound to this MDI subwindow (or `nullptr` after session teardown). */
    [[nodiscard]] State* getState() const noexcept;

    /** @brief Switches between pixel painting and sub-char composition (`TILE_COMPOSE_MODE` requires Arbitrary layout). */
    void setEditMode(EditMode mode);
    /** @brief Returns the active edit mode (`PIXEL_PAINT_MODE` or `TILE_COMPOSE_MODE`). */
    [[nodiscard]] EditMode editMode() const noexcept;

public slots:
    void onTileIndexUpdated(int tileIndex);
    void onTilePropertiesUpdated();
    void onTileCompositionUpdated(int tileIndex);
    void onTileUpdated(int tileIndex);
    void onCharacterModeChanged(State::CharacterMode mode);
    void onMulticolorModeToggled(bool enabled);
    void onColorPropertiesUpdated(int pen);
    void onCharsetUpdated();
    void onFileLoaded();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

    void paintCursor(QPainter& painter);
    void paintComposeOverlay(QPainter& painter);
    void paintDropTarget(QPainter& painter);
    void paintSeparators(QPainter& painter);
    void paintFocus(QPainter& painter);
    void recalculatePixelSize() noexcept;

    [[nodiscard]] bool maybeSave();

    void paintPixel(int x, int y, int pen);
    void cyclePixel(int x, int y);

    int _tileIndex = 0;
    int _charIndex = 0;
    EditMode _editMode = PIXEL_PAINT_MODE;
    QPoint _cursorPos { 0, 0 };
    QPoint _cursorSubCell { 0, 0 };
    QPoint _lastStampedSubCell { -1, -1 };
    QPoint _dropTargetCell { -1, -1 };

    State::TileProperties _tileProperties { { 1, 1 }, 1 };
    QPointer<State> _state; // non-owning; owned by MainWindow::DocumentSession

    QSize _pixelSize { 32, 32 };
    bool _commandMergeable = false;
};
