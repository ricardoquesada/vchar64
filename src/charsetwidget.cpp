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

#include "charsetwidget.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QDrag>
#include <QEvent>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QScrollArea>
#include <QSize>
#include <QString>
#include <Qt>
#include <QtEndian>
#include <QtGlobal>

#include "bigcharwidget.h"
#include "canvaspainting.h"
#include "core/indexformat.h"
#include "core/materialpalette.h"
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

// Returns true when every cell in `rect` maps to an active character slot
// (`0..active_chars - 1`), rejecting partial final-row trailing empty slots.
[[nodiscard]] bool IsSelectionRectWithinActiveChars(const QRect& rect, int active_chars) noexcept
{
    if (active_chars <= 0 || !rect.isValid() || rect.left() < 0 || rect.top() < 0) {
        return false;
    }
    return (rect.bottom() * kColumns + rect.right()) < active_chars;
}

} // namespace

CharsetWidget::CharsetWidget(QWidget* parent)
    : QWidget(parent)
{
    updateGeometryMetrics();
    setMouseTracking(true);
}

void CharsetWidget::getSelectionRange(State::CopyRange* copy_range) const
{
    Q_ASSERT(copy_range != nullptr);

    const QRect selection_rect = _selection.normalizedRect(_cursorPos);
    copy_range->offset = selection_rect.y() * kColumns + selection_rect.x();
    copy_range->blockSize = selection_rect.width();
    copy_range->count = selection_rect.height();
    copy_range->skip = kColumns - selection_rect.width();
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
    const QPoint top_left = _selection.normalizedRect(_cursorPos).topLeft();
    return std::clamp(top_left.y() * kColumns + top_left.x(), 0, std::max(0, activeCharCount() - 1));
}

std::vector<int> CharsetWidget::selectedCharIndices() const
{
    std::vector<int> result;
    const int count = activeCharCount();
    const QRect selection_rect = _selection.normalizedRect(_cursorPos);
    result.reserve(static_cast<size_t>(selection_rect.width()) * static_cast<size_t>(selection_rect.height()));
    for (int row = selection_rect.top(); row <= selection_rect.bottom(); ++row) {
        for (int col = selection_rect.left(); col <= selection_rect.right(); ++col) {
            const int char_index = row * kColumns + col;
            if (char_index >= 0 && char_index < count) {
                result.push_back(char_index);
            }
        }
    }
    return result;
}

