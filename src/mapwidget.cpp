/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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

// MapWidget implementation for viewport-clipped atlas rendering and brush/fill/select tools.

#include "mapwidget.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <QByteArray>
#include <QColor>
#include <QEvent>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QRgb>
#include <QSizeF>
#include <QString>

#include "core/documentimagerenderer.h"
#include "core/indexformat.h"
#include "core/tileatlascache.h"
#include "mainwindow.h"
#include "palette.h"
#include "preferences.h"
#include "state.h"
#include "utils.h"

namespace {

constexpr int kOffset = 0;
// Standard C64 screen dimensions in C64 pixels (40x25 characters).
constexpr qreal kC64ScreenWidthPx = 320.0;
constexpr qreal kC64ScreenHeightPx = 200.0;
// Minimap overlay sizing (logical px).
constexpr qreal kMinimapMaxWidth = 180.0;
constexpr qreal kMinimapMaxHeight = 120.0;
constexpr qreal kMinimapMarginPx = 12.0;
constexpr int kMinimapMinCanvasWidth = 280;
constexpr int kMinimapMinCanvasHeight = 200;

// Formats status-bar text for a map cell, e.g. "x: 12, y: 5 | Tile: 17 ($11)",
// optionally prefixed with "Screen (sx, sy) | " when the 40x25 Screen Grid is visible,
// plus Color in Text One Per Char mode or VmxHi/VmxLo(/CmxLo) in Bitmap modes.
[[nodiscard]] QString MapCellStatusMessage(const State& state, const QPoint& cell, bool include_screen_coords)
{
    QString prefix;
    if (include_screen_coords) {
        const QSize tile_size = state.getTileProperties().size;
        const int char_x = cell.x() * std::max(1, tile_size.width());
        const int char_y = cell.y() * std::max(1, tile_size.height());
        prefix = MapWidget::tr("Screen (%1, %2) | ").arg(char_x / 40).arg(char_y / 25);
    }

    const int tile_index = state.getTileIndexFromMap(cell);
    QString tile_label = vchar64::formatIndexDecHex(tile_index);
    const QString tile_name = state.getTileName(tile_index);
    if (!tile_name.isEmpty()) {
        tile_label += QStringLiteral(" \"%1\"").arg(tile_name);
    }
    const uint8_t tile_tag = state.getTileTag(tile_index);
    const QString tag_suffix = (tile_tag != 0U)
        ? MapWidget::tr(" | Tag: %1").arg(static_cast<int>(tile_tag))
        : QString();

    if (state.isBitmapMode()) {
        int vmx_hi = 0;
        int vmx_lo = 0;
        int cmx_lo = 0;
        const State::ForegroundColorMode fg_mode = state.getForegroundColorMode();
        if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR) {
            const int screen_color = state.getScreenColorFromMap(cell);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
            cmx_lo = state.getColorFromMap(cell);
        } else if (fg_mode == State::FOREGROUND_COLOR_PER_TILE) {
            const uint8_t screen_color = state.getScreenColorForTile(tile_index);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
            cmx_lo = state.getColorForPen(State::PEN_FOREGROUND, tile_index);
        } else if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            const int lead_char = state.getCharIndexFromTileIndex(tile_index);
            const uint8_t screen_color = state.getScreenColorForChar(lead_char);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
            cmx_lo = state.getColorForPenForChar(State::PEN_FOREGROUND, lead_char);
        } else {
            vmx_hi = state.getColorForPen(State::PEN_MULTICOLOR1);
            vmx_lo = state.getColorForPen(State::PEN_MULTICOLOR2);
            cmx_lo = state.getColorForPen(State::PEN_FOREGROUND);
        }

        if (state.isBitmapMulticolorMode()) {
            return prefix
                + MapWidget::tr("x: %1, y: %2 | Tile: %3 | VmxHi: %4, VmxLo: %5, CmxLo: %6")
                      .arg(cell.x())
                      .arg(cell.y())
                      .arg(tile_label)
                      .arg(vchar64::formatIndexDecHex(vmx_hi))
                      .arg(vchar64::formatIndexDecHex(vmx_lo))
                      .arg(vchar64::formatIndexDecHex(cmx_lo))
                + tag_suffix;
        }

        return prefix
            + MapWidget::tr("x: %1, y: %2 | Tile: %3 | VmxHi: %4, VmxLo: %5")
                  .arg(cell.x())
                  .arg(cell.y())
                  .arg(tile_label)
                  .arg(vchar64::formatIndexDecHex(vmx_hi))
                  .arg(vchar64::formatIndexDecHex(vmx_lo))
            + tag_suffix;
    }

    if (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR) {
        const int cell_color = state.getColorFromMap(cell);
        return prefix
            + MapWidget::tr("x: %1, y: %2 | Tile: %3 | Color: %4")
                  .arg(cell.x())
                  .arg(cell.y())
                  .arg(tile_label)
                  .arg(vchar64::formatIndexDecHex(cell_color))
            + tag_suffix;
    }

    return prefix
        + MapWidget::tr("x: %1, y: %2 | Tile: %3")
              .arg(cell.x())
              .arg(cell.y())
              .arg(tile_label)
        + tag_suffix;
}

// Translates an ASCII character to a map screen code, preserving the currently
// selected tile's 2-bit background bank (bits 7..6) when ECM is active and
// folding uppercase C64 screen codes (65..90) onto 1..26 for compact <= 64-tile fonts.
[[nodiscard]] quint8 ResolveTypedMapScreenCode(const State& state, quint8 ascii_code)
{
    quint8 screen_code = utilsAsciiToScreenCode(&state, ascii_code);
    if (state.isExtendedColorMode()) {
        const int bank_source = state.isArbitraryTileLayout() ? state.getCharIndex() : state.getTileIndex();
        const quint8 bg_bank_bits = static_cast<quint8>(static_cast<unsigned int>(bank_source) & 0xC0U);
        screen_code = static_cast<quint8>((screen_code & 0x3FU) | bg_bank_bits);
    } else if (state.getKeyboardMapping() == State::KEYBOARD_MAPPING_C64
        && state.maxTiles() <= 64
        && screen_code >= 65U && screen_code <= 90U) {
        screen_code = static_cast<quint8>(screen_code - 64U);
    }
    return screen_code;
}

// Resizes a reusable 1-tile premultiplied scratch buffer (`<= 256 KiB` at 32x32)
// only when its dimensions or format change. Returns true when usable.
[[nodiscard]] bool EnsureTileScratchBuffer(QImage& buffer, int pixel_width, int pixel_height)
{
    if (pixel_width <= 0 || pixel_height <= 0) {
        return false;
    }
    if (buffer.width() != pixel_width
        || buffer.height() != pixel_height
        || buffer.format() != QImage::Format_ARGB32_Premultiplied) {
        buffer = QImage(pixel_width, pixel_height, QImage::Format_ARGB32_Premultiplied);
    }
    return !buffer.isNull();
}

