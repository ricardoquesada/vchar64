/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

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

#include "state.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include <QList>
#include <QObject>
#include <QPoint>
#include <QRandomGenerator>
#include <QRect>
#include <QSize>
#include <QString>
#include <QTime>
#include <QUndoStack>
#include <QtGlobal>

#include "commands.h"
#include "core/animation.h"
#include "core/assetoptimizer.h"
#include "core/binaryio.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/terrainset.h"

namespace {

using ::vchar64::MapLinearIndex;
using ::vchar64::TileTableOffset;

struct StartupBanner {
    const char* text;
    size_t length;
};

constexpr std::array<QPoint, 4> kFloodFillNeighbors = {
    QPoint { -1, 0 },
    QPoint { 1, 0 },
    QPoint { 0, -1 },
    QPoint { 0, 1 },
};

// Resolves a bank selector where negative values denote `active_bank` and
// out-of-range positive indices fall back safely to Bank 0.
[[nodiscard]] int ResolveBankIndex(int bank_index, int active_bank, int bank_count) noexcept
{
    if (bank_index < 0) {
        return std::clamp(active_bank, 0, std::max(0, bank_count - 1));
    }
    return (bank_index < bank_count) ? bank_index : 0;
}

// Inserts a single row filled with `fill_value` at `row` in a row-major
// `width`-column map or color buffer.
template <typename T>
void InsertPlaneRow(std::vector<T>& plane, int width, int row, T fill_value)
{
    const size_t insert_offset = static_cast<size_t>(row) * static_cast<size_t>(width);
    plane.insert(plane.begin() + static_cast<std::ptrdiff_t>(insert_offset), static_cast<size_t>(width), fill_value);
}

// Deletes `row` from a row-major `width`-column map or color buffer.
template <typename T>
void DeletePlaneRow(std::vector<T>& plane, int width, int row)
{
    const size_t erase_offset = static_cast<size_t>(row) * static_cast<size_t>(width);
    plane.erase(
        plane.begin() + static_cast<std::ptrdiff_t>(erase_offset),
        plane.begin() + static_cast<std::ptrdiff_t>(erase_offset + static_cast<size_t>(width)));
}

// Moves the element at `from_index` to `to_index` in `elements`, preserving
// the relative order of all other elements.
template <typename T>
void MoveVectorElement(std::vector<T>& elements, int from_index, int to_index)
{
    if (from_index < 0 || to_index < 0
        || from_index >= static_cast<int>(elements.size())
        || to_index >= static_cast<int>(elements.size())) {
        return;
    }
    T item = std::move(elements[static_cast<size_t>(from_index)]);
    elements.erase(elements.begin() + static_cast<std::ptrdiff_t>(from_index));
    elements.insert(elements.begin() + static_cast<std::ptrdiff_t>(to_index), std::move(item));
}

// Inserts a single column filled with `fill_value` at `col` (`0..width`) in a
// row-major `width x height` buffer.
template <typename T>
void InsertPlaneColumn(std::vector<T>& plane, int width, int height, int col, T fill_value)
{
    const int new_width = width + 1;
    std::vector<T> resized(static_cast<size_t>(new_width) * static_cast<size_t>(height), fill_value);
    for (int row = 0; row < height; ++row) {
        const size_t src_row = static_cast<size_t>(row) * static_cast<size_t>(width);
        const size_t dst_row = static_cast<size_t>(row) * static_cast<size_t>(new_width);
        std::copy_n(plane.data() + src_row, static_cast<size_t>(col), resized.data() + dst_row);
        std::copy_n(
            plane.data() + src_row + static_cast<size_t>(col),
            static_cast<size_t>(width - col),
            resized.data() + dst_row + static_cast<size_t>(col + 1));
    }
    plane = std::move(resized);
}

// Deletes column `col` (`0..width - 1`) from a row-major `width x height` buffer.
template <typename T>
void DeletePlaneColumn(std::vector<T>& plane, int width, int height, int col)
{
    const int new_width = width - 1;
    std::vector<T> resized(static_cast<size_t>(new_width) * static_cast<size_t>(height));
    for (int row = 0; row < height; ++row) {
        const size_t src_row = static_cast<size_t>(row) * static_cast<size_t>(width);
        const size_t dst_row = static_cast<size_t>(row) * static_cast<size_t>(new_width);
        std::copy_n(plane.data() + src_row, static_cast<size_t>(col), resized.data() + dst_row);
        std::copy_n(
            plane.data() + src_row + static_cast<size_t>(col + 1),
            static_cast<size_t>(width - col - 1),
            resized.data() + dst_row + static_cast<size_t>(col));
    }
    plane = std::move(resized);
}

// Shifts entities and trigger zones when a blank row is inserted at `row`,
// keeping all coordinates within `new_size`.
void ShiftEntityLayerOnRowInsert(vchar64::MapEntityLayer& layer, int row, const QSize& new_size)
{
    for (vchar64::MapEntity& entity : layer.entities) {
        if (static_cast<int>(entity.y) >= row) {
            entity.y = static_cast<uint16_t>(static_cast<int>(entity.y) + 1);
        }
    }
    for (vchar64::MapTriggerZone& zone : layer.zones) {
        const int top = static_cast<int>(zone.y);
        const int bottom = top + static_cast<int>(zone.height);
        if (top >= row) {
            zone.y = static_cast<uint16_t>(top + 1);
        } else if (bottom > row) {
            zone.height = static_cast<uint16_t>(static_cast<int>(zone.height) + 1);
        }
    }
    layer.clampToMapSize(new_size);
}

// Drops or shifts entities and trigger zones when `row` is deleted, keeping
// all surviving coordinates within `new_size`.
void ShiftEntityLayerOnRowDelete(vchar64::MapEntityLayer& layer, int row, const QSize& new_size)
{
    std::vector<vchar64::MapEntity> kept_entities;
    kept_entities.reserve(layer.entities.size());
    for (vchar64::MapEntity entity : layer.entities) {
        const int entity_y = static_cast<int>(entity.y);
        if (entity_y == row) {
            continue;
        }
        if (entity_y > row) {
            entity.y = static_cast<uint16_t>(entity_y - 1);
        }
        kept_entities.push_back(entity);
    }
    layer.entities = std::move(kept_entities);

    std::vector<vchar64::MapTriggerZone> kept_zones;
    kept_zones.reserve(layer.zones.size());
    for (vchar64::MapTriggerZone zone : layer.zones) {
        const int top = static_cast<int>(zone.y);
        const int bottom = top + static_cast<int>(zone.height);
        if (top > row) {
            zone.y = static_cast<uint16_t>(top - 1);
            kept_zones.push_back(std::move(zone));
        } else if (bottom <= row) {
            kept_zones.push_back(std::move(zone));
        } else if (zone.height > 1U) {
            zone.height = static_cast<uint16_t>(static_cast<int>(zone.height) - 1);
            kept_zones.push_back(std::move(zone));
        }
    }
    layer.zones = std::move(kept_zones);
    layer.clampToMapSize(new_size);
}

// Shifts entities and trigger zones when a blank column is inserted at `col`,
// keeping all coordinates within `new_size`.
void ShiftEntityLayerOnColumnInsert(vchar64::MapEntityLayer& layer, int col, const QSize& new_size)
{
    for (vchar64::MapEntity& entity : layer.entities) {
        if (static_cast<int>(entity.x) >= col) {
            entity.x = static_cast<uint16_t>(static_cast<int>(entity.x) + 1);
        }
    }
    for (vchar64::MapTriggerZone& zone : layer.zones) {
        const int left = static_cast<int>(zone.x);
        const int right = left + static_cast<int>(zone.width);
        if (left >= col) {
            zone.x = static_cast<uint16_t>(left + 1);
        } else if (right > col) {
            zone.width = static_cast<uint16_t>(static_cast<int>(zone.width) + 1);
        }
    }
    layer.clampToMapSize(new_size);
}

// Drops or shifts entities and trigger zones when `col` is deleted, keeping
// all surviving coordinates within `new_size`.
void ShiftEntityLayerOnColumnDelete(vchar64::MapEntityLayer& layer, int col, const QSize& new_size)
{
    std::vector<vchar64::MapEntity> kept_entities;
    kept_entities.reserve(layer.entities.size());
    for (vchar64::MapEntity entity : layer.entities) {
        const int entity_x = static_cast<int>(entity.x);
        if (entity_x == col) {
            continue;
        }
        if (entity_x > col) {
            entity.x = static_cast<uint16_t>(entity_x - 1);
        }
        kept_entities.push_back(entity);
    }
    layer.entities = std::move(kept_entities);

    std::vector<vchar64::MapTriggerZone> kept_zones;
    kept_zones.reserve(layer.zones.size());
    for (vchar64::MapTriggerZone zone : layer.zones) {
        const int left = static_cast<int>(zone.x);
        const int right = left + static_cast<int>(zone.width);
        if (left > col) {
            zone.x = static_cast<uint16_t>(left - 1);
            kept_zones.push_back(std::move(zone));
        } else if (right <= col) {
            kept_zones.push_back(std::move(zone));
        } else if (zone.width > 1U) {
            zone.width = static_cast<uint16_t>(static_cast<int>(zone.width) - 1);
            kept_zones.push_back(std::move(zone));
        }
    }
    layer.zones = std::move(kept_zones);
    layer.clampToMapSize(new_size);
}

constexpr char kHello64[] = "                                        "
                            "    **** COMMODORE 64 BASIC V2 ****     "
                            "                                        "
                            " 64K RAM SYSTEM  38911 BASIC BYTES FREE ";

constexpr char kHello128[] = "                                        "
                             " COMMODORE BASIC V7.0 122365 BYTES FREE "
                             "   (C)1986 COMMODORE ELECTRONICS, LTD.  "
                             "         (C)1977 MICROSOFT CORP.        "
                             "           ALL RIGHTS RESERVED          ";

constexpr std::array<StartupBanner, 2> kStartupBanners = { {
    { kHello64, sizeof(kHello64) - 1U },
    { kHello128, sizeof(kHello128) - 1U },
} };

// Returns true when `mode` is one of the five supported VIC-II display modes.
[[nodiscard]] bool IsValidCharacterMode(State::CharacterMode mode) noexcept
{
    switch (mode) {
    case State::CHARACTER_MODE_HIRES:
    case State::CHARACTER_MODE_MULTICOLOR:
    case State::CHARACTER_MODE_EXTENDED_COLOR:
    case State::CHARACTER_MODE_BITMAP_HIRES:
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return true;
    }
    return false;
}

// Returns true when `properties` satisfy tile dimension, interleave, and
// layout bounds for `mode`.
[[nodiscard]] bool IsValidTileProperties(
    const State::TileProperties& properties,
    State::CharacterMode mode) noexcept
{
    return State::isValidTileProperties(properties, mode);
}

// Reconciles all dependent buffers and metadata of `bank` against its
// `characterMode` and `tileProperties` so every bank inserted into `_banks`
// satisfies VChar64's per-bank invariants (charset length, color capacities,
// arbitrary tileTable geometry and char bounds, and tile/char metadata caps).
void NormalizeCharsetBankInvariants(
    State::CharsetBank& bank,
    State::CharacterMode fallback_mode)
{
    bank.name = bank.name.trimmed().left(State::kMaxBankNameLength);
    if (!IsValidCharacterMode(bank.characterMode)) {
        bank.characterMode = IsValidCharacterMode(fallback_mode)
            ? fallback_mode
            : State::CHARACTER_MODE_HIRES;
    }

    const bool bank_is_bitmap = State::isBitmapMode(bank.characterMode);
    const int bank_max_allowed = State::maxAllowedTiles(bank.characterMode);

    if (!IsValidTileProperties(bank.tileProperties, bank.characterMode)) {
        const bool valid_size = bank.tileProperties.size.width() >= 1
            && bank.tileProperties.size.width() <= State::MAX_TILE_WIDTH
            && bank.tileProperties.size.height() >= 1
            && bank.tileProperties.size.height() <= State::MAX_TILE_HEIGHT;
        if (valid_size && bank.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
            bank.tileProperties.interleaved = 1;
            bank.tileProperties.tileCount = std::clamp(bank.tileProperties.tileCount, 1, bank_max_allowed);
        } else if (valid_size && bank.tileProperties.layoutMode == State::TILE_LAYOUT_FORMULA_SHEET && bank_is_bitmap) {
            bank.tileProperties.layoutMode = State::TILE_LAYOUT_FORMULA;
            bank.tileProperties.interleaved = 1;
            bank.tileProperties.tileCount = 0;
        }
        if (!IsValidTileProperties(bank.tileProperties, bank.characterMode)) {
            bank.tileProperties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
        }
    }

    if (bank_is_bitmap) {
        if (bank.charset.empty() || (bank.charset.size() % 8U) != 0U
            || bank.charset.size() > static_cast<size_t>(State::kMaxBitmapChars) * 8U) {
            const size_t aligned = bank.charset.empty()
                ? static_cast<size_t>(State::CHAR_BUFFER_SIZE)
                : std::clamp(
                      bank.charset.size() - (bank.charset.size() % 8U),
                      size_t { 8U },
                      static_cast<size_t>(State::kMaxBitmapChars) * 8U);
            bank.charset.resize(aligned, uint8_t { 0U });
        }
    } else if (bank.charset.size() != static_cast<size_t>(State::CHAR_BUFFER_SIZE)) {
        bank.charset.resize(static_cast<size_t>(State::CHAR_BUFFER_SIZE), uint8_t { 0U });
    }

    const int bank_char_limit = std::max(1, static_cast<int>(bank.charset.size() / 8U));
    const uint16_t bank_max_char_index = static_cast<uint16_t>(bank_char_limit - 1);

    if (bank.tileColors.size() != static_cast<size_t>(bank_max_allowed)) {
        bank.tileColors.resize(static_cast<size_t>(bank_max_allowed), State::TILE_COLORS_DEFAULT);
    }
    for (uint8_t& color_entry : bank.tileColors) {
        color_entry &= 0x0FU;
    }
    if (bank.tileScreenColors.size() != static_cast<size_t>(bank_max_allowed)) {
        bank.tileScreenColors.resize(static_cast<size_t>(bank_max_allowed), State::kDefaultScreenColor);
    }
    if (bank.charColors.size() != static_cast<size_t>(bank_char_limit)) {
        bank.charColors.resize(static_cast<size_t>(bank_char_limit), State::TILE_COLORS_DEFAULT);
    }
    for (uint8_t& color_entry : bank.charColors) {
        color_entry &= 0x0FU;
    }
    if (bank_is_bitmap) {
        if (bank.charScreenColors.size() != static_cast<size_t>(bank_char_limit)) {
            bank.charScreenColors.resize(static_cast<size_t>(bank_char_limit), State::kDefaultScreenColor);
        }
    } else {
        bank.charScreenColors.clear();
    }
    if (!bank.charMaterials.empty()) {
        if (bank.charMaterials.size() > static_cast<size_t>(bank_char_limit)) {
            bank.charMaterials.resize(static_cast<size_t>(bank_char_limit));
        }
        bool any_non_zero_material = false;
        for (uint8_t& material_entry : bank.charMaterials) {
            material_entry &= State::kMaxCharMaterial;
            if (material_entry != 0U) {
                any_non_zero_material = true;
            }
        }
        if (!any_non_zero_material) {
            bank.charMaterials.clear();
        }
    }

    const bool bank_arbitrary = (bank.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY);
    const size_t bank_tile_area = static_cast<size_t>(std::max(1, bank.tileProperties.size.width()))
        * static_cast<size_t>(std::max(1, bank.tileProperties.size.height()));
    if (bank_arbitrary) {
        bank.tileProperties.tileCount = std::clamp(bank.tileProperties.tileCount, 1, bank_max_allowed);
        const size_t expected_entries = static_cast<size_t>(bank.tileProperties.tileCount) * bank_tile_area;
        bank.tileTable.resize(expected_entries, uint16_t { 0U });
        for (uint16_t& entry : bank.tileTable) {
            if (entry > bank_max_char_index) {
                entry = bank_max_char_index;
            }
        }
    } else {
        bank.tileProperties.tileCount = 0;
        bank.tileTable.clear();
    }

    const size_t bank_tile_limit = static_cast<size_t>(
        bank_arbitrary
            ? bank.tileProperties.tileCount
            : State::formulaMaxTiles(bank.tileProperties, bank_char_limit));
    if (!bank.tileTags.empty()) {
        if (bank.tileTags.size() > bank_tile_limit) {
            bank.tileTags.resize(bank_tile_limit);
        }
        const bool any_non_zero_tag = std::any_of(
            bank.tileTags.begin(),
            bank.tileTags.end(),
            [](uint8_t tag) noexcept { return tag != 0U; });
        if (!any_non_zero_tag) {
            bank.tileTags.clear();
        }
    }
    if (!bank.tileNames.empty()) {
        if (bank.tileNames.size() > bank_tile_limit) {
            bank.tileNames.resize(bank_tile_limit);
        }
        bool any_non_empty_name = false;
        for (QString& tile_name : bank.tileNames) {
            tile_name = State::sanitizeTileName(tile_name);
            if (!tile_name.isEmpty()) {
                any_non_empty_name = true;
            }
        }
        if (!any_non_empty_name) {
            bank.tileNames.clear();
        }
    }
}

// Effective row stride and horizontal tile capacity for a 2D Charset Sheet.
struct SheetGridMetrics {
    int row_stride = 1;
    int tiles_per_row = 1;
};

// Computes the character row stride and tiles-per-row for a
// `TILE_LAYOUT_FORMULA_SHEET` grid given `tile_width`.
[[nodiscard]] SheetGridMetrics ComputeSheetGridMetrics(
    const State::TileProperties& properties,
    int tile_width) noexcept
{
    const int safe_tile_width = std::max(1, tile_width);
    const int row_stride = std::max(safe_tile_width, properties.interleaved);
    const int tiles_per_row = std::max(1, row_stride / safe_tile_width);
    return SheetGridMetrics { row_stride, tiles_per_row };
}

// Returns true when `size`, `maps`, and `color_maps` satisfy map dimension
// bounds, map count limits, per-plane cell caps, and exact buffer lengths.
// When `require_color_maps` is false, an empty `color_maps` vector is accepted
// so callers can default-fill per-cell colors to `TILE_COLORS_DEFAULT`.
[[nodiscard]] bool AreValidMapBuffers(
    const QSize& size,
    const std::vector<State::MapBuffer>& maps,
    const std::vector<State::ColorMapBuffer>& color_maps,
    bool require_color_maps) noexcept
{
    const int map_width = size.width();
    const int map_height = size.height();
    if (map_width < 1 || map_width > State::kMaxMapDim
        || map_height < 1 || map_height > State::kMaxMapDim) {
        return false;
    }
    if (maps.empty() || maps.size() > static_cast<size_t>(State::kMaxMaps)) {
        return false;
    }

    const uint64_t expected_cells_u64 = static_cast<uint64_t>(map_width)
        * static_cast<uint64_t>(map_height);
    if (expected_cells_u64 > static_cast<uint64_t>(State::kMaxMapCells)) {
        return false;
    }

    const uint64_t total_cells_u64 = static_cast<uint64_t>(maps.size()) * expected_cells_u64;
    if (total_cells_u64 > static_cast<uint64_t>(State::kMaxTotalMapCells)) {
        return false;
    }

    const size_t expected_cells = static_cast<size_t>(expected_cells_u64);
    for (const State::MapBuffer& map_buffer : maps) {
        if (map_buffer.size() != expected_cells) {
            return false;
        }
    }

    if (require_color_maps || !color_maps.empty()) {
        if (color_maps.size() != maps.size()) {
            return false;
        }
        for (const State::ColorMapBuffer& color_buffer : color_maps) {
            if (color_buffer.size() != expected_cells) {
                return false;
            }
        }
    }
    return true;
}

// Resizes `plane` from `old_size` to `new_size`, copying the overlapping
// top-left rectangle and padding newly exposed cells with `fill_value`.
template <typename BufferT, typename FillT>
void ResizeSinglePlane(
    BufferT& plane,
    const QSize& old_size,
    const QSize& new_size,
    FillT fill_value)
{
    const size_t new_cell_count = static_cast<size_t>(new_size.width())
        * static_cast<size_t>(new_size.height());
    const int rows_to_copy = std::min(new_size.height(), old_size.height());
    const int cols_to_copy = std::min(new_size.width(), old_size.width());
    const typename BufferT::value_type typed_fill = static_cast<typename BufferT::value_type>(fill_value);

    BufferT new_plane(new_cell_count, typed_fill);
    for (int row = 0; row < rows_to_copy; ++row) {
        const size_t src_row_offset = static_cast<size_t>(row) * static_cast<size_t>(old_size.width());
        const size_t dst_row_offset = static_cast<size_t>(row) * static_cast<size_t>(new_size.width());
        std::copy_n(
            plane.data() + src_row_offset,
            static_cast<size_t>(cols_to_copy),
            new_plane.data() + dst_row_offset);
    }
    plane = std::move(new_plane);
}

// Resizes every plane in `planes` from its matching entry in `old_sizes`
// (falling back to `fallback_old_size`) to `new_size`, padding newly exposed
// cells with `fill_value`.
template <typename BufferT, typename FillT>
void ResizeMapPlanesVariable(
    std::vector<BufferT>& planes,
    const std::vector<QSize>& old_sizes,
    const QSize& fallback_old_size,
    const QSize& new_size,
    FillT fill_value)
{
    for (size_t i = 0U; i < planes.size(); ++i) {
        if (planes[i].empty()) {
            continue;
        }
        const QSize old_size = (i < old_sizes.size() && old_sizes[i].isValid())
            ? old_sizes[i]
            : fallback_old_size;
        ResizeSinglePlane(planes[i], old_size, new_size, fill_value);
    }
}

// Clamps every TerrainSet in `terrain_sets` (scoped to `target_bank` when >= 0)
// to `[0, max_tiles - 1]`. Returns true if any TerrainSet changed.
[[nodiscard]] bool ClampTerrainSetsToMaxTiles(
    std::vector<vchar64::TerrainSet>& terrain_sets,
    int max_tiles,
    int target_bank = -1)
{
    bool changed = false;
    for (vchar64::TerrainSet& terrain_set : terrain_sets) {
        if (target_bank >= 0 && terrain_set.bankIndex != target_bank) {
            continue;
        }
        const vchar64::TerrainSet before = terrain_set;
        terrain_set.clampTileIndices(max_tiles);
        if (terrain_set != before) {
            changed = true;
        }
    }
    return changed;
}

// Shifts elements inside each `limit`-wide bank (`bank_count` = 4 in ECM, 1
// otherwise) right by 1 at `char_index`, filling `char_index` with `fill_value`.
template <typename BufferT, typename ValueT>
void ShiftBanksRightForInsert(
    BufferT& buffer,
    int char_index,
    int limit,
    int bank_count,
    const ValueT& fill_value)
{
    for (int bank = 0; bank < bank_count; ++bank) {
        const size_t bank_offset = static_cast<size_t>(bank) * static_cast<size_t>(limit);
        if (bank_offset + static_cast<size_t>(limit) > buffer.size()) {
            continue;
        }
        for (int i = limit - 1; i > char_index; --i) {
            buffer[bank_offset + static_cast<size_t>(i)] = buffer[bank_offset + static_cast<size_t>(i - 1)];
        }
        buffer[bank_offset + static_cast<size_t>(char_index)] = fill_value;
    }
}

// Shifts elements inside each `limit`-wide bank (`bank_count` = 4 in ECM, 1
// otherwise) left by 1 starting at `char_index`, filling `limit - 1` with `fill_value`.
template <typename BufferT, typename ValueT>
void ShiftBanksLeftForDelete(
    BufferT& buffer,
    int char_index,
    int limit,
    int bank_count,
    const ValueT& fill_value)
{
    for (int bank = 0; bank < bank_count; ++bank) {
        const size_t bank_offset = static_cast<size_t>(bank) * static_cast<size_t>(limit);
        if (bank_offset + static_cast<size_t>(limit) > buffer.size()) {
            continue;
        }
        for (int i = char_index; i < limit - 1; ++i) {
            buffer[bank_offset + static_cast<size_t>(i)] = buffer[bank_offset + static_cast<size_t>(i + 1)];
        }
        buffer[bank_offset + static_cast<size_t>(limit - 1)] = fill_value;
    }
}

// Drops tile animations (scoped to `target_bank` when >= 0) whose
// `sourceTile >= max_tiles` and prunes out-of-range animation frames (dropping
// an animation if all of its frames become invalid). Returns true when
// `animation_set.tileAnimations` was modified.
[[nodiscard]] bool ClampTileAnimations(
    vchar64::AnimationSet& animation_set,
    int max_tiles,
    int target_bank = -1)
{
    const int safe_max = std::max(1, max_tiles);
    std::vector<vchar64::TileAnimation> filtered;
    filtered.reserve(animation_set.tileAnimations.size());
    bool modified = false;
    for (const vchar64::TileAnimation& animation : animation_set.tileAnimations) {
        if (target_bank >= 0 && animation.bankIndex != target_bank) {
            filtered.push_back(animation);
            continue;
        }
        if (static_cast<int>(animation.sourceTile) >= safe_max) {
            modified = true;
            continue;
        }
        vchar64::TileAnimation kept = animation;
        const bool had_frames = !kept.frames.empty();
        kept.frames.erase(
            std::remove_if(
                kept.frames.begin(),
                kept.frames.end(),
                [safe_max](const vchar64::TileAnimationFrame& frame) noexcept {
                    return static_cast<int>(frame.tileIndex) >= safe_max;
                }),
            kept.frames.end());
        if (kept.frames.size() != animation.frames.size()) {
            modified = true;
        }
        if (had_frames && kept.frames.empty()) {
            modified = true;
            continue;
        }
        filtered.push_back(std::move(kept));
    }
    if (modified) {
        animation_set.tileAnimations = std::move(filtered);
    }
    return modified;
}

// Drops charset cycle animations (scoped to `target_bank` when >= 0) whose
// `charIndex >= max_chars`. Returns true when `animation_set.charCycles` was
// modified.
[[nodiscard]] bool ClampCharCycleAnimations(
    vchar64::AnimationSet& animation_set,
    int max_chars,
    int target_bank = -1)
{
    const int safe_max = std::max(1, max_chars);
    const size_t before_size = animation_set.charCycles.size();
    animation_set.charCycles.erase(
        std::remove_if(
            animation_set.charCycles.begin(),
            animation_set.charCycles.end(),
            [safe_max, target_bank](const vchar64::CharCycleAnimation& cycle) noexcept {
                if (target_bank >= 0 && cycle.bankIndex != target_bank) {
                    return false;
                }
                return static_cast<int>(cycle.charIndex) >= safe_max;
            }),
        animation_set.charCycles.end());
    return animation_set.charCycles.size() != before_size;
}

// Remaps `animation_set.tileAnimations` (scoped to `target_bank` when >= 0)
// after removing Arbitrary tile `remove_index`: drops animations whose
// `sourceTile == remove_index`, drops frames referencing `remove_index`
// (dropping animations that lose all frames), and decrements indices above
// `remove_index`. Returns true if modified.
[[nodiscard]] bool RemapTileAnimationsOnRemove(
    vchar64::AnimationSet& animation_set,
    int remove_index,
    int target_bank = -1)
{
    const uint16_t deleted_tile = static_cast<uint16_t>(remove_index);
    std::vector<vchar64::TileAnimation> remapped;
    remapped.reserve(animation_set.tileAnimations.size());
    bool modified = false;
    for (const vchar64::TileAnimation& animation : animation_set.tileAnimations) {
        if (target_bank >= 0 && animation.bankIndex != target_bank) {
            remapped.push_back(animation);
            continue;
        }
        if (animation.sourceTile == deleted_tile) {
            modified = true;
            continue;
        }
        vchar64::TileAnimation kept = animation;
        if (kept.sourceTile > deleted_tile) {
            --kept.sourceTile;
            modified = true;
        }
        const bool had_frames = !kept.frames.empty();
        std::vector<vchar64::TileAnimationFrame> kept_frames;
        kept_frames.reserve(kept.frames.size());
        for (const vchar64::TileAnimationFrame& frame : kept.frames) {
            if (frame.tileIndex == deleted_tile) {
                modified = true;
                continue;
            }
            vchar64::TileAnimationFrame next_frame = frame;
            if (next_frame.tileIndex > deleted_tile) {
                --next_frame.tileIndex;
                modified = true;
            }
            kept_frames.push_back(next_frame);
        }
        if (had_frames && kept_frames.empty()) {
            modified = true;
            continue;
        }
        kept.frames = std::move(kept_frames);
        remapped.push_back(std::move(kept));
    }
    if (modified) {
        animation_set.tileAnimations = std::move(remapped);
    }
    return modified;
}

// Invokes `callback(uint16_t& cell)` for every cell across all maps whose
// effective charset bank equals `target_bank`. When `room_bank_overrides` is
// non-null, resolves per-room overrides from `*room_bank_overrides` instead of
// `state`'s live room bank overrides (for example, when clamping a staged
// `TilesetSnapshot` after pruning incompatible overrides). Fast-paths
// single-bank projects.
template <typename CallbackT>
void VisitMapCellsForBank(
    const State& state,
    std::vector<State::MapBuffer>& maps,
    int target_bank,
    CallbackT&& callback,
    const std::vector<State::RoomBankMap>* room_bank_overrides = nullptr)
{
    if (state.bankCount() <= 1) {
        for (State::MapBuffer& map_buffer : maps) {
            for (uint16_t& cell : map_buffer) {
                callback(cell);
            }
        }
        return;
    }
    const int bank_count = state.bankCount();
    const int map_count = static_cast<int>(maps.size());
    for (int map_index = 0; map_index < map_count; ++map_index) {
        State::MapBuffer& map_buffer = maps[static_cast<size_t>(map_index)];
        const QSize map_size = state.getMapSize(map_index);
        const int map_width = std::max(1, map_size.width());
        const int map_height = std::max(1, map_size.height());
        const State::RoomBankMap* const overrides = (room_bank_overrides != nullptr)
            ? ((static_cast<size_t>(map_index) < room_bank_overrides->size())
                      ? &(*room_bank_overrides)[static_cast<size_t>(map_index)]
                      : nullptr)
            : &state.roomBankOverridesForMap(map_index);
        const int default_bank = state.mapBankIndex(map_index);
        if (overrides == nullptr || overrides->empty()) {
            if (default_bank != target_bank) {
                continue;
            }
            for (uint16_t& cell : map_buffer) {
                callback(cell);
            }
            continue;
        }
        for (int y = 0; y < map_height; ++y) {
            for (int x = 0; x < map_width; ++x) {
                const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(map_width)
                    + static_cast<size_t>(x);
                if (offset >= map_buffer.size()) {
                    continue;
                }
                int cell_bank = default_bank;
                const int room_index = state.roomIndexForCell(QPoint(x, y), map_index);
                if (room_index >= 0) {
                    const auto it = overrides->find(room_index);
                    if (it != overrides->end()) {
                        cell_bank = std::clamp(it->second, 0, bank_count - 1);
                    }
                }
                if (cell_bank == target_bank) {
                    callback(map_buffer[offset]);
                }
            }
        }
    }
}

// Clamps every terrain set's `bankIndex` into `[0, bankCount() - 1]` and its
// tile indices against that bank's tile limit rather than the active bank.
void ClampTerrainSetsPerBank(
    const State& state,
    std::vector<vchar64::TerrainSet>& sets)
{
    const int max_bank_index = std::max(0, state.bankCount() - 1);
    for (vchar64::TerrainSet& set : sets) {
        set.bankIndex = std::clamp(set.bankIndex, 0, max_bank_index);
        set.clampTileIndices(state.maxTilesForBank(set.bankIndex));
    }
}

// Clamps an animation set's bank indices, per-bank tile animation indices, and
// charset cycle character indices against `state`'s active geometry and banks.
void ClampAnimationSetPerBank(
    const State& state,
    vchar64::AnimationSet& animation_set)
{
    const int bank_count = std::max(1, state.bankCount());
    animation_set.tileAnimations.erase(
        std::remove_if(
            animation_set.tileAnimations.begin(),
            animation_set.tileAnimations.end(),
            [bank_count](const vchar64::TileAnimation& animation) noexcept {
                return animation.bankIndex < 0 || animation.bankIndex >= bank_count;
            }),
        animation_set.tileAnimations.end());
    animation_set.charCycles.erase(
        std::remove_if(
            animation_set.charCycles.begin(),
            animation_set.charCycles.end(),
            [bank_count](const vchar64::CharCycleAnimation& cycle) noexcept {
                return cycle.bankIndex < 0 || cycle.bankIndex >= bank_count;
            }),
        animation_set.charCycles.end());
    for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
        static_cast<void>(ClampTileAnimations(animation_set, state.maxTilesForBank(bank_index), bank_index));
        static_cast<void>(ClampCharCycleAnimations(animation_set, state.activeCharCountForBank(bank_index), bank_index));
    }
}

// Bijective tile-and-physical-char swap plan for Formulaic ECM tilesets, where
// physical glyphs 0..63 are shared across the 4 ECM background banks.
struct FormulaicEcmTileSwapPlan {
    std::vector<std::pair<int, int>> physical_char_swaps;
    std::vector<std::pair<int, int>> tile_swaps;
    std::vector<uint16_t> tile_remap;
};

// Computes a bijective Formulaic ECM swap plan covering `tile_a <-> tile_b` and
// all sibling ECM bank tile pairs sharing those physical glyphs. Returns false
// when swapping would cross ECM background banks, repeat/overlap physical
// glyphs, or scramble any bank-straddling sibling tile.
[[nodiscard]] bool BuildFormulaicEcmTileSwapPlan(
    const State& state,
    int tile_a,
    int tile_b,
    FormulaicEcmTileSwapPlan* out_plan)
{
    if (state.isArbitraryTileLayout() || !state.isExtendedColorMode()
        || !state.isValidTileIndex(tile_a) || !state.isValidTileIndex(tile_b)
        || tile_a == tile_b) {
        return false;
    }

    const State::TileProperties properties = state.tileProperties();
    const int tile_width = properties.size.width();
    const int tile_height = properties.size.height();
    const int char_limit = state.activeCharCount();
    const int total_tiles = state.maxTiles();

    std::array<int, State::ECM_CHAR_COUNT> physical_remap { };
    for (int i = 0; i < State::ECM_CHAR_COUNT; ++i) {
        physical_remap[static_cast<size_t>(i)] = i;
    }
    std::array<bool, State::ECM_CHAR_COUNT> touched { };

    FormulaicEcmTileSwapPlan plan;
    for (int y = 0; y < tile_height; ++y) {
        for (int x = 0; x < tile_width; ++x) {
            const int char_a = state.getTileCharIndex(tile_a, x, y);
            const int char_b = state.getTileCharIndex(tile_b, x, y);
            if (char_a < 0 || char_a >= char_limit || char_b < 0 || char_b >= char_limit) {
                return false;
            }
            if ((char_a & 0xC0) != (char_b & 0xC0)) {
                return false;
            }
            const int phys_a = char_a & 0x3F;
            const int phys_b = char_b & 0x3F;
            if (phys_a == phys_b
                || touched[static_cast<size_t>(phys_a)]
                || touched[static_cast<size_t>(phys_b)]) {
                return false;
            }
            touched[static_cast<size_t>(phys_a)] = true;
            touched[static_cast<size_t>(phys_b)] = true;
            physical_remap[static_cast<size_t>(phys_a)] = phys_b;
            physical_remap[static_cast<size_t>(phys_b)] = phys_a;
            plan.physical_char_swaps.emplace_back(phys_a, phys_b);
        }
    }

    if (plan.physical_char_swaps.empty()) {
        return false;
    }

    plan.tile_remap.resize(static_cast<size_t>(total_tiles));
    for (int tile_index = 0; tile_index < total_tiles; ++tile_index) {
        bool touches_swapped_glyph = false;
        for (int y = 0; y < tile_height && !touches_swapped_glyph; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const int char_index = state.getTileCharIndex(tile_index, x, y);
                if (char_index >= 0 && char_index < char_limit
                    && touched[static_cast<size_t>(char_index & 0x3F)]) {
                    touches_swapped_glyph = true;
                    break;
                }
            }
        }
        if (!touches_swapped_glyph) {
            plan.tile_remap[static_cast<size_t>(tile_index)] = static_cast<uint16_t>(tile_index);
            continue;
        }

        const int first_char = state.getTileCharIndex(tile_index, 0, 0);
        if (first_char < 0 || first_char >= char_limit) {
            return false;
        }
        const int first_desired = (first_char & 0xC0)
            | physical_remap[static_cast<size_t>(first_char & 0x3F)];
        const int partner = State::formulaTileFromCharIndex(properties, first_desired, char_limit);
        if (partner < 0 || partner >= total_tiles || partner == tile_index) {
            return false;
        }
        for (int y = 0; y < tile_height; ++y) {
            for (int x = 0; x < tile_width; ++x) {
                const int char_index = state.getTileCharIndex(tile_index, x, y);
                const int partner_char = state.getTileCharIndex(partner, x, y);
                if (char_index < 0 || char_index >= char_limit
                    || partner_char < 0 || partner_char >= char_limit) {
                    return false;
                }
                const int desired_char = (char_index & 0xC0)
                    | physical_remap[static_cast<size_t>(char_index & 0x3F)];
                if (partner_char != desired_char) {
                    return false;
                }
            }
        }
        plan.tile_remap[static_cast<size_t>(tile_index)] = static_cast<uint16_t>(partner);
    }

    if (static_cast<int>(plan.tile_remap[static_cast<size_t>(tile_a)]) != tile_b
        || static_cast<int>(plan.tile_remap[static_cast<size_t>(tile_b)]) != tile_a) {
        return false;
    }
    for (int tile_index = 0; tile_index < total_tiles; ++tile_index) {
        const int partner = static_cast<int>(plan.tile_remap[static_cast<size_t>(tile_index)]);
        if (partner < 0 || partner >= total_tiles
            || static_cast<int>(plan.tile_remap[static_cast<size_t>(partner)]) != tile_index) {
            return false;
        }
        if (tile_index < partner) {
            plan.tile_swaps.emplace_back(tile_index, partner);
        }
    }

    if (out_plan != nullptr) {
        *out_plan = std::move(plan);
    }
    return true;
}

// Computes the clipped tile-coordinate rectangle for `room_index` on a map of
// `map_size` using `room_size`, regardless of whether Room Grid display is
// currently enabled. Returns an empty QRect when `room_index`, `map_size`, or
// `room_size` is invalid or out of range.
[[nodiscard]] QRect ComputeRoomTileRect(
    const QSize& map_size,
    const QSize& room_size,
    int room_index) noexcept
{
    if (room_index < 0
        || map_size.width() <= 0 || map_size.height() <= 0
        || room_size.width() <= 0 || room_size.height() <= 0) {
        return QRect();
    }
    const int room_width = room_size.width();
    const int room_height = room_size.height();
    const int rooms_x = std::max(1, (map_size.width() + room_width - 1) / room_width);
    const int rooms_y = std::max(1, (map_size.height() + room_height - 1) / room_height);
    if (room_index >= rooms_x * rooms_y) {
        return QRect();
    }
    const int room_x = room_index % rooms_x;
    const int room_y = room_index / rooms_x;
    const int left = room_x * room_width;
    const int top = room_y * room_height;
    const int width = std::min(room_width, map_size.width() - left);
    const int height = std::min(room_height, map_size.height() - top);
    if (width <= 0 || height <= 0) {
        return QRect();
    }
    return QRect(left, top, width, height);
}

// Clamps every cell in `map_buffer` (dimensions `map_size`) that is not covered
// by any remaining override in `remaining_overrides` (resolved directly from
// `room_size` regardless of Room Grid enabled state) against `default_max_tile`.
// Returns true if any cell was modified.
[[nodiscard]] bool ClampUncoveredMapCells(
    State::MapBuffer& map_buffer,
    const QSize& map_size,
    const QSize& room_size,
    uint16_t default_max_tile,
    const State::RoomBankMap& remaining_overrides) noexcept
{
    const int map_width = map_size.width();
    const int map_height = map_size.height();
    if (map_width <= 0 || map_height <= 0 || map_buffer.empty()) {
        return false;
    }

    const bool has_valid_room_size = (room_size.width() > 0 && room_size.height() > 0);
    const int room_width = has_valid_room_size ? room_size.width() : 1;
    const int room_height = has_valid_room_size ? room_size.height() : 1;
    const int rooms_x = has_valid_room_size
        ? std::max(1, (map_width + room_width - 1) / room_width)
        : 1;

    bool clamped = false;
    for (int y = 0; y < map_height; ++y) {
        const size_t row_base = MapLinearIndex(0, y, map_width);
        for (int x = 0; x < map_width; ++x) {
            const size_t offset = row_base + static_cast<size_t>(x);
            if (offset >= map_buffer.size()) {
                continue;
            }
            if (has_valid_room_size && !remaining_overrides.empty()) {
                const int cell_room = (y / room_height) * rooms_x + (x / room_width);
                if (remaining_overrides.find(cell_room) != remaining_overrides.end()) {
                    continue;
                }
            }
            if (map_buffer[offset] > default_max_tile) {
                map_buffer[offset] = default_max_tile;
                clamped = true;
            }
        }
    }
    return clamped;
}

// Validates and collects disjoint physical-char swap pairs for a non-ECM
// Formulaic tile swap (`tile_a <-> tile_b`). Returns false when any sub-cell is
// out of bounds, when `tile_a` and `tile_b` share any physical character, when
// either tile repeats a physical character, or when an overlapping interleaved
// layout causes a third tile to reference any touched character.
[[nodiscard]] bool BuildFormulaicNonEcmTileSwapPairs(
    const State& state,
    int tile_a,
    int tile_b,
    std::vector<std::pair<int, int>>* out_swaps)
{
    if (state.isArbitraryTileLayout() || state.isExtendedColorMode()
        || !state.isValidTileIndex(tile_a) || !state.isValidTileIndex(tile_b)
        || tile_a == tile_b) {
        return false;
    }

    const State::TileProperties properties = state.tileProperties();
    const int tile_width = properties.size.width();
    const int tile_height = properties.size.height();
    const int char_limit = state.activeCharCount();
    if (char_limit <= 0) {
        return false;
    }

    std::vector<uint8_t> touched(static_cast<size_t>(char_limit), 0U);
    std::vector<std::pair<int, int>> swaps;
    swaps.reserve(static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height));

    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const int char_a = state.getTileCharIndex(tile_a, sub_x, sub_y);
            const int char_b = state.getTileCharIndex(tile_b, sub_x, sub_y);
            if (char_a < 0 || char_a >= char_limit || char_b < 0 || char_b >= char_limit) {
                return false;
            }
            const int phys_a = state.effectiveCharIndex(char_a);
            const int phys_b = state.effectiveCharIndex(char_b);
            if (phys_a < 0 || phys_a >= char_limit || phys_b < 0 || phys_b >= char_limit
                || phys_a == phys_b
                || touched[static_cast<size_t>(phys_a)] != 0U
                || touched[static_cast<size_t>(phys_b)] != 0U) {
                return false;
            }
            touched[static_cast<size_t>(phys_a)] = 1U;
            touched[static_cast<size_t>(phys_b)] = 1U;
            swaps.emplace_back(phys_a, phys_b);
        }
    }

    if (swaps.empty()) {
        return false;
    }

    // In overlapping interleaved Formulaic layouts (`1 < interleaved < maxTiles`),
    // swapping `tile_a` and `tile_b`'s glyphs would corrupt any third tile that
    // shares one of those physical characters.
    const int total_tiles = state.maxTiles();
    if (properties.layoutMode == State::TILE_LAYOUT_FORMULA
        && properties.interleaved > 1
        && properties.interleaved < total_tiles) {
        for (int other_tile = 0; other_tile < total_tiles; ++other_tile) {
            if (other_tile == tile_a || other_tile == tile_b) {
                continue;
            }
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int other_char = state.getTileCharIndex(other_tile, sub_x, sub_y);
                    if (other_char < 0 || other_char >= char_limit) {
                        continue;
                    }
                    const int phys = state.effectiveCharIndex(other_char);
                    if (phys >= 0 && phys < char_limit && touched[static_cast<size_t>(phys)] != 0U) {
                        return false;
                    }
                }
            }
        }
    }

    if (out_swaps != nullptr) {
        *out_swaps = std::move(swaps);
    }
    return true;
}

} // namespace

State::CharsetBuffer State::makeDefaultCharsetBuffer(int char_count)
{
    const int clamped = std::clamp(char_count, 1, kMaxBitmapChars);
    return CharsetBuffer(static_cast<size_t>(clamped) * 8U, uint8_t { 0U });
}

State::TileColorsBuffer State::makeDefaultTileColorsBuffer(int tile_count)
{
    const int clamped = std::clamp(tile_count, 1, kMaxBitmapTiles);
    return TileColorsBuffer(static_cast<size_t>(clamped), TILE_COLORS_DEFAULT);
}

State::TileScreenColorsBuffer State::makeDefaultTileScreenColorsBuffer(int tile_count)
{
    const int clamped = std::clamp(tile_count, 1, kMaxBitmapTiles);
    return TileScreenColorsBuffer(static_cast<size_t>(clamped), kDefaultScreenColor);
}

State::CharColorsBuffer State::makeDefaultCharColorsBuffer(int char_count)
{
    const int clamped = std::clamp(char_count, 1, kMaxBitmapChars);
    return CharColorsBuffer(static_cast<size_t>(clamped), TILE_COLORS_DEFAULT);
}

State::CharScreenColorsBuffer State::makeDefaultCharScreenColorsBuffer(int char_count)
{
    const int clamped = std::clamp(char_count, 1, kMaxBitmapChars);
    return CharScreenColorsBuffer(static_cast<size_t>(clamped), kDefaultScreenColor);
}

QString State::sanitizeTileName(const QString& name)
{
    return vchar64::SanitizePrintableAsciiName(name, kMaxTileNameLength);
}

State::State(const QString& filename, const QSize& map_size)
    : _charset(makeDefaultCharsetBuffer())
    , _tileColors(makeDefaultTileColorsBuffer())
    , _tileScreenColors(makeDefaultTileScreenColorsBuffer())
    , _charColors(makeDefaultCharColorsBuffer())
    , _mapSize(
          std::clamp(map_size.width(), 1, kMaxMapDim),
          std::clamp(map_size.height(), 1, kMaxMapDim))
    , _loadedFilename(filename)
    , _undoStack(std::make_unique<QUndoStack>())
{
    _undoStack->setUndoLimit(kDefaultUndoLimit);

    const size_t cell_count = static_cast<size_t>(_mapSize.width())
        * static_cast<size_t>(_mapSize.height());
    _maps.resize(1U);
    _colorMaps.resize(1U);
    _screenColorMaps.assign(1U, ScreenColorMapBuffer { });
    _mapNames.assign(1U, QString());
    _mapSizes.assign(1U, _mapSize);
    _mapColorOverrides.assign(1U, MapColorOverride { });
    _roomColorOverrides.assign(1U, RoomColorMap { });
    _mapEntityLayers.assign(1U, vchar64::MapEntityLayer { });
    _mapIndex = 0;
    _maps[0].assign(cell_count, uint16_t { 0x20U });
    _colorMaps[0].assign(cell_count, TILE_COLORS_DEFAULT);
    setupDefaultMap();
}

State::State(const QString& filename)
    : State(filename, QSize(40, 25))
{
}

State::State()
    : State(QString(), QSize(40, 25))
{
}

State::~State() = default;

void State::copyState(const State& other)
{
    _mapSize = other._mapSize;
    _characterMode = other._characterMode;
    _foregroundColorMode = other._foregroundColorMode;
    _selectedPen = other._selectedPen;
    _tileProperties = other._tileProperties;
    _charIndex = other._charIndex;
    _tileIndex = other._tileIndex;
    _exportProperties = other._exportProperties;
    _fontKerning = other._fontKerning;
    _materialPalette = other._materialPalette;
    _terrainSets = other._terrainSets;
    _roomGrid = other._roomGrid;
    _activeRoomIndex = -1;
    _entityTypes = other._entityTypes;
    _animationSet = other._animationSet;
    _hardwarePlatform = other._hardwarePlatform;
    _keyMapConfig = other._keyMapConfig;
    _keyboardMapping = other._keyboardMapping;

    _penColors = other._penColors;
    _charset = other._charset;
    _tileColors = other._tileColors;
    _tileScreenColors = other._tileScreenColors;
    _charColors = other._charColors;
    _charScreenColors = other._charScreenColors;
    _charMaterials = other._charMaterials;
    _tileTags = other._tileTags;
    _tileNames = other._tileNames;
    _tileTable = other._tileTable;
    _banks = other._banks.empty() ? std::vector<CharsetBank>(1U) : other._banks;
    _activeBankIndex = std::clamp(other._activeBankIndex, 0, static_cast<int>(_banks.size()) - 1);
    // Bump revision rather than copying so caches bound to this State* re-index.
    ++_tileTableRevision;
    if (other._maps.empty()) {
        const size_t cell_count = static_cast<size_t>(_mapSize.width())
            * static_cast<size_t>(_mapSize.height());
        _maps.assign(1U, MapBuffer(cell_count, uint16_t { 0U }));
        _colorMaps.assign(1U, ColorMapBuffer(cell_count, TILE_COLORS_DEFAULT));
        _mapNames.assign(1U, QString());
        _mapSizes.assign(1U, _mapSize);
        _mapColorOverrides.assign(1U, MapColorOverride { });
        _roomColorOverrides.assign(1U, RoomColorMap { });
        _mapBankIndices.assign(1U, 0);
        _roomBankOverrides.assign(1U, RoomBankMap { });
        _mapEntityLayers.assign(1U, vchar64::MapEntityLayer { });
        if (isBitmapModeForMap(0)) {
            _screenColorMaps.assign(1U, ScreenColorMapBuffer(cell_count, kDefaultScreenColor));
        } else {
            _screenColorMaps.assign(1U, ScreenColorMapBuffer { });
        }
        _mapIndex = 0;
    } else {
        _maps = other._maps;
        _mapNames = other._mapNames;
        _mapNames.resize(_maps.size());
        _mapSizes = other._mapSizes;
        if (_mapSizes.size() != _maps.size()) {
            _mapSizes.assign(_maps.size(), _mapSize);
        }
        _mapColorOverrides = other._mapColorOverrides;
        _mapColorOverrides.resize(_maps.size());
        _roomColorOverrides = other._roomColorOverrides;
        _roomColorOverrides.resize(_maps.size());
        _mapBankIndices = other._mapBankIndices;
        _mapBankIndices.resize(_maps.size(), 0);
        _roomBankOverrides = other._roomBankOverrides;
        _roomBankOverrides.resize(_maps.size());
        _mapEntityLayers = other._mapEntityLayers;
        _mapEntityLayers.resize(_maps.size());
        if (other._colorMaps.size() == _maps.size()) {
            _colorMaps = other._colorMaps;
        } else {
            _colorMaps.clear();
            _colorMaps.reserve(_maps.size());
            for (const MapBuffer& map_buffer : _maps) {
                _colorMaps.emplace_back(map_buffer.size(), TILE_COLORS_DEFAULT);
            }
        }
        _screenColorMaps.assign(_maps.size(), ScreenColorMapBuffer { });
        for (size_t i = 0U; i < _maps.size(); ++i) {
            if (!isBitmapModeForMap(static_cast<int>(i))) {
                continue;
            }
            if (i < other._screenColorMaps.size() && other._screenColorMaps[i].size() == _maps[i].size()) {
                _screenColorMaps[i] = other._screenColorMaps[i];
            } else {
                _screenColorMaps[i].assign(_maps[i].size(), kDefaultScreenColor);
            }
        }
        _mapIndex = std::clamp(other._mapIndex, 0, static_cast<int>(_maps.size()) - 1);
        _mapSize = _mapSizes[static_cast<size_t>(_mapIndex)];
    }
    _undoStack->clear();
}

void State::reset()
{
    _characterMode = CHARACTER_MODE_HIRES;
    _foregroundColorMode = FOREGROUND_COLOR_GLOBAL;
    _selectedPen = PEN_FOREGROUND;
    _penColors = { 1U, 5U, 7U, 11U, 6U };
    _tileProperties = { QSize(1, 1), 1, TILE_LAYOUT_FORMULA, 0 };
    _tileTable.clear();
    ++_tileTableRevision;
    _charIndex = 0;
    _tileIndex = 0;
    _loadedFilename = QStringLiteral("untitled");
    _savedFilename.clear();
    _exportedFilename.clear();
    _exportProperties = { };
    _fontKerning = { };
    _materialPalette = vchar64::MaterialPalette::makeDefault();
    _terrainSets.clear();
    _roomGrid = { };
    _activeRoomIndex = -1;
    _entityTypes.clear();
    _animationSet = { };
    _hardwarePlatform = vchar64::HardwarePlatform::kC64VicII;
    _keyMapConfig = { };
    _keyboardMapping = KEYBOARD_MAPPING_C64;

    _charset = makeDefaultCharsetBuffer();
    _tileColors = makeDefaultTileColorsBuffer();
    _tileScreenColors = makeDefaultTileScreenColorsBuffer();
    _charColors = makeDefaultCharColorsBuffer();
    _charScreenColors.clear();
    _charMaterials.clear();
    _tileTags.clear();
    _tileNames.clear();
    _banks.assign(1U, CharsetBank { });
    _activeBankIndex = 0;
    const size_t cell_count = static_cast<size_t>(_mapSize.width())
        * static_cast<size_t>(_mapSize.height());
    _maps.resize(1U);
    _colorMaps.resize(1U);
    _screenColorMaps.assign(1U, ScreenColorMapBuffer { });
    _mapNames.assign(1U, QString());
    _mapSizes.assign(1U, _mapSize);
    _mapColorOverrides.assign(1U, MapColorOverride { });
    _roomColorOverrides.assign(1U, RoomColorMap { });
    _mapBankIndices.assign(1U, 0);
    _roomBankOverrides.assign(1U, RoomBankMap { });
    _mapEntityLayers.assign(1U, vchar64::MapEntityLayer { });
    _mapIndex = 0;
    _maps[0].assign(cell_count, uint16_t { 0U });
    _colorMaps[0].assign(cell_count, TILE_COLORS_DEFAULT);
    _undoStack->clear();
}

int State::getColorForPen(int pen, int tile_index) const
{
    if (pen < 0 || pen >= PEN_MAX) {
        return 0;
    }

    if (_foregroundColorMode == FOREGROUND_COLOR_PER_TILE) {
        if (isBitmapMode()) {
            if (pen == PEN_MULTICOLOR1) {
                return static_cast<int>((getScreenColorForTile(tile_index) >> 4U) & 0x0FU);
            }
            if (pen == PEN_MULTICOLOR2) {
                return static_cast<int>(getScreenColorForTile(tile_index) & 0x0FU);
            }
        }
        if (pen == PEN_FOREGROUND && !_tileColors.empty()) {
            const int color_count = static_cast<int>(_tileColors.size());
            const int resolved_index = (tile_index >= 0 && tile_index < color_count)
                ? tile_index
                : std::clamp(_tileIndex, 0, color_count - 1);
            return static_cast<int>(_tileColors[static_cast<size_t>(resolved_index)] & 0x0FU);
        }
    }

    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF) {
        return getColorForPenForChar(pen, _resolveLeadCharForTile(tile_index));
    }

    if (_mapIndex >= 0 && static_cast<size_t>(_mapIndex) < _mapColorOverrides.size()
        && _mapColorOverrides[static_cast<size_t>(_mapIndex)].enabled) {
        return static_cast<int>(_mapColorOverrides[static_cast<size_t>(_mapIndex)].penColors[static_cast<size_t>(pen)] & 0x0FU);
    }

    return static_cast<int>(_penColors[static_cast<size_t>(pen)] & 0x0FU);
}

int State::getColorForPen(int pen) const
{
    return getColorForPen(pen, -1);
}

int State::getColorForPenForChar(int pen, int char_index) const
{
    if (pen < 0 || pen >= PEN_MAX) {
        return 0;
    }

    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF) {
        if (isBitmapMode()) {
            if (pen == PEN_MULTICOLOR1) {
                return static_cast<int>((getScreenColorForChar(char_index) >> 4U) & 0x0FU);
            }
            if (pen == PEN_MULTICOLOR2) {
                return static_cast<int>(getScreenColorForChar(char_index) & 0x0FU);
            }
        }
        if (pen == PEN_FOREGROUND && !_charColors.empty()) {
            const int color_count = static_cast<int>(_charColors.size());
            const int resolved_index = (char_index >= 0 && char_index < color_count)
                ? char_index
                : std::clamp(_charIndex, 0, color_count - 1);
            return static_cast<int>(_charColors[static_cast<size_t>(resolved_index)] & 0x0FU);
        }
    } else if (_foregroundColorMode == FOREGROUND_COLOR_PER_TILE) {
        const int resolved_char = (char_index >= 0 && char_index < activeCharCount())
            ? char_index
            : std::clamp(_charIndex, 0, activeCharCount() - 1);
        return getColorForPen(pen, getTileIndexFromCharIndex(resolved_char));
    }

    if (_mapIndex >= 0 && static_cast<size_t>(_mapIndex) < _mapColorOverrides.size()
        && _mapColorOverrides[static_cast<size_t>(_mapIndex)].enabled) {
        return static_cast<int>(_mapColorOverrides[static_cast<size_t>(_mapIndex)].penColors[static_cast<size_t>(pen)] & 0x0FU);
    }

    return static_cast<int>(_penColors[static_cast<size_t>(pen)] & 0x0FU);
}

int State::getGlobalColorForPen(int pen) const noexcept
{
    if (pen < 0 || pen >= PEN_MAX) {
        return 0;
    }
    if (_mapIndex >= 0 && static_cast<size_t>(_mapIndex) < _mapColorOverrides.size()
        && _mapColorOverrides[static_cast<size_t>(_mapIndex)].enabled) {
        return static_cast<int>(_mapColorOverrides[static_cast<size_t>(_mapIndex)].penColors[static_cast<size_t>(pen)] & 0x0FU);
    }

    return static_cast<int>(_penColors[static_cast<size_t>(pen)] & 0x0FU);
}

void State::setColorForPen(int pen, int color, int tile_index)
{
    if (pen < 0 || pen >= PEN_MAX) {
        return;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF
        && (pen == PEN_FOREGROUND
            || (isBitmapMode() && (pen == PEN_MULTICOLOR1 || pen == PEN_MULTICOLOR2)))) {
        setColorForPenForChar(pen, color, _resolveLeadCharForTile(tile_index));
        return;
    }
    const int masked_color = static_cast<int>(static_cast<unsigned int>(color) & 0x0FU);
    if (getColorForPen(pen, tile_index) == masked_color) {
        return;
    }
    _undoStack->push(new SetColorCommand(this, masked_color, pen, tile_index));
}

void State::setColorForPen(int pen, int color)
{
    setColorForPen(pen, color, -1);
}

void State::setColorForPenForChar(int pen, int color, int char_index)
{
    if (pen < 0 || pen >= PEN_MAX) {
        return;
    }
    const int masked_color = static_cast<int>(static_cast<unsigned int>(color) & 0x0FU);
    const int char_limit = activeCharCount();
    const int resolved_char = (char_index >= 0 && char_index < char_limit)
        ? char_index
        : std::clamp(_charIndex, 0, char_limit - 1);
    int current_stored_color = 0;
    if (isBitmapMode() && pen == PEN_MULTICOLOR1) {
        current_stored_color = static_cast<int>((getScreenColorForChar(resolved_char) >> 4U) & 0x0FU);
    } else if (isBitmapMode() && pen == PEN_MULTICOLOR2) {
        current_stored_color = static_cast<int>(getScreenColorForChar(resolved_char) & 0x0FU);
    } else if (pen == PEN_FOREGROUND) {
        current_stored_color = (static_cast<size_t>(resolved_char) < _charColors.size())
            ? static_cast<int>(_charColors[static_cast<size_t>(resolved_char)] & 0x0FU)
            : static_cast<int>(TILE_COLORS_DEFAULT & 0x0FU);
    } else {
        current_stored_color = getGlobalColorForPen(pen);
    }
    if (current_stored_color == masked_color) {
        return;
    }
    _undoStack->push(new SetColorCommand(this, masked_color, pen, resolved_char, nullptr, true));
}

void State::setSelectedPen(int pen)
{
    if (pen < 0 || pen >= PEN_MAX || pen == _selectedPen) {
        return;
    }
    _selectedPen = pen;
    emit selectedPenChanged(pen);
}

bool State::isBackgroundPen(int pen) const noexcept
{
    if (pen < 0 || pen >= PEN_MAX) {
        return false;
    }
    if (_characterMode == CHARACTER_MODE_MULTICOLOR
        || _characterMode == CHARACTER_MODE_BITMAP_MULTICOLOR) {
        return pen == PEN_BACKGROUND;
    }
    if (_characterMode == CHARACTER_MODE_BITMAP_HIRES) {
        return pen != PEN_MULTICOLOR1 && pen != PEN_FOREGROUND;
    }
    return pen != PEN_FOREGROUND;
}

int State::getBackgroundColorForChar(int char_index) const noexcept
{
    if (_characterMode == CHARACTER_MODE_EXTENDED_COLOR) {
        const int clamped = std::clamp(char_index, 0, 255);
        const int bank = static_cast<int>((static_cast<unsigned int>(clamped) >> 6U) & 0x03U);
        return getGlobalColorForPen(penForExtendedBgBank(bank));
    }
    return getGlobalColorForPen(PEN_BACKGROUND);
}

void State::setCharacterMode(CharacterMode mode)
{
    if (_characterMode == mode || !IsValidCharacterMode(mode)) {
        return;
    }
    _undoStack->push(new SetCharacterModeCommand(this, mode));
}

int State::activeCharCount() const noexcept
{
    const int count = static_cast<int>(_charset.size() / 8U);
    return std::clamp(count, 1, maxChars());
}

uint8_t State::getScreenColorForTile(int tile_index) const noexcept
{
    if (_tileScreenColors.empty()) {
        return kDefaultScreenColor;
    }
    const int color_count = static_cast<int>(_tileScreenColors.size());
    const int resolved_index = (tile_index >= 0 && tile_index < color_count)
        ? tile_index
        : std::clamp(_tileIndex, 0, color_count - 1);
    return _tileScreenColors[static_cast<size_t>(resolved_index)];
}

uint8_t State::getScreenColorForChar(int char_index) const noexcept
{
    if (_charScreenColors.empty()) {
        return kDefaultScreenColor;
    }
    const int color_count = static_cast<int>(_charScreenColors.size());
    const int resolved_index = (char_index >= 0 && char_index < color_count)
        ? char_index
        : std::clamp(_charIndex, 0, color_count - 1);
    return _charScreenColors[static_cast<size_t>(resolved_index)];
}

int State::getScreenColorFromMap(int map_index, const QPoint& map_coord) const
{
    if (map_index < 0 || map_index >= static_cast<int>(_screenColorMaps.size())) {
        return static_cast<int>(kDefaultScreenColor);
    }
    const QSize target_size = getMapSize(map_index);
    if (map_coord.x() < 0 || map_coord.x() >= target_size.width()
        || map_coord.y() < 0 || map_coord.y() >= target_size.height()) {
        return static_cast<int>(kDefaultScreenColor);
    }
    const size_t cell_index = MapLinearIndex(map_coord.x(), map_coord.y(), target_size.width());
    const ScreenColorMapBuffer& target_screen_map = _screenColorMaps[static_cast<size_t>(map_index)];
    if (cell_index >= target_screen_map.size()) {
        return static_cast<int>(kDefaultScreenColor);
    }
    return static_cast<int>(target_screen_map[cell_index]);
}

int State::getScreenColorFromMap(const QPoint& map_coord) const
{
    return getScreenColorFromMap(_mapIndex, map_coord);
}

void State::setForegroundColorMode(ForegroundColorMode mode)
{
    if (_foregroundColorMode == mode) {
        return;
    }
    _undoStack->push(new SetForegroundColorMode(this, mode));
}

bool State::shouldBeDisplayedInMulticolor2(int tile_index) const noexcept
{
    if (_characterMode == CHARACTER_MODE_BITMAP_MULTICOLOR) {
        return true;
    }
    if (_characterMode != CHARACTER_MODE_MULTICOLOR) {
        return false;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF) {
        return shouldBeDisplayedInMulticolorForChar(_resolveLeadCharForTile(tile_index));
    }
    if (_foregroundColorMode != FOREGROUND_COLOR_PER_TILE) {
        return getGlobalColorForPen(PEN_FOREGROUND) >= 8;
    }
    if (_tileColors.empty()) {
        return false;
    }
    const int color_count = static_cast<int>(_tileColors.size());
    const int resolved_index = (tile_index >= 0 && tile_index < color_count)
        ? tile_index
        : std::clamp(_tileIndex, 0, color_count - 1);
    return (_tileColors[static_cast<size_t>(resolved_index)] & 0x0FU) >= 8U;
}

bool State::shouldBeDisplayedInMulticolorForChar(int char_index) const noexcept
{
    if (_characterMode == CHARACTER_MODE_BITMAP_MULTICOLOR) {
        return true;
    }
    if (_characterMode != CHARACTER_MODE_MULTICOLOR) {
        return false;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF) {
        if (_charColors.empty()) {
            return false;
        }
        const int color_count = static_cast<int>(_charColors.size());
        const int resolved_index = (char_index >= 0 && char_index < color_count)
            ? char_index
            : std::clamp(_charIndex, 0, color_count - 1);
        return (_charColors[static_cast<size_t>(resolved_index)] & 0x0FU) >= 8U;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_TILE) {
        const int resolved_char = (char_index >= 0 && char_index < activeCharCount())
            ? char_index
            : std::clamp(_charIndex, 0, activeCharCount() - 1);
        return shouldBeDisplayedInMulticolor2(getTileIndexFromCharIndex(resolved_char));
    }
    return getGlobalColorForPen(PEN_FOREGROUND) >= 8;
}

void State::setTileProperties(const TileProperties& properties)
{
    if (!IsValidTileProperties(properties, _characterMode) || properties == _tileProperties) {
        return;
    }
    _undoStack->push(new SetTilePropertiesCommand(this, properties));
}

void State::setExportProperties(const ExportProperties& properties)
{
    if (_exportProperties != properties) {
        _undoStack->push(new SetExportPropertiesCommand(this, properties));
    }
}

void State::setFontKerning(const vchar64::FontKerningTable& kerning)
{
    vchar64::FontKerningTable normalized = kerning;
    normalized.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
    if (_fontKerning == normalized) {
        return;
    }
    _undoStack->push(new SetFontKerningCommand(this, std::move(normalized)));
}

void State::setMapSize(const QSize& map_size)
{
    if ((hasUniformMapSizes() && map_size == _mapSize) || !canResizeMapsTo(map_size)) {
        return;
    }
    _undoStack->push(new SetMapSizeCommand(this, map_size));
}

QSize State::getMapSize(int map_index) const noexcept
{
    if (map_index < 0) {
        return _mapSize;
    }
    if (static_cast<size_t>(map_index) < _mapSizes.size() && _mapSizes[static_cast<size_t>(map_index)].isValid()) {
        return _mapSizes[static_cast<size_t>(map_index)];
    }
    return _mapSize;
}

bool State::hasUniformMapSizes() const noexcept
{
    if (_mapSizes.size() <= 1U) {
        return true;
    }
    const QSize first = _mapSizes[0];
    for (size_t i = 1U; i < _mapSizes.size(); ++i) {
        if (_mapSizes[i] != first) {
            return false;
        }
    }
    return true;
}

bool State::canResizeActiveMapTo(const QSize& map_size) const noexcept
{
    if (map_size.width() < 1 || map_size.width() > kMaxMapDim
        || map_size.height() < 1 || map_size.height() > kMaxMapDim) {
        return false;
    }
    uint64_t total_cells = 0ULL;
    for (size_t i = 0U; i < _maps.size(); ++i) {
        const QSize target_map_size = (static_cast<int>(i) == _mapIndex) ? map_size : getMapSize(static_cast<int>(i));
        total_cells += static_cast<uint64_t>(target_map_size.width()) * static_cast<uint64_t>(target_map_size.height());
        if (total_cells > static_cast<uint64_t>(kMaxTotalMapCells)) {
            return false;
        }
    }
    return true;
}

void State::setActiveMapSize(const QSize& map_size)
{
    if (map_size == _mapSize || !canResizeActiveMapTo(map_size)) {
        return;
    }
    _undoStack->push(new SetActiveMapSizeCommand(this, _mapIndex, map_size));
}

const State::MapColorOverride& State::mapColorOverride(int map_index) const noexcept
{
    static constexpr MapColorOverride kDefaultOverride { };
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || static_cast<size_t>(resolved) >= _mapColorOverrides.size()) {
        return kDefaultOverride;
    }
    return _mapColorOverrides[static_cast<size_t>(resolved)];
}

bool State::hasMapColorOverrides() const noexcept
{
    return std::any_of(
        _mapColorOverrides.begin(),
        _mapColorOverrides.end(),
        [](const MapColorOverride& override_entry) { return override_entry.enabled; });
}

void State::setMapColorOverride(int map_index, const MapColorOverride& override_config)
{
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || resolved >= getMapCount()) {
        return;
    }
    MapColorOverride normalized = override_config;
    for (uint8_t& pen_color : normalized.penColors) {
        pen_color &= 0x0FU;
    }
    if (mapColorOverride(resolved) == normalized) {
        return;
    }
    _undoStack->push(new SetMapColorOverrideCommand(this, resolved, normalized));
}

void State::setMapColorOverrideDirect(int map_index, const MapColorOverride& override_config)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    if (_mapColorOverrides.size() != _maps.size()) {
        _mapColorOverrides.resize(_maps.size());
    }
    MapColorOverride normalized = override_config;
    for (uint8_t& pen_color : normalized.penColors) {
        pen_color &= 0x0FU;
    }
    _mapColorOverrides[static_cast<size_t>(map_index)] = normalized;
}

int State::roomCountForMap(int map_index) const noexcept
{
    const QSize map_size = getMapSize(map_index);
    const int room_width = std::max(1, _roomGrid.roomSize.width());
    const int room_height = std::max(1, _roomGrid.roomSize.height());
    const int rooms_x = std::max(1, (map_size.width() + room_width - 1) / room_width);
    const int rooms_y = std::max(1, (map_size.height() + room_height - 1) / room_height);
    return rooms_x * rooms_y;
}

int State::roomIndexForCell(const QPoint& cell, int map_index) const noexcept
{
    if (!_roomGrid.enabled) {
        return -1;
    }
    const QSize map_size = getMapSize(map_index);
    if (cell.x() < 0 || cell.y() < 0
        || cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
        return -1;
    }
    const int room_width = std::max(1, _roomGrid.roomSize.width());
    const int room_height = std::max(1, _roomGrid.roomSize.height());
    const int rooms_x = std::max(1, (map_size.width() + room_width - 1) / room_width);
    return (cell.y() / room_height) * rooms_x + (cell.x() / room_width);
}

QRect State::roomRect(int room_index, int map_index) const noexcept
{
    if (!_roomGrid.enabled) {
        return QRect();
    }
    return ComputeRoomTileRect(getMapSize(map_index), _roomGrid.roomSize, room_index);
}

const State::RoomColorOverride* State::roomColorOverride(int map_index, int room_index) const noexcept
{
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (room_index < 0 || resolved < 0 || static_cast<size_t>(resolved) >= _roomColorOverrides.size()) {
        return nullptr;
    }
    const RoomColorMap& overrides = _roomColorOverrides[static_cast<size_t>(resolved)];
    const RoomColorMap::const_iterator it = overrides.find(room_index);
    if (it == overrides.end() || !it->second.enabled) {
        return nullptr;
    }
    return &it->second;
}

const State::RoomColorMap& State::roomColorOverridesForMap(int map_index) const noexcept
{
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || static_cast<size_t>(resolved) >= _roomColorOverrides.size()) {
        return _emptyRoomColorOverrides;
    }
    return _roomColorOverrides[static_cast<size_t>(resolved)];
}

bool State::hasRoomColorOverrides(int map_index) const noexcept
{
    const auto map_has_enabled = [this](int target_map, const RoomColorMap& room_map) noexcept {
        const int room_limit = _roomGrid.enabled ? roomCountForMap(target_map) : -1;
        for (const auto& [room_id, override_entry] : room_map) {
            if (!override_entry.enabled || room_id < 0) {
                continue;
            }
            if (room_limit >= 0 && room_id >= room_limit) {
                continue;
            }
            return true;
        }
        return false;
    };
    if (map_index == -2) {
        for (size_t i = 0U; i < _roomColorOverrides.size(); ++i) {
            if (map_has_enabled(static_cast<int>(i), _roomColorOverrides[i])) {
                return true;
            }
        }
        return false;
    }
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || static_cast<size_t>(resolved) >= _roomColorOverrides.size()) {
        return false;
    }
    return map_has_enabled(resolved, _roomColorOverrides[static_cast<size_t>(resolved)]);
}

uint8_t State::effectivePenColorForRoom(int pen, int room_index, int map_index) const noexcept
{
    if (pen < 0 || pen >= PEN_MAX) {
        return 0U;
    }
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (_roomGrid.enabled && room_index >= 0) {
        if (const RoomColorOverride* const room_override = roomColorOverride(resolved, room_index);
            room_override != nullptr) {
            return static_cast<uint8_t>(room_override->penColors[static_cast<size_t>(pen)] & 0x0FU);
        }
    }
    const MapColorOverride& map_override = mapColorOverride(resolved);
    if (map_override.enabled) {
        return static_cast<uint8_t>(map_override.penColors[static_cast<size_t>(pen)] & 0x0FU);
    }
    return basePenColor(pen);
}

uint8_t State::effectivePenColorForCell(int pen, const QPoint& cell, int map_index) const noexcept
{
    return effectivePenColorForRoom(pen, roomIndexForCell(cell, map_index), map_index);
}

void State::setRoomColorOverride(int map_index, int room_index, const RoomColorOverride& override_config)
{
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || resolved >= getMapCount() || room_index < 0) {
        return;
    }
    RoomColorOverride normalized = override_config;
    for (uint8_t& pen_color : normalized.penColors) {
        pen_color &= 0x0FU;
    }
    const RoomColorOverride* const current = roomColorOverride(resolved, room_index);
    if (!normalized.enabled && current == nullptr) {
        return;
    }
    if (current != nullptr && *current == normalized) {
        return;
    }
    _undoStack->push(new SetRoomColorOverrideCommand(this, resolved, room_index, normalized));
}

void State::setRoomColorOverrideDirect(int map_index, int room_index, const RoomColorOverride& override_config)
{
    if (map_index < 0 || map_index >= getMapCount() || room_index < 0) {
        return;
    }
    if (_roomColorOverrides.size() != _maps.size()) {
        _roomColorOverrides.resize(_maps.size());
    }
    RoomColorMap& room_map = _roomColorOverrides[static_cast<size_t>(map_index)];
    if (!override_config.enabled) {
        room_map.erase(room_index);
        return;
    }
    RoomColorOverride normalized = override_config;
    for (uint8_t& pen_color : normalized.penColors) {
        pen_color &= 0x0FU;
    }
    room_map[room_index] = normalized;
}

void State::clearRoomColorOverridesForMap(int map_index)
{
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (!hasRoomColorOverrides(resolved)) {
        return;
    }
    const RoomColorMap snapshot = roomColorOverridesForMap(resolved);
    _undoStack->beginMacro(QObject::tr("Clear Map #%1 Room Color Overrides").arg(resolved + 1));
    for (const auto& [room_id, entry] : snapshot) {
        if (entry.enabled) {
            RoomColorOverride disabled = entry;
            disabled.enabled = false;
            _undoStack->push(new SetRoomColorOverrideCommand(this, resolved, room_id, disabled));
        }
    }
    _undoStack->endMacro();
}

int State::activeRoomIndex() const noexcept
{
    if (!_roomGrid.enabled || _activeRoomIndex < 0) {
        return -1;
    }
    if (_activeRoomIndex >= roomCountForMap()) {
        return -1;
    }
    return _activeRoomIndex;
}

void State::setActiveRoomIndex(int room_index)
{
    int next_room = -1;
    if (_roomGrid.enabled && room_index >= 0) {
        const int count = roomCountForMap();
        if (count > 0) {
            next_room = std::clamp(room_index, 0, count - 1);
        }
    }
    if (_activeRoomIndex == next_room) {
        return;
    }
    _activeRoomIndex = next_room;
    _syncActiveBankToContext();
    emit activeRoomChanged(_activeRoomIndex);
}

bool State::isRoomRegisterPen(int pen) const noexcept
{
    if (pen < 0 || pen >= PEN_MAX) {
        return false;
    }
    if (pen == PEN_BACKGROUND || pen == PEN_BACKGROUND3) {
        return true;
    }
    if (pen == PEN_FOREGROUND) {
        return (_foregroundColorMode == FOREGROUND_COLOR_GLOBAL);
    }
    // PEN_MULTICOLOR1 / PEN_MULTICOLOR2 are global VIC-II registers ($D022/$D023)
    // in Text/ECM modes, and global fallback Screen RAM in Bitmap GLOBAL mode.
    if (isBitmapMode()) {
        return (_foregroundColorMode == FOREGROUND_COLOR_GLOBAL);
    }
    return true;
}

int State::getDisplayColorForPen(int pen, int tile_index) const noexcept
{
    if (pen < 0 || pen >= PEN_MAX) {
        return 0;
    }
    const int active_room = activeRoomIndex();
    if (active_room >= 0 && isRoomRegisterPen(pen)) {
        return static_cast<int>(effectivePenColorForRoom(pen, active_room));
    }
    return getColorForPen(pen, tile_index);
}

int State::getDisplayColorForPenForChar(int pen, int char_index) const noexcept
{
    if (pen < 0 || pen >= PEN_MAX) {
        return 0;
    }
    const int active_room = activeRoomIndex();
    if (active_room >= 0 && isRoomRegisterPen(pen)) {
        return static_cast<int>(effectivePenColorForRoom(pen, active_room));
    }
    return getColorForPenForChar(pen, char_index);
}

bool State::shouldBeDisplayedInMulticolorInActiveRoom(int tile_index) const noexcept
{
    if (_characterMode == CHARACTER_MODE_BITMAP_MULTICOLOR) {
        return true;
    }
    if (_characterMode != CHARACTER_MODE_MULTICOLOR) {
        return false;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_GLOBAL) {
        const int active_room = activeRoomIndex();
        if (active_room >= 0) {
            return effectivePenColorForRoom(PEN_FOREGROUND, active_room) >= 8U;
        }
    }
    return shouldBeDisplayedInMulticolor2(tile_index);
}

bool State::shouldBeDisplayedInMulticolorForCharInActiveRoom(int char_index) const noexcept
{
    if (_characterMode == CHARACTER_MODE_BITMAP_MULTICOLOR) {
        return true;
    }
    if (_characterMode != CHARACTER_MODE_MULTICOLOR) {
        return false;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_GLOBAL) {
        const int active_room = activeRoomIndex();
        if (active_room >= 0) {
            return effectivePenColorForRoom(PEN_FOREGROUND, active_room) >= 8U;
        }
    }
    return shouldBeDisplayedInMulticolorForChar(char_index);
}

void State::setRoomGrid(const RoomGridConfig& config)
{
    RoomGridConfig normalized = config;
    normalized.roomSize.setWidth(std::clamp(normalized.roomSize.width(), 1, kMaxMapDim));
    normalized.roomSize.setHeight(std::clamp(normalized.roomSize.height(), 1, kMaxMapDim));
    if (_roomGrid == normalized) {
        return;
    }
    _undoStack->push(new SetRoomGridCommand(this, normalized));
}

void State::setRoomGridDirect(const RoomGridConfig& config) noexcept
{
    _roomGrid = config;
    _roomGrid.roomSize.setWidth(std::clamp(_roomGrid.roomSize.width(), 1, kMaxMapDim));
    _roomGrid.roomSize.setHeight(std::clamp(_roomGrid.roomSize.height(), 1, kMaxMapDim));
}

const vchar64::EntityType* State::findEntityType(uint8_t type_id) const noexcept
{
    for (const vchar64::EntityType& type : _entityTypes) {
        if (type.typeId == type_id) {
            return &type;
        }
    }
    return nullptr;
}

const vchar64::MapEntityLayer& State::entityLayer(int map_index) const noexcept
{
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || static_cast<size_t>(resolved) >= _mapEntityLayers.size()) {
        return _emptyEntityLayer;
    }
    return _mapEntityLayers[static_cast<size_t>(resolved)];
}

void State::setActiveBankIndex(int bank_index)
{
    const int count = bankCount();
    const int clamped = std::clamp(bank_index, 0, count - 1);
    if (_activeBankIndex == clamped) {
        return;
    }
    const CharacterMode old_mode = _characterMode;
    const ForegroundColorMode old_fg_mode = _foregroundColorMode;
    _switchActiveBankBuffers(clamped);
    _clampSelectionAndEmitBankSwitchSignals(false, old_mode, old_fg_mode);
}

QString State::bankName(int bank_index) const
{
    if (bank_index < 0 || bank_index >= bankCount()) {
        return QStringLiteral("Bank 0");
    }
    const QString raw = _banks[static_cast<size_t>(bank_index)].name.trimmed();
    if (!raw.isEmpty()) {
        return raw;
    }
    return QStringLiteral("Bank %1").arg(bank_index);
}

QString State::rawBankName(int bank_index) const
{
    if (bank_index < 0 || bank_index >= bankCount()) {
        return { };
    }
    return _banks[static_cast<size_t>(bank_index)].name;
}

bool State::hasCustomBankNames() const noexcept
{
    return std::any_of(
        _banks.begin(),
        _banks.end(),
        [](const CharsetBank& bank) { return !bank.name.trimmed().isEmpty(); });
}

int State::mapBankIndex(int map_index) const noexcept
{
    if (!supportsCharsetBanks() || bankCount() <= 1) {
        return 0;
    }
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || resolved >= static_cast<int>(_mapBankIndices.size())) {
        return 0;
    }
    return std::clamp(_mapBankIndices[static_cast<size_t>(resolved)], 0, bankCount() - 1);
}

bool State::hasNonDefaultMapBanks() const noexcept
{
    if (!supportsCharsetBanks() || bankCount() <= 1) {
        return false;
    }
    return std::any_of(
        _mapBankIndices.begin(),
        _mapBankIndices.end(),
        [](int bank_index) { return bank_index > 0; });
}

bool State::hasHeterogeneousBankModes() const noexcept
{
    const int count = bankCount();
    if (!supportsCharsetBanks() || count <= 1) {
        return false;
    }
    const CharacterMode base_mode = characterModeForBank(0);
    for (int bank_index = 1; bank_index < count; ++bank_index) {
        if (characterModeForBank(bank_index) != base_mode) {
            return true;
        }
    }
    return false;
}

bool State::isRoomBankCompatible(int map_index, int bank_index) const noexcept
{
    const int resolved_map = (map_index < 0) ? _mapIndex : map_index;
    if (resolved_map < 0 || resolved_map >= getMapCount()) {
        return false;
    }
    if (bank_index < 0 || bank_index >= bankCount()) {
        return false;
    }
    return characterModeForBank(bank_index) == characterModeForMap(resolved_map)
        && foregroundColorModeForBank(bank_index) == foregroundColorModeForMap(resolved_map)
        && tilePropertiesForBank(bank_index).size == tilePropertiesForMap(resolved_map).size;
}

bool State::hasRoomBankOverride(int room_index, int map_index) const noexcept
{
    return roomBankOverride(room_index, map_index) >= 0;
}

bool State::hasRoomBankOverrides(int map_index) const noexcept
{
    if (!supportsCharsetBanks() || bankCount() <= 1) {
        return false;
    }
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    const RoomBankMap& overrides = roomBankOverridesForMap(resolved);
    if (!_roomGrid.enabled) {
        return !overrides.empty();
    }
    const int room_limit = roomCountForMap(resolved);
    for (const auto& [room_id, bank_id] : overrides) {
        Q_UNUSED(bank_id)
        if (room_id >= 0 && room_id < room_limit) {
            return true;
        }
    }
    return false;
}

bool State::hasAnyRoomBankOverrides() const noexcept
{
    if (!supportsCharsetBanks() || bankCount() <= 1) {
        return false;
    }
    for (int map_index = 0; map_index < getMapCount(); ++map_index) {
        if (hasRoomBankOverrides(map_index)) {
            return true;
        }
    }
    return false;
}

int State::roomBankOverride(int room_index, int map_index) const noexcept
{
    if (!supportsCharsetBanks() || bankCount() <= 1 || room_index < 0) {
        return -1;
    }
    const RoomBankMap& overrides = roomBankOverridesForMap(map_index);
    const auto it = overrides.find(room_index);
    if (it == overrides.end()) {
        return -1;
    }
    return std::clamp(it->second, 0, bankCount() - 1);
}

const State::RoomBankMap& State::roomBankOverridesForMap(int map_index) const noexcept
{
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || resolved >= static_cast<int>(_roomBankOverrides.size())) {
        return _emptyRoomBankOverrides;
    }
    return _roomBankOverrides[static_cast<size_t>(resolved)];
}

int State::effectiveBankForRoom(int room_index, int map_index) const noexcept
{
    if (!supportsCharsetBanks() || bankCount() <= 1) {
        return 0;
    }
    if (room_index >= 0) {
        const int override_bank = roomBankOverride(room_index, map_index);
        if (override_bank >= 0) {
            return override_bank;
        }
    }
    return mapBankIndex(map_index);
}

int State::effectiveBankForCell(const QPoint& cell_coord, int map_index) const noexcept
{
    if (!supportsCharsetBanks() || bankCount() <= 1) {
        return 0;
    }
    const int room_index = roomIndexForCell(cell_coord, map_index);
    return effectiveBankForRoom(room_index, map_index);
}

int State::effectiveBankForActiveContext() const noexcept
{
    if (!supportsCharsetBanks() || bankCount() <= 1) {
        return 0;
    }
    const int active_room = activeRoomIndex();
    if (active_room >= 0) {
        return effectiveBankForRoom(active_room, _mapIndex);
    }
    return mapBankIndex(_mapIndex);
}

int State::bankReferenceCount(int bank_index) const noexcept
{
    if (bank_index < 0 || bank_index >= bankCount()) {
        return 0;
    }
    int refs = 0;
    for (int map_index = 0; map_index < getMapCount(); ++map_index) {
        if (mapBankIndex(map_index) == bank_index) {
            ++refs;
        }
        const int room_limit = _roomGrid.enabled ? roomCountForMap(map_index) : -1;
        for (const auto& [room_id, room_bank] : roomBankOverridesForMap(map_index)) {
            if (room_id < 0 || (room_limit >= 0 && room_id >= room_limit)) {
                continue;
            }
            if (room_bank == bank_index) {
                ++refs;
            }
        }
    }
    return refs;
}

State::CharacterMode State::characterModeForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _characterMode;
    }
    return _banks[static_cast<size_t>(resolved)].characterMode;
}

State::CharacterMode State::characterModeForMap(int map_index) const noexcept
{
    return characterModeForBank(mapBankIndex(map_index));
}

bool State::isBitmapModeForBank(int bank_index) const noexcept
{
    return isBitmapMode(characterModeForBank(bank_index));
}

bool State::isBitmapModeForMap(int map_index) const noexcept
{
    return isBitmapMode(characterModeForMap(map_index));
}

bool State::anyBankIsBitmapMode() const noexcept
{
    const int count = bankCount();
    for (int i = 0; i < count; ++i) {
        if (isBitmapModeForBank(i)) {
            return true;
        }
    }
    return false;
}

bool State::anyBankIsExtendedColorMode() const noexcept
{
    const int count = bankCount();
    for (int i = 0; i < count; ++i) {
        if (characterModeForBank(i) == CHARACTER_MODE_EXTENDED_COLOR) {
            return true;
        }
    }
    return false;
}

State::ForegroundColorMode State::foregroundColorModeForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _foregroundColorMode;
    }
    return _banks[static_cast<size_t>(resolved)].foregroundColorMode;
}

State::ForegroundColorMode State::foregroundColorModeForMap(int map_index) const noexcept
{
    return foregroundColorModeForBank(mapBankIndex(map_index));
}

State::TileProperties State::tilePropertiesForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _tileProperties;
    }
    return _banks[static_cast<size_t>(resolved)].tileProperties;
}

State::TileProperties State::tilePropertiesForMap(int map_index) const noexcept
{
    return tilePropertiesForBank(mapBankIndex(map_index));
}

bool State::isArbitraryTileLayoutForBank(int bank_index) const noexcept
{
    return tilePropertiesForBank(bank_index).layoutMode == TILE_LAYOUT_ARBITRARY;
}

int State::activeCharCountForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return activeCharCount();
    }
    const CharacterMode mode = _banks[static_cast<size_t>(resolved)].characterMode;
    if (!isBitmapMode(mode)) {
        return 256;
    }
    const size_t chars = _banks[static_cast<size_t>(resolved)].charset.size() / 8U;
    return std::clamp(static_cast<int>(chars), 1, kMaxBitmapChars);
}

int State::maxCharsForBank(int bank_index) const noexcept
{
    return maxChars(characterModeForBank(bank_index));
}

int State::maxAllowedTilesForBank(int bank_index) const noexcept
{
    return maxAllowedTiles(characterModeForBank(bank_index));
}

int State::maxTileWidthAcrossBanks() const noexcept
{
    int max_width = std::max(1, _tileProperties.size.width());
    const int count = bankCount();
    for (int i = 0; i < count; ++i) {
        max_width = std::max(max_width, std::max(1, tilePropertiesForBank(i).size.width()));
    }
    return max_width;
}

int State::effectiveCharIndexForBank(int bank_index, int char_index) const noexcept
{
    const int limit = activeCharCountForBank(bank_index);
    if (char_index < 0 || char_index >= limit) {
        return 0;
    }
    if (characterModeForBank(bank_index) == CHARACTER_MODE_EXTENDED_COLOR) {
        return char_index & 0x3F;
    }
    return char_index;
}

const State::CharsetBuffer& State::getCharsetBufferForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _charset;
    }
    return _banks[static_cast<size_t>(resolved)].charset;
}

const State::TileColorsBuffer& State::getTileColorsForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _tileColors;
    }
    return _banks[static_cast<size_t>(resolved)].tileColors;
}

const State::TileScreenColorsBuffer& State::getTileScreenColorsForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _tileScreenColors;
    }
    return _banks[static_cast<size_t>(resolved)].tileScreenColors;
}

const State::CharColorsBuffer& State::getCharColorsForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _charColors;
    }
    return _banks[static_cast<size_t>(resolved)].charColors;
}

const State::CharScreenColorsBuffer& State::getCharScreenColorsForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _charScreenColors;
    }
    return _banks[static_cast<size_t>(resolved)].charScreenColors;
}

const std::vector<uint8_t>& State::getCharMaterialsForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _charMaterials;
    }
    return _banks[static_cast<size_t>(resolved)].charMaterials;
}

const std::vector<uint8_t>& State::getTileTagsForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _tileTags;
    }
    return _banks[static_cast<size_t>(resolved)].tileTags;
}

const std::vector<QString>& State::getTileNamesForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _tileNames;
    }
    return _banks[static_cast<size_t>(resolved)].tileNames;
}

const std::vector<uint16_t>& State::getTileTableForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return _tileTable;
    }
    return _banks[static_cast<size_t>(resolved)].tileTable;
}

int State::maxTilesForBank(int bank_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return maxTiles();
    }
    const CharsetBank& bank = _banks[static_cast<size_t>(resolved)];
    if (bank.tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        return std::clamp(bank.tileProperties.tileCount, 1, maxAllowedTiles(bank.characterMode));
    }
    return formulaMaxTiles(bank.tileProperties, activeCharCountForBank(resolved));
}

int State::maxTilesAcrossBanks() const noexcept
{
    int limit = maxTiles();
    const int total_banks = bankCount();
    for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
        limit = std::max(limit, maxTilesForBank(bank_index));
    }
    return limit;
}

int State::maxTilesForCell(const QPoint& cell_coord, int map_index) const noexcept
{
    if (bankCount() <= 1) {
        return maxTiles();
    }
    return maxTilesForBank(effectiveBankForCell(cell_coord, map_index));
}

int State::getTileCharIndexForBank(int bank_index, int tile_index, int x, int y) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return getTileCharIndex(tile_index, x, y);
    }
    const CharsetBank& bank = _banks[static_cast<size_t>(resolved)];
    const int tile_width = bank.tileProperties.size.width();
    const int tile_height = bank.tileProperties.size.height();
    if (x < 0 || x >= tile_width || y < 0 || y >= tile_height) {
        return -1;
    }
    const int limit = maxTilesForBank(resolved);
    if (tile_index < 0 || tile_index >= limit) {
        return -1;
    }
    if (bank.tileProperties.layoutMode != TILE_LAYOUT_ARBITRARY) {
        return formulaTileCharIndex(
            bank.tileProperties,
            tile_index,
            x,
            y,
            activeCharCountForBank(resolved));
    }
    const std::vector<uint16_t>& table = bank.tileTable;
    const size_t offset = static_cast<size_t>(tile_index) * static_cast<size_t>(tile_width * tile_height)
        + static_cast<size_t>(y * tile_width + x);
    if (offset >= table.size()) {
        return 0;
    }
    return static_cast<int>(table[offset]);
}

int State::getColorForTileInBank(int bank_index, int tile_index) const noexcept
{
    const TileColorsBuffer& colors = getTileColorsForBank(bank_index);
    if (tile_index < 0 || static_cast<size_t>(tile_index) >= colors.size()) {
        return TILE_COLORS_DEFAULT;
    }
    return static_cast<int>(colors[static_cast<size_t>(tile_index)] & 0x0FU);
}

int State::getColorForCharInBank(int bank_index, int char_index) const noexcept
{
    const CharColorsBuffer& colors = getCharColorsForBank(bank_index);
    if (char_index < 0 || static_cast<size_t>(char_index) >= colors.size()) {
        return TILE_COLORS_DEFAULT;
    }
    return static_cast<int>(colors[static_cast<size_t>(char_index)] & 0x0FU);
}

uint8_t State::getScreenColorForTileInBank(int bank_index, int tile_index) const noexcept
{
    const TileScreenColorsBuffer& colors = getTileScreenColorsForBank(bank_index);
    if (tile_index < 0 || static_cast<size_t>(tile_index) >= colors.size()) {
        return kDefaultScreenColor;
    }
    return colors[static_cast<size_t>(tile_index)];
}

uint8_t State::getScreenColorForCharInBank(int bank_index, int char_index) const noexcept
{
    const CharScreenColorsBuffer& colors = getCharScreenColorsForBank(bank_index);
    if (char_index < 0 || static_cast<size_t>(char_index) >= colors.size()) {
        return kDefaultScreenColor;
    }
    return colors[static_cast<size_t>(char_index)];
}

uint8_t State::getCharMaterialInBank(int bank_index, int char_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return getCharMaterial(char_index);
    }
    const std::vector<uint8_t>& materials = _banks[static_cast<size_t>(resolved)].charMaterials;
    if (char_index < 0 || static_cast<size_t>(char_index) >= materials.size()) {
        return 0U;
    }
    return static_cast<uint8_t>(materials[static_cast<size_t>(char_index)] & kMaxCharMaterial);
}

uint8_t State::getTileTagInBank(int bank_index, int tile_index) const noexcept
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return getTileTag(tile_index);
    }
    const std::vector<uint8_t>& tags = _banks[static_cast<size_t>(resolved)].tileTags;
    if (tile_index < 0 || static_cast<size_t>(tile_index) >= tags.size()) {
        return 0U;
    }
    return tags[static_cast<size_t>(tile_index)];
}

QString State::getTileNameInBank(int bank_index, int tile_index) const
{
    const int resolved = ResolveBankIndex(bank_index, _activeBankIndex, bankCount());
    if (resolved == _activeBankIndex) {
        return getTileName(tile_index);
    }
    const std::vector<QString>& names = _banks[static_cast<size_t>(resolved)].tileNames;
    if (tile_index < 0 || static_cast<size_t>(tile_index) >= names.size()) {
        return { };
    }
    return names[static_cast<size_t>(tile_index)];
}

State::CharsetBank State::captureCharsetBank(int bank_index) const
{
    const int resolved = std::clamp(bank_index, 0, bankCount() - 1);
    CharsetBank copy;
    copy.name = _banks[static_cast<size_t>(resolved)].name;
    if (resolved == _activeBankIndex) {
        copy.characterMode = _characterMode;
        copy.foregroundColorMode = _foregroundColorMode;
        copy.tileProperties = _tileProperties;
        copy.charset = _charset;
        copy.tileColors = _tileColors;
        copy.tileScreenColors = _tileScreenColors;
        copy.charColors = _charColors;
        copy.charScreenColors = _charScreenColors;
        copy.charMaterials = _charMaterials;
        copy.tileTags = _tileTags;
        copy.tileNames = _tileNames;
        copy.tileTable = _tileTable;
    } else {
        copy = _banks[static_cast<size_t>(resolved)];
    }
    return copy;
}

std::vector<State::CharsetBank> State::captureAllCharsetBanks() const
{
    std::vector<CharsetBank> all_banks;
    const int count = bankCount();
    all_banks.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        all_banks.push_back(captureCharsetBank(i));
    }
    return all_banks;
}

int State::addCharsetBank(
    const QString& name,
    int duplicate_from_bank,
    const CharsetBuffer* imported_charset,
    int assign_to_map,
    int assign_to_room,
    std::optional<CharacterMode> mode,
    std::optional<ForegroundColorMode> fg_mode,
    std::optional<TileProperties> tile_props)
{
    if (!supportsCharsetBanks() || bankCount() >= kMaxCharsetBanks) {
        return -1;
    }

    CharsetBank new_bank;
    if (duplicate_from_bank >= 0 && duplicate_from_bank < bankCount()) {
        new_bank = captureCharsetBank(duplicate_from_bank);
        if (mode.has_value() && IsValidCharacterMode(*mode)) {
            new_bank.characterMode = *mode;
        }
        if (fg_mode.has_value()) {
            new_bank.foregroundColorMode = *fg_mode;
        }
        if (tile_props.has_value() && IsValidTileProperties(*tile_props, new_bank.characterMode)) {
            new_bank.tileProperties = *tile_props;
        }
    } else {
        const CharacterMode target_mode = (mode.has_value() && IsValidCharacterMode(*mode))
            ? *mode
            : _characterMode;
        const ForegroundColorMode target_fg_mode = fg_mode.has_value()
            ? *fg_mode
            : _foregroundColorMode;
        TileProperties target_tile_props = (tile_props.has_value() && IsValidTileProperties(*tile_props, target_mode))
            ? *tile_props
            : _tileProperties;
        if (!IsValidTileProperties(target_tile_props, target_mode)) {
            target_tile_props = TileProperties { QSize(1, 1), 1, TILE_LAYOUT_FORMULA, 0 };
        }
        new_bank.characterMode = target_mode;
        new_bank.foregroundColorMode = target_fg_mode;
        new_bank.tileProperties = target_tile_props;

        const bool target_is_bitmap = isBitmapMode(target_mode);
        size_t charset_bytes = static_cast<size_t>(CHAR_BUFFER_SIZE);
        if (imported_charset != nullptr && !imported_charset->empty() && target_is_bitmap) {
            const size_t aligned_bytes = imported_charset->size() - (imported_charset->size() % 8U);
            const size_t max_bytes = static_cast<size_t>(kMaxBitmapChars) * 8U;
            charset_bytes = std::clamp(aligned_bytes, size_t { 8U }, max_bytes);
        }
        new_bank.charset.assign(charset_bytes, uint8_t { 0U });

        const int bank_char_count = std::max(1, static_cast<int>(charset_bytes / 8U));
        const int bank_max_allowed = maxAllowedTiles(target_mode);
        new_bank.tileColors = makeDefaultTileColorsBuffer(bank_max_allowed);
        new_bank.tileScreenColors = makeDefaultTileScreenColorsBuffer(bank_max_allowed);
        new_bank.charColors = makeDefaultCharColorsBuffer(bank_char_count);
        if (target_is_bitmap) {
            new_bank.charScreenColors = makeDefaultCharScreenColorsBuffer(bank_char_count);
        }
        if (target_tile_props.layoutMode == TILE_LAYOUT_ARBITRARY) {
            const int clamped_tiles = std::clamp(target_tile_props.tileCount, 1, bank_max_allowed);
            new_bank.tileProperties.tileCount = clamped_tiles;
            const size_t tile_area = static_cast<size_t>(target_tile_props.size.width())
                * static_cast<size_t>(target_tile_props.size.height());
            new_bank.tileTable.assign(static_cast<size_t>(clamped_tiles) * tile_area, uint16_t { 0U });
        }
    }
    if (imported_charset != nullptr && !imported_charset->empty()) {
        if (isBitmapMode(new_bank.characterMode)) {
            const size_t aligned_bytes = imported_charset->size() - (imported_charset->size() % 8U);
            const size_t max_bytes = static_cast<size_t>(kMaxBitmapChars) * 8U;
            const size_t target_bytes = std::clamp(aligned_bytes, size_t { 8U }, max_bytes);
            new_bank.charset.assign(target_bytes, uint8_t { 0U });
            const size_t copy_bytes = std::min(target_bytes, imported_charset->size());
            std::copy_n(imported_charset->data(), copy_bytes, new_bank.charset.data());
        } else {
            new_bank.charset.assign(static_cast<size_t>(CHAR_BUFFER_SIZE), uint8_t { 0U });
            const size_t copy_bytes = std::min(new_bank.charset.size(), imported_charset->size());
            std::copy_n(imported_charset->data(), copy_bytes, new_bank.charset.data());
        }
    }
    new_bank.name = name;
    NormalizeCharsetBankInvariants(new_bank, _characterMode);

    const int new_index = bankCount();
    _undoStack->push(new AddCharsetBankCommand(
        this,
        std::move(new_bank),
        assign_to_map,
        assign_to_room));
    return new_index;
}

void State::deleteCharsetBank(int bank_index)
{
    if (!supportsCharsetBanks() || bankCount() <= 1
        || bank_index < 0 || bank_index >= bankCount()) {
        return;
    }
    _undoStack->push(new DeleteCharsetBankCommand(this, bank_index));
}

void State::renameCharsetBank(int bank_index, const QString& name)
{
    if (bank_index < 0 || bank_index >= bankCount()) {
        return;
    }
    const QString normalized = name.trimmed().left(kMaxBankNameLength);
    if (rawBankName(bank_index) == normalized) {
        return;
    }
    _undoStack->push(new RenameCharsetBankCommand(this, bank_index, normalized));
}

void State::moveCharsetBank(int from_index, int to_index)
{
    if (!supportsCharsetBanks() || bankCount() <= 1
        || from_index == to_index
        || from_index < 0 || from_index >= bankCount()
        || to_index < 0 || to_index >= bankCount()) {
        return;
    }
    _undoStack->push(new MoveCharsetBankCommand(this, from_index, to_index));
}

void State::setMapBankIndex(int map_index, int bank_index)
{
    if (!supportsCharsetBanks()) {
        return;
    }
    const int resolved_map = (map_index < 0) ? _mapIndex : map_index;
    if (resolved_map < 0 || resolved_map >= getMapCount()) {
        return;
    }
    const int clamped_bank = std::clamp(bank_index, 0, bankCount() - 1);
    if (mapBankIndex(resolved_map) == clamped_bank) {
        return;
    }
    _undoStack->push(new SetMapBankCommand(this, resolved_map, clamped_bank));
}

void State::setRoomBankOverride(int map_index, int room_index, int bank_index)
{
    if (!supportsCharsetBanks()) {
        return;
    }
    const int resolved_map = (map_index < 0) ? _mapIndex : map_index;
    if (resolved_map < 0 || resolved_map >= getMapCount() || room_index < 0) {
        return;
    }
    const int normalized_bank = (bank_index < 0) ? -1 : std::clamp(bank_index, 0, bankCount() - 1);
    if (normalized_bank >= 0 && !isRoomBankCompatible(resolved_map, normalized_bank)) {
        return;
    }
    if (roomBankOverride(room_index, resolved_map) == normalized_bank) {
        return;
    }
    _undoStack->push(new SetRoomBankOverrideCommand(this, resolved_map, room_index, normalized_bank));
}

void State::clearRoomBankOverridesForMap(int map_index)
{
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || resolved >= getMapCount() || !hasRoomBankOverrides(resolved)) {
        return;
    }
    _undoStack->push(new ClearRoomBankOverridesCommand(this, resolved));
}

void State::setCharsetBanksDirect(
    std::vector<CharsetBank> banks,
    std::vector<int> map_bank_indices,
    std::vector<RoomBankMap> room_bank_overrides,
    const std::vector<MapBuffer>* raw_maps)
{
    if (_activeBankIndex != 0) {
        _switchActiveBankBuffers(0);
    }
    if (banks.empty()) {
        _banks.assign(1U, CharsetBank { });
        _activeBankIndex = 0;
        _mapBankIndices.assign(_maps.size(), 0);
        _roomBankOverrides.assign(_maps.size(), RoomBankMap { });
        for (size_t map_index = 0U; map_index < _maps.size(); ++map_index) {
            _ensureMapScreenColorPlane(static_cast<int>(map_index));
        }
        _tileIndex = std::clamp(_tileIndex, 0, std::max(1, maxTiles()) - 1);
        _charIndex = std::clamp(_charIndex, 0, std::max(1, activeCharCount()) - 1);
        return;
    }
    if (banks.size() > static_cast<size_t>(kMaxCharsetBanks)) {
        banks.resize(static_cast<size_t>(kMaxCharsetBanks));
    }
    const int total_banks = static_cast<int>(banks.size());

    // Bank 0's live buffers stay in `_charset`/`_tileTable`/etc., while its
    // name lives in `_banks[0].name`. Inactive banks 1..N live in `_banks[1..N]`.
    _banks.resize(static_cast<size_t>(total_banks));
    _banks[0] = CharsetBank { };
    _banks[0].name = banks[0].name.trimmed().left(kMaxBankNameLength);
    for (int i = 1; i < total_banks; ++i) {
        CharsetBank& dst = _banks[static_cast<size_t>(i)];
        dst = std::move(banks[static_cast<size_t>(i)]);
        NormalizeCharsetBankInvariants(dst, _characterMode);
    }
    _activeBankIndex = 0;

    _mapBankIndices.assign(_maps.size(), 0);
    for (size_t i = 0U; i < std::min(_mapBankIndices.size(), map_bank_indices.size()); ++i) {
        _mapBankIndices[i] = std::clamp(map_bank_indices[i], 0, total_banks - 1);
    }
    _roomBankOverrides.assign(_maps.size(), RoomBankMap { });
    for (size_t i = 0U; i < std::min(_roomBankOverrides.size(), room_bank_overrides.size()); ++i) {
        const int map_index = static_cast<int>(i);
        for (const auto& [room_id, bank_id] : room_bank_overrides[i]) {
            if (room_id >= 0) {
                const int clamped_bank = std::clamp(bank_id, 0, total_banks - 1);
                if (isRoomBankCompatible(map_index, clamped_bank)) {
                    _roomBankOverrides[i][room_id] = clamped_bank;
                }
            }
        }
    }
    for (size_t map_index = 0U; map_index < _maps.size(); ++map_index) {
        _ensureMapScreenColorPlane(static_cast<int>(map_index));
    }
    if (raw_maps != nullptr && raw_maps->size() == _maps.size()) {
        for (size_t map_index = 0U; map_index < _maps.size(); ++map_index) {
            if ((*raw_maps)[map_index].size() != _maps[map_index].size()) {
                continue;
            }
            const QSize map_dim = getMapSize(static_cast<int>(map_index));
            const int map_width = std::max(1, map_dim.width());
            const int map_height = std::max(1, map_dim.height());
            for (int y = 0; y < map_height; ++y) {
                const size_t row_base = static_cast<size_t>(y) * static_cast<size_t>(map_width);
                for (int x = 0; x < map_width; ++x) {
                    const size_t offset = row_base + static_cast<size_t>(x);
                    if (offset >= _maps[map_index].size()) {
                        continue;
                    }
                    const int bank_index = effectiveBankForCell(QPoint(x, y), static_cast<int>(map_index));
                    const uint16_t max_tile = static_cast<uint16_t>(
                        std::max(1, maxTilesForBank(bank_index)) - 1);
                    _maps[map_index][offset] = std::min((*raw_maps)[map_index][offset], max_tile);
                }
            }
        }
    }
    const int initial_bank = effectiveBankForActiveContext();
    if (initial_bank != _activeBankIndex) {
        _switchActiveBankBuffers(initial_bank);
    }
    _tileIndex = std::clamp(_tileIndex, 0, std::max(1, maxTiles()) - 1);
    _charIndex = std::clamp(_charIndex, 0, std::max(1, activeCharCount()) - 1);
}

bool State::hasEntityData() const noexcept
{
    if (!_entityTypes.empty()) {
        return true;
    }
    return std::any_of(
        _mapEntityLayers.begin(),
        _mapEntityLayers.end(),
        [](const vchar64::MapEntityLayer& layer) { return !layer.isEmpty(); });
}

void State::setEntityTypes(const std::vector<vchar64::EntityType>& types)
{
    if (_entityTypes == types) {
        return;
    }
    _undoStack->push(new SetEntityTypesCommand(this, types));
}

void State::setMapEntityLayer(
    int map_index,
    const vchar64::MapEntityLayer& layer,
    const QString& undo_text)
{
    const int resolved = (map_index < 0) ? _mapIndex : map_index;
    if (resolved < 0 || resolved >= getMapCount()) {
        return;
    }
    vchar64::MapEntityLayer clamped = layer;
    clamped.clampToMapSize(getMapSize(resolved));
    if (entityLayer(resolved) == clamped) {
        return;
    }
    _undoStack->push(new SetMapEntityLayerCommand(this, resolved, std::move(clamped), undo_text));
}

void State::setEntityDataDirect(
    std::vector<vchar64::EntityType> types,
    std::vector<vchar64::MapEntityLayer> layers)
{
    _entityTypes = std::move(types);
    _mapEntityLayers = std::move(layers);
    _mapEntityLayers.resize(_maps.size());
    for (size_t i = 0U; i < _mapEntityLayers.size(); ++i) {
        _mapEntityLayers[i].clampToMapSize(getMapSize(static_cast<int>(i)));
    }
}

void State::setAnimationSet(const vchar64::AnimationSet& animation_set)
{
    vchar64::AnimationSet clamped = animation_set;
    ClampAnimationSetPerBank(*this, clamped);
    if (_animationSet == clamped) {
        return;
    }
    _undoStack->push(new SetAnimationSetCommand(this, std::move(clamped)));
}

void State::setAnimationSetDirect(const vchar64::AnimationSet& animation_set)
{
    _animationSet = animation_set;
    ClampAnimationSetPerBank(*this, _animationSet);
}

void State::setHardwarePlatform(vchar64::HardwarePlatform platform)
{
    if (_hardwarePlatform == platform) {
        return;
    }
    _undoStack->push(new SetHardwarePlatformCommand(this, platform));
}

void State::setKeyMapConfig(const vchar64::KeyMapConfig& config)
{
    if (_keyMapConfig == config) {
        return;
    }
    _undoStack->push(new SetKeyMapConfigCommand(this, config));
}

void State::setKeyMapConfigDirect(const vchar64::KeyMapConfig& config)
{
    _keyMapConfig = config;
    if (config.preset == vchar64::KeyMapPreset::kAtari8BitInternal) {
        _keyboardMapping = KEYBOARD_MAPPING_ATARI8;
    } else if (config.preset == vchar64::KeyMapPreset::kC64UpperScreen) {
        _keyboardMapping = KEYBOARD_MAPPING_C64;
    }
}

uint8_t State::basePenColor(int pen) const noexcept
{
    if (pen < 0 || pen >= PEN_MAX) {
        return 0U;
    }
    return static_cast<uint8_t>(_penColors[static_cast<size_t>(pen)] & 0x0FU);
}

bool State::canAddMap(const QSize& map_size) const noexcept
{
    const int map_count = getMapCount();
    if (map_count >= kMaxMaps) {
        return false;
    }
    const QSize effective_size = (map_size == QSize()) ? _mapSize : map_size;
    const int map_width = effective_size.width();
    const int map_height = effective_size.height();
    if (map_width < 1 || map_width > kMaxMapDim || map_height < 1 || map_height > kMaxMapDim) {
        return false;
    }
    const uint64_t new_map_cells = static_cast<uint64_t>(map_width) * static_cast<uint64_t>(map_height);
    if (new_map_cells > static_cast<uint64_t>(kMaxMapCells)) {
        return false;
    }
    // Sum each existing map's actual per-map dimensions because heterogeneous
    // projects can mix different map sizes across tabs.
    uint64_t existing_cells = 0ULL;
    for (int i = 0; i < map_count; ++i) {
        const QSize existing_size = getMapSize(i);
        existing_cells += static_cast<uint64_t>(existing_size.width())
            * static_cast<uint64_t>(existing_size.height());
        if (existing_cells > static_cast<uint64_t>(kMaxTotalMapCells)) {
            return false;
        }
    }
    return new_map_cells <= (static_cast<uint64_t>(kMaxTotalMapCells) - existing_cells);
}

bool State::canResizeMapsTo(const QSize& map_size) const noexcept
{
    const int map_width = map_size.width();
    const int map_height = map_size.height();
    if (map_width < 1 || map_width > kMaxMapDim || map_height < 1 || map_height > kMaxMapDim) {
        return false;
    }
    const int map_count = getMapCount();
    if (map_count < 1 || map_count > kMaxMaps) {
        return false;
    }
    const uint64_t per_map_cells = static_cast<uint64_t>(map_width) * static_cast<uint64_t>(map_height);
    if (per_map_cells > static_cast<uint64_t>(kMaxMapCells)) {
        return false;
    }
    return (static_cast<uint64_t>(map_count) * per_map_cells) <= static_cast<uint64_t>(kMaxTotalMapCells);
}

bool State::isValidMapCoord(const QPoint& coord) const noexcept
{
    return coord.x() >= 0
        && coord.x() < _mapSize.width()
        && coord.y() >= 0
        && coord.y() < _mapSize.height();
}

int State::getTileIndexFromMap(int map_index, const QPoint& map_coord) const
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return 0;
    }
    const QSize target_size = getMapSize(map_index);
    if (map_coord.x() < 0 || map_coord.x() >= target_size.width()
        || map_coord.y() < 0 || map_coord.y() >= target_size.height()) {
        return 0;
    }
    const size_t cell_index = MapLinearIndex(map_coord.x(), map_coord.y(), target_size.width());
    const MapBuffer& target_map = _maps[static_cast<size_t>(map_index)];
    if (cell_index >= target_map.size()) {
        return 0;
    }
    const int raw_tile = static_cast<int>(target_map[cell_index]);
    const int cell_max_tiles = maxTilesForBank(effectiveBankForCell(map_coord, map_index));
    return std::clamp(raw_tile, 0, std::max(1, cell_max_tiles) - 1);
}

int State::getTileIndexFromMap(const QPoint& map_coord) const
{
    return getTileIndexFromMap(_mapIndex, map_coord);
}

int State::getColorFromMap(int map_index, const QPoint& map_coord) const
{
    if (map_index < 0 || map_index >= static_cast<int>(_colorMaps.size())) {
        return static_cast<int>(TILE_COLORS_DEFAULT);
    }
    const QSize target_size = getMapSize(map_index);
    if (map_coord.x() < 0 || map_coord.x() >= target_size.width()
        || map_coord.y() < 0 || map_coord.y() >= target_size.height()) {
        return static_cast<int>(TILE_COLORS_DEFAULT);
    }
    const size_t cell_index = MapLinearIndex(map_coord.x(), map_coord.y(), target_size.width());
    const ColorMapBuffer& target_color_map = _colorMaps[static_cast<size_t>(map_index)];
    if (cell_index >= target_color_map.size()) {
        return static_cast<int>(TILE_COLORS_DEFAULT);
    }
    return static_cast<int>(target_color_map[cell_index] & 0x0FU);
}

int State::getColorFromMap(const QPoint& map_coord) const
{
    return getColorFromMap(_mapIndex, map_coord);
}

void State::mapAdd()
{
    if (!canAddMap()) {
        return;
    }
    _undoStack->push(new AddMapCommand(this));
}

void State::mapDuplicate()
{
    if (!canAddMap()) {
        return;
    }
    const int insert_index = _mapIndex + 1;
    ScreenColorMapBuffer duplicated_screen_colors;
    if (const ScreenColorMapBuffer* const active_screen = screenColorMapAt(_mapIndex);
        active_screen != nullptr) {
        duplicated_screen_colors = *active_screen;
    }
    _undoStack->push(new AddMapCommand(
        this,
        insert_index,
        _currentMap(),
        _currentColorMap(),
        QObject::tr("Duplicate Map #%1").arg(insert_index),
        nullptr,
        std::move(duplicated_screen_colors),
        _mapSize,
        QString(),
        mapColorOverride(_mapIndex),
        entityLayer(_mapIndex),
        roomColorOverridesForMap(_mapIndex),
        mapBankIndex(_mapIndex),
        roomBankOverridesForMap(_mapIndex)));
}

void State::mapDelete()
{
    if (getMapCount() <= 1) {
        return;
    }
    _undoStack->push(new DeleteMapCommand(this));
}

void State::mapMove(int from_index, int to_index)
{
    const int count = getMapCount();
    if (count <= 1 || from_index == to_index
        || from_index < 0 || from_index >= count
        || to_index < 0 || to_index >= count) {
        return;
    }
    _undoStack->push(new MoveMapCommand(this, from_index, to_index));
}

void State::mapRename(int map_index, const QString& name)
{
    const int count = getMapCount();
    if (map_index < 0 || map_index >= count) {
        return;
    }
    const QString normalized = name.trimmed().left(kMaxMapNameLength);
    if (getMapName(map_index) == normalized) {
        return;
    }
    _undoStack->push(new RenameMapCommand(this, map_index, normalized));
}

void State::addImportedMap(
    const QSize& map_size,
    MapBuffer map_cells,
    ColorMapBuffer color_cells,
    ScreenColorMapBuffer screen_color_cells,
    const QString& map_name,
    int bank_index)
{
    if (map_size.width() < 1 || map_size.width() > kMaxMapDim
        || map_size.height() < 1 || map_size.height() > kMaxMapDim) {
        return;
    }
    if (!canAddMap(map_size)) {
        return;
    }
    const size_t expected_cells = static_cast<size_t>(map_size.width())
        * static_cast<size_t>(map_size.height());
    if (map_cells.size() != expected_cells) {
        return;
    }
    if (!color_cells.empty() && color_cells.size() != expected_cells) {
        return;
    }
    if (!screen_color_cells.empty() && screen_color_cells.size() != expected_cells) {
        return;
    }

    const int target_bank = (bank_index < 0)
        ? _activeBankIndex
        : std::clamp(bank_index, 0, bankCount() - 1);
    const uint16_t max_tile = static_cast<uint16_t>(std::max(0, maxTilesForBank(target_bank) - 1));
    for (uint16_t& cell : map_cells) {
        if (cell > max_tile) {
            cell = max_tile;
        }
    }
    const QString normalized_name = map_name.trimmed().left(kMaxMapNameLength);
    const QString undo_text = normalized_name.isEmpty()
        ? QObject::tr("Import Map")
        : QObject::tr("Import Map \"%1\"").arg(normalized_name);
    _undoStack->push(new AddMapCommand(
        this,
        getMapCount(),
        std::move(map_cells),
        std::move(color_cells),
        undo_text,
        nullptr,
        std::move(screen_color_cells),
        map_size,
        normalized_name,
        std::nullopt,
        std::nullopt,
        std::nullopt,
        target_bank));
}

State::FloodFillPlan State::collectFloodFillRegion(
    const QPoint& start_coord,
    uint16_t target_tile,
    uint16_t replacement_tile) const
{
    FloodFillPlan plan;
    const MapBuffer& active_map = _currentMap();
    if (target_tile == replacement_tile || !isValidMapCoord(start_coord) || active_map.empty()) {
        return plan;
    }

    const int map_width = _mapSize.width();
    const size_t start_index = MapLinearIndex(start_coord.x(), start_coord.y(), map_width);
    if (start_index >= active_map.size() || active_map[start_index] != target_tile) {
        return plan;
    }

    std::vector<uint8_t> visited(active_map.size(), 0U);
    std::vector<QPoint> worklist;
    worklist.reserve(256);

    visited[start_index] = 1U;
    worklist.push_back(start_coord);

    int min_x = start_coord.x();
    int max_x = start_coord.x();
    int min_y = start_coord.y();
    int max_y = start_coord.y();

    while (!worklist.empty()) {
        const QPoint coord = worklist.back();
        worklist.pop_back();
        plan.coords.push_back(coord);

        min_x = std::min(min_x, coord.x());
        max_x = std::max(max_x, coord.x());
        min_y = std::min(min_y, coord.y());
        max_y = std::max(max_y, coord.y());

        for (const QPoint& delta : kFloodFillNeighbors) {
            const int next_x = coord.x() + delta.x();
            const int next_y = coord.y() + delta.y();
            const QPoint next_coord(next_x, next_y);
            if (!isValidMapCoord(next_coord)) {
                continue;
            }
            const size_t next_index = MapLinearIndex(next_x, next_y, map_width);
            if (visited[next_index] != 0U || active_map[next_index] != target_tile) {
                continue;
            }
            visited[next_index] = 1U;
            worklist.push_back(next_coord);
        }
    }

    plan.bounds = QRect(QPoint(min_x, min_y), QPoint(max_x, max_y));
    return plan;
}

void State::mapFill(const QPoint& coord, int tile_index)
{
    if (!isValidMapCoord(coord)) {
        return;
    }
    const uint16_t replacement = static_cast<uint16_t>(
        std::clamp(tile_index, 0, std::max(0, maxTilesForCell(coord) - 1)));
    const size_t start_index = MapLinearIndex(coord.x(), coord.y(), _mapSize.width());
    const uint16_t target = _currentMap()[start_index];

    FloodFillPlan plan = collectFloodFillRegion(coord, target, replacement);
    if (plan.coords.empty()) {
        return;
    }

    _undoStack->push(new FillMapCommand(this, std::move(plan), replacement));
}

void State::mapPaint(const QPoint& coord, int tile_index, bool mergeable)
{
    if (!isValidMapCoord(coord)) {
        return;
    }
    const int cell_bank = effectiveBankForCell(coord);
    const int clamped_tile = std::clamp(tile_index, 0, std::max(0, maxTilesForBank(cell_bank) - 1));
    _undoStack->push(new PaintMapCommand(this, coord, clamped_tile, mergeable));
}

void State::mapPaintCells(
    const std::vector<MapCellEdit>& edits,
    bool mergeable,
    const QString& undo_text)
{
    if (edits.empty()) {
        return;
    }
    std::vector<MapCellEdit> sanitized;
    sanitized.reserve(edits.size());
    for (MapCellEdit edit : edits) {
        if (!isValidMapCoord(edit.coord)) {
            continue;
        }
        const int cell_bank = effectiveBankForCell(edit.coord);
        const int max_tile = std::max(0, maxTilesForBank(cell_bank) - 1);
        edit.tile = static_cast<uint16_t>(std::clamp(static_cast<int>(edit.tile), 0, max_tile));
        edit.color = static_cast<uint8_t>(edit.color & 0x0FU);
        sanitized.push_back(edit);
    }
    if (sanitized.empty()) {
        return;
    }
    _undoStack->push(new PaintMapCellsCommand(this, std::move(sanitized), mergeable, undo_text));
}

void State::mapFlipHorizontally(const QRect& region)
{
    const QRect full_rect(0, 0, _mapSize.width(), _mapSize.height());
    const QRect target = region.isEmpty() ? full_rect : region.normalized().intersected(full_rect);
    if (target.width() <= 1 || target.height() <= 0) {
        return;
    }
    _undoStack->push(new TransformMapRegionCommand(this, target, MapRegionTransform::kFlipH));
}

void State::mapFlipVertically(const QRect& region)
{
    const QRect full_rect(0, 0, _mapSize.width(), _mapSize.height());
    const QRect target = region.isEmpty() ? full_rect : region.normalized().intersected(full_rect);
    if (target.width() <= 0 || target.height() <= 1) {
        return;
    }
    _undoStack->push(new TransformMapRegionCommand(this, target, MapRegionTransform::kFlipV));
}

void State::mapScroll(const QRect& region, int dx, int dy)
{
    const QRect full_rect(0, 0, _mapSize.width(), _mapSize.height());
    const QRect target = region.isEmpty() ? full_rect : region.normalized().intersected(full_rect);
    if (target.isEmpty()) {
        return;
    }
    if (dx < 0 && target.width() > 1) {
        _undoStack->push(new TransformMapRegionCommand(this, target, MapRegionTransform::kScrollLeft));
    } else if (dx > 0 && target.width() > 1) {
        _undoStack->push(new TransformMapRegionCommand(this, target, MapRegionTransform::kScrollRight));
    } else if (dy < 0 && target.height() > 1) {
        _undoStack->push(new TransformMapRegionCommand(this, target, MapRegionTransform::kScrollUp));
    } else if (dy > 0 && target.height() > 1) {
        _undoStack->push(new TransformMapRegionCommand(this, target, MapRegionTransform::kScrollDown));
    }
}

void State::mapCrop(const QRect& region)
{
    const QRect full_rect(0, 0, _mapSize.width(), _mapSize.height());
    const QRect target = region.normalized().intersected(full_rect);
    if (target.isEmpty() || target == full_rect) {
        return;
    }
    _undoStack->push(new CropMapCommand(this, target));
}

std::vector<QPoint> State::findTileUsagesInMap(int tile_index, int map_index) const
{
    std::vector<QPoint> matches;
    if (!isValidTileIndex(tile_index) || _maps.empty()) {
        return matches;
    }
    const int resolved_map = (map_index >= 0 && map_index < static_cast<int>(_maps.size()))
        ? map_index
        : std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1);
    const bool multi_bank = (bankCount() > 1);
    const bool has_room_overrides = multi_bank && hasRoomBankOverrides(resolved_map);
    if (multi_bank && !has_room_overrides && mapBankIndex(resolved_map) != _activeBankIndex) {
        return matches;
    }

    const MapBuffer& map_buffer = _maps[static_cast<size_t>(resolved_map)];
    const uint16_t needle = static_cast<uint16_t>(tile_index);
    const QSize target_size = getMapSize(resolved_map);
    const int width = target_size.width();
    const int height = target_size.height();
    if (!has_room_overrides) {
        for (int y = 0; y < height; ++y) {
            const size_t row_base = static_cast<size_t>(y) * static_cast<size_t>(width);
            for (int x = 0; x < width; ++x) {
                if (map_buffer[row_base + static_cast<size_t>(x)] == needle) {
                    matches.emplace_back(x, y);
                }
            }
        }
        return matches;
    }

    for (int y = 0; y < height; ++y) {
        const size_t row_base = static_cast<size_t>(y) * static_cast<size_t>(width);
        for (int x = 0; x < width; ++x) {
            if (map_buffer[row_base + static_cast<size_t>(x)] == needle
                && effectiveBankForCell(QPoint(x, y), resolved_map) == _activeBankIndex) {
                matches.emplace_back(x, y);
            }
        }
    }
    return matches;
}

int State::countTileUsagesAcrossMaps(int tile_index) const noexcept
{
    if (!isValidTileIndex(tile_index)) {
        return 0;
    }
    const uint16_t needle = static_cast<uint16_t>(tile_index);
    const bool multi_bank = (bankCount() > 1);
    int total = 0;
    for (int map_index = 0; map_index < static_cast<int>(_maps.size()); ++map_index) {
        const MapBuffer& map_buffer = _maps[static_cast<size_t>(map_index)];
        if (!multi_bank || !hasRoomBankOverrides(map_index)) {
            if (multi_bank && mapBankIndex(map_index) != _activeBankIndex) {
                continue;
            }
            for (const uint16_t cell : map_buffer) {
                if (cell == needle) {
                    ++total;
                }
            }
            continue;
        }
        const QSize size = getMapSize(map_index);
        const int width = size.width();
        const int height = size.height();
        for (int y = 0; y < height; ++y) {
            const size_t row_base = static_cast<size_t>(y) * static_cast<size_t>(width);
            for (int x = 0; x < width; ++x) {
                if (map_buffer[row_base + static_cast<size_t>(x)] == needle
                    && effectiveBankForCell(QPoint(x, y), map_index) == _activeBankIndex) {
                    ++total;
                }
            }
        }
    }
    return total;
}

std::vector<QPoint> State::findCharUsagesInMap(int char_index, int map_index) const
{
    std::vector<QPoint> matches;
    if (char_index < 0 || char_index >= activeCharCount() || _maps.empty()) {
        return matches;
    }
    const int resolved_map = (map_index >= 0 && map_index < static_cast<int>(_maps.size()))
        ? map_index
        : std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1);
    const bool multi_bank = (bankCount() > 1);
    const bool has_room_overrides = multi_bank && hasRoomBankOverrides(resolved_map);
    if (multi_bank && !has_room_overrides && mapBankIndex(resolved_map) != _activeBankIndex) {
        return matches;
    }

    const std::vector<int> tiles = tilesReferencingChar(char_index);
    if (tiles.empty()) {
        return matches;
    }
    std::vector<uint8_t> tile_hit(static_cast<size_t>(maxTiles()), 0U);
    for (const int tile_index : tiles) {
        if (tile_index >= 0 && static_cast<size_t>(tile_index) < tile_hit.size()) {
            tile_hit[static_cast<size_t>(tile_index)] = 1U;
        }
    }

    const MapBuffer& map_buffer = _maps[static_cast<size_t>(resolved_map)];
    const QSize target_size = getMapSize(resolved_map);
    const int width = target_size.width();
    const int height = target_size.height();
    if (!has_room_overrides) {
        for (int y = 0; y < height; ++y) {
            const size_t row_base = static_cast<size_t>(y) * static_cast<size_t>(width);
            for (int x = 0; x < width; ++x) {
                const uint16_t tile_id = map_buffer[row_base + static_cast<size_t>(x)];
                if (tile_id < tile_hit.size() && tile_hit[tile_id] != 0U) {
                    matches.emplace_back(x, y);
                }
            }
        }
        return matches;
    }

    for (int y = 0; y < height; ++y) {
        const size_t row_base = static_cast<size_t>(y) * static_cast<size_t>(width);
        for (int x = 0; x < width; ++x) {
            const uint16_t tile_id = map_buffer[row_base + static_cast<size_t>(x)];
            if (tile_id < tile_hit.size() && tile_hit[tile_id] != 0U
                && effectiveBankForCell(QPoint(x, y), resolved_map) == _activeBankIndex) {
                matches.emplace_back(x, y);
            }
        }
    }
    return matches;
}

int State::countCharUsagesAcrossMaps(int char_index) const noexcept
{
    if (char_index < 0 || char_index >= activeCharCount()) {
        return 0;
    }

    const int target_effective_char = effectiveCharIndex(char_index);
    const int total_tiles = std::min(maxTiles(), kMaxBitmapTiles);
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();

    std::bitset<kMaxBitmapTiles> tile_hit { };
    for (int tile_index = 0; tile_index < total_tiles; ++tile_index) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            bool matched = false;
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int sub_char = getTileCharIndex(tile_index, sub_x, sub_y);
                if (sub_char >= 0 && effectiveCharIndex(sub_char) == target_effective_char) {
                    tile_hit.set(static_cast<size_t>(tile_index));
                    matched = true;
                    break;
                }
            }
            if (matched) {
                break;
            }
        }
    }
    if (!tile_hit.any()) {
        return 0;
    }

    int total = 0;
    const int map_count = static_cast<int>(_maps.size());
    for (int map_index = 0; map_index < map_count; ++map_index) {
        const MapBuffer& map_buffer = _maps[static_cast<size_t>(map_index)];
        if (bankCount() <= 1 || !hasRoomBankOverrides(map_index)) {
            if (bankCount() > 1 && mapBankIndex(map_index) != _activeBankIndex) {
                continue;
            }
            for (const uint16_t tile_id : map_buffer) {
                if (tile_id < static_cast<uint16_t>(total_tiles) && tile_hit.test(tile_id)) {
                    ++total;
                }
            }
            continue;
        }
        const QSize map_size = getMapSize(map_index);
        const int map_width = std::max(1, map_size.width());
        const int map_height = std::max(1, map_size.height());
        for (int y = 0; y < map_height; ++y) {
            for (int x = 0; x < map_width; ++x) {
                const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(map_width)
                    + static_cast<size_t>(x);
                if (offset >= map_buffer.size()) {
                    continue;
                }
                if (effectiveBankForCell(QPoint(x, y), map_index) != _activeBankIndex) {
                    continue;
                }
                const uint16_t tile_id = map_buffer[offset];
                if (tile_id < static_cast<uint16_t>(total_tiles) && tile_hit.test(tile_id)) {
                    ++total;
                }
            }
        }
    }
    return total;
}

void State::mapFillRect(const QRect& region, int tile_index)
{
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    // Skip pushing a no-op undo command when every cell in `clipped` already
    // holds its bank-clamped `requested_tile` (and `target_color` / `target_screen_color`
    // when `One Per Char` is active).
    const bool per_cell_banks = hasRoomBankOverrides(_mapIndex);
    const int map_bank = mapBankIndex(_mapIndex);
    const int requested_tile = std::clamp(tile_index, 0, std::max(0, maxTilesAcrossBanks() - 1));
    const uint16_t default_target_tile = static_cast<uint16_t>(
        std::clamp(tile_index, 0, std::max(0, maxTilesForBank(map_bank) - 1)));
    const bool check_color = (foregroundColorModeForMap(_mapIndex) == FOREGROUND_COLOR_PER_CHAR);
    const uint8_t target_color = static_cast<uint8_t>(getGlobalColorForPen(PEN_FOREGROUND));
    const ScreenColorMapBuffer* const active_screen_map = screenColorMapAt(_mapIndex);
    const bool check_screen_color = check_color && (active_screen_map != nullptr);
    const uint8_t target_screen_color = State::packScreenColor(
        getGlobalColorForPen(PEN_MULTICOLOR1),
        getGlobalColorForPen(PEN_MULTICOLOR2));
    const MapBuffer& active_map = _currentMap();
    const ColorMapBuffer& active_color_map = _currentColorMap();
    const int map_width = _mapSize.width();
    bool any_differs = false;
    for (int y = clipped.top(); y <= clipped.bottom() && !any_differs; ++y) {
        const size_t row_base = MapLinearIndex(clipped.left(), y, map_width);
        for (int x = 0; x < clipped.width(); ++x) {
            const size_t cell_index = row_base + static_cast<size_t>(x);
            const uint16_t expected_tile = per_cell_banks
                ? static_cast<uint16_t>(
                      std::clamp(requested_tile, 0, std::max(0, maxTilesForCell(QPoint(clipped.left() + x, y)) - 1)))
                : default_target_tile;
            if (active_map[cell_index] != expected_tile
                || (check_color && (active_color_map[cell_index] & 0x0FU) != target_color)
                || (check_screen_color && (*active_screen_map)[cell_index] != target_screen_color)) {
                any_differs = true;
                break;
            }
        }
    }
    if (!any_differs) {
        return;
    }

    _undoStack->push(new FillMapRectCommand(this, clipped, requested_tile));
}

void State::mapFillRectIncremental(const QRect& region, int start_tile_index)
{
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }
    const int clamped_start = std::clamp(start_tile_index, 0, std::max(0, maxTilesAcrossBanks() - 1));
    _undoStack->push(new FillMapRectIncrementalCommand(this, clipped, clamped_start));
}

void State::mapInsertRow(int row)
{
    const QSize new_size(_mapSize.width(), _mapSize.height() + 1);
    const bool can_resize = hasUniformMapSizes()
        ? canResizeMapsTo(new_size)
        : canResizeActiveMapTo(new_size);
    if (!can_resize) {
        return;
    }
    const int clamped_row = std::clamp(row, 0, _mapSize.height());
    _undoStack->push(new ModifyMapRowColCommand(this, ModifyMapRowColCommand::Operation::InsertRow, clamped_row));
}

void State::mapDeleteRow(int row)
{
    if (_mapSize.height() <= 1) {
        return;
    }
    const int clamped_row = std::clamp(row, 0, _mapSize.height() - 1);
    _undoStack->push(new ModifyMapRowColCommand(this, ModifyMapRowColCommand::Operation::DeleteRow, clamped_row));
}

void State::mapInsertColumn(int col)
{
    const QSize new_size(_mapSize.width() + 1, _mapSize.height());
    const bool can_resize = hasUniformMapSizes()
        ? canResizeMapsTo(new_size)
        : canResizeActiveMapTo(new_size);
    if (!can_resize) {
        return;
    }
    const int clamped_col = std::clamp(col, 0, _mapSize.width());
    _undoStack->push(new ModifyMapRowColCommand(this, ModifyMapRowColCommand::Operation::InsertColumn, clamped_col));
}

void State::mapDeleteColumn(int col)
{
    if (_mapSize.width() <= 1) {
        return;
    }
    const int clamped_col = std::clamp(col, 0, _mapSize.width() - 1);
    _undoStack->push(new ModifyMapRowColCommand(this, ModifyMapRowColCommand::Operation::DeleteColumn, clamped_col));
}

void State::mapClear(int tile_index)
{
    const int clamped_tile = std::clamp(tile_index, 0, std::max(0, maxTilesAcrossBanks() - 1));
    _undoStack->push(new ClearMapCommand(this, clamped_tile));
}

void State::colorMapPaint(const QPoint& coord, int color)
{
    if (!isValidMapCoord(coord)) {
        return;
    }
    colorMapPaint(QRect(coord, QSize(1, 1)), color);
}

void State::colorMapPaint(const QRect& region, int color)
{
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    // Skip pushing a no-op undo command when every cell in `clipped` already
    // holds `masked_color`.
    const uint8_t masked_color = static_cast<uint8_t>(static_cast<unsigned int>(color) & 0x0FU);
    const ColorMapBuffer& active_color_map = _currentColorMap();
    const int map_width = _mapSize.width();
    bool any_differs = false;
    for (int y = clipped.top(); y <= clipped.bottom() && !any_differs; ++y) {
        const size_t row_base = MapLinearIndex(clipped.left(), y, map_width);
        for (int x = 0; x < clipped.width(); ++x) {
            if ((active_color_map[row_base + static_cast<size_t>(x)] & 0x0FU) != masked_color) {
                any_differs = true;
                break;
            }
        }
    }
    if (!any_differs) {
        return;
    }

    _undoStack->push(new PaintColorMapCommand(this, clipped, static_cast<int>(masked_color)));
}

void State::screenColorMapPaint(const QPoint& coord, uint8_t screen_color, uint8_t nibble_mask)
{
    if (!isValidMapCoord(coord)) {
        return;
    }
    screenColorMapPaint(QRect(coord, QSize(1, 1)), screen_color, nibble_mask);
}

void State::screenColorMapPaint(const QRect& region, uint8_t screen_color, uint8_t nibble_mask)
{
    const ScreenColorMapBuffer* const active_screen_map = screenColorMapAt(_mapIndex);
    if (active_screen_map == nullptr || nibble_mask == 0U) {
        return;
    }
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    const int map_width = _mapSize.width();
    const uint8_t inverted_mask = static_cast<uint8_t>(~static_cast<unsigned int>(nibble_mask) & 0xFFU);
    const uint8_t masked_value = static_cast<uint8_t>(screen_color & nibble_mask);
    bool any_differs = false;
    for (int y = clipped.top(); y <= clipped.bottom() && !any_differs; ++y) {
        const size_t row_base = MapLinearIndex(clipped.left(), y, map_width);
        for (int x = 0; x < clipped.width(); ++x) {
            const uint8_t current = (*active_screen_map)[row_base + static_cast<size_t>(x)];
            const uint8_t updated = static_cast<uint8_t>((current & inverted_mask) | masked_value);
            if (updated != current) {
                any_differs = true;
                break;
            }
        }
    }
    if (!any_differs) {
        return;
    }

    _undoStack->push(new PaintColorMapCommand(this, clipped, screen_color, true, nibble_mask));
}

bool State::isModified() const
{
    return !_undoStack->isClean();
}

void State::undo()
{
    _undoStack->undo();
}

void State::redo()
{
    _undoStack->redo();
}

void State::clearUndoStack()
{
    _undoStack->clear();
}

bool State::isValidTileProperties(
    const TileProperties& properties,
    CharacterMode mode) noexcept
{
    const int tile_width = properties.size.width();
    const int tile_height = properties.size.height();
    if (tile_width < 1 || tile_width > MAX_TILE_WIDTH
        || tile_height < 1 || tile_height > MAX_TILE_HEIGHT
        || (tile_width * tile_height) > kMaxTileArea) {
        return false;
    }

    if (properties.layoutMode == TILE_LAYOUT_FORMULA) {
        const int max_interleaved = std::min(maxChars(mode), kMaxInterleaved);
        return properties.interleaved >= 1 && properties.interleaved <= max_interleaved;
    }
    if (properties.layoutMode == TILE_LAYOUT_FORMULA_SHEET) {
        if (isBitmapMode(mode)) {
            return false;
        }
        const int max_stride = std::min(maxChars(mode), kMaxInterleaved);
        return properties.interleaved >= tile_width && properties.interleaved <= max_stride;
    }
    if (properties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        return properties.interleaved == 1
            && properties.tileCount >= 1
            && properties.tileCount <= maxAllowedTiles(mode);
    }
    return false;
}

int State::formulaMaxTiles(const TileProperties& properties, int char_count) noexcept
{
    const int safe_chars = std::max(1, char_count);
    const int tile_width = std::max(1, properties.size.width());
    const int tile_height = std::max(1, properties.size.height());
    if (properties.layoutMode == TILE_LAYOUT_FORMULA_SHEET) {
        const SheetGridMetrics sheet = ComputeSheetGridMetrics(properties, tile_width);
        const int char_rows = safe_chars / sheet.row_stride;
        const int tile_rows = char_rows / tile_height;
        return std::max(1, sheet.tiles_per_row * tile_rows);
    }
    const int area = tile_width * tile_height;
    return std::max(1, safe_chars / area);
}

int State::formulaTileCharIndex(
    const TileProperties& properties,
    int tile_index,
    int sub_x,
    int sub_y,
    int char_count) noexcept
{
    const int tile_width = properties.size.width();
    const int tile_height = properties.size.height();
    const int max_tiles = formulaMaxTiles(properties, char_count);
    if (tile_index < 0 || tile_index >= max_tiles
        || sub_x < 0 || sub_x >= tile_width
        || sub_y < 0 || sub_y >= tile_height
        || char_count <= 0) {
        return -1;
    }

    int char_index = -1;
    if (properties.layoutMode == TILE_LAYOUT_FORMULA_SHEET) {
        const SheetGridMetrics sheet = ComputeSheetGridMetrics(properties, tile_width);
        const int tile_col = tile_index % sheet.tiles_per_row;
        const int tile_row = tile_index / sheet.tiles_per_row;
        char_index = (tile_row * tile_height + sub_y) * sheet.row_stride + (tile_col * tile_width + sub_x);
    } else {
        const int tile_area = tile_width * tile_height;
        const int step = std::max(1, properties.interleaved);
        const int base_char = (step == 1) ? (tile_index * tile_area) : tile_index;
        char_index = base_char + (sub_y * tile_width + sub_x) * step;
    }
    if (char_index < 0 || char_index >= char_count) {
        return -1;
    }
    return char_index;
}

int State::formulaTileFromCharIndex(
    const TileProperties& properties,
    int char_index,
    int char_count) noexcept
{
    const int safe_chars = std::max(1, char_count);
    const int clamped_char = std::clamp(char_index, 0, safe_chars - 1);
    const int max_tile_index = std::max(1, formulaMaxTiles(properties, safe_chars)) - 1;
    const int tile_width = std::max(1, properties.size.width());
    const int tile_height = std::max(1, properties.size.height());

    if (properties.layoutMode == TILE_LAYOUT_FORMULA_SHEET) {
        const SheetGridMetrics sheet = ComputeSheetGridMetrics(properties, tile_width);
        const int char_rows = std::max(1, safe_chars / sheet.row_stride);
        const int tile_rows = std::max(1, char_rows / tile_height);
        const int char_row = clamped_char / sheet.row_stride;
        const int char_col = clamped_char % sheet.row_stride;
        const int tile_row = std::clamp(char_row / tile_height, 0, tile_rows - 1);
        const int tile_col = std::clamp(char_col / tile_width, 0, sheet.tiles_per_row - 1);
        return std::clamp(tile_row * sheet.tiles_per_row + tile_col, 0, max_tile_index);
    }

    const int area = tile_width * tile_height;
    if (properties.interleaved <= 1) {
        return std::clamp(clamped_char / area, 0, max_tile_index);
    }
    // For interleaved formulaic tiles, tile `t` references `t + plane * step`
    // for `plane` in `[0, area - 1]`. Scan from the highest plane down so we
    // return the lowest valid tile that actually contains `clamped_char`, even
    // when `step < maxTiles` creates overlapping ranges (e.g. 1x2, step = 64
    // where char 128 belongs to tile 64 rather than tile 0).
    const int step = std::max(1, properties.interleaved);
    for (int plane = area - 1; plane >= 0; --plane) {
        const int candidate_tile = clamped_char - (plane * step);
        if (candidate_tile >= 0 && candidate_tile <= max_tile_index) {
            return candidate_tile;
        }
    }
    return std::clamp(clamped_char % step, 0, max_tile_index);
}

int State::maxTiles() const noexcept
{
    if (_tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        return std::clamp(_tileProperties.tileCount, 1, maxAllowedTiles());
    }
    return formulaMaxTiles(_tileProperties, activeCharCount());
}

bool State::isValidTileIndex(int tile_index) const noexcept
{
    return tile_index >= 0 && tile_index < maxTiles();
}

int State::getTileCharIndex(int tile_index, int sub_x, int sub_y) const noexcept
{
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    if (tile_index < 0 || tile_index >= maxTiles()
        || sub_x < 0 || sub_x >= tile_width
        || sub_y < 0 || sub_y >= tile_height) {
        return -1;
    }

    if (_tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        const size_t offset = TileTableOffset(tile_index, sub_x, sub_y, tile_width, tile_height);
        if (offset >= _tileTable.size()) {
            return -1;
        }
        return static_cast<int>(_tileTable[offset]);
    }

    return formulaTileCharIndex(_tileProperties, tile_index, sub_x, sub_y, activeCharCount());
}

std::vector<int> State::tilesReferencingChar(int char_index) const
{
    std::vector<int> result;
    if (char_index < 0 || char_index >= activeCharCount()) {
        return result;
    }

    const int target_effective_char = effectiveCharIndex(char_index);
    const int total_tiles = maxTiles();
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();

    for (int tile_index = 0; tile_index < total_tiles; ++tile_index) {
        bool matches = false;
        for (int sub_y = 0; sub_y < tile_height && !matches; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int sub_char = getTileCharIndex(tile_index, sub_x, sub_y);
                if (sub_char >= 0 && effectiveCharIndex(sub_char) == target_effective_char) {
                    matches = true;
                    break;
                }
            }
        }
        if (matches) {
            result.push_back(tile_index);
        }
    }
    return result;
}

int State::charUsageCount(int char_index) const noexcept
{
    if (char_index < 0 || char_index >= activeCharCount()) {
        return 0;
    }

    const int target_effective_char = effectiveCharIndex(char_index);
    const int total_tiles = maxTiles();
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    int count = 0;

    for (int tile_index = 0; tile_index < total_tiles; ++tile_index) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int sub_char = getTileCharIndex(tile_index, sub_x, sub_y);
                if (sub_char >= 0 && effectiveCharIndex(sub_char) == target_effective_char) {
                    ++count;
                }
            }
        }
    }
    return count;
}

int State::getCharIndexFromTileIndex(int tile_index) const noexcept
{
    return std::max(0, getTileCharIndex(tile_index, 0, 0));
}

int State::getTileIndexFromCharIndex(int char_index) const noexcept
{
    const int clamped_char = std::clamp(char_index, 0, activeCharCount() - 1);
    if (_tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        const int target_effective_char = effectiveCharIndex(clamped_char);
        const int total_tiles = maxTiles();
        const int tile_width = _tileProperties.size.width();
        const int tile_height = _tileProperties.size.height();
        for (int tile_index = 0; tile_index < total_tiles; ++tile_index) {
            for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                    const int sub_char = getTileCharIndex(tile_index, sub_x, sub_y);
                    if (sub_char >= 0 && effectiveCharIndex(sub_char) == target_effective_char) {
                        return tile_index;
                    }
                }
            }
        }
        return 0;
    }
    return formulaTileFromCharIndex(_tileProperties, clamped_char, activeCharCount());
}

int State::effectiveCharIndex(int char_index) const noexcept
{
    const int clamped = std::clamp(char_index, 0, activeCharCount() - 1);
    if (_characterMode == CHARACTER_MODE_EXTENDED_COLOR) {
        return static_cast<int>(static_cast<unsigned int>(clamped) & 0x3FU);
    }
    return clamped;
}

bool State::hasAliasedSubChars(int tile_index) const noexcept
{
    if (!isValidTileIndex(tile_index)) {
        return false;
    }
    if (!isArbitraryTileLayout()
        && (_characterMode != CHARACTER_MODE_EXTENDED_COLOR
            || (_tileProperties.layoutMode == TILE_LAYOUT_FORMULA
                && _tileProperties.interleaved == 1
                && (_tileProperties.size.width() * _tileProperties.size.height()) <= ECM_CHAR_COUNT))) {
        // Non-ECM Formulaic tiles (Linear, Interleaved, and 2D Sheet) never repeat
        // a physical glyph slot within one tile, and Linear ECM tiles never wrap
        // when W * H <= 64.
        return false;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int char_limit = activeCharCount();
    std::bitset<kMaxBitmapChars> seen;
    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const int char_index = getTileCharIndex(tile_index, sub_x, sub_y);
            if (char_index < 0 || char_index >= char_limit) {
                continue;
            }
            const size_t physical_char_index = static_cast<size_t>(effectiveCharIndex(char_index));
            if (seen.test(physical_char_index)) {
                return true;
            }
            seen.set(physical_char_index);
        }
    }
    return false;
}

const uint8_t* State::getCharAtIndex(int char_index) const
{
    const int effective = effectiveCharIndex(char_index);
    return _charset.data() + static_cast<size_t>(effective) * 8U;
}

void State::copyTileFromIndex(int tile_index, uint8_t* buffer, int buffer_size) const
{
    if (buffer == nullptr || buffer_size <= 0 || !isValidTileIndex(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int tile_area = tile_width * tile_height;
    if (buffer_size < tile_area * 8) {
        return;
    }

    // Bypass the contiguous block copy in ECM, 2D Sheet, and Arbitrary mode because
    // tiles may wrap across 64-glyph ECM banks or reference non-contiguous slots.
    if (_tileProperties.layoutMode == TILE_LAYOUT_FORMULA && !isExtendedColorMode() && _tileProperties.interleaved == 1) {
        const size_t src_base = static_cast<size_t>(tile_index * tile_area * 8);
        const size_t bytes_to_copy = std::min(
            static_cast<size_t>(tile_area * 8),
            _charset.size() - std::min(src_base, _charset.size()));
        std::copy_n(_charset.data() + src_base, bytes_to_copy, buffer);
        return;
    }

    const int char_limit = activeCharCount();
    for (int i = 0; i < tile_area; ++i) {
        const int char_index = getTileCharIndex(tile_index, i % tile_width, i / tile_width);
        if (char_index >= 0 && char_index < char_limit) {
            const int effective_char = effectiveCharIndex(char_index);
            std::memcpy(
                buffer + static_cast<size_t>(i) * 8U,
                _charset.data() + static_cast<size_t>(effective_char) * 8U,
                8U);
        }
    }
}

void State::copyTileToIndex(int tile_index, const uint8_t* buffer, int buffer_size)
{
    if (buffer == nullptr || buffer_size <= 0 || !isValidTileIndex(tile_index)) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int tile_area = tile_width * tile_height;
    if (buffer_size < tile_area * 8) {
        return;
    }

    // Bypass the contiguous block copy in ECM, 2D Sheet, and Arbitrary mode because
    // tiles may wrap across 64-glyph ECM banks or reference non-contiguous slots.
    if (_tileProperties.layoutMode == TILE_LAYOUT_FORMULA && !isExtendedColorMode() && _tileProperties.interleaved == 1) {
        const size_t dst_base = static_cast<size_t>(tile_index * tile_area * 8);
        const size_t bytes_to_copy = std::min(
            static_cast<size_t>(tile_area * 8),
            _charset.size() - std::min(dst_base, _charset.size()));
        std::copy_n(buffer, bytes_to_copy, _charset.data() + dst_base);
    } else {
        const int char_limit = activeCharCount();
        for (int i = 0; i < tile_area; ++i) {
            const int char_index = getTileCharIndex(tile_index, i % tile_width, i / tile_width);
            if (char_index >= 0 && char_index < char_limit) {
                const int effective_char = effectiveCharIndex(char_index);
                std::memcpy(
                    _charset.data() + static_cast<size_t>(effective_char) * 8U,
                    buffer + static_cast<size_t>(i) * 8U,
                    8U);
            }
        }
    }

    emit tileUpdated(tile_index);
    emit contentsChanged();
}

const State::MapBuffer& State::mapAt(int map_index) const
{
    const int clamped_index = std::clamp(map_index, 0, getMapCount() - 1);
    return _maps[static_cast<size_t>(clamped_index)];
}

const State::ColorMapBuffer& State::colorMapAt(int map_index) const
{
    const int clamped_index = std::clamp(map_index, 0, static_cast<int>(_colorMaps.size()) - 1);
    return _colorMaps[static_cast<size_t>(clamped_index)];
}

QString State::getMapName(int map_index) const
{
    if (map_index < 0 || map_index >= static_cast<int>(_mapNames.size())) {
        return QString();
    }
    return _mapNames[static_cast<size_t>(map_index)];
}

bool State::hasCustomMapNames() const noexcept
{
    return std::any_of(_mapNames.begin(), _mapNames.end(), [](const QString& name) {
        return !name.isEmpty();
    });
}

void State::setMapNameDirect(int map_index, const QString& name)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    if (_mapNames.size() != _maps.size()) {
        _mapNames.resize(_maps.size());
    }
    _mapNames[static_cast<size_t>(map_index)] = name.trimmed().left(kMaxMapNameLength);
}

bool State::hasNonDefaultCharColors() const noexcept
{
    const size_t char_limit = std::min(static_cast<size_t>(activeCharCount()), _charColors.size());
    for (size_t i = 0U; i < char_limit; ++i) {
        if ((_charColors[i] & 0x0FU) != TILE_COLORS_DEFAULT) {
            return true;
        }
    }
    const size_t screen_limit = std::min(static_cast<size_t>(activeCharCount()), _charScreenColors.size());
    for (size_t i = 0U; i < screen_limit; ++i) {
        if (_charScreenColors[i] != kDefaultScreenColor) {
            return true;
        }
    }
    return false;
}

uint8_t State::getCharMaterial(int char_index) const noexcept
{
    if (char_index < 0 || static_cast<size_t>(char_index) >= _charMaterials.size()) {
        return 0U;
    }
    return static_cast<uint8_t>(_charMaterials[static_cast<size_t>(char_index)] & kMaxCharMaterial);
}

bool State::hasNonDefaultCharMaterials() const noexcept
{
    return std::any_of(_charMaterials.begin(), _charMaterials.end(), [](uint8_t material) {
        return (material & kMaxCharMaterial) != 0U;
    });
}

uint8_t State::getTileTag(int tile_index) const noexcept
{
    if (tile_index < 0 || static_cast<size_t>(tile_index) >= _tileTags.size()) {
        return 0U;
    }
    return _tileTags[static_cast<size_t>(tile_index)];
}

bool State::hasNonDefaultTileTags() const noexcept
{
    return std::any_of(_tileTags.begin(), _tileTags.end(), [](uint8_t tag) {
        return tag != 0U;
    });
}

QString State::getTileName(int tile_index) const
{
    if (tile_index < 0 || static_cast<size_t>(tile_index) >= _tileNames.size()) {
        return QString();
    }
    return _tileNames[static_cast<size_t>(tile_index)];
}

bool State::hasNonDefaultTileNames() const noexcept
{
    return std::any_of(_tileNames.begin(), _tileNames.end(), [](const QString& name) {
        return !name.isEmpty();
    });
}

void State::setCharMaterial(int char_index, uint8_t material)
{
    if (char_index < 0 || char_index >= activeCharCount()) {
        return;
    }
    const uint8_t masked = static_cast<uint8_t>(material & kMaxCharMaterial);
    if (getCharMaterial(char_index) == masked) {
        return;
    }
    _undoStack->push(new SetCharMaterialCommand(this, char_index, masked));
}

void State::setTileTag(int tile_index, uint8_t tag)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    if (getTileTag(tile_index) == tag) {
        return;
    }
    _undoStack->push(new SetTileTagCommand(this, tile_index, tag));
}

void State::setTileName(int tile_index, const QString& name)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    const QString sanitized = sanitizeTileName(name);
    if (getTileName(tile_index) == sanitized) {
        return;
    }
    _undoStack->push(new SetTileNameCommand(this, tile_index, sanitized));
}

void State::setMaterialPalette(const vchar64::MaterialPalette& palette)
{
    if (_materialPalette == palette) {
        return;
    }
    _undoStack->push(new SetMaterialPaletteCommand(this, palette));
}

void State::setTerrainSets(const std::vector<vchar64::TerrainSet>& sets)
{
    std::vector<vchar64::TerrainSet> normalized = sets;
    ClampTerrainSetsPerBank(*this, normalized);
    if (_terrainSets == normalized) {
        return;
    }
    _undoStack->push(new SetTerrainSetsCommand(this, std::move(normalized)));
}

void State::setTerrainSetsDirect(const std::vector<vchar64::TerrainSet>& sets)
{
    _terrainSets = sets;
    ClampTerrainSetsPerBank(*this, _terrainSets);
}

bool State::hasAnyScreenColorMap() const noexcept
{
    return std::any_of(
        _screenColorMaps.begin(),
        _screenColorMaps.end(),
        [](const ScreenColorMapBuffer& plane) noexcept { return !plane.empty(); });
}

const State::ScreenColorMapBuffer* State::screenColorMapAt(int map_index) const noexcept
{
    if (map_index < 0 || map_index >= static_cast<int>(_screenColorMaps.size())) {
        return nullptr;
    }
    const ScreenColorMapBuffer& plane = _screenColorMaps[static_cast<size_t>(map_index)];
    return plane.empty() ? nullptr : &plane;
}

void State::resetCharsetBuffer() noexcept
{
    std::fill(_charset.begin(), _charset.end(), uint8_t { 0U });
}

bool State::assignImportedBuffers(
    const CharsetBuffer& charset_buffer,
    const TileColorsBuffer& tile_colors_buffer,
    const QSize& new_map_size,
    MapBuffer map_cells,
    ColorMapBuffer new_color_cells)
{
    std::vector<MapBuffer> single_map;
    single_map.push_back(std::move(map_cells));
    std::vector<ColorMapBuffer> single_color_map;
    if (!new_color_cells.empty()) {
        single_color_map.push_back(std::move(new_color_cells));
    }
    return assignImportedBuffers(
        charset_buffer,
        tile_colors_buffer,
        new_map_size,
        std::move(single_map),
        std::move(single_color_map));
}

bool State::assignImportedBuffers(
    const CharsetBuffer& charset_buffer,
    const TileColorsBuffer& tile_colors_buffer,
    const QSize& new_map_size,
    std::vector<MapBuffer> maps,
    std::vector<ColorMapBuffer> new_color_maps)
{
    return assignImportedBuffers(
        charset_buffer,
        tile_colors_buffer,
        new_map_size,
        std::move(maps),
        std::move(new_color_maps),
        _tileProperties,
        _tileTable,
        _characterMode);
}

bool State::assignImportedBuffers(
    const CharsetBuffer& charset_buffer,
    const TileColorsBuffer& tile_colors_buffer,
    const QSize& new_map_size,
    std::vector<MapBuffer> maps,
    std::vector<ColorMapBuffer> new_color_maps,
    const TileProperties& tile_properties,
    std::vector<uint16_t> tile_table)
{
    return assignImportedBuffers(
        charset_buffer,
        tile_colors_buffer,
        new_map_size,
        std::move(maps),
        std::move(new_color_maps),
        tile_properties,
        std::move(tile_table),
        _characterMode);
}

bool State::assignImportedBuffers(
    const CharsetBuffer& charset_buffer,
    const TileColorsBuffer& tile_colors_buffer,
    const QSize& new_map_size,
    std::vector<MapBuffer> maps,
    std::vector<ColorMapBuffer> new_color_maps,
    const TileProperties& tile_properties,
    std::vector<uint16_t> tile_table,
    CharacterMode target_mode,
    TileScreenColorsBuffer tile_screen_colors,
    std::vector<ScreenColorMapBuffer> new_screen_color_maps)
{
    std::vector<QSize> map_sizes(maps.size(), new_map_size);
    return assignImportedBuffersImpl(
        charset_buffer,
        tile_colors_buffer,
        std::move(map_sizes),
        std::move(maps),
        std::move(new_color_maps),
        tile_properties,
        std::move(tile_table),
        target_mode,
        std::move(tile_screen_colors),
        std::move(new_screen_color_maps));
}

bool State::assignImportedBuffersVariableMaps(
    const CharsetBuffer& charset_buffer,
    const TileColorsBuffer& tile_colors_buffer,
    std::vector<QSize> map_sizes,
    std::vector<MapBuffer> maps,
    std::vector<ColorMapBuffer> new_color_maps,
    const TileProperties& tile_properties,
    std::vector<uint16_t> tile_table,
    CharacterMode target_mode,
    TileScreenColorsBuffer tile_screen_colors,
    std::vector<ScreenColorMapBuffer> new_screen_color_maps)
{
    return assignImportedBuffersImpl(
        charset_buffer,
        tile_colors_buffer,
        std::move(map_sizes),
        std::move(maps),
        std::move(new_color_maps),
        tile_properties,
        std::move(tile_table),
        target_mode,
        std::move(tile_screen_colors),
        std::move(new_screen_color_maps));
}

bool State::replaceMap(
    const QSize& size,
    MapBuffer cells,
    ColorMapBuffer new_color_cells)
{
    std::vector<MapBuffer> single_map;
    single_map.push_back(std::move(cells));
    std::vector<ColorMapBuffer> single_color_map;
    if (!new_color_cells.empty()) {
        single_color_map.push_back(std::move(new_color_cells));
    }
    return replaceMaps(size, std::move(single_map), std::move(single_color_map));
}

bool State::replaceMaps(
    const QSize& size,
    std::vector<MapBuffer> maps,
    std::vector<ColorMapBuffer> new_color_maps)
{
    if (!AreValidMapBuffers(size, maps, new_color_maps, /*require_color_maps=*/false)) {
        return false;
    }

    // Default-fill `_colorMaps` when callers pass an empty vector; otherwise mask
    // caller-supplied entries to 4-bit C64 Color RAM values.
    const size_t expected_cells = static_cast<size_t>(size.width()) * static_cast<size_t>(size.height());
    if (new_color_maps.empty()) {
        new_color_maps.assign(maps.size(), ColorMapBuffer(expected_cells, TILE_COLORS_DEFAULT));
    } else {
        for (ColorMapBuffer& color_buffer : new_color_maps) {
            for (uint8_t& color_entry : color_buffer) {
                color_entry &= 0x0FU;
            }
        }
    }

    _mapSize = size;
    _maps = std::move(maps);
    _colorMaps = std::move(new_color_maps);
    _mapNames.assign(_maps.size(), QString());
    _mapSizes.assign(_maps.size(), _mapSize);
    _mapColorOverrides.assign(_maps.size(), MapColorOverride { });
    _roomColorOverrides.assign(_maps.size(), RoomColorMap { });
    _mapBankIndices.assign(_maps.size(), 0);
    _roomBankOverrides.assign(_maps.size(), RoomBankMap { });
    _mapEntityLayers.assign(_maps.size(), vchar64::MapEntityLayer { });
    if (isBitmapModeForBank(0)) {
        _screenColorMaps.assign(_maps.size(), ScreenColorMapBuffer(expected_cells, kDefaultScreenColor));
    } else {
        _screenColorMaps.assign(_maps.size(), ScreenColorMapBuffer { });
    }
    _mapIndex = 0;
    return true;
}

bool State::replaceActiveMapDirect(
    const QSize& map_size,
    MapBuffer map_cells,
    ColorMapBuffer color_cells,
    ScreenColorMapBuffer screen_color_cells)
{
    if (_maps.empty()) {
        return false;
    }

    const int map_width = map_size.width();
    const int map_height = map_size.height();
    if (map_width < 1 || map_width > kMaxMapDim
        || map_height < 1 || map_height > kMaxMapDim) {
        return false;
    }

    const uint64_t expected_cells_u64 = static_cast<uint64_t>(map_width)
        * static_cast<uint64_t>(map_height);
    if (expected_cells_u64 > static_cast<uint64_t>(kMaxMapCells)
        || !canResizeActiveMapTo(map_size)) {
        return false;
    }

    const size_t expected_cells = static_cast<size_t>(expected_cells_u64);
    if (map_cells.size() != expected_cells) {
        return false;
    }
    if (!color_cells.empty() && color_cells.size() != expected_cells) {
        return false;
    }
    if (!screen_color_cells.empty() && screen_color_cells.size() != expected_cells) {
        return false;
    }

    if (color_cells.empty()) {
        color_cells.assign(expected_cells, TILE_COLORS_DEFAULT);
    } else {
        for (uint8_t& color_entry : color_cells) {
            color_entry &= 0x0FU;
        }
    }

    const size_t active = static_cast<size_t>(
        std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
    const bool bitmap_mode = isBitmapModeForMap(static_cast<int>(active));
    if (bitmap_mode && screen_color_cells.empty()) {
        screen_color_cells.assign(expected_cells, kDefaultScreenColor);
    }

    // All validation passed; commit atomically without clearing entity layers.
    if (_mapSizes.size() != _maps.size()) {
        _mapSizes.resize(_maps.size(), _mapSize);
    }
    if (_colorMaps.size() != _maps.size()) {
        const size_t old_size = _colorMaps.size();
        _colorMaps.resize(_maps.size());
        for (size_t i = old_size; i < _maps.size(); ++i) {
            const QSize existing_size = _mapSizes[i];
            const size_t cells = static_cast<size_t>(std::max(1, existing_size.width()))
                * static_cast<size_t>(std::max(1, existing_size.height()));
            _colorMaps[i].assign(cells, TILE_COLORS_DEFAULT);
        }
    }

    _maps[active] = std::move(map_cells);
    _colorMaps[active] = std::move(color_cells);
    _mapSizes[active] = map_size;
    _mapSize = map_size;

    if (_screenColorMaps.size() != _maps.size()) {
        _screenColorMaps.resize(_maps.size());
    }
    if (bitmap_mode) {
        _screenColorMaps[active] = std::move(screen_color_cells);
    } else {
        _screenColorMaps[active].clear();
    }

    if (active < _mapEntityLayers.size()) {
        _mapEntityLayers[active].clampToMapSize(map_size);
    }
    return true;
}

void State::setCharsetBytes(const uint8_t* data, size_t byte_count) noexcept
{
    std::fill(_charset.begin(), _charset.end(), uint8_t { 0U });
    if (data != nullptr && byte_count > 0U) {
        const size_t bytes_to_copy = std::min(byte_count, _charset.size());
        std::copy_n(data, bytes_to_copy, _charset.data());
    }
}

void State::setTileColorsDirect(const uint8_t* data, size_t count) noexcept
{
    std::fill(_tileColors.begin(), _tileColors.end(), TILE_COLORS_DEFAULT);
    if (data == nullptr || count == 0U) {
        return;
    }
    const size_t entries_to_copy = std::min(count, _tileColors.size());
    for (size_t i = 0U; i < entries_to_copy; ++i) {
        _tileColors[i] = static_cast<uint8_t>(data[i] & 0x0FU);
    }
}

void State::setTileColorDirect(int tile_index, uint8_t color) noexcept
{
    if (tile_index >= 0 && static_cast<size_t>(tile_index) < _tileColors.size()) {
        _tileColors[static_cast<size_t>(tile_index)] = static_cast<uint8_t>(color & 0x0FU);
    }
}

void State::setTileScreenColorsDirect(const uint8_t* data, size_t count) noexcept
{
    std::fill(_tileScreenColors.begin(), _tileScreenColors.end(), kDefaultScreenColor);
    if (data == nullptr || count == 0U) {
        return;
    }
    const size_t entries_to_copy = std::min(count, _tileScreenColors.size());
    std::copy_n(data, entries_to_copy, _tileScreenColors.data());
}

void State::setTileScreenColorDirect(int tile_index, uint8_t screen_color) noexcept
{
    if (tile_index >= 0 && static_cast<size_t>(tile_index) < _tileScreenColors.size()) {
        _tileScreenColors[static_cast<size_t>(tile_index)] = screen_color;
    }
}

void State::setCharColorsDirect(const uint8_t* data, size_t count)
{
    const size_t target_size = static_cast<size_t>(activeCharCount());
    _charColors.assign(target_size, TILE_COLORS_DEFAULT);
    if (data == nullptr || count == 0U) {
        return;
    }
    const size_t entries_to_copy = std::min(count, _charColors.size());
    for (size_t i = 0U; i < entries_to_copy; ++i) {
        _charColors[i] = static_cast<uint8_t>(data[i] & 0x0FU);
    }
}

void State::setCharColorDirect(int char_index, uint8_t color)
{
    const int char_limit = activeCharCount();
    if (char_index < 0 || char_index >= char_limit) {
        return;
    }
    if (static_cast<int>(_charColors.size()) < char_limit) {
        _charColors.resize(static_cast<size_t>(char_limit), TILE_COLORS_DEFAULT);
    }
    _charColors[static_cast<size_t>(char_index)] = static_cast<uint8_t>(color & 0x0FU);
}

void State::setCharScreenColorsDirect(const uint8_t* data, size_t count)
{
    const size_t target_size = static_cast<size_t>(activeCharCount());
    if (data == nullptr || count == 0U) {
        if (isBitmapMode()) {
            _charScreenColors.assign(target_size, kDefaultScreenColor);
        } else {
            _charScreenColors.clear();
        }
        return;
    }
    _charScreenColors.assign(target_size, kDefaultScreenColor);
    const size_t entries_to_copy = std::min(count, _charScreenColors.size());
    std::copy_n(data, entries_to_copy, _charScreenColors.data());
}

void State::setCharScreenColorDirect(int char_index, uint8_t screen_color)
{
    const int char_limit = activeCharCount();
    if (char_index < 0 || char_index >= char_limit) {
        return;
    }
    if (static_cast<int>(_charScreenColors.size()) < char_limit) {
        _charScreenColors.resize(static_cast<size_t>(char_limit), kDefaultScreenColor);
    }
    _charScreenColors[static_cast<size_t>(char_index)] = screen_color;
}

void State::setCharMaterialsDirect(const uint8_t* data, size_t count)
{
    _charMaterials.clear();
    if (data == nullptr || count == 0U) {
        return;
    }
    const size_t char_limit = static_cast<size_t>(activeCharCount());
    const size_t entries_to_copy = std::min(count, char_limit);
    bool any_non_zero = false;
    for (size_t i = 0U; i < entries_to_copy; ++i) {
        if ((data[i] & kMaxCharMaterial) != 0U) {
            any_non_zero = true;
            break;
        }
    }
    if (!any_non_zero) {
        return;
    }
    _charMaterials.assign(char_limit, uint8_t { 0U });
    for (size_t i = 0U; i < entries_to_copy; ++i) {
        _charMaterials[i] = static_cast<uint8_t>(data[i] & kMaxCharMaterial);
    }
}

void State::setCharMaterialDirect(int char_index, uint8_t material)
{
    const int char_limit = activeCharCount();
    if (char_index < 0 || char_index >= char_limit) {
        return;
    }
    const uint8_t masked = static_cast<uint8_t>(material & kMaxCharMaterial);
    if (masked == 0U && _charMaterials.empty()) {
        return;
    }
    if (static_cast<int>(_charMaterials.size()) < char_limit) {
        _charMaterials.resize(static_cast<size_t>(char_limit), uint8_t { 0U });
    }
    _charMaterials[static_cast<size_t>(char_index)] = masked;
    if (masked == 0U && !hasNonDefaultCharMaterials()) {
        _charMaterials.clear();
    }
}

void State::setTileTagsDirect(const uint8_t* data, size_t count)
{
    _tileTags.clear();
    if (data == nullptr || count == 0U) {
        return;
    }
    const size_t tile_limit = static_cast<size_t>(maxTiles());
    const size_t entries_to_copy = std::min(count, tile_limit);
    bool any_non_zero = false;
    for (size_t i = 0U; i < entries_to_copy; ++i) {
        if (data[i] != 0U) {
            any_non_zero = true;
            break;
        }
    }
    if (!any_non_zero) {
        return;
    }
    _tileTags.assign(tile_limit, uint8_t { 0U });
    std::copy_n(data, entries_to_copy, _tileTags.data());
}

void State::setTileTagDirect(int tile_index, uint8_t tag)
{
    const int tile_limit = maxTiles();
    if (tile_index < 0 || tile_index >= tile_limit) {
        return;
    }
    if (tag == 0U && _tileTags.empty()) {
        return;
    }
    if (static_cast<int>(_tileTags.size()) < tile_limit) {
        _tileTags.resize(static_cast<size_t>(tile_limit), uint8_t { 0U });
    }
    _tileTags[static_cast<size_t>(tile_index)] = tag;
    if (tag == 0U && !hasNonDefaultTileTags()) {
        _tileTags.clear();
    }
}

void State::setTileNamesDirect(const std::vector<QString>& names)
{
    _tileNames.clear();
    if (names.empty()) {
        return;
    }
    const size_t tile_limit = static_cast<size_t>(maxTiles());
    const size_t entries_to_copy = std::min(names.size(), tile_limit);
    std::vector<QString> sanitized(tile_limit);
    bool any_non_empty = false;
    for (size_t i = 0U; i < entries_to_copy; ++i) {
        sanitized[i] = sanitizeTileName(names[i]);
        if (!sanitized[i].isEmpty()) {
            any_non_empty = true;
        }
    }
    if (any_non_empty) {
        _tileNames = std::move(sanitized);
    }
}

void State::setTileNameDirect(int tile_index, const QString& name)
{
    const int tile_limit = maxTiles();
    if (tile_index < 0 || tile_index >= tile_limit) {
        return;
    }
    const QString sanitized = sanitizeTileName(name);
    if (sanitized.isEmpty() && _tileNames.empty()) {
        return;
    }
    if (static_cast<int>(_tileNames.size()) < tile_limit) {
        _tileNames.resize(static_cast<size_t>(tile_limit));
    }
    _tileNames[static_cast<size_t>(tile_index)] = sanitized;
    if (sanitized.isEmpty() && !hasNonDefaultTileNames()) {
        _tileNames.clear();
    }
}

void State::setPenColorDirect(int pen, uint8_t color) noexcept
{
    if (pen >= 0 && pen < PEN_MAX) {
        _penColors[static_cast<size_t>(pen)] = static_cast<uint8_t>(color & 0x0FU);
    }
}

bool State::setTilePropertiesDirect(const TileProperties& properties)
{
    if (!IsValidTileProperties(properties, _characterMode)) {
        return false;
    }

    const size_t min_tiles = static_cast<size_t>(maxAllowedTiles());
    if (_tileColors.size() < min_tiles) {
        _tileColors.resize(min_tiles, TILE_COLORS_DEFAULT);
    }
    if (_tileScreenColors.size() < min_tiles) {
        _tileScreenColors.resize(min_tiles, kDefaultScreenColor);
    }

    const bool tile_size_changed = (_tileProperties.size != properties.size);
    std::vector<uint16_t> new_table = vchar64::materializeArbitraryTileTable(*this, properties);
    _tileProperties = properties;
    _tileTable = std::move(new_table);
    ++_tileTableRevision;

    if (tile_size_changed) {
        static_cast<void>(_pruneIncompatibleRoomBankOverrides(-1));
    }

    const int limit = maxTiles();
    if (_tileTags.size() > static_cast<size_t>(limit)) {
        _tileTags.resize(static_cast<size_t>(limit));
        if (!hasNonDefaultTileTags()) {
            _tileTags.clear();
        }
    }
    if (_tileNames.size() > static_cast<size_t>(limit)) {
        _tileNames.resize(static_cast<size_t>(limit));
        if (!hasNonDefaultTileNames()) {
            _tileNames.clear();
        }
    }
    _fontKerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
    _clampBankScopedTileMetadata();
    if (_tileIndex >= limit) {
        _tileIndex = limit - 1;
        if (!isArbitraryTileLayout()) {
            _charIndex = std::clamp(getCharIndexFromTileIndex(_tileIndex), 0, activeCharCount() - 1);
        }
    }
    return true;
}

bool State::setTileTableDirect(const TileProperties& properties, std::vector<uint16_t> tile_table)
{
    if (!IsValidTileProperties(properties, _characterMode)) {
        return false;
    }

    if (properties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        const size_t expected_entries = static_cast<size_t>(properties.tileCount)
            * static_cast<size_t>(properties.size.width())
            * static_cast<size_t>(properties.size.height());
        if (tile_table.size() != expected_entries) {
            return false;
        }
        const int char_limit = activeCharCount();
        for (const uint16_t entry : tile_table) {
            if (static_cast<int>(entry) >= char_limit) {
                return false;
            }
        }
    } else {
        tile_table.clear();
    }

    const size_t min_tile_capacity = static_cast<size_t>(maxAllowedTiles());
    if (_tileColors.size() < min_tile_capacity) {
        _tileColors.resize(min_tile_capacity, TILE_COLORS_DEFAULT);
    }
    if (_tileScreenColors.size() < min_tile_capacity) {
        _tileScreenColors.resize(min_tile_capacity, kDefaultScreenColor);
    }

    const bool tile_size_changed = (_tileProperties.size != properties.size);
    _tileProperties = properties;
    _tileTable = std::move(tile_table);
    ++_tileTableRevision;

    if (tile_size_changed) {
        static_cast<void>(_pruneIncompatibleRoomBankOverrides(-1));
    }

    const int limit = maxTiles();
    if (_tileTags.size() > static_cast<size_t>(limit)) {
        _tileTags.resize(static_cast<size_t>(limit));
        if (!hasNonDefaultTileTags()) {
            _tileTags.clear();
        }
    }
    if (_tileNames.size() > static_cast<size_t>(limit)) {
        _tileNames.resize(static_cast<size_t>(limit));
        if (!hasNonDefaultTileNames()) {
            _tileNames.clear();
        }
    }
    _fontKerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
    _clampBankScopedTileMetadata();
    if (_tileIndex >= limit) {
        _tileIndex = limit - 1;
        if (!isArbitraryTileLayout()) {
            _charIndex = std::clamp(getCharIndexFromTileIndex(_tileIndex), 0, activeCharCount() - 1);
        }
    }
    _charIndex = std::clamp(_charIndex, 0, activeCharCount() - 1);
    return true;
}

void State::setFontKerningDirect(const vchar64::FontKerningTable& kerning)
{
    _fontKerning = kerning;
    _fontKerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
}

void State::setTileCharIndex(int tile_index, int sub_x, int sub_y, int char_index, bool mergeable)
{
    if (!isArbitraryTileLayout()
        || !isValidTileIndex(tile_index)
        || sub_x < 0 || sub_x >= _tileProperties.size.width()
        || sub_y < 0 || sub_y >= _tileProperties.size.height()
        || char_index < 0 || char_index >= activeCharCount()) {
        return;
    }
    if (getTileCharIndex(tile_index, sub_x, sub_y) == char_index) {
        return;
    }
    _undoStack->push(new SetTileCharCommand(
        this,
        tile_index,
        sub_x,
        sub_y,
        static_cast<uint16_t>(char_index),
        mergeable));
}

void State::tileAdd()
{
    if (!isArbitraryTileLayout() || maxTiles() >= maxAllowedTiles()) {
        return;
    }
    _undoStack->push(new AddTileCommand(this));
}

void State::tileDuplicate(int tile_index)
{
    if (!isArbitraryTileLayout()
        || !isValidTileIndex(tile_index)
        || maxTiles() >= maxAllowedTiles()) {
        return;
    }
    _undoStack->push(new AddTileCommand(this, tile_index));
}

void State::tileDelete(int tile_index)
{
    if (!isArbitraryTileLayout()
        || !isValidTileIndex(tile_index)
        || maxTiles() <= 1) {
        return;
    }
    _undoStack->push(new DeleteTileCommand(this, tile_index));
}

int State::tileDetachSharedChars(int tile_index)
{
    if (!isArbitraryTileLayout() || !isValidTileIndex(tile_index)) {
        return 0;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const int total_tiles = maxTiles();
    const int char_count = activeCharCount();
    const int slot_limit = isExtendedColorMode() ? ECM_CHAR_COUNT : char_count;

    std::vector<int> total_usage(static_cast<size_t>(char_count), 0);
    std::vector<int> this_tile_usage(static_cast<size_t>(char_count), 0);
    for (int candidate_tile_index = 0; candidate_tile_index < total_tiles; ++candidate_tile_index) {
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                const int sub_char = getTileCharIndex(candidate_tile_index, sub_x, sub_y);
                if (sub_char < 0 || sub_char >= char_count) {
                    continue;
                }
                const size_t effective_char = static_cast<size_t>(effectiveCharIndex(sub_char));
                ++total_usage[effective_char];
                if (candidate_tile_index == tile_index) {
                    ++this_tile_usage[effective_char];
                }
            }
        }
    }

    std::vector<uint16_t> new_row(static_cast<size_t>(tile_width * tile_height), uint16_t { 0U });
    std::vector<DetachSharedTileCharsCommand::SlotPatch> slot_patches;
    std::bitset<kMaxBitmapChars> kept_in_tile;
    int next_free_slot = 0;
    int detached_count = 0;

    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
            const size_t cell_pos = static_cast<size_t>(sub_y * tile_width + sub_x);
            const int orig_char = getTileCharIndex(tile_index, sub_x, sub_y);
            const uint16_t orig_word = (orig_char >= 0) ? static_cast<uint16_t>(orig_char) : uint16_t { 0U };
            new_row[cell_pos] = orig_word;

            if (orig_char < 0 || orig_char >= char_count) {
                continue;
            }
            const size_t effective_char = static_cast<size_t>(effectiveCharIndex(orig_char));
            const int external_usage = total_usage[effective_char] - this_tile_usage[effective_char];
            // Detach glyphs shared with other tiles or already kept by an earlier cell in this tile.
            const bool needs_detach = (external_usage > 0) || kept_in_tile.test(effective_char);
            if (!needs_detach) {
                kept_in_tile.set(effective_char);
                continue;
            }

            while (next_free_slot < slot_limit && total_usage[static_cast<size_t>(next_free_slot)] > 0) {
                ++next_free_slot;
            }
            if (next_free_slot >= slot_limit) {
                continue;
            }

            const uint16_t free_physical_char = static_cast<uint16_t>(next_free_slot);
            total_usage[static_cast<size_t>(free_physical_char)] = 1;
            ++next_free_slot;

            // Preserve the upper 2 ECM background-bank bits (0xC0) when assigning a new physical slot.
            const uint16_t detached_char = isExtendedColorMode()
                ? static_cast<uint16_t>((orig_word & 0xC0U) | (free_physical_char & 0x3FU))
                : free_physical_char;
            new_row[cell_pos] = detached_char;

            DetachSharedTileCharsCommand::SlotPatch patch { };
            patch.physicalChar = free_physical_char;
            patch.logicalChar = detached_char;
            const size_t dst_base = static_cast<size_t>(free_physical_char) * 8U;
            const size_t src_base = effective_char * 8U;
            std::copy_n(_charset.data() + dst_base, 8U, patch.before.data());
            std::copy_n(_charset.data() + src_base, 8U, patch.after.data());
            patch.beforeColor = (static_cast<size_t>(detached_char) < _charColors.size())
                ? _charColors[static_cast<size_t>(detached_char)]
                : TILE_COLORS_DEFAULT;
            patch.afterColor = (static_cast<size_t>(orig_char) < _charColors.size())
                ? _charColors[static_cast<size_t>(orig_char)]
                : TILE_COLORS_DEFAULT;
            patch.beforeScreenColor = getScreenColorForChar(static_cast<int>(detached_char));
            patch.afterScreenColor = getScreenColorForChar(orig_char);
            patch.beforeMaterial = getCharMaterial(static_cast<int>(detached_char));
            patch.afterMaterial = getCharMaterial(orig_char);
            slot_patches.push_back(patch);
            ++detached_count;
        }
    }

    if (detached_count == 0) {
        return 0;
    }

    _undoStack->push(new DetachSharedTileCharsCommand(
        this,
        tile_index,
        std::move(new_row),
        std::move(slot_patches)));
    return detached_count;
}

vchar64::AssetOptimizationStats State::optimizeAssets(
    const vchar64::AssetOptimizationOptions& options,
    const QString& undo_text)
{
    return applyOptimizationPlan(vchar64::planAssetOptimization(*this, options), undo_text);
}

vchar64::AssetOptimizationStats State::applyOptimizationPlan(
    vchar64::AssetOptimizationPlan plan,
    const QString& undo_text)
{
    // Skip pushing onto the undo stack when the plan produces zero changes.
    if (!plan.stats.changed) {
        return plan.stats;
    }

    const QString command_text = undo_text.isEmpty()
        ? tr("Optimize Assets")
        : undo_text;
    _undoStack->push(new OptimizeAssetsCommand(this, std::move(plan.afterSnapshot), command_text));
    return plan.stats;
}

bool State::swapChars(int char_a, int char_b)
{
    const int char_count = activeCharCount();
    if (char_a < 0 || char_a >= char_count || char_b < 0 || char_b >= char_count) {
        return false;
    }
    const int limit = isExtendedColorMode() ? ECM_CHAR_COUNT : char_count;
    const int physical_char_a = effectiveCharIndex(char_a);
    const int physical_char_b = effectiveCharIndex(char_b);
    if (physical_char_a < 0 || physical_char_a >= limit
        || physical_char_b < 0 || physical_char_b >= limit
        || physical_char_a == physical_char_b) {
        return false;
    }
    _undoStack->push(new SwapCharsCommand(this, physical_char_a, physical_char_b));
    return true;
}

bool State::swapTiles(int tile_a, int tile_b)
{
    if (!isValidTileIndex(tile_a) || !isValidTileIndex(tile_b) || tile_a == tile_b) {
        return false;
    }
    if (!isArbitraryTileLayout()) {
        const bool valid_swap = isExtendedColorMode()
            ? BuildFormulaicEcmTileSwapPlan(*this, tile_a, tile_b, nullptr)
            : BuildFormulaicNonEcmTileSwapPairs(*this, tile_a, tile_b, nullptr);
        if (!valid_swap) {
            return false;
        }
    }
    _undoStack->push(new SwapTilesCommand(this, tile_a, tile_b));
    return true;
}

void State::charInsertAt(int char_index)
{
    const int char_count = activeCharCount();
    if (char_index < 0 || char_index >= char_count) {
        return;
    }
    const int limit = isExtendedColorMode() ? ECM_CHAR_COUNT : char_count;
    const int physical_char_index = effectiveCharIndex(char_index);
    if (physical_char_index < 0 || physical_char_index >= limit) {
        return;
    }
    _undoStack->push(new ModifyCharSlotCommand(this, physical_char_index, /*isInsert=*/true));
}

void State::charDeleteAt(int char_index)
{
    const int char_count = activeCharCount();
    if (char_index < 0 || char_index >= char_count) {
        return;
    }
    const int limit = isExtendedColorMode() ? ECM_CHAR_COUNT : char_count;
    const int physical_char_index = effectiveCharIndex(char_index);
    if (physical_char_index < 0 || physical_char_index >= limit) {
        return;
    }
    _undoStack->push(new ModifyCharSlotCommand(this, physical_char_index, /*isInsert=*/false));
}

void State::replaceCharset(const CharsetBuffer& new_charset)
{
    if (new_charset.size() != _charset.size() || new_charset == _charset) {
        return;
    }
    _undoStack->push(new ReplaceCharsetCommand(this, new_charset));
}

void State::replaceTileset(
    const TileProperties& new_tile_properties,
    const std::vector<uint16_t>& new_tile_table,
    const TileColorsBuffer* new_tile_colors,
    const CharColorsBuffer* new_char_colors,
    const ForegroundColorMode* new_foreground_color_mode)
{
    if (!IsValidTileProperties(new_tile_properties, _characterMode)) {
        return;
    }
    const size_t tile_area = static_cast<size_t>(new_tile_properties.size.width())
        * static_cast<size_t>(new_tile_properties.size.height());
    if (new_tile_properties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        const size_t expected_entries = static_cast<size_t>(new_tile_properties.tileCount) * tile_area;
        if (new_tile_table.size() != expected_entries) {
            return;
        }
        const int char_limit = activeCharCount();
        for (const uint16_t entry : new_tile_table) {
            if (static_cast<int>(entry) >= char_limit) {
                return;
            }
        }
    }

    TilesetSnapshot after = _captureTilesetSnapshot();
    after.tileProperties = new_tile_properties;
    after.tileTable = (new_tile_properties.layoutMode == TILE_LAYOUT_ARBITRARY)
        ? new_tile_table
        : std::vector<uint16_t> { };

    const int new_max_tiles = (new_tile_properties.layoutMode == TILE_LAYOUT_ARBITRARY)
        ? std::clamp(new_tile_properties.tileCount, 1, maxAllowedTiles(_characterMode))
        : formulaMaxTiles(new_tile_properties, activeCharCount());
    const size_t target_tile_color_count = std::max(
        static_cast<size_t>(maxAllowedTiles(_characterMode)),
        static_cast<size_t>(new_max_tiles));

    if (new_tile_colors != nullptr) {
        after.tileColors.assign(target_tile_color_count, TILE_COLORS_DEFAULT);
        const size_t copy_count = std::min(new_tile_colors->size(), after.tileColors.size());
        for (size_t i = 0U; i < copy_count; ++i) {
            after.tileColors[i] = static_cast<uint8_t>((*new_tile_colors)[i] & 0x0FU);
        }
    } else if (after.tileColors.size() < target_tile_color_count) {
        after.tileColors.resize(target_tile_color_count, TILE_COLORS_DEFAULT);
    }
    if (after.tileScreenColors.size() < target_tile_color_count) {
        after.tileScreenColors.resize(target_tile_color_count, kDefaultScreenColor);
    }

    if (new_char_colors != nullptr) {
        const size_t char_limit = static_cast<size_t>(activeCharCount());
        after.charColors.assign(char_limit, TILE_COLORS_DEFAULT);
        const size_t copy_count = std::min(new_char_colors->size(), after.charColors.size());
        for (size_t i = 0U; i < copy_count; ++i) {
            after.charColors[i] = static_cast<uint8_t>((*new_char_colors)[i] & 0x0FU);
        }
    }

    if (new_foreground_color_mode != nullptr) {
        after.foregroundColorMode = *new_foreground_color_mode;
    }

    std::vector<std::optional<uint16_t>> fallback_clamp_limits;
    const int total_banks = bankCount();
    const bool compatibility_fields_changed = (_tileProperties.size != after.tileProperties.size)
        || (_foregroundColorMode != after.foregroundColorMode);
    if (compatibility_fields_changed && total_banks > 1) {
        fallback_clamp_limits.resize(after.maps.size());
        const auto next_fg_for_bank = [&](int bank_index) -> ForegroundColorMode {
            return (bank_index == _activeBankIndex) ? after.foregroundColorMode : foregroundColorModeForBank(bank_index);
        };
        const auto next_size_for_bank = [&](int bank_index) -> QSize {
            return (bank_index == _activeBankIndex) ? after.tileProperties.size : tilePropertiesForBank(bank_index).size;
        };
        const auto next_limit_for_bank = [&](int bank_index) -> int {
            return (bank_index == _activeBankIndex) ? new_max_tiles : maxTilesForBank(bank_index);
        };
        for (size_t map_slot = 0U; map_slot < after.roomBankOverrides.size() && map_slot < after.maps.size(); ++map_slot) {
            const int map_index = static_cast<int>(map_slot);
            const int map_bank = mapBankIndex(map_index);
            const CharacterMode map_mode = characterModeForBank(map_bank);
            const ForegroundColorMode map_fg = next_fg_for_bank(map_bank);
            const QSize map_tile_size = next_size_for_bank(map_bank);
            const uint16_t map_max_tile = static_cast<uint16_t>(std::max(0, next_limit_for_bank(map_bank) - 1));
            RoomBankMap& room_map = after.roomBankOverrides[map_slot];
            std::vector<int> pruned_rooms;
            for (auto it = room_map.begin(); it != room_map.end();) {
                const int room_bank = it->second;
                const bool compatible = (characterModeForBank(room_bank) == map_mode)
                    && (next_fg_for_bank(room_bank) == map_fg)
                    && (next_size_for_bank(room_bank) == map_tile_size);
                if (!compatible) {
                    pruned_rooms.push_back(it->first);
                    it = room_map.erase(it);
                } else {
                    ++it;
                }
            }
            const QSize map_size = getMapSize(map_index);
            const int map_width = std::max(1, map_size.width());
            for (const int room_id : pruned_rooms) {
                const QRect rect = ComputeRoomTileRect(map_size, _roomGrid.roomSize, room_id);
                if (!rect.isEmpty()) {
                    for (int y = rect.top(); y <= rect.bottom(); ++y) {
                        const size_t row_base = MapLinearIndex(rect.left(), y, map_width);
                        for (int x = 0; x < rect.width(); ++x) {
                            const size_t offset = row_base + static_cast<size_t>(x);
                            if (offset < after.maps[map_slot].size() && after.maps[map_slot][offset] > map_max_tile) {
                                after.maps[map_slot][offset] = map_max_tile;
                            }
                        }
                    }
                } else {
                    fallback_clamp_limits[map_slot] = map_max_tile;
                }
            }
        }
    }

    // Clamp existing map cells belonging to `_activeBankIndex` whose tile index
    // exceeds `new_max_tiles`, resolving effective room banks from the already
    // pruned `after.roomBankOverrides` so rooms reverted to their map's default
    // bank are not spuriously clamped against `_activeBankIndex`'s new count.
    VisitMapCellsForBank(
        *this,
        after.maps,
        _activeBankIndex,
        [new_max_tiles](uint16_t& cell) {
            if (static_cast<int>(cell) >= new_max_tiles) {
                cell = 0U;
            }
        },
        &after.roomBankOverrides);

    // Run any out-of-range fallback sweep after VisitMapCellsForBank so
    // active-bank cells keep the `>= new_max_tiles -> 0` rule while cells left
    // uncovered by a pruned out-of-range override are clamped to their map's
    // default bank limit.
    for (size_t map_slot = 0U; map_slot < fallback_clamp_limits.size() && map_slot < after.maps.size(); ++map_slot) {
        if (!fallback_clamp_limits[map_slot].has_value()) {
            continue;
        }
        const int map_index = static_cast<int>(map_slot);
        static_cast<void>(ClampUncoveredMapCells(
            after.maps[map_slot],
            getMapSize(map_index),
            _roomGrid.roomSize,
            *fallback_clamp_limits[map_slot],
            after.roomBankOverrides[map_slot]));
    }

    if (!after.tileTags.empty() && static_cast<int>(after.tileTags.size()) > new_max_tiles) {
        after.tileTags.resize(static_cast<size_t>(new_max_tiles));
        if (std::all_of(after.tileTags.cbegin(), after.tileTags.cend(), [](uint8_t tag) noexcept { return tag == 0U; })) {
            after.tileTags.clear();
        }
    }
    if (!after.tileNames.empty() && static_cast<int>(after.tileNames.size()) > new_max_tiles) {
        after.tileNames.resize(static_cast<size_t>(new_max_tiles));
        if (std::all_of(after.tileNames.cbegin(), after.tileNames.cend(), [](const QString& name) { return name.isEmpty(); })) {
            after.tileNames.clear();
        }
    }
    int after_max_tiles_across_banks = new_max_tiles;
    int after_max_tile_width_across_banks = std::max(1, after.tileProperties.size.width());
    for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
        if (bank_index == _activeBankIndex) {
            continue;
        }
        after_max_tiles_across_banks = std::max(after_max_tiles_across_banks, maxTilesForBank(bank_index));
        after_max_tile_width_across_banks = std::max(
            after_max_tile_width_across_banks,
            std::max(1, tilePropertiesForBank(bank_index).size.width()));
    }
    if (after.fontKerning.enabled) {
        after.fontKerning.normalize(after_max_tiles_across_banks, after_max_tile_width_across_banks * 8);
    }
    static_cast<void>(ClampTerrainSetsToMaxTiles(after.terrainSets, new_max_tiles, _activeBankIndex));
    static_cast<void>(ClampTileAnimations(after.animationSet, new_max_tiles, _activeBankIndex));
    after.tileIndex = std::clamp(after.tileIndex, 0, std::max(0, new_max_tiles - 1));

    const TilesetSnapshot before = _captureTilesetSnapshot();
    if (before.tileProperties == after.tileProperties
        && before.tileTable == after.tileTable
        && before.tileColors == after.tileColors
        && before.tileScreenColors == after.tileScreenColors
        && before.charColors == after.charColors
        && before.charScreenColors == after.charScreenColors
        && before.foregroundColorMode == after.foregroundColorMode
        && before.maps == after.maps
        && before.roomBankOverrides == after.roomBankOverrides
        && before.tileTags == after.tileTags
        && before.tileNames == after.tileNames
        && before.fontKerning == after.fontKerning
        && before.terrainSets == after.terrainSets
        && before.animationSet == after.animationSet) {
        return;
    }

    _undoStack->push(new ReplaceTilesetCommand(this, std::move(after)));
}

void State::replaceCharMaterials(const std::vector<uint8_t>& new_materials)
{
    const size_t char_limit = static_cast<size_t>(activeCharCount());
    std::vector<uint8_t> normalized;
    const size_t copy_count = std::min(new_materials.size(), char_limit);
    bool any_non_zero = false;
    for (size_t i = 0U; i < copy_count; ++i) {
        if ((new_materials[i] & kMaxCharMaterial) != 0U) {
            any_non_zero = true;
            break;
        }
    }
    if (any_non_zero) {
        normalized.assign(char_limit, uint8_t { 0U });
        for (size_t i = 0U; i < copy_count; ++i) {
            normalized[i] = static_cast<uint8_t>(new_materials[i] & kMaxCharMaterial);
        }
    }
    if (normalized == _charMaterials) {
        return;
    }
    _undoStack->push(new ReplaceCharMaterialsCommand(this, std::move(normalized)));
}

State::MapRegionPatch State::captureMapPatch(const QRect& bounds) const
{
    MapRegionPatch patch;
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = bounds.intersected(map_bounds);
    if (clipped.isEmpty()) {
        return patch;
    }

    patch.bounds = clipped;
    const size_t patch_width = static_cast<size_t>(clipped.width());
    const size_t patch_height = static_cast<size_t>(clipped.height());
    patch.cells.resize(patch_width * patch_height);
    patch.colorCells.resize(patch_width * patch_height);

    const MapBuffer& active_map = _currentMap();
    const ColorMapBuffer& active_color_map = _currentColorMap();
    const ScreenColorMapBuffer* const active_screen_map = screenColorMapAt(_mapIndex);
    if (active_screen_map != nullptr) {
        patch.screenColorCells.resize(patch_width * patch_height);
    }
    const size_t map_width = static_cast<size_t>(_mapSize.width());
    for (int row = 0; row < clipped.height(); ++row) {
        const size_t src_offset = static_cast<size_t>(clipped.top() + row) * map_width
            + static_cast<size_t>(clipped.left());
        const size_t dst_offset = static_cast<size_t>(row) * patch_width;
        std::copy_n(active_map.data() + src_offset, patch_width, patch.cells.data() + dst_offset);
        std::copy_n(active_color_map.data() + src_offset, patch_width, patch.colorCells.data() + dst_offset);
        if (active_screen_map != nullptr) {
            std::copy_n(
                active_screen_map->data() + src_offset,
                patch_width,
                patch.screenColorCells.data() + dst_offset);
        }
    }
    return patch;
}

void State::restoreMapPatch(const MapRegionPatch& patch)
{
    if (patch.bounds.isEmpty()) {
        return;
    }
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    if (!map_bounds.contains(patch.bounds)) {
        return;
    }
    const size_t patch_width = static_cast<size_t>(patch.bounds.width());
    const size_t patch_height = static_cast<size_t>(patch.bounds.height());
    const size_t expected_cells = patch_width * patch_height;
    if (patch.cells.size() != expected_cells) {
        return;
    }
    if (!patch.colorCells.empty() && patch.colorCells.size() != expected_cells) {
        return;
    }
    if (!patch.screenColorCells.empty() && patch.screenColorCells.size() != expected_cells) {
        return;
    }

    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = _mutableScreenColorMap(_mapIndex);
    const size_t map_width = static_cast<size_t>(_mapSize.width());
    for (int row = 0; row < patch.bounds.height(); ++row) {
        const size_t src_offset = static_cast<size_t>(row) * patch_width;
        const size_t dst_offset = static_cast<size_t>(patch.bounds.top() + row) * map_width
            + static_cast<size_t>(patch.bounds.left());
        std::copy_n(patch.cells.data() + src_offset, patch_width, active_map.data() + dst_offset);
        if (!patch.colorCells.empty()) {
            for (size_t col = 0U; col < patch_width; ++col) {
                active_color_map[dst_offset + col] = static_cast<uint8_t>(
                    patch.colorCells[src_offset + col] & 0x0FU);
            }
        }
        if (active_screen_map != nullptr && !patch.screenColorCells.empty()) {
            std::copy_n(
                patch.screenColorCells.data() + src_offset,
                patch_width,
                active_screen_map->data() + dst_offset);
        }
    }

    emit mapContentUpdated();
    emit contentsChanged();
}

State::SparseMapCell State::captureSparseMapCell(const QPoint& coord) const
{
    SparseMapCell cell;
    if (!isValidMapCoord(coord)) {
        return cell;
    }
    const size_t cell_index = MapLinearIndex(coord.x(), coord.y(), _mapSize.width());
    cell.linearIndex = static_cast<uint32_t>(cell_index);
    const MapBuffer& active_map = _currentMap();
    const ColorMapBuffer& active_color_map = _currentColorMap();
    if (cell_index < active_map.size()) {
        cell.tile = active_map[cell_index];
    }
    if (cell_index < active_color_map.size()) {
        cell.color = static_cast<uint8_t>(active_color_map[cell_index] & 0x0FU);
    }
    const ScreenColorMapBuffer* const active_screen_map = screenColorMapAt(_mapIndex);
    if (active_screen_map != nullptr && cell_index < active_screen_map->size()) {
        cell.screenColor = (*active_screen_map)[cell_index];
    }
    return cell;
}

void State::restoreSparseMapCells(const std::vector<SparseMapCell>& cells, bool restore_screen_colors)
{
    if (cells.empty()) {
        return;
    }
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = restore_screen_colors
        ? _mutableScreenColorMap(_mapIndex)
        : nullptr;

    for (const SparseMapCell& cell : cells) {
        const size_t cell_index = static_cast<size_t>(cell.linearIndex);
        if (cell_index >= active_map.size()) {
            continue;
        }
        active_map[cell_index] = cell.tile;
        if (cell_index < active_color_map.size()) {
            active_color_map[cell_index] = static_cast<uint8_t>(cell.color & 0x0FU);
        }
        if (active_screen_map != nullptr && cell_index < active_screen_map->size()) {
            (*active_screen_map)[cell_index] = cell.screenColor;
        }
    }

    emit mapContentUpdated();
    emit contentsChanged();
}

void State::restoreCharsetAndColors(
    const CharsetBuffer& charset_buffer,
    const TileColorsBuffer& tile_colors_buffer,
    const std::vector<uint16_t>* tile_table,
    const TileScreenColorsBuffer* tile_screen_colors,
    const CharColorsBuffer* char_colors,
    const CharScreenColorsBuffer* char_screen_colors,
    const std::vector<uint8_t>* char_materials)
{
    if (!charset_buffer.empty()) {
        _charset = charset_buffer;
    }
    const size_t colors_to_copy = std::min(_tileColors.size(), tile_colors_buffer.size());
    for (size_t i = 0U; i < colors_to_copy; ++i) {
        _tileColors[i] = static_cast<uint8_t>(tile_colors_buffer[i] & 0x0FU);
    }
    if (tile_screen_colors != nullptr && !tile_screen_colors->empty()) {
        const size_t screen_to_copy = std::min(_tileScreenColors.size(), tile_screen_colors->size());
        std::copy_n(tile_screen_colors->data(), screen_to_copy, _tileScreenColors.data());
    }
    bool char_colors_restored = false;
    if (char_colors != nullptr && !char_colors->empty()) {
        _charColors = *char_colors;
        for (uint8_t& color_entry : _charColors) {
            color_entry &= 0x0FU;
        }
        char_colors_restored = true;
    }
    if (char_screen_colors != nullptr) {
        _charScreenColors = *char_screen_colors;
        char_colors_restored = true;
    }
    bool char_materials_restored = false;
    if (char_materials != nullptr) {
        _charMaterials = *char_materials;
        for (uint8_t& material_entry : _charMaterials) {
            material_entry &= kMaxCharMaterial;
        }
        if (!hasNonDefaultCharMaterials()) {
            _charMaterials.clear();
        }
        char_materials_restored = true;
    }

    if (tile_table != nullptr && isArbitraryTileLayout() && tile_table->size() == _tileTable.size()) {
        _tileTable = *tile_table;
        ++_tileTableRevision;
        emit tileCompositionUpdated(-1);
    }

    emit charsetUpdated();
    if (char_colors_restored) {
        emit charColorUpdated(-1);
    }
    if (char_materials_restored) {
        emit charMaterialUpdated(-1);
    }
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    emit multicolorModeToggled(shouldBeDisplayedInMulticolor2(_tileIndex));
    emit contentsChanged();
}

void State::setCharIndex(int char_index)
{
    if (char_index < 0 || char_index >= activeCharCount() || _charIndex == char_index) {
        return;
    }
    _setCharIndex(char_index);
    // In Arbitrary mode a glyph can belong to many tiles, so keep _tileIndex steady for Compose stamping.
    if (!isArbitraryTileLayout()) {
        const int tile_index = getTileIndexFromCharIndex(char_index);
        _setTileIndex(tile_index);
    }
}

void State::setTileIndex(int tile_index)
{
    if (!isValidTileIndex(tile_index) || _tileIndex == tile_index) {
        return;
    }
    _setTileIndex(tile_index);
    const int char_index = getCharIndexFromTileIndex(tile_index);
    _setCharIndex(char_index);
}

void State::setMapIndex(int map_index)
{
    const int clamped_index = std::clamp(map_index, 0, getMapCount() - 1);
    if (_mapIndex == clamped_index) {
        return;
    }
    // Delegate to _setMapIndex() so _mapSize stays synchronized across
    // heterogeneous map tabs and listeners receive mapSizeUpdated() and
    // colorPropertiesUpdated() before repainting map content.
    _setMapIndex(clamped_index);
    emit mapContentUpdated();
}

State::CharGlyph State::getCharFromTile(int tile_index, int x, int y) const
{
    CharGlyph glyph { };
    const int char_index = getTileCharIndex(tile_index, x, y);
    if (char_index < 0 || char_index >= activeCharCount()) {
        return glyph;
    }

    const size_t base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
    for (size_t row = 0U; row < 8U; ++row) {
        glyph[row] = _charset[base + row];
    }
    return glyph;
}

void State::setCharForTile(int tile_index, int x, int y, const CharGlyph& glyph)
{
    const int char_index = getTileCharIndex(tile_index, x, y);
    if (char_index < 0 || char_index >= activeCharCount()) {
        return;
    }

    const size_t base = static_cast<size_t>(effectiveCharIndex(char_index)) * 8U;
    for (size_t row = 0U; row < 8U; ++row) {
        _charset[base + row] = glyph[row];
    }
}

void State::setupDefaultMap()
{
    MapBuffer& active_map = _currentMap();
    std::fill(active_map.begin(), active_map.end(), uint16_t { 0x20U });

    QRandomGenerator prng(static_cast<quint32>(QTime::currentTime().msec()));
    const size_t banner_index = static_cast<size_t>(prng.generate() % 2U);
    const size_t copy_length = std::min(kStartupBanners[banner_index].length, active_map.size());

    // Convert ASCII banner characters to C64 screen codes.
    for (size_t i = 0U; i < copy_length; ++i) {
        const uint8_t ascii_byte = static_cast<uint8_t>(kStartupBanners[banner_index].text[i]);
        active_map[i] = static_cast<uint16_t>(ascii_byte & static_cast<uint8_t>(~0x40U));
    }
}

State::MapBuffer& State::_currentMap() noexcept
{
    const size_t index = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
    return _maps[index];
}

const State::MapBuffer& State::_currentMap() const noexcept
{
    const size_t index = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
    return _maps[index];
}

State::ColorMapBuffer& State::_currentColorMap() noexcept
{
    const size_t index = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_colorMaps.size()) - 1));
    return _colorMaps[index];
}

const State::ColorMapBuffer& State::_currentColorMap() const noexcept
{
    const size_t index = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_colorMaps.size()) - 1));
    return _colorMaps[index];
}

State::ScreenColorMapBuffer* State::_mutableScreenColorMap(int map_index) noexcept
{
    if (map_index < 0 || map_index >= static_cast<int>(_screenColorMaps.size())) {
        return nullptr;
    }
    ScreenColorMapBuffer& plane = _screenColorMaps[static_cast<size_t>(map_index)];
    return plane.empty() ? nullptr : &plane;
}

void State::_ensureMapScreenColorPlane(int map_index, uint8_t fill_screen_color)
{
    if (map_index < 0 || map_index >= static_cast<int>(_maps.size())) {
        return;
    }
    if (_screenColorMaps.size() != _maps.size()) {
        _screenColorMaps.resize(_maps.size());
    }
    const size_t slot = static_cast<size_t>(map_index);
    if (isBitmapModeForMap(map_index)) {
        if (_screenColorMaps[slot].size() != _maps[slot].size()) {
            _screenColorMaps[slot].assign(_maps[slot].size(), fill_screen_color);
        }
    } else {
        _screenColorMaps[slot].clear();
    }
}

void State::_clampMapCellsForRoom(
    int map_index,
    int room_index,
    int bank_index,
    bool* out_map_cells_clamped,
    bool allow_fallback_sweep)
{
    if (map_index < 0 || map_index >= static_cast<int>(_maps.size()) || room_index < 0) {
        return;
    }
    const QSize map_size = getMapSize(map_index);
    const QRect rect = ComputeRoomTileRect(map_size, _roomGrid.roomSize, room_index);
    MapBuffer& map_buffer = _maps[static_cast<size_t>(map_index)];
    bool clamped = false;
    if (!rect.isEmpty()) {
        const int map_width = std::max(1, map_size.width());
        const uint16_t max_tile = static_cast<uint16_t>(std::max(0, maxTilesForBank(bank_index) - 1));
        for (int y = rect.top(); y <= rect.bottom(); ++y) {
            const size_t row_base = MapLinearIndex(rect.left(), y, map_width);
            for (int x = 0; x < rect.width(); ++x) {
                const size_t offset = row_base + static_cast<size_t>(x);
                if (offset < map_buffer.size() && map_buffer[offset] > max_tile) {
                    map_buffer[offset] = max_tile;
                    clamped = true;
                }
            }
        }
    } else if (allow_fallback_sweep) {
        const int default_bank = mapBankIndex(map_index);
        const uint16_t default_max_tile = static_cast<uint16_t>(std::max(0, maxTilesForBank(default_bank) - 1));
        clamped = ClampUncoveredMapCells(
            map_buffer,
            map_size,
            _roomGrid.roomSize,
            default_max_tile,
            roomBankOverridesForMap(map_index));
    }
    if (clamped && out_map_cells_clamped != nullptr) {
        *out_map_cells_clamped = true;
    }
}

bool State::_pruneIncompatibleRoomBankOverrides(int affected_map, bool* out_map_cells_clamped)
{
    const size_t first_map = (affected_map >= 0) ? static_cast<size_t>(affected_map) : 0U;
    const size_t end_map = (affected_map >= 0)
        ? std::min(static_cast<size_t>(affected_map) + 1U, _roomBankOverrides.size())
        : _roomBankOverrides.size();
    bool any_pruned = false;
    for (size_t map_slot = first_map; map_slot < end_map; ++map_slot) {
        const int map_index = static_cast<int>(map_slot);
        const int default_bank = mapBankIndex(map_index);
        RoomBankMap& room_map = _roomBankOverrides[map_slot];
        std::vector<int> pruned_rooms;
        for (auto it = room_map.begin(); it != room_map.end();) {
            if (!isRoomBankCompatible(map_index, it->second)) {
                pruned_rooms.push_back(it->first);
                it = room_map.erase(it);
                any_pruned = true;
            } else {
                ++it;
            }
        }
        bool swept_fallback = false;
        const QSize map_size = getMapSize(map_index);
        for (const int room_id : pruned_rooms) {
            const bool is_empty_rect = ComputeRoomTileRect(map_size, _roomGrid.roomSize, room_id).isEmpty();
            if (is_empty_rect) {
                if (swept_fallback) {
                    continue;
                }
                swept_fallback = true;
            }
            _clampMapCellsForRoom(map_index, room_id, default_bank, out_map_cells_clamped);
        }
    }
    return any_pruned;
}

void State::_setCharIndex(int char_index)
{
    if (_charIndex != char_index) {
        const int old_char_index = _charIndex;
        const uint8_t old_screen_color = getScreenColorForChar(old_char_index);
        _charIndex = char_index;
        if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF) {
            const int color_limit = static_cast<int>(_charColors.size());
            if (color_limit > 0
                && old_char_index >= 0 && old_char_index < color_limit
                && char_index >= 0 && char_index < color_limit
                && _charColors[static_cast<size_t>(char_index)]
                    != _charColors[static_cast<size_t>(old_char_index)]) {
                emit colorPropertiesUpdated(PEN_FOREGROUND);
            }
            if (isBitmapMode()) {
                const uint8_t new_screen_color = getScreenColorForChar(char_index);
                if ((new_screen_color & 0xF0U) != (old_screen_color & 0xF0U)) {
                    emit colorPropertiesUpdated(PEN_MULTICOLOR1);
                }
                if ((new_screen_color & 0x0FU) != (old_screen_color & 0x0FU)) {
                    emit colorPropertiesUpdated(PEN_MULTICOLOR2);
                }
            }
        }
        emit charIndexUpdated(_charIndex);
    }
}

void State::_setTileIndex(int tile_index)
{
    const int limit = maxTiles();
    if (_tileIndex == tile_index || tile_index < 0 || tile_index >= limit) {
        return;
    }
    const int color_limit = static_cast<int>(_tileColors.size());
    const int old_tile_index = (color_limit > 0) ? std::clamp(_tileIndex, 0, color_limit - 1) : 0;
    const uint8_t old_screen_color = getScreenColorForTile(_tileIndex);
    _tileIndex = tile_index;

    if (_foregroundColorMode == FOREGROUND_COLOR_PER_TILE) {
        if (color_limit > 0
            && tile_index < color_limit
            && _tileColors[static_cast<size_t>(tile_index)]
                != _tileColors[static_cast<size_t>(old_tile_index)]) {
            emit colorPropertiesUpdated(PEN_FOREGROUND);
        }
        if (isBitmapMode()) {
            const uint8_t new_screen_color = getScreenColorForTile(tile_index);
            if ((new_screen_color & 0xF0U) != (old_screen_color & 0xF0U)) {
                emit colorPropertiesUpdated(PEN_MULTICOLOR1);
            }
            if ((new_screen_color & 0x0FU) != (old_screen_color & 0x0FU)) {
                emit colorPropertiesUpdated(PEN_MULTICOLOR2);
            }
        }
    }

    emit tileIndexUpdated(tile_index);
}

void State::_setMapIndex(int map_index)
{
    const int clamped_index = std::clamp(map_index, 0, getMapCount() - 1);
    if (_mapIndex == clamped_index) {
        return;
    }
    const QSize prev_size = _mapSize;
    std::array<int, PEN_MAX> prev_colors { };
    for (int pen = 0; pen < PEN_MAX; ++pen) {
        prev_colors[static_cast<size_t>(pen)] = getGlobalColorForPen(pen);
    }

    _mapIndex = clamped_index;
    const bool had_active_room = (_activeRoomIndex != -1);
    _activeRoomIndex = -1;
    if (static_cast<size_t>(_mapIndex) < _mapSizes.size() && _mapSizes[static_cast<size_t>(_mapIndex)].isValid()) {
        _mapSize = _mapSizes[static_cast<size_t>(_mapIndex)];
    }

    _syncActiveBankToContext();
    emit mapIndexUpdated(_mapIndex);
    if (had_active_room) {
        emit activeRoomChanged(-1);
    }
    if (_mapSize != prev_size) {
        emit mapSizeUpdated();
    }
    for (int pen = 0; pen < PEN_MAX; ++pen) {
        if (getGlobalColorForPen(pen) != prev_colors[static_cast<size_t>(pen)]) {
            emit colorPropertiesUpdated(pen);
        }
    }
}

void State::_mapDelete(int map_index, int next_map_index)
{
    const int count = getMapCount();
    if (count <= 1 || map_index < 0 || map_index >= count) {
        return;
    }

    // Snapshot effective global pens before mutating _mapColorOverrides and
    // _mapIndex so palette listeners update when a map's color override changes.
    const QSize prev_size = _mapSize;
    std::array<int, PEN_MAX> prev_colors { };
    for (int pen = 0; pen < PEN_MAX; ++pen) {
        prev_colors[static_cast<size_t>(pen)] = getGlobalColorForPen(pen);
    }

    _maps.erase(_maps.begin() + static_cast<std::ptrdiff_t>(map_index));
    _colorMaps.erase(_colorMaps.begin() + static_cast<std::ptrdiff_t>(map_index));
    if (map_index < static_cast<int>(_screenColorMaps.size())) {
        _screenColorMaps.erase(_screenColorMaps.begin() + static_cast<std::ptrdiff_t>(map_index));
    }
    if (map_index < static_cast<int>(_mapNames.size())) {
        _mapNames.erase(_mapNames.begin() + static_cast<std::ptrdiff_t>(map_index));
    }
    if (map_index < static_cast<int>(_mapSizes.size())) {
        _mapSizes.erase(_mapSizes.begin() + static_cast<std::ptrdiff_t>(map_index));
    }
    if (map_index < static_cast<int>(_mapColorOverrides.size())) {
        _mapColorOverrides.erase(_mapColorOverrides.begin() + static_cast<std::ptrdiff_t>(map_index));
    }
    if (map_index < static_cast<int>(_roomColorOverrides.size())) {
        _roomColorOverrides.erase(_roomColorOverrides.begin() + static_cast<std::ptrdiff_t>(map_index));
    }
    if (map_index < static_cast<int>(_mapBankIndices.size())) {
        _mapBankIndices.erase(_mapBankIndices.begin() + static_cast<std::ptrdiff_t>(map_index));
    }
    if (map_index < static_cast<int>(_roomBankOverrides.size())) {
        _roomBankOverrides.erase(_roomBankOverrides.begin() + static_cast<std::ptrdiff_t>(map_index));
    }
    if (map_index < static_cast<int>(_mapEntityLayers.size())) {
        _mapEntityLayers.erase(_mapEntityLayers.begin() + static_cast<std::ptrdiff_t>(map_index));
    }
    const int new_count = getMapCount();
    const int target_index = (next_map_index >= 0) ? next_map_index : map_index;
    _mapIndex = std::clamp(target_index, 0, new_count - 1);
    const bool had_active_room = (_activeRoomIndex != -1);
    _activeRoomIndex = -1;
    if (static_cast<size_t>(_mapIndex) < _mapSizes.size() && _mapSizes[static_cast<size_t>(_mapIndex)].isValid()) {
        _mapSize = _mapSizes[static_cast<size_t>(_mapIndex)];
    }

    _syncActiveBankToContext();
    emit mapIndexUpdated(_mapIndex);
    if (had_active_room) {
        emit activeRoomChanged(-1);
    }
    if (_mapSize != prev_size) {
        emit mapSizeUpdated();
    }
    for (int pen = 0; pen < PEN_MAX; ++pen) {
        if (getGlobalColorForPen(pen) != prev_colors[static_cast<size_t>(pen)]) {
            emit colorPropertiesUpdated(pen);
        }
    }
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_mapMove(int from_index, int to_index)
{
    const int count = getMapCount();
    if (count <= 1 || from_index == to_index
        || from_index < 0 || from_index >= count
        || to_index < 0 || to_index >= count) {
        return;
    }

    MoveVectorElement(_maps, from_index, to_index);
    MoveVectorElement(_colorMaps, from_index, to_index);
    if (_screenColorMaps.size() != _maps.size()) {
        _screenColorMaps.resize(_maps.size());
    }
    MoveVectorElement(_screenColorMaps, from_index, to_index);
    if (_mapNames.size() != _maps.size()) {
        _mapNames.resize(_maps.size());
    }
    MoveVectorElement(_mapNames, from_index, to_index);
    if (_mapSizes.size() != _maps.size()) {
        _mapSizes.resize(_maps.size(), _mapSize);
    }
    MoveVectorElement(_mapSizes, from_index, to_index);
    if (_mapColorOverrides.size() != _maps.size()) {
        _mapColorOverrides.resize(_maps.size());
    }
    MoveVectorElement(_mapColorOverrides, from_index, to_index);
    if (_roomColorOverrides.size() != _maps.size()) {
        _roomColorOverrides.resize(_maps.size());
    }
    MoveVectorElement(_roomColorOverrides, from_index, to_index);
    if (_mapBankIndices.size() != _maps.size()) {
        _mapBankIndices.resize(_maps.size(), 0);
    }
    MoveVectorElement(_mapBankIndices, from_index, to_index);
    if (_roomBankOverrides.size() != _maps.size()) {
        _roomBankOverrides.resize(_maps.size());
    }
    MoveVectorElement(_roomBankOverrides, from_index, to_index);
    if (_mapEntityLayers.size() != _maps.size()) {
        _mapEntityLayers.resize(_maps.size());
    }
    MoveVectorElement(_mapEntityLayers, from_index, to_index);

    if (_mapIndex == from_index) {
        _mapIndex = to_index;
    } else if (from_index < _mapIndex && _mapIndex <= to_index) {
        --_mapIndex;
    } else if (to_index <= _mapIndex && _mapIndex < from_index) {
        ++_mapIndex;
    }
    _mapSize = _mapSizes[static_cast<size_t>(_mapIndex)];

    emit mapIndexUpdated(_mapIndex);
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_setMapName(int map_index, const QString& name)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    if (_mapNames.size() != _maps.size()) {
        _mapNames.resize(_maps.size());
    }
    const QString normalized = name.trimmed().left(kMaxMapNameLength);
    if (_mapNames[static_cast<size_t>(map_index)] == normalized) {
        return;
    }
    _mapNames[static_cast<size_t>(map_index)] = normalized;
    emit mapNamesUpdated();
    emit contentsChanged();
}

void State::_mapInsert(
    int map_index,
    const MapBuffer& map_cells,
    const ColorMapBuffer& color_cells,
    const ScreenColorMapBuffer& screen_color_cells,
    const QString& map_name,
    const QSize& map_size,
    const MapColorOverride* color_override,
    const vchar64::MapEntityLayer* entity_layer,
    const RoomColorMap* room_color_overrides,
    int map_bank_index,
    const RoomBankMap* room_bank_overrides)
{
    const QSize effective_size = (map_size == QSize()) ? _mapSize : map_size;
    if (!canAddMap(effective_size)) {
        return;
    }
    const int count = getMapCount();
    const size_t expected_cells = static_cast<size_t>(effective_size.width())
        * static_cast<size_t>(effective_size.height());
    if (map_cells.size() != expected_cells) {
        return;
    }
    if (!color_cells.empty() && color_cells.size() != expected_cells) {
        return;
    }
    if (!screen_color_cells.empty() && screen_color_cells.size() != expected_cells) {
        return;
    }

    // Snapshot effective global pens before switching to the inserted map so
    // palette listeners refresh if the active MapColorOverride changes.
    const QSize prev_size = _mapSize;
    std::array<int, PEN_MAX> prev_colors { };
    for (int pen = 0; pen < PEN_MAX; ++pen) {
        prev_colors[static_cast<size_t>(pen)] = getGlobalColorForPen(pen);
    }

    ColorMapBuffer inserted_colors;
    if (color_cells.empty()) {
        inserted_colors.assign(expected_cells, TILE_COLORS_DEFAULT);
    } else {
        inserted_colors = color_cells;
        for (uint8_t& color_entry : inserted_colors) {
            color_entry &= 0x0FU;
        }
    }

    MapColorOverride normalized_override { };
    if (color_override != nullptr) {
        normalized_override = *color_override;
        for (uint8_t& pen_color : normalized_override.penColors) {
            pen_color &= 0x0FU;
        }
    }
    vchar64::MapEntityLayer clamped_entities { };
    if (entity_layer != nullptr) {
        clamped_entities = *entity_layer;
        clamped_entities.clampToMapSize(effective_size);
    }
    const QString normalized_name = map_name.trimmed().left(kMaxMapNameLength);

    const int clamped_index = std::clamp(map_index, 0, count);
    _maps.insert(_maps.begin() + static_cast<std::ptrdiff_t>(clamped_index), map_cells);
    _colorMaps.insert(_colorMaps.begin() + static_cast<std::ptrdiff_t>(clamped_index), std::move(inserted_colors));
    if (_mapNames.size() != static_cast<size_t>(count)) {
        _mapNames.resize(static_cast<size_t>(count));
    }
    _mapNames.insert(
        _mapNames.begin() + static_cast<std::ptrdiff_t>(clamped_index),
        normalized_name);
    if (_mapSizes.size() != static_cast<size_t>(count)) {
        _mapSizes.resize(static_cast<size_t>(count), _mapSize);
    }
    _mapSizes.insert(
        _mapSizes.begin() + static_cast<std::ptrdiff_t>(clamped_index),
        effective_size);
    if (_mapColorOverrides.size() != static_cast<size_t>(count)) {
        _mapColorOverrides.resize(static_cast<size_t>(count));
    }
    _mapColorOverrides.insert(
        _mapColorOverrides.begin() + static_cast<std::ptrdiff_t>(clamped_index),
        normalized_override);
    RoomColorMap normalized_room_overrides;
    if (room_color_overrides != nullptr) {
        for (const auto& [room_id, entry] : *room_color_overrides) {
            if (room_id >= 0 && entry.enabled) {
                RoomColorOverride clean = entry;
                for (uint8_t& pen_color : clean.penColors) {
                    pen_color &= 0x0FU;
                }
                normalized_room_overrides[room_id] = clean;
            }
        }
    }
    if (_roomColorOverrides.size() != static_cast<size_t>(count)) {
        _roomColorOverrides.resize(static_cast<size_t>(count));
    }
    _roomColorOverrides.insert(
        _roomColorOverrides.begin() + static_cast<std::ptrdiff_t>(clamped_index),
        std::move(normalized_room_overrides));
    if (_mapBankIndices.size() != static_cast<size_t>(count)) {
        _mapBankIndices.resize(static_cast<size_t>(count), 0);
    }
    const int clamped_bank = std::clamp(map_bank_index, 0, bankCount() - 1);
    _mapBankIndices.insert(
        _mapBankIndices.begin() + static_cast<std::ptrdiff_t>(clamped_index),
        clamped_bank);
    RoomBankMap normalized_room_banks;
    if (room_bank_overrides != nullptr) {
        for (const auto& [room_id, bank_id] : *room_bank_overrides) {
            if (room_id >= 0) {
                const int clamped_room_bank = std::clamp(bank_id, 0, bankCount() - 1);
                if (isRoomBankCompatible(clamped_index, clamped_room_bank)) {
                    normalized_room_banks[room_id] = clamped_room_bank;
                }
            }
        }
    }
    if (_roomBankOverrides.size() != static_cast<size_t>(count)) {
        _roomBankOverrides.resize(static_cast<size_t>(count));
    }
    _roomBankOverrides.insert(
        _roomBankOverrides.begin() + static_cast<std::ptrdiff_t>(clamped_index),
        std::move(normalized_room_banks));
    if (_mapEntityLayers.size() != static_cast<size_t>(count)) {
        _mapEntityLayers.resize(static_cast<size_t>(count));
    }
    _mapEntityLayers.insert(
        _mapEntityLayers.begin() + static_cast<std::ptrdiff_t>(clamped_index),
        std::move(clamped_entities));
    if (_screenColorMaps.size() != static_cast<size_t>(count)) {
        _screenColorMaps.resize(static_cast<size_t>(count));
    }
    ScreenColorMapBuffer inserted_screen_colors;
    if (isBitmapModeForBank(clamped_bank)) {
        inserted_screen_colors = (screen_color_cells.size() == expected_cells)
            ? screen_color_cells
            : ScreenColorMapBuffer(expected_cells, kDefaultScreenColor);
    }
    _screenColorMaps.insert(
        _screenColorMaps.begin() + static_cast<std::ptrdiff_t>(clamped_index),
        std::move(inserted_screen_colors));
    _mapIndex = clamped_index;
    const bool had_active_room = (_activeRoomIndex != -1);
    _activeRoomIndex = -1;
    _mapSize = effective_size;

    _syncActiveBankToContext();
    emit mapIndexUpdated(_mapIndex);
    if (had_active_room) {
        emit activeRoomChanged(-1);
    }
    if (_mapSize != prev_size) {
        emit mapSizeUpdated();
    }
    if (!normalized_name.isEmpty()) {
        emit mapNamesUpdated();
    }
    for (int pen = 0; pen < PEN_MAX; ++pen) {
        if (getGlobalColorForPen(pen) != prev_colors[static_cast<size_t>(pen)]) {
            emit colorPropertiesUpdated(pen);
        }
    }
    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_setTileTableRow(int tile_index, const std::vector<uint16_t>& chars)
{
    if (!isArbitraryTileLayout() || !isValidTileIndex(tile_index)) {
        return;
    }
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
    if (chars.size() != tile_area) {
        return;
    }
    const size_t row_offset = TileTableOffset(tile_index, 0, 0, tile_width, tile_height);
    if (row_offset + tile_area > _tileTable.size()) {
        return;
    }
    std::copy_n(chars.data(), tile_area, _tileTable.data() + row_offset);
    ++_tileTableRevision;
    emit tileCompositionUpdated(tile_index);
    emit contentsChanged();
}

void State::_tileInsert(
    int insert_index,
    const std::vector<uint16_t>& tile_chars,
    uint8_t tile_color,
    const std::vector<MapBuffer>* restore_maps,
    int select_tile_index,
    uint8_t tile_screen_color,
    const vchar64::GlyphSpacingMetric* inserted_metric,
    const vchar64::FontKerningTable* restore_kerning,
    uint8_t tile_tag,
    const QString& tile_name,
    const std::vector<vchar64::TerrainSet>* restore_terrain_sets,
    const vchar64::AnimationSet* restore_animation_set)
{
    if (!isArbitraryTileLayout()) {
        return;
    }
    const int max_allowed = maxAllowedTiles();
    const int old_count = maxTiles();
    if (old_count >= max_allowed) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
    if (tile_chars.size() != tile_area) {
        return;
    }

    const int clamped_insert = std::clamp(insert_index, 0, old_count);
    const size_t elem_pos = static_cast<size_t>(clamped_insert) * tile_area;
    _tileTable.insert(
        _tileTable.begin() + static_cast<std::ptrdiff_t>(elem_pos),
        tile_chars.begin(),
        tile_chars.end());
    _tileProperties.tileCount = old_count + 1;
    ++_tileTableRevision;

    if (static_cast<int>(_tileColors.size()) < max_allowed) {
        _tileColors.resize(static_cast<size_t>(max_allowed), TILE_COLORS_DEFAULT);
    }
    for (int i = max_allowed - 1; i > clamped_insert; --i) {
        _tileColors[static_cast<size_t>(i)] = _tileColors[static_cast<size_t>(i - 1)];
    }
    _tileColors[static_cast<size_t>(clamped_insert)] = static_cast<uint8_t>(tile_color & 0x0FU);

    if (static_cast<int>(_tileScreenColors.size()) < max_allowed) {
        _tileScreenColors.resize(static_cast<size_t>(max_allowed), kDefaultScreenColor);
    }
    for (int i = max_allowed - 1; i > clamped_insert; --i) {
        _tileScreenColors[static_cast<size_t>(i)] = _tileScreenColors[static_cast<size_t>(i - 1)];
    }
    _tileScreenColors[static_cast<size_t>(clamped_insert)] = tile_screen_color;

    bool tile_tags_changed = false;
    if (!_tileTags.empty() || tile_tag != 0U) {
        if (static_cast<int>(_tileTags.size()) < old_count) {
            _tileTags.resize(static_cast<size_t>(old_count), uint8_t { 0U });
        }
        _tileTags.insert(_tileTags.begin() + static_cast<std::ptrdiff_t>(clamped_insert), tile_tag);
        if (static_cast<int>(_tileTags.size()) > maxTiles()) {
            _tileTags.resize(static_cast<size_t>(maxTiles()));
        }
        if (!hasNonDefaultTileTags()) {
            _tileTags.clear();
        }
        tile_tags_changed = true;
    }

    bool tile_names_changed = false;
    const QString sanitized_name = sanitizeTileName(tile_name);
    if (!_tileNames.empty() || !sanitized_name.isEmpty()) {
        if (static_cast<int>(_tileNames.size()) < old_count) {
            _tileNames.resize(static_cast<size_t>(old_count));
        }
        _tileNames.insert(_tileNames.begin() + static_cast<std::ptrdiff_t>(clamped_insert), sanitized_name);
        if (static_cast<int>(_tileNames.size()) > maxTiles()) {
            _tileNames.resize(static_cast<size_t>(maxTiles()));
        }
        if (!hasNonDefaultTileNames()) {
            _tileNames.clear();
        }
        tile_names_changed = true;
    }

    if (restore_maps != nullptr && restore_maps->size() == _maps.size()) {
        _maps = *restore_maps;
    } else if (clamped_insert < old_count) {
        VisitMapCellsForBank(*this, _maps, _activeBankIndex, [&](uint16_t& cell) {
            if (cell >= static_cast<uint16_t>(clamped_insert)
                && cell < static_cast<uint16_t>(max_allowed - 1)) {
                ++cell;
            }
        });
    }

    const int kerning_limit = maxTilesAcrossBanks();
    const int kerning_width_px = maxTileWidthAcrossBanks() * 8;
    bool kerning_changed = false;
    if (restore_kerning != nullptr) {
        vchar64::FontKerningTable restored = *restore_kerning;
        restored.normalize(kerning_limit, kerning_width_px);
        if (_fontKerning != restored) {
            _fontKerning = std::move(restored);
            kerning_changed = true;
        }
    } else if (_fontKerning.enabled) {
        const vchar64::GlyphSpacingMetric metric = (inserted_metric != nullptr)
            ? *inserted_metric
            : vchar64::GlyphSpacingMetric { 0, static_cast<uint16_t>(tile_width * 8), 0U };
        const int existing_glyph_count = static_cast<int>(_fontKerning.glyphs.size());
        if (bankCount() <= 1 || existing_glyph_count <= old_count) {
            _fontKerning.onTileInserted(clamped_insert, metric, kerning_limit);
        } else if (clamped_insert == old_count) {
            // Appending to a smaller bank leaves larger-bank kerning slots
            // (`>= old_count`) untouched at their original indices.
            _fontKerning.normalize(kerning_limit, kerning_width_px);
        } else {
            // Shift only active-bank slots `[clamped_insert..old_count - 1]` up
            // by 1 while keeping larger-bank slots `[old_count + 1..kerning_limit - 1]`
            // and their pairs at their original indices.
            std::vector<int> new_to_old(static_cast<size_t>(kerning_limit), -1);
            for (int i = 0; i < clamped_insert && i < kerning_limit; ++i) {
                new_to_old[static_cast<size_t>(i)] = i;
            }
            for (int i = clamped_insert; i < old_count && (i + 1) < kerning_limit; ++i) {
                new_to_old[static_cast<size_t>(i + 1)] = i;
            }
            for (int i = old_count + 1; i < kerning_limit; ++i) {
                new_to_old[static_cast<size_t>(i)] = i;
            }
            _fontKerning.remapTilesFromSurvivors(new_to_old, kerning_limit, kerning_width_px);
            if (clamped_insert < static_cast<int>(_fontKerning.glyphs.size())) {
                _fontKerning.glyphs[static_cast<size_t>(clamped_insert)] = metric;
                _fontKerning.normalize(kerning_limit, kerning_width_px);
            }
        }
        kerning_changed = true;
    }

    bool terrain_sets_changed = false;
    if (restore_terrain_sets != nullptr) {
        std::vector<vchar64::TerrainSet> restored = *restore_terrain_sets;
        for (vchar64::TerrainSet& terrain_set : restored) {
            terrain_set.clampTileIndices(maxTilesForBank(terrain_set.bankIndex));
        }
        if (_terrainSets != restored) {
            _terrainSets = std::move(restored);
            terrain_sets_changed = true;
        }
    } else if (!_terrainSets.empty() && clamped_insert < old_count) {
        std::vector<int> old_to_new(static_cast<size_t>(old_count), -1);
        for (int i = 0; i < clamped_insert; ++i) {
            old_to_new[static_cast<size_t>(i)] = i;
        }
        const int current_max = maxTiles();
        for (int i = clamped_insert; i < old_count; ++i) {
            old_to_new[static_cast<size_t>(i)] = (i + 1 < current_max) ? (i + 1) : -1;
        }
        const std::vector<vchar64::TerrainSet> before_terrain_sets = _terrainSets;
        for (vchar64::TerrainSet& terrain_set : _terrainSets) {
            if (terrain_set.bankIndex == _activeBankIndex) {
                terrain_set.remapTileIndices(old_to_new);
            }
        }
        terrain_sets_changed = (_terrainSets != before_terrain_sets);
    }

    bool animations_changed = false;
    if (restore_animation_set != nullptr) {
        if (_animationSet != *restore_animation_set) {
            _animationSet = *restore_animation_set;
            animations_changed = true;
        }
    } else if (!_animationSet.tileAnimations.empty() && clamped_insert < old_count) {
        for (vchar64::TileAnimation& animation : _animationSet.tileAnimations) {
            if (animation.bankIndex != _activeBankIndex) {
                continue;
            }
            if (animation.sourceTile >= static_cast<uint16_t>(clamped_insert)
                && animation.sourceTile < static_cast<uint16_t>(max_allowed - 1)) {
                ++animation.sourceTile;
                animations_changed = true;
            }
            for (vchar64::TileAnimationFrame& frame : animation.frames) {
                if (frame.tileIndex >= static_cast<uint16_t>(clamped_insert)
                    && frame.tileIndex < static_cast<uint16_t>(max_allowed - 1)) {
                    ++frame.tileIndex;
                    animations_changed = true;
                }
            }
        }
    }

    // Emit tilePropertiesUpdated() before updating _tileIndex so TilesetWidget refreshes _maxTiles prior to clamping its cursor.
    emit tilePropertiesUpdated();
    const int target_tile = (select_tile_index >= 0) ? select_tile_index : clamped_insert;
    _setTileIndex(std::clamp(target_tile, 0, maxTiles() - 1));

    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    if (tile_tags_changed) {
        emit tileTagUpdated(-1);
    }
    if (tile_names_changed) {
        emit tileNameUpdated(-1);
    }
    if (terrain_sets_changed) {
        emit terrainSetsUpdated();
    }
    if (animations_changed) {
        emit animationsUpdated();
    }
    emit contentsChanged();
}

void State::_tileRemove(
    int remove_index,
    int next_tile_index,
    const std::vector<MapBuffer>* restore_maps,
    const vchar64::FontKerningTable* restore_kerning,
    bool remap_maps,
    const std::vector<vchar64::TerrainSet>* restore_terrain_sets,
    const vchar64::AnimationSet* restore_animation_set)
{
    if (!isArbitraryTileLayout()) {
        return;
    }
    const int old_count = maxTiles();
    if (old_count <= 1 || remove_index < 0 || remove_index >= old_count) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
    const size_t elem_pos = static_cast<size_t>(remove_index) * tile_area;
    if (elem_pos + tile_area <= _tileTable.size()) {
        _tileTable.erase(
            _tileTable.begin() + static_cast<std::ptrdiff_t>(elem_pos),
            _tileTable.begin() + static_cast<std::ptrdiff_t>(elem_pos + tile_area));
    }
    _tileProperties.tileCount = old_count - 1;
    ++_tileTableRevision;

    const int color_limit = static_cast<int>(_tileColors.size());
    for (int i = remove_index; i < color_limit - 1; ++i) {
        _tileColors[static_cast<size_t>(i)] = _tileColors[static_cast<size_t>(i + 1)];
    }
    if (color_limit > 0) {
        _tileColors[static_cast<size_t>(color_limit - 1)] = TILE_COLORS_DEFAULT;
    }

    const int screen_limit = static_cast<int>(_tileScreenColors.size());
    for (int i = remove_index; i < screen_limit - 1; ++i) {
        _tileScreenColors[static_cast<size_t>(i)] = _tileScreenColors[static_cast<size_t>(i + 1)];
    }
    if (screen_limit > 0) {
        _tileScreenColors[static_cast<size_t>(screen_limit - 1)] = kDefaultScreenColor;
    }

    bool tile_tags_changed = false;
    if (remove_index < static_cast<int>(_tileTags.size())) {
        _tileTags.erase(_tileTags.begin() + static_cast<std::ptrdiff_t>(remove_index));
        if (!hasNonDefaultTileTags()) {
            _tileTags.clear();
        }
        tile_tags_changed = true;
    }

    bool tile_names_changed = false;
    if (remove_index < static_cast<int>(_tileNames.size())) {
        _tileNames.erase(_tileNames.begin() + static_cast<std::ptrdiff_t>(remove_index));
        if (!hasNonDefaultTileNames()) {
            _tileNames.clear();
        }
        tile_names_changed = true;
    }

    if (remap_maps) {
        const uint16_t deleted_cell = static_cast<uint16_t>(remove_index);
        VisitMapCellsForBank(*this, _maps, _activeBankIndex, [&](uint16_t& cell) {
            if (cell == deleted_cell) {
                cell = 0U;
            } else if (cell > deleted_cell) {
                --cell;
            }
        });
    } else if (restore_maps != nullptr && restore_maps->size() == _maps.size()) {
        _maps = *restore_maps;
    }

    const int kerning_limit = maxTilesAcrossBanks();
    const int kerning_width_px = maxTileWidthAcrossBanks() * 8;
    bool kerning_changed = false;
    if (restore_kerning != nullptr) {
        vchar64::FontKerningTable restored = *restore_kerning;
        restored.normalize(kerning_limit, kerning_width_px);
        if (_fontKerning != restored) {
            _fontKerning = std::move(restored);
            kerning_changed = true;
        }
    } else if (_fontKerning.enabled) {
        const int existing_glyph_count = static_cast<int>(_fontKerning.glyphs.size());
        if (bankCount() <= 1 || existing_glyph_count <= old_count) {
            _fontKerning.onTileRemoved(remove_index, kerning_limit);
        } else {
            // Shift only active-bank slots `(remove_index..old_count - 1]` down
            // by 1 while keeping larger-bank slots `[old_count..kerning_limit - 1]`
            // and their pairs at their original indices.
            std::vector<int> new_to_old(static_cast<size_t>(kerning_limit), -1);
            for (int i = 0; i < remove_index && i < kerning_limit; ++i) {
                new_to_old[static_cast<size_t>(i)] = i;
            }
            for (int i = remove_index; i < old_count - 1 && i < kerning_limit; ++i) {
                new_to_old[static_cast<size_t>(i)] = i + 1;
            }
            for (int i = old_count; i < kerning_limit; ++i) {
                new_to_old[static_cast<size_t>(i)] = i;
            }
            _fontKerning.remapTilesFromSurvivors(new_to_old, kerning_limit, kerning_width_px);
        }
        kerning_changed = true;
    }

    bool terrain_sets_changed = false;
    if (restore_terrain_sets != nullptr) {
        std::vector<vchar64::TerrainSet> restored = *restore_terrain_sets;
        for (vchar64::TerrainSet& terrain_set : restored) {
            terrain_set.clampTileIndices(maxTilesForBank(terrain_set.bankIndex));
        }
        if (_terrainSets != restored) {
            _terrainSets = std::move(restored);
            terrain_sets_changed = true;
        }
    } else if (remap_maps && !_terrainSets.empty()) {
        std::vector<int> old_to_new(static_cast<size_t>(old_count), -1);
        for (int i = 0; i < remove_index; ++i) {
            old_to_new[static_cast<size_t>(i)] = i;
        }
        for (int i = remove_index + 1; i < old_count; ++i) {
            old_to_new[static_cast<size_t>(i)] = i - 1;
        }
        const std::vector<vchar64::TerrainSet> before_terrain_sets = _terrainSets;
        for (vchar64::TerrainSet& terrain_set : _terrainSets) {
            if (terrain_set.bankIndex == _activeBankIndex) {
                terrain_set.remapTileIndices(old_to_new);
            }
        }
        terrain_sets_changed = (_terrainSets != before_terrain_sets);
    } else if (!_terrainSets.empty()) {
        terrain_sets_changed = ClampTerrainSetsToMaxTiles(_terrainSets, maxTiles(), _activeBankIndex);
    }

    bool animations_changed = false;
    if (restore_animation_set != nullptr) {
        if (_animationSet != *restore_animation_set) {
            _animationSet = *restore_animation_set;
            animations_changed = true;
        }
    } else if (remap_maps && !_animationSet.tileAnimations.empty()) {
        animations_changed = RemapTileAnimationsOnRemove(_animationSet, remove_index, _activeBankIndex);
    } else if (!_animationSet.tileAnimations.empty()) {
        animations_changed = ClampTileAnimations(_animationSet, maxTiles(), _activeBankIndex);
    }

    // Emit tilePropertiesUpdated() before updating _tileIndex so TilesetWidget refreshes _maxTiles prior to clamping its cursor.
    emit tilePropertiesUpdated();
    if (next_tile_index >= 0) {
        _setTileIndex(std::clamp(next_tile_index, 0, maxTiles() - 1));
    } else {
        const int clamped_tile = std::clamp(_tileIndex, 0, maxTiles() - 1);
        if (_tileIndex != clamped_tile) {
            _tileIndex = clamped_tile;
            emit tileIndexUpdated(_tileIndex);
        }
    }

    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    if (tile_tags_changed) {
        emit tileTagUpdated(-1);
    }
    if (tile_names_changed) {
        emit tileNameUpdated(-1);
    }
    if (terrain_sets_changed) {
        emit terrainSetsUpdated();
    }
    if (animations_changed) {
        emit animationsUpdated();
    }
    emit contentsChanged();
}

void State::_applyDetachTileChars(
    int tile_index,
    const std::vector<uint16_t>& row_chars,
    const std::vector<DetachSlotUpdate>& slot_updates)
{
    if (!isArbitraryTileLayout() || !isValidTileIndex(tile_index)) {
        return;
    }
    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const size_t tile_area = static_cast<size_t>(tile_width * tile_height);
    if (row_chars.size() != tile_area) {
        return;
    }

    bool any_char_color_updated = false;
    bool any_char_material_updated = false;
    for (const DetachSlotUpdate& slot_update : slot_updates) {
        const size_t base = static_cast<size_t>(slot_update.physicalChar) * 8U;
        if (base + 8U <= _charset.size()) {
            std::copy_n(slot_update.glyph.data(), 8U, _charset.data() + base);
            emit bytesUpdated(static_cast<int>(slot_update.physicalChar) * 8, 8);
        }
        const int logical_char = static_cast<int>(slot_update.logicalChar);
        if (logical_char >= 0 && logical_char < activeCharCount()) {
            setCharColorDirect(logical_char, slot_update.charColor);
            if (isBitmapMode() || !_charScreenColors.empty()) {
                setCharScreenColorDirect(logical_char, slot_update.charScreenColor);
            }
            any_char_color_updated = true;
            if (!_charMaterials.empty() || (slot_update.charMaterial & kMaxCharMaterial) != 0U) {
                setCharMaterialDirect(logical_char, slot_update.charMaterial);
                any_char_material_updated = true;
            }
        }
    }

    const size_t row_offset = TileTableOffset(tile_index, 0, 0, tile_width, tile_height);
    if (row_offset + tile_area <= _tileTable.size()) {
        std::copy_n(row_chars.data(), tile_area, _tileTable.data() + row_offset);
    }
    ++_tileTableRevision;

    emit charsetUpdated();
    emit tileCompositionUpdated(tile_index);
    if (any_char_color_updated) {
        emit charColorUpdated(-1);
    }
    if (any_char_material_updated) {
        emit charMaterialUpdated(-1);
    }
    emit contentsChanged();
}

void State::_restoreTileProperties(
    const TileProperties& properties,
    const std::vector<uint16_t>& tile_table,
    const std::vector<MapBuffer>& maps,
    const vchar64::FontKerningTable* restore_kerning,
    const std::vector<uint8_t>* restore_tile_tags,
    const std::vector<QString>* restore_tile_names,
    const std::vector<vchar64::TerrainSet>* restore_terrain_sets,
    const vchar64::AnimationSet* restore_animation_set,
    const std::vector<RoomBankMap>* restore_room_bank_overrides)
{
    if (!IsValidTileProperties(properties, _characterMode)) {
        return;
    }
    const bool was_arbitrary = isArbitraryTileLayout();
    _tileProperties = properties;
    if (properties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        _tileTable = tile_table;
    } else {
        _tileTable.clear();
    }
    ++_tileTableRevision;

    bool room_banks_changed = false;
    if (restore_room_bank_overrides != nullptr && restore_room_bank_overrides->size() == _maps.size()
        && _roomBankOverrides != *restore_room_bank_overrides) {
        _roomBankOverrides = *restore_room_bank_overrides;
        room_banks_changed = true;
    }

    bool map_changed = false;
    if (maps.size() == _maps.size()) {
        for (size_t i = 0U; i < maps.size(); ++i) {
            if (_maps[i].size() == maps[i].size() && _maps[i] != maps[i]) {
                _maps[i] = maps[i];
                map_changed = true;
            }
        }
    }

    const int limit = maxTiles();
    bool tile_tags_changed = false;
    if (restore_tile_tags != nullptr && _tileTags != *restore_tile_tags) {
        _tileTags = *restore_tile_tags;
        tile_tags_changed = true;
    }
    bool tile_names_changed = false;
    if (restore_tile_names != nullptr && _tileNames != *restore_tile_names) {
        _tileNames = *restore_tile_names;
        tile_names_changed = true;
    }
    bool terrain_sets_changed = false;
    if (restore_terrain_sets != nullptr && _terrainSets != *restore_terrain_sets) {
        _terrainSets = *restore_terrain_sets;
        terrain_sets_changed = true;
    }
    bool animations_changed = false;
    if (restore_animation_set != nullptr && _animationSet != *restore_animation_set) {
        _animationSet = *restore_animation_set;
        animations_changed = true;
    }

    const int kerning_limit = maxTilesAcrossBanks();
    const int kerning_width_px = maxTileWidthAcrossBanks() * 8;
    bool kerning_changed = false;
    if (restore_kerning != nullptr) {
        vchar64::FontKerningTable restored = *restore_kerning;
        restored.normalize(kerning_limit, kerning_width_px);
        if (_fontKerning != restored) {
            _fontKerning = std::move(restored);
            kerning_changed = true;
        }
    } else if (_fontKerning.enabled) {
        const vchar64::FontKerningTable before_kerning = _fontKerning;
        _fontKerning.normalize(kerning_limit, kerning_width_px);
        kerning_changed = (_fontKerning != before_kerning);
    }

    if (_tileIndex >= limit) {
        _setTileIndex(limit - 1);
        if (!isArbitraryTileLayout()) {
            _setCharIndex(getCharIndexFromTileIndex(_tileIndex));
        }
    }

    emit tilePropertiesUpdated();
    if (was_arbitrary || isArbitraryTileLayout()) {
        emit tileCompositionUpdated(-1);
    }
    if (room_banks_changed) {
        emit roomBankOverridesUpdated(-1);
    }
    if (map_changed || room_banks_changed) {
        emit mapContentUpdated();
    }
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    if (tile_tags_changed) {
        emit tileTagUpdated(-1);
    }
    if (tile_names_changed) {
        emit tileNameUpdated(-1);
    }
    if (terrain_sets_changed) {
        emit terrainSetsUpdated();
    }
    if (animations_changed) {
        emit animationsUpdated();
    }
    emit contentsChanged();
}

void State::_restoreCharacterModeSnapshot(
    CharacterMode mode,
    const CharsetBuffer& charset_buffer,
    const TileColorsBuffer& tile_colors_buffer,
    const TileScreenColorsBuffer& tile_screen_colors_buffer,
    const std::vector<ScreenColorMapBuffer>& screen_color_maps,
    const std::vector<uint16_t>& tile_table,
    const TileProperties& tile_properties,
    const std::vector<MapBuffer>& maps,
    int char_index,
    int tile_index,
    const vchar64::FontKerningTable* restore_kerning,
    const CharColorsBuffer* char_colors,
    const CharScreenColorsBuffer* char_screen_colors,
    const std::vector<uint8_t>* char_materials,
    const std::vector<uint8_t>* tile_tags,
    const std::vector<QString>* tile_names,
    const std::vector<vchar64::TerrainSet>* terrain_sets,
    const vchar64::AnimationSet* animation_set,
    const std::vector<RoomBankMap>* restore_room_bank_overrides)
{
    if (!IsValidCharacterMode(mode)) {
        return;
    }

    const bool was_multicolor = isAnyMulticolorMode();
    _characterMode = mode;
    if (!charset_buffer.empty()) {
        _charset = charset_buffer;
    }
    if (!tile_colors_buffer.empty()) {
        _tileColors = tile_colors_buffer;
    }
    if (!tile_screen_colors_buffer.empty()) {
        _tileScreenColors = tile_screen_colors_buffer;
    }
    if (char_colors != nullptr && !char_colors->empty()) {
        _charColors = *char_colors;
    }
    if (char_screen_colors != nullptr) {
        _charScreenColors = *char_screen_colors;
    }
    if (char_materials != nullptr) {
        _charMaterials = *char_materials;
    }
    if (tile_tags != nullptr) {
        _tileTags = *tile_tags;
    }
    if (tile_names != nullptr) {
        _tileNames = *tile_names;
    }
    bool terrains_changed = false;
    if (terrain_sets != nullptr && _terrainSets != *terrain_sets) {
        _terrainSets = *terrain_sets;
        terrains_changed = true;
    }
    bool animations_changed = false;
    if (animation_set != nullptr && _animationSet != *animation_set) {
        _animationSet = *animation_set;
        animations_changed = true;
    }
    bool room_banks_changed = false;
    if (restore_room_bank_overrides != nullptr && restore_room_bank_overrides->size() == _maps.size()
        && _roomBankOverrides != *restore_room_bank_overrides) {
        _roomBankOverrides = *restore_room_bank_overrides;
        room_banks_changed = true;
    }
    if (screen_color_maps.size() == _maps.size()) {
        _screenColorMaps = screen_color_maps;
    } else {
        for (size_t i = 0U; i < _maps.size(); ++i) {
            _ensureMapScreenColorPlane(static_cast<int>(i));
        }
    }
    _tileProperties = tile_properties;
    _tileTable = tile_table;
    ++_tileTableRevision;

    if (maps.size() == _maps.size()) {
        for (size_t i = 0U; i < _maps.size(); ++i) {
            if (_maps[i].size() == maps[i].size()) {
                _maps[i] = maps[i];
            }
        }
    }

    const int limit = maxTiles();
    const int kerning_limit = maxTilesAcrossBanks();
    const int kerning_width_px = maxTileWidthAcrossBanks() * 8;
    bool kerning_changed = false;
    if (restore_kerning != nullptr) {
        vchar64::FontKerningTable restored = *restore_kerning;
        restored.normalize(kerning_limit, kerning_width_px);
        if (_fontKerning != restored) {
            _fontKerning = std::move(restored);
            kerning_changed = true;
        }
    } else if (_fontKerning.enabled) {
        const vchar64::FontKerningTable before_kerning = _fontKerning;
        _fontKerning.normalize(kerning_limit, kerning_width_px);
        kerning_changed = (_fontKerning != before_kerning);
    }

    _tileIndex = std::clamp(tile_index, 0, limit - 1);
    _charIndex = std::clamp(char_index, 0, activeCharCount() - 1);

    emit characterModeChanged(mode);
    const bool is_multicolor = isAnyMulticolorMode();
    if (was_multicolor != is_multicolor) {
        emit multicolorModeToggled(is_multicolor);
    }
    if (room_banks_changed) {
        emit roomBankOverridesUpdated(-1);
    }
    emit tilePropertiesUpdated();
    emit tileIndexUpdated(_tileIndex);
    emit charIndexUpdated(_charIndex);
    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    emit colorPropertiesUpdated(PEN_MULTICOLOR1);
    emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    emit charColorUpdated(-1);
    emit charMaterialUpdated(-1);
    emit tileTagUpdated(-1);
    emit tileNameUpdated(-1);
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    if (terrains_changed) {
        emit terrainSetsUpdated();
    }
    if (animations_changed) {
        emit animationsUpdated();
    }
    emit contentsChanged();
}

void State::_applyOptimizationSnapshot(const AssetOptimizationSnapshot& snapshot)
{
    if (snapshot.optimizeAllBanks && !snapshot.banks.empty()) {
        const int target_active_bank = std::clamp(
            snapshot.activeBankIndex, 0, static_cast<int>(snapshot.banks.size()) - 1);
        for (const CharsetBank& bank : snapshot.banks) {
            if (!IsValidCharacterMode(bank.characterMode)
                || !IsValidTileProperties(bank.tileProperties, bank.characterMode)) {
                return;
            }
        }
        const CharacterMode old_mode = _characterMode;
        const ForegroundColorMode old_fg_mode = _foregroundColorMode;
        _banks.resize(snapshot.banks.size());
        for (size_t bank_slot = 0U; bank_slot < snapshot.banks.size(); ++bank_slot) {
            if (static_cast<int>(bank_slot) == target_active_bank) {
                const CharsetBank& active_source = snapshot.banks[bank_slot];
                _banks[bank_slot] = CharsetBank { };
                _banks[bank_slot].name = active_source.name;
                _characterMode = active_source.characterMode;
                _foregroundColorMode = active_source.foregroundColorMode;
                _tileProperties = active_source.tileProperties;
                _charset = active_source.charset;
                _tileColors = active_source.tileColors;
                _tileScreenColors = active_source.tileScreenColors;
                _charColors = active_source.charColors;
                _charScreenColors = active_source.charScreenColors;
                _charMaterials = active_source.charMaterials;
                _tileTags = active_source.tileTags;
                _tileNames = active_source.tileNames;
                _tileTable = active_source.tileTable;
            } else {
                _banks[bank_slot] = snapshot.banks[bank_slot];
            }
        }
        _activeBankIndex = target_active_bank;
        ++_tileTableRevision;

        if (snapshot.maps.size() == _maps.size()) {
            for (size_t map_index = 0U; map_index < _maps.size(); ++map_index) {
                if (_maps[map_index].size() == snapshot.maps[map_index].size()) {
                    _maps[map_index] = snapshot.maps[map_index];
                }
            }
        }
        vchar64::FontKerningTable next_kerning = snapshot.fontKerning;
        next_kerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
        const bool kerning_changed = (_fontKerning != next_kerning);
        _fontKerning = std::move(next_kerning);

        const bool terrain_sets_changed = (_terrainSets != snapshot.terrainSets);
        _terrainSets = snapshot.terrainSets;
        const bool animations_changed = (_animationSet != snapshot.animationSet);
        _animationSet = snapshot.animationSet;

        _tileIndex = std::clamp(snapshot.tileIndex, 0, maxTiles() - 1);
        _charIndex = std::clamp(snapshot.charIndex, 0, activeCharCount() - 1);

        emit charsetBanksUpdated();
        emit activeBankChanged(_activeBankIndex);
        if (old_mode != _characterMode) {
            emit characterModeChanged(_characterMode);
        }
        emit tilePropertiesUpdated();
        emit tileIndexUpdated(_tileIndex);
        emit charIndexUpdated(_charIndex);
        emit charsetUpdated();
        emit tileCompositionUpdated(-1);
        emit mapContentUpdated();
        emit colorPropertiesUpdated(PEN_FOREGROUND);
        if (old_mode != _characterMode || old_fg_mode != _foregroundColorMode || isBitmapMode()) {
            emit colorPropertiesUpdated(PEN_MULTICOLOR1);
            emit colorPropertiesUpdated(PEN_MULTICOLOR2);
            emit tileColorUpdated(-1);
        }
        emit charColorUpdated(-1);
        emit charMaterialUpdated(-1);
        emit tileTagUpdated(-1);
        emit tileNameUpdated(-1);
        emit multicolorModeToggled(shouldBeDisplayedInMulticolor2(_tileIndex));
        if (kerning_changed) {
            emit fontKerningUpdated();
        }
        if (terrain_sets_changed) {
            emit terrainSetsUpdated();
        }
        if (animations_changed) {
            emit animationsUpdated();
        }
        emit contentsChanged();
        return;
    }

    const int target_bank = std::clamp(snapshot.targetBankIndex, 0, bankCount() - 1);
    const CharacterMode target_mode = characterModeForBank(target_bank);
    if (!IsValidTileProperties(snapshot.tileProperties, target_mode)) {
        return;
    }

    const CharacterMode old_mode = _characterMode;
    const ForegroundColorMode old_fg_mode = _foregroundColorMode;
    const bool switched_bank = (target_bank != _activeBankIndex);
    if (switched_bank) {
        _switchActiveBankBuffers(target_bank);
    }

    if (!snapshot.charset.empty()) {
        _charset = snapshot.charset;
    }
    const size_t colors_to_copy = std::min(_tileColors.size(), snapshot.tileColors.size());
    for (size_t i = 0U; i < colors_to_copy; ++i) {
        _tileColors[i] = static_cast<uint8_t>(snapshot.tileColors[i] & 0x0FU);
    }
    if (!snapshot.tileScreenColors.empty()) {
        const size_t screen_to_copy = std::min(_tileScreenColors.size(), snapshot.tileScreenColors.size());
        std::copy_n(snapshot.tileScreenColors.data(), screen_to_copy, _tileScreenColors.data());
    }
    if (!snapshot.charColors.empty()) {
        _charColors = snapshot.charColors;
        for (uint8_t& color_entry : _charColors) {
            color_entry &= 0x0FU;
        }
    }
    _charScreenColors = snapshot.charScreenColors;
    _charMaterials = snapshot.charMaterials;
    for (uint8_t& material_entry : _charMaterials) {
        material_entry &= kMaxCharMaterial;
    }
    if (!hasNonDefaultCharMaterials()) {
        _charMaterials.clear();
    }
    _tileTags = snapshot.tileTags;
    if (!hasNonDefaultTileTags()) {
        _tileTags.clear();
    }
    _tileNames = snapshot.tileNames;
    if (!hasNonDefaultTileNames()) {
        _tileNames.clear();
    }

    std::vector<uint16_t> next_tile_table;
    if (snapshot.tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        const int target_tile_count = std::clamp(snapshot.tileProperties.tileCount, 1, maxAllowedTiles());
        const size_t expected_table_size = static_cast<size_t>(target_tile_count)
            * static_cast<size_t>(std::max(1, snapshot.tileProperties.size.width()))
            * static_cast<size_t>(std::max(1, snapshot.tileProperties.size.height()));
        if (snapshot.tileTable.size() == expected_table_size) {
            next_tile_table = snapshot.tileTable;
        } else {
            next_tile_table = vchar64::materializeArbitraryTileTable(*this, snapshot.tileProperties);
        }
    }

    _tileProperties = snapshot.tileProperties;
    _tileTable = std::move(next_tile_table);
    ++_tileTableRevision;

    if (snapshot.maps.size() == _maps.size()) {
        for (size_t map_index = 0U; map_index < _maps.size(); ++map_index) {
            if (_maps[map_index].size() == snapshot.maps[map_index].size()) {
                _maps[map_index] = snapshot.maps[map_index];
            }
        }
    }

    vchar64::FontKerningTable next_kerning = snapshot.fontKerning;
    next_kerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
    const bool kerning_changed = (_fontKerning != next_kerning);
    _fontKerning = std::move(next_kerning);

    const int current_max_tiles = maxTiles();
    std::vector<vchar64::TerrainSet> next_terrain_sets = snapshot.terrainSets;
    for (vchar64::TerrainSet& terrain_set : next_terrain_sets) {
        if (terrain_set.bankIndex == _activeBankIndex) {
            terrain_set.clampTileIndices(current_max_tiles);
        }
    }
    const bool terrain_sets_changed = (_terrainSets != next_terrain_sets);
    _terrainSets = std::move(next_terrain_sets);

    const bool animations_changed = (_animationSet != snapshot.animationSet);
    _animationSet = snapshot.animationSet;

    // Clamp cursors before emitting tilePropertiesUpdated() so BigCharWidget
    // and TilesetWidget never observe an out-of-range _tileIndex.
    _tileIndex = std::clamp(snapshot.tileIndex, 0, maxTiles() - 1);
    _charIndex = std::clamp(snapshot.charIndex, 0, activeCharCount() - 1);

    if (switched_bank) {
        emit activeBankChanged(_activeBankIndex);
        if (old_mode != _characterMode) {
            emit characterModeChanged(_characterMode);
        }
    }
    // Emit tileIndexUpdated, charIndexUpdated, and multicolorModeToggled unconditionally
    // because tile composition or color attributes at an unchanged numeric index may differ.
    emit tilePropertiesUpdated();
    emit tileIndexUpdated(_tileIndex);
    emit charIndexUpdated(_charIndex);
    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (old_mode != _characterMode || old_fg_mode != _foregroundColorMode || isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
        emit tileColorUpdated(-1);
    }
    emit charColorUpdated(-1);
    emit charMaterialUpdated(-1);
    emit tileTagUpdated(-1);
    emit tileNameUpdated(-1);
    emit multicolorModeToggled(shouldBeDisplayedInMulticolor2(_tileIndex));
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    if (terrain_sets_changed) {
        emit terrainSetsUpdated();
    }
    if (animations_changed) {
        emit animationsUpdated();
    }
    emit contentsChanged();
}

State::FullAssetSnapshot State::_captureFullAssetSnapshot(bool include_maps) const
{
    FullAssetSnapshot snapshot;
    snapshot.charset = _charset;
    snapshot.tileColors = _tileColors;
    snapshot.tileScreenColors = _tileScreenColors;
    snapshot.charColors = _charColors;
    snapshot.charScreenColors = _charScreenColors;
    snapshot.charMaterials = _charMaterials;
    snapshot.tileTags = _tileTags;
    snapshot.tileNames = _tileNames;
    snapshot.tileTable = _tileTable;
    if (include_maps) {
        snapshot.maps = _maps;
    }
    snapshot.fontKerning = _fontKerning;
    snapshot.terrainSets = _terrainSets;
    snapshot.animationSet = _animationSet;
    snapshot.charIndex = _charIndex;
    snapshot.tileIndex = _tileIndex;
    snapshot.bankIndex = _activeBankIndex;
    return snapshot;
}

void State::_restoreFullAssetSnapshot(const FullAssetSnapshot& snapshot)
{
    const int target_bank = std::clamp(snapshot.bankIndex, 0, bankCount() - 1);
    const bool switched_bank = (target_bank != _activeBankIndex);
    const CharacterMode old_mode = _characterMode;
    const ForegroundColorMode old_fg_mode = _foregroundColorMode;
    const TileProperties old_tile_props = _tileProperties;
    if (switched_bank) {
        _switchActiveBankBuffers(target_bank);
    }
    _charset = snapshot.charset;
    _tileColors = snapshot.tileColors;
    _tileScreenColors = snapshot.tileScreenColors;
    _charColors = snapshot.charColors;
    _charScreenColors = snapshot.charScreenColors;
    _charMaterials = snapshot.charMaterials;
    _tileTags = snapshot.tileTags;
    _tileNames = snapshot.tileNames;
    _tileTable = snapshot.tileTable;
    ++_tileTableRevision;
    if (!snapshot.maps.empty()) {
        _maps = snapshot.maps;
    }
    _fontKerning = snapshot.fontKerning;
    _terrainSets = snapshot.terrainSets;
    _animationSet = snapshot.animationSet;
    _charIndex = std::clamp(snapshot.charIndex, 0, std::max(0, activeCharCount() - 1));
    _tileIndex = std::clamp(snapshot.tileIndex, 0, std::max(0, maxTiles() - 1));

    const bool mode_changed = (old_mode != _characterMode);
    if (switched_bank) {
        emit activeBankChanged(_activeBankIndex);
    }
    if (mode_changed) {
        emit characterModeChanged(_characterMode);
    }
    if (old_tile_props != _tileProperties) {
        emit tilePropertiesUpdated();
    }
    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (mode_changed || old_fg_mode != _foregroundColorMode || isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
        emit tileColorUpdated(-1);
    }
    emit charColorUpdated(-1);
    emit charMaterialUpdated(-1);
    emit tileTagUpdated(-1);
    emit tileNameUpdated(-1);
    emit fontKerningUpdated();
    emit terrainSetsUpdated();
    emit animationsUpdated();
    emit charIndexUpdated(_charIndex);
    emit tileIndexUpdated(_tileIndex);
    emit multicolorModeToggled(shouldBeDisplayedInMulticolor2(_tileIndex));
    emit contentsChanged();
}

void State::_swapChars(int char_a, int char_b)
{
    const int limit = isExtendedColorMode() ? ECM_CHAR_COUNT : activeCharCount();
    if (char_a < 0 || char_a >= limit || char_b < 0 || char_b >= limit || char_a == char_b) {
        return;
    }

    const size_t base_a = static_cast<size_t>(char_a) * 8U;
    const size_t base_b = static_cast<size_t>(char_b) * 8U;
    for (size_t row = 0U; row < 8U; ++row) {
        std::swap(_charset[base_a + row], _charset[base_b + row]);
    }
    const bool is_extended_color_mode = isExtendedColorMode();
    const int bank_count = is_extended_color_mode ? 4 : 1;
    if (!_charMaterials.empty() && _charMaterials.size() < static_cast<size_t>(activeCharCount())) {
        _charMaterials.resize(static_cast<size_t>(activeCharCount()), 0U);
    }
    for (int bank = 0; bank < bank_count; ++bank) {
        const size_t bank_offset = static_cast<size_t>(bank) * static_cast<size_t>(ECM_CHAR_COUNT);
        const size_t logical_a = bank_offset + static_cast<size_t>(char_a);
        const size_t logical_b = bank_offset + static_cast<size_t>(char_b);
        const size_t max_logical = std::max(logical_a, logical_b);
        if (max_logical < _charColors.size()) {
            std::swap(_charColors[logical_a], _charColors[logical_b]);
        }
        if (max_logical < _charScreenColors.size()) {
            std::swap(_charScreenColors[logical_a], _charScreenColors[logical_b]);
        }
        if (!_charMaterials.empty() && max_logical < _charMaterials.size()) {
            std::swap(_charMaterials[logical_a], _charMaterials[logical_b]);
        }
    }

    const auto remap_char_code = [&](uint16_t code) -> uint16_t {
        if (is_extended_color_mode && code >= 256U) {
            return code;
        }
        const uint16_t bank = is_extended_color_mode ? static_cast<uint16_t>(code & 0xC0U) : uint16_t { 0U };
        const int physical_char_index = is_extended_color_mode
            ? static_cast<int>(code & 0x3FU)
            : static_cast<int>(code);
        if (physical_char_index == char_a) {
            return static_cast<uint16_t>(bank | static_cast<uint16_t>(char_b));
        }
        if (physical_char_index == char_b) {
            return static_cast<uint16_t>(bank | static_cast<uint16_t>(char_a));
        }
        return code;
    };

    const bool is_identity_1x1_formula = isIdentity1x1FormulaLayout();
    if (isArbitraryTileLayout()) {
        for (uint16_t& entry : _tileTable) {
            entry = remap_char_code(entry);
        }
        ++_tileTableRevision;
    } else if (is_identity_1x1_formula) {
        VisitMapCellsForBank(*this, _maps, _activeBankIndex, [&](uint16_t& cell) {
            cell = remap_char_code(cell);
        });
        for (vchar64::TileAnimation& animation : _animationSet.tileAnimations) {
            if (animation.bankIndex != _activeBankIndex) {
                continue;
            }
            animation.sourceTile = remap_char_code(animation.sourceTile);
            for (vchar64::TileAnimationFrame& frame : animation.frames) {
                frame.tileIndex = remap_char_code(frame.tileIndex);
            }
        }
        const int total_tiles = maxTiles();
        if (!_tileTags.empty() && _tileTags.size() < static_cast<size_t>(total_tiles)) {
            _tileTags.resize(static_cast<size_t>(total_tiles), 0U);
        }
        if (!_tileNames.empty() && _tileNames.size() < static_cast<size_t>(total_tiles)) {
            _tileNames.resize(static_cast<size_t>(total_tiles));
        }
        for (int bank = 0; bank < bank_count; ++bank) {
            const size_t bank_offset = static_cast<size_t>(bank) * static_cast<size_t>(ECM_CHAR_COUNT);
            const size_t tile_a = bank_offset + static_cast<size_t>(char_a);
            const size_t tile_b = bank_offset + static_cast<size_t>(char_b);
            const size_t max_tile = std::max(tile_a, tile_b);
            if (max_tile < _tileColors.size()) {
                std::swap(_tileColors[tile_a], _tileColors[tile_b]);
            }
            if (max_tile < _tileScreenColors.size()) {
                std::swap(_tileScreenColors[tile_a], _tileScreenColors[tile_b]);
            }
            if (!_tileTags.empty() && max_tile < _tileTags.size()) {
                std::swap(_tileTags[tile_a], _tileTags[tile_b]);
            }
            if (!_tileNames.empty() && max_tile < _tileNames.size()) {
                std::swap(_tileNames[tile_a], _tileNames[tile_b]);
            }
            if (!_fontKerning.isEmpty() && max_tile < _fontKerning.glyphs.size()) {
                std::swap(_fontKerning.glyphs[tile_a], _fontKerning.glyphs[tile_b]);
            }
            for (vchar64::TerrainSet& set : _terrainSets) {
                if (set.bankIndex == _activeBankIndex) {
                    set.swapTileIndices(static_cast<uint16_t>(tile_a), static_cast<uint16_t>(tile_b));
                }
            }
        }
        if (!_fontKerning.isEmpty()) {
            const auto remap_kerning_tile = [&](uint16_t code) -> uint16_t {
                if (static_cast<int>(code) >= total_tiles) {
                    return code;
                }
                return remap_char_code(code);
            };
            for (vchar64::KerningPair& pair : _fontKerning.pairs) {
                pair.leftTile = remap_kerning_tile(pair.leftTile);
                pair.rightTile = remap_kerning_tile(pair.rightTile);
            }
            _fontKerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
        }
    }

    for (vchar64::CharCycleAnimation& cycle : _animationSet.charCycles) {
        if (cycle.bankIndex == _activeBankIndex) {
            cycle.charIndex = remap_char_code(cycle.charIndex);
        }
    }

    const int current_physical_char = effectiveCharIndex(_charIndex);
    if (current_physical_char == char_a) {
        _charIndex = is_extended_color_mode ? ((_charIndex & 0xC0) | char_b) : char_b;
    } else if (current_physical_char == char_b) {
        _charIndex = is_extended_color_mode ? ((_charIndex & 0xC0) | char_a) : char_a;
    }

    bool tile_index_changed = false;
    if (is_identity_1x1_formula) {
        const int next_tile = getTileIndexFromCharIndex(_charIndex);
        if (next_tile != _tileIndex) {
            _tileIndex = next_tile;
            tile_index_changed = true;
        }
    }

    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit charColorUpdated(-1);
    emit charMaterialUpdated(-1);
    emit tileTagUpdated(-1);
    emit tileNameUpdated(-1);
    emit fontKerningUpdated();
    emit terrainSetsUpdated();
    emit animationsUpdated();
    emit charIndexUpdated(_charIndex);
    if (tile_index_changed) {
        emit tileIndexUpdated(_tileIndex);
    } else if (is_identity_1x1_formula && _foregroundColorMode == FOREGROUND_COLOR_PER_TILE) {
        emit colorPropertiesUpdated(PEN_FOREGROUND);
    }
    emit contentsChanged();
}

void State::_swapTiles(int tile_a, int tile_b)
{
    if (!isValidTileIndex(tile_a) || !isValidTileIndex(tile_b) || tile_a == tile_b) {
        return;
    }

    const int tile_width = _tileProperties.size.width();
    const int tile_height = _tileProperties.size.height();
    const size_t tile_area = static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height);
    const bool is_extended_color_mode = isExtendedColorMode();
    const int total_tiles = maxTiles();

    std::vector<std::pair<int, int>> tile_swaps;
    std::vector<uint16_t> tile_remap(static_cast<size_t>(total_tiles));
    for (int i = 0; i < total_tiles; ++i) {
        tile_remap[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
    }

    std::vector<std::pair<int, int>> physical_char_swaps;
    if (isArbitraryTileLayout()) {
        const size_t row_a = static_cast<size_t>(tile_a) * tile_area;
        const size_t row_b = static_cast<size_t>(tile_b) * tile_area;
        if (row_a + tile_area <= _tileTable.size() && row_b + tile_area <= _tileTable.size()) {
            for (size_t i = 0U; i < tile_area; ++i) {
                std::swap(_tileTable[row_a + i], _tileTable[row_b + i]);
            }
            ++_tileTableRevision;
        }
        tile_swaps.emplace_back(tile_a, tile_b);
        tile_remap[static_cast<size_t>(tile_a)] = static_cast<uint16_t>(tile_b);
        tile_remap[static_cast<size_t>(tile_b)] = static_cast<uint16_t>(tile_a);
    } else if (is_extended_color_mode) {
        FormulaicEcmTileSwapPlan ecm_plan;
        if (!BuildFormulaicEcmTileSwapPlan(*this, tile_a, tile_b, &ecm_plan)) {
            return;
        }
        physical_char_swaps = std::move(ecm_plan.physical_char_swaps);
        tile_swaps = std::move(ecm_plan.tile_swaps);
        tile_remap = std::move(ecm_plan.tile_remap);
    } else {
        if (!BuildFormulaicNonEcmTileSwapPairs(*this, tile_a, tile_b, &physical_char_swaps)) {
            return;
        }
        tile_swaps.emplace_back(tile_a, tile_b);
        tile_remap[static_cast<size_t>(tile_a)] = static_cast<uint16_t>(tile_b);
        tile_remap[static_cast<size_t>(tile_b)] = static_cast<uint16_t>(tile_a);
    }

    if (!physical_char_swaps.empty()) {
        const int bank_count = is_extended_color_mode ? 4 : 1;
        if (!_charMaterials.empty() && _charMaterials.size() < static_cast<size_t>(activeCharCount())) {
            _charMaterials.resize(static_cast<size_t>(activeCharCount()), 0U);
        }
        for (const auto& [physical_char_a, physical_char_b] : physical_char_swaps) {
            for (size_t row = 0U; row < 8U; ++row) {
                std::swap(
                    _charset[static_cast<size_t>(physical_char_a) * 8U + row],
                    _charset[static_cast<size_t>(physical_char_b) * 8U + row]);
            }
            for (int bank = 0; bank < bank_count; ++bank) {
                const size_t bank_offset = static_cast<size_t>(bank) * static_cast<size_t>(ECM_CHAR_COUNT);
                const size_t logical_a = bank_offset + static_cast<size_t>(physical_char_a);
                const size_t logical_b = bank_offset + static_cast<size_t>(physical_char_b);
                const size_t max_logical = std::max(logical_a, logical_b);
                if (max_logical < _charColors.size()) {
                    std::swap(_charColors[logical_a], _charColors[logical_b]);
                }
                if (max_logical < _charScreenColors.size()) {
                    std::swap(_charScreenColors[logical_a], _charScreenColors[logical_b]);
                }
                if (!_charMaterials.empty() && max_logical < _charMaterials.size()) {
                    std::swap(_charMaterials[logical_a], _charMaterials[logical_b]);
                }
            }
        }
        for (vchar64::CharCycleAnimation& cycle : _animationSet.charCycles) {
            if (cycle.bankIndex != _activeBankIndex) {
                continue;
            }
            const uint16_t bank = is_extended_color_mode
                ? static_cast<uint16_t>(cycle.charIndex & 0xC0U)
                : uint16_t { 0U };
            const int physical_char = is_extended_color_mode
                ? static_cast<int>(cycle.charIndex & 0x3FU)
                : static_cast<int>(cycle.charIndex);
            for (const auto& [physical_char_a, physical_char_b] : physical_char_swaps) {
                if (physical_char == physical_char_a) {
                    cycle.charIndex = static_cast<uint16_t>(bank | static_cast<uint16_t>(physical_char_b));
                    break;
                }
                if (physical_char == physical_char_b) {
                    cycle.charIndex = static_cast<uint16_t>(bank | static_cast<uint16_t>(physical_char_a));
                    break;
                }
            }
        }
    }

    if (!_tileTags.empty() && _tileTags.size() < static_cast<size_t>(total_tiles)) {
        _tileTags.resize(static_cast<size_t>(total_tiles), 0U);
    }
    if (!_tileNames.empty() && _tileNames.size() < static_cast<size_t>(total_tiles)) {
        _tileNames.resize(static_cast<size_t>(total_tiles));
    }
    for (const auto& [pair_a, pair_b] : tile_swaps) {
        if (static_cast<size_t>(std::max(pair_a, pair_b)) < _tileColors.size()) {
            std::swap(_tileColors[static_cast<size_t>(pair_a)], _tileColors[static_cast<size_t>(pair_b)]);
        }
        if (static_cast<size_t>(std::max(pair_a, pair_b)) < _tileScreenColors.size()) {
            std::swap(_tileScreenColors[static_cast<size_t>(pair_a)], _tileScreenColors[static_cast<size_t>(pair_b)]);
        }
        if (!_tileTags.empty()) {
            std::swap(_tileTags[static_cast<size_t>(pair_a)], _tileTags[static_cast<size_t>(pair_b)]);
        }
        if (!_tileNames.empty()) {
            std::swap(_tileNames[static_cast<size_t>(pair_a)], _tileNames[static_cast<size_t>(pair_b)]);
        }
        if (!_fontKerning.isEmpty() && static_cast<size_t>(std::max(pair_a, pair_b)) < _fontKerning.glyphs.size()) {
            std::swap(
                _fontKerning.glyphs[static_cast<size_t>(pair_a)],
                _fontKerning.glyphs[static_cast<size_t>(pair_b)]);
        }
        for (vchar64::TerrainSet& set : _terrainSets) {
            if (set.bankIndex == _activeBankIndex) {
                set.swapTileIndices(static_cast<uint16_t>(pair_a), static_cast<uint16_t>(pair_b));
            }
        }
    }

    const auto remap_tile = [&](uint16_t tile_index) noexcept -> uint16_t {
        if (static_cast<size_t>(tile_index) < tile_remap.size()) {
            return tile_remap[static_cast<size_t>(tile_index)];
        }
        return tile_index;
    };

    if (!_fontKerning.isEmpty()) {
        for (vchar64::KerningPair& pair : _fontKerning.pairs) {
            pair.leftTile = remap_tile(pair.leftTile);
            pair.rightTile = remap_tile(pair.rightTile);
        }
        _fontKerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
    }

    for (vchar64::TileAnimation& animation : _animationSet.tileAnimations) {
        if (animation.bankIndex != _activeBankIndex) {
            continue;
        }
        animation.sourceTile = remap_tile(animation.sourceTile);
        for (vchar64::TileAnimationFrame& frame : animation.frames) {
            frame.tileIndex = remap_tile(frame.tileIndex);
        }
    }

    VisitMapCellsForBank(*this, _maps, _activeBankIndex, [&](uint16_t& cell) {
        cell = remap_tile(cell);
    });

    if (_tileIndex >= 0 && static_cast<size_t>(_tileIndex) < tile_remap.size()) {
        _tileIndex = static_cast<int>(tile_remap[static_cast<size_t>(_tileIndex)]);
    }
    bool char_index_changed = false;
    const int next_char = getCharIndexFromTileIndex(_tileIndex);
    if (next_char != _charIndex) {
        _charIndex = next_char;
        char_index_changed = true;
    }

    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit charColorUpdated(-1);
    emit charMaterialUpdated(-1);
    emit tileTagUpdated(-1);
    emit tileNameUpdated(-1);
    emit fontKerningUpdated();
    emit terrainSetsUpdated();
    emit animationsUpdated();
    emit tileIndexUpdated(_tileIndex);
    if (char_index_changed) {
        emit charIndexUpdated(_charIndex);
    }
    emit contentsChanged();
}

void State::_charInsertAt(int char_index)
{
    _charShiftSlot(char_index, /*is_insert=*/true);
}

void State::_charDeleteAt(int char_index)
{
    _charShiftSlot(char_index, /*is_insert=*/false);
}

void State::_charShiftSlot(int char_index, bool is_insert)
{
    const bool is_extended_color_mode = isExtendedColorMode();
    const int limit = is_extended_color_mode ? ECM_CHAR_COUNT : activeCharCount();
    const int bank_count = is_extended_color_mode ? 4 : 1;
    if (char_index < 0 || char_index >= limit) {
        return;
    }

    if (is_insert) {
        for (int slot_index = limit - 1; slot_index > char_index; --slot_index) {
            const size_t dst_offset = static_cast<size_t>(slot_index) * 8U;
            const size_t src_offset = static_cast<size_t>(slot_index - 1) * 8U;
            std::copy_n(_charset.data() + src_offset, 8U, _charset.data() + dst_offset);
        }
        std::fill_n(_charset.data() + static_cast<size_t>(char_index) * 8U, 8U, uint8_t { 0U });
    } else {
        for (int slot_index = char_index; slot_index < limit - 1; ++slot_index) {
            const size_t dst_offset = static_cast<size_t>(slot_index) * 8U;
            const size_t src_offset = static_cast<size_t>(slot_index + 1) * 8U;
            std::copy_n(_charset.data() + src_offset, 8U, _charset.data() + dst_offset);
        }
        std::fill_n(_charset.data() + static_cast<size_t>(limit - 1) * 8U, 8U, uint8_t { 0U });
    }

    const auto shift_banks = [&](auto& buffer, const auto& fill_value) {
        if (is_insert) {
            ShiftBanksRightForInsert(buffer, char_index, limit, bank_count, fill_value);
        } else {
            ShiftBanksLeftForDelete(buffer, char_index, limit, bank_count, fill_value);
        }
    };

    shift_banks(_charColors, TILE_COLORS_DEFAULT);
    shift_banks(_charScreenColors, kDefaultScreenColor);
    if (!_charMaterials.empty()) {
        if (static_cast<int>(_charMaterials.size()) < activeCharCount()) {
            _charMaterials.resize(static_cast<size_t>(activeCharCount()), 0U);
        }
        shift_banks(_charMaterials, uint8_t { 0U });
    }

    const auto shift_ref = [&](uint16_t code) -> uint16_t {
        if (is_extended_color_mode && code >= 256U) {
            return code;
        }
        const uint16_t bank = is_extended_color_mode ? static_cast<uint16_t>(code & 0xC0U) : uint16_t { 0U };
        const int physical_char_index = is_extended_color_mode
            ? static_cast<int>(code & 0x3FU)
            : static_cast<int>(code);
        if (is_insert) {
            if (physical_char_index >= char_index && physical_char_index < limit - 1) {
                return static_cast<uint16_t>(bank | static_cast<uint16_t>(physical_char_index + 1));
            }
            return code;
        }
        if (physical_char_index == char_index) {
            return bank;
        }
        if (physical_char_index > char_index && physical_char_index < limit) {
            return static_cast<uint16_t>(bank | static_cast<uint16_t>(physical_char_index - 1));
        }
        return code;
    };

    const bool is_identity_1x1_formula = isIdentity1x1FormulaLayout();
    if (isArbitraryTileLayout()) {
        for (uint16_t& entry : _tileTable) {
            entry = shift_ref(entry);
        }
        ++_tileTableRevision;
    } else if (is_identity_1x1_formula) {
        VisitMapCellsForBank(*this, _maps, _activeBankIndex, [&](uint16_t& cell) {
            cell = shift_ref(cell);
        });
        for (vchar64::TileAnimation& animation : _animationSet.tileAnimations) {
            if (animation.bankIndex != _activeBankIndex) {
                continue;
            }
            animation.sourceTile = shift_ref(animation.sourceTile);
            for (vchar64::TileAnimationFrame& frame : animation.frames) {
                frame.tileIndex = shift_ref(frame.tileIndex);
            }
        }
        const int total_tiles = maxTiles();
        shift_banks(_tileColors, TILE_COLORS_DEFAULT);
        shift_banks(_tileScreenColors, kDefaultScreenColor);
        if (!_tileTags.empty()) {
            if (static_cast<int>(_tileTags.size()) < total_tiles) {
                _tileTags.resize(static_cast<size_t>(total_tiles), 0U);
            }
            shift_banks(_tileTags, uint8_t { 0U });
            if (!hasNonDefaultTileTags()) {
                _tileTags.clear();
            }
        }
        if (!_tileNames.empty()) {
            if (static_cast<int>(_tileNames.size()) < total_tiles) {
                _tileNames.resize(static_cast<size_t>(total_tiles));
            }
            shift_banks(_tileNames, QString());
            if (!hasNonDefaultTileNames()) {
                _tileNames.clear();
            }
        }
        if (!_fontKerning.isEmpty()) {
            const int kerning_limit = std::max(total_tiles, maxTilesAcrossBanks());
            std::vector<int> new_to_old(static_cast<size_t>(kerning_limit), -1);
            for (int bank = 0; bank < bank_count; ++bank) {
                const int bank_offset = bank * limit;
                for (int slot_index = 0; slot_index < char_index; ++slot_index) {
                    new_to_old[static_cast<size_t>(bank_offset + slot_index)] = bank_offset + slot_index;
                }
                if (is_insert) {
                    for (int slot_index = char_index + 1; slot_index < limit; ++slot_index) {
                        new_to_old[static_cast<size_t>(bank_offset + slot_index)] = bank_offset + slot_index - 1;
                    }
                } else {
                    for (int slot_index = char_index; slot_index < limit - 1; ++slot_index) {
                        new_to_old[static_cast<size_t>(bank_offset + slot_index)] = bank_offset + slot_index + 1;
                    }
                }
            }
            for (int tile_index = total_tiles; tile_index < kerning_limit; ++tile_index) {
                new_to_old[static_cast<size_t>(tile_index)] = tile_index;
            }
            _fontKerning.remapTilesFromSurvivors(new_to_old, kerning_limit, maxTileWidthAcrossBanks() * 8);
        }
        if (!_terrainSets.empty()) {
            std::vector<int> old_to_new(static_cast<size_t>(total_tiles), -1);
            for (int bank = 0; bank < bank_count; ++bank) {
                const int bank_offset = bank * limit;
                for (int i = 0; i < char_index; ++i) {
                    old_to_new[static_cast<size_t>(bank_offset + i)] = bank_offset + i;
                }
                if (is_insert) {
                    for (int i = char_index; i < limit - 1; ++i) {
                        old_to_new[static_cast<size_t>(bank_offset + i)] = bank_offset + i + 1;
                    }
                } else {
                    for (int i = char_index + 1; i < limit; ++i) {
                        old_to_new[static_cast<size_t>(bank_offset + i)] = bank_offset + i - 1;
                    }
                }
            }
            for (vchar64::TerrainSet& terrain_set : _terrainSets) {
                if (terrain_set.bankIndex == _activeBankIndex) {
                    terrain_set.remapTileIndices(old_to_new);
                }
            }
        }
    }

    for (vchar64::CharCycleAnimation& cycle : _animationSet.charCycles) {
        if (cycle.bankIndex == _activeBankIndex) {
            cycle.charIndex = shift_ref(cycle.charIndex);
        }
    }

    emit charsetUpdated();
    emit tileCompositionUpdated(-1);
    emit mapContentUpdated();
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    emit charColorUpdated(-1);
    emit charMaterialUpdated(-1);
    emit tileTagUpdated(-1);
    emit tileNameUpdated(-1);
    emit fontKerningUpdated();
    emit terrainSetsUpdated();
    emit animationsUpdated();
    emit contentsChanged();
}

void State::_setMaterialPalette(const vchar64::MaterialPalette& palette)
{
    if (_materialPalette == palette) {
        return;
    }
    _materialPalette = palette;
    emit materialPaletteUpdated();
    emit contentsChanged();
}

void State::_setTerrainSets(const std::vector<vchar64::TerrainSet>& sets)
{
    _terrainSets = sets;
    ClampTerrainSetsPerBank(*this, _terrainSets);
    emit terrainSetsUpdated();
    emit contentsChanged();
}

void State::_setActiveMapSize(const QSize& map_size)
{
    if (_mapSize == map_size || !canResizeActiveMapTo(map_size)) {
        return;
    }
    const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
    ResizeSinglePlane(_maps[active], _mapSize, map_size, uint16_t { 0U });
    ResizeSinglePlane(_colorMaps[active], _mapSize, map_size, TILE_COLORS_DEFAULT);
    if (active < _screenColorMaps.size() && !_screenColorMaps[active].empty()) {
        ResizeSinglePlane(_screenColorMaps[active], _mapSize, map_size, kDefaultScreenColor);
    }
    if (_mapSizes.size() != _maps.size()) {
        _mapSizes.resize(_maps.size(), _mapSize);
    }
    _mapSizes[active] = map_size;
    _mapSize = map_size;
    if (active < _mapEntityLayers.size()) {
        _mapEntityLayers[active].clampToMapSize(map_size);
    }
    _pruneOutOfRangeRoomOverrides(active, active + 1U);

    _reconcileActiveRoomAndNotifyMapSize(true);
}

void State::_restoreSingleMap(
    int map_index,
    const QSize& map_size,
    const MapBuffer& map_cells,
    const ColorMapBuffer& color_cells,
    const ScreenColorMapBuffer* screen_color_cells,
    const vchar64::MapEntityLayer& entity_layer,
    const RoomColorMap* room_color_overrides,
    const RoomBankMap* room_bank_overrides)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    const size_t target_map_index = static_cast<size_t>(map_index);
    _maps[target_map_index] = map_cells;
    _colorMaps[target_map_index] = color_cells;
    if (screen_color_cells != nullptr && target_map_index < _screenColorMaps.size()) {
        _screenColorMaps[target_map_index] = *screen_color_cells;
    }
    if (_mapSizes.size() != _maps.size()) {
        _mapSizes.resize(_maps.size(), _mapSize);
    }
    _mapSizes[target_map_index] = map_size;
    if (target_map_index < _mapEntityLayers.size()) {
        _mapEntityLayers[target_map_index] = entity_layer;
    }
    if (room_color_overrides != nullptr) {
        if (_roomColorOverrides.size() != _maps.size()) {
            _roomColorOverrides.resize(_maps.size());
        }
        _roomColorOverrides[target_map_index] = *room_color_overrides;
    }
    if (room_bank_overrides != nullptr) {
        if (_roomBankOverrides.size() != _maps.size()) {
            _roomBankOverrides.resize(_maps.size());
        }
        _roomBankOverrides[target_map_index] = *room_bank_overrides;
    }
    if (_mapIndex == map_index) {
        _mapSize = map_size;
    }

    _reconcileActiveRoomAndNotifyMapSize(true);
}

void State::_restoreMapsVariable(
    const std::vector<MapBuffer>& maps,
    const std::vector<ColorMapBuffer>& color_maps,
    const std::vector<QSize>& map_sizes,
    const std::vector<ScreenColorMapBuffer>* screen_color_maps,
    const std::vector<vchar64::MapEntityLayer>& entity_layers,
    const std::vector<RoomColorMap>* room_color_overrides,
    const std::vector<RoomBankMap>* room_bank_overrides)
{
    if (maps.empty() || maps.size() != color_maps.size() || maps.size() != map_sizes.size()) {
        return;
    }
    _maps = maps;
    _colorMaps = color_maps;
    _mapSizes = map_sizes;
    _mapNames.resize(_maps.size());
    _mapColorOverrides.resize(_maps.size());
    if (room_color_overrides != nullptr) {
        _roomColorOverrides = *room_color_overrides;
    }
    _roomColorOverrides.resize(_maps.size());
    if (room_bank_overrides != nullptr) {
        _roomBankOverrides = *room_bank_overrides;
    }
    _roomBankOverrides.resize(_maps.size());
    _mapEntityLayers = entity_layers;
    _mapEntityLayers.resize(_maps.size());
    if (screen_color_maps != nullptr) {
        _screenColorMaps = *screen_color_maps;
    }
    _mapIndex = std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1);
    _mapSize = _mapSizes[static_cast<size_t>(_mapIndex)];

    _reconcileActiveRoomAndNotifyMapSize(true);
}

void State::_pruneOutOfRangeRoomOverrides(size_t first_map, size_t end_map)
{
    if (!_roomGrid.enabled) {
        return;
    }
    const size_t limit = std::min(end_map, _maps.size());
    for (size_t map_index = first_map; map_index < limit; ++map_index) {
        const int room_count = roomCountForMap(static_cast<int>(map_index));
        if (map_index < _roomColorOverrides.size()) {
            RoomColorMap& color_map = _roomColorOverrides[map_index];
            for (auto it = color_map.begin(); it != color_map.end();) {
                if (it->first < 0 || it->first >= room_count) {
                    it = color_map.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (map_index < _roomBankOverrides.size()) {
            RoomBankMap& bank_map = _roomBankOverrides[map_index];
            for (auto it = bank_map.begin(); it != bank_map.end();) {
                if (it->first < 0 || it->first >= room_count) {
                    it = bank_map.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
}

void State::_setMapColorOverride(int map_index, const MapColorOverride& override_config)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    if (_mapColorOverrides.size() != _maps.size()) {
        _mapColorOverrides.resize(_maps.size());
    }
    _mapColorOverrides[static_cast<size_t>(map_index)] = override_config;
    if (map_index == _mapIndex) {
        for (int pen = 0; pen < PEN_MAX; ++pen) {
            emit colorPropertiesUpdated(pen);
        }
    }
    emit contentsChanged();
}

void State::_setRoomColorOverride(int map_index, int room_index, const RoomColorOverride& override_config)
{
    if (map_index < 0 || map_index >= getMapCount() || room_index < 0) {
        return;
    }
    if (_roomColorOverrides.size() != _maps.size()) {
        _roomColorOverrides.resize(_maps.size());
    }
    RoomColorMap& room_map = _roomColorOverrides[static_cast<size_t>(map_index)];
    if (!override_config.enabled) {
        room_map.erase(room_index);
    } else {
        RoomColorOverride normalized = override_config;
        for (uint8_t& pen_color : normalized.penColors) {
            pen_color &= 0x0FU;
        }
        room_map[room_index] = normalized;
    }
    emit roomColorOverridesUpdated(map_index);
    emit contentsChanged();
}

void State::_setRoomGrid(const RoomGridConfig& config)
{
    _roomGrid = config;
    const int prev_active_room = _activeRoomIndex;
    if (!_roomGrid.enabled) {
        _activeRoomIndex = -1;
    } else if (_activeRoomIndex >= 0) {
        const int count = roomCountForMap();
        _activeRoomIndex = (count > 0) ? std::clamp(_activeRoomIndex, 0, count - 1) : -1;
    }
    _syncActiveBankToContext();
    emit roomGridUpdated();
    if (_activeRoomIndex != prev_active_room) {
        emit activeRoomChanged(_activeRoomIndex);
    }
    emit contentsChanged();
}

void State::_switchActiveBankBuffers(int next_bank_index) noexcept
{
    const int count = static_cast<int>(_banks.size());
    if (count <= 1) {
        _activeBankIndex = 0;
        return;
    }
    const int clamped = std::clamp(next_bank_index, 0, count - 1);
    if (clamped == _activeBankIndex) {
        return;
    }
    // Stash current live buffers and per-bank mode/tile metadata into
    // `_banks[_activeBankIndex]` via O(1) swaps.
    CharsetBank& old_slot = _banks[static_cast<size_t>(_activeBankIndex)];
    std::swap(_characterMode, old_slot.characterMode);
    std::swap(_foregroundColorMode, old_slot.foregroundColorMode);
    std::swap(_tileProperties, old_slot.tileProperties);
    std::swap(_charset, old_slot.charset);
    std::swap(_tileColors, old_slot.tileColors);
    std::swap(_tileScreenColors, old_slot.tileScreenColors);
    std::swap(_charColors, old_slot.charColors);
    std::swap(_charScreenColors, old_slot.charScreenColors);
    std::swap(_charMaterials, old_slot.charMaterials);
    std::swap(_tileTags, old_slot.tileTags);
    std::swap(_tileNames, old_slot.tileNames);
    std::swap(_tileTable, old_slot.tileTable);

    _activeBankIndex = clamped;

    // Bring `clamped` bank buffers and mode/tile metadata live via O(1) swaps.
    CharsetBank& new_slot = _banks[static_cast<size_t>(_activeBankIndex)];
    std::swap(_characterMode, new_slot.characterMode);
    std::swap(_foregroundColorMode, new_slot.foregroundColorMode);
    std::swap(_tileProperties, new_slot.tileProperties);
    std::swap(_charset, new_slot.charset);
    std::swap(_tileColors, new_slot.tileColors);
    std::swap(_tileScreenColors, new_slot.tileScreenColors);
    std::swap(_charColors, new_slot.charColors);
    std::swap(_charScreenColors, new_slot.charScreenColors);
    std::swap(_charMaterials, new_slot.charMaterials);
    std::swap(_tileTags, new_slot.tileTags);
    std::swap(_tileNames, new_slot.tileNames);
    std::swap(_tileTable, new_slot.tileTable);
}

void State::_syncActiveBankToContext()
{
    const int target_bank = effectiveBankForActiveContext();
    if (target_bank != _activeBankIndex) {
        setActiveBankIndex(target_bank);
    }
}

void State::_reconcileActiveRoomAndNotifyMapSize(bool emit_map_content)
{
    const int prev_active_room = _activeRoomIndex;
    if (_activeRoomIndex >= 0) {
        if (!_roomGrid.enabled) {
            _activeRoomIndex = -1;
        } else {
            const int room_count = roomCountForMap();
            if (_activeRoomIndex >= room_count) {
                _activeRoomIndex = (room_count > 0) ? (room_count - 1) : -1;
            }
        }
    }
    if (_activeRoomIndex != prev_active_room) {
        _syncActiveBankToContext();
    }

    emit mapSizeUpdated();
    if (_activeRoomIndex != prev_active_room) {
        emit activeRoomChanged(_activeRoomIndex);
    }
    if (emit_map_content) {
        emit mapContentUpdated();
    }
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_clampSelectionAndEmitBankSwitchSignals(
    bool emit_bank_metadata,
    std::optional<CharacterMode> previous_mode,
    std::optional<ForegroundColorMode> previous_fg_mode)
{
    const int old_tile = _tileIndex;
    const int old_char = _charIndex;
    _tileIndex = std::clamp(_tileIndex, 0, std::max(0, maxTiles() - 1));
    _charIndex = std::clamp(_charIndex, 0, std::max(0, activeCharCount() - 1));
    ++_tileTableRevision;

    if (emit_bank_metadata) {
        emit charsetBanksUpdated();
    }
    emit activeBankChanged(_activeBankIndex);
    if (emit_bank_metadata) {
        emit mapBankUpdated(-1);
        emit roomBankOverridesUpdated(-1);
    }
    const bool mode_changed = previous_mode.has_value() && (*previous_mode != _characterMode);
    if (mode_changed) {
        emit characterModeChanged(_characterMode);
    }
    emit charsetUpdated();
    emit tilePropertiesUpdated();
    if (isArbitraryTileLayout()) {
        emit tileCompositionUpdated(-1);
    }
    if (_tileIndex != old_tile) {
        emit tileIndexUpdated(_tileIndex);
    }
    if (_charIndex != old_char) {
        emit charIndexUpdated(_charIndex);
    }
    emit charColorUpdated(-1);
    emit charMaterialUpdated(-1);
    emit tileTagUpdated(-1);
    emit tileNameUpdated(-1);
    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (mode_changed || (previous_fg_mode.has_value() && *previous_fg_mode != _foregroundColorMode) || isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
        emit tileColorUpdated(-1);
    }
    emit multicolorModeToggled(shouldBeDisplayedInMulticolor2(_tileIndex));
}

void State::_insertCharsetBank(int insert_index, const CharsetBank& bank, int select_bank_index)
{
    if (!supportsCharsetBanks() || bankCount() >= kMaxCharsetBanks) {
        return;
    }
    const int clamped_index = std::clamp(insert_index, 0, bankCount());
    _banks.insert(_banks.begin() + static_cast<std::ptrdiff_t>(clamped_index), bank);
    if (clamped_index <= _activeBankIndex) {
        ++_activeBankIndex;
    }
    ++_tileTableRevision;
    bool kerning_changed = false;
    if (_fontKerning.enabled) {
        vchar64::FontKerningTable normalized_kerning = _fontKerning;
        normalized_kerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
        if (_fontKerning != normalized_kerning) {
            _fontKerning = std::move(normalized_kerning);
            kerning_changed = true;
        }
    }
    emit charsetBanksUpdated();
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    if (select_bank_index >= 0 && select_bank_index < bankCount()) {
        setActiveBankIndex(select_bank_index);
    }
    emit contentsChanged();
}

void State::_removeCharsetBank(int bank_index, int next_active_bank_index)
{
    const int count = bankCount();
    if (count <= 1 || bank_index < 0 || bank_index >= count) {
        return;
    }
    const CharacterMode old_mode = _characterMode;
    const ForegroundColorMode old_fg_mode = _foregroundColorMode;

    // Ensure `bank_index` is inactive before erasing so live buffers stay valid.
    if (_activeBankIndex == bank_index) {
        const int fallback = (bank_index == 0) ? 1 : 0;
        _switchActiveBankBuffers(fallback);
    }
    _banks.erase(_banks.begin() + static_cast<std::ptrdiff_t>(bank_index));
    if (bank_index < _activeBankIndex) {
        --_activeBankIndex;
    }

    std::vector<bool> map_default_remapped_to_bank0(_maps.size(), false);
    std::vector<std::vector<int>> reverted_rooms(_maps.size());

    auto remap_after_delete = [bank_index](int candidate_bank_index) -> int {
        if (candidate_bank_index == bank_index) {
            return 0;
        }
        return (candidate_bank_index > bank_index) ? (candidate_bank_index - 1) : candidate_bank_index;
    };

    for (size_t map_index = 0U; map_index < _mapBankIndices.size(); ++map_index) {
        if (_mapBankIndices[map_index] == bank_index) {
            _mapBankIndices[map_index] = 0;
            if (map_index < map_default_remapped_to_bank0.size()) {
                map_default_remapped_to_bank0[map_index] = true;
            }
        } else if (_mapBankIndices[map_index] > bank_index) {
            --_mapBankIndices[map_index];
        }
    }
    // Deleting a bank referenced by an RBNK override erases that override so
    // the room reverts to its map's default bank (never installing an
    // incompatible Bank 0 override).
    for (size_t map_index = 0U; map_index < _roomBankOverrides.size(); ++map_index) {
        RoomBankMap& room_map = _roomBankOverrides[map_index];
        for (auto it = room_map.begin(); it != room_map.end();) {
            if (it->second == bank_index) {
                if (map_index < reverted_rooms.size()) {
                    reverted_rooms[map_index].push_back(it->first);
                }
                it = room_map.erase(it);
            } else {
                if (it->second > bank_index) {
                    --it->second;
                }
                ++it;
            }
        }
    }
    for (vchar64::TerrainSet& terrain_set : _terrainSets) {
        terrain_set.bankIndex = remap_after_delete(terrain_set.bankIndex);
    }
    for (vchar64::TileAnimation& tile_animation : _animationSet.tileAnimations) {
        tile_animation.bankIndex = remap_after_delete(tile_animation.bankIndex);
    }
    for (vchar64::CharCycleAnimation& cycle_animation : _animationSet.charCycles) {
        cycle_animation.bankIndex = remap_after_delete(cycle_animation.bankIndex);
    }

    // Reconcile screen-color planes, room compatibility, and map cells for
    // maps whose default bank remapped to Bank 0 and rooms whose overrides
    // reverted to their map's default bank.
    const uint16_t bank0_max_tile = static_cast<uint16_t>(std::max(0, maxTilesForBank(0) - 1));
    for (size_t map_index = 0U; map_index < _maps.size(); ++map_index) {
        const int map_index_int = static_cast<int>(map_index);
        if (map_default_remapped_to_bank0[map_index]) {
            _ensureMapScreenColorPlane(map_index_int);
            static_cast<void>(_pruneIncompatibleRoomBankOverrides(map_index_int));
            MapBuffer& map_buffer = _maps[map_index];
            if (!hasRoomBankOverrides(map_index_int)) {
                for (uint16_t& cell : map_buffer) {
                    cell = std::min(cell, bank0_max_tile);
                }
            } else {
                const QSize map_size = getMapSize(map_index_int);
                const int width = map_size.width();
                const int height = map_size.height();
                for (int y = 0; y < height; ++y) {
                    const size_t row_base = MapLinearIndex(0, y, width);
                    for (int x = 0; x < width; ++x) {
                        const size_t linear = row_base + static_cast<size_t>(x);
                        if (linear < map_buffer.size() && effectiveBankForCell(QPoint(x, y), map_index_int) == 0) {
                            map_buffer[linear] = std::min(map_buffer[linear], bank0_max_tile);
                        }
                    }
                }
            }
        }
        if (!reverted_rooms[map_index].empty()) {
            const int default_bank = mapBankIndex(map_index_int);
            const QSize map_size = getMapSize(map_index_int);
            bool swept_fallback = false;
            for (const int room_id : reverted_rooms[map_index]) {
                const bool is_empty_rect = ComputeRoomTileRect(map_size, _roomGrid.roomSize, room_id).isEmpty();
                if (is_empty_rect) {
                    if (swept_fallback) {
                        continue;
                    }
                    swept_fallback = true;
                }
                _clampMapCellsForRoom(map_index_int, room_id, default_bank);
            }
        }
    }

    // Normalize proportional kerning to the surviving maximum tile count and width across banks.
    bool kerning_changed = false;
    {
        vchar64::FontKerningTable normalized_kerning = _fontKerning;
        normalized_kerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
        if (_fontKerning != normalized_kerning) {
            _fontKerning = std::move(normalized_kerning);
            kerning_changed = true;
        }
    }

    // Clamp terrain sets and both tile/char-cycle animations across all surviving banks.
    ClampTerrainSetsPerBank(*this, _terrainSets);
    ClampAnimationSetPerBank(*this, _animationSet);

    const int target_active = (next_active_bank_index >= 0)
        ? std::clamp(next_active_bank_index, 0, bankCount() - 1)
        : effectiveBankForActiveContext();
    _switchActiveBankBuffers(target_active);
    _clampSelectionAndEmitBankSwitchSignals(true, old_mode, old_fg_mode);
    emit mapContentUpdated();
    emit terrainSetsUpdated();
    emit animationsUpdated();
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    emit contentsChanged();
}

void State::_renameCharsetBank(int bank_index, const QString& name)
{
    if (bank_index < 0 || bank_index >= bankCount()) {
        return;
    }
    const QString normalized = name.trimmed().left(kMaxBankNameLength);
    if (_banks[static_cast<size_t>(bank_index)].name == normalized) {
        return;
    }
    _banks[static_cast<size_t>(bank_index)].name = normalized;
    emit charsetBanksUpdated();
    emit contentsChanged();
}

void State::_moveCharsetBank(int from_index, int to_index)
{
    const int count = bankCount();
    if (count <= 1 || from_index == to_index
        || from_index < 0 || from_index >= count
        || to_index < 0 || to_index >= count) {
        return;
    }
    MoveVectorElement(_banks, from_index, to_index);

    auto remap_moved = [from_index, to_index](int candidate_bank_index) -> int {
        if (candidate_bank_index == from_index) {
            return to_index;
        }
        if (from_index < candidate_bank_index && candidate_bank_index <= to_index) {
            return candidate_bank_index - 1;
        }
        if (to_index <= candidate_bank_index && candidate_bank_index < from_index) {
            return candidate_bank_index + 1;
        }
        return candidate_bank_index;
    };

    _activeBankIndex = remap_moved(_activeBankIndex);
    for (int& map_bank : _mapBankIndices) {
        map_bank = remap_moved(map_bank);
    }
    for (RoomBankMap& room_map : _roomBankOverrides) {
        for (auto& [room_id, room_bank] : room_map) {
            Q_UNUSED(room_id)
            room_bank = remap_moved(room_bank);
        }
    }
    for (vchar64::TerrainSet& terrain_set : _terrainSets) {
        terrain_set.bankIndex = remap_moved(terrain_set.bankIndex);
    }
    for (vchar64::TileAnimation& tile_animation : _animationSet.tileAnimations) {
        tile_animation.bankIndex = remap_moved(tile_animation.bankIndex);
    }
    for (vchar64::CharCycleAnimation& cycle_animation : _animationSet.charCycles) {
        cycle_animation.bankIndex = remap_moved(cycle_animation.bankIndex);
    }

    emit charsetBanksUpdated();
    emit activeBankChanged(_activeBankIndex);
    emit mapBankUpdated(-1);
    emit roomBankOverridesUpdated(-1);
    emit mapContentUpdated();
    emit terrainSetsUpdated();
    emit animationsUpdated();
    emit contentsChanged();
}

void State::_setMapBankIndex(int map_index, int bank_index)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    if (_mapBankIndices.size() != _maps.size()) {
        _mapBankIndices.resize(_maps.size(), 0);
    }
    const int clamped = std::clamp(bank_index, 0, bankCount() - 1);
    if (_mapBankIndices[static_cast<size_t>(map_index)] == clamped) {
        return;
    }
    _mapBankIndices[static_cast<size_t>(map_index)] = clamped;
    _ensureMapScreenColorPlane(map_index);
    // Prune incompatible room overrides BEFORE syncing active bank so
    // `effectiveBankForActiveContext()` never reads a stale override on `_activeRoomIndex`.
    const bool room_overrides_pruned = _pruneIncompatibleRoomBankOverrides(map_index);

    const uint16_t max_tile = static_cast<uint16_t>(std::max(0, maxTilesForBank(clamped) - 1));
    MapBuffer& map_buffer = _maps[static_cast<size_t>(map_index)];
    if (!hasRoomBankOverrides(map_index)) {
        for (uint16_t& cell : map_buffer) {
            if (cell > max_tile) {
                cell = max_tile;
            }
        }
    } else {
        const QSize map_size = getMapSize(map_index);
        const int width = map_size.width();
        const int height = map_size.height();
        for (int y = 0; y < height; ++y) {
            const size_t row_base = MapLinearIndex(0, y, width);
            for (int x = 0; x < width; ++x) {
                const size_t linear = row_base + static_cast<size_t>(x);
                if (linear < map_buffer.size() && effectiveBankForCell(QPoint(x, y), map_index) == clamped) {
                    map_buffer[linear] = std::min(map_buffer[linear], max_tile);
                }
            }
        }
    }

    if (map_index == _mapIndex) {
        _syncActiveBankToContext();
    }
    emit mapBankUpdated(map_index);
    if (room_overrides_pruned) {
        emit roomBankOverridesUpdated(map_index);
    }
    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_restoreMapBankState(
    int map_index,
    int bank_index,
    const MapBuffer* restore_map,
    const ScreenColorMapBuffer* restore_screen_color_map,
    const RoomBankMap* restore_room_bank_overrides)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    if (_mapBankIndices.size() != _maps.size()) {
        _mapBankIndices.resize(_maps.size(), 0);
    }
    const size_t slot = static_cast<size_t>(map_index);
    const int clamped = std::clamp(bank_index, 0, bankCount() - 1);
    _mapBankIndices[slot] = clamped;
    if (restore_map != nullptr && restore_map->size() == _maps[slot].size()) {
        _maps[slot] = *restore_map;
    }
    if (restore_screen_color_map != nullptr) {
        if (_screenColorMaps.size() != _maps.size()) {
            _screenColorMaps.resize(_maps.size());
        }
        if (isBitmapModeForMap(map_index)) {
            _screenColorMaps[slot] = (restore_screen_color_map->size() == _maps[slot].size())
                ? *restore_screen_color_map
                : ScreenColorMapBuffer(_maps[slot].size(), kDefaultScreenColor);
        } else {
            _screenColorMaps[slot].clear();
        }
    } else {
        _ensureMapScreenColorPlane(map_index);
    }
    bool room_overrides_restored = false;
    if (restore_room_bank_overrides != nullptr) {
        if (_roomBankOverrides.size() != _maps.size()) {
            _roomBankOverrides.resize(_maps.size());
        }
        if (_roomBankOverrides[slot] != *restore_room_bank_overrides) {
            _roomBankOverrides[slot] = *restore_room_bank_overrides;
            room_overrides_restored = true;
        }
    }
    if (map_index == _mapIndex) {
        _syncActiveBankToContext();
    }
    emit mapBankUpdated(map_index);
    if (room_overrides_restored) {
        emit roomBankOverridesUpdated(map_index);
    }
    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_setRoomBankOverride(int map_index, int room_index, int bank_index)
{
    if (map_index < 0 || map_index >= getMapCount() || room_index < 0) {
        return;
    }
    if (_roomBankOverrides.size() != _maps.size()) {
        _roomBankOverrides.resize(_maps.size());
    }
    const int normalized_bank = (bank_index < 0) ? -1 : std::clamp(bank_index, 0, bankCount() - 1);
    if (normalized_bank >= 0 && !isRoomBankCompatible(map_index, normalized_bank)) {
        return;
    }
    RoomBankMap& room_map = _roomBankOverrides[static_cast<size_t>(map_index)];
    if (normalized_bank < 0) {
        room_map.erase(room_index);
        _clampMapCellsForRoom(map_index, room_index, mapBankIndex(map_index));
    } else {
        room_map[room_index] = normalized_bank;
        if (_roomGrid.enabled) {
            _clampMapCellsForRoom(
                map_index,
                room_index,
                normalized_bank,
                nullptr,
                /*allow_fallback_sweep=*/false);
        }
    }

    if (map_index == _mapIndex && room_index == activeRoomIndex()) {
        _syncActiveBankToContext();
    }
    emit roomBankOverridesUpdated(map_index);
    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_restoreRoomBankOverride(
    int map_index,
    int room_index,
    int bank_index,
    const MapBuffer* restore_map)
{
    if (map_index < 0 || map_index >= getMapCount() || room_index < 0) {
        return;
    }
    if (_roomBankOverrides.size() != _maps.size()) {
        _roomBankOverrides.resize(_maps.size());
    }
    const size_t slot = static_cast<size_t>(map_index);
    const int normalized_bank = (bank_index < 0) ? -1 : std::clamp(bank_index, 0, bankCount() - 1);
    RoomBankMap& room_map = _roomBankOverrides[slot];
    if (normalized_bank < 0) {
        room_map.erase(room_index);
    } else if (isRoomBankCompatible(map_index, normalized_bank)) {
        room_map[room_index] = normalized_bank;
    }
    if (restore_map != nullptr && restore_map->size() == _maps[slot].size()) {
        _maps[slot] = *restore_map;
    }
    if (map_index == _mapIndex && room_index == activeRoomIndex()) {
        _syncActiveBankToContext();
    }
    emit roomBankOverridesUpdated(map_index);
    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_clearRoomBankOverridesForMap(int map_index)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    if (_roomBankOverrides.size() != _maps.size()) {
        _roomBankOverrides.resize(_maps.size());
    }
    const size_t slot = static_cast<size_t>(map_index);
    RoomBankMap& room_map = _roomBankOverrides[slot];
    if (room_map.empty()) {
        return;
    }
    const RoomBankMap cleared_overrides = std::move(room_map);
    room_map.clear();

    const int default_bank = mapBankIndex(map_index);
    const uint16_t max_tile = static_cast<uint16_t>(std::max(0, maxTilesForBank(default_bank) - 1));
    MapBuffer& map_buffer = _maps[slot];
    for (uint16_t& cell : map_buffer) {
        if (cell > max_tile) {
            cell = max_tile;
        }
    }

    const int current_active_room = activeRoomIndex();
    if (map_index == _mapIndex && current_active_room >= 0
        && cleared_overrides.find(current_active_room) != cleared_overrides.end()) {
        _syncActiveBankToContext();
    }
    emit roomBankOverridesUpdated(map_index);
    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_restoreRoomBankOverridesForMap(
    int map_index,
    const RoomBankMap& room_bank_overrides,
    const MapBuffer* restore_map)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    if (_roomBankOverrides.size() != _maps.size()) {
        _roomBankOverrides.resize(_maps.size());
    }
    const size_t slot = static_cast<size_t>(map_index);
    RoomBankMap sanitized;
    const int total_banks = bankCount();
    for (const auto& [room_id, bank_id] : room_bank_overrides) {
        if (room_id < 0) {
            continue;
        }
        const int clamped_bank = std::clamp(bank_id, 0, total_banks - 1);
        if (isRoomBankCompatible(map_index, clamped_bank)) {
            sanitized[room_id] = clamped_bank;
        }
    }
    _roomBankOverrides[slot] = std::move(sanitized);
    if (restore_map != nullptr && restore_map->size() == _maps[slot].size()) {
        _maps[slot] = *restore_map;
    }
    const int current_active_room = activeRoomIndex();
    if (map_index == _mapIndex && current_active_room >= 0
        && _roomBankOverrides[slot].find(current_active_room) != _roomBankOverrides[slot].end()) {
        _syncActiveBankToContext();
    }
    emit roomBankOverridesUpdated(map_index);
    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_restoreAllBanksState(
    const std::vector<CharsetBank>& banks,
    int active_bank_index,
    const std::vector<int>& map_bank_indices,
    const std::vector<RoomBankMap>& room_bank_overrides,
    const std::vector<vchar64::TerrainSet>* restore_terrain_sets,
    const vchar64::AnimationSet* restore_animation_set,
    const vchar64::FontKerningTable* restore_kerning,
    const std::vector<MapBuffer>* restore_maps,
    const std::vector<ScreenColorMapBuffer>* restore_screen_color_maps)
{
    if (banks.empty()) {
        return;
    }
    const CharacterMode old_mode = _characterMode;
    const ForegroundColorMode old_fg_mode = _foregroundColorMode;

    const int target_active = std::clamp(active_bank_index, 0, static_cast<int>(banks.size()) - 1);
    _banks.resize(banks.size());
    for (size_t bank_slot = 0U; bank_slot < banks.size(); ++bank_slot) {
        if (static_cast<int>(bank_slot) == target_active) {
            const CharsetBank& active_source = banks[bank_slot];
            _banks[bank_slot] = CharsetBank { };
            _banks[bank_slot].name = active_source.name;
            _characterMode = active_source.characterMode;
            _foregroundColorMode = active_source.foregroundColorMode;
            _tileProperties = active_source.tileProperties;
            _charset = active_source.charset;
            _tileColors = active_source.tileColors;
            _tileScreenColors = active_source.tileScreenColors;
            _charColors = active_source.charColors;
            _charScreenColors = active_source.charScreenColors;
            _charMaterials = active_source.charMaterials;
            _tileTags = active_source.tileTags;
            _tileNames = active_source.tileNames;
            _tileTable = active_source.tileTable;
        } else {
            _banks[bank_slot] = banks[bank_slot];
        }
    }
    _activeBankIndex = target_active;
    _mapBankIndices = map_bank_indices;
    _mapBankIndices.resize(_maps.size(), 0);
    _roomBankOverrides = room_bank_overrides;
    _roomBankOverrides.resize(_maps.size());
    if (restore_maps != nullptr && restore_maps->size() == _maps.size()) {
        _maps = *restore_maps;
    }
    if (restore_screen_color_maps != nullptr && restore_screen_color_maps->size() == _maps.size()) {
        _screenColorMaps = *restore_screen_color_maps;
    } else {
        for (size_t map_index = 0U; map_index < _maps.size(); ++map_index) {
            _ensureMapScreenColorPlane(static_cast<int>(map_index));
        }
    }
    if (restore_terrain_sets != nullptr) {
        _terrainSets = *restore_terrain_sets;
    }
    if (restore_animation_set != nullptr) {
        _animationSet = *restore_animation_set;
    }
    bool kerning_changed = false;
    if (restore_kerning != nullptr) {
        vchar64::FontKerningTable restored = *restore_kerning;
        restored.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
        if (_fontKerning != restored) {
            _fontKerning = std::move(restored);
            kerning_changed = true;
        }
    }
    _clampSelectionAndEmitBankSwitchSignals(true, old_mode, old_fg_mode);
    emit mapContentUpdated();
    if (restore_terrain_sets != nullptr) {
        emit terrainSetsUpdated();
    }
    if (restore_animation_set != nullptr) {
        emit animationsUpdated();
    }
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    emit contentsChanged();
}

void State::_setEntityTypes(const std::vector<vchar64::EntityType>& types)
{
    _entityTypes = types;
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_setMapEntityLayer(int map_index, const vchar64::MapEntityLayer& layer)
{
    if (map_index < 0 || map_index >= getMapCount()) {
        return;
    }
    if (_mapEntityLayers.size() != _maps.size()) {
        _mapEntityLayers.resize(_maps.size());
    }
    _mapEntityLayers[static_cast<size_t>(map_index)] = layer;
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_setAnimationSet(const vchar64::AnimationSet& animation_set)
{
    _animationSet = animation_set;
    ClampAnimationSetPerBank(*this, _animationSet);
    emit animationsUpdated();
    emit contentsChanged();
}

void State::_setHardwarePlatform(
    vchar64::HardwarePlatform platform,
    const KeyboardMapping* restore_keyboard_mapping)
{
    _hardwarePlatform = platform;
    if (restore_keyboard_mapping != nullptr) {
        _keyboardMapping = *restore_keyboard_mapping;
    } else if (_keyMapConfig.isDefault()) {
        _keyboardMapping = (platform == vchar64::HardwarePlatform::kAtari8BitAntic)
            ? KEYBOARD_MAPPING_ATARI8
            : KEYBOARD_MAPPING_C64;
    }
    emit hardwareProfileUpdated();
    emit contentsChanged();
}

void State::_setKeyMapConfig(
    const vchar64::KeyMapConfig& config,
    const KeyboardMapping* restore_keyboard_mapping)
{
    setKeyMapConfigDirect(config);
    if (restore_keyboard_mapping != nullptr) {
        _keyboardMapping = *restore_keyboard_mapping;
    }
    emit keyMapUpdated();
    emit contentsChanged();
}

void State::_replaceCharset(const CharsetBuffer& charset_buffer)
{
    if (charset_buffer.size() != _charset.size()) {
        return;
    }
    _charset = charset_buffer;
    emit charsetUpdated();
    emit contentsChanged();
}

State::TilesetSnapshot State::_captureTilesetSnapshot() const
{
    TilesetSnapshot snapshot;
    snapshot.tileProperties = _tileProperties;
    snapshot.tileTable = _tileTable;
    snapshot.tileColors = _tileColors;
    snapshot.tileScreenColors = _tileScreenColors;
    snapshot.charColors = _charColors;
    snapshot.charScreenColors = _charScreenColors;
    snapshot.foregroundColorMode = _foregroundColorMode;
    snapshot.maps = _maps;
    snapshot.roomBankOverrides = _roomBankOverrides;
    snapshot.tileTags = _tileTags;
    snapshot.tileNames = _tileNames;
    snapshot.fontKerning = _fontKerning;
    snapshot.terrainSets = _terrainSets;
    snapshot.animationSet = _animationSet;
    snapshot.tileIndex = _tileIndex;
    return snapshot;
}

void State::_restoreTilesetSnapshot(const TilesetSnapshot& snapshot)
{
    if (!IsValidTileProperties(snapshot.tileProperties, _characterMode)) {
        return;
    }

    const bool tile_colors_changed = (_tileColors != snapshot.tileColors)
        || (_tileScreenColors != snapshot.tileScreenColors);
    const bool char_colors_changed = (_charColors != snapshot.charColors)
        || (_charScreenColors != snapshot.charScreenColors);
    const bool foreground_mode_changed = (_foregroundColorMode != snapshot.foregroundColorMode);
    const bool terrain_sets_changed = (_terrainSets != snapshot.terrainSets);
    const bool animations_changed = (_animationSet != snapshot.animationSet);
    _tileColors = snapshot.tileColors;
    _tileScreenColors = snapshot.tileScreenColors;
    _charColors = snapshot.charColors;
    _charScreenColors = snapshot.charScreenColors;
    _foregroundColorMode = snapshot.foregroundColorMode;
    _terrainSets = snapshot.terrainSets;
    _animationSet = snapshot.animationSet;

    _restoreTileProperties(
        snapshot.tileProperties,
        snapshot.tileTable,
        snapshot.maps,
        &snapshot.fontKerning,
        &snapshot.tileTags,
        &snapshot.tileNames,
        nullptr,
        nullptr,
        snapshot.roomBankOverrides.empty() ? nullptr : &snapshot.roomBankOverrides);

    const int limit = maxTiles();
    const int clamped_tile = std::clamp(snapshot.tileIndex, 0, std::max(0, limit - 1));
    if (clamped_tile != _tileIndex) {
        _setTileIndex(clamped_tile);
    }

    if (tile_colors_changed || foreground_mode_changed) {
        emit colorPropertiesUpdated(PEN_FOREGROUND);
        if (isBitmapMode()) {
            emit colorPropertiesUpdated(PEN_MULTICOLOR1);
            emit colorPropertiesUpdated(PEN_MULTICOLOR2);
        }
    }
    if (tile_colors_changed || (foreground_mode_changed && _foregroundColorMode == FOREGROUND_COLOR_PER_TILE)) {
        emit tileColorUpdated(-1);
    }
    if (char_colors_changed || (foreground_mode_changed && _foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF)) {
        emit charColorUpdated(-1);
    }
    if (terrain_sets_changed) {
        emit terrainSetsUpdated();
    }
    if (animations_changed) {
        emit animationsUpdated();
    }
}

void State::_replaceCharMaterials(const std::vector<uint8_t>& materials)
{
    setCharMaterialsDirect(materials.data(), materials.size());
    emit charMaterialUpdated(-1);
    emit contentsChanged();
}

void State::_applyMapCellEdits(const std::vector<MapCellEdit>& edits)
{
    if (edits.empty()) {
        return;
    }
    const int map_width = _mapSize.width();
    const bool per_cell_banks = hasRoomBankOverrides(_mapIndex);
    const int default_max_tile = std::max(0, maxTilesForBank(mapBankIndex(_mapIndex)) - 1);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = _mutableScreenColorMap(_mapIndex);

    bool any_written = false;
    for (const MapCellEdit& edit : edits) {
        if (!isValidMapCoord(edit.coord)) {
            continue;
        }
        const size_t cell_index = MapLinearIndex(edit.coord.x(), edit.coord.y(), map_width);
        const int max_tile = per_cell_banks
            ? std::max(0, maxTilesForCell(edit.coord) - 1)
            : default_max_tile;
        active_map[cell_index] = static_cast<uint16_t>(std::clamp(static_cast<int>(edit.tile), 0, max_tile));
        if (edit.applyColor) {
            active_color_map[cell_index] = static_cast<uint8_t>(edit.color & 0x0FU);
        }
        if (edit.applyScreenColor && active_screen_map != nullptr) {
            (*active_screen_map)[cell_index] = edit.screenColor;
        }
        any_written = true;
    }
    if (any_written) {
        emit mapContentUpdated();
        emit contentsChanged();
    }
}

void State::_transformMapRegion(const QRect& region, MapRegionTransform transform)
{
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    const int region_width = clipped.width();
    const int region_height = clipped.height();
    const int left = clipped.left();
    const int top = clipped.top();
    const int map_width = _mapSize.width();

    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = _mutableScreenColorMap(_mapIndex);

    const auto transform_plane = [&](auto& plane) {
        using ElementType = typename std::remove_reference_t<decltype(plane)>::value_type;
        std::vector<ElementType> copy(static_cast<size_t>(region_width) * static_cast<size_t>(region_height));
        for (int y = 0; y < region_height; ++y) {
            for (int x = 0; x < region_width; ++x) {
                copy[static_cast<size_t>(y) * static_cast<size_t>(region_width) + static_cast<size_t>(x)]
                    = plane[MapLinearIndex(left + x, top + y, map_width)];
            }
        }
        for (int y = 0; y < region_height; ++y) {
            for (int x = 0; x < region_width; ++x) {
                int source_x = x;
                int source_y = y;
                switch (transform) {
                case MapRegionTransform::kFlipH:
                    source_x = region_width - 1 - x;
                    break;
                case MapRegionTransform::kFlipV:
                    source_y = region_height - 1 - y;
                    break;
                case MapRegionTransform::kScrollLeft:
                    source_x = (x + 1) % region_width;
                    break;
                case MapRegionTransform::kScrollRight:
                    source_x = (x + region_width - 1) % region_width;
                    break;
                case MapRegionTransform::kScrollUp:
                    source_y = (y + 1) % region_height;
                    break;
                case MapRegionTransform::kScrollDown:
                    source_y = (y + region_height - 1) % region_height;
                    break;
                }
                plane[MapLinearIndex(left + x, top + y, map_width)]
                    = copy[static_cast<size_t>(source_y) * static_cast<size_t>(region_width)
                        + static_cast<size_t>(source_x)];
            }
        }
    };

    transform_plane(active_map);
    transform_plane(active_color_map);
    if (active_screen_map != nullptr) {
        transform_plane(*active_screen_map);
    }

    if (_mapIndex >= 0 && static_cast<size_t>(_mapIndex) < _mapEntityLayers.size()) {
        vchar64::MapEntityLayer& layer = _mapEntityLayers[static_cast<size_t>(_mapIndex)];
        switch (transform) {
        case MapRegionTransform::kFlipH:
            layer.flipHorizontally(clipped);
            break;
        case MapRegionTransform::kFlipV:
            layer.flipVertically(clipped);
            break;
        case MapRegionTransform::kScrollLeft:
            layer.scrollRegion(clipped, -1, 0);
            break;
        case MapRegionTransform::kScrollRight:
            layer.scrollRegion(clipped, 1, 0);
            break;
        case MapRegionTransform::kScrollUp:
            layer.scrollRegion(clipped, 0, -1);
            break;
        case MapRegionTransform::kScrollDown:
            layer.scrollRegion(clipped, 0, 1);
            break;
        }
    }

    emit mapContentUpdated();
    emit entityLayerUpdated();
    emit contentsChanged();
}

void State::_cropMaps(const QRect& region, bool single_map_only)
{
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    const int old_width = _mapSize.width();
    const int new_width = clipped.width();
    const int new_height = clipped.height();
    const int left = clipped.left();
    const int top = clipped.top();
    const size_t new_cells = static_cast<size_t>(new_width) * static_cast<size_t>(new_height);
    const QSize cropped_size(new_width, new_height);

    const auto crop_single = [&](auto& plane) {
        std::remove_reference_t<decltype(plane)> cropped(new_cells);
        for (int y = 0; y < new_height; ++y) {
            std::copy_n(
                plane.data() + MapLinearIndex(left, top + y, old_width),
                static_cast<size_t>(new_width),
                cropped.data() + static_cast<size_t>(y) * static_cast<size_t>(new_width));
        }
        plane = std::move(cropped);
    };

    if (!single_map_only && hasUniformMapSizes()) {
        for (MapBuffer& plane : _maps) {
            crop_single(plane);
        }
        for (ColorMapBuffer& plane : _colorMaps) {
            crop_single(plane);
        }
        for (ScreenColorMapBuffer& plane : _screenColorMaps) {
            if (!plane.empty()) {
                crop_single(plane);
            }
        }
        _mapSizes.assign(_maps.size(), cropped_size);
        for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
            layer.cropToRect(clipped);
        }
        _pruneOutOfRangeRoomOverrides(0U, _maps.size());
    } else {
        const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
        crop_single(_maps[active]);
        crop_single(_colorMaps[active]);
        if (active < _screenColorMaps.size() && !_screenColorMaps[active].empty()) {
            crop_single(_screenColorMaps[active]);
        }
        if (active < _mapSizes.size()) {
            _mapSizes[active] = cropped_size;
        }
        if (active < _mapEntityLayers.size()) {
            _mapEntityLayers[active].cropToRect(clipped);
        }
        _pruneOutOfRangeRoomOverrides(active, active + 1U);
    }
    _mapSize = cropped_size;
    _reconcileActiveRoomAndNotifyMapSize(true);
}

int State::_resolveLeadCharForTile(int tile_index) const noexcept
{
    const int tile_limit = maxTiles();
    const int resolved_tile = (tile_index >= 0 && tile_index < tile_limit)
        ? tile_index
        : std::clamp(_tileIndex, 0, tile_limit - 1);
    if (tile_index < 0 || resolved_tile == _tileIndex) {
        const int tile_width = _tileProperties.size.width();
        const int tile_height = _tileProperties.size.height();
        for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
            for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                if (getTileCharIndex(resolved_tile, sub_x, sub_y) == _charIndex) {
                    return _charIndex;
                }
            }
        }
    }
    return getCharIndexFromTileIndex(resolved_tile);
}

void State::_setCharacterMode(
    CharacterMode mode,
    const std::vector<RoomBankMap>* restore_room_bank_overrides,
    const std::vector<MapBuffer>* restore_maps)
{
    if (_characterMode == mode || !IsValidCharacterMode(mode)) {
        return;
    }

    const CharacterMode old_mode = _characterMode;
    const bool was_bitmap = isBitmapMode(old_mode);
    const bool now_bitmap = isBitmapMode(mode);
    _characterMode = mode;

    bool layout_or_buffers_changed = false;
    bool map_changed = false;
    bool kerning_changed = false;
    bool char_colors_changed = false;
    bool char_materials_changed = false;
    bool tile_tags_changed = false;
    bool tile_names_changed = false;
    bool terrains_changed = false;
    bool animations_changed = false;
    bool room_overrides_changed = false;

    if (!was_bitmap && now_bitmap) {
        // 2D Charset Sheet layouts are invalid in Bitmap modes; materialize the
        // exact 2D sheet mapping into an Arbitrary tile table on the active bank
        // so tiles and maps stay intact and persist cleanly.
        if (_tileProperties.layoutMode == TILE_LAYOUT_FORMULA_SHEET) {
            TileProperties converted_properties = _tileProperties;
            converted_properties.layoutMode = TILE_LAYOUT_ARBITRARY;
            converted_properties.interleaved = 1;
            converted_properties.tileCount = std::clamp(maxTiles(), 1, maxAllowedTiles());
            _tileTable = vchar64::materializeArbitraryTileTable(*this, converted_properties);
            _tileProperties = converted_properties;
            ++_tileTableRevision;
        }
        const uint8_t init_screen = (mode == CHARACTER_MODE_BITMAP_HIRES)
            ? State::packScreenColor(_penColors[PEN_FOREGROUND], _penColors[PEN_BACKGROUND])
            : State::packScreenColor(_penColors[PEN_MULTICOLOR1], _penColors[PEN_MULTICOLOR2]);
        if (_tileColors.size() < static_cast<size_t>(kMaxBitmapTiles)) {
            _tileColors.resize(static_cast<size_t>(kMaxBitmapTiles), TILE_COLORS_DEFAULT);
        }
        _tileScreenColors.assign(static_cast<size_t>(kMaxBitmapTiles), init_screen);
        const size_t char_count = static_cast<size_t>(activeCharCount());
        if (_charColors.size() < char_count) {
            _charColors.resize(char_count, TILE_COLORS_DEFAULT);
        }
        _charScreenColors.assign(char_count, init_screen);
        char_colors_changed = true;
        for (int map_index = 0; map_index < getMapCount(); ++map_index) {
            if (mapBankIndex(map_index) == _activeBankIndex) {
                _ensureMapScreenColorPlane(map_index, init_screen);
            }
        }
        layout_or_buffers_changed = true;
    } else if (was_bitmap && !now_bitmap) {
        if (_charset.size() != static_cast<size_t>(CHAR_BUFFER_SIZE)) {
            _charset.resize(static_cast<size_t>(CHAR_BUFFER_SIZE), uint8_t { 0U });
        }
        if (_tileColors.size() != static_cast<size_t>(kMaxArbitraryTiles)) {
            _tileColors.resize(static_cast<size_t>(kMaxArbitraryTiles), TILE_COLORS_DEFAULT);
        }
        if (_tileScreenColors.size() != static_cast<size_t>(kMaxArbitraryTiles)) {
            _tileScreenColors.resize(static_cast<size_t>(kMaxArbitraryTiles), kDefaultScreenColor);
        }
        if (_charColors.size() != 256U) {
            _charColors.resize(256U, TILE_COLORS_DEFAULT);
            char_colors_changed = true;
        }
        if (!_charScreenColors.empty()) {
            _charScreenColors.clear();
            char_colors_changed = true;
        }
        if (_charMaterials.size() > 256U) {
            _charMaterials.resize(256U);
            if (!hasNonDefaultCharMaterials()) {
                _charMaterials.clear();
            }
            char_materials_changed = true;
        }
        for (int map_index = 0; map_index < getMapCount(); ++map_index) {
            if (mapBankIndex(map_index) == _activeBankIndex) {
                _ensureMapScreenColorPlane(map_index);
            }
        }

        if (isArbitraryTileLayout()) {
            const int clamped_tiles = std::clamp(_tileProperties.tileCount, 1, kMaxArbitraryTiles);
            const size_t tile_area = static_cast<size_t>(_tileProperties.size.width())
                * static_cast<size_t>(_tileProperties.size.height());
            if (_tileProperties.tileCount != clamped_tiles) {
                _tileProperties.tileCount = clamped_tiles;
                _tileTable.resize(static_cast<size_t>(clamped_tiles) * tile_area, uint16_t { 0U });
            }
            for (uint16_t& entry : _tileTable) {
                if (entry >= 256U) {
                    entry = static_cast<uint16_t>(entry & 0xFFU);
                }
            }
            ++_tileTableRevision;
        }

        const int limit = maxTiles();
        if (_tileTags.size() > static_cast<size_t>(limit)) {
            _tileTags.resize(static_cast<size_t>(limit));
            if (!hasNonDefaultTileTags()) {
                _tileTags.clear();
            }
            tile_tags_changed = true;
        }
        if (_tileNames.size() > static_cast<size_t>(limit)) {
            _tileNames.resize(static_cast<size_t>(limit));
            if (!hasNonDefaultTileNames()) {
                _tileNames.clear();
            }
            tile_names_changed = true;
        }
        layout_or_buffers_changed = true;
    }

    // Reconcile per-room bank overrides before clamping Bitmap->Text map cells:
    // rooms whose override pointed to `_activeBankIndex` revert to their map's
    // default bank (preserving tile indices valid in that default bank), while
    // rooms reverting onto `_activeBankIndex` are clamped to its new limit.
    if (restore_room_bank_overrides != nullptr && restore_room_bank_overrides->size() == _maps.size()) {
        if (_roomBankOverrides != *restore_room_bank_overrides) {
            _roomBankOverrides = *restore_room_bank_overrides;
            room_overrides_changed = true;
        }
        if (restore_maps != nullptr && restore_maps->size() == _maps.size()) {
            for (size_t i = 0U; i < _maps.size(); ++i) {
                if (_maps[i].size() == (*restore_maps)[i].size() && _maps[i] != (*restore_maps)[i]) {
                    _maps[i] = (*restore_maps)[i];
                    map_changed = true;
                }
            }
        }
    } else {
        bool room_cells_clamped = false;
        if (_pruneIncompatibleRoomBankOverrides(-1, &room_cells_clamped)) {
            room_overrides_changed = true;
        }
        if (room_cells_clamped) {
            map_changed = true;
        }
    }

    if (was_bitmap && !now_bitmap) {
        const int limit = maxTiles();
        const uint16_t max_valid_tile = static_cast<uint16_t>(std::max(1, limit) - 1);
        VisitMapCellsForBank(*this, _maps, _activeBankIndex, [&](uint16_t& cell) {
            if (cell > max_valid_tile) {
                cell = max_valid_tile;
                map_changed = true;
            }
        });
        if (_fontKerning.enabled) {
            const vchar64::FontKerningTable before_kerning = _fontKerning;
            _fontKerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
            kerning_changed = (_fontKerning != before_kerning);
        }
        if (!_terrainSets.empty()) {
            terrains_changed = ClampTerrainSetsToMaxTiles(_terrainSets, limit, _activeBankIndex);
        }
        const bool tile_anims_clamped = ClampTileAnimations(_animationSet, limit, _activeBankIndex);
        const bool char_cycles_clamped = ClampCharCycleAnimations(_animationSet, activeCharCount(), _activeBankIndex);
        animations_changed = tile_anims_clamped || char_cycles_clamped;

        _tileIndex = std::clamp(_tileIndex, 0, limit - 1);
        _charIndex = std::clamp(_charIndex, 0, activeCharCount() - 1);
    }

    emit characterModeChanged(mode);

    const bool was_multicolor = (old_mode == CHARACTER_MODE_MULTICOLOR
        || old_mode == CHARACTER_MODE_BITMAP_MULTICOLOR);
    const bool is_multicolor = (mode == CHARACTER_MODE_MULTICOLOR
        || mode == CHARACTER_MODE_BITMAP_MULTICOLOR);
    if (was_multicolor != is_multicolor) {
        emit multicolorModeToggled(is_multicolor);
    }

    if (layout_or_buffers_changed) {
        emit tilePropertiesUpdated();
        emit tileIndexUpdated(_tileIndex);
        emit charIndexUpdated(_charIndex);
        emit charsetUpdated();
        if (isArbitraryTileLayout()) {
            emit tileCompositionUpdated(-1);
        }
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    if (room_overrides_changed) {
        emit roomBankOverridesUpdated(-1);
    }
    if (char_colors_changed) {
        emit charColorUpdated(-1);
    }
    if (char_materials_changed) {
        emit charMaterialUpdated(-1);
    }
    if (tile_tags_changed) {
        emit tileTagUpdated(-1);
    }
    if (tile_names_changed) {
        emit tileNameUpdated(-1);
    }
    if (map_changed || layout_or_buffers_changed || room_overrides_changed) {
        emit mapContentUpdated();
    }
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    if (terrains_changed) {
        emit terrainSetsUpdated();
    }
    if (animations_changed) {
        emit animationsUpdated();
    }

    emit contentsChanged();
}

void State::_setForegroundColorMode(
    ForegroundColorMode mode,
    const std::vector<RoomBankMap>* restore_room_bank_overrides,
    const std::vector<MapBuffer>* restore_maps)
{
    if (_foregroundColorMode == mode) {
        return;
    }
    const bool was_multicolor = shouldBeDisplayedInMulticolor2(_tileIndex);
    _foregroundColorMode = mode;
    const bool is_multicolor_now = shouldBeDisplayedInMulticolor2(_tileIndex);

    bool room_overrides_changed = false;
    bool map_changed = false;
    if (restore_room_bank_overrides != nullptr && restore_room_bank_overrides->size() == _maps.size()) {
        if (_roomBankOverrides != *restore_room_bank_overrides) {
            _roomBankOverrides = *restore_room_bank_overrides;
            room_overrides_changed = true;
        }
        if (restore_maps != nullptr && restore_maps->size() == _maps.size()) {
            for (size_t i = 0U; i < _maps.size(); ++i) {
                if (_maps[i].size() == (*restore_maps)[i].size() && _maps[i] != (*restore_maps)[i]) {
                    _maps[i] = (*restore_maps)[i];
                    map_changed = true;
                }
            }
        }
    } else {
        bool room_cells_clamped = false;
        if (_pruneIncompatibleRoomBankOverrides(-1, &room_cells_clamped)) {
            room_overrides_changed = true;
        }
        if (room_cells_clamped) {
            map_changed = true;
        }
    }

    emit colorPropertiesUpdated(PEN_FOREGROUND);
    if (mode == FOREGROUND_COLOR_PER_TILE) {
        emit tileColorUpdated(-1);
    }
    if (mode == FOREGROUND_COLOR_PER_CHAR_DEF) {
        emit charColorUpdated(-1);
    }
    if (isBitmapMode()) {
        emit colorPropertiesUpdated(PEN_MULTICOLOR1);
        emit colorPropertiesUpdated(PEN_MULTICOLOR2);
    }
    if (was_multicolor != is_multicolor_now) {
        emit multicolorModeToggled(is_multicolor_now);
    }
    if (room_overrides_changed) {
        emit roomBankOverridesUpdated(-1);
    }
    if (map_changed || room_overrides_changed || mode == FOREGROUND_COLOR_PER_CHAR) {
        emit mapContentUpdated();
    }
    emit contentsChanged();
}

void State::_setColorForPen(int pen, int color, int tile_index)
{
    if (pen < 0 || pen >= PEN_MAX) {
        return;
    }
    const uint8_t masked_color = static_cast<uint8_t>(static_cast<unsigned int>(color) & 0x0FU);
    const bool is_per_tile_mode = (_foregroundColorMode == FOREGROUND_COLOR_PER_TILE);
    const bool is_per_tile_foreground = (pen == PEN_FOREGROUND && is_per_tile_mode);
    const bool is_per_tile_vmx_hi = (isBitmapMode() && is_per_tile_mode && pen == PEN_MULTICOLOR1);
    const bool is_per_tile_vmx_lo = (isBitmapMode() && is_per_tile_mode && pen == PEN_MULTICOLOR2);

    const int color_limit = static_cast<int>(_tileColors.size());
    const int resolved_index = (color_limit > 0)
        ? ((tile_index >= 0 && tile_index < color_limit)
                  ? tile_index
                  : std::clamp(_tileIndex, 0, color_limit - 1))
        : 0;

    if (is_per_tile_vmx_hi || is_per_tile_vmx_lo) {
        if (_tileScreenColors.empty()) {
            return;
        }
        const int screen_limit = static_cast<int>(_tileScreenColors.size());
        const int screen_index = (tile_index >= 0 && tile_index < screen_limit)
            ? tile_index
            : std::clamp(_tileIndex, 0, screen_limit - 1);
        const uint8_t current_screen_color = _tileScreenColors[static_cast<size_t>(screen_index)];
        const uint8_t next_screen_color = is_per_tile_vmx_hi
            ? static_cast<uint8_t>(
                  (static_cast<unsigned int>(masked_color) << 4U)
                  | (static_cast<unsigned int>(current_screen_color) & 0x0FU))
            : static_cast<uint8_t>(
                  (static_cast<unsigned int>(current_screen_color) & 0xF0U)
                  | static_cast<unsigned int>(masked_color));
        if (next_screen_color == current_screen_color) {
            return;
        }
        _tileScreenColors[static_cast<size_t>(screen_index)] = next_screen_color;
        emit tileColorUpdated(screen_index);
        emit colorPropertiesUpdated(pen);
        emit contentsChanged();
        return;
    }

    const bool use_map_override = !is_per_tile_foreground
        && _mapIndex >= 0
        && static_cast<size_t>(_mapIndex) < _mapColorOverrides.size()
        && _mapColorOverrides[static_cast<size_t>(_mapIndex)].enabled;

    const uint8_t current_color = (is_per_tile_foreground && color_limit > 0)
        ? static_cast<uint8_t>(_tileColors[static_cast<size_t>(resolved_index)] & 0x0FU)
        : (use_map_override
                  ? static_cast<uint8_t>(_mapColorOverrides[static_cast<size_t>(_mapIndex)].penColors[static_cast<size_t>(pen)] & 0x0FU)
                  : static_cast<uint8_t>(_penColors[static_cast<size_t>(pen)] & 0x0FU));
    if (current_color == masked_color) {
        return;
    }

    const bool was_multicolor = shouldBeDisplayedInMulticolor2(resolved_index);
    if (is_per_tile_foreground && color_limit > 0) {
        _tileColors[static_cast<size_t>(resolved_index)] = masked_color;
        emit tileColorUpdated(resolved_index);
    } else if (use_map_override) {
        _mapColorOverrides[static_cast<size_t>(_mapIndex)].penColors[static_cast<size_t>(pen)] = masked_color;
    } else {
        _penColors[static_cast<size_t>(pen)] = masked_color;
    }
    const bool is_multicolor_now = shouldBeDisplayedInMulticolor2(resolved_index);

    emit colorPropertiesUpdated(pen);
    if (was_multicolor != is_multicolor_now) {
        emit multicolorModeToggled(is_multicolor_now);
    }
    emit contentsChanged();
}

void State::_setColorForPenForChar(int pen, int color, int char_index)
{
    if (pen < 0 || pen >= PEN_MAX) {
        return;
    }
    const uint8_t masked_color = static_cast<uint8_t>(static_cast<unsigned int>(color) & 0x0FU);
    const int char_limit = activeCharCount();
    const int resolved_char = (char_index >= 0 && char_index < char_limit)
        ? char_index
        : std::clamp(_charIndex, 0, char_limit - 1);

    const bool is_char_vmx_hi = isBitmapMode() && (pen == PEN_MULTICOLOR1);
    const bool is_char_vmx_lo = isBitmapMode() && (pen == PEN_MULTICOLOR2);
    if (is_char_vmx_hi || is_char_vmx_lo) {
        if (static_cast<int>(_charScreenColors.size()) < char_limit) {
            _charScreenColors.resize(static_cast<size_t>(char_limit), kDefaultScreenColor);
        }
        const uint8_t current_screen_color = _charScreenColors[static_cast<size_t>(resolved_char)];
        const uint8_t next_screen_color = is_char_vmx_hi
            ? static_cast<uint8_t>(
                  (static_cast<unsigned int>(masked_color) << 4U)
                  | (static_cast<unsigned int>(current_screen_color) & 0x0FU))
            : static_cast<uint8_t>(
                  (static_cast<unsigned int>(current_screen_color) & 0xF0U)
                  | static_cast<unsigned int>(masked_color));
        if (next_screen_color == current_screen_color) {
            return;
        }
        _charScreenColors[static_cast<size_t>(resolved_char)] = next_screen_color;
        emit charColorUpdated(resolved_char);
        emit colorPropertiesUpdated(pen);
        emit contentsChanged();
        return;
    }

    if (pen == PEN_FOREGROUND) {
        if (static_cast<int>(_charColors.size()) < char_limit) {
            _charColors.resize(static_cast<size_t>(char_limit), TILE_COLORS_DEFAULT);
        }
        const uint8_t current_color = static_cast<uint8_t>(_charColors[static_cast<size_t>(resolved_char)] & 0x0FU);
        if (current_color == masked_color) {
            return;
        }
        const bool was_multicolor = shouldBeDisplayedInMulticolorForChar(resolved_char);
        _charColors[static_cast<size_t>(resolved_char)] = masked_color;
        const bool is_multicolor_now = shouldBeDisplayedInMulticolorForChar(resolved_char);

        emit charColorUpdated(resolved_char);
        emit colorPropertiesUpdated(pen);
        if (was_multicolor != is_multicolor_now) {
            emit multicolorModeToggled(is_multicolor_now);
        }
        emit contentsChanged();
        return;
    }

    const bool use_map_override = _mapIndex >= 0
        && static_cast<size_t>(_mapIndex) < _mapColorOverrides.size()
        && _mapColorOverrides[static_cast<size_t>(_mapIndex)].enabled;
    const uint8_t current_color = use_map_override
        ? static_cast<uint8_t>(_mapColorOverrides[static_cast<size_t>(_mapIndex)].penColors[static_cast<size_t>(pen)] & 0x0FU)
        : static_cast<uint8_t>(_penColors[static_cast<size_t>(pen)] & 0x0FU);
    if (current_color == masked_color) {
        return;
    }
    if (use_map_override) {
        _mapColorOverrides[static_cast<size_t>(_mapIndex)].penColors[static_cast<size_t>(pen)] = masked_color;
    } else {
        _penColors[static_cast<size_t>(pen)] = masked_color;
    }
    emit colorPropertiesUpdated(pen);
    emit contentsChanged();
}

void State::_setCharMaterial(int char_index, uint8_t material)
{
    const int char_limit = activeCharCount();
    if (char_index < 0 || char_index >= char_limit) {
        return;
    }
    const uint8_t masked = static_cast<uint8_t>(material & kMaxCharMaterial);
    if (getCharMaterial(char_index) == masked) {
        return;
    }
    setCharMaterialDirect(char_index, masked);
    emit charMaterialUpdated(char_index);
    emit contentsChanged();
}

void State::_setTileTag(int tile_index, uint8_t tag)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    if (getTileTag(tile_index) == tag) {
        return;
    }
    setTileTagDirect(tile_index, tag);
    emit tileTagUpdated(tile_index);
    emit contentsChanged();
}

void State::_setTileName(int tile_index, const QString& name)
{
    if (!isValidTileIndex(tile_index)) {
        return;
    }
    const QString sanitized = sanitizeTileName(name);
    if (getTileName(tile_index) == sanitized) {
        return;
    }
    setTileNameDirect(tile_index, sanitized);
    emit tileNameUpdated(tile_index);
    emit contentsChanged();
}

void State::_clampBankScopedTileMetadata(
    bool* out_terrain_sets_changed,
    bool* out_animations_changed)
{
    const int limit = maxTiles();
    const bool terrain_sets_changed = ClampTerrainSetsToMaxTiles(_terrainSets, limit, _activeBankIndex);
    const bool animations_changed = ClampTileAnimations(_animationSet, limit, _activeBankIndex);
    if (out_terrain_sets_changed != nullptr) {
        *out_terrain_sets_changed = terrain_sets_changed;
    }
    if (out_animations_changed != nullptr) {
        *out_animations_changed = animations_changed;
    }
}

void State::_setTileProperties(const TileProperties& properties)
{
    if (!IsValidTileProperties(properties, _characterMode) || _tileProperties == properties) {
        return;
    }

    const size_t min_tiles = static_cast<size_t>(maxAllowedTiles());
    if (_tileColors.size() < min_tiles) {
        _tileColors.resize(min_tiles, TILE_COLORS_DEFAULT);
    }
    if (_tileScreenColors.size() < min_tiles) {
        _tileScreenColors.resize(min_tiles, kDefaultScreenColor);
    }

    const bool was_arbitrary = isArbitraryTileLayout();
    const bool tile_size_changed = (_tileProperties.size != properties.size);

    std::vector<uint16_t> new_table = vchar64::materializeArbitraryTileTable(*this, properties);
    _tileProperties = properties;
    _tileTable = std::move(new_table);
    ++_tileTableRevision;

    bool room_overrides_pruned = false;
    bool any_map_clamped = false;
    if (tile_size_changed) {
        room_overrides_pruned = _pruneIncompatibleRoomBankOverrides(-1, &any_map_clamped);
    }

    const int limit = maxTiles();
    bool tile_tags_changed = false;
    if (_tileTags.size() > static_cast<size_t>(limit)) {
        _tileTags.resize(static_cast<size_t>(limit));
        if (!hasNonDefaultTileTags()) {
            _tileTags.clear();
        }
        tile_tags_changed = true;
    }
    bool tile_names_changed = false;
    if (_tileNames.size() > static_cast<size_t>(limit)) {
        _tileNames.resize(static_cast<size_t>(limit));
        if (!hasNonDefaultTileNames()) {
            _tileNames.clear();
        }
        tile_names_changed = true;
    }
    const uint16_t max_valid_tile = static_cast<uint16_t>(std::max(1, limit) - 1);
    VisitMapCellsForBank(*this, _maps, _activeBankIndex, [&](uint16_t& cell) {
        if (cell > max_valid_tile) {
            cell = max_valid_tile;
            any_map_clamped = true;
        }
    });

    bool kerning_changed = false;
    if (_fontKerning.enabled) {
        const vchar64::FontKerningTable before_kerning = _fontKerning;
        _fontKerning.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
        kerning_changed = (_fontKerning != before_kerning);
    }
    bool terrain_sets_changed = false;
    bool animations_changed = false;
    _clampBankScopedTileMetadata(&terrain_sets_changed, &animations_changed);

    if (_tileIndex >= limit) {
        _setTileIndex(limit - 1);
        if (!isArbitraryTileLayout()) {
            _setCharIndex(getCharIndexFromTileIndex(_tileIndex));
        }
    }

    emit tilePropertiesUpdated();
    if (was_arbitrary || isArbitraryTileLayout()) {
        emit tileCompositionUpdated(-1);
    }
    if (room_overrides_pruned) {
        emit roomBankOverridesUpdated(-1);
    }
    if (any_map_clamped || room_overrides_pruned) {
        emit mapContentUpdated();
    }
    if (kerning_changed) {
        emit fontKerningUpdated();
    }
    if (tile_tags_changed) {
        emit tileTagUpdated(-1);
    }
    if (tile_names_changed) {
        emit tileNameUpdated(-1);
    }
    if (terrain_sets_changed) {
        emit terrainSetsUpdated();
    }
    if (animations_changed) {
        emit animationsUpdated();
    }
    emit contentsChanged();
}

void State::_setExportProperties(const ExportProperties& properties)
{
    if (_exportProperties == properties) {
        return;
    }
    _exportProperties = properties;
    emit contentsChanged();
}

void State::_setFontKerning(const vchar64::FontKerningTable& kerning)
{
    vchar64::FontKerningTable normalized = kerning;
    normalized.normalize(maxTilesAcrossBanks(), maxTileWidthAcrossBanks() * 8);
    if (_fontKerning == normalized) {
        return;
    }
    _fontKerning = std::move(normalized);
    emit fontKerningUpdated();
    emit contentsChanged();
}

void State::_setMapSize(const QSize& map_size)
{
    if ((hasUniformMapSizes() && _mapSize == map_size) || !canResizeMapsTo(map_size)) {
        return;
    }

    ResizeMapPlanesVariable(_maps, _mapSizes, _mapSize, map_size, uint16_t { 0U });
    ResizeMapPlanesVariable(_colorMaps, _mapSizes, _mapSize, map_size, TILE_COLORS_DEFAULT);
    if (hasAnyScreenColorMap()) {
        ResizeMapPlanesVariable(_screenColorMaps, _mapSizes, _mapSize, map_size, kDefaultScreenColor);
    }
    _mapSizes.assign(_maps.size(), map_size);
    _mapSize = map_size;
    for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
        layer.clampToMapSize(map_size);
    }
    _pruneOutOfRangeRoomOverrides(0U, _maps.size());

    _reconcileActiveRoomAndNotifyMapSize(false);
}

void State::_restoreActiveMapPlanes(
    const MapBuffer& map_cells,
    const ColorMapBuffer* color_cells,
    const ScreenColorMapBuffer* screen_color_cells,
    const QSize& size)
{
    if (_mapSize != size) {
        return;
    }
    const size_t expected_cells = static_cast<size_t>(size.width()) * static_cast<size_t>(size.height());
    if (map_cells.size() != expected_cells) {
        return;
    }

    _currentMap() = map_cells;
    if (color_cells != nullptr && color_cells->size() == expected_cells) {
        ColorMapBuffer& active_color_map = _currentColorMap();
        for (size_t i = 0U; i < expected_cells; ++i) {
            active_color_map[i] = static_cast<uint8_t>((*color_cells)[i] & 0x0FU);
        }
    }
    ScreenColorMapBuffer* const active_screen_map = _mutableScreenColorMap(_mapIndex);
    if (screen_color_cells != nullptr
        && active_screen_map != nullptr
        && screen_color_cells->size() == expected_cells) {
        *active_screen_map = *screen_color_cells;
    }

    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_mapClear(
    int tile_index,
    bool apply_color,
    uint8_t foreground_color,
    bool apply_screen_color,
    uint8_t screen_color)
{
    MapBuffer& active_map = _currentMap();
    const bool per_cell_banks = hasRoomBankOverrides(_mapIndex);
    if (!per_cell_banks) {
        const int map_bank = mapBankIndex(_mapIndex);
        const uint16_t fill_value = static_cast<uint16_t>(
            std::clamp(tile_index, 0, std::max(0, maxTilesForBank(map_bank) - 1)));
        std::fill(active_map.begin(), active_map.end(), fill_value);
    } else {
        const int map_width = _mapSize.width();
        const int map_height = _mapSize.height();
        for (int y = 0; y < map_height; ++y) {
            const size_t row_base = MapLinearIndex(0, y, map_width);
            for (int x = 0; x < map_width; ++x) {
                const int max_tile = std::max(0, maxTilesForCell(QPoint(x, y)) - 1);
                active_map[row_base + static_cast<size_t>(x)] = static_cast<uint16_t>(
                    std::clamp(tile_index, 0, max_tile));
            }
        }
    }
    if (apply_color) {
        const uint8_t masked_color = static_cast<uint8_t>(foreground_color & 0x0FU);
        ColorMapBuffer& active_color_map = _currentColorMap();
        std::fill(active_color_map.begin(), active_color_map.end(), masked_color);
    }
    if (apply_screen_color) {
        if (ScreenColorMapBuffer* const active_screen_map = _mutableScreenColorMap(_mapIndex);
            active_screen_map != nullptr) {
            std::fill(active_screen_map->begin(), active_screen_map->end(), screen_color);
        }
    }
    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_colorMapPaint(const QRect& region, int color)
{
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    const uint8_t masked_color = static_cast<uint8_t>(static_cast<unsigned int>(color) & 0x0FU);
    const int map_width = _mapSize.width();
    ColorMapBuffer& active_color_map = _currentColorMap();
    bool any_changed = false;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        const size_t row_base = MapLinearIndex(clipped.left(), y, map_width);
        for (int x = 0; x < clipped.width(); ++x) {
            uint8_t& cell = active_color_map[row_base + static_cast<size_t>(x)];
            if (cell != masked_color) {
                cell = masked_color;
                any_changed = true;
            }
        }
    }
    if (any_changed) {
        emit mapContentUpdated();
        emit contentsChanged();
    }
}

void State::_screenColorMapPaint(const QRect& region, uint8_t screen_color, uint8_t nibble_mask)
{
    ScreenColorMapBuffer* const active_screen_map = _mutableScreenColorMap(_mapIndex);
    if (active_screen_map == nullptr || nibble_mask == 0U) {
        return;
    }
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = region.normalized().intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    const int map_width = _mapSize.width();
    const uint8_t inverted_mask = static_cast<uint8_t>(~static_cast<unsigned int>(nibble_mask) & 0xFFU);
    const uint8_t masked_value = static_cast<uint8_t>(screen_color & nibble_mask);
    bool any_changed = false;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        const size_t row_base = MapLinearIndex(clipped.left(), y, map_width);
        for (int x = 0; x < clipped.width(); ++x) {
            uint8_t& cell = (*active_screen_map)[row_base + static_cast<size_t>(x)];
            const uint8_t updated = static_cast<uint8_t>((cell & inverted_mask) | masked_value);
            if (updated != cell) {
                cell = updated;
                any_changed = true;
            }
        }
    }
    if (any_changed) {
        emit mapContentUpdated();
        emit contentsChanged();
    }
}

void State::_applyMapPoints(
    const QList<QPoint>& coords,
    uint16_t tile_index,
    bool apply_color,
    uint8_t foreground_color,
    bool apply_screen_color,
    uint8_t screen_color)
{
    bool any_written = false;
    const int map_width = _mapSize.width();
    const bool per_cell_banks = hasRoomBankOverrides(_mapIndex);
    const uint16_t default_max_tile = static_cast<uint16_t>(
        std::max(0, maxTilesForBank(mapBankIndex(_mapIndex)) - 1));
    const uint8_t masked_color = static_cast<uint8_t>(foreground_color & 0x0FU);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = apply_screen_color
        ? _mutableScreenColorMap(_mapIndex)
        : nullptr;
    for (const QPoint& coord : coords) {
        if (!isValidMapCoord(coord)) {
            continue;
        }
        const size_t cell_index = MapLinearIndex(coord.x(), coord.y(), map_width);
        const uint16_t max_tile = per_cell_banks
            ? static_cast<uint16_t>(std::max(0, maxTilesForCell(coord) - 1))
            : default_max_tile;
        active_map[cell_index] = std::min(tile_index, max_tile);
        if (apply_color) {
            active_color_map[cell_index] = masked_color;
        }
        if (active_screen_map != nullptr) {
            (*active_screen_map)[cell_index] = screen_color;
        }
        any_written = true;
    }
    if (any_written) {
        emit mapContentUpdated();
        emit contentsChanged();
    }
}

void State::_applyFloodFillCoords(
    const std::vector<QPoint>& coords,
    uint16_t replacement_tile,
    bool apply_color,
    uint8_t foreground_color,
    bool apply_screen_color,
    uint8_t screen_color)
{
    if (coords.empty()) {
        return;
    }
    const int map_width = _mapSize.width();
    const bool per_cell_banks = hasRoomBankOverrides(_mapIndex);
    const uint16_t default_max_tile = static_cast<uint16_t>(
        std::max(0, maxTilesForBank(mapBankIndex(_mapIndex)) - 1));
    const uint8_t masked_color = static_cast<uint8_t>(foreground_color & 0x0FU);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = apply_screen_color
        ? _mutableScreenColorMap(_mapIndex)
        : nullptr;
    for (const QPoint& coord : coords) {
        if (!isValidMapCoord(coord)) {
            continue;
        }
        const size_t cell_index = MapLinearIndex(coord.x(), coord.y(), map_width);
        const uint16_t max_tile = per_cell_banks
            ? static_cast<uint16_t>(std::max(0, maxTilesForCell(coord) - 1))
            : default_max_tile;
        active_map[cell_index] = std::min(replacement_tile, max_tile);
        if (apply_color) {
            active_color_map[cell_index] = masked_color;
        }
        if (active_screen_map != nullptr) {
            (*active_screen_map)[cell_index] = screen_color;
        }
    }
    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_fillMapRect(
    const QRect& bounds,
    uint16_t value,
    bool apply_color,
    uint8_t color_value,
    bool apply_screen_color,
    uint8_t screen_color_value)
{
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = bounds.intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    const int map_width = _mapSize.width();
    const bool per_cell_banks = hasRoomBankOverrides(_mapIndex);
    const uint16_t default_fill_value = std::min(
        value,
        static_cast<uint16_t>(std::max(0, maxTilesForBank(mapBankIndex(_mapIndex)) - 1)));
    const uint8_t masked_color = static_cast<uint8_t>(color_value & 0x0FU);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = apply_screen_color
        ? _mutableScreenColorMap(_mapIndex)
        : nullptr;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        const size_t row_base = MapLinearIndex(clipped.left(), y, map_width);
        if (!per_cell_banks) {
            std::fill_n(active_map.data() + row_base, static_cast<size_t>(clipped.width()), default_fill_value);
        } else {
            for (int x = 0; x < clipped.width(); ++x) {
                const uint16_t max_tile = static_cast<uint16_t>(
                    std::max(0, maxTilesForCell(QPoint(clipped.left() + x, y)) - 1));
                active_map[row_base + static_cast<size_t>(x)] = std::min(value, max_tile);
            }
        }
        if (apply_color) {
            std::fill_n(
                active_color_map.data() + row_base,
                static_cast<size_t>(clipped.width()),
                masked_color);
        }
        if (active_screen_map != nullptr) {
            std::fill_n(
                active_screen_map->data() + row_base,
                static_cast<size_t>(clipped.width()),
                screen_color_value);
        }
    }
    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_fillMapRectIncremental(
    const QRect& bounds,
    uint16_t start_tile_index,
    bool apply_color,
    uint8_t color_value,
    bool apply_screen_color,
    uint8_t screen_color_value)
{
    const QRect map_bounds(0, 0, _mapSize.width(), _mapSize.height());
    const QRect clipped = bounds.intersected(map_bounds);
    if (clipped.isEmpty()) {
        return;
    }

    const bool per_cell_banks = hasRoomBankOverrides(_mapIndex);
    const int default_tile_limit = std::max(1, maxTilesForBank(mapBankIndex(_mapIndex)));
    const int map_width = _mapSize.width();
    const uint8_t masked_color = static_cast<uint8_t>(color_value & 0x0FU);
    MapBuffer& active_map = _currentMap();
    ColorMapBuffer& active_color_map = _currentColorMap();
    ScreenColorMapBuffer* const active_screen_map = apply_screen_color
        ? _mutableScreenColorMap(_mapIndex)
        : nullptr;

    int step = 0;
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const size_t linear = MapLinearIndex(x, y, map_width);
            const int cell_tile_limit = per_cell_banks
                ? std::max(1, maxTilesForCell(QPoint(x, y)))
                : default_tile_limit;
            active_map[linear] = static_cast<uint16_t>((static_cast<int>(start_tile_index) + step) % cell_tile_limit);
            if (apply_color) {
                active_color_map[linear] = masked_color;
            }
            if (active_screen_map != nullptr) {
                (*active_screen_map)[linear] = screen_color_value;
            }
            ++step;
        }
    }

    emit mapContentUpdated();
    emit contentsChanged();
}

void State::_insertMapRow(int row, bool single_map_only)
{
    _editMapAxis(true, row, true, single_map_only, nullptr, nullptr, nullptr, nullptr);
}

void State::_deleteMapRow(
    int row,
    bool single_map_only,
    const std::vector<vchar64::MapEntityLayer>* restore_entity_layers,
    const std::vector<RoomColorMap>* restore_room_color_overrides,
    const std::vector<RoomBankMap>* restore_room_bank_overrides)
{
    _editMapAxis(
        true,
        row,
        false,
        single_map_only,
        nullptr,
        nullptr,
        nullptr,
        restore_entity_layers,
        restore_room_color_overrides,
        restore_room_bank_overrides);
}

void State::_restoreMapRow(
    int row,
    const std::vector<MapBuffer>& rows,
    const std::vector<ColorMapBuffer>& color_rows,
    const std::vector<ScreenColorMapBuffer>& screen_rows,
    bool single_map_only,
    const std::vector<vchar64::MapEntityLayer>* restore_entity_layers,
    const std::vector<RoomColorMap>* restore_room_color_overrides,
    const std::vector<RoomBankMap>* restore_room_bank_overrides)
{
    _editMapAxis(
        true,
        row,
        true,
        single_map_only,
        &rows,
        &color_rows,
        &screen_rows,
        restore_entity_layers,
        restore_room_color_overrides,
        restore_room_bank_overrides);
}

void State::_insertMapColumn(int col, bool single_map_only)
{
    _editMapAxis(false, col, true, single_map_only, nullptr, nullptr, nullptr, nullptr);
}

void State::_deleteMapColumn(
    int col,
    bool single_map_only,
    const std::vector<vchar64::MapEntityLayer>* restore_entity_layers,
    const std::vector<RoomColorMap>* restore_room_color_overrides,
    const std::vector<RoomBankMap>* restore_room_bank_overrides)
{
    _editMapAxis(
        false,
        col,
        false,
        single_map_only,
        nullptr,
        nullptr,
        nullptr,
        restore_entity_layers,
        restore_room_color_overrides,
        restore_room_bank_overrides);
}

void State::_restoreMapColumn(
    int col,
    const std::vector<MapBuffer>& cols,
    const std::vector<ColorMapBuffer>& color_cols,
    const std::vector<ScreenColorMapBuffer>& screen_cols,
    bool single_map_only,
    const std::vector<vchar64::MapEntityLayer>* restore_entity_layers,
    const std::vector<RoomColorMap>* restore_room_color_overrides,
    const std::vector<RoomBankMap>* restore_room_bank_overrides)
{
    _editMapAxis(
        false,
        col,
        true,
        single_map_only,
        &cols,
        &color_cols,
        &screen_cols,
        restore_entity_layers,
        restore_room_color_overrides,
        restore_room_bank_overrides);
}

void State::_editMapAxis(
    bool is_row,
    int index,
    bool is_insert,
    bool single_map_only,
    const std::vector<MapBuffer>* restore_maps,
    const std::vector<ColorMapBuffer>* restore_color_maps,
    const std::vector<ScreenColorMapBuffer>* restore_screen_maps,
    const std::vector<vchar64::MapEntityLayer>* restore_entity_layers,
    const std::vector<RoomColorMap>* restore_room_color_overrides,
    const std::vector<RoomBankMap>* restore_room_bank_overrides)
{
    const int old_width = _mapSize.width();
    const int old_height = _mapSize.height();
    if (!is_insert && (is_row ? old_height : old_width) <= 1) {
        return;
    }

    const bool uniform_maps = !single_map_only && hasUniformMapSizes();
    const QSize new_size = is_row
        ? QSize(old_width, old_height + (is_insert ? 1 : -1))
        : QSize(old_width + (is_insert ? 1 : -1), old_height);
    if (is_insert) {
        const bool can_resize = uniform_maps ? canResizeMapsTo(new_size) : canResizeActiveMapTo(new_size);
        if (!can_resize) {
            return;
        }
    }

    const int axis_limit = (is_row ? old_height : old_width) - (is_insert ? 0 : 1);
    const int clamped_index = std::clamp(index, 0, axis_limit);
    const size_t active = static_cast<size_t>(std::clamp(_mapIndex, 0, static_cast<int>(_maps.size()) - 1));
    const size_t first_map = uniform_maps ? 0U : active;
    const size_t end_map = uniform_maps ? _maps.size() : (active + 1U);

    const auto edit_plane = [&](auto& planes, const auto* restore_slices, auto fill_value) {
        for (size_t map_index = first_map; map_index < end_map && map_index < planes.size(); ++map_index) {
            auto& plane = planes[map_index];
            if (plane.empty()) {
                continue;
            }
            if (is_row) {
                if (is_insert) {
                    InsertPlaneRow(plane, old_width, clamped_index, fill_value);
                } else {
                    DeletePlaneRow(plane, old_width, clamped_index);
                }
            } else {
                if (is_insert) {
                    InsertPlaneColumn(plane, old_width, old_height, clamped_index, fill_value);
                } else {
                    DeletePlaneColumn(plane, old_width, old_height, clamped_index);
                }
            }

            if (!is_insert || restore_slices == nullptr) {
                continue;
            }
            const size_t slice_index = uniform_maps ? map_index : 0U;
            if (slice_index >= restore_slices->size()) {
                continue;
            }
            const auto& slice = (*restore_slices)[slice_index];
            if (is_row) {
                if (slice.size() == static_cast<size_t>(old_width)) {
                    const size_t row_offset = static_cast<size_t>(clamped_index) * static_cast<size_t>(old_width);
                    std::copy_n(slice.data(), static_cast<size_t>(old_width), plane.data() + row_offset);
                }
            } else {
                if (slice.size() == static_cast<size_t>(old_height)) {
                    const size_t new_stride = static_cast<size_t>(new_size.width());
                    for (int row = 0; row < old_height; ++row) {
                        plane[static_cast<size_t>(row) * new_stride + static_cast<size_t>(clamped_index)]
                            = slice[static_cast<size_t>(row)];
                    }
                }
            }
        }
    };

    edit_plane(_maps, restore_maps, static_cast<uint16_t>(0U));
    edit_plane(_colorMaps, restore_color_maps, TILE_COLORS_DEFAULT);
    edit_plane(_screenColorMaps, restore_screen_maps, kDefaultScreenColor);

    if (uniform_maps) {
        _mapSize = new_size;
        _mapSizes.assign(_maps.size(), _mapSize);
    } else {
        if (_mapSizes.size() != _maps.size()) {
            _mapSizes.resize(_maps.size(), _mapSize);
        }
        _mapSizes[active] = new_size;
        _mapSize = new_size;
    }

    const auto shift_entity_layer = [&](vchar64::MapEntityLayer& layer) {
        if (is_row) {
            if (is_insert) {
                ShiftEntityLayerOnRowInsert(layer, clamped_index, new_size);
            } else {
                ShiftEntityLayerOnRowDelete(layer, clamped_index, new_size);
            }
        } else {
            if (is_insert) {
                ShiftEntityLayerOnColumnInsert(layer, clamped_index, new_size);
            } else {
                ShiftEntityLayerOnColumnDelete(layer, clamped_index, new_size);
            }
        }
    };

    if (uniform_maps) {
        if (restore_entity_layers != nullptr && restore_entity_layers->size() == _mapEntityLayers.size()) {
            _mapEntityLayers = *restore_entity_layers;
        } else {
            for (vchar64::MapEntityLayer& layer : _mapEntityLayers) {
                shift_entity_layer(layer);
            }
        }
    } else if (active < _mapEntityLayers.size()) {
        if (restore_entity_layers != nullptr && !restore_entity_layers->empty()) {
            _mapEntityLayers[active] = (*restore_entity_layers)[0];
        } else {
            shift_entity_layer(_mapEntityLayers[active]);
        }
    }

    if (uniform_maps) {
        if (restore_room_color_overrides != nullptr
            && restore_room_color_overrides->size() == _maps.size()) {
            _roomColorOverrides = *restore_room_color_overrides;
        }
        if (restore_room_bank_overrides != nullptr
            && restore_room_bank_overrides->size() == _maps.size()) {
            _roomBankOverrides = *restore_room_bank_overrides;
        }
        if (restore_room_color_overrides == nullptr && restore_room_bank_overrides == nullptr) {
            _pruneOutOfRangeRoomOverrides(0U, _maps.size());
        }
    } else {
        if (restore_room_color_overrides != nullptr && !restore_room_color_overrides->empty()) {
            if (_roomColorOverrides.size() != _maps.size()) {
                _roomColorOverrides.resize(_maps.size());
            }
            _roomColorOverrides[active] = (*restore_room_color_overrides)[0];
        }
        if (restore_room_bank_overrides != nullptr && !restore_room_bank_overrides->empty()) {
            if (_roomBankOverrides.size() != _maps.size()) {
                _roomBankOverrides.resize(_maps.size());
            }
            _roomBankOverrides[active] = (*restore_room_bank_overrides)[0];
        }
        if (restore_room_color_overrides == nullptr && restore_room_bank_overrides == nullptr) {
            _pruneOutOfRangeRoomOverrides(active, active + 1U);
        }
    }

    _reconcileActiveRoomAndNotifyMapSize(true);
}

bool State::assignImportedBuffersImpl(
    const CharsetBuffer& charset_buffer,
    const TileColorsBuffer& tile_colors_buffer,
    std::vector<QSize> map_sizes,
    std::vector<MapBuffer> maps,
    std::vector<ColorMapBuffer> new_color_maps,
    const TileProperties& tile_properties,
    std::vector<uint16_t> tile_table,
    CharacterMode target_mode,
    TileScreenColorsBuffer tile_screen_colors,
    std::vector<ScreenColorMapBuffer> new_screen_color_maps)
{
    if (!IsValidCharacterMode(target_mode)) {
        return false;
    }

    const bool target_is_bitmap = isBitmapMode(target_mode);
    const size_t max_charset_bytes = static_cast<size_t>(maxChars(target_mode)) * 8U;
    if (charset_buffer.empty() || (charset_buffer.size() % 8U) != 0U || charset_buffer.size() > max_charset_bytes) {
        return false;
    }

    if (!IsValidTileProperties(tile_properties, target_mode)) {
        return false;
    }

    const size_t normalized_charset_bytes = target_is_bitmap
        ? charset_buffer.size()
        : static_cast<size_t>(CHAR_BUFFER_SIZE);
    const int normalized_char_count = static_cast<int>(normalized_charset_bytes / 8U);

    if (tile_properties.layoutMode == TILE_LAYOUT_ARBITRARY) {
        const size_t expected_table_size = static_cast<size_t>(tile_properties.tileCount)
            * static_cast<size_t>(tile_properties.size.width())
            * static_cast<size_t>(tile_properties.size.height());
        if (tile_table.size() != expected_table_size) {
            return false;
        }
        for (const uint16_t entry : tile_table) {
            if (static_cast<int>(entry) >= normalized_char_count) {
                return false;
            }
        }
    } else {
        tile_table.clear();
    }

    if (maps.empty() || maps.size() > static_cast<size_t>(kMaxMaps)
        || map_sizes.size() != maps.size()) {
        return false;
    }
    if (!new_color_maps.empty() && new_color_maps.size() != maps.size()) {
        return false;
    }
    if (!new_screen_color_maps.empty() && new_screen_color_maps.size() != maps.size()) {
        return false;
    }

    uint64_t total_cells = 0ULL;
    for (size_t map_slot = 0U; map_slot < maps.size(); ++map_slot) {
        const QSize current_map_size = map_sizes[map_slot];
        const int map_width = current_map_size.width();
        const int map_height = current_map_size.height();
        if (map_width < 1 || map_width > kMaxMapDim
            || map_height < 1 || map_height > kMaxMapDim) {
            return false;
        }
        const uint64_t expected_cells_u64 = static_cast<uint64_t>(map_width)
            * static_cast<uint64_t>(map_height);
        if (expected_cells_u64 > static_cast<uint64_t>(kMaxMapCells)) {
            return false;
        }
        total_cells += expected_cells_u64;
        if (total_cells > static_cast<uint64_t>(kMaxTotalMapCells)) {
            return false;
        }
        const size_t expected_cells = static_cast<size_t>(expected_cells_u64);
        if (maps[map_slot].size() != expected_cells) {
            return false;
        }
        if (!new_color_maps.empty() && new_color_maps[map_slot].size() != expected_cells) {
            return false;
        }
        if (!new_screen_color_maps.empty()
            && !new_screen_color_maps[map_slot].empty()
            && new_screen_color_maps[map_slot].size() != expected_cells) {
            return false;
        }
    }

    if (new_color_maps.empty()) {
        new_color_maps.reserve(maps.size());
        for (const MapBuffer& map_buffer : maps) {
            new_color_maps.emplace_back(map_buffer.size(), TILE_COLORS_DEFAULT);
        }
    } else {
        for (ColorMapBuffer& color_buffer : new_color_maps) {
            for (uint8_t& color_entry : color_buffer) {
                color_entry &= 0x0FU;
            }
        }
    }

    if (new_screen_color_maps.empty()) {
        if (target_is_bitmap) {
            new_screen_color_maps.reserve(maps.size());
            for (const MapBuffer& map_buffer : maps) {
                new_screen_color_maps.emplace_back(map_buffer.size(), kDefaultScreenColor);
            }
        } else {
            new_screen_color_maps.assign(maps.size(), ScreenColorMapBuffer { });
        }
    }

    CharsetBuffer normalized_charset(normalized_charset_bytes, uint8_t { 0U });
    std::copy_n(charset_buffer.data(), charset_buffer.size(), normalized_charset.data());

    const size_t target_color_capacity = static_cast<size_t>(maxAllowedTiles(target_mode));
    TileColorsBuffer normalized_tile_colors(target_color_capacity, TILE_COLORS_DEFAULT);
    const size_t colors_to_copy = std::min(tile_colors_buffer.size(), target_color_capacity);
    for (size_t i = 0U; i < colors_to_copy; ++i) {
        normalized_tile_colors[i] = static_cast<uint8_t>(tile_colors_buffer[i] & 0x0FU);
    }

    TileScreenColorsBuffer normalized_screen_colors(target_color_capacity, kDefaultScreenColor);
    const size_t screen_colors_to_copy = std::min(tile_screen_colors.size(), target_color_capacity);
    std::copy_n(tile_screen_colors.data(), screen_colors_to_copy, normalized_screen_colors.data());

    // All validation passed; commit atomically in a single pass.
    _characterMode = target_mode;
    _charset = std::move(normalized_charset);
    _tileColors = std::move(normalized_tile_colors);
    _tileScreenColors = std::move(normalized_screen_colors);
    _charColors = makeDefaultCharColorsBuffer(normalized_char_count);
    if (target_is_bitmap) {
        _charScreenColors = makeDefaultCharScreenColorsBuffer(normalized_char_count);
    } else {
        _charScreenColors.clear();
    }
    _charMaterials.clear();
    _tileTags.clear();
    _tileNames.clear();
    _tileProperties = tile_properties;
    _tileTable = std::move(tile_table);
    ++_tileTableRevision;
    _maps = std::move(maps);
    _colorMaps = std::move(new_color_maps);
    _screenColorMaps = std::move(new_screen_color_maps);
    _mapSizes = std::move(map_sizes);
    _mapSize = _mapSizes[0];
    _mapNames.assign(_maps.size(), QString());
    _mapColorOverrides.assign(_maps.size(), MapColorOverride { });
    _roomColorOverrides.assign(_maps.size(), RoomColorMap { });
    _mapBankIndices.assign(_maps.size(), 0);
    _roomBankOverrides.assign(_maps.size(), RoomBankMap { });
    _banks.assign(1U, CharsetBank { });
    _activeBankIndex = 0;
    _mapEntityLayers.assign(_maps.size(), vchar64::MapEntityLayer { });
    _fontKerning = { };
    _materialPalette = vchar64::MaterialPalette::makeDefault();
    _terrainSets.clear();
    _roomGrid = { };
    _activeRoomIndex = -1;
    _entityTypes.clear();
    _animationSet = { };
    _hardwarePlatform = vchar64::HardwarePlatform::kC64VicII;
    _keyMapConfig = { };
    _mapIndex = 0;

    const int limit = maxTiles();
    if (_tileIndex >= limit) {
        _tileIndex = limit - 1;
        if (!isArbitraryTileLayout()) {
            _charIndex = std::clamp(getCharIndexFromTileIndex(_tileIndex), 0, activeCharCount() - 1);
        }
    }
    _charIndex = std::clamp(_charIndex, 0, activeCharCount() - 1);
    return true;
}
