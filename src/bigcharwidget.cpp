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

// Interactive zoomed pixel-grid canvas and MDI document lifecycle implementation.
//
// Implements VIC-II Hi-Res (8x8) and Multicolor (4x8 double-wide) pixel hit-testing,
// keyboard cursor navigation, undoable PaintTileCommand stroke submission, and the
// QMdiSubWindow close/save confirmation prompt (maybeSave()).

#include "bigcharwidget.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

#include <QByteArray>
#include <QCloseEvent>
#include <QColor>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QtEndian>

#include "core/indexformat.h"
#include "mainwindow.h"
#include "state.h"
#include "utils.h"

namespace {

// Minimum magnification (logical px per C64 px) at which individual pixel borders
// are drawn; below this they would visually swamp the artwork.
constexpr qreal kMinPixelGridZoom = 4.0;

// Decodes a dragged character index (`0..4095`) from `"application/x-vchar64-char-index"`.
// Supports both 4-byte little-endian `qint32` payloads (emitted by `CharsetWidget`) and
// decimal ASCII strings (`"0".."4095"`), returning `std::nullopt` on invalid payloads.
[[nodiscard]] std::optional<int> DecodeCharIndexMime(const QMimeData* mime_data)
{
    if (mime_data == nullptr) {
        return std::nullopt;
    }
    const QString mime_type = QString::fromLatin1(BigCharWidget::kCharIndexMimeType);
    if (!mime_data->hasFormat(mime_type)) {
        return std::nullopt;
    }

    const QByteArray bytes = mime_data->data(mime_type);
    if (bytes.size() == static_cast<qsizetype>(sizeof(qint32))) {
        const qint32 raw_le = qFromLittleEndian<qint32>(bytes.constData());
        if (raw_le >= 0 && raw_le < State::kMaxBitmapChars) {
            return static_cast<int>(raw_le);
        }
    }

    bool ok = false;
    const int parsed = bytes.trimmed().toInt(&ok, 10);
    if (ok && parsed >= 0 && parsed < State::kMaxBitmapChars) {
        return parsed;
    }
    return std::nullopt;
}

} // namespace

BigCharWidget::BigCharWidget(State* state, QWidget* parent)
    : ViewportCanvas(parent)
    , _state(state)
{
    Q_ASSERT(state != nullptr && "Invalid State");

    _tileProperties = _state->getTileProperties();
    _tileIndex = _state->getTileIndex();
    _charIndex = _state->getCharIndexFromTileIndex(_tileIndex);

    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);
    // Fit the tile to the window (and keep re-fitting on resize) until the user
    // zooms or pans manually; this preserves the classic auto-sized editor.
    setAutoFitPreferred(true);
}

BigCharWidget::~BigCharWidget() = default;

int BigCharWidget::getTileIndex() const noexcept
{
    return _tileIndex;
}

QSize BigCharWidget::getTileSize() const noexcept
{
    return _tileProperties.size;
}

State* BigCharWidget::getState() const noexcept
{
    return _state.data();
}

void BigCharWidget::setEditMode(EditMode mode)
{
    const bool can_compose = (_state != nullptr) && _state->isArbitraryTileLayout();
    const EditMode resolved_mode = (mode == TILE_COMPOSE_MODE && can_compose)
        ? TILE_COMPOSE_MODE
        : PIXEL_PAINT_MODE;

    if (_editMode == resolved_mode) {
        return;
    }

    _editMode = resolved_mode;
    _commandMergeable = false;
    _lastStampedSubCell = QPoint(-1, -1);
    _dropTargetCell = QPoint(-1, -1);
    _cursorSubCell = QPoint(
        std::clamp(_cursorSubCell.x(), 0, std::max(0, _tileProperties.size.width() - 1)),
        std::clamp(_cursorSubCell.y(), 0, std::max(0, _tileProperties.size.height() - 1)));
    update();
}

BigCharWidget::EditMode BigCharWidget::editMode() const noexcept
{
    return _editMode;
}

