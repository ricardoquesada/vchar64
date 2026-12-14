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

/**
 * @file entitylayer.h
 * @brief Lightweight grid-aligned 8-bit Entity, Spawn, and Trigger Zone layer (`vchar64_core`).
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>

namespace vchar64 {

/** @brief Ordering used when exporting a map's entity table for 6502/C17 engines. */
enum class EntitySortOrder : uint8_t {
    kNone = 0, /**< Preserve authoring order. */
    kByX = 1, /**< Sort ascending by `(x, y)` for horizontal scrollers. */
    kByY = 2, /**< Sort ascending by `(y, x)` for vertical shmups. */
    kByRoom = 3, /**< Group by Flexi-Grid room index `(roomY, roomX)`, then `(x, y)`. */
};

/** @brief User-defined 8-bit entity archetype (`typeId` `0..255`). */
struct EntityType {
    static constexpr int kMaxTypes = 256;
    static constexpr int kMaxNameLength = 32;
    static constexpr int kMaxParams = 4;

    uint8_t typeId = 0U;
    QString name;
    QColor color;
    uint8_t paramCount = 2U; /**< Active compact `uint8_t` parameter slots (`0..4`). */
    int16_t spriteIndex = -1; /**< Optional preview sprite index in `SpriteBank` (`-1` = colored badge). */
    std::array<uint8_t, kMaxParams> defaultParams { 0U, 0U, 0U, 0U };
    std::array<QString, kMaxParams> paramNames {
        QStringLiteral("p0"),
        QStringLiteral("p1"),
        QStringLiteral("p2"),
        QStringLiteral("p3")
    };

    /** @brief Sanitizes a type or parameter name to printable ASCII (`<= 32` chars). */
    [[nodiscard]] static QString sanitizeName(const QString& rawName);

    /** @brief Default vibrant badge color for `typeId`. */
    [[nodiscard]] static QColor defaultColor(uint8_t id) noexcept;

    /** @brief Returns a valid uppercase ASM/C identifier prefixed with `ENT_` (e.g. `ENT_BAT`). */
    [[nodiscard]] QString macroIdentifier() const;

    /** @brief Returns a 1-2 character badge label derived from `name` or hex `typeId`. */
    [[nodiscard]] QString shortBadge() const;

    [[nodiscard]] bool operator==(const EntityType& other) const noexcept
    {
        return typeId == other.typeId
            && name == other.name
            && color == other.color
            && paramCount == other.paramCount
            && spriteIndex == other.spriteIndex
            && defaultParams == other.defaultParams
            && paramNames == other.paramNames;
    }

    [[nodiscard]] bool operator!=(const EntityType& other) const noexcept
    {
        return !(*this == other);
    }
};

/** @brief One grid-aligned entity/spawn instance placed on a map in tile coordinates. */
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

/** @brief Axis-aligned rectangular trigger, door, or camera zone in tile coordinates. */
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

/** @brief Per-map collection of placed entities and trigger zones. */
struct MapEntityLayer {
    static constexpr size_t kMaxEntitiesPerMap = 4096U;
    static constexpr size_t kMaxZonesPerMap = 1024U;

    std::vector<MapEntity> entities;
    std::vector<MapTriggerZone> zones;

    [[nodiscard]] bool isEmpty() const noexcept
    {
        return entities.empty() && zones.empty();
    }

    /** @brief Clamps entity/zone coordinates to `mapSize` and drops out-of-bounds entries if requested. */
    void clampToMapSize(const QSize& mapSize);

    /** @brief Translates/crops entities and zones when a map is cropped to `cropRect`. */
    void cropToRect(const QRect& cropRect);

    /** @brief Mirrors entities and zones horizontally inside `region`. */
    void flipHorizontally(const QRect& region);

    /** @brief Mirrors entities and zones vertically inside `region`. */
    void flipVertically(const QRect& region);

    /** @brief Wraps entities inside `region` by `(dx, dy)` cells. */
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

/** @brief Returns a copy of `entities` sorted according to `order` (using `roomSize` for `kByRoom`). */
[[nodiscard]] std::vector<MapEntity> SortEntitiesForExport(
    const std::vector<MapEntity>& entities,
    EntitySortOrder order,
    const QSize& mapSize,
    const QSize& roomSize);

/** @brief Parses a case-insensitive CLI sort order name (`none`, `x`, `y`, `room`). */
[[nodiscard]] bool ParseEntitySortOrderName(const QString& name, EntitySortOrder* outOrder) noexcept;

/** @brief Returns sensible starter entity types (`Player`, `Enemy`, `Item`, `Door`) for quick setup. */
[[nodiscard]] std::vector<EntityType> MakeDefaultEntityTypes();

/** @brief Serializes entity types and per-map entity layers into a v6 `"ENTY"` metadata chunk payload. */
[[nodiscard]] QByteArray SerializeEntityLayerChunk(
    const std::vector<EntityType>& types,
    const std::vector<MapEntityLayer>& mapLayers);

/** @brief Deserializes a v6 `"ENTY"` metadata chunk payload, sizing `outMapLayers` to `mapCount`. */
[[nodiscard]] bool DeserializeEntityLayerChunk(
    const QByteArray& payload,
    size_t mapCount,
    std::vector<EntityType>* outTypes,
    std::vector<MapEntityLayer>* outMapLayers);

} // namespace vchar64
