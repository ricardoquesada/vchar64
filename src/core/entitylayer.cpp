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

#include "core/entitylayer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QChar>
#include <QColor>
#include <QLatin1Char>
#include <QLatin1StringView>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QtEndian>
#include <QtGlobal>

namespace vchar64 {

namespace {

    constexpr uint8_t kEntityChunkVersion = 1U;

    struct DefaultRgb {
        uint8_t red;
        uint8_t green;
        uint8_t blue;
    };

    // Default vibrant RGB badge colors cycled by entity type ID.
    constexpr std::array<DefaultRgb, 12> kBadgeColors { {
        { 0x2E, 0xCC, 0x71 },
        { 0xE7, 0x4C, 0x3C },
        { 0xF1, 0xC4, 0x0F },
        { 0x34, 0x98, 0xDB },
        { 0x9B, 0x59, 0xB6 },
        { 0xE6, 0x7E, 0x22 },
        { 0x1A, 0xBC, 0x9C },
        { 0xFF, 0x6B, 0x9D },
        { 0x7F, 0xDB, 0xFF },
        { 0xA8, 0xE0, 0x63 },
        { 0xFF, 0x9F, 0x43 },
        { 0xC8, 0xD6, 0xE5 },
    } };

    // Appends `value` as two little-endian bytes to `output`.
    void AppendUint16Le(QByteArray* output, uint16_t value)
    {
        std::array<uint8_t, 2> buffer { };
        qToLittleEndian<quint16>(value, buffer.data());
        output->append(reinterpret_cast<const char*>(buffer.data()), 2);
    }

    // Reads one byte from `payload` at `offset` into `out_value` and advances
    // `offset`. Returns false if `payload` has no remaining bytes.
    [[nodiscard]] bool ReadUint8(const QByteArray& payload, qsizetype* offset, uint8_t* out_value)
    {
        if (*offset + 1 > payload.size()) {
            return false;
        }
        *out_value = static_cast<uint8_t>(static_cast<uchar>(payload[*offset]));
        *offset += 1;
        return true;
    }

    // Reads a 16-bit little-endian integer from `payload` at `offset` into
    // `out_value` and advances `offset` by 2. Returns false if fewer than two
    // bytes remain.
    [[nodiscard]] bool ReadUint16Le(const QByteArray& payload, qsizetype* offset, uint16_t* out_value)
    {
        if (*offset + 2 > payload.size()) {
            return false;
        }
        const uchar* const bytes = reinterpret_cast<const uchar*>(payload.constData() + *offset);
        *out_value = qFromLittleEndian<quint16>(bytes);
        *offset += 2;
        return true;
    }

    // Appends a length-prefixed printable-ASCII string (at most
    // `EntityType::kMaxNameLength` bytes) to `output`.
    void AppendAsciiString(QByteArray* output, const QString& text)
    {
        const QByteArray ascii = EntityType::sanitizeName(text).toLatin1();
        const uint8_t length = static_cast<uint8_t>(
            std::min<qsizetype>(ascii.size(), EntityType::kMaxNameLength));
        output->append(static_cast<char>(length));
        if (length > 0U) {
            output->append(ascii.constData(), static_cast<qsizetype>(length));
        }
    }

