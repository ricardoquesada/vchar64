/****************************************************************************
Copyright 2026 Ricardo Quesada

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

#include "animationeditordialog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <utility>
#include <vector>

#include <QButtonGroup>
#include <QCache>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFont>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMouseEvent>
#include <QObject>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QSplitter>
#include <QString>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariant>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "core/animation.h"
#include "core/documentimagerenderer.h"
#include "state.h"
#include "ui/dialoghelpers.h"

namespace {

constexpr int kListTileIconPx = 28;
constexpr int kListCharIconPx = 24;
constexpr int kFilmstripIconPx = 42;
constexpr int kTilePickerCellPx = 38;
constexpr int kTilePickerGapPx = 4;
constexpr int kTilePickerCols = 12;
constexpr int kCharPickerCellPx = 28;
constexpr int kCharPickerGapPx = 3;
constexpr int kCharPickerCols = 16;
constexpr int kGridPaddingPx = 6;

using ::vchar64::ui::ApplyMutedLabelPalette;
using ::vchar64::ui::FormatHexIndex;
using ::vchar64::ui::ResolveOwningTileIndex;

// Returns a concise arrow glyph representing `direction`.
[[nodiscard]] QString DirectionArrow(vchar64::CycleDirection direction)
{
    switch (direction) {
    case vchar64::CycleDirection::kUp:
        return QStringLiteral("↑");
    case vchar64::CycleDirection::kDown:
        return QStringLiteral("↓");
    case vchar64::CycleDirection::kLeft:
        return QStringLiteral("←");
    case vchar64::CycleDirection::kRight:
        return QStringLiteral("→");
    }
    return QStringLiteral("↓");
}

// Returns total VIC-II frames in one complete loop of `animation`.
[[nodiscard]] uint64_t ComputeTileAnimLoopFrames(const vchar64::TileAnimation& animation) noexcept
{
    return vchar64::ComputeTileAnimationLoopFrames(animation);
}

// Returns the 0-based active frame index for `animation` at `frame_tick`, or -1
// when empty.
[[nodiscard]] int ResolveActiveFrameIndex(const vchar64::TileAnimation& animation, uint64_t frame_tick) noexcept
{
    return vchar64::ResolveTileAnimationFrameIndex(animation, frame_tick);
}

// Computes the starting tick offset of frame `frame_index` in `animation` so
// stepping backward/forward lands cleanly on frame boundaries.
[[nodiscard]] uint64_t ComputeFrameStartTick(const vchar64::TileAnimation& animation, int frame_index) noexcept
{
    if (frame_index <= 0 || animation.frames.empty()) {
        return 0ULL;
    }
    const size_t clamped = std::min(static_cast<size_t>(frame_index), animation.frames.size() - 1U);
    uint64_t tick = 0ULL;
    for (size_t step_index = 0U; step_index < clamped; ++step_index) {
        tick += std::max<uint16_t>(1U, animation.frames[step_index].durationFrames);
    }
    return tick;
}

// Computes the number of discrete pixel shifts in one full wrap of `cycle`.
[[nodiscard]] int CycleStepsPerLoop(const vchar64::CharCycleAnimation& cycle) noexcept
{
    const bool horizontal = (cycle.direction == vchar64::CycleDirection::kLeft
        || cycle.direction == vchar64::CycleDirection::kRight);
    return (horizontal && cycle.multicolor) ? 4 : 8;
}

// Resolves `bank_index` into a valid bank index for `state`, falling back to
// `state->activeBankIndex()` when `bank_index < 0`.
[[nodiscard]] int ResolveAnimationBankIndex(const State* state, int bank_index) noexcept
{
    if (state == nullptr) {
        return 0;
    }
    const int total_banks = std::max(1, state->bankCount());
    if (bank_index < 0) {
        return std::clamp(state->activeBankIndex(), 0, total_banks - 1);
    }
    return std::clamp(bank_index, 0, total_banks - 1);
}

// Rasterizes a single tile from `bank_index` of `state` scaled cleanly to an
// `edge_px x edge_px` image.
[[nodiscard]] QImage RenderTileThumbnailImage(
    const State* state,
    int tile_index,
    int edge_px,
    int bank_index = -1)
{
    QImage out(edge_px, edge_px, QImage::Format_ARGB32);
    out.fill(QColor(22, 23, 27));
    if (state == nullptr) {
        return out;
    }
    const int resolved_bank = ResolveAnimationBankIndex(state, bank_index);
    if (tile_index < 0 || tile_index >= state->maxTilesForBank(resolved_bank)) {
        return out;
    }
    const State::TileProperties tile_properties = state->tilePropertiesForBank(resolved_bank);
    const int tile_width = std::max(1, tile_properties.size.width());
    const int tile_height = std::max(1, tile_properties.size.height());
    QImage tile_image(tile_width * 8, tile_height * 8, QImage::Format_ARGB32);
    DocumentImageRenderer::drawTileToImage(*state, tile_image, 0, 0, tile_index, tile_width, tile_height, false, -1, -1, -1, resolved_bank);
    const QImage scaled = tile_image.scaled(edge_px, edge_px, Qt::KeepAspectRatio, Qt::FastTransformation);
    QPainter painter(&out);
    painter.drawImage((edge_px - scaled.width()) / 2, (edge_px - scaled.height()) / 2, scaled);
    return out;
}

// Rasterizes a single tile from `bank_index` of `state` scaled cleanly to
// `edge_px x edge_px`.
[[nodiscard]] QPixmap RenderTileThumbnail(
    const State* state,
    int tile_index,
    int edge_px,
    int bank_index = -1)
{
    return QPixmap::fromImage(RenderTileThumbnailImage(state, tile_index, edge_px, bank_index));
}

// Builds a framed tile icon for lists or the horizontal filmstrip, optionally
// adding a bright playing-frame indicator ring.
[[nodiscard]] QIcon BuildFilmstripFrameIcon(
    const State* state,
    int tile_index,
    int edge_px,
    bool is_playing,
    int bank_index = -1)
{
    QPixmap icon_pixmap = RenderTileThumbnail(state, tile_index, edge_px, bank_index);
    QPainter painter(&icon_pixmap);
    if (is_playing) {
        painter.setPen(QPen(QColor(255, 224, 92, 255), 2.0));
        painter.drawRect(1, 1, edge_px - 3, edge_px - 3);
    } else {
        painter.setPen(QColor(82, 88, 102, 200));
        painter.drawRect(0, 0, edge_px - 1, edge_px - 1);
    }
    return QIcon(icon_pixmap);
}

// Rasterizes a single 8x8 character glyph from `bank_index` of `state` scaled
// to an `edge_px x edge_px` image.
[[nodiscard]] QImage RenderCharThumbnailImage(
    const State* state,
    int char_index,
    int edge_px,
    int bank_index = -1)
{
    QImage out(edge_px, edge_px, QImage::Format_ARGB32);
    out.fill(QColor(22, 23, 27));
    if (state == nullptr) {
        return out;
    }
    const int resolved_bank = ResolveAnimationBankIndex(state, bank_index);
    if (char_index < 0 || char_index >= state->activeCharCountForBank(resolved_bank)) {
        return out;
    }
    QImage char_image(8, 8, QImage::Format_ARGB32);
    const int owning_tile = ResolveOwningTileIndex(state, char_index, resolved_bank);
    DocumentImageRenderer::drawCharToImage(*state, char_image, 0, 0, char_index, owning_tile, false, -1, -1, -1, resolved_bank);
    const QImage scaled = char_image.scaled(edge_px, edge_px, Qt::KeepAspectRatio, Qt::FastTransformation);
    QPainter painter(&out);
    painter.drawImage((edge_px - scaled.width()) / 2, (edge_px - scaled.height()) / 2, scaled);
    painter.setPen(QColor(82, 88, 102, 180));
    painter.drawRect(0, 0, edge_px - 1, edge_px - 1);
    return out;
}

// Rasterizes a single 8x8 character glyph from `bank_index` of `state` scaled
// to `edge_px x edge_px`.
[[nodiscard]] QPixmap RenderCharThumbnail(
    const State* state,
    int char_index,
    int edge_px,
    int bank_index = -1)
{
    return QPixmap::fromImage(RenderCharThumbnailImage(state, char_index, edge_px, bank_index));
}

// Formats a human-readable duration string (`30f · 600 ms`).
[[nodiscard]] QString FormatFramesDuration(uint64_t frames, vchar64::VideoStandard standard)
{
    const double ms_per_frame = (standard == vchar64::VideoStandard::kNtsc60Hz) ? (1000.0 / 60.0) : 20.0;
    const int total_ms = static_cast<int>(static_cast<double>(frames) * ms_per_frame + 0.5);
    return AnimationEditorDialog::tr("%1f · %2 ms").arg(frames).arg(total_ms);
}

} // namespace

// Scrollable visual Tileset picker grid for choosing Source Tiles and animation
// frames without typing numeric indices.
class AnimationEditorDialog::TileGridPickerWidget final : public QWidget {
public:
    explicit TileGridPickerWidget(
        const State* state,
        int initial_bank_index = -1,
        QWidget* parent = nullptr)
        : QWidget(parent)
        , _state(state)
        , _bankIndex(ResolveAnimationBankIndex(state, initial_bank_index))
    {
        _thumbnailCache.setMaxCost(kMaxCachedCells);
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        rebuildCache();
    }

    void setBankIndex(int bank_index)
    {
        const int resolved = ResolveAnimationBankIndex(_state, bank_index);
        if (resolved == _bankIndex) {
            return;
        }
        _bankIndex = resolved;
        _hoverIndex = -1;
        rebuildCache();
        update();
    }

    [[nodiscard]] int bankIndex() const noexcept { return _bankIndex; }

    void setHighlights(int source_tile, int selected_frame_tile, const std::set<int>& used_frame_tiles)
    {
        _sourceTile = source_tile;
        _selectedFrameTile = selected_frame_tile;
        _usedFrameTiles = used_frame_tiles;
        update();
    }

    void setCallbacks(
        std::function<void(int)> on_click,
        std::function<void(int)> on_double_click,
        std::function<void(int)> on_right_click)
    {
        _onClick = std::move(on_click);
        _onDoubleClick = std::move(on_double_click);
        _onRightClick = std::move(on_right_click);
    }

    [[nodiscard]] QPoint cellCenter(int tile_index) const noexcept
    {
        return cellRect(std::max(0, tile_index)).center();
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        const QRect exposed = event->rect();
        QPainter painter(this);
        painter.fillRect(exposed, QColor(24, 25, 30));

        QFont badge_font = painter.font();
        badge_font.setPixelSize(9);
        badge_font.setBold(true);
        painter.setFont(badge_font);

        const int step = kTilePickerCellPx + kTilePickerGapPx;
        const int total_rows = (_tileCount + kTilePickerCols - 1) / kTilePickerCols;
        const int first_row = (exposed.top() > kGridPaddingPx)
            ? std::clamp((exposed.top() - kGridPaddingPx) / step, 0, total_rows)
            : 0;
        const int exposed_bottom = exposed.top() + exposed.height();
        const int end_row = (exposed_bottom > kGridPaddingPx)
            ? std::clamp((exposed_bottom - kGridPaddingPx + step - 1) / step, 0, total_rows)
            : 0;
        const int first_tile = first_row * kTilePickerCols;
        const int last_tile = std::min(_tileCount, end_row * kTilePickerCols);
        const int exposed_count = std::max(0, last_tile - first_tile);
        if (exposed_count * 2 > _thumbnailCache.maxCost()) {
            _thumbnailCache.setMaxCost(exposed_count * 2);
        }

        for (int tile_index = first_tile; tile_index < last_tile; ++tile_index) {
            const QRect cell = cellRect(tile_index);
            if (!cell.intersects(exposed)) {
                continue;
            }
            const QImage tile_image = thumbnailImageForTile(tile_index);
            if (!tile_image.isNull()) {
                painter.drawImage(cell.topLeft(), tile_image);
            }

            const bool is_source = (tile_index == _sourceTile);
            const bool is_selected = (tile_index == _selectedFrameTile);
            const bool is_used = (_usedFrameTiles.count(tile_index) > 0U);
            const bool is_hover = (tile_index == _hoverIndex);

            if (is_selected) {
                painter.setPen(QPen(QColor(86, 204, 242, 255), 2.0));
                painter.drawRect(cell.adjusted(1, 1, -1, -1));
            } else if (is_source) {
                painter.setPen(QPen(QColor(245, 200, 66, 255), 2.0));
                painter.drawRect(cell.adjusted(1, 1, -1, -1));
            } else if (is_used) {
                painter.setPen(QPen(QColor(110, 235, 190, 220), 1.5));
                painter.drawRect(cell.adjusted(1, 1, -1, -1));
            } else if (is_hover) {
                painter.setPen(QPen(QColor(220, 224, 235, 190), 1.0));
                painter.drawRect(cell.adjusted(0, 0, -1, -1));
            } else {
                painter.setPen(QColor(56, 60, 70));
                painter.drawRect(cell.adjusted(0, 0, -1, -1));
            }

            // Corner index badge.
            const QRect num_bg(cell.left() + 1, cell.top() + 1, 18, 11);
            painter.fillRect(num_bg, QColor(14, 15, 19, 185));
            painter.setPen(QColor(232, 236, 244));
            painter.drawText(num_bg, Qt::AlignCenter, QString::number(tile_index));

            // Small gold "S" marker on the animation's Source Tile.
            if (is_source) {
                const QRect src_bg(cell.right() - 12, cell.top() + 1, 12, 11);
                painter.fillRect(src_bg, QColor(245, 200, 66, 235));
                painter.setPen(QColor(18, 18, 22));
                painter.drawText(src_bg, Qt::AlignCenter, QStringLiteral("S"));
            }
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const int hit = tileIndexAt(event->pos());
        if (hit != _hoverIndex) {
            const int previous_hover = _hoverIndex;
            _hoverIndex = hit;
            if (hit >= 0 && _state != nullptr) {
                const QString name = _state->getTileNameInBank(_bankIndex, hit);
                setToolTip(name.isEmpty()
                        ? AnimationEditorDialog::tr("Tile #%1 (%2)").arg(hit).arg(FormatHexIndex(hit))
                        : AnimationEditorDialog::tr("Tile #%1 (%2) — %3").arg(hit).arg(FormatHexIndex(hit), name));
            } else {
                setToolTip(QString());
            }
            if (previous_hover >= 0) {
                update(cellRect(previous_hover));
            }
            if (_hoverIndex >= 0) {
                update(cellRect(_hoverIndex));
            }
        }
        QWidget::mouseMoveEvent(event);
    }

    void leaveEvent(QEvent* event) override
    {
        if (_hoverIndex >= 0) {
            const int previous_hover = _hoverIndex;
            _hoverIndex = -1;
            update(cellRect(previous_hover));
        }
        QWidget::leaveEvent(event);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        const int hit = tileIndexAt(event->pos());
        if (hit < 0) {
            QWidget::mousePressEvent(event);
            return;
        }
        if (event->button() == Qt::RightButton && _onRightClick) {
            _onRightClick(hit);
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton && _onClick) {
            _onClick(hit);
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton) {
            const int hit = tileIndexAt(event->pos());
            if (hit >= 0 && _onDoubleClick) {
                _onDoubleClick(hit);
                event->accept();
                return;
            }
        }
        QWidget::mouseDoubleClickEvent(event);
    }

private:
    static constexpr int kMaxCachedCells = 512;

    void rebuildCache()
    {
        _thumbnailCache.clear();
        _tileCount = (_state != nullptr) ? std::max(0, _state->maxTilesForBank(_bankIndex)) : 0;
        const int rows = std::max(1, (_tileCount + kTilePickerCols - 1) / kTilePickerCols);
        const int width = kGridPaddingPx * 2 + kTilePickerCols * (kTilePickerCellPx + kTilePickerGapPx) - kTilePickerGapPx;
        const int height = kGridPaddingPx * 2 + rows * (kTilePickerCellPx + kTilePickerGapPx) - kTilePickerGapPx;
        setMinimumSize(width, height);
        resize(width, height);
    }

    [[nodiscard]] QImage thumbnailImageForTile(int tile_index)
    {
        if (const QImage* const cached = _thumbnailCache.object(tile_index)) {
            return *cached;
        }
        QImage rendered = RenderTileThumbnailImage(_state, tile_index, kTilePickerCellPx, _bankIndex);
        _thumbnailCache.insert(tile_index, new QImage(rendered));
        return rendered;
    }

    [[nodiscard]] QRect cellRect(int tile_index) const noexcept
    {
        const int col = tile_index % kTilePickerCols;
        const int row = tile_index / kTilePickerCols;
        return QRect(
            kGridPaddingPx + col * (kTilePickerCellPx + kTilePickerGapPx),
            kGridPaddingPx + row * (kTilePickerCellPx + kTilePickerGapPx),
            kTilePickerCellPx,
            kTilePickerCellPx);
    }

    [[nodiscard]] int tileIndexAt(const QPoint& pos) const noexcept
    {
        const int x = pos.x() - kGridPaddingPx;
        const int y = pos.y() - kGridPaddingPx;
        if (x < 0 || y < 0) {
            return -1;
        }
        const int step = kTilePickerCellPx + kTilePickerGapPx;
        const int col = x / step;
        const int row = y / step;
        if (col >= kTilePickerCols || (x % step) >= kTilePickerCellPx || (y % step) >= kTilePickerCellPx) {
            return -1;
        }
        const int tile_index = row * kTilePickerCols + col;
        return (tile_index >= 0 && tile_index < _tileCount) ? tile_index : -1;
    }

    QPointer<const State> _state;
    int _bankIndex = 0;
    int _tileCount = 0;
    QCache<int, QImage> _thumbnailCache;
    int _sourceTile = -1;
    int _selectedFrameTile = -1;
    std::set<int> _usedFrameTiles;
    int _hoverIndex = -1;
    std::function<void(int)> _onClick;
    std::function<void(int)> _onDoubleClick;
    std::function<void(int)> _onRightClick;
};

// Scrollable 16-column visual Charset picker grid for selecting pixel-cycling
// character glyphs directly.
class AnimationEditorDialog::CharGridPickerWidget final : public QWidget {
public:
    explicit CharGridPickerWidget(
        const State* state,
        int initial_bank_index = -1,
        QWidget* parent = nullptr)
        : QWidget(parent)
        , _state(state)
        , _bankIndex(ResolveAnimationBankIndex(state, initial_bank_index))
    {
        _thumbnailCache.setMaxCost(kMaxCachedCells);
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        rebuildCache();
    }

    void setBankIndex(int bank_index)
    {
        const int resolved = ResolveAnimationBankIndex(_state, bank_index);
        if (resolved == _bankIndex) {
            return;
        }
        _bankIndex = resolved;
        _hoverIndex = -1;
        rebuildCache();
        update();
    }

    [[nodiscard]] int bankIndex() const noexcept { return _bankIndex; }

    void setHighlights(int selected_char, const std::set<int>& cycling_chars)
    {
        _selectedChar = selected_char;
        _cyclingChars = cycling_chars;
        update();
    }

    void setCallbacks(
        std::function<void(int)> on_click,
        std::function<void(int)> on_right_click)
    {
        _onClick = std::move(on_click);
        _onRightClick = std::move(on_right_click);
    }

    [[nodiscard]] QPoint cellCenter(int char_index) const noexcept
    {
        return cellRect(std::max(0, char_index)).center();
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        const QRect exposed = event->rect();
        QPainter painter(this);
        painter.fillRect(exposed, QColor(24, 25, 30));

        const int step = kCharPickerCellPx + kCharPickerGapPx;
        const int total_rows = (_charCount + kCharPickerCols - 1) / kCharPickerCols;
        const int first_row = (exposed.top() > kGridPaddingPx)
            ? std::clamp((exposed.top() - kGridPaddingPx) / step, 0, total_rows)
            : 0;
        const int exposed_bottom = exposed.top() + exposed.height();
        const int end_row = (exposed_bottom > kGridPaddingPx)
            ? std::clamp((exposed_bottom - kGridPaddingPx + step - 1) / step, 0, total_rows)
            : 0;
        const int first_char = first_row * kCharPickerCols;
        const int last_char = std::min(_charCount, end_row * kCharPickerCols);
        const int exposed_count = std::max(0, last_char - first_char);
        if (exposed_count * 2 > _thumbnailCache.maxCost()) {
            _thumbnailCache.setMaxCost(exposed_count * 2);
        }

        for (int char_index = first_char; char_index < last_char; ++char_index) {
            const QRect cell = cellRect(char_index);
            if (!cell.intersects(exposed)) {
                continue;
            }
            const QImage char_image = thumbnailImageForChar(char_index);
            if (!char_image.isNull()) {
                painter.drawImage(cell.topLeft(), char_image);
            }

            const bool is_selected = (char_index == _selectedChar);
            const bool is_cycling = (_cyclingChars.count(char_index) > 0U);
            const bool is_hover = (char_index == _hoverIndex);

            if (is_selected) {
                painter.setPen(QPen(QColor(86, 204, 242, 255), 2.0));
                painter.drawRect(cell.adjusted(1, 1, -1, -1));
            } else if (is_cycling) {
                painter.setPen(QPen(QColor(110, 235, 190, 225), 1.5));
                painter.drawRect(cell.adjusted(1, 1, -1, -1));
            } else if (is_hover) {
                painter.setPen(QPen(QColor(220, 224, 235, 190), 1.0));
                painter.drawRect(cell.adjusted(0, 0, -1, -1));
            }
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const int hit = charIndexAt(event->pos());
        if (hit != _hoverIndex) {
            const int previous_hover = _hoverIndex;
            _hoverIndex = hit;
            setToolTip(hit >= 0
                    ? AnimationEditorDialog::tr("Char #%1 (%2)").arg(hit).arg(FormatHexIndex(hit))
                    : QString());
            if (previous_hover >= 0) {
                update(cellRect(previous_hover));
            }
            if (_hoverIndex >= 0) {
                update(cellRect(_hoverIndex));
            }
        }
        QWidget::mouseMoveEvent(event);
    }

    void leaveEvent(QEvent* event) override
    {
        if (_hoverIndex >= 0) {
            const int previous_hover = _hoverIndex;
            _hoverIndex = -1;
            update(cellRect(previous_hover));
        }
        QWidget::leaveEvent(event);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        const int hit = charIndexAt(event->pos());
        if (hit < 0) {
            QWidget::mousePressEvent(event);
            return;
        }
        if (event->button() == Qt::RightButton && _onRightClick) {
            _onRightClick(hit);
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton && _onClick) {
            _onClick(hit);
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

private:
    static constexpr int kMaxCachedCells = 512;

    void rebuildCache()
    {
        _thumbnailCache.clear();
        _charCount = (_state != nullptr) ? std::max(0, _state->activeCharCountForBank(_bankIndex)) : 0;
        const int rows = std::max(1, (_charCount + kCharPickerCols - 1) / kCharPickerCols);
        const int width = kGridPaddingPx * 2 + kCharPickerCols * (kCharPickerCellPx + kCharPickerGapPx) - kCharPickerGapPx;
        const int height = kGridPaddingPx * 2 + rows * (kCharPickerCellPx + kCharPickerGapPx) - kCharPickerGapPx;
        setMinimumSize(width, height);
        resize(width, height);
    }

    [[nodiscard]] QImage thumbnailImageForChar(int char_index)
    {
        if (const QImage* const cached = _thumbnailCache.object(char_index)) {
            return *cached;
        }
        QImage rendered = RenderCharThumbnailImage(_state, char_index, kCharPickerCellPx, _bankIndex);
        _thumbnailCache.insert(char_index, new QImage(rendered));
        return rendered;
    }

    [[nodiscard]] QRect cellRect(int char_index) const noexcept
    {
        const int col = char_index % kCharPickerCols;
        const int row = char_index / kCharPickerCols;
        return QRect(
            kGridPaddingPx + col * (kCharPickerCellPx + kCharPickerGapPx),
            kGridPaddingPx + row * (kCharPickerCellPx + kCharPickerGapPx),
            kCharPickerCellPx,
            kCharPickerCellPx);
    }

    [[nodiscard]] int charIndexAt(const QPoint& pos) const noexcept
    {
        const int x = pos.x() - kGridPaddingPx;
        const int y = pos.y() - kGridPaddingPx;
        if (x < 0 || y < 0) {
            return -1;
        }
        const int step = kCharPickerCellPx + kCharPickerGapPx;
        const int col = x / step;
        const int row = y / step;
        if (col >= kCharPickerCols || (x % step) >= kCharPickerCellPx || (y % step) >= kCharPickerCellPx) {
            return -1;
        }
        const int char_index = row * kCharPickerCols + col;
        return (char_index >= 0 && char_index < _charCount) ? char_index : -1;
    }

    QPointer<const State> _state;
    int _bankIndex = 0;
    int _charCount = 0;
    QCache<int, QImage> _thumbnailCache;
    int _selectedChar = -1;
    std::set<int> _cyclingChars;
    int _hoverIndex = -1;
    std::function<void(int)> _onClick;
    std::function<void(int)> _onRightClick;
};

AnimationEditorDialog::AnimationEditorDialog(const State* state, QWidget* parent)
    : QDialog(parent)
    , _state(state)
    , _animSet(state != nullptr ? state->animationSet() : vchar64::AnimationSet { })
{
    setWindowTitle(tr("Tile & Charset Animation Editor"));
    resize(880, 680);
    setMinimumSize(760, 560);

    const QFont mono_font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    const int initial_bank = ResolveAnimationBankIndex(state, -1);
    const int initial_tile_bank = !_animSet.tileAnimations.empty()
        ? ResolveAnimationBankIndex(state, _animSet.tileAnimations.front().bankIndex)
        : initial_bank;
    const int initial_char_bank = !_animSet.charCycles.empty()
        ? ResolveAnimationBankIndex(state, _animSet.charCycles.front().bankIndex)
        : initial_bank;
    const int max_tile = (state != nullptr) ? std::max(0, state->maxTilesForBank(initial_tile_bank) - 1) : 255;
    const int max_char = (state != nullptr) ? std::max(0, state->activeCharCountForBank(initial_char_bank) - 1) : 255;

    QVBoxLayout* const root = new QVBoxLayout(this);
    root->setSpacing(8);

    // -------------------------------------------------------------------------
    // Top bar: Video Standard + Live Playback Preview Deck
    // -------------------------------------------------------------------------
    QHBoxLayout* const top_bar = new QHBoxLayout();
    top_bar->setSpacing(10);

    QVBoxLayout* const standard_col = new QVBoxLayout();
    standard_col->setSpacing(4);
    QHBoxLayout* const standard_row = new QHBoxLayout();
    standard_row->addWidget(new QLabel(tr("Video Standard:"), this));
    _videoStandardCombo = new QComboBox(this);
    _videoStandardCombo->addItem(tr("PAL 50 Hz (20 ms/frame)"), static_cast<int>(vchar64::VideoStandard::kPal50Hz));
    _videoStandardCombo->addItem(tr("NTSC 60 Hz (16.7 ms/frame)"), static_cast<int>(vchar64::VideoStandard::kNtsc60Hz));
    _videoStandardCombo->setCurrentIndex(
        _animSet.videoStandard == vchar64::VideoStandard::kNtsc60Hz ? 1 : 0);
    standard_row->addWidget(_videoStandardCombo);
    standard_col->addLayout(standard_row);

    // Transport strip: Play/Pause, Step Back/Forward, Speed.
    QHBoxLayout* const transport_row = new QHBoxLayout();
    transport_row->setSpacing(4);
    _playPauseBtn = new QPushButton(tr("Pause"), this);
    _playPauseBtn->setAutoDefault(false);
    _playPauseBtn->setMinimumWidth(68);
    QPushButton* const step_back_btn = new QPushButton(QStringLiteral("◀"), this);
    step_back_btn->setAutoDefault(false);
    step_back_btn->setFixedWidth(30);
    step_back_btn->setToolTip(tr("Pause and step to previous frame/shift"));
    QPushButton* const step_fwd_btn = new QPushButton(QStringLiteral("▶"), this);
    step_fwd_btn->setAutoDefault(false);
    step_fwd_btn->setFixedWidth(30);
    step_fwd_btn->setToolTip(tr("Pause and step to next frame/shift"));
    _speedCombo = new QComboBox(this);
    _speedCombo->addItem(tr("0.5x"), 0.5);
    _speedCombo->addItem(tr("1x"), 1.0);
    _speedCombo->addItem(tr("2x"), 2.0);
    _speedCombo->setCurrentIndex(1);
    _speedCombo->setToolTip(tr("Preview playback speed (does not alter exported timing)"));
    transport_row->addWidget(_playPauseBtn);
    transport_row->addWidget(step_back_btn);
    transport_row->addWidget(step_fwd_btn);
    transport_row->addSpacing(6);
    transport_row->addWidget(new QLabel(tr("Speed:"), this));
    transport_row->addWidget(_speedCombo);
    transport_row->addStretch(1);
    standard_col->addLayout(transport_row);
    top_bar->addLayout(standard_col);

    top_bar->addStretch(1);

    // Live Preview status + 64x64 preview frame (fixedSize 64x64 preserved for test contract).
    QVBoxLayout* const preview_info_col = new QVBoxLayout();
    preview_info_col->setSpacing(2);
    _previewTitleLabel = new QLabel(this);
    QFont title_font = _previewTitleLabel->font();
    title_font.setBold(true);
    _previewTitleLabel->setFont(title_font);
    _previewTitleLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    _previewTimingLabel = new QLabel(this);
    _previewTimingLabel->setFont(mono_font);
    ApplyMutedLabelPalette(_previewTimingLabel);
    _previewTimingLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    preview_info_col->addStretch(1);
    preview_info_col->addWidget(_previewTitleLabel);
    preview_info_col->addWidget(_previewTimingLabel);
    preview_info_col->addStretch(1);
    top_bar->addLayout(preview_info_col);

    _previewLabel = new QLabel(this);
    _previewLabel->setFixedSize(64, 64);
    _previewLabel->setAlignment(Qt::AlignCenter);
    _previewLabel->setFrameShape(QFrame::Box);
    top_bar->addWidget(_previewLabel);
    root->addLayout(top_bar);

    _tabs = new QTabWidget(this);

    // -------------------------------------------------------------------------
    // Tab 1: Tile Frame-Sequence Animations
    // -------------------------------------------------------------------------
    QWidget* const tile_tab = new QWidget(_tabs);
    QVBoxLayout* const tile_tab_layout = new QVBoxLayout(tile_tab);
    QSplitter* const tile_splitter = new QSplitter(Qt::Horizontal, tile_tab);
    tile_splitter->setChildrenCollapsible(false);

    QWidget* const tile_left_pane = new QWidget(tile_splitter);
    QVBoxLayout* const tile_left_layout = new QVBoxLayout(tile_left_pane);
    tile_left_layout->setContentsMargins(0, 0, 4, 0);
    _tileAnimList = new QListWidget(tile_left_pane);
    _tileAnimList->setIconSize(QSize(kListTileIconPx, kListTileIconPx));
    _tileAnimList->setUniformItemSizes(true);
    _tileAnimList->setTextElideMode(Qt::ElideRight);
    _tileAnimList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tile_left_layout->addWidget(_tileAnimList, 1);

    QHBoxLayout* const tile_buttons_layout = new QHBoxLayout();
    QPushButton* const add_animation_button = new QPushButton(tr("Add"), tile_left_pane);
    _dupTileAnimBtn = new QPushButton(tr("Duplicate"), tile_left_pane);
    _removeTileAnimBtn = new QPushButton(tr("Remove"), tile_left_pane);
    add_animation_button->setAutoDefault(false);
    _dupTileAnimBtn->setAutoDefault(false);
    _removeTileAnimBtn->setAutoDefault(false);
    tile_buttons_layout->addWidget(add_animation_button);
    tile_buttons_layout->addWidget(_dupTileAnimBtn);
    tile_buttons_layout->addWidget(_removeTileAnimBtn);
    tile_left_layout->addLayout(tile_buttons_layout);

    QWidget* const tile_right_pane = new QWidget(tile_splitter);
    QVBoxLayout* const tile_right_layout = new QVBoxLayout(tile_right_pane);
    tile_right_layout->setContentsMargins(6, 0, 0, 0);
    tile_right_layout->setSpacing(8);

    // Settings card.
    QGroupBox* const anim_settings_group = new QGroupBox(tr("Animation Settings"), tile_right_pane);
    QFormLayout* const animation_form = new QFormLayout(anim_settings_group);
    animation_form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    _tileAnimNameEdit = new QLineEdit(anim_settings_group);
    _tileAnimNameEdit->setPlaceholderText(tr("e.g. Torch Flicker, Water Ripples"));

    QHBoxLayout* const source_row = new QHBoxLayout();
    _tileAnimSourceIcon = new QLabel(anim_settings_group);
    _tileAnimSourceIcon->setFixedSize(22, 22);
    _tileAnimSourceIcon->setFrameShape(QFrame::Box);
    _tileAnimSourceSpin = new QSpinBox(anim_settings_group);
    _tileAnimSourceSpin->setRange(0, max_tile);
    _tileAnimSourceNameLabel = new QLabel(anim_settings_group);
    ApplyMutedLabelPalette(_tileAnimSourceNameLabel);
    source_row->addWidget(_tileAnimSourceIcon);
    source_row->addWidget(_tileAnimSourceSpin);
    source_row->addWidget(_tileAnimSourceNameLabel, 1);

    QHBoxLayout* const loop_row = new QHBoxLayout();
    _tileAnimPingPongCheck = new QCheckBox(tr("Ping-Pong (reverse at end)"), anim_settings_group);
    _tileAnimLoopLabel = new QLabel(anim_settings_group);
    _tileAnimLoopLabel->setFont(mono_font);
    ApplyMutedLabelPalette(_tileAnimLoopLabel);
    loop_row->addWidget(_tileAnimPingPongCheck);
    loop_row->addStretch(1);
    loop_row->addWidget(_tileAnimLoopLabel);

    animation_form->addRow(tr("Name:"), _tileAnimNameEdit);
    animation_form->addRow(tr("Source Tile:"), source_row);
    animation_form->addRow(tr("Loop:"), loop_row);
    tile_right_layout->addWidget(anim_settings_group);

    // Horizontal visual Filmstrip card.
    QGroupBox* const filmstrip_group = new QGroupBox(tr("Frame Sequence Filmstrip"), tile_right_pane);
    QVBoxLayout* const filmstrip_vbox = new QVBoxLayout(filmstrip_group);
    filmstrip_vbox->setSpacing(6);

    _framesList = new QListWidget(filmstrip_group);
    _framesList->setObjectName(QStringLiteral("animationFilmstripList"));
    _framesList->setViewMode(QListView::IconMode);
    _framesList->setFlow(QListView::LeftToRight);
    _framesList->setWrapping(false);
    _framesList->setMovement(QListView::Static);
    _framesList->setResizeMode(QListView::Adjust);
    _framesList->setIconSize(QSize(kFilmstripIconPx, kFilmstripIconPx));
    _framesList->setGridSize(QSize(72, 68));
    _framesList->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _framesList->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _framesList->setFixedHeight(86);
    filmstrip_vbox->addWidget(_framesList);

    QHBoxLayout* const frame_edit_row = new QHBoxLayout();
    frame_edit_row->setSpacing(4);
    frame_edit_row->addWidget(new QLabel(tr("Tile:"), filmstrip_group));
    _frameTileSpin = new QSpinBox(filmstrip_group);
    _frameTileSpin->setRange(0, max_tile);
    frame_edit_row->addWidget(_frameTileSpin);
    frame_edit_row->addSpacing(4);
    frame_edit_row->addWidget(new QLabel(tr("Dur:"), filmstrip_group));
    _frameDurationSpin = new QSpinBox(filmstrip_group);
    _frameDurationSpin->setRange(1, 65535);
    _frameDurationSpin->setSuffix(tr("f"));
    _frameDurationSpin->setValue(8);
    frame_edit_row->addWidget(_frameDurationSpin);
    _applyDurationAllBtn = new QPushButton(tr("All"), filmstrip_group);
    _applyDurationAllBtn->setAutoDefault(false);
    _applyDurationAllBtn->setToolTip(tr("Apply this duration to every frame in the sequence"));
    frame_edit_row->addWidget(_applyDurationAllBtn);

    frame_edit_row->addStretch(1);
    _addFrameBtn = new QPushButton(tr("+ Frame"), filmstrip_group);
    _dupFrameBtn = new QPushButton(tr("Dup"), filmstrip_group);
    _moveFrameLeftBtn = new QPushButton(QStringLiteral("◀"), filmstrip_group);
    _moveFrameRightBtn = new QPushButton(QStringLiteral("▶"), filmstrip_group);
    _removeFrameBtn = new QPushButton(tr("− Frame"), filmstrip_group);
    _addFrameBtn->setAutoDefault(false);
    _dupFrameBtn->setAutoDefault(false);
    _moveFrameLeftBtn->setAutoDefault(false);
    _moveFrameRightBtn->setAutoDefault(false);
    _removeFrameBtn->setAutoDefault(false);
    _moveFrameLeftBtn->setFixedWidth(28);
    _moveFrameRightBtn->setFixedWidth(28);
    _moveFrameLeftBtn->setToolTip(tr("Move selected frame left"));
    _moveFrameRightBtn->setToolTip(tr("Move selected frame right"));
    frame_edit_row->addWidget(_addFrameBtn);
    frame_edit_row->addWidget(_dupFrameBtn);
    frame_edit_row->addWidget(_moveFrameLeftBtn);
    frame_edit_row->addWidget(_moveFrameRightBtn);
    frame_edit_row->addWidget(_removeFrameBtn);
    filmstrip_vbox->addLayout(frame_edit_row);
    tile_right_layout->addWidget(filmstrip_group);

    // Inline Tileset Picker card.
    QGroupBox* const tile_picker_group = new QGroupBox(tr("Tileset Picker"), tile_right_pane);
    QVBoxLayout* const tile_picker_vbox = new QVBoxLayout(tile_picker_group);
    tile_picker_vbox->setSpacing(4);
    _tilePickerScroll = new QScrollArea(tile_picker_group);
    _tilePickerScroll->setWidgetResizable(false);
    _tilePickerScroll->setFrameShape(QFrame::StyledPanel);
    _tilePickerScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _tilePicker = new TileGridPickerWidget(_state, initial_tile_bank, _tilePickerScroll);
    _tilePicker->setObjectName(QStringLiteral("animationTilePicker"));
    _tilePicker->setCallbacks(
        [this](int tile_index) {
            handleTilePickerSingleClick(tile_index);
        },
        [this](int tile_index) {
            handleTilePickerDoubleClick(tile_index);
        },
        [this](int tile_index) {
            _pendingTilePickerClick = { };
            if (_tileAnimSourceSpin->isEnabled()) {
                _tileAnimSourceSpin->setValue(tile_index);
            }
        });
    _tilePickerScroll->setWidget(_tilePicker);
    tile_picker_vbox->addWidget(_tilePickerScroll, 1);

    QLabel* const tile_picker_hint = new QLabel(
        tr("Click: Set selected frame tile • Double-click: Append new frame • Right-click: Set Source Tile (S)"),
        tile_picker_group);
    ApplyMutedLabelPalette(tile_picker_hint);
    tile_picker_hint->setWordWrap(true);
    tile_picker_vbox->addWidget(tile_picker_hint);
    tile_right_layout->addWidget(tile_picker_group, 1);

    tile_splitter->addWidget(tile_left_pane);
    tile_splitter->addWidget(tile_right_pane);
    tile_splitter->setStretchFactor(0, 3);
    tile_splitter->setStretchFactor(1, 7);
    tile_splitter->setSizes({ 255, 585 });
    tile_tab_layout->addWidget(tile_splitter, 1);
    _tabs->addTab(tile_tab, tr("Tile Animations"));

    // -------------------------------------------------------------------------
    // Tab 2: Charset Pixel-Cycling Animations
    // -------------------------------------------------------------------------
    QWidget* const cycle_tab = new QWidget(_tabs);
    QVBoxLayout* const cycle_tab_layout = new QVBoxLayout(cycle_tab);
    QSplitter* const cycle_splitter = new QSplitter(Qt::Horizontal, cycle_tab);
    cycle_splitter->setChildrenCollapsible(false);

    QWidget* const cycle_left_pane = new QWidget(cycle_splitter);
    QVBoxLayout* const cycle_left_layout = new QVBoxLayout(cycle_left_pane);
    cycle_left_layout->setContentsMargins(0, 0, 4, 0);
    _cycleList = new QListWidget(cycle_left_pane);
    _cycleList->setIconSize(QSize(kListCharIconPx, kListCharIconPx));
    _cycleList->setUniformItemSizes(true);
    _cycleList->setTextElideMode(Qt::ElideRight);
    _cycleList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    cycle_left_layout->addWidget(_cycleList, 1);

    QHBoxLayout* const cycle_buttons_layout = new QHBoxLayout();
    QPushButton* const add_cycle_button = new QPushButton(tr("Add Cycle"), cycle_left_pane);
    _dupCycleBtn = new QPushButton(tr("Duplicate"), cycle_left_pane);
    _removeCycleBtn = new QPushButton(tr("Remove"), cycle_left_pane);
    add_cycle_button->setAutoDefault(false);
    _dupCycleBtn->setAutoDefault(false);
    _removeCycleBtn->setAutoDefault(false);
    cycle_buttons_layout->addWidget(add_cycle_button);
    cycle_buttons_layout->addWidget(_dupCycleBtn);
    cycle_buttons_layout->addWidget(_removeCycleBtn);
    cycle_left_layout->addLayout(cycle_buttons_layout);

    QWidget* const cycle_right_pane = new QWidget(cycle_splitter);
    QVBoxLayout* const cycle_right_layout = new QVBoxLayout(cycle_right_pane);
    cycle_right_layout->setContentsMargins(6, 0, 0, 0);
    cycle_right_layout->setSpacing(8);

    QGroupBox* const cycle_settings_group = new QGroupBox(tr("Pixel-Cycle Settings"), cycle_right_pane);
    QFormLayout* const cycle_form = new QFormLayout(cycle_settings_group);
    cycle_form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    _cycleNameEdit = new QLineEdit(cycle_settings_group);
    _cycleNameEdit->setPlaceholderText(tr("e.g. Canal Flow, Waterfall, Conveyor"));

    QHBoxLayout* const cycle_char_row = new QHBoxLayout();
    _cycleCharIcon = new QLabel(cycle_settings_group);
    _cycleCharIcon->setFixedSize(22, 22);
    _cycleCharIcon->setFrameShape(QFrame::Box);
    _cycleCharSpin = new QSpinBox(cycle_settings_group);
    _cycleCharSpin->setRange(0, max_char);
    _cycleCharHexLabel = new QLabel(cycle_settings_group);
    _cycleCharHexLabel->setFont(mono_font);
    ApplyMutedLabelPalette(_cycleCharHexLabel);
    cycle_char_row->addWidget(_cycleCharIcon);
    cycle_char_row->addWidget(_cycleCharSpin);
    cycle_char_row->addWidget(_cycleCharHexLabel, 1);

    QHBoxLayout* const dir_row = new QHBoxLayout();
    dir_row->setSpacing(4);
    _cycleDirGroup = new QButtonGroup(this);
    _cycleDirGroup->setExclusive(true);
    const std::array<QString, 4> dir_labels { {
        tr("↑ Up"),
        tr("↓ Down"),
        tr("← Left"),
        tr("→ Right"),
    } };
    for (int direction_index = 0; direction_index < 4; ++direction_index) {
        _cycleDirButtons[direction_index] = new QPushButton(dir_labels[static_cast<size_t>(direction_index)], cycle_settings_group);
        _cycleDirButtons[direction_index]->setCheckable(true);
        _cycleDirButtons[direction_index]->setAutoDefault(false);
        _cycleDirButtons[direction_index]->setStyleSheet(QStringLiteral(
            "QPushButton:checked { background-color: #2f74c0; color: #ffffff; border: 1px solid #5aa3f0; font-weight: bold; }"));
        _cycleDirGroup->addButton(_cycleDirButtons[direction_index], direction_index);
        dir_row->addWidget(_cycleDirButtons[direction_index]);
    }
    dir_row->addStretch(1);

    QHBoxLayout* const interval_row = new QHBoxLayout();
    _cycleIntervalSpin = new QSpinBox(cycle_settings_group);
    _cycleIntervalSpin->setRange(1, 65535);
    _cycleIntervalSpin->setSuffix(tr("f"));
    _cycleIntervalSpin->setValue(4);
    _cycleTimingLabel = new QLabel(cycle_settings_group);
    _cycleTimingLabel->setFont(mono_font);
    ApplyMutedLabelPalette(_cycleTimingLabel);
    interval_row->addWidget(_cycleIntervalSpin);
    interval_row->addSpacing(8);
    interval_row->addWidget(_cycleTimingLabel, 1);

    _cycleMcCheck = new QCheckBox(tr("Multicolor 2-bit horizontal step (Left / Right only)"), cycle_settings_group);

    cycle_form->addRow(tr("Name:"), _cycleNameEdit);
    cycle_form->addRow(tr("Character:"), cycle_char_row);
    cycle_form->addRow(tr("Direction:"), dir_row);
    cycle_form->addRow(tr("Interval:"), interval_row);
    cycle_form->addRow(QString(), _cycleMcCheck);
    cycle_right_layout->addWidget(cycle_settings_group);

    QGroupBox* const char_picker_group = new QGroupBox(tr("Charset Picker"), cycle_right_pane);
    QVBoxLayout* const char_picker_vbox = new QVBoxLayout(char_picker_group);
    char_picker_vbox->setSpacing(4);
    _charPickerScroll = new QScrollArea(char_picker_group);
    _charPickerScroll->setWidgetResizable(false);
    _charPickerScroll->setFrameShape(QFrame::StyledPanel);
    _charPicker = new CharGridPickerWidget(_state, initial_char_bank, _charPickerScroll);
    _charPicker->setObjectName(QStringLiteral("animationCharPicker"));
    _charPicker->setCallbacks(
        [this](int char_index) {
            if (_cycleCharSpin->isEnabled()) {
                _cycleCharSpin->setValue(char_index);
            } else {
                addCycleForChar(static_cast<uint16_t>(char_index), _charPicker->bankIndex());
            }
        },
        [this](int char_index) {
            addCycleForChar(static_cast<uint16_t>(char_index), _charPicker->bankIndex());
        });
    _charPickerScroll->setWidget(_charPicker);
    char_picker_vbox->addWidget(_charPickerScroll, 1);

    QLabel* const char_picker_hint = new QLabel(
        tr("Click any character glyph to assign • Right-click to add a new pixel cycle for that glyph"),
        char_picker_group);
    ApplyMutedLabelPalette(char_picker_hint);
    char_picker_hint->setWordWrap(true);
    char_picker_vbox->addWidget(char_picker_hint);
    cycle_right_layout->addWidget(char_picker_group, 1);

    cycle_splitter->addWidget(cycle_left_pane);
    cycle_splitter->addWidget(cycle_right_pane);
    cycle_splitter->setStretchFactor(0, 3);
    cycle_splitter->setStretchFactor(1, 7);
    cycle_splitter->setSizes({ 255, 585 });
    cycle_tab_layout->addWidget(cycle_splitter, 1);
    _tabs->addTab(cycle_tab, tr("Charset Pixel Cycles"));

    root->addWidget(_tabs, 1);

    QDialogButtonBox* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    // Signal wiring: playback & global controls.
    connect(_videoStandardCombo, &QComboBox::currentIndexChanged, this, &AnimationEditorDialog::onVideoStandardChanged);
    connect(_playPauseBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onTogglePlayPause);
    connect(step_back_btn, &QPushButton::clicked, this, &AnimationEditorDialog::onStepBackward);
    connect(step_fwd_btn, &QPushButton::clicked, this, &AnimationEditorDialog::onStepForward);
    connect(_speedCombo, &QComboBox::currentIndexChanged, this, &AnimationEditorDialog::onSpeedChanged);
    connect(_tabs, &QTabWidget::currentChanged, this, [this](int index) {
        _lastPlayingFrameIndex = -1;
        if (index == 0) {
            ensureActiveTileVisible();
        } else {
            ensureActiveCharVisible();
        }
        updatePreviewPixmap();
    });

    // Signal wiring: Tab 1 (Tile Animations).
    connect(_tileAnimList, &QListWidget::currentRowChanged, this, &AnimationEditorDialog::onTileAnimSelected);
    connect(add_animation_button, &QPushButton::clicked, this, &AnimationEditorDialog::onAddTileAnim);
    connect(_dupTileAnimBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onDuplicateTileAnim);
    connect(_removeTileAnimBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onRemoveTileAnim);
    connect(_tileAnimNameEdit, &QLineEdit::textEdited, this, &AnimationEditorDialog::onTileAnimNameEdited);
    connect(_tileAnimNameEdit, &QLineEdit::editingFinished, this, &AnimationEditorDialog::onTileAnimNameFinished);
    connect(_tileAnimSourceSpin, &QSpinBox::valueChanged, this, &AnimationEditorDialog::onTileAnimFieldEdited);
    connect(_tileAnimPingPongCheck, &QCheckBox::toggled, this, &AnimationEditorDialog::onTileAnimFieldEdited);
    connect(_addFrameBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onAddFrame);
    connect(_dupFrameBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onDuplicateFrame);
    connect(_removeFrameBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onRemoveFrame);
    connect(_moveFrameLeftBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onMoveFrameLeft);
    connect(_moveFrameRightBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onMoveFrameRight);
    connect(_applyDurationAllBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onApplyDurationToAllFrames);
    connect(_framesList, &QListWidget::currentRowChanged, this, &AnimationEditorDialog::onFrameSelected);
    connect(_frameTileSpin, &QSpinBox::valueChanged, this, &AnimationEditorDialog::onFrameFieldEdited);
    connect(_frameDurationSpin, &QSpinBox::valueChanged, this, &AnimationEditorDialog::onFrameFieldEdited);

    // Signal wiring: Tab 2 (Charset Pixel Cycles).
    connect(_cycleList, &QListWidget::currentRowChanged, this, &AnimationEditorDialog::onCycleSelected);
    connect(add_cycle_button, &QPushButton::clicked, this, &AnimationEditorDialog::onAddCycle);
    connect(_dupCycleBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onDuplicateCycle);
    connect(_removeCycleBtn, &QPushButton::clicked, this, &AnimationEditorDialog::onRemoveCycle);
    connect(_cycleNameEdit, &QLineEdit::textEdited, this, &AnimationEditorDialog::onCycleNameEdited);
    connect(_cycleNameEdit, &QLineEdit::editingFinished, this, &AnimationEditorDialog::onCycleNameFinished);
    connect(_cycleCharSpin, &QSpinBox::valueChanged, this, &AnimationEditorDialog::onCycleFieldEdited);
    connect(_cycleDirGroup, &QButtonGroup::idClicked, this, &AnimationEditorDialog::onCycleDirectionClicked);
    connect(_cycleIntervalSpin, &QSpinBox::valueChanged, this, &AnimationEditorDialog::onCycleFieldEdited);
    connect(_cycleMcCheck, &QCheckBox::toggled, this, &AnimationEditorDialog::onCycleFieldEdited);

    connect(&_previewTimer, &QTimer::timeout, this, &AnimationEditorDialog::onPreviewTick);
    restartPreviewTimer();

    refreshTileAnimList(0);
    refreshCycleList(0);
    updateTabTitles();
    ensureActiveTileVisible();
    ensureActiveCharVisible();
    updatePreviewPixmap();
}

AnimationEditorDialog::~AnimationEditorDialog()
{
    _updatingUi = true;
    _previewTimer.stop();
    for (QObject* const child : findChildren<QObject*>()) {
        child->disconnect(this);
    }
    if (_tilePicker != nullptr) {
        _tilePicker->setCallbacks({ }, { }, { });
    }
    if (_charPicker != nullptr) {
        _charPicker->setCallbacks({ }, { });
    }
}

void AnimationEditorDialog::accept()
{
    for (vchar64::TileAnimation& animation : _animSet.tileAnimations) {
        animation.name = animation.name.trimmed();
    }
    for (vchar64::CharCycleAnimation& cycle : _animSet.charCycles) {
        cycle.name = cycle.name.trimmed();
    }
    QDialog::accept();
}

void AnimationEditorDialog::onVideoStandardChanged(int index)
{
    _animSet.videoStandard = (index == 1)
        ? vchar64::VideoStandard::kNtsc60Hz
        : vchar64::VideoStandard::kPal50Hz;
    restartPreviewTimer();
    refreshTileAnimList(_tileAnimList->currentRow());
    refreshCycleList(_cycleList->currentRow());
    updatePreviewPixmap();
}

void AnimationEditorDialog::onPreviewTick()
{
    ++_previewTick;
    updatePreviewPixmap();
}

void AnimationEditorDialog::onTogglePlayPause()
{
    _playing = !_playing;
    _playPauseBtn->setText(_playing ? tr("Pause") : tr("Play"));
    restartPreviewTimer();
}

void AnimationEditorDialog::onStepBackward()
{
    if (_playing) {
        _playing = false;
        _playPauseBtn->setText(tr("Play"));
        _previewTimer.stop();
    }
    if (_tabs->currentIndex() == 0) {
        const int row = _tileAnimList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.tileAnimations.size()) {
            const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
            if (!animation.frames.empty()) {
                const int current_frame = ResolveActiveFrameIndex(animation, _previewTick);
                const int previous_frame = (current_frame <= 0) ? (static_cast<int>(animation.frames.size()) - 1) : (current_frame - 1);
                _previewTick = ComputeFrameStartTick(animation, previous_frame);
                _framesList->setCurrentRow(previous_frame);
            }
        }
    } else {
        const int row = _cycleList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.charCycles.size()) {
            const uint64_t interval = std::max<uint16_t>(1U, _animSet.charCycles[static_cast<size_t>(row)].intervalFrames);
            const uint64_t loop_ticks = interval * static_cast<uint64_t>(CycleStepsPerLoop(_animSet.charCycles[static_cast<size_t>(row)]));
            _previewTick = (_previewTick + loop_ticks - interval) % loop_ticks;
        }
    }
    updatePreviewPixmap();
}

void AnimationEditorDialog::onStepForward()
{
    if (_playing) {
        _playing = false;
        _playPauseBtn->setText(tr("Play"));
        _previewTimer.stop();
    }
    if (_tabs->currentIndex() == 0) {
        const int row = _tileAnimList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.tileAnimations.size()) {
            const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
            if (!animation.frames.empty()) {
                const int current_frame = ResolveActiveFrameIndex(animation, _previewTick);
                const int next_frame = (current_frame + 1) % static_cast<int>(animation.frames.size());
                _previewTick = ComputeFrameStartTick(animation, next_frame);
                _framesList->setCurrentRow(next_frame);
            }
        }
    } else {
        const int row = _cycleList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.charCycles.size()) {
            const uint64_t interval = std::max<uint16_t>(1U, _animSet.charCycles[static_cast<size_t>(row)].intervalFrames);
            _previewTick += interval;
        }
    }
    updatePreviewPixmap();
}

void AnimationEditorDialog::onSpeedChanged(int index)
{
    Q_UNUSED(index)
    restartPreviewTimer();
}

void AnimationEditorDialog::onTileAnimSelected(int row)
{
    Q_UNUSED(row)
    if (_updatingUi) {
        return;
    }
    _pendingTilePickerClick = { };
    _lastPlayingFrameIndex = -1;
    syncTileAnimEditors();
    ensureActiveTileVisible();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onAddTileAnim()
{
    _pendingTilePickerClick = { };
    if (_animSet.tileAnimations.size() >= vchar64::AnimationSet::kMaxTileAnimations) {
        return;
    }
    vchar64::TileAnimation animation;
    animation.bankIndex = (_state != nullptr) ? _state->activeBankIndex() : 0;
    animation.name = tr("Anim %1").arg(static_cast<int>(_animSet.tileAnimations.size()) + 1);
    animation.sourceTile = 0U;
    animation.frames.push_back(vchar64::TileAnimationFrame { 0U, 8U });
    if (_state != nullptr && _state->maxTilesForBank(animation.bankIndex) > 1) {
        animation.frames.push_back(vchar64::TileAnimationFrame { 1U, 8U });
    }
    _animSet.tileAnimations.push_back(std::move(animation));
    refreshTileAnimList(static_cast<int>(_animSet.tileAnimations.size()) - 1);
    updateTabTitles();
}

void AnimationEditorDialog::onDuplicateTileAnim()
{
    _pendingTilePickerClick = { };
    const int row = _tileAnimList->currentRow();
    if (row < 0
        || static_cast<size_t>(row) >= _animSet.tileAnimations.size()
        || _animSet.tileAnimations.size() >= vchar64::AnimationSet::kMaxTileAnimations) {
        return;
    }
    vchar64::TileAnimation copy = _animSet.tileAnimations[static_cast<size_t>(row)];
    copy.name = copy.name.isEmpty() ? tr("Copy") : tr("%1 Copy").arg(copy.name);
    _animSet.tileAnimations.push_back(std::move(copy));
    refreshTileAnimList(static_cast<int>(_animSet.tileAnimations.size()) - 1);
    updateTabTitles();
}

void AnimationEditorDialog::onRemoveTileAnim()
{
    _pendingTilePickerClick = { };
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    _animSet.tileAnimations.erase(_animSet.tileAnimations.begin() + static_cast<std::ptrdiff_t>(row));
    const int next_row = std::min(row, static_cast<int>(_animSet.tileAnimations.size()) - 1);
    refreshTileAnimList(next_row);
    updateTabTitles();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onTileAnimNameEdited(const QString& text)
{
    if (_updatingUi) {
        return;
    }
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
    animation.name = text;
    if (QListWidgetItem* const item = _tileAnimList->item(row)) {
        const uint64_t loop_frames = ComputeTileAnimLoopFrames(animation);
        const QString display_name = animation.name.trimmed();
        item->setText(tr("#%1 %2 (%3)")
                .arg(animation.sourceTile)
                .arg(display_name.isEmpty() ? tr("<unnamed>") : display_name, FormatFramesDuration(loop_frames, _animSet.videoStandard)));
    }
}

void AnimationEditorDialog::onTileAnimNameFinished()
{
    if (_updatingUi) {
        return;
    }
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
    animation.name = _tileAnimNameEdit->text().trimmed();
    if (_tileAnimNameEdit->text() != animation.name) {
        const QSignalBlocker blocker(_tileAnimNameEdit);
        _tileAnimNameEdit->setText(animation.name);
    }
    if (QListWidgetItem* const item = _tileAnimList->item(row)) {
        const uint64_t loop_frames = ComputeTileAnimLoopFrames(animation);
        item->setText(tr("#%1 %2 (%3)")
                .arg(animation.sourceTile)
                .arg(animation.name.isEmpty() ? tr("<unnamed>") : animation.name, FormatFramesDuration(loop_frames, _animSet.videoStandard)));
    }
}

void AnimationEditorDialog::onTileAnimFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
    animation.name = _tileAnimNameEdit->text().trimmed();
    animation.sourceTile = static_cast<uint16_t>(_tileAnimSourceSpin->value());
    animation.pingPong = _tileAnimPingPongCheck->isChecked();
    if (QListWidgetItem* const item = _tileAnimList->item(row)) {
        const uint64_t loop_frames = ComputeTileAnimLoopFrames(animation);
        item->setIcon(QIcon(RenderTileThumbnail(_state, static_cast<int>(animation.sourceTile), kListTileIconPx, animation.bankIndex)));
        item->setText(tr("#%1 %2 (%3)")
                .arg(animation.sourceTile)
                .arg(animation.name.isEmpty() ? tr("<unnamed>") : animation.name, FormatFramesDuration(loop_frames, _animSet.videoStandard)));
    }
    syncTileAnimEditors();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onAddFrame()
{
    _pendingTilePickerClick = { };
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
    const int bank_max_tile = maxTileIndexForBank(animation.bankIndex);
    const uint16_t next_tile = animation.frames.empty()
        ? animation.sourceTile
        : static_cast<uint16_t>(std::min(
              static_cast<int>(animation.frames.back().tileIndex) + 1,
              bank_max_tile));
    appendFrameWithTile(next_tile);
}

void AnimationEditorDialog::onDuplicateFrame()
{
    _pendingTilePickerClick = { };
    const int anim_row = _tileAnimList->currentRow();
    const int frame_row = _framesList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    if (frame_row < 0
        || static_cast<size_t>(frame_row) >= animation.frames.size()
        || animation.frames.size() >= vchar64::AnimationSet::kMaxFramesPerAnim) {
        return;
    }
    const vchar64::TileAnimationFrame copy = animation.frames[static_cast<size_t>(frame_row)];
    animation.frames.insert(animation.frames.begin() + static_cast<std::ptrdiff_t>(frame_row + 1), copy);
    refreshFramesList(frame_row + 1);
    updateTileAnimLoopSummary(anim_row);
    updateTilePickerHighlights();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onRemoveFrame()
{
    _pendingTilePickerClick = { };
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    const int frame_row = _framesList->currentRow();
    if (frame_row < 0 || static_cast<size_t>(frame_row) >= animation.frames.size()) {
        return;
    }
    animation.frames.erase(animation.frames.begin() + static_cast<std::ptrdiff_t>(frame_row));
    const int next_row = std::min(frame_row, static_cast<int>(animation.frames.size()) - 1);
    refreshFramesList(next_row);
    updateTileAnimLoopSummary(anim_row);
    updateTilePickerHighlights();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onMoveFrameLeft()
{
    _pendingTilePickerClick = { };
    const int anim_row = _tileAnimList->currentRow();
    const int frame_row = _framesList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size() || frame_row <= 0) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    if (static_cast<size_t>(frame_row) >= animation.frames.size()) {
        return;
    }
    std::swap(animation.frames[static_cast<size_t>(frame_row - 1)], animation.frames[static_cast<size_t>(frame_row)]);
    refreshFramesList(frame_row - 1);
    updateTileAnimLoopSummary(anim_row);
    updatePreviewPixmap();
}

void AnimationEditorDialog::onMoveFrameRight()
{
    _pendingTilePickerClick = { };
    const int anim_row = _tileAnimList->currentRow();
    const int frame_row = _framesList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size() || frame_row < 0) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    if (static_cast<size_t>(frame_row + 1) >= animation.frames.size()) {
        return;
    }
    std::swap(animation.frames[static_cast<size_t>(frame_row)], animation.frames[static_cast<size_t>(frame_row + 1)]);
    refreshFramesList(frame_row + 1);
    updateTileAnimLoopSummary(anim_row);
    updatePreviewPixmap();
}

void AnimationEditorDialog::onApplyDurationToAllFrames()
{
    _pendingTilePickerClick = { };
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    const uint16_t duration = static_cast<uint16_t>(_frameDurationSpin->value());
    for (vchar64::TileAnimationFrame& frame : animation.frames) {
        frame.durationFrames = duration;
    }
    refreshFramesList(_framesList->currentRow());
    updateTileAnimLoopSummary(anim_row);
    updateTilePickerHighlights();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onFrameSelected(int row)
{
    Q_UNUSED(row)
    if (_updatingUi) {
        return;
    }
    _pendingTilePickerClick = { };
    syncFrameEditors();
}

void AnimationEditorDialog::onFrameFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    _pendingTilePickerClick = { };
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    const int frame_row = _framesList->currentRow();
    if (frame_row < 0 || static_cast<size_t>(frame_row) >= animation.frames.size()) {
        return;
    }
    vchar64::TileAnimationFrame& frame = animation.frames[static_cast<size_t>(frame_row)];
    frame.tileIndex = static_cast<uint16_t>(_frameTileSpin->value());
    frame.durationFrames = static_cast<uint16_t>(_frameDurationSpin->value());
    if (QListWidgetItem* const item = _framesList->item(frame_row)) {
        const bool is_playing = (frame_row == _lastPlayingFrameIndex);
        item->setIcon(BuildFilmstripFrameIcon(_state, static_cast<int>(frame.tileIndex), kFilmstripIconPx, is_playing, animation.bankIndex));
        item->setText(tr("#%1 (%2f)").arg(frame.tileIndex).arg(frame.durationFrames));
        item->setToolTip(tr("Frame %1: Tile #%2 — %3 frames")
                .arg(frame_row)
                .arg(frame.tileIndex)
                .arg(frame.durationFrames));
    }
    updateTileAnimLoopSummary(anim_row);
    updateTilePickerHighlights();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onCycleSelected(int row)
{
    Q_UNUSED(row)
    if (_updatingUi) {
        return;
    }
    syncCycleEditors();
    ensureActiveCharVisible();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onAddCycle()
{
    addCycleForChar(0U, ResolveAnimationBankIndex(_state, -1));
}

void AnimationEditorDialog::onDuplicateCycle()
{
    const int row = _cycleList->currentRow();
    if (row < 0
        || static_cast<size_t>(row) >= _animSet.charCycles.size()
        || _animSet.charCycles.size() >= vchar64::AnimationSet::kMaxCharCycles) {
        return;
    }
    vchar64::CharCycleAnimation copy = _animSet.charCycles[static_cast<size_t>(row)];
    copy.name = copy.name.isEmpty() ? tr("Copy") : tr("%1 Copy").arg(copy.name);
    if (_state != nullptr) {
        const int cycle_bank = ResolveAnimationBankIndex(_state, copy.bankIndex);
        if (static_cast<int>(copy.charIndex) + 1 < _state->activeCharCountForBank(cycle_bank)) {
            copy.charIndex = static_cast<uint16_t>(copy.charIndex + 1U);
        }
    }
    _animSet.charCycles.push_back(std::move(copy));
    refreshCycleList(static_cast<int>(_animSet.charCycles.size()) - 1);
    updateTabTitles();
}

void AnimationEditorDialog::onRemoveCycle()
{
    const int row = _cycleList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.charCycles.size()) {
        return;
    }
    _animSet.charCycles.erase(_animSet.charCycles.begin() + static_cast<std::ptrdiff_t>(row));
    const int next_row = std::min(row, static_cast<int>(_animSet.charCycles.size()) - 1);
    refreshCycleList(next_row);
    updateTabTitles();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onCycleNameEdited(const QString& text)
{
    if (_updatingUi) {
        return;
    }
    const int row = _cycleList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.charCycles.size()) {
        return;
    }
    vchar64::CharCycleAnimation& cycle = _animSet.charCycles[static_cast<size_t>(row)];
    cycle.name = text;
    if (QListWidgetItem* const item = _cycleList->item(row)) {
        const QString display_name = cycle.name.trimmed();
        item->setText(tr("#%1 %2 %3 (%4f)")
                .arg(cycle.charIndex)
                .arg(DirectionArrow(cycle.direction), display_name.isEmpty() ? tr("<unnamed>") : display_name)
                .arg(cycle.intervalFrames));
    }
}

void AnimationEditorDialog::onCycleNameFinished()
{
    if (_updatingUi) {
        return;
    }
    const int row = _cycleList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.charCycles.size()) {
        return;
    }
    vchar64::CharCycleAnimation& cycle = _animSet.charCycles[static_cast<size_t>(row)];
    cycle.name = _cycleNameEdit->text().trimmed();
    if (_cycleNameEdit->text() != cycle.name) {
        const QSignalBlocker blocker(_cycleNameEdit);
        _cycleNameEdit->setText(cycle.name);
    }
    if (QListWidgetItem* const item = _cycleList->item(row)) {
        item->setText(tr("#%1 %2 %3 (%4f)")
                .arg(cycle.charIndex)
                .arg(DirectionArrow(cycle.direction), cycle.name.isEmpty() ? tr("<unnamed>") : cycle.name)
                .arg(cycle.intervalFrames));
    }
}

void AnimationEditorDialog::onCycleFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _cycleList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.charCycles.size()) {
        return;
    }
    vchar64::CharCycleAnimation& cycle = _animSet.charCycles[static_cast<size_t>(row)];
    cycle.name = _cycleNameEdit->text().trimmed();
    cycle.charIndex = static_cast<uint16_t>(_cycleCharSpin->value());
    const int checked_dir = _cycleDirGroup->checkedId();
    if (checked_dir >= 0 && checked_dir <= 3) {
        cycle.direction = static_cast<vchar64::CycleDirection>(checked_dir);
    }
    cycle.intervalFrames = static_cast<uint16_t>(_cycleIntervalSpin->value());
    cycle.multicolor = _cycleMcCheck->isChecked();
    if (QListWidgetItem* const item = _cycleList->item(row)) {
        item->setIcon(QIcon(RenderCharThumbnail(_state, static_cast<int>(cycle.charIndex), kListCharIconPx, cycle.bankIndex)));
        item->setText(tr("#%1 %2 %3 (%4f)")
                .arg(cycle.charIndex)
                .arg(DirectionArrow(cycle.direction), cycle.name.isEmpty() ? tr("<unnamed>") : cycle.name)
                .arg(cycle.intervalFrames));
    }
    syncCycleEditors();
    updatePreviewPixmap();
}

void AnimationEditorDialog::onCycleDirectionClicked(int dir_id)
{
    Q_UNUSED(dir_id)
    onCycleFieldEdited();
}

int AnimationEditorDialog::activeFrameIntervalMs() const noexcept
{
    const double base_ms = (_animSet.videoStandard == vchar64::VideoStandard::kNtsc60Hz) ? (1000.0 / 60.0) : 20.0;
    const double speed = (_speedCombo != nullptr && _speedCombo->currentData().isValid())
        ? _speedCombo->currentData().toDouble()
        : 1.0;
    return std::max(5, static_cast<int>(base_ms / std::max(0.25, speed) + 0.5));
}

int AnimationEditorDialog::maxTileIndexForBank(int bank_index) const noexcept
{
    if (_state == nullptr) {
        return 255;
    }
    const int resolved_bank = ResolveAnimationBankIndex(_state, bank_index);
    return std::max(0, _state->maxTilesForBank(resolved_bank) - 1);
}

void AnimationEditorDialog::restartPreviewTimer()
{
    if (_playing) {
        _previewTimer.start(activeFrameIntervalMs());
    } else {
        _previewTimer.stop();
    }
}

void AnimationEditorDialog::updateTabTitles()
{
    _tabs->setTabText(0, tr("Tile Animations (%1)").arg(_animSet.tileAnimations.size()));
    _tabs->setTabText(1, tr("Charset Pixel Cycles (%1)").arg(_animSet.charCycles.size()));
}

void AnimationEditorDialog::refreshTileAnimList(int select_row)
{
    const int target = (select_row >= 0) ? select_row : _tileAnimList->currentRow();
    _updatingUi = true;
    _tileAnimList->clear();
    for (const vchar64::TileAnimation& animation : _animSet.tileAnimations) {
        const uint64_t loop_frames = ComputeTileAnimLoopFrames(animation);
        QListWidgetItem* const item = new QListWidgetItem(
            QIcon(RenderTileThumbnail(_state, static_cast<int>(animation.sourceTile), kListTileIconPx, animation.bankIndex)),
            tr("#%1 %2 (%3)")
                .arg(animation.sourceTile)
                .arg(animation.name.isEmpty() ? tr("<unnamed>") : animation.name, FormatFramesDuration(loop_frames, _animSet.videoStandard)));
        _tileAnimList->addItem(item);
    }
    _updatingUi = false;
    if (!_animSet.tileAnimations.empty()) {
        const int clamped = std::clamp(target, 0, static_cast<int>(_animSet.tileAnimations.size()) - 1);
        _tileAnimList->setCurrentRow(clamped);
    } else {
        syncTileAnimEditors();
    }
}

void AnimationEditorDialog::syncTileAnimEditors()
{
    _updatingUi = true;
    const int row = _tileAnimList->currentRow();
    const bool is_valid = (row >= 0 && static_cast<size_t>(row) < _animSet.tileAnimations.size());
    _dupTileAnimBtn->setEnabled(is_valid);
    _removeTileAnimBtn->setEnabled(is_valid);
    _tileAnimNameEdit->setEnabled(is_valid);
    _tileAnimSourceSpin->setEnabled(is_valid);
    _tileAnimPingPongCheck->setEnabled(is_valid);
    _framesList->setEnabled(is_valid);
    _addFrameBtn->setEnabled(is_valid);

    if (is_valid) {
        const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
        const int anim_bank = ResolveAnimationBankIndex(_state, animation.bankIndex);
        const int bank_max_tile = maxTileIndexForBank(anim_bank);
        // Set bank-specific spinbox bounds BEFORE assigning values so opening the
        // dialog on a smaller active bank never clamps another bank's tile indices.
        _tileAnimSourceSpin->setRange(0, bank_max_tile);
        _frameTileSpin->setRange(0, bank_max_tile);
        if (_tilePicker != nullptr) {
            _tilePicker->setBankIndex(anim_bank);
        }
        if (_tileAnimNameEdit->text() != animation.name) {
            const int cursor_pos = _tileAnimNameEdit->cursorPosition();
            _tileAnimNameEdit->setText(animation.name);
            _tileAnimNameEdit->setCursorPosition(std::min(cursor_pos, static_cast<int>(animation.name.size())));
        }
        _tileAnimSourceSpin->setValue(static_cast<int>(animation.sourceTile));
        _tileAnimPingPongCheck->setChecked(animation.pingPong);
        _tileAnimSourceIcon->setPixmap(RenderTileThumbnail(_state, static_cast<int>(animation.sourceTile), 20, anim_bank));
        const QString tile_name = (_state != nullptr)
            ? _state->getTileNameInBank(anim_bank, static_cast<int>(animation.sourceTile))
            : QString();
        _tileAnimSourceNameLabel->setText(
            tile_name.isEmpty()
                ? FormatHexIndex(static_cast<int>(animation.sourceTile))
                : QStringLiteral("%1 · %2").arg(FormatHexIndex(static_cast<int>(animation.sourceTile)), tile_name));
        const uint64_t loop_frames = ComputeTileAnimLoopFrames(animation);
        _tileAnimLoopLabel->setText(
            loop_frames > 0ULL ? FormatFramesDuration(loop_frames, _animSet.videoStandard) : tr("Empty"));
    } else {
        const int default_bank = ResolveAnimationBankIndex(_state, -1);
        const int default_max_tile = maxTileIndexForBank(default_bank);
        _tileAnimSourceSpin->setRange(0, default_max_tile);
        _frameTileSpin->setRange(0, default_max_tile);
        if (_tilePicker != nullptr) {
            _tilePicker->setBankIndex(default_bank);
        }
        _tileAnimNameEdit->clear();
        _tileAnimSourceSpin->setValue(0);
        _tileAnimPingPongCheck->setChecked(false);
        _tileAnimSourceIcon->clear();
        _tileAnimSourceNameLabel->clear();
        _tileAnimLoopLabel->clear();
    }
    _updatingUi = false;
    refreshFramesList(_framesList->currentRow());
}

void AnimationEditorDialog::refreshFramesList(int select_row)
{
    const int target = (select_row >= 0) ? select_row : _framesList->currentRow();
    _updatingUi = true;
    _framesList->clear();
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row >= 0 && static_cast<size_t>(anim_row) < _animSet.tileAnimations.size()) {
        const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
        const int playing_frame_index = ResolveActiveFrameIndex(animation, _previewTick);
        _lastPlayingFrameIndex = playing_frame_index;
        for (size_t frame_index = 0U; frame_index < animation.frames.size(); ++frame_index) {
            const vchar64::TileAnimationFrame& frame = animation.frames[frame_index];
            QListWidgetItem* const item = new QListWidgetItem(
                BuildFilmstripFrameIcon(_state, static_cast<int>(frame.tileIndex), kFilmstripIconPx, static_cast<int>(frame_index) == playing_frame_index, animation.bankIndex),
                tr("#%1 (%2f)").arg(frame.tileIndex).arg(frame.durationFrames));
            item->setToolTip(tr("Frame %1: Tile #%2 — %3 frames")
                    .arg(static_cast<int>(frame_index))
                    .arg(frame.tileIndex)
                    .arg(frame.durationFrames));
            _framesList->addItem(item);
        }
        if (!animation.frames.empty()) {
            const int clamped = std::clamp(target, 0, static_cast<int>(animation.frames.size()) - 1);
            _framesList->setCurrentRow(clamped);
        }
    }
    _updatingUi = false;
    syncFrameEditors();
}

void AnimationEditorDialog::syncFrameEditors()
{
    _updatingUi = true;
    const int anim_row = _tileAnimList->currentRow();
    const int frame_row = _framesList->currentRow();
    const bool has_anim = (anim_row >= 0 && static_cast<size_t>(anim_row) < _animSet.tileAnimations.size());
    const size_t frame_count = has_anim ? _animSet.tileAnimations[static_cast<size_t>(anim_row)].frames.size() : 0U;
    const bool is_valid = has_anim && frame_row >= 0 && static_cast<size_t>(frame_row) < frame_count;

    _frameTileSpin->setEnabled(is_valid);
    _frameDurationSpin->setEnabled(is_valid);
    _applyDurationAllBtn->setEnabled(has_anim && frame_count > 1U);
    _dupFrameBtn->setEnabled(is_valid);
    _removeFrameBtn->setEnabled(is_valid);
    _moveFrameLeftBtn->setEnabled(is_valid && frame_row > 0);
    _moveFrameRightBtn->setEnabled(is_valid && static_cast<size_t>(frame_row + 1) < frame_count);

    if (is_valid) {
        const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
        _frameTileSpin->setRange(0, maxTileIndexForBank(animation.bankIndex));
        const vchar64::TileAnimationFrame& frame = animation.frames[static_cast<size_t>(frame_row)];
        _frameTileSpin->setValue(static_cast<int>(frame.tileIndex));
        _frameDurationSpin->setValue(static_cast<int>(frame.durationFrames));
    }
    _updatingUi = false;
    updateTilePickerHighlights();
}

void AnimationEditorDialog::refreshCycleList(int select_row)
{
    const int target = (select_row >= 0) ? select_row : _cycleList->currentRow();
    _updatingUi = true;
    _cycleList->clear();
    for (const vchar64::CharCycleAnimation& cycle : _animSet.charCycles) {
        QListWidgetItem* const item = new QListWidgetItem(
            QIcon(RenderCharThumbnail(_state, static_cast<int>(cycle.charIndex), kListCharIconPx, cycle.bankIndex)),
            tr("#%1 %2 %3 (%4f)")
                .arg(cycle.charIndex)
                .arg(DirectionArrow(cycle.direction), cycle.name.isEmpty() ? tr("<unnamed>") : cycle.name)
                .arg(cycle.intervalFrames));
        _cycleList->addItem(item);
    }
    _updatingUi = false;
    if (!_animSet.charCycles.empty()) {
        const int clamped = std::clamp(target, 0, static_cast<int>(_animSet.charCycles.size()) - 1);
        _cycleList->setCurrentRow(clamped);
    } else {
        syncCycleEditors();
    }
}

void AnimationEditorDialog::syncCycleEditors()
{
    _updatingUi = true;
    const int row = _cycleList->currentRow();
    const bool is_valid = (row >= 0 && static_cast<size_t>(row) < _animSet.charCycles.size());
    _dupCycleBtn->setEnabled(is_valid);
    _removeCycleBtn->setEnabled(is_valid);
    _cycleNameEdit->setEnabled(is_valid);
    _cycleCharSpin->setEnabled(is_valid);
    _cycleIntervalSpin->setEnabled(is_valid);
    for (int direction_index = 0; direction_index < 4; ++direction_index) {
        _cycleDirButtons[direction_index]->setEnabled(is_valid);
    }

    if (is_valid) {
        const vchar64::CharCycleAnimation& cycle = _animSet.charCycles[static_cast<size_t>(row)];
        const int cycle_bank = ResolveAnimationBankIndex(_state, cycle.bankIndex);
        const int bank_max_char = (_state != nullptr)
            ? std::max(0, _state->activeCharCountForBank(cycle_bank) - 1)
            : 255;
        _cycleCharSpin->setRange(0, bank_max_char);
        if (_charPicker != nullptr) {
            _charPicker->setBankIndex(cycle_bank);
        }
        if (_cycleNameEdit->text() != cycle.name) {
            const int cursor_pos = _cycleNameEdit->cursorPosition();
            _cycleNameEdit->setText(cycle.name);
            _cycleNameEdit->setCursorPosition(std::min(cursor_pos, static_cast<int>(cycle.name.size())));
        }
        _cycleCharSpin->setValue(static_cast<int>(cycle.charIndex));
        _cycleCharHexLabel->setText(QStringLiteral("(%1)").arg(FormatHexIndex(static_cast<int>(cycle.charIndex))));
        _cycleCharIcon->setPixmap(RenderCharThumbnail(_state, static_cast<int>(cycle.charIndex), 20, cycle_bank));
        const int direction_index = std::clamp(static_cast<int>(cycle.direction), 0, 3);
        _cycleDirButtons[direction_index]->setChecked(true);
        _cycleIntervalSpin->setValue(static_cast<int>(cycle.intervalFrames));
        _cycleMcCheck->setChecked(cycle.multicolor);

        const bool horizontal = (cycle.direction == vchar64::CycleDirection::kLeft
            || cycle.direction == vchar64::CycleDirection::kRight);
        _cycleMcCheck->setEnabled(horizontal);
        _cycleMcCheck->setToolTip(horizontal
                ? tr("Rotate 2 bits per step to preserve C64 Multicolor pixel pairs")
                : tr("Only applies to Left / Right horizontal shifts"));

        const int steps = CycleStepsPerLoop(cycle);
        const double ms_per_frame = (_animSet.videoStandard == vchar64::VideoStandard::kNtsc60Hz) ? (1000.0 / 60.0) : 20.0;
        const int step_ms = static_cast<int>(static_cast<double>(cycle.intervalFrames) * ms_per_frame + 0.5);
        const int loop_ms = static_cast<int>(
            static_cast<double>(cycle.intervalFrames) * static_cast<double>(steps) * ms_per_frame + 0.5);
        _cycleTimingLabel->setText(tr("%1 ms/step · %2 ms/loop (%3 steps)").arg(step_ms).arg(loop_ms).arg(steps));
    } else {
        const int default_bank = ResolveAnimationBankIndex(_state, -1);
        const int default_max_char = (_state != nullptr)
            ? std::max(0, _state->activeCharCountForBank(default_bank) - 1)
            : 255;
        _cycleCharSpin->setRange(0, default_max_char);
        if (_charPicker != nullptr) {
            _charPicker->setBankIndex(default_bank);
        }
        _cycleNameEdit->clear();
        _cycleCharSpin->setValue(0);
        _cycleCharHexLabel->clear();
        _cycleCharIcon->clear();
        _cycleDirButtons[1]->setChecked(true);
        _cycleIntervalSpin->setValue(4);
        _cycleMcCheck->setChecked(false);
        _cycleMcCheck->setEnabled(false);
        _cycleTimingLabel->clear();
    }
    _updatingUi = false;
    updateCharPickerHighlights();
}

void AnimationEditorDialog::updateTilePickerHighlights()
{
    if (_tilePicker == nullptr) {
        return;
    }
    int source_tile = -1;
    int selected_frame_tile = -1;
    std::set<int> used_tiles;
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row >= 0 && static_cast<size_t>(anim_row) < _animSet.tileAnimations.size()) {
        const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
        source_tile = static_cast<int>(animation.sourceTile);
        for (const vchar64::TileAnimationFrame& frame : animation.frames) {
            used_tiles.insert(static_cast<int>(frame.tileIndex));
        }
        const int frame_row = _framesList->currentRow();
        if (frame_row >= 0 && static_cast<size_t>(frame_row) < animation.frames.size()) {
            selected_frame_tile = static_cast<int>(animation.frames[static_cast<size_t>(frame_row)].tileIndex);
        }
    }
    _tilePicker->setHighlights(source_tile, selected_frame_tile, used_tiles);
}

void AnimationEditorDialog::updateCharPickerHighlights()
{
    if (_charPicker == nullptr) {
        return;
    }
    const int displayed_bank = _charPicker->bankIndex();
    int selected_char = -1;
    std::set<int> cycling_chars;
    for (const vchar64::CharCycleAnimation& cycle : _animSet.charCycles) {
        if (ResolveAnimationBankIndex(_state, cycle.bankIndex) == displayed_bank) {
            cycling_chars.insert(static_cast<int>(cycle.charIndex));
        }
    }
    const int row = _cycleList->currentRow();
    if (row >= 0 && static_cast<size_t>(row) < _animSet.charCycles.size()) {
        selected_char = static_cast<int>(_animSet.charCycles[static_cast<size_t>(row)].charIndex);
    }
    _charPicker->setHighlights(selected_char, cycling_chars);
}

void AnimationEditorDialog::ensureActiveTileVisible()
{
    if (_tilePickerScroll == nullptr || _tilePicker == nullptr) {
        return;
    }
    const int row = _tileAnimList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.tileAnimations.size()) {
        return;
    }
    const QPoint center = _tilePicker->cellCenter(static_cast<int>(_animSet.tileAnimations[static_cast<size_t>(row)].sourceTile));
    _tilePickerScroll->ensureVisible(center.x(), center.y(), 24, 48);
}

void AnimationEditorDialog::ensureActiveCharVisible()
{
    if (_charPickerScroll == nullptr || _charPicker == nullptr) {
        return;
    }
    const int row = _cycleList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _animSet.charCycles.size()) {
        return;
    }
    const QPoint center = _charPicker->cellCenter(static_cast<int>(_animSet.charCycles[static_cast<size_t>(row)].charIndex));
    _charPickerScroll->ensureVisible(center.x(), center.y(), 24, 48);
}

void AnimationEditorDialog::updateTileAnimLoopSummary(int anim_row)
{
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    const uint64_t loop_frames = ComputeTileAnimLoopFrames(animation);
    const QString duration_text = FormatFramesDuration(loop_frames, _animSet.videoStandard);
    _tileAnimLoopLabel->setText(loop_frames > 0ULL ? duration_text : tr("Empty"));
    if (QListWidgetItem* const item = _tileAnimList->item(anim_row)) {
        const QString display_name = animation.name.trimmed();
        item->setText(tr("#%1 %2 (%3)")
                .arg(animation.sourceTile)
                .arg(display_name.isEmpty() ? tr("<unnamed>") : display_name, duration_text));
    }
}

void AnimationEditorDialog::updatePreviewPixmap()
{
    if (_state == nullptr || _previewLabel == nullptr) {
        return;
    }

    QImage preview_image;
    if (_tabs->currentIndex() == 0) {
        const int row = _tileAnimList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.tileAnimations.size()) {
            const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(row)];
            const uint16_t resolved_tile = vchar64::ResolveTileAnimation(animation, _previewTick);
            const int active_frame = ResolveActiveFrameIndex(animation, _previewTick);

            // Update only the two changed filmstrip icons when the playing frame advances.
            if (active_frame != _lastPlayingFrameIndex) {
                const int previous_playing_index = _lastPlayingFrameIndex;
                _lastPlayingFrameIndex = active_frame;
                if (previous_playing_index >= 0 && static_cast<size_t>(previous_playing_index) < animation.frames.size()) {
                    if (QListWidgetItem* const old_item = _framesList->item(previous_playing_index)) {
                        old_item->setIcon(BuildFilmstripFrameIcon(
                            _state,
                            static_cast<int>(animation.frames[static_cast<size_t>(previous_playing_index)].tileIndex),
                            kFilmstripIconPx,
                            false,
                            animation.bankIndex));
                    }
                }
                if (active_frame >= 0 && static_cast<size_t>(active_frame) < animation.frames.size()) {
                    if (QListWidgetItem* const new_item = _framesList->item(active_frame)) {
                        new_item->setIcon(BuildFilmstripFrameIcon(
                            _state,
                            static_cast<int>(animation.frames[static_cast<size_t>(active_frame)].tileIndex),
                            kFilmstripIconPx,
                            true,
                            animation.bankIndex));
                    }
                }
            }

            const QString anim_name = animation.name.isEmpty() ? tr("Tile #%1").arg(animation.sourceTile) : animation.name;
            _previewTitleLabel->setText(
                tr("%1 · Frame %2/%3 (Tile #%4)")
                    .arg(anim_name)
                    .arg(active_frame >= 0 ? active_frame + 1 : 0)
                    .arg(static_cast<int>(animation.frames.size()))
                    .arg(resolved_tile));
            const uint64_t loop_frames = ComputeTileAnimLoopFrames(animation);
            _previewTimingLabel->setText(
                loop_frames > 0ULL
                    ? tr("Loop: %1%2")
                          .arg(FormatFramesDuration(loop_frames, _animSet.videoStandard))
                          .arg(animation.pingPong ? tr(" (Ping-Pong)") : QString())
                    : tr("No frames"));

            const int anim_bank = ResolveAnimationBankIndex(_state, animation.bankIndex);
            const State::TileProperties tile_properties = _state->tilePropertiesForBank(anim_bank);
            const int tile_width = std::max(1, tile_properties.size.width());
            const int tile_height = std::max(1, tile_properties.size.height());
            preview_image = QImage(tile_width * 8, tile_height * 8, QImage::Format_ARGB32);
            if (!preview_image.isNull()) {
                DocumentImageRenderer::drawTileToImage(
                    *_state,
                    preview_image,
                    0,
                    0,
                    static_cast<int>(resolved_tile),
                    tile_width,
                    tile_height,
                    false,
                    -1,
                    -1,
                    -1,
                    anim_bank);
            }
        } else {
            _previewTitleLabel->setText(tr("No Tile Animation Selected"));
            _previewTimingLabel->setText(tr("Click Add to create a frame sequence"));
        }
    } else {
        const int row = _cycleList->currentRow();
        if (row >= 0 && static_cast<size_t>(row) < _animSet.charCycles.size()) {
            const vchar64::CharCycleAnimation& cycle = _animSet.charCycles[static_cast<size_t>(row)];
            const int cycle_bank = ResolveAnimationBankIndex(_state, cycle.bankIndex);
            const int char_index = static_cast<int>(cycle.charIndex);
            const int physical_char = _state->effectiveCharIndexForBank(cycle_bank, char_index);
            const State::CharsetBuffer& bank_charset = _state->getCharsetBufferForBank(cycle_bank);
            std::array<uint8_t, 8> source_glyph { };
            if (physical_char >= 0) {
                const size_t offset = static_cast<size_t>(physical_char) * 8U;
                if (offset + 8U <= bank_charset.size()) {
                    std::copy_n(bank_charset.data() + offset, 8U, source_glyph.data());
                }
            }
            const std::array<uint8_t, 8> cycled_glyph = vchar64::EvaluateCycledCharGlyph(
                source_glyph.data(),
                cycle,
                _previewTick);
            preview_image = QImage(8, 8, QImage::Format_ARGB32);
            if (!preview_image.isNull()) {
                DocumentImageRenderer::drawCharGlyphToImage(
                    *_state,
                    preview_image,
                    0,
                    0,
                    cycled_glyph.data(),
                    char_index,
                    ResolveOwningTileIndex(_state, char_index, cycle_bank),
                    -1,
                    QPoint(-1, -1),
                    cycle_bank);
            }

            const int steps = CycleStepsPerLoop(cycle);
            const uint64_t interval = std::max<uint16_t>(1U, cycle.intervalFrames);
            const int current_step = static_cast<int>((_previewTick / interval) % static_cast<uint64_t>(steps)) + 1;
            const QString cycle_name = cycle.name.isEmpty() ? tr("Char #%1").arg(char_index) : cycle.name;
            _previewTitleLabel->setText(
                tr("%1 %2 · Step %3/%4 (Char #%5)")
                    .arg(cycle_name, DirectionArrow(cycle.direction))
                    .arg(current_step)
                    .arg(steps)
                    .arg(char_index));
            _previewTimingLabel->setText(
                tr("Loop: %1 (%2 steps)")
                    .arg(FormatFramesDuration(interval * static_cast<uint64_t>(steps), _animSet.videoStandard))
                    .arg(steps));
        } else {
            _previewTitleLabel->setText(tr("No Pixel Cycle Selected"));
            _previewTimingLabel->setText(tr("Click Add Cycle or right-click a glyph"));
        }
    }

    if (preview_image.isNull()) {
        _previewLabel->clear();
        return;
    }
    _previewLabel->setPixmap(QPixmap::fromImage(
        preview_image.scaled(60, 60, Qt::KeepAspectRatio, Qt::FastTransformation)));
}

void AnimationEditorDialog::handleTilePickerSingleClick(int tile_index)
{
    _pendingTilePickerClick = { };
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }

    const vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    if (_frameTileSpin->isEnabled()) {
        const int frame_row = _framesList->currentRow();
        const bool has_valid_frame = (frame_row >= 0 && static_cast<size_t>(frame_row) < animation.frames.size());
        const uint16_t previous_tile = has_valid_frame
            ? animation.frames[static_cast<size_t>(frame_row)].tileIndex
            : 0U;
        _frameTileSpin->setValue(tile_index);
        if (has_valid_frame) {
            _pendingTilePickerClick = PendingTilePickerClick {
                /*valid=*/true,
                anim_row,
                frame_row,
                tile_index,
                previous_tile,
                /*wasAppended=*/false,
            };
        }
        return;
    }

    if (_tileAnimSourceSpin->isEnabled()) {
        const size_t before_count = animation.frames.size();
        appendFrameWithTile(static_cast<uint16_t>(tile_index));
        if (_animSet.tileAnimations[static_cast<size_t>(anim_row)].frames.size() > before_count) {
            _pendingTilePickerClick = PendingTilePickerClick {
                /*valid=*/true,
                anim_row,
                static_cast<int>(_animSet.tileAnimations[static_cast<size_t>(anim_row)].frames.size()) - 1,
                tile_index,
                0U,
                /*wasAppended=*/true,
            };
        }
    }
}

