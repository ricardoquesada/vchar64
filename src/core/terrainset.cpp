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

// C64-native 4-bit Edge (NESW) and Corner (Wang) Terrain autotiling solver and
// v6 "TRRN" metadata chunk serialization.

#include "core/terrainset.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QChar>
#include <QColor>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QtEndian>
#include <QtGlobal>
#include <QtTypes>

namespace vchar64 {

namespace {

    constexpr uint8_t kTerrainChunkVersion = 1U;
    constexpr size_t kMaxSerializedTileMasks = 4096U;

    struct DefaultColorRgb {
        uint8_t red;
        uint8_t green;
        uint8_t blue;
    };

    constexpr std::array<DefaultColorRgb, TerrainSet::kMaxTerrainsPerSet> kTerrainColors { {
        { 72U, 199U, 116U }, // 1: Green
        { 245U, 166U, 35U }, // 2: Amber
        { 46U, 156U, 245U }, // 3: Blue
        { 235U, 64U, 52U }, // 4: Red
        { 155U, 89U, 245U }, // 5: Purple
        { 38U, 214U, 204U }, // 6: Teal
        { 245U, 224U, 66U }, // 7: Yellow
        { 224U, 48U, 168U }, // 8: Magenta
        { 255U, 112U, 67U }, // 9: Coral
        { 156U, 204U, 101U }, // 10: Lime
        { 92U, 107U, 192U }, // 11: Indigo
        { 236U, 64U, 122U }, // 12: Rose
        { 141U, 110U, 99U }, // 13: Brown
        { 176U, 190U, 197U }, // 14: Silver
        { 255U, 255U, 255U }, // 15: White
    } };

    // Returns true when `coord` lies within `[0, map_size.width()) x [0, map_size.height())`.
    [[nodiscard]] bool IsInsideMap(const QPoint& coord, const QSize& map_size) noexcept
    {
        return coord.x() >= 0
            && coord.y() >= 0
            && coord.x() < map_size.width()
            && coord.y() < map_size.height();
    }

    // Returns the row-major linear cell index for `coord` inside a map of size `map_size`.
    [[nodiscard]] size_t CellOffset(const QPoint& coord, const QSize& map_size) noexcept
    {
        return static_cast<size_t>(coord.y()) * static_cast<size_t>(map_size.width())
            + static_cast<size_t>(coord.x());
    }

    // Returns the number of set bits in the low 4 bits of `bits`.
    [[nodiscard]] int Popcount4(uint8_t bits) noexcept
    {
        int count = 0;
        for (unsigned int bit = 0U; bit < 4U; ++bit) {
            if ((bits & (1U << bit)) != 0U) {
                ++count;
            }
        }
        return count;
    }

    // Finds the best tile in `set` belonging to `terrain_id` for 4-bit NESW mask `desired_mask`.
    // Prefers an exact match; otherwise returns the lowest-index tile with minimal Hamming distance.
    [[nodiscard]] std::optional<uint16_t> ResolveBestEdgeTile(
        const TerrainSet& set,
        int max_tiles,
        uint8_t terrain_id,
        uint8_t desired_mask)
    {
        std::optional<uint16_t> best_tile;
        int best_distance = std::numeric_limits<int>::max();

        for (const auto& [tile_id, mask] : set.tileMasks) {
            if (static_cast<int>(tile_id) >= max_tiles || mask.baseTerrain != terrain_id) {
                continue;
            }
            const uint8_t candidate_mask = mask.edgeBitmask();
            const int distance = Popcount4(static_cast<uint8_t>(candidate_mask ^ desired_mask));
            if (distance < best_distance) {
                best_distance = distance;
                best_tile = tile_id;
                if (distance == 0) {
                    break;
                }
            }
        }
        return best_tile;
    }

