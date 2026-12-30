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

#include "entityeditordialog.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLatin1Char>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMouseEvent>
#include <QObject>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QPushButton>
#include <QRect>
#include <QRectF>
#include <QRgb>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSpinBox>
#include <QSplitter>
#include <QString>
#include <QStringList>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QVariant>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "core/documentimagerenderer.h"
#include "core/entitylayer.h"
#include "palette.h"
#include "state.h"
#include "ui/dialoghelpers.h"

namespace {

constexpr int kColorSwatchWidthPx = 16;
constexpr int kColorSwatchHeightPx = 14;
constexpr int kBadgeIconWidthPx = 22;
constexpr int kBadgeIconHeightPx = 16;
constexpr int kZoneIconWidthPx = 24;
constexpr int kZoneIconHeightPx = 16;
constexpr int kBadgePreviewSizePx = 42;
constexpr int kMapPreviewMinHeightPx = 152;
constexpr int kMaxMapPreviewWidthPx = 512;
constexpr int kMaxMapPreviewHeightPx = 320;
constexpr int kMapPreviewPaddingPx = 6;
constexpr qreal kEntityBadgeMinSizePx = 7.0;
constexpr qreal kEntityBadgeMaxSizePx = 16.0;
constexpr qreal kEntityBadgeHitPadPx = 2.0;
constexpr qreal kBorderBadgeMarginPx = kEntityBadgeMinSizePx * 0.5 + kEntityBadgeHitPadPx;

// Filter combo user-data sentinel indicating all entity types are visible.
constexpr int kFilterAllTypes = -1;
// Item-data role tagging temporary synthetic "(Undefined Type)" entries in
// `_entTypeCombo` so stale entries are pruned before syncing or reassigning.
constexpr int kSyntheticTypeRole = Qt::UserRole + 1;

// Sort combo modes for the Placed Entities list.
enum class EntityListSortMode : int {
    kOrder = 0,
    kByX = 1,
    kByY = 2,
    kByRoom = 3,
};

using ::vchar64::ui::ApplyMutedLabelPalette;

// Builds a bounded map preview image (at most `512 x 320` pixels, preserving
// map aspect ratio or exact `mapWidth x mapHeight` when smaller) by sampling
// tile center pixels directly so arbitrarily large maps (up to `4096 x 4096`)
// never exceed image memory caps or stall dialog drags.
[[nodiscard]] QImage BuildBoundedMapPreview(const State& state)
{
    const QSize map_size = state.getMapSize();
    const int map_width = std::max(1, map_size.width());
    const int map_height = std::max(1, map_size.height());

    int preview_width = map_width;
    int preview_height = map_height;
    if (preview_width > kMaxMapPreviewWidthPx || preview_height > kMaxMapPreviewHeightPx) {
        const double scale = std::min(
            static_cast<double>(kMaxMapPreviewWidthPx) / static_cast<double>(map_width),
            static_cast<double>(kMaxMapPreviewHeightPx) / static_cast<double>(map_height));
        preview_width = std::clamp(
            static_cast<int>(std::lround(static_cast<double>(map_width) * scale)),
            1,
            kMaxMapPreviewWidthPx);
        preview_height = std::clamp(
            static_cast<int>(std::lround(static_cast<double>(map_height) * scale)),
            1,
            kMaxMapPreviewHeightPx);
    }

    QImage preview(preview_width, preview_height, QImage::Format_ARGB32);
    if (preview.isNull()) {
        return QImage();
    }

    const bool use_per_char_colors = (state.foregroundColorModeForMap() == State::FOREGROUND_COLOR_PER_CHAR);
    const QRgb background_rgb = Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND)).rgb();

    for (int preview_y = 0; preview_y < preview_height; ++preview_y) {
        const int cell_y = std::clamp(
            static_cast<int>((static_cast<int64_t>(preview_y) * map_height) / preview_height),
            0,
            map_height - 1);
        QRgb* const scanline = static_cast<QRgb*>(static_cast<void*>(preview.scanLine(preview_y)));
        for (int preview_x = 0; preview_x < preview_width; ++preview_x) {
            const int cell_x = std::clamp(
                static_cast<int>((static_cast<int64_t>(preview_x) * map_width) / preview_width),
                0,
                map_width - 1);
            const QPoint cell(cell_x, cell_y);
            const int tile_index = state.getTileIndexFromMap(cell);
            scanline[preview_x] = DocumentImageRenderer::sampleTileCenterPixel(
                state,
                tile_index,
                cell,
                use_per_char_colors,
                background_rgb);
        }
    }
    return preview;
}

// Returns a high-contrast text color (dark ink or white) for `fill`.
[[nodiscard]] QColor ContrastInkForColor(const QColor& fill) noexcept
{
    const int luminance = (fill.red() * 299 + fill.green() * 587 + fill.blue() * 114) / 1000;
    return luminance >= 150 ? QColor(16, 16, 20, 245) : QColor(255, 255, 255, 245);
}

// Formats an 8-bit entity type or property value as uppercase `$XX`.
[[nodiscard]] QString FormatHexByte(uint8_t value)
{
    return vchar64::ui::FormatHexIndex(static_cast<int>(value));
}

// Renders a solid swatch icon for an entity archetype color button.
[[nodiscard]] QIcon BuildColorSwatchIcon(const QColor& color)
{
    return vchar64::ui::BuildColorSwatchIcon(color, kColorSwatchWidthPx, kColorSwatchHeightPx);
}

// Renders a crisp rounded map-style badge icon (`PL`, `GU`, ...) for list and
// combo items so archetypes match their on-canvas badges.
[[nodiscard]] QIcon BuildEntityBadgeIcon(const QColor& color, const QString& badge_text)
{
    QPixmap pixmap(kBadgeIconWidthPx, kBadgeIconHeightPx);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QColor fill = color.isValid() ? color : QColor(128, 128, 128);
    painter.setPen(QPen(QColor(255, 255, 255, 210), 1.0));
    painter.setBrush(fill);
    painter.drawRoundedRect(QRectF(0.5, 0.5, kBadgeIconWidthPx - 1.0, kBadgeIconHeightPx - 1.0), 3.0, 3.0);

    QFont font = painter.font();
    font.setPixelSize(9);
    font.setBold(true);
    painter.setFont(font);
    painter.setPen(ContrastInkForColor(fill));
    painter.drawText(QRect(0, 0, kBadgeIconWidthPx, kBadgeIconHeightPx), Qt::AlignCenter, badge_text);
    return QIcon(pixmap);
}

// Renders a dashed mint-green pill icon (`#1`, `#2`, ...) matching Trigger Zone
// canvas visuals for list items on the Trigger Zones tab.
[[nodiscard]] QIcon BuildZoneTagIcon(uint8_t tag)
{
    QPixmap pixmap(kZoneIconWidthPx, kZoneIconHeightPx);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);

    QPen border(QColor(110, 235, 190, 235), 1.0, Qt::DashLine);
    painter.setPen(border);
    painter.setBrush(QColor(110, 235, 190, 56));
    painter.drawRoundedRect(QRectF(0.5, 0.5, kZoneIconWidthPx - 1.0, kZoneIconHeightPx - 1.0), 2.5, 2.5);

    QFont font = painter.font();
    font.setPixelSize(9);
    font.setBold(true);
    painter.setFont(font);
    painter.setPen(QColor(215, 255, 240, 245));
    painter.drawText(
        QRect(0, 0, kZoneIconWidthPx, kZoneIconHeightPx),
        Qt::AlignCenter,
        QStringLiteral("#%1").arg(static_cast<int>(tag)));
    return QIcon(pixmap);
}

// Computes the 0-based Room Grid index for tile `(x, y)` when `room_grid` is
// enabled; returns `std::nullopt` when Room Grid is disabled or invalid.
[[nodiscard]] std::optional<int> ComputeRoomIndex(
    int x,
    int y,
    const QSize& map_size,
    const State::RoomGridConfig& room_grid) noexcept
{
    if (!room_grid.enabled || room_grid.roomSize.width() <= 0 || room_grid.roomSize.height() <= 0) {
        return std::nullopt;
    }
    const int room_width = room_grid.roomSize.width();
    const int room_height = room_grid.roomSize.height();
    const int rooms_per_row = std::max(1, (std::max(1, map_size.width()) + room_width - 1) / room_width);
    const int room_x = std::max(0, x) / room_width;
    const int room_y = std::max(0, y) / room_height;
    return room_y * rooms_per_row + room_x;
}

// Removes temporary synthetic "(Undefined Type)" items from `combo` without
// emitting spurious selection signals.
void PruneSyntheticEntityTypeItems(QComboBox* combo)
{
    if (combo == nullptr) {
        return;
    }
    const QSignalBlocker blocker(combo);
    for (int combo_index = combo->count() - 1; combo_index >= 0; --combo_index) {
        if (combo->itemData(combo_index, kSyntheticTypeRole).toBool()) {
            combo->removeItem(combo_index);
        }
    }
}

} // namespace

// Large clickable live preview of the selected EntityType's on-map badge.
class EntityEditorDialog::BadgePreviewWidget final : public QWidget {
public:
    explicit BadgePreviewWidget(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setFixedSize(kBadgePreviewSizePx, kBadgePreviewSizePx);
        setCursor(Qt::PointingHandCursor);
        setToolTip(EntityEditorDialog::tr("Live map badge preview (click to pick color)"));
    }

    void setBadge(const QColor& color, const QString& badge_text, bool valid)
    {
        _color = color;
        _badgeText = badge_text;
        _valid = valid;
        update();
    }

    void setClickCallback(std::function<void()> callback)
    {
        _onClick = std::move(callback);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event)
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QRectF bounds = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
        if (!_valid) {
            painter.setPen(QPen(palette().color(QPalette::Mid), 1.0, Qt::DashLine));
            painter.setBrush(palette().color(QPalette::Base));
            painter.drawRoundedRect(bounds, 5.0, 5.0);
            painter.setPen(palette().color(QPalette::PlaceholderText));
            painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("—"));
            return;
        }

        const QColor fill = _color.isValid() ? _color : QColor(128, 128, 128);
        painter.setPen(QPen(QColor(255, 255, 255, 230), 1.5));
        painter.setBrush(fill);
        painter.drawRoundedRect(bounds, 5.0, 5.0);

        QFont font = painter.font();
        font.setPixelSize(16);
        font.setBold(true);
        painter.setFont(font);
        painter.setPen(ContrastInkForColor(fill));
        painter.drawText(rect(), Qt::AlignCenter, _badgeText);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && _valid && _onClick) {
            _onClick();
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

private:
    QColor _color;
    QString _badgeText;
    bool _valid = false;
    std::function<void()> _onClick;
};

// Interactive map minimap rendering the active map image, Room Grid, Trigger
// Zones, and Placed Entities with direct drag-and-drop, right-click placement,
// and zone corner/edge resize handles.
class EntityEditorDialog::MapPreviewWidget final : public QWidget {
public:
    enum class FocusMode {
        kEntities,
        kZones,
    };

    explicit MapPreviewWidget(FocusMode mode, QWidget* parent = nullptr)
        : QWidget(parent)
        , _mode(mode)
    {
        for (int type_id = 0; type_id < 256; ++type_id) {
            _typeColors[static_cast<size_t>(type_id)] = vchar64::EntityType::defaultColor(static_cast<uint8_t>(type_id));
        }
        setMinimumHeight(kMapPreviewMinHeightPx);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMouseTracking(true);
        setCursor(Qt::CrossCursor);
    }

    void setMapContext(
        const QImage& map_snapshot,
        const QSize& map_size,
        const State::RoomGridConfig& room_grid)
    {
        _mapSnapshot = map_snapshot;
        _mapSize = map_size;
        _roomGrid = room_grid;
        update();
    }

    void setOverlayData(
        const std::vector<vchar64::EntityType>* types,
        const vchar64::MapEntityLayer* layer,
        int selected_entity_index,
        int selected_zone_index)
    {
        _types = types;
        _layer = layer;
        _selectedEntityIndex = selected_entity_index;
        _selectedZoneIndex = selected_zone_index;
        for (int type_id = 0; type_id < 256; ++type_id) {
            _typeColors[static_cast<size_t>(type_id)] = vchar64::EntityType::defaultColor(static_cast<uint8_t>(type_id));
        }
        if (_types != nullptr) {
            std::array<bool, 256> populated { };
            for (const vchar64::EntityType& entity_type : *_types) {
                const size_t slot = static_cast<size_t>(entity_type.typeId);
                if (!populated[slot] && entity_type.color.isValid()) {
                    _typeColors[slot] = entity_type.color;
                    populated[slot] = true;
                }
            }
        }
        update();
    }

    void setSelectEntityCallback(std::function<void(int)> callback)
    {
        _onSelectEntity = std::move(callback);
    }

    void setMoveEntityCallback(std::function<void(int, int)> callback)
    {
        _onMoveEntity = std::move(callback);
    }

    void setAddEntityAtCallback(std::function<void(int, int)> callback)
    {
        _onAddEntityAt = std::move(callback);
    }

    void setSelectZoneCallback(std::function<void(int)> callback)
    {
        _onSelectZone = std::move(callback);
    }

    void setResizeZoneCallback(std::function<void(const QRect&)> callback)
    {
        _onResizeZone = std::move(callback);
    }

    void setAddZoneRectCallback(std::function<void(const QRect&)> callback)
    {
        _onAddZoneRect = std::move(callback);
    }

    // Clears non-owning model pointers and callbacks prior to parent container teardown.
    void detach()
    {
        _types = nullptr;
        _layer = nullptr;
        _onSelectEntity = nullptr;
        _onMoveEntity = nullptr;
        _onAddEntityAt = nullptr;
        _onSelectZone = nullptr;
        _onResizeZone = nullptr;
        _onAddZoneRect = nullptr;
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event)
        QPainter painter(this);
        painter.fillRect(rect(), QColor(22, 23, 27));
        painter.setPen(QColor(68, 72, 82));
        painter.drawRect(rect().adjusted(0, 0, -1, -1));