// Pre-resolved VIC-II pen colors for sampling representative sub-character pixels
// of a single tile/cell across all five VIC-II modes without allocating a tile atlas.
struct ResolvedTileSampleColors {
    bool is_multicolor = false;
    bool is_ecm = false;
    QRgb bg_rgb = 0U;
    QRgb fg_rgb = 0U;
    std::array<QRgb, 4> mc_palette { };
    std::array<QRgb, 4> ecm_backgrounds { };
};

// Resolves all active VIC-II pen RGB colors for one tile or sub-character (with optional
// per-cell Color RAM `forced_fg`, Bitmap Screen RAM `forced_screen`, and `per_char_def_char`
// overrides for `FOREGROUND_COLOR_PER_CHAR_DEF`).
[[nodiscard]] ResolvedTileSampleColors ResolveTileSampleColors(
    const State& state,
    int tile_index,
    int forced_fg,
    int forced_screen,
    QRgb global_bg_rgb,
    int per_char_def_char = -1)
{
    ResolvedTileSampleColors colors;
    colors.bg_rgb = global_bg_rgb;
    const bool use_char_def = (per_char_def_char >= 0)
        && (forced_fg < 0)
        && (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF);

    if (state.isBitmapHiResMode()) {
        int vmx_hi = 0;
        int vmx_lo = 0;
        if (forced_screen >= 0) {
            vmx_hi = static_cast<int>((static_cast<unsigned int>(forced_screen) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(forced_screen) & 0x0FU);
        } else if (use_char_def) {
            const uint8_t screen_color = state.getScreenColorForChar(per_char_def_char);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
        } else {
            vmx_hi = state.getColorForPen(State::PEN_MULTICOLOR1, tile_index);
            vmx_lo = state.getColorForPen(State::PEN_MULTICOLOR2, tile_index);
        }
        colors.bg_rgb = Palette::getColor(vmx_lo).rgb();
        colors.fg_rgb = Palette::getColor(vmx_hi).rgb();
        return colors;
    }

    if (state.isBitmapMulticolorMode()) {
        int vmx_hi = 0;
        int vmx_lo = 0;
        int cmx_lo = 0;
        if (forced_screen >= 0) {
            vmx_hi = static_cast<int>((static_cast<unsigned int>(forced_screen) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(forced_screen) & 0x0FU);
        } else if (use_char_def) {
            const uint8_t screen_color = state.getScreenColorForChar(per_char_def_char);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
        } else {
            vmx_hi = state.getColorForPen(State::PEN_MULTICOLOR1, tile_index);
            vmx_lo = state.getColorForPen(State::PEN_MULTICOLOR2, tile_index);
        }
        if (forced_fg >= 0) {
            cmx_lo = static_cast<int>(static_cast<unsigned int>(forced_fg) & 0x0FU);
        } else if (use_char_def) {
            cmx_lo = state.getColorForPenForChar(State::PEN_FOREGROUND, per_char_def_char);
        } else {
            cmx_lo = state.getColorForPen(State::PEN_FOREGROUND, tile_index);
        }
        colors.is_multicolor = true;
        colors.mc_palette = {
            global_bg_rgb,
            Palette::getColor(vmx_hi).rgb(),
            Palette::getColor(vmx_lo).rgb(),
            Palette::getColor(cmx_lo).rgb(),
        };
        return colors;
    }

    int raw_fg = 0;
    if (forced_fg >= 0) {
        raw_fg = static_cast<int>(static_cast<unsigned int>(forced_fg) & 0x0FU);
    } else if (use_char_def) {
        raw_fg = state.getColorForPenForChar(State::PEN_FOREGROUND, per_char_def_char);
    } else {
        raw_fg = state.getColorForPen(State::PEN_FOREGROUND, tile_index);
    }
    if (forced_fg >= 0) {
        colors.is_multicolor = state.isMulticolorMode() && (raw_fg >= 8);
    } else if (use_char_def) {
        colors.is_multicolor = state.shouldBeDisplayedInMulticolorForChar(per_char_def_char);
    } else {
        colors.is_multicolor = state.shouldBeDisplayedInMulticolor2(tile_index);
    }

    if (colors.is_multicolor) {
        colors.mc_palette = {
            global_bg_rgb,
            Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)).rgb(),
            Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)).rgb(),
            Palette::getColor(static_cast<int>(static_cast<unsigned int>(raw_fg) & 0x07U)).rgb(),
        };
        return colors;
    }

    colors.fg_rgb = Palette::getColor(raw_fg).rgb();
    colors.is_ecm = state.isExtendedColorMode();
    if (colors.is_ecm) {
        colors.ecm_backgrounds = {
            global_bg_rgb,
            Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)).rgb(),
            Palette::getColor(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)).rgb(),
            Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND3)).rgb(),
        };
    }
    return colors;
}

// Samples representative pixel `(4, 4)` of `char_index` using pre-resolved VIC-II
// `colors`, falling back to `overflow_bg_rgb` when `char_index` is out of bounds.
[[nodiscard]] QRgb SampleCharCenterPixel(
    const State& state,
    int char_index,
    const ResolvedTileSampleColors& colors,
    QRgb overflow_bg_rgb)
{
    if (char_index < 0 || char_index >= state.activeCharCount()) {
        return overflow_bg_rgb;
    }

    const int physical_char = state.effectiveCharIndex(char_index);
    const State::CharsetBuffer& charset = state.charset();
    const size_t char_byte_base = static_cast<size_t>(physical_char) * 8U;
    if (physical_char < 0 || char_byte_base + 8U > charset.size()) {
        return overflow_bg_rgb;
    }

    const uint8_t row_byte = charset[char_byte_base + 4U];
    if (colors.is_multicolor) {
        const size_t pen_bits = static_cast<size_t>((static_cast<unsigned int>(row_byte) >> 2U) & 0x03U);
        return colors.mc_palette[pen_bits];
    }

    const bool is_set = ((row_byte >> 3U) & 0x01U) != 0U;
    if (is_set) {
        return colors.fg_rgb;
    }
    if (colors.is_ecm) {
        const size_t bank = static_cast<size_t>((static_cast<unsigned int>(char_index) >> 6U) & 0x03U);
        return colors.ecm_backgrounds[bank];
    }
    return colors.bg_rgb;
}

// Samples pixel `(4, 4)` of the center sub-character `(tile_w / 2, tile_h / 2)`
// of `tile_index` at map `cell` across all 5 VIC-II modes without allocating a tile atlas.
// Falls back to `bg_rgb` when `char_index < 0` or out of bounds.
[[nodiscard]] QRgb SampleTileCenterPixel(
    const State& state,
    int tile_index,
    const QPoint& cell,
    bool use_per_char_colors,
    QRgb bg_rgb)
{
    const QSize tile_size = state.getTileProperties().size;
    const int tile_width = std::max(1, tile_size.width());
    const int tile_height = std::max(1, tile_size.height());
    const int char_index = state.getTileCharIndex(tile_index, tile_width / 2, tile_height / 2);
    if (char_index < 0 || char_index >= state.activeCharCount()) {
        return bg_rgb;
    }

    const int forced_fg = use_per_char_colors ? state.getColorFromMap(cell) : -1;
    const int forced_screen = (use_per_char_colors && state.isBitmapMode())
        ? state.getScreenColorFromMap(cell)
        : -1;
    const ResolvedTileSampleColors colors = ResolveTileSampleColors(
        state,
        tile_index,
        forced_fg,
        forced_screen,
        bg_rgb,
        char_index);
    return SampleCharCenterPixel(state, char_index, colors, bg_rgb);
}

