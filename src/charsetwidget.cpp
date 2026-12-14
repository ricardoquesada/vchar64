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

// CharsetWidget implementation for dynamic glyph-sheet rendering, zoom scaling, and selection.

#include "charsetwidget.h"

#include <algorithm>
#include <cmath>

#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QDrag>
#include <QEvent>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPointF>
#include <QString>
#include <QtEndian>

#include "bigcharwidget.h"
#include "core/indexformat.h"
#include "mainwindow.h"
#include "preferences.h"
#include "scrollareazoomcontroller.h"
#include "state.h"

namespace {

constexpr int kColumns = 32;
constexpr int kDefaultCharCount = 256;
constexpr int kOffset = 2;
// Zoom changes smaller than this are treated as no-ops.
constexpr qreal kZoomEpsilon = 1e-9;

// Computes a signed rectangular selection size spanning from `cursor_pos` to `target_cell`,
// inclusive of `cursor_pos`, clamped within the `kColumns x row_count` charset grid.
[[nodiscard]] QSize ComputeDragSelectionSize(
    const QPoint& cursor_pos,
    const QPoint& target_cell,
    int row_count) noexcept
{
    int end_col = target_cell.x();
    int end_row = target_cell.y();
    if (end_col >= cursor_pos.x()) {
        ++end_col;
    }
    if (end_row >= cursor_pos.y()) {
        ++end_row;
    }

    return QSize(
        std::clamp(end_col - cursor_pos.x(), -cursor_pos.x(), kColumns - cursor_pos.x()),
        std::clamp(end_row - cursor_pos.y(), -cursor_pos.y(), row_count - cursor_pos.y()));
}

} // namespace

CharsetWidget::CharsetWidget(QWidget* parent)
    : QWidget(parent)
{
    updateGeometryMetrics();
    setMouseTracking(true);
}

bool CharsetWidget::hasSelection() const noexcept
{
    return (_selecting && _selectingSize.width() != 0 && _selectingSize.height() != 0);
}

void CharsetWidget::getSelectionRange(State::CopyRange* copy_range) const
{
    Q_ASSERT(copy_range != nullptr);

    QPoint normalized_origin = _cursorPos;
    QSize normalized_size = _selecting ? _selectingSize : QSize(1, 1);

    if (normalized_size.width() < 0) {
        normalized_origin.setX(_cursorPos.x() + normalized_size.width());
        normalized_size.setWidth(-normalized_size.width() + 1);
    }

    if (normalized_size.height() < 0) {
        normalized_origin.setY(_cursorPos.y() + normalized_size.height());
        normalized_size.setHeight(-normalized_size.height() + 1);
    }

    copy_range->offset = normalized_origin.y() * kColumns + normalized_origin.x();
    copy_range->blockSize = normalized_size.width();
    copy_range->count = normalized_size.height();
    copy_range->skip = kColumns - normalized_size.width();
    copy_range->sourceRowWidth = kColumns;
    copy_range->type = State::CopyRange::CHARS;
    copy_range->tileProperties.size = { -1, -1 };
    copy_range->tileProperties.interleaved = -1;
    const int char_bytes = (_activeState != nullptr)
        ? static_cast<int>(_activeState->getCharsetBuffer().size())
        : State::CHAR_BUFFER_SIZE;
    const int color_bytes = (_activeState != nullptr)
        ? static_cast<int>(_activeState->getTileColors().size())
        : State::TILE_COLORS_BUFFER_SIZE;
    copy_range->bufferSize = char_bytes + color_bytes;
}

int CharsetWidget::getCursorPos() const noexcept
{
    return _cursorPos.y() * kColumns + _cursorPos.x();
}

void CharsetWidget::setZoomFactor(qreal zoom, std::optional<QPointF> anchor_px)
{
    const std::optional<qreal> clamped_zoom = ScrollAreaZoomController::clampBrowserZoom(zoom);
    if (!clamped_zoom.has_value() || std::abs(*clamped_zoom - _zoomLevel) < kZoomEpsilon) {
        return;
    }

    const qreal new_zoom = *clamped_zoom;
    ScrollAreaZoomController::rescaleAnchored(this, _zoomLevel, new_zoom, anchor_px, [this, new_zoom]() {
        _zoomLevel = new_zoom;
        updateGeometryMetrics();
        update();
    });
    emit zoomChanged(_zoomLevel);
}