void BigCharWidget::onTileIndexUpdated(int tile_index)
{
    if (_state == nullptr) {
        return;
    }
    if (_tileIndex != tile_index) {
        _tileIndex = tile_index;
        _charIndex = _state->getCharIndexFromTileIndex(_tileIndex);
        _lastStampedSubCell = QPoint(-1, -1);
        _commandMergeable = false;
        update();
    }
}

void BigCharWidget::onTilePropertiesUpdated()
{
    if (_state == nullptr) {
        return;
    }
    _tileProperties = _state->getTileProperties();
    _tileIndex = _state->getTileIndex();
    _charIndex = _state->getCharIndexFromTileIndex(_tileIndex);
    if (!_state->isArbitraryTileLayout()) {
        _editMode = PIXEL_PAINT_MODE;
    }
    _cursorPos = QPoint(
        std::clamp(_cursorPos.x(), 0, std::max(0, 8 * _tileProperties.size.width() - 1)),
        std::clamp(_cursorPos.y(), 0, std::max(0, 8 * _tileProperties.size.height() - 1)));
    _cursorSubCell = QPoint(
        std::clamp(_cursorSubCell.x(), 0, std::max(0, _tileProperties.size.width() - 1)),
        std::clamp(_cursorSubCell.y(), 0, std::max(0, _tileProperties.size.height() - 1)));
    _lastStampedSubCell = QPoint(-1, -1);
    _dropTargetCell = QPoint(-1, -1);
    _commandMergeable = false;
    notifyContentSizeChanged();
    update();
}

void BigCharWidget::onTileCompositionUpdated(int tile_index)
{
    if (_state == nullptr) {
        return;
    }
    if (tile_index == -1 || tile_index == _tileIndex) {
        _charIndex = _state->getCharIndexFromTileIndex(_tileIndex);
        update();
    }
}

void BigCharWidget::onTileUpdated(int tile_index)
{
    Q_UNUSED(tile_index)
    update();
}

void BigCharWidget::onCharacterModeChanged(State::CharacterMode mode)
{
    Q_UNUSED(mode)
    update();
}

void BigCharWidget::onMulticolorModeToggled(bool enabled)
{
    Q_UNUSED(enabled)
    update();
}

void BigCharWidget::onColorPropertiesUpdated(int pen)
{
    Q_UNUSED(pen)
    update();
}

void BigCharWidget::onCharsetUpdated()
{
    update();
}

void BigCharWidget::onFileLoaded()
{
    onTilePropertiesUpdated();
}

QSizeF BigCharWidget::contentSize() const
{
    return QSizeF(
        static_cast<qreal>(8 * std::max(1, _tileProperties.size.width())),
        static_cast<qreal>(8 * std::max(1, _tileProperties.size.height())));
}

void BigCharWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);
    paintBackdrop(painter, event->rect());

    if (_state == nullptr) {
        return;
    }

    painter.save();
    beginContentPaint(painter, event->rect());

    // Thin palette-colored lines between C64 pixels act as a pixel grid. They are
    // dropped when pixels get too small, where they would swamp the artwork.
    if (zoomFactor() >= kMinPixelGridZoom) {
        QPen pixel_grid_pen(QWidget::palette().color(QWidget::backgroundRole()));
        pixel_grid_pen.setCosmetic(true);
        painter.setPen(pixel_grid_pen);
    } else {
        painter.setPen(Qt::NoPen);
    }

    const QSizeF one_c64_pixel(1.0, 1.0);
    const int active_char_count = _state->activeCharCount();
    for (int row = 0; row < _tileProperties.size.height(); ++row) {
        for (int col = 0; col < _tileProperties.size.width(); ++col) {
            const int char_index = _state->getTileCharIndex(_tileIndex, col, row);
            if (char_index >= 0 && char_index < active_char_count) {
                utilsDrawCharInPainterForTile(
                    _state.data(),
                    &painter,
                    one_c64_pixel,
                    QPoint(0, 0),
                    QPoint(col, row),
                    _tileIndex,
                    char_index);
            }
        }
    }

    const bool is_composing = (_editMode == TILE_COMPOSE_MODE && _state->isArbitraryTileLayout());
    if (is_composing) {
        paintComposeOverlay(painter);
    } else {
        paintCursor(painter);
    }
    paintDropTarget(painter);
    paintSeparators(painter);
    paintFocus(painter);
    painter.restore();

    if (is_composing) {
        paintComposeBadges(painter);
    }
}