// Rasterizes a 1-pixel-per-sub-character (`tile_width x tile_height`, `<= 32x32` px)
// micro-thumbnail into `micro_buffer` when each 8x8 character shrinks to `<= 1` screen pixel,
// writing 64x fewer pixels than full `DocumentImageRenderer::drawTileToImage()`.
void RasterizeTileMicroThumbnail(
    const State& state,
    QImage& micro_buffer,
    int tile_index,
    int tile_width,
    int tile_height,
    int forced_fg,
    int forced_screen,
    QRgb global_bg_rgb)
{
    const bool per_char_def = (forced_fg < 0)
        && (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF);
    const ResolvedTileSampleColors shared_colors = per_char_def
        ? ResolvedTileSampleColors { }
        : ResolveTileSampleColors(
              state,
              tile_index,
              forced_fg,
              forced_screen,
              global_bg_rgb);
    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(micro_buffer.scanLine(sub_y)));
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const int char_index = state.getTileCharIndex(tile_index, sub_x, sub_y);
            const ResolvedTileSampleColors colors = per_char_def
                ? ResolveTileSampleColors(
                      state,
                      tile_index,
                      forced_fg,
                      forced_screen,
                      global_bg_rgb,
                      char_index)
                : shared_colors;
            scanline[sub_x] = SampleCharCenterPixel(state, char_index, colors, global_bg_rgb);
        }
    }
}

// Computes a signed rectangular selection size spanning from `cursor_pos` to `target_cell`,
// inclusive of `cursor_pos`, clamped within `map_size`.
[[nodiscard]] QSize ComputeDragSelectionSize(
    const QPoint& cursor_pos,
    const QPoint& target_cell,
    const QSize& map_size) noexcept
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
        std::clamp(end_col - cursor_pos.x(), -cursor_pos.x(), map_size.width() - cursor_pos.x()),
        std::clamp(end_row - cursor_pos.y(), -cursor_pos.y(), map_size.height() - cursor_pos.y()));
}

} // namespace

MapWidget::MapWidget(QWidget* parent)
    : ViewportCanvas(parent)
{
    setCursor(Qt::ArrowCursor);
}

void MapWidget::enableGrid(bool enabled)
{
    if (_displayGrid != enabled) {
        _displayGrid = enabled;
        update();
    }
}

void MapWidget::enableScreenGrid(bool enabled)
{
    if (_displayScreenGrid != enabled) {
        _displayScreenGrid = enabled;
        update();
    }
}

void MapWidget::enableMinimap(bool enabled)
{
    if (_displayMinimap != enabled) {
        _displayMinimap = enabled;
        _draggingMinimap = false;
        if (_displayMinimap) {
            _minimapDirty = true;
        }
        update();
    }
}

void MapWidget::setMode(MapMode mode)
{
    if (_mode != mode) {
        _mode = mode;
        if (_mode != SELECT_MODE && _mode != TEXT_MODE && _selecting) {
            _selecting = false;
            _selectingSize = { 1, 1 };
        }
        update();
    }

    switch (_mode) {
    case PAINT_MODE:
        setCursor(Qt::CrossCursor);
        break;
    case FILL_MODE:
        setCursor(Qt::PointingHandCursor);
        break;
    case SELECT_MODE:
        setCursor(Qt::ArrowCursor);
        break;
    case TEXT_MODE:
        setCursor(Qt::IBeamCursor);
        break;
    }
    reportSelectionSize();
}

QRect MapWidget::selectedCellRect() const noexcept
{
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

    return QRect(normalized_origin, normalized_size);
}

void MapWidget::getSelectionRange(State::CopyRange* copy_range) const
{
    Q_ASSERT(copy_range != nullptr);

    const QRect selected_rect = selectedCellRect();
    copy_range->offset = selected_rect.y() * _mapSize.width() + selected_rect.x();
    copy_range->blockSize = selected_rect.width();
    copy_range->count = selected_rect.height();
    copy_range->skip = _mapSize.width() - selected_rect.width();
    copy_range->sourceRowWidth = _mapSize.width();
    copy_range->type = State::CopyRange::MAP;
    copy_range->tileProperties.size = { -1, -1 };
    copy_range->tileProperties.interleaved = -1;
    copy_range->bufferSize = _mapSize.width() * _mapSize.height();
}

int MapWidget::getCursorPos() const noexcept
{
    return _cursorPos.y() * _mapSize.width() + _cursorPos.x();
}

std::unique_ptr<QImage> MapWidget::renderToQImage()
{
    State* state = _activeState.data();
    if (state == nullptr) {
        return nullptr;
    }

    return std::make_unique<QImage>(DocumentImageRenderer::renderMap(*state, false));
}

