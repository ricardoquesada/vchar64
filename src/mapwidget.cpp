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

#include "mapwidget.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QBrush>
#include <QByteArray>
#include <QChar>
#include <QColor>
#include <QEvent>
#include <QFont>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QKeyEvent>
#include <QLatin1Char>
#include <QMouseEvent>
#include <QObject>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QRgb>
#include <QScopedValueRollback>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QTimer>
#include <QUndoStack>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "canvaspainting.h"
#include "core/animation.h"
#include "core/crtfilter.h"
#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "core/indexformat.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/terrainset.h"
#include "core/tileatlascache.h"
#include "core/tilestamp.h"
#include "mainwindow.h"
#include "palette.h"
#include "preferences.h"
#include "state.h"
#include "utils.h"
#include "viewportcanvas.h"

namespace {

// Standard C64 screen dimensions in C64 pixels (40x25 characters).
constexpr qreal kC64ScreenWidthPx = 320.0;
constexpr qreal kC64ScreenHeightPx = 200.0;
// Minimap overlay sizing (logical px).
constexpr qreal kMinimapMaxWidth = 180.0;
constexpr qreal kMinimapMaxHeight = 120.0;
constexpr qreal kMinimapMarginPx = 12.0;
constexpr int kMinimapMinCanvasWidth = 280;
constexpr int kMinimapMinCanvasHeight = 200;
// Suppress tile/screen grid lines when spacing drops below 4 screen pixels.
constexpr qreal kMinGridSpacingScreenPx = 4.0;
// Cap per-subchar QPainter::fillRect calls in Material Vision; above this
// threshold (or when zoomed out), downsample in O(viewport_pixels).
constexpr int64_t kMaxMaterialVisionSubchars = 16384;
// Cap per-cell direct QPainter draws for RECT_MODE drag previews, multi-tile
// stamp hover previews, and highlighted-cell overlays; above this threshold
// (or when zoomed out), fall back to a translucent rect or downsampled buffer.
constexpr int64_t kMaxRectPreviewGhostCells = 4096;
// Maximum scratch-buffer width or height (pixels) for downsampled highlight
// overlays.
constexpr int kMaxHighlightScratchDimensionPx = 2048;

// Minimum screen-space room pixel size required to draw clickable `R{N}` badges.
constexpr qreal kMinRoomBadgeWidthScreenPx = 36.0;
constexpr qreal kMinRoomBadgeHeightScreenPx = 24.0;

// Builds an inclusive cell rectangle spanning both endpoints `a` and `b`
// regardless of drag direction (avoiding `QRect(a, b).normalized()`, which
// shifts reversed inclusive endpoints by +/-1 and shrinks or empties the rect).
[[nodiscard]] QRect InclusiveCellRect(const QPoint& a, const QPoint& b) noexcept
{
    return QRect(
        QPoint(std::min(a.x(), b.x()), std::min(a.y(), b.y())),
        QPoint(std::max(a.x(), b.x()), std::max(a.y(), b.y())));
}

// Returns the content-space (C64 px) rectangle for a Room Grid `R{N}` badge
// (or `R{N} · B{K}` when overridden) so `paintRoomGrid()` and `roomBadgeAt()`
// share identical geometry.
[[nodiscard]] QRectF RoomBadgeContentRect(
    int room_x,
    int room_y,
    qreal room_width_px,
    qreal room_height_px,
    bool has_custom_colors,
    bool has_custom_bank) noexcept
{
    const qreal base_width = has_custom_bank ? 44.0 : 22.0;
    const qreal swatch_width = has_custom_colors ? 14.0 : 0.0;
    return QRectF(
        static_cast<qreal>(room_x) * room_width_px + 2.0,
        static_cast<qreal>(room_y) * room_height_px + 2.0,
        base_width + swatch_width,
        10.0);
}

// Formats a concise bank label such as `"Bank 1 (Underground)"` or `"Bank 0"`.
[[nodiscard]] QString FormatBankLabelForStatus(const State& state, int bank_index)
{
    const QString custom_name = state.rawBankName(bank_index);
    return custom_name.isEmpty()
        ? MapWidget::tr("Bank %1").arg(bank_index)
        : MapWidget::tr("Bank %1 (%2)").arg(bank_index).arg(custom_name);
}

// Formats status-bar text for a map cell, e.g. "x: 12, y: 5 | Tile: 17 ($11)",
// optionally prefixed with "Room: R37 · Bank 1 (Underground) | " when Room Grid
// or multi-bank mode is active and "Screen (sx, sy) | " when the 40x25 Screen
// Grid is visible.
[[nodiscard]] QString MapCellStatusMessage(const State& state, const QPoint& cell, bool include_screen_coords)
{
    QString prefix;
    const int room_index = state.roomIndexForCell(cell);
    const bool show_bank = (state.bankCount() > 1);
    const int cell_bank = show_bank ? state.effectiveBankForCell(cell) : 0;
    if (room_index >= 0) {
        const bool has_custom_colors = (state.roomColorOverride(-1, room_index) != nullptr);
        QString room_part = has_custom_colors
            ? MapWidget::tr("Room: R%1 (Custom)").arg(room_index)
            : MapWidget::tr("Room: R%1").arg(room_index);
        if (show_bank) {
            room_part += QStringLiteral(" · ") + FormatBankLabelForStatus(state, cell_bank);
        }
        prefix += room_part + QStringLiteral(" | ");
    } else if (show_bank) {
        prefix += FormatBankLabelForStatus(state, cell_bank) + QStringLiteral(" | ");
    }
    if (include_screen_coords) {
        const QSize tile_size = state.tilePropertiesForBank(cell_bank).size;
        const int char_x = cell.x() * std::max(1, tile_size.width());
        const int char_y = cell.y() * std::max(1, tile_size.height());
        prefix += MapWidget::tr("Screen (%1, %2) | ").arg(char_x / 40).arg(char_y / 25);
    }

    const int tile_index = state.getTileIndexFromMap(cell);
    QString tile_label = vchar64::formatIndexDecHex(tile_index);
    const QString tile_name = show_bank
        ? state.getTileNameInBank(cell_bank, tile_index)
        : state.getTileName(tile_index);
    if (!tile_name.isEmpty()) {
        tile_label += QStringLiteral(" \"%1\"").arg(tile_name);
    }
    const uint8_t tile_tag = show_bank
        ? state.getTileTagInBank(cell_bank, tile_index)
        : state.getTileTag(tile_index);
    QString tag_suffix = (tile_tag != 0U)
        ? MapWidget::tr(" | Tag: %1").arg(static_cast<int>(tile_tag))
        : QString();

    const vchar64::MapEntityLayer& entity_layer = state.entityLayer();
    for (const vchar64::MapEntity& entity : entity_layer.entities) {
        if (static_cast<int>(entity.x) == cell.x() && static_cast<int>(entity.y) == cell.y()) {
            const vchar64::EntityType* const entity_type = state.findEntityType(entity.typeId);
            const QString type_name = (entity_type != nullptr && !entity_type->name.isEmpty())
                ? entity_type->name
                : QStringLiteral("$%1").arg(static_cast<int>(entity.typeId), 2, 16, QLatin1Char('0'));
            tag_suffix += MapWidget::tr(" | Entity: %1").arg(type_name);
            break;
        }
    }
    for (const vchar64::MapTriggerZone& zone : entity_layer.zones) {
        if (zone.rect().contains(cell)) {
            const QString zone_label = zone.name.isEmpty()
                ? QStringLiteral("Z#%1").arg(static_cast<int>(zone.tag))
                : zone.name;
            tag_suffix += MapWidget::tr(" | Zone: %1").arg(zone_label);
            break;
        }
    }

    const State::CharacterMode cell_mode = state.characterModeForBank(cell_bank);
    const State::ForegroundColorMode foreground_mode = state.foregroundColorModeForBank(cell_bank);
    if (State::isBitmapMode(cell_mode)) {
        int vmx_hi = 0;
        int vmx_lo = 0;
        int cmx_lo = 0;
        if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR) {
            const int screen_color = state.getScreenColorFromMap(cell);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
            cmx_lo = state.getColorFromMap(cell);
        } else if (foreground_mode == State::FOREGROUND_COLOR_PER_TILE) {
            const uint8_t screen_color = state.getScreenColorForTileInBank(cell_bank, tile_index);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
            cmx_lo = state.getColorForTileInBank(cell_bank, tile_index);
        } else if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            const int lead_char = std::max(0, state.getTileCharIndexForBank(cell_bank, tile_index, 0, 0));
            const uint8_t screen_color = state.getScreenColorForCharInBank(cell_bank, lead_char);
            vmx_hi = static_cast<int>((static_cast<unsigned int>(screen_color) >> 4U) & 0x0FU);
            vmx_lo = static_cast<int>(static_cast<unsigned int>(screen_color) & 0x0FU);
            cmx_lo = state.getColorForCharInBank(cell_bank, lead_char);
        } else {
            vmx_hi = state.getGlobalColorForPen(State::PEN_MULTICOLOR1);
            vmx_lo = state.getGlobalColorForPen(State::PEN_MULTICOLOR2);
            cmx_lo = state.getGlobalColorForPen(State::PEN_FOREGROUND);
        }

        if (cell_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR) {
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

    if (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR) {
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

// Translates an ASCII character to a map screen code for `cell_bank`,
// preserving the currently selected tile's 2-bit background bank (bits 7..6)
// when ECM is active and folding uppercase C64 Lower/Upper screen codes
// (65..90) onto 1..26 for compact <= 64-tile fonts.
[[nodiscard]] quint8 ResolveTypedMapScreenCode(const State& state, quint8 ascii_code, int cell_bank)
{
    quint8 screen_code = utilsAsciiToScreenCode(&state, ascii_code);
    if (state.characterModeForBank(cell_bank) == State::CHARACTER_MODE_EXTENDED_COLOR) {
        const int bank_source = state.isArbitraryTileLayoutForBank(cell_bank)
            ? state.getCharIndex()
            : state.getTileIndex();
        const quint8 background_bank_bits = static_cast<quint8>(static_cast<unsigned int>(bank_source) & 0xC0U);
        screen_code = static_cast<quint8>((screen_code & 0x3FU) | background_bank_bits);
    } else if (state.getKeyboardMapping() == State::KEYBOARD_MAPPING_C64
        && state.keyMapConfig().preset == vchar64::KeyMapPreset::kC64LowerScreen
        && state.maxTilesForBank(cell_bank) <= 64
        && screen_code >= 65U && screen_code <= 90U) {
        screen_code = static_cast<quint8>(screen_code - 64U);
    }
    return screen_code;
}

// Ensures the active editing bank matches `cell`'s effective bank on the active
// map before interactive map editing or right-click eyedropper picking. Guards
// `syncing_tile_from_stamp` so bank-switch clamping of `State::_tileIndex` does
// not overwrite an active brush stamp in `MapWidget::onTileIndexUpdated()`.
void SyncActiveBankForMapCell(State& state, const QPoint& cell, bool& syncing_tile_from_stamp)
{
    const int target_bank = state.effectiveBankForCell(cell);
    if (state.activeBankIndex() != target_bank) {
        const QScopedValueRollback<bool> sync_guard(syncing_tile_from_stamp, true);
        state.setActiveBankIndex(target_bank);
    }
}

// Updates `state`'s active Room Grid room while guarding
// `syncing_tile_from_stamp` so an implicit room-bank switch never wipes an
// active multi-tile or cross-bank brush stamp.
void SyncActiveRoomIndex(State& state, int room_index, bool& syncing_tile_from_stamp)
{
    if (state.activeRoomIndex() != room_index) {
        const QScopedValueRollback<bool> sync_guard(syncing_tile_from_stamp, true);
        state.setActiveRoomIndex(room_index);
    }
}

// Per-frame cache key for rendered 8x8 pixel-cycled character glyphs in
// `MapWidget::paintCycledCharsetOverlay()`.
struct CycledGlyphCacheKey {
    int bank_index = 0;
    int room_index = -1;
    int char_index = 0;
    int tile_index = -1;
    int cell_fg = -1;
    int cell_screen_color = -1;

    [[nodiscard]] bool operator==(const CycledGlyphCacheKey& other) const noexcept = default;
};

struct CycledGlyphCacheKeyHash {
    [[nodiscard]] size_t operator()(const CycledGlyphCacheKey& key) const noexcept
    {
        size_t hash_value = static_cast<size_t>(static_cast<uint32_t>(key.bank_index));
        hash_value = (hash_value * 1315423911U) ^ static_cast<size_t>(static_cast<uint32_t>(key.room_index));
        hash_value = (hash_value * 1315423911U) ^ static_cast<size_t>(static_cast<uint32_t>(key.char_index));
        hash_value = (hash_value * 1315423911U) ^ static_cast<size_t>(static_cast<uint32_t>(key.tile_index));
        hash_value = (hash_value * 1315423911U) ^ static_cast<size_t>(static_cast<uint32_t>(key.cell_fg));
        hash_value = (hash_value * 1315423911U) ^ static_cast<size_t>(static_cast<uint32_t>(key.cell_screen_color));
        return hash_value;
    }
};

// Builds a single-cell `State::MapCellEdit` for `coord` with `tile_index`,
// populating per-char `$D800` and bitmap screen colors from optional stamp
// overrides or `state`'s active pens when in per-char foreground mode.
[[nodiscard]] State::MapCellEdit MakeCellEdit(
    const State& state,
    const QPoint& coord,
    uint16_t tile_index,
    std::optional<uint8_t> stamp_color = std::nullopt,
    std::optional<uint8_t> stamp_screen_color = std::nullopt)
{
    State::MapCellEdit edit;
    edit.coord = coord;
    edit.tile = tile_index;
    const bool per_char = (state.foregroundColorModeForMap() == State::FOREGROUND_COLOR_PER_CHAR);
    if (per_char) {
        edit.applyColor = true;
        edit.color = stamp_color.has_value()
            ? static_cast<uint8_t>(*stamp_color & 0x0FU)
            : static_cast<uint8_t>(state.getGlobalColorForPen(State::PEN_FOREGROUND) & 0x0F);
        if (state.isBitmapModeForMap()) {
            edit.applyScreenColor = true;
            if (stamp_screen_color.has_value()) {
                edit.screenColor = *stamp_screen_color;
            } else {
                const unsigned int high_nibble = static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)) & 0x0FU;
                const unsigned int low_nibble = static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)) & 0x0FU;
                edit.screenColor = static_cast<uint8_t>((high_nibble << 4U) | low_nibble);
            }
        }
    }
    return edit;
}

} // namespace