        const QRectF map_rect = computeMapRect();
        if (!map_rect.isValid() || _mapSize.width() <= 0 || _mapSize.height() <= 0) {
            return;
        }

        if (!_mapSnapshot.isNull()) {
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.drawImage(map_rect, _mapSnapshot);
            // Subtle dim veil so selected badges and zone outlines pop cleanly.
            painter.fillRect(map_rect, QColor(0, 0, 0, 48));
        } else {
            painter.fillRect(map_rect, QColor(34, 36, 42));
        }

        const qreal cell_w = map_rect.width() / static_cast<qreal>(_mapSize.width());
        const qreal cell_h = map_rect.height() / static_cast<qreal>(_mapSize.height());

        // Room Grid overlay when enabled on the project.
        if (_roomGrid.enabled && _roomGrid.roomSize.width() > 0 && _roomGrid.roomSize.height() > 0) {
            QPen room_pen(QColor(86, 204, 242, 130), 1.0, Qt::DashLine);
            painter.setPen(room_pen);
            for (int x = _roomGrid.roomSize.width(); x < _mapSize.width(); x += _roomGrid.roomSize.width()) {
                const qreal px = map_rect.left() + static_cast<qreal>(x) * cell_w;
                painter.drawLine(QPointF(px, map_rect.top()), QPointF(px, map_rect.bottom()));
            }
            for (int y = _roomGrid.roomSize.height(); y < _mapSize.height(); y += _roomGrid.roomSize.height()) {
                const qreal py = map_rect.top() + static_cast<qreal>(y) * cell_h;
                painter.drawLine(QPointF(map_rect.left(), py), QPointF(map_rect.right(), py));
            }
        }

        if (_layer == nullptr) {
            return;
        }

        // Draw Trigger Zones.
        for (size_t zone_index = 0U; zone_index < _layer->zones.size(); ++zone_index) {
            const vchar64::MapTriggerZone& zone = _layer->zones[zone_index];
            const bool is_selected = (_mode == FocusMode::kZones && static_cast<int>(zone_index) == _selectedZoneIndex);
            const QRectF zone_rect(
                map_rect.left() + static_cast<qreal>(zone.x) * cell_w,
                map_rect.top() + static_cast<qreal>(zone.y) * cell_h,
                static_cast<qreal>(zone.width) * cell_w,
                static_cast<qreal>(zone.height) * cell_h);

            QPen pen(
                is_selected ? QColor(120, 255, 205, 255) : QColor(110, 235, 190, 145),
                is_selected ? 2.0 : 1.0,
                is_selected ? Qt::SolidLine : Qt::DashLine);
            painter.setPen(pen);
            painter.setBrush(is_selected ? QColor(110, 235, 190, 72) : QColor(110, 235, 190, 24));
            painter.drawRect(zone_rect);

            // Visible 4 corner grab handles on the selected zone advertise direct resizing.
            if (is_selected) {
                constexpr qreal kHandleHalf = 3.0;
                painter.setPen(QPen(QColor(22, 28, 30, 235), 1.0));
                painter.setBrush(QColor(235, 255, 245, 250));
                const std::array<QPointF, 4> corners { {
                    zone_rect.topLeft(),
                    zone_rect.topRight(),
                    zone_rect.bottomLeft(),
                    zone_rect.bottomRight(),
                } };
                for (const QPointF& corner : corners) {
                    painter.drawRect(QRectF(
                        corner.x() - kHandleHalf,
                        corner.y() - kHandleHalf,
                        kHandleHalf * 2.0,
                        kHandleHalf * 2.0));
                }
            }
        }

        // Draw active right-drag / Shift+Drag zone rubberband if redrawing on Zones tab.
        if (_dragMode == DragMode::kDrawZoneRect && _dragStartCell.x() >= 0 && _dragCurrentCell.x() >= 0) {
            const QRect drag_cells = normalizedDragRect();
            const QRectF preview_rect(
                map_rect.left() + static_cast<qreal>(drag_cells.x()) * cell_w,
                map_rect.top() + static_cast<qreal>(drag_cells.y()) * cell_h,
                static_cast<qreal>(drag_cells.width()) * cell_w,
                static_cast<qreal>(drag_cells.height()) * cell_h);
            painter.setPen(QPen(QColor(255, 232, 102, 245), 2.0, Qt::DashLine));
            painter.setBrush(QColor(255, 232, 102, 48));
            painter.drawRect(preview_rect);
        }

        // Draw Placed Entities.
        for (size_t entity_index = 0U; entity_index < _layer->entities.size(); ++entity_index) {
            const vchar64::MapEntity& entity = _layer->entities[entity_index];
            const bool is_selected = (_mode == FocusMode::kEntities && static_cast<int>(entity_index) == _selectedEntityIndex);
            const QColor base_color = resolveEntityColor(entity.typeId);
            QColor fill = base_color;
            fill.setAlpha(is_selected ? 250 : (_mode == FocusMode::kEntities ? 175 : 120));

            const QRectF badge_rect = entityBadgeRect(entity, map_rect);
            const QPointF center = badge_rect.center();

            if (is_selected) {
                // Crosshair + bright focus ring so the selected entity stands out immediately.
                painter.setPen(QPen(QColor(255, 232, 102, 110), 1.0, Qt::DotLine));
                painter.drawLine(QPointF(center.x(), map_rect.top()), QPointF(center.x(), map_rect.bottom()));
                painter.drawLine(QPointF(map_rect.left(), center.y()), QPointF(map_rect.right(), center.y()));

                painter.setPen(QPen(QColor(255, 232, 102, 255), 2.0));
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(badge_rect.adjusted(-2.5, -2.5, 2.5, 2.5), 3.0, 3.0);
            }

            painter.setPen(QPen(QColor(255, 255, 255, is_selected ? 255 : 180), 1.0));
            painter.setBrush(fill);
            painter.drawRoundedRect(badge_rect, 2.0, 2.0);
        }

        // Crisp map frame border.
        painter.setPen(QColor(96, 102, 115));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(map_rect);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (_layer == nullptr) {
            QWidget::mousePressEvent(event);
            return;
        }
        const QPointF pos = event->position();
        const std::optional<QPoint> strict_cell = cellAtWidgetPos(pos, /*clamp_outside=*/false);
        const bool shift_held = (event->modifiers() & Qt::ShiftModifier) != 0;

        if (_mode == FocusMode::kEntities) {
            // Allow clicking protruding outer halves of border 7x7 entity badges.
            if (event->button() == Qt::LeftButton && !shift_held) {
                const QRectF map_rect = computeMapRect();
                const bool near_map = strict_cell.has_value()
                    || (map_rect.isValid()
                        && map_rect.adjusted(-kBorderBadgeMarginPx, -kBorderBadgeMarginPx, kBorderBadgeMarginPx, kBorderBadgeMarginPx).contains(pos));
                if (near_map) {
                    const int hit_entity = entityAtWidgetPos(pos, strict_cell);
                    if (hit_entity >= 0) {
                        const std::optional<QPoint> drag_cell = strict_cell.has_value()
                            ? strict_cell
                            : cellAtWidgetPos(pos, /*clamp_outside=*/true);
                        if (_onSelectEntity) {
                            _onSelectEntity(hit_entity);
                        }
                        if (drag_cell.has_value()) {
                            _dragMode = DragMode::kMoveEntity;
                            _lastDragCell = *drag_cell;
                            setCursor(Qt::ClosedHandCursor);
                        }
                        event->accept();
                        return;
                    }
                }
            }
            if (!strict_cell.has_value()) {
                return;
            }
            // Right-click (or Shift+Left-click) places/moves the selected entity immediately
            // (or adds one if the map currently has no entities) and allows dragging to slide it.
            if (event->button() == Qt::RightButton || (event->button() == Qt::LeftButton && shift_held)) {
                if (_selectedEntityIndex >= 0 && _onMoveEntity) {
                    _dragMode = DragMode::kMoveEntity;
                    _lastDragCell = *strict_cell;
                    setCursor(Qt::ClosedHandCursor);
                    _onMoveEntity(strict_cell->x(), strict_cell->y());
                } else if (_onAddEntityAt) {
                    _onAddEntityAt(strict_cell->x(), strict_cell->y());
                }
                event->accept();
                return;
            }
            return;
        }

        // Zones tab: test selected zone handles (including protruding border
        // corner/edge handles) BEFORE requiring `pos` to lie strictly inside `map_rect`.
        if (event->button() == Qt::LeftButton && !shift_held
            && _selectedZoneIndex >= 0
            && static_cast<size_t>(_selectedZoneIndex) < _layer->zones.size()) {
            const ZoneHandle handle = hitTestSelectedZoneHandle(pos);
            if (handle != ZoneHandle::kNone) {
                const std::optional<QPoint> clamped_cell = cellAtWidgetPos(pos, /*clamp_outside=*/true);
                if (clamped_cell.has_value()) {
                    _dragInitialZoneRect = _layer->zones[static_cast<size_t>(_selectedZoneIndex)].rect();
                    _dragStartCell = *clamped_cell;
                    _lastDragCell = *clamped_cell;
                    _activeZoneHandle = handle;
                    _dragMode = (handle == ZoneHandle::kMove) ? DragMode::kMoveZone : DragMode::kResizeZoneHandle;
                    setCursor(cursorForZoneHandle(handle));
                    event->accept();
                    return;
                }
            }
        }

        if (!strict_cell.has_value()) {
            return;
        }

        // Zones tab: Right-button (or Shift+Left) draws a new rectangle (single right-click jumps origin).
        if (event->button() == Qt::RightButton || (event->button() == Qt::LeftButton && shift_held)) {
            _dragMode = DragMode::kDrawZoneRect;
            _dragStartCell = *strict_cell;
            _dragCurrentCell = *strict_cell;
            update();
            event->accept();
            return;
        }

        if (event->button() == Qt::LeftButton) {
            // Click any zone to select AND start moving it immediately.
            for (int zone_index = static_cast<int>(_layer->zones.size()) - 1; zone_index >= 0; --zone_index) {
                if (_layer->zones[static_cast<size_t>(zone_index)].rect().contains(*strict_cell)) {
                    if (_onSelectZone) {
                        _onSelectZone(zone_index);
                    }
                    _dragInitialZoneRect = _layer->zones[static_cast<size_t>(zone_index)].rect();
                    _dragStartCell = *strict_cell;
                    _lastDragCell = *strict_cell;
                    _activeZoneHandle = ZoneHandle::kMove;
                    _dragMode = DragMode::kMoveZone;
                    setCursor(Qt::SizeAllCursor);
                    event->accept();
                    return;
                }
            }
        }
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton || _layer == nullptr || _mode != FocusMode::kEntities) {
            QWidget::mouseDoubleClickEvent(event);
            return;
        }
        const std::optional<QPoint> cell = cellAtWidgetPos(event->position(), false);
        if (!cell.has_value()) {
            return;
        }
        if (entityAtWidgetPos(event->position(), cell) < 0 && _onAddEntityAt) {
            _onAddEntityAt(cell->x(), cell->y());
            event->accept();
            return;
        }
        QWidget::mouseDoubleClickEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (_dragMode == DragMode::kNone) {
            updateHoverCursor(event->position());
            QWidget::mouseMoveEvent(event);
            return;
        }

        const std::optional<QPoint> cell = cellAtWidgetPos(event->position(), true);
        if (!cell.has_value()) {
            return;
        }

        if (_dragMode == DragMode::kMoveEntity) {
            if (*cell != _lastDragCell) {
                _lastDragCell = *cell;
                if (_onMoveEntity) {
                    _onMoveEntity(cell->x(), cell->y());
                }
            }
            event->accept();
            return;
        }

        if (_dragMode == DragMode::kDrawZoneRect) {
            if (*cell != _dragCurrentCell) {
                _dragCurrentCell = *cell;
                update();
            }
            event->accept();
            return;
        }

        if (_dragMode == DragMode::kMoveZone) {
            if (*cell != _lastDragCell) {
                _lastDragCell = *cell;
                const int dx = cell->x() - _dragStartCell.x();
                const int dy = cell->y() - _dragStartCell.y();
                const int max_x = std::max(0, _mapSize.width() - _dragInitialZoneRect.width());
                const int max_y = std::max(0, _mapSize.height() - _dragInitialZoneRect.height());
                const int new_x = std::clamp(_dragInitialZoneRect.x() + dx, 0, max_x);
                const int new_y = std::clamp(_dragInitialZoneRect.y() + dy, 0, max_y);
                if (_onResizeZone) {
                    _onResizeZone(QRect(new_x, new_y, _dragInitialZoneRect.width(), _dragInitialZoneRect.height()));
                }
            }
            event->accept();
            return;
        }

        if (_dragMode == DragMode::kResizeZoneHandle) {
            if (*cell != _lastDragCell) {
                _lastDragCell = *cell;
                const QRect resized = computeResizedZoneRect(*cell);
                if (resized.isValid() && _onResizeZone) {
                    _onResizeZone(resized);
                }
            }
            event->accept();
            return;
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (_dragMode == DragMode::kNone) {
            QWidget::mouseReleaseEvent(event);
            return;
        }

        const DragMode finished_mode = _dragMode;
        _dragMode = DragMode::kNone;
        _activeZoneHandle = ZoneHandle::kNone;

        if (finished_mode == DragMode::kDrawZoneRect) {
            const bool single_click = (_dragStartCell == _dragCurrentCell);
            const QRect drawn_rect = normalizedDragRect();
            _dragStartCell = QPoint(-1, -1);
            _dragCurrentCell = QPoint(-1, -1);
            update();

            if (_selectedZoneIndex >= 0
                && _layer != nullptr
                && static_cast<size_t>(_selectedZoneIndex) < _layer->zones.size()) {
                if (single_click) {
                    // Single right-click jumps the selected zone's top-left origin while preserving WxH.
                    const vchar64::MapTriggerZone& zone = _layer->zones[static_cast<size_t>(_selectedZoneIndex)];
                    const int max_x = std::max(0, _mapSize.width() - static_cast<int>(zone.width));
                    const int max_y = std::max(0, _mapSize.height() - static_cast<int>(zone.height));
                    const QRect moved(
                        std::clamp(drawn_rect.x(), 0, max_x),
                        std::clamp(drawn_rect.y(), 0, max_y),
                        static_cast<int>(zone.width),
                        static_cast<int>(zone.height));
                    if (_onResizeZone) {
                        _onResizeZone(moved);
                    }
                } else if (drawn_rect.isValid() && _onResizeZone) {
                    _onResizeZone(drawn_rect);
                }
            } else if (drawn_rect.isValid() && _onAddZoneRect) {
                _onAddZoneRect(drawn_rect);
            }
        }

        updateHoverCursor(event->position());
        event->accept();
    }

