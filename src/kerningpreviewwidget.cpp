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

#include "kerningpreviewwidget.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <unordered_map>
#include <vector>

#include <QColor>
#include <QHideEvent>
#include <QImage>
#include <QKeyEvent>
#include <QList>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QRect>
#include <QRectF>
#include <QShowEvent>
#include <QSize>
#include <QSizePolicy>
#include <QString>
#include <QTimer>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "core/documentimagerenderer.h"
#include "core/fontkerning.h"
#include "palette.h"
#include "state.h"

namespace {

constexpr int kCharPixelDimension = 8;
constexpr int kMinHorizontalInsetPx = 8;
constexpr int kTrailingHorizontalInsetPx = 8;
constexpr int kOverhangSafetyPadPx = 4;
constexpr qreal kVerticalMarginPx = 6.0;
constexpr qreal kMinAutoFitScale = 0.05;
constexpr qreal kMaxAutoFitScale = 8.0;
constexpr qreal kMinGridStepScreenPx = 4.0;
constexpr int kScrollIntervalMs = 16;
constexpr qreal kScrollStepLogicalPx = 1.0;
constexpr int kMinScrollGapPx = 32;
constexpr int kMaxScrollCopies = 256;
constexpr int kMaxTileIndexValue = 65535;
constexpr int kDefaultWidgetWidth = 420;
constexpr int kDefaultWidgetHeight = 84;
constexpr int kMinWidgetWidth = 240;
constexpr int kMinWidgetHeight = 64;
constexpr qreal kMinSeamHitTolerancePx = 24.0;
constexpr int kMaxNudgeStepPx = 64;
constexpr qsizetype kTileCacheMaxBytes = 16 * 1024 * 1024;

struct TileHorizontalInkBounds {
    bool has_ink = false;
    int min_x = 0;
    int max_x = -1;
};

// Computes leftmost and rightmost visible pixel columns inside tile_index so
// negative TrueType left bearings and italic overhangs do not clip widget edges.
// Treats non-zero ECM banks as full opaque cells and returns has_ink = false
// when the tile has no visible pixels.
[[nodiscard]] TileHorizontalInkBounds FindTileInkHorizontalBounds(
    const State& state,
    int tile_index,
    int tile_width_chars,
    int tile_height_chars) noexcept
{
    const int active_chars = state.activeCharCount();
    const bool is_ecm = state.isExtendedColorMode();
    const bool is_per_char_def = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    const bool default_multicolor = is_per_char_def
        ? false
        : state.shouldBeDisplayedInMulticolor2(tile_index);

    int min_x = tile_width_chars * kCharPixelDimension;
    int max_x = -1;

    for (int sub_y = 0; sub_y < tile_height_chars; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width_chars; ++sub_x) {
            const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);
            if (char_index < 0 || char_index >= active_chars) {
                continue;
            }

            const int base_x = sub_x * kCharPixelDimension;
            if (is_ecm) {
                const unsigned int bank = (static_cast<unsigned int>(char_index) >> 6U) & 0x03U;
                if (bank != 0U) {
                    min_x = std::min(min_x, base_x);
                    max_x = std::max(max_x, base_x + 7);
                    continue;
                }
            }

            const bool sub_is_multicolor = is_per_char_def
                ? state.shouldBeDisplayedInMulticolorForChar(char_index)
                : default_multicolor;

            const int effective_char = state.effectiveCharIndex(char_index);
            const uint8_t* const glyph_bytes = state.getCharAtIndex(effective_char);
            if (glyph_bytes == nullptr) {
                continue;
            }

            uint8_t combined_rows = 0U;
            for (int row = 0; row < 8; ++row) {
                combined_rows = static_cast<uint8_t>(combined_rows | glyph_bytes[row]);
            }
            if (combined_rows == 0U) {
                continue;
            }

            if (sub_is_multicolor) {
                for (int pair_x = 0; pair_x < 4; ++pair_x) {
                    const unsigned int shift = static_cast<unsigned int>(6 - (pair_x * 2));
                    if (((static_cast<unsigned int>(combined_rows) >> shift) & 0x03U) != 0U) {
                        min_x = std::min(min_x, base_x + (pair_x * 2));
                        max_x = std::max(max_x, base_x + (pair_x * 2) + 1);
                    }
                }
            } else {
                for (int local_x = 0; local_x < 8; ++local_x) {
                    const unsigned int shift = static_cast<unsigned int>(7 - local_x);
                    if (((static_cast<unsigned int>(combined_rows) >> shift) & 0x01U) != 0U) {
                        min_x = std::min(min_x, base_x + local_x);
                        max_x = std::max(max_x, base_x + local_x);
                    }
                }
            }
        }
    }

    if (max_x < 0) {
        return TileHorizontalInkBounds { false, 0, -1 };
    }
    return TileHorizontalInkBounds { true, min_x, max_x };
}