    // Finds the best tile in `set` matching 4 corner terrains `[NW, NE, SW, SE]`.
    // Prefers exact matches; falls back to minimal mismatched-corner count.
    [[nodiscard]] std::optional<uint16_t> ResolveBestCornerTile(
        const TerrainSet& set,
        int max_tiles,
        const std::array<uint8_t, 4>& desired_corners)
    {
        // If all 4 corners are 0 (empty), prefer an explicitly tagged all-zero tile if present,
        // otherwise fall back to `set.emptyTile`.
        std::optional<uint16_t> best_tile;
        int best_mismatches = std::numeric_limits<int>::max();

        for (const auto& [tile_id, mask] : set.tileMasks) {
            if (static_cast<int>(tile_id) >= max_tiles) {
                continue;
            }
            int mismatches = 0;
            for (size_t i = 0U; i < 4U; ++i) {
                if (mask.sides[i] != desired_corners[i]) {
                    ++mismatches;
                }
            }
            if (mismatches < best_mismatches) {
                best_mismatches = mismatches;
                best_tile = tile_id;
                if (mismatches == 0) {
                    break;
                }
            }
        }

        if (desired_corners == std::array<uint8_t, 4> { 0U, 0U, 0U, 0U } && best_mismatches > 0) {
            return static_cast<uint16_t>(std::clamp(static_cast<int>(set.emptyTile), 0, std::max(0, max_tiles - 1)));
        }
        return best_tile;
    }

    // Returns the existing 4-corner terrain array for `tile_id` in `set` (all zeros if untagged).
    [[nodiscard]] std::array<uint8_t, 4> CornerSlotsForTile(const TerrainSet& set, uint16_t tile_id)
    {
        const auto it = set.tileMasks.find(tile_id);
        if (it == set.tileMasks.end()) {
            return { 0U, 0U, 0U, 0U };
        }
        return it->second.sides;
    }

    // Returns the 1-based Edge terrain ID for `tile_id` in `set`, or `0` if untagged.
    [[nodiscard]] uint8_t EdgeTerrainForTile(const TerrainSet& set, uint16_t tile_id)
    {
        const auto it = set.tileMasks.find(tile_id);
        if (it == set.tileMasks.end()) {
            return 0U;
        }
        return it->second.baseTerrain;
    }

    // Computes tile updates for `center` and its 4 cardinal neighbors under 4-bit
    // NESW edge autotiling, returning only cells whose resolved tile changes.
    [[nodiscard]] std::vector<TerrainCellUpdate> SolveEdge4Paint(
        const std::vector<uint16_t>& map,
        const QSize& map_size,
        int max_tiles,
        const TerrainSet& set,
        const QPoint& center,
        uint8_t target_terrain,
        bool erase)
    {
        const uint8_t new_center_terrain = erase ? 0U : target_terrain;
        const uint16_t safe_empty_tile = static_cast<uint16_t>(
            std::clamp(static_cast<int>(set.emptyTile), 0, std::max(0, max_tiles - 1)));

        const auto terrain_at = [&](const QPoint& coord) -> uint8_t {
            if (!IsInsideMap(coord, map_size)) {
                return 0U;
            }
            if (coord == center) {
                return new_center_terrain;
            }
            return EdgeTerrainForTile(set, map[CellOffset(coord, map_size)]);
        };

        const std::array<QPoint, 5> candidates { {
            center,
            QPoint(center.x(), center.y() - 1),
            QPoint(center.x() + 1, center.y()),
            QPoint(center.x(), center.y() + 1),
            QPoint(center.x() - 1, center.y()),
        } };

        std::vector<TerrainCellUpdate> updates;
        updates.reserve(candidates.size());

        for (const QPoint& cell : candidates) {
            if (!IsInsideMap(cell, map_size)) {
                continue;
            }
            const uint16_t current_tile = map[CellOffset(cell, map_size)];
            const uint8_t cell_terrain = terrain_at(cell);
            if (cell_terrain == 0U) {
                if (cell == center && current_tile != safe_empty_tile) {
                    updates.push_back(TerrainCellUpdate { cell, safe_empty_tile });
                }
                continue;
            }

            uint8_t mask = 0U;
            if (terrain_at(QPoint(cell.x(), cell.y() - 1)) == cell_terrain) {
                mask = static_cast<uint8_t>(mask | 0x01U); // North.
            }
            if (terrain_at(QPoint(cell.x() + 1, cell.y())) == cell_terrain) {
                mask = static_cast<uint8_t>(mask | 0x02U); // East.
            }
            if (terrain_at(QPoint(cell.x(), cell.y() + 1)) == cell_terrain) {
                mask = static_cast<uint8_t>(mask | 0x04U); // South.
            }
            if (terrain_at(QPoint(cell.x() - 1, cell.y())) == cell_terrain) {
                mask = static_cast<uint8_t>(mask | 0x08U); // West.
            }

            const std::optional<uint16_t> resolved = ResolveBestEdgeTile(
                set, max_tiles, cell_terrain, mask);
            if (resolved.has_value() && *resolved != current_tile) {
                updates.push_back(TerrainCellUpdate { cell, *resolved });
            }
        }

        return updates;
    }