void CharsetWidget::setZoomFactor(qreal zoom, std::optional<QPointF> anchor_pixels)
{
    const std::optional<qreal> clamped_zoom = ScrollAreaZoomController::clampBrowserZoom(zoom);
    if (!clamped_zoom.has_value() || std::abs(*clamped_zoom - _zoomLevel) < kZoomEpsilon) {
        return;
    }

    const qreal new_zoom = *clamped_zoom;
    ScrollAreaZoomController::rescaleAnchored(this, _zoomLevel, new_zoom, anchor_pixels, [this, new_zoom]() {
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
    _selection.clear();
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
    _selection.clear();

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
    const State* const state = _activeState.data();
    // In `One Per Tile` and `One Per Char (Def)` modes, actual color edits emit
    // targeted `tileColorUpdated()` / `charColorUpdated()` signals; skip full
    // sheet thrashing when tile/char selection refreshes the Color Dock.
    if (state != nullptr
        && (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE
            || state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF)
        && (pen == State::PEN_FOREGROUND
            || (state->isBitmapMode()
                && (pen == State::PEN_MULTICOLOR1 || pen == State::PEN_MULTICOLOR2)))) {
        update();
        return;
    }
    invalidateCharsetImage();
}

void CharsetWidget::onTileColorUpdated(int tile_index)
{
    if (tile_index < 0 || _activeState == nullptr) {
        invalidateCharsetImage();
        return;
    }
    _imageCache.markTileDirty(*_activeState, tile_index);
    update();
}

void CharsetWidget::onCharColorUpdated(int char_index)
{
    if (char_index < 0) {
        invalidateCharsetImage();
        return;
    }
    _imageCache.markCharDirty(char_index);
    update();
}

void CharsetWidget::onCharMaterialUpdated(int char_index)
{
    Q_UNUSED(char_index)
    if (_displayMaterialVision) {
        update();
    }
}

void CharsetWidget::onMaterialPaletteUpdated()
{
    if (_displayMaterialVision) {
        update();
    }
}

void CharsetWidget::onTileUpdated(int tile_index)
{
    if (_activeState == nullptr) {
        invalidateCharsetImage();
        return;
    }
    _imageCache.markTileDirty(*_activeState, tile_index);
    update();
}

void CharsetWidget::onBytesUpdated(int pos, int count)
{
    _imageCache.markBytesDirty(pos, count);
    update();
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

void CharsetWidget::onTileCompositionUpdated(int tile_index)
{
    Q_UNUSED(tile_index)
    if (_activeState != nullptr
        && _activeState->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE) {
        invalidateCharsetImage();
    }
}

void CharsetWidget::enableGrid(bool enabled)
{
    if (_displayGrid != enabled) {
        _displayGrid = enabled;
        update();
    }
}

void CharsetWidget::enableMaterialVision(bool enabled)
{
    if (_displayMaterialVision != enabled) {
        _displayMaterialVision = enabled;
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
        _imageCache.sync(*state, state->activeRoomIndex()));

    painter.setBrush(QColor(0, 0, 0));
    painter.setPen(Qt::NoPen);

    const int rows = rowCount();
    const QRect exposed = event->rect();
    const qreal safe_zoom = (_zoomLevel > 0.0) ? _zoomLevel : 1.0;
    const qreal exposed_top = static_cast<qreal>(exposed.top()) / safe_zoom;
    const qreal exposed_bottom = static_cast<qreal>(exposed.top() + exposed.height()) / safe_zoom;
    const int start_row = std::clamp(
        static_cast<int>(std::floor((exposed_top - static_cast<qreal>(kOffset)) / 8.0)),
        0,
        rows);
    const int end_row = std::clamp(
        static_cast<int>(std::ceil((exposed_bottom - static_cast<qreal>(kOffset)) / 8.0)),
        0,
        rows);

    if (_displayGrid && start_row <= end_row) {
        const qreal content_top = static_cast<qreal>(kOffset);
        const qreal content_bottom = static_cast<qreal>(rows * 8 + kOffset);
        if (exposed_bottom >= content_top && exposed_top <= content_bottom) {
            QPen grid_pen = painter.pen();
            grid_pen.setColor(Preferences::getInstance().getGridColor());
            grid_pen.setStyle(Qt::DashLine);
            grid_pen.setCosmetic(true);
            painter.setPen(grid_pen);

            const qreal grid_left = static_cast<qreal>(kOffset);
            const qreal grid_right = static_cast<qreal>(kColumns * 8 + kOffset);
            for (int row = start_row; row <= end_row; ++row) {
                const qreal line_y = static_cast<qreal>(row * 8 + kOffset);
                painter.drawLine(QPointF(grid_left, line_y), QPointF(grid_right, line_y));
            }

            if (start_row < end_row) {
                const qreal grid_top = static_cast<qreal>(start_row * 8 + kOffset);
                const qreal grid_bottom = static_cast<qreal>(end_row * 8 + kOffset);
                for (int col = 0; col <= kColumns; ++col) {
                    const qreal line_x = static_cast<qreal>(col * 8 + kOffset);
                    painter.drawLine(QPointF(line_x, grid_top), QPointF(line_x, grid_bottom));
                }
            }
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

    if (_displayMaterialVision) {
        const int count = activeCharCount();
        const int first_char = start_row * kColumns;
        const int last_char = std::min(count, end_row * kColumns);
        if (first_char < last_char) {
            const vchar64::MaterialPalette& material_palette = state->materialPalette();
            const bool draw_labels = (_zoomLevel * 8.0) >= 14.0;
            painter.save();
            painter.setPen(Qt::NoPen);
            QFont label_font = painter.font();
            label_font.setPixelSize(6);
            label_font.setBold(true);
            painter.setFont(label_font);
            for (int char_index = first_char; char_index < last_char; ++char_index) {
                const QRectF cell_rect(
                    static_cast<qreal>((char_index % kColumns) * 8 + kOffset),
                    static_cast<qreal>((char_index / kColumns) * 8 + kOffset),
                    8.0,
                    8.0);
                vchar64::ui::PaintMaterialVisionCharCell(
                    painter,
                    cell_rect,
                    state->getCharMaterial(char_index),
                    material_palette,
                    draw_labels);
            }
            painter.restore();
        }
    }

    vchar64::ui::PaintGridSelectionMarquee(painter, _selection, _cursorPos, 8, 8, kOffset);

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
    const int active_chars = activeCharCount();
    const int char_index = cell.x() + cell.y() * kColumns;
    if (char_index < 0 || char_index >= active_chars) {
        _dragCandidateChar = -1;
        return;
    }

    const Qt::KeyboardModifiers modifiers = event->modifiers();
    if ((modifiers & Qt::ControlModifier) != 0 && (modifiers & Qt::ShiftModifier) == 0) {
        const int from_char = _activeState->getCharIndex();
        _dragCandidateChar = -1;
        _selection.clear();
        if (from_char != char_index && _activeState->swapChars(from_char, char_index)) {
            MainWindow::getInstance()->showMessageOnStatusBar(
                tr("Swapped Chars %1 <-> %2")
                    .arg(vchar64::formatIndexDecHex(from_char))
                    .arg(vchar64::formatIndexDecHex(char_index)));
        }
        update();
        return;
    }

    if ((modifiers & Qt::ShiftModifier) != 0) {
        vchar64::GridSelection candidate = _selection;
        candidate.dragTo(_cursorPos, cell, kColumns, rowCount());
        if (IsSelectionRectWithinActiveChars(candidate.normalizedRect(_cursorPos), active_chars)) {
            _selection = candidate;
        }
        _dragCandidateChar = -1;
    } else {
        _selection.clear();
        _cursorPos = cell;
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
        const QScrollArea* const scroll_area = ScrollAreaZoomController::findEnclosingScrollArea(this);
        const bool pointer_outside_view = (scroll_area != nullptr && scroll_area->viewport() != nullptr)
            ? !scroll_area->viewport()->rect().contains(mapTo(scroll_area->viewport(), event->pos()))
            : !rect().contains(event->pos());
        const bool outside_drag = pointer_outside_view
            && drag_distance >= QApplication::startDragDistance();

        if (_activeState->isArbitraryTileLayout()
            && _dragCandidateChar >= 0
            && (alt_drag || outside_drag)) {
            // Clear drag/selection state before QDrag::exec() enters its nested event loop.
            const int drag_char = _dragCandidateChar;
            _dragCandidateChar = -1;
            _selection.clear();
            update();

            QByteArray payload_bytes(static_cast<qsizetype>(sizeof(qint32)), '\0');
            qToLittleEndian<qint32>(static_cast<qint32>(drag_char), payload_bytes.data());

            auto* mime_data = new QMimeData();
            mime_data->setData(QString::fromLatin1(BigCharWidget::kCharIndexMimeType), payload_bytes);

            auto* drag = new QDrag(this);
            drag->setMimeData(mime_data);

            const QImage& sheet = _imageCache.sync(*_activeState, _activeState->activeRoomIndex());
            const QImage glyph = sheet.copy((drag_char % kColumns) * 8, (drag_char / kColumns) * 8, 8, 8);
            const QPixmap preview = QPixmap::fromImage(glyph.scaled(16, 16, Qt::KeepAspectRatio, Qt::FastTransformation));
            drag->setPixmap(preview);
            drag->setHotSpot(QPoint(preview.width() / 2, preview.height() / 2));
            drag->exec(Qt::CopyAction);
            return;
        }

        if (_selection.active
            || (event->modifiers() & Qt::ShiftModifier) != 0
            || drag_distance >= QApplication::startDragDistance()) {
            const int active_chars = activeCharCount();
            const int hovered_char = cell.x() + cell.y() * kColumns;
            if (hovered_char < 0 || hovered_char >= active_chars) {
                return;
            }
            vchar64::GridSelection candidate = _selection;
            candidate.dragTo(_cursorPos, cell, kColumns, rowCount());
            if (IsSelectionRectWithinActiveChars(candidate.normalizedRect(_cursorPos), active_chars)) {
                _selection = candidate;
                update();
            }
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

    if (_selection.active && !is_selecting) {
        _selection.clear();
    } else if (is_selecting) {
        vchar64::GridSelection candidate = _selection;
        candidate.stepWithShift(_cursorPos, cursor_delta, kColumns, rows);
        if (IsSelectionRectWithinActiveChars(candidate.normalizedRect(_cursorPos), activeCharCount())) {
            _selection = candidate;
        }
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

    vchar64::ui::PaintGridFocusFrame(painter, kColumns, rowCount(), kOffset);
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
    const int active_chars = activeCharCount();
    if (_selection.active && !IsSelectionRectWithinActiveChars(_selection.normalizedRect(_cursorPos), active_chars)) {
        _selection.clear();
    }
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
        const int background_bank = static_cast<int>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U);
        message = tr("x: %1, y: %2 | Char: %3 | Glyph: %4, BG #%5")
                      .arg(cell.x())
                      .arg(cell.y())
                      .arg(vchar64::formatIndexDecHex(char_index))
                      .arg(vchar64::formatIndexDecHex(physical_glyph))
                      .arg(background_bank);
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