// Returns a light or dark hint color that contrasts with background luminance.
[[nodiscard]] QColor ResolveContrastingHintColor(const QColor& background) noexcept
{
    const int luma = ((background.red() * 77) + (background.green() * 150) + (background.blue() * 29)) >> 8;
    return (luma < 128) ? QColor(210, 210, 210, 190) : QColor(40, 40, 40, 190);
}

} // namespace

KerningPreviewWidget::KerningPreviewWidget(QWidget* parent)
    : QWidget(parent)
    , _scrollTimer(new QTimer(this))
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setFocusPolicy(Qt::NoFocus);
    _tileImageCache.setMaxCost(kTileCacheMaxBytes);

    _scrollTimer->setInterval(kScrollIntervalMs);
    connect(_scrollTimer, &QTimer::timeout, this, &KerningPreviewWidget::onScrollTick);
}

KerningPreviewWidget::~KerningPreviewWidget()
{
    if (_scrollTimer != nullptr) {
        _scrollTimer->stop();
    }
}

QString KerningPreviewWidget::clampSampleText(const QString& text, int max_code_points)
{
    if (max_code_points <= 0 || text.isEmpty()) {
        return QString();
    }
    if (text.size() <= max_code_points) {
        return text;
    }

    const QList<uint> code_points = text.toUcs4();
    const qsizetype limit = std::min<qsizetype>(code_points.size(), static_cast<qsizetype>(max_code_points));
    QString clamped;
    clamped.reserve(limit);
    for (qsizetype index = 0; index < limit; ++index) {
        const char32_t scalar = static_cast<char32_t>(code_points[index]);
        clamped.append(QString::fromUcs4(&scalar, 1));
    }
    return clamped;
}

void KerningPreviewWidget::setState(State* state)
{
    if (_stateContentsConnection) {
        disconnect(_stateContentsConnection);
    }
    if (_stateBankConnection) {
        disconnect(_stateBankConnection);
    }
    _tileImageCache.clear();
    _cachedTilePixelSize = QSize();
    _cachedPalette = -1;

    _state = state;
    if (_state.isNull()) {
        _hasSelectedPair = false;
        _selectedLeftTile = -1;
        _selectedRightTile = -1;
        _placements.clear();
        _scrollOffsetPx = 0.0;
        if (_scrollTimer != nullptr && _scrollTimer->isActive()) {
            _scrollTimer->stop();
        }
        update();
        return;
    }

    _stateContentsConnection = connect(_state, &State::contentsChanged, this, [this]() {
        _tileImageCache.clear();
        update();
    });
    _stateBankConnection = connect(_state, &State::activeBankChanged, this, [this](int) {
        _tileImageCache.clear();
        rebuildLayout();
        update();
    });

    rebuildLayout();
    if (_scrolling && isVisible() && _scrollTimer != nullptr && !_scrollTimer->isActive()) {
        _scrollTimer->start();
    }
    updateGeometry();
    update();
}

void KerningPreviewWidget::setKerningTable(const vchar64::FontKerningTable* table)
{
    _kerningOverride = table;
    rebuildLayout();
    update();
}

void KerningPreviewWidget::setSampleText(const QString& text)
{
    const QString clamped = clampSampleText(text, kMaxSampleLength);
    if (_sampleText == clamped) {
        return;
    }

    _sampleText = clamped;
    _scrollOffsetPx = 0.0;
    rebuildLayout();
    update();
}

void KerningPreviewWidget::setInteractive(bool enabled)
{
    if (_interactive == enabled) {
        return;
    }

    _interactive = enabled;
    setFocusPolicy(_interactive ? Qt::StrongFocus : Qt::NoFocus);
    if (!_interactive && hasFocus()) {
        clearFocus();
    }
    update();
}

