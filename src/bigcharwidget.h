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

#ifndef VCHAR64_BIGCHARWIDGET_H_
#define VCHAR64_BIGCHARWIDGET_H_

#include <optional>

#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QSizeF>
#include <QWidget>

#include "state.h"
#include "viewportcanvas.h"

// Magnified tile pixel and composition editor dock canvas.
//
// Binds exclusively to the active document via
// `ActiveDocumentRelay::setActiveState()`. Supports both pixel bitmap painting
// (`PIXEL_PAINT_MODE`) and Arbitrary tile sub-character stamping/drag-and-drop
// (`TILE_COMPOSE_MODE`). Pan and zoom come from `ViewportCanvas`: the tile
// auto-fits the dock until the user pinches, `Cmd`+scrolls, or pans, after
// which the view stays where they put it.
class BigCharWidget : public ViewportCanvas {
    Q_OBJECT

public:
    // Interactive edit mode: pixel painting, pixel flood fill, or arbitrary
    // tile composition.
    enum EditMode {
        PIXEL_PAINT_MODE = 0,
        TILE_COMPOSE_MODE = 1,
        PIXEL_FILL_MODE = 2,
    };

    // MIME type carrying a `0..4095` char index (4-byte LE `qint32` or decimal
    // ASCII) for drag-and-drop into `BigCharWidget`.
    static constexpr const char* kCharIndexMimeType = "application/x-vchar64-char-index";

    explicit BigCharWidget(QWidget* parent = nullptr);
    ~BigCharWidget() override;

    // Returns the tile index (`0 .. maxTiles() - 1`) currently magnified in
    // this inspector.
    [[nodiscard]] int getTileIndex() const noexcept;

    // Switches between pixel painting and sub-char composition
    // (`TILE_COMPOSE_MODE` requires Arbitrary layout).
    void setEditMode(EditMode mode);
    // Returns the active edit mode (`PIXEL_PAINT_MODE`, `PIXEL_FILL_MODE`, or
    // `TILE_COMPOSE_MODE`).
    [[nodiscard]] EditMode editMode() const noexcept;
    // Sets the pixel brush size (`1` for 1x1 pixel, `2` for 2x2 pixel block).
    void setBrushSize(int size);

public slots:
    // Rebinds the inspector to `state` (or `nullptr` when all documents close).
    void setActiveState(State* state);
    void onTileIndexUpdated(int tileIndex);
    void onTilePropertiesUpdated();
    void onTileCompositionUpdated(int tileIndex);
    void onTileUpdated(int tileIndex);
    void onBytesUpdated(int pos, int count);
    void onCharacterModeChanged(State::CharacterMode mode);
    void onMulticolorModeToggled(bool enabled);
    void onColorPropertiesUpdated(int pen);
    void onCharColorUpdated(int charIndex);
    void onCharsetUpdated();

protected:
    // Returns the magnified tile size in C64 pixels: `(8 * width) x (8 * height)`.
    [[nodiscard]] QSizeF contentSize() const override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

    // Content-space painters (run under the camera transform).
    void paintCursor(QPainter& painter);
    void paintComposeOverlay(QPainter& painter);
    void paintDropTarget(QPainter& painter);
    void paintSeparators(QPainter& painter, const QRectF& exposedLogical);
    void paintFocus(QPainter& painter);
    // Draws screen-space `$XX` char badges so their font stays readable at any
    // zoom level.
    void paintComposeBadges(QPainter& painter, const QRectF& exposedLogical);

    // Returns the C64 pixel under `pos`, clamped to the tile for drag
    // continuation.
    [[nodiscard]] QPoint clampedPixelAt(const QPointF& pos) const;
    // Returns the tile sub-char cell under `pos`, or `std::nullopt` outside the
    // tile.
    [[nodiscard]] std::optional<QPoint> subCellAt(const QPointF& pos) const;

    bool paintPixel(int x, int y, int pen, bool mergeable);
    void cyclePixel(int x, int y);

    int _tileIndex = 0;
    EditMode _editMode = PIXEL_PAINT_MODE;
    int _brushSize = 1;
    QPoint _cursorPos { 0, 0 };
    QPoint _cursorSubCell { 0, 0 };
    QPoint _lastStampedSubCell { -1, -1 };
    QPoint _dropTargetCell { -1, -1 };

    State::TileProperties _tileProperties { { 1, 1 }, 1 };
    QPointer<State> _state; // Non-owning; owned by MainWindow::DocumentSession.
    // Reusable <= 256 KiB premultiplied tile buffer for single-blit painting.
    QImage _tileBuffer;
    bool _tileBufferDirty = true;
    int _tileBufferPaletteIndex = -1;
    int _tileBufferRoomIndex = -1;

    bool _draggingContent = false;
    bool _commandMergeable = false;
};

#endif // VCHAR64_BIGCHARWIDGET_H_