MapWidget::MapWidget(QWidget* parent)
    : ViewportCanvas(parent)
{
    setCursor(Qt::ArrowCursor);
    connect(&_animTimer, &QTimer::timeout, this, [this]() {
        ++_animFrameTick;
        if (const State* const state = _activeState.data(); state != nullptr && state->hasAnimations()) {
            update();
        }
    });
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

void MapWidget::enableMaterialVision(bool enabled)
{
    if (_displayMaterialVision != enabled) {
        _displayMaterialVision = enabled;
        update();
    }
}

void MapWidget::enableDisplayEntities(bool enabled)
{
    if (_displayEntities != enabled) {
        _displayEntities = enabled;
        update();
    }
}

void MapWidget::enableCrtPreview(bool enabled)
{
    if (_displayCrtPreview != enabled) {
        _displayCrtPreview = enabled;
        update();
    }
}

void MapWidget::setAnimationPlaying(bool playing)
{
    if (_animationPlaying == playing) {
        return;
    }
    _animationPlaying = playing;
    if (_animationPlaying) {
        _animFrameTick = 0ULL;
        if (_activeState != nullptr) {
            _animTimer.start(
                vchar64::VideoStandardFrameIntervalMs(_activeState->animationSet().videoStandard));
        }
    } else {
        _animTimer.stop();
        _animFrameTick = 0ULL;
        _animatedTileLutsByBank.clear();
        _animatedTileLutsByBank.shrink_to_fit();
        _animatedTileResolvedMasksByBank.clear();
        _animatedTileResolvedMasksByBank.shrink_to_fit();
    }
    update();
}

void MapWidget::setMode(MapMode mode)
{
    if (_mode != mode) {
        _mode = mode;
        _draggingContent = false;
        _capturingStamp = false;
        _stampCaptureButton = Qt::NoButton;
        _draggingRect = false;
        _draggingZone = false;
        _lastPaintedCell = QPoint(-1, -1);
        _commandMergeable = false;
        if (_mode != SELECT_MODE && _mode != TEXT_MODE && _selection.active) {
            _selection.clear();
        }
        update();
    }

    applyModeCursor();
    reportSelectionSize();
}

void MapWidget::setActiveStamp(const vchar64::TileStamp& stamp)
{
    if (!stamp.isValid()) {
        return;
    }
    _activeStamp = stamp;
    if (State* const state = _activeState.data()) {
        _activeStamp.clampTiles(state->maxTilesAcrossBanks());
        if (!_activeStamp.tiles.empty() && state->getTileIndex() != static_cast<int>(_activeStamp.tiles[0])) {
            const QScopedValueRollback<bool> sync_guard(_syncingTileFromStamp, true);
            state->setTileIndex(static_cast<int>(_activeStamp.tiles[0]));
        }
    }
    update();
}

void MapWidget::setRandomStampMode(bool enabled)
{
    if (_randomStampMode != enabled) {
        _randomStampMode = enabled;
        update();
    }
}

void MapWidget::storeStampSlot(int slot_index)
{
    if (slot_index < 0 || slot_index >= vchar64::StampMemory::kSlotCount) {
        return;
    }
    vchar64::TileStamp to_store = _activeStamp;
    if (const State* const state = _activeState.data()) {
        if (_mode == SELECT_MODE && _selection.active) {
            to_store = captureMapStamp(*state, selectedCellRect());
        } else if (!to_store.isValid()) {
            to_store = vchar64::TileStamp::fromSingleTile(
                static_cast<uint16_t>(std::max(0, state->getTileIndex())));
        }
    }
    if (!to_store.isValid()) {
        return;
    }
    _stampMemory.store(slot_index, to_store);
    MainWindow::getInstance()->showMessageOnStatusBar(
        tr("Stored %1x%2 stamp in slot %3")
            .arg(to_store.width)
            .arg(to_store.height)
            .arg(slot_index + 1));
}

bool MapWidget::recallStampSlot(int slot_index)
{
    const vchar64::TileStamp* const stored = _stampMemory.recall(slot_index);
    if (stored == nullptr) {
        MainWindow::getInstance()->showMessageOnStatusBar(
            tr("Stamp slot %1 is empty").arg(slot_index + 1));
        return false;
    }
    setActiveStamp(*stored);
    if (_mode == SELECT_MODE) {
        emit modeChangeRequested(PAINT_MODE);
    }
    MainWindow::getInstance()->showMessageOnStatusBar(
        tr("Recalled %1x%2 stamp from slot %3")
            .arg(stored->width)
            .arg(stored->height)
            .arg(slot_index + 1));
    return true;
}

void MapWidget::setActiveTerrain(int terrain_set_index, uint8_t terrain_id)
{
    _activeTerrainSetIndex = (terrain_set_index < 0) ? -1 : terrain_set_index;
    _activeTerrainId = (terrain_set_index < 0) ? uint8_t { 0U } : terrain_id;
    update();
}

void MapWidget::setHighlightedCells(std::vector<QPoint> cells)
{
    _highlightedCells = std::move(cells);
    if (!_highlightedCells.empty()) {
        ensureContentVisible(cellContentRect(_highlightedCells.front()));
    }
    update();
}

void MapWidget::clearHighlightedCells()
{
    if (!_highlightedCells.empty()) {
        _highlightedCells.clear();
        update();
    }
}

int MapWidget::selectSameTile(int tile_index)
{
    const State* const state = _activeState.data();
    if (state == nullptr) {
        return 0;
    }
    const int target_tile = (tile_index >= 0) ? tile_index : state->getTileIndex();
    std::vector<QPoint> matches = state->findTileUsagesInMap(target_tile);
    const int count = static_cast<int>(matches.size());
    setHighlightedCells(std::move(matches));
    return count;
}

QRect MapWidget::selectedCellRect() const noexcept
{
    return _selection.normalizedRect(_cursorPos);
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

int MapWidget::currentRoomIndex() const noexcept
{
    const State* const state = _activeState.data();
    if (state == nullptr) {
        return -1;
    }
    return state->roomIndexForCell(_cursorPos);
}

bool MapWidget::selectRoom(int room_index, bool center_viewport)
{
    State* const state = _activeState.data();
    if (state == nullptr) {
        return false;
    }
    const QRect room_rect = state->roomRect(room_index);
    if (!room_rect.isValid()) {
        return false;
    }
    if (_mode != SELECT_MODE) {
        emit modeChangeRequested(SELECT_MODE);
        if (_mode != SELECT_MODE) {
            setMode(SELECT_MODE);
        }
    }
    _cursorPos = room_rect.topLeft();
    _selection.active = true;
    _selection.size = room_rect.size();
    SyncActiveRoomIndex(*state, room_index, _syncingTileFromStamp);
    reportSelectionSize();
    if (center_viewport) {
        const int tile_pixel_width = std::max(1, _tileSize.width()) * 8;
        const int tile_pixel_height = std::max(1, _tileSize.height()) * 8;
        const QRectF room_content_rect(
            static_cast<qreal>(room_rect.x() * tile_pixel_width),
            static_cast<qreal>(room_rect.y() * tile_pixel_height),
            static_cast<qreal>(room_rect.width() * tile_pixel_width),
            static_cast<qreal>(room_rect.height() * tile_pixel_height));
        centerOnContentPoint(room_content_rect.center());
    }
    update();
    return true;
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
        _animTimer.stop();
        _atlasCache.clear();
        _tileScratchBuffer = QImage { };
        _tileMicroScratchBuffer = QImage { };
        _zoomedOutScratchBuffer = QImage { };
        _crtScratchBuffer = QImage { };
        _animatedTileLutsByBank.clear();
        _animatedTileLutsByBank.shrink_to_fit();
        _animatedTileResolvedMasksByBank.clear();
        _animatedTileResolvedMasksByBank.shrink_to_fit();
    } else {
        _atlasCache.markAllDirty();
        if (_animationPlaying) {
            const int interval_ms = vchar64::VideoStandardFrameIntervalMs(
                state->animationSet().videoStandard);
            if (_animTimer.isActive()) {
                _animTimer.setInterval(interval_ms);
            } else {
                _animTimer.start(interval_ms);
            }
        }
    }
    _minimapDirty = true;
    _minimapPaletteIndex = -1;
    _draggingMinimap = false;
    _draggingContent = false;
    _capturingStamp = false;
    _stampCaptureButton = Qt::NoButton;
    _draggingRect = false;
    _draggingZone = false;
    _lastPaintedCell = QPoint(-1, -1);
    _lastPaintAnchor.reset();
    _hoverCell.reset();
    _highlightedCells.clear();
    _commandMergeable = false;
    _altValue = -1;
    _activeStamp = (state != nullptr)
        ? vchar64::TileStamp::fromSingleTile(static_cast<uint16_t>(std::max(0, state->getTileIndex())))
        : vchar64::TileStamp::fromSingleTile(0U);

    if (state != nullptr) {
        _tileSize = state->tilePropertiesForMap().size;
        _mapSize = state->getMapSize();
        _cursorPos = QPoint(
            std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
            std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
        _selection.clear();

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

    _tileSize = state->tilePropertiesForMap().size;
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    notifyContentSizeChanged();
    update();
}

void MapWidget::onTileCompositionUpdated(int tile_index)
{
    const State* const state = _activeState.data();
    if (state == nullptr || state->activeBankIndex() == state->mapBankIndex()) {
        if (tile_index < 0) {
            _atlasCache.markAllDirty();
        } else {
            _atlasCache.markTileDirty(tile_index);
        }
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

    _draggingMinimap = false;
    _draggingContent = false;
    _capturingStamp = false;
    _stampCaptureButton = Qt::NoButton;
    _draggingRect = false;
    _draggingZone = false;
    _lastPaintedCell = QPoint(-1, -1);
    _lastPaintAnchor.reset();
    _highlightedCells.clear();
    _commandMergeable = false;
    _mapSize = state->getMapSize();
    _cursorPos = QPoint(
        std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
        std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
    _selection.clear();
    _minimapDirty = true;
    notifyContentSizeChanged();
    reportSelectionSize();
    update();
}

void MapWidget::onMapIndexUpdated(int map_index)
{
    Q_UNUSED(map_index)
    // Reset transient drag/selection state on map switch and refresh map-bank
    // tile geometry so camera bounds immediately match heterogeneous map banks.
    _draggingMinimap = false;
    _draggingContent = false;
    _capturingStamp = false;
    _stampCaptureButton = Qt::NoButton;
    _draggingRect = false;
    _draggingZone = false;
    _lastPaintedCell = QPoint(-1, -1);
    _lastPaintAnchor.reset();
    _highlightedCells.clear();
    _commandMergeable = false;
    _altValue = -1;
    _selection.clear();
    if (const State* const state = _activeState.data()) {
        _mapSize = state->getMapSize();
        _tileSize = state->tilePropertiesForMap().size;
        _cursorPos = QPoint(
            std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
            std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
        notifyContentSizeChanged();
    }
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
        && state->foregroundColorModeForMap() == State::FOREGROUND_COLOR_PER_CHAR) {
        update();
        return;
    }
    // In `One Per Tile` and `One Per Char (Def)` modes, actual color edits emit
    // targeted `tileColorUpdated()` / `charColorUpdated()` signals; skip full
    // atlas thrashing when tile/char selection refreshes the Color Dock.
    if (state != nullptr
        && (state->foregroundColorModeForMap() == State::FOREGROUND_COLOR_PER_TILE
            || state->foregroundColorModeForMap() == State::FOREGROUND_COLOR_PER_CHAR_DEF)
        && (pen == State::PEN_FOREGROUND
            || (state->isBitmapModeForMap()
                && (pen == State::PEN_MULTICOLOR1 || pen == State::PEN_MULTICOLOR2)))) {
        update();
        return;
    }

    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onTileColorUpdated(int tile_index)
{
    const State* const state = _activeState.data();
    if (state == nullptr || state->activeBankIndex() == state->mapBankIndex()) {
        if (tile_index < 0) {
            _atlasCache.markAllDirty();
        } else {
            _atlasCache.markTileDirty(tile_index);
        }
    }
    _minimapDirty = true;
    update();
}

void MapWidget::onCharColorUpdated(int char_index)
{
    const State* const state = _activeState.data();
    if (state == nullptr) {
        return;
    }

    if (state->activeBankIndex() == state->mapBankIndex()) {
        if (char_index < 0) {
            _atlasCache.markAllDirty();
        } else {
            _atlasCache.markTilesDirtyForChars(char_index, 1, *state);
        }
    }
    _minimapDirty = true;
    update();
}

void MapWidget::onCharMaterialUpdated(int char_index)
{
    Q_UNUSED(char_index)
    if (_displayMaterialVision) {
        update();
    }
}

void MapWidget::onMaterialPaletteUpdated()
{
    if (_displayMaterialVision) {
        update();
    }
}

void MapWidget::onRoomGridUpdated()
{
    _minimapDirty = true;
    update();
}

void MapWidget::onRoomColorOverridesUpdated(int map_index)
{
    if (_activeState != nullptr && (map_index < 0 || map_index == _activeState->getMapIndex())) {
        _minimapDirty = true;
        update();
    }
}

void MapWidget::onCharsetBanksUpdated()
{
    if (const State* const state = _activeState.data()) {
        const QSize next_tile_size = state->tilePropertiesForMap().size;
        if (_tileSize != next_tile_size) {
            _tileSize = next_tile_size;
            notifyContentSizeChanged();
        }
    }
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
}

void MapWidget::onActiveBankChanged(int bank_index)
{
    Q_UNUSED(bank_index);
    if (const State* const state = _activeState.data()) {
        const QSize next_tile_size = state->tilePropertiesForMap().size;
        if (_tileSize != next_tile_size) {
            _tileSize = next_tile_size;
            notifyContentSizeChanged();
        }
    }
    _minimapDirty = true;
    update();
}

void MapWidget::onEntityLayerUpdated()
{
    update();
}

void MapWidget::onAnimationsUpdated()
{
    if (_animationPlaying && _activeState != nullptr) {
        _animTimer.setInterval(
            vchar64::VideoStandardFrameIntervalMs(_activeState->animationSet().videoStandard));
    }
    update();
}

void MapWidget::onTileUpdated(int tile_index)
{
    const State* const state = _activeState.data();
    if (state == nullptr || state->activeBankIndex() == state->mapBankIndex()) {
        _atlasCache.markTileDirty(tile_index);
    }
    _minimapDirty = true;
    update();
}

void MapWidget::onTileIndexUpdated(int tile_index)
{
    if (!_syncingTileFromStamp) {
        _activeStamp = vchar64::TileStamp::fromSingleTile(
            static_cast<uint16_t>(std::max(0, tile_index)));
    }
    if ((_mode == PAINT_MODE || _mode == RECT_MODE || _mode == FILL_MODE) && _hoverCell.has_value()) {
        update();
    }
}

void MapWidget::onBytesUpdated(int pos, int count)
{
    State* state = _activeState.data();
    if (state == nullptr || count <= 0) {
        return;
    }

    if (state->activeBankIndex() == state->mapBankIndex()) {
        const int max_char = std::max(0, state->activeCharCount() - 1);
        const int first_char = std::clamp(pos / 8, 0, max_char);
        const int last_char = std::clamp((pos + count - 1) / 8, 0, max_char);
        _atlasCache.markTilesDirtyForChars(first_char, last_char - first_char + 1, *state);
    }
    _minimapDirty = true;
    update();
}

void MapWidget::onCharsetUpdated()
{
    _atlasCache.markAllDirty();
    _minimapDirty = true;
    update();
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

    const int map_bank = state->mapBankIndex();
    const bool use_per_char_colors = (state->foregroundColorModeForMap() == State::FOREGROUND_COLOR_PER_CHAR);
    const bool use_bitmap_per_char = state->isBitmapModeForMap() && use_per_char_colors;
    bool use_direct_viewport = use_bitmap_per_char
        || !TileAtlasCache::canCacheAtlas(*state, use_per_char_colors, map_bank);
    if (!use_direct_viewport) {
        _atlasCache.sync(*state, -1, map_bank);
        if (_atlasCache.atlasImage().isNull()) {
            use_direct_viewport = true;
        }
    } else {
        // Direct viewport and minimap both bypass the atlas; reclaim any stale buffers.
        _atlasCache.clear();
    }

    const QSize map_size = state->getMapSize();
    _mapSize = map_size;

    const State::TileProperties tile_properties = state->tilePropertiesForMap();
    if (_tileSize != tile_properties.size) {
        _tileSize = tile_properties.size;
        notifyContentSizeChanged();
    }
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
    // once an 8x8 character shrinks to at most 1 screen pixel on screen, and switch to
    // O(viewport_pixels) direct sampling once an entire tile shrinks to <= 1 screen pixel.
    const qreal zoom = zoomFactor();
    const bool use_zoomed_out_sampler = (static_cast<qreal>(tile_pixel_width) * zoom <= 1.0)
        || (static_cast<qreal>(tile_pixel_height) * zoom <= 1.0);
    const bool use_micro_thumbnail = (8.0 * zoom <= 1.0);
    const int crt_region_width = (end_col - start_col) * tile_pixel_width;
    const int crt_region_height = (end_row - start_row) * tile_pixel_height;
    const bool use_crt_path = _displayCrtPreview
        && !use_zoomed_out_sampler
        && start_col < end_col
        && start_row < end_row
        && crt_region_width > 0 && crt_region_width <= 2048
        && crt_region_height > 0 && crt_region_height <= 2048;

    const int max_tiles = std::max(1, state->maxTilesForBank(map_bank));
    const int total_banks = std::max(1, state->bankCount());
    const bool has_tile_animations = _animationPlaying && !state->animationSet().tileAnimations.empty();
    bool any_resolved_tile_animation = false;
    if (has_tile_animations) {
        _animatedTileLutsByBank.resize(static_cast<size_t>(total_banks));
        _animatedTileResolvedMasksByBank.resize(static_cast<size_t>(total_banks));
        for (size_t bank_slot = 0U; bank_slot < _animatedTileLutsByBank.size(); ++bank_slot) {
            _animatedTileLutsByBank[bank_slot].clear();
            _animatedTileResolvedMasksByBank[bank_slot].clear();
        }
        for (const vchar64::TileAnimation& animation : state->animationSet().tileAnimations) {
            if (animation.bankIndex < 0
                || animation.bankIndex >= total_banks
                || animation.frames.empty()) {
                continue;
            }
            const int bank_max_tiles = std::max(1, state->maxTilesForBank(animation.bankIndex));
            if (static_cast<int>(animation.sourceTile) >= bank_max_tiles) {
                continue;
            }
            const size_t bank_slot = static_cast<size_t>(animation.bankIndex);
            std::vector<uint16_t>& bank_lut = _animatedTileLutsByBank[bank_slot];
            std::vector<uint8_t>& resolved_mask = _animatedTileResolvedMasksByBank[bank_slot];
            if (bank_lut.empty()) {
                bank_lut.resize(static_cast<size_t>(bank_max_tiles));
                for (int tile_index = 0; tile_index < bank_max_tiles; ++tile_index) {
                    bank_lut[static_cast<size_t>(tile_index)] = static_cast<uint16_t>(tile_index);
                }
                resolved_mask.assign(static_cast<size_t>(bank_max_tiles), 0U);
            }
            const size_t slot = static_cast<size_t>(animation.sourceTile);
            if (resolved_mask[slot] != 0U) {
                continue;
            }
            resolved_mask[slot] = 1U;
            bank_lut[slot] = vchar64::ResolveTileAnimation(animation, _animFrameTick);
            any_resolved_tile_animation = true;
        }
    }
    const std::vector<std::vector<uint16_t>> empty_tile_luts;
    const std::vector<std::vector<uint16_t>>& active_tile_luts = any_resolved_tile_animation
        ? _animatedTileLutsByBank
        : empty_tile_luts;
    const QColor background_color = Palette::getColor(
        state->getGlobalColorForPen(State::PEN_BACKGROUND));
    const vchar64::ui::TileGridPaintParams grid_params {
        state,
        &_atlasCache,
        any_resolved_tile_animation ? &_animatedTileLutsByBank : nullptr,
        /*isTilesetGrid=*/false,
        map_size,
        start_col,
        end_col,
        start_row,
        end_row,
        tile_width,
        tile_height,
        max_tiles,
        zoom,
        width(),
        height(),
        use_direct_viewport,
        use_zoomed_out_sampler,
        use_micro_thumbnail,
        use_per_char_colors,
        background_color.rgb(),
        background_color.rgba(),
        &_tileScratchBuffer,
    };

    const bool has_char_cycles = _animationPlaying
        && !state->animationSet().charCycles.empty()
        && !use_zoomed_out_sampler;
    bool composited_char_cycles_in_crt = false;

    if (use_crt_path
        && vchar64::ui::EnsureCanvasScratchBuffer(
            _crtScratchBuffer,
            crt_region_width,
            crt_region_height,
            QImage::Format_ARGB32)) {
        vchar64::ui::RenderTileGridToBuffer(grid_params, _crtScratchBuffer);
        if (has_char_cycles) {
            QPainter crt_painter(&_crtScratchBuffer);
            crt_painter.translate(
                -static_cast<qreal>(start_col * tile_pixel_width),
                -static_cast<qreal>(start_row * tile_pixel_height));
            paintCycledCharsetOverlay(
                crt_painter,
                *state,
                start_col,
                end_col,
                start_row,
                end_row,
                tile_width,
                tile_height,
                active_tile_luts);
            crt_painter.end();
            composited_char_cycles_in_crt = true;
        }
        vchar64::ApplyCrtPalEffectInPlace(_crtScratchBuffer);
        const qreal dest_left = static_cast<qreal>(start_col * tile_pixel_width);
        const qreal dest_top = static_cast<qreal>(start_row * tile_pixel_height);
        painter.drawImage(
            QRectF(dest_left, dest_top, static_cast<qreal>(crt_region_width), static_cast<qreal>(crt_region_height)),
            _crtScratchBuffer);

        if (zoom >= 2.0) {
            vchar64::ui::PaintCrtContentScanlines(
                painter,
                dest_left,
                static_cast<qreal>(crt_region_width),
                start_row * tile_pixel_height,
                end_row * tile_pixel_height);
        }
    } else {
        const vchar64::ui::TileGridScratchBuffers scratch_buffers {
            &_zoomedOutScratchBuffer,
            &_tileScratchBuffer,
            &_tileMicroScratchBuffer,
        };
        vchar64::ui::PaintTileGridNonCrt(painter, grid_params, scratch_buffers);
    }

    if (has_char_cycles && !composited_char_cycles_in_crt) {
        paintCycledCharsetOverlay(
            painter,
            *state,
            start_col,
            end_col,
            start_row,
            end_row,
            tile_width,
            tile_height,
            active_tile_luts);
    }

    if (_displayGrid) {
        const bool draw_horizontal_grid = (static_cast<qreal>(tile_pixel_height) * zoom) >= kMinGridSpacingScreenPx;
        const bool draw_vertical_grid = (static_cast<qreal>(tile_pixel_width) * zoom) >= kMinGridSpacingScreenPx;
        if (draw_horizontal_grid || draw_vertical_grid) {
            QPen grid_pen(Preferences::getInstance().getGridColor());
            grid_pen.setStyle(Qt::DashLine);
            // Cosmetic pens stay 1 device pixel wide regardless of the camera zoom.
            grid_pen.setCosmetic(true);
            painter.setPen(grid_pen);

            if (draw_horizontal_grid) {
                const qreal line_start_x = static_cast<qreal>(start_col * tile_pixel_width);
                const qreal line_end_x = static_cast<qreal>(end_col * tile_pixel_width);
                for (int row = start_row; row <= end_row; ++row) {
                    const qreal line_y = static_cast<qreal>(row * tile_pixel_height);
                    painter.drawLine(QPointF(line_start_x, line_y), QPointF(line_end_x, line_y));
                }
            }

            if (draw_vertical_grid) {
                const qreal line_start_y = static_cast<qreal>(start_row * tile_pixel_height);
                const qreal line_end_y = static_cast<qreal>(end_row * tile_pixel_height);
                for (int col = start_col; col <= end_col; ++col) {
                    const qreal line_x = static_cast<qreal>(col * tile_pixel_width);
                    painter.drawLine(QPointF(line_x, line_start_y), QPointF(line_x, line_end_y));
                }
            }
        }
    }

    if (_displayScreenGrid) {
        const bool draw_vertical_screen_grid = (kC64ScreenWidthPx * zoom) >= kMinGridSpacingScreenPx;
        const bool draw_horizontal_screen_grid = (kC64ScreenHeightPx * zoom) >= kMinGridSpacingScreenPx;
        if (draw_vertical_screen_grid || draw_horizontal_screen_grid) {
            // Draw 40x25-character (320x200 px) C64 screen boundaries clipped to the exposed map.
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

            if (draw_vertical_screen_grid && min_x <= max_x) {
                const qreal first_x = std::max(
                    kC64ScreenWidthPx,
                    std::ceil(min_x / kC64ScreenWidthPx) * kC64ScreenWidthPx);
                for (qreal line_x = first_x; line_x <= max_x && line_x < map_width_px; line_x += kC64ScreenWidthPx) {
                    painter.drawLine(QPointF(line_x, min_y), QPointF(line_x, max_y));
                }
            }
            if (draw_horizontal_screen_grid && min_y <= max_y) {
                const qreal first_y = std::max(
                    kC64ScreenHeightPx,
                    std::ceil(min_y / kC64ScreenHeightPx) * kC64ScreenHeightPx);
                for (qreal line_y = first_y; line_y <= max_y && line_y < map_height_px; line_y += kC64ScreenHeightPx) {
                    painter.drawLine(QPointF(min_x, line_y), QPointF(max_x, line_y));
                }
            }
        }
    }

    if (state->roomGrid().enabled) {
        paintRoomGrid(painter, *state, exposed_logical, tile_pixel_width, tile_pixel_height);
    }

    if (_displayMaterialVision && start_col < end_col && start_row < end_row) {
        paintMaterialVision(painter, *state, start_col, end_col - 1, start_row, end_row - 1, tile_width, tile_height);
    }

    if ((_displayEntities || _mode == ENTITY_MODE) && start_col < end_col && start_row < end_row) {
        paintEntitiesAndZones(
            painter,
            *state,
            start_col,
            end_col,
            start_row,
            end_row,
            tile_pixel_width,
            tile_pixel_height);
    }

    if (_mode == ENTITY_MODE && _draggingZone) {
        const QRect preview_zone = InclusiveCellRect(_zoneStartCell, _zoneCurrentCell);
        QPen zone_pen(QColor(110, 235, 190, 235));
        zone_pen.setWidthF(2.0);
        zone_pen.setStyle(Qt::DashLine);
        zone_pen.setCosmetic(true);
        painter.setPen(zone_pen);
        painter.setBrush(QColor(110, 235, 190, 48));
        painter.drawRect(QRectF(
            static_cast<qreal>(preview_zone.x() * tile_pixel_width),
            static_cast<qreal>(preview_zone.y() * tile_pixel_height),
            static_cast<qreal>(preview_zone.width() * tile_pixel_width),
            static_cast<qreal>(preview_zone.height() * tile_pixel_height)));
    }

    if (!_highlightedCells.empty() && start_col < end_col && start_row < end_row) {
        paintHighlightedCells(
            painter,
            start_col,
            end_col,
            start_row,
            end_row,
            tile_pixel_width,
            tile_pixel_height);
    }

    if (_mode == RECT_MODE && _draggingRect) {
        const QRect preview_rect = InclusiveCellRect(_rectStartCell, _rectCurrentCell);
        const bool filled = (QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) == 0;
        const bool use_stamp = _activeStamp.isValid();
        const QRect visible_cells(
            start_col,
            start_row,
            std::max(0, end_col - start_col),
            std::max(0, end_row - start_row));
        const QRect visible_preview = preview_rect.intersected(visible_cells);
        const int64_t visible_preview_cells = static_cast<int64_t>(visible_preview.width())
            * static_cast<int64_t>(visible_preview.height());
        const int64_t visible_perimeter_cells = (static_cast<int64_t>(visible_preview.width())
                                                    + static_cast<int64_t>(visible_preview.height()))
            * 2;
        const bool draw_per_cell_ghosts = !use_zoomed_out_sampler
            && !visible_preview.isEmpty()
            && (filled ? (visible_preview_cells <= kMaxRectPreviewGhostCells)
                       : (visible_perimeter_cells <= kMaxRectPreviewGhostCells));
        const auto draw_preview_cell = [&](int col, int row) {
            const int preview_tile = use_stamp
                ? static_cast<int>(_activeStamp.tileAtWrapped(
                      col - preview_rect.left(),
                      row - preview_rect.top()))
                : state->getTileIndex();
            drawGhostTile(
                painter,
                *state,
                QPoint(col, row),
                preview_tile,
                use_direct_viewport,
                use_micro_thumbnail,
                use_per_char_colors,
                tile_width,
                tile_height);
        };

        if (draw_per_cell_ghosts) {
            if (filled) {
                for (int row = visible_preview.top(); row <= visible_preview.bottom(); ++row) {
                    for (int col = visible_preview.left(); col <= visible_preview.right(); ++col) {
                        draw_preview_cell(col, row);
                    }
                }
            } else {
                if (preview_rect.top() >= visible_preview.top()
                    && preview_rect.top() <= visible_preview.bottom()) {
                    for (int col = visible_preview.left(); col <= visible_preview.right(); ++col) {
                        draw_preview_cell(col, preview_rect.top());
                    }
                }
                if (preview_rect.bottom() > preview_rect.top()
                    && preview_rect.bottom() >= visible_preview.top()
                    && preview_rect.bottom() <= visible_preview.bottom()) {
                    for (int col = visible_preview.left(); col <= visible_preview.right(); ++col) {
                        draw_preview_cell(col, preview_rect.bottom());
                    }
                }
                const int inner_top = std::max(visible_preview.top(), preview_rect.top() + 1);
                const int inner_bottom = std::min(visible_preview.bottom(), preview_rect.bottom() - 1);
                if (preview_rect.left() >= visible_preview.left()
                    && preview_rect.left() <= visible_preview.right()) {
                    for (int row = inner_top; row <= inner_bottom; ++row) {
                        draw_preview_cell(preview_rect.left(), row);
                    }
                }
                if (preview_rect.right() > preview_rect.left()
                    && preview_rect.right() >= visible_preview.left()
                    && preview_rect.right() <= visible_preview.right()) {
                    for (int row = inner_top; row <= inner_bottom; ++row) {
                        draw_preview_cell(preview_rect.right(), row);
                    }
                }
            }
        }
        QPen rect_pen(QColor(120, 220, 255, 220));
        rect_pen.setWidthF(2.0);
        rect_pen.setCosmetic(true);
        painter.setPen(rect_pen);
        painter.setBrush((!draw_per_cell_ghosts && filled) ? QBrush(QColor(120, 220, 255, 64)) : QBrush(Qt::NoBrush));
        painter.drawRect(QRectF(
            static_cast<qreal>(preview_rect.x() * tile_pixel_width),
            static_cast<qreal>(preview_rect.y() * tile_pixel_height),
            static_cast<qreal>(preview_rect.width() * tile_pixel_width),
            static_cast<qreal>(preview_rect.height() * tile_pixel_height)));
    } else if (_hoverCell.has_value()
        && _hoverCell->x() >= 0 && _hoverCell->x() < map_size.width()
        && _hoverCell->y() >= 0 && _hoverCell->y() < map_size.height()) {
        const QRectF hover_rect(
            static_cast<qreal>(_hoverCell->x() * tile_pixel_width),
            static_cast<qreal>(_hoverCell->y() * tile_pixel_height),
            static_cast<qreal>(tile_pixel_width),
            static_cast<qreal>(tile_pixel_height));
        if (_mode == PAINT_MODE) {
            const bool shift_line = ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0)
                && _lastPaintAnchor.has_value()
                && state->isValidMapCoord(*_lastPaintAnchor);
            if (shift_line) {
                if (use_zoomed_out_sampler) {
                    QPen line_pen(QColor(120, 220, 255, 220));
                    line_pen.setWidthF(2.0);
                    line_pen.setCosmetic(true);
                    painter.setPen(line_pen);
                    painter.setBrush(Qt::NoBrush);
                    const QPointF start_center(
                        (static_cast<qreal>(_lastPaintAnchor->x()) + 0.5) * static_cast<qreal>(tile_pixel_width),
                        (static_cast<qreal>(_lastPaintAnchor->y()) + 0.5) * static_cast<qreal>(tile_pixel_height));
                    const QPointF end_center(
                        (static_cast<qreal>(_hoverCell->x()) + 0.5) * static_cast<qreal>(tile_pixel_width),
                        (static_cast<qreal>(_hoverCell->y()) + 0.5) * static_cast<qreal>(tile_pixel_height));
                    painter.drawLine(start_center, end_center);
                } else {
                    const std::vector<QPoint> line_cells = vchar64::ComputeBresenhamLine(*_lastPaintAnchor, *_hoverCell);
                    const int line_tile = _activeStamp.isValid()
                        ? static_cast<int>(_activeStamp.tiles[0])
                        : state->getTileIndex();
                    for (const QPoint& cell : line_cells) {
                        if (cell.x() < start_col || cell.x() >= end_col
                            || cell.y() < start_row || cell.y() >= end_row) {
                            continue;
                        }
                        drawGhostTile(
                            painter,
                            *state,
                            cell,
                            line_tile,
                            use_direct_viewport,
                            use_micro_thumbnail,
                            use_per_char_colors,
                            tile_width,
                            tile_height);
                    }
                }
            } else if (_activeStamp.isMultiTile() && !_randomStampMode) {
                const int stamp_left = _hoverCell->x();
                const int stamp_top = _hoverCell->y();
                const int visible_width = std::min(_activeStamp.width, map_size.width() - stamp_left);
                const int visible_height = std::min(_activeStamp.height, map_size.height() - stamp_top);
                const int clip_left = std::max(stamp_left, start_col);
                const int clip_right = std::min(stamp_left + visible_width, end_col);
                const int clip_top = std::max(stamp_top, start_row);
                const int clip_bottom = std::min(stamp_top + visible_height, end_row);
                const int64_t visible_stamp_cells = (clip_right > clip_left && clip_bottom > clip_top)
                    ? (static_cast<int64_t>(clip_right - clip_left) * static_cast<int64_t>(clip_bottom - clip_top))
                    : 0;
                if (!use_zoomed_out_sampler && visible_stamp_cells > 0
                    && visible_stamp_cells <= kMaxRectPreviewGhostCells) {
                    for (int dest_y = clip_top; dest_y < clip_bottom; ++dest_y) {
                        const int stamp_y = dest_y - stamp_top;
                        for (int dest_x = clip_left; dest_x < clip_right; ++dest_x) {
                            const int stamp_x = dest_x - stamp_left;
                            drawGhostTile(
                                painter,
                                *state,
                                QPoint(dest_x, dest_y),
                                static_cast<int>(_activeStamp.tileAtWrapped(stamp_x, stamp_y)),
                                use_direct_viewport,
                                use_micro_thumbnail,
                                use_per_char_colors,
                                tile_width,
                                tile_height);
                        }
                    }
                } else if (visible_stamp_cells > 0) {
                    painter.fillRect(
                        QRectF(
                            static_cast<qreal>(clip_left * tile_pixel_width),
                            static_cast<qreal>(clip_top * tile_pixel_height),
                            static_cast<qreal>((clip_right - clip_left) * tile_pixel_width),
                            static_cast<qreal>((clip_bottom - clip_top) * tile_pixel_height)),
                        QColor(255, 255, 255, 48));
                }
                QPen stamp_pen(QColor(255, 255, 255, 165));
                stamp_pen.setCosmetic(true);
                painter.setPen(stamp_pen);
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(QRectF(
                    static_cast<qreal>(stamp_left * tile_pixel_width),
                    static_cast<qreal>(stamp_top * tile_pixel_height),
                    static_cast<qreal>(visible_width * tile_pixel_width),
                    static_cast<qreal>(visible_height * tile_pixel_height)));
            } else {
                const int hover_tile = _activeStamp.isValid()
                    ? static_cast<int>(_activeStamp.tiles[0])
                    : state->getTileIndex();
                drawGhostTile(
                    painter,
                    *state,
                    *_hoverCell,
                    hover_tile,
                    use_direct_viewport,
                    use_micro_thumbnail,
                    use_per_char_colors,
                    tile_width,
                    tile_height);
                QPen hover_pen(QColor(255, 255, 255, 130));
                hover_pen.setCosmetic(true);
                painter.setPen(hover_pen);
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(hover_rect);
            }
        } else if (_mode == TERRAIN_MODE) {
            QColor terrain_color(72, 199, 116);
            const std::vector<vchar64::TerrainSet>& sets = state->terrainSets();
            if (_activeTerrainSetIndex >= 0
                && static_cast<size_t>(_activeTerrainSetIndex) < sets.size()) {
                const vchar64::TerrainSet& terrain_set = sets[static_cast<size_t>(_activeTerrainSetIndex)];
                const int hovered_bank = state->effectiveBankForCell(*_hoverCell);
                const bool bank_matches = (state->bankCount() <= 1)
                    || (terrain_set.bankIndex == hovered_bank);
                if (bank_matches
                    && _activeTerrainId > 0U
                    && static_cast<size_t>(_activeTerrainId) <= terrain_set.terrains.size()) {
                    terrain_color = terrain_set.terrains[static_cast<size_t>(_activeTerrainId - 1U)].color;
                }
            }
            QPen hover_pen(terrain_color);
            hover_pen.setWidthF(2.0);
            hover_pen.setCosmetic(true);
            painter.setPen(hover_pen);
            terrain_color.setAlpha(60);
            painter.setBrush(terrain_color);
            painter.drawRect(hover_rect);
        } else {
            QPen hover_pen(QColor(255, 255, 255, 130));
            hover_pen.setCosmetic(true);
            painter.setPen(hover_pen);
            painter.setBrush(QColor(255, 255, 255, 28));
            painter.drawRect(hover_rect);
        }
    }

    QPen cursor_pen;
    cursor_pen.setColor({ 149, 195, 244, 255 });
    cursor_pen.setWidthF(hasFocus() ? 3.0 : 1.0);
    cursor_pen.setCosmetic(true);
    cursor_pen.setStyle(Qt::SolidLine);
    painter.setPen(cursor_pen);

    if (_selection.active) {
        const QRect selection_rect = _selection.normalizedRect(_cursorPos);
        painter.setBrush(QColor(149, 195, 244, 64));
        painter.drawRect(QRectF(
            static_cast<qreal>(selection_rect.x() * tile_pixel_width),
            static_cast<qreal>(selection_rect.y() * tile_pixel_height),
            static_cast<qreal>(selection_rect.width() * tile_pixel_width),
            static_cast<qreal>(selection_rect.height() * tile_pixel_height)));
    } else {
        const QRectF cursor_rect(
            static_cast<qreal>(_cursorPos.x() * tile_pixel_width),
            static_cast<qreal>(_cursorPos.y() * tile_pixel_height),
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
        const QRectF minimap_rect = minimapRect();
        if (!minimap_rect.isEmpty() && minimap_rect.contains(event->position())) {
            _draggingContent = false;
            _lastPaintedCell = QPoint(-1, -1);
            _draggingMinimap = true;
            panToMinimapPos(event->position());
            return;
        }
    }

    // Left-clicking a visible Room Grid `R{N}` badge selects that room directly
    // without painting or triggering tools underneath the badge.
    if (event->button() == Qt::LeftButton) {
        if (const std::optional<int> badge_room = roomBadgeAt(event->position()); badge_room.has_value()) {
            _draggingContent = false;
            _lastPaintedCell = QPoint(-1, -1);
            _commandMergeable = false;
            selectRoom(*badge_room, false);
            return;
        }
    }

    // Clicks on the desk area around the map (reachable through overscroll) must
    // never paint, fill, or move the cursor to an edge cell.
    const std::optional<QPoint> pressed_cell = cellAt(event->position());
    if (!pressed_cell.has_value()) {
        _draggingContent = false;
        _lastPaintedCell = QPoint(-1, -1);
        _commandMergeable = false;
        return;
    }
    _draggingContent = true;
    const QPoint cell = *pressed_cell;
    if (state->roomGrid().enabled
        && (state->activeRoomIndex() >= 0 || state->hasRoomBankOverrides())) {
        const int clicked_room = state->roomIndexForCell(cell);
        if (clicked_room >= 0) {
            SyncActiveRoomIndex(*state, clicked_room, _syncingTileFromStamp);
        }
    }

    if (_mode == ENTITY_MODE) {
        _cursorPos = cell;
        if (event->button() == Qt::LeftButton) {
            if ((event->modifiers() & Qt::ShiftModifier) != 0) {
                _zoneStartCell = cell;
                _zoneCurrentCell = cell;
                _draggingZone = true;
                update();
                return;
            }
            const bool seeding_defaults = state->entityTypes().empty();
            QUndoStack* const undo_stack = state->getUndoStack();
            if (seeding_defaults && undo_stack != nullptr) {
                undo_stack->beginMacro(tr("Place Entity"));
                state->setEntityTypes(vchar64::MakeDefaultEntityTypes());
            } else if (seeding_defaults) {
                state->setEntityTypes(vchar64::MakeDefaultEntityTypes());
            }
            vchar64::MapEntityLayer layer = state->entityLayer();
            vchar64::MapEntity entity;
            entity.x = static_cast<uint16_t>(std::max(0, cell.x()));
            entity.y = static_cast<uint16_t>(std::max(0, cell.y()));
            entity.typeId = _activeEntityTypeId;
            if (const vchar64::EntityType* const entity_type = state->findEntityType(_activeEntityTypeId)) {
                entity.params = entity_type->defaultParams;
            }
            auto existing = std::find_if(
                layer.entities.begin(),
                layer.entities.end(),
                [&entity](const vchar64::MapEntity& entry) {
                    return entry.x == entity.x && entry.y == entity.y;
                });
            if (existing != layer.entities.end()) {
                *existing = entity;
            } else if (layer.entities.size() < vchar64::MapEntityLayer::kMaxEntitiesPerMap) {
                layer.entities.push_back(entity);
            }
            state->setMapEntityLayer(state->getMapIndex(), layer);
            if (seeding_defaults && undo_stack != nullptr) {
                undo_stack->endMacro();
            }
            update();
            return;
        }
        if (event->button() == Qt::RightButton) {
            vchar64::MapEntityLayer layer = state->entityLayer();
            const uint16_t cell_x = static_cast<uint16_t>(std::max(0, cell.x()));
            const uint16_t cell_y = static_cast<uint16_t>(std::max(0, cell.y()));
            const auto removed_entity = std::remove_if(
                layer.entities.begin(),
                layer.entities.end(),
                [cell_x, cell_y](const vchar64::MapEntity& entry) {
                    return entry.x == cell_x && entry.y == cell_y;
                });
            if (removed_entity != layer.entities.end()) {
                layer.entities.erase(removed_entity, layer.entities.end());
                state->setMapEntityLayer(state->getMapIndex(), layer);
                update();
                return;
            }
            for (int zone_index = static_cast<int>(layer.zones.size()) - 1; zone_index >= 0; --zone_index) {
                if (layer.zones[static_cast<size_t>(zone_index)].rect().contains(cell)) {
                    layer.zones.erase(layer.zones.begin() + zone_index);
                    state->setMapEntityLayer(state->getMapIndex(), layer);
                    update();
                    return;
                }
            }
            return;
        }
    }

    if (event->button() == Qt::RightButton && _mode == TERRAIN_MODE) {
        _cursorPos = cell;
        _lastPaintedCell = cell;
        _commandMergeable = paintTerrainAt(*state, cell, /*erase=*/true, /*mergeable=*/false);
        update();
        return;
    }

    const bool is_alt_eyedropper = (event->button() == Qt::LeftButton)
        && ((event->modifiers() & Qt::AltModifier) != 0)
        && (_mode != ENTITY_MODE);
    const bool is_eyedropper = (event->button() == Qt::RightButton) || is_alt_eyedropper;

    if ((event->button() == Qt::LeftButton && (_mode == SELECT_MODE || _mode == TEXT_MODE))
        || is_eyedropper) {
        const bool is_stamp_capture = is_eyedropper
            && (_mode == PAINT_MODE || _mode == RECT_MODE || _mode == FILL_MODE);
        if (is_stamp_capture) {
            SyncActiveBankForMapCell(*state, cell, _syncingTileFromStamp);
            _capturingStamp = true;
            _stampCaptureButton = event->button();
            _commandMergeable = false;
            _stampCaptureStart = cell;
            _selection.clear();
            _cursorPos = cell;
            const int picked_tile = state->getTileIndexFromMap(_cursorPos);
            _activeStamp = vchar64::TileStamp::fromSingleTile(
                static_cast<uint16_t>(std::max(0, picked_tile)));
            {
                const QScopedValueRollback<bool> sync_guard(_syncingTileFromStamp, true);
                state->setTileIndex(picked_tile);
            }
        } else if (!is_eyedropper && (event->modifiers() & Qt::ShiftModifier) != 0) {
            _selection.dragTo(_cursorPos, cell, _mapSize.width(), _mapSize.height());
        } else {
            _selection.clear();
            _cursorPos = cell;
            if (is_eyedropper) {
                // Right-click or Alt+Left-click eyedropper switches to the cell's
                // bank first and guards `setTileIndex` with `_syncingTileFromStamp`
                // so tile indices above a previously inspected bank's limit never clamp.
                SyncActiveBankForMapCell(*state, cell, _syncingTileFromStamp);
                _commandMergeable = false;
                const int picked_tile = state->getTileIndexFromMap(_cursorPos);
                _activeStamp = vchar64::TileStamp::fromSingleTile(
                    static_cast<uint16_t>(std::max(0, picked_tile)));
                {
                    const QScopedValueRollback<bool> sync_guard(_syncingTileFromStamp, true);
                    state->setTileIndex(picked_tile);
                }
            } else if (_mode != TEXT_MODE) {
                // Keep Inspect-mode decoupling intact: only push the clicked
                // cell's tile into the Tileset dock when inspecting its bank.
                const int picked_tile = state->getTileIndexFromMap(_cursorPos);
                if (state->activeBankIndex() == state->effectiveBankForCell(_cursorPos)) {
                    state->setTileIndex(picked_tile);
                }
            }
        }
        reportSelectionSize();
        update();
    } else if (event->button() == Qt::LeftButton && _mode == PAINT_MODE) {
        _cursorPos = cell;
        _lastPaintedCell = cell;
        paintStampAt(*state, cell, /*mergeable=*/false);
        _commandMergeable = true;
    } else if (event->button() == Qt::LeftButton && _mode == RECT_MODE) {
        _cursorPos = cell;
        _rectStartCell = cell;
        _rectCurrentCell = cell;
        _draggingRect = true;
        update();
    } else if (event->button() == Qt::LeftButton && _mode == TERRAIN_MODE) {
        _cursorPos = cell;
        _lastPaintedCell = cell;
        _commandMergeable = paintTerrainAt(*state, cell, /*erase=*/false, /*mergeable=*/false);
    } else if (event->button() == Qt::LeftButton && _mode == FILL_MODE) {
        _cursorPos = cell;
        floodFillAt(*state, cell);
    }
}

void MapWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    State* const state = _activeState.data();
    if (state == nullptr || event->button() != Qt::LeftButton) {
        ViewportCanvas::mouseDoubleClickEvent(event);
        return;
    }

    if (_displayMinimap) {
        const QRectF minimap_rect = minimapRect();
        if (!minimap_rect.isEmpty() && minimap_rect.contains(event->position())) {
            event->accept();
            return;
        }
    }

    // Double-clicking any Room Grid `R{N}` badge opens that room's color editor.
    if (const std::optional<int> badge_room = roomBadgeAt(event->position()); badge_room.has_value()) {
        selectRoom(*badge_room, false);
        emit roomColorEditRequested(*badge_room);
        event->accept();
        return;
    }

    if (_mode != TEXT_MODE) {
        ViewportCanvas::mouseDoubleClickEvent(event);
        return;
    }

    const std::optional<QPoint> clicked_cell = cellAt(event->position());
    if (!clicked_cell.has_value()) {
        return;
    }

    const QPoint cell = *clicked_cell;
    const int cell_bank = state->effectiveBankForCell(cell);
    const int space_code = static_cast<int>(ResolveTypedMapScreenCode(*state, 0x20U, cell_bank));
    if (state->getTileIndexFromMap(cell) == space_code) {
        _cursorPos = cell;
        _selection.clear();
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
    _selection.active = (end_x > start_x);
    _selection.size = QSize(end_x - start_x + 1, 1);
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
        const QRectF minimap_rect = minimapRect();
        const bool over_minimap = _displayMinimap
            && !minimap_rect.isEmpty()
            && minimap_rect.contains(event->position());
        const std::optional<int> hovered_badge = over_minimap ? std::optional<int>() : roomBadgeAt(event->position());
        if (hovered_badge.has_value()) {
            setCursor(Qt::PointingHandCursor);
        } else {
            applyModeCursor();
        }
        const std::optional<QPoint> hovered_cell = over_minimap ? std::optional<QPoint>() : cellAt(event->position());
        if (hovered_cell != _hoverCell) {
            _hoverCell = hovered_cell;
            update();
        }
        if (hovered_badge.has_value()) {
            const bool has_custom = (state->roomColorOverride(-1, *hovered_badge) != nullptr);
            const QString bank_suffix = (state->bankCount() > 1)
                ? QStringLiteral(" · ") + FormatBankLabelForStatus(*state, state->effectiveBankForRoom(*hovered_badge))
                : QString();
            MainWindow::getInstance()->showMessageOnStatusBar(
                has_custom
                    ? tr("Room R%1%2 (Custom colors) — Click to select room, double-click to edit")
                          .arg(*hovered_badge)
                          .arg(bank_suffix)
                    : tr("Room R%1%2 — Click to select room, double-click to edit")
                          .arg(*hovered_badge)
                          .arg(bank_suffix));
        } else if (hovered_cell.has_value()) {
            MainWindow::getInstance()->showMessageOnStatusBar(
                MapCellStatusMessage(*state, *hovered_cell, _displayScreenGrid));
        }
        return;
    }

    // Ignore drags that originated outside the map (for example on the overscroll desk).
    if (!_draggingContent) {
        return;
    }

    const QPoint cell = clampedCellAt(event->position());

    if (_mode == ENTITY_MODE) {
        if (_draggingZone && (event->buttons() & Qt::LeftButton) != 0) {
            if (cell != _zoneCurrentCell) {
                _zoneCurrentCell = cell;
                _cursorPos = cell;
                update();
            }
        }
        return;
    }

    if (_capturingStamp && _stampCaptureButton != Qt::NoButton
        && ((event->buttons() & _stampCaptureButton) != 0)) {
        if (!_selection.active && cell == _stampCaptureStart) {
            return;
        }
        _selection.dragTo(_stampCaptureStart, cell, _mapSize.width(), _mapSize.height());
        reportSelectionSize();
        update();
        return;
    }

    if (_mode == TERRAIN_MODE && ((event->buttons() & (Qt::LeftButton | Qt::RightButton)) != 0)) {
        if ((event->modifiers() & Qt::AltModifier) != 0 && (event->buttons() & Qt::LeftButton) != 0) {
            return;
        }
        if (cell != _lastPaintedCell) {
            _cursorPos = cell;
            _lastPaintedCell = cell;
            const bool erase = (event->buttons() & Qt::RightButton) != 0;
            if (paintTerrainAt(*state, cell, erase, _commandMergeable)) {
                _commandMergeable = true;
            }
        }
    } else if (_mode == RECT_MODE && _draggingRect && (event->buttons() & Qt::LeftButton) != 0) {
        if (cell != _rectCurrentCell) {
            _rectCurrentCell = cell;
            _cursorPos = cell;
            update();
        }
    } else if (event->buttons() == Qt::LeftButton
        && ((event->modifiers() & Qt::AltModifier) == 0)
        && (_mode == SELECT_MODE || _mode == TEXT_MODE)) {
        if (!_selection.active && cell == _cursorPos) {
            return;
        }
        _selection.dragTo(_cursorPos, cell, _mapSize.width(), _mapSize.height());
        reportSelectionSize();
        update();
    } else if (_mode == PAINT_MODE && (event->buttons() == Qt::LeftButton)) {
        if (cell != _lastPaintedCell) {
            if (state->roomGrid().enabled
                && (state->activeRoomIndex() >= 0 || state->hasRoomBankOverrides())) {
                const int drag_room = state->roomIndexForCell(cell);
                if (drag_room >= 0 && drag_room != state->activeRoomIndex()) {
                    SyncActiveRoomIndex(*state, drag_room, _syncingTileFromStamp);
                }
            }
            _cursorPos = cell;
            _lastPaintedCell = cell;
            paintStampAt(*state, cell, _commandMergeable);
            _commandMergeable = true;
        }
    }
}

void MapWidget::mouseReleaseEvent(QMouseEvent* event)
{
    event->accept();
    State* const state = _activeState.data();
    const Qt::MouseButton released_button = event->button();
    if (_capturingStamp && _stampCaptureButton != Qt::NoButton && released_button == _stampCaptureButton) {
        if (state != nullptr && _selection.active) {
            const QRect captured_rect = _selection.normalizedRect(_stampCaptureStart);
            if (captured_rect.width() > 1 || captured_rect.height() > 1) {
                const vchar64::TileStamp stamp = captureMapStamp(*state, captured_rect);
                setActiveStamp(stamp);
                MainWindow::getInstance()->showMessageOnStatusBar(
                    tr("Captured %1x%2 tile stamp from map")
                        .arg(stamp.width)
                        .arg(stamp.height));
            }
            _selection.clear();
            reportSelectionSize();
        } else if (_selection.active) {
            _selection.clear();
            reportSelectionSize();
        }
        _capturingStamp = false;
        _stampCaptureButton = Qt::NoButton;
        update();
    }
    if (_draggingRect && released_button == Qt::LeftButton) {
        if (state != nullptr) {
            const QRect rect = InclusiveCellRect(_rectStartCell, _rectCurrentCell);
            SyncActiveBankForMapCell(*state, rect.topLeft(), _syncingTileFromStamp);
            const bool filled = (event->modifiers() & Qt::ShiftModifier) == 0;
            const bool use_fast_rect_fill = filled
                && !_activeStamp.isMultiTile()
                && _activeStamp.colors.empty()
                && _activeStamp.screenColors.empty();
            if (use_fast_rect_fill) {
                const int fill_tile = _activeStamp.isValid()
                    ? static_cast<int>(_activeStamp.tiles[0])
                    : state->getTileIndex();
                state->mapFillRect(rect, fill_tile);
            } else {
                const std::vector<QPoint> rect_cells = vchar64::ComputeRectPoints(rect, filled);
                std::vector<State::MapCellEdit> edits;
                edits.reserve(rect_cells.size());
                for (const QPoint& cell : rect_cells) {
                    edits.push_back(makeStampCellEdit(
                        *state,
                        cell,
                        cell.x() - rect.left(),
                        cell.y() - rect.top(),
                        _randomStampMode));
                }
                state->mapPaintCells(
                    edits,
                    false,
                    filled ? tr("Draw Filled Rectangle") : tr("Draw Rectangle Outline"));
            }
        }
        _draggingRect = false;
        update();
    }
    if (_draggingZone && released_button == Qt::LeftButton) {
        if (state != nullptr) {
            const QRect zone_rect = InclusiveCellRect(_zoneStartCell, _zoneCurrentCell);
            vchar64::MapEntityLayer layer = state->entityLayer();
            if (layer.zones.size() < vchar64::MapEntityLayer::kMaxZonesPerMap) {
                vchar64::MapTriggerZone zone;
                zone.x = static_cast<uint16_t>(std::max(0, zone_rect.x()));
                zone.y = static_cast<uint16_t>(std::max(0, zone_rect.y()));
                zone.width = static_cast<uint16_t>(std::max(1, zone_rect.width()));
                zone.height = static_cast<uint16_t>(std::max(1, zone_rect.height()));
                zone.tag = static_cast<uint8_t>(layer.zones.size() & 0xFFU);
                zone.name = tr("Zone %1").arg(layer.zones.size() + 1U);
                layer.zones.push_back(zone);
                state->setMapEntityLayer(state->getMapIndex(), layer);
            }
        }
        _draggingZone = false;
        update();
    }
    if (released_button == Qt::LeftButton) {
        _draggingMinimap = false;
    }
    if ((event->buttons() & (Qt::LeftButton | Qt::RightButton)) == Qt::NoButton) {
        if (_capturingStamp && _selection.active) {
            _selection.clear();
            reportSelectionSize();
            update();
        }
        _commandMergeable = false;
        _draggingMinimap = false;
        _draggingContent = false;
        _draggingRect = false;
        _draggingZone = false;
        _capturingStamp = false;
        _stampCaptureButton = Qt::NoButton;
        _lastPaintedCell = QPoint(-1, -1);
    }
}

void MapWidget::leaveEvent(QEvent* event)
{
    applyModeCursor();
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
    const bool old_selecting = _selection.active;
    const QSize old_selecting_size = _selection.size;
    bool space_pressed = false;
    bool is_arrow_key = false;

    QPoint cursor_delta;
    switch (event->key()) {
    case Qt::Key_Left:
        cursor_delta = { -1, 0 };
        is_arrow_key = true;
        break;
    case Qt::Key_Right:
        cursor_delta = { +1, 0 };
        is_arrow_key = true;
        break;
    case Qt::Key_Down:
        cursor_delta = { 0, +1 };
        is_arrow_key = true;
        break;
    case Qt::Key_Up:
        cursor_delta = { 0, -1 };
        is_arrow_key = true;
        break;
    case Qt::Key_Backspace:
    case Qt::Key_Delete: {
        const bool is_text_backspace = (event->key() == Qt::Key_Backspace
            && _mode == TEXT_MODE
            && !_selection.active);
        if (is_text_backspace && _cursorPos.x() > 0) {
            // In Text mode, Backspace steps left before clearing so it deletes the
            // character immediately before the caret rather than the cell ahead of it.
            _cursorPos.rx() -= 1;
        }
        const QPoint target_cell = _selection.active ? selectedCellRect().topLeft() : _cursorPos;
        SyncActiveBankForMapCell(*state, target_cell, _syncingTileFromStamp);
        const int cell_bank = state->effectiveBankForCell(target_cell);
        const int raw_space_code = static_cast<int>(ResolveTypedMapScreenCode(*state, 0x20U, cell_bank));
        const int clear_tile = (raw_space_code >= 0 && raw_space_code < state->maxTilesForBank(cell_bank))
            ? raw_space_code
            : 0;
        if (_selection.active) {
            state->mapFillRect(selectedCellRect(), clear_tile);
        } else if (is_text_backspace) {
            state->mapPaint(_cursorPos, clear_tile, false);
        } else {
            state->mapPaint(_cursorPos, clear_tile, false);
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
        if (!_highlightedCells.empty()) {
            clearHighlightedCells();
            return;
        }
        if (_selection.active) {
            _selection.clear();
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
        // Stamp Memory: Ctrl+Alt+1..9 stores the active stamp/selection; bare 1..9 recalls it.
        if (_mode != TEXT_MODE && event->key() >= Qt::Key_1 && event->key() <= Qt::Key_9) {
            const Qt::KeyboardModifiers modifiers = event->modifiers();
            const bool is_store = ((modifiers & (Qt::ControlModifier | Qt::AltModifier))
                                      == (Qt::ControlModifier | Qt::AltModifier))
                && ((modifiers & (Qt::ShiftModifier | Qt::MetaModifier)) == 0);
            const bool is_recall = (modifiers == Qt::NoModifier);
            if (is_store) {
                storeStampSlot(event->key() - Qt::Key_1);
                return;
            }
            if (is_recall) {
                recallStampSlot(event->key() - Qt::Key_1);
                return;
            }
        }

        if ((event->modifiers() & Qt::AltModifier) != 0
            && (event->modifiers() & Qt::ControlModifier) == 0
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
        SyncActiveBankForMapCell(*state, _cursorPos, _syncingTileFromStamp);
        const int cell_bank = state->effectiveBankForCell(_cursorPos);
        const quint8 ascii_code = static_cast<quint8>(static_cast<unsigned char>(latin1_bytes[0]));
        const quint8 screen_code = ResolveTypedMapScreenCode(*state, ascii_code, cell_bank);
        state->mapPaint(_cursorPos, static_cast<int>(screen_code), false);
        cursor_delta = { +1, 0 };
        break;
    }
    }

    bool is_selecting = false;
    if (_mode == SELECT_MODE || _mode == TEXT_MODE) {
        is_selecting = is_arrow_key && ((event->modifiers() & Qt::ShiftModifier) != 0);
    }

    if (is_selecting) {
        _selection.stepWithShift(_cursorPos, cursor_delta, _mapSize.width(), _mapSize.height());
    } else {
        const bool dismissed_selection_with_arrow = _selection.active && is_arrow_key;
        if (_selection.active) {
            _selection.clear();
        }
        if (!dismissed_selection_with_arrow) {
            _cursorPos += cursor_delta;
            _cursorPos = QPoint(
                std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
                std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));

            MainWindow::getInstance()->showMessageOnStatusBar(
                MapCellStatusMessage(*state, _cursorPos, _displayScreenGrid));
        }
    }

    if (_mode == SELECT_MODE && _cursorPos != old_cursor_pos
        && state->activeBankIndex() == state->effectiveBankForCell(_cursorPos)) {
        state->setTileIndex(state->getTileIndexFromMap(_cursorPos));
    }

    if (_cursorPos != old_cursor_pos
        || _selection.active != old_selecting
        || _selection.size != old_selecting_size) {
        syncActiveRoomFromCursor();
        ensureContentVisible(cellContentRect(_cursorPos));
        reportSelectionSize();
        update();
    }

    if ((_mode == PAINT_MODE || _mode == SELECT_MODE) && space_pressed) {
        if (!_highlightedCells.empty()) {
            SyncActiveBankForMapCell(*state, _highlightedCells.front(), _syncingTileFromStamp);
            std::vector<State::MapCellEdit> edits;
            edits.reserve(_highlightedCells.size());
            const uint16_t replacement = _activeStamp.isValid()
                ? _activeStamp.tiles[0]
                : static_cast<uint16_t>(std::max(0, state->getTileIndex()));
            for (const QPoint& cell : _highlightedCells) {
                edits.push_back(MakeCellEdit(*state, cell, replacement));
            }
            state->mapPaintCells(edits, false, tr("Replace Highlighted Tiles"));
        } else {
            paintStampAt(*state, _cursorPos, false);
        }
    } else if (_mode == FILL_MODE && space_pressed) {
        floodFillAt(*state, _cursorPos);
    }
}

void MapWidget::keyReleaseEvent(QKeyEvent* event)
{
    if (_altValue == -1) {
        ViewportCanvas::keyReleaseEvent(event);
        return;
    }

    event->accept();
    if ((event->modifiers() & Qt::AltModifier) == 0) {
        if (State* state = _activeState.data()) {
            SyncActiveBankForMapCell(*state, _cursorPos, _syncingTileFromStamp);
            state->mapPaint(_cursorPos, _altValue, false);
            _cursorPos += { +1, 0 };
            _cursorPos = QPoint(
                std::clamp(_cursorPos.x(), 0, std::max(0, _mapSize.width() - 1)),
                std::clamp(_cursorPos.y(), 0, std::max(0, _mapSize.height() - 1)));
            syncActiveRoomFromCursor();
            ensureContentVisible(cellContentRect(_cursorPos));
            update();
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

    const int raw_col = static_cast<int>(std::floor((content_point.x()) / tile_pixel_width));
    const int raw_row = static_cast<int>(std::floor((content_point.y()) / tile_pixel_height));

    return QPoint(
        std::clamp(raw_col, 0, std::max(0, _mapSize.width() - 1)),
        std::clamp(raw_row, 0, std::max(0, _mapSize.height() - 1)));
}

QRectF MapWidget::cellContentRect(const QPoint& cell) const
{
    const qreal tile_pixel_width = static_cast<qreal>(std::max(1, _tileSize.width())) * 8.0;
    const qreal tile_pixel_height = static_cast<qreal>(std::max(1, _tileSize.height())) * 8.0;
    return QRectF(
        static_cast<qreal>(cell.x()) * tile_pixel_width,
        static_cast<qreal>(cell.y()) * tile_pixel_height,
        tile_pixel_width,
        tile_pixel_height);
}

std::optional<int> MapWidget::roomBadgeAt(const QPointF& screen_pos) const
{
    const State* const state = _activeState.data();
    if (state == nullptr || !isInsideContent(screen_pos)) {
        return std::nullopt;
    }
    const State::RoomGridConfig grid = state->roomGrid();
    if (!grid.enabled || !grid.showRoomIndices) {
        return std::nullopt;
    }
    const int tile_pixel_width = std::max(1, _tileSize.width()) * 8;
    const int tile_pixel_height = std::max(1, _tileSize.height()) * 8;
    const int room_width_cells = std::max(1, grid.roomSize.width());
    const int room_height_cells = std::max(1, grid.roomSize.height());
    const qreal room_width_px = static_cast<qreal>(room_width_cells * tile_pixel_width);
    const qreal room_height_px = static_cast<qreal>(room_height_cells * tile_pixel_height);
    const qreal zoom = zoomFactor();
    if ((room_width_px * zoom) < kMinRoomBadgeWidthScreenPx
        || (room_height_px * zoom) < kMinRoomBadgeHeightScreenPx) {
        return std::nullopt;
    }

    const QPointF content_pos = contentPointAt(screen_pos);
    const int rooms_x = std::max(1, (_mapSize.width() + room_width_cells - 1) / room_width_cells);
    const int rooms_y = std::max(1, (_mapSize.height() + room_height_cells - 1) / room_height_cells);
    const int room_x = static_cast<int>(std::floor(content_pos.x() / room_width_px));
    const int room_y = static_cast<int>(std::floor(content_pos.y() / room_height_px));
    if (room_x < 0 || room_x >= rooms_x || room_y < 0 || room_y >= rooms_y) {
        return std::nullopt;
    }
    const int room_index = room_y * rooms_x + room_x;
    const bool has_custom_colors = (state->roomColorOverride(-1, room_index) != nullptr);
    const bool has_custom_bank = state->hasRoomBankOverride(room_index);
    const QRectF badge_rect = RoomBadgeContentRect(
        room_x, room_y, room_width_px, room_height_px, has_custom_colors, has_custom_bank);
    if (!badge_rect.contains(content_pos)) {
        return std::nullopt;
    }
    return room_index;
}

void MapWidget::applyModeCursor()
{
    switch (_mode) {
    case PAINT_MODE:
    case RECT_MODE:
    case TERRAIN_MODE:
    case ENTITY_MODE:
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
}

void MapWidget::syncActiveRoomFromCursor()
{
    State* const state = _activeState.data();
    if (state == nullptr || state->activeRoomIndex() < 0) {
        return;
    }
    const int room_index = state->roomIndexForCell(_cursorPos);
    if (room_index >= 0) {
        SyncActiveRoomIndex(*state, room_index, _syncingTileFromStamp);
    }
}

void MapWidget::reportSelectionSize()
{
    // A 1x1 "selection" is just the cursor; report it as no selection.
    const QSize selection_size = _selection.active ? selectedCellRect().size() : QSize();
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
    const qreal minimap_width = std::max(24.0, content.width() * scale);
    const qreal minimap_height = std::max(16.0, content.height() * scale);
    return QRectF(
        static_cast<qreal>(width()) - minimap_width - kMinimapMarginPx,
        static_cast<qreal>(height()) - minimap_height - kMinimapMarginPx,
        minimap_width,
        minimap_height);
}

void MapWidget::syncMinimapImage(const State& state)
{
    const int map_width = std::max(1, _mapSize.width());
    const int map_height = std::max(1, _mapSize.height());
    const int thumbnail_width = std::min(map_width, static_cast<int>(kMinimapMaxWidth));
    const int thumbnail_height = std::min(map_height, static_cast<int>(kMinimapMaxHeight));
    const int active_palette = Palette::activePalette();
    if (!_minimapDirty
        && _minimapPaletteIndex == active_palette
        && _minimapImage.width() == thumbnail_width
        && _minimapImage.height() == thumbnail_height) {
        return;
    }

    if (!vchar64::ui::EnsureCanvasScratchBuffer(_minimapImage, thumbnail_width, thumbnail_height)) {
        return;
    }

    const bool use_per_char_colors = (state.foregroundColorModeForMap() == State::FOREGROUND_COLOR_PER_CHAR);
    const QRgb background_rgb = Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND)).rgb();

    // Sample one representative pixel per minimap pixel in O(thumbnail_width * thumbnail_height)
    // without allocating or touching `_atlasCache`, preserving exact VIC-II colors
    // across all five display modes (including Bitmap PER_CHAR).
    for (int thumb_y = 0; thumb_y < thumbnail_height; ++thumb_y) {
        const int cell_y = std::clamp((thumb_y * map_height) / thumbnail_height, 0, map_height - 1);
        QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(_minimapImage.scanLine(thumb_y)));
        for (int thumb_x = 0; thumb_x < thumbnail_width; ++thumb_x) {
            const int cell_x = std::clamp((thumb_x * map_width) / thumbnail_width, 0, map_width - 1);
            const QPoint cell(cell_x, cell_y);
            const int tile_index = state.getTileIndexFromMap(cell);
            scanline[thumb_x] = DocumentImageRenderer::sampleTileCenterPixel(
                state, tile_index, cell, use_per_char_colors, background_rgb);
        }
    }
    _minimapDirty = false;
    _minimapPaletteIndex = active_palette;
}

void MapWidget::paintMinimap(QPainter& painter, const State& state)
{
    const QRectF minimap_rect = minimapRect();
    const QSizeF content = contentSize();
    if (minimap_rect.isEmpty() || content.isEmpty()) {
        return;
    }

    syncMinimapImage(state);

    painter.save();
    // Backdrop frame around the minimap.
    painter.setPen(QPen(QColor(255, 255, 255, 90), 1.0));
    painter.setBrush(QColor(16, 16, 20, 210));
    painter.drawRoundedRect(minimap_rect.adjusted(-3.0, -3.0, 3.0, 3.0), 3.0, 3.0);

    painter.drawImage(minimap_rect, _minimapImage);

    // Draw screen-grid dividers inside the minimap only when spacing stays readable.
    if (_displayScreenGrid) {
        const bool draw_vertical_screen_grid = ((kC64ScreenWidthPx / content.width()) * minimap_rect.width()) >= kMinGridSpacingScreenPx;
        const bool draw_horizontal_screen_grid = ((kC64ScreenHeightPx / content.height()) * minimap_rect.height()) >= kMinGridSpacingScreenPx;
        if (draw_vertical_screen_grid || draw_horizontal_screen_grid) {
            painter.setPen(QPen(QColor(255, 200, 64, 150), 1.0));
            if (draw_vertical_screen_grid) {
                for (qreal screen_x = kC64ScreenWidthPx; screen_x < content.width(); screen_x += kC64ScreenWidthPx) {
                    const qreal pixel_x = minimap_rect.left() + (screen_x / content.width()) * minimap_rect.width();
                    painter.drawLine(QPointF(pixel_x, minimap_rect.top()), QPointF(pixel_x, minimap_rect.bottom()));
                }
            }
            if (draw_horizontal_screen_grid) {
                for (qreal screen_y = kC64ScreenHeightPx; screen_y < content.height(); screen_y += kC64ScreenHeightPx) {
                    const qreal pixel_y = minimap_rect.top() + (screen_y / content.height()) * minimap_rect.height();
                    painter.drawLine(QPointF(minimap_rect.left(), pixel_y), QPointF(minimap_rect.right(), pixel_y));
                }
            }
        }
    }

    // Highlight the visible viewport rectangle clipped to the minimap bounds.
    const QRectF visible = visibleContentRect();
    const QRectF viewport_minimap_rect(
        minimap_rect.left() + (visible.left() / content.width()) * minimap_rect.width(),
        minimap_rect.top() + (visible.top() / content.height()) * minimap_rect.height(),
        (visible.width() / content.width()) * minimap_rect.width(),
        (visible.height() / content.height()) * minimap_rect.height());
    const QRectF clipped_view = viewport_minimap_rect.intersected(minimap_rect);
    if (!clipped_view.isEmpty()) {
        painter.setPen(QPen(QColor(149, 195, 244, 245), 1.5));
        painter.setBrush(QColor(149, 195, 244, 48));
        painter.drawRect(clipped_view);
    }
    painter.restore();
}

void MapWidget::panToMinimapPos(const QPointF& screen_pos)
{
    const QRectF minimap_rect = minimapRect();
    const QSizeF content = contentSize();
    if (minimap_rect.isEmpty() || content.isEmpty()) {
        return;
    }

    const qreal normalized_x = std::clamp((screen_pos.x() - minimap_rect.left()) / minimap_rect.width(), 0.0, 1.0);
    const qreal normalized_y = std::clamp((screen_pos.y() - minimap_rect.top()) / minimap_rect.height(), 0.0, 1.0);
    centerOnContentPoint(QPointF(normalized_x * content.width(), normalized_y * content.height()));
}

vchar64::TileStamp MapWidget::captureMapStamp(const State& state, const QRect& region) const
{
    const QRect bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(bounds);
    if (clipped.isEmpty()) {
        return vchar64::TileStamp::fromSingleTile(static_cast<uint16_t>(std::max(0, state.getTileIndex())));
    }

    vchar64::TileStamp stamp;
    stamp.width = clipped.width();
    stamp.height = clipped.height();
    const size_t count = static_cast<size_t>(stamp.width) * static_cast<size_t>(stamp.height);
    stamp.tiles.resize(count, uint16_t { 0U });

    const bool capture_colors = (state.foregroundColorModeForMap() == State::FOREGROUND_COLOR_PER_CHAR);
    const bool capture_screen = capture_colors && state.isBitmapModeForMap();
    if (capture_colors) {
        stamp.colors.resize(count, State::TILE_COLORS_DEFAULT);
    }
    if (capture_screen) {
        stamp.screenColors.resize(count, State::kDefaultScreenColor);
    }

    size_t cell_index = 0U;
    for (int cell_y = clipped.top(); cell_y <= clipped.bottom(); ++cell_y) {
        for (int cell_x = clipped.left(); cell_x <= clipped.right(); ++cell_x) {
            const QPoint cell(cell_x, cell_y);
            stamp.tiles[cell_index] = static_cast<uint16_t>(std::max(0, state.getTileIndexFromMap(cell)));
            if (capture_colors) {
                stamp.colors[cell_index] = static_cast<uint8_t>(state.getColorFromMap(cell) & 0x0F);
            }
            if (capture_screen) {
                stamp.screenColors[cell_index] = static_cast<uint8_t>(state.getScreenColorFromMap(cell) & 0xFF);
            }
            ++cell_index;
        }
    }
    return stamp;
}

void MapWidget::appendStampEdits(
    const State& state,
    const QPoint& origin,
    std::vector<State::MapCellEdit>* out_edits)
{
    if (out_edits == nullptr) {
        return;
    }
    if (!_activeStamp.isValid()) {
        out_edits->push_back(MakeCellEdit(state, origin, static_cast<uint16_t>(std::max(0, state.getTileIndex()))));
        return;
    }
    if (_randomStampMode && _activeStamp.isMultiTile()) {
        out_edits->push_back(makeStampCellEdit(state, origin, 0, 0, true));
        return;
    }

    for (int stamp_y = 0; stamp_y < _activeStamp.height; ++stamp_y) {
        for (int stamp_x = 0; stamp_x < _activeStamp.width; ++stamp_x) {
            const QPoint dest_cell(origin.x() + stamp_x, origin.y() + stamp_y);
            if (!state.isValidMapCoord(dest_cell)) {
                continue;
            }
            out_edits->push_back(makeStampCellEdit(state, dest_cell, stamp_x, stamp_y, false));
        }
    }
}

State::MapCellEdit MapWidget::makeStampCellEdit(
    const State& state,
    const QPoint& coord,
    int delta_x,
    int delta_y,
    bool use_random)
{
    if (!_activeStamp.isValid()) {
        return MakeCellEdit(state, coord, static_cast<uint16_t>(std::max(0, state.getTileIndex())));
    }
    if (use_random) {
        const size_t picked_index = _activeStamp.pickRandomCellIndex(++_randomSeed);
        const std::optional<uint8_t> stamp_color = _activeStamp.colors.empty()
            ? std::optional<uint8_t>()
            : std::optional<uint8_t>(_activeStamp.colors[picked_index]);
        const std::optional<uint8_t> stamp_screen_color = _activeStamp.screenColors.empty()
            ? std::optional<uint8_t>()
            : std::optional<uint8_t>(_activeStamp.screenColors[picked_index]);
        return MakeCellEdit(state, coord, _activeStamp.tiles[picked_index], stamp_color, stamp_screen_color);
    }
    return MakeCellEdit(
        state,
        coord,
        _activeStamp.tileAtWrapped(delta_x, delta_y),
        _activeStamp.colorAtWrapped(delta_x, delta_y),
        _activeStamp.screenColorAtWrapped(delta_x, delta_y));
}

void MapWidget::paintStampAt(State& state, const QPoint& origin, bool mergeable)
{
    SyncActiveBankForMapCell(state, origin, _syncingTileFromStamp);
    const bool shift_line = !mergeable
        && ((QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0)
        && _lastPaintAnchor.has_value()
        && state.isValidMapCoord(*_lastPaintAnchor);

    if (shift_line) {
        const std::vector<QPoint> line_cells = vchar64::ComputeBresenhamLine(*_lastPaintAnchor, origin);
        std::vector<State::MapCellEdit> edits;
        edits.reserve(line_cells.size());
        for (const QPoint& cell : line_cells) {
            edits.push_back(makeStampCellEdit(state, cell, 0, 0, _randomStampMode));
        }
        state.mapPaintCells(edits, false, tr("Draw Tile Line"));
        _lastPaintAnchor = origin;
        return;
    }

    if (!_activeStamp.isMultiTile()) {
        const int cell_bank = state.effectiveBankForCell(origin);
        const int max_tile = std::max(0, state.maxTilesForBank(cell_bank) - 1);
        const int paint_tile = _activeStamp.isValid()
            ? std::clamp(static_cast<int>(_activeStamp.tiles[0]), 0, max_tile)
            : state.getTileIndex();
        if (state.getTileIndex() != paint_tile) {
            const QScopedValueRollback<bool> sync_guard(_syncingTileFromStamp, true);
            state.setTileIndex(paint_tile);
        }
        state.mapPaint(origin, paint_tile, mergeable);
        _lastPaintAnchor = origin;
        return;
    }

    std::vector<State::MapCellEdit> edits;
    edits.reserve(static_cast<size_t>(_activeStamp.width) * static_cast<size_t>(_activeStamp.height));
    appendStampEdits(state, origin, &edits);
    state.mapPaintCells(
        edits,
        mergeable,
        _randomStampMode ? tr("Paint Random Tile") : tr("Paint Tile Stamp"));
    _lastPaintAnchor = origin;
}

void MapWidget::floodFillAt(State& state, const QPoint& cell)
{
    SyncActiveBankForMapCell(state, cell, _syncingTileFromStamp);
    if (_activeStamp.isMultiTile()) {
        const uint16_t target_tile = static_cast<uint16_t>(state.getTileIndexFromMap(cell));
        const uint16_t sentinel = static_cast<uint16_t>((target_tile == 0U) ? 1U : 0U);
        const State::FloodFillPlan plan = state.collectFloodFillRegion(cell, target_tile, sentinel);
        if (!plan.coords.empty()) {
            std::vector<State::MapCellEdit> edits;
            edits.reserve(plan.coords.size());
            for (const QPoint& fill_cell : plan.coords) {
                edits.push_back(makeStampCellEdit(
                    state,
                    fill_cell,
                    fill_cell.x() - cell.x(),
                    fill_cell.y() - cell.y(),
                    _randomStampMode));
            }
            state.mapPaintCells(edits, false, tr("Stamp Flood Fill"));
        }
        return;
    }

    const int cell_bank = state.effectiveBankForCell(cell);
    const int max_tile = std::max(0, state.maxTilesForBank(cell_bank) - 1);
    const int fill_tile = _activeStamp.isValid()
        ? std::clamp(static_cast<int>(_activeStamp.tiles[0]), 0, max_tile)
        : state.getTileIndex();
    if (state.getTileIndex() != fill_tile) {
        const QScopedValueRollback<bool> sync_guard(_syncingTileFromStamp, true);
        state.setTileIndex(fill_tile);
    }
    state.mapFill(cell, fill_tile);
}

bool MapWidget::paintTerrainAt(State& state, const QPoint& cell, bool erase, bool mergeable)
{
    SyncActiveBankForMapCell(state, cell, _syncingTileFromStamp);
    const int cell_bank = state.effectiveBankForCell(cell);
    const std::vector<vchar64::TerrainSet>& sets = state.terrainSets();
    if (sets.empty()
        || _activeTerrainSetIndex < 0
        || static_cast<size_t>(_activeTerrainSetIndex) >= sets.size()) {
        if (!mergeable) {
            MainWindow::getInstance()->showMessageOnStatusBar(
                tr("No Terrain Sets defined — open Map -> Edit Terrain Sets... first."));
        }
        return false;
    }
    const vchar64::TerrainSet& active_set = sets[static_cast<size_t>(_activeTerrainSetIndex)];
    if (state.bankCount() > 1 && active_set.bankIndex != cell_bank) {
        if (!mergeable) {
            MainWindow::getInstance()->showMessageOnStatusBar(
                tr("No Terrain Sets match the active Charset Bank."));
        }
        return false;
    }
    if (!erase && active_set.terrains.empty()) {
        return false;
    }
    if (active_set.tileMasks.empty()) {
        if (!mergeable) {
            MainWindow::getInstance()->showMessageOnStatusBar(
                tr("Terrain Set '%1' has no tagged tiles — open Edit Terrain Sets... to tag tiles first.")
                    .arg(active_set.name));
        }
        return false;
    }
    const uint8_t terrain_id = erase
        ? uint8_t { 0U }
        : static_cast<uint8_t>(std::clamp(
              static_cast<int>(_activeTerrainId),
              1,
              static_cast<int>(active_set.terrains.size())));

    std::function<bool(QPoint)> domain_predicate;
    if (state.hasRoomBankOverrides()) {
        domain_predicate = [&state, cell_bank](QPoint coord) {
            return state.effectiveBankForCell(coord) == cell_bank;
        };
    }
    const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
        state.map(),
        state.getMapSize(),
        state.maxTilesForBank(cell_bank),
        active_set,
        cell,
        terrain_id,
        erase,
        domain_predicate);
    if (updates.empty()) {
        return false;
    }

    std::vector<State::MapCellEdit> edits;
    edits.reserve(updates.size());
    for (const vchar64::TerrainCellUpdate& terrain_update : updates) {
        edits.push_back(MakeCellEdit(state, terrain_update.coord, terrain_update.tileIndex));
    }
    state.mapPaintCells(edits, mergeable, erase ? tr("Erase Terrain") : tr("Paint Terrain"));
    return true;
}

void MapWidget::drawGhostTile(
    QPainter& painter,
    const State& state,
    const QPoint& cell,
    int tile_index,
    bool use_direct_viewport,
    bool use_micro_thumbnail,
    bool use_per_char_colors,
    int tile_width,
    int tile_height)
{
    const int tile_pixel_width = tile_width * 8;
    const int tile_pixel_height = tile_height * 8;
    const QRectF dest_rect(
        static_cast<qreal>(cell.x() * tile_pixel_width),
        static_cast<qreal>(cell.y() * tile_pixel_height),
        static_cast<qreal>(tile_pixel_width),
        static_cast<qreal>(tile_pixel_height));

    const int map_bank = state.mapBankIndex();
    const int hovered_room = state.roomIndexForCell(cell);
    const int hovered_bank = state.effectiveBankForRoom(hovered_room);
    const bool hovered_has_room_colors = (hovered_room >= 0)
        && (state.roomColorOverride(-1, hovered_room) != nullptr);
    const bool force_direct_ghost = use_direct_viewport
        || (hovered_bank != map_bank)
        || hovered_has_room_colors;
    const int clamped_tile = std::clamp(tile_index, 0, std::max(0, state.maxTilesForBank(hovered_bank) - 1));

    if (force_direct_ghost) {
        QImage& brush_buffer = use_micro_thumbnail ? _tileMicroScratchBuffer : _tileScratchBuffer;
        const int brush_width = use_micro_thumbnail ? tile_width : tile_pixel_width;
        const int brush_height = use_micro_thumbnail ? tile_height : tile_pixel_height;
        if (vchar64::ui::EnsureCanvasScratchBuffer(brush_buffer, brush_width, brush_height)) {
            const int brush_foreground = use_per_char_colors
                ? state.getGlobalColorForPen(State::PEN_FOREGROUND)
                : -1;
            const int brush_screen = (use_per_char_colors && state.isBitmapModeForBank(hovered_bank))
                ? static_cast<int>(
                      ((static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_MULTICOLOR1)) & 0x0FU) << 4U)
                      | (static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_MULTICOLOR2)) & 0x0FU))
                : -1;
            const QRgb background_rgba = Palette::getColor(
                state.getGlobalColorForPen(State::PEN_BACKGROUND))
                                             .rgba();
            if (use_micro_thumbnail) {
                DocumentImageRenderer::rasterizeTileMicroThumbnail(
                    state,
                    brush_buffer,
                    clamped_tile,
                    tile_width,
                    tile_height,
                    brush_foreground,
                    brush_screen,
                    background_rgba,
                    hovered_room,
                    hovered_bank);
            } else {
                DocumentImageRenderer::drawTileToImage(
                    state,
                    brush_buffer,
                    0,
                    0,
                    clamped_tile,
                    tile_width,
                    tile_height,
                    false,
                    brush_foreground,
                    brush_screen,
                    hovered_room,
                    hovered_bank);
            }
            painter.save();
            painter.setOpacity(0.55);
            painter.drawImage(dest_rect, brush_buffer);
            painter.restore();
        }
    } else {
        const QImage* brush_atlas = &_atlasCache.atlasImage();
        if (use_per_char_colors) {
            const int foreground_color = state.getGlobalColorForPen(State::PEN_FOREGROUND);
            brush_atlas = &_atlasCache.atlasImageForColor(state, foreground_color, -1, map_bank);
        }
        if (brush_atlas != nullptr && !brush_atlas->isNull()) {
            painter.save();
            painter.setOpacity(0.55);
            painter.drawImage(dest_rect, *brush_atlas, _atlasCache.sourceRectForTile(clamped_tile));
            painter.restore();
        }
    }
}

void MapWidget::paintMaterialVision(
    QPainter& painter,
    const State& state,
    int first_col,
    int last_col,
    int first_row,
    int last_row,
    int tile_width,
    int tile_height)
{
    const vchar64::MaterialPalette& material_palette = state.materialPalette();
    const int tile_pixel_width = tile_width * 8;
    const int tile_pixel_height = tile_height * 8;
    const qreal zoom = zoomFactor();

    const int64_t visible_cols = static_cast<int64_t>(last_col - first_col + 1);
    const int64_t visible_rows = static_cast<int64_t>(last_row - first_row + 1);
    if (visible_cols <= 0 || visible_rows <= 0) {
        return;
    }

    const int64_t visible_subchars = visible_cols * visible_rows
        * static_cast<int64_t>(tile_width) * static_cast<int64_t>(tile_height);
    const bool use_zoomed_out_sampler = (static_cast<qreal>(tile_pixel_width) * zoom <= 1.0)
        || (static_cast<qreal>(tile_pixel_height) * zoom <= 1.0);
    if (use_zoomed_out_sampler || visible_subchars > kMaxMaterialVisionSubchars) {
        std::array<QRgb, 16> material_premultiplied { };
        for (size_t id = 0U; id < material_premultiplied.size(); ++id) {
            const QColor overlay = material_palette.colorForId(static_cast<uint8_t>(id));
            if (overlay.alpha() == 0) {
                material_premultiplied[id] = 0U;
            } else {
                material_premultiplied[id] = qPremultiply(
                    qRgba(overlay.red(), overlay.green(), overlay.blue(), 120));
            }
        }

        const qreal region_left = static_cast<qreal>(first_col * tile_pixel_width);
        const qreal region_top = static_cast<qreal>(first_row * tile_pixel_height);
        const qreal region_width = static_cast<qreal>(visible_cols * static_cast<int64_t>(tile_pixel_width));
        const qreal region_height = static_cast<qreal>(visible_rows * static_cast<int64_t>(tile_pixel_height));
        const int sample_width = std::clamp(
            static_cast<int>(std::ceil(region_width * zoom)),
            1,
            std::max(1, width()));
        const int sample_height = std::clamp(
            static_cast<int>(std::ceil(region_height * zoom)),
            1,
            std::max(1, height()));

        if (vchar64::ui::EnsureCanvasScratchBuffer(_zoomedOutScratchBuffer, sample_width, sample_height)) {
            const int64_t total_sub_cols = visible_cols * static_cast<int64_t>(tile_width);
            const int64_t total_sub_rows = visible_rows * static_cast<int64_t>(tile_height);
            for (int sample_y = 0; sample_y < sample_height; ++sample_y) {
                const int64_t sub_y_offset = (static_cast<int64_t>(sample_y) * total_sub_rows)
                    / static_cast<int64_t>(sample_height);
                const int row = std::clamp(
                    first_row + static_cast<int>(sub_y_offset / static_cast<int64_t>(tile_height)),
                    first_row,
                    last_row);
                const int sub_y = static_cast<int>(sub_y_offset % static_cast<int64_t>(tile_height));
                QRgb* const scanline = static_cast<QRgb*>(
                    static_cast<void*>(_zoomedOutScratchBuffer.scanLine(sample_y)));
                for (int sample_x = 0; sample_x < sample_width; ++sample_x) {
                    const int64_t sub_x_offset = (static_cast<int64_t>(sample_x) * total_sub_cols)
                        / static_cast<int64_t>(sample_width);
                    const int col = std::clamp(
                        first_col + static_cast<int>(sub_x_offset / static_cast<int64_t>(tile_width)),
                        first_col,
                        last_col);
                    const int sub_x = static_cast<int>(sub_x_offset % static_cast<int64_t>(tile_width));
                    const QPoint cell(col, row);
                    const int cell_bank = (state.bankCount() > 1)
                        ? state.effectiveBankForCell(cell)
                        : state.mapBankIndex();
                    const int tile_index = state.getTileIndexFromMap(cell);
                    const int char_index = state.getTileCharIndexForBank(cell_bank, tile_index, sub_x, sub_y);
                    if (char_index < 0) {
                        scanline[sample_x] = 0U;
                        continue;
                    }
                    const uint8_t material_id = static_cast<uint8_t>(
                        state.getCharMaterialInBank(cell_bank, char_index) & 0x0FU);
                    scanline[sample_x] = material_premultiplied[material_id];
                }
            }
            painter.drawImage(
                QRectF(region_left, region_top, region_width, region_height),
                _zoomedOutScratchBuffer);
        }
        return;
    }

    const bool draw_labels = (8.0 * zoom) >= 14.0;

    painter.save();
    painter.setPen(Qt::NoPen);
    QFont label_font = painter.font();
    label_font.setPixelSize(6);
    label_font.setBold(true);
    painter.setFont(label_font);

    for (int row = first_row; row <= last_row; ++row) {
        for (int col = first_col; col <= last_col; ++col) {
            const QPoint cell(col, row);
            const int cell_bank = (state.bankCount() > 1)
                ? state.effectiveBankForCell(cell)
                : state.mapBankIndex();
            const int tile_index = state.getTileIndexFromMap(cell);
            const int base_x = col * tile_pixel_width;
            const int base_y = row * tile_pixel_height;
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int char_index = state.getTileCharIndexForBank(cell_bank, tile_index, sub_x, sub_y);
                    if (char_index < 0) {
                        continue;
                    }
                    const uint8_t material_id = state.getCharMaterialInBank(cell_bank, char_index);
                    const QRectF char_rect(
                        static_cast<qreal>(base_x + sub_x * 8),
                        static_cast<qreal>(base_y + sub_y * 8),
                        8.0,
                        8.0);
                    vchar64::ui::PaintMaterialVisionCharCell(
                        painter,
                        char_rect,
                        material_id,
                        material_palette,
                        draw_labels);
                }
            }
        }
    }
    painter.restore();
}

void MapWidget::paintHighlightedCells(
    QPainter& painter,
    int start_col,
    int end_col,
    int start_row,
    int end_row,
    int tile_pixel_width,
    int tile_pixel_height)
{
    if (_highlightedCells.empty() || end_col <= start_col || end_row <= start_row) {
        return;
    }

    int64_t visible_count = 0;
    for (const QPoint& cell : _highlightedCells) {
        if (cell.x() >= start_col && cell.x() < end_col
            && cell.y() >= start_row && cell.y() < end_row) {
            ++visible_count;
            if (visible_count > kMaxRectPreviewGhostCells) {
                break;
            }
        }
    }
    if (visible_count == 0) {
        return;
    }

    painter.save();
    if (visible_count > kMaxRectPreviewGhostCells) {
        const int span_cols = end_col - start_col;
        const int span_rows = end_row - start_row;
        const int sample_width = std::clamp(
            static_cast<int>(std::ceil(static_cast<qreal>(span_cols * tile_pixel_width) * zoomFactor())),
            1,
            std::min(span_cols, kMaxHighlightScratchDimensionPx));
        const int sample_height = std::clamp(
            static_cast<int>(std::ceil(static_cast<qreal>(span_rows * tile_pixel_height) * zoomFactor())),
            1,
            std::min(span_rows, kMaxHighlightScratchDimensionPx));
        if (vchar64::ui::EnsureCanvasScratchBuffer(_zoomedOutScratchBuffer, sample_width, sample_height)) {
            _zoomedOutScratchBuffer.fill(0U);
            const QRgb highlight_pixel = qPremultiply(QColor(255, 200, 52, 168).rgba());
            for (const QPoint& cell : _highlightedCells) {
                if (cell.x() < start_col || cell.x() >= end_col
                    || cell.y() < start_row || cell.y() >= end_row) {
                    continue;
                }
                const int sample_x = static_cast<int>(
                    (static_cast<int64_t>(cell.x() - start_col) * sample_width) / span_cols);
                const int sample_y = static_cast<int>(
                    (static_cast<int64_t>(cell.y() - start_row) * sample_height) / span_rows);
                if (sample_x >= 0 && sample_x < sample_width && sample_y >= 0 && sample_y < sample_height) {
                    QRgb* const scanline = static_cast<QRgb*>(
                        static_cast<void*>(_zoomedOutScratchBuffer.scanLine(sample_y)));
                    scanline[sample_x] = highlight_pixel;
                }
            }
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.drawImage(
                QRectF(
                    static_cast<qreal>(start_col * tile_pixel_width),
                    static_cast<qreal>(start_row * tile_pixel_height),
                    static_cast<qreal>(span_cols * tile_pixel_width),
                    static_cast<qreal>(span_rows * tile_pixel_height)),
                _zoomedOutScratchBuffer);
        }
        painter.restore();
        return;
    }

    QPen highlight_pen(QColor(255, 210, 64, 240));
    highlight_pen.setWidthF(2.0);
    highlight_pen.setCosmetic(true);
    painter.setPen(highlight_pen);
    painter.setBrush(QColor(255, 196, 48, 72));

    for (const QPoint& cell : _highlightedCells) {
        if (cell.x() < start_col || cell.x() >= end_col
            || cell.y() < start_row || cell.y() >= end_row) {
            continue;
        }
        painter.drawRect(QRectF(
            static_cast<qreal>(cell.x() * tile_pixel_width),
            static_cast<qreal>(cell.y() * tile_pixel_height),
            static_cast<qreal>(tile_pixel_width),
            static_cast<qreal>(tile_pixel_height)));
    }
    painter.restore();
}

void MapWidget::paintRoomGrid(
    QPainter& painter,
    const State& state,
    const QRectF& exposed_logical,
    int tile_pixel_width,
    int tile_pixel_height)
{
    const State::RoomGridConfig grid = state.roomGrid();
    if (!grid.enabled) {
        return;
    }

    const int room_width_cells = std::max(1, grid.roomSize.width());
    const int room_height_cells = std::max(1, grid.roomSize.height());
    const qreal room_width_px = static_cast<qreal>(room_width_cells * tile_pixel_width);
    const qreal room_height_px = static_cast<qreal>(room_height_cells * tile_pixel_height);
    const qreal zoom = zoomFactor();
    const bool draw_vertical = (room_width_px * zoom) >= kMinGridSpacingScreenPx;
    const bool draw_horizontal = (room_height_px * zoom) >= kMinGridSpacingScreenPx;
    if (!draw_vertical && !draw_horizontal) {
        return;
    }

    const qreal map_width_px = static_cast<qreal>(_mapSize.width() * tile_pixel_width);
    const qreal map_height_px = static_cast<qreal>(_mapSize.height() * tile_pixel_height);
    const qreal min_x = std::max(0.0, exposed_logical.left());
    const qreal max_x = std::min(map_width_px, exposed_logical.right());
    const qreal min_y = std::max(0.0, exposed_logical.top());
    const qreal max_y = std::min(map_height_px, exposed_logical.bottom());

    painter.save();
    QPen room_pen(QColor(88, 224, 212, 200));
    room_pen.setWidthF(2.0);
    room_pen.setCosmetic(true);
    room_pen.setStyle(Qt::DashDotLine);
    painter.setPen(room_pen);

    if (draw_vertical && min_x <= max_x) {
        const qreal first_x = std::max(room_width_px, std::ceil(min_x / room_width_px) * room_width_px);
        for (qreal line_x = first_x; line_x <= max_x && line_x < map_width_px; line_x += room_width_px) {
            painter.drawLine(QPointF(line_x, min_y), QPointF(line_x, max_y));
        }
    }
    if (draw_horizontal && min_y <= max_y) {
        const qreal first_y = std::max(room_height_px, std::ceil(min_y / room_height_px) * room_height_px);
        for (qreal line_y = first_y; line_y <= max_y && line_y < map_height_px; line_y += room_height_px) {
            painter.drawLine(QPointF(min_x, line_y), QPointF(max_x, line_y));
        }
    }

    if (grid.showRoomIndices
        && (room_width_px * zoom) >= kMinRoomBadgeWidthScreenPx
        && (room_height_px * zoom) >= kMinRoomBadgeHeightScreenPx) {
        const int rooms_x = (_mapSize.width() + room_width_cells - 1) / room_width_cells;
        const int rooms_y = (_mapSize.height() + room_height_cells - 1) / room_height_cells;
        const int start_room_x = std::clamp(static_cast<int>(std::floor(min_x / room_width_px)), 0, rooms_x);
        const int end_room_x = std::clamp(static_cast<int>(std::ceil(max_x / room_width_px)), 0, rooms_x);
        const int start_room_y = std::clamp(static_cast<int>(std::floor(min_y / room_height_px)), 0, rooms_y);
        const int end_room_y = std::clamp(static_cast<int>(std::ceil(max_y / room_height_px)), 0, rooms_y);

        QFont badge_font = painter.font();
        badge_font.setPixelSize(7);
        badge_font.setBold(true);
        painter.setFont(badge_font);
        for (int room_y = start_room_y; room_y < end_room_y; ++room_y) {
            for (int room_x = start_room_x; room_x < end_room_x; ++room_x) {
                const int room_index = room_y * rooms_x + room_x;
                const State::RoomColorOverride* const room_override = state.roomColorOverride(-1, room_index);
                const bool has_custom_colors = (room_override != nullptr);
                const int room_bank_override = state.roomBankOverride(room_index);
                const bool has_custom_bank = (room_bank_override >= 0);
                const bool is_active_room = (room_index == state.activeRoomIndex());
                const QRectF badge_rect = RoomBadgeContentRect(
                    room_x, room_y, room_width_px, room_height_px, has_custom_colors, has_custom_bank);
                if (is_active_room) {
                    QPen active_badge_pen(QColor(255, 224, 102, 245));
                    active_badge_pen.setWidthF(1.5);
                    active_badge_pen.setCosmetic(true);
                    painter.setPen(active_badge_pen);
                    painter.setBrush(QColor(34, 72, 78, 225));
                } else {
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(QColor(18, 42, 46, 195));
                }
                painter.drawRoundedRect(badge_rect, 2.0, 2.0);
                painter.setPen(is_active_room ? QColor(255, 245, 196, 255) : QColor(150, 245, 235, 245));
                const QString badge_text = has_custom_bank
                    ? QStringLiteral("R%1 · B%2").arg(room_index).arg(room_bank_override)
                    : QStringLiteral("R%1").arg(room_index);
                const qreal text_width = has_custom_colors ? (badge_rect.width() - 14.0) : badge_rect.width();
                const QRectF text_rect(
                    badge_rect.left() + (has_custom_colors ? 1.0 : 0.0),
                    badge_rect.top(),
                    text_width,
                    badge_rect.height());
                painter.drawText(text_rect, Qt::AlignCenter, badge_text);
                if (has_custom_colors) {
                    const qreal swatch_start_x = badge_rect.right() - 13.0;
                    const std::array<int, 3> swatch_pens {
                        State::PEN_BACKGROUND,
                        State::PEN_MULTICOLOR1,
                        State::PEN_MULTICOLOR2,
                    };
                    for (size_t swatch_index = 0U; swatch_index < swatch_pens.size(); ++swatch_index) {
                        const QColor swatch = Palette::getColor(
                            room_override->penColors[static_cast<size_t>(swatch_pens[swatch_index])] & 0x0FU);
                        painter.setBrush(swatch);
                        painter.setPen(QColor(255, 255, 255, 160));
                        painter.drawRect(QRectF(
                            swatch_start_x + static_cast<qreal>(swatch_index) * 4.0,
                            badge_rect.top() + 3.0,
                            3.0,
                            4.0));
                    }
                }
            }
        }
    }
    painter.restore();
}

void MapWidget::paintCycledCharsetOverlay(
    QPainter& painter,
    const State& state,
    int start_col,
    int end_col,
    int start_row,
    int end_row,
    int tile_width,
    int tile_height,
    const std::vector<std::vector<uint16_t>>& animated_tile_luts_by_bank)
{
    const vchar64::AnimationSet& animations = state.animationSet();
    if (animations.charCycles.empty()) {
        return;
    }

    const int total_banks = std::max(1, state.bankCount());
    const int map_bank = state.mapBankIndex();
    const State::ForegroundColorMode foreground_mode = state.foregroundColorModeForMap();
    const bool use_per_tile = (foreground_mode == State::FOREGROUND_COLOR_PER_TILE);
    const bool use_per_char = (foreground_mode == State::FOREGROUND_COLOR_PER_CHAR);
    const bool is_bitmap = state.isBitmapModeForMap();
    const int tile_pixel_width = tile_width * 8;
    const int tile_pixel_height = tile_height * 8;

    std::vector<std::vector<uint8_t>> has_cycled_char_by_bank(static_cast<size_t>(total_banks));
    std::vector<std::vector<std::array<uint8_t, 8>>> cycled_glyph_by_bank(static_cast<size_t>(total_banks));
    std::vector<uint8_t> bank_has_any_cycle(static_cast<size_t>(total_banks), 0U);
    bool any_cycled = false;
    for (const vchar64::CharCycleAnimation& cycle : animations.charCycles) {
        if (cycle.bankIndex < 0 || cycle.bankIndex >= total_banks) {
            continue;
        }
        const int bank_chars = state.activeCharCountForBank(cycle.bankIndex);
        const int raw_char = static_cast<int>(cycle.charIndex);
        if (raw_char < 0 || raw_char >= bank_chars) {
            continue;
        }
        const int physical_char = state.effectiveCharIndexForBank(cycle.bankIndex, raw_char);
        if (physical_char < 0 || physical_char >= bank_chars) {
            continue;
        }
        const State::CharsetBuffer& charset = state.getCharsetBufferForBank(cycle.bankIndex);
        const size_t offset = static_cast<size_t>(physical_char) * 8U;
        if (offset + 8U > charset.size()) {
            continue;
        }
        const size_t bank_slot = static_cast<size_t>(cycle.bankIndex);
        if (has_cycled_char_by_bank[bank_slot].empty()) {
            has_cycled_char_by_bank[bank_slot].assign(static_cast<size_t>(std::max(1, bank_chars)), 0U);
            cycled_glyph_by_bank[bank_slot].resize(static_cast<size_t>(std::max(1, bank_chars)));
        }
        has_cycled_char_by_bank[bank_slot][static_cast<size_t>(physical_char)] = 1U;
        cycled_glyph_by_bank[bank_slot][static_cast<size_t>(physical_char)] = vchar64::EvaluateCycledCharGlyph(
            charset.data() + offset,
            cycle,
            _animFrameTick);
        bank_has_any_cycle[bank_slot] = 1U;
        any_cycled = true;
    }
    if (!any_cycled) {
        return;
    }

    // Lazily classify each `(bank, tile)` once per frame so non-cycled tiles
    // skip the `tile_width x tile_height` sub-character scan completely.
    std::vector<std::vector<uint8_t>> tile_cycle_state_by_bank(static_cast<size_t>(total_banks));
    for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
        if (bank_has_any_cycle[static_cast<size_t>(bank_index)] != 0U) {
            tile_cycle_state_by_bank[static_cast<size_t>(bank_index)].assign(
                static_cast<size_t>(std::max(1, state.maxTilesForBank(bank_index))),
                0U);
        }
    }

    std::unordered_map<CycledGlyphCacheKey, QImage, CycledGlyphCacheKeyHash> rendered_glyphs;
    const bool has_multi_banks = (total_banks > 1);
    for (int row = start_row; row < end_row; ++row) {
        for (int col = start_col; col < end_col; ++col) {
            const QPoint cell(col, row);
            const int cell_bank = has_multi_banks ? state.effectiveBankForCell(cell) : map_bank;
            if (cell_bank < 0 || cell_bank >= total_banks
                || bank_has_any_cycle[static_cast<size_t>(cell_bank)] == 0U) {
                continue;
            }
            const int bank_chars = state.activeCharCountForBank(cell_bank);
            const int raw_tile = state.getTileIndexFromMap(cell);
            if (raw_tile < 0) {
                continue;
            }
            int tile_index = raw_tile;
            if (static_cast<size_t>(cell_bank) < animated_tile_luts_by_bank.size()) {
                const std::vector<uint16_t>& bank_lut = animated_tile_luts_by_bank[static_cast<size_t>(cell_bank)];
                if (static_cast<size_t>(raw_tile) < bank_lut.size()) {
                    tile_index = static_cast<int>(bank_lut[static_cast<size_t>(raw_tile)]);
                }
            }
            const size_t bank_slot = static_cast<size_t>(cell_bank);
            std::vector<uint8_t>& tile_cycle_state = tile_cycle_state_by_bank[bank_slot];
            if (tile_index < 0 || static_cast<size_t>(tile_index) >= tile_cycle_state.size()) {
                continue;
            }

            const std::vector<uint8_t>& has_cycled_char = has_cycled_char_by_bank[bank_slot];
            const std::vector<std::array<uint8_t, 8>>& cycled_glyph_lut = cycled_glyph_by_bank[bank_slot];
            uint8_t& cached_tile_state = tile_cycle_state[static_cast<size_t>(tile_index)];
            if (cached_tile_state == 1U) {
                continue;
            }
            if (cached_tile_state == 0U) {
                bool tile_has_cycled = false;
                for (int sub_y = 0; sub_y < tile_height && !tile_has_cycled; ++sub_y) {
                    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                        const int char_index = state.getTileCharIndexForBank(cell_bank, tile_index, sub_x, sub_y);
                        if (char_index < 0 || char_index >= bank_chars) {
                            continue;
                        }
                        const int physical_char = state.effectiveCharIndexForBank(cell_bank, char_index);
                        if (physical_char >= 0 && physical_char < bank_chars
                            && has_cycled_char[static_cast<size_t>(physical_char)] != 0U) {
                            tile_has_cycled = true;
                            break;
                        }
                    }
                }
                cached_tile_state = tile_has_cycled ? 2U : 1U;
                if (!tile_has_cycled) {
                    continue;
                }
            }

            const int tile_key = use_per_tile ? tile_index : -1;
            const int cell_fg = use_per_char ? state.getColorFromMap(cell) : -1;
            const int cell_screen_color = (use_per_char && is_bitmap)
                ? state.getScreenColorFromMap(cell)
                : -1;
            const int cell_room = state.roomIndexForCell(cell);

            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int char_index = state.getTileCharIndexForBank(cell_bank, tile_index, sub_x, sub_y);
                    if (char_index < 0 || char_index >= bank_chars) {
                        continue;
                    }
                    const int physical_char = state.effectiveCharIndexForBank(cell_bank, char_index);
                    if (physical_char < 0 || physical_char >= bank_chars
                        || has_cycled_char[static_cast<size_t>(physical_char)] == 0U) {
                        continue;
                    }

                    const CycledGlyphCacheKey cache_key {
                        cell_bank,
                        cell_room,
                        char_index,
                        tile_key,
                        cell_fg,
                        cell_screen_color,
                    };
                    auto rendered_it = rendered_glyphs.find(cache_key);
                    if (rendered_it == rendered_glyphs.end()) {
                        QImage glyph_image(8, 8, QImage::Format_ARGB32_Premultiplied);
                        DocumentImageRenderer::drawCharGlyphToImage(
                            state,
                            glyph_image,
                            0,
                            0,
                            cycled_glyph_lut[static_cast<size_t>(physical_char)].data(),
                            char_index,
                            tile_key,
                            -1,
                            cell,
                            cell_bank);
                        rendered_it = rendered_glyphs.emplace(cache_key, std::move(glyph_image)).first;
                    }

                    const QRectF dest_rect(
                        static_cast<qreal>(col * tile_pixel_width + sub_x * 8),
                        static_cast<qreal>(row * tile_pixel_height + sub_y * 8),
                        8.0,
                        8.0);
                    painter.drawImage(dest_rect, rendered_it->second);
                }
            }
        }
    }
}