void KerningPreviewWidget::setAutoFit(bool enabled)
{
    if (_autoFit == enabled) {
        return;
    }

    _autoFit = enabled;
    updateGeometry();
    update();
}

void KerningPreviewWidget::setZoom(int zoom)
{
    const int clamped = std::clamp(zoom, kMinZoom, kMaxZoom);
    if (_zoom == clamped) {
        return;
    }

    _zoom = clamped;
    if (!_autoFit) {
        updateGeometry();
        update();
    }
}

void KerningPreviewWidget::setShowGuides(bool show)
{
    if (_showGuides == show) {
        return;
    }

    _showGuides = show;
    update();
}

void KerningPreviewWidget::setShowCharGrid(bool show)
{
    if (_showCharGrid == show) {
        return;
    }

    _showCharGrid = show;
    update();
}

void KerningPreviewWidget::setScrolling(bool scrolling)
{
    if (_scrolling == scrolling) {
        return;
    }

    _scrolling = scrolling;
    if (_scrolling) {
        if (isVisible() && !_state.isNull() && _scrollTimer != nullptr && !_scrollTimer->isActive()) {
            _scrollTimer->start();
        }
    } else {
        if (_scrollTimer != nullptr) {
            _scrollTimer->stop();
        }
        _scrollOffsetPx = 0.0;
    }
    update();
}

void KerningPreviewWidget::setNudgeStep(int normal_step_px, int shift_step_px)
{
    _nudgeStepNormalPx = std::clamp(normal_step_px, 1, kMaxNudgeStepPx);
    _nudgeStepShiftPx = std::clamp(shift_step_px, _nudgeStepNormalPx, kMaxNudgeStepPx);
}

void KerningPreviewWidget::setSelectedPair(int left_tile, int right_tile)
{
    if (left_tile < 0 || right_tile < 0
        || left_tile > kMaxTileIndexValue || right_tile > kMaxTileIndexValue) {
        clearSelectedPair();
        return;
    }

    if (_hasSelectedPair
        && _selectedLeftTile == left_tile
        && _selectedRightTile == right_tile) {
        return;
    }

    _hasSelectedPair = true;
    _selectedLeftTile = left_tile;
    _selectedRightTile = right_tile;
    update();
}

void KerningPreviewWidget::clearSelectedPair()
{
    if (!_hasSelectedPair) {
        return;
    }

    _hasSelectedPair = false;
    _selectedLeftTile = -1;
    _selectedRightTile = -1;
    update();
}

QSize KerningPreviewWidget::minimumSizeHint() const
{
    return QSize(kMinWidgetWidth, kMinWidgetHeight);
}

QSize KerningPreviewWidget::sizeHint() const
{
    if (!_state.isNull() && !_autoFit) {
        const int scaled_height = (_tileHeightChars * kCharPixelDimension * _zoom) + 24;
        return QSize(kDefaultWidgetWidth, std::clamp(scaled_height, 76, 320));
    }
    return QSize(kDefaultWidgetWidth, kDefaultWidgetHeight);
}

void KerningPreviewWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);

    if (_state.isNull()) {
        painter.fillRect(event->rect(), palette().color(backgroundRole()));
        painter.setPen(QPen(palette().color(QPalette::Mid), 1.0));
        painter.drawRect(rect().adjusted(0, 0, -1, -1));
        return;
    }

    // Rebuild layout if tile dimensions on the bound State changed between paints.
    const State::TileProperties tile_properties = _state->getTileProperties();
    const int current_tile_width = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    const int current_tile_height = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    if (current_tile_width != _tileWidthChars || current_tile_height != _tileHeightChars) {
        _tileImageCache.clear();
        rebuildLayout();
    }

    // Bitmap Hi-Res disables PEN_BACKGROUND and uses PEN_MULTICOLOR2 (Screen RAM
    // low nibble) as the tile background color. Read the first placed tile's color
    // so text remains visible when users customize Bitmap Hi-Res backgrounds.
    const int background_color_index = _state->isBitmapHiResMode()
        ? _state->getColorForPen(
              State::PEN_MULTICOLOR2,
              !_placements.empty() ? static_cast<int>(_placements.front().tileIndex) : _state->getTileIndex())
        : _state->getGlobalColorForPen(State::PEN_BACKGROUND);
    const QColor background_color = Palette::getColor(background_color_index);
    painter.fillRect(event->rect(), background_color);

    if (width() <= 2 || height() <= 2) {
        return;
    }

    if (_placements.empty()) {
        painter.setPen(ResolveContrastingHintColor(background_color));
        const QString hint_text = _sampleText.isEmpty()
            ? tr("Enter sample text to preview kerning")
            : tr("No matching glyphs in sample text");
        painter.drawText(rect().adjusted(8, 4, -8, -4), Qt::AlignCenter, hint_text);
        painter.setPen(QPen(palette().color(QPalette::Mid), 1.0));
        painter.drawRect(rect().adjusted(0, 0, -1, -1));
        return;
    }

    const ViewportLayout layout = computeViewportLayout();
    const QSize scratch_size(layout.tilePixelWidth, layout.tilePixelHeight);
    const int active_palette = Palette::activePalette();
    if (_cachedTilePixelSize != scratch_size || _cachedPalette != active_palette) {
        _tileImageCache.clear();
        _cachedTilePixelSize = scratch_size;
        _cachedPalette = active_palette;
    }

    const qsizetype expected_tile_bytes = static_cast<qsizetype>(scratch_size.width())
        * static_cast<qsizetype>(scratch_size.height()) * 4;
    const bool can_cache_tiles = (expected_tile_bytes > 0)
        && (expected_tile_bytes <= _tileImageCache.maxCost());
    if (!can_cache_tiles) {
        if (_tileScratch.size() != scratch_size
            || _tileScratch.format() != QImage::Format_ARGB32_Premultiplied) {
            _tileScratch = QImage(scratch_size, QImage::Format_ARGB32_Premultiplied);
            if (!_tileScratch.isNull()) {
                _tileScratch.setDevicePixelRatio(1.0);
            }
        }
        if (_tileScratch.isNull()) {
            return;
        }
    }

    const int max_tiles = _state->maxTiles();
    const qreal scaled_tile_width = static_cast<qreal>(layout.tilePixelWidth) * layout.scale;
    const qreal scaled_tile_height = static_cast<qreal>(layout.tilePixelHeight) * layout.scale;
    const qreal copy_step_screen = static_cast<qreal>(layout.loopWidthPx) * layout.scale;
    const qreal widget_width = static_cast<qreal>(width());

    painter.save();
    painter.setClipRect(rect().adjusted(1, 1, -1, -1));

    // Pass 1: Composite transparent tile bitmaps onto the C64 background.
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    for (int copy_index = 0; copy_index < layout.copyCount; ++copy_index) {
        const qreal copy_origin_x = layout.firstCopyOriginX + (static_cast<qreal>(copy_index) * copy_step_screen);
        for (const GlyphPlacement& placement : _placements) {
            const int tile_index = static_cast<int>(placement.tileIndex);
            if (tile_index >= max_tiles) {
                continue;
            }

            const qreal dest_x = copy_origin_x + (static_cast<qreal>(placement.drawX) * layout.scale);
            if ((dest_x + scaled_tile_width) < 0.0 || dest_x > widget_width) {
                continue;
            }

            const QRectF dest_rect(dest_x, layout.originY, scaled_tile_width, scaled_tile_height);
            if (const QImage* const cached = _tileImageCache.object(tile_index)) {
                painter.drawImage(dest_rect, *cached);
                continue;
            }

            if (can_cache_tiles) {
                auto tile_image = std::make_unique<QImage>(scratch_size, QImage::Format_ARGB32_Premultiplied);
                if (!tile_image->isNull()) {
                    tile_image->setDevicePixelRatio(1.0);
                    tile_image->fill(0U);
                    DocumentImageRenderer::drawTileToImage(
                        *_state,
                        *tile_image,
                        0,
                        0,
                        tile_index,
                        layout.tileWidthChars,
                        layout.tileHeightChars,
                        true);
                    painter.drawImage(dest_rect, *tile_image);
                    const qsizetype tile_cost = std::max<qsizetype>(1, tile_image->sizeInBytes());
                    _tileImageCache.insert(tile_index, tile_image.release(), tile_cost);
                    continue;
                }
            }

            // Fallback to the reusable scratch image if an image exceeds cache max cost.
            if (_tileScratch.size() != scratch_size
                || _tileScratch.format() != QImage::Format_ARGB32_Premultiplied) {
                _tileScratch = QImage(scratch_size, QImage::Format_ARGB32_Premultiplied);
                if (!_tileScratch.isNull()) {
                    _tileScratch.setDevicePixelRatio(1.0);
                }
            }
            if (_tileScratch.isNull()) {
                continue;
            }
            _tileScratch.fill(0U);
            DocumentImageRenderer::drawTileToImage(
                *_state,
                _tileScratch,
                0,
                0,
                tile_index,
                layout.tileWidthChars,
                layout.tileHeightChars,
                true);
            painter.drawImage(dest_rect, _tileScratch);
        }
    }

    // Pass 1b: Optional 8x8 pixel character-cell grid aligned to logical (0, 0).
    if (_showCharGrid) {
        const qreal cell_step_screen = static_cast<qreal>(kCharPixelDimension) * layout.scale;
        if (cell_step_screen >= kMinGridStepScreenPx) {
            const QPen grid_pen(QColor(0, 128, 0), 1.0, Qt::DotLine);
            painter.setPen(grid_pen);

            const qreal widget_left = 1.0;
            const qreal widget_right = static_cast<qreal>(width() - 1);
            const qreal widget_top = 1.0;
            const qreal widget_bottom = static_cast<qreal>(height() - 1);

            qreal col_offset = std::fmod(layout.firstCopyOriginX - widget_left, cell_step_screen);
            if (col_offset < 0.0) {
                col_offset += cell_step_screen;
            }
            for (qreal screen_x = widget_left + col_offset; screen_x <= widget_right; screen_x += cell_step_screen) {
                painter.drawLine(QPointF(screen_x, widget_top), QPointF(screen_x, widget_bottom));
            }

            qreal row_offset = std::fmod(layout.originY - widget_top, cell_step_screen);
            if (row_offset < 0.0) {
                row_offset += cell_step_screen;
            }
            for (qreal screen_y = widget_top + row_offset; screen_y <= widget_bottom; screen_y += cell_step_screen) {
                painter.drawLine(QPointF(widget_left, screen_y), QPointF(widget_right, screen_y));
            }
        }
    }

    // Pass 2: Draw dashed cursor and dotted un-kerned advance vertical guides.
    if (_showGuides) {
        const qreal guide_top = std::max<qreal>(2.0, layout.originY - 4.0);
        const qreal guide_bottom = std::min<qreal>(static_cast<qreal>(height() - 2), layout.originY + scaled_tile_height + 4.0);
        const QPen cursor_pen(QColor(80, 220, 255, 200), 1.0, Qt::DashLine);
        const QPen advance_pen(QColor(255, 210, 80, 180), 1.0, Qt::DotLine);

        for (int copy_index = 0; copy_index < layout.copyCount; ++copy_index) {
            const qreal copy_origin_x = layout.firstCopyOriginX + (static_cast<qreal>(copy_index) * copy_step_screen);
            for (const GlyphPlacement& placement : _placements) {
                const qreal cursor_screen_x = copy_origin_x + (static_cast<qreal>(placement.cursorX) * layout.scale);
                if (cursor_screen_x >= -2.0 && cursor_screen_x <= widget_width + 2.0) {
                    painter.setPen(cursor_pen);
                    painter.drawLine(QPointF(cursor_screen_x, guide_top), QPointF(cursor_screen_x, guide_bottom));
                }

                const qreal advance_screen_x = copy_origin_x
                    + (static_cast<qreal>(placement.cursorX + placement.advanceWidth) * layout.scale);
                if (advance_screen_x >= -2.0 && advance_screen_x <= widget_width + 2.0) {
                    painter.setPen(advance_pen);
                    painter.drawLine(QPointF(advance_screen_x, guide_top), QPointF(advance_screen_x, guide_bottom));
                }
            }
        }
    }

    // Pass 3: Highlight matching kerning seams with a dark halo for contrast.
    if (_hasSelectedPair && _placements.size() >= 2U) {
        const qreal seam_top = std::max<qreal>(2.0, layout.originY - 6.0);
        const qreal seam_bottom = std::min<qreal>(static_cast<qreal>(height() - 2), layout.originY + scaled_tile_height + 6.0);
        const QPen halo_pen(QColor(0, 0, 0, 190), 4.0, Qt::SolidLine);
        const QPen accent_pen(QColor(255, 96, 96, 240), 2.0, Qt::SolidLine);

        for (int copy_index = 0; copy_index < layout.copyCount; ++copy_index) {
            const qreal copy_origin_x = layout.firstCopyOriginX + (static_cast<qreal>(copy_index) * copy_step_screen);
            for (size_t index = 0U; index + 1U < _placements.size(); ++index) {
                if (static_cast<int>(_placements[index].tileIndex) != _selectedLeftTile
                    || static_cast<int>(_placements[index + 1U].tileIndex) != _selectedRightTile) {
                    continue;
                }

                const qreal seam_screen_x = copy_origin_x
                    + (static_cast<qreal>(_placements[index].seamX) * layout.scale);
                if (seam_screen_x < -8.0 || seam_screen_x > widget_width + 8.0) {
                    continue;
                }

                painter.setPen(halo_pen);
                painter.drawLine(QPointF(seam_screen_x, seam_top), QPointF(seam_screen_x, seam_bottom));
                painter.setPen(accent_pen);
                painter.drawLine(QPointF(seam_screen_x, seam_top), QPointF(seam_screen_x, seam_bottom));

                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor(255, 96, 96, 240));
                const QPolygonF top_marker {
                    QPointF(seam_screen_x - 4.0, seam_top),
                    QPointF(seam_screen_x + 4.0, seam_top),
                    QPointF(seam_screen_x, seam_top + 5.0),
                };
                painter.drawPolygon(top_marker);
            }
        }
    }

    painter.restore();

    const QColor border_color = (_interactive && hasFocus())
        ? palette().color(QPalette::Highlight)
        : palette().color(QPalette::Mid);
    painter.setPen(QPen(border_color, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(rect().adjusted(0, 0, -1, -1));
}

void KerningPreviewWidget::mousePressEvent(QMouseEvent* event)
{
    if (!_interactive || event->button() != Qt::LeftButton || _state.isNull() || _placements.size() < 2U) {
        QWidget::mousePressEvent(event);
        return;
    }

    setFocus(Qt::MouseFocusReason);

    const ViewportLayout layout = computeViewportLayout();
    const qreal click_x = event->position().x();
    const qreal copy_step_screen = static_cast<qreal>(layout.loopWidthPx) * layout.scale;
    const qreal hit_tolerance = std::max(
        kMinSeamHitTolerancePx,
        static_cast<qreal>(layout.tilePixelWidth) * layout.scale);

    qreal best_distance = std::numeric_limits<qreal>::max();
    size_t best_index = _placements.size();

    for (int copy_index = 0; copy_index < layout.copyCount; ++copy_index) {
        const qreal copy_origin_x = layout.firstCopyOriginX + (static_cast<qreal>(copy_index) * copy_step_screen);
        for (size_t index = 0U; index + 1U < _placements.size(); ++index) {
            const qreal seam_screen_x = copy_origin_x
                + (static_cast<qreal>(_placements[index].seamX) * layout.scale);
            const qreal distance = std::abs(click_x - seam_screen_x);
            if (distance < best_distance) {
                best_distance = distance;
                best_index = index;
            }
        }
    }

    if (best_index + 1U < _placements.size() && best_distance <= hit_tolerance) {
        const uint16_t left_tile = _placements[best_index].tileIndex;
        const uint16_t right_tile = _placements[best_index + 1U].tileIndex;
        _hasSelectedPair = true;
        _selectedLeftTile = static_cast<int>(left_tile);
        _selectedRightTile = static_cast<int>(right_tile);
        update();
        emit pairSelected(left_tile, right_tile);
    }

    event->accept();
}

void KerningPreviewWidget::keyPressEvent(QKeyEvent* event)
{
    if (!_interactive
        || !_hasSelectedPair
        || _selectedLeftTile < 0
        || _selectedRightTile < 0
        || _selectedLeftTile > kMaxTileIndexValue
        || _selectedRightTile > kMaxTileIndexValue) {
        QWidget::keyPressEvent(event);
        return;
    }

    const int step_magnitude = ((event->modifiers() & Qt::ShiftModifier) != 0)
        ? _nudgeStepShiftPx
        : _nudgeStepNormalPx;
    if (event->key() == Qt::Key_Left) {
        emit pairDeltaNudged(
            static_cast<uint16_t>(_selectedLeftTile),
            static_cast<uint16_t>(_selectedRightTile),
            -step_magnitude);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Right) {
        emit pairDeltaNudged(
            static_cast<uint16_t>(_selectedLeftTile),
            static_cast<uint16_t>(_selectedRightTile),
            step_magnitude);
        event->accept();
        return;
    }

    // Forward non-nudge keys (such as Esc, Enter, and Tab) to the parent dialog.
    QWidget::keyPressEvent(event);
}

void KerningPreviewWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (_scrolling && !_state.isNull() && _scrollTimer != nullptr && !_scrollTimer->isActive()) {
        _scrollTimer->start();
    }
}