void CharsetWidget::zoomToFit()
{
    const std::optional<qreal> fit_zoom = ScrollAreaZoomController::fitWidthZoom(
        this, static_cast<qreal>(kColumns * 8 + kOffset));
    if (fit_zoom.has_value()) {
        setZoomFactor(*fit_zoom, std::nullopt);
    }
}

void CharsetWidget::setActiveState(State* state)
{
    if (_activeState == state) {
        return;
    }

    _activeState = state;
    _imageCache.invalidate();
    _dragCandidateChar = -1;
    _selecting = false;
    _selectingSize = { 1, 1 };
    updateGeometryMetrics();

    if (state != nullptr) {
        onCharIndexUpdated(state->getCharIndex());
    } else {
        _charIndex = -1;
    }

    update();
}

void CharsetWidget::onCharIndexUpdated(int char_index)
{
    if (_selecting) {
        _selecting = false;
        _selectingSize = { 1, 1 };
    }

    const int max_char = std::max(0, activeCharCount() - 1);
    const int clamped_char_index = std::clamp(char_index, 0, max_char);
    _cursorPos.setX(clamped_char_index % kColumns);
    _cursorPos.setY(clamped_char_index / kColumns);
    _charIndex = clamped_char_index;
    update();
}

void CharsetWidget::onCharacterModeChanged(State::CharacterMode mode)
{
    Q_UNUSED(mode)
    updateGeometryMetrics();
    invalidateCharsetImage();
}

void CharsetWidget::onMulticolorModeToggled(bool state)
{
    Q_UNUSED(state)
    invalidateCharsetImage();
}

void CharsetWidget::onColorPropertiesUpdated(int pen)
{
    Q_UNUSED(pen)
    invalidateCharsetImage();
}

void CharsetWidget::onCharColorUpdated(int char_index)
{
    Q_UNUSED(char_index)
    invalidateCharsetImage();
}

void CharsetWidget::onTileUpdated(int tile_index)
{
    Q_UNUSED(tile_index)
    invalidateCharsetImage();
}

void CharsetWidget::onBytesUpdated(int pos, int count)
{
    Q_UNUSED(pos)
    Q_UNUSED(count)
    invalidateCharsetImage();
}

void CharsetWidget::onCharsetUpdated()
{
    updateGeometryMetrics();
    invalidateCharsetImage();
}

void CharsetWidget::onTilePropertiesUpdated()
{
    updateGeometryMetrics();
    invalidateCharsetImage();
}

void CharsetWidget::enableGrid(bool enabled)
{
    if (_displayGrid != enabled) {
        _displayGrid = enabled;
        update();
    }
}

void CharsetWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);

    // Fill the exposed device-coordinate rectangle before applying zoom scaling.
    painter.fillRect(event->rect(), QWidget::palette().color(QWidget::backgroundRole()));

    const State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    painter.scale(_zoomLevel, _zoomLevel);

    // One blit of the cached glyph sheet replaces per-glyph rasterizations per repaint.
    painter.drawImage(
        QPointF(static_cast<qreal>(kOffset), static_cast<qreal>(kOffset)),
        _imageCache.sync(*state));

    painter.setBrush(QColor(0, 0, 0));
    painter.setPen(Qt::NoPen);

    if (_displayGrid) {
        const int rows = rowCount();
        QPen grid_pen = painter.pen();
        grid_pen.setColor(Preferences::getInstance().getGridColor());
        grid_pen.setStyle(Qt::DashLine);
        grid_pen.setCosmetic(true);
        painter.setPen(grid_pen);

        for (int row = 0; row <= rows; ++row) {
            painter.drawLine(
                QPointF(static_cast<qreal>(kOffset), static_cast<qreal>(row * 8 + kOffset)),
                QPointF(static_cast<qreal>(kColumns * 8 + kOffset), static_cast<qreal>(row * 8 + kOffset)));
        }

        for (int col = 0; col <= kColumns; ++col) {
            painter.drawLine(
                QPointF(static_cast<qreal>(col * 8 + kOffset), static_cast<qreal>(kOffset)),
                QPointF(static_cast<qreal>(col * 8 + kOffset), static_cast<qreal>(rows * 8 + kOffset)));
        }
    }

    if (state->isExtendedColorMode()) {
        // Draw subtle dividers between rows 2, 4, and 6 separating the four 64-glyph ECM banks.
        QPen divider_pen;
        divider_pen.setColor(QColor(220, 220, 220, 180));
        divider_pen.setStyle(Qt::SolidLine);
        divider_pen.setCosmetic(true);
        painter.setPen(divider_pen);

        for (const int row : { 2, 4, 6 }) {
            const qreal line_y = static_cast<qreal>(row * 8 + kOffset);
            painter.drawLine(
                QPointF(static_cast<qreal>(kOffset), line_y),
                QPointF(static_cast<qreal>(kColumns * 8 + kOffset), line_y));
        }
    }

    QPen selection_pen;
    selection_pen.setColor({ 149, 195, 244, 255 });
    selection_pen.setWidthF(2.0);
    selection_pen.setCosmetic(true);
    selection_pen.setStyle(Qt::PenStyle::SolidLine);
    painter.setPen(selection_pen);

    if (_selecting) {
        // Shift origin +1 cell when dragging left/up so the box stays anchored on _cursorPos.
        const int cursor_adjust_x = _selectingSize.width() < 0 ? 1 : 0;
        const int cursor_adjust_y = _selectingSize.height() < 0 ? 1 : 0;

        painter.setBrush(QColor(149, 195, 244, 64));
        painter.drawRect(
            (_cursorPos.x() + cursor_adjust_x) * 8 + kOffset,
            (_cursorPos.y() + cursor_adjust_y) * 8 + kOffset,
            (_selectingSize.width() - cursor_adjust_x) * 8,
            (_selectingSize.height() - cursor_adjust_y) * 8);
    } else {
        painter.setBrush(QColor(128, 0, 0, 0));
        painter.drawRect(_cursorPos.x() * 8 + kOffset, _cursorPos.y() * 8 + kOffset, 8, 8);
    }

    paintFocus(painter);
}

void CharsetWidget::mousePressEvent(QMouseEvent* event)
{
    event->accept();

    if (_activeState == nullptr || event->button() != Qt::LeftButton) {
        _dragCandidateChar = -1;
        return;
    }

    const QPoint cell = mapMousePositionToCell(event->pos());
    const int max_char = std::max(0, activeCharCount() - 1);
    const int char_index = std::min(cell.x() + cell.y() * kColumns, max_char);

    if ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0) {
        _selecting = true;
        _selectingSize = ComputeDragSelectionSize(_cursorPos, cell, rowCount());
        _dragCandidateChar = -1;
    } else {
        if (_selecting) {
            _selecting = false;
            _selectingSize = { 1, 1 };
        }
        _dragStartPos = event->pos();
        _dragCandidateChar = char_index;
        updateCharIndex(char_index);
    }

    update();
}