void MapWidget::paintEntitiesAndZones(
    QPainter& painter,
    const State& state,
    int start_col,
    int end_col,
    int start_row,
    int end_row,
    int tile_pixel_width,
    int tile_pixel_height)
{
    const vchar64::MapEntityLayer& layer = state.entityLayer();
    if (layer.isEmpty()) {
        return;
    }

    const qreal zoom = zoomFactor();
    const bool draw_labels = (static_cast<qreal>(tile_pixel_width) * zoom) >= 14.0;

    std::array<const vchar64::EntityType*, 256> entity_type_lut { };
    for (const vchar64::EntityType& entity_type : state.entityTypes()) {
        if (entity_type_lut[static_cast<size_t>(entity_type.typeId)] == nullptr) {
            entity_type_lut[static_cast<size_t>(entity_type.typeId)] = &entity_type;
        }
    }

    painter.save();
    QFont label_font = painter.font();
    label_font.setPixelSize(std::max(5, std::min(8, tile_pixel_height - 2)));
    label_font.setBold(true);
    painter.setFont(label_font);

    // Draw trigger zones beneath point entities so entity badges remain clickable and readable.
    for (const vchar64::MapTriggerZone& zone : layer.zones) {
        const int zone_left = static_cast<int>(zone.x);
        const int zone_top = static_cast<int>(zone.y);
        const int zone_right = zone_left + static_cast<int>(zone.width);
        const int zone_bottom = zone_top + static_cast<int>(zone.height);
        if (zone_right <= start_col || zone_left >= end_col
            || zone_bottom <= start_row || zone_top >= end_row) {
            continue;
        }
        const QRectF zone_rect(
            static_cast<qreal>(zone_left * tile_pixel_width),
            static_cast<qreal>(zone_top * tile_pixel_height),
            static_cast<qreal>(static_cast<int>(zone.width) * tile_pixel_width),
            static_cast<qreal>(static_cast<int>(zone.height) * tile_pixel_height));
        QPen zone_pen(QColor(110, 235, 190, 220));
        zone_pen.setWidthF(1.5);
        zone_pen.setStyle(Qt::DashLine);
        zone_pen.setCosmetic(true);
        painter.setPen(zone_pen);
        painter.setBrush(QColor(110, 235, 190, 42));
        painter.drawRect(zone_rect);

        if (draw_labels) {
            const QString tag_label = zone.name.isEmpty()
                ? QStringLiteral("Z#%1").arg(static_cast<int>(zone.tag))
                : QStringLiteral("%1 (#%2)").arg(zone.name).arg(static_cast<int>(zone.tag));
            painter.setPen(QColor(215, 255, 240, 240));
            painter.drawText(zone_rect.adjusted(2.0, 1.0, -2.0, -1.0), Qt::AlignLeft | Qt::AlignTop, tag_label);
        }
    }

    for (const vchar64::MapEntity& entity : layer.entities) {
        const int entity_x = static_cast<int>(entity.x);
        const int entity_y = static_cast<int>(entity.y);
        if (entity_x >= _mapSize.width()
            || entity_y >= _mapSize.height()
            || entity_x < start_col || entity_x >= end_col
            || entity_y < start_row || entity_y >= end_row) {
            continue;
        }
        const vchar64::EntityType* const entity_type = entity_type_lut[static_cast<size_t>(entity.typeId)];
        QColor fill_color = (entity_type != nullptr && entity_type->color.isValid())
            ? entity_type->color
            : vchar64::EntityType::defaultColor(entity.typeId);
        fill_color.setAlpha(205);

        const QRectF cell_rect(
            static_cast<qreal>(entity_x * tile_pixel_width) + 0.5,
            static_cast<qreal>(entity_y * tile_pixel_height) + 0.5,
            static_cast<qreal>(tile_pixel_width) - 1.0,
            static_cast<qreal>(tile_pixel_height) - 1.0);

        QPen border_pen(QColor(255, 255, 255, 230));
        border_pen.setWidthF(1.0);
        border_pen.setCosmetic(true);
        painter.setPen(border_pen);
        painter.setBrush(fill_color);
        painter.drawRoundedRect(cell_rect, 1.5, 1.5);

        if (draw_labels) {
            const QString badge = (entity_type != nullptr)
                ? entity_type->shortBadge()
                : QStringLiteral("%1").arg(static_cast<int>(entity.typeId), 2, 16, QChar('0')).toUpper();
            const int luminance = (fill_color.red() * 299 + fill_color.green() * 587 + fill_color.blue() * 114) / 1000;
            painter.setPen(luminance >= 150 ? QColor(16, 16, 20, 245) : QColor(255, 255, 255, 245));
            painter.drawText(cell_rect, Qt::AlignCenter, badge);
        }
    }
    painter.restore();
}