void KerningPreviewWidget::hideEvent(QHideEvent* event)
{
    if (_scrollTimer != nullptr && _scrollTimer->isActive()) {
        _scrollTimer->stop();
    }
    QWidget::hideEvent(event);
}

const vchar64::FontKerningTable* KerningPreviewWidget::activeKerningTable() const noexcept
{
    if (_kerningOverride != nullptr) {
        return _kerningOverride;
    }
    if (!_state.isNull()) {
        return &_state->fontKerning();
    }
    return nullptr;
}

void KerningPreviewWidget::rebuildLayout()
{
    _placements.clear();
    _leadingInsetPx = kMinHorizontalInsetPx;
    _totalAdvancePx = 0;
    _contentRightPx = 1;

    if (_state.isNull()) {
        return;
    }

    const State::TileProperties tile_properties = _state->getTileProperties();
    _tileWidthChars = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    _tileHeightChars = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    const int tile_pixel_width = _tileWidthChars * kCharPixelDimension;

    const vchar64::FontKerningTable empty_table;
    const vchar64::FontKerningTable* const active_table = activeKerningTable();
    const vchar64::FontKerningTable& table = (active_table != nullptr) ? *active_table : empty_table;

    const std::vector<uint16_t> mapped_tiles = vchar64::mapSampleTextToTiles(*_state, table, _sampleText);
    if (mapped_tiles.empty()) {
        return;
    }

    std::unordered_map<uint16_t, TileHorizontalInkBounds> ink_bounds_cache;
    ink_bounds_cache.reserve(mapped_tiles.size());

    _placements.reserve(mapped_tiles.size());
    int cursor_x = 0;
    int min_visible_x = 0;
    int max_visible_x = 0;

    for (size_t index = 0U; index < mapped_tiles.size(); ++index) {
        const uint16_t tile_index = mapped_tiles[index];
        const bool has_metric = table.enabled && (static_cast<size_t>(tile_index) < table.glyphs.size());
        const int left_margin = has_metric ? static_cast<int>(table.glyphs[tile_index].leftMargin) : 0;
        const int advance_width = has_metric ? static_cast<int>(table.glyphs[tile_index].advanceWidth) : tile_pixel_width;
        const int pair_delta = (has_metric && (index + 1U) < mapped_tiles.size())
            ? static_cast<int>(table.pairDelta(tile_index, mapped_tiles[index + 1U]))
            : 0;

        const int draw_x = cursor_x - left_margin;
        const int seam_x = cursor_x + advance_width + pair_delta;

        _placements.push_back(GlyphPlacement {
            tile_index,
            cursor_x,
            draw_x,
            advance_width,
            pair_delta,
            seam_x,
        });

        auto bounds_it = ink_bounds_cache.find(tile_index);
        if (bounds_it == ink_bounds_cache.end()) {
            bounds_it = ink_bounds_cache
                            .emplace(
                                tile_index,
                                FindTileInkHorizontalBounds(*_state, static_cast<int>(tile_index), _tileWidthChars, _tileHeightChars))
                            .first;
        }
        if (bounds_it->second.has_ink) {
            min_visible_x = std::min(min_visible_x, draw_x + bounds_it->second.min_x);
            max_visible_x = std::max(max_visible_x, draw_x + bounds_it->second.max_x + 1);
        }
        max_visible_x = std::max(max_visible_x, cursor_x + advance_width);

        cursor_x = seam_x;
    }

    const int max_negative_overhang = std::max(0, -min_visible_x);
    _leadingInsetPx = std::max(kMinHorizontalInsetPx, max_negative_overhang + kOverhangSafetyPadPx);
    _totalAdvancePx = cursor_x;
    _contentRightPx = std::max(1, std::max(cursor_x, max_visible_x));
}

