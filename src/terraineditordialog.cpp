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

#include "terraineditordialog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QCache>
#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QLatin1String>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSize>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "core/documentimagerenderer.h"
#include "state.h"

namespace {

constexpr int kMinTileDrawPixels = 40;
constexpr int kMaxTileDrawPixels = 96;
constexpr int kDefaultTileDrawPixels = 60;
constexpr int kFooterStripHeight = 15;
constexpr int kCanvasPadding = 6;
constexpr int kTilesetColumns = 8;
constexpr int kMaxCachedThumbnails = 512;
constexpr int kMaxCachedThumbEdge = 96;

constexpr int kPatternMatrixCols = 4;
constexpr int kPatternMatrixRows = 4;
constexpr int kPatternCellPixels = 50;
constexpr int kPatternCellGap = 4;

constexpr int kSandboxCols = 6;
constexpr int kSandboxRows = 6;
constexpr int kSandboxCellPixels = 32;

// Human-friendly 4x4 ordering for Edge 4-bit (NESW) patterns:
// Row 0: Isolated, Vertical, Horizontal, 4-way Cross
// Row 1: 4 End-caps (N, E, S, W)
// Row 2: 4 Corners (NE, ES, SW, WN)
// Row 3: 4 T-junctions (NES, ESW, SWN, WNE)
constexpr std::array<uint8_t, 16> kEdgePatternOrder { {
    0x00U,
    0x05U,
    0x0AU,
    0x0FU,
    0x01U,
    0x02U,
    0x04U,
    0x08U,
    0x03U,
    0x06U,
    0x0CU,
    0x09U,
    0x07U,
    0x0EU,
    0x0DU,
    0x0BU,
} };

// Human-friendly 4x4 ordering for 2-terrain Corner 4-bit (NW=1, NE=2, SW=4, SE=8):
// Row 0: Empty, Full, Diag \, Diag /
// Row 1: 4 Outer corner tips (NW, NE, SW, SE)
// Row 2: 4 Straight edges (Top, Right, Bottom, Left)
// Row 3: 4 Inner concave corners (missing SE, SW, NE, NW)
constexpr std::array<uint8_t, 16> kCornerPatternOrder { {
    0x00U,
    0x0FU,
    0x09U,
    0x06U,
    0x01U,
    0x02U,
    0x04U,
    0x08U,
    0x03U,
    0x0AU,
    0x0CU,
    0x05U,
    0x07U,
    0x0BU,
    0x0DU,
    0x0EU,
} };

// Returns a short descriptive label for an Edge 4-bit NESW mask `bits` (`0..15`).
[[nodiscard]] QString EdgeMaskLabel(uint8_t bits)
{
    switch (bits & 0x0FU) {
    case 0x00U:
        return TerrainEditorDialog::tr("Isolated (no neighbors)");
    case 0x01U:
        return TerrainEditorDialog::tr("End-cap N");
    case 0x02U:
        return TerrainEditorDialog::tr("End-cap E");
    case 0x03U:
        return TerrainEditorDialog::tr("Corner N+E");
    case 0x04U:
        return TerrainEditorDialog::tr("End-cap S");
    case 0x05U:
        return TerrainEditorDialog::tr("Straight N+S");
    case 0x06U:
        return TerrainEditorDialog::tr("Corner E+S");
    case 0x07U:
        return TerrainEditorDialog::tr("T-junction N+E+S");
    case 0x08U:
        return TerrainEditorDialog::tr("End-cap W");
    case 0x09U:
        return TerrainEditorDialog::tr("Corner W+N");
    case 0x0AU:
        return TerrainEditorDialog::tr("Straight E+W");
    case 0x0BU:
        return TerrainEditorDialog::tr("T-junction W+N+E");
    case 0x0CU:
        return TerrainEditorDialog::tr("Corner S+W");
    case 0x0DU:
        return TerrainEditorDialog::tr("T-junction S+W+N");
    case 0x0EU:
        return TerrainEditorDialog::tr("T-junction E+S+W");
    case 0x0FU:
        return TerrainEditorDialog::tr("Cross N+E+S+W");
    default:
        return QString();
    }
}

// Returns a short descriptive label for a 2-terrain Corner 4-bit mask `bits`
// (`bit0=NW, bit1=NE, bit2=SW, bit3=SE`).
[[nodiscard]] QString CornerMaskLabel(uint8_t bits)
{
    switch (bits & 0x0FU) {
    case 0x00U:
        return TerrainEditorDialog::tr("Empty (no corners)");
    case 0x01U:
        return TerrainEditorDialog::tr("Outer tip NW");
    case 0x02U:
        return TerrainEditorDialog::tr("Outer tip NE");
    case 0x03U:
        return TerrainEditorDialog::tr("Top edge (NW+NE)");
    case 0x04U:
        return TerrainEditorDialog::tr("Outer tip SW");
    case 0x05U:
        return TerrainEditorDialog::tr("Left edge (NW+SW)");
    case 0x06U:
        return TerrainEditorDialog::tr("Diagonal NE+SW");
    case 0x07U:
        return TerrainEditorDialog::tr("Inner corner (open SE)");
    case 0x08U:
        return TerrainEditorDialog::tr("Outer tip SE");
    case 0x09U:
        return TerrainEditorDialog::tr("Diagonal NW+SE");
    case 0x0AU:
        return TerrainEditorDialog::tr("Right edge (NE+SE)");
    case 0x0BU:
        return TerrainEditorDialog::tr("Inner corner (open SW)");
    case 0x0CU:
        return TerrainEditorDialog::tr("Bottom edge (SW+SE)");
    case 0x0DU:
        return TerrainEditorDialog::tr("Inner corner (open NE)");
    case 0x0EU:
        return TerrainEditorDialog::tr("Inner corner (open NW)");
    case 0x0FU:
        return TerrainEditorDialog::tr("Full fill (all 4 corners)");
    default:
        return QString();
    }
}

// Draws a crisp miniature schematic diagram representing 4-bit Edge or Corner
// mask `bits` inside `rect` using `accent_color`.
void DrawPatternSchematic(
    QPainter& painter,
    const QRect& rect,
    vchar64::TerrainMatchType match_type,
    uint8_t bits,
    const QColor& accent_color,
    bool subtle)
{
    QColor fill = accent_color;
    fill.setAlpha(subtle ? 145 : 220);
    QColor outline(15, 15, 15, subtle ? 140 : 210);

    if (match_type == vchar64::TerrainMatchType::kEdge4) {
        const int cx = rect.center().x();
        const int cy = rect.center().y();
        const int thickness = std::max(4, std::min(rect.width(), rect.height()) / 4);
        const int half_t = thickness / 2;
        const QRect center_box(cx - half_t, cy - half_t, thickness, thickness);

        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        painter.drawRect(center_box);

        if ((bits & 0x01U) != 0U) { // North
            painter.drawRect(QRect(cx - half_t, rect.top(), thickness, cy - rect.top() + half_t));
        }
        if ((bits & 0x02U) != 0U) { // East
            painter.drawRect(QRect(cx - half_t, cy - half_t, rect.right() - cx + half_t + 1, thickness));
        }
        if ((bits & 0x04U) != 0U) { // South
            painter.drawRect(QRect(cx - half_t, cy - half_t, thickness, rect.bottom() - cy + half_t + 1));
        }
        if ((bits & 0x08U) != 0U) { // West
            painter.drawRect(QRect(rect.left(), cy - half_t, cx - rect.left() + half_t, thickness));
        }

        painter.setPen(outline);
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(center_box);
        return;
    }

    const int half_w = rect.width() / 2;
    const int half_h = rect.height() / 2;
    const std::array<QRect, 4> quads { {
        QRect(rect.left(), rect.top(), half_w, half_h),
        QRect(rect.left() + half_w, rect.top(), rect.width() - half_w, half_h),
        QRect(rect.left(), rect.top() + half_h, half_w, rect.height() - half_h),
        QRect(rect.left() + half_w, rect.top() + half_h, rect.width() - half_w, rect.height() - half_h),
    } };
    for (size_t corner_index = 0U; corner_index < 4U; ++corner_index) {
        if ((bits & (1U << corner_index)) != 0U) {
            painter.fillRect(quads[corner_index], fill);
        }
    }
    painter.setPen(outline);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(rect.adjusted(0, 0, -1, -1));
}

// Creates a small schematic icon for the starter mode buttons.
[[nodiscard]] QIcon CreateModeStarterIcon(vchar64::TerrainMatchType match_type)
{
    QPixmap pixmap(32, 32);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, false);

    const QRect box(2, 2, 28, 28);
    painter.fillRect(box, QColor(38, 42, 48));
    painter.setPen(QColor(110, 120, 134));
    painter.drawRect(box.adjusted(0, 0, -1, -1));

    if (match_type == vchar64::TerrainMatchType::kEdge4) {
        // T-junction wall schematic (N+E+W).
        DrawPatternSchematic(painter, box.adjusted(3, 3, -3, -3), match_type, 0x0BU, QColor(72, 199, 116), false);
    } else {
        // Organic island corner schematic (NW+NE+SW filled, SE water).
        DrawPatternSchematic(painter, box.adjusted(3, 3, -3, -3), match_type, 0x07U, QColor(46, 156, 245), false);
    }
    return QIcon(pixmap);
}

// Draws an Edge 4-bit or Corner 4-bit terrain mask overlay inside `art_rect`
// while keeping underlying C64 pixel art legible.
void DrawTileMaskOverlay(
    QPainter& painter,
    const QRect& art_rect,
    const vchar64::TerrainSet& set,
    const vchar64::TerrainTileMask& mask,
    bool strong_tint)
{
    const int width = art_rect.width();
    const int height = art_rect.height();

    if (set.matchType == vchar64::TerrainMatchType::kEdge4) {
        if (mask.baseTerrain == 0U || static_cast<size_t>(mask.baseTerrain) > set.terrains.size()) {
            return;
        }
        const QColor base_color = set.terrains[static_cast<size_t>(mask.baseTerrain - 1U)].color;
        const int band = std::max(5, std::min(width, height) / 5);

        // Subtle frame tint when strong_tint is active.
        if (strong_tint) {
            QColor wash = base_color;
            wash.setAlpha(65);
            painter.fillRect(art_rect, wash);
        }

        // Center indicator for terrain membership (especially important for isolated 0000 tiles).
        const int dot_size = std::max(6, band + 1);
        const QRect center_dot(
            art_rect.center().x() - dot_size / 2,
            art_rect.center().y() - dot_size / 2,
            dot_size,
            dot_size);
        QColor center_fill = base_color;
        center_fill.setAlpha(185);
        painter.fillRect(center_dot, center_fill);
        painter.setPen(QColor(15, 15, 15, 220));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(center_dot.adjusted(0, 0, -1, -1));

        // High-contrast edge bars with dark 1px outline so they pop over dark or light tiles.
        QColor bar_color = base_color;
        bar_color.setAlpha(235);
        const auto draw_bar = [&](const QRect& bar_rect) {
            painter.fillRect(bar_rect, bar_color);
            painter.setPen(QColor(12, 12, 12, 220));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(bar_rect.adjusted(0, 0, -1, -1));
        };

        if (mask.sides[0] != 0U) { // North
            draw_bar(QRect(art_rect.left() + band, art_rect.top(), width - 2 * band, band));
        }
        if (mask.sides[1] != 0U) { // East
            draw_bar(QRect(art_rect.right() - band + 1, art_rect.top() + band, band, height - 2 * band));
        }
        if (mask.sides[2] != 0U) { // South
            draw_bar(QRect(art_rect.left() + band, art_rect.bottom() - band + 1, width - 2 * band, band));
        }
        if (mask.sides[3] != 0U) { // West
            draw_bar(QRect(art_rect.left(), art_rect.top() + band, band, height - 2 * band));
        }
        return;
    }

    // Corner 4-bit (Wang): crisp corner brackets/dots by default, or stronger
    // quadrant tint when requested so dark pixel art stays easy to read.
    const int half_w = width / 2;
    const int half_h = height / 2;
    const int marker = std::max(7, std::min(half_w, half_h) / 2);
    const std::array<QRect, 4> quads { {
        QRect(art_rect.left(), art_rect.top(), half_w, half_h),
        QRect(art_rect.left() + half_w, art_rect.top(), width - half_w, half_h),
        QRect(art_rect.left(), art_rect.top() + half_h, half_w, height - half_h),
        QRect(art_rect.left() + half_w, art_rect.top() + half_h, width - half_w, height - half_h),
    } };
    const std::array<QRect, 4> corner_pins { {
        QRect(art_rect.left() + 1, art_rect.top() + 1, marker, marker),
        QRect(art_rect.right() - marker, art_rect.top() + 1, marker, marker),
        QRect(art_rect.left() + 1, art_rect.bottom() - marker, marker, marker),
        QRect(art_rect.right() - marker, art_rect.bottom() - marker, marker, marker),
    } };

    for (size_t corner_index = 0U; corner_index < 4U; ++corner_index) {
        const uint8_t terrain_id = mask.sides[corner_index];
        if (terrain_id == 0U || static_cast<size_t>(terrain_id) > set.terrains.size()) {
            continue;
        }
        const QColor color = set.terrains[static_cast<size_t>(terrain_id - 1U)].color;
        QColor wash = color;
        wash.setAlpha(strong_tint ? 150 : 65);
        painter.fillRect(quads[corner_index], wash);

        QColor pin_fill = color;
        pin_fill.setAlpha(240);
        painter.fillRect(corner_pins[corner_index], pin_fill);
        painter.setPen(QColor(12, 12, 12, 220));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(corner_pins[corner_index].adjusted(0, 0, -1, -1));
    }
}