void BigCharWidget::mousePressEvent(QMouseEvent* event)
{
    event->accept();
    if (_state == nullptr || !isInsideContent(event->position())) {
        return;
    }

    const QPoint pixel = clampedPixelAt(event->position());
    const int pixel_x = pixel.x();
    const int pixel_y = pixel.y();

    if (_editMode == TILE_COMPOSE_MODE && _state->isArbitraryTileLayout()) {
        const int sub_x = pixel_x / 8;
        const int sub_y = pixel_y / 8;
        _cursorSubCell = QPoint(sub_x, sub_y);

        if (event->button() == Qt::LeftButton) {
            const int target_char = _state->getCharIndex();
            const bool will_change = (_state->getTileCharIndex(_tileIndex, sub_x, sub_y) != target_char);
            if (will_change) {
                _state->setTileCharIndex(_tileIndex, sub_x, sub_y, target_char, false);
            }
            _lastStampedSubCell = _cursorSubCell;
            // Only merge subsequent drag cells if this press pushed a non-mergeable head command;
            // otherwise the first changed drag cell starts a fresh undo step.
            _commandMergeable = will_change;
        } else if (event->button() == Qt::RightButton) {
            _commandMergeable = false;
            const int picked_char = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
            if (picked_char >= 0 && picked_char < _state->activeCharCount()) {
                _state->setCharIndex(picked_char);
            }
        }

        const int active_sub_char = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
        const int usage_count = (active_sub_char >= 0) ? _state->charUsageCount(active_sub_char) : 0;
        MainWindow::getInstance()->showMessageOnStatusBar(
            tr("x: %1, y: %2 | Cell: (%3, %4) | Char: %5 [shared: %6x]")
                .arg(pixel_x)
                .arg(pixel_y)
                .arg(sub_x)
                .arg(sub_y)
                .arg(vchar64::formatIndexDecHex(active_sub_char))
                .arg(usage_count));
        update();
        return;
    }

    _cursorPos = QPoint(pixel_x, pixel_y);
    const int selected_pen = _state->getSelectedPen();

    if (event->button() == Qt::LeftButton) {
        paintPixel(pixel_x, pixel_y, selected_pen);
    } else if (event->button() == Qt::RightButton) {
        paintPixel(pixel_x, pixel_y, State::PEN_BACKGROUND);
    }

    _commandMergeable = true;
}

void BigCharWidget::mouseMoveEvent(QMouseEvent* event)
{
    event->accept();
    if (_state == nullptr) {
        return;
    }

    const QPoint pixel = clampedPixelAt(event->position());
    const int pixel_x = pixel.x();
    const int pixel_y = pixel.y();
    const int sub_x = pixel_x / 8;
    const int sub_y = pixel_y / 8;

    if (event->buttons() == Qt::NoButton) {
        if (!isInsideContent(event->position())) {
            return;
        }
        if (_editMode == TILE_COMPOSE_MODE && _state->isArbitraryTileLayout()) {
            const int sub_char = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
            const int usage_count = (sub_char >= 0) ? _state->charUsageCount(sub_char) : 0;
            MainWindow::getInstance()->showMessageOnStatusBar(
                tr("x: %1, y: %2 | Cell: (%3, %4) | Char: %5 [shared: %6x]")
                    .arg(pixel_x)
                    .arg(pixel_y)
                    .arg(sub_x)
                    .arg(sub_y)
                    .arg(vchar64::formatIndexDecHex(sub_char))
                    .arg(usage_count));
        } else {
            MainWindow::getInstance()->showMessageOnStatusBar(tr("x: %1, y: %2").arg(pixel_x).arg(pixel_y));
        }
        return;
    }

    if (_editMode == TILE_COMPOSE_MODE && _state->isArbitraryTileLayout()) {
        const QPoint sub_cell(sub_x, sub_y);
        _cursorSubCell = sub_cell;
        const Qt::MouseButtons buttons = event->buttons();
        if (buttons == Qt::LeftButton) {
            if (sub_cell != _lastStampedSubCell) {
                const int target_char = _state->getCharIndex();
                const bool will_change = (_state->getTileCharIndex(_tileIndex, sub_x, sub_y) != target_char);
                if (will_change) {
                    _state->setTileCharIndex(
                        _tileIndex,
                        sub_x,
                        sub_y,
                        target_char,
                        _commandMergeable);
                    _commandMergeable = true;
                }
                _lastStampedSubCell = sub_cell;
            }
        } else if (buttons == Qt::RightButton) {
            const int picked_char = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
            if (picked_char >= 0 && picked_char < _state->activeCharCount()) {
                _state->setCharIndex(picked_char);
            }
        }
        update();
        return;
    }

    _cursorPos = QPoint(pixel_x, pixel_y);
    const int selected_pen = _state->getSelectedPen();
    const Qt::MouseButtons buttons = event->buttons();
    if (buttons == Qt::LeftButton) {
        paintPixel(pixel_x, pixel_y, selected_pen);
    } else if (buttons == Qt::RightButton) {
        paintPixel(pixel_x, pixel_y, State::PEN_BACKGROUND);
    }

    _commandMergeable = true;
}