    // Computes tile updates for `center` and its 8 surrounding neighbors under
    // 4-corner Wang autotiling, returning only cells whose resolved tile changes.
    [[nodiscard]] std::vector<TerrainCellUpdate> SolveCorner4Paint(
        const std::vector<uint16_t>& map,
        const QSize& map_size,
        int max_tiles,
        const TerrainSet& set,
        const QPoint& center,
        uint8_t target_terrain,
        bool erase)
    {
        const uint8_t fill_id = erase ? 0U : target_terrain;

        // Painting `center` sets all four of its corners to `fill_id` and updates the
        // touching corners of its 8 neighbors:
        //   NW neighbor (dx=-1, dy=-1): SE corner (slot 3) = fill_id
        //   N  neighbor (dx= 0, dy=-1): SW (2), SE (3) = fill_id
        //   NE neighbor (dx=+1, dy=-1): SW (2) = fill_id
        //   W  neighbor (dx=-1, dy= 0): NE (1), SE (3) = fill_id
        //   Center      (dx= 0, dy= 0): NW (0), NE (1), SW (2), SE (3) = fill_id
        //   E  neighbor (dx=+1, dy= 0): NW (0), SW (2) = fill_id
        //   SW neighbor (dx=-1, dy=+1): NE (1) = fill_id
        //   S  neighbor (dx= 0, dy=+1): NW (0), NE (1) = fill_id
        //   SE neighbor (dx=+1, dy=+1): NW (0) = fill_id
        std::vector<TerrainCellUpdate> updates;
        updates.reserve(9U);

        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const QPoint cell(center.x() + dx, center.y() + dy);
                if (!IsInsideMap(cell, map_size)) {
                    continue;
                }
                const uint16_t current_tile = map[CellOffset(cell, map_size)];
                std::array<uint8_t, 4> corners = CornerSlotsForTile(set, current_tile);

                // A corner `(corner_x, corner_y)` (where corner_x in {0=W, 1=E},
                // corner_y in {0=N, 1=S}) of neighbor `(dx, dy)` touches `center` iff
                // `(dx == 0 || (dx < 0 && corner_x == 1) || (dx > 0 && corner_x == 0))`
                // and `(dy == 0 || (dy < 0 && corner_y == 1) || (dy > 0 && corner_y == 0))`.
                for (int corner_y = 0; corner_y < 2; ++corner_y) {
                    for (int corner_x = 0; corner_x < 2; ++corner_x) {
                        const bool touches_x = (dx == 0) || (dx < 0 && corner_x == 1) || (dx > 0 && corner_x == 0);
                        const bool touches_y = (dy == 0) || (dy < 0 && corner_y == 1) || (dy > 0 && corner_y == 0);
                        if (touches_x && touches_y) {
                            corners[static_cast<size_t>(corner_y * 2 + corner_x)] = fill_id;
                        }
                    }
                }

                const std::optional<uint16_t> resolved = ResolveBestCornerTile(set, max_tiles, corners);
                if (resolved.has_value() && *resolved != current_tile) {
                    updates.push_back(TerrainCellUpdate { cell, *resolved });
                }
            }
        }