    // Reads a length-prefixed printable-ASCII string from `payload` at `offset`
    // into `out_text` and advances `offset`. Returns false if the buffer is
    // truncated or the length exceeds `EntityType::kMaxNameLength`.
    [[nodiscard]] bool ReadAsciiString(const QByteArray& payload, qsizetype* offset, QString* out_text)
    {
        uint8_t length = 0U;
        if (!ReadUint8(payload, offset, &length)
            || length > EntityType::kMaxNameLength
            || *offset + static_cast<qsizetype>(length) > payload.size()) {
            return false;
        }
        if (length == 0U) {
            out_text->clear();
        } else {
            *out_text = EntityType::sanitizeName(QString::fromLatin1(
                payload.constData() + *offset,
                static_cast<qsizetype>(length)));
            *offset += static_cast<qsizetype>(length);
        }
        return true;
    }

} // namespace

QString EntityType::sanitizeName(const QString& raw_name)
{
    QString filtered;
    filtered.reserve(std::min<qsizetype>(raw_name.size(), kMaxNameLength));
    for (const QChar character : raw_name) {
        const ushort code = character.unicode();
        if (code >= 0x20U && code <= 0x7EU) {
            filtered.append(character);
        }
    }
    filtered = filtered.trimmed();
    if (filtered.size() > kMaxNameLength) {
        filtered.truncate(kMaxNameLength);
    }
    return filtered;
}

QColor EntityType::defaultColor(uint8_t id) noexcept
{
    const DefaultRgb& badge_color = kBadgeColors[static_cast<size_t>(id) % kBadgeColors.size()];
    return QColor(badge_color.red, badge_color.green, badge_color.blue);
}

QString EntityType::macroIdentifier() const
{
    const QString clean = sanitizeName(name);
    if (clean.isEmpty()) {
        return QStringLiteral("ENT_%1").arg(
            QString::number(static_cast<int>(typeId), 16).rightJustified(2, QLatin1Char('0')).toUpper());
    }
    QString body;
    body.reserve(clean.size());
    bool previous_was_underscore = false;
    for (const QChar character : clean) {
        if (character.isLetterOrNumber()) {
            body.append(character.toUpper());
            previous_was_underscore = false;
        } else if (!previous_was_underscore && !body.isEmpty()) {
            body.append(QLatin1Char('_'));
            previous_was_underscore = true;
        }
    }
    while (body.endsWith(QLatin1Char('_'))) {
        body.chop(1);
    }
    if (body.isEmpty()) {
        return QStringLiteral("ENT_%1").arg(static_cast<int>(typeId));
    }
    return QStringLiteral("ENT_") + body;
}

QString EntityType::shortBadge() const
{
    const QString clean = sanitizeName(name);
    if (clean.isEmpty()) {
        return QString::number(static_cast<int>(typeId), 16).rightJustified(2, QLatin1Char('0')).toUpper();
    }
    if (clean.size() >= 2) {
        return clean.left(2).toUpper();
    }
    return clean.toUpper();
}

void MapEntityLayer::clampToMapSize(const QSize& map_size)
{
    const int width = map_size.width();
    const int height = map_size.height();
    if (width <= 0 || height <= 0) {
        entities.clear();
        zones.clear();
        return;
    }

    entities.erase(
        std::remove_if(entities.begin(), entities.end(), [width, height](const MapEntity& entity) {
            return static_cast<int>(entity.x) >= width || static_cast<int>(entity.y) >= height;
        }),
        entities.end());

    zones.erase(
        std::remove_if(zones.begin(), zones.end(), [width, height](MapTriggerZone& zone) {
            if (static_cast<int>(zone.x) >= width || static_cast<int>(zone.y) >= height) {
                return true;
            }
            const int max_width = std::max(1, width - static_cast<int>(zone.x));
            const int max_height = std::max(1, height - static_cast<int>(zone.y));
            zone.width = static_cast<uint16_t>(std::clamp(static_cast<int>(zone.width), 1, max_width));
            zone.height = static_cast<uint16_t>(std::clamp(static_cast<int>(zone.height), 1, max_height));
            return false;
        }),
        zones.end());
}

void MapEntityLayer::cropToRect(const QRect& crop_rect)
{
    if (!crop_rect.isValid()) {
        return;
    }

    std::vector<MapEntity> kept_entities;
    kept_entities.reserve(entities.size());
    for (MapEntity entity : entities) {
        const QPoint position(static_cast<int>(entity.x), static_cast<int>(entity.y));
        if (!crop_rect.contains(position)) {
            continue;
        }
        entity.x = static_cast<uint16_t>(position.x() - crop_rect.left());
        entity.y = static_cast<uint16_t>(position.y() - crop_rect.top());
        kept_entities.push_back(entity);
    }
    entities = std::move(kept_entities);

    std::vector<MapTriggerZone> kept_zones;
    kept_zones.reserve(zones.size());
    for (MapTriggerZone zone : zones) {
        const QRect clipped = zone.rect().intersected(crop_rect);
        if (!clipped.isValid()) {
            continue;
        }
        zone.x = static_cast<uint16_t>(clipped.left() - crop_rect.left());
        zone.y = static_cast<uint16_t>(clipped.top() - crop_rect.top());
        zone.width = static_cast<uint16_t>(clipped.width());
        zone.height = static_cast<uint16_t>(clipped.height());
        kept_zones.push_back(zone);
    }
    zones = std::move(kept_zones);
}

void MapEntityLayer::flipHorizontally(const QRect& region)
{
    if (!region.isValid()) {
        return;
    }
    for (MapEntity& entity : entities) {
        const QPoint position(static_cast<int>(entity.x), static_cast<int>(entity.y));
        if (region.contains(position)) {
            entity.x = static_cast<uint16_t>(region.left() + region.right() - position.x());
        }
    }
    for (MapTriggerZone& zone : zones) {
        if (region.contains(zone.rect())) {
            const int mirrored_left = region.left() + region.right()
                - (static_cast<int>(zone.x) + static_cast<int>(zone.width) - 1);
            zone.x = static_cast<uint16_t>(std::max(0, mirrored_left));
        }
    }
}

void MapEntityLayer::flipVertically(const QRect& region)
{
    if (!region.isValid()) {
        return;
    }
    for (MapEntity& entity : entities) {
        const QPoint position(static_cast<int>(entity.x), static_cast<int>(entity.y));
        if (region.contains(position)) {
            entity.y = static_cast<uint16_t>(region.top() + region.bottom() - position.y());
        }
    }
    for (MapTriggerZone& zone : zones) {
        if (region.contains(zone.rect())) {
            const int mirrored_top = region.top() + region.bottom()
                - (static_cast<int>(zone.y) + static_cast<int>(zone.height) - 1);
            zone.y = static_cast<uint16_t>(std::max(0, mirrored_top));
        }
    }
}

void MapEntityLayer::scrollRegion(const QRect& region, int dx, int dy)
{
    if (!region.isValid() || (dx == 0 && dy == 0)) {
        return;
    }
    const int region_width = region.width();
    const int region_height = region.height();
    for (MapEntity& entity : entities) {
        const QPoint position(static_cast<int>(entity.x), static_cast<int>(entity.y));
        if (!region.contains(position)) {
            continue;
        }
        const int local_x = ((position.x() - region.left() + dx) % region_width + region_width) % region_width;
        const int local_y = ((position.y() - region.top() + dy) % region_height + region_height) % region_height;
        entity.x = static_cast<uint16_t>(region.left() + local_x);
        entity.y = static_cast<uint16_t>(region.top() + local_y);
    }
}

std::vector<MapEntity> SortEntitiesForExport(
    const std::vector<MapEntity>& entities,
    EntitySortOrder order,
    const QSize& map_size,
    const QSize& room_size)
{
    std::vector<MapEntity> sorted = entities;
    if (order == EntitySortOrder::kNone || sorted.size() <= 1U) {
        return sorted;
    }

    if (order == EntitySortOrder::kByX) {
        std::stable_sort(sorted.begin(), sorted.end(), [](const MapEntity& lhs, const MapEntity& rhs) {
            if (lhs.x != rhs.x) {
                return lhs.x < rhs.x;
            }
            return lhs.y < rhs.y;
        });
        return sorted;
    }

    if (order == EntitySortOrder::kByY) {
        std::stable_sort(sorted.begin(), sorted.end(), [](const MapEntity& lhs, const MapEntity& rhs) {
            if (lhs.y != rhs.y) {
                return lhs.y < rhs.y;
            }
            return lhs.x < rhs.x;
        });
        return sorted;
    }

    const int room_width = (room_size.width() > 0) ? room_size.width() : std::max(1, map_size.width());
    const int room_height = (room_size.height() > 0) ? room_size.height() : std::max(1, map_size.height());
    const int rooms_per_row = std::max(1, (std::max(1, map_size.width()) + room_width - 1) / room_width);

    std::stable_sort(
        sorted.begin(),
        sorted.end(),
        [room_width, room_height, rooms_per_row](const MapEntity& lhs, const MapEntity& rhs) {
            const int lhs_room = (static_cast<int>(lhs.y) / room_height) * rooms_per_row
                + (static_cast<int>(lhs.x) / room_width);
            const int rhs_room = (static_cast<int>(rhs.y) / room_height) * rooms_per_row
                + (static_cast<int>(rhs.x) / room_width);
            if (lhs_room != rhs_room) {
                return lhs_room < rhs_room;
            }
            if (lhs.x != rhs.x) {
                return lhs.x < rhs.x;
            }
            return lhs.y < rhs.y;
        });
    return sorted;
}

bool ParseEntitySortOrderName(const QString& name, EntitySortOrder* out_order) noexcept
{
    if (out_order == nullptr) {
        return false;
    }
    const QString lowered = name.trimmed().toLower();
    if (lowered == QLatin1StringView("none")) {
        *out_order = EntitySortOrder::kNone;
        return true;
    }
    if (lowered == QLatin1StringView("x")) {
        *out_order = EntitySortOrder::kByX;
        return true;
    }
    if (lowered == QLatin1StringView("y")) {
        *out_order = EntitySortOrder::kByY;
        return true;
    }
    if (lowered == QLatin1StringView("room") || lowered == QLatin1StringView("rooms")) {
        *out_order = EntitySortOrder::kByRoom;
        return true;
    }
    return false;
}

std::vector<EntityType> MakeDefaultEntityTypes()
{
    std::vector<EntityType> defaults;
    defaults.reserve(4U);

    EntityType player;
    player.typeId = 0U;
    player.name = QStringLiteral("Player");
    player.color = EntityType::defaultColor(0U);
    player.paramCount = 1U;
    player.paramNames[0] = QStringLiteral("facing");
    defaults.push_back(player);

    EntityType enemy;
    enemy.typeId = 1U;
    enemy.name = QStringLiteral("Enemy");
    enemy.color = EntityType::defaultColor(1U);
    enemy.paramCount = 2U;
    enemy.paramNames[0] = QStringLiteral("patrol");
    enemy.paramNames[1] = QStringLiteral("speed");
    defaults.push_back(enemy);

    EntityType item;
    item.typeId = 2U;
    item.name = QStringLiteral("Item");
    item.color = EntityType::defaultColor(2U);
    item.paramCount = 1U;
    item.paramNames[0] = QStringLiteral("item_id");
    defaults.push_back(item);

    EntityType door;
    door.typeId = 3U;
    door.name = QStringLiteral("Door");
    door.color = EntityType::defaultColor(3U);
    door.paramCount = 2U;
    door.paramNames[0] = QStringLiteral("dest_map");
    door.paramNames[1] = QStringLiteral("spawn_id");
    defaults.push_back(door);

    return defaults;
}

QByteArray SerializeEntityLayerChunk(
    const std::vector<EntityType>& types,
    const std::vector<MapEntityLayer>& map_layers)
{
    QByteArray payload;
    payload.reserve(128);
    payload.append(static_cast<char>(kEntityChunkVersion));

    const uint16_t type_count = static_cast<uint16_t>(
        std::min<size_t>(types.size(), static_cast<size_t>(EntityType::kMaxTypes)));
    AppendUint16Le(&payload, type_count);

    for (size_t i = 0U; i < static_cast<size_t>(type_count); ++i) {
        const EntityType& type = types[i];
        payload.append(static_cast<char>(type.typeId));
        const QColor badge_color = type.color.isValid() ? type.color : EntityType::defaultColor(type.typeId);
        payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(badge_color.red(), 0, 255))));
        payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(badge_color.green(), 0, 255))));
        payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(badge_color.blue(), 0, 255))));
        const uint8_t clamped_params = static_cast<uint8_t>(
            std::min<int>(type.paramCount, EntityType::kMaxParams));
        payload.append(static_cast<char>(clamped_params));
        for (size_t param_index = 0U; param_index < static_cast<size_t>(EntityType::kMaxParams); ++param_index) {
            payload.append(static_cast<char>(type.defaultParams[param_index]));
        }
        AppendAsciiString(&payload, type.name);
        for (size_t param_index = 0U; param_index < static_cast<size_t>(EntityType::kMaxParams); ++param_index) {
            AppendAsciiString(&payload, type.paramNames[param_index]);
        }
    }

    const uint16_t layer_count = static_cast<uint16_t>(std::min<size_t>(map_layers.size(), 255U));
    AppendUint16Le(&payload, layer_count);
    for (size_t layer_index = 0U; layer_index < static_cast<size_t>(layer_count); ++layer_index) {
        const MapEntityLayer& layer = map_layers[layer_index];
        const uint16_t entity_count = static_cast<uint16_t>(
            std::min<size_t>(layer.entities.size(), MapEntityLayer::kMaxEntitiesPerMap));
        AppendUint16Le(&payload, entity_count);
        for (size_t entity_index = 0U; entity_index < static_cast<size_t>(entity_count); ++entity_index) {
            const MapEntity& entity = layer.entities[entity_index];
            AppendUint16Le(&payload, entity.x);
            AppendUint16Le(&payload, entity.y);
            payload.append(static_cast<char>(entity.typeId));
            for (size_t param_index = 0U; param_index < static_cast<size_t>(EntityType::kMaxParams); ++param_index) {
                payload.append(static_cast<char>(entity.params[param_index]));
            }
        }

        const uint16_t zone_count = static_cast<uint16_t>(
            std::min<size_t>(layer.zones.size(), MapEntityLayer::kMaxZonesPerMap));
        AppendUint16Le(&payload, zone_count);
        for (size_t zone_index = 0U; zone_index < static_cast<size_t>(zone_count); ++zone_index) {
            const MapTriggerZone& zone = layer.zones[zone_index];
            AppendUint16Le(&payload, zone.x);
            AppendUint16Le(&payload, zone.y);
            AppendUint16Le(&payload, std::max<uint16_t>(1U, zone.width));
            AppendUint16Le(&payload, std::max<uint16_t>(1U, zone.height));
            payload.append(static_cast<char>(zone.tag));
            AppendAsciiString(&payload, zone.name);
        }
    }

    return payload;
}