private:
    enum class DragMode {
        kNone,
        kMoveEntity,
        kMoveZone,
        kResizeZoneHandle,
        kDrawZoneRect,
    };

    enum class ZoneHandle {
        kNone,
        kMove,
        kNorthWest,
        kNorthEast,
        kSouthWest,
        kSouthEast,
        kNorth,
        kSouth,
        kWest,
        kEast,
    };

    [[nodiscard]] QRectF computeMapRect() const
    {
        const QRectF avail = QRectF(rect()).adjusted(
            kMapPreviewPaddingPx,
            kMapPreviewPaddingPx,
            -kMapPreviewPaddingPx,
            -kMapPreviewPaddingPx);
        if (avail.width() <= 4.0 || avail.height() <= 4.0) {
            return QRectF();
        }
        const qreal src_w = !_mapSnapshot.isNull()
            ? static_cast<qreal>(_mapSnapshot.width())
            : static_cast<qreal>(std::max(1, _mapSize.width()));
        const qreal src_h = !_mapSnapshot.isNull()
            ? static_cast<qreal>(_mapSnapshot.height())
            : static_cast<qreal>(std::max(1, _mapSize.height()));
        const qreal scale = std::min(avail.width() / src_w, avail.height() / src_h);
        const qreal draw_w = src_w * scale;
        const qreal draw_h = src_h * scale;
        return QRectF(
            avail.left() + (avail.width() - draw_w) * 0.5,
            avail.top() + (avail.height() - draw_h) * 0.5,
            draw_w,
            draw_h);
    }

    [[nodiscard]] QRectF entityBadgeRect(const vchar64::MapEntity& entity, const QRectF& map_rect) const
    {
        const qreal cell_w = map_rect.width() / static_cast<qreal>(_mapSize.width());
        const qreal cell_h = map_rect.height() / static_cast<qreal>(_mapSize.height());
        const qreal cx = map_rect.left() + (static_cast<qreal>(entity.x) + 0.5) * cell_w;
        const qreal cy = map_rect.top() + (static_cast<qreal>(entity.y) + 0.5) * cell_h;
        const qreal box_w = std::max(kEntityBadgeMinSizePx, std::min(cell_w, kEntityBadgeMaxSizePx));
        const qreal box_h = std::max(kEntityBadgeMinSizePx, std::min(cell_h, kEntityBadgeMaxSizePx));
        return QRectF(cx - box_w * 0.5, cy - box_h * 0.5, box_w, box_h);
    }

    [[nodiscard]] std::optional<QPoint> cellAtWidgetPos(const QPointF& pos, bool clamp_outside) const
    {
        const QRectF map_rect = computeMapRect();
        if (!map_rect.isValid() || _mapSize.width() <= 0 || _mapSize.height() <= 0) {
            return std::nullopt;
        }
        if (!clamp_outside && !map_rect.contains(pos)) {
            return std::nullopt;
        }
        const int cell_x = std::clamp(
            static_cast<int>(((pos.x() - map_rect.left()) / map_rect.width()) * static_cast<qreal>(_mapSize.width())),
            0,
            _mapSize.width() - 1);
        const int cell_y = std::clamp(
            static_cast<int>(((pos.y() - map_rect.top()) / map_rect.height()) * static_cast<qreal>(_mapSize.height())),
            0,
            _mapSize.height() - 1);
        return QPoint(cell_x, cell_y);
    }

    [[nodiscard]] int entityAtWidgetPos(const QPointF& pos, const std::optional<QPoint>& cell) const
    {
        if (_layer == nullptr) {
            return -1;
        }
        const QRectF map_rect = computeMapRect();
        if (!map_rect.isValid()) {
            return -1;
        }
        const auto matches_entity = [&](const vchar64::MapEntity& entity) {
            if (entityBadgeRect(entity, map_rect)
                    .adjusted(-kEntityBadgeHitPadPx, -kEntityBadgeHitPadPx, kEntityBadgeHitPadPx, kEntityBadgeHitPadPx)
                    .contains(pos)) {
                return true;
            }
            return cell.has_value()
                && static_cast<int>(entity.x) == cell->x()
                && static_cast<int>(entity.y) == cell->y();
        };
        // Prioritize the currently selected entity so overlapping entities remain grabbable.
        if (_selectedEntityIndex >= 0 && static_cast<size_t>(_selectedEntityIndex) < _layer->entities.size()) {
            if (matches_entity(_layer->entities[static_cast<size_t>(_selectedEntityIndex)])) {
                return _selectedEntityIndex;
            }
        }
        for (int entity_index = static_cast<int>(_layer->entities.size()) - 1; entity_index >= 0; --entity_index) {
            if (matches_entity(_layer->entities[static_cast<size_t>(entity_index)])) {
                return entity_index;
            }
        }
        return -1;
    }

    [[nodiscard]] ZoneHandle hitTestSelectedZoneHandle(const QPointF& pos) const
    {
        if (_layer == nullptr
            || _selectedZoneIndex < 0
            || static_cast<size_t>(_selectedZoneIndex) >= _layer->zones.size()) {
            return ZoneHandle::kNone;
        }
        const QRectF map_rect = computeMapRect();
        if (!map_rect.isValid() || _mapSize.width() <= 0 || _mapSize.height() <= 0) {
            return ZoneHandle::kNone;
        }
        const qreal cell_w = map_rect.width() / static_cast<qreal>(_mapSize.width());
        const qreal cell_h = map_rect.height() / static_cast<qreal>(_mapSize.height());
        const vchar64::MapTriggerZone& zone = _layer->zones[static_cast<size_t>(_selectedZoneIndex)];
        const QRectF zone_rect(
            map_rect.left() + static_cast<qreal>(zone.x) * cell_w,
            map_rect.top() + static_cast<qreal>(zone.y) * cell_h,
            static_cast<qreal>(zone.width) * cell_w,
            static_cast<qreal>(zone.height) * cell_h);

        constexpr qreal kCornerRadius = 6.5;
        constexpr qreal kEdgeMargin = 4.5;
        const auto is_near_point = [pos](const QPointF& corner) {
            return std::abs(pos.x() - corner.x()) <= kCornerRadius
                && std::abs(pos.y() - corner.y()) <= kCornerRadius;
        };
        if (is_near_point(zone_rect.topLeft())) {
            return ZoneHandle::kNorthWest;
        }
        if (is_near_point(zone_rect.topRight())) {
            return ZoneHandle::kNorthEast;
        }
        if (is_near_point(zone_rect.bottomLeft())) {
            return ZoneHandle::kSouthWest;
        }
        if (is_near_point(zone_rect.bottomRight())) {
            return ZoneHandle::kSouthEast;
        }
        if (pos.x() >= zone_rect.left() && pos.x() <= zone_rect.right()) {
            if (std::abs(pos.y() - zone_rect.top()) <= kEdgeMargin) {
                return ZoneHandle::kNorth;
            }
            if (std::abs(pos.y() - zone_rect.bottom()) <= kEdgeMargin) {
                return ZoneHandle::kSouth;
            }
        }
        if (pos.y() >= zone_rect.top() && pos.y() <= zone_rect.bottom()) {
            if (std::abs(pos.x() - zone_rect.left()) <= kEdgeMargin) {
                return ZoneHandle::kWest;
            }
            if (std::abs(pos.x() - zone_rect.right()) <= kEdgeMargin) {
                return ZoneHandle::kEast;
            }
        }
        if (zone_rect.contains(pos)) {
            return ZoneHandle::kMove;
        }
        return ZoneHandle::kNone;
    }

    [[nodiscard]] static Qt::CursorShape cursorForZoneHandle(ZoneHandle handle) noexcept
    {
        switch (handle) {
        case ZoneHandle::kNorthWest:
        case ZoneHandle::kSouthEast:
            return Qt::SizeFDiagCursor;
        case ZoneHandle::kNorthEast:
        case ZoneHandle::kSouthWest:
            return Qt::SizeBDiagCursor;
        case ZoneHandle::kNorth:
        case ZoneHandle::kSouth:
            return Qt::SizeVerCursor;
        case ZoneHandle::kWest:
        case ZoneHandle::kEast:
            return Qt::SizeHorCursor;
        case ZoneHandle::kMove:
            return Qt::SizeAllCursor;
        case ZoneHandle::kNone:
            return Qt::CrossCursor;
        }
        return Qt::CrossCursor;
    }

    [[nodiscard]] QRect computeResizedZoneRect(const QPoint& cell) const
    {
        int left = _dragInitialZoneRect.left();
        int top = _dragInitialZoneRect.top();
        int right = _dragInitialZoneRect.right();
        int bottom = _dragInitialZoneRect.bottom();

        switch (_activeZoneHandle) {
        case ZoneHandle::kNorthWest:
            left = std::min(cell.x(), right);
            top = std::min(cell.y(), bottom);
            break;
        case ZoneHandle::kNorthEast:
            right = std::max(cell.x(), left);
            top = std::min(cell.y(), bottom);
            break;
        case ZoneHandle::kSouthWest:
            left = std::min(cell.x(), right);
            bottom = std::max(cell.y(), top);
            break;
        case ZoneHandle::kSouthEast:
            right = std::max(cell.x(), left);
            bottom = std::max(cell.y(), top);
            break;
        case ZoneHandle::kNorth:
            top = std::min(cell.y(), bottom);
            break;
        case ZoneHandle::kSouth:
            bottom = std::max(cell.y(), top);
            break;
        case ZoneHandle::kWest:
            left = std::min(cell.x(), right);
            break;
        case ZoneHandle::kEast:
            right = std::max(cell.x(), left);
            break;
        case ZoneHandle::kMove:
        case ZoneHandle::kNone:
            break;
        }

        left = std::clamp(left, 0, std::max(0, _mapSize.width() - 1));
        top = std::clamp(top, 0, std::max(0, _mapSize.height() - 1));
        right = std::clamp(right, left, std::max(0, _mapSize.width() - 1));
        bottom = std::clamp(bottom, top, std::max(0, _mapSize.height() - 1));
        return QRect(left, top, right - left + 1, bottom - top + 1);
    }

    void updateHoverCursor(const QPointF& pos)
    {
        if (_layer == nullptr) {
            setCursor(Qt::ArrowCursor);
            return;
        }
        const std::optional<QPoint> strict_cell = cellAtWidgetPos(pos, /*clamp_outside=*/false);
        if (_mode == FocusMode::kEntities) {
            const QRectF map_rect = computeMapRect();
            const bool near_map = strict_cell.has_value()
                || (map_rect.isValid()
                    && map_rect.adjusted(-kBorderBadgeMarginPx, -kBorderBadgeMarginPx, kBorderBadgeMarginPx, kBorderBadgeMarginPx).contains(pos));
            if (near_map && entityAtWidgetPos(pos, strict_cell) >= 0) {
                setCursor(Qt::OpenHandCursor);
                return;
            }
            setCursor(strict_cell.has_value() ? Qt::CrossCursor : Qt::ArrowCursor);
            return;
        }
        const ZoneHandle handle = hitTestSelectedZoneHandle(pos);
        if (handle != ZoneHandle::kNone) {
            setCursor(cursorForZoneHandle(handle));
            return;
        }
        if (!strict_cell.has_value()) {
            setCursor(Qt::ArrowCursor);
            return;
        }
        for (const vchar64::MapTriggerZone& zone : _layer->zones) {
            if (zone.rect().contains(*strict_cell)) {
                setCursor(Qt::PointingHandCursor);
                return;
            }
        }
        setCursor(Qt::CrossCursor);
    }

    [[nodiscard]] QRect normalizedDragRect() const
    {
        const int x0 = std::min(_dragStartCell.x(), _dragCurrentCell.x());
        const int y0 = std::min(_dragStartCell.y(), _dragCurrentCell.y());
        const int x1 = std::max(_dragStartCell.x(), _dragCurrentCell.x());
        const int y1 = std::max(_dragStartCell.y(), _dragCurrentCell.y());
        return QRect(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
    }

    [[nodiscard]] QColor resolveEntityColor(uint8_t type_id) const noexcept
    {
        return _typeColors[static_cast<size_t>(type_id)];
    }

    FocusMode _mode;
    QImage _mapSnapshot;
    QSize _mapSize { 40, 25 };
    State::RoomGridConfig _roomGrid;
    const std::vector<vchar64::EntityType>* _types = nullptr;
    const vchar64::MapEntityLayer* _layer = nullptr;
    std::array<QColor, 256> _typeColors;
    int _selectedEntityIndex = -1;
    int _selectedZoneIndex = -1;
    DragMode _dragMode = DragMode::kNone;
    ZoneHandle _activeZoneHandle = ZoneHandle::kNone;
    QRect _dragInitialZoneRect;
    QPoint _dragStartCell { -1, -1 };
    QPoint _dragCurrentCell { -1, -1 };
    QPoint _lastDragCell { -1, -1 };
    std::function<void(int)> _onSelectEntity;
    std::function<void(int, int)> _onMoveEntity;
    std::function<void(int, int)> _onAddEntityAt;
    std::function<void(int)> _onSelectZone;
    std::function<void(const QRect&)> _onResizeZone;
    std::function<void(const QRect&)> _onAddZoneRect;
};