// Finds the first tile tagged with 4-bit pattern `pattern_bits` for `terrain_id`,
// plus the total number of tiles matching that pattern (to flag duplicates).
struct PatternMatchInfo {
    std::optional<uint16_t> first_tile;
    int match_count = 0;
};

[[nodiscard]] PatternMatchInfo FindTilesMatchingPattern(
    const vchar64::TerrainSet& set,
    uint8_t terrain_id,
    uint8_t pattern_bits)
{
    PatternMatchInfo info;
    if (terrain_id == 0U) {
        return info;
    }

    for (const auto& [tile_id, mask] : set.tileMasks) {
        bool matches = false;
        if (set.matchType == vchar64::TerrainMatchType::kEdge4) {
            matches = (mask.baseTerrain == terrain_id) && (mask.edgeBitmask() == pattern_bits);
        } else {
            uint8_t bits = 0U;
            bool only_target_or_zero = true;
            for (size_t corner_index = 0U; corner_index < 4U; ++corner_index) {
                if (mask.sides[corner_index] == terrain_id) {
                    bits = static_cast<uint8_t>(bits | (1U << corner_index));
                } else if (mask.sides[corner_index] != 0U) {
                    only_target_or_zero = false;
                    break;
                }
            }
            matches = only_target_or_zero && (bits == pattern_bits);
        }

        if (matches) {
            if (!info.first_tile.has_value()) {
                info.first_tile = tile_id;
            }
            ++info.match_count;
        }
    }
    return info;
}

// Builds a `TerrainTileMask` for `pattern_bits` and `terrain_id`.
[[nodiscard]] vchar64::TerrainTileMask MakeMaskFromPattern(
    vchar64::TerrainMatchType match_type,
    uint8_t terrain_id,
    uint8_t pattern_bits)
{
    vchar64::TerrainTileMask mask;
    if (match_type == vchar64::TerrainMatchType::kEdge4) {
        mask.baseTerrain = terrain_id;
        for (size_t corner_index = 0U; corner_index < 4U; ++corner_index) {
            mask.sides[corner_index] = ((pattern_bits & (1U << corner_index)) != 0U) ? terrain_id : uint8_t { 0U };
        }
    } else {
        mask.baseTerrain = 0U;
        for (size_t corner_index = 0U; corner_index < 4U; ++corner_index) {
            mask.sides[corner_index] = ((pattern_bits & (1U << corner_index)) != 0U) ? terrain_id : uint8_t { 0U };
        }
    }
    return mask;
}

// Formats a single terrain list row label including live pattern coverage.
[[nodiscard]] QString FormatTerrainListLabel(
    const vchar64::TerrainSet& set,
    size_t terrain_index)
{
    const int covered = set.coveredPatternCount(static_cast<uint8_t>(terrain_index + 1U));
    const int total_patterns = (set.matchType == vchar64::TerrainMatchType::kCorner4) ? 15 : 16;
    return QStringLiteral("%1: %2 (%3/%4)")
        .arg(terrain_index + 1U)
        .arg(set.terrains[terrain_index].name)
        .arg(covered)
        .arg(total_patterns);
}

} // namespace

// Shared bounded lazy tile thumbnail cache used by the tileset canvas,
// 16-pattern checklist, Erase Tile preview, and 6x6 test sandbox.
class TerrainTileThumbnails final {
public:
    explicit TerrainTileThumbnails(const State& state)
        : _state(&state)
        , _bankIndex(state.activeBankIndex())
    {
        _cache.setMaxCost(kMaxCachedThumbnails);
        _maxTiles = std::max(1, state.maxTilesForBank(_bankIndex));
        const State::TileProperties tile_properties = state.tilePropertiesForBank(_bankIndex);
        _tileWidth = std::max(1, tile_properties.size.width());
        _tileHeight = std::max(1, tile_properties.size.height());
    }

    void setBankIndex(int bank_index)
    {
        const int clamped_bank = (!_state.isNull())
            ? std::clamp(bank_index, 0, std::max(0, _state->bankCount() - 1))
            : 0;
        const int next_max_tiles = (!_state.isNull())
            ? std::max(1, _state->maxTilesForBank(clamped_bank))
            : _maxTiles;
        const State::TileProperties next_tile_properties = (!_state.isNull())
            ? _state->tilePropertiesForBank(clamped_bank)
            : State::TileProperties { QSize(_tileWidth, _tileHeight), 1 };
        const int next_tile_width = std::max(1, next_tile_properties.size.width());
        const int next_tile_height = std::max(1, next_tile_properties.size.height());
        if (clamped_bank == _bankIndex
            && next_max_tiles == _maxTiles
            && next_tile_width == _tileWidth
            && next_tile_height == _tileHeight) {
            return;
        }
        _bankIndex = clamped_bank;
        _maxTiles = next_max_tiles;
        _tileWidth = next_tile_width;
        _tileHeight = next_tile_height;
        _cache.clear();
    }

    [[nodiscard]] int bankIndex() const noexcept
    {
        return _bankIndex;
    }

    [[nodiscard]] int maxTiles() const noexcept
    {
        return _maxTiles;
    }

    // Lazily rasterizes `tile_index` into a bounded LRU cache capped at
    // `kMaxCachedThumbEdge` pixels per side so arbitrary 4096-tile projects
    // stay within a few megabytes of memory and zoom changes cost zero reallocs.
    [[nodiscard]] QImage imageForTile(int tile_index)
    {
        const int clamped = std::clamp(tile_index, 0, std::max(0, _maxTiles - 1));
        if (const QImage* const cached = _cache.object(clamped)) {
            return *cached;
        }

        const int tile_px_w = _tileWidth * 8;
        const int tile_px_h = _tileHeight * 8;
        if (_scratch.width() != tile_px_w
            || _scratch.height() != tile_px_h
            || _scratch.format() != QImage::Format_ARGB32) {
            _scratch = QImage(tile_px_w, tile_px_h, QImage::Format_ARGB32);
        }

        QImage result;
        if (!_state.isNull() && !_scratch.isNull()) {
            _scratch.fill(Qt::black);
            DocumentImageRenderer::drawTileToImage(
                *_state,
                _scratch,
                0,
                0,
                clamped,
                _tileWidth,
                _tileHeight,
                false,
                -1,
                -1,
                -1,
                _bankIndex);
            if (tile_px_w > kMaxCachedThumbEdge || tile_px_h > kMaxCachedThumbEdge) {
                result = _scratch.scaled(
                    kMaxCachedThumbEdge,
                    kMaxCachedThumbEdge,
                    Qt::KeepAspectRatio,
                    Qt::FastTransformation);
            } else {
                result = _scratch.copy();
            }
        }
        _cache.insert(clamped, new QImage(result));
        return result;
    }

private:
    QPointer<const State> _state;
    QCache<int, QImage> _cache;
    QImage _scratch;
    int _bankIndex = 0;
    int _maxTiles = 1;
    int _tileWidth = 1;
    int _tileHeight = 1;
};

// Zoomable interactive tileset grid widget that renders tile thumbnails with a
// non-overlapping bottom index strip, crisp Edge/Corner mask overlays, and
// click-and-drag mask painting.
class TerrainTilesetCanvas final : public QWidget {
public:
    explicit TerrainTilesetCanvas(TerrainTileThumbnails* thumbnails, QWidget* parent = nullptr)
        : QWidget(parent)
        , _thumbnails(thumbnails)
        , _maxTiles(thumbnails != nullptr ? thumbnails->maxTiles() : 1)
    {
        setMouseTracking(true);
        setMinimumSize(computeCanvasSize());
    }

    void setContext(vchar64::TerrainSet* set, uint8_t active_terrain_id)
    {
        _terrainSet = set;
        _activeTerrainId = active_terrain_id;
        _dragActive = false;
        _lastDragTile = -1;
        _lastDragZone = -1;
        const int next_max = (_thumbnails != nullptr) ? std::max(1, _thumbnails->maxTiles()) : 1;
        if (next_max != _maxTiles) {
            _maxTiles = next_max;
            _selectedTile = std::clamp(_selectedTile, 0, std::max(0, _maxTiles - 1));
            _hoverTile = -1;
            _hoverZone = -1;
            const QSize next_size = computeCanvasSize();
            setMinimumSize(next_size);
            resize(next_size);
            updateGeometry();
        }
        update();
    }

    // Clears non-owning pointers and callbacks prior to parent container teardown.
    void detach()
    {
        _terrainSet = nullptr;
        _thumbnails = nullptr;
        _dragActive = false;
        _lastDragTile = -1;
        _lastDragZone = -1;
        onMasksChanged = nullptr;
        onSelectedTileChanged = nullptr;
        onEmptyTilePicked = nullptr;
        onHoverHintChanged = nullptr;
    }

    // Re-emits the hover hint for the current cursor cell (or default tip when
    // not hovered) without losing active hover context.
    void refreshHoverHint()
    {
        emitHoverHint();
    }

    void setTileDrawSize(int pixels)
    {
        const int clamped = std::clamp(pixels, kMinTileDrawPixels, kMaxTileDrawPixels);
        if (clamped == _tileDrawPixels) {
            return;
        }
        _tileDrawPixels = clamped;
        const QSize next_size = computeCanvasSize();
        setMinimumSize(next_size);
        resize(next_size);
        updateGeometry();
        update();
    }

    void setStrongTint(bool strong_tint)
    {
        if (_strongTint != strong_tint) {
            _strongTint = strong_tint;
            update();
        }
    }

    void setPickEmptyTileMode(bool enabled)
    {
        if (_pickEmptyTileMode != enabled) {
            _pickEmptyTileMode = enabled;
            setCursor(enabled ? Qt::CrossCursor : Qt::ArrowCursor);
            update();
        }
    }

    void setSelectedTile(int tile_index)
    {
        const int clamped = std::clamp(tile_index, 0, std::max(0, _maxTiles - 1));
        if (_selectedTile != clamped) {
            _selectedTile = clamped;
            update();
        }
    }

    [[nodiscard]] int selectedTile() const noexcept
    {
        return _selectedTile;
    }

    [[nodiscard]] QRect rectForTile(int tile_index) const noexcept
    {
        const int clamped = std::clamp(tile_index, 0, std::max(0, _maxTiles - 1));
        const int col = clamped % kTilesetColumns;
        const int row = clamped / kTilesetColumns;
        return cellRectFor(col, row);
    }

