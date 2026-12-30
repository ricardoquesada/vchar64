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

#ifndef VCHAR64_CORE_ENTITYLAYER_H_
#define VCHAR64_CORE_ENTITYLAYER_H_

// Lightweight grid-aligned 8-bit entity, spawn, and trigger zone layer.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QRect>
#include <QSize>
#include <QString>

namespace vchar64 {

// Ordering used when exporting a map's entity table for 6502 or C17 engines.
enum class EntitySortOrder : uint8_t {
    // Preserves authoring order.
    kNone = 0,
    // Sorts ascending by `(x, y)` for horizontal scrollers.
    kByX = 1,
    // Sorts ascending by `(y, x)` for vertical shooters.
    kByY = 2,
    // Groups by Room Grid room index `(roomY, roomX)`, then `(x, y)`.
    kByRoom = 3,
};

// User-defined 8-bit entity archetype (`typeId` in 0..255).
struct EntityType {
    static constexpr int kMaxTypes = 256;
    static constexpr int kMaxNameLength = 32;
    static constexpr int kMaxParams = 4;

    uint8_t typeId = 0U;
    QString name;
    QColor color;
    // Active compact `uint8_t` parameter slots (0..4).
    uint8_t paramCount = 2U;
    std::array<uint8_t, kMaxParams> defaultParams { 0U, 0U, 0U, 0U };
    std::array<QString, kMaxParams> paramNames {
        QStringLiteral("p0"),
        QStringLiteral("p1"),
        QStringLiteral("p2"),
        QStringLiteral("p3")
    };

    // Sanitizes a type or parameter name to printable ASCII (<= 32 chars).
    [[nodiscard]] static QString sanitizeName(const QString& rawName);

    // Returns the default vibrant badge color for `id`.
    [[nodiscard]] static QColor defaultColor(uint8_t id) noexcept;

    // Returns a valid uppercase ASM/C identifier prefixed with `ENT_` (for
    // example, `ENT_BAT`).
    [[nodiscard]] QString macroIdentifier() const;

    // Returns a 1-2 character badge label derived from `name` or hex `typeId`.
    [[nodiscard]] QString shortBadge() const;

    [[nodiscard]] bool operator==(const EntityType& other) const noexcept
    {
        return typeId == other.typeId
            && name == other.name
            && color == other.color
            && paramCount == other.paramCount
            && defaultParams == other.defaultParams
            && paramNames == other.paramNames;
    }

    [[nodiscard]] bool operator!=(const EntityType& other) const noexcept
    {
        return !(*this == other);
    }
};

// Single grid-aligned entity or spawn instance placed on a map in tile
// coordinates.
struct MapEntity {
    uint16_t x = 0U;
    uint16_t y = 0U;
    uint8_t typeId = 0U;
    std::array<uint8_t, EntityType::kMaxParams> params { 0U, 0U, 0U, 0U };

    [[nodiscard]] bool operator==(const MapEntity& other) const noexcept
    {
        return x == other.x && y == other.y && typeId == other.typeId && params == other.params;
    }

    [[nodiscard]] bool operator!=(const MapEntity& other) const noexcept
    {
        return !(*this == other);
    }
};

// Axis-aligned rectangular trigger, door, or camera zone in tile coordinates.
struct MapTriggerZone {
    uint16_t x = 0U;
    uint16_t y = 0U;
    uint16_t width = 1U;
    uint16_t height = 1U;
    uint8_t tag = 0U;
    QString name;

    [[nodiscard]] QRect rect() const noexcept
    {
        return QRect(static_cast<int>(x), static_cast<int>(y), static_cast<int>(width), static_cast<int>(height));
    }

    [[nodiscard]] bool operator==(const MapTriggerZone& other) const noexcept
    {
        return x == other.x
            && y == other.y
            && width == other.width
            && height == other.height
            && tag == other.tag
            && name == other.name;
    }

    [[nodiscard]] bool operator!=(const MapTriggerZone& other) const noexcept
    {
        return !(*this == other);
    }
};

// Per-map collection of placed entities and trigger zones.
struct MapEntityLayer {
    static constexpr size_t kMaxEntitiesPerMap = 4096U;
    static constexpr size_t kMaxZonesPerMap = 1024U;

    std::vector<MapEntity> entities;
    std::vector<MapTriggerZone> zones;

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return entities.empty() && zones.empty();
    }

    // Clamps entity and zone coordinates to `mapSize` and drops out-of-bounds
    // entries.
    void clampToMapSize(const QSize& mapSize);

    // Translates and crops entities and zones when a map is cropped to
    // `cropRect`.
    void cropToRect(const QRect& cropRect);

    // Mirrors entities and zones horizontally inside `region`.
    void flipHorizontally(const QRect& region);

    // Mirrors entities and zones vertically inside `region`.
    void flipVertically(const QRect& region);

    // Wraps entities inside `region` by `(dx, dy)` cells; a zone fully
    // contained in `region` moves with the scroll and wraps as a rigid
    // rectangle when it would cross the region edge.
    void scrollRegion(const QRect& region, int dx, int dy);

    [[nodiscard]] bool operator==(const MapEntityLayer& other) const noexcept
    {
        return entities == other.entities && zones == other.zones;
    }

    [[nodiscard]] bool operator!=(const MapEntityLayer& other) const noexcept
    {
        return !(*this == other);
    }
};

// Returns a copy of `entities` sorted according to `order`, using `roomSize`
// when `order == EntitySortOrder::kByRoom`.
[[nodiscard]] std::vector<MapEntity> SortEntitiesForExport(
    const std::vector<MapEntity>& entities,
    EntitySortOrder order,
    const QSize& mapSize,
    const QSize& roomSize);

// Parses a case-insensitive CLI sort order name (`none`, `x`, `y`, or `room`)
// into `outOrder`.
[[nodiscard]] bool ParseEntitySortOrderName(const QString& name, EntitySortOrder* outOrder);

// Returns starter entity types (`Player`, `Enemy`, `Item`, and `Door`) for
// quick setup.
[[nodiscard]] std::vector<EntityType> MakeDefaultEntityTypes();

// Serializes entity types and per-map entity layers into a v6 "ENTY" metadata
// chunk payload.
[[nodiscard]] QByteArray SerializeEntityLayerChunk(
    const std::vector<EntityType>& types,
    const std::vector<MapEntityLayer>& mapLayers);

// Deserializes a v6 "ENTY" metadata chunk payload, sizing `outMapLayers` to
// `mapCount`.
[[nodiscard]] bool DeserializeEntityLayerChunk(
    const QByteArray& payload,
    size_t mapCount,
    std::vector<EntityType>* outTypes,
    std::vector<MapEntityLayer>* outMapLayers);

} // namespace vchar64

#endif // VCHAR64_CORE_ENTITYLAYER_H_