EntityEditorDialog::EntityEditorDialog(State* state, QWidget* parent)
    : QDialog(parent)
    , _types(state != nullptr ? state->entityTypes() : std::vector<vchar64::EntityType> { })
    , _layer(state != nullptr ? state->entityLayer() : vchar64::MapEntityLayer { })
    , _mapSize(state != nullptr ? state->getMapSize() : QSize(40, 25))
    , _roomGrid(state != nullptr ? state->roomGrid() : State::RoomGridConfig { })
{
    if (state != nullptr) {
        _mapSnapshot = BuildBoundedMapPreview(*state);
    }

    setWindowTitle(tr("Entity & Trigger Zone Editor"));
    resize(780, 520);
    setMinimumSize(680, 440);

    const QFont mono_font = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    QVBoxLayout* const root = new QVBoxLayout(this);
    _tabs = new QTabWidget(this);

    // -------------------------------------------------------------------------
    // Tab 1: Entity Types (Project-Wide)
    // -------------------------------------------------------------------------
    QWidget* const types_tab = new QWidget(_tabs);
    QVBoxLayout* const types_tab_layout = new QVBoxLayout(types_tab);
    QSplitter* const types_splitter = new QSplitter(Qt::Horizontal, types_tab);
    types_splitter->setChildrenCollapsible(false);

    QWidget* const types_left_pane = new QWidget(types_splitter);
    QVBoxLayout* const types_left_layout = new QVBoxLayout(types_left_pane);
    types_left_layout->setContentsMargins(0, 0, 4, 0);
    _typesList = new QListWidget(types_left_pane);
    _typesList->setIconSize(QSize(kBadgeIconWidthPx, kBadgeIconHeightPx));
    _typesList->setUniformItemSizes(true);
    _typesList->setTextElideMode(Qt::ElideRight);
    _typesList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    types_left_layout->addWidget(_typesList, 1);

    QHBoxLayout* const type_buttons_layout = new QHBoxLayout();
    QPushButton* const add_type_button = new QPushButton(tr("Add"), types_left_pane);
    QPushButton* const presets_button = new QPushButton(tr("Presets"), types_left_pane);
    _removeTypeBtn = new QPushButton(tr("Remove"), types_left_pane);
    add_type_button->setAutoDefault(false);
    presets_button->setAutoDefault(false);
    _removeTypeBtn->setAutoDefault(false);
    type_buttons_layout->addWidget(add_type_button);
    type_buttons_layout->addWidget(presets_button);
    type_buttons_layout->addWidget(_removeTypeBtn);
    types_left_layout->addLayout(type_buttons_layout);

    QWidget* const types_right_pane = new QWidget(types_splitter);
    QVBoxLayout* const types_right_layout = new QVBoxLayout(types_right_pane);
    types_right_layout->setContentsMargins(6, 0, 0, 0);
    types_right_layout->setSpacing(10);

    QGroupBox* const identity_group = new QGroupBox(tr("Archetype Identity"), types_right_pane);
    QVBoxLayout* const identity_vbox = new QVBoxLayout(identity_group);

    // Live badge + export macro/byte-footprint header banner.
    QHBoxLayout* const banner_row = new QHBoxLayout();
    banner_row->setSpacing(12);
    _badgePreview = new BadgePreviewWidget(identity_group);
    _badgePreview->setClickCallback([this]() { onPickTypeColor(); });
    banner_row->addWidget(_badgePreview);

    QVBoxLayout* const banner_text_col = new QVBoxLayout();
    banner_text_col->setSpacing(2);
    _typeMacroLabel = new QLabel(identity_group);
    QFont macro_font = mono_font;
    macro_font.setBold(true);
    _typeMacroLabel->setFont(macro_font);
    _typeByteLayoutLabel = new QLabel(identity_group);
    QFont layout_font = mono_font;
    layout_font.setPointSize(std::max(8, layout_font.pointSize() - 1));
    _typeByteLayoutLabel->setFont(layout_font);
    ApplyMutedLabelPalette(_typeByteLayoutLabel);
    _typeByteLayoutLabel->setWordWrap(true);
    banner_text_col->addWidget(_typeMacroLabel);
    banner_text_col->addWidget(_typeByteLayoutLabel);
    banner_row->addLayout(banner_text_col, 1);
    identity_vbox->addLayout(banner_row);

    QFormLayout* const identity_form = new QFormLayout();
    identity_form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    _typeIdSpin = new QSpinBox(identity_group);
    _typeIdSpin->setRange(0, 255);
    _typeIdSpin->setKeyboardTracking(false);
    _typeIdHexLabel = new QLabel(identity_group);
    _typeIdHexLabel->setFont(mono_font);
    _typeIdWarningLabel = new QLabel(identity_group);
    _typeIdWarningLabel->setStyleSheet(QStringLiteral("color: #f2994a; font-size: 11px;"));
    _typeIdWarningLabel->hide();
    QHBoxLayout* const id_row = new QHBoxLayout();
    id_row->addWidget(_typeIdSpin);
    id_row->addWidget(_typeIdHexLabel);
    id_row->addWidget(_typeIdWarningLabel, 1);

    _typeNameEdit = new QLineEdit(identity_group);
    _typeNameEdit->setMaxLength(vchar64::EntityType::kMaxNameLength);
    _typeNameEdit->setPlaceholderText(tr("e.g. Player, Guard, Item, Boss"));
    _typeColorBtn = new QPushButton(tr("Pick Color..."), identity_group);
    _typeColorBtn->setAutoDefault(false);
    _typeColorBtn->setIconSize(QSize(kColorSwatchWidthPx, kColorSwatchHeightPx));

    identity_form->addRow(tr("Type ID (0..255):"), id_row);
    identity_form->addRow(tr("Name:"), _typeNameEdit);
    identity_form->addRow(tr("Badge Color:"), _typeColorBtn);
    identity_vbox->addLayout(identity_form);
    types_right_layout->addWidget(identity_group);

    QGroupBox* const params_group = new QGroupBox(tr("Custom Byte Parameters (0..4)"), types_right_pane);
    QFormLayout* const params_form = new QFormLayout(params_group);
    params_form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    _typeParamCountSpin = new QSpinBox(params_group);
    _typeParamCountSpin->setRange(0, vchar64::EntityType::kMaxParams);
    QHBoxLayout* const param_count_row = new QHBoxLayout();
    param_count_row->addWidget(_typeParamCountSpin);
    QLabel* const param_hint = new QLabel(tr("active uint8_t bytes exported per entity"), params_group);
    ApplyMutedLabelPalette(param_hint);
    param_count_row->addWidget(param_hint, 1);
    params_form->addRow(tr("Parameters (0..4):"), param_count_row);

    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        _paramRowLabels[param_index] = new QLabel(tr("Param %1:").arg(param_index), params_group);
        QHBoxLayout* const param_row = new QHBoxLayout();
        _paramNameEdits[param_index] = new QLineEdit(params_group);
        _paramNameEdits[param_index]->setMaxLength(vchar64::EntityType::kMaxNameLength);
        _paramNameEdits[param_index]->setPlaceholderText(QStringLiteral("p%1").arg(param_index));
        _paramDefaultLabels[param_index] = new QLabel(tr("Default:"), params_group);
        _paramDefaultSpins[param_index] = new QSpinBox(params_group);
        _paramDefaultSpins[param_index]->setRange(0, 255);
        param_row->addWidget(_paramNameEdits[param_index], 1);
        param_row->addWidget(_paramDefaultLabels[param_index]);
        param_row->addWidget(_paramDefaultSpins[param_index]);
        params_form->addRow(_paramRowLabels[param_index], param_row);
    }
    types_right_layout->addWidget(params_group);
    types_right_layout->addStretch(1);

    types_splitter->addWidget(types_left_pane);
    types_splitter->addWidget(types_right_pane);
    types_splitter->setStretchFactor(0, 4);
    types_splitter->setStretchFactor(1, 6);
    types_splitter->setSizes({ 270, 480 });
    types_tab_layout->addWidget(types_splitter, 1);
    _tabs->addTab(types_tab, tr("Entity Types"));

    // -------------------------------------------------------------------------
    // Tab 2: Placed Entities (Active Map)
    // -------------------------------------------------------------------------
    QWidget* const entities_tab = new QWidget(_tabs);
    QVBoxLayout* const entities_tab_layout = new QVBoxLayout(entities_tab);
    QSplitter* const entities_splitter = new QSplitter(Qt::Horizontal, entities_tab);
    entities_splitter->setChildrenCollapsible(false);

    QWidget* const entities_left_pane = new QWidget(entities_splitter);
    QVBoxLayout* const entities_left_layout = new QVBoxLayout(entities_left_pane);
    entities_left_layout->setContentsMargins(0, 0, 4, 0);

    QHBoxLayout* const entity_filter_row = new QHBoxLayout();
    _entityFilterCombo = new QComboBox(entities_left_pane);
    _entityFilterCombo->setObjectName(QStringLiteral("entityFilterCombo"));
    _entityFilterCombo->setIconSize(QSize(kBadgeIconWidthPx, kBadgeIconHeightPx));
    _entitySortCombo = new QComboBox(entities_left_pane);
    _entitySortCombo->setObjectName(QStringLiteral("entitySortCombo"));
    _entitySortCombo->addItem(tr("Sort: Order"), static_cast<int>(EntityListSortMode::kOrder));
    _entitySortCombo->addItem(tr("Sort: By X"), static_cast<int>(EntityListSortMode::kByX));
    _entitySortCombo->addItem(tr("Sort: By Y"), static_cast<int>(EntityListSortMode::kByY));
    _entitySortCombo->addItem(tr("Sort: By Room"), static_cast<int>(EntityListSortMode::kByRoom));
    entity_filter_row->addWidget(_entityFilterCombo, 1);
    entity_filter_row->addWidget(_entitySortCombo);
    entities_left_layout->addLayout(entity_filter_row);

    _entitiesList = new QListWidget(entities_left_pane);
    _entitiesList->setIconSize(QSize(kBadgeIconWidthPx, kBadgeIconHeightPx));
    _entitiesList->setUniformItemSizes(true);
    _entitiesList->setTextElideMode(Qt::ElideRight);
    _entitiesList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    entities_left_layout->addWidget(_entitiesList, 1);

    QHBoxLayout* const entity_buttons_layout = new QHBoxLayout();
    QPushButton* const add_entity_button = new QPushButton(tr("Add Entity"), entities_left_pane);
    _duplicateEntityBtn = new QPushButton(tr("Duplicate"), entities_left_pane);
    _removeEntityBtn = new QPushButton(tr("Remove"), entities_left_pane);
    add_entity_button->setAutoDefault(false);
    _duplicateEntityBtn->setAutoDefault(false);
    _removeEntityBtn->setAutoDefault(false);
    entity_buttons_layout->addWidget(add_entity_button);
    entity_buttons_layout->addWidget(_duplicateEntityBtn);
    entity_buttons_layout->addWidget(_removeEntityBtn);
    entities_left_layout->addLayout(entity_buttons_layout);

    QWidget* const entities_right_pane = new QWidget(entities_splitter);
    QVBoxLayout* const entities_right_layout = new QVBoxLayout(entities_right_pane);
    entities_right_layout->setContentsMargins(6, 0, 0, 0);
    entities_right_layout->setSpacing(8);

    _entityMapPreview = new MapPreviewWidget(MapPreviewWidget::FocusMode::kEntities, entities_right_pane);
    _entityMapPreview->setObjectName(QStringLiteral("entityMapPreview"));
    _entityMapPreview->setMapContext(_mapSnapshot, _mapSize, _roomGrid);
    _entityMapPreview->setSelectEntityCallback([this](int entity_index) { selectEntityByIndex(entity_index); });
    _entityMapPreview->setMoveEntityCallback([this](int x, int y) {
        const int entity_index = selectedEntityIndex();
        if (entity_index < 0 || static_cast<size_t>(entity_index) >= _layer.entities.size()) {
            return;
        }
        _entXSpin->setValue(x);
        _entYSpin->setValue(y);
    });
    _entityMapPreview->setAddEntityAtCallback([this](int x, int y) { addEntityAt(x, y); });
    entities_right_layout->addWidget(_entityMapPreview, 1);

    QLabel* const entity_map_hint = new QLabel(
        tr("Drag an entity to move • Right-click any tile to place • Double-click empty tile to add"),
        entities_right_pane);
    ApplyMutedLabelPalette(entity_map_hint);
    entity_map_hint->setWordWrap(true);
    entities_right_layout->addWidget(entity_map_hint);

    QGroupBox* const entity_props_group = new QGroupBox(tr("Entity Properties"), entities_right_pane);
    QFormLayout* const entity_form = new QFormLayout(entity_props_group);
    entity_form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    QHBoxLayout* const ent_type_row = new QHBoxLayout();
    _entTypeCombo = new QComboBox(entity_props_group);
    _entTypeCombo->setObjectName(QStringLiteral("entityTypeCombo"));
    _entTypeCombo->setIconSize(QSize(kBadgeIconWidthPx, kBadgeIconHeightPx));
    _entApplyDefaultsBtn = new QPushButton(tr("Apply Defaults"), entity_props_group);
    _entApplyDefaultsBtn->setAutoDefault(false);
    _entApplyDefaultsBtn->setToolTip(tr("Reset this entity's parameters to the selected Type's defaults"));
    ent_type_row->addWidget(_entTypeCombo, 1);
    ent_type_row->addWidget(_entApplyDefaultsBtn);
    entity_form->addRow(tr("Type:"), ent_type_row);

    QHBoxLayout* const ent_pos_row = new QHBoxLayout();
    _entXSpin = new QSpinBox(entity_props_group);
    _entXSpin->setRange(0, std::max(0, _mapSize.width() - 1));
    _entYSpin = new QSpinBox(entity_props_group);
    _entYSpin->setRange(0, std::max(0, _mapSize.height() - 1));
    _entRoomLabel = new QLabel(entity_props_group);
    ApplyMutedLabelPalette(_entRoomLabel);
    ent_pos_row->addWidget(new QLabel(tr("X:"), entity_props_group));
    ent_pos_row->addWidget(_entXSpin);
    ent_pos_row->addSpacing(8);
    ent_pos_row->addWidget(new QLabel(tr("Y:"), entity_props_group));
    ent_pos_row->addWidget(_entYSpin);
    ent_pos_row->addSpacing(8);
    ent_pos_row->addWidget(_entRoomLabel, 1);
    entity_form->addRow(tr("Position (tile):"), ent_pos_row);

    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        _entParamLabels[param_index] = new QLabel(tr("Param %1:").arg(param_index), entity_props_group);
        _entParamSpins[param_index] = new QSpinBox(entity_props_group);
        _entParamSpins[param_index]->setRange(0, 255);
        entity_form->addRow(_entParamLabels[param_index], _entParamSpins[param_index]);
    }
    entities_right_layout->addWidget(entity_props_group);

    entities_splitter->addWidget(entities_left_pane);
    entities_splitter->addWidget(entities_right_pane);
    entities_splitter->setStretchFactor(0, 4);
    entities_splitter->setStretchFactor(1, 6);
    entities_splitter->setSizes({ 290, 460 });
    entities_tab_layout->addWidget(entities_splitter, 1);
    _tabs->addTab(entities_tab, tr("Placed Entities"));

    // -------------------------------------------------------------------------
    // Tab 3: Trigger Zones (Active Map)
    // -------------------------------------------------------------------------
    QWidget* const zones_tab = new QWidget(_tabs);
    QVBoxLayout* const zones_tab_layout = new QVBoxLayout(zones_tab);
    QSplitter* const zones_splitter = new QSplitter(Qt::Horizontal, zones_tab);
    zones_splitter->setChildrenCollapsible(false);

    QWidget* const zones_left_pane = new QWidget(zones_splitter);
    QVBoxLayout* const zones_left_layout = new QVBoxLayout(zones_left_pane);
    zones_left_layout->setContentsMargins(0, 0, 4, 0);

    _zonesList = new QListWidget(zones_left_pane);
    _zonesList->setIconSize(QSize(kZoneIconWidthPx, kZoneIconHeightPx));
    _zonesList->setUniformItemSizes(true);
    _zonesList->setTextElideMode(Qt::ElideRight);
    _zonesList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    zones_left_layout->addWidget(_zonesList, 1);

    QHBoxLayout* const zone_buttons_layout = new QHBoxLayout();
    QPushButton* const add_zone_button = new QPushButton(tr("Add Zone"), zones_left_pane);
    _duplicateZoneBtn = new QPushButton(tr("Duplicate"), zones_left_pane);
    _removeZoneBtn = new QPushButton(tr("Remove"), zones_left_pane);
    add_zone_button->setAutoDefault(false);
    _duplicateZoneBtn->setAutoDefault(false);
    _removeZoneBtn->setAutoDefault(false);
    zone_buttons_layout->addWidget(add_zone_button);
    zone_buttons_layout->addWidget(_duplicateZoneBtn);
    zone_buttons_layout->addWidget(_removeZoneBtn);
    zones_left_layout->addLayout(zone_buttons_layout);

    QWidget* const zones_right_pane = new QWidget(zones_splitter);
    QVBoxLayout* const zones_right_layout = new QVBoxLayout(zones_right_pane);
    zones_right_layout->setContentsMargins(6, 0, 0, 0);
    zones_right_layout->setSpacing(8);

    _zoneMapPreview = new MapPreviewWidget(MapPreviewWidget::FocusMode::kZones, zones_right_pane);
    _zoneMapPreview->setObjectName(QStringLiteral("zoneMapPreview"));
    _zoneMapPreview->setMapContext(_mapSnapshot, _mapSize, _roomGrid);
    _zoneMapPreview->setSelectZoneCallback([this](int zone_index) { selectZoneByIndex(zone_index); });
    _zoneMapPreview->setResizeZoneCallback([this](const QRect& new_rect) { applyZoneRectToSelected(new_rect); });
    _zoneMapPreview->setAddZoneRectCallback([this](const QRect& new_rect) { addZoneWithRect(new_rect); });
    zones_right_layout->addWidget(_zoneMapPreview, 1);

    QLabel* const zone_map_hint = new QLabel(
        tr("Drag a zone to move • Drag corners or edges to resize • Right-click/drag to place or redraw"),
        zones_right_pane);
    ApplyMutedLabelPalette(zone_map_hint);
    zone_map_hint->setWordWrap(true);
    zones_right_layout->addWidget(zone_map_hint);

    QGroupBox* const zone_props_group = new QGroupBox(tr("Trigger Zone Properties"), zones_right_pane);
    QFormLayout* const zone_form = new QFormLayout(zone_props_group);
    zone_form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    _zoneNameEdit = new QLineEdit(zone_props_group);
    _zoneNameEdit->setMaxLength(vchar64::EntityType::kMaxNameLength);
    _zoneNameEdit->setPlaceholderText(tr("e.g. Boss Arena, Ambush, Exit"));
    _zoneTagSpin = new QSpinBox(zone_props_group);
    _zoneTagSpin->setRange(0, 255);
    _zoneTagHexLabel = new QLabel(zone_props_group);
    _zoneTagHexLabel->setFont(mono_font);
    QHBoxLayout* const zone_tag_row = new QHBoxLayout();
    zone_tag_row->addWidget(_zoneTagSpin);
    zone_tag_row->addWidget(_zoneTagHexLabel, 1);

    _zoneXSpin = new QSpinBox(zone_props_group);
    _zoneXSpin->setRange(0, std::max(0, _mapSize.width() - 1));
    _zoneYSpin = new QSpinBox(zone_props_group);
    _zoneYSpin->setRange(0, std::max(0, _mapSize.height() - 1));
    QHBoxLayout* const zone_origin_row = new QHBoxLayout();
    zone_origin_row->addWidget(new QLabel(tr("X:"), zone_props_group));
    zone_origin_row->addWidget(_zoneXSpin);
    zone_origin_row->addSpacing(8);
    zone_origin_row->addWidget(new QLabel(tr("Y:"), zone_props_group));
    zone_origin_row->addWidget(_zoneYSpin);
    zone_origin_row->addStretch(1);

    _zoneWSpin = new QSpinBox(zone_props_group);
    _zoneWSpin->setRange(1, std::max(1, _mapSize.width()));
    _zoneHSpin = new QSpinBox(zone_props_group);
    _zoneHSpin->setRange(1, std::max(1, _mapSize.height()));
    QHBoxLayout* const zone_size_row = new QHBoxLayout();
    zone_size_row->addWidget(new QLabel(tr("W:"), zone_props_group));
    zone_size_row->addWidget(_zoneWSpin);
    zone_size_row->addSpacing(8);
    zone_size_row->addWidget(new QLabel(tr("H:"), zone_props_group));
    zone_size_row->addWidget(_zoneHSpin);
    zone_size_row->addStretch(1);

    _zoneSummaryLabel = new QLabel(zone_props_group);
    ApplyMutedLabelPalette(_zoneSummaryLabel);

    zone_form->addRow(tr("Name:"), _zoneNameEdit);
    zone_form->addRow(tr("Tag (0..255):"), zone_tag_row);
    zone_form->addRow(tr("Origin (tile):"), zone_origin_row);
    zone_form->addRow(tr("Size (tiles):"), zone_size_row);
    zone_form->addRow(tr("Coverage:"), _zoneSummaryLabel);
    zones_right_layout->addWidget(zone_props_group);

    zones_splitter->addWidget(zones_left_pane);
    zones_splitter->addWidget(zones_right_pane);
    zones_splitter->setStretchFactor(0, 4);
    zones_splitter->setStretchFactor(1, 6);
    zones_splitter->setSizes({ 280, 470 });
    zones_tab_layout->addWidget(zones_splitter, 1);
    _tabs->addTab(zones_tab, tr("Trigger Zones"));

    root->addWidget(_tabs, 1);

    QDialogButtonBox* const buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    // Signal wiring: Tab 1 (Entity Types).
    connect(_typesList, &QListWidget::currentRowChanged, this, &EntityEditorDialog::onTypeSelectionChanged);
    connect(add_type_button, &QPushButton::clicked, this, &EntityEditorDialog::onAddType);
    connect(presets_button, &QPushButton::clicked, this, &EntityEditorDialog::onAddPresets);
    connect(_removeTypeBtn, &QPushButton::clicked, this, &EntityEditorDialog::onRemoveType);
    connect(_typeColorBtn, &QPushButton::clicked, this, &EntityEditorDialog::onPickTypeColor);
    connect(_typeIdSpin, &QSpinBox::valueChanged, this, &EntityEditorDialog::onTypeFieldEdited);
    connect(_typeNameEdit, &QLineEdit::textEdited, this, &EntityEditorDialog::onTypeNameTextEdited);
    connect(_typeNameEdit, &QLineEdit::editingFinished, this, &EntityEditorDialog::onTypeNameEditingFinished);
    connect(_typeParamCountSpin, &QSpinBox::valueChanged, this, &EntityEditorDialog::onTypeFieldEdited);
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        connect(_paramNameEdits[param_index], &QLineEdit::textEdited, this, &EntityEditorDialog::onTypeNameTextEdited);
        connect(_paramNameEdits[param_index], &QLineEdit::editingFinished, this, &EntityEditorDialog::onTypeNameEditingFinished);
        connect(_paramDefaultSpins[param_index], &QSpinBox::valueChanged, this, &EntityEditorDialog::onTypeFieldEdited);
    }

    // Signal wiring: Tab 2 (Placed Entities).
    connect(_entityFilterCombo, &QComboBox::currentIndexChanged, this, &EntityEditorDialog::onEntityFilterOrSortChanged);
    connect(_entitySortCombo, &QComboBox::currentIndexChanged, this, &EntityEditorDialog::onEntityFilterOrSortChanged);
    connect(_entitiesList, &QListWidget::currentRowChanged, this, &EntityEditorDialog::onEntitySelectionChanged);
    connect(add_entity_button, &QPushButton::clicked, this, &EntityEditorDialog::onAddEntity);
    connect(_duplicateEntityBtn, &QPushButton::clicked, this, &EntityEditorDialog::onDuplicateEntity);
    connect(_removeEntityBtn, &QPushButton::clicked, this, &EntityEditorDialog::onRemoveEntity);
    connect(_entTypeCombo, &QComboBox::currentIndexChanged, this, &EntityEditorDialog::onEntityTypeComboChanged);
    connect(_entApplyDefaultsBtn, &QPushButton::clicked, this, &EntityEditorDialog::onApplyEntityTypeDefaults);
    connect(_entXSpin, &QSpinBox::valueChanged, this, &EntityEditorDialog::onEntityFieldEdited);
    connect(_entYSpin, &QSpinBox::valueChanged, this, &EntityEditorDialog::onEntityFieldEdited);
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        connect(_entParamSpins[param_index], &QSpinBox::valueChanged, this, &EntityEditorDialog::onEntityFieldEdited);
    }

    // Signal wiring: Tab 3 (Trigger Zones).
    connect(_zonesList, &QListWidget::currentRowChanged, this, &EntityEditorDialog::onZoneSelectionChanged);
    connect(add_zone_button, &QPushButton::clicked, this, &EntityEditorDialog::onAddZone);
    connect(_duplicateZoneBtn, &QPushButton::clicked, this, &EntityEditorDialog::onDuplicateZone);
    connect(_removeZoneBtn, &QPushButton::clicked, this, &EntityEditorDialog::onRemoveZone);
    connect(_zoneNameEdit, &QLineEdit::textEdited, this, &EntityEditorDialog::onZoneNameTextEdited);
    connect(_zoneNameEdit, &QLineEdit::editingFinished, this, &EntityEditorDialog::onZoneNameEditingFinished);
    connect(_zoneXSpin, &QSpinBox::valueChanged, this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_zoneYSpin, &QSpinBox::valueChanged, this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_zoneWSpin, &QSpinBox::valueChanged, this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_zoneHSpin, &QSpinBox::valueChanged, this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_zoneTagSpin, &QSpinBox::valueChanged, this, &EntityEditorDialog::onZoneFieldEdited);
    connect(_tabs, &QTabWidget::currentChanged, this, &EntityEditorDialog::onTabChanged);

    refreshTypesList(0);
    refreshEntityFilterCombo();
    refreshEntityTypeCombo();
    refreshEntitiesList(0);
    refreshZonesList(0);
    updateTabTitles();
}