    std::function<void()> onMasksChanged;
    std::function<void(int)> onSelectedTileChanged;
    std::function<void(int)> onEmptyTilePicked;
    std::function<void(const QString&)> onHoverHintChanged;

protected:
    [[nodiscard]] QSize sizeHint() const override
    {
        return computeCanvasSize();
    }

    void paintEvent(QPaintEvent* event) override
    {
        const QRect exposed = event->rect();
        QPainter painter(this);
        painter.fillRect(exposed, palette().color(QPalette::Base));

        const int pitch_y = cellHeight() + kCellGap;
        const int total_rows = std::max(1, (_maxTiles + kTilesetColumns - 1) / kTilesetColumns);
        const int exposed_bottom = exposed.top() + exposed.height();
        const int first_row = (exposed.top() > kCanvasPadding)
            ? std::clamp((exposed.top() - kCanvasPadding) / pitch_y, 0, total_rows)
            : 0;
        const int end_row = (exposed_bottom > kCanvasPadding)
            ? std::clamp((exposed_bottom - kCanvasPadding + pitch_y - 1) / pitch_y, 0, total_rows)
            : 0;
        const int first_tile = first_row * kTilesetColumns;
        const int last_tile = std::min(_maxTiles, end_row * kTilesetColumns);

        QFont footer_font = painter.font();
        footer_font.setPixelSize(10);
        painter.setFont(footer_font);

        const QColor border_color = palette().color(QPalette::Mid);
        const QColor footer_bg = palette().color(QPalette::AlternateBase);
        const QColor footer_fg = palette().color(QPalette::Text);
        const QColor accent = palette().color(QPalette::Highlight);

        for (int tile_index = first_tile; tile_index < last_tile; ++tile_index) {
            const int col = tile_index % kTilesetColumns;
            const int row = tile_index / kTilesetColumns;
            const QRect outer_rect = cellRectFor(col, row);
            const QRect art_rect = artRectFor(outer_rect);
            const QRect footer_rect(
                outer_rect.left(),
                art_rect.bottom() + 1,
                outer_rect.width(),
                kFooterStripHeight);

            if (_thumbnails != nullptr) {
                const QImage& thumbnail = _thumbnails->imageForTile(tile_index);
                if (!thumbnail.isNull()) {
                    painter.drawImage(art_rect, thumbnail);
                }
            }

            if (_terrainSet != nullptr) {
                const auto it = _terrainSet->tileMasks.find(static_cast<uint16_t>(tile_index));
                if (it != _terrainSet->tileMasks.end()) {
                    DrawTileMaskOverlay(painter, art_rect, *_terrainSet, it->second, _strongTint);
                }

                // Live hover zone highlight.
                if (tile_index == _hoverTile) {
                    if (_pickEmptyTileMode) {
                        painter.fillRect(art_rect, QColor(255, 215, 64, 90));
                        painter.setPen(QPen(QColor(255, 215, 64), 2));
                        painter.setBrush(Qt::NoBrush);
                        painter.drawRect(art_rect.adjusted(1, 1, -1, -1));
                    } else if (_hoverZone >= 0) {
                        const QRect zone_rect = zoneRectFor(art_rect, _hoverZone);
                        painter.fillRect(zone_rect, QColor(255, 255, 255, 100));
                        painter.setPen(QColor(255, 255, 255, 235));
                        painter.setBrush(Qt::NoBrush);
                        painter.drawRect(zone_rect.adjusted(0, 0, -1, -1));
                    }
                }
            }

            // Dedicated non-overlapping footer strip for tile index & Erase Tile badge.
            const bool is_empty_tile = (_terrainSet != nullptr
                && static_cast<int>(_terrainSet->emptyTile) == tile_index);
            const bool is_selected = (tile_index == _selectedTile);
            QColor strip_bg = footer_bg;
            QColor strip_fg = footer_fg;
            if (is_selected) {
                strip_bg = accent;
                strip_fg = palette().color(QPalette::HighlightedText);
            } else if (is_empty_tile) {
                strip_bg = QColor(74, 58, 28);
                strip_fg = QColor(255, 224, 130);
            }
            painter.fillRect(footer_rect, strip_bg);
            painter.setPen(strip_fg);
            const QString label = is_empty_tile
                ? QStringLiteral("#%1 E").arg(tile_index)
                : QStringLiteral("#%1").arg(tile_index);
            painter.drawText(footer_rect, Qt::AlignCenter, label);

            // Outer cell border (accented when selected).
            if (is_selected) {
                painter.setPen(QPen(accent, 2));
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(outer_rect.adjusted(0, 0, -1, -1));
            } else {
                painter.setPen(border_color);
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(outer_rect.adjusted(0, 0, -1, -1));
            }
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const HitResult hit = hitTest(event->pos());
        if (hit.tile != _hoverTile || hit.zone != _hoverZone) {
            _hoverTile = hit.tile;
            _hoverZone = hit.zone;
            emitHoverHint();
            update();
        }

        if (_dragActive && !_pickEmptyTileMode && hit.tile >= 0 && hit.zone >= 0) {
            if (hit.tile != _lastDragTile || hit.zone != _lastDragZone) {
                applyZoneEdit(hit.tile, hit.zone, _dragRightButton, _dragSetValue, true);
                _lastDragTile = hit.tile;
                _lastDragZone = hit.zone;
            }
        }
    }

    void leaveEvent(QEvent* event) override
    {
        Q_UNUSED(event)
        if (_hoverTile != -1 || _hoverZone != -1) {
            _hoverTile = -1;
            _hoverZone = -1;
            emitHoverHint();
            update();
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton && event->button() != Qt::RightButton) {
            return;
        }
        const HitResult hit = hitTest(event->pos());
        if (hit.tile < 0) {
            return;
        }

        if (_pickEmptyTileMode) {
            if (event->button() == Qt::LeftButton && onEmptyTilePicked) {
                onEmptyTilePicked(hit.tile);
            }
            return;
        }

        if (_selectedTile != hit.tile) {
            _selectedTile = hit.tile;
            if (onSelectedTileChanged) {
                onSelectedTileChanged(_selectedTile);
            }
        }

        if (_terrainSet == nullptr || hit.zone < 0) {
            update();
            return;
        }

        const bool is_right = (event->button() == Qt::RightButton);
        if (!is_right && (_activeTerrainId == 0U || static_cast<size_t>(_activeTerrainId) > _terrainSet->terrains.size())) {
            update();
            return;
        }

        // Determine whether this drag gesture paints (true) or clears (false)
        // from the clicked zone's current state.
        bool desired_value = !is_right;
        if (!is_right) {
            desired_value = !isZoneSetForActiveTerrain(hit.tile, hit.zone);
        }

        _dragActive = true;
        _dragRightButton = is_right;
        _dragSetValue = desired_value;
        _lastDragTile = hit.tile;
        _lastDragZone = hit.zone;

        applyZoneEdit(hit.tile, hit.zone, is_right, desired_value, false);
        update();
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        Q_UNUSED(event)
        _dragActive = false;
        _lastDragTile = -1;
        _lastDragZone = -1;
    }

private:
    static constexpr int kCellGap = 4;

    struct HitResult {
        int tile = -1;
        int zone = -1;
    };

    [[nodiscard]] int cellWidth() const noexcept
    {
        return _tileDrawPixels;
    }

    [[nodiscard]] int cellHeight() const noexcept
    {
        return _tileDrawPixels + kFooterStripHeight;
    }

    [[nodiscard]] QSize computeCanvasSize() const noexcept
    {
        const int rows = std::max(1, (_maxTiles + kTilesetColumns - 1) / kTilesetColumns);
        const int width = kCanvasPadding * 2 + kTilesetColumns * cellWidth() + (kTilesetColumns - 1) * kCellGap;
        const int height = kCanvasPadding * 2 + rows * cellHeight() + (rows - 1) * kCellGap;
        return QSize(width, height);
    }

    [[nodiscard]] QRect cellRectFor(int col, int row) const noexcept
    {
        const int x = kCanvasPadding + col * (cellWidth() + kCellGap);
        const int y = kCanvasPadding + row * (cellHeight() + kCellGap);
        return QRect(x, y, cellWidth(), cellHeight());
    }

    [[nodiscard]] QRect artRectFor(const QRect& outer_rect) const noexcept
    {
        return QRect(outer_rect.left(), outer_rect.top(), _tileDrawPixels, _tileDrawPixels);
    }

    [[nodiscard]] QRect zoneRectFor(const QRect& art_rect, int zone) const noexcept
    {
        const int width = art_rect.width();
        const int height = art_rect.height();
        if (_terrainSet != nullptr && _terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
            const int band = std::max(6, std::min(width, height) / 4);
            if (zone == 0) {
                return QRect(art_rect.left() + band, art_rect.top(), width - 2 * band, band);
            }
            if (zone == 1) {
                return QRect(art_rect.right() - band + 1, art_rect.top() + band, band, height - 2 * band);
            }
            if (zone == 2) {
                return QRect(art_rect.left() + band, art_rect.bottom() - band + 1, width - 2 * band, band);
            }
            if (zone == 3) {
                return QRect(art_rect.left(), art_rect.top() + band, band, height - 2 * band);
            }
            const int center_box = std::max(10, width - 2 * band);
            return QRect(
                art_rect.center().x() - center_box / 2,
                art_rect.center().y() - center_box / 2,
                center_box,
                center_box);
        }

        const int half_w = width / 2;
        const int half_h = height / 2;
        const bool is_right = (zone & 1) != 0;
        const bool is_bottom = ((zone >> 1) & 1) != 0;
        return QRect(
            art_rect.left() + (is_right ? half_w : 0),
            art_rect.top() + (is_bottom ? half_h : 0),
            is_right ? (width - half_w) : half_w,
            is_bottom ? (height - half_h) : half_h);
    }

    [[nodiscard]] HitResult hitTest(const QPoint& pos) const noexcept
    {
        const int pitch_x = cellWidth() + kCellGap;
        const int pitch_y = cellHeight() + kCellGap;
        if (pos.x() < kCanvasPadding || pos.y() < kCanvasPadding) {
            return { };
        }
        const int col = (pos.x() - kCanvasPadding) / pitch_x;
        const int row = (pos.y() - kCanvasPadding) / pitch_y;
        if (col < 0 || col >= kTilesetColumns || row < 0) {
            return { };
        }
        const int tile_index = row * kTilesetColumns + col;
        if (tile_index < 0 || tile_index >= _maxTiles) {
            return { };
        }

        const QRect outer_rect = cellRectFor(col, row);
        if (!outer_rect.contains(pos)) {
            return { };
        }

        const QRect art_rect = artRectFor(outer_rect);
        if (!art_rect.contains(pos)) {
            // Clicking the footer strip selects the tile without modifying edges.
            return HitResult { tile_index, -1 };
        }

        const qreal rel_x = static_cast<qreal>(pos.x() - art_rect.left())
            / static_cast<qreal>(std::max(1, art_rect.width()));
        const qreal rel_y = static_cast<qreal>(pos.y() - art_rect.top())
            / static_cast<qreal>(std::max(1, art_rect.height()));

        int zone = 0;
        if (_terrainSet != nullptr && _terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
            if (rel_y < 0.27) {
                zone = 0; // North
            } else if (rel_x > 0.73) {
                zone = 1; // East
            } else if (rel_y > 0.73) {
                zone = 2; // South
            } else if (rel_x < 0.27) {
                zone = 3; // West
            } else {
                zone = 4; // Center (isolated)
            }
        } else {
            zone = (rel_y < 0.5 ? 0 : 2) + (rel_x < 0.5 ? 0 : 1);
        }
        return HitResult { tile_index, zone };
    }

    [[nodiscard]] bool isZoneSetForActiveTerrain(int tile_index, int zone) const
    {
        if (_terrainSet == nullptr) {
            return false;
        }
        const auto it = _terrainSet->tileMasks.find(static_cast<uint16_t>(tile_index));
        if (it == _terrainSet->tileMasks.end()) {
            return false;
        }
        const vchar64::TerrainTileMask& mask = it->second;
        if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
            if (mask.baseTerrain != _activeTerrainId) {
                return false;
            }
            if (zone >= 0 && zone < 4) {
                return mask.sides[static_cast<size_t>(zone)] != 0U;
            }
            // Center is considered "set" only when already tagged as isolated (0000).
            return mask.edgeBitmask() == 0U;
        }
        if (zone >= 0 && zone < 4) {
            return mask.sides[static_cast<size_t>(zone)] == _activeTerrainId;
        }
        return false;
    }