void BigCharWidget::mouseReleaseEvent(QMouseEvent* event)
{
    event->accept();
    _commandMergeable = false;
    _lastStampedSubCell = QPoint(-1, -1);
}

void BigCharWidget::leaveEvent(QEvent* event)
{
    _lastStampedSubCell = QPoint(-1, -1);
    QWidget::leaveEvent(event);
}

void BigCharWidget::keyPressEvent(QKeyEvent* event)
{
    event->accept();
    if (_state == nullptr) {
        return;
    }

    if (_editMode == TILE_COMPOSE_MODE && _state->isArbitraryTileLayout()) {
        bool compose_updated = false;
        const QPoint old_sub_cell = _cursorSubCell;

        switch (event->key()) {
        case Qt::Key_Left:
            _cursorSubCell += { -1, 0 };
            break;
        case Qt::Key_Right:
            _cursorSubCell += { +1, 0 };
            break;
        case Qt::Key_Up:
            _cursorSubCell += { 0, -1 };
            break;
        case Qt::Key_Down:
            _cursorSubCell += { 0, +1 };
            break;
        case Qt::Key_Space:
        case Qt::Key_Return:
        case Qt::Key_Enter:
            _state->setTileCharIndex(
                _tileIndex,
                _cursorSubCell.x(),
                _cursorSubCell.y(),
                _state->getCharIndex(),
                false);
            compose_updated = true;
            break;
        default:
            QWidget::keyPressEvent(event);
            return;
        }

        _cursorSubCell = QPoint(
            std::clamp(_cursorSubCell.x(), 0, std::max(0, _tileProperties.size.width() - 1)),
            std::clamp(_cursorSubCell.y(), 0, std::max(0, _tileProperties.size.height() - 1)));
        if (old_sub_cell != _cursorSubCell) {
            compose_updated = true;
        }

        if (compose_updated) {
            ensureContentVisible(QRectF(
                static_cast<qreal>(_cursorSubCell.x() * 8),
                static_cast<qreal>(_cursorSubCell.y() * 8),
                8.0,
                8.0));
            const int sub_char = _state->getTileCharIndex(_tileIndex, _cursorSubCell.x(), _cursorSubCell.y());
            const int usage_count = (sub_char >= 0) ? _state->charUsageCount(sub_char) : 0;
            MainWindow::getInstance()->showMessageOnStatusBar(
                tr("x: %1, y: %2 | Cell: (%3, %4) | Char: %5 [shared: %6x]")
                    .arg(_cursorSubCell.x() * 8)
                    .arg(_cursorSubCell.y() * 8)
                    .arg(_cursorSubCell.x())
                    .arg(_cursorSubCell.y())
                    .arg(vchar64::formatIndexDecHex(sub_char))
                    .arg(usage_count));
            update();
        }
        return;
    }

    bool needs_update = false;
    const bool is_multicolor = _state->shouldBeDisplayedInMulticolor2(_tileIndex);
    const bool is_ecm = _state->isExtendedColorMode();
    const bool is_bitmap_hires = _state->isBitmapHiResMode();
    const QPoint old_cursor_pos = _cursorPos;
    const int step_x = is_multicolor ? 2 : 1;

    switch (event->key()) {
    case Qt::Key_Left:
        _cursorPos += { -step_x, 0 };
        break;
    case Qt::Key_Right:
        _cursorPos += { +step_x, 0 };
        break;
    case Qt::Key_Down:
        _cursorPos += { 0, +1 };
        break;
    case Qt::Key_Up:
        _cursorPos += { 0, -1 };
        break;
    case Qt::Key_1:
        paintPixel(
            _cursorPos.x(),
            _cursorPos.y(),
            is_bitmap_hires ? State::PEN_MULTICOLOR2 : State::PEN_BACKGROUND);
        needs_update = true;
        break;
    case Qt::Key_2:
        paintPixel(
            _cursorPos.x(),
            _cursorPos.y(),
            is_bitmap_hires ? State::PEN_MULTICOLOR1 : State::PEN_FOREGROUND);
        needs_update = true;
        break;
    case Qt::Key_3:
        if (is_multicolor || is_ecm || is_bitmap_hires) {
            paintPixel(_cursorPos.x(), _cursorPos.y(), State::PEN_MULTICOLOR1);
            needs_update = true;
        }
        break;
    case Qt::Key_4:
        if (is_multicolor || is_ecm || is_bitmap_hires) {
            paintPixel(_cursorPos.x(), _cursorPos.y(), State::PEN_MULTICOLOR2);
            needs_update = true;
        }
        break;
    case Qt::Key_5:
        if (is_ecm) {
            paintPixel(_cursorPos.x(), _cursorPos.y(), State::PEN_BACKGROUND3);
            needs_update = true;
        }
        break;
    case Qt::Key_Space:
        cyclePixel(_cursorPos.x(), _cursorPos.y());
        needs_update = true;
        break;
    default:
        QWidget::keyPressEvent(event);
        break;
    }

    _cursorPos = QPoint(
        std::clamp(_cursorPos.x(), 0, std::max(0, 8 * _tileProperties.size.width() - step_x)),
        std::clamp(_cursorPos.y(), 0, std::max(0, 8 * _tileProperties.size.height() - 1)));

    if (old_cursor_pos != _cursorPos) {
        needs_update = true;
    }

    if (needs_update) {
        ensureContentVisible(QRectF(
            static_cast<qreal>(_cursorPos.x()),
            static_cast<qreal>(_cursorPos.y()),
            static_cast<qreal>(step_x),
            1.0));
        update();
        MainWindow::getInstance()->showMessageOnStatusBar(
            tr("x: %1, y: %2").arg(_cursorPos.x()).arg(_cursorPos.y()));
    }
}