void MapWidget::setActiveState(State* state)
{
    if (_activeState == state) {
        return;
    }

    // Remember the outgoing document's camera so switching back restores it.
    if (const State* const previous_state = _activeState.data()) {
        _cameraMemory.insert(previous_state, cameraState());
    }

    _activeState = state;
    if (state == nullptr) {
        _atlasCache.clear();
        _tileScratchBuffer = QImage { };
        _tileMicroScratchBuffer = QImage { };
    } else {
        _atlasCache.markAllDirty();
    }
    _minimapDirty = true;
    _draggingMinimap = false;
    _hoverCell.reset();
    _commandMergeable = false;
    _altValue = -1;

    if (state != nullptr) {
        _tileSize = state->getTileProperties().size;
        _mapSize = state->getMapSize();
        _cursorPos = QPoint(
            std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
            std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
        if (_selecting) {
            _selecting = false;
            _selectingSize = { 1, 1 };
        }

        const auto remembered_camera = _cameraMemory.constFind(state);
        if (remembered_camera != _cameraMemory.constEnd()) {
            setCameraState(*remembered_camera);
        } else {
            // Prune the entry when the document closes; the key is only compared,
            // never dereferenced, so a dangling pointer value is harmless here.
            connect(state, &QObject::destroyed, this, [this, state]() {
                _cameraMemory.remove(state);
            });
            notifyContentSizeChanged();
            centerContent();
        }
    }

    reportSelectionSize();
    update();
}

void MapWidget::onTilePropertiesUpdated()
{
    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    _tileSize = state->getTileProperties().size;
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    notifyContentSizeChanged();
    update();
}

void MapWidget::onTileCompositionUpdated(int tile_index)
{
    if (tile_index < 0) {
        _atlasCache.markAllDirty();
    } else {
        _atlasCache.markTileDirty(tile_index);
    }
    _minimapDirty = true;
    update();
}

void MapWidget::onMapSizeUpdated()
{
    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    _mapSize = state->getMapSize();
    _cursorPos = QPoint(
        std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
        std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
    if (_selecting) {
        _selecting = false;
        _selectingSize = { 1, 1 };
    }
    _minimapDirty = true;
    notifyContentSizeChanged();
    reportSelectionSize();
    update();
}

void MapWidget::onMapIndexUpdated(int map_index)
{
    Q_UNUSED(map_index)
    // Reset transient drag/selection state on map switch, but keep _atlasCache
    // intact because all maps share the same charset, tile size, and colors.
    _commandMergeable = false;
    _altValue = -1;
    _selecting = false;
    _selectingSize = { 1, 1 };
    _minimapDirty = true;
    reportSelectionSize();
    update();
}

void MapWidget::onMapContentUpdated()
{
    _minimapDirty = true;
    update();
}

void MapWidget::onCharacterModeChanged(State::CharacterMode mode)
{
    Q_UNUSED(mode)
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onMulticolorModeToggled(bool enabled)
{
    Q_UNUSED(enabled)
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onColorPropertiesUpdated(int pen)
{
    const State* const state = _activeState.data();
    // In `One Per Char` mode, the 16 per-color map sheets ignore `PEN_FOREGROUND`,
    // so picking a new foreground brush color only needs a repaint.
    if (pen == State::PEN_FOREGROUND && state != nullptr
        && state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR) {
        update();
        return;
    }
    // In `One Per Char (Def)` mode, per-char pen edits already emit `charColorUpdated()`
    // for targeted `markTilesDirtyForChars()` invalidation; skip full atlas thrashing.
    if (state != nullptr
        && state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF
        && (pen == State::PEN_FOREGROUND
            || (state->isBitmapMode()
                && (pen == State::PEN_MULTICOLOR1 || pen == State::PEN_MULTICOLOR2)))) {
        update();
        return;
    }

    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onCharColorUpdated(int char_index)
{
    const State* const state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    if (char_index < 0) {
        _atlasCache.markAllDirty();
    } else {
        _atlasCache.markTilesDirtyForChars(char_index, 1, *state);
    }
    _minimapDirty = true;
    update();
}

void MapWidget::onTileUpdated(int tile_index)
{
    _atlasCache.markTileDirty(tile_index);
    _minimapDirty = true;
    update();
}

void MapWidget::onTileIndexUpdated(int tile_index)
{
    Q_UNUSED(tile_index)
    if (_mode == PAINT_MODE && _hoverCell.has_value()) {
        update();
    }
}

void MapWidget::onBytesUpdated(int pos, int count)
{
    State* state = _activeState.data();
    if (state == nullptr || count <= 0) {
        return;
    }

    const int max_char = std::max(0, state->activeCharCount() - 1);
    const int first_char = std::clamp(pos / 8, 0, max_char);
    const int last_char = std::clamp((pos + count - 1) / 8, 0, max_char);
    _atlasCache.markTilesDirtyForChars(first_char, last_char - first_char + 1, *state);
    _minimapDirty = true;
    update();
}

void MapWidget::onCharsetUpdated()
{
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onFileLoaded()
{
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    onTilePropertiesUpdated();
    onMapSizeUpdated();
}

QSizeF MapWidget::contentSize() const
{
    if (_activeState == nullptr) {
        return QSizeF();
    }
    return QSizeF(
        static_cast<qreal>(_mapSize.width() * std::max(1, _tileSize.width()) * 8),
        static_cast<qreal>(_mapSize.height() * std::max(1, _tileSize.height()) * 8));
}

void MapWidget::paintEvent(QPaintEvent* event)
{
    QPainter painter(this);
    paintBackdrop(painter, event->rect());

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    const bool use_per_char_colors = (state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
    const bool use_bitmap_per_char = state->isBitmapMode() && use_per_char_colors;
    bool use_direct_viewport = use_bitmap_per_char
        || !TileAtlasCache::canCacheAtlas(*state, use_per_char_colors);
    if (!use_direct_viewport) {
        _atlasCache.sync(*state);
        if (_atlasCache.atlasImage().isNull()) {
            use_direct_viewport = true;
        }
    } else {
        // Direct viewport and minimap both bypass the atlas; reclaim any stale buffers.
        _atlasCache.clear();
    }

    const QSize map_size = state->getMapSize();
    _mapSize = map_size;

    const State::TileProperties tile_properties = state->getTileProperties();
    _tileSize = tile_properties.size;
    const int tile_width = std::max(1, _tileSize.width());
    const int tile_height = std::max(1, _tileSize.height());
    const int tile_pixel_width = tile_width * 8;
    const int tile_pixel_height = tile_height * 8;

    // Apply the camera transform, then clip both tile blits and grid lines to the
    // exposed content-space bounds.
    painter.save();
    const QRectF exposed_logical = beginContentPaint(painter, event->rect());
    painter.setBrush(QColor(0, 0, 0));
    painter.setPen(Qt::NoPen);

    const int start_col = std::clamp(
        static_cast<int>(std::floor(exposed_logical.left() / static_cast<qreal>(tile_pixel_width))),
        0,
        map_size.width());
    const int end_col = std::clamp(
        static_cast<int>(std::ceil(exposed_logical.right() / static_cast<qreal>(tile_pixel_width))),
        0,
        map_size.width());
    const int start_row = std::clamp(
        static_cast<int>(std::floor(exposed_logical.top() / static_cast<qreal>(tile_pixel_height))),
        0,
        map_size.height());
    const int end_row = std::clamp(
        static_cast<int>(std::ceil(exposed_logical.bottom() / static_cast<qreal>(tile_pixel_height))),
        0,
        map_size.height());

    // Switch to a <= 32x32 px micro-thumbnail (1 px per sub-char, 64x fewer pixel writes)
    // once an 8x8 character shrinks to at most 1 screen pixel on screen.
    const bool use_micro_thumbnail = (8.0 * zoomFactor() <= 1.0);
    if (use_direct_viewport) {
        QImage& scratch_buffer = use_micro_thumbnail ? _tileMicroScratchBuffer : _tileScratchBuffer;
        const int scratch_width = use_micro_thumbnail ? tile_width : tile_pixel_width;
        const int scratch_height = use_micro_thumbnail ? tile_height : tile_pixel_height;
        if (start_col < end_col && start_row < end_row
            && EnsureTileScratchBuffer(scratch_buffer, scratch_width, scratch_height)) {
            const QRgb background_rgba = Palette::getColor(
                state->getGlobalColorForPen(State::PEN_BACKGROUND))
                                             .rgba();
            const bool is_bitmap_mode = state->isBitmapMode();

            bool has_cached_cell = false;
            int cached_tile_index = -1;
            int cached_forced_fg = -1;
            int cached_forced_screen = -1;

            for (int row = start_row; row < end_row; ++row) {
                const qreal dest_y = static_cast<qreal>(row * tile_pixel_height + kOffset);
                for (int col = start_col; col < end_col; ++col) {
                    const QPoint cell(col, row);
                    const int tile_index = state->getTileIndexFromMap(cell);
                    const int forced_fg = use_per_char_colors ? state->getColorFromMap(cell) : -1;
                    const int forced_screen = (use_per_char_colors && is_bitmap_mode)
                        ? state->getScreenColorFromMap(cell)
                        : -1;
                    // Reuse the scratch image across consecutive identical cells (such as blank runs).
                    if (!has_cached_cell
                        || tile_index != cached_tile_index
                        || forced_fg != cached_forced_fg
                        || forced_screen != cached_forced_screen) {
                        if (use_micro_thumbnail) {
                            RasterizeTileMicroThumbnail(
                                *state,
                                scratch_buffer,
                                tile_index,
                                tile_width,
                                tile_height,
                                forced_fg,
                                forced_screen,
                                background_rgba);
                        } else {
                            // Clear every tile so Formulaic overflow sub-cells (`char_index < 0`)
                            // never retain pixels from the previously drawn cell.
                            scratch_buffer.fill(background_rgba);
                            DocumentImageRenderer::drawTileToImage(
                                *state,
                                scratch_buffer,
                                0,
                                0,
                                tile_index,
                                tile_width,
                                tile_height,
                                false,
                                forced_fg,
                                forced_screen);
                        }
                        has_cached_cell = true;
                        cached_tile_index = tile_index;
                        cached_forced_fg = forced_fg;
                        cached_forced_screen = forced_screen;
                    }
                    const QRectF dest_rect(
                        static_cast<qreal>(col * tile_pixel_width + kOffset),
                        dest_y,
                        static_cast<qreal>(tile_pixel_width),
                        static_cast<qreal>(tile_pixel_height));
                    painter.drawImage(dest_rect, scratch_buffer);
                }
            }
        }
    } else {
        // Cache each accessed C64 color sheet for the duration of this paintEvent so
        // `atlasImageForColor` runs context validation at most 16 times per repaint.
        const QImage& base_atlas = _atlasCache.atlasImage();
        std::array<const QImage*, 16> color_atlases { };
        for (int row = start_row; row < end_row; ++row) {
            for (int col = start_col; col < end_col; ++col) {
                const QPoint cell(col, row);
                const int tile_index = state->getTileIndexFromMap(cell);
                const QImage* atlas = &base_atlas;
                if (use_per_char_colors) {
                    const size_t color_index = static_cast<size_t>(
                        static_cast<unsigned int>(state->getColorFromMap(cell)) & 0x0FU);
                    if (color_atlases[color_index] == nullptr) {
                        color_atlases[color_index] = &_atlasCache.atlasImageForColor(*state, static_cast<int>(color_index));
                    }
                    atlas = color_atlases[color_index];
                }
                if (atlas != nullptr && !atlas->isNull()) {
                    const QRectF dest_rect(
                        static_cast<qreal>(col * tile_pixel_width + kOffset),
                        static_cast<qreal>(row * tile_pixel_height + kOffset),
                        static_cast<qreal>(tile_pixel_width),
                        static_cast<qreal>(tile_pixel_height));
                    painter.drawImage(dest_rect, *atlas, _atlasCache.sourceRectForTile(tile_index));
                }
            }
        }
    }

    if (_displayGrid) {
        QPen grid_pen(Preferences::getInstance().getGridColor());
        grid_pen.setStyle(Qt::DashLine);
        // Cosmetic pens stay 1 device pixel wide regardless of the camera zoom.
        grid_pen.setCosmetic(true);
        painter.setPen(grid_pen);

        const qreal line_start_x = static_cast<qreal>(start_col * tile_pixel_width + kOffset);
        const qreal line_end_x = static_cast<qreal>(end_col * tile_pixel_width + kOffset);
        for (int row = start_row; row <= end_row; ++row) {
            const qreal line_y = static_cast<qreal>(row * tile_pixel_height + kOffset);
            painter.drawLine(QPointF(line_start_x, line_y), QPointF(line_end_x, line_y));
        }

        const qreal line_start_y = static_cast<qreal>(start_row * tile_pixel_height + kOffset);
        const qreal line_end_y = static_cast<qreal>(end_row * tile_pixel_height + kOffset);
        for (int col = start_col; col <= end_col; ++col) {
            const qreal line_x = static_cast<qreal>(col * tile_pixel_width + kOffset);
            painter.drawLine(QPointF(line_x, line_start_y), QPointF(line_x, line_end_y));
        }
    }

    if (_displayScreenGrid) {
        // Draw 40x25-character (320x200 px) C64 screen boundaries clipped to the map.
        const qreal map_width_px = static_cast<qreal>(map_size.width() * tile_pixel_width);
        const qreal map_height_px = static_cast<qreal>(map_size.height() * tile_pixel_height);
        QPen screen_pen(QColor(255, 200, 64, 185));
        screen_pen.setWidthF(2.0);
        screen_pen.setCosmetic(true);
        screen_pen.setStyle(Qt::SolidLine);
        painter.setPen(screen_pen);

        const qreal min_x = std::max(0.0, exposed_logical.left());
        const qreal max_x = std::min(map_width_px, exposed_logical.right());
        const qreal min_y = std::max(0.0, exposed_logical.top());
        const qreal max_y = std::min(map_height_px, exposed_logical.bottom());

        for (qreal line_x = kC64ScreenWidthPx; line_x < map_width_px; line_x += kC64ScreenWidthPx) {
            if (line_x >= min_x && line_x <= max_x) {
                painter.drawLine(QPointF(line_x, min_y), QPointF(line_x, max_y));
            }
        }
        for (qreal line_y = kC64ScreenHeightPx; line_y < map_height_px; line_y += kC64ScreenHeightPx) {
            if (line_y >= min_y && line_y <= max_y) {
                painter.drawLine(QPointF(min_x, line_y), QPointF(max_x, line_y));
            }
        }
    }

    if (_hoverCell.has_value()
        && _hoverCell->x() >= 0 && _hoverCell->x() < map_size.width()
        && _hoverCell->y() >= 0 && _hoverCell->y() < map_size.height()) {
        const QRectF hover_rect(
            static_cast<qreal>(_hoverCell->x() * tile_pixel_width + kOffset),
            static_cast<qreal>(_hoverCell->y() * tile_pixel_height + kOffset),
            static_cast<qreal>(tile_pixel_width),
            static_cast<qreal>(tile_pixel_height));
        if (_mode == PAINT_MODE) {
            const int brush_tile = state->getTileIndex();
            if (use_direct_viewport) {
                QImage& brush_buffer = use_micro_thumbnail ? _tileMicroScratchBuffer : _tileScratchBuffer;
                const int brush_width = use_micro_thumbnail ? tile_width : tile_pixel_width;
                const int brush_height = use_micro_thumbnail ? tile_height : tile_pixel_height;
                if (EnsureTileScratchBuffer(brush_buffer, brush_width, brush_height)) {
                    const int brush_fg = use_per_char_colors
                        ? state->getGlobalColorForPen(State::PEN_FOREGROUND)
                        : -1;
                    const int brush_screen = (use_per_char_colors && state->isBitmapMode())
                        ? static_cast<int>(
                              ((static_cast<unsigned int>(state->getGlobalColorForPen(State::PEN_MULTICOLOR1)) & 0x0FU) << 4U)
                              | (static_cast<unsigned int>(state->getGlobalColorForPen(State::PEN_MULTICOLOR2)) & 0x0FU))
                        : -1;
                    const QRgb background_rgba = Palette::getColor(
                        state->getGlobalColorForPen(State::PEN_BACKGROUND))
                                                     .rgba();
                    if (use_micro_thumbnail) {
                        RasterizeTileMicroThumbnail(
                            *state,
                            brush_buffer,
                            brush_tile,
                            tile_width,
                            tile_height,
                            brush_fg,
                            brush_screen,
                            background_rgba);
                    } else {
                        brush_buffer.fill(background_rgba);
                        DocumentImageRenderer::drawTileToImage(
                            *state,
                            brush_buffer,
                            0,
                            0,
                            brush_tile,
                            tile_width,
                            tile_height,
                            false,
                            brush_fg,
                            brush_screen);
                    }
                    painter.save();
                    painter.setOpacity(0.55);
                    painter.drawImage(hover_rect, brush_buffer);
                    painter.restore();
                }
            } else {
                const QImage* brush_atlas = &_atlasCache.atlasImage();
                if (use_per_char_colors) {
                    const int fg_color = state->getGlobalColorForPen(State::PEN_FOREGROUND);
                    brush_atlas = &_atlasCache.atlasImageForColor(*state, fg_color);
                }
                if (brush_atlas != nullptr && !brush_atlas->isNull()) {
                    painter.save();
                    painter.setOpacity(0.55);
                    painter.drawImage(hover_rect, *brush_atlas, _atlasCache.sourceRectForTile(brush_tile));
                    painter.restore();
                }
            }
        }
        QPen hover_pen(QColor(255, 255, 255, 130));
        hover_pen.setCosmetic(true);
        painter.setPen(hover_pen);
        painter.setBrush((_mode == PAINT_MODE) ? Qt::NoBrush : QColor(255, 255, 255, 28));
        painter.drawRect(hover_rect);
    }

    QPen cursor_pen;
    cursor_pen.setColor({ 149, 195, 244, 255 });
    cursor_pen.setWidthF(hasFocus() ? 3.0 : 1.0);
    cursor_pen.setCosmetic(true);
    cursor_pen.setStyle(Qt::SolidLine);
    painter.setPen(cursor_pen);

    if (_selecting) {
        // Shift origin +1 cell when dragging left/up so the box stays anchored on _cursorPos.
        const int cursor_adjust_x = (_selectingSize.width() < 0) ? 1 : 0;
        const int cursor_adjust_y = (_selectingSize.height() < 0) ? 1 : 0;

        painter.setBrush(QColor(149, 195, 244, 64));
        painter.drawRect(QRectF(
            static_cast<qreal>((_cursorPos.x() + cursor_adjust_x) * tile_pixel_width + kOffset),
            static_cast<qreal>((_cursorPos.y() + cursor_adjust_y) * tile_pixel_height + kOffset),
            static_cast<qreal>((_selectingSize.width() - cursor_adjust_x) * tile_pixel_width),
            static_cast<qreal>((_selectingSize.height() - cursor_adjust_y) * tile_pixel_height)));
    } else {
        const QRectF cursor_rect(
            static_cast<qreal>(_cursorPos.x() * tile_pixel_width + kOffset),
            static_cast<qreal>(_cursorPos.y() * tile_pixel_height + kOffset),
            static_cast<qreal>(tile_pixel_width),
            static_cast<qreal>(tile_pixel_height));
        if (_mode == TEXT_MODE) {
            // Draw a subtle box plus a prominent left-edge text caret so active text entry is unmistakable.
            QPen caret_box_pen(QColor(255, 200, 64, hasFocus() ? 220 : 120));
            caret_box_pen.setWidthF(1.0);
            caret_box_pen.setCosmetic(true);
            painter.setPen(caret_box_pen);
            painter.setBrush(QColor(255, 200, 64, hasFocus() ? 36 : 18));
            painter.drawRect(cursor_rect);

            QPen caret_bar_pen(QColor(255, 210, 64, 255));
            caret_bar_pen.setWidthF(hasFocus() ? 3.0 : 1.5);
            caret_bar_pen.setCosmetic(true);
            painter.setPen(caret_bar_pen);
            painter.drawLine(cursor_rect.topLeft(), cursor_rect.bottomLeft());
        } else {
            painter.setBrush(QColor(128, 0, 0, 0));
            painter.drawRect(cursor_rect);
        }
    }

    painter.restore();
    if (_displayMinimap) {
        paintMinimap(painter, *state);
    }
}

void MapWidget::mousePressEvent(QMouseEvent* event)
{
    event->accept();

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    if (event->button() == Qt::LeftButton && _displayMinimap) {
        const QRectF mini = minimapRect();
        if (!mini.isEmpty() && mini.contains(event->position())) {
            _draggingMinimap = true;
            panToMinimapPos(event->position());
            return;
        }
    }

    // Clicks on the desk area around the map (reachable through overscroll) must
    // never paint, fill, or move the cursor to an edge cell.
    const std::optional<QPoint> pressed_cell = cellAt(event->position());
    if (!pressed_cell.has_value()) {
        return;
    }
    const QPoint cell = *pressed_cell;

    if ((event->button() == Qt::LeftButton && (_mode == SELECT_MODE || _mode == TEXT_MODE))
        || event->button() == Qt::RightButton) {
        if ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0) {
            _selecting = true;
            _selectingSize = ComputeDragSelectionSize(_cursorPos, cell, _mapSize);
        } else {
            if (_selecting) {
                _selecting = false;
                _selectingSize = { 1, 1 };
            }
            _cursorPos = cell;
            if (_mode != TEXT_MODE || event->button() == Qt::RightButton) {
                state->setTileIndex(state->getTileIndexFromMap(_cursorPos));
            }
        }
        reportSelectionSize();
        update();
    } else if (event->button() == Qt::LeftButton && _mode == PAINT_MODE) {
        _cursorPos = cell;
        state->mapPaint(cell, state->getTileIndex(), _commandMergeable);
        _commandMergeable = true;
    } else if (event->button() == Qt::LeftButton && _mode == FILL_MODE) {
        _cursorPos = cell;
        state->mapFill(cell, state->getTileIndex());
    }
}

void MapWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    State* const state = _activeState.data();
    if (state == nullptr || _mode != TEXT_MODE || event->button() != Qt::LeftButton) {
        ViewportCanvas::mouseDoubleClickEvent(event);
        return;
    }

    const std::optional<QPoint> clicked_cell = cellAt(event->position());
    if (!clicked_cell.has_value()) {
        return;
    }

    const QPoint cell = *clicked_cell;
    const int space_code = static_cast<int>(ResolveTypedMapScreenCode(*state, 0x20U));
    if (state->getTileIndexFromMap(cell) == space_code) {
        _cursorPos = cell;
        _selecting = false;
        _selectingSize = { 1, 1 };
        reportSelectionSize();
        update();
        return;
    }

    // Select the contiguous non-space word on the clicked row.
    int start_x = cell.x();
    while (start_x > 0 && state->getTileIndexFromMap(QPoint(start_x - 1, cell.y())) != space_code) {
        --start_x;
    }
    int end_x = cell.x();
    while (end_x + 1 < _mapSize.width()
        && state->getTileIndexFromMap(QPoint(end_x + 1, cell.y())) != space_code) {
        ++end_x;
    }

    _cursorPos = QPoint(start_x, cell.y());
    _selecting = (end_x > start_x);
    _selectingSize = QSize(end_x - start_x + 1, 1);
    reportSelectionSize();
    update();
    event->accept();
}

void MapWidget::mouseMoveEvent(QMouseEvent* event)
{
    event->accept();

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    if (_draggingMinimap) {
        if ((event->buttons() & Qt::LeftButton) != 0) {
            panToMinimapPos(event->position());
        } else {
            _draggingMinimap = false;
        }
        return;
    }

    if (event->buttons() == Qt::NoButton) {
        const QRectF mini = minimapRect();
        const bool over_minimap = _displayMinimap && !mini.isEmpty() && mini.contains(event->position());
        const std::optional<QPoint> hovered_cell = over_minimap ? std::nullopt : cellAt(event->position());
        if (hovered_cell != _hoverCell) {
            _hoverCell = hovered_cell;
            update();
        }
        if (hovered_cell.has_value()) {
            MainWindow::getInstance()->showMessageOnStatusBar(
                MapCellStatusMessage(*state, *hovered_cell, _displayScreenGrid));
        }
        return;
    }

    const QPoint cell = clampedCellAt(event->position());

    if ((event->buttons() == Qt::LeftButton && (_mode == SELECT_MODE || _mode == TEXT_MODE))
        || event->buttons() == Qt::RightButton) {
        _selectingSize = ComputeDragSelectionSize(_cursorPos, cell, _mapSize);
        _selecting = true;
        reportSelectionSize();
        update();
    } else if (event->buttons() == Qt::LeftButton && _mode == PAINT_MODE) {
        _cursorPos = cell;
        state->mapPaint(cell, state->getTileIndex(), _commandMergeable);
        _commandMergeable = true;
    }
}

void MapWidget::mouseReleaseEvent(QMouseEvent* event)
{
    event->accept();
    _commandMergeable = false;
    _draggingMinimap = false;
}

void MapWidget::leaveEvent(QEvent* event)
{
    if (_hoverCell.has_value()) {
        _hoverCell.reset();
        update();
    }
    ViewportCanvas::leaveEvent(event);
}

void MapWidget::keyPressEvent(QKeyEvent* event)
{
    event->accept();

    State* state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    const QPoint old_cursor_pos = _cursorPos;
    const bool old_selecting = _selecting;
    const QSize old_selecting_size = _selectingSize;
    bool space_pressed = false;
    bool is_typing = false;
    bool cleared_selection = false;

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
    case Qt::Key_Backspace:
    case Qt::Key_Delete: {
        const int space_code = static_cast<int>(ResolveTypedMapScreenCode(*state, 0x20U));
        if (_selecting) {
            state->mapFillRect(selectedCellRect(), space_code);
            cleared_selection = true;
        } else {
            state->mapPaint(_cursorPos, space_code, false);
            if (event->key() == Qt::Key_Backspace) {
                cursor_delta = { -1, 0 };
            }
        }
        break;
    }
    case Qt::Key_Escape:
        if (_mode == TEXT_MODE) {
            emit modeChangeRequested(SELECT_MODE);
            return;
        }
        if (_selecting) {
            _selecting = false;
            _selectingSize = { 1, 1 };
            reportSelectionSize();
            update();
            return;
        }
        QWidget::keyPressEvent(event);
        return;
    case Qt::Key_Enter:
    case Qt::Key_Return:
        cursor_delta = { -_cursorPos.x(), +1 };
        break;
    case Qt::Key_Space:
        space_pressed = true;
        if (_mode != TEXT_MODE) {
            break;
        }
        Q_FALLTHROUGH();
    default: {
        if ((event->modifiers() & Qt::AltModifier) != 0
            && event->key() >= Qt::Key_0 && event->key() <= Qt::Key_9) {
            const int digit_value = event->key() - Qt::Key_0;
            _altValue = (_altValue == -1) ? digit_value : ((_altValue * 10 + digit_value) & 0xFFFF);
            break;
        }

        // Only Text mode accepts printable characters onto the map; other modes
        // let unmodified single letters bubble up to MainWindow tool shortcuts.
        if (_mode != TEXT_MODE || event->text().isEmpty()
            || (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) != 0) {
            QWidget::keyPressEvent(event);
            return;
        }

        const QByteArray latin1_bytes = event->text().toLatin1();
        if (latin1_bytes.isEmpty()) {
            return;
        }
        const quint8 ascii_code = static_cast<quint8>(static_cast<unsigned char>(latin1_bytes[0]));
        const quint8 screen_code = ResolveTypedMapScreenCode(*state, ascii_code);
        state->mapPaint(_cursorPos, static_cast<int>(screen_code), false);
        cursor_delta = { +1, 0 };
        is_typing = true;
        break;
    }
    }

    bool is_selecting = false;
    if (_mode == SELECT_MODE || _mode == TEXT_MODE) {
        is_selecting = ((event->modifiers() & Qt::ShiftModifier) != 0) && !is_typing && !cleared_selection;
    }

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
            std::clamp(_selectingSize.width(), -_cursorPos.x(), _mapSize.width() - _cursorPos.x()),
            std::clamp(_selectingSize.height(), -_cursorPos.y(), _mapSize.height() - _cursorPos.y()));
    } else {
        _cursorPos += cursor_delta;
        _cursorPos = QPoint(
            std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
            std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));

        MainWindow::getInstance()->showMessageOnStatusBar(
            MapCellStatusMessage(*state, _cursorPos, _displayScreenGrid));
    }
    _selecting = is_selecting;

    if (_mode == SELECT_MODE && _cursorPos != old_cursor_pos) {
        state->setTileIndex(state->getTileIndexFromMap(_cursorPos));
    }

    if (_cursorPos != old_cursor_pos || _selecting != old_selecting || _selectingSize != old_selecting_size) {
        ensureContentVisible(cellContentRect(_cursorPos));
        reportSelectionSize();
        update();
    }

    if ((_mode == PAINT_MODE || _mode == SELECT_MODE) && space_pressed) {
        state->mapPaint(_cursorPos, state->getTileIndex(), false);
    } else if (_mode == FILL_MODE && space_pressed) {
        state->mapFill(_cursorPos, state->getTileIndex());
    }
}

void MapWidget::keyReleaseEvent(QKeyEvent* event)
{
    event->accept();

    if (_altValue != -1 && (event->modifiers() & Qt::AltModifier) == 0) {
        if (State* state = _activeState.data()) {
            state->mapPaint(_cursorPos, _altValue, false);
            _cursorPos += { +1, 0 };
            _cursorPos = QPoint(
                std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
                std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
            ensureContentVisible(cellContentRect(_cursorPos));
        }
        _altValue = -1;
    }
}

std::optional<QPoint> MapWidget::cellAt(const QPointF& pos) const
{
    if (!isInsideContent(pos)) {
        return std::nullopt;
    }
    return clampedCellAt(pos);
}

QPoint MapWidget::clampedCellAt(const QPointF& pos) const
{
    const QPointF content_point = contentPointAt(pos);
    const qreal tile_pixel_width = static_cast<qreal>(std::max(1, _tileSize.width())) * 8.0;
    const qreal tile_pixel_height = static_cast<qreal>(std::max(1, _tileSize.height())) * 8.0;

    const int raw_col = static_cast<int>(std::floor((content_point.x() - kOffset) / tile_pixel_width));
    const int raw_row = static_cast<int>(std::floor((content_point.y() - kOffset) / tile_pixel_height));

    return QPoint(
        std::clamp(raw_col, 0, std::max(0, _mapSize.width() - 1)),
        std::clamp(raw_row, 0, std::max(0, _mapSize.height() - 1)));
}

QRectF MapWidget::cellContentRect(const QPoint& cell) const
{
    const qreal tile_pixel_width = static_cast<qreal>(std::max(1, _tileSize.width())) * 8.0;
    const qreal tile_pixel_height = static_cast<qreal>(std::max(1, _tileSize.height())) * 8.0;
    return QRectF(
        static_cast<qreal>(cell.x()) * tile_pixel_width + kOffset,
        static_cast<qreal>(cell.y()) * tile_pixel_height + kOffset,
        tile_pixel_width,
        tile_pixel_height);
}

void MapWidget::reportSelectionSize()
{
    // A 1x1 "selection" is just the cursor; report it as no selection.
    const QSize selection_size = _selecting ? selectedCellRect().size() : QSize();
    if (selection_size == _reportedSelectionSize) {
        return;
    }
    _reportedSelectionSize = selection_size;
    emit selectionSizeChanged(selection_size);
}

QRectF MapWidget::minimapRect() const
{
    const QSizeF content = contentSize();
    if (!_displayMinimap || content.isEmpty()
        || width() < kMinimapMinCanvasWidth || height() < kMinimapMinCanvasHeight) {
        return QRectF();
    }

    const qreal scale = std::min(kMinimapMaxWidth / content.width(), kMinimapMaxHeight / content.height());
    const qreal mini_w = std::max(24.0, content.width() * scale);
    const qreal mini_h = std::max(16.0, content.height() * scale);
    return QRectF(
        static_cast<qreal>(width()) - mini_w - kMinimapMarginPx,
        static_cast<qreal>(height()) - mini_h - kMinimapMarginPx,
        mini_w,
        mini_h);
}

void MapWidget::syncMinimapImage(const State& state)
{
    const int map_w = std::max(1, _mapSize.width());
    const int map_h = std::max(1, _mapSize.height());
    const int thumb_w = std::min(map_w, static_cast<int>(kMinimapMaxWidth));
    const int thumb_h = std::min(map_h, static_cast<int>(kMinimapMaxHeight));
    if (!_minimapDirty && _minimapImage.width() == thumb_w && _minimapImage.height() == thumb_h) {
        return;
    }

    _minimapImage = QImage(thumb_w, thumb_h, QImage::Format_ARGB32);
    if (_minimapImage.isNull()) {
        return;
    }

    const bool use_per_char_colors = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
    const QRgb bg_rgb = Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND)).rgb();

    // Sample one representative pixel per minimap pixel in O(thumb_w * thumb_h)
    // without allocating or touching `_atlasCache`, preserving exact VIC-II colors
    // across all five display modes (including Bitmap PER_CHAR).
    for (int ty = 0; ty < thumb_h; ++ty) {
        const int cell_y = std::clamp((ty * map_h) / thumb_h, 0, map_h - 1);
        QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(_minimapImage.scanLine(ty)));
        for (int tx = 0; tx < thumb_w; ++tx) {
            const int cell_x = std::clamp((tx * map_w) / thumb_w, 0, map_w - 1);
            const QPoint cell(cell_x, cell_y);
            const int tile_index = state.getTileIndexFromMap(cell);
            scanline[tx] = SampleTileCenterPixel(state, tile_index, cell, use_per_char_colors, bg_rgb);
        }
    }
    _minimapDirty = false;
}