bool DeserializeEntityLayerChunk(
    const QByteArray& payload,
    size_t map_count,
    std::vector<EntityType>* out_types,
    std::vector<MapEntityLayer>* out_map_layers)
{
    if (out_types == nullptr || out_map_layers == nullptr || map_count == 0U) {
        return false;
    }

    qsizetype offset = 0;
    uint8_t version = 0U;
    uint16_t type_count = 0U;
    if (!ReadUint8(payload, &offset, &version)
        || (version != kEntityChunkVersion && version != 2U)
        || !ReadUint16Le(payload, &offset, &type_count)
        || type_count > static_cast<uint16_t>(EntityType::kMaxTypes)) {
        return false;
    }

    std::vector<EntityType> parsed_types;
    parsed_types.reserve(type_count);
    for (uint16_t i = 0U; i < type_count; ++i) {
        EntityType type;
        uint8_t red = 0U;
        uint8_t green = 0U;
        uint8_t blue = 0U;
        if (!ReadUint8(payload, &offset, &type.typeId)
            || !ReadUint8(payload, &offset, &red)
            || !ReadUint8(payload, &offset, &green)
            || !ReadUint8(payload, &offset, &blue)
            || !ReadUint8(payload, &offset, &type.paramCount)
            || type.paramCount > static_cast<uint8_t>(EntityType::kMaxParams)) {
            return false;
        }
        type.color = QColor(red, green, blue);
        for (size_t param_index = 0U; param_index < static_cast<size_t>(EntityType::kMaxParams); ++param_index) {
            if (!ReadUint8(payload, &offset, &type.defaultParams[param_index])) {
                return false;
            }
        }
        if (!ReadAsciiString(payload, &offset, &type.name)) {
            return false;
        }
        for (size_t param_index = 0U; param_index < static_cast<size_t>(EntityType::kMaxParams); ++param_index) {
            if (!ReadAsciiString(payload, &offset, &type.paramNames[param_index])) {
                return false;
            }
        }
        if (version >= 2U) {
            // Skip legacy v2 trailing 16-bit LE preview index for backward compatibility.
            uint16_t ignored_preview_index = 0xFFFFU;
            if (!ReadUint16Le(payload, &offset, &ignored_preview_index)) {
                return false;
            }
        }
        parsed_types.push_back(std::move(type));
    }

    uint16_t layer_count = 0U;
    if (!ReadUint16Le(payload, &offset, &layer_count) || layer_count > 255U) {
        return false;
    }

    std::vector<MapEntityLayer> parsed_layers(map_count);
    for (uint16_t layer_index = 0U; layer_index < layer_count; ++layer_index) {
        uint16_t entity_count = 0U;
        if (!ReadUint16Le(payload, &offset, &entity_count)
            || entity_count > static_cast<uint16_t>(MapEntityLayer::kMaxEntitiesPerMap)) {
            return false;
        }
        MapEntityLayer layer;
        layer.entities.reserve(entity_count);
        for (uint16_t entity_index = 0U; entity_index < entity_count; ++entity_index) {
            MapEntity entity;
            if (!ReadUint16Le(payload, &offset, &entity.x)
                || !ReadUint16Le(payload, &offset, &entity.y)
                || !ReadUint8(payload, &offset, &entity.typeId)) {
                return false;
            }
            for (size_t param_index = 0U; param_index < static_cast<size_t>(EntityType::kMaxParams); ++param_index) {
                if (!ReadUint8(payload, &offset, &entity.params[param_index])) {
                    return false;
                }
            }
            layer.entities.push_back(entity);
        }

        uint16_t zone_count = 0U;
        if (!ReadUint16Le(payload, &offset, &zone_count)
            || zone_count > static_cast<uint16_t>(MapEntityLayer::kMaxZonesPerMap)) {
            return false;
        }
        layer.zones.reserve(zone_count);
        for (uint16_t zone_index = 0U; zone_index < zone_count; ++zone_index) {
            MapTriggerZone zone;
            if (!ReadUint16Le(payload, &offset, &zone.x)
                || !ReadUint16Le(payload, &offset, &zone.y)
                || !ReadUint16Le(payload, &offset, &zone.width)
                || !ReadUint16Le(payload, &offset, &zone.height)
                || !ReadUint8(payload, &offset, &zone.tag)
                || !ReadAsciiString(payload, &offset, &zone.name)) {
                return false;
            }
            zone.width = std::max<uint16_t>(1U, zone.width);
            zone.height = std::max<uint16_t>(1U, zone.height);
            layer.zones.push_back(std::move(zone));
        }

        if (static_cast<size_t>(layer_index) < parsed_layers.size()) {
            parsed_layers[static_cast<size_t>(layer_index)] = std::move(layer);
        }
    }

    if (offset != payload.size()) {
        return false;
    }

    *out_types = std::move(parsed_types);
    *out_map_layers = std::move(parsed_layers);
    return true;
}

} // namespace vchar64