void BigCharWidget::closeEvent(QCloseEvent* event)
{
    if (!maybeSave()) {
        event->ignore();
        return;
    }

    // Mark the owning DocumentSession as closing immediately so MainWindow
    // excludes this subwindow before Qt's deferred WA_DeleteOnClose runs.
    MainWindow::getInstance()->notifyEditorClosing(this);
    event->accept();
}

void BigCharWidget::dragEnterEvent(QDragEnterEvent* event)
{
    // Ignore non-char drags (e.g., OS file drops) so they bubble up to MainWindow.
    const std::optional<int> dragged_char = DecodeCharIndexMime(event->mimeData());
    if (_state == nullptr
        || !_state->isArbitraryTileLayout()
        || !dragged_char.has_value()
        || *dragged_char >= _state->activeCharCount()) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
}

void BigCharWidget::dragMoveEvent(QDragMoveEvent* event)
{
    const std::optional<int> dragged_char = DecodeCharIndexMime(event->mimeData());
    if (_state == nullptr
        || !_state->isArbitraryTileLayout()
        || !dragged_char.has_value()
        || *dragged_char >= _state->activeCharCount()) {
        if (_dropTargetCell != QPoint(-1, -1)) {
            _dropTargetCell = QPoint(-1, -1);
            update();
        }
        event->ignore();
        return;
    }

    const std::optional<QPoint> target_cell = subCellAt(event->position());
    if (!target_cell.has_value()) {
        if (_dropTargetCell != QPoint(-1, -1)) {
            _dropTargetCell = QPoint(-1, -1);
            update();
        }
        event->ignore();
        return;
    }

    if (_dropTargetCell != *target_cell) {
        _dropTargetCell = *target_cell;
        update();
    }
    event->acceptProposedAction();
}