        return updates;
    }

    // Appends `value` to `*out` in little-endian byte order.
    void AppendUint16LE(QByteArray* out, uint16_t value)
    {
        std::array<uint8_t, 2> bytes { };
        qToLittleEndian<quint16>(value, bytes.data());
        out->append(reinterpret_cast<const char*>(bytes.data()), 2);
    }

    // Reads a little-endian `uint16_t` from `payload` at `*offset` and advances
    // `*offset` on success. Returns false if fewer than 2 bytes remain.
    [[nodiscard]] bool ReadUint16LE(const QByteArray& payload, qsizetype* offset, uint16_t* out_value)
    {
        if (*offset + 2 > payload.size()) {
            return false;
        }
        const uchar* const byte_ptr = reinterpret_cast<const uchar*>(payload.constData() + *offset);
        *out_value = qFromLittleEndian<quint16>(byte_ptr);
        *offset += 2;
        return true;
    }

    // Reads one byte from `payload` at `*offset` and advances `*offset` on
    // success. Returns false if `payload` has no remaining bytes.
    [[nodiscard]] bool ReadUint8(const QByteArray& payload, qsizetype* offset, uint8_t* out_value)
    {
        if (*offset + 1 > payload.size()) {
            return false;
        }
        *out_value = static_cast<uint8_t>(static_cast<uchar>(payload[*offset]));
        *offset += 1;
        return true;
    }

} // namespace

QString TerrainSet::sanitizeName(const QString& raw_name)
{
    QString filtered;
    filtered.reserve(std::min<qsizetype>(raw_name.size(), kMaxNameLength));
    for (const QChar character : raw_name) {
        const ushort unicode_code = character.unicode();
        if (unicode_code >= 0x20U && unicode_code <= 0x7EU) {
            filtered.append(character);
        }
    }
    filtered = filtered.trimmed();
    if (filtered.size() > kMaxNameLength) {
        filtered.truncate(kMaxNameLength);
    }
    return filtered;
}

QColor TerrainSet::defaultTerrainColor(int terrain_id) noexcept
{
    const int clamped_id = std::clamp(terrain_id, 1, kMaxTerrainsPerSet);
    const DefaultColorRgb& rgb = kTerrainColors[static_cast<size_t>(clamped_id - 1)];
    return QColor(rgb.red, rgb.green, rgb.blue);
}

int TerrainSet::coveredPatternCount(uint8_t terrain_id) const noexcept
{
    if (terrain_id == 0U || static_cast<size_t>(terrain_id) > terrains.size()) {
        return 0;
    }

    std::array<bool, 16> seen { };
    for (const auto& [tile_id, mask] : tileMasks) {
        Q_UNUSED(tile_id)
        if (matchType == TerrainMatchType::kEdge4) {
            if (mask.baseTerrain == terrain_id) {
                seen[mask.edgeBitmask()] = true;
            }
        } else {
            uint8_t bits = 0U;
            bool only_target_or_zero = true;
            for (size_t i = 0U; i < 4U; ++i) {
                if (mask.sides[i] == terrain_id) {
                    bits = static_cast<uint8_t>(bits | (1U << i));
                } else if (mask.sides[i] != 0U) {
                    only_target_or_zero = false;
                    break;
                }
            }
            if (only_target_or_zero) {
                seen[bits] = true;
            }
        }
    }

    int count = 0;
    for (const bool present : seen) {
        if (present) {
            ++count;
        }
    }
    return count;
}