void AnimationEditorDialog::handleTilePickerDoubleClick(int tile_index)
{
    const PendingTilePickerClick pending = _pendingTilePickerClick;
    _pendingTilePickerClick = { };

    const int anim_row = _tileAnimList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }

    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    if (pending.valid && pending.animRow == anim_row && pending.clickedTile == tile_index) {
        if (pending.wasAppended) {
            // The preceding mousePressEvent on an empty animation already appended
            // `tile_index`; do not append a second duplicate frame.
            return;
        }
        if (pending.frameRow >= 0 && static_cast<size_t>(pending.frameRow) < animation.frames.size()) {
            animation.frames[static_cast<size_t>(pending.frameRow)].tileIndex = pending.previousTile;
            if (animation.frames.size() >= vchar64::AnimationSet::kMaxFramesPerAnim) {
                refreshFramesList(pending.frameRow);
                updateTileAnimLoopSummary(anim_row);
                updateTilePickerHighlights();
                updatePreviewPixmap();
                return;
            }
        }
    }

    appendFrameWithTile(static_cast<uint16_t>(tile_index));
}

void AnimationEditorDialog::appendFrameWithTile(uint16_t tile_index)
{
    const int anim_row = _tileAnimList->currentRow();
    if (anim_row < 0 || static_cast<size_t>(anim_row) >= _animSet.tileAnimations.size()) {
        return;
    }
    vchar64::TileAnimation& animation = _animSet.tileAnimations[static_cast<size_t>(anim_row)];
    if (animation.frames.size() >= vchar64::AnimationSet::kMaxFramesPerAnim) {
        return;
    }
    const uint16_t default_duration = animation.frames.empty()
        ? static_cast<uint16_t>(_frameDurationSpin->value())
        : animation.frames.back().durationFrames;
    animation.frames.push_back(vchar64::TileAnimationFrame { tile_index, std::max<uint16_t>(1U, default_duration) });
    refreshFramesList(static_cast<int>(animation.frames.size()) - 1);
    updateTileAnimLoopSummary(anim_row);
    updateTilePickerHighlights();
    updatePreviewPixmap();
}

void AnimationEditorDialog::addCycleForChar(uint16_t char_index, int bank_index)
{
    if (_animSet.charCycles.size() >= vchar64::AnimationSet::kMaxCharCycles) {
        return;
    }
    vchar64::CharCycleAnimation cycle;
    cycle.bankIndex = ResolveAnimationBankIndex(_state, bank_index);
    cycle.name = tr("Cycle %1").arg(static_cast<int>(_animSet.charCycles.size()) + 1);
    cycle.charIndex = char_index;
    cycle.direction = vchar64::CycleDirection::kDown;
    cycle.intervalFrames = 4U;
    const State::CharacterMode cycle_mode = (_state != nullptr)
        ? _state->characterModeForBank(cycle.bankIndex)
        : State::CHARACTER_MODE_HIRES;
    cycle.multicolor = (cycle_mode == State::CHARACTER_MODE_MULTICOLOR)
        || (cycle_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    _animSet.charCycles.push_back(std::move(cycle));
    refreshCycleList(static_cast<int>(_animSet.charCycles.size()) - 1);
    updateTabTitles();
    updatePreviewPixmap();
}