void BigCharWidget::dragLeaveEvent(QDragLeaveEvent* event)
{
    _dropTargetCell = QPoint(-1, -1);
    event->accept();
    update();
}

void BigCharWidget::dropEvent(QDropEvent* event)
{
    const std::optional<int> dropped_char = DecodeCharIndexMime(event->mimeData());
    if (_state == nullptr
        || !_state->isArbitraryTileLayout()
        || !dropped_char.has_value()
        || *dropped_char >= _state->activeCharCount()) {
        _dropTargetCell = QPoint(-1, -1);
        event->ignore();
        update();
        return;
    }

    const std::optional<QPoint> target_cell = subCellAt(event->position());
    _dropTargetCell = QPoint(-1, -1);
    if (!target_cell.has_value()) {
        event->ignore();
        update();
        return;
    }

    _cursorSubCell = *target_cell;
    _state->setTileCharIndex(_tileIndex, target_cell->x(), target_cell->y(), *dropped_char, false);
    event->acceptProposedAction();
    update();
}

void BigCharWidget::paintCursor(QPainter& painter)
{
    if (_state == nullptr) {
        return;
    }

    painter.setBrush(QColor(0, 0, 255, 24));
    QPen cursor_pen;
    cursor_pen.setColor({ 149, 195, 244, 255 });
    cursor_pen.setStyle(Qt::SolidLine);
    cursor_pen.setWidth(hasFocus() ? 3 : 1);
    cursor_pen.setCosmetic(true);
    painter.setPen(cursor_pen);

    int bit_width = 1;
    int cursor_pixel_x = _cursorPos.x();
    if (_state->shouldBeDisplayedInMulticolor2(_tileIndex)) {
        bit_width = 2;
        cursor_pixel_x = (cursor_pixel_x / 2) * 2;
    }

    painter.drawRect(QRectF(
        static_cast<qreal>(cursor_pixel_x),
        static_cast<qreal>(_cursorPos.y()),
        static_cast<qreal>(bit_width),
        1.0));
}

void BigCharWidget::paintComposeOverlay(QPainter& painter)
{
    if (_state == nullptr) {
        return;
    }

    const int cursor_col = std::clamp(_cursorSubCell.x(), 0, std::max(0, _tileProperties.size.width() - 1));
    const int cursor_row = std::clamp(_cursorSubCell.y(), 0, std::max(0, _tileProperties.size.height() - 1));
    QPen compose_pen;
    compose_pen.setColor(QColor(255, 210, 64, 240));
    compose_pen.setStyle(Qt::SolidLine);
    compose_pen.setWidth(hasFocus() ? 3 : 2);
    compose_pen.setCosmetic(true);
    painter.setPen(compose_pen);
    painter.setBrush(QColor(255, 210, 64, 42));
    painter.drawRect(QRectF(
        static_cast<qreal>(cursor_col * 8),
        static_cast<qreal>(cursor_row * 8),
        8.0,
        8.0));
}

void BigCharWidget::paintDropTarget(QPainter& painter)
{
    if (_dropTargetCell.x() < 0
        || _dropTargetCell.y() < 0
        || _dropTargetCell.x() >= _tileProperties.size.width()
        || _dropTargetCell.y() >= _tileProperties.size.height()) {
        return;
    }

    QPen drop_pen;
    drop_pen.setColor(QColor(80, 220, 255, 245));
    drop_pen.setStyle(Qt::DashLine);
    drop_pen.setWidth(3);
    drop_pen.setCosmetic(true);
    painter.setPen(drop_pen);
    painter.setBrush(QColor(80, 220, 255, 56));
    painter.drawRect(QRectF(
        static_cast<qreal>(_dropTargetCell.x() * 8),
        static_cast<qreal>(_dropTargetCell.y() * 8),
        8.0,
        8.0));
}