void TerrainSet::remapTileIndices(const std::vector<int>& old_to_new)
{
    if (static_cast<size_t>(emptyTile) < old_to_new.size()) {
        const int mapped_empty = old_to_new[emptyTile];
        emptyTile = (mapped_empty >= 0) ? static_cast<uint16_t>(mapped_empty) : uint16_t { 0U };
    } else {
        emptyTile = 0U;
    }

    std::map<uint16_t, TerrainTileMask> remapped;
    for (const auto& [old_tile, mask] : tileMasks) {
        if (static_cast<size_t>(old_tile) >= old_to_new.size()) {
            continue;
        }
        const int new_tile = old_to_new[old_tile];
        if (new_tile < 0) {
            continue;
        }
        const uint16_t dst_tile = static_cast<uint16_t>(new_tile);
        if (remapped.find(dst_tile) == remapped.end()) {
            remapped.emplace(dst_tile, mask);
        }
    }
    tileMasks = std::move(remapped);
}

void TerrainSet::swapTileIndices(uint16_t tile_a, uint16_t tile_b)
{
    if (tile_a == tile_b) {
        return;
    }

    if (emptyTile == tile_a) {
        emptyTile = tile_b;
    } else if (emptyTile == tile_b) {
        emptyTile = tile_a;
    }

    const auto it_a = tileMasks.find(tile_a);
    const auto it_b = tileMasks.find(tile_b);
    const bool has_a = (it_a != tileMasks.end());
    const bool has_b = (it_b != tileMasks.end());
    if (!has_a && !has_b) {
        return;
    }

    const TerrainTileMask mask_a = has_a ? it_a->second : TerrainTileMask { };
    const TerrainTileMask mask_b = has_b ? it_b->second : TerrainTileMask { };
    if (has_a) {
        tileMasks.erase(it_a);
    }
    if (has_b) {
        tileMasks.erase(it_b);
    }
    if (has_a) {
        tileMasks.emplace(tile_b, mask_a);
    }
    if (has_b) {
        tileMasks.emplace(tile_a, mask_b);
    }
}

void TerrainSet::clampTileIndices(int max_tiles)
{
    const int safe_max = std::max(1, max_tiles);
    if (static_cast<int>(emptyTile) >= safe_max) {
        emptyTile = 0U;
    }
    for (auto it = tileMasks.begin(); it != tileMasks.end();) {
        if (static_cast<int>(it->first) >= safe_max || it->second.isEmpty()) {
            it = tileMasks.erase(it);
        } else {
            ++it;
        }
    }
}

std::vector<TerrainCellUpdate> ComputeTerrainPaintUpdates(
    const std::vector<uint16_t>& map,
    const QSize& map_size,
    int max_tiles,
    const TerrainSet& set,
    const QPoint& center,
    uint8_t terrain_id,
    bool erase)
{
    if (map_size.width() <= 0 || map_size.height() <= 0 || max_tiles <= 0) {
        return { };
    }
    const size_t expected_cells = static_cast<size_t>(map_size.width())
        * static_cast<size_t>(map_size.height());
    if (map.size() != expected_cells || !IsInsideMap(center, map_size)) {
        return { };
    }
    if (!erase && (terrain_id == 0U || static_cast<size_t>(terrain_id) > set.terrains.size())) {
        return { };
    }

    if (set.matchType == TerrainMatchType::kEdge4) {
        return SolveEdge4Paint(map, map_size, max_tiles, set, center, terrain_id, erase);
    }
    return SolveCorner4Paint(map, map_size, max_tiles, set, center, terrain_id, erase);
}