EntityEditorDialog::~EntityEditorDialog()
{
    _updatingUi = true;
    for (QObject* const child : findChildren<QObject*>()) {
        child->disconnect(this);
    }
    if (_entityMapPreview != nullptr) {
        _entityMapPreview->detach();
    }
    if (_zoneMapPreview != nullptr) {
        _zoneMapPreview->detach();
    }
}

void EntityEditorDialog::accept()
{
    for (vchar64::EntityType& entity_type : _types) {
        entity_type.name = vchar64::EntityType::sanitizeName(entity_type.name);
        for (QString& param_name : entity_type.paramNames) {
            param_name = vchar64::EntityType::sanitizeName(param_name);
        }
    }
    for (vchar64::MapTriggerZone& zone : _layer.zones) {
        zone.name = vchar64::EntityType::sanitizeName(zone.name);
    }
    QDialog::accept();
}

void EntityEditorDialog::onTypeSelectionChanged(int row)
{
    Q_UNUSED(row)
    if (_updatingUi) {
        return;
    }
    if (_typeIdWarningLabel != nullptr) {
        _typeIdWarningLabel->hide();
    }
    syncTypeEditors();
}

void EntityEditorDialog::onAddType()
{
    if (_types.size() >= static_cast<size_t>(vchar64::EntityType::kMaxTypes)) {
        return;
    }
    std::array<bool, 256> used { };
    for (const vchar64::EntityType& entity_type : _types) {
        used[entity_type.typeId] = true;
    }
    int available_id = -1;
    for (int candidate = 0; candidate < 256; ++candidate) {
        if (!used[static_cast<size_t>(candidate)]) {
            available_id = candidate;
            break;
        }
    }
    if (available_id < 0) {
        return;
    }
    const uint8_t next_id = static_cast<uint8_t>(available_id);
    vchar64::EntityType created;
    created.typeId = next_id;
    created.name = tr("Entity%1").arg(static_cast<int>(next_id));
    created.color = vchar64::EntityType::defaultColor(next_id);
    _types.push_back(created);
    refreshTypesList(static_cast<int>(_types.size()) - 1);
    updateTabTitles();
}