void BigCharWidget::paintSeparators(QPainter& painter)
{
    QPen separator_pen;
    separator_pen.setColor({ 128, 128, 128, 196 });
    separator_pen.setWidth(2);
    separator_pen.setStyle(Qt::SolidLine);
    separator_pen.setCosmetic(true);
    painter.setPen(separator_pen);

    const qreal total_width = static_cast<qreal>(_tileProperties.size.width() * 8);
    const qreal total_height = static_cast<qreal>(_tileProperties.size.height() * 8);

    for (int col = 1; col < _tileProperties.size.width(); ++col) {
        const qreal line_x = static_cast<qreal>(col * 8);
        painter.drawLine(QPointF(line_x, 0.0), QPointF(line_x, total_height));
    }
    for (int row = 1; row < _tileProperties.size.height(); ++row) {
        const qreal line_y = static_cast<qreal>(row * 8);
        painter.drawLine(QPointF(0.0, line_y), QPointF(total_width, line_y));
    }
}

void BigCharWidget::paintFocus(QPainter& painter)
{
    if (!hasFocus()) {
        return;
    }

    QPen focus_pen;
    focus_pen.setColor({ 149, 195, 244, 255 });
    focus_pen.setWidth(3);
    focus_pen.setStyle(Qt::SolidLine);
    focus_pen.setCosmetic(true);
    painter.setPen(focus_pen);
    painter.setBrush(Qt::NoBrush);

    const qreal total_width = static_cast<qreal>(_tileProperties.size.width() * 8);
    const qreal total_height = static_cast<qreal>(_tileProperties.size.height() * 8);
    painter.drawRect(QRectF(0.0, 0.0, total_width, total_height));
}

void BigCharWidget::paintComposeBadges(QPainter& painter)
{
    if (_state == nullptr) {
        return;
    }

    // Evaluate cell size in screen pixels so the badge font stays crisp and
    // legible at any zoom level, and hide badges when cells shrink below 24 px.
    const int sub_cell_px = static_cast<int>(std::floor(8.0 * zoomFactor()));
    if (sub_cell_px < 24) {
        return;
    }

    QFont badge_font = painter.font();
    const int font_px = std::clamp(sub_cell_px / 4, 9, 13);
    badge_font.setPixelSize(font_px);
    badge_font.setBold(true);
    painter.setFont(badge_font);
    const QFontMetrics metrics(badge_font);

    const int active_char_count = _state->activeCharCount();
    for (int row = 0; row < _tileProperties.size.height(); ++row) {
        for (int col = 0; col < _tileProperties.size.width(); ++col) {
            const int char_index = _state->getTileCharIndex(_tileIndex, col, row);
            if (char_index < 0 || char_index >= active_char_count) {
                continue;
            }

            const QRectF cell_screen = contentRectToScreen(QRectF(
                static_cast<qreal>(col * 8),
                static_cast<qreal>(row * 8),
                8.0,
                8.0));

            const int hex_width = (char_index >= 256) ? 3 : 2;
            const QString badge_text = QStringLiteral("$%1")
                                           .arg(char_index, hex_width, 16, QLatin1Char('0'))
                                           .toUpper();
            const int text_width = metrics.horizontalAdvance(badge_text);
            const int text_height = metrics.height();
            const int pad_x = 3;
            const int pad_y = 1;
            const int box_width = text_width + pad_x * 2;
            const int box_height = text_height + pad_y * 2;
            const QRect badge_rect(
                static_cast<int>(std::floor(cell_screen.right())) - box_width - 2,
                static_cast<int>(std::floor(cell_screen.bottom())) - box_height - 2,
                box_width,
                box_height);

            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(0, 0, 0, 185));
            painter.drawRoundedRect(badge_rect, 2.0, 2.0);
            painter.setPen(QColor(255, 255, 255, 245));
            painter.drawText(badge_rect, Qt::AlignCenter, badge_text);
        }
    }
}

