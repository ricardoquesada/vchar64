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

#include "bigcharwidget.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

#include <QByteArray>
#include <QColor>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QKeyEvent>
#include <QLatin1Char>
#include <QList>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QUndoStack>
#include <QWidget>
#include <Qt>
#include <QtEndian>
#include <QtGlobal>

#include "core/documentimagerenderer.h"
#include "core/indexformat.h"
#include "mainwindow.h"
#include "palette.h"
#include "state.h"
#include "viewportcanvas.h"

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

// Returns true when pixel `(pixel_x, pixel_y)` inside `tile_index` should render
// and edit in 2bpp Multicolor mode. Under `FOREGROUND_COLOR_PER_CHAR_DEF`, each 8x8
// sub-character independently resolves Hi-Res (`0..7`) vs Multicolor (`8..15`).
[[nodiscard]] bool IsSubCellMulticolor(const State& state, int tile_index, int pixel_x, int pixel_y) noexcept
{
    if (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        const int sub_char = state.getTileCharIndex(tile_index, pixel_x / 8, pixel_y / 8);
        if (sub_char >= 0 && sub_char < state.activeCharCount()) {
            return state.shouldBeDisplayedInMulticolorForCharInActiveRoom(sub_char);
        }
        return false;
    }
    return state.shouldBeDisplayedInMulticolorInActiveRoom(tile_index);
}

} // namespace

BigCharWidget::BigCharWidget(QWidget* parent)
    : ViewportCanvas(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);
    // Fit the tile to the dock (and keep re-fitting on resize) until the user
    // zooms or pans manually; this preserves the classic auto-sized editor.
    setAutoFitPreferred(true);
}

BigCharWidget::~BigCharWidget() = default;

int BigCharWidget::getTileIndex() const noexcept
{
    return _tileIndex;
}

void BigCharWidget::setEditMode(EditMode mode)
{
    const bool can_compose = (_state != nullptr) && _state->isArbitraryTileLayout();
    EditMode resolved_mode = mode;
    if (mode == TILE_COMPOSE_MODE && !can_compose) {
        resolved_mode = PIXEL_PAINT_MODE;
    }

    if (_editMode == resolved_mode) {
        return;
    }

    _editMode = resolved_mode;
    _draggingContent = false;
    _commandMergeable = false;
    _lastStampedSubCell = QPoint(-1, -1);
    _dropTargetCell = QPoint(-1, -1);
    _cursorSubCell = QPoint(
        std::clamp(_cursorSubCell.x(), 0, std::max(0, _tileProperties.size.width() - 1)),
        std::clamp(_cursorSubCell.y(), 0, std::max(0, _tileProperties.size.height() - 1)));
    if (_editMode == PIXEL_FILL_MODE) {
        setCursor(Qt::PointingHandCursor);
    } else {
        unsetCursor();
    }
    update();
}

BigCharWidget::EditMode BigCharWidget::editMode() const noexcept
{
    return _editMode;
}

void BigCharWidget::setBrushSize(int size)
{
    const int clamped = std::clamp(size, 1, 2);
    if (_brushSize != clamped) {
        _brushSize = clamped;
        update();
    }
}

void BigCharWidget::setActiveState(State* state)
{
    if (_state == state) {
        return;
    }

    _state = state;
    _tileBufferDirty = true;
    _lastStampedSubCell = QPoint(-1, -1);
    _dropTargetCell = QPoint(-1, -1);
    _draggingContent = false;
    _commandMergeable = false;

    if (state != nullptr) {
        _tileProperties = state->getTileProperties();
        _tileIndex = state->getTileIndex();
        if (_editMode == TILE_COMPOSE_MODE && !state->isArbitraryTileLayout()) {
            setEditMode(PIXEL_PAINT_MODE);
        }
        _cursorPos = QPoint(
            std::clamp(_cursorPos.x(), 0, std::max(0, 8 * _tileProperties.size.width() - 1)),
            std::clamp(_cursorPos.y(), 0, std::max(0, 8 * _tileProperties.size.height() - 1)));
        _cursorSubCell = QPoint(
            std::clamp(_cursorSubCell.x(), 0, std::max(0, _tileProperties.size.width() - 1)),
            std::clamp(_cursorSubCell.y(), 0, std::max(0, _tileProperties.size.height() - 1)));
        zoomToFit();
    } else {
        _tileIndex = 0;
        setEditMode(PIXEL_PAINT_MODE);
    }

    update();
}