KerningPreviewWidget::ViewportLayout KerningPreviewWidget::computeViewportLayout() const noexcept
{
    ViewportLayout layout;
    layout.tileWidthChars = _tileWidthChars;
    layout.tileHeightChars = _tileHeightChars;
    layout.tilePixelWidth = _tileWidthChars * kCharPixelDimension;
    layout.tilePixelHeight = _tileHeightChars * kCharPixelDimension;

    const qreal available_width = std::max<qreal>(1.0, static_cast<qreal>(width()));
    const qreal available_height = std::max<qreal>(1.0, static_cast<qreal>(height()) - (2.0 * kVerticalMarginPx));

    if (_autoFit) {
        const qreal scale_y = available_height / static_cast<qreal>(layout.tilePixelHeight);
        if (_scrolling) {
            layout.scale = std::clamp(scale_y, kMinAutoFitScale, kMaxAutoFitScale);
        } else {
            const qreal total_logical_width = static_cast<qreal>(
                _leadingInsetPx + _contentRightPx + kTrailingHorizontalInsetPx);
            const qreal scale_x = available_width / std::max<qreal>(1.0, total_logical_width);
            layout.scale = std::clamp(std::min(scale_x, scale_y), kMinAutoFitScale, kMaxAutoFitScale);
        }
    } else {
        layout.scale = static_cast<qreal>(_zoom);
    }

    const qreal scaled_tile_height = static_cast<qreal>(layout.tilePixelHeight) * layout.scale;
    layout.originY = (static_cast<qreal>(height()) - scaled_tile_height) * 0.5;

    const int strip_width = std::max(0, std::max(_totalAdvancePx, _contentRightPx));
    const int gap_px = std::max({ layout.tilePixelWidth, kMinScrollGapPx, _leadingInsetPx });
    // Keep loopWidthPx >= tilePixelWidth so manual zero or negative advances
    // never stall smooth scrolling or divide by zero.
    layout.loopWidthPx = std::max(layout.tilePixelWidth, strip_width + gap_px);

    if (!_scrolling) {
        layout.copyCount = 1;
        layout.firstCopyOriginX = static_cast<qreal>(_leadingInsetPx) * layout.scale;
        return layout;
    }

    const qreal loop_width_real = static_cast<qreal>(layout.loopWidthPx);
    const qreal wrapped_offset = (loop_width_real > 0.0)
        ? std::fmod(std::max<qreal>(0.0, _scrollOffsetPx), loop_width_real)
        : 0.0;
    layout.firstCopyOriginX = (static_cast<qreal>(_leadingInsetPx) - wrapped_offset) * layout.scale;

    const qreal copy_step_screen = loop_width_real * layout.scale;
    if (copy_step_screen <= 0.0) {
        layout.copyCount = 1;
        return layout;
    }

    const qreal span_to_cover = std::max<qreal>(0.0, available_width - layout.firstCopyOriginX);
    const int needed_copies = static_cast<int>(std::ceil(span_to_cover / copy_step_screen)) + 2;
    layout.copyCount = std::clamp(needed_copies, 1, kMaxScrollCopies);
    return layout;
}

void KerningPreviewWidget::onScrollTick()
{
    if (!_scrolling || !isVisible() || _state.isNull() || _placements.empty()) {
        return;
    }

    const ViewportLayout layout = computeViewportLayout();
    const qreal loop_width = static_cast<qreal>(std::max(1, layout.loopWidthPx));
    _scrollOffsetPx += kScrollStepLogicalPx;
    if (_scrollOffsetPx >= loop_width) {
        _scrollOffsetPx = std::fmod(_scrollOffsetPx, loop_width);
    }
    update();
}