void EntityEditorDialog::onAddPresets()
{
    const std::vector<vchar64::EntityType> presets = vchar64::MakeDefaultEntityTypes();
    for (const vchar64::EntityType& preset : presets) {
        const bool exists = std::any_of(
            _types.begin(),
            _types.end(),
            [&preset](const vchar64::EntityType& entity_type) { return entity_type.typeId == preset.typeId; });
        if (!exists && _types.size() < static_cast<size_t>(vchar64::EntityType::kMaxTypes)) {
            _types.push_back(preset);
        }
    }
    refreshTypesList(0);
    updateTabTitles();
}

void EntityEditorDialog::onRemoveType()
{
    const int row = _typesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _types.size()) {
        return;
    }
    _types.erase(_types.begin() + static_cast<std::ptrdiff_t>(row));
    const int next_row = std::min(row, static_cast<int>(_types.size()) - 1);
    refreshTypesList(next_row);
    updateTabTitles();
}

void EntityEditorDialog::onPickTypeColor()
{
    const int row = _typesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _types.size()) {
        return;
    }
    const QColor initial_color = _types[static_cast<size_t>(row)].color;
    const QPointer<EntityEditorDialog> self(this);
    const QColor chosen_color = QColorDialog::getColor(initial_color, this, tr("Select Entity Badge Color"));
    if (self.isNull() || !chosen_color.isValid() || row < 0 || static_cast<size_t>(row) >= _types.size()) {
        return;
    }
    vchar64::EntityType& entity_type = _types[static_cast<size_t>(row)];
    entity_type.color = chosen_color;
    if (QListWidgetItem* const item = _typesList->item(row)) {
        item->setIcon(BuildEntityBadgeIcon(entity_type.color, entity_type.shortBadge()));
    }
    syncTypeEditors();
    updateMapPreviews();
}

void EntityEditorDialog::onTypeNameTextEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _typesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _types.size()) {
        return;
    }
    vchar64::EntityType& entity_type = _types[static_cast<size_t>(row)];
    entity_type.name = _typeNameEdit->text();
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        entity_type.paramNames[static_cast<size_t>(param_index)] = _paramNameEdits[param_index]->text();
    }
    if (QListWidgetItem* const item = _typesList->item(row)) {
        item->setText(formatTypeListItem(entity_type));
        item->setIcon(BuildEntityBadgeIcon(entity_type.color, entity_type.shortBadge()));
    }
    _badgePreview->setBadge(entity_type.color, entity_type.shortBadge(), true);
    const QString macro = entity_type.macroIdentifier();
    _typeMacroLabel->setText(QStringLiteral("%1 = %2").arg(macro, FormatHexByte(entity_type.typeId)));
    const int active_params = std::clamp(static_cast<int>(entity_type.paramCount), 0, vchar64::EntityType::kMaxParams);
    const bool wide_coords = (_mapSize.width() > 255 || _mapSize.height() > 255);
    const int bytes_per_entity = (wide_coords ? 5 : 3) + active_params;
    QStringList fields { QStringLiteral("x"), QStringLiteral("y"), macro };
    for (int param_index = 0; param_index < active_params; ++param_index) {
        const QString param_name = vchar64::EntityType::sanitizeName(entity_type.paramNames[static_cast<size_t>(param_index)]);
        fields.push_back(param_name.isEmpty() ? QStringLiteral("p%1").arg(param_index) : param_name);
    }
    _typeByteLayoutLabel->setText(
        tr("%1 bytes/entity: %2").arg(bytes_per_entity).arg(fields.join(QStringLiteral(", "))));
    updateMapPreviews();
}

void EntityEditorDialog::onTypeNameEditingFinished()
{
    if (_updatingUi) {
        return;
    }
    const int row = _typesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _types.size()) {
        return;
    }
    vchar64::EntityType& entity_type = _types[static_cast<size_t>(row)];
    entity_type.name = vchar64::EntityType::sanitizeName(_typeNameEdit->text());
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        entity_type.paramNames[static_cast<size_t>(param_index)]
            = vchar64::EntityType::sanitizeName(_paramNameEdits[param_index]->text());
    }
    if (QListWidgetItem* const item = _typesList->item(row)) {
        item->setText(formatTypeListItem(entity_type));
        item->setIcon(BuildEntityBadgeIcon(entity_type.color, entity_type.shortBadge()));
    }
    syncTypeEditors();
    updateMapPreviews();
}

void EntityEditorDialog::onTypeFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _typesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _types.size()) {
        return;
    }
    vchar64::EntityType& entity_type = _types[static_cast<size_t>(row)];
    const uint8_t requested_id = static_cast<uint8_t>(_typeIdSpin->value());
    bool duplicate_id = false;
    for (size_t type_index = 0U; type_index < _types.size(); ++type_index) {
        if (static_cast<int>(type_index) != row && _types[type_index].typeId == requested_id) {
            duplicate_id = true;
            break;
        }
    }
    if (duplicate_id) {
        _updatingUi = true;
        _typeIdSpin->setValue(static_cast<int>(entity_type.typeId));
        _updatingUi = false;
        _typeIdWarningLabel->setText(tr("ID %1 is already in use").arg(FormatHexByte(requested_id)));
        _typeIdWarningLabel->show();
    } else {
        entity_type.typeId = requested_id;
        _typeIdWarningLabel->hide();
    }
    entity_type.name = vchar64::EntityType::sanitizeName(_typeNameEdit->text());
    entity_type.paramCount = static_cast<uint8_t>(_typeParamCountSpin->value());
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        entity_type.paramNames[static_cast<size_t>(param_index)] = vchar64::EntityType::sanitizeName(_paramNameEdits[param_index]->text());
        entity_type.defaultParams[static_cast<size_t>(param_index)] = static_cast<uint8_t>(_paramDefaultSpins[param_index]->value());
    }
    if (QListWidgetItem* const item = _typesList->item(row)) {
        item->setText(formatTypeListItem(entity_type));
        item->setIcon(BuildEntityBadgeIcon(entity_type.color, entity_type.shortBadge()));
    }
    syncTypeEditors();
    updateMapPreviews();
}

void EntityEditorDialog::onEntityFilterOrSortChanged()
{
    if (_updatingUi) {
        return;
    }
    refreshEntitiesList(selectedEntityIndex());
}

void EntityEditorDialog::onEntitySelectionChanged(int row)
{
    Q_UNUSED(row)
    if (_updatingUi) {
        return;
    }
    syncEntityEditors();
}

void EntityEditorDialog::onAddEntity()
{
    addEntityAt(std::max(0, _mapSize.width() / 2), std::max(0, _mapSize.height() / 2));
}

void EntityEditorDialog::onDuplicateEntity()
{
    const int entity_index = selectedEntityIndex();
    if (entity_index < 0
        || static_cast<size_t>(entity_index) >= _layer.entities.size()
        || _layer.entities.size() >= vchar64::MapEntityLayer::kMaxEntitiesPerMap) {
        return;
    }
    vchar64::MapEntity copy = _layer.entities[static_cast<size_t>(entity_index)];
    if (static_cast<int>(copy.x) + 1 < _mapSize.width()) {
        copy.x = static_cast<uint16_t>(copy.x + 1U);
    } else if (static_cast<int>(copy.y) + 1 < _mapSize.height()) {
        copy.y = static_cast<uint16_t>(copy.y + 1U);
    }
    _layer.entities.push_back(copy);
    const int new_index = static_cast<int>(_layer.entities.size()) - 1;
    refreshEntityFilterCombo();
    refreshEntitiesList(new_index);
    updateTabTitles();
}

void EntityEditorDialog::onRemoveEntity()
{
    const int entity_index = selectedEntityIndex();
    if (entity_index < 0 || static_cast<size_t>(entity_index) >= _layer.entities.size()) {
        return;
    }
    _layer.entities.erase(_layer.entities.begin() + static_cast<std::ptrdiff_t>(entity_index));
    const int next_entity_index = std::min(entity_index, static_cast<int>(_layer.entities.size()) - 1);
    refreshEntityFilterCombo();
    refreshEntitiesList(next_entity_index);
    updateTabTitles();
}

void EntityEditorDialog::onEntityTypeComboChanged(int combo_index)
{
    if (_updatingUi || combo_index < 0) {
        return;
    }
    const int entity_index = selectedEntityIndex();
    if (entity_index < 0 || static_cast<size_t>(entity_index) >= _layer.entities.size()) {
        return;
    }
    const int type_id = _entTypeCombo->itemData(combo_index).toInt();
    if (type_id < 0 || type_id > 255) {
        return;
    }
    _layer.entities[static_cast<size_t>(entity_index)].typeId = static_cast<uint8_t>(type_id);
    PruneSyntheticEntityTypeItems(_entTypeCombo);
    refreshEntityFilterCombo();
    refreshEntitiesList(entity_index);
}

void EntityEditorDialog::onApplyEntityTypeDefaults()
{
    const int entity_index = selectedEntityIndex();
    if (entity_index < 0 || static_cast<size_t>(entity_index) >= _layer.entities.size()) {
        return;
    }
    vchar64::MapEntity& entity = _layer.entities[static_cast<size_t>(entity_index)];
    const vchar64::EntityType* const entity_type = findTypeById(entity.typeId);
    if (entity_type == nullptr) {
        return;
    }
    entity.params = entity_type->defaultParams;
    if (QListWidgetItem* const item = _entitiesList->currentItem()) {
        item->setText(formatEntityListItem(entity));
    }
    syncEntityEditors();
}

void EntityEditorDialog::onEntityFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int entity_index = selectedEntityIndex();
    if (entity_index < 0 || static_cast<size_t>(entity_index) >= _layer.entities.size()) {
        return;
    }
    vchar64::MapEntity& entity = _layer.entities[static_cast<size_t>(entity_index)];
    entity.x = static_cast<uint16_t>(_entXSpin->value());
    entity.y = static_cast<uint16_t>(_entYSpin->value());
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        entity.params[static_cast<size_t>(param_index)] = static_cast<uint8_t>(_entParamSpins[param_index]->value());
    }
    if (QListWidgetItem* const item = _entitiesList->currentItem()) {
        item->setText(formatEntityListItem(entity));
    }
    syncEntityEditors();
}

void EntityEditorDialog::onZoneSelectionChanged(int row)
{
    Q_UNUSED(row)
    if (_updatingUi) {
        return;
    }
    syncZoneEditors();
}

void EntityEditorDialog::onAddZone()
{
    const int x = std::min(1, std::max(0, _mapSize.width() - 1));
    const int y = std::min(1, std::max(0, _mapSize.height() - 1));
    const int w = std::min(4, std::max(1, _mapSize.width() - x));
    const int h = std::min(3, std::max(1, _mapSize.height() - y));
    addZoneWithRect(QRect(x, y, w, h));
}

void EntityEditorDialog::onDuplicateZone()
{
    const int row = _zonesList->currentRow();
    if (row < 0
        || static_cast<size_t>(row) >= _layer.zones.size()
        || _layer.zones.size() >= vchar64::MapEntityLayer::kMaxZonesPerMap) {
        return;
    }
    vchar64::MapTriggerZone copy = _layer.zones[static_cast<size_t>(row)];
    if (static_cast<int>(copy.x) + static_cast<int>(copy.width) < _mapSize.width()) {
        copy.x = static_cast<uint16_t>(copy.x + 1U);
    } else if (static_cast<int>(copy.y) + static_cast<int>(copy.height) < _mapSize.height()) {
        copy.y = static_cast<uint16_t>(copy.y + 1U);
    }
    if (copy.tag < 255U) {
        copy.tag = static_cast<uint8_t>(copy.tag + 1U);
    }
    _layer.zones.push_back(copy);
    refreshZonesList(static_cast<int>(_layer.zones.size()) - 1);
    updateTabTitles();
}

void EntityEditorDialog::onRemoveZone()
{
    const int row = _zonesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _layer.zones.size()) {
        return;
    }
    _layer.zones.erase(_layer.zones.begin() + static_cast<std::ptrdiff_t>(row));
    const int next_row = std::min(row, static_cast<int>(_layer.zones.size()) - 1);
    refreshZonesList(next_row);
    updateTabTitles();
}

void EntityEditorDialog::onZoneNameTextEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _zonesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _layer.zones.size()) {
        return;
    }
    vchar64::MapTriggerZone& zone = _layer.zones[static_cast<size_t>(row)];
    zone.name = _zoneNameEdit->text();
    if (QListWidgetItem* const item = _zonesList->item(row)) {
        item->setText(formatZoneListItem(zone));
    }
    updateMapPreviews();
}

void EntityEditorDialog::onZoneNameEditingFinished()
{
    if (_updatingUi) {
        return;
    }
    const int row = _zonesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _layer.zones.size()) {
        return;
    }
    vchar64::MapTriggerZone& zone = _layer.zones[static_cast<size_t>(row)];
    zone.name = vchar64::EntityType::sanitizeName(_zoneNameEdit->text());
    if (QListWidgetItem* const item = _zonesList->item(row)) {
        item->setText(formatZoneListItem(zone));
    }
    syncZoneEditors();
}

void EntityEditorDialog::onZoneFieldEdited()
{
    if (_updatingUi) {
        return;
    }
    const int row = _zonesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _layer.zones.size()) {
        return;
    }
    vchar64::MapTriggerZone& zone = _layer.zones[static_cast<size_t>(row)];
    zone.name = vchar64::EntityType::sanitizeName(_zoneNameEdit->text());
    zone.x = static_cast<uint16_t>(_zoneXSpin->value());
    zone.y = static_cast<uint16_t>(_zoneYSpin->value());

    const int max_width = std::max(1, _mapSize.width() - static_cast<int>(zone.x));
    const int max_height = std::max(1, _mapSize.height() - static_cast<int>(zone.y));
    zone.width = static_cast<uint16_t>(std::clamp(_zoneWSpin->value(), 1, max_width));
    zone.height = static_cast<uint16_t>(std::clamp(_zoneHSpin->value(), 1, max_height));
    zone.tag = static_cast<uint8_t>(_zoneTagSpin->value());

    if (QListWidgetItem* const item = _zonesList->item(row)) {
        item->setText(formatZoneListItem(zone));
        item->setIcon(BuildZoneTagIcon(zone.tag));
    }
    syncZoneEditors();
}