QByteArray SerializeTerrainSetsChunk(const std::vector<TerrainSet>& sets)
{
    QByteArray payload;
    payload.reserve(64);
    payload.append(static_cast<char>(kTerrainChunkVersion));

    const uint16_t set_count = static_cast<uint16_t>(
        std::min<size_t>(sets.size(), static_cast<size_t>(TerrainSet::kMaxTerrainSets)));
    AppendUint16LE(&payload, set_count);

    for (size_t set_index = 0U; set_index < static_cast<size_t>(set_count); ++set_index) {
        const TerrainSet& set = sets[set_index];
        const QByteArray set_name = TerrainSet::sanitizeName(set.name).toLatin1();
        const uint8_t set_name_length = static_cast<uint8_t>(
            std::min<qsizetype>(set_name.size(), TerrainSet::kMaxNameLength));
        payload.append(static_cast<char>(set_name_length));
        if (set_name_length > 0U) {
            payload.append(set_name.constData(), static_cast<qsizetype>(set_name_length));
        }

        payload.append(static_cast<char>(static_cast<uint8_t>(set.matchType)));
        AppendUint16LE(&payload, set.emptyTile);

        const uint8_t terrain_count = static_cast<uint8_t>(
            std::min<size_t>(set.terrains.size(), static_cast<size_t>(TerrainSet::kMaxTerrainsPerSet)));
        payload.append(static_cast<char>(terrain_count));
        for (size_t terrain_index = 0U; terrain_index < static_cast<size_t>(terrain_count); ++terrain_index) {
            const TerrainEntry& entry = set.terrains[terrain_index];
            const QColor terrain_color = entry.color.isValid()
                ? entry.color
                : TerrainSet::defaultTerrainColor(static_cast<int>(terrain_index + 1U));
            payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(terrain_color.red(), 0, 255))));
            payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(terrain_color.green(), 0, 255))));
            payload.append(static_cast<char>(static_cast<uint8_t>(std::clamp(terrain_color.blue(), 0, 255))));
            const QByteArray terrain_name = TerrainSet::sanitizeName(entry.name).toLatin1();
            const uint8_t terrain_name_length = static_cast<uint8_t>(
                std::min<qsizetype>(terrain_name.size(), TerrainSet::kMaxNameLength));
            payload.append(static_cast<char>(terrain_name_length));
            if (terrain_name_length > 0U) {
                payload.append(terrain_name.constData(), static_cast<qsizetype>(terrain_name_length));
            }
        }

        std::vector<std::pair<uint16_t, TerrainTileMask>> non_empty_masks;
        non_empty_masks.reserve(std::min(set.tileMasks.size(), kMaxSerializedTileMasks));
        for (const auto& [tile_id, mask] : set.tileMasks) {
            if (!mask.isEmpty() && non_empty_masks.size() < kMaxSerializedTileMasks) {
                non_empty_masks.emplace_back(tile_id, mask);
            }
        }
        AppendUint16LE(&payload, static_cast<uint16_t>(non_empty_masks.size()));
        for (const auto& [tile_id, mask] : non_empty_masks) {
            AppendUint16LE(&payload, tile_id);
            payload.append(static_cast<char>(mask.baseTerrain));
            for (size_t side_index = 0U; side_index < 4U; ++side_index) {
                payload.append(static_cast<char>(mask.sides[side_index]));
            }
        }
    }

    return payload;
}