void CharsetWidget::mouseMoveEvent(QMouseEvent* event)
{
    event->accept();

    if (_activeState == nullptr) {
        return;
    }

    const QPoint cell = mapMousePositionToCell(event->pos());

    if (event->buttons() == Qt::NoButton) {
        MainWindow::getInstance()->showMessageOnStatusBar(cellStatusMessage(cell));
        return;
    }

    if (event->buttons() == Qt::LeftButton) {
        const int drag_distance = (event->pos() - _dragStartPos).manhattanLength();
        const bool alt_drag = (event->modifiers() & Qt::AltModifier) != 0
            && drag_distance >= QApplication::startDragDistance();
        const bool outside_drag = !rect().contains(event->pos())
            && drag_distance >= QApplication::startDragDistance();

        if (_activeState->isArbitraryTileLayout()
            && _dragCandidateChar >= 0
            && (alt_drag || outside_drag)) {
            // Clear drag/selection state before QDrag::exec() enters its nested event loop.
            const int drag_char = _dragCandidateChar;
            _dragCandidateChar = -1;
            _selecting = false;
            _selectingSize = { 1, 1 };
            update();

            QByteArray payload_bytes(static_cast<qsizetype>(sizeof(qint32)), '\0');
            qToLittleEndian<qint32>(static_cast<qint32>(drag_char), payload_bytes.data());

            auto* mime_data = new QMimeData();
            mime_data->setData(QString::fromLatin1(BigCharWidget::kCharIndexMimeType), payload_bytes);

            auto* drag = new QDrag(this);
            drag->setMimeData(mime_data);

            const QImage& sheet = _imageCache.sync(*_activeState);
            const QImage glyph = sheet.copy((drag_char % kColumns) * 8, (drag_char / kColumns) * 8, 8, 8);
            const QPixmap preview = QPixmap::fromImage(glyph.scaled(16, 16, Qt::KeepAspectRatio, Qt::FastTransformation));
            drag->setPixmap(preview);
            drag->setHotSpot(QPoint(preview.width() / 2, preview.height() / 2));
            drag->exec(Qt::CopyAction);
            return;
        }

        if (_selecting
            || (event->modifiers() & Qt::ShiftModifier) != 0
            || drag_distance >= QApplication::startDragDistance()) {
            _selectingSize = ComputeDragSelectionSize(_cursorPos, cell, rowCount());
            _selecting = true;
            update();
        }
    }
}

void CharsetWidget::mouseReleaseEvent(QMouseEvent* event)
{
    _dragCandidateChar = -1;
    QWidget::mouseReleaseEvent(event);
}

void CharsetWidget::leaveEvent(QEvent* event)
{
    if (QGuiApplication::mouseButtons() == Qt::NoButton) {
        _dragCandidateChar = -1;
    }
    QWidget::leaveEvent(event);
}

void CharsetWidget::keyPressEvent(QKeyEvent* event)
{
    event->accept();

    if (_activeState == nullptr) {
        return;
    }

    QPoint cursor_delta;
    switch (event->key()) {
    case Qt::Key_Left:
        cursor_delta = { -1, 0 };
        break;
    case Qt::Key_Right:
        cursor_delta = { +1, 0 };
        break;
    case Qt::Key_Down:
        cursor_delta = { 0, +1 };
        break;
    case Qt::Key_Up:
        cursor_delta = { 0, -1 };
        break;
    default:
        QWidget::keyPressEvent(event);
        return;
    }

    const int rows = rowCount();
    const int max_char = std::max(0, activeCharCount() - 1);
    const bool is_selecting = (event->modifiers() & Qt::ShiftModifier) != 0;

    if (_selecting && !is_selecting) {
        _selectingSize = { 1, 1 };
    } else if (is_selecting) {
        _selectingSize += { cursor_delta.x(), cursor_delta.y() };

        if (_selectingSize.width() == 0) {
            _selectingSize.setWidth(_selectingSize.width() + cursor_delta.x());
        }
        if (_selectingSize.height() == 0) {
            _selectingSize.setHeight(_selectingSize.height() + cursor_delta.y());
        }

        _selectingSize = QSize(
            std::clamp(_selectingSize.width(), -_cursorPos.x(), kColumns - _cursorPos.x()),
            std::clamp(_selectingSize.height(), -_cursorPos.y(), rows - _cursorPos.y()));
    } else {
        _cursorPos += cursor_delta;
        _cursorPos = QPoint(
            std::clamp(_cursorPos.x(), 0, kColumns - 1),
            std::clamp(_cursorPos.y(), 0, rows - 1));

        const int char_index = std::min(_cursorPos.x() + _cursorPos.y() * kColumns, max_char);
        _cursorPos = QPoint(char_index % kColumns, char_index / kColumns);
        updateCharIndex(char_index);

        MainWindow::getInstance()->showMessageOnStatusBar(cellStatusMessage(_cursorPos));
    }

    _selecting = is_selecting;
    update();
}

QSize CharsetWidget::sizeHint() const
{
    return _sizeHint;
}