void MapWidget::paintMinimap(QPainter& painter, const State& state)
{
    const QRectF mini = minimapRect();
    const QSizeF content = contentSize();
    if (mini.isEmpty() || content.isEmpty()) {
        return;
    }

    syncMinimapImage(state);

    painter.save();
    // Backdrop frame around the minimap.
    painter.setPen(QPen(QColor(255, 255, 255, 90), 1.0));
    painter.setBrush(QColor(16, 16, 20, 210));
    painter.drawRoundedRect(mini.adjusted(-3.0, -3.0, 3.0, 3.0), 3.0, 3.0);

    painter.drawImage(mini, _minimapImage);

    // Draw screen-grid dividers inside the minimap when enabled.
    if (_displayScreenGrid) {
        painter.setPen(QPen(QColor(255, 200, 64, 150), 1.0));
        for (qreal sx = kC64ScreenWidthPx; sx < content.width(); sx += kC64ScreenWidthPx) {
            const qreal px = mini.left() + (sx / content.width()) * mini.width();
            painter.drawLine(QPointF(px, mini.top()), QPointF(px, mini.bottom()));
        }
        for (qreal sy = kC64ScreenHeightPx; sy < content.height(); sy += kC64ScreenHeightPx) {
            const qreal py = mini.top() + (sy / content.height()) * mini.height();
            painter.drawLine(QPointF(mini.left(), py), QPointF(mini.right(), py));
        }
    }

    // Highlight the visible viewport rectangle clipped to the minimap bounds.
    const QRectF visible = visibleContentRect();
    const QRectF view_mini(
        mini.left() + (visible.left() / content.width()) * mini.width(),
        mini.top() + (visible.top() / content.height()) * mini.height(),
        (visible.width() / content.width()) * mini.width(),
        (visible.height() / content.height()) * mini.height());
    const QRectF clipped_view = view_mini.intersected(mini);
    if (!clipped_view.isEmpty()) {
        painter.setPen(QPen(QColor(149, 195, 244, 245), 1.5));
        painter.setBrush(QColor(149, 195, 244, 48));
        painter.drawRect(clipped_view);
    }
    painter.restore();
}

void MapWidget::panToMinimapPos(const QPointF& screen_pos)
{
    const QRectF mini = minimapRect();
    const QSizeF content = contentSize();
    if (mini.isEmpty() || content.isEmpty()) {
        return;
    }

    const qreal norm_x = std::clamp((screen_pos.x() - mini.left()) / mini.width(), 0.0, 1.0);
    const qreal norm_y = std::clamp((screen_pos.y() - mini.top()) / mini.height(), 0.0, 1.0);
    centerOnContentPoint(QPointF(norm_x * content.width(), norm_y * content.height()));
}