QPoint BigCharWidget::clampedPixelAt(const QPointF& pos) const
{
    const QPointF content_point = contentPointAt(pos);
    const int raw_x = static_cast<int>(std::floor(content_point.x()));
    const int raw_y = static_cast<int>(std::floor(content_point.y()));
    return QPoint(
        std::clamp(raw_x, 0, std::max(0, 8 * _tileProperties.size.width() - 1)),
        std::clamp(raw_y, 0, std::max(0, 8 * _tileProperties.size.height() - 1)));
}

std::optional<QPoint> BigCharWidget::subCellAt(const QPointF& pos) const
{
    if (!isInsideContent(pos)) {
        return std::nullopt;
    }
    const QPoint pixel = clampedPixelAt(pos);
    return QPoint(pixel.x() / 8, pixel.y() / 8);
}

bool BigCharWidget::maybeSave()
{
    if (_state == nullptr || !_state->isModified()) {
        return true;
    }

    QString doc_path = _state->getSavedFilename();
    if (doc_path.isEmpty()) {
        doc_path = _state->getLoadedFilename();
    }
    const QString doc_name = (!doc_path.isEmpty()
                                 && doc_path != QLatin1String("untitled")
                                 && !doc_path.startsWith(QLatin1String(":/")))
        ? QFileInfo(doc_path).fileName()
        : tr("(untitled)");

    const QMessageBox::StandardButton button_choice = QMessageBox::warning(
        this,
        tr("Unsaved Changes"),
        tr("'%1' has unsaved changes.\nDo you want to save your changes?").arg(doc_name),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);

    if (button_choice == QMessageBox::Save) {
        // Pass _state.data() explicitly rather than relying on activeSubWindow() so
        // closing a background MDI tab never saves the wrong project.
        return MainWindow::getInstance()->saveDocument(_state.data());
    }
    if (button_choice == QMessageBox::Cancel) {
        return false;
    }
    return true;
}

void BigCharWidget::paintPixel(int pixel_x, int pixel_y, int pen)
{
    if (_state == nullptr) {
        return;
    }

    int effective_pen = pen;
    int target_tile_pen = pen;
    if (!_state->shouldBeDisplayedInMulticolor2(_tileIndex)) {
        const bool is_bg = _state->isBackgroundPen(pen);
        effective_pen = is_bg ? State::PEN_BACKGROUND : State::PEN_FOREGROUND;
        // State::tileGetPen() returns raw 1-bit pixel values (0 or 1) in 1bpp modes.
        target_tile_pen = is_bg ? 0 : 1;
    }

    if (_state->tileGetPen(_tileIndex, QPoint(pixel_x, pixel_y)) != target_tile_pen) {
        _state->tilePaint(_tileIndex, QPoint(pixel_x, pixel_y), effective_pen, _commandMergeable);
    }

    update();
}

void BigCharWidget::cyclePixel(int pixel_x, int pixel_y)
{
    if (_state == nullptr) {
        return;
    }

    const int current_pen = std::clamp(_state->tileGetPen(_tileIndex, QPoint(pixel_x, pixel_y)), 0, 3);

    static constexpr std::array<int, 4> kNextPenMulticolor = {
        State::PEN_FOREGROUND,
        State::PEN_MULTICOLOR2,
        State::PEN_BACKGROUND,
        State::PEN_MULTICOLOR1,
    };
    static constexpr std::array<int, 2> kNextPenHiRes = {
        State::PEN_FOREGROUND,
        State::PEN_BACKGROUND,
    };

    const int next_pen = _state->shouldBeDisplayedInMulticolor2(_tileIndex)
        ? kNextPenMulticolor[static_cast<size_t>(current_pen)]
        : kNextPenHiRes[static_cast<size_t>(current_pen & 1)];

    paintPixel(pixel_x, pixel_y, next_pen);
}