void CharsetWidget::updateCharIndex(int char_index)
{
    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    if (_charIndex != char_index && char_index >= 0 && char_index < activeCharCount()) {
        _charIndex = char_index;
        state->setCharIndex(char_index);
    }
}

void CharsetWidget::paintFocus(QPainter& painter)
{
    if (!hasFocus()) {
        return;
    }

    const int rows = rowCount();
    QPen focus_pen;
    focus_pen.setColor({ 149, 195, 244, 255 });
    focus_pen.setWidthF(3.0);
    focus_pen.setCosmetic(true);
    focus_pen.setStyle(Qt::PenStyle::SolidLine);
    painter.setPen(focus_pen);

    painter.drawLine(kOffset - 1, kOffset - 1, kOffset - 1, rows * 8 + kOffset);
    painter.drawLine(kColumns * 8 + kOffset, kOffset - 1, kColumns * 8 + kOffset, rows * 8 + 1);
    painter.drawLine(kOffset - 1, kOffset - 1, kColumns * 8 + 1, kOffset - 1);
    painter.drawLine(kOffset - 1, rows * 8 + kOffset, kColumns * 8 + kOffset, rows * 8 + kOffset);
}

int CharsetWidget::activeCharCount() const noexcept
{
    return (_activeState != nullptr)
        ? std::max(1, _activeState->activeCharCount())
        : kDefaultCharCount;
}

int CharsetWidget::rowCount() const noexcept
{
    return std::max(1, (activeCharCount() + kColumns - 1) / kColumns);
}

void CharsetWidget::updateGeometryMetrics()
{
    const int rows = rowCount();
    const QSize next_size(
        static_cast<int>(std::ceil(static_cast<qreal>(kColumns * 8 + kOffset) * _zoomLevel + 1.0)),
        static_cast<int>(std::ceil(static_cast<qreal>(rows * 8 + kOffset) * _zoomLevel + 1.0)));

    if (_sizeHint != next_size) {
        _sizeHint = next_size;
        setMinimumSize(_sizeHint);
        updateGeometry();
    }
}

QPoint CharsetWidget::mapMousePositionToCell(const QPoint& pos) const noexcept
{
    const qreal safe_zoom = (_zoomLevel > 0.0) ? _zoomLevel : 1.0;
    const int raw_col = static_cast<int>(
        std::floor((static_cast<qreal>(pos.x()) / safe_zoom - static_cast<qreal>(kOffset)) / 8.0));
    const int raw_row = static_cast<int>(
        std::floor((static_cast<qreal>(pos.y()) / safe_zoom - static_cast<qreal>(kOffset)) / 8.0));

    return QPoint(
        std::clamp(raw_col, 0, kColumns - 1),
        std::clamp(raw_row, 0, rowCount() - 1));
}

QString CharsetWidget::cellStatusMessage(const QPoint& cell) const
{
    const int char_index = cell.y() * kColumns + cell.x();
    if (char_index < 0 || char_index >= activeCharCount()) {
        return tr("x: %1, y: %2").arg(cell.x()).arg(cell.y());
    }

    QString message;
    if (_activeState != nullptr && _activeState->isExtendedColorMode()) {
        const int physical_glyph = _activeState->effectiveCharIndex(char_index);
        const int bg_bank = static_cast<int>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U);
        message = tr("x: %1, y: %2 | Char: %3 | Glyph: %4, BG #%5")
                      .arg(cell.x())
                      .arg(cell.y())
                      .arg(vchar64::formatIndexDecHex(char_index))
                      .arg(vchar64::formatIndexDecHex(physical_glyph))
                      .arg(bg_bank);
    } else {
        message = tr("x: %1, y: %2 | Char: %3")
                      .arg(cell.x())
                      .arg(cell.y())
                      .arg(vchar64::formatIndexDecHex(char_index));
    }

    if (_activeState != nullptr) {
        const uint8_t material = _activeState->getCharMaterial(char_index);
        if (material != 0U) {
            message += tr(" | Material: %1").arg(static_cast<int>(material));
        }
    }
    return message;
}

void CharsetWidget::invalidateCharsetImage()
{
    _imageCache.invalidate();
    update();
}