void EntityEditorDialog::onTabChanged(int index)
{
    if (index == 0) {
        refreshTypesList(_typesList->currentRow());
    } else if (index == 1) {
        const int previous_entity = selectedEntityIndex();
        refreshEntityFilterCombo();
        refreshEntityTypeCombo();
        refreshEntitiesList(previous_entity);
    } else if (index == 2) {
        refreshZonesList(_zonesList->currentRow());
    }
}

const vchar64::EntityType* EntityEditorDialog::findTypeById(uint8_t type_id) const noexcept
{
    for (const vchar64::EntityType& entity_type : _types) {
        if (entity_type.typeId == type_id) {
            return &entity_type;
        }
    }
    return nullptr;
}

int EntityEditorDialog::countEntitiesOfType(uint8_t type_id) const noexcept
{
    int count = 0;
    for (const vchar64::MapEntity& entity : _layer.entities) {
        if (entity.typeId == type_id) {
            ++count;
        }
    }
    return count;
}

int EntityEditorDialog::countEntitiesInZone(const vchar64::MapTriggerZone& zone) const noexcept
{
    const QRect bounds = zone.rect();
    int count = 0;
    for (const vchar64::MapEntity& entity : _layer.entities) {
        if (bounds.contains(static_cast<int>(entity.x), static_cast<int>(entity.y))) {
            ++count;
        }
    }
    return count;
}

int EntityEditorDialog::selectedEntityIndex() const noexcept
{
    const QListWidgetItem* const item = _entitiesList->currentItem();
    if (item == nullptr) {
        return -1;
    }
    const QVariant item_data = item->data(Qt::UserRole);
    return item_data.isValid() ? item_data.toInt() : -1;
}

QString EntityEditorDialog::formatTypeListItem(const vchar64::EntityType& entity_type) const
{
    const QString display_name = entity_type.name.isEmpty() ? tr("<unnamed>") : entity_type.name;
    const int placed = countEntitiesOfType(entity_type.typeId);
    const QString usage = (placed > 0)
        ? tr(" · %1 placed").arg(placed)
        : QString();
    return QStringLiteral("%1  %2%3")
        .arg(FormatHexByte(entity_type.typeId), display_name, usage);
}

QString EntityEditorDialog::formatEntityListItem(const vchar64::MapEntity& entity) const
{
    const vchar64::EntityType* const entity_type = findTypeById(entity.typeId);
    const QString name_part = (entity_type != nullptr && !entity_type->name.isEmpty())
        ? entity_type->name
        : tr("Type %1").arg(FormatHexByte(entity.typeId));

    const QString room = formatRoomLabel(static_cast<int>(entity.x), static_cast<int>(entity.y));
    const QString room_suffix = room.isEmpty() ? QString() : QStringLiteral(" [%1]").arg(room);

    QStringList param_tokens;
    const int active_params = (entity_type != nullptr)
        ? std::clamp(static_cast<int>(entity_type->paramCount), 0, vchar64::EntityType::kMaxParams)
        : 0;
    for (int param_index = 0; param_index < active_params; ++param_index) {
        const QString& param_name = entity_type->paramNames[static_cast<size_t>(param_index)];
        const QString label = param_name.isEmpty() ? QStringLiteral("p%1").arg(param_index) : param_name;
        param_tokens.push_back(QStringLiteral("%1=%2").arg(label).arg(static_cast<int>(entity.params[static_cast<size_t>(param_index)])));
    }
    const QString params_suffix = param_tokens.isEmpty()
        ? QString()
        : QStringLiteral("  (%1)").arg(param_tokens.join(QStringLiteral(", ")));

    return QStringLiteral("(%1,%2)%3  %4%5")
        .arg(entity.x)
        .arg(entity.y)
        .arg(room_suffix, name_part, params_suffix);
}

QString EntityEditorDialog::formatZoneListItem(const vchar64::MapTriggerZone& zone) const
{
    const QString title = zone.name.isEmpty() ? tr("<unnamed>") : zone.name;
    const int inside = countEntitiesInZone(zone);
    const QString inside_text = (inside == 1)
        ? tr(" · 1 entity")
        : tr(" · %1 entities").arg(inside);
    return QStringLiteral("%1  (%2,%3  %4x%5)%6")
        .arg(title)
        .arg(zone.x)
        .arg(zone.y)
        .arg(zone.width)
        .arg(zone.height)
        .arg(inside_text);
}

QString EntityEditorDialog::formatRoomLabel(int x, int y) const
{
    const std::optional<int> room = ComputeRoomIndex(x, y, _mapSize, _roomGrid);
    if (!room.has_value()) {
        return QString();
    }
    return QStringLiteral("R%1").arg(*room);
}

void EntityEditorDialog::updateTabTitles()
{
    _tabs->setTabText(0, tr("Entity Types (%1)").arg(_types.size()));
    _tabs->setTabText(1, tr("Placed Entities (%1)").arg(_layer.entities.size()));
    _tabs->setTabText(2, tr("Trigger Zones (%1)").arg(_layer.zones.size()));
}

void EntityEditorDialog::refreshTypesList(int select_row)
{
    _updatingUi = true;
    _typesList->clear();
    for (const vchar64::EntityType& entity_type : _types) {
        QListWidgetItem* const item = new QListWidgetItem(
            BuildEntityBadgeIcon(entity_type.color, entity_type.shortBadge()),
            formatTypeListItem(entity_type));
        _typesList->addItem(item);
    }
    _updatingUi = false;
    if (!_types.empty()) {
        const int clamped = std::clamp(select_row, 0, static_cast<int>(_types.size()) - 1);
        _typesList->setCurrentRow(clamped);
    } else {
        syncTypeEditors();
    }
}

void EntityEditorDialog::refreshEntityFilterCombo()
{
    const int previous_filter = _entityFilterCombo->currentIndex() >= 0
        ? _entityFilterCombo->currentData().toInt()
        : kFilterAllTypes;

    _updatingUi = true;
    _entityFilterCombo->clear();
    _entityFilterCombo->addItem(tr("All Types (%1)").arg(_layer.entities.size()), kFilterAllTypes);
    int restore_index = 0;
    for (const vchar64::EntityType& entity_type : _types) {
        const int count = countEntitiesOfType(entity_type.typeId);
        const QString name = entity_type.name.isEmpty() ? tr("<unnamed>") : entity_type.name;
        _entityFilterCombo->addItem(
            BuildEntityBadgeIcon(entity_type.color, entity_type.shortBadge()),
            QStringLiteral("%1 (%2)").arg(name).arg(count),
            static_cast<int>(entity_type.typeId));
        if (static_cast<int>(entity_type.typeId) == previous_filter) {
            restore_index = _entityFilterCombo->count() - 1;
        }
    }
    _entityFilterCombo->setCurrentIndex(restore_index);
    _updatingUi = false;
}

void EntityEditorDialog::refreshEntityTypeCombo()
{
    _updatingUi = true;
    _entTypeCombo->clear();
    for (const vchar64::EntityType& entity_type : _types) {
        const QString name = entity_type.name.isEmpty() ? tr("<unnamed>") : entity_type.name;
        _entTypeCombo->addItem(
            BuildEntityBadgeIcon(entity_type.color, entity_type.shortBadge()),
            QStringLiteral("%1  %2").arg(FormatHexByte(entity_type.typeId), name),
            static_cast<int>(entity_type.typeId));
    }
    _updatingUi = false;
}

void EntityEditorDialog::refreshEntitiesList(int select_entity_index)
{
    const int filter_id = _entityFilterCombo->currentIndex() >= 0
        ? _entityFilterCombo->currentData().toInt()
        : kFilterAllTypes;
    const EntityListSortMode sort_mode = static_cast<EntityListSortMode>(
        _entitySortCombo->currentData().toInt());

    std::vector<int> visible_indices;
    visible_indices.reserve(_layer.entities.size());
    for (size_t entity_index = 0U; entity_index < _layer.entities.size(); ++entity_index) {
        if (filter_id == kFilterAllTypes || static_cast<int>(_layer.entities[entity_index].typeId) == filter_id) {
            visible_indices.push_back(static_cast<int>(entity_index));
        }
    }

    if (sort_mode == EntityListSortMode::kByX) {
        std::stable_sort(visible_indices.begin(), visible_indices.end(), [this](int a, int b) {
            const vchar64::MapEntity& lhs_entity = _layer.entities[static_cast<size_t>(a)];
            const vchar64::MapEntity& rhs_entity = _layer.entities[static_cast<size_t>(b)];
            return (lhs_entity.x != rhs_entity.x) ? (lhs_entity.x < rhs_entity.x) : (lhs_entity.y < rhs_entity.y);
        });
    } else if (sort_mode == EntityListSortMode::kByY) {
        std::stable_sort(visible_indices.begin(), visible_indices.end(), [this](int a, int b) {
            const vchar64::MapEntity& lhs_entity = _layer.entities[static_cast<size_t>(a)];
            const vchar64::MapEntity& rhs_entity = _layer.entities[static_cast<size_t>(b)];
            return (lhs_entity.y != rhs_entity.y) ? (lhs_entity.y < rhs_entity.y) : (lhs_entity.x < rhs_entity.x);
        });
    } else if (sort_mode == EntityListSortMode::kByRoom) {
        std::stable_sort(visible_indices.begin(), visible_indices.end(), [this](int a, int b) {
            const vchar64::MapEntity& lhs_entity = _layer.entities[static_cast<size_t>(a)];
            const vchar64::MapEntity& rhs_entity = _layer.entities[static_cast<size_t>(b)];
            const int lhs_room = ComputeRoomIndex(static_cast<int>(lhs_entity.x), static_cast<int>(lhs_entity.y), _mapSize, _roomGrid).value_or(0);
            const int rhs_room = ComputeRoomIndex(static_cast<int>(rhs_entity.x), static_cast<int>(rhs_entity.y), _mapSize, _roomGrid).value_or(0);
            if (lhs_room != rhs_room) {
                return lhs_room < rhs_room;
            }
            return (lhs_entity.x != rhs_entity.x) ? (lhs_entity.x < rhs_entity.x) : (lhs_entity.y < rhs_entity.y);
        });
    }

    std::array<const vchar64::EntityType*, 256> type_lookup { };
    for (const vchar64::EntityType& entity_type : _types) {
        const size_t slot = static_cast<size_t>(entity_type.typeId);
        if (type_lookup[slot] == nullptr) {
            type_lookup[slot] = &entity_type;
        }
    }
    std::array<QIcon, 256> icon_cache { };

    _updatingUi = true;
    _entitiesList->clear();
    int row_to_select = visible_indices.empty() ? -1 : 0;
    for (int list_row = 0; list_row < static_cast<int>(visible_indices.size()); ++list_row) {
        const int entity_index = visible_indices[static_cast<size_t>(list_row)];
        const vchar64::MapEntity& entity = _layer.entities[static_cast<size_t>(entity_index)];
        const size_t type_slot = static_cast<size_t>(entity.typeId);
        if (icon_cache[type_slot].isNull()) {
            const vchar64::EntityType* const entity_type = type_lookup[type_slot];
            const QColor badge_color = (entity_type != nullptr)
                ? entity_type->color
                : vchar64::EntityType::defaultColor(entity.typeId);
            const QString badge_text = (entity_type != nullptr)
                ? entity_type->shortBadge()
                : QStringLiteral("%1").arg(static_cast<int>(entity.typeId), 2, 16, QLatin1Char('0')).toUpper();
            icon_cache[type_slot] = BuildEntityBadgeIcon(badge_color, badge_text);
        }

        QListWidgetItem* const item = new QListWidgetItem(
            icon_cache[type_slot],
            formatEntityListItem(entity));
        item->setData(Qt::UserRole, entity_index);
        _entitiesList->addItem(item);
        if (entity_index == select_entity_index) {
            row_to_select = list_row;
        }
    }
    _updatingUi = false;

    if (row_to_select >= 0) {
        _entitiesList->setCurrentRow(row_to_select);
    } else {
        syncEntityEditors();
    }
}

void EntityEditorDialog::refreshZonesList(int select_row)
{
    _updatingUi = true;
    _zonesList->clear();
    for (const vchar64::MapTriggerZone& zone : _layer.zones) {
        QListWidgetItem* const item = new QListWidgetItem(
            BuildZoneTagIcon(zone.tag),
            formatZoneListItem(zone));
        _zonesList->addItem(item);
    }
    _updatingUi = false;
    if (!_layer.zones.empty()) {
        const int clamped = std::clamp(select_row, 0, static_cast<int>(_layer.zones.size()) - 1);
        _zonesList->setCurrentRow(clamped);
    } else {
        syncZoneEditors();
    }
}