    void applyZoneEdit(int tile_index, int zone, bool is_right, bool set_value, bool is_drag)
    {
        if (_terrainSet == nullptr || zone < 0) {
            return;
        }
        const uint16_t tile_key = static_cast<uint16_t>(tile_index);
        bool changed = false;

        if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
            if (is_right) {
                const auto it = _terrainSet->tileMasks.find(tile_key);
                if (it != _terrainSet->tileMasks.end()) {
                    if (zone < 4 && it->second.sides[static_cast<size_t>(zone)] != 0U) {
                        it->second.sides[static_cast<size_t>(zone)] = 0U;
                        if (it->second.isEmpty()) {
                            _terrainSet->tileMasks.erase(it);
                        }
                        changed = true;
                    } else if (!is_drag || zone == 4) {
                        _terrainSet->tileMasks.erase(it);
                        changed = true;
                    }
                }
            } else {
                const auto existing_it = _terrainSet->tileMasks.find(tile_key);
                const bool had_entry = (existing_it != _terrainSet->tileMasks.end());
                const vchar64::TerrainTileMask before = had_entry
                    ? existing_it->second
                    : vchar64::TerrainTileMask { };
                vchar64::TerrainTileMask& mask = _terrainSet->tileMasks[tile_key];
                if (zone == 4) {
                    if (set_value) {
                        mask.baseTerrain = _activeTerrainId;
                        mask.sides = { 0U, 0U, 0U, 0U };
                    } else if (!is_drag && mask.baseTerrain == _activeTerrainId && mask.edgeBitmask() == 0U) {
                        _terrainSet->tileMasks.erase(tile_key);
                        changed = true;
                    }
                } else {
                    if (mask.baseTerrain != _activeTerrainId) {
                        if (set_value) {
                            mask.baseTerrain = _activeTerrainId;
                            mask.sides = { 0U, 0U, 0U, 0U };
                        }
                    }
                    if (mask.baseTerrain == _activeTerrainId) {
                        mask.sides[static_cast<size_t>(zone)] = set_value ? _activeTerrainId : uint8_t { 0U };
                    }
                }
                const auto after_it = _terrainSet->tileMasks.find(tile_key);
                if (after_it != _terrainSet->tileMasks.end() && after_it->second.isEmpty()) {
                    _terrainSet->tileMasks.erase(after_it);
                }
                if (!changed) {
                    const auto final_it = _terrainSet->tileMasks.find(tile_key);
                    const bool has_after = (final_it != _terrainSet->tileMasks.end());
                    changed = (had_entry != has_after) || (has_after && (final_it->second != before));
                }
            }
        } else {
            const size_t corner = static_cast<size_t>(std::clamp(zone, 0, 3));
            if (is_right) {
                const auto it = _terrainSet->tileMasks.find(tile_key);
                if (it != _terrainSet->tileMasks.end() && it->second.sides[corner] != 0U) {
                    it->second.sides[corner] = 0U;
                    if (it->second.isEmpty()) {
                        _terrainSet->tileMasks.erase(it);
                    }
                    changed = true;
                }
            } else {
                vchar64::TerrainTileMask& mask = _terrainSet->tileMasks[tile_key];
                const uint8_t next_id = set_value ? _activeTerrainId : uint8_t { 0U };
                if (mask.sides[corner] != next_id) {
                    mask.sides[corner] = next_id;
                    changed = true;
                }
                if (mask.isEmpty()) {
                    _terrainSet->tileMasks.erase(tile_key);
                }
            }
        }

        if (changed && onMasksChanged) {
            onMasksChanged();
        }
    }

    void emitHoverHint()
    {
        if (!onHoverHintChanged) {
            return;
        }
        if (_hoverTile < 0) {
            onHoverHintChanged(QString());
            return;
        }
        if (_pickEmptyTileMode) {
            onHoverHintChanged(
                TerrainEditorDialog::tr("Click Tile #%1 to set it as the Erase Tile.").arg(_hoverTile));
            return;
        }
        if (_terrainSet == nullptr) {
            onHoverHintChanged(TerrainEditorDialog::tr("Tile #%1").arg(_hoverTile));
            return;
        }
        if (_hoverZone < 0) {
            onHoverHintChanged(
                TerrainEditorDialog::tr("Tile #%1 — Click label to select for the 16-Pattern Checklist.")
                    .arg(_hoverTile));
            return;
        }

        static constexpr std::array<const char*, 5> kEdgeZones = {
            "North edge",
            "East edge",
            "South edge",
            "West edge",
            "Center (isolated)",
        };
        static constexpr std::array<const char*, 4> kCornerZones = {
            "NW corner",
            "NE corner",
            "SW corner",
            "SE corner",
        };
        const QString zone_label = (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4)
            ? QLatin1String(kEdgeZones[static_cast<size_t>(std::clamp(_hoverZone, 0, 4))])
            : QLatin1String(kCornerZones[static_cast<size_t>(std::clamp(_hoverZone, 0, 3))]);

        if (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4) {
            onHoverHintChanged(
                TerrainEditorDialog::tr("Tile #%1 — Left-drag: toggle %2  •  Right-click: clear edge/tile")
                    .arg(_hoverTile)
                    .arg(zone_label));
        } else {
            onHoverHintChanged(
                TerrainEditorDialog::tr("Tile #%1 — Left-drag: toggle %2  •  Right-drag: clear corner")
                    .arg(_hoverTile)
                    .arg(zone_label));
        }
    }

    TerrainTileThumbnails* _thumbnails = nullptr;
    int _maxTiles = 1;
    int _tileDrawPixels = kDefaultTileDrawPixels;
    bool _strongTint = false;
    bool _pickEmptyTileMode = false;
    vchar64::TerrainSet* _terrainSet = nullptr;
    uint8_t _activeTerrainId = 0U;
    int _selectedTile = 0;
    int _hoverTile = -1;
    int _hoverZone = -1;
    bool _dragActive = false;
    bool _dragRightButton = false;
    bool _dragSetValue = true;
    int _lastDragTile = -1;
    int _lastDragZone = -1;
};

// Interactive 4x4 checklist of all 16 4-bit patterns for the active terrain.
// Shows assigned tiles vs missing schematic shapes and lets users assign the
// currently selected tile to any pattern with a single click.
class TerrainPatternMatrixWidget final : public QWidget {
public:
    explicit TerrainPatternMatrixWidget(TerrainTileThumbnails* thumbnails, QWidget* parent = nullptr)
        : QWidget(parent)
        , _thumbnails(thumbnails)
    {
        setMouseTracking(true);
        const QSize fixed_size = computeMatrixSize();
        setFixedSize(fixed_size);
    }

    void setContext(vchar64::TerrainSet* set, uint8_t active_terrain_id, int selected_tile)
    {
        _terrainSet = set;
        _activeTerrainId = active_terrain_id;
        _selectedTile = selected_tile;
        update();
    }

    // Clears non-owning pointers and callbacks prior to parent container teardown.
    void detach()
    {
        _terrainSet = nullptr;
        _thumbnails = nullptr;
        onMasksChanged = nullptr;
        onLocateTileRequested = nullptr;
    }