bool DeserializeTerrainSetsChunk(
    const QByteArray& payload,
    int max_tiles,
    std::vector<TerrainSet>* out_sets)
{
    if (out_sets == nullptr || max_tiles <= 0) {
        return false;
    }

    qsizetype offset = 0;
    uint8_t version = 0U;
    uint16_t set_count = 0U;
    if (!ReadUint8(payload, &offset, &version)
        || version != kTerrainChunkVersion
        || !ReadUint16LE(payload, &offset, &set_count)
        || set_count > static_cast<uint16_t>(TerrainSet::kMaxTerrainSets)) {
        return false;
    }

    std::vector<TerrainSet> parsed_sets;
    parsed_sets.reserve(set_count);

    for (uint16_t set_index = 0U; set_index < set_count; ++set_index) {
        TerrainSet set;
        uint8_t set_name_length = 0U;
        if (!ReadUint8(payload, &offset, &set_name_length)
            || set_name_length > TerrainSet::kMaxNameLength
            || offset + static_cast<qsizetype>(set_name_length) > payload.size()) {
            return false;
        }
        if (set_name_length > 0U) {
            set.name = TerrainSet::sanitizeName(QString::fromLatin1(
                payload.constData() + offset,
                static_cast<qsizetype>(set_name_length)));
            offset += static_cast<qsizetype>(set_name_length);
        }

        uint8_t match_type_raw = 0U;
        uint16_t empty_tile = 0U;
        uint8_t terrain_count = 0U;
        if (!ReadUint8(payload, &offset, &match_type_raw)
            || match_type_raw > static_cast<uint8_t>(TerrainMatchType::kCorner4)
            || !ReadUint16LE(payload, &offset, &empty_tile)
            || !ReadUint8(payload, &offset, &terrain_count)
            || terrain_count > TerrainSet::kMaxTerrainsPerSet) {
            return false;
        }
        set.matchType = static_cast<TerrainMatchType>(match_type_raw);
        set.emptyTile = (static_cast<int>(empty_tile) < max_tiles) ? empty_tile : uint16_t { 0U };

        set.terrains.reserve(terrain_count);
        for (uint8_t terrain_index = 0U; terrain_index < terrain_count; ++terrain_index) {
            uint8_t red = 0U;
            uint8_t green = 0U;
            uint8_t blue = 0U;
            uint8_t terrain_name_length = 0U;
            if (!ReadUint8(payload, &offset, &red)
                || !ReadUint8(payload, &offset, &green)
                || !ReadUint8(payload, &offset, &blue)
                || !ReadUint8(payload, &offset, &terrain_name_length)
                || terrain_name_length > TerrainSet::kMaxNameLength
                || offset + static_cast<qsizetype>(terrain_name_length) > payload.size()) {
                return false;
            }
            QString terrain_name;
            if (terrain_name_length > 0U) {
                terrain_name = TerrainSet::sanitizeName(QString::fromLatin1(
                    payload.constData() + offset,
                    static_cast<qsizetype>(terrain_name_length)));
                offset += static_cast<qsizetype>(terrain_name_length);
            }
            set.terrains.push_back(TerrainEntry { terrain_name, QColor(red, green, blue) });
        }

        uint16_t mask_count = 0U;
        if (!ReadUint16LE(payload, &offset, &mask_count)
            || mask_count > static_cast<uint16_t>(kMaxSerializedTileMasks)) {
            return false;
        }
        for (uint16_t mask_index = 0U; mask_index < mask_count; ++mask_index) {
            uint16_t tile_id = 0U;
            TerrainTileMask mask;
            if (!ReadUint16LE(payload, &offset, &tile_id)
                || !ReadUint8(payload, &offset, &mask.baseTerrain)
                || !ReadUint8(payload, &offset, &mask.sides[0])
                || !ReadUint8(payload, &offset, &mask.sides[1])
                || !ReadUint8(payload, &offset, &mask.sides[2])
                || !ReadUint8(payload, &offset, &mask.sides[3])) {
                return false;
            }
            if (static_cast<int>(tile_id) < max_tiles && !mask.isEmpty()) {
                if (mask.baseTerrain > terrain_count) {
                    mask.baseTerrain = 0U;
                }
                for (uint8_t& side : mask.sides) {
                    if (side > terrain_count) {
                        side = 0U;
                    }
                }
                if (!mask.isEmpty()) {
                    set.tileMasks[tile_id] = mask;
                }
            }
        }

        parsed_sets.push_back(std::move(set));
    }

    if (offset != payload.size()) {
        return false;
    }

    *out_sets = std::move(parsed_sets);
    return true;
}

} // namespace vchar64
