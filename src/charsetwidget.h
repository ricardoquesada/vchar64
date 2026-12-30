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

#ifndef VCHAR64_CHARSETWIDGET_H_
#define VCHAR64_CHARSETWIDGET_H_

#include <optional>
#include <vector>

#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QSize>
#include <QString>
#include <QWidget>
#include <QtGlobal>

#include "core/charsetimagecache.h"
#include "core/gridselection.h"
#include "state.h"
#include "zoomableview.h"

// Displays all active raw 8x8 glyphs (`0..activeCharCount() - 1`) of the active
// document in a 32-column grid.
//
// Binds exclusively to the currently active `State` via
// `ActiveDocumentRelay::setActiveState()` and supports single-glyph drag-out
// (`BigCharWidget::kCharIndexMimeType`) in Arbitrary layout mode. Hosted inside
// a `QScrollArea`; pinch and `Cmd`+scroll zoom are routed through a
// `ScrollAreaZoomController` that keeps the hovered glyph fixed on screen.
class CharsetWidget : public QWidget, public ZoomableView {
    Q_OBJECT

public:
    explicit CharsetWidget(QWidget* parent = nullptr);

    // Populates `copyRange` (`CopyRange::CHARS`) for the active glyph or
    // Shift-drag selection.
    void getSelectionRange(State::CopyRange* copyRange) const;
    // Returns the linear character index (`0..activeCharCount() - 1`) at the
    // top-left corner of the current selection.
    [[nodiscard]] int getCursorPos() const noexcept;
    // Returns all character indices covered by the current cursor or
    // rectangular selection.
    [[nodiscard]] std::vector<int> selectedCharIndices() const;

    [[nodiscard]] qreal zoomFactor() const override { return _zoomLevel; }
    // Clamps to `ScrollAreaZoomController` browser limits and compensates
    // scrollbars around `anchorPx`.
    void setZoomFactor(qreal zoom, std::optional<QPointF> anchorPx) override;
    // Fits the 32-column sheet width to the scroll-area viewport width.
    void zoomToFit() override;

    // Read-only access to the glyph cache telemetry for headless tests.
    [[nodiscard]] const CharsetImageCache& imageCache() const noexcept { return _imageCache; }

public slots:
    // Rebinds the dock to `state` (or `nullptr` when all MDI subwindows close).
    void setActiveState(State* state);
    void onCharIndexUpdated(int charIndex);
    void onCharacterModeChanged(State::CharacterMode mode);
    void onMulticolorModeToggled(bool state);
    void onColorPropertiesUpdated(int pen);
    void onTileColorUpdated(int tileIndex);
    void onCharColorUpdated(int charIndex);
    void onCharMaterialUpdated(int charIndex);
    void onMaterialPaletteUpdated();
    void onTileUpdated(int tileIndex);
    void onBytesUpdated(int pos, int count);
    void onCharsetUpdated();
    // Invalidates the glyph cache because tile size/interleave changes remap
    // per-char tile colors and modes.
    void onTilePropertiesUpdated();
    // Repaints when Arbitrary tile composition changes (updates `PER_TILE`
    // glyph colors).
    void onTileCompositionUpdated(int tileIndex);
    void enableGrid(bool enabled);
    void enableMaterialVision(bool enabled);

signals:
    // Emitted after the magnification changes (logical px per C64 px).
    void zoomChanged(qreal zoom);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    [[nodiscard]] QSize sizeHint() const override;

    void updateCharIndex(int charIndex);
    void paintFocus(QPainter& painter);

private:
    [[nodiscard]] int activeCharCount() const noexcept;
    [[nodiscard]] int rowCount() const noexcept;
    void updateGeometryMetrics();
    [[nodiscard]] QPoint mapMousePositionToCell(const QPoint& pos) const noexcept;
    // Formats status-bar text for a glyph cell, for example
    // `"x: 2, y: 2 | Char: 66 ($42)"`.
    [[nodiscard]] QString cellStatusMessage(const QPoint& cell) const;
    // Marks the cached glyph sheet stale and schedules a repaint.
    void invalidateCharsetImage();

    QPointer<State> _activeState;
    QPoint _cursorPos { 0, 0 };
    QPoint _dragStartPos { 0, 0 };
    int _dragCandidateChar = -1;
    vchar64::GridSelection _selection;
    int _charIndex = -1;
    QSize _sizeHint { 0, 0 };
    qreal _zoomLevel = 2.0;
    bool _displayGrid = false;
    bool _displayMaterialVision = false;
    CharsetImageCache _imageCache;
};

#endif // VCHAR64_CHARSETWIDGET_H_