void BigCharWidget::onTileIndexUpdated(int tile_index)
{
    if (_state == nullptr) {
        return;
    }
    if (_tileIndex != tile_index) {
        _tileIndex = tile_index;
        _tileBufferDirty = true;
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
    _tileBufferDirty = true;
    if (_editMode == TILE_COMPOSE_MODE && !_state->isArbitraryTileLayout()) {
        setEditMode(PIXEL_PAINT_MODE);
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
        _tileBufferDirty = true;
        update();
    }
}

void BigCharWidget::onTileUpdated(int tile_index)
{
    Q_UNUSED(tile_index)
    _tileBufferDirty = true;
    update();
}

void BigCharWidget::onBytesUpdated(int pos, int count)
{
    Q_UNUSED(pos)
    Q_UNUSED(count)
    _tileBufferDirty = true;
    update();
}

void BigCharWidget::onCharacterModeChanged(State::CharacterMode mode)
{
    Q_UNUSED(mode)
    _tileBufferDirty = true;
    update();
}

void BigCharWidget::onMulticolorModeToggled(bool enabled)
{
    Q_UNUSED(enabled)
    _tileBufferDirty = true;
    update();
}

void BigCharWidget::onColorPropertiesUpdated(int pen)
{
    Q_UNUSED(pen)
    _tileBufferDirty = true;
    update();
}

void BigCharWidget::onCharColorUpdated(int char_index)
{
    Q_UNUSED(char_index)
    _tileBufferDirty = true;
    update();
}

void BigCharWidget::onCharsetUpdated()
{
    _tileBufferDirty = true;
    update();
}

QSizeF BigCharWidget::contentSize() const
{
    if (_state == nullptr) {
        return QSizeF();
    }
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

    const int tile_width = std::max(1, _tileProperties.size.width());
    const int tile_height = std::max(1, _tileProperties.size.height());
    const int tile_pixel_width = tile_width * 8;
    const int tile_pixel_height = tile_height * 8;

    painter.save();
    const QRectF exposed_logical = beginContentPaint(painter, event->rect());

    const bool needs_reallocate = _tileBuffer.width() != tile_pixel_width
        || _tileBuffer.height() != tile_pixel_height
        || _tileBuffer.format() != QImage::Format_ARGB32_Premultiplied;
    if (needs_reallocate) {
        _tileBuffer = QImage(
            tile_pixel_width,
            tile_pixel_height,
            QImage::Format_ARGB32_Premultiplied);
    }

    const qreal total_width = static_cast<qreal>(tile_pixel_width);
    const qreal total_height = static_cast<qreal>(tile_pixel_height);

    const int current_palette = Palette::activePalette();
    const int active_room = _state->activeRoomIndex();
    if (!_tileBuffer.isNull()) {
        if (needs_reallocate || _tileBufferDirty
            || _tileBufferPaletteIndex != current_palette
            || _tileBufferRoomIndex != active_room) {
            // Clear to transparent so Formulaic overflow sub-cells (`char_index < 0`)
            // show the ViewportCanvas backdrop cleanly instead of stale pixels.
            _tileBuffer.fill(Qt::transparent);
            DocumentImageRenderer::drawTileToImage(
                *_state,
                _tileBuffer,
                0,
                0,
                _tileIndex,
                tile_width,
                tile_height,
                false,
                -1,
                -1,
                active_room);
            _tileBufferDirty = false;
            _tileBufferPaletteIndex = current_palette;
            _tileBufferRoomIndex = active_room;
        }
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(QRectF(0.0, 0.0, total_width, total_height), _tileBuffer);
    }

    // Draw cosmetic pixel-grid lines only inside the exposed rect when zoomed in
    // enough to keep pixels readable (step 2 px horizontally in Multicolor, 1 px in Hi-Res).
    if (zoomFactor() >= kMinPixelGridZoom) {
        const qreal clipped_left = std::max(0.0, exposed_logical.left());
        const qreal clipped_right = std::min(total_width, exposed_logical.right());
        const qreal clipped_top = std::max(0.0, exposed_logical.top());
        const qreal clipped_bottom = std::min(total_height, exposed_logical.bottom());
        if (clipped_left < clipped_right && clipped_top < clipped_bottom) {
            QPen pixel_grid_pen(QWidget::palette().color(QWidget::backgroundRole()));
            pixel_grid_pen.setCosmetic(true);
            painter.setPen(pixel_grid_pen);

            if (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF
                && _state->isMulticolorMode()) {
                // Draw 1 px (Hi-Res) or 2 px (Multicolor) vertical pixel-grid lines per 8x8 sub-cell.
                const int first_sub_col = std::clamp(
                    static_cast<int>(std::floor(clipped_left / 8.0)),
                    0,
                    tile_width - 1);
                const int last_sub_col = std::clamp(
                    static_cast<int>(std::ceil(clipped_right / 8.0)) - 1,
                    0,
                    tile_width - 1);
                const int first_sub_row = std::clamp(
                    static_cast<int>(std::floor(clipped_top / 8.0)),
                    0,
                    tile_height - 1);
                const int last_sub_row = std::clamp(
                    static_cast<int>(std::ceil(clipped_bottom / 8.0)) - 1,
                    0,
                    tile_height - 1);

                for (int sub_y = first_sub_row; sub_y <= last_sub_row; ++sub_y) {
                    const qreal cell_top = std::max(clipped_top, static_cast<qreal>(sub_y * 8));
                    const qreal cell_bottom = std::min(clipped_bottom, static_cast<qreal>((sub_y + 1) * 8));
                    for (int sub_x = first_sub_col; sub_x <= last_sub_col; ++sub_x) {
                        const int sub_char = _state->getTileCharIndex(_tileIndex, sub_x, sub_y);
                        const int sub_step_x = (sub_char >= 0
                                                   && sub_char < _state->activeCharCount()
                                                   && _state->shouldBeDisplayedInMulticolorForCharInActiveRoom(sub_char))
                            ? 2
                            : 1;
                        for (int col_offset = sub_step_x; col_offset < 8; col_offset += sub_step_x) {
                            const qreal line_x = static_cast<qreal>(sub_x * 8 + col_offset);
                            if (line_x >= clipped_left && line_x <= clipped_right) {
                                painter.drawLine(QPointF(line_x, cell_top), QPointF(line_x, cell_bottom));
                            }
                        }
                    }
                }
            } else {
                const int step_x = _state->shouldBeDisplayedInMulticolorInActiveRoom(_tileIndex) ? 2 : 1;
                const int first_col_step = std::max(
                    1,
                    static_cast<int>(std::floor(clipped_left / static_cast<qreal>(step_x))));
                const int last_col_step = std::min(
                    (tile_pixel_width / step_x) - 1,
                    static_cast<int>(std::ceil(clipped_right / static_cast<qreal>(step_x))));
                for (int col_step = first_col_step; col_step <= last_col_step; ++col_step) {
                    const qreal line_x = static_cast<qreal>(col_step * step_x);
                    painter.drawLine(QPointF(line_x, clipped_top), QPointF(line_x, clipped_bottom));
                }
            }

            const int first_row = std::max(1, static_cast<int>(std::floor(clipped_top)));
            const int last_row = std::min(tile_pixel_height - 1, static_cast<int>(std::ceil(clipped_bottom)));
            for (int row = first_row; row <= last_row; ++row) {
                const qreal line_y = static_cast<qreal>(row);
                painter.drawLine(QPointF(clipped_left, line_y), QPointF(clipped_right, line_y));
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
    paintSeparators(painter, exposed_logical);
    paintFocus(painter);
    painter.restore();

    if (is_composing) {
        paintComposeBadges(painter, exposed_logical);
    }
}

void BigCharWidget::mousePressEvent(QMouseEvent* event)
{
    event->accept();
    if (_state == nullptr || !isInsideContent(event->position())) {
        _draggingContent = false;
        _commandMergeable = false;
        return;
    }

    _draggingContent = true;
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
    if (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        const int sub_char = _state->getTileCharIndex(_tileIndex, pixel_x / 8, pixel_y / 8);
        if (sub_char >= 0 && sub_char < _state->activeCharCount() && _state->getCharIndex() != sub_char) {
            _state->setCharIndex(sub_char);
        }
    }
    const int selected_pen = _state->getSelectedPen();

    if (_editMode == PIXEL_FILL_MODE) {
        if (event->button() == Qt::LeftButton) {
            _state->tileFloodFill(_tileIndex, QPoint(pixel_x, pixel_y), selected_pen);
        } else if (event->button() == Qt::RightButton) {
            _state->tileFloodFill(_tileIndex, QPoint(pixel_x, pixel_y), State::PEN_BACKGROUND);
        }
        _commandMergeable = false;
        _draggingContent = false;
        update();
        return;
    }

    bool painted = false;
    if (event->button() == Qt::LeftButton) {
        painted = paintPixel(pixel_x, pixel_y, selected_pen, false);
    } else if (event->button() == Qt::RightButton) {
        painted = paintPixel(pixel_x, pixel_y, State::PEN_BACKGROUND, false);
    }

    // Only allow subsequent drag moves to merge if this press pushed a fresh
    // non-mergeable head command; otherwise the first drag change starts one.
    _commandMergeable = painted;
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

    // Ignore drags that started outside the tile (for example on the overscroll desk).
    if (!_draggingContent) {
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

    if (_editMode == PIXEL_FILL_MODE) {
        return;
    }

    _cursorPos = QPoint(pixel_x, pixel_y);
    if (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        const int sub_char = _state->getTileCharIndex(_tileIndex, pixel_x / 8, pixel_y / 8);
        if (sub_char >= 0 && sub_char < _state->activeCharCount() && _state->getCharIndex() != sub_char) {
            _state->setCharIndex(sub_char);
        }
    }
    const int selected_pen = _state->getSelectedPen();
    const Qt::MouseButtons buttons = event->buttons();
    bool painted = false;
    if (buttons == Qt::LeftButton) {
        painted = paintPixel(pixel_x, pixel_y, selected_pen, _commandMergeable);
    } else if (buttons == Qt::RightButton) {
        painted = paintPixel(pixel_x, pixel_y, State::PEN_BACKGROUND, _commandMergeable);
    }

    if (painted) {
        _commandMergeable = true;
    }
}

void BigCharWidget::mouseReleaseEvent(QMouseEvent* event)
{
    event->accept();
    _draggingContent = false;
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
    const bool is_multicolor = IsSubCellMulticolor(*_state, _tileIndex, _cursorPos.x(), _cursorPos.y());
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
            is_bitmap_hires ? State::PEN_MULTICOLOR2 : State::PEN_BACKGROUND,
            false);
        needs_update = true;
        break;
    case Qt::Key_2:
        paintPixel(
            _cursorPos.x(),
            _cursorPos.y(),
            is_bitmap_hires ? State::PEN_MULTICOLOR1 : State::PEN_FOREGROUND,
            false);
        needs_update = true;
        break;
    case Qt::Key_3:
        if (is_multicolor || is_ecm || is_bitmap_hires) {
            paintPixel(_cursorPos.x(), _cursorPos.y(), State::PEN_MULTICOLOR1, false);
            needs_update = true;
        }
        break;
    case Qt::Key_4:
        if (is_multicolor || is_ecm || is_bitmap_hires) {
            paintPixel(_cursorPos.x(), _cursorPos.y(), State::PEN_MULTICOLOR2, false);
            needs_update = true;
        }
        break;
    case Qt::Key_5:
        if (is_ecm) {
            paintPixel(_cursorPos.x(), _cursorPos.y(), State::PEN_BACKGROUND3, false);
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
        std::clamp(_cursorPos.x(), 0, std::max(0, 8 * _tileProperties.size.width() - 1)),
        std::clamp(_cursorPos.y(), 0, std::max(0, 8 * _tileProperties.size.height() - 1)));
    const int dest_step_x = IsSubCellMulticolor(*_state, _tileIndex, _cursorPos.x(), _cursorPos.y()) ? 2 : 1;
    if (dest_step_x == 2) {
        _cursorPos.setX((_cursorPos.x() / 2) * 2);
    }

    if (old_cursor_pos != _cursorPos) {
        needs_update = true;
        if (_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            const int sub_char = _state->getTileCharIndex(_tileIndex, _cursorPos.x() / 8, _cursorPos.y() / 8);
            if (sub_char >= 0 && sub_char < _state->activeCharCount() && _state->getCharIndex() != sub_char) {
                _state->setCharIndex(sub_char);
            }
        }
    }

    if (needs_update) {
        ensureContentVisible(QRectF(
            static_cast<qreal>(_cursorPos.x()),
            static_cast<qreal>(_cursorPos.y()),
            static_cast<qreal>(dest_step_x),
            1.0));
        update();
        MainWindow::getInstance()->showMessageOnStatusBar(
            tr("x: %1, y: %2").arg(_cursorPos.x()).arg(_cursorPos.y()));
    }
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
    if (IsSubCellMulticolor(*_state, _tileIndex, _cursorPos.x(), _cursorPos.y())) {
        bit_width = 2;
        cursor_pixel_x = (cursor_pixel_x / 2) * 2;
    }

    const int brush_span = (_editMode == PIXEL_PAINT_MODE) ? _brushSize : 1;
    const int tile_pixel_width = _tileProperties.size.width() * 8;
    const int tile_pixel_height = _tileProperties.size.height() * 8;
    const int cursor_width = std::min(bit_width * brush_span, std::max(1, tile_pixel_width - cursor_pixel_x));
    const int cursor_height = std::min(brush_span, std::max(1, tile_pixel_height - _cursorPos.y()));

    painter.drawRect(QRectF(
        static_cast<qreal>(cursor_pixel_x),
        static_cast<qreal>(_cursorPos.y()),
        static_cast<qreal>(cursor_width),
        static_cast<qreal>(cursor_height)));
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

void BigCharWidget::paintSeparators(QPainter& painter, const QRectF& exposed_logical)
{
    const int tile_width = std::max(1, _tileProperties.size.width());
    const int tile_height = std::max(1, _tileProperties.size.height());
    const qreal total_width = static_cast<qreal>(tile_width * 8);
    const qreal total_height = static_cast<qreal>(tile_height * 8);

    const qreal clipped_left = std::max(0.0, exposed_logical.left());
    const qreal clipped_right = std::min(total_width, exposed_logical.right());
    const qreal clipped_top = std::max(0.0, exposed_logical.top());
    const qreal clipped_bottom = std::min(total_height, exposed_logical.bottom());
    if (clipped_left >= clipped_right || clipped_top >= clipped_bottom) {
        return;
    }

    QPen separator_pen;
    separator_pen.setColor({ 128, 128, 128, 196 });
    separator_pen.setWidth(2);
    separator_pen.setStyle(Qt::SolidLine);
    separator_pen.setCosmetic(true);
    painter.setPen(separator_pen);

    // Include boundary separators straddling the exposed clip edges so 2 px cosmetic lines stay intact.
    const int first_col = std::max(1, static_cast<int>(std::floor(clipped_left / 8.0)));
    const int last_col = std::min(tile_width - 1, static_cast<int>(std::ceil(clipped_right / 8.0)));
    for (int col = first_col; col <= last_col; ++col) {
        const qreal line_x = static_cast<qreal>(col * 8);
        painter.drawLine(QPointF(line_x, clipped_top), QPointF(line_x, clipped_bottom));
    }

    const int first_row = std::max(1, static_cast<int>(std::floor(clipped_top / 8.0)));
    const int last_row = std::min(tile_height - 1, static_cast<int>(std::ceil(clipped_bottom / 8.0)));
    for (int row = first_row; row <= last_row; ++row) {
        const qreal line_y = static_cast<qreal>(row * 8);
        painter.drawLine(QPointF(clipped_left, line_y), QPointF(clipped_right, line_y));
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

void BigCharWidget::paintComposeBadges(QPainter& painter, const QRectF& exposed_logical)
{
    if (_state == nullptr) {
        return;
    }

    // Evaluate cell size in screen pixels so the badge font stays crisp and
    // legible at any zoom level, and hide badges when cells shrink below 24 px.
    const int sub_cell_pixels = static_cast<int>(std::floor(8.0 * zoomFactor()));
    if (sub_cell_pixels < 24) {
        return;
    }

    const int tile_width = std::max(1, _tileProperties.size.width());
    const int tile_height = std::max(1, _tileProperties.size.height());
    const int start_col = std::clamp(
        static_cast<int>(std::floor(exposed_logical.left() / 8.0)),
        0,
        tile_width);
    const int end_col = std::clamp(
        static_cast<int>(std::ceil(exposed_logical.right() / 8.0)),
        0,
        tile_width);
    const int start_row = std::clamp(
        static_cast<int>(std::floor(exposed_logical.top() / 8.0)),
        0,
        tile_height);
    const int end_row = std::clamp(
        static_cast<int>(std::ceil(exposed_logical.bottom() / 8.0)),
        0,
        tile_height);
    if (start_col >= end_col || start_row >= end_row) {
        return;
    }

    QFont badge_font = painter.font();
    const int font_pixel_size = std::clamp(sub_cell_pixels / 4, 9, 13);
    badge_font.setPixelSize(font_pixel_size);
    badge_font.setBold(true);
    painter.setFont(badge_font);
    const QFontMetrics metrics(badge_font);

    const int active_char_count = _state->activeCharCount();
    for (int row = start_row; row < end_row; ++row) {
        for (int col = start_col; col < end_col; ++col) {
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
            const int padding_x = 3;
            const int padding_y = 1;
            const int box_width = text_width + padding_x * 2;
            const int box_height = text_height + padding_y * 2;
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

bool BigCharWidget::paintPixel(int pixel_x, int pixel_y, int pen, bool mergeable)
{
    if (_state == nullptr) {
        return false;
    }

    const int tile_pixel_width = _tileProperties.size.width() * 8;
    const int tile_pixel_height = _tileProperties.size.height() * 8;
    const bool is_multicolor = IsSubCellMulticolor(*_state, _tileIndex, pixel_x, pixel_y);
    const int step_x = is_multicolor ? 2 : 1;

    if (_brushSize <= 1) {
        int effective_pen = pen;
        int target_tile_pen = pen;
        if (!is_multicolor) {
            const bool is_background = _state->isBackgroundPen(pen);
            effective_pen = is_background ? State::PEN_BACKGROUND : State::PEN_FOREGROUND;
            // State::tileGetPen() returns raw 1-bit pixel values (0 or 1) in 1bpp modes.
            target_tile_pen = is_background ? 0 : 1;
        }

        bool painted = false;
        if (_state->tileGetPen(_tileIndex, QPoint(pixel_x, pixel_y)) != target_tile_pen) {
            _state->tilePaint(_tileIndex, QPoint(pixel_x, pixel_y), effective_pen, mergeable);
            painted = true;
        }

        update();
        return painted;
    }

    const int hires_pen = _state->isBackgroundPen(pen) ? State::PEN_BACKGROUND : State::PEN_FOREGROUND;
    const int hires_target_pen = _state->isBackgroundPen(pen) ? 0 : 1;
    QList<QPoint> primary_points;
    QList<QPoint> secondary_points;
    const int base_x = is_multicolor ? (pixel_x & ~1) : pixel_x;
    for (int dy = 0; dy < _brushSize; ++dy) {
        for (int dx = 0; dx < _brushSize; ++dx) {
            const int target_x = base_x + dx * step_x;
            const int target_y = pixel_y + dy;
            if (target_x < 0 || target_x >= tile_pixel_width || target_y < 0 || target_y >= tile_pixel_height) {
                continue;
            }
            const bool cell_multicolor = IsSubCellMulticolor(*_state, _tileIndex, target_x, target_y);
            const QPoint point(cell_multicolor ? (target_x & ~1) : target_x, target_y);
            const int target_tile_pen = cell_multicolor ? pen : hires_target_pen;
            if (_state->tileGetPen(_tileIndex, point) == target_tile_pen) {
                continue;
            }
            const int cell_pen = cell_multicolor ? pen : hires_pen;
            if (cell_pen == pen) {
                if (!primary_points.contains(point)) {
                    primary_points.append(point);
                }
            } else if (!secondary_points.contains(point)) {
                secondary_points.append(point);
            }
        }
    }
    if (primary_points.isEmpty() && secondary_points.isEmpty()) {
        return false;
    }
    if (!primary_points.isEmpty() && !secondary_points.isEmpty()) {
        QUndoStack* const undo_stack = _state->getUndoStack();
        if (undo_stack != nullptr) {
            undo_stack->beginMacro(tr("Paint Tile"));
        }
        _state->tilePaintPixels(_tileIndex, primary_points, pen, false);
        _state->tilePaintPixels(_tileIndex, secondary_points, hires_pen, false);
        if (undo_stack != nullptr) {
            undo_stack->endMacro();
        }
    } else if (!primary_points.isEmpty()) {
        _state->tilePaintPixels(_tileIndex, primary_points, pen, mergeable);
    } else {
        _state->tilePaintPixels(_tileIndex, secondary_points, hires_pen, mergeable);
    }
    update();
    return true;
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

    const int next_pen = IsSubCellMulticolor(*_state, _tileIndex, pixel_x, pixel_y)
        ? kNextPenMulticolor[static_cast<size_t>(current_pen)]
        : kNextPenHiRes[static_cast<size_t>(current_pen & 1)];

    paintPixel(pixel_x, pixel_y, next_pen, false);
}