void EntityEditorDialog::syncTypeEditors()
{
    _updatingUi = true;
    const int row = _typesList->currentRow();
    const bool is_valid = (row >= 0 && static_cast<size_t>(row) < _types.size());
    _removeTypeBtn->setEnabled(is_valid);
    _typeIdSpin->setEnabled(is_valid);
    _typeNameEdit->setEnabled(is_valid);
    _typeColorBtn->setEnabled(is_valid);
    _typeParamCountSpin->setEnabled(is_valid);

    if (is_valid) {
        const vchar64::EntityType& entity_type = _types[static_cast<size_t>(row)];
        const int active_params = std::clamp(
            static_cast<int>(entity_type.paramCount),
            0,
            vchar64::EntityType::kMaxParams);

        _typeIdSpin->setValue(static_cast<int>(entity_type.typeId));
        _typeIdHexLabel->setText(QStringLiteral("(%1)").arg(FormatHexByte(entity_type.typeId)));
        if (_typeNameEdit->text() != entity_type.name) {
            const int cursor_pos = _typeNameEdit->cursorPosition();
            _typeNameEdit->setText(entity_type.name);
            _typeNameEdit->setCursorPosition(std::min(cursor_pos, static_cast<int>(entity_type.name.size())));
        }
        _typeColorBtn->setIcon(BuildColorSwatchIcon(entity_type.color));
        _typeParamCountSpin->setValue(active_params);
        _badgePreview->setBadge(entity_type.color, entity_type.shortBadge(), true);

        const QString macro = entity_type.macroIdentifier();
        _typeMacroLabel->setText(QStringLiteral("%1 = %2").arg(macro, FormatHexByte(entity_type.typeId)));

        const bool wide_coords = (_mapSize.width() > 255 || _mapSize.height() > 255);
        const int bytes_per_entity = (wide_coords ? 5 : 3) + active_params;
        QStringList fields { QStringLiteral("x"), QStringLiteral("y"), macro };
        for (int param_index = 0; param_index < active_params; ++param_index) {
            const QString& param_name = entity_type.paramNames[static_cast<size_t>(param_index)];
            fields.push_back(param_name.isEmpty() ? QStringLiteral("p%1").arg(param_index) : param_name);
        }
        _typeByteLayoutLabel->setText(
            tr("%1 bytes/entity: %2").arg(bytes_per_entity).arg(fields.join(QStringLiteral(", "))));

        for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
            const bool param_active = (param_index < active_params);
            _paramRowLabels[param_index]->setEnabled(param_active);
            _paramDefaultLabels[param_index]->setEnabled(param_active);
            _paramNameEdits[param_index]->setEnabled(param_active);
            _paramDefaultSpins[param_index]->setEnabled(param_active);
            const QString& param_name = entity_type.paramNames[static_cast<size_t>(param_index)];
            if (_paramNameEdits[param_index]->text() != param_name) {
                const int cursor_pos = _paramNameEdits[param_index]->cursorPosition();
                _paramNameEdits[param_index]->setText(param_name);
                _paramNameEdits[param_index]->setCursorPosition(std::min(cursor_pos, static_cast<int>(param_name.size())));
            }
            _paramDefaultSpins[param_index]->setValue(static_cast<int>(entity_type.defaultParams[static_cast<size_t>(param_index)]));
        }
    } else {
        _typeIdHexLabel->clear();
        _typeIdWarningLabel->hide();
        _typeColorBtn->setIcon(QIcon());
        _badgePreview->setBadge(QColor(), QString(), false);
        _typeMacroLabel->setText(tr("No Entity Type Selected"));
        _typeByteLayoutLabel->setText(tr("Click Add or Presets to create reusable 8-bit entity archetypes."));
        for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
            _paramRowLabels[param_index]->setEnabled(false);
            _paramDefaultLabels[param_index]->setEnabled(false);
            _paramNameEdits[param_index]->setEnabled(false);
            _paramDefaultSpins[param_index]->setEnabled(false);
        }
    }
    _updatingUi = false;
}

void EntityEditorDialog::syncEntityEditors()
{
    _updatingUi = true;
    PruneSyntheticEntityTypeItems(_entTypeCombo);
    const int entity_index = selectedEntityIndex();
    const bool is_valid = (entity_index >= 0 && static_cast<size_t>(entity_index) < _layer.entities.size());
    _duplicateEntityBtn->setEnabled(is_valid);
    _removeEntityBtn->setEnabled(is_valid);
    _entTypeCombo->setEnabled(is_valid);
    _entXSpin->setEnabled(is_valid);
    _entYSpin->setEnabled(is_valid);

    const vchar64::EntityType* const entity_type = is_valid
        ? findTypeById(_layer.entities[static_cast<size_t>(entity_index)].typeId)
        : nullptr;
    _entApplyDefaultsBtn->setEnabled(is_valid && entity_type != nullptr);

    const int active_params = (entity_type != nullptr)
        ? std::clamp(static_cast<int>(entity_type->paramCount), 0, vchar64::EntityType::kMaxParams)
        : vchar64::EntityType::kMaxParams;
    for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
        const bool param_active = is_valid && (param_index < active_params);
        _entParamSpins[param_index]->setEnabled(param_active);
        if (_entParamLabels[param_index] != nullptr) {
            _entParamLabels[param_index]->setEnabled(param_active);
            if (entity_type != nullptr && !entity_type->paramNames[static_cast<size_t>(param_index)].isEmpty()) {
                _entParamLabels[param_index]->setText(
                    param_active
                        ? tr("%1 (p%2):").arg(entity_type->paramNames[static_cast<size_t>(param_index)]).arg(param_index)
                        : tr("%1 (unused):").arg(entity_type->paramNames[static_cast<size_t>(param_index)]));
            } else {
                _entParamLabels[param_index]->setText(
                    param_active ? tr("Param %1:").arg(param_index) : tr("Param %1 (unused):").arg(param_index));
            }
        }
    }

    if (is_valid) {
        const vchar64::MapEntity& entity = _layer.entities[static_cast<size_t>(entity_index)];
        int combo_row = _entTypeCombo->findData(static_cast<int>(entity.typeId));
        if (combo_row < 0) {
            const QString hex = FormatHexByte(entity.typeId);
            _entTypeCombo->addItem(
                BuildEntityBadgeIcon(vchar64::EntityType::defaultColor(entity.typeId), hex.mid(1)),
                tr("%1  (Undefined Type)").arg(hex),
                static_cast<int>(entity.typeId));
            combo_row = _entTypeCombo->count() - 1;
            _entTypeCombo->setItemData(combo_row, true, kSyntheticTypeRole);
        }
        _entTypeCombo->setCurrentIndex(combo_row);
        _entXSpin->setValue(static_cast<int>(entity.x));
        _entYSpin->setValue(static_cast<int>(entity.y));
        const QString room = formatRoomLabel(static_cast<int>(entity.x), static_cast<int>(entity.y));
        _entRoomLabel->setText(room.isEmpty() ? QString() : tr("Room: %1").arg(room));
        for (int param_index = 0; param_index < vchar64::EntityType::kMaxParams; ++param_index) {
            _entParamSpins[param_index]->setValue(static_cast<int>(entity.params[static_cast<size_t>(param_index)]));
        }
    } else {
        _entRoomLabel->clear();
    }
    _updatingUi = false;
    updateMapPreviews();
}

void EntityEditorDialog::syncZoneEditors()
{
    _updatingUi = true;
    const int row = _zonesList->currentRow();
    const bool is_valid = (row >= 0 && static_cast<size_t>(row) < _layer.zones.size());
    _duplicateZoneBtn->setEnabled(is_valid);
    _removeZoneBtn->setEnabled(is_valid);
    _zoneNameEdit->setEnabled(is_valid);
    _zoneXSpin->setEnabled(is_valid);
    _zoneYSpin->setEnabled(is_valid);
    _zoneWSpin->setEnabled(is_valid);
    _zoneHSpin->setEnabled(is_valid);
    _zoneTagSpin->setEnabled(is_valid);

    if (is_valid) {
        const vchar64::MapTriggerZone& zone = _layer.zones[static_cast<size_t>(row)];
        const int max_width = std::max(1, _mapSize.width() - static_cast<int>(zone.x));
        const int max_height = std::max(1, _mapSize.height() - static_cast<int>(zone.y));
        _zoneWSpin->setRange(1, max_width);
        _zoneHSpin->setRange(1, max_height);

        if (_zoneNameEdit->text() != zone.name) {
            const int cursor_pos = _zoneNameEdit->cursorPosition();
            _zoneNameEdit->setText(zone.name);
            _zoneNameEdit->setCursorPosition(std::min(cursor_pos, static_cast<int>(zone.name.size())));
        }
        _zoneXSpin->setValue(static_cast<int>(zone.x));
        _zoneYSpin->setValue(static_cast<int>(zone.y));
        _zoneWSpin->setValue(std::clamp(static_cast<int>(zone.width), 1, max_width));
        _zoneHSpin->setValue(std::clamp(static_cast<int>(zone.height), 1, max_height));
        _zoneTagSpin->setValue(static_cast<int>(zone.tag));
        _zoneTagHexLabel->setText(QStringLiteral("(%1)").arg(FormatHexByte(zone.tag)));

        const int area = static_cast<int>(zone.width) * static_cast<int>(zone.height);
        const int inside = countEntitiesInZone(zone);
        _zoneSummaryLabel->setText(
            tr("%1 tiles (%2x%3) · %4 placed inside")
                .arg(area)
                .arg(zone.width)
                .arg(zone.height)
                .arg(inside == 1 ? tr("1 entity") : tr("%1 entities").arg(inside)));
    } else {
        _zoneTagHexLabel->clear();
        _zoneSummaryLabel->setText(tr("Click Add Zone or Shift+Drag in Entity Mode on the Map canvas."));
    }
    _updatingUi = false;
    updateMapPreviews();
}

void EntityEditorDialog::updateMapPreviews()
{
    const int entity_index = selectedEntityIndex();
    const int zone_index = _zonesList->currentRow();
    if (_entityMapPreview != nullptr) {
        _entityMapPreview->setOverlayData(&_types, &_layer, entity_index, zone_index);
    }
    if (_zoneMapPreview != nullptr) {
        _zoneMapPreview->setOverlayData(&_types, &_layer, entity_index, zone_index);
    }
}

void EntityEditorDialog::selectEntityByIndex(int entity_index)
{
    for (int row = 0; row < _entitiesList->count(); ++row) {
        if (_entitiesList->item(row)->data(Qt::UserRole).toInt() == entity_index) {
            _entitiesList->setCurrentRow(row);
            return;
        }
    }
    // Entity was hidden by an active type filter: clear filter so it becomes selectable.
    if (_entityFilterCombo->currentIndex() != 0) {
        _entityFilterCombo->setCurrentIndex(0);
        for (int row = 0; row < _entitiesList->count(); ++row) {
            if (_entitiesList->item(row)->data(Qt::UserRole).toInt() == entity_index) {
                _entitiesList->setCurrentRow(row);
                return;
            }
        }
    }
}

void EntityEditorDialog::selectZoneByIndex(int zone_index)
{
    if (zone_index >= 0 && zone_index < _zonesList->count()) {
        _zonesList->setCurrentRow(zone_index);
    }
}

void EntityEditorDialog::addEntityAt(int x, int y)
{
    if (_layer.entities.size() >= vchar64::MapEntityLayer::kMaxEntitiesPerMap) {
        return;
    }
    vchar64::MapEntity created;
    const int filter_id = _entityFilterCombo->currentData().toInt();
    if (filter_id >= 0 && filter_id <= 255) {
        created.typeId = static_cast<uint8_t>(filter_id);
    } else if (!_types.empty()) {
        created.typeId = _types.front().typeId;
    }
    if (const vchar64::EntityType* const entity_type = findTypeById(created.typeId)) {
        created.params = entity_type->defaultParams;
    }
    created.x = static_cast<uint16_t>(std::clamp(x, 0, std::max(0, _mapSize.width() - 1)));
    created.y = static_cast<uint16_t>(std::clamp(y, 0, std::max(0, _mapSize.height() - 1)));

    _layer.entities.push_back(created);
    const int new_index = static_cast<int>(_layer.entities.size()) - 1;
    refreshEntityFilterCombo();
    refreshEntitiesList(new_index);
    updateTabTitles();
}

void EntityEditorDialog::addZoneWithRect(const QRect& zone_rect)
{
    if (_layer.zones.size() >= vchar64::MapEntityLayer::kMaxZonesPerMap) {
        return;
    }
    uint8_t next_tag = 1U;
    std::array<bool, 256> used_tags { };
    for (const vchar64::MapTriggerZone& zone : _layer.zones) {
        used_tags[zone.tag] = true;
    }
    for (int candidate = 1; candidate < 256; ++candidate) {
        if (!used_tags[static_cast<size_t>(candidate)]) {
            next_tag = static_cast<uint8_t>(candidate);
            break;
        }
    }
    vchar64::MapTriggerZone created;
    created.x = static_cast<uint16_t>(std::clamp(zone_rect.x(), 0, std::max(0, _mapSize.width() - 1)));
    created.y = static_cast<uint16_t>(std::clamp(zone_rect.y(), 0, std::max(0, _mapSize.height() - 1)));
    created.width = static_cast<uint16_t>(std::clamp(zone_rect.width(), 1, std::max(1, _mapSize.width() - static_cast<int>(created.x))));
    created.height = static_cast<uint16_t>(std::clamp(zone_rect.height(), 1, std::max(1, _mapSize.height() - static_cast<int>(created.y))));
    created.tag = next_tag;
    created.name = tr("Zone %1").arg(static_cast<int>(next_tag));
    _layer.zones.push_back(created);
    refreshZonesList(static_cast<int>(_layer.zones.size()) - 1);
    updateTabTitles();
}

void EntityEditorDialog::applyZoneRectToSelected(const QRect& zone_rect)
{
    const int row = _zonesList->currentRow();
    if (row < 0 || static_cast<size_t>(row) >= _layer.zones.size()) {
        return;
    }
    vchar64::MapTriggerZone& zone = _layer.zones[static_cast<size_t>(row)];
    zone.x = static_cast<uint16_t>(std::clamp(zone_rect.x(), 0, std::max(0, _mapSize.width() - 1)));
    zone.y = static_cast<uint16_t>(std::clamp(zone_rect.y(), 0, std::max(0, _mapSize.height() - 1)));
    zone.width = static_cast<uint16_t>(std::clamp(zone_rect.width(), 1, std::max(1, _mapSize.width() - static_cast<int>(zone.x))));
    zone.height = static_cast<uint16_t>(std::clamp(zone_rect.height(), 1, std::max(1, _mapSize.height() - static_cast<int>(zone.y))));
    if (QListWidgetItem* const item = _zonesList->item(row)) {
        item->setText(formatZoneListItem(zone));
    }
    syncZoneEditors();
}