    std::function<void()> onMasksChanged;
    std::function<void(int)> onLocateTileRequested;

protected:
    [[nodiscard]] QSize sizeHint() const override
    {
        return computeMatrixSize();
    }

    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event)
        QPainter painter(this);
        painter.fillRect(rect(), palette().color(QPalette::Window));

        const vchar64::TerrainMatchType match_type = (_terrainSet != nullptr)
            ? _terrainSet->matchType
            : vchar64::TerrainMatchType::kEdge4;
        const std::array<uint8_t, 16>& order = (match_type == vchar64::TerrainMatchType::kEdge4)
            ? kEdgePatternOrder
            : kCornerPatternOrder;

        QColor terrain_color(72, 199, 116);
        if (_terrainSet != nullptr
            && _activeTerrainId > 0U
            && static_cast<size_t>(_activeTerrainId) <= _terrainSet->terrains.size()) {
            terrain_color = _terrainSet->terrains[static_cast<size_t>(_activeTerrainId - 1U)].color;
        }

        QFont badge_font = painter.font();
        badge_font.setPixelSize(9);
        badge_font.setBold(true);
        painter.setFont(badge_font);

        for (int slot = 0; slot < 16; ++slot) {
            const int col = slot % kPatternMatrixCols;
            const int row = slot / kPatternMatrixCols;
            const QRect cell = cellRectFor(col, row);
            const uint8_t bits = order[static_cast<size_t>(slot)];

            PatternMatchInfo match;
            if (_terrainSet != nullptr && _activeTerrainId > 0U) {
                if (match_type == vchar64::TerrainMatchType::kCorner4 && bits == 0x00U) {
                    match.first_tile = _terrainSet->emptyTile;
                    match.match_count = 1;
                } else {
                    match = FindTilesMatchingPattern(*_terrainSet, _activeTerrainId, bits);
                }
            }

            if (match.first_tile.has_value() && _thumbnails != nullptr) {
                const QImage& thumb = _thumbnails->imageForTile(static_cast<int>(*match.first_tile));
                if (!thumb.isNull()) {
                    painter.drawImage(cell.adjusted(1, 1, -1, -1), thumb);
                }

                // Small schematic badge in bottom-right corner so orientation is unmistakable.
                const QRect mini(cell.right() - 16, cell.bottom() - 16, 15, 15);
                painter.fillRect(mini, QColor(18, 20, 24, 215));
                DrawPatternSchematic(painter, mini.adjusted(1, 1, -1, -1), match_type, bits, terrain_color, false);

                // Tile index pill in top-left.
                const QString tag = (match.match_count > 1)
                    ? QStringLiteral("#%1 x%2").arg(*match.first_tile).arg(match.match_count)
                    : QStringLiteral("#%1").arg(*match.first_tile);
                const QRect tag_rect(cell.left() + 2, cell.top() + 2, cell.width() - 4, 12);
                painter.fillRect(tag_rect, QColor(0, 0, 0, 165));
                painter.setPen(QColor(238, 245, 240));
                painter.drawText(tag_rect.adjusted(2, 0, -2, 0), Qt::AlignLeft | Qt::AlignVCenter, tag);

                const bool is_selected_tile = (static_cast<int>(*match.first_tile) == _selectedTile);
                painter.setPen(QPen(is_selected_tile ? palette().color(QPalette::Highlight) : QColor(72, 199, 116), is_selected_tile ? 2 : 1));
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(cell.adjusted(0, 0, -1, -1));
            } else {
                // Missing pattern: draw clear schematic inside a dashed empty frame.
                painter.fillRect(cell, QColor(32, 35, 40));
                const QRect schematic_rect = cell.adjusted(10, 10, -10, -10);
                DrawPatternSchematic(painter, schematic_rect, match_type, bits, terrain_color, true);

                QPen dashed_pen(QColor(120, 126, 136), 1, Qt::DashLine);
                painter.setPen(dashed_pen);
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(cell.adjusted(0, 0, -1, -1));
            }

            if (slot == _hoverSlot && _terrainSet != nullptr && _activeTerrainId > 0U) {
                painter.fillRect(cell, QColor(255, 255, 255, 45));
                painter.setPen(QPen(QColor(255, 255, 255, 220), 2));
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(cell.adjusted(1, 1, -1, -1));
            }
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const int slot = slotAt(event->pos());
        if (slot == _hoverSlot) {
            return;
        }
        _hoverSlot = slot;
        updateTooltipForSlot(slot);
        update();
    }

    void leaveEvent(QEvent* event) override
    {
        Q_UNUSED(event)
        if (_hoverSlot != -1) {
            _hoverSlot = -1;
            setToolTip(QString());
            update();
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (_terrainSet == nullptr || _activeTerrainId == 0U) {
            return;
        }
        const int slot = slotAt(event->pos());
        if (slot < 0 || slot >= 16) {
            return;
        }

        const std::array<uint8_t, 16>& order = (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4)
            ? kEdgePatternOrder
            : kCornerPatternOrder;
        const uint8_t bits = order[static_cast<size_t>(slot)];
        const PatternMatchInfo existing = (_terrainSet->matchType == vchar64::TerrainMatchType::kCorner4 && bits == 0x00U)
            ? PatternMatchInfo { _terrainSet->emptyTile, 1 }
            : FindTilesMatchingPattern(*_terrainSet, _activeTerrainId, bits);

        if (event->button() == Qt::RightButton) {
            if (_terrainSet->matchType == vchar64::TerrainMatchType::kCorner4 && bits == 0x00U) {
                if (_terrainSet->emptyTile != 0U) {
                    _terrainSet->emptyTile = 0U;
                    if (onMasksChanged) {
                        onMasksChanged();
                    }
                    updateTooltipForSlot(slot);
                    update();
                }
                return;
            }
            if (existing.first_tile.has_value()) {
                _terrainSet->tileMasks.erase(*existing.first_tile);
                if (onMasksChanged) {
                    onMasksChanged();
                }
                updateTooltipForSlot(slot);
                update();
            }
            return;
        }

        if (event->button() != Qt::LeftButton) {
            return;
        }

        const uint16_t selected_key = static_cast<uint16_t>(std::max(0, _selectedTile));
        if (existing.first_tile.has_value() && *existing.first_tile == selected_key) {
            if (onLocateTileRequested) {
                onLocateTileRequested(static_cast<int>(*existing.first_tile));
            }
            return;
        }

        if (_terrainSet->matchType == vchar64::TerrainMatchType::kCorner4 && bits == 0x00U) {
            _terrainSet->emptyTile = selected_key;
            _terrainSet->tileMasks.erase(selected_key);
            if (onMasksChanged) {
                onMasksChanged();
            }
            updateTooltipForSlot(slot);
            update();
            return;
        }

        // Assign the currently selected tile to this exact pattern.
        const vchar64::TerrainTileMask next_mask = MakeMaskFromPattern(
            _terrainSet->matchType, _activeTerrainId, bits);
        if (next_mask.isEmpty()) {
            _terrainSet->tileMasks.erase(selected_key);
        } else {
            _terrainSet->tileMasks[selected_key] = next_mask;
        }
        if (onMasksChanged) {
            onMasksChanged();
        }
        updateTooltipForSlot(slot);
        update();
    }

private:
    [[nodiscard]] QSize computeMatrixSize() const noexcept
    {
        const int width = kPatternMatrixCols * kPatternCellPixels + (kPatternMatrixCols - 1) * kPatternCellGap + 2;
        const int height = kPatternMatrixRows * kPatternCellPixels + (kPatternMatrixRows - 1) * kPatternCellGap + 2;
        return QSize(width, height);
    }

    [[nodiscard]] QRect cellRectFor(int col, int row) const noexcept
    {
        return QRect(
            1 + col * (kPatternCellPixels + kPatternCellGap),
            1 + row * (kPatternCellPixels + kPatternCellGap),
            kPatternCellPixels,
            kPatternCellPixels);
    }

    [[nodiscard]] int slotAt(const QPoint& pos) const noexcept
    {
        for (int slot = 0; slot < 16; ++slot) {
            if (cellRectFor(slot % kPatternMatrixCols, slot / kPatternMatrixCols).contains(pos)) {
                return slot;
            }
        }
        return -1;
    }

    void updateTooltipForSlot(int slot)
    {
        if (slot < 0 || slot >= 16 || _terrainSet == nullptr || _activeTerrainId == 0U) {
            setToolTip(QString());
            return;
        }
        const bool is_edge = (_terrainSet->matchType == vchar64::TerrainMatchType::kEdge4);
        const uint8_t bits = is_edge
            ? kEdgePatternOrder[static_cast<size_t>(slot)]
            : kCornerPatternOrder[static_cast<size_t>(slot)];
        const QString name = is_edge ? EdgeMaskLabel(bits) : CornerMaskLabel(bits);
        const PatternMatchInfo match = (!is_edge && bits == 0x00U)
            ? PatternMatchInfo { _terrainSet->emptyTile, 1 }
            : FindTilesMatchingPattern(*_terrainSet, _activeTerrainId, bits);

        if (match.first_tile.has_value()) {
            if (static_cast<int>(*match.first_tile) == _selectedTile) {
                setToolTip(
                    TerrainEditorDialog::tr("%1 — Assigned to Tile #%2 (Right-click to clear)")
                        .arg(name)
                        .arg(*match.first_tile));
            } else {
                setToolTip(
                    TerrainEditorDialog::tr("%1 — Assigned to Tile #%2\nLeft-click: assign selected Tile #%3  •  Right-click: clear")
                        .arg(name)
                        .arg(*match.first_tile)
                        .arg(_selectedTile));
            }
        } else {
            setToolTip(
                TerrainEditorDialog::tr("%1 — Missing\nLeft-click to assign selected Tile #%2 to this shape")
                    .arg(name)
                    .arg(_selectedTile));
        }
    }

    TerrainTileThumbnails* _thumbnails = nullptr;
    vchar64::TerrainSet* _terrainSet = nullptr;
    uint8_t _activeTerrainId = 0U;
    int _selectedTile = 0;
    int _hoverSlot = -1;
};

// Live 6x6 mini-map sandbox powered directly by `ComputeTerrainPaintUpdates` so
// designers can test-paint and verify edges/corners before closing the dialog.
class TerrainSandboxWidget final : public QWidget {
public:
    explicit TerrainSandboxWidget(TerrainTileThumbnails* thumbnails, QWidget* parent = nullptr)
        : QWidget(parent)
        , _thumbnails(thumbnails)
        , _cells(static_cast<size_t>(kSandboxCols * kSandboxRows), 0U)
    {
        setMouseTracking(true);
        setFixedSize(computeSandboxSize());
    }

    void setContext(vchar64::TerrainSet* set, uint8_t active_terrain_id)
    {
        const bool set_changed = (set != _terrainSet);
        _terrainSet = set;
        _activeTerrainId = active_terrain_id;
        if (set_changed) {
            if (_terrainSet != nullptr && _activeTerrainId > 0U && !_terrainSet->tileMasks.empty()) {
                stampSamplePattern();
            } else {
                clearCells();
            }
        }
        update();
    }

    // Clears non-owning pointers prior to parent container teardown.
    void detach()
    {
        _terrainSet = nullptr;
        _thumbnails = nullptr;
    }

    void clearCells()
    {
        const uint16_t empty_tile = (_terrainSet != nullptr) ? _terrainSet->emptyTile : uint16_t { 0U };
        std::fill(_cells.begin(), _cells.end(), empty_tile);
        update();
    }

    // Stamps a showcase pattern (a 2x2 block, an L-corridor, and an isolated
    // cell) through the real solver so corners, junctions, and caps appear at once.
    void stampSamplePattern()
    {
        clearCells();
        if (_terrainSet == nullptr || _activeTerrainId == 0U || _terrainSet->tileMasks.empty()) {
            return;
        }
        static constexpr std::array<QPoint, 11> kSampleCoords { {
            QPoint(1, 1),
            QPoint(2, 1),
            QPoint(1, 2),
            QPoint(2, 2), // 2x2 room/island
            QPoint(3, 2),
            QPoint(4, 2),
            QPoint(4, 3),
            QPoint(4, 4), // L-corridor + T-junction
            QPoint(3, 4),
            QPoint(2, 4), // bottom branch
            QPoint(0, 5), // isolated cell
        } };
        for (const QPoint& cell : kSampleCoords) {
            applyBrush(cell, false);
        }
        update();
    }

protected:
    [[nodiscard]] QSize sizeHint() const override
    {
        return computeSandboxSize();
    }

    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event)
        QPainter painter(this);
        painter.fillRect(rect(), QColor(24, 26, 30));

        for (int row = 0; row < kSandboxRows; ++row) {
            for (int col = 0; col < kSandboxCols; ++col) {
                const QRect cell_rect(
                    1 + col * kSandboxCellPixels,
                    1 + row * kSandboxCellPixels,
                    kSandboxCellPixels,
                    kSandboxCellPixels);
                const uint16_t tile_index = _cells[static_cast<size_t>(row * kSandboxCols + col)];
                if (_thumbnails != nullptr) {
                    const QImage& thumb = _thumbnails->imageForTile(static_cast<int>(tile_index));
                    if (!thumb.isNull()) {
                        painter.drawImage(cell_rect, thumb);
                    }
                }
                painter.setPen(QColor(255, 255, 255, 36));
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(cell_rect.adjusted(0, 0, -1, -1));
            }
        }

        if (_hoverCell.x() >= 0 && _hoverCell.y() >= 0 && _terrainSet != nullptr) {
            QColor brush_color(72, 199, 116);
            if (_activeTerrainId > 0U && static_cast<size_t>(_activeTerrainId) <= _terrainSet->terrains.size()) {
                brush_color = _terrainSet->terrains[static_cast<size_t>(_activeTerrainId - 1U)].color;
            }
            const QRect hover_rect(
                1 + _hoverCell.x() * kSandboxCellPixels,
                1 + _hoverCell.y() * kSandboxCellPixels,
                kSandboxCellPixels,
                kSandboxCellPixels);
            QColor fill = brush_color;
            fill.setAlpha(60);
            painter.fillRect(hover_rect, fill);
            painter.setPen(QPen(brush_color, 2));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(hover_rect.adjusted(1, 1, -1, -1));
        }

        painter.setPen(palette().color(QPalette::Mid));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(rect().adjusted(0, 0, -1, -1));
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton && event->button() != Qt::RightButton) {
            return;
        }
        const QPoint cell = cellAt(event->pos());
        if (cell.x() < 0) {
            return;
        }
        _painting = true;
        _erasing = (event->button() == Qt::RightButton);
        _lastPaintedCell = cell;
        applyBrush(cell, _erasing);
        update();
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        const QPoint cell = cellAt(event->pos());
        if (cell != _hoverCell) {
            _hoverCell = cell;
            update();
        }
        if (_painting && cell.x() >= 0 && cell != _lastPaintedCell) {
            _lastPaintedCell = cell;
            applyBrush(cell, _erasing);
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        Q_UNUSED(event)
        _painting = false;
        _lastPaintedCell = QPoint(-1, -1);
    }

    void leaveEvent(QEvent* event) override
    {
        Q_UNUSED(event)
        if (_hoverCell.x() != -1) {
            _hoverCell = QPoint(-1, -1);
            update();
        }
    }

private:
    [[nodiscard]] QSize computeSandboxSize() const noexcept
    {
        return QSize(kSandboxCols * kSandboxCellPixels + 2, kSandboxRows * kSandboxCellPixels + 2);
    }

    [[nodiscard]] QPoint cellAt(const QPoint& pos) const noexcept
    {
        if (pos.x() < 1 || pos.y() < 1) {
            return QPoint(-1, -1);
        }
        const int col = (pos.x() - 1) / kSandboxCellPixels;
        const int row = (pos.y() - 1) / kSandboxCellPixels;
        if (col < 0 || col >= kSandboxCols || row < 0 || row >= kSandboxRows) {
            return QPoint(-1, -1);
        }
        return QPoint(col, row);
    }

    void applyBrush(const QPoint& cell, bool erase)
    {
        if (_terrainSet == nullptr || _thumbnails == nullptr) {
            return;
        }
        if (!erase && (_activeTerrainId == 0U || _terrainSet->tileMasks.empty())) {
            return;
        }
        const std::vector<vchar64::TerrainCellUpdate> updates = vchar64::ComputeTerrainPaintUpdates(
            _cells,
            QSize(kSandboxCols, kSandboxRows),
            _thumbnails->maxTiles(),
            *_terrainSet,
            cell,
            erase ? uint8_t { 0U } : _activeTerrainId,
            erase);
        for (const vchar64::TerrainCellUpdate& item : updates) {
            const size_t cell_index = static_cast<size_t>(item.coord.y() * kSandboxCols + item.coord.x());
            if (cell_index < _cells.size()) {
                _cells[cell_index] = item.tileIndex;
            }
        }
    }

    TerrainTileThumbnails* _thumbnails = nullptr;
    vchar64::TerrainSet* _terrainSet = nullptr;
    uint8_t _activeTerrainId = 0U;
    std::vector<uint16_t> _cells;
    QPoint _hoverCell { -1, -1 };
    QPoint _lastPaintedCell { -1, -1 };
    bool _painting = false;
    bool _erasing = false;
};

TerrainEditorDialog::TerrainEditorDialog(const State& state, QWidget* parent)
    : QDialog(parent)
    , _state(&state)
    , _maxTiles(std::max(1, state.maxTiles()))
    , _activeBankIndex(state.activeBankIndex())
    , _workingSets(state.terrainSets())
    , _thumbnails(std::make_unique<TerrainTileThumbnails>(state))
{
    setWindowTitle(tr("Edit Terrain Sets (Autotiling)"));
    resize(1100, 680);

    auto* const main_layout = new QVBoxLayout(this);
    auto* const content_row = new QHBoxLayout();
    content_row->setSpacing(12);

    // -------------------------------------------------------------------------
    // Left column: Terrain Sets, Erase Tile picker, and Terrains in Set.
    // -------------------------------------------------------------------------
    auto* const left_column = new QVBoxLayout();
    left_column->setSpacing(6);

    left_column->addWidget(new QLabel(tr("<b>1. Terrain Sets</b>"), this));
    _setList = new QListWidget(this);
    _setList->setFixedWidth(235);
    left_column->addWidget(_setList, 1);

    auto* const add_set_row = new QHBoxLayout();
    auto* const add_edge_button = new QPushButton(tr("+ Walls (Edge)"), this);
    add_edge_button->setToolTip(
        tr("Create an Edge 4-bit (NESW) set — best for dungeon walls, pipes, roads, and fences"));
    auto* const add_corner_button = new QPushButton(tr("+ Coast (Corner)"), this);
    add_corner_button->setToolTip(
        tr("Create a Corner 4-bit (Wang) set — best for coastlines, grass/dirt islands, and multi-terrain transitions"));
    add_set_row->addWidget(add_edge_button);
    add_set_row->addWidget(add_corner_button);
    left_column->addLayout(add_set_row);

    auto* const edit_set_row = new QHBoxLayout();
    _renameSetButton = new QPushButton(tr("Rename"), this);
    _removeSetButton = new QPushButton(tr("Remove"), this);
    edit_set_row->addWidget(_renameSetButton);
    edit_set_row->addWidget(_removeSetButton);
    left_column->addLayout(edit_set_row);

    auto* const empty_row = new QHBoxLayout();
    empty_row->addWidget(new QLabel(tr("Erase Tile:"), this));
    _emptyTilePreview = new QLabel(this);
    _emptyTilePreview->setFixedSize(26, 26);
    _emptyTilePreview->setFrameShape(QFrame::Box);
    _emptyTilePreview->setScaledContents(true);
    _emptyTilePreview->setToolTip(tr("Tile written when right-clicking with the Terrain Brush"));
    empty_row->addWidget(_emptyTilePreview);
    _emptyTileSpin = new QSpinBox(this);
    _emptyTileSpin->setRange(0, std::max(0, _maxTiles - 1));
    empty_row->addWidget(_emptyTileSpin, 1);
    _pickEmptyTileButton = new QPushButton(tr("Pick"), this);
    _pickEmptyTileButton->setCheckable(true);
    _pickEmptyTileButton->setToolTip(tr("Click a tile on the tileset grid to use as the Erase Tile"));
    empty_row->addWidget(_pickEmptyTileButton);
    left_column->addLayout(empty_row);

    left_column->addSpacing(6);
    left_column->addWidget(new QLabel(tr("<b>2. Terrains in Set</b>"), this));
    _terrainList = new QListWidget(this);
    _terrainList->setFixedWidth(235);
    left_column->addWidget(_terrainList, 1);

    auto* const terrain_row_top = new QHBoxLayout();
    _addTerrainButton = new QPushButton(tr("+ Terrain"), this);
    _renameTerrainButton = new QPushButton(tr("Rename"), this);
    terrain_row_top->addWidget(_addTerrainButton);
    terrain_row_top->addWidget(_renameTerrainButton);
    left_column->addLayout(terrain_row_top);

    auto* const terrain_row_bottom = new QHBoxLayout();
    _colorTerrainButton = new QPushButton(tr("Color..."), this);
    _removeTerrainButton = new QPushButton(tr("Remove"), this);
    terrain_row_bottom->addWidget(_colorTerrainButton);
    terrain_row_bottom->addWidget(_removeTerrainButton);
    left_column->addLayout(terrain_row_bottom);

    content_row->addLayout(left_column);

    // -------------------------------------------------------------------------
    // Center column: Starter card (when empty) OR Zoomable Tileset Grid.
    // -------------------------------------------------------------------------
    auto* const center_column = new QVBoxLayout();
    center_column->setSpacing(6);

    _centerStack = new QStackedWidget(this);

    // Page 0: Active tileset editor (keeps _tilesetScrollArea always instantiated
    // as the dialog's first QScrollArea).
    auto* const editor_page = new QWidget(_centerStack);
    auto* const editor_layout = new QVBoxLayout(editor_page);
    editor_layout->setContentsMargins(0, 0, 0, 0);
    editor_layout->setSpacing(6);

    auto* const header_row = new QHBoxLayout();
    header_row->addWidget(new QLabel(tr("<b>3. Tag Tiles</b>"), editor_page));
    header_row->addStretch(1);

    header_row->addWidget(new QLabel(tr("Zoom:"), editor_page));
    _zoomSlider = new QSlider(Qt::Horizontal, editor_page);
    _zoomSlider->setRange(kMinTileDrawPixels, kMaxTileDrawPixels);
    _zoomSlider->setValue(kDefaultTileDrawPixels);
    _zoomSlider->setFixedWidth(90);
    _zoomSlider->setToolTip(tr("Adjust tile thumbnail size on the tagging grid"));
    header_row->addWidget(_zoomSlider);
    _zoomValueLabel = new QLabel(QStringLiteral("%1px").arg(kDefaultTileDrawPixels), editor_page);
    _zoomValueLabel->setMinimumWidth(34);
    header_row->addWidget(_zoomValueLabel);

    _strongTintCheck = new QCheckBox(tr("Strong Tint"), editor_page);
    _strongTintCheck->setToolTip(tr("Increase mask fill opacity over tile pixels"));
    header_row->addWidget(_strongTintCheck);

    _autoTagButton = new QPushButton(tr("Auto-Tag 16"), editor_page);
    _autoTagButton->setToolTip(
        tr("Tag 16 consecutive tiles starting at the selected tile in bitmask order 0..15"));
    header_row->addWidget(_autoTagButton);

    _clearTerrainButton = new QPushButton(tr("Clear Tags"), editor_page);
    _clearTerrainButton->setToolTip(tr("Clear all tile tags belonging to the selected terrain"));
    header_row->addWidget(_clearTerrainButton);
    editor_layout->addLayout(header_row);

    _tilesetScrollArea = new QScrollArea(editor_page);
    _tilesetScrollArea->setWidgetResizable(false);
    _canvas = new TerrainTilesetCanvas(_thumbnails.get(), _tilesetScrollArea);
    _tilesetScrollArea->setWidget(_canvas);
    editor_layout->addWidget(_tilesetScrollArea, 1);

    _hoverHintLabel = new QLabel(editor_page);
    _hoverHintLabel->setTextFormat(Qt::PlainText);
    _hoverHintLabel->setWordWrap(true);
    editor_layout->addWidget(_hoverHintLabel);

    _centerStack->addWidget(editor_page);

    // Page 1: Friendly empty-state quick-start card when no Terrain Sets exist.
    auto* const starter_page = new QWidget(_centerStack);
    auto* const starter_layout = new QVBoxLayout(starter_page);
    starter_layout->setContentsMargins(24, 24, 24, 24);
    starter_layout->setSpacing(14);
    starter_layout->addStretch(1);

    auto* const starter_title = new QLabel(tr("<h3>Get Started with Autotiling</h3>"), starter_page);
    starter_title->setAlignment(Qt::AlignCenter);
    starter_layout->addWidget(starter_title);

    auto* const starter_desc = new QLabel(
        tr("Tag your tiles once, then paint self-connecting walls, roads, or coastlines "
           "on any map with the <b>Terrain Brush (A)</b>. Autotiling writes standard tile "
           "indices to your map with <b>zero C64 runtime overhead</b>."),
        starter_page);
    starter_desc->setWordWrap(true);
    starter_desc->setAlignment(Qt::AlignCenter);
    starter_layout->addWidget(starter_desc);

    auto* const start_edge_button = new QPushButton(
        CreateModeStarterIcon(vchar64::TerrainMatchType::kEdge4),
        tr("  Create Walls / Roads Set (Edge 4-bit NESW)\n"
           "  Connects North, East, South, and West edges — ideal for mazes, pipes, and fences."),
        starter_page);
    start_edge_button->setIconSize(QSize(32, 32));
    start_edge_button->setMinimumHeight(64);
    start_edge_button->setStyleSheet(QStringLiteral("QPushButton { text-align: left; padding: 8px 14px; }"));
    starter_layout->addWidget(start_edge_button);

    auto* const start_corner_button = new QPushButton(
        CreateModeStarterIcon(vchar64::TerrainMatchType::kCorner4),
        tr("  Create Coastlines / Blobs Set (Corner 4-bit Wang)\n"
           "  Blends NW, NE, SW, and SE corners — ideal for islands, lakes, cliffs, and biomes."),
        starter_page);
    start_corner_button->setIconSize(QSize(32, 32));
    start_corner_button->setMinimumHeight(64);
    start_corner_button->setStyleSheet(QStringLiteral("QPushButton { text-align: left; padding: 8px 14px; }"));
    starter_layout->addWidget(start_corner_button);

    starter_layout->addStretch(1);
    _centerStack->addWidget(starter_page);

    center_column->addWidget(_centerStack, 1);
    content_row->addLayout(center_column, 1);

    // -------------------------------------------------------------------------
    // Right column: 16-Pattern Visual Checklist + Live 6x6 Test Sandbox.
    // -------------------------------------------------------------------------
    auto* const right_column = new QVBoxLayout();
    right_column->setSpacing(6);

    right_column->addWidget(new QLabel(tr("<b>16-Pattern Checklist</b>"), this));
    auto* const pattern_tip = new QLabel(
        tr("Click a shape to assign the selected tile, or right-click to clear."),
        this);
    pattern_tip->setWordWrap(true);
    pattern_tip->setMaximumWidth(244);
    right_column->addWidget(pattern_tip);

    _patternMatrix = new TerrainPatternMatrixWidget(_thumbnails.get(), this);
    right_column->addWidget(_patternMatrix, 0, Qt::AlignHCenter);

    _coverageLabel = new QLabel(this);
    _coverageLabel->setWordWrap(true);
    _coverageLabel->setMaximumWidth(244);
    right_column->addWidget(_coverageLabel);

    right_column->addSpacing(8);

    auto* const sandbox_header = new QHBoxLayout();
    sandbox_header->addWidget(new QLabel(tr("<b>Live Test Sandbox</b>"), this));
    sandbox_header->addStretch(1);
    _sandboxSampleButton = new QPushButton(tr("Sample"), this);
    _sandboxSampleButton->setToolTip(tr("Stamp a 2x2 block + corridor sample to test corners and junctions"));
    _sandboxClearButton = new QPushButton(tr("Clear"), this);
    _sandboxClearButton->setToolTip(tr("Clear sandbox back to Erase Tile"));
    sandbox_header->addWidget(_sandboxSampleButton);
    sandbox_header->addWidget(_sandboxClearButton);
    right_column->addLayout(sandbox_header);

    _sandbox = new TerrainSandboxWidget(_thumbnails.get(), this);
    right_column->addWidget(_sandbox, 0, Qt::AlignHCenter);

    auto* const sandbox_tip = new QLabel(
        tr("Left-drag: paint  •  Right-drag: erase (never modifies your map)."),
        this);
    sandbox_tip->setWordWrap(true);
    sandbox_tip->setMaximumWidth(244);
    right_column->addWidget(sandbox_tip);

    right_column->addStretch(1);
    content_row->addLayout(right_column);

    main_layout->addLayout(content_row, 1);

    // -------------------------------------------------------------------------
    // Footer: Smooth handoff checkbox + OK / Cancel.
    // -------------------------------------------------------------------------
    auto* const footer_row = new QHBoxLayout();
    _activateBrushCheck = new QCheckBox(tr("Activate Terrain Brush (A) after closing"), this);
    _activateBrushCheck->setChecked(true);
    footer_row->addWidget(_activateBrushCheck);
    footer_row->addStretch(1);

    auto* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    footer_row->addWidget(buttons);
    main_layout->addLayout(footer_row);

    // -------------------------------------------------------------------------
    // Wiring.
    // -------------------------------------------------------------------------
    connect(add_edge_button, &QPushButton::clicked, this, [this]() {
        addTerrainSet(vchar64::TerrainMatchType::kEdge4);
    });
    connect(add_corner_button, &QPushButton::clicked, this, [this]() {
        addTerrainSet(vchar64::TerrainMatchType::kCorner4);
    });
    connect(start_edge_button, &QPushButton::clicked, this, [this]() {
        addTerrainSet(vchar64::TerrainMatchType::kEdge4);
    });
    connect(start_corner_button, &QPushButton::clicked, this, [this]() {
        addTerrainSet(vchar64::TerrainMatchType::kCorner4);
    });
    connect(_renameSetButton, &QPushButton::clicked, this, &TerrainEditorDialog::renameCurrentSet);
    connect(_removeSetButton, &QPushButton::clicked, this, [this]() {
        const int row = _setList->currentRow();
        if (row < 0 || static_cast<size_t>(row) >= _workingSets.size()) {
            return;
        }
        setPickEmptyTileMode(false);
        // Clear child set pointers BEFORE erasing from `_workingSets` so a shifted
        // neighbor reusing the deleted element's address still triggers a sandbox reset.
        _canvas->setContext(nullptr, 0U);
        _patternMatrix->setContext(nullptr, 0U, 0);
        _sandbox->setContext(nullptr, 0U);
        _workingSets.erase(_workingSets.begin() + row);
        rebuildSetList(std::min(row, static_cast<int>(_workingSets.size()) - 1));
    });
    connect(_setList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        renameCurrentSet();
    });
    connect(_setList, &QListWidget::currentRowChanged, this, [this](int) {
        setPickEmptyTileMode(false);
        rebuildTerrainList(0);
    });

    connect(_emptyTileSpin, &QSpinBox::valueChanged, this, [this](int empty_tile_index) {
        if (vchar64::TerrainSet* const set = currentSet()) {
            const int bank_max_tiles = maxTilesForSet(set);
            set->emptyTile = static_cast<uint16_t>(std::clamp(empty_tile_index, 0, bank_max_tiles - 1));
            updateEmptyTilePreview();
            if (_patternMatrix != nullptr) {
                _patternMatrix->update();
            }
            updateCoverageLabel();
            _canvas->update();
        }
    });
    connect(_pickEmptyTileButton, &QPushButton::toggled, this, [this](bool checked) {
        setPickEmptyTileMode(checked);
    });

    connect(_addTerrainButton, &QPushButton::clicked, this, [this]() {
        vchar64::TerrainSet* const set = currentSet();
        if (set == nullptr
            || set->terrains.size() >= static_cast<size_t>(vchar64::TerrainSet::kMaxTerrainsPerSet)) {
            return;
        }
        const int next_id = static_cast<int>(set->terrains.size()) + 1;
        set->terrains.push_back(vchar64::TerrainEntry {
            tr("Terrain %1").arg(next_id),
            vchar64::TerrainSet::defaultTerrainColor(next_id),
        });
        rebuildTerrainList(next_id - 1);
    });
    connect(_renameTerrainButton, &QPushButton::clicked, this, &TerrainEditorDialog::renameCurrentTerrain);
    connect(_colorTerrainButton, &QPushButton::clicked, this, [this]() {
        vchar64::TerrainSet* const set = currentSet();
        const int row = _terrainList->currentRow();
        if (set == nullptr || row < 0 || static_cast<size_t>(row) >= set->terrains.size()) {
            return;
        }
        const QColor picked_color = QColorDialog::getColor(
            set->terrains[static_cast<size_t>(row)].color,
            this,
            tr("Terrain Color"));
        if (picked_color.isValid()) {
            set->terrains[static_cast<size_t>(row)].color = picked_color;
            rebuildTerrainList(row);
        }
    });
    connect(_removeTerrainButton, &QPushButton::clicked, this, [this]() {
        vchar64::TerrainSet* const set = currentSet();
        const int row = _terrainList->currentRow();
        if (set == nullptr || row < 0 || static_cast<size_t>(row) >= set->terrains.size()) {
            return;
        }
        const uint8_t removed_id = static_cast<uint8_t>(row + 1);
        set->terrains.erase(set->terrains.begin() + row);
        for (auto it = set->tileMasks.begin(); it != set->tileMasks.end();) {
            vchar64::TerrainTileMask& mask = it->second;
            if (mask.baseTerrain == removed_id) {
                mask.baseTerrain = 0U;
            } else if (mask.baseTerrain > removed_id) {
                --mask.baseTerrain;
            }
            for (uint8_t& side : mask.sides) {
                if (side == removed_id) {
                    side = 0U;
                } else if (side > removed_id) {
                    --side;
                }
            }
            if (mask.isEmpty()) {
                it = set->tileMasks.erase(it);
            } else {
                ++it;
            }
        }
        rebuildTerrainList(std::min(row, static_cast<int>(set->terrains.size()) - 1));
    });
    connect(_terrainList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        renameCurrentTerrain();
    });
    connect(_terrainList, &QListWidget::currentRowChanged, this, [this](int) {
        syncContextWidgets();
    });

    connect(_zoomSlider, &QSlider::valueChanged, this, [this](int pixels) {
        _zoomValueLabel->setText(QStringLiteral("%1px").arg(pixels));
        _canvas->setTileDrawSize(pixels);
    });
    connect(_strongTintCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _canvas->setStrongTint(checked);
    });
    connect(_autoTagButton, &QPushButton::clicked, this, &TerrainEditorDialog::autoTagSixteenFromSelected);
    connect(_clearTerrainButton, &QPushButton::clicked, this, &TerrainEditorDialog::clearCurrentTerrainMasks);

    connect(_sandboxSampleButton, &QPushButton::clicked, this, [this]() {
        _sandbox->stampSamplePattern();
    });
    connect(_sandboxClearButton, &QPushButton::clicked, this, [this]() {
        _sandbox->clearCells();
    });

    // F2 renames whichever list currently has focus.
    auto* const rename_shortcut = new QShortcut(QKeySequence(Qt::Key_F2), this);
    connect(rename_shortcut, &QShortcut::activated, this, [this]() {
        if (_terrainList->hasFocus()) {
            renameCurrentTerrain();
        } else if (_setList->hasFocus()) {
            renameCurrentSet();
        }
    });

    _canvas->onMasksChanged = [this]() {
        refreshMasksInPlace();
    };
    _canvas->onSelectedTileChanged = [this](int tile_index) {
        _patternMatrix->setContext(currentSet(), selectedTerrainId(), tile_index);
        updateActionStates();
    };
    _canvas->onEmptyTilePicked = [this](int tile_index) {
        setPickEmptyTileMode(false);
        _emptyTileSpin->setValue(tile_index);
    };
    _canvas->onHoverHintChanged = [this](const QString& hint) {
        if (hint.isEmpty()) {
            const vchar64::TerrainSet* const set = currentSet();
            if (set == nullptr) {
                _hoverHintLabel->setText(tr("Add a Terrain Set to begin tagging tiles."));
            } else if (set->matchType == vchar64::TerrainMatchType::kEdge4) {
                _hoverHintLabel->setText(
                    tr("Tip: Drag across N/E/S/W edges (or center for isolated), or select a tile and click a shape on the right."));
            } else {
                _hoverHintLabel->setText(
                    tr("Tip: Drag across NW/NE/SW/SE corners, or select a tile and click a shape on the right."));
            }
        } else {
            _hoverHintLabel->setText(hint);
        }
    };

    _patternMatrix->onMasksChanged = [this]() {
        const int selected_row = _terrainList->currentRow();
        rebuildTerrainList(selected_row);
    };
    _patternMatrix->onLocateTileRequested = [this](int tile_index) {
        _canvas->setSelectedTile(tile_index);
        const QRect tile_rect = _canvas->rectForTile(tile_index);
        _tilesetScrollArea->ensureVisible(tile_rect.center().x(), tile_rect.center().y(), 24, 24);
        updateActionStates();
    };

    rebuildSetList(_workingSets.empty() ? -1 : 0);
}

TerrainEditorDialog::~TerrainEditorDialog()
{
    for (QLineEdit* const edit : findChildren<QLineEdit*>()) {
        edit->disconnect(this);
    }
    // Detach child canvas widgets BEFORE `_thumbnails` and `_workingSets` are
    // destroyed so `QDialog::~QDialog()` hiding a hovered child can never UAF.
    if (_canvas != nullptr) {
        _canvas->detach();
    }
    if (_patternMatrix != nullptr) {
        _patternMatrix->detach();
    }
    if (_sandbox != nullptr) {
        _sandbox->detach();
    }
}

bool TerrainEditorDialog::activateTerrainBrushRequested() const noexcept
{
    return _activateBrushCheck != nullptr
        && _activateBrushCheck->isEnabled()
        && _activateBrushCheck->isChecked()
        && !_workingSets.empty();
}

int TerrainEditorDialog::selectedTerrainSetIndex() const noexcept
{
    const int row = _setList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _workingSets.size()) {
        return -1;
    }
    return row;
}

uint8_t TerrainEditorDialog::selectedTerrainId() const noexcept
{
    return static_cast<uint8_t>(std::max(0, currentTerrainId()));
}

void TerrainEditorDialog::addTerrainSet(vchar64::TerrainMatchType match_type)
{
    if (_workingSets.size() >= static_cast<size_t>(vchar64::TerrainSet::kMaxTerrainSets)) {
        return;
    }
    setPickEmptyTileMode(false);
    vchar64::TerrainSet new_set;
    new_set.bankIndex = _activeBankIndex;
    new_set.matchType = match_type;
    new_set.name = (match_type == vchar64::TerrainMatchType::kEdge4)
        ? tr("Walls %1").arg(_workingSets.size() + 1)
        : tr("Coast %1").arg(_workingSets.size() + 1);
    new_set.terrains.push_back(vchar64::TerrainEntry {
        (match_type == vchar64::TerrainMatchType::kEdge4) ? tr("Wall 1") : tr("Terrain 1"),
        vchar64::TerrainSet::defaultTerrainColor(1),
    });
    // Detach raw `TerrainSet*` pointers from child widgets before `push_back()`
    // can reallocate `_workingSets` and invalidate the previous element address.
    _canvas->setContext(nullptr, 0U);
    _patternMatrix->setContext(nullptr, 0U, 0);
    _sandbox->setContext(nullptr, 0U);
    _workingSets.push_back(std::move(new_set));
    rebuildSetList(static_cast<int>(_workingSets.size()) - 1);
}

void TerrainEditorDialog::renameCurrentSet()
{
    vchar64::TerrainSet* const set = currentSet();
    if (set == nullptr) {
        return;
    }
    const int selected_terrain_row = _terrainList->currentRow();
    bool accepted = false;
    const QString renamed = QInputDialog::getText(
        this, tr("Rename Terrain Set"), tr("Name:"), QLineEdit::Normal, set->name, &accepted);
    const QString sanitized = vchar64::TerrainSet::sanitizeName(renamed);
    if (accepted && !sanitized.isEmpty()) {
        if (vchar64::TerrainSet* const active_set = currentSet()) {
            active_set->name = sanitized;
            rebuildSetList(_setList->currentRow(), selected_terrain_row);
        }
    }
}

void TerrainEditorDialog::renameCurrentTerrain()
{
    vchar64::TerrainSet* const set = currentSet();
    const int row = _terrainList->currentRow();
    if (set == nullptr || row < 0 || static_cast<size_t>(row) >= set->terrains.size()) {
        return;
    }
    bool accepted = false;
    const QString renamed = QInputDialog::getText(
        this,
        tr("Rename Terrain"),
        tr("Name:"),
        QLineEdit::Normal,
        set->terrains[static_cast<size_t>(row)].name,
        &accepted);
    const QString sanitized = vchar64::TerrainSet::sanitizeName(renamed);
    if (accepted && !sanitized.isEmpty()) {
        if (vchar64::TerrainSet* const active_set = currentSet();
            active_set != nullptr && row >= 0 && static_cast<size_t>(row) < active_set->terrains.size()) {
            active_set->terrains[static_cast<size_t>(row)].name = sanitized;
            rebuildTerrainList(row);
        }
    }
}

void TerrainEditorDialog::rebuildSetList(int select_index, int select_terrain_index)
{
    const QSignalBlocker blocker(_setList);
    _setList->clear();
    for (const vchar64::TerrainSet& set : _workingSets) {
        const QString kind = (set.matchType == vchar64::TerrainMatchType::kEdge4)
            ? tr("Edge")
            : tr("Corner");
        _setList->addItem(QStringLiteral("%1 (%2)").arg(set.name, kind));
    }
    if (select_index >= 0 && select_index < _setList->count()) {
        _setList->setCurrentRow(select_index);
    }
    rebuildTerrainList(select_terrain_index);
}

void TerrainEditorDialog::rebuildTerrainList(int select_terrain_index)
{
    const QSignalBlocker blocker(_terrainList);
    _terrainList->clear();

    vchar64::TerrainSet* const set = currentSet();
    if (set == nullptr) {
        syncContextWidgets();
        return;
    }

    {
        const int bank_max_tiles = maxTilesForSet(set);
        const QSignalBlocker spin_blocker(_emptyTileSpin);
        _emptyTileSpin->setRange(0, std::max(0, bank_max_tiles - 1));
        _emptyTileSpin->setValue(std::clamp(static_cast<int>(set->emptyTile), 0, bank_max_tiles - 1));
    }

    for (size_t terrain_index = 0U; terrain_index < set->terrains.size(); ++terrain_index) {
        QPixmap swatch(12, 12);
        swatch.fill(set->terrains[terrain_index].color);
        auto* const item = new QListWidgetItem(
            QIcon(swatch),
            FormatTerrainListLabel(*set, terrain_index));
        _terrainList->addItem(item);
    }
    if (select_terrain_index >= 0 && select_terrain_index < _terrainList->count()) {
        _terrainList->setCurrentRow(select_terrain_index);
    } else if (_terrainList->count() > 0) {
        _terrainList->setCurrentRow(0);
    }

    syncContextWidgets();
}

void TerrainEditorDialog::refreshMasksInPlace()
{
    vchar64::TerrainSet* const set = currentSet();
    if (set == nullptr) {
        return;
    }
    if (_terrainList->count() != static_cast<int>(set->terrains.size())) {
        rebuildTerrainList(_terrainList->currentRow());
        return;
    }
    for (size_t terrain_index = 0U; terrain_index < set->terrains.size(); ++terrain_index) {
        if (QListWidgetItem* const item = _terrainList->item(static_cast<int>(terrain_index))) {
            item->setText(FormatTerrainListLabel(*set, terrain_index));
        }
    }
    _canvas->update();
    _patternMatrix->update();
    _sandbox->update();
    updateCoverageLabel();
    updateActionStates();
}

void TerrainEditorDialog::syncContextWidgets()
{
    vchar64::TerrainSet* const set = currentSet();
    const uint8_t terrain_id = selectedTerrainId();

    if (_thumbnails != nullptr) {
        _thumbnails->setBankIndex(resolveSetBankIndex(set));
    }
    _centerStack->setCurrentIndex((set == nullptr) ? 1 : 0);
    _canvas->setContext(set, terrain_id);
    _patternMatrix->setContext(set, terrain_id, _canvas->selectedTile());
    _sandbox->setContext(set, terrain_id);

    updateEmptyTilePreview();
    updateCoverageLabel();
    updateActionStates();
    _canvas->refreshHoverHint();
}

void TerrainEditorDialog::updateEmptyTilePreview()
{
    const vchar64::TerrainSet* const set = currentSet();
    if (set == nullptr || _thumbnails == nullptr) {
        _emptyTilePreview->clear();
        return;
    }
    const QImage& thumb = _thumbnails->imageForTile(static_cast<int>(set->emptyTile));
    if (!thumb.isNull()) {
        _emptyTilePreview->setPixmap(QPixmap::fromImage(thumb));
    } else {
        _emptyTilePreview->clear();
    }
}

void TerrainEditorDialog::updateCoverageLabel()
{
    const vchar64::TerrainSet* const set = currentSet();
    const int terrain_id = currentTerrainId();
    if (set == nullptr || terrain_id <= 0) {
        _coverageLabel->setText(tr("Add a Terrain Set and Terrain to start tagging tiles."));
        return;
    }
    const int covered = set->coveredPatternCount(static_cast<uint8_t>(terrain_id));
    const QString escaped_name = set->terrains[static_cast<size_t>(terrain_id - 1)].name.toHtmlEscaped();
    if (set->matchType == vchar64::TerrainMatchType::kCorner4) {
        if (covered >= 15) {
            _coverageLabel->setText(
                tr("Coverage for \"%1\": <b>15 / 15</b> + Erase Tile #%2 (complete set!).")
                    .arg(escaped_name)
                    .arg(set->emptyTile));
        } else {
            const int missing = 15 - covered;
            _coverageLabel->setText(
                tr("Coverage for \"%1\": <b>%2 / 15</b> + Erase Tile #%3 (%4 missing — partial sets auto-match nearest neighbor).")
                    .arg(escaped_name)
                    .arg(covered)
                    .arg(set->emptyTile)
                    .arg(missing));
        }
        return;
    }
    if (covered >= 16) {
        _coverageLabel->setText(
            tr("Coverage for \"%1\": <b>16 / 16</b> (complete set!).").arg(escaped_name));
    } else {
        const int missing = 16 - covered;
        _coverageLabel->setText(
            tr("Coverage for \"%1\": <b>%2 / 16</b> (%3 missing — partial sets auto-match nearest neighbor).")
                .arg(escaped_name)
                .arg(covered)
                .arg(missing));
    }
}

void TerrainEditorDialog::updateActionStates()
{
    const vchar64::TerrainSet* const set = currentSet();
    const bool has_set = (set != nullptr);
    const bool has_terrain = (has_set && currentTerrainId() > 0);
    const bool can_add_terrain = (has_set
        && set->terrains.size() < static_cast<size_t>(vchar64::TerrainSet::kMaxTerrainsPerSet));

    _renameSetButton->setEnabled(has_set);
    _removeSetButton->setEnabled(has_set);
    _emptyTileSpin->setEnabled(has_set);
    _pickEmptyTileButton->setEnabled(has_set);

    _addTerrainButton->setEnabled(can_add_terrain);
    _renameTerrainButton->setEnabled(has_terrain);
    _colorTerrainButton->setEnabled(has_terrain);
    _removeTerrainButton->setEnabled(has_terrain);

    const int start_tile = _canvas->selectedTile();
    const int bank_max_tiles = maxTilesForSet(set);
    const bool can_auto_tag = has_terrain && (start_tile + 16 <= bank_max_tiles);
    _autoTagButton->setEnabled(can_auto_tag);
    _clearTerrainButton->setEnabled(has_terrain && !set->tileMasks.empty());

    const bool has_tagged_tiles = has_terrain && !set->tileMasks.empty();
    _sandboxSampleButton->setEnabled(has_tagged_tiles);
    _sandboxClearButton->setEnabled(has_set);

    _activateBrushCheck->setEnabled(!_workingSets.empty());
}

void TerrainEditorDialog::setPickEmptyTileMode(bool enabled)
{
    const bool active = enabled && (currentSet() != nullptr);
    {
        const QSignalBlocker blocker(_pickEmptyTileButton);
        _pickEmptyTileButton->setChecked(active);
    }
    _canvas->setPickEmptyTileMode(active);
    if (active) {
        _hoverHintLabel->setText(tr("Pick Mode: Click any tile in the grid to assign it as the Erase Tile."));
    } else if (_canvas->onHoverHintChanged) {
        _canvas->onHoverHintChanged(QString());
    }
}

void TerrainEditorDialog::autoTagSixteenFromSelected()
{
    vchar64::TerrainSet* const set = currentSet();
    const uint8_t terrain_id = selectedTerrainId();
    const int start_tile = _canvas->selectedTile();
    if (set == nullptr || terrain_id == 0U || start_tile + 16 > maxTilesForSet(set)) {
        return;
    }

    for (uint8_t bits = 0U; bits < 16U; ++bits) {
        const uint16_t tile_key = static_cast<uint16_t>(start_tile + static_cast<int>(bits));
        const vchar64::TerrainTileMask mask = MakeMaskFromPattern(set->matchType, terrain_id, bits);
        if (mask.isEmpty()) {
            set->tileMasks.erase(tile_key);
        } else {
            set->tileMasks[tile_key] = mask;
        }
    }

    rebuildTerrainList(_terrainList->currentRow());
}

void TerrainEditorDialog::clearCurrentTerrainMasks()
{
    vchar64::TerrainSet* const set = currentSet();
    const uint8_t terrain_id = selectedTerrainId();
    if (set == nullptr || terrain_id == 0U) {
        return;
    }

    for (auto it = set->tileMasks.begin(); it != set->tileMasks.end();) {
        vchar64::TerrainTileMask& mask = it->second;
        if (set->matchType == vchar64::TerrainMatchType::kEdge4) {
            if (mask.baseTerrain == terrain_id) {
                it = set->tileMasks.erase(it);
                continue;
            }
        } else {
            for (uint8_t& side : mask.sides) {
                if (side == terrain_id) {
                    side = 0U;
                }
            }
            if (mask.isEmpty()) {
                it = set->tileMasks.erase(it);
                continue;
            }
        }
        ++it;
    }

    rebuildTerrainList(_terrainList->currentRow());
}

vchar64::TerrainSet* TerrainEditorDialog::currentSet() noexcept
{
    const int row = _setList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _workingSets.size()) {
        return nullptr;
    }
    return &_workingSets[static_cast<size_t>(row)];
}

const vchar64::TerrainSet* TerrainEditorDialog::currentSet() const noexcept
{
    const int row = _setList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _workingSets.size()) {
        return nullptr;
    }
    return &_workingSets[static_cast<size_t>(row)];
}

int TerrainEditorDialog::currentTerrainId() const noexcept
{
    const int row = _terrainList->currentRow();
    return (row >= 0) ? (row + 1) : 0;
}

int TerrainEditorDialog::resolveSetBankIndex(const vchar64::TerrainSet* set) const noexcept
{
    const int requested = (set != nullptr) ? set->bankIndex : _activeBankIndex;
    if (_state.isNull()) {
        return std::max(0, requested);
    }
    return std::clamp(requested, 0, std::max(0, _state->bankCount() - 1));
}

int TerrainEditorDialog::maxTilesForSet(const vchar64::TerrainSet* set) const noexcept
{
    if (_state.isNull()) {
        return std::max(1, _maxTiles);
    }
    return std::max(1, _state->maxTilesForBank(resolveSetBankIndex(set)));
}
